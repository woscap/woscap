#!/bin/bash
set -euo pipefail
here=tools/diagnostics/pyrowave-hybrid
src=build/pyrowave-eval/src
out=build/pw-hybrid
live=false
waves=(97 53)
if [[ $# == 1 && $1 == --live ]]; then
    live=true
    waves=(53)
elif (( $# )); then
    echo "Usage: $0 [--live]" >&2
    exit 2
fi
malioc=${MALIOC:-malioc}
if [[ -z ${MALIOC:-} ]] && ! command -v "$malioc" >/dev/null; then
    for candidate in build/tools/arm-ps/Arm_Performance_Studio_*/mali_offline_compiler/malioc; do
        if [[ -x "$candidate" ]]; then
            malioc=$candidate
        fi
    done
fi
command -v "$malioc" >/dev/null || { echo "Set MALIOC to the Mali Offline Compiler." >&2; exit 1; }
if ! "$live"; then
    : "${WEBOS_SDK:?Set WEBOS_SDK to the webOS ARM32 SDK directory}"
fi
mkdir -p "$out"
for wave in "${waves[@]}"; do
    python3 "$here/shader.py" "$src/shaders" "$wave" > "$out/dwt$wave.comp"
    glslangValidator -V --target-env vulkan1.1 -DFP16=1 -DPRECISION=0 -I"$src/shaders" "$out/dwt$wave.comp" -o "$out/dwt$wave.spv"
    "$malioc" -c Mali-G57 --compute --vulkan "$out/dwt$wave.spv" > "$out/dwt$wave.report"
    grep -E 'Work registers|Stack use|Total instruction' "$out/dwt$wave.report"
done
if "$live"; then
    exec bash "$here/build-live.sh"
fi
cp "$src/LICENSE" "$out/LICENSE.pyrowave"
flags=(-std=gnu11 -O3 -Wall -Wextra -Ibuild/gpu-mpeg2/include "$here/bench.c" -lm -pthread -ldl)
gcc "${flags[@]}" -o "$out/host"
"$WEBOS_SDK/bin/arm-linux-gcc" -mfpu=neon-vfpv4 "${flags[@]}" -o "$out/tv"
"$WEBOS_SDK/bin/arm-linux-gcc" -mfpu=neon-vfpv4 -DSCALAR "${flags[@]}" -o "$out/scalar"
