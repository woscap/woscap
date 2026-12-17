#!/usr/bin/env bash
# Build the AArch64 tile bench and ring recorder with the libjpeg-turbo
# library used by the live sender. Runs in the pinned build image.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" "$here/build-arm64.sh"
out="$root/build/jpeg-tiles"
mkdir -p "$out"
flags=(-O3 -std=gnu17 "@$root/tools/tv-build/warnings.flags" -mtune=cortex-a73 -static -pthread)
aarch64-linux-gnu-gcc "${flags[@]}" -isystem /opt/jpeg -isystem /opt/jpeg-build \
  "$here/jpeg-bench.c" /opt/jpeg-build/libturbojpeg.a -o "$out/jpeg-bench"
aarch64-linux-gnu-gcc "${flags[@]}" -I"$here/../x264-shared" "$here/ring-record.c" -o "$out/ring-record"
