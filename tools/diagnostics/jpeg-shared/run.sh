#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
target=${1:?TV SSH target required}
export JPEG_SHARED_BINARY=${JPEG_SHARED_BINARY:-"$stage/build/jpeg-shared"}
[[ -x "$JPEG_SHARED_BINARY" ]] || { echo "Build the shared JPEG sender first." >&2; exit 1; }
if [[ ! -r "$stage/test-x264-shared.sh" ]]; then
  printf 'Staged TV runner is missing at %s. See docs/development.md for prototype prerequisites.\n' "$stage/test-x264-shared.sh" >&2
  exit 1
fi
runner=$(mktemp "$stage/test-jpeg-shared.XXXXXX")
trap 'rm -f -- "$runner"' EXIT
export STOP_PICCAP=1 CAPTURE=local ENCODER=software STREAM_SIZE=1920x1080 STREAM_FPS=60
# Capture VSync off can tear moving content; set PICCAP_VSYNC=on to wait for
# vertical blank instead.
export HDMI_AUDIO=0 PICCAP_VSYNC=${PICCAP_VSYNC:-off} PLAYBACK=none
export JPEG_Q=${JPEG_Q:-50} JPEG_OPT=${JPEG_OPT:-0} JPEG_NICE=${JPEG_NICE:-0}
export JPEG_AUDIO=${JPEG_AUDIO:-0}
export JPEG_TARGET_MBPS=${JPEG_TARGET_MBPS:-80}
export JPEG_TILE_MOTION=${JPEG_TILE_MOTION:-0}
export TVSTREAM_HTJ2K_WORKERS=${TVSTREAM_HTJ2K_WORKERS:-4}
python3 - "$stage/test-x264-shared.sh" "$runner" "$here/../x264-shared" <<'PY'
import sys
from pathlib import Path
s = Path(sys.argv[1]).read_text().replace("x264-shared", "jpeg-shared")
s = s.replace('cp -p -- build/jpeg-shared "$run_dir/jpeg-shared"',
              'cp -p -- "$JPEG_SHARED_BINARY" "$run_dir/jpeg-shared"')
s = s.replace("local capture with software x264", "local capture with the shared JPEG sender")
sys.path.insert(0, sys.argv[3])
from runner_lock import allow_long_sessions, patch_lock
s = allow_long_sessions(patch_lock(s))
start = s.index('bitrate = os.environ.get("X264_MBPS"')
end = s.index('bitrate = os.getenv("HW_BITRATE")', start)
s = s[:start] + '''quality, mode, priority, budget, audio = (int(os.environ[key]) for key in ("JPEG_Q", "JPEG_OPT", "JPEG_NICE", "JPEG_TARGET_MBPS", "JPEG_AUDIO"))
if config["fps"] != 60 or not 1 <= quality <= 100 or mode not in (0, 1, 2, 3, 4, 5) or not 1 <= budget <= 100 or priority not in (0, -5) or audio not in (0, 1):
    sys.exit("Invalid shared JPEG profile.")
workers = int(os.environ["TVSTREAM_HTJ2K_WORKERS"]) if mode == 5 else 4
if mode == 5 and (not 1 <= workers <= 4 or budget > 60):
    sys.exit("Invalid HTJ2K worker count or wire budget.")
config["htj2kWorkers"] = workers
motion = os.environ["JPEG_TILE_MOTION"]
if motion not in ("0", "1"):
    sys.exit("JPEG_TILE_MOTION must be 0 or 1.")
config["tileMotion"] = int(motion) if mode in (3, 4) else 0
config["sharedJpegAudio"] = audio
config["sharedJpeg"] = [config["receiver"], config["outputPort"], quality, mode, priority, config["fps"], budget]
''' + s[end:]
start = s.index('  destination=$(node -p', s.index('X264_RING=$(mktemp'))
end = s.index('\nelse\n  node stream.js', start)
s = s[:start] + '''  jpeg_args=$(node -p 'require("./config.json").sharedJpeg.join(" ")')
  jpeg_audio=$(node -p 'require("./config.json").sharedJpegAudio')
  JPEG_TILE_MOTION=$(node -p 'require("./config.json").tileMotion') \
  TVSTREAM_HTJ2K_WORKERS=$(node -p 'require("./config.json").htj2kWorkers') \
    ./jpeg-shared "$X264_RING" $jpeg_args "$DIRECT_PREVIEW_SECONDS" "$jpeg_audio" &''' + s[end:]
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
