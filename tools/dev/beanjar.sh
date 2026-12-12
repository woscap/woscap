#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
container=tv-stream-beanjar-lab
vm=b5
viewer=http://127.0.0.1:8059

if ! podman container exists "$container"; then
    printf 'The Beanjar trial container is missing. See docs/development.md for setup.\n' >&2
    exit 1
fi
if [[ $(podman inspect --format '{{.State.Running}}' "$container") != true ]]; then
    podman start "$container" >/dev/null
fi
if ! podman exec "$container" beanjar list --local |
    awk -v vm="$vm" '$1 == vm && $2 == "Running" { running = 1 } END { exit !running }'; then
    podman exec "$container" beanjar start "$vm"
fi

if ! podman exec "$container" python3 -c \
    'import socket; socket.create_connection(("127.0.0.1", 8059), timeout=1).close()' 2>/dev/null; then
    podman exec -d "$container" sh -c 'exec beanjar-web serve --hosts local > /work/web-viewer.log 2>&1' >/dev/null
fi

forward_port() {
    local unit=$1 address=$2 port=$3
    if ! systemctl --user is-active --quiet "$unit"; then
        systemd-run --user --unit="$unit" --collect \
            socat "TCP4-LISTEN:$port,bind=$address,reuseaddr,fork" \
            "EXEC:podman exec -i $container busybox nc $address $port"
    fi
}

forward_port tv-stream-beanjar-web 127.0.0.1 8059
forward_port tv-stream-beanjar-control 127.0.1.1 45820

for ((attempt = 0; attempt < 10; attempt++)); do
    token_file="$root/build/beanjar/config/beanjar/web.token"
    if [[ -s "$token_file" ]] && curl --silent --max-time 2 --output /dev/null "$viewer/"; then
        exec xdg-open "$viewer/?token=$(<"$token_file")"
    fi
    sleep 1
done
printf 'The Beanjar viewer did not start. Check build/beanjar/web-viewer.log.\n' >&2
exit 1
