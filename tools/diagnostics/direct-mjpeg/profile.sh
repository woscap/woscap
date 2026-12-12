#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
target=${1:-root@192.168.1.166}
out=$(mktemp -d "$stage/direct-profile.XXXXXX")
export STREAM_PORT=${STREAM_PORT:-15612}
export TVSTREAM_HDMI_INPUT=${TVSTREAM_HDMI_INPUT:-2}
export DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-22}
if [[ ! "$DIRECT_PREVIEW_SECONDS" =~ ^[1-9][0-9]{0,2}$ ]]; then
  echo "DIRECT_PREVIEW_SECONDS must be between 1 and 999." >&2
  exit 2
fi
export STOP_PICCAP=1 CAPTURE=local ENCODER=mjpeg STREAM_SIZE=1920x1080 STREAM_FPS=60
export HDMI_AUDIO=0 PICCAP_VSYNC=off LATEST_FRAME=0 MJPEG_QUALITY=${MJPEG_QUALITY:-50} PLAYBACK=none
echo "Profile logs in $out"
ssh_args=(-o BatchMode=yes -o ConnectTimeout=5)
marker=$(ssh "${ssh_args[@]}" "$target" 'date +%s')
python3 "$here/count-frames.py" "$STREAM_PORT" --seconds "$((DIRECT_PREVIEW_SECONDS + 10))" > "$out/receiver.log" &
receiver=$!
trap 'kill "$receiver" 2>/dev/null || :' EXIT
result=0
timeout --foreground -k 3 "$((DIRECT_PREVIEW_SECONDS + 15))" "$stage/test-direct.sh" "$target" > "$out/runner.log" 2>&1 || result=$?
wait "$receiver"
ssh "${ssh_args[@]}" "$target" 'cat /var/log/messages' |
  python3 -c '
import datetime, sys
marker = int(sys.argv[1])
for line in sys.stdin:
    if "Direct MJPEG" not in line and "timings - wait:" not in line:
        continue
    try:
        timestamp = datetime.datetime.fromisoformat(line.split()[0])
    except ValueError:
        continue
    if timestamp.timestamp() >= marker:
        print(line, end="")
' "$marker" > "$out/tv.log"
cat "$out/receiver.log"
tail -12 "$out/runner.log"
tail -6 "$out/tv.log"
exit "$result"
