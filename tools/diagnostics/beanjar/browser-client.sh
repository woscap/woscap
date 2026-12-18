#!/usr/bin/env bash
# Run this inside Browser.Containerfile. Pairing words arrive on stdin.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
profile=$(mktemp -d)
chromium --headless --no-sandbox --disable-dev-shm-usage --no-first-run \
    --enable-unsafe-swiftshader --use-angle=swiftshader \
    --remote-debugging-port=0 --user-data-dir="$profile" about:blank \
    >"$profile/chromium.log" 2>&1 &
browser=$!
# Chromium subprocesses may still write to the profile while shutting down.
# Podman removes the container and its private profile after this script exits.
trap 'kill "$browser" 2>/dev/null || :; wait "$browser" 2>/dev/null || :' EXIT
for ((i=0; i<80; i++)); do
    if [[ -s $profile/DevToolsActivePort ]]; then
        read -r port <"$profile/DevToolsActivePort"
        node "$here/browser.mjs" "http://127.0.0.1:$port" "$@"
        exit
    fi
    kill -0 "$browser" 2>/dev/null || break
    sleep 0.25
done
cat "$profile/chromium.log" >&2
exit 1
