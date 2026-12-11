#!/usr/bin/env bash
# Build the GPU stage benchmark into build/gpu-mpeg2: gpu-bench for the TV
# (32-bit, for the stock Mali driver), gpu-bench-host for the PC, and spv/.
# VULKAN_HEADERS is a directory containing vulkan/vulkan.h.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
out=${GPU_BUILD_DIR:-"$root/build/gpu-mpeg2"}
headers=${VULKAN_HEADERS:-"$root/build/gpu-mpeg2/include"}
sdk=${WEBOS_SDK:-"$root/../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot"}
mkdir -p "$out/spv"
"$root/tools/dev/desktop.sh" exec sh -ec '
  for s in pyramid motion wide coarse search smooth encode probe; do
    glslangValidator --target-env vulkan1.1 -V "$1/$s.comp" -o "$2/spv/$s.spv" >/dev/null
  done
  v() { glslangValidator --target-env vulkan1.1 -S "$1" -DPASS="$2" -DCHROMA="$3" -V "$5/block4.glsl" -o "$6/spv/$4.spv" >/dev/null; }
  v vert 0 0 triangle "$1" "$2"
  for c in "0 luma" "1 chroma"; do
    n=${c#* } c=${c% *}
    v comp 1 $c compute4-$n "$1" "$2"
    v frag 2 $c levels4-$n "$1" "$2"
    v frag 3 $c rebuild4-$n "$1" "$2"
  done
  for c in "0 luma" "1 chroma" "2 intra"; do
    glslangValidator --target-env vulkan1.1 -S comp -DCHROMA="${c% *}" -V "$1/h264.glsl" -o "$2/spv/h264-${c#* }.spv" >"$2/glsl.log" || { cat "$2/glsl.log"; exit 1; }
  done
  {
    for n in pyramid wide coarse search smooth h264-luma h264-chroma h264-intra; do
      echo "static const uint32_t spv_$(echo $n | tr - _)[] = {"
      od -An -v -tu4 "$2/spv/$n.spv" | sed "s/ *\([0-9][0-9]*\)/\1u,/g"
      echo "};"
    done
    echo "static const struct { const char *name; const uint32_t *code; size_t size; } built_in[] = {"
    for n in pyramid wide coarse search smooth h264-luma h264-chroma h264-intra; do
      v=spv_$(echo $n | tr - _)
      echo "    {\"$n\", $v, sizeof($v)},"
    done
    echo "};"
  } >"$2/shaders.h"
  for p in gpu-bench gpu-h264 gpu-shared ring-replay ring-record; do
    gcc -O2 -Wall -Wextra -I"$2" -I"$3" "$1/$p.c" -ldl -lm -pthread -o "$2/$p-host"
  done
' sh "$here" "$out" "$headers"
for p in gpu-bench gpu-h264 gpu-shared ring-replay ring-record; do
  "$sdk/bin/arm-webos-linux-gnueabi-gcc" -O2 -mcpu=cortex-a73 -Wall -Wextra -I"$out" -I"$headers" "$here/$p.c" -ldl -lm -pthread -o "$out/$p"
done
