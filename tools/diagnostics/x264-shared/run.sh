#!/usr/bin/env bash
# Stream 1080p H.264 from the shared capture ring with software x264 on the
# TV over UDP. Video only; send audio with pcm-sender.
#
#   tools/diagnostics/x264-shared/run.sh root@TV
#
# Settings: STREAM_FPS (30 or 60, default 30), X264_MBPS (default 20),
# X264_THREADS (1-4, default 4), X264_PRESET (ultrafast, superfast,
# veryfast), X264_TUNE (zerolatency or default), X264_PARAMS (extra
# libx264 options such as "deblock=1:cabac=1"), STREAM_PORT,
# STREAM_RECEIVER, WOSCAP_HDMI_INPUT, DIRECT_PREVIEW_SECONDS and
# X264_SHARED_BINARY. X264_TRANSPORT=frames sends each encoded frame in the
# JPEG senders' size-carrying UDP fragments instead of MPEG-TS, so the
# receiver can decode a frame as soon as it arrives. X264_SYNC_SEND=1
# serializes encoding and sending for comparison. X264_STATIC_HINTS=1
# enables exact unchanged-macroblock hints. X264_DIRECT=1 calls libx264
# directly and requires framed UDP with static hints disabled. X264_RT=1 runs
# the encoder, UDP sender and capture threads at low SCHED_FIFO priorities.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
target=${1:?TV SSH target required}
export X264_SHARED_BINARY=${X264_SHARED_BINARY:-"$stage/build/x264-shared"}
[[ -x "$X264_SHARED_BINARY" ]] || { echo "Build the shared x264 sender first (tools/dev/tv.sh build x264)." >&2; exit 1; }
if [[ ! -r "$stage/test-x264-shared.sh" ]]; then
  printf 'Staged TV runner is missing at %s. See docs/development.md for prototype prerequisites.\n' "$stage/test-x264-shared.sh" >&2
  exit 1
fi
export X264_PARAMS=${X264_PARAMS:-} X264_TRANSPORT=${X264_TRANSPORT:-mpegts}
export X264_SYNC_SEND=${X264_SYNC_SEND:-0}
export X264_STATIC_HINTS=${X264_STATIC_HINTS:-0} X264_DIRECT=${X264_DIRECT:-0} X264_RT=${X264_RT:-0}
[[ "$X264_RT" == 0 || "$X264_RT" == 1 ]] || { echo "X264_RT must be 0 or 1." >&2; exit 2; }
[[ "$X264_TRANSPORT" == mpegts || "$X264_TRANSPORT" == frames ]] || { echo "X264_TRANSPORT must be mpegts or frames." >&2; exit 2; }
[[ "$X264_SYNC_SEND" == 0 || "$X264_SYNC_SEND" == 1 ]] || { echo "X264_SYNC_SEND must be 0 or 1." >&2; exit 2; }
[[ "$X264_STATIC_HINTS" == 0 || "$X264_STATIC_HINTS" == 1 ]] || { echo "X264_STATIC_HINTS must be 0 or 1." >&2; exit 2; }
[[ "$X264_DIRECT" == 0 || "$X264_DIRECT" == 1 ]] || { echo "X264_DIRECT must be 0 or 1." >&2; exit 2; }
if [[ "$X264_DIRECT" == 1 && ( "$X264_TRANSPORT" != frames || "$X264_STATIC_HINTS" != 0 ) ]]; then
  echo "X264_DIRECT=1 requires X264_TRANSPORT=frames and X264_STATIC_HINTS=0." >&2
  exit 2
fi
[[ "$X264_PARAMS" =~ ^[A-Za-z0-9=:,._+-]*$ ]] || { echo "X264_PARAMS contains unsupported characters." >&2; exit 2; }
runner=$(mktemp "$stage/test-x264-run.XXXXXX")
trap 'rm -f -- "$runner"' EXIT
export STOP_PICCAP=1 CAPTURE=local ENCODER=software STREAM_SIZE=1920x1080 STREAM_FPS=${STREAM_FPS:-30}
export HDMI_AUDIO=0 PICCAP_VSYNC=${PICCAP_VSYNC:-off} LATEST_FRAME=0 PLAYBACK=none
export X264_MBPS=${X264_MBPS:-20} X264_THREADS=${X264_THREADS:-4}
export X264_PRESET=${X264_PRESET:-ultrafast} X264_TUNE=${X264_TUNE:-zerolatency}
python3 - "$stage/test-x264-shared.sh" "$runner" "$here" <<'PY'
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[3])
from runner_lock import allow_long_sessions, patch_lock
s = Path(sys.argv[1]).read_text()
copy = 'cp -p -- build/x264-shared "$run_dir/x264-shared"'
launch = './x264-shared "$X264_RING" "$destination" $x264_args "$DIRECT_PREVIEW_SECONDS" &'
config_line = 'config["x264"] = [config["fps"], int(bitrate), int(threads), preset, tune]'
for needle in (copy, launch, config_line):
    if s.count(needle) != 1:
        sys.exit(f"Unexpected staged runner: {needle}")
s = s.replace(copy, 'cp -p -- "$X264_SHARED_BINARY" "$run_dir/x264-shared"')
s = s.replace(config_line, config_line + '\nconfig["x264Params"] = os.environ.get("X264_PARAMS", "")'
              '\nconfig["x264Transport"] = os.environ.get("X264_TRANSPORT", "mpegts")'
              '\nconfig["x264SyncSend"] = os.environ["X264_SYNC_SEND"]'
              '\nconfig["x264StaticHints"] = os.environ["X264_STATIC_HINTS"]'
              '\nconfig["x264Direct"] = os.environ["X264_DIRECT"]'
              '\nconfig["x264Realtime"] = os.environ["X264_RT"]')
s = s.replace(launch, '''x264_params=$(node -p 'require("./config.json").x264Params || ""')
  if [ "$(node -p 'require("./config.json").x264Transport')" = frames ]; then
    destination="frames://${destination#udp://}"
    destination="${destination%%\\?*}"
  fi
  X264_SYNC_SEND=$(node -p 'require("./config.json").x264SyncSend') \
  X264_STATIC_HINTS=$(node -p 'require("./config.json").x264StaticHints') \
  X264_DIRECT=$(node -p 'require("./config.json").x264Direct') \
  X264_RT=$(node -p 'require("./config.json").x264Realtime') \
    ./x264-shared "$X264_RING" "$destination" $x264_args "$DIRECT_PREVIEW_SECONDS" "$x264_params" &''')
s = allow_long_sessions(patch_lock(s))
Path(sys.argv[2]).write_text(s)
PY
bash "$runner" "$target" &
child=$!
stop() {
  trap '' INT TERM
  kill -TERM "$child" 2>/dev/null || :
  wait "$child" 2>/dev/null || :
  exit 0
}
trap stop INT TERM
wait "$child"
