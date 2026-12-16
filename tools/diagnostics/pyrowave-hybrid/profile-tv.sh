#!/usr/bin/env bash
# Time the installed 1440p sender on live HDMI, with UDP received on the PC.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd -P)
tv=${1:-}
fps=${2:-60}
first_level=${PYRO_FIRST_LEVEL:-haar}
dwt=${PYRO_DWT:-baseline}
compact_maps=${PYRO_COMPACT_MAPS:-0}
fine_diagonal=${PYRO_FINE_DIAGONAL:-1}
if (( $# < 1 || $# > 2 )) || [[ ! "$tv" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ || ! "$fps" =~ ^(30|60)$ ]]; then
    echo "Usage: tv.sh wavelet-profile TV_IP [30|60]" >&2
    exit 2
fi
if [[ ! "$first_level" =~ ^(53|haar)$ || ! "$dwt" =~ ^(baseline|raw|interior)$ ]] ||
   [[ "$first_level" == haar && "$dwt" != baseline ]]; then
    echo "Use PYRO_FIRST_LEVEL=53|haar and PYRO_DWT=baseline|raw|interior. Haar uses PYRO_DWT=baseline." >&2
    exit 2
fi
if [[ ! "$compact_maps" =~ ^[01]$ || ! "$fine_diagonal" =~ ^[01]$ ]]; then
    echo "Use 0 or 1 for PYRO_COMPACT_MAPS and PYRO_FINE_DIAGONAL." >&2
    exit 2
fi

# The diagnostic can still inspect and use the TV over SSH if this CLI is unpaired.
"$root/tools/dev/tv.sh" "$tv" status || :
mkdir -p "$root/build/pw-hybrid"
result=$(mktemp -d "$root/build/pw-hybrid/profile-$fps.XXXXXX")
port_file="$result/port"
python3 -u - "$port_file" >"$result/receive.log" 2>&1 <<'PY' &
import signal
import socket
import sys
from pathlib import Path

packets = 0
pictures = set()

def finish(*_):
    print(f"Received UDP packets={packets} pictures_seen={len(pictures)}")
    sys.exit(0)

signal.signal(signal.SIGTERM, finish)
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    sock.bind(("", 0))
    Path(sys.argv[1]).write_text(str(sock.getsockname()[1]))
    while True:
        payload = sock.recv(2048)
        if len(payload) >= 12:
            packets += 1
            pictures.add(int.from_bytes(payload[:4], "big"))
PY
receiver=$!
stop_receiver() {
    kill -TERM "$receiver" 2>/dev/null || :
    wait "$receiver" || :
}
trap stop_receiver EXIT
for attempt in {1..50}; do
    [[ -s "$port_file" ]] && break
    kill -0 "$receiver" 2>/dev/null || break
    sleep 0.1
done
if [[ ! -s "$port_file" ]]; then
    cat "$result/receive.log" >&2
    exit 1
fi
port=$(<"$port_file")

echo "Profiling 1440p$fps at 40 Mbps with first level $first_level and dispatch $dwt. Logs: $result"
ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" sh -s -- \
    "$fps" "$port" "$first_level" "$dwt" "$compact_maps" "$fine_diagonal" <<'REMOTE' 2>&1 | tee "$result/tv.log"
set -eu
fps=$1
port=$2
palm=/media/developer/apps/usr/palm
sender="$palm/applications/org.webosbrew.woscap/bin/pyro-1440p"
capture="$palm/services/org.webosbrew.woscap.service/woscapd"
module="${capture%/*}/capture-1440p.so"
lock=/var/lib/webosbrew/woscap/.capture-test.lock
recovery=/var/lib/webosbrew/woscap/.capture-recovery.lock
receiver=${SSH_CONNECTION%% *}
[ -x "$sender" ] && [ -x "$capture" ] && [ -r "$module" ] || {
    echo "Install the 1440p wavelet sender and capture module before profiling." >&2
    exit 1
}

workers=$(pidof woscap-worker || :)
if [ -n "$workers" ]; then
    echo "Stopping the active stream for the live profile."
    kill -TERM $workers
    for attempt in $(seq 1 20); do
        [ -z "$(pidof woscap-worker || :)" ] && [ ! -d "$lock" ] && break
        sleep 0.5
    done
fi
if [ -n "$(pidof woscap-worker || :)" ] || [ -d "$recovery" ] || ! mkdir "$lock"; then
    echo "TV capture is busy." >&2
    exit 1
fi
stage= sender_pid= capture_pid=
cleanup() {
    for pid in "$capture_pid" "$sender_pid"; do
        if [ -n "$pid" ]; then
            kill -TERM "$pid" 2>/dev/null || :
            wait "$pid" 2>/dev/null || :
        fi
    done
    [ -z "$stage" ] || rm -rf "$stage"
    rm -f "$lock/owner"
    rmdir "$lock"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
start=$(sed 's/^.*) //' "/proc/$$/stat" | awk '{print $20}')
printf '%s %s\n' "$$" "$start" > "$lock/owner"
[ ! -d "$recovery" ]
stage=$(mktemp -d /tmp/woscap-wavelet-profile.XXXXXX)
ring="$stage/ring"
: > "$ring"
timeout -k 3 25 env PYRO_PROFILE_DWT=1 PYRO_FIRST_LEVEL="$3" PYRO_DWT="$4" \
    PYRO_COMPACT_MAPS="$5" PYRO_FINE_DIAGONAL="$6" "$sender" "$ring" "frames://$receiver:$port" \
    "$fps" 40 3 ultrafast zerolatency 15 &
sender_pid=$!
timeout -k 3 27 "$capture" "$ring" "$fps" 1440p "$module" &
capture_pid=$!
wait "$sender_pid"
sender_pid=
REMOTE
stop_receiver
trap - EXIT
cat "$result/receive.log"
