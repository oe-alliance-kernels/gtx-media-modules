/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef AML_GTX_PCR_H
#define AML_GTX_PCR_H

int gtx_pcr_clock_divider(void);
void gtx_pcr_select(int demux);
void gtx_pcr_release(int demux);

#endif
