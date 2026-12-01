#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
upstream=$(cd "${1:?usage: bash synthesis/run.sh UPSTREAM NEW_OUTPUT_DIR}" && pwd)
mkdir -- "${2:?provide a new output directory}"
out=$(cd "$2" && pwd)
rev=$(cat "$root/upstream.rev")
mac_dir=FPGA/FPGA_Ethernet
core_dir="$mac_dir/FPGA/ethernet_mac"
mac_rev=$(git -C "$upstream" ls-tree "$rev" "$mac_dir" | awk '{print $3}')
core_rev=$(git -C "$upstream/$mac_dir" ls-tree "$mac_rev" FPGA/ethernet_mac | awk '{print $3}')
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
git -C "$upstream" archive "$rev" FPGA | tar -x -C "$scratch"
git -C "$upstream/$mac_dir" archive "$mac_rev" FPGA | tar -x -C "$scratch/$mac_dir"
git -C "$upstream/$core_dir" archive "$core_rev" | tar -x -C "$scratch/$core_dir"
cd "$scratch"
for patch in audio synthesis mac ptp; do
    git apply "$root/upstream-$patch.patch"
done
cp "$root/tests/tb_s16_aes67_top.vhd" .
python3 "$root/synthesis/prepare.py"

eth="$mac_dir/FPGA"
mac="$eth/ethernet_mac"
ghdl -i --std=08 "$mac"/{utility,ethernet_types,miim_types,miim_registers,miim,miim_control}.vhd \
    "$mac"/{crc,crc32,framing_common,framing,mii_gmii,reset_generator,ethernet,single_signal_synchronizer}.vhd \
    "$mac"/{gowin/mii_gmii_io,generic/single_signal_synchronizer_simple}.vhd \
    "$eth"/{eth_ram,ethernet_receive,reverse_mac}.vhd \
    FPGA/packages/*.vhd FPGA/ptp/*.vhd FPGA/audio_{tx,rx}/*.vhd \
    FPGA/{aes67_top,ethernet_top,ethernet_timestamp_mii,ethernet_packet_aggregator,eth_tx_arbiter,clock_ppb_meter}.vhd \
    "$root/rtl/"{s16_aes67_pcm,s16_rmii_port_a,s16_ethernet_bridge}.vhd "$root/../timing/s16_pcm_clock_gate.vhd" "$root/tests/s16_endpoint_profile.vhd" tb_s16_aes67_top.vhd
failed=0
bench_ready=0
if ghdl -m --std=08 -Werror=binding tb_s16_aes67_top > "$out/bench.log" 2>&1; then
    bench_ready=1
else
    cat "$out/bench.log" >&2
    failed=1
    ghdl -m --std=08 -Werror=binding aes67_top
fi
for mode in true false; do
    name=hardware-ptp
    [[ $mode == false ]] || name=software-ptp
    echo "Checking $name"
    if [[ $bench_ready == 1 ]] && ! ghdl -r --std=08 tb_s16_aes67_top -gsoftware_ptp="$mode" --assert-level=error \
        --ieee-asserts=disable-at-0 > "$out/$name.sim.log" 2>&1; then
        tail -n 20 "$out/$name.sim.log" >&2
        failed=1
    fi
    if ! ghdl --synth --std=08 --no-formal --out=verilog -gsoftware_ptp="$mode" \
        aes67_top > "$out/$name.v" 2> "$out/$name.ghdl.log"; then
        tail -n 40 "$out/$name.ghdl.log" >&2
        failed=1
        continue
    fi
    if ! (cd "$out" && yosys -Q -T -p "read_verilog -noautowire $name.v; synth_ecp5 -noiopad -top aes67_top -json $name.json; check -assert; stat") \
        > "$out/$name.yosys.log" 2>&1; then
        tail -n 40 "$out/$name.yosys.log" >&2
        failed=1
    fi
done
exit "$failed"
