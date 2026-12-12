#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
out="$root/build/vc2"
target=${1:-root@192.168.1.166}
fps=${FPS:-30}
bitrate=${BITRATE:-35M}
threads=${THREADS:-4}
slice_width=${SLICE_WIDTH:-32}
slice_height=${SLICE_HEIGHT:-16}
sample=${2:-"$out/input-1080p.nv12"}
[[ "$fps" =~ ^(30|60)$ && "$bitrate" =~ ^[1-9][0-9]{0,2}M$ && "$threads" =~ ^[1-8]$ &&
   "$slice_width" =~ ^(32|64|128|256|512|1024)$ && "$slice_height" =~ ^(8|16|32|64|128|256|512|1024)$ ]] || {
  echo "Use FPS=30 or 60, BITRATE in whole Mbps (for example 35M), THREADS=1–8, and power-of-two slice dimensions." >&2
  exit 2
}
binary=${VC2_BINARY:-"$out/ffmpeg-vc2"}
[[ -x "$binary" ]] || { echo 'Build the ARM64 encoder first.' >&2; exit 1; }
run=$(mktemp -d "$out/benchmark.XXXXXX")
if [[ $# -lt 2 ]]; then
  ffmpeg -hide_banner -nostdin -loglevel error -y -f lavfi \
    -i 'testsrc2=size=1920x1080:rate=60' -frames:v 8 -threads:v 1 -pix_fmt nv12 -f rawvideo "$sample"
fi
size=$(stat -c %s -- "$sample")
frame_bytes=$((1920 * 1080 * 3 / 2))
(( size >= frame_bytes && size % frame_bytes == 0 )) || {
  echo 'Expected complete 1920x1080 NV12 frames.' >&2
  exit 2
}
ln -s -- "$(realpath -- "$sample")" "$run/input.nv12"
ln -s -- "$(realpath -- "$binary")" "$run/ffmpeg-vc2"
printf 'Benchmark output: %s\n' "$run"
remote=$(cat <<'REMOTE'
set -e
dir=$(mktemp -d /tmp/tvstream-vc2.XXXXXX)
trap 'rm -rf -- "$dir"' EXIT
cd "$dir"
tar -xf -
timeout -k 3 75 ./ffmpeg-vc2 -hide_banner -nostdin -y -benchmark -nostats \
  -stream_loop -1 -f rawvideo -pixel_format nv12 -video_size 1920x1080 -framerate "$fps" -i input.nv12 \
  -frames:v 90 -pix_fmt yuv420p -c:v vc2 -threads "$threads" -wavelet_type haar_noshift \
  -wavelet_depth 2 -slice_width "$slice_width" -slice_height "$slice_height" -b:v "$bitrate" -f dirac output.drc >&2
cat output.drc
REMOTE
)
tar -chf - -C "$run" ffmpeg-vc2 input.nv12 |
  ssh -o BatchMode=yes -o ConnectTimeout=5 "$target" "fps=$fps bitrate=$bitrate threads=$threads slice_width=$slice_width slice_height=$slice_height
$remote" > "$run/output.drc" 2> >(tee "$run/encoder.log" >&2)

ffmpeg -hide_banner -nostdin -v error -xerror -f dirac -i "$run/output.drc" -f null -
printf 'Decoded successfully. Output size: %s bytes\n' "$(stat -c %s -- "$run/output.drc")"
