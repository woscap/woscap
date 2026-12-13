#!/usr/bin/env bash
# Build the GPU stage benchmark into build/gpu-mpeg2: gpu-bench for the TV
# (32-bit, for the stock Mali driver), gpu-bench-host for the PC, and spv/.
# VULKAN_HEADERS is a directory containing vulkan/vulkan.h. TV_WIDTH and TV_HEIGHT
# set the picture size (default 1920x1080); build other sizes into their own
# GPU_BUILD_DIR. The shaders need the size defines below to compile.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../../.." && pwd -P)
out=${GPU_BUILD_DIR:-"$root/build/gpu-mpeg2"}
headers=${VULKAN_HEADERS:-"$root/build/gpu-mpeg2/include"}
sdk=${WEBOS_SDK:-"$root/../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot"}
mkdir -p "$out/spv"
# The build container mounts only resolved paths, not the /home symlink.
out=$(cd -- "$out" && pwd -P)
width=${TV_WIDTH:-1920} height=${TV_HEIGHT:-1080}
padded=$(( (height + 15) / 16 * 16 )) mb_w=$(( width / 16 ))
mb_h=$(( padded / 16 ))
size="-DWIDTH=$width -DHEIGHT=$height -DPADDED=$padded -DMB_W=$mb_w -DMB_H=$mb_h -DWIDE_W=$(( mb_w / 4 )) -DWIDE_H=$(( (mb_h + 3) / 4 )) -DCOARSE_W=$(( mb_w / 2 )) -DCOARSE_H=$(( (mb_h + 1) / 2 ))"
csize="-DTV_WIDTH=$width -DTV_HEIGHT=$height -DTVSTREAM_RING_WIDTH=$width -DTVSTREAM_RING_HEIGHT=$height"
runner=("$root/tools/dev/desktop.sh" exec)
programs=(gpu-bench gpu-h264 gpu-shared ring-replay ring-record)
if [[ ${TV_SENDER_ONLY:-0} == 1 ]]; then
  # Already inside the TV toolchain image.
  runner=()
  programs=(gpu-shared)
fi
"${runner[@]}" sh -ec '
  for s in pyramid motion wide coarse search smooth encode probe; do
    glslangValidator --target-env vulkan1.1 $4 -V "$1/$s.comp" -o "$2/spv/$s.spv" >/dev/null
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
    glslangValidator --target-env vulkan1.1 -S comp $4 -DCHROMA="${c% *}" -V "$1/h264.glsl" -o "$2/spv/h264-${c#* }.spv" >"$2/glsl.log" || { cat "$2/glsl.log"; exit 1; }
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
  [ "$6" = 1 ] && exit 0
  for p in gpu-bench gpu-h264 gpu-shared ring-replay ring-record; do
    gcc -O2 -Wall -Wextra $5 -I"$2" -I"$3" "$1/$p.c" -ldl -lm -pthread -o "$2/$p-host"
  done
' sh "$here" "$out" "$headers" "$size" "$csize" "${TV_SENDER_ONLY:-0}"
for p in "${programs[@]}"; do
  "$sdk/bin/arm-webos-linux-gnueabi-gcc" -O2 -mcpu=cortex-a73 -Wall -Wextra $csize -I"$out" -I"$headers" "$here/$p.c" -ldl -lm -pthread -o "$out/$p"
done
