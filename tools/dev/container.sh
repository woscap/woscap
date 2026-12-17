#!/usr/bin/env bash
# The comparison image: the pinned tools plus FFmpeg with VMAF and the PC's GPU.
# Use it for codec sweeps and replays. Builds use tools/tv-build/run.sh instead.
#
#   tools/dev/container.sh image          build the image (the first time takes minutes)
#   tools/dev/container.sh exec CMD...    run a command in it, with the checkout mounted
#   tools/dev/container.sh shell [ARGS]   run bash ARGS in it
set -euo pipefail
run=$(cd -- "$(dirname -- "$0")/../tv-build" && pwd -P)/run.sh
command=${1:-}
shift || :
case "$command" in
  image) exec "$run" --dev --image ;;
  exec) exec "$run" --dev "$@" ;;
  shell) exec "$run" --dev bash "$@" ;;
  *)
    sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//' >&2
    exit 2
    ;;
esac
