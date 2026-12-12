#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
out="$root/build/turbojpeg-quality"
target=${1:?TV SSH target required}
input=$(realpath -- "${2:?1080p planar YUV420 input required}")
sdk=${WEBOS_SDK:-"$root/../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot"}
bytes=$(stat -c %s -- "$input")
(( bytes > 0 && bytes % 3110400 == 0 ))
mkdir -p "$out"
run=$(mktemp -d "$out/benchmark.XXXXXX")
printf 'Benchmark output in %s\n' "$run"
"$sdk/bin/arm-linux-gcc" -O3 -Wall -Wextra -Werror "$here/benchmark.c" \
  -ljpeg -lturbojpeg -o "$run/benchmark"
libs="$sdk/arm-webos-linux-gnueabi/sysroot/usr/lib"
cp -L "$libs/libjpeg.so.8" "$libs/libturbojpeg.so.0" "$run/"
ln -s "$input" "$run/input.yuv"
remote=$(cat <<'REMOTE'
set -e
dir=$(mktemp -d /tmp/tvstream-turbo-quality.XXXXXX)
trap 'rm -rf -- "$dir"' EXIT
cd "$dir"
tar -xf -
export LD_LIBRARY_PATH="$dir"
encode() {
    name=$1
    shift
    printf '%s ' "$name" >&2
    timeout 20 ./benchmark input.yuv "$@" 12 "$name.mjpg" >&2
}
encode sender 2 0 50 50
for fast in 0 1; do
    for optimize in 0 1; do
        for q in 50 55 60 65; do
            encode "dct-$fast-huff-$optimize-q-$q" "$fast" "$optimize" "$q" "$q"
        done
    done
done
for q in 55 60 65; do
    encode "separate-$q-40" 1 1 "$q" 40
done
tar -cf - ./*.mjpg
REMOTE
)
tar -chf - -C "$run" benchmark libjpeg.so.8 libturbojpeg.so.0 input.yuv |
  ssh -o BatchMode=yes -o ConnectTimeout=5 "$target" "$remote" > "$run/encoded.tar" 2> >(tee "$run/timing.log" >&2)
tar -xf "$run/encoded.tar" -C "$run"
for encoded in "$run"/*.mjpg; do
  ffmpeg -hide_banner -nostdin -v info -xerror -f mjpeg -framerate 30 -i "$encoded" \
    -f rawvideo -pixel_format yuv420p -video_size 1920x1080 -framerate 30 -i "$input" \
    -filter_complex '[0:v]setrange=full[a];[1:v]setrange=full[b];[a][b]psnr=shortest=1' \
    -f null - 2>"$encoded.log"
  printf '%s ' "${encoded##*/}"
  sed -n 's/^.*PSNR /PSNR /p' "$encoded.log"
done | tee "$run/quality.log"
