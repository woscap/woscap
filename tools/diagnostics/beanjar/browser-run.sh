#!/usr/bin/env bash
# Start the built player and run the browser container against a disposable guest.
set -euo pipefail
if [[ $# != 5 ]]; then
    echo "Usage: $0 CONTAINER GUEST HOST_PLAYER_BINARY BROWSER_IMAGE mjpeg|mjpeg-tiles-adaptive" >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
export WOSCAP_BEANJAR_CONTAINER=$1 WOSCAP_BEANJAR_VM=$2 WOSCAP_BEANJAR_BIND=127.0.0.1
player=$3 image=$4 codec=$5
origin=http://localhost:45831
app=/media/developer/apps/usr/palm/applications/org.webosbrew.woscap
relay="$here/../../dev/beanjar-relay.py"
guest=(podman exec "$1" beanjar shell -T "$2" --)
log=$(mktemp -d)
player_pid='' relay_pid='' previous_origins=''
cleanup() {
    for pid in "$player_pid" "$relay_pid"; do
        if [[ -n $pid ]]; then
            kill "$pid" 2>/dev/null || :
            wait "$pid" 2>/dev/null || :
        fi
    done
    "${guest[@]}" "$app/manage.sh" pair-cancel >/dev/null 2>&1 || :
    if [[ -n $previous_origins ]]; then
        "${guest[@]}" "$app/bin/woscap-control" local "$app/.woscap-state" browser-origins \
            "$previous_origins" >/dev/null 2>&1 || :
    fi
    rm -rf -- "$log"
}
trap cleanup EXIT
"$player" player --port 45831 >"$log/player" 2>&1 &
player_pid=$!
python3 "$relay" 45821 45823 >"$log/relay" 2>&1 &
relay_pid=$!
for ((i=0; i<25; i++)); do
    kill -0 "$player_pid" "$relay_pid" 2>/dev/null || { cat "$log/player" "$log/relay" >&2; exit 1; }
    if curl --disable --silent --fail --max-time 1 --output /dev/null "$origin/version.json"; then
        break
    fi
    sleep 0.2
done
"${guest[@]}" "$app/manage.sh" client-url local >/dev/null
previous_origins=$("${guest[@]}" "$app/bin/woscap-control" local "$app/.woscap-state" browser-origins)
"${guest[@]}" "$app/bin/woscap-control" local "$app/.woscap-state" browser-origins \
    "[\"$origin\"]" >/dev/null
pair=$("${guest[@]}" "$app/manage.sh" pair)
invite=$(
    printf 'GET /?to=%s HTTP/1.0\r\nHost: 127.0.0.1:45831\r\n\r\n' "$origin" |
        timeout 8 python3 "$relay" --tcp 80 |
        awk 'tolower($1) == "location:" {sub(/\r$/, ""); print $2}'
)
if [[ $invite != "$origin"/'#'* ]]; then
    echo "Guest did not return a local player invitation" >&2
    exit 1
fi
if ! printf '%s\n' "$pair" | podman run --rm -i --pull=never --network host \
    --security-opt label=disable -v "$here:/test:ro" "$image" /test/browser-client.sh "$invite" "$codec"; then
    cat "$log/player" "$log/relay" >&2
    exit 1
fi
