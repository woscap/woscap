#!/bin/bash
# Builds the live senders for the TV (pyro-shared at 1080p, pyro-1440p) and this PC (pyro-shared-host), with
# the shader built in. Run build.sh first. Output: build/pw-hybrid.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd -P)
cd "$root"
here=tools/diagnostics/pyrowave-hybrid
out=build/pw-hybrid
if [[ $# -gt 1 || ($# -eq 1 && $1 != --tv-only) ]]; then
    echo "Usage: $0 [--tv-only]" >&2
    exit 2
fi
[[ -n ${WOSCAP_BUILDER:-} ]] || exec tools/tv-build/run.sh --tools bash "$here/build-live.sh" "$@"
tv_cc="$WEBOS_SDK/bin/arm-webos-linux-gnueabi-gcc"

mkdir -p "$out/live"
{
    echo '#include <stdint.h>'
    shaders=(dwt53 dwt53-raw dwt53-interior dwt-haar)
    for shader in "${shaders[@]}"; do
        printf 'static const uint32_t %s_code[] = {\n' "${shader//-/_}"
        od -An -v -tx4 "$out/$shader.spv" | sed 's/ \([0-9a-f]\{8\}\)/0x\1,/g'
        echo '};'
    done
    echo 'static const struct { const char *name; const uint32_t *code; size_t size; } built_in[] = {'
    for shader in "${shaders[@]}"; do
        printf '    {"%s", %s_code, sizeof(%s_code)},\n' "$shader" "${shader//-/_}" "${shader//-/_}"
    done
    echo '};'
} > "$out/live/shaders.h"
flags=(-std=gnu11 -O3 @tools/tv-build/warnings.flags -I"$out/live" -isystem "$VULKAN_HEADERS")
tv=("$tv_cc" -mcpu=cortex-a73 -mfpu=neon-vfpv4 "${flags[@]}" "$here/live.c" -lm -pthread -ldl)
"${tv[@]}" -o "$out/pyro-shared"
"${tv[@]}" -DWOSCAP_RING_WIDTH=2560 -DWOSCAP_RING_HEIGHT=1440 -o "$out/pyro-1440p"
if [[ ${1:-} == --tv-only ]]; then
    exit 0
fi
gcc "${flags[@]}" "$here/live.c" -o "$out/pyro-shared-host" -lm -pthread -ldl
for size in host tv; do
    cc=(gcc) suffix=-host
    [[ $size == host ]] || cc=("$tv_cc") suffix=
    "${cc[@]}" -O2 tools/diagnostics/gpu-mpeg2/ring-replay.c -o "$out/ring-replay$suffix"
done
