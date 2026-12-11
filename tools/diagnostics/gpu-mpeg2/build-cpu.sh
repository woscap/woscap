#!/usr/bin/env bash
# Build the CPU MPEG-2 baseline for the TV (static ARM64) into build/gpu-mpeg2.
# cpu-bench uses neon-quant.h; cpu-bench-c is unpatched FFmpeg, for comparison.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
out="$root/build/gpu-mpeg2"
image=localhost/lg-tv-stream-encoder:latest
mkdir -p "$out"
rm -f "$out/cpu-bench" "$out/cpu-bench-c"
patched=$(mktemp -d)
trap 'rm -rf "$patched"' EXIT
# The build image has no Python, so patch copies of the two files here.
podman run --rm --pull=never --network=none "$image" \
  tar -C /src -cf - libavcodec/mpegvideo.c libavcodec/mpegvideo_enc.c | tar -C "$patched" -xf -
python3 "$here/patch-ffmpeg.py" "$patched" "$here/neon-quant.h"
podman run --rm --pull=never --network=none --security-opt label=disable \
  -v "$here:/bench:ro" -v "$patched:/patched:ro" -v "$out:/out" "$image" sh -ec '
    cp -r /src /tmp/ffsrc
    cd /tmp/ffsrc
    make distclean >/dev/null 2>&1 || :
    ./configure --arch=aarch64 --cpu=cortex-a73 --target-os=linux --cross-prefix=aarch64-linux-gnu- \
      --enable-cross-compile --disable-autodetect --disable-doc --disable-programs --disable-everything \
      --disable-network --enable-encoder=mpeg2video --extra-cflags=-O3 >/tmp/configure.log || { tail -20 /tmp/configure.log; exit 1; }
    build() {
      make -j"$(nproc)" libavcodec/libavcodec.a libavutil/libavutil.a >/tmp/make.log 2>&1 || { tail -30 /tmp/make.log; exit 1; }
      aarch64-linux-gnu-gcc -O3 -Wall -Wextra -static -I. /bench/cpu-bench.c libavcodec/libavcodec.a \
        libavutil/libavutil.a -lm -pthread -o "/out/$1"
    }
    build cpu-bench-c
    cp /patched/libavcodec/* libavcodec/
    touch libavcodec/mpegvideo.c libavcodec/mpegvideo_enc.c
    build cpu-bench
  '
