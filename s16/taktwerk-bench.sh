#!/bin/bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
checkout=$repo/.amp/in/taktwerk
pin=8545f0cb3aba57ed7b870c73702a136708bcdf73

if [[ $# != 1 ]]; then
    echo "Usage: $0 --build | WIRED_INTERFACE (e.g. en3)" >&2
    exit 2
fi

if [[ $1 == --build ]]; then
    # Keep the upstream checkout and its build output local to this machine.
    exclude=$(git -C "$repo" rev-parse --path-format=absolute --git-path info/exclude)
    grep -qxF '/.amp/in/' "$exclude" 2>/dev/null || printf '\n/.amp/in/\n' >> "$exclude"
    if [[ ! -d "$checkout/.git" ]]; then
        git clone --no-checkout https://github.com/ruehljens-creator/taktwerk "$checkout"
        git -C "$checkout" checkout --detach "$pin"
    fi
fi

if [[ $(git -C "$checkout" rev-parse HEAD 2>/dev/null || true) != "$pin" ]]; then
    echo "Taktwerk checkout missing or not at $pin: $checkout" >&2
    echo "Use --build to set up a missing checkout." >&2
    exit 1
fi

cd "$checkout"
if [[ $1 == --build ]]; then
    exec cargo build --locked --release -p taktwerk-daemon --features cpal
fi

if [[ ! -x target/release/taktwerkd ]]; then
    echo "Build the daemon with --build first." >&2
    exit 1
fi

# Never send grandmaster announcements over a default route or Wi-Fi.
link=$(ifconfig "$1" 2>/dev/null || true)
if ! grep -q 'status: active' <<< "$link" || ! grep -Eq 'media: .*([0-9]+base|Ethernet)' <<< "$link"; then
    echo "$1 is not an active Ethernet link. Connect the isolated S16 bench first." >&2
    exit 1
fi
export TAKTWERK_IFACE=$(awk '$1 == "inet" { print $2; exit }' <<< "$link")
if [[ -z $TAKTWERK_IFACE ]]; then
    echo "$1 has no IPv4 address yet. Wait for DHCP/link-local or configure it in Network Settings." >&2
    exit 1
fi

export TAKTWERK_NAME=s16-bench TAKTWERK_CH=8 TAKTWERK_AUDIO=${TAKTWERK_AUDIO:-null}
export TAKTWERK_PTP_MASTER=1 TAKTWERK_PTP_SLAVE=0 TAKTWERK_PTP_DOMAIN=0 TAKTWERK_PTP_PROFILE=aes67
export TAKTWERK_HTTP=127.0.0.1:7788 TAKTWERK_NMOS=127.0.0.1:7789 TAKTWERK_RTSP=127.0.0.1:8554
export TAKTWERK_CONFIG=/dev/null TAKTWERK_GPSD=off
echo "Taktwerk on $1 ($TAKTWERK_IFACE), PTP domain 0; UI: http://127.0.0.1:7788/"
exec target/release/taktwerkd
