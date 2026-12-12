#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
filter=${1:-linear}
target=${2:-root@192.168.1.166}
case "$filter" in
  linear|fsr|native) ;;
  *) echo "Usage: $0 [linear|fsr|native] [ssh-target]" >&2; exit 2 ;;
esac
[[ -x "$stage/test-direct.sh" ]] || {
  echo 'The local direct-MJPEG test build is missing.' >&2
  exit 1
}
if [[ "$filter" != native ]]; then
  command -v gamescope >/dev/null || { echo 'Gamescope is required for the scaling comparison.' >&2; exit 1; }
fi

cd -- "$stage"
export MJPEG_PREVIEW_FILTER="$filter"
export STOP_PICCAP=1 CAPTURE=local ENCODER=mjpeg STREAM_SIZE=1920x1080 STREAM_FPS=60
export HDMI_AUDIO=0 PICCAP_VSYNC=off LATEST_FRAME=0 MJPEG_QUALITY=50 PLAYBACK=gst
exec ./test-direct.sh "$target"
