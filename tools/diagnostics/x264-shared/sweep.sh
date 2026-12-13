#!/usr/bin/env bash
# Compare shared x264 settings on the TV. Each profile is
# NAME|PRESET|X264_PARAMS; the PC records the MPEG-TS and counts frames.
#
#   tools/diagnostics/x264-shared/sweep.sh root@TV 'plain|ultrafast|' 'db|ultrafast|deblock=1:cabac=1'
#
# STREAM_FPS, X264_MBPS, X264_THREADS and DIRECT_PREVIEW_SECONDS apply to
# every profile. The receiver runs in the development image (tools/dev).
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
target=${1:?TV SSH target required}
shift
out="$root/build/x264-sweep"
mkdir -p "$out"
port=${STREAM_PORT:-15780}
seconds=${DIRECT_PREVIEW_SECONDS:-15}
export STREAM_FPS=${STREAM_FPS:-30} X264_MBPS=${X264_MBPS:-20} X264_THREADS=${X264_THREADS:-4}
for profile in "$@"; do
  IFS='|' read -r name preset params <<< "$profile"
  rel="build/x264-sweep/$name.ts"
  "$root/tools/dev/container.sh" exec timeout -s KILL $((seconds + 30)) ffmpeg -hide_banner -nostdin -loglevel error \
    -f mpegts -i "udp://0.0.0.0:$port?fifo_size=100000&overrun_nonfatal=1" -an -c:v copy -f mpegts -y "$rel" \
    < /dev/null > "$out/$name.recv.log" 2>&1 &
  receiver=$!
  sleep 2
  X264_PRESET=$preset X264_PARAMS=$params STREAM_PORT=$port DIRECT_PREVIEW_SECONDS=$seconds \
    timeout -k 3 $((seconds + 35)) "$here/run.sh" "$target" < /dev/null > "$out/$name.sender.log" 2>&1 || :
  wait "$receiver" || :
  frames=$("$root/tools/dev/container.sh" exec ffprobe -v error -count_frames -select_streams v:0 \
    -show_entries stream=profile,nb_read_frames -of csv=p=0 "$rel" < /dev/null 2>/dev/null || echo none)
  echo "== $name ($preset ${params:-no extra params}): decoded=$frames"
  grep -E "lock is held|Shared x264:" "$out/$name.sender.log" | sed 's/^.*Shared/Shared/' | cut -c1-320 || :
done
