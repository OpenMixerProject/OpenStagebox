#!/usr/bin/env bash
# Map the real board logic with physical pads and vendor clocking out of scope.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
firmware=$(cd "$here/../firmware" && pwd)
upstream=$(cd "${1:?usage: bash board-fit.sh UPSTREAM NEW_OUTPUT TOP LOCAL_SOURCE.vhd ... [-gNAME=VALUE]}" && pwd)
mkdir -- "${2:?provide a new output directory}"
out=$(cd "$2" && pwd)
top=${3:?provide a VHDL top}
[[ $top =~ ^[a-zA-Z][a-zA-Z0-9_]*$ ]] || exit 2
shift 3

stage="$out/source"
mkdir "$stage" "$stage/rtl"
rev=$(cat "$firmware/upstream.rev")
mac_dir=FPGA/FPGA_Ethernet
core_dir="$mac_dir/FPGA/ethernet_mac"
mac_rev=$(git -C "$upstream" ls-tree "$rev" "$mac_dir" | awk '{print $3}')
core_rev=$(git -C "$upstream/$mac_dir" ls-tree "$mac_rev" FPGA/ethernet_mac | awk '{print $3}')
printf '%s\n' "$rev" "$mac_rev" "$core_rev" > "$out/upstream-revisions.txt"
git -C "$upstream" archive "$rev" FPGA | tar -x -C "$stage"
git -C "$upstream/$mac_dir" archive "$mac_rev" FPGA | tar -x -C "$stage/$mac_dir"
git -C "$upstream/$core_dir" archive "$core_rev" | tar -x -C "$stage/$core_dir"

declare -a local_sources=() generics=()
for arg in "$@"; do
    case $arg in
        -g*) generics+=("$arg") ;;
        *.vhd)
            dest="rtl/$(basename "$arg")"
            test ! -e "$stage/$dest"
            cp "$arg" "$stage/$dest"
            local_sources+=("$dest")
            ;;
        *) echo "Unexpected argument: $arg" >&2; exit 2 ;;
    esac
done
for file in upstream-{audio,synthesis,mac,ptp}.patch tests/{tb_s16_aes67_top,s16_endpoint_profile}.vhd synthesis/prepare.py; do
    cp "$firmware/$file" "$stage/"
done

cd "$stage"
export LC_ALL=C
find rtl -type f | sort | while IFS= read -r source; do shasum -a 256 "$source"; done > "$out/local-inputs.sha256"
shasum -a 256 ./*.patch ./*.vhd prepare.py >> "$out/local-inputs.sha256"
for patch in audio synthesis mac ptp; do git apply "upstream-$patch.patch"; done

# Reuse the upstream snapshot lowering; adapt the same PHC association in the
# board core without editing firmware sources or duplicating the record layout.
python3 -B - <<'PY'
from pathlib import Path
from runpy import run_path

prep = run_path('prepare.py')
# Two streams may enqueue on one edge. As with fifo_stream, reset the
# four timestamp slots so GHDL exports registers, not an impossible
# two-write-port distributed RAM. Read and write pointers reset to empty.
prep['change']('FPGA/audio_tx/tx_router.vhd', (("fifo_stream <= (others => (others => '0'));",
    "fifo_stream <= (others => (others => '0'));\n            fifo_time <= (others => (others => '0'));"),))
core = Path('rtl/s16_p0aja_core.vhd')
if core.exists():
    original = 'wallclock_signals => wallclock'
    lowered = prep['bindings']('wallclock.')
    if lowered not in core.read_text():
        prep['change'](core, ((original, lowered),))
PY

eth="$mac_dir/FPGA"
mac="$eth/ethernet_mac"
sources=("$mac"/{utility,ethernet_types,miim_types,miim_registers,miim,miim_control}.vhd
         "$mac"/{crc,crc32,framing_common,framing,mii_gmii,reset_generator,ethernet,single_signal_synchronizer}.vhd
         "$mac"/{gowin/mii_gmii_io,generic/single_signal_synchronizer_simple}.vhd
         "$eth"/{eth_ram,ethernet_receive,reverse_mac}.vhd
         FPGA/packages/*.vhd FPGA/ptp/*.vhd FPGA/audio_{tx,rx}/*.vhd
         FPGA/{aes67_top,ethernet_top,ethernet_timestamp_mii,ethernet_packet_aggregator,eth_tx_arbiter,clock_ppb_meter}.vhd
         s16_endpoint_profile.vhd "${local_sources[@]}")
shasum -a 256 "${sources[@]}" > "$out/analyzed-inputs.sha256"
printf '%s\n' "${generics[@]+"${generics[@]}"}" > "$out/generics.txt"
ghdl --version > "$out/tools.txt"
ghdl -i --std=08 "${sources[@]}" > "$out/import.log" 2>&1
ghdl -m --std=08 -Werror=binding "$top" > "$out/elaborate.log" 2>&1
ghdl --synth --std=08 --no-formal --out=verilog ${generics[@]+"${generics[@]}"} "$top" > "$out/design.v" 2> "$out/synth.log"
[[ ${S16_EXPORT_ONLY:-0} != 1 ]] || exit 0
yosys -V >> "$out/tools.txt"

cd "$out"
flags='-family xc3sa -ise -noclkbuf -nowidelut -flatten'
setup=''
if [[ $top == s16_p0aja_top ]]; then
    # Tri-state output enables require logical IO primitives even without pins.
    # Treat only the three named vendor declarations as opaque, never board RTL.
    setup='blackbox dcm_sp_Bstub* bufg_Bstub oddr2_Bstub;'
else
    flags+=' -noiopad'
fi
printf '%s\n' "$flags" > flags.txt
yosys -Q -T -p "read_verilog -noautowire design.v; $setup hierarchy -check -top $top; tee -o elaborated.stat.json stat -json -top $top; synth_xilinx $flags -top $top; delete t:\$scopeinfo; check -assert; tee -o mapped.stat.json stat -json -top $top; write_json mapped.json" > mapped.log 2>&1
python3 -B "$here/board-fit-summary.py" "$top" > fit.json
