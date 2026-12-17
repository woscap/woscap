#!/usr/bin/env bash
# In the pinned image, builds convert-test.cpp with the webOS SDK and runs it under qemu-arm.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" --dev bash "$root/tools/diagnostics/ui-capture/convert-test.sh"
sdk=$WEBOS_SDK
tc="$sdk/bin/arm-webos-linux-gnueabi"
out="$root/build/ui-capture"
mkdir -p "$out"
flags=(-O3 -mcpu=cortex-a73 -mfloat-abi=softfp -mfpu=neon "@$root/tools/tv-build/warnings.flags")
"$tc-gcc" "${flags[@]}" -std=gnu11 -c "$root/tools/diagnostics/x264-shared/shared-capture.c" -o "$out/ring.o"
"$tc-g++" "${flags[@]}" -Wno-unused-function -std=c++17 -I"$root/tools/diagnostics/x264-shared" \
    "$root/tools/diagnostics/ui-capture/convert-test.cpp" "$out/ring.o" -static -ldl -lrt \
    -Wl,--wrap=shared_capture_claim,--wrap=shared_capture_publish -o "$out/convert-test"
qemu-arm -L "$sdk/arm-webos-linux-gnueabi/sysroot" "$out/convert-test"
