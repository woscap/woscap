#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
target=${1:-root@192.168.1.166}
out=$(mktemp -d "$stage/x264-live.XXXXXX")
echo "Benchmark logs: $out"
port=15610
runner=./test-x264.sh
case "${X264_HANDOFF:-tcp}" in
  tcp) ;;
  shared) runner=./test-x264-shared.sh; export DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-15} ;;
  *) echo "X264_HANDOFF must be tcp or shared." >&2; exit 2 ;;
esac
receiver=
custom_runner=
cleanup() {
  if [[ -n "$receiver" ]]; then
    kill "$receiver" 2>/dev/null || :
    wait "$receiver" 2>/dev/null || :
  fi
}
trap 'cleanup; if [[ -n "$custom_runner" ]]; then rm -f -- "$custom_runner"; fi' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

cd -- "$stage"
if [[ -n "${X264_SHARED_BINARY:-}" ]]; then
  [[ "$runner" == ./test-x264-shared.sh && -x "$X264_SHARED_BINARY" ]] || {
    echo "X264_SHARED_BINARY requires the shared runner and an executable binary." >&2; exit 2
  }
  custom_runner=$(mktemp "$stage/test-x264-custom.XXXXXX")
  sed 's|cp -p -- build/x264-shared |cp -p -- "$X264_SHARED_BINARY" |' "$runner" > "$custom_runner"
  chmod +x "$custom_runner"
  runner="$custom_runner"
fi
export STOP_PICCAP=1 CAPTURE=local ENCODER=software STREAM_SIZE=1920x1080
export STREAM_PORT="$port" HDMI_AUDIO=0 PICCAP_VSYNC=off LATEST_FRAME=0 PLAYBACK=none
profiles=("$@")
if (( ${#profiles[@]} )); then
  target=${profiles[0]}
  profiles=("${profiles[@]:1}")
fi
if (( ${#profiles[@]} == 0 )); then
  profiles=(30:8:2:ultrafast:zerolatency 60:12:2:ultrafast:zerolatency 60:12:4:ultrafast:zerolatency)
fi
for profile in "${profiles[@]}"; do
  if [[ ! "$profile" =~ ^(30|60):([1-9][0-9]?):([1-4]):(ultrafast|superfast|veryfast):(zerolatency|default)$ ]]; then
    echo "Expected FPS:Mbps:threads:preset:tune, got $profile" >&2
    exit 2
  fi
  IFS=: read -r STREAM_FPS X264_MBPS X264_THREADS X264_PRESET X264_TUNE <<< "$profile"
  export STREAM_FPS X264_MBPS X264_THREADS X264_PRESET X264_TUNE
  name="${STREAM_FPS}fps-${X264_MBPS}mbps-${X264_THREADS}threads-$X264_PRESET-$X264_TUNE"
  printf '\n=== %s ===\n' "$name"
  timeout -k 2 25 ffmpeg -hide_banner -nostdin -loglevel warning -stats_period 2 -progress pipe:1 \
    -fflags nobuffer -flags low_delay -probesize 131072 -analyzeduration 500000 \
    -f mpegts -i "udp://0.0.0.0:$port?fifo_size=4096&overrun_nonfatal=1" -an -f null - \
    >"$out/$name.receiver.log" 2>&1 &
  receiver=$!
  result=0
  timeout --foreground -k 3 35 "$runner" "$target" >"$out/$name.sender.log" 2>&1 || result=$?
  cleanup
  receiver=
  if [[ "$result" != 0 && "$result" != 124 ]]; then
    tail -30 "$out/$name.sender.log" >&2
    exit "$result"
  fi
  if ! grep -q 'using cpu capabilities:' "$out/$name.sender.log"; then
    tail -30 "$out/$name.sender.log" >&2
    exit 1
  fi
  tr '\r' '\n' <"$out/$name.sender.log" | grep -E 'cpu capabilities|frame=|Latest-frame handoff|Shared x264:' | tail -10
  grep -E '^frame=|^out_time=' "$out/$name.receiver.log" | tail -4
done
