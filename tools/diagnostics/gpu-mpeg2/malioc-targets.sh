#!/usr/bin/env bash
# Portability check: compile the live GPU H.264 shaders (1080p, the live
# specialization values) and run the Mali Offline Compiler for other Mali GPUs.
#   malioc-targets.sh [OUT [CORE...]]
# OUT defaults to build/gpu-portability; CORE defaults to every Bifrost, Valhall
# and 5th-generation GPU listed below. Reports go to OUT/reports, then
# malioc-estimate.py prints the per-core estimate (docs/research/gpu.md).
# Runs in the pinned build image.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" --tools bash "$root/tools/diagnostics/gpu-mpeg2/malioc-targets.sh" "$@"
src=$root/tools/diagnostics/gpu-mpeg2
malioc=$root/build/tools/arm-ps/Arm_Performance_Studio_2026.5/mali_offline_compiler/malioc
out=${1:-$root/build/gpu-portability}; shift || true
cores=("$@")
[[ ${#cores[@]} -gt 0 ]] || cores=(Mali-G31 Mali-G51 Mali-G52 Mali-G72 Mali-G76 Mali-G57 Mali-G68 Mali-G77
    Mali-G78 Mali-G310 Mali-G510 Mali-G610 Mali-G615 Mali-G710 Mali-G620 Mali-G720)
mkdir -p "$out/spv" "$out/reports"
w=1920 h=1080 padded=1088 mb_w=120 mb_h=68
size="-DWIDTH=$w -DHEIGHT=$h -DPADDED=$padded -DMB_W=$mb_w -DMB_H=$mb_h -DWIDE_W=$((mb_w/4)) -DWIDE_H=$(((mb_h+3)/4)) -DCOARSE_W=$((mb_w/2)) -DCOARSE_H=$(((mb_h+1)/2))"
for s in pyramid wide coarse search smooth; do
    glslangValidator --target-env vulkan1.1 $size -V "$src/$s.comp" -o "$out/spv/$s.raw.spv" >/dev/null
done
for c in "0 luma" "1 chroma" "2 intra"; do
    glslangValidator --target-env vulkan1.1 -S comp $size -DCHROMA="${c% *}" -V "$src/h264.glsl" -o "$out/spv/h264-${c#* }.raw.spv" >/dev/null
done
# Live values from gpu-encoder.h settings[], with the worker's half=0
# (set_half(0)). The first smooth pass is skipped (once=1), so only smooth2.
spec() { # name "id:value ..." out
    if [[ -z $2 ]]; then cp "$out/spv/$1.raw.spv" "$out/spv/$3.spv"; return; fi
    spirv-opt --set-spec-const-default-value "$2" --freeze-spec-const "$out/spv/$1.raw.spv" -o "$out/spv/$3.spv"
}
spec pyramid "" pyramid
spec wide "0:14 1:6 2:1" wide
spec coarse "0:3 1:3" coarse
spec search "0:1 1:0 2:1 3:0 4:2 5:1" search
spec smooth "0:6 1:1 2:1 3:12 4:8 5:0 6:2 7:8" smooth2
for c in luma chroma intra; do spec h264-$c "0:1 1:8" h264-$c; done
shaders="pyramid wide coarse search smooth2 h264-luma h264-chroma h264-intra"
for core in "${cores[@]}"; do
    for s in $shaders; do
        "$malioc" -c "$core" --compute --vulkan "$out/spv/$s.spv" > "$out/reports/$core-$s.txt" 2>&1 || true
    done
done
python3 "$src/malioc-estimate.py" "$out" "${cores[*]}"
