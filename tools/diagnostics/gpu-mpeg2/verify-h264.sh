#!/usr/bin/env bash
# Check that FFmpeg decodes STREAM.h264 without errors to exactly RECON.yuv.
# The stream has one extra picture first: the grey reference.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
stream=$(realpath -- "$1") recon=$(realpath -- "$2")
"$root/tools/dev/container.sh" exec sh -ec '
  ffmpeg -v error -xerror -err_detect explode -threads 1 -f h264 -i "$1" -fps_mode passthrough -pix_fmt yuv420p -f rawvideo - |
    tail -c +3110401 | cmp - "$2" && echo "decoded pictures match: $(($(stat -c %s "$2") / 3110400))"
' sh "$stream" "$recon"
