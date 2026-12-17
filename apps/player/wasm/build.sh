#!/usr/bin/env bash
# Builds apps/player/web/tiles.wasm, the browser player's JPEG and tile
# decoder (tiles.c), from libjpeg-turbo 2.1.4, the version the TV ships.
#
# Runs in the pinned build image. Use tv.sh wasm to rebuild it, and
# tv.sh test wasm to check that the committed file matches its sources.
#
# The result is committed, because the PC CLI embeds web/ and
# ordinary builds should not need this toolchain. Rebuild it after changing
# tiles.c, tile-decoder.h or deblock.h.
set -euo pipefail

root=$(cd "$(dirname "$0")/../../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" "$root/apps/player/wasm/build.sh" "$@"
work=$root/build/wasm-tiles
out=${1:-$root/apps/player/web/tiles.wasm}

CC=clang
WASI_BUILTINS=$WASI_RUNTIME/wasm32-unknown-wasip1/libclang_rt.builtins.a

target=(--target=wasm32-wasip1 "--sysroot=$WASI_SYSROOT")
cflags=(-O2 -msimd128 -DNDEBUG)

rm -rf "$work"
mkdir -p "$work"
src=/opt/jpeg

# The static library only; the SIMD code is native assembly, so it is off.
cat > "$work/toolchain.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR wasm32)
set(CMAKE_C_COMPILER "$CC")
set(CMAKE_C_COMPILER_TARGET wasm32-wasip1)
set(CMAKE_SYSROOT "$WASI_SYSROOT")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
EOF
cmake -S "$src" -B "$work/jpeg" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$work/toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="${cflags[*]}" \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DENABLE_SHARED=0 -DENABLE_STATIC=1 -DWITH_SIMD=0 -DWITH_TURBOJPEG=0 -DWITH_JAVA=0 \
  -DWITH_ARITH_ENC=0 -DWITH_ARITH_DEC=0 > "$work/cmake.log"
ninja -C "$work/jpeg" jpeg-static > "$work/ninja.log"

# setjmp/longjmp, which tile-decoder.h uses for libjpeg errors, become wasm
# exceptions. A reactor module has no main; the page calls _initialize.
"$CC" "${target[@]}" "${cflags[@]}" -std=gnu17 "@$root/tools/tv-build/warnings.flags" -mllvm -wasm-enable-sjlj -mexec-model=reactor -nodefaultlibs \
  -I"$root/tools/diagnostics/jpeg-tiles" -isystem "$src" -isystem "$work/jpeg" \
  "$root/apps/player/wasm/tiles.c" "$work/jpeg/libjpeg.a" -lsetjmp -lc -lm "$WASI_BUILTINS" \
  -Wl,--strip-all -Wl,--initial-memory=33554432 -Wl,--max-memory=268435456 \
  -o "$work/tiles.wasm"
mv "$work/tiles.wasm" "$out"
echo "Built $out ($(stat -c %s "$out") bytes)"
