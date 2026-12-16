#!/bin/bash
# Run from the repository root. Only the ignored build copy is patched.
set -euo pipefail
here=tools/diagnostics/vdwt
out=build/vdwt-gpu
mkdir -p "$out"
for name in forward inverse band down up; do
    args=()
    source=lift
    if [[ $name == down || $name == up ]]; then source=column; fi
    if [[ $name == inverse || $name == up ]]; then args+=(-DINVERSE=1); fi
    if [[ $name == band ]]; then source=band; fi
    glslangValidator --target-env vulkan1.1 -V "${args[@]}" "$here/$source.comp" -o "$out/$name.spv"
    "${MALIOC:-malioc}" -c Mali-G57 --compute --vulkan "$out/$name.spv" > "$out/$name.report"
    grep -E 'Work registers|Stack use|Total instruction' "$out/$name.report"
done
"$WEBOS_SDK/bin/arm-linux-gcc" -O3 -Wall -Ibuild/gpu-mpeg2/include "$here/worker.c" -ldl -o "$out/worker"
cp -r build/vdwt/{Cargo.lock,Cargo.toml,crates,.cargo} "$out/"
cp "$here/gpu.rs" "$out/crates/vdwt/src/"
git apply --directory="$out" "$here/gpu.patch"
(cd "$out" &&
 cargo build --release --frozen --target aarch64-unknown-linux-musl &&
 cp target/aarch64-unknown-linux-musl/release/vdwt vdwt)
