#!/bin/sh
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
upstream=$(CDPATH='' cd -- "${1:?usage: sh test.sh /path/to/malarisch-AES67}" && pwd)
pin=37c9b95d1a5fb0045727e0a539bb85ab5d96691f
if [ "$(git -C "$upstream" rev-parse HEAD)" != "$pin" ] ||
   ! git -C "$upstream" diff --quiet HEAD -- FPGA; then
    echo "Expected unmodified malarisch/AES67 FPGA sources at $pin" >&2
    exit 1
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
fpga="$upstream/FPGA"
ptp="$fpga/ptp"
ghdl -a --std=08 \
    "$fpga/packages/audioclks_pkg.vhd" "$fpga/packages/wallclock_signals_pkg.vhd" \
    "$ptp/wallclock_vcxo_pkg.vhd" "$ptp/wallclock_clk_div.vhd" \
    "$ptp/wallclock_vcxo_pd.vhd" "$ptp/wallclock_vcxo_ctl.vhd" \
    "$ptp/wallclock_vcxo_pump.vhd" "$ptp/wallclock_vcxo_domain.vhd" \
    "$ptp/wallclock_extpll_mon.vhd" "$ptp/wallclock_vcxo.vhd" \
    "$ptp/average.vhd" "$ptp/wallclock_time.vhd" \
    "$ptp/wallclock_media_clock.vhd" "$ptp/wallclock_nco.vhd" \
    "$ptp/wallclock.vhd" "$ptp/wallclock_phasepull_tb.vhd" \
    "$here/s16_pcm_clock_gate.vhd" "$here/s16_pcm_clock_gate_tb.vhd"

for bench in wallclock_phasepull_tb s16_pcm_clock_gate_tb; do
    ghdl -e --std=08 "$bench"
    ghdl -r --std=08 "$bench" --assert-level=error --ieee-asserts=disable-at-0
done
