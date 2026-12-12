#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
sdk=${WEBOS_SDK:-"$root/../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot"}
toolchain="$sdk/bin/arm-webos-linux-gnueabi"
out="$root/build/paired"
ring="$root/tools/diagnostics/x264-shared"
native="$root/apps/tv/capture"
[[ -x "$toolchain-g++" && -x "$toolchain-gcc" ]] || {
    echo "Set WEBOS_SDK to the webOS ARM32 SDK directory." >&2
    exit 1
}
mkdir -p "$out"
obj=$(mktemp -d "$out/.capture.XXXXXX")
trap 'rm -rf -- "$obj"' EXIT
flags=(-O3 -mcpu=cortex-a73 -mfloat-abi=softfp -mfpu=neon -Wall -Wextra -Werror)
"$toolchain-gcc" "${flags[@]}" -std=gnu11 -c "$ring/shared-capture.c" -o "$obj/ring.o"
"$toolchain-g++" "${flags[@]}" -std=c++17 -I"$ring" "$native/main.cpp" "$obj/ring.o" \
    -ldl -lrt -o "$obj/tv-stream-capture"
mv -- "$obj/tv-stream-capture" "$out/tv-stream-capture-arm32"
flags+=(-fPIC -DTVSTREAM_RING_WIDTH=2560 -DTVSTREAM_RING_HEIGHT=1440)
"$toolchain-gcc" "${flags[@]}" -std=gnu11 -c "$ring/shared-capture.c" -o "$obj/ring-1440p.o"
"$toolchain-g++" "${flags[@]}" -std=c++17 -I"$ring" -DTVSTREAM_CAPTURE_MODULE -shared \
    "$native/main.cpp" "$obj/ring-1440p.o" -ldl -lrt -o "$obj/capture-1440p.so"
mv -- "$obj/capture-1440p.so" "$out/capture-1440p-arm32.so"
