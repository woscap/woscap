#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" --tools "$here/build-probe.sh"
mkdir -p "$root/build/beanjar"
"$WEBOS_SDK/bin/arm-webos-linux-gnueabi-gcc" -std=c11 -O2 -march=armv7-a -mfpu=vfpv3-d16 \
    -mfloat-abi=softfp "@$root/tools/tv-build/warnings.flags" "$here/library-probe.c" -ldl \
    -o "$root/build/beanjar/library-probe-armv7"
