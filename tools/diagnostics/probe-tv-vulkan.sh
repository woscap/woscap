#!/usr/bin/env bash
set -euo pipefail

target=${1:-root@192.168.1.166}
ssh -o BatchMode=yes -o ConnectTimeout=5 -- "$target" 'sh -s' <<'REMOTE'
printf '\nGPU device nodes\n'
ls -l /dev/mali* /dev/dri/* 2>/dev/null || true
printf '\nVulkan and Mali files\n'
find /usr/lib /lib /bsppart /etc /usr/share \( \
  -iname '*vulkan*' -o -iname '*mali*' -o -path '*/icd.d/*.json' \) -print 2>/dev/null || true
REMOTE
