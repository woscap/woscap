#!/usr/bin/env bash
# Update woscap on an installed development TV over SSH. Run through tv.sh.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)

usage() {
    cat <<'USAGE'
Usage:
  tv.sh deploy TV_IP (--gpu FILE | --keep-gpu) [--no-build] [--dry-run]
  tv.sh deploy TV_IP --wavelet DIR [--dry-run]
  tv.sh install TV_IP [IPK] [--no-restart] [--dry-run]
  tv.sh restart TV_IP [--dry-run]
  tv.sh rollback TV_IP BACKUP_ID [--dry-run]

deploy    Development shortcut: rebuild and upload only the paired runtime,
          capture and 1440p encoders, then restart the controller. It does not
          update the 1080p senders, app files or version: use
          tv.sh build-install TV_IP to update every part. Choose the GPU
          sender explicitly: --gpu FILE uploads one built for the same capture
          revision, --keep-gpu leaves the TV's. --no-build uploads the
          existing outputs. --wavelet DIR instead uploads only the
          experimental senders pyro-shared and pyro-1440p from DIR with the existing controller and worker builds,
          and leaves capture and every other encoder alone.
install   Install a full IPK (default: the one tv.sh build-ipk made for
          appinfo.json's version), wait for the installer's result, then
          restart the controller. tv.sh build-install TV_IP builds and installs.
          --no-restart leaves the controller alone, as Homebrew Channel does,
          to test how the app replaces it.
restart   Restart the controller so it runs the installed binaries.
rollback  Restore the backup ID printed by deploy.

Every mode stops an active stream first, keeps a log in build/paired/tv-logs/
and ends with tools/dev/tv.sh check.
USAGE
}

if [[ $# -lt 2 || ${2:-} == --help ]]; then
    usage
    [[ ${2:-} == --help ]]
    exit
fi
mode=$1
tv=$2
shift 2
[[ "$mode" =~ ^(deploy|install|restart|rollback)$ ]] || { usage >&2; exit 2; }
backup=
gpu=
wavelet=
ipk=
build=true
keep_gpu=false
dry_run=false
restart=true
if [[ ! "$tv" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]]; then
    echo "Provide the TV's IPv4 address." >&2
    exit 2
fi
if [[ "$mode" == rollback ]]; then
    backup=${1:-}
    if [[ ! "$backup" =~ ^backup\.[[:alnum:]]{6}$ ]]; then
        echo "Provide the backup ID printed by deploy." >&2
        exit 2
    fi
    shift
fi
if [[ "$mode" == install && $# -gt 0 && "$1" != --* ]]; then
    ipk=$1
    shift
fi
while (( $# )); do
    case "$1" in
        --build)
            if [[ "$mode" == install ]]; then
                echo "install --build is gone: it repackaged old 1080p senders. Use tools/dev/tv.sh build-install $tv." >&2
                exit 2
            fi
            [[ "$mode" == deploy ]] || { usage >&2; exit 2; }
            ;;
        --no-build) [[ "$mode" == deploy ]] || { usage >&2; exit 2; }; build=false ;;
        --keep-gpu) [[ "$mode" == deploy ]] || { usage >&2; exit 2; }; keep_gpu=true ;;
        --dry-run) dry_run=true ;;
        --no-restart) [[ "$mode" == install ]] || { usage >&2; exit 2; }; restart=false ;;
        --wavelet)
            [[ "$mode" == deploy && $# -ge 2 && -n "$2" ]] || { usage >&2; exit 2; }
            wavelet=$2
            build=false
            shift
            ;;
        --gpu)
            [[ "$mode" == deploy && $# -ge 2 && -n "$2" ]] || { usage >&2; exit 2; }
            gpu=$2
            shift
            ;;
        *) usage >&2; exit 2 ;;
    esac
    shift
done

build_all() {
    "$here/tv.sh" build go capture x264 jpeg
}

if [[ "$mode" == deploy ]]; then
    if [[ -n "$wavelet" ]]; then
        [[ -z "$gpu" ]] || { echo "--wavelet does not replace the GPU H.264 sender." >&2; exit 2; }
        keep_gpu=true
    fi
    if [[ -z "$gpu" && "$keep_gpu" == false ]] || [[ -n "$gpu" && "$keep_gpu" == true ]]; then
        echo "Choose the GPU sender: --gpu FILE, or --keep-gpu to leave the TV's. See docs/handoff.md#builds." >&2
        exit 2
    fi
    echo "deploy updates only the paired runtime, capture and 1440p encoders. Use tv.sh build-install to update every part." >&2
    sources=(
        "$root/build/paired/woscap-control-arm64"
        "$root/build/paired/woscap-worker-arm64"
        "$root/build/paired/woscapd-arm32"
        "$root/build/paired/capture-1440p-arm32.so"
        "$root/build/1440p-stream/x264-shared"
        "$root/build/1440p-stream/jpeg-1440p"
        "$root/build/paired/tv-probe-arm32"
        "$root/apps/tv/probe/woscap-probe.sh"
    )
    targets=(bin/woscap-control bin/woscap-worker service/woscapd
             service/capture-1440p.so bin/x264-1440p bin/jpeg-1440p bin/tv-probe bin/woscap-probe)
    if [[ -n "$gpu" ]]; then
        sources+=("$gpu")
        targets+=(bin/gpu-shared)
    fi
    if [[ -n "$wavelet" ]]; then
        sources=("${sources[@]:0:2}" "$wavelet"/pyro-{shared,1440p})
        targets=("${targets[@]:0:2}" bin/pyro-{shared,1440p})
    fi
    if "$dry_run"; then
        printf 'TV %s\n' "$tv"
        "$build" && printf 'Build the paired tools, capture and 1440p encoders first.\n'
        "$keep_gpu" && printf 'Keep the GPU sender on the TV.\n'
        for i in "${!targets[@]}"; do
            printf '  %s -> %s\n' "${sources[i]}" "${targets[i]}"
        done
        exit 0
    fi
    if "$build"; then build_all; fi
    for source in "${sources[@]}"; do
        [[ -s "$source" ]] || { echo "Missing build artifact $source. Use deploy --build." >&2; exit 1; }
    done
elif [[ "$mode" == install ]]; then
    version=$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$root/apps/tv/webos-app/appinfo.json")
    [[ -n "$ipk" ]] || ipk="$root/build/tv/paired/org.webosbrew.woscap_${version}_all.ipk"
    if "$dry_run"; then
        printf 'TV %s\n' "$tv"
        printf 'Install %s, then restart the controller.\n' "$ipk"
        exit 0
    fi
    [[ -s "$ipk" ]] || { echo "Missing package $ipk. Build it with tools/dev/tv.sh build-ipk." >&2; exit 1; }
    # An incremental package (tv.sh package) must not be older than the outputs it holds.
    [[ "$ipk" != "$root/build/paired/"* ]] || for input in "$root"/build/paired/{woscap-control-arm64,woscap-worker-arm64,woscapd-arm32,capture-1440p-arm32.so,tv-probe-arm32} \
        "$root"/build/1440p-stream/{x264-shared,jpeg-1440p}; do
        if [[ -e "$input" && "$input" -nt "$ipk" ]]; then
            echo "$input is newer than $ipk. Package again, or use tv.sh build-install." >&2
            exit 1
        fi
    done
    package_version=$("$root/tools/tv-build/run.sh" --tools sh -ec '
        cat >/tmp/package.ipk
        ar p /tmp/package.ipk control.tar.gz | tar -xzO control
    ' <"$ipk" | sed -n 's/^Version: //p')
    [[ -n "$package_version" ]] || { echo "Cannot read the version in $ipk." >&2; exit 1; }
    printf 'Package %s, version %s\n' "$ipk" "$package_version"
elif "$dry_run"; then
    if [[ "$mode" == restart ]]; then
        printf 'Restart the woscap controller on %s.\n' "$tv"
    else
        printf 'Restore %s on %s and save a backup of the current binaries.\n' "$backup" "$tv"
    fi
    exit 0
fi

# Development updates stop an active stream without asking (docs/development.md).
# A stream is a running worker. Ask over SSH, so an unpaired PC can update
# the TV too, for example to test pairing itself.
workers() {
    ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" 'pidof woscap-worker || :'
}
running=$(workers) || { echo "Cannot reach root@$tv over SSH." >&2; exit 1; }
if [[ -n "$running" ]]; then
    echo "Stopping the active stream for this update."
    ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" \
        'for pid in $(pidof woscap-worker); do kill -TERM "$pid"; done' || :
    for attempt in $(seq 1 20); do
        sleep 0.5
        running=$(workers) || :
        [[ -z "$running" ]] && break
    done
fi
if [[ -n "$running" ]]; then
    echo "The TV must be idle. woscap-worker is still running: $running" >&2
    exit 1
fi

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cp "$here/tv-deploy-remote.sh" "$work/update.sh"
if [[ "$mode" == deploy ]]; then
    printf '%s\n' "${targets[@]}" > "$work/paths"
    for i in "${!targets[@]}"; do
        permissions=755
        [[ "${targets[i]}" != *.so ]] || permissions=644
        install -D -m "$permissions" "${sources[i]}" "$work/files/${targets[i]}"
    done
elif [[ "$mode" == install ]]; then
    cp "$ipk" "$work/package.ipk"
    printf '%s\n' "$package_version" > "$work/version"
    "$restart" || : > "$work/no-restart"
fi
logs="$root/build/paired/tv-logs"
mkdir -p "$logs"
log="$logs/$(date +%Y%m%d-%H%M%S)-$mode.log"

set +e
tar -C "$work" -cf - . | ssh -o BatchMode=yes -o ConnectTimeout=5 \
    -o ServerAliveInterval=5 -o ServerAliveCountMax=3 "root@$tv" "
        set -eu
        umask 077
        base=/media/developer/apps/.woscap-deploy
        mkdir -p \"\$base\"
        stage=\$(mktemp -d \"\$base/upload.XXXXXX\")
        trap 'rm -rf \"\$stage\"' EXIT
        tar -xf - -C \"\$stage\"
        sh \"\$stage/update.sh\" '$mode' \"\$stage\" '$backup' '$tv'
    " 2>&1 | tee "$log"
result=${PIPESTATUS[1]}
set -e
printf 'Log: %s\n' "$log"
(( result == 0 )) || exit "$result"
"$here/tv-check.sh" "$tv" || :
