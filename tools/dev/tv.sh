#!/usr/bin/env bash
# Build, package, update and control woscap on the TV.
#
# The three everyday commands (see docs/development.md):
#   tv.sh build-ipk                    build the complete TV package in Podman
#   tv.sh build-install TV_IP          build-ipk, then install it on the TV
#   tv.sh client                       build the PC helper and the browser site
#
#   tv.sh build | test | capture       build or test the paired tools (needs WEBOS_SDK)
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
# The package version, stamped into every Go binary (apps/paired/version.go).
version=$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$root/apps/tv/webos-app/appinfo.json")
stamp="-X main.version=$version"
go_in_container() {
    mkdir -p "$out/cache" "$out/modules" "$out/home"
    podman run --rm --pull=never --userns=keep-id --security-opt label=disable \
        -v "$root:$root" -w "$root/apps/paired" \
        -e HOME="$out/home" -e GOTELEMETRY=off \
        -e GOCACHE="$out/cache" -e GOMODCACHE="$out/modules" "$image" \
        sh -ec '"$0"; exec "$@"' "$root/tools/dev/quic-go.sh" "$@"
}
case "${1:-}" in
    deploy|install|restart|rollback)
        exec "$here/tv-deploy.sh" "$@"
        ;;
    build)
        go_in_container env STAMP="$stamp" sh -ec '
            CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="$STAMP" -o ../../build/paired/woscap .
            CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $STAMP" -tags tvcontrol -o ../../build/paired/woscap-control-arm64 .
            CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $STAMP" -tags tvworker -o ../../build/paired/woscap-worker-arm64 .
        '
        "$here/tv-capture.sh"
        ;;
    capture)
        exec "$here/tv-capture.sh"
        ;;
    client)
        go_in_container env CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="$stamp" -o ../../build/paired/woscap .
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
    test)
        go_in_container go test -mod=readonly ./...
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
