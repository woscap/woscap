#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
target=${1:-root@192.168.1.166}
out=$(mktemp -d "$stage/jpeg-shared.XXXXXX")
receiver=
cleanup() {
  if [[ -n "$receiver" ]]; then
    kill "$receiver" 2>/dev/null || :
    wait "$receiver" 2>/dev/null || :
  fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
export STOP_PICCAP=1 CAPTURE=local ENCODER=software STREAM_SIZE=1920x1080 STREAM_FPS=60
export STREAM_PORT=15613 HDMI_AUDIO=0 PICCAP_VSYNC=${PICCAP_VSYNC:-off} PLAYBACK=none
export TVSTREAM_HDMI_INPUT=${TVSTREAM_HDMI_INPUT:-2}
export DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-12}
export JPEG_Q=${JPEG_Q:-65}
shift "$(( $# > 0 ))"
profiles=("$@")
if (( ${#profiles[@]} == 0 )); then profiles=(0:0 1:0 1:-5 0:-5); fi
echo "Benchmark logs in $out"
for profile in "${profiles[@]}"; do
  [[ "$profile" =~ ^[01234]:(0|-5)$ ]] || { echo "Invalid profile $profile" >&2; exit 2; }
  IFS=: read -r JPEG_OPT JPEG_NICE <<<"$profile"
  export JPEG_OPT JPEG_NICE
  name="opt${JPEG_OPT}-nice${JPEG_NICE}"
  python3 "$here/../direct-mjpeg/count-frames.py" "$STREAM_PORT" \
    --seconds "$((DIRECT_PREVIEW_SECONDS + 18))" > "$out/$name.receiver.log" &
  receiver=$!
  result=0
  timeout --foreground -k 3 "$((DIRECT_PREVIEW_SECONDS + 17))" \
    "$here/run.sh" "$target" > "$out/$name.sender.log" 2>&1 || result=$?
  wait "$receiver"
  receiver=
  grep -E 'Shared JPEG|Direct MJPEG received=|Adaptive JPEG|Huffman profile|Ring captured=' "$out/$name.sender.log" | tail -3 || :
  cat "$out/$name.receiver.log"
  if [[ "$result" != 0 ]] || ! grep -q 'Ring captured=' "$out/$name.sender.log" ||
     ! python3 -c 'import json, sys; sys.exit(not json.load(sys.stdin)["complete"])' < "$out/$name.receiver.log"; then
    tail -20 "$out/$name.sender.log" >&2
    exit 1
  fi
done
