/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef AML_GTX_PCR_H
#define AML_GTX_PCR_H

#include <linux/types.h>

int gtx_pcr_clock_divider(void);
void gtx_pcr_select(int demux);
void gtx_pcr_file_start(int demux);
void gtx_pcr_file_stop(int demux);
void gtx_pcr_file_update(int demux, u32 pcr, bool discontinuity);
bool gtx_pcr_file_search(int demux);
void gtx_pcr_file_live(int demux, int live);
int gtx_pcr_file_set(int demux, u32 pcr);
void gtx_pcr_release(int demux);

#endif
