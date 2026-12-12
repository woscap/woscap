#!/usr/bin/env bash
# record-1440p.sh: save 45 raw 2560x1440 NV12 HDMI pictures (30 fps, after 2 s of
# warm-up) to build/gpu-1440/clips/live.nv12. Same capture path, locks and cleanup as
# tools/diagnostics/native-capture/stream-1440p.sh, with ring-record as the consumer.
set -euo pipefail
repo=$(pwd)
shared="$repo/tools/diagnostics/x264-shared" capture="$repo/apps/tv/capture"
sdk=${WEBOS_SDK:-"$repo/../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot"}
tc="$sdk/bin/arm-webos-linux-gnueabi" tv=192.168.1.166
status=$(tools/dev/tv.sh $tv status)
[[ "$status" == '{"streaming":false}' ]] || { echo "TV not idle: $status" >&2; exit 1; }
work=$(mktemp -d "$repo/build/gpu-1440/record.XXXXXX")
flags=(-O3 -mcpu=cortex-a73 -mfloat-abi=softfp -mfpu=neon -Wall -Wextra -Werror -fPIC
       -DTVSTREAM_RING_WIDTH=2560 -DTVSTREAM_RING_HEIGHT=1440)
"$tc-gcc" "${flags[@]}" -c "$shared/shared-capture.c" -o "$work/ring.o"
"$tc-g++" "${flags[@]}" -std=c++17 -I"$shared" -Dmain=capture_main -c "$capture/main.cpp" -o "$work/capture.o"
"$tc-g++" "${flags[@]}" -shared tools/diagnostics/native-capture/stream-capture-entry.cpp "$work/capture.o" "$work/ring.o" \
    -ldl -lrt -o "$work/capture.so"
"$tc-gcc" -O2 -mcpu=cortex-a73 -Wall -Wextra -DTVSTREAM_RING_WIDTH=2560 -DTVSTREAM_RING_HEIGHT=1440 -DRECORD_FRAMES=45 \
    tools/diagnostics/gpu-mpeg2/ring-record.c -o "$work/ring-record"

cat > "$work/run-tv.sh" <<'REMOTE'
#!/bin/sh
set -eu
lock=/var/lib/webosbrew/tv-stream/.capture-test.lock
recovery=/var/lib/webosbrew/tv-stream/.capture-recovery.lock
installed=/media/developer/apps/usr/palm/services/org.webosbrew.tvstream4k.service/tv-stream-capture
if [ -d "$recovery" ] || ! mkdir "$lock"; then echo "TV capture is busy." >&2; exit 1; fi
recorder= capture=
cleanup() {
    for pid in "$capture" "$recorder"; do
        [ -n "$pid" ] && { kill -TERM "$pid" 2>/dev/null || :; wait "$pid" 2>/dev/null || :; }
    done
    rm -f "$lock/owner"; rmdir "$lock"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
start=$(sed 's/^.*) //' "/proc/$$/stat" | awk '{print $20}')
printf '%s %s\n' "$$" "$start" > "$lock/owner"
rm -f /tmp/ring-record.nv12
: > ring
timeout -k 3 25 ./ring-record "$PWD/ring" &
recorder=$!
timeout -k 3 27 env TVSTREAM_TEST_RING="$PWD/ring" LD_PRELOAD="$PWD/capture.so" "$installed" >&2 &
capture=$!
wait "$recorder"
recorder=
REMOTE

echo "Recording starts in about 2 seconds; 2 s warm-up, then 1.5 s recorded."
tar -C "$work" -cf - capture.so ring-record run-tv.sh | ssh -o BatchMode=yes -o ConnectTimeout=5 root@$tv '
    set -eu
    stage=$(mktemp -d /tmp/tv-1440p-record.XXXXXX)
    trap '\''rm -rf "$stage"'\'' EXIT
    cd "$stage"; tar -xf -; sh run-tv.sh' 2>&1 | tee "$work/tv.log"
ssh -o BatchMode=yes root@$tv 'cat /tmp/ring-record.nv12 && rm -f /tmp/ring-record.nv12' > build/gpu-1440/clips/live.nv12
echo "Saved $(( $(stat -c %s build/gpu-1440/clips/live.nv12) / 5529600 )) pictures to build/gpu-1440/clips/live.nv12"
