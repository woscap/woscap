#!/usr/bin/env bash
# Download and verify the Go modules, and stage the patched quic-go. Go builds
# and tests run without a network, so run this first.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$here/../tv-build/run.sh" --tools --net "$here/go-modules.sh"
"$here/quic-go.sh"
cd "$here/../../apps"
go mod download
go mod verify
