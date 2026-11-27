#!/bin/sh
# Compile the patched production helpers against register/DVB test doubles.
set -eu
src=$(realpath "$1")/drivers/stream_input/parser/hw_demux
testdir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT HUP INT TERM
extract() {
    awk -v name="$2" '$0 ~ "^(static )?(int|void|bool) " name "[[:space:]]*\\(" { copy=1 }
        copy { print } copy && /^}/ { copy=0; print "" }' "$1"
}
sed -n '/^struct gtx_ca_file;$/,/^struct aml_smallsec {$/p' "$src/aml_dvb.h" | sed '$d' > "$out/types.inc"
{
    extract "$src/aml_dmx.c" dsc_set_key
    extract "$src/aml_dvb.c" dsc_channel_alloc
    extract "$src/aml_dvb.c" dsc_channel_free
    extract "$src/aml_dvb.c" dsc_reset
    extract "$src/aml_dvb.c" get_dsc_key_work_mode
    extract "$src/aml_dvb.c" dsc_ciplus_switch_check
    extract "$src/aml_dvb.c" dsc_set_cw
    extract "$src/aml_dmx.c" set_fec_core_sel
    extract "$src/aml_dmx.c" gtx_dsc_route_locked
    cat "$src/gtx_dvbapi.h"
    sed -n '/^struct gtx_ca_data {$/,/^static int gtx_ci_apply(/p' "$src/aml_dvb.c" | sed '$d'
    extract "$src/aml_dvb.c" gtx_ci_apply
    extract "$src/aml_dvb.c" gtx_ci_material
    extract "$src/aml_dvb.c" gtx_ci_pid
    extract "$src/aml_dvb.c" dvb_dsc_do_ioctl
} > "$out/sut.inc"
cc=${CC:-cc}
"$cc" -std=gnu11 -Wall -Wextra -Werror -Wno-sign-compare -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$out" "$testdir/dvbapi-test.c" -o "$out/dvbapi-test"
"$out/dvbapi-test"
