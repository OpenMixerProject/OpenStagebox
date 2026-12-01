#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname "$0")/.." && pwd)
if [[ $# == 3 && $2 == --synth ]]; then
    exec bash "$root/synthesis/run.sh" "$1" "$3"
fi
if [[ $# -lt 1 || $# -gt 2 || ( $# == 2 && $2 != --prepared ) ]]; then
    echo "Usage: bash tests/run.sh /path/to/malarisch/AES67 [--prepared | --synth NEW_OUTPUT_DIR]" >&2
    exit 2
fi
rev=$(cat "$root/upstream.rev")
upstream=$(cd -- "$1" && pwd)
mac_dir=FPGA/FPGA_Ethernet
mac_rev=$(git -C "$upstream" ls-tree "$rev" "$mac_dir" | awk '{print $3}')
core_dir="$mac_dir/FPGA/ethernet_mac"
if [[ ! -e "$upstream/$mac_dir/.git" || ! -e "$upstream/$core_dir/.git" ]]; then
    echo "Initialize $mac_dir recursively at the pinned revision before running these tests." >&2
    exit 2
fi
core_rev=$(git -C "$upstream/$mac_dir" ls-tree "$mac_rev" FPGA/ethernet_mac | awk '{print $3}')
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
git -C "$upstream" archive "$rev" FPGA | tar -x -C "$scratch"
git -C "$upstream/$mac_dir" archive "$mac_rev" FPGA | tar -x -C "$scratch/$mac_dir"
git -C "$upstream/$core_dir" archive "$core_rev" | tar -x -C "$scratch/$core_dir"
cd "$scratch"
git apply "$root/upstream-audio.patch"
git apply "$root/upstream-synthesis.patch"
git apply "$root/upstream-mac.patch"
git apply "$root/upstream-ptp.patch"
ghdl -a --std=08 FPGA/ptp/wallclock_time.vhd "$root/tests/tb_s16_phc_rate.vhd"
ghdl -e --std=08 tb_s16_phc_rate
ghdl -r --std=08 tb_s16_phc_rate --assert-level=error

ghdl -a --std=08 "$root/rtl/s16_converter_tdm.vhd" "$root/tests/tb_s16_converter_tdm.vhd"
ghdl -e --std=08 tb_s16_converter_tdm
ghdl -r --std=08 tb_s16_converter_tdm --assert-level=error

ghdl -a --std=08 FPGA/packages/audioclks_pkg.vhd FPGA/ptp/wallclock_clk_div.vhd \
    FPGA/audio_tx/{tx_sample_buffer,tx_router,tx_transmitter,audio_tx_module}.vhd \
    FPGA/audio_rx/rx_ringbuffer.vhd "$root/rtl/s16_aes67_pcm.vhd" "$root/tests/tb_s16_aes67_pcm.vhd"
ghdl -e --std=08 tb_s16_aes67_pcm
ghdl -r --std=08 tb_s16_aes67_pcm --assert-level=error --ieee-asserts=disable-at-0

eth="$mac_dir/FPGA"
mac="$eth/ethernet_mac"
bench="$root/tests/tb_s16_aes67_top.vhd"
if [[ ${2:-} == --prepared ]]; then
    cp "$bench" .
    python3 "$root/synthesis/prepare.py"
    bench=tb_s16_aes67_top.vhd
fi
# The upstream Gowin IO file is plain registered VHDL; use it only as a simulation shim.
ghdl -i --std=08 "$mac"/{utility,ethernet_types,miim_types,miim_registers,miim,miim_control}.vhd \
    "$mac"/{crc,crc32,framing_common,framing,mii_gmii,reset_generator,ethernet,single_signal_synchronizer}.vhd \
    "$mac"/{gowin/mii_gmii_io,generic/single_signal_synchronizer_simple}.vhd \
    "$eth"/{eth_ram,ethernet_receive,reverse_mac}.vhd \
    FPGA/packages/*.vhd FPGA/ptp/*.vhd \
    FPGA/{aes67_top,ethernet_top,ethernet_timestamp_mii,ethernet_packet_aggregator,eth_tx_arbiter,clock_ppb_meter}.vhd \
    "$root/rtl/"{s16_rmii_port_a,s16_ethernet_bridge}.vhd "$root/../timing/s16_pcm_clock_gate.vhd" "$root/tests/s16_endpoint_profile.vhd" "$bench"
if [[ ${S16_BOARD:-0} == 1 || ${S16_BOARD:-0} == ptp || ${S16_BOARD:-0} == pll || ${S16_BOARD:-0} == preamp ]]; then
    if [[ ${2:-} == --prepared ]]; then
        echo "Use the unlowered PHC record for the board port regression." >&2
        exit 2
    fi
    ghdl -i --std=08 "$root/board-control/s16_board_control.vhd" \
        "$root/rtl/"{spi_tx,s16_converter_tdm,s16_sfd_time,s16_packet_wire,s16_p0aja_core,s16_p0aja_top}.vhd \
        "$root/tests/"{spartan_clock_models,tb_s16_p0aja}.vhd
    ghdl -m --std=08 -Werror=binding tb_s16_p0aja
    args=()
    if [[ ${S16_BOARD:-0} == ptp ]]; then
        args+=(-gpacket_test=true)
    elif [[ ${S16_BOARD:-0} == preamp ]]; then
        args+=(-gpreamp_test=true)
    elif [[ ${S16_BOARD:-0} == pll ]]; then
        args+=(-gpll_test=true)
    else
        make -C "$root/../controller" build/test-oca-routes
        "$root/../controller/build/test-oca-routes" > oca-routes.txt
    fi
    if [[ -n ${S16_BOARD_VCD:-} ]]; then args+=(--vcd="$S16_BOARD_VCD"); fi
    if ghdl -r --std=08 tb_s16_p0aja --assert-level=error --ieee-asserts=disable-at-0 "${args[@]+"${args[@]}"}" > smoke.log 2>&1; then
        awk '/^\.\..*numeric_std.*\(assertion warning\)/ { if (++n == 1) print; next }
             { print } END { if (n > 1) print n-1 " additional numeric_std warnings" }' smoke.log
    else
        tail -n 60 smoke.log >&2
        exit 1
    fi
    exit
fi
ghdl -m --std=08 -Werror=binding tb_s16_aes67_top
for scenario in ${S16_SCENARIOS:-hardware-rmii-ptp software-control hardware-control software-rmii software-rtp software-rmii-rtp software-rmii-bridge-rtp}; do
    mode=true
    rtp=false
    rmii=false
    ptp=false
    bridge=false
    if [[ $scenario == *-bridge-* ]]; then bridge=true; fi
    if [[ $scenario == hardware-* ]]; then mode=false; fi
    if [[ $scenario == *-rtp ]]; then rtp=true; fi
    if [[ $scenario == *-rmii* ]]; then rmii=true; fi
    if [[ $scenario == *-ptp ]]; then ptp=true; fi
    # Report repeated IEEE warnings without flooding a successful run. Keep
    # the tail of the unfiltered diagnostic when a bench assertion fails.
    args=(-gsoftware_ptp="$mode" -grtp_test="$rtp" -grmii_test="$rmii" -gptp_test="$ptp" -gbridge_test="$bridge" --assert-level=error --ieee-asserts=disable-at-0)
    if [[ ${TRACE_WARNINGS:-0} == 1 ]]; then
        ghdl -r --std=08 tb_s16_aes67_top "${args[@]}" --backtrace-severity=warning
        continue
    fi
    if ghdl -r --std=08 tb_s16_aes67_top "${args[@]}" > smoke.log 2>&1; then
        awk '/^\.\..*numeric_std.*\(assertion warning\)/ { if (++n == 1) print; next }
             { print } END { if (n > 1) print n-1 " additional numeric_std warnings" }' smoke.log
    else
        tail -n 60 smoke.log >&2
        exit 1
    fi
done
