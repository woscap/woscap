#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
case "${X264_HANDOFF:-tcp}" in
  tcp) runner="$stage/test-x264.sh" ;;
  shared) runner="$stage/test-x264-shared.sh"; export DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-20} ;;
  *) echo 'X264_HANDOFF must be tcp or shared.' >&2; exit 2 ;;
esac
if [[ ! -x "$runner" ]]; then
  echo 'The staged live x264 runner is missing. See the diagnostics README.' >&2
  exit 1
fi
export STOP_PICCAP=1 CAPTURE=local ENCODER=software STREAM_SIZE=1920x1080
export HDMI_AUDIO=0 PICCAP_VSYNC=off LATEST_FRAME=0 PLAYBACK=gst
export STREAM_FPS=${STREAM_FPS:-30} X264_MBPS=${X264_MBPS:-8} X264_THREADS=${X264_THREADS:-2}
export X264_PRESET=${X264_PRESET:-ultrafast} X264_TUNE=${X264_TUNE:-zerolatency}
# The TV-side test timer exits with code 124 after the preview ends.
result=0
"$runner" "${1:-root@192.168.1.166}" || result=$?
if [[ "$result" != 124 ]]; then exit "$result"; fi
