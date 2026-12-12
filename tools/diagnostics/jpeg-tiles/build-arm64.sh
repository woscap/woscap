#!/usr/bin/env bash
# Build the AArch64 tile bench and ring recorder with the libjpeg-turbo
# library used by the live sender (JPEG_BUILD, default turbo-clang23).
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
jpeg="$root/build/turbojpeg-quality"
out="$root/build/jpeg-tiles"
jpeg_build=${JPEG_BUILD:-turbo-clang23}
mkdir -p "$out"
podman run --rm --pull=never --network=none -v "$here/..:/diag:ro,Z" -e JPEG_BUILD="$jpeg_build" \
  -v "$jpeg:/jpeg:ro,Z" -v "$out:/out:Z" localhost/lg-tv-stream-codec-benchmark:latest sh -ec '
    flags="-O3 -Wall -Wextra -Werror -mtune=cortex-a73 -static -pthread"
    aarch64-linux-gnu-gcc $flags -I/diag/jpeg-tiles -I/jpeg/libjpeg-turbo-2.1.4 -I"/jpeg/$JPEG_BUILD" \
      /diag/jpeg-tiles/jpeg-bench.c "/jpeg/$JPEG_BUILD/libturbojpeg.a" -o /out/jpeg-bench
    aarch64-linux-gnu-gcc $flags -I/diag/x264-shared /diag/jpeg-tiles/ring-record.c -o /out/ring-record
  '
