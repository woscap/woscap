#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
stage="$root/build/4k30-test"
bin="$root/build/native-capture"
target=${1:-root@192.168.1.166}
size=${2:-2560x1440}
out=$(mktemp -d "$bin/trace.XXXXXX")
runner=$(mktemp "$stage/test-capture-trace.XXXXXX")
sample="/tmp/tvstream-capture-trace-$BASHPID.nv12"
ssh_args=(-o BatchMode=yes -o ConnectTimeout=5)
trace_pid=
cleanup() {
  if [[ -n "$trace_pid" ]]; then
    kill "$trace_pid" 2>/dev/null || :
    wait "$trace_pid" 2>/dev/null || :
  fi
  rm -f -- "$runner"
  ssh "${ssh_args[@]}" "$target" "rm -f -- '$sample'" >/dev/null 2>&1 || :
}
trap cleanup EXIT
ssh "${ssh_args[@]}" "$target" 'test ! -d /var/lib/webosbrew/tv-stream/.capture-test.lock'
python3 - "$stage/test-sample.sh" "$runner" "$sample" <<'PY'
from pathlib import Path
import sys
s = Path(sys.argv[1]).read_text()
line = 'cp stream-sample.js "$run_dir/stream.js"'
assert s.count(line) == 1
Path(sys.argv[2]).write_text(s.replace(
    line, f"""sed 's|capture-sample.nv12|{sys.argv[3]}|' stream-sample.js > "$run_dir/stream.js" """))
PY
echo "Capture diagnostics in $out"
remote=$(cat <<'REMOTE'
set -e
dir=$(mktemp -d /tmp/tvstream-capture-trace.XXXXXX)
trap 'rm -rf -- "$dir"' EXIT
cd "$dir"
tar -xf -
timeout 4 ./query-arm32 || :
timeout 4 ./query-arm64 || :
service=/media/developer/apps/usr/palm/services/org.webosbrew.tvstream4k.service/hyperion-webos
pid=$(ps -ef | awk -v executable="$service" '$NF == executable { print $2; exit }')
test -n "$pid" || { echo "TV Stream test service is not running."; exit 1; }
./trace-arm64 "$pid" 19
REMOTE
)
tar -cf - -C "$bin" query-arm32 query-arm64 trace-arm64 |
  ssh "${ssh_args[@]}" "$target" "$remote" > "$out/ioctls.log" 2>&1 &
trace_pid=$!
for attempt in {1..50}; do
  if grep -q '^Tracing ' "$out/ioctls.log"; then break; fi
  if ! kill -0 "$trace_pid" 2>/dev/null; then cat "$out/ioctls.log"; exit 1; fi
  sleep .2
done
grep -q '^Tracing ' "$out/ioctls.log" || { cat "$out/ioctls.log"; exit 1; }
result=0
CAPTURE=local CAPTURE_PROBE=1 ENCODER=hardware STOP_PICCAP=1 STREAM_SIZE="$size" \
  STREAM_FPS=30 PICCAP_VSYNC=off HDMI_AUDIO=0 LATEST_FRAME=0 PLAYBACK=none \
  TVSTREAM_HDMI_INPUT=${TVSTREAM_HDMI_INPUT:-2} timeout --foreground -k 3 30 \
  bash "$runner" "$target" > "$out/capture.log" 2>&1 || result=$?
wait "$trace_pid"
trace_pid=
tail -7 "$out/capture.log"
exit "$result"
