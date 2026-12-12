#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
target=${1:-root@192.168.1.166}
out=$(mktemp -d "$stage/kvazaar-live.XXXXXX")
runner=$(mktemp "$stage/test-kvazaar.XXXXXX")
receiver=
cleanup() {
  if [[ -n "$receiver" ]]; then
    kill "$receiver" 2>/dev/null || :
    wait "$receiver" 2>/dev/null || :
  fi
  rm -f -- "$runner"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

sed 's/x264-shared/kvazaar-shared/g' "$stage/test-x264-shared.sh" > "$runner"
export STOP_PICCAP=1 CAPTURE=local ENCODER=software STREAM_SIZE=1920x1080
export STREAM_PORT=15611 HDMI_AUDIO=0 PICCAP_VSYNC=off PLAYBACK=none DIRECT_PREVIEW_SECONDS=12
export X264_THREADS=4 X264_PRESET=ultrafast X264_TUNE=default
if (( $# < 2 )); then set -- "$target" 30 60; fi
echo "Benchmark logs at $out"
for STREAM_FPS in "${@:2}"; do
  case "$STREAM_FPS" in
    30) X264_MBPS=8 ;;
    60) X264_MBPS=12 ;;
    *) echo "Expected 30 or 60 fps" >&2; exit 2 ;;
  esac
  export STREAM_FPS X264_MBPS
  timeout -k 2 24 ffmpeg -hide_banner -nostdin -loglevel info -stats_period 2 -progress pipe:1 \
    -probesize 262144 -analyzeduration 1000000 -f mpegts \
    -i "udp://0.0.0.0:$STREAM_PORT?fifo_size=4096&overrun_nonfatal=1" -an -f null - \
    >"$out/$STREAM_FPS.receiver.log" 2>&1 &
  receiver=$!
  result=0
  timeout --foreground -k 3 32 bash "$runner" "$target" >"$out/$STREAM_FPS.sender.log" 2>&1 || result=$?
  kill "$receiver" 2>/dev/null || :
  wait "$receiver" 2>/dev/null || :
  receiver=
  tail -15 "$out/$STREAM_FPS.sender.log"
  grep -E 'Video: hevc|^frame=' "$out/$STREAM_FPS.receiver.log" | tail -6 || :
  if [[ "$result" != 0 ]] || ! grep -q 'Shared Kvazaar: captured=' "$out/$STREAM_FPS.sender.log" ||
     ! grep -q 'Video: hevc' "$out/$STREAM_FPS.receiver.log"; then
    exit 1
  fi
done
