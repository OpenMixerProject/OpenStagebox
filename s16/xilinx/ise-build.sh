#!/usr/bin/env bash
# Offline ISE synthesis / implementation only. Never invokes bitgen or impact.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
firmware=$(cd "$here/../firmware" && pwd)
# ISE PartGen lists the physical FTG256 package under the name ft256.
part=xc3s1400a-ft256-4
action=${1:?usage: ise-build.sh prepare|synth|translate|map|par|trace BUILD ...}
build=${2:?provide build directory}
shift 2

if [[ $action == prepare ]]; then
    upstream=${1:?provide upstream repository}
    profile=${2:?provide full-analysis, preamp-only, clock-probe-only or rmii-only}
    [[ $# == 2 ]] || exit 2
    top=s16_p0aja_top
    rtl=("$firmware"/rtl/{s16_rmii_port_a,s16_ethernet_bridge,s16_aes67_pcm,s16_converter_tdm,s16_sfd_time,s16_packet_wire}.vhd
         "$firmware/rtl/spi_tx.vhd"
         "$firmware/board-control/s16_board_control.vhd" "$firmware/rtl/s16_p0aja_core.vhd"
         "$here/board-fit-spartan.vhd" "$firmware/rtl/$top.vhd")
    cards=false
    if [[ $profile == preamp-only || $profile == full-analysis ]]; then cards=true; fi
    generics=(-gENABLE_RMII_PADS=true -gENABLE_PREAMP_CARD_PADS=$cards)
    case "$profile" in
        full-analysis) generics+=(-gENABLE_CONVERTER_PADS=true -gENABLE_MCU_WIRE=true -gENABLE_UNDISCIPLINED_AUDIO=true -gENABLE_CS2000_PROBE=false) ;;
        preamp-only) generics+=(-gENABLE_CONVERTER_PADS=false -gENABLE_MCU_WIRE=true -gENABLE_UNDISCIPLINED_AUDIO=false -gENABLE_CS2000_PROBE=false) ;;
        clock-probe-only) generics+=(-gENABLE_CONVERTER_PADS=false -gENABLE_MCU_WIRE=true -gENABLE_UNDISCIPLINED_AUDIO=false -gENABLE_CS2000_PROBE=true) ;;
        rmii-only) generics+=(-gENABLE_CONVERTER_PADS=false -gENABLE_MCU_WIRE=false -gENABLE_UNDISCIPLINED_AUDIO=false -gENABLE_CS2000_PROBE=false) ;;
        *) echo 'Invalid profile' >&2; exit 2 ;;
    esac
    mkdir -- "$build"
    S16_EXPORT_ONLY=1 bash "$here/board-fit.sh" "$upstream" "$build/export" "$top" "${rtl[@]}" "${generics[@]}"
    cd "$build"
    rtl="export/source/rtl/$top.vhd"
    python3 -B "$here/ise-audit.py" inventory "$rtl" > ports.json
    python3 -B "$here/ise-audit.py" template "$rtl" > candidates.ucf.txt
    python3 -B "$here/ise-bind.py" export/design.v "$rtl" > bound.v
    if [[ $profile != full-analysis ]]; then
        python3 -B "$here/ise-audit.py" wrapper "$rtl" "$profile" >> bound.v
        top=p0aja_${profile//-/_}
    fi
    printf '%s\n' "$profile" > profile.txt
    printf 'verilog work "bound.v"\n' > sources.prj
    cat > synth.xst <<EOF
run
-ifn sources.prj
-ifmt mixed
-ofn design.ngc
-ofmt NGC
-p $part
-top $top
-opt_mode Speed
-opt_level 2
-keep_hierarchy Yes
-iobuf Yes
EOF
    inputs=(bound.v zeros_*.mem synth.xst sources.prj ports.json profile.txt export/generics.txt "$rtl")
    if [[ $profile == full-analysis ]]; then
        cp "$here/p0aja-full-analysis.xcf" .
        printf '%s\n' '-uc p0aja-full-analysis.xcf' '-cross_clock_analysis yes' >> synth.xst
        inputs+=(p0aja-full-analysis.xcf)
    fi
    shasum -a 256 "${inputs[@]}" > planned.sha256
    exit
fi

case "$action" in synth|translate|map|par|trace) ;; *) echo 'Unknown stage' >&2; exit 2 ;; esac
if [[ $action != synth ]]; then
    ucf=${1:?reviewed UCF required}
    review=${2:?review record required}
    [[ $ucf = /* ]] || ucf="$PWD/$ucf"
    [[ $review = /* ]] || review="$PWD/$review"
    [[ $# == 2 ]] || exit 2
else
    [[ $# == 0 ]] || exit 2
fi
cd "$build"
shasum -a 256 -c planned.sha256
tool=$action
case "$action" in synth) tool=xst ;; translate) tool=ngdbuild ;; trace) tool=trce ;; esac
if [[ $action != synth ]]; then
    [[ $(cat profile.txt) == rmii-only ]] || { echo "$(cat profile.txt) profile is synthesis-only" >&2; exit 2; }
    python3 -B "$here/ise-audit.py" gate export/source/rtl/s16_p0aja_top.vhd "$ucf" "$review" bound.v
    if [[ $action == translate ]]; then
        cp "$ucf" reviewed.ucf
    else
        cmp -s "$ucf" reviewed.ucf || { echo 'Re-run translate for changed UCF' >&2; exit 2; }
    fi
fi
command -v "$tool" >/dev/null || { echo "ISE 14.7 $tool not available on PATH" >&2; exit 127; }

case "$action" in
    synth)     artifact=design.ngc; args=(-ifn synth.xst -ofn synth.syr) ;;
    translate) artifact=design.ngd; test -s design.ngc; args=(-p "$part" -uc reviewed.ucf design.ngc design.ngd) ;;
    map)       artifact=mapped.ncd; test -s design.ngd; args=(-p "$part" -o mapped.ncd design.ngd design.pcf) ;;
    par)       artifact=routed.ncd; test -s mapped.ncd; test -s design.pcf; args=(-w mapped.ncd routed.ncd design.pcf) ;;
    trace)     artifact=timing.twr; test -s routed.ncd; test -s design.pcf; args=(-v 50 -u 100 -o timing.twr routed.ncd design.pcf) ;;
esac
[[ ! -e $artifact ]] || { echo "Use a new build directory rather than stale $artifact" >&2; exit 2; }
"$tool" "${args[@]}" > "$action.log" 2>&1
test -s "$artifact"
