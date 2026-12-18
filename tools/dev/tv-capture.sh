#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" --tools "$here/tv-capture.sh"
toolchain="$WEBOS_SDK/bin/arm-webos-linux-gnueabi"
out="$root/build/paired"
ring="$root/tools/diagnostics/x264-shared"
native="$root/apps/tv/capture"
mkdir -p "$out"
obj=$(mktemp -d "$out/.capture.XXXXXX")
trap 'rm -rf -- "$obj"' EXIT
# Any ARMv7 TV can run this, and the C++ runtime is linked in: firmware before
# webOS 4 has an older libstdc++ than the SDK's headers need.
flags=(-O3 -march=armv7-a -mtune=cortex-a73 -mfloat-abi=softfp -mfpu=neon "@$root/tools/tv-build/warnings.flags")
"$toolchain-gcc" "${flags[@]}" -std=gnu11 -c "$ring/shared-capture.c" -o "$obj/ring.o"
"$toolchain-g++" "${flags[@]}" -std=c++17 -I"$ring" "$native/main.cpp" "$obj/ring.o" \
    -static-libstdc++ -static-libgcc -ldl -lrt -o "$obj/woscapd"
mv -- "$obj/woscapd" "$out/woscapd-arm32"
flags+=(-fPIC -DWOSCAP_RING_WIDTH=2560 -DWOSCAP_RING_HEIGHT=1440)
"$toolchain-gcc" "${flags[@]}" -std=gnu11 -c "$ring/shared-capture.c" -o "$obj/ring-1440p.o"
"$toolchain-g++" "${flags[@]}" -std=c++17 -I"$ring" -DWOSCAP_CAPTURE_MODULE -shared \
    "$native/main.cpp" "$obj/ring-1440p.o" -static-libstdc++ -static-libgcc -ldl -lrt -o "$obj/capture-1440p.so"
mv -- "$obj/capture-1440p.so" "$out/capture-1440p-arm32.so"
# TV report helper (apps/tv/probe): generic ARMv7 so it runs on any TV's CPU.
"$toolchain-gcc" -O2 -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp "@$root/tools/tv-build/warnings.flags" -std=gnu11 \
    -isystem "$VULKAN_HEADERS" "$root/apps/tv/probe/tv-probe.c" -ldl -o "$obj/tv-probe"
mv -- "$obj/tv-probe" "$out/tv-probe-arm32"
