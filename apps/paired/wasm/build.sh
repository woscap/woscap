#!/usr/bin/env bash
# Builds apps/paired/web/tiles.wasm, the browser player's JPEG and tile
# decoder (tiles.c), from libjpeg-turbo 2.1.4, the version the TV ships.
#
# Needs clang with the wasm32 target, wasm-ld and a WASI sysroot. On Fedora
# with Homebrew: brew install llvm lld wasi-libc wasi-runtimes
# Override WASI_SYSROOT, WASI_BUILTINS or CC if they live elsewhere.
#
# The result is committed, because web/ is embedded in the Go binaries and
# ordinary builds should not need this toolchain. Rebuild it after changing
# tiles.c, tile-decoder.h or deblock.h.
set -euo pipefail

root=$(cd "$(dirname "$0")/../../.." && pwd)
work=$root/build/wasm-tiles
out=$root/apps/paired/web/tiles.wasm
version=2.1.4
sha256=a78b05c0d8427a90eb5b4eb08af25309770c8379592bb0b8a863373128e6143f

brew_prefix=$(brew --prefix 2>/dev/null || echo /usr)
CC=${CC:-clang}
WASI_SYSROOT=${WASI_SYSROOT:-$brew_prefix/share/wasi-sysroot}
WASI_BUILTINS=${WASI_BUILTINS:-$(find -L "$brew_prefix/opt/wasi-runtimes" -path '*wasm32-unknown-wasip1/libclang_rt.builtins.a' 2>/dev/null | head -1)}
[[ -d $WASI_SYSROOT/lib/wasm32-wasip1 ]] || { echo "No WASI sysroot at $WASI_SYSROOT" >&2; exit 1; }
[[ -f $WASI_BUILTINS ]] || { echo "No wasm32 compiler-rt builtins; set WASI_BUILTINS" >&2; exit 1; }

target=(--target=wasm32-wasip1 "--sysroot=$WASI_SYSROOT")
cflags=(-O2 -msimd128 -DNDEBUG)

mkdir -p "$work"
src=$work/libjpeg-turbo-$version
if [[ ! -d $src ]]; then
  archive=$work/libjpeg-turbo-$version.tar.gz
  curl -sSLf -o "$archive" "https://github.com/libjpeg-turbo/libjpeg-turbo/archive/refs/tags/$version.tar.gz"
  echo "$sha256  $archive" | sha256sum -c --quiet
  tar -xzf "$archive" -C "$work"
fi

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
"$CC" "${target[@]}" "${cflags[@]}" -mllvm -wasm-enable-sjlj -mexec-model=reactor \
  -I"$root/tools/diagnostics/jpeg-tiles" -I"$src" -I"$work/jpeg" \
  "$root/apps/paired/wasm/tiles.c" "$work/jpeg/libjpeg.a" -lsetjmp "$WASI_BUILTINS" \
  -Wl,--strip-all -Wl,--initial-memory=33554432 -Wl,--max-memory=268435456 \
  -o "$out"
echo "Built $out ($(stat -c %s "$out") bytes)"
