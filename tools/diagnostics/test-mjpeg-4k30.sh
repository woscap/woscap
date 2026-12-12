#!/usr/bin/env bash
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/../.." && pwd)
stage="$repo/build/4k30-test"
target=${1:-root@192.168.1.166}

if [[ ! -x "$stage/test-stream.sh" || ! -x "$stage/build/mjpeg-live" ]]; then
  echo "The local 4K test build is missing from $stage." >&2
  exit 1
fi

cd -- "$stage"
export STOP_PICCAP=1 CAPTURE=local STREAM_SIZE=3840x2160 STREAM_FPS=30
export HDMI_AUDIO=0 PICCAP_VSYNC=off LATEST_FRAME=0
export TVSTREAM_HDMI_INPUT=${TVSTREAM_HDMI_INPUT:-2}

CAPTURE_PROBE=1 ENCODER=hardware PLAYBACK=none timeout --foreground 35 ./test-stream.sh "$target"
CAPTURE_PROBE=0 ENCODER=mjpeg MJPEG_QUALITY=50 MJPEG_WORKERS=2 PLAYBACK=gst \
  exec ./test-stream.sh "$target"
