/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host regression test. No hardware decryption is simulated or claimed. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <linux/dvb/ca.h>

typedef uint8_t u8;
typedef uint32_t u32;
#define __user
#define FILTER_COUNT 31
#define DMX_TYPE_SEC 1
#define DSC_COUNT 8
#define DSC_DEV_COUNT 2
#define DMX_DEV_COUNT 3
#define DSC_KEY_SIZE_MAX 16
#define DVBCSA_MODE 0
#define CIPLUS_MODE 1
#define CBC_MODE 0
#define ECB_MODE 1
#define IDSA_MODE 2
#define CA_DSC_IDSA 2
#define DMX_TYPE_TS 0
#define BIT(n) (1UL << (n))
#define set_bit(n, p) (*(p) |= BIT(n))
#define clear_bit(n, p) (*(p) &= ~BIT(n))
#define test_bit(n, p) (!!(*(p) & BIT(n)))
#define for_each_set_bit(i, p, n) for ((i) = 0; (i) < (n); (i)++) if (test_bit(i, p))
#define pr_info(...) ((void)0)
#define pr_inf(...) ((void)0)
#define pr_error(...) ((void)0)
#define pr_warn_ratelimited(...) ((void)0)
#define spin_lock_irqsave(lock, flags) ((void)(lock), (flags) = 0)
#define spin_unlock_irqrestore(lock, flags) ((void)(lock), (void)(flags))
#define memzero_explicit(p, n) memset((p), 0, (n))

enum aml_ts_source_t { AM_TS_SRC_HIU = 3, AM_TS_SRC_HIU1,
	AM_TS_SRC_DMX0 = 10, AM_TS_SRC_DMX1, AM_TS_SRC_DMX2 };
enum ca_cw_type { CA_CW_DVB_CSA_EVEN, CA_CW_DVB_CSA_ODD,
	CA_CW_AES_EVEN, CA_CW_AES_ODD, CA_CW_AES_EVEN_IV, CA_CW_AES_ODD_IV,
	CA_CW_DES_EVEN, CA_CW_DES_ODD, CA_CW_SM4_EVEN, CA_CW_SM4_ODD,
	CA_CW_SM4_EVEN_IV, CA_CW_SM4_ODD_IV };
struct ca_descr_ex { unsigned int index; enum ca_cw_type type; int mode;
	unsigned int flags; u8 cw[16]; };
struct ca_pid { unsigned int pid; int index; };
#define CA_SET_PID _IOW('o', 135, struct ca_pid)
#define CA_SET_DESCR_EX _IOW('o', 200, struct ca_descr_ex)
struct mutex { int unused; };
struct dvb_device { void *priv; };
struct file { void *private_data; };
#include "types.inc"
struct dvb_demux_feed { int pid, index, type; };
struct aml_dmx {
	int id, init, source, mem_fe;
	unsigned long ca_feeds, ca_sections;
	struct {
		void *priv;
		int feednum;
		struct dvb_demux_feed feed[31];
		struct { void *frontend; } dmx;
	} demux;
};
struct aml_dvb {
	struct aml_dsc dsc[DSC_DEV_COUNT];
	struct aml_dmx dmx[DMX_DEV_COUNT];
	struct gtx_ca_device ca[DMX_DEV_COUNT];
	int slock;
};

enum { STB_TOP_CONFIG, COMM_DESC_2_CTL, CIPLUS_CONFIG, FEC_INPUT_CONTROL };
#define DES_INPUT_SEL 8
#define ENABLE_DES_PL 7
#define ENABLE_DES_PL_CLK 15
#define FEC_CORE_SEL 15
#define CNTL_ENABLE 3
static u32 registers[4], fec[3];
static int fail_register = -1, fail_keys, csa_writes, ci_disables;
static int disable_dsc, ciplus_out_auto_mode = 1, ciplus_out_sel;
#define READ_MPEG_REG(r) (registers[r])
#define WRITE_MPEG_REG(r, v) do { if ((r) != fail_register) registers[r] = (v); } while (0)
#define DMX_READ_REG(d, r) ((void)(r), fec[d])
#define DMX_WRITE_REG(d, r, v) do { (void)(r); fec[d] = (v); } while (0)
static bool test_and_clear_bit(int n, unsigned long *p)
{
	bool old = test_bit(n, p);
	clear_bit(n, p);
	return old;
}
static int copy_from_user(void *dst, const void *src, size_t len)
{
	if (!src)
		return 1;
	memcpy(dst, src, len);
	return 0;
}
static int dsc_set_pid(struct aml_dsc_channel *ch, int pid)
{
	(void)ch;
	(void)pid;
	return 0;
}
static void dsc_release(void) {}
static void aml_ci_plus_disable(void)
{
	ci_disables++;
	registers[CIPLUS_CONFIG] = 0;
}
static int dsc_set_csa_key(struct aml_dsc_channel *ch, int flags,
			 enum ca_cw_type type, u8 *key)
{
	(void)ch; (void)flags; (void)type; (void)key;
	csa_writes++;
	return fail_keys ? -EIO : 0;
}
static int dsc_set_aes_des_sm4_key(struct aml_dsc_channel *ch, int flags,
				enum ca_cw_type type, u8 *key)
{
	(void)ch; (void)flags; (void)type; (void)key;
	registers[CIPLUS_CONFIG] = BIT(CNTL_ENABLE);
	return 0;
}
static void am_ci_plus_set_output(struct aml_dsc_channel *ch) { (void)ch; }
#include "sut.inc"

static struct aml_dvb dvb;
static struct gtx_ca_file live, recording, ci, third;
static void setup(void)
{
	int b, i;

	memset(&dvb, 0, sizeof(dvb));
	memset(registers, 0, sizeof(registers));
	memset(fec, 0, sizeof(fec));
	memset(&live, 0, sizeof(live));
	memset(&recording, 0, sizeof(recording));
	memset(&ci, 0, sizeof(ci));
	memset(&third, 0, sizeof(third));
	fail_register = -1;
	fail_keys = csa_writes = ci_disables = disable_dsc = 0;
	for (b = 0; b < DSC_DEV_COUNT; b++) {
		struct aml_dsc *dsc = &dvb.dsc[b];
		dsc->id = b; dsc->dvb = &dvb; dsc->source = dsc->dst = -1;
		for (i = 0; i < DSC_COUNT; i++) {
			dsc->channel[i].id = i;
			dsc->channel[i].dsc = dsc;
		}
	}
	for (i = 0; i < DMX_DEV_COUNT; i++) {
		dvb.ca[i].dvb = &dvb; dvb.ca[i].demux = i;
		dvb.dmx[i].id = i; dvb.dmx[i].init = 1;
		dvb.dmx[i].demux.priv = &dvb; dvb.dmx[i].demux.feednum = 31;
	}
	live.ca = &dvb.ca[0]; recording.ca = &dvb.ca[1];
	ci.ca = &dvb.ca[0]; third.ca = &dvb.ca[2];
}
static int pid(struct gtx_ca_file *ctx, int p, int index)
{
	struct ca_pid request = { .pid = p, .index = index };
	struct file file = { .private_data = ctx };
	return dvb_dsc_do_ioctl(&file, CA_SET_PID, &request);
}
static int key(struct gtx_ca_file *ctx, int index, int parity)
{
	struct ca_descr request = { .index = index, .parity = parity };
	struct file file = { .private_data = ctx };
	/* Generated test bytes; no broadcast or card material. */
	for (unsigned int i = 0; i < sizeof(request.cw); i++)
		request.cw[i] = (u8)(i * 17 + parity);
	return dvb_dsc_do_ioctl(&file, CA_SET_DESCR, &request);
}
static void feed(int d, int n, int p)
{
	dvb.dmx[d].demux.feed[n] = (struct dvb_demux_feed) {
		.pid = p, .index = n, .type = DMX_TYPE_TS };
	set_bit(n, &dvb.dmx[d].ca_feeds);
}
static void stop(int d, int n)
{
	gtx_ca_stop_feed(&dvb.dmx[d], &dvb.dmx[d].demux.feed[n]);
}
static int used(int b)
{
	int count = 0;
	for (int i = 0; i < DSC_COUNT; i++)
		count += dvb.dsc[b].channel[i].used != 0;
	return count;
}

int main(void)
{
	setup();
	assert(key(&live, 0, 0) == -ENOLINK);
	assert(pid(&live, 256, 0) == 0);
	assert(pid(&live, 257, 0) == 0);
	assert(used(1) == 2 && dvb.dsc[1].source == AM_TS_SRC_DMX0);
	assert(key(&live, 0, 0) == 0 && key(&live, 0, 1) == 0);
	assert(!memcmp(dvb.dsc[1].channel[0].even, dvb.dsc[1].channel[1].even, 16));
	assert(!memcmp(dvb.dsc[1].channel[0].odd, dvb.dsc[1].channel[1].odd, 16));
	assert(pid(&live, 258, 0) == 0);
	assert(!memcmp(dvb.dsc[1].channel[0].even, dvb.dsc[1].channel[2].even, 16));
	assert(pid(&live, 258, 1) == 0 && used(1) == 3);
	assert(key(&live, 1, 0) == 0 && live.valid[0] == 3);
	assert(pid(&live, 258, 0) == 0 && live.valid[1] == 0);
	assert(pid(&live, 256, -1) == 0 && used(1) == 2);
	assert(live.valid[0] == 3);
	assert(pid(&live, 0x1fff, 0) == 0 && used(1) == 0 && live.valid[0] == 0);
	assert(dvb.dsc[1].source == (enum aml_ts_source_t)-1);
	puts("PASS shared key index, distinct audio/video PIDs, parity replay, PID/index removal");

	setup();
	assert(pid(&live, 100, 0) == 0 && pid(&recording, 200, 0) == 0);
	assert(dvb.dsc[1].source == AM_TS_SRC_DMX0 && dvb.dsc[0].source == AM_TS_SRC_DMX1);
	assert(pid(&third, 300, 0) == -EBUSY);
	assert(gtx_ca_reset(&live) == 0 && used(0) == 1);
	assert(pid(&third, 300, 0) == 0 && dvb.dsc[1].source == AM_TS_SRC_DMX2);
	gtx_ca_clear_demux(&dvb.dmx[2]);
	assert(used(1) == 0 && used(0) == 1);
	puts("PASS both tuner demuxes, ca2, exhausted banks, isolated reset/source cleanup");

	setup();
	recording.ca = live.ca;
	assert(pid(&live, 100, 0) == 0 && pid(&recording, 200, 0) == 0);
	assert(pid(&recording, 100, 0) == -EBUSY);
	feed(0, 0, 100); feed(0, 1, 100); feed(0, 2, 200);
	stop(0, 0);
	assert(used(1) == 2);
	stop(0, 1);
	assert(used(1) == 1 && gtx_ca_has_channels(&recording));
	assert(gtx_ca_reset(&live) == 0 && used(1) == 1);
	stop(0, 2);
	assert(used(1) == 0 && !dvb.dsc[1].ca_managed);
	puts("PASS same-demux recording survives live stop/close, last-feed cleanup");

	setup();
	assert(pid(&live, 100, 0) == 0);
	feed(0, 0, 100); feed(0, 1, 0x2000);
	stop(0, 0); assert(used(1) == 1);
	stop(0, 1); assert(used(1) == 0);
	puts("PASS full-transport recording retains PID until its own stop");

	setup();
	for (int i = 0; i < DSC_COUNT; i++)
		assert(pid(&live, 100 + i, 0) == 0);
	assert(pid(&live, 999, 0) == -ENOSPC && used(1) == DSC_COUNT);
	assert(pid(&live, 100, 0) == 0);
	assert(key(&live, 8, 0) == -EINVAL && key(&live, 0, 2) == -EINVAL);
	assert(pid(&live, 8192, 0) == -EINVAL && pid(&live, 100, -2) == -EINVAL);
	puts("PASS capacity, idempotence, invalid PID/index/parity");
	/* Each programme announces seven ES, but a PVR consumes only four. */
	setup();
	recording.ca = live.ca;
	for (int i = 0; i < 4; i++) {
		feed(0, i, 100 + i);
		feed(0, 4 + i, 200 + i);
	}
	for (int i = 0; i < 7; i++)
		assert(pid(&live, 100 + i, 0) == 0);
	assert(key(&live, 0, 0) == 0);
	for (int i = 0; i < 7; i++)
		assert(pid(&recording, 200 + i, 0) == 0);
	assert(key(&recording, 0, 0) == 0 && used(1) == 8);
	for (int i = 0; i < 8; i++) {
		int p = dvb.dsc[1].channel[i].pid;
		assert((p >= 100 && p < 104) || (p >= 200 && p < 204));
	}
	assert(gtx_ca_prepare_feed(&dvb.dmx[0], 105) == -ENOSPC);
	assert(gtx_ca_prepare_feed(&dvb.dmx[0], 0x2000) == -ENOSPC);
	assert(pid(&recording, 105, 0) == -EBUSY);
	stop(0, 0);
	assert(gtx_ca_prepare_feed(&dvb.dmx[0], 105) == 0);
	feed(0, 0, 105);
	assert(used(1) == 8 && live.valid[0]);
	assert(pid(&live, 106, -1) == 0);
	assert(gtx_ca_reset(&recording) == 0 && used(1) == 4);
	assert(gtx_ca_reset(&live) == 0 && !dvb.dsc[1].ca_managed);
	puts("PASS two multi-stream PMTs, active audio/video, waiting ownership, wildcard capacity and close");

	setup();
	feed(0, 0, 100);
	for (int i = 0; i < 8; i++)
		assert(pid(&live, 100 + i, 0) == 0);
	assert(pid(&live, 301, 1) == 0);
	assert(key(&live, 1, 0) == 0 && live.valid[1]);
	assert(gtx_ca_prepare_feed(&dvb.dmx[0], 301) == 0);
	dvb.dmx[0].demux.feed[4] = (struct dvb_demux_feed) { .pid = 301, .index = 4, .type = DMX_TYPE_SEC };
	set_bit(4, &dvb.dmx[0].ca_sections);
	assert(gtx_ca_pid_running(&dvb.dmx[0], 301));
	assert(pid(&live, 302, 1) == 0);
	assert(gtx_ca_prepare_feed(&dvb.dmx[0], 302) == 0);
	assert(gtx_ca_pid_running(&dvb.dmx[0], 301));
	stop(0, 4);
	assert(!gtx_ca_pid_running(&dvb.dmx[0], 301));
	assert(pid(&live, 0x1fff, 1) == 0 && !live.valid[1]);
	gtx_ca_clear_demux(&dvb.dmx[0]);
	assert(!gtx_ca_has_channels(&live) && !dvb.dsc[1].ca_managed);
	puts("PASS pending group lifecycle, section feed protection and demux source cleanup");


	setup();
	dvb.dmx[2].source = -1;
	assert(pid(&third, 100, 0) == -EOPNOTSUPP);
	dvb.dmx[2].source = 0;
	dvb.dmx[2].demux.dmx.frontend = &dvb.dmx[2].mem_fe;
	assert(pid(&third, 100, 0) == -EOPNOTSUPP && key(&third, 0, 0) == -EOPNOTSUPP);
	disable_dsc = 1;
	assert(pid(&live, 100, 0) == -EOPNOTSUPP && used(1) == 0);
	disable_dsc = 0; fail_register = COMM_DESC_2_CTL;
	assert(pid(&live, 100, 0) == -EIO && used(1) == 0 && !dvb.dsc[1].ca_managed);
	assert(fec[0] == 0);
	fail_register = -1; fail_keys = 1;
	assert(pid(&live, 100, 0) == -EIO && used(1) == 0 && !dvb.dsc[1].ca_managed);
	fail_keys = 0;
	assert(pid(&live, 100, 0) == 0 && pid(&live, 101, 0) == 0);
	fail_keys = 1;
	assert(key(&live, 0, 0) == -EIO && used(1) == 0);
	puts("PASS software DVR rejection, disabled engine, routing/key failure rollback");

	setup();
	assert(pid(&ci, 300, 0xa0) == 0);
	registers[CIPLUS_CONFIG] = BIT(CNTL_ENABLE);
	assert(pid(&recording, 200, 0) == 0 && key(&recording, 0, 0) == 0);
	assert(ci_disables == 0 && registers[CIPLUS_CONFIG] == BIT(CNTL_ENABLE));
	assert(pid(&live, 100, 0) == -EBUSY);
	assert(gtx_ca_reset(&live) == 0 && used(0) == 1 && used(1) == 1);
	assert(gtx_ca_reset(&recording) == 0 && used(0) == 1);
	assert(ci_disables == 0 && dvb.dsc[0].ci_owner == &ci);
	assert(pid(&ci, 300, 0x80) == 0 && used(0) == 0);
	assert(gtx_ca_reset(&ci) == 0 && !dvb.dsc[0].ci_owner);
	puts("PASS CI+ ABI and ownership, CSA bank 1 preserves active CI+, independent close");

	setup();
	ci.ca = &dvb.ca[1];
	assert(pid(&live, 100, 0) == 0);
	assert(pid(&ci, 300, 0xa0) == 0);
	assert(dvb.dsc[0].dst == AM_TS_SRC_DMX1 && dvb.dsc[1].dst == AM_TS_SRC_DMX0);
	assert(pid(&recording, 301, 0xa0) == -EBUSY);
	assert(pid(&recording, 302, 0) == -EBUSY);
	assert(gtx_ca_reset(&ci) == 0 && used(1) == 1);

	assert(pid(&recording, 201, 0) == 0);
	assert(pid(&ci, 300, 0xa0) == -EBUSY);
	assert(!dvb.dsc[0].ci_owner && used(1) == 1 && used(0) == 1);
	assert(gtx_ca_reset(&recording) == 0);
	dvb.dmx[1].demux.dmx.frontend = &dvb.dmx[1].mem_fe;
	assert(pid(&ci, 300, 0xa0) == -EOPNOTSUPP && !dvb.dsc[0].ci_owner);
	puts("PASS CAM on demux1 alongside demux0, owner isolation and memory input rejection");

	setup();
	assert(pid(&ci, 0x1fff, 0xa0) == -EINVAL && !dvb.dsc[0].ci_owner);
	assert(pid(&recording, 200, 0) == 0);
	assert(pid(&ci, 300, 0xa0) == 0 && used(1) == 1);
	assert(gtx_ca_reset(&ci) == 0 && used(1) == 1);
	puts("PASS invalid CI request releases claim; CI stop preserves CSA recording");

	setup();
	dvb.dsc[1].source = dvb.dsc[1].dst = AM_TS_SRC_DMX0;
	assert(pid(&live, 100, 0) == -EBUSY && used(1) == 0);
	setup();
	assert(pid(&recording, 100, 0) == 0);
	fail_register = STB_TOP_CONFIG;
	assert(pid(&live, 200, 0) == -EIO && used(0) == 0 && used(1) == 1);
	fail_register = -1;
	assert(pid(&live, 200, 0) == 0);
	assert(gtx_ca_reset(&live) == 0 && used(1) == 1);
	puts("PASS manual route ownership, bank-0 rollback, key-index reassignment");
	return 0;
}
