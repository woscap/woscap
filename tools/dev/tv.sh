#!/usr/bin/env bash
# Build, package, update and control woscap on the TV.
#
# The three everyday commands (see docs/development.md):
#   tv.sh build-ipk                    build the complete TV package in Podman
#   tv.sh build-install TV_IP          build-ipk, then install it on the TV
#   tv.sh client                       build the PC helper and the browser site
#   tv.sh wavelet-dev TV_IP            build and deploy wavelet, then serve the local player
#   tv.sh wavelet-profile TV_IP [30|60]  measure the installed wavelet sender on live HDMI
#
#   tv.sh build | capture              build paired tools and/or capture (WEBOS_SDK for capture)
#   tv.sh bootstrap                    pull the Go image for client/build/test container
#   tv.sh test [SUITE]                  host checks, no TV or SDK
#          host (default), go, browser, native, race, roles, fuzz, package IPK, container
#   tv.sh build-ipk [--ares]          build a complete TV package in Podman
#   tv.sh package [--ares]            package existing outputs with H264_GPU_BINARY
#   tv.sh check TV_IP                  read-only: what is out of date, and where
#   tv.sh deploy TV_IP [--build] [--gpu FILE]   update binaries over SSH
#   tv.sh install TV_IP [IPK] [--build --gpu FILE]  install an IPK and restart
#   tv.sh restart TV_IP                restart the controller
#   tv.sh rollback TV_IP BACKUP_ID     undo a deploy
#   tv.sh TV_IP status | logs | ...    paired client commands (woscap)
#   tv.sh pair TV_IP | discover        pair or find TVs
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
out="$root/build/paired"
image=docker.io/library/golang:1.26
# The package version, stamped into every Go binary (apps/internal/buildinfo/version.go).
version=$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$root/apps/tv/webos-app/appinfo.json")
stamp="-X woscap/internal/buildinfo.Version=$version"
go_in_container() {
    if ! podman image exists "$image"; then
        echo "Go image unavailable. Run $0 bootstrap." >&2
        return 1
    fi
    mkdir -p "$out/cache" "$out/modules" "$out/home"
    podman run --rm --pull=never --userns=keep-id --security-opt label=disable \
        -v "$root:$root" -w "$root/apps" \
        -e HOME="$out/home" -e GOTELEMETRY=off \
        -e GOCACHE="$out/cache" -e GOMODCACHE="$out/modules" "$image" \
        sh -ec '"$0"; exec "$@"' "$root/tools/dev/quic-go.sh" "$@"
}

build_go_apps() {
    go_in_container env STAMP="$stamp" sh -ec '
        CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="$STAMP" -o ../build/paired/woscap ./cli/cmd/woscap
        CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $STAMP" -o ../build/paired/woscap-control-arm64 ./tv/control
        CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $STAMP" -o ../build/paired/woscap-worker-arm64 ./tv/worker
    '
}

case "${1:-}" in
    deploy|install|restart|rollback)
        exec "$here/tv-deploy.sh" "$@"
        ;;
    wavelet-profile)
        exec bash "$root/tools/diagnostics/pyrowave-hybrid/profile-tv.sh" "${@:2}"
        ;;
    build)
        build_go_apps
        "$here/tv-capture.sh"
        ;;
    wavelet-dev)
        [[ $# == 2 && "$2" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]] || {
            echo "Usage: $0 wavelet-dev TV_IP" >&2
            exit 2
        }
        cd "$root"
        # Check before touching the TV. The player owns this port until Ctrl+C.
        python3 - <<'PY'
import errno
import socket

with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        listener.bind(("127.0.0.1", 45830))
    except OSError as error:
        if error.errno == errno.EADDRINUSE:
            raise SystemExit("Port 45830 is in use. Stop the existing player, then rerun wavelet-dev.")
        raise
PY
        wavelet="$root/tools/diagnostics/pyrowave-hybrid"
        bash "$wavelet/browser/build.sh" "$root/apps/player/web/pyro.wasm"
        build_go_apps
        bash "$wavelet/build.sh" --live
        "$here/tv-check.sh" "$2" || :
        "$here/tv-deploy.sh" deploy "$2" --wavelet "$root/build/pw-hybrid"
        exec "$out/woscap" player
        ;;
    capture)
        exec "$here/tv-capture.sh"
        ;;
    client)
        go_in_container env CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="$stamp" -o ../build/paired/woscap ./cli/cmd/woscap
        python3 "$root/tools/release/build-site.py"
        printf '%s\n%s\n' "$out/woscap" "$root/build/site"
        ;;
    build-install)
        [[ $# == 2 ]] || { echo "Usage: $0 build-install TV_IP" >&2; exit 2; }
        ipk=$("$root/tools/tv-build/build.sh")
        exec "$here/tv-deploy.sh" install "$2" "$ipk"
        ;;
    check)
        exec "$here/tv-check.sh" "${@:2}"
        ;;
    help|--help|-h)
        sed -n '2,/^set -/ { /^#/p; }' "$0" | sed 's/^# \{0,1\}//'
        ;;
    bootstrap)
        exec podman pull "$image"
        ;;
    test)
        if [[ ${2:-} == container && $# == 2 ]]; then
            go_in_container go test -mod=readonly ./...
        else
            exec "$here/tv-test.sh" "${@:2}"
        fi
        ;;
    build-ipk|package)
        if (( $# > 2 )) || [[ $# == 2 && $2 != --ares ]]; then
            echo "Usage: $0 $1 [--ares]" >&2
            exit 2
        fi
        if [[ $1 == build-ipk ]]; then
            exec "$root/tools/tv-build/build.sh" "${@:2}"
        fi
        if [[ ${2:-} == --ares ]] && ! command -v ares-package >/dev/null; then
            echo "Install ares-cli-rs and put ares-package on PATH." >&2
            exit 1
        fi
        exec "$here/tv-package.sh" "${@:2}"
        ;;
    *)
        [[ -x "$out/woscap" ]] || { echo "Build the paired client first with $0 build." >&2; exit 1; }
        exec "$out/woscap" "$@"
        ;;
esac
