#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
export TVSTREAM_DIRECT_MJPEG=1
client=${TVSTREAM_DESKTOP_BINARY:-"$root/build/desktop-deblock/tv-stream-desktop"}
if [[ ! -x "$client" ]]; then
  printf 'Desktop client is missing at %s. See docs/development.md for build instructions.\n' "$client" >&2
  exit 1
fi
exec "$client" "$here/desktop-sender.sh" "$@"
