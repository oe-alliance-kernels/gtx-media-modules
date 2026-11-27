/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Included by aml_dvb.c after the hardware channel primitives.
 * All helpers run under dvb->slock, including the feed-lifetime callbacks.
 * caN is the Enigma2 CA demux N; physical banks are allocated independently.
 */

static bool gtx_ca_pid_running(struct aml_dmx *dmx, int pid)
{
	unsigned long feeds = dmx->ca_feeds | dmx->ca_sections;
	int i;

	for_each_set_bit(i, &feeds, dmx->demux.feednum)
		if (dmx->demux.feed[i].pid == pid ||
		    dmx->demux.feed[i].pid == 0x2000)
			return true;
	return false;
}

static void gtx_ca_forget_unused(struct aml_dsc *dsc, struct gtx_ca_file *ctx,
				 int index)
{
	int i;

	for (i = 0; i < DSC_COUNT; i++)
		if (dsc->channel[i].owner == ctx &&
		    dsc->channel[i].key_index == index)
			return;
	for (i = 0; i < FILTER_COUNT; i++)
		if (dsc->waiting[i].owner == ctx &&
		    dsc->waiting[i].key_index == index)
			return;
	memzero_explicit(ctx->keys[index], sizeof(ctx->keys[index]));
	ctx->valid[index] = 0;
}

/* A NULL owner selects all owners on this bank during a demux source change. */
static void gtx_ca_remove_waiting(struct aml_dsc *dsc, struct gtx_ca_file *ctx,
				  int pid, int index)
{
	int i;

	for (i = 0; i < FILTER_COUNT; i++) {
		struct gtx_waiting_pid *w = &dsc->waiting[i];
		struct gtx_ca_file *owner = w->owner;
		int group = w->key_index;

		if (!owner || (ctx && ctx != owner) ||
		    (pid >= 0 && pid != w->pid) || (index >= 0 && index != group))
			continue;
		w->owner = NULL;
		gtx_ca_forget_unused(dsc, owner, group);
	}
}

static bool gtx_ca_has_channels(struct gtx_ca_file *ctx)
{
	struct aml_dvb *dvb = ctx->ca->dvb;
	int b, i;

	for (b = 0; b < DSC_DEV_COUNT; b++) {
		for (i = 0; i < DSC_COUNT; i++)
			if (dvb->dsc[b].channel[i].owner == ctx)
				return true;
		for (i = 0; i < FILTER_COUNT; i++)
			if (dvb->dsc[b].waiting[i].owner == ctx)
				return true;
	}
	return false;
}

static void gtx_ca_drop_channel(struct aml_dsc_channel *ch)
{
	struct gtx_ca_file *ctx = ch->owner;
	struct aml_dsc *dsc = ch->dsc;
	int index = ch->key_index;
	struct ca_descr_ex clear = { .index = ch->id, .mode = -1 };

	/* Disable the PID before erasing both hardware parity slots. */
	dsc_set_pid(ch, 0x1fff);
	clear.type = CA_CW_DVB_CSA_EVEN;
	dsc_set_cw(dsc, &clear);
	clear.type = CA_CW_DVB_CSA_ODD;
	dsc_set_cw(dsc, &clear);
	memzero_explicit(&clear, sizeof(clear));
	dsc_channel_free(ch);
	gtx_ca_forget_unused(dsc, ctx, index);
}

static int gtx_ca_idle_bank(struct aml_dsc *dsc)
{
	int i, ret;

	if (!dsc->ca_managed)
		return 0;
	for (i = 0; i < DSC_COUNT; i++)
		if (dsc->channel[i].used)
			return 0;
	for (i = 0; i < FILTER_COUNT; i++)
		if (dsc->waiting[i].owner)
			return 0;
	ret = gtx_dsc_route_locked(dsc, -1);
	if (!ret)
		dsc->ca_managed = false;
	return ret;
}

static int gtx_ca_reset(struct gtx_ca_file *ctx)
{
	struct aml_dvb *dvb = ctx->ca->dvb;
	int b, i, ret = 0, err;

	for (b = 0; b < DSC_DEV_COUNT; b++) {
		struct aml_dsc *dsc = &dvb->dsc[b];

		gtx_ca_remove_waiting(dsc, ctx, -1, -1);
		for (i = 0; i < DSC_COUNT; i++)
			if (dsc->channel[i].owner == ctx)
				gtx_ca_drop_channel(&dsc->channel[i]);
		err = gtx_ca_idle_bank(dsc);
		if (err)
			ret = err;
		if (dsc->ci_owner == ctx) {
			dsc_reset(dsc);
			if (dsc->ci_route) {
				err = gtx_dsc_route_locked(dsc, -1);
				if (err)
					ret = err;
				else
					dsc->ci_route = false;
			}
			dsc->ci_owner = NULL;
		}
	}
	memzero_explicit(ctx->keys, sizeof(ctx->keys));
	memset(ctx->valid, 0, sizeof(ctx->valid));
	return ret;
}

static int gtx_ca_apply(struct gtx_ca_file *ctx, struct aml_dsc_channel *ch,
			int index, int parity)
{
	struct ca_descr_ex data = { .index = ch->id, .mode = -1,
		.type = parity ? CA_CW_DVB_CSA_ODD : CA_CW_DVB_CSA_EVEN };
	int ret;

	memcpy(data.cw, ctx->keys[index][parity], 8);
	ret = dsc_set_cw(ch->dsc, &data);
	memzero_explicit(&data, sizeof(data));
	return ret;
}

static bool gtx_ca_hardware_input(struct gtx_ca_file *ctx)
{
	struct aml_dmx *dmx = &ctx->ca->dvb->dmx[ctx->ca->demux];

	/* dvrN currently writes into the software demux, never into SM1. */
	return dmx->init && dmx->source != -1 &&
		dmx->demux.dmx.frontend != &dmx->mem_fe &&
		dmx->source != AM_TS_SRC_HIU && dmx->source != AM_TS_SRC_HIU1;
}

static int gtx_ca_assign(struct gtx_ca_file *ctx, const struct ca_pid *pid,
			 bool starting)
{
	struct aml_dvb *dvb = ctx->ca->dvb;
	struct aml_dsc *dsc = NULL;
	struct aml_dsc_channel *ch = NULL;
	int b, i, ret = 0, err, demux = ctx->ca->demux;
	struct aml_dmx *dmx = &dvb->dmx[demux];
	struct gtx_waiting_pid *pending = NULL, *empty = NULL;
	bool fresh = false;

	if (pid->index < -1 || pid->index >= DSC_COUNT || pid->pid > 0x1fff)
		return -EINVAL;
	if (pid->index == -1 || pid->pid == 0x1fff) {
		for (b = 0; b < DSC_DEV_COUNT; b++) {
			dsc = &dvb->dsc[b];
			gtx_ca_remove_waiting(dsc, ctx, pid->index < 0 ? pid->pid : -1,
					      pid->index < 0 ? -1 : pid->index);
			for (i = 0; i < DSC_COUNT; i++) {
				ch = &dsc->channel[i];
				if (ch->owner == ctx &&
				    (pid->index == -1 ? ch->pid == pid->pid :
				     ch->key_index == pid->index))
					gtx_ca_drop_channel(ch);
			}
			err = gtx_ca_idle_bank(dsc);
			if (err)
				ret = err;
		}
		return ret;
	}
	if (!gtx_ca_hardware_input(ctx))
		return -EOPNOTSUPP;
	/* Reuse only the bank already routing this demux. CI and manual routes
	 * must never be commandeered, even when their channel table is empty.
	 */
	for (b = 0; b < DSC_DEV_COUNT; b++) {
		struct aml_dsc *candidate = &dvb->dsc[b];

		if (candidate->source != AM_TS_SRC_DMX0 + demux &&
		    candidate->dst != AM_TS_SRC_DMX0 + demux)
			continue;
		if (!candidate->ca_managed || candidate->ci_owner)
			return -EBUSY;
		dsc = candidate;
		break;
	}
	if (!dsc) {
		/* Prefer CSA bank 1, leaving the sole CI+ engine available. */
		for (b = DSC_DEV_COUNT - 1; b >= 0; b--) {
			struct aml_dsc *candidate = &dvb->dsc[b];

			if (candidate->source != -1 || candidate->dst != -1 ||
			    candidate->ci_owner || candidate->ca_managed)
				continue;
			for (i = 0; i < DSC_COUNT; i++)
				if (candidate->channel[i].used)
					break;
			if (i == DSC_COUNT) {
				dsc = candidate;
				fresh = true;
				break;
			}
		}
	}
	if (!dsc)
		return -EBUSY;
	for (i = 0; i < DSC_COUNT; i++) {
		struct aml_dsc_channel *candidate = &dsc->channel[i];

		if (!candidate->used) {
			if (!ch)
				ch = candidate;
		} else if (candidate->pid == pid->pid) {
			if (candidate->owner != ctx)
				return -EBUSY;
			if (candidate->key_index == pid->index)
				return 0;
			/* CA_SET_PID may move an owned PID to another logical key.
			 * Other PIDs using the old index retain their channels.
			 */
			gtx_ca_drop_channel(candidate);
			ch = candidate;
			break;
		}
	}
	for (i = 0; i < FILTER_COUNT; i++) {
		struct gtx_waiting_pid *w = &dsc->waiting[i];

		if (!w->owner && !empty)
			empty = w;
		if (w->owner && w->pid == pid->pid) {
			if (w->owner != ctx)
				return -EBUSY;
			pending = w;
		}
	}
	if (!ch) {
		/* Preserve eager allocation for raw CA users without demux feeds.
		 * Under pressure a PMT reservation can wait for its first feed.
		 * Never displace a PID consumed by a TS, section or full-TS feed.
		 */
		if (!starting && !gtx_ca_pid_running(dmx, pid->pid)) {
			int old_index;

			if (!dmx->ca_feeds && !dmx->ca_sections)
				return -ENOSPC;
			if (!pending)
				pending = empty;
			if (!pending)
				return -ENOSPC;
			old_index = pending->owner ? pending->key_index : -1;
			*pending = (struct gtx_waiting_pid) { ctx, pid->pid, pid->index };
			if (old_index >= 0 && old_index != pid->index)
				gtx_ca_forget_unused(dsc, ctx, old_index);
			return 0;
		}
		for (i = 0; i < DSC_COUNT; i++) {
			struct aml_dsc_channel *victim = &dsc->channel[i];

			if (victim->owner && !gtx_ca_pid_running(dmx, victim->pid)) {
				ch = victim;
				break;
			}
		}
		if (!ch || !empty)
			return -ENOSPC;
	}
	if (fresh) {
		ret = gtx_dsc_route_locked(dsc, demux);
		if (ret)
			return ret;
		dsc->ca_managed = true;
	}
	if (ch->owner) {
		/* Keep the displaced reservation (and its group) until requested. */
		struct gtx_waiting_pid *w = empty;

		*w = (struct gtx_waiting_pid) { ch->owner, ch->pid, ch->key_index };
		gtx_ca_drop_channel(ch);
	}
	/* Program both parities before enabling a recycled PID slot. An unset
	 * parity is zeroed, never inherited from a previous service/session.
	 */
	dsc_channel_alloc(dsc, ch->id, 0x1fff);
	ch->owner = ctx;
	ch->key_index = pid->index;
	ret = gtx_ca_apply(ctx, ch, pid->index, 0);
	if (!ret)
		ret = gtx_ca_apply(ctx, ch, pid->index, 1);
	if (!ret) {
		ch->pid = pid->pid;
		ret = dsc_set_pid(ch, ch->pid);
	}
	if (ret) {
		gtx_ca_drop_channel(ch);
		gtx_ca_idle_bank(dsc);
	} else if (pending) {
		int old_index = pending->key_index;

		pending->owner = NULL;
		if (old_index != pid->index)
			gtx_ca_forget_unused(dsc, ctx, old_index);
	}
	return ret;
}

static int gtx_ca_pid(struct gtx_ca_file *ctx, const struct ca_pid *pid)
{
	return gtx_ca_assign(ctx, pid, false);
}

/* Called before accepting a TS or section feed, under the demux lock. */
int gtx_ca_prepare_feed(struct aml_dmx *dmx, int pid)
{
	struct aml_dvb *dvb = dmx->demux.priv;
	int b, i, ret;

	for (b = 0; b < DSC_DEV_COUNT; b++) {
		struct aml_dsc *dsc = &dvb->dsc[b];
		int pending = 0, available = 0;

		if (!dsc->ca_managed || dsc->dst != AM_TS_SRC_DMX0 + dmx->id)
			continue;
		if (pid == 0x2000) {
			for (i = 0; i < FILTER_COUNT; i++)
				pending += !!dsc->waiting[i].owner;
			for (i = 0; i < DSC_COUNT; i++)
				available += !dsc->channel[i].used;
			if (pending > available)
				return -ENOSPC;
		}
		for (i = 0; i < FILTER_COUNT; i++) {
			struct gtx_waiting_pid *w = &dsc->waiting[i];
			struct ca_pid request;

			if (!w->owner || (pid != 0x2000 && w->pid != pid))
				continue;
			request.pid = w->pid;
			request.index = w->key_index;
			ret = gtx_ca_assign(w->owner, &request, true);
			if (ret || pid != 0x2000)
				return ret;
		}
	}
	return 0;
}

static int gtx_ca_descr(struct gtx_ca_file *ctx, const struct ca_descr *descr)
{
	struct aml_dvb *dvb = ctx->ca->dvb;
	int b, i, ret = 0;
	bool found = false;

	if (descr->index >= DSC_COUNT || descr->parity > 1)
		return -EINVAL;
	if (!gtx_ca_hardware_input(ctx))
		return -EOPNOTSUPP;
	for (b = 0; b < DSC_DEV_COUNT; b++)
		for (i = 0; i < DSC_COUNT; i++)
			if (dvb->dsc[b].channel[i].owner == ctx &&
			    dvb->dsc[b].channel[i].key_index == descr->index)
				found = true;
	for (b = 0; !found && b < DSC_DEV_COUNT; b++)
		for (i = 0; i < FILTER_COUNT; i++)
			if (dvb->dsc[b].waiting[i].owner == ctx &&
			    dvb->dsc[b].waiting[i].key_index == descr->index)
				found = true;
	/* A waiting reservation is programmed when its first feed starts. */
	if (!found)
		return -ENOLINK;
	memcpy(ctx->keys[descr->index][descr->parity], descr->cw, 8);
	ctx->valid[descr->index] |= BIT(descr->parity);
	for (b = 0; b < DSC_DEV_COUNT; b++) {
		struct aml_dsc *dsc = &dvb->dsc[b];

		for (i = 0; i < DSC_COUNT; i++) {
			struct aml_dsc_channel *ch = &dsc->channel[i];

			if (ch->owner != ctx || ch->key_index != descr->index)
				continue;
			ret = gtx_ca_apply(ctx, ch, descr->index, descr->parity);
			if (ret)
				goto failed;
		}
	}
	return 0;

failed:
	for (b = 0; b < DSC_DEV_COUNT; b++)
		gtx_ca_remove_waiting(&dvb->dsc[b], ctx, -1, descr->index);
	/* Do not leave a partially updated group of elementary streams live. */
	for (b = 0; b < DSC_DEV_COUNT; b++) {
		for (i = 0; i < DSC_COUNT; i++) {
			struct aml_dsc_channel *ch = &dvb->dsc[b].channel[i];

			if (ch->owner == ctx && ch->key_index == descr->index)
				gtx_ca_drop_channel(ch);
		}
		gtx_ca_idle_bank(&dvb->dsc[b]);
	}
	return ret;
}

void gtx_ca_stop_feed(struct aml_dmx *dmx, struct dvb_demux_feed *feed)
{
	struct aml_dvb *dvb = dmx->demux.priv;
	int b, i, ret;

	if (feed->type == DMX_TYPE_SEC) {
		clear_bit(feed->index, &dmx->ca_sections);
		return;
	}
	if (feed->type != DMX_TYPE_TS ||
	    !test_and_clear_bit(feed->index, &dmx->ca_feeds))
		return;
	for (b = 0; b < DSC_DEV_COUNT; b++) {
		struct aml_dsc *dsc = &dvb->dsc[b];

		if (!dsc->ca_managed || dsc->source != AM_TS_SRC_DMX0 + dmx->id)
			continue;
		for (i = 0; i < DSC_COUNT; i++) {
			struct aml_dsc_channel *ch = &dsc->channel[i];

			if (ch->owner && (ch->pid == feed->pid || feed->pid == 0x2000) &&
			    !gtx_ca_pid_running(dmx, ch->pid))
				gtx_ca_drop_channel(ch);
		}
		ret = gtx_ca_idle_bank(dsc);
		if (ret)
			pr_warn_ratelimited("gtx-ca: demux=%d status=release-failed error=%d\n",
					    dmx->id, ret);
	}
}

void gtx_ca_clear_demux(struct aml_dmx *dmx)
{
	struct aml_dvb *dvb = dmx->demux.priv;
	int b, i;

	for (b = 0; b < DSC_DEV_COUNT; b++) {
		struct aml_dsc *dsc = &dvb->dsc[b];

		if (!dsc->ca_managed || dsc->source != AM_TS_SRC_DMX0 + dmx->id)
			continue;
		gtx_ca_remove_waiting(dsc, NULL, -1, -1);
		for (i = 0; i < DSC_COUNT; i++)
			if (dsc->channel[i].owner)
				gtx_ca_drop_channel(&dsc->channel[i]);
		gtx_ca_idle_bank(dsc);
	}
}
