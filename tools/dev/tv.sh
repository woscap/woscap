#!/usr/bin/env bash
# Build, install and control woscap on the TV.
#
# After any change, run this. It builds every part from the current source,
# installs it on the TV, and serves the matching player at localhost:45830:
#
#   tv.sh build-install [--no-player]
#
# The TV's address comes from TV_IP in .env (copy .env.example). To use another
# TV, set TV_IP in the environment or give an address after the command.
#
#   tv.sh check                        read-only: what is out of date, and where
#   tv.sh status | logs | ...          ask the running TV (paired client commands)
#   tv.sh player                       serve the player that is already built
#   tv.sh restart                      restart the TV's controller
#   tv.sh test [SUITE]                 host checks, no TV or SDK
#          host (default), go, browser, native, race, roles, fuzz, package IPK, container
#   tv.sh pair | discover              pair or find TVs
#
# Parts of build-install, for CI and releases:
#   tv.sh build-ipk [--ares]           build the complete TV package in Podman
#   tv.sh install [IPK]                install a package that is already built
#
# Advanced, for measuring or replacing single binaries (docs/development.md):
#   tv.sh wavelet-profile [30|60]      measure the installed wavelet sender on live HDMI
#   tv.sh deploy --keep-gpu | --gpu FILE | --wavelet DIR    replace some binaries
#   tv.sh rollback BACKUP_ID           undo a deploy
#   tv.sh build | capture | client | bootstrap | package    incremental builds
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

is_address() { [[ "${1:-}" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]]; }

# The environment wins over .env. Reads only this one setting; .env is not executed.
tv_address() {
    local tv=${TV_IP:-}
    if [[ -z "$tv" && -f "$root/.env" ]]; then
        tv=$(sed -n "s/^TV_IP=[\"']\{0,1\}\([^\"'[:space:]#]*\).*/\1/p" "$root/.env" | tail -n 1)
    fi
    if ! is_address "$tv"; then
        echo "Set the TV's IPv4 address once: cp .env.example .env, then edit TV_IP." >&2
        return 1
    fi
    printf '%s\n' "$tv"
}

# Give commands that need a TV the configured address unless one was typed.
case "${1:-help}" in
    build-install|check|deploy|install|restart|rollback|wavelet-profile|pair|browser|pointer-stream)
        if ! is_address "${2:-}" && [[ "${2:-}" != --help ]]; then
            tv=$(tv_address)
            set -- "$1" "$tv" "${@:2}"
        fi
        ;;
    help|--help|-h|bootstrap|build|build-ipk|capture|client|package|test|player|known|discover|interfaces|serve|worker|local) ;;
    *)
        if ! is_address "$1"; then
            tv=$(tv_address)
            set -- "$tv" "$@"
        fi
        ;;
esac

# PIDs of players started from this checkout, including replaced binaries.
running_players() {
    local proc exe args
    for proc in /proc/[0-9]*; do
        exe=$(readlink "$proc/exe" 2>/dev/null) || continue
        [[ "${exe% (deleted)}" == "$out/woscap" ]] || continue
        mapfile -d '' -t args 2>/dev/null < "$proc/cmdline" || continue
        [[ "${args[1]:-}" == player ]] && printf '%s\n' "${proc##*/}"
    done
    return 0
}

# Replace an older player from this checkout, so the page always matches the build.
serve_player() {
    [[ -x "$out/woscap" ]] || { echo "Build first with $0 build-install." >&2; exit 1; }
    local players attempt
    players=$(running_players)
    if [[ -n "$players" ]]; then
        echo "Stopping the previous player." >&2
        kill $players 2>/dev/null || :
        for attempt in {1..20}; do
            [[ -n "$(running_players)" ]] || break
            sleep 0.25
        done
    fi
    exec "$out/woscap" player "$@"
}

case "${1:-help}" in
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
    capture)
        exec "$here/tv-capture.sh"
        ;;
    client)
        go_in_container env CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="$stamp" -o ../build/paired/woscap ./cli/cmd/woscap
        python3 "$root/tools/release/build-site.py"
        printf '%s\n%s\n' "$out/woscap" "$root/build/site"
        ;;
    build-install)
        tv=$2
        [[ $# == 2 || ( $# == 3 && "$3" == --no-player ) ]] || { echo "Usage: $0 build-install [--no-player]" >&2; exit 2; }
        # Fail before the build, not after it.
        ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" true ||
            { echo "Cannot reach root@$tv over SSH. Check that the TV is on and TV_IP is right." >&2; exit 1; }
        ipk=$("$root/tools/tv-build/build.sh")
        "$here/tv-deploy.sh" install "$tv" "$ipk"
        [[ $# == 3 ]] || serve_player
        ;;
    player)
        serve_player "${@:2}"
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
