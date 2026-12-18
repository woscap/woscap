#!/usr/bin/env bash
# Read-only check of every part of a development setup. Run through tv.sh:
#   tools/dev/tv.sh check TV_IP
# Reports the installed package version, whether the running controller is the
# installed binary, which TV files differ from the local builds, which GPU
# build the TV runs, and whether the paired helper and capture builds are
# older than their sources. Exits 1 when anything is out of date.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
tv=${1:-}
[[ "$tv" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]] || { echo "Usage: tv.sh check TV_IP" >&2; exit 2; }

stale=0
warn() { printf '  ! %s\n' "$*"; stale=1; }

remote=$(ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" '
    palm=/media/developer/apps/usr/palm
    app=$palm/applications/org.webosbrew.woscap
    service=$palm/services/org.webosbrew.woscap.service
    [ -d "$app/.woscap-state" ] && echo "paired yes" || echo "paired no"
    printf "version %s\n" "$(sed -n "s/.*\"version\":\"\([^\"]*\)\".*/\1/p" $palm/packages/org.webosbrew.woscap/packageinfo.json 2>/dev/null)"
    for proc in /proc/[0-9]*; do
        exe=$(readlink "$proc/exe" 2>/dev/null) || continue
        case "$exe" in "$app/bin/woscap-control"*)
            [ "$(tr "\000" "\n" < "$proc/cmdline" | sed -n 2p)" = serve ] || continue
            set -- $(md5sum "$proc/exe")
            case "$exe" in *"(deleted)") state=deleted ;; *) state=current ;; esac
            printf "controller %s %s %s\n" "${proc##*/}" "$state" "$1" ;;
        esac
    done
    cd "$app" && for f in bin/* bin/arm32/*; do [ -f "$f" ] || continue; set -- $(md5sum "$f"); printf "file %s %s\n" "$f" "$1"; done
    cd "$service" && for f in woscapd capture-1440p.so; do
        [ -f "$f" ] || continue; set -- $(md5sum "$f"); printf "file service/%s %s\n" "$f" "$1"
    done
') || { echo "Cannot reach root@$tv over SSH." >&2; exit 1; }

declare -A tv_md5=()
installed=
controller=
paired=
while read -r kind a b c; do
    case "$kind" in
        paired) paired=$a ;;
        version) installed=$a ;;
        controller) controller="$a $b $c" ;;
        file) tv_md5[$a]=$b ;;
    esac
done <<< "$remote"

version=$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$root/apps/tv/webos-app/appinfo.json")
printf 'TV %s\n' "$tv"
printf '  package: installed %s, appinfo.json %s\n' "${installed:-none}" "$version"
[[ "$installed" == "$version" ]] || warn "appinfo.json is $version; install it with tv.sh install $tv"

for ipk in "$root/build/tv/paired/org.webosbrew.woscap_${version}_"*.ipk; do
    [[ -f "$ipk" ]] || continue
    printf '  local package: %s (SHA-256 %s)\n' "${ipk#"$root"/}" "$(sha256sum < "$ipk" | cut -d' ' -f1)"
    if [[ -f "$ipk.build.json" ]]; then
        printf '  build evidence: %s\n' "${ipk#"$root"/}.build.json"
    fi
done


if [[ -z "$controller" && "$paired" == no ]]; then
    printf '  controller: not started yet; open woscap on the TV and choose Pair a device\n'
elif [[ -z "$controller" ]]; then
    warn "the controller is not running; start it with tv.sh restart $tv"
else
    read -r pid state running_md5 <<< "$controller"
    if [[ "$state" == deleted || "$running_md5" != "${tv_md5[bin/woscap-control]:-}" ]]; then
        warn "controller PID $pid runs a replaced binary; run tv.sh restart $tv, or open the TV app"
    else
        printf '  controller: PID %s runs the installed binary\n' "$pid"
    fi
fi

# TV file -> local build. tv.sh build-ipk writes the same paths under build/tv/;
# the incremental builds (deploy, tv.sh package) use build/ directly. Either
# copy matching counts.
declare -A local_file=(
    [bin/woscap-control]=build/paired/woscap-control-arm64
    [bin/woscap-worker]=build/paired/woscap-worker-arm64
    [service/woscapd]=build/paired/woscapd-arm32
    [service/capture-1440p.so]=build/paired/capture-1440p-arm32.so
    [bin/x264-1440p]=build/1440p-stream/x264-shared
    [bin/jpeg-1440p]=build/1440p-stream/jpeg-1440p
    [bin/x264-shared]=build/4k30-test/build/x264-shared
    [bin/jpeg-shared]=build/4k30-test/build/jpeg-shared
    [bin/htj2k-shared]=build/4k30-test/build/htj2k-shared
    [bin/pcm-sender]=build/4k30-test/build/pcm-sender
    [bin/pyro-shared]=build/pw-hybrid/pyro-shared
    [bin/pyro-1440p]=build/pw-hybrid/pyro-1440p
    [bin/tv-probe]=build/paired/tv-probe-arm32
    [bin/woscap-probe]=apps/tv/probe/woscap-probe.sh
    [bin/arm32/woscap-control]=build/paired/arm32/woscap-control
    [bin/arm32/woscap-worker]=build/paired/arm32/woscap-worker
    [bin/arm32/jpeg-shared]=build/paired/arm32/jpeg-shared
    [bin/arm32/pcm-sender]=build/paired/arm32/pcm-sender
)
for target in bin/woscap-control bin/woscap-worker service/woscapd \
    service/capture-1440p.so bin/x264-1440p bin/jpeg-1440p bin/x264-shared bin/jpeg-shared \
    bin/htj2k-shared bin/pcm-sender bin/pyro-shared bin/pyro-1440p bin/tv-probe bin/woscap-probe \
    bin/arm32/{woscap-control,woscap-worker,jpeg-shared,pcm-sender}; do
    source=${local_file[$target]}
    candidates=("$source")
    [[ "$source" == build/* ]] && candidates=("build/tv/${source#build/}" "$source")
    if [[ -z "${tv_md5[$target]:-}" ]]; then
        warn "$target is missing on the TV"
        continue
    fi
    found= matched=
    for candidate in "${candidates[@]}"; do
        [[ -f "$root/$candidate" ]] || continue
        found=$candidate
        if [[ "$(md5sum < "$root/$candidate" | cut -d' ' -f1)" == "${tv_md5[$target]}" ]]; then
            matched=$candidate
            break
        fi
    done
    if [[ -z "$found" ]]; then
        printf '  %s: no local build at %s\n' "$target" "${candidates[*]}"
    elif [[ -z "$matched" ]]; then
        warn "$target differs from ${candidates[*]}; run tv.sh build-install $tv"
    fi
done

if [[ -n "${tv_md5[bin/gpu-shared]:-}" ]]; then
    matches=()
    shopt -s nullglob
    for candidate in "$root"/build/tv/gpu-*/gpu-shared "$root"/build/gpu-*/gpu-shared "$root"/build/gpu-*/*/gpu-shared; do
        [[ "$(md5sum < "$candidate" | cut -d' ' -f1)" == "${tv_md5[bin/gpu-shared]}" ]] &&
            matches+=("${candidate#"$root"/}")
    done
    if (( ${#matches[@]} )); then
        printf '  gpu-shared: same as %s\n' "${matches[*]}"
    else
        printf '  gpu-shared: no local build matches the TV copy\n'
    fi
fi

# Local clients: rebuild when sources are newer than the binary.
newer_than() {
    local binary=$1
    shift
    [[ -e "$root/$binary" ]] || { echo "$root/(no build)"; return; }
    find "$@" -type f ! -path '*/.config/*' ! -path '*/build/*' ! -name '*_test.go' \
        -newer "$root/$binary" -print -quit 2>/dev/null
}
paired=$(newer_than build/paired/woscap "$root/apps" "$root/third_party/quic-go.patch")
[[ -z "$paired" ]] || warn "paired helper and TV runtime are older than ${paired#"$root"/}; run tv.sh build-ipk"
capture_build=build/paired/woscapd-arm32
[[ "$root/build/tv/paired/woscapd-arm32" -nt "$root/$capture_build" || ! -e "$root/$capture_build" ]] &&
    capture_build=build/tv/paired/woscapd-arm32
capture=$(newer_than "$capture_build" "$root/apps/tv/capture" \
    "$root/tools/diagnostics/x264-shared/shared-capture.c" "$root/tools/diagnostics/x264-shared/frame-ring.h")
[[ -z "$capture" ]] || warn "capture build is older than ${capture#"$root"/}; run tv.sh build-ipk"

if (( stale )); then
    printf 'Out of date: see the lines marked !\n'
    exit 1
fi
printf 'Everything matches the local builds.\n'
