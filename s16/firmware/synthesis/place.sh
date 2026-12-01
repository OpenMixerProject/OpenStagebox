#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$(cd "${1:?usage: bash synthesis/place.sh OUTPUT_DIR}" && pwd)
failed=0
for mode in software-ptp hardware-ptp; do
    echo "Placing $mode out of context"
    # Retain failing Fmax as evidence, not as timing closure. No IO pads,
    # physical pin constraints, global clock routing, or bitstream requested.
    if ! nextpnr-ecp5 --25k --package CABGA381 --speed 8 --out-of-context \
        --seed 1 --sdc "$here/ooc.sdc" --freq 100 --timing-allow-fail \
        --json "$out/$mode.json" --report "$out/$mode.pnr.json" \
        > "$out/$mode.pnr.log" 2>&1; then
        tail -n 20 "$out/$mode.pnr.log" >&2
        failed=1
    else
        grep -E 'Max frequency|Program finished' "$out/$mode.pnr.log" | tail -n 10
    fi
done
exit "$failed"
