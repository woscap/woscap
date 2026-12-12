#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
out="$root/build/4k30-test/build"
dimensions=()
if [[ ${1:-} == --1440p ]]; then
  out="$root/build/1440p-stream"
  dimensions=(-DTVSTREAM_RING_WIDTH=2560 -DTVSTREAM_RING_HEIGHT=1440)
fi
mkdir -p "$out"
podman run --rm --pull=never --network=none --security-opt label=disable \
  -v "$here:/bench:ro" -v "$here/../jpeg-tiles:/tiles:ro" -v "$out:/out" \
  localhost/lg-tv-stream-encoder:latest sh -ec '
    cd /src
    aarch64-linux-gnu-gcc -O3 -Wall -Wextra -Werror -static -I. -I/tiles "$@" /bench/encoder.c \
      -Wl,--start-group libavformat/libavformat.a libavcodec/libavcodec.a libswresample/libswresample.a \
      libswscale/libswscale.a libavutil/libavutil.a /usr/lib/aarch64-linux-gnu/libx264.a -Wl,--end-group \
      -lm -ldl -pthread -o /out/x264-shared
  ' sh "${dimensions[@]}"
