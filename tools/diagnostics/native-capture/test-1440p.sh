#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
repo=$(cd -- "$here/../../.." && pwd)
sdk=${WEBOS_SDK:-"$repo/../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot"}
compiler="$sdk/bin/arm-webos-linux-gnueabi-g++"
tv=${1:-192.168.1.166}
mkdir -p "$repo/build/raw-1440p-capture"
result=$(mktemp -d "$repo/build/raw-1440p-capture/run.XXXXXX")

status=$("$repo/tools/dev/tv.sh" "$tv" status)
if [[ "$status" != '{"streaming":false}' ]]; then
    echo "Expected the paired TV to be idle. Status: $status" >&2
    exit 1
fi

"$compiler" -O3 -mcpu=cortex-a73 -mfloat-abi=softfp -mfpu=neon -Wall -Wextra -Werror \
    -I"$repo/apps/tv/capture" -fPIC -shared -DCAPTURE_PRELOAD "$here/raw-probe.cpp" \
    -ldl -lrt -o "$result/probe.so"

cat > "$result/run-tv.sh" <<'REMOTE'
#!/bin/sh
set -eu
lock=/var/lib/webosbrew/tv-stream/.capture-test.lock
recovery=/var/lib/webosbrew/tv-stream/.capture-recovery.lock
installed=/media/developer/apps/usr/palm/services/org.webosbrew.tvstream4k.service/tv-stream-capture
if [ -d "$recovery" ] || ! mkdir "$lock"; then
    echo "TV capture is busy." >&2
    exit 1
fi
cleanup() {
    rm -f "$lock/owner"
    rmdir "$lock"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
start=$(sed 's/^.*) //' "/proc/$$/stat" | awk '{print $20}')
printf '%s %s\n' "$$" "$start" > "$lock/owner"
[ ! -d "$recovery" ]

run() {
    name=$1
    settings=$2
    timeout -k 2 15 env TVSTREAM_RAW_PROBE="$settings:$name" LD_PRELOAD="$PWD/probe.so" \
        "$installed" > "$name.log" 2>&1 || :
}
run direct-1440p60 2560x1440:60:2:copy
run scaled-1440p30 3840x2160:30:2:scale
run scaled-1440p60 3840x2160:60:2:scale
dmesg | tail -n 400 > kernel.log
REMOTE

printf 'Saving capture logs and samples to %s\n' "$result"
tar -C "$result" -cf - probe.so run-tv.sh |
    ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" '
        set -eu
        stage=$(mktemp -d /tmp/tv-raw-1440p.XXXXXX)
        trap '\''rm -rf "$stage"'\'' EXIT
        cd "$stage"
        tar -xf -
        sh run-tv.sh
        tar -cf - *.log $(find . -maxdepth 1 -name "*.nv12")
    ' |
    tar -C "$result" -xf -

cat "$result"/direct-*.log "$result"/scaled-*.log
for fps in 30 60; do
    for frame in first last; do
        file="$result/scaled-1440p$fps-$frame.nv12"
        if [[ ! -f "$file" ]] || [[ $(wc -c < "$file") -ne 5529600 ]]; then
            echo "Missing or incomplete 1440p sample: $file" >&2
            exit 1
        fi
    done
done
