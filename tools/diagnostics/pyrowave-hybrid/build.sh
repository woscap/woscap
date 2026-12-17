#!/bin/bash
set -euo pipefail
# Runs in the pinned build image, from the repository root.
[[ -n ${WOSCAP_BUILDER:-} ]] || exec tools/tv-build/run.sh --tools bash "$0" "$@"
here=tools/diagnostics/pyrowave-hybrid
src=third_party/pyrowave
out=build/pw-hybrid
live=false
waves=(97 53)
shaders_only=false
package=false
if [[ $# == 1 && $1 == --package ]]; then
    package=true
    live=true
    waves=(53)
elif [[ $# == 1 && $1 == --live ]]; then
    live=true
    waves=(53)
elif [[ $# == 1 && $1 == --shaders-only ]]; then
    shaders_only=true
elif (( $# )); then
    echo "Usage: $0 [--live|--package|--shaders-only]" >&2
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
if ! "$package"; then
    command -v "$malioc" >/dev/null || { echo "Set MALIOC to the Mali Offline Compiler." >&2; exit 1; }
fi
mkdir -p "$out"
compile_shader() {
    local source=$1 name=$2
    shift 2
    glslangValidator -V --target-env vulkan1.1 -DFP16=1 -DPRECISION=0 -I"$src/shaders" "$@" \
        "$source" -o "$out/$name.spv"
    if ! "$package"; then
        "$malioc" -c Mali-G57 --compute --vulkan "$out/$name.spv" > "$out/$name.report"
        grep -E 'Work registers|Stack use|Total instruction' "$out/$name.report"
    fi
}
for wave in "${waves[@]}"; do
    python3 "$here/shader.py" "$src/shaders" "$wave" > "$out/dwt$wave.comp"
    compile_shader "$out/dwt$wave.comp" "dwt$wave"
done
compile_shader "$out/dwt53.comp" dwt53-raw -DRAW_INPUT=1
compile_shader "$out/dwt53.comp" dwt53-interior -DRAW_INPUT=1 -DINTERIOR_TILE=1
compile_shader "$here/dwt-haar.comp" dwt-haar
if "$shaders_only"; then
    exit 0
fi
if "$package"; then
    exec bash "$here/build-live.sh" --tv-only
fi
if "$live"; then
    exec bash "$here/build-live.sh"
fi
cp "$src/LICENSE" "$out/LICENSE.pyrowave"
flags=(-std=gnu11 -O3 @tools/tv-build/warnings.flags -isystem "$VULKAN_HEADERS" "$here/bench.c" -lm -pthread -ldl)
gcc "${flags[@]}" -o "$out/host"
"$WEBOS_SDK/bin/arm-linux-gcc" -mfpu=neon-vfpv4 "${flags[@]}" -o "$out/tv"
"$WEBOS_SDK/bin/arm-linux-gcc" -mfpu=neon-vfpv4 -DSCALAR "${flags[@]}" -o "$out/scalar"
