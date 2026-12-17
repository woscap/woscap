#!/usr/bin/env bash
# Builds pyro.wasm beside pyro.js. Runs in the pinned build image.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd -P)
root=$(cd "$here/../../../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" --tools bash "$here/build.sh" "$@"
out=${1:-$here/pyro.wasm}
WASI_BUILTINS=$WASI_RUNTIME/wasm32-unknown-wasip1/libclang_rt.builtins.a
clang --target=wasm32-wasip1 "--sysroot=$WASI_SYSROOT" -std=gnu11 -O3 -msimd128 -DNDEBUG "@$root/tools/tv-build/warnings.flags" -Wno-unused-function \
    -mexec-model=reactor -nodefaultlibs "$here/pyro.c" -lc -lm "$WASI_BUILTINS" \
    -Wl,--strip-all -Wl,--initial-memory=67108864 -Wl,--max-memory=134217728 -o "$out.new"
mv "$out.new" "$out"
echo "$out $(stat -c %s "$out") bytes"
