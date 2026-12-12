#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
out="$root/build/jpegli"
target=${1:-root@192.168.1.166}
[[ -x "$out/jpegli-bench" && -x "$out/turbo-bench" ]] || {
  echo 'Build the ARM64 encoders first.' >&2
  exit 1
}
run=$(mktemp -d "$out/benchmark.XXXXXX")
if [[ $# -ge 2 ]]; then
  ln -s -- "$(realpath -- "$2")" "$run/input.nv12"
else
  ffmpeg -hide_banner -nostdin -v error -f lavfi -i 'testsrc2=size=1920x1080:rate=60' \
    -frames:v 8 -threads:v 1 -pix_fmt nv12 -f rawvideo "$run/input.nv12"
fi
bytes=$(stat -Lc %s -- "$run/input.nv12")
frame_bytes=$((1920 * 1080 * 3 / 2))
(( bytes >= frame_bytes && bytes % frame_bytes == 0 )) || {
  echo 'Expected complete 1080p NV12 frames.' >&2
  exit 2
}
printf 'Benchmark output: %s\n' "$run"
remote=$(cat <<'REMOTE'
set -e
dir=$(mktemp -d /tmp/tvstream-jpegli.XXXXXX)
trap 'rm -rf -- "$dir"' EXIT
cd "$dir"
tar -xf -
for codec in turbo jpegli; do
  for quality in 35 50 65; do
    printf '%s ' "$codec" >&2
    timeout -k 3 35 "./$codec-bench" input.nv12 "$quality" "$codec-$quality.mjpg" >&2
  done
done
tar -cf - ./*.mjpg
REMOTE
)
tar -chf - -C "$out" jpegli-bench turbo-bench -C "$run" input.nv12 |
  ssh -o BatchMode=yes -o ConnectTimeout=5 "$target" "$remote" > "$run/encoded.tar" 2> >(tee "$run/encoder.log" >&2)
tar -xf "$run/encoded.tar" -C "$run"
for encoded in "$run"/*.mjpg; do
  printf '%s ' "${encoded##*/}"
  ffmpeg -hide_banner -nostdin -v info -xerror -f mjpeg -framerate 60 -i "$encoded" \
    -stream_loop -1 -f rawvideo -pixel_format nv12 -video_size 1920x1080 -framerate 60 -i "$run/input.nv12" \
    -filter_complex '[0:v]scale=in_range=full:out_range=full,format=yuv420p[decoded];[1:v]format=yuv420p[ref];[decoded][ref]psnr=shortest=1' \
    -frames:v 60 -f null - 2>"$encoded.log"
  sed -n 's/^.*PSNR /PSNR /p' "$encoded.log"
done
