#!/usr/bin/env bash
# Builds pyro.wasm beside pyro.js. Toolchain as in apps/player/wasm/build.sh.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/pyro.wasm}
prefix=$(brew --prefix 2>/dev/null || echo /usr)
WASI_SYSROOT=${WASI_SYSROOT:-$prefix/share/wasi-sysroot}
WASI_BUILTINS=${WASI_BUILTINS:-$(find -L "$prefix/opt/wasi-runtimes" -path '*wasm32-unknown-wasip1/libclang_rt.builtins.a' 2>/dev/null | head -1)}
"${CC:-clang}" --target=wasm32-wasip1 "--sysroot=$WASI_SYSROOT" -std=gnu11 -O3 -msimd128 -DNDEBUG -Wall -Wextra -Wno-unused-function \
    -mexec-model=reactor -nodefaultlibs "$here/pyro.c" -lc -lm "$WASI_BUILTINS" \
    -Wl,--strip-all -Wl,--initial-memory=67108864 -Wl,--max-memory=134217728 -o "$out"
echo "$out $(stat -c %s "$out") bytes"
