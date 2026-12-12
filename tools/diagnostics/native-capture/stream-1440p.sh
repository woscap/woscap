#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
repo=$(cd -- "$here/../../.." && pwd)
shared="$repo/tools/diagnostics/x264-shared"
capture="$repo/apps/tv/capture"
sdk=${WEBOS_SDK:-"$repo/../tv-stream/build/sdk/arm-webos-linux-gnueabi_sdk-buildroot"}
toolchain="$sdk/bin/arm-webos-linux-gnueabi"
tv=${1:-192.168.1.166}
seconds=${STREAM_SECONDS:-15}
mbps=${STREAM_MBPS:-40}
port=${STREAM_PORT:-15840}
params=${X264_PARAMS:-deblock=1:cabac=1:keyint=30}
preview=${STREAM_PREVIEW:-0}
if [[ ! "$seconds" =~ ^([1-9]|[1-5][0-9]|60)$ ||
      ! "$mbps" =~ ^([1-9]|[1-7][0-9]|80)$ ||
      ! "$port" =~ ^[0-9]{1,5}$ ]] || (( 10#$port < 1024 || 10#$port > 65535 )); then
    echo "Use 1–60 seconds, 1–80 Mbps, and a UDP port from 1024 to 65535." >&2
    exit 2
fi
if [[ "$preview" == 1 ]]; then
    command -v ffplay >/dev/null
fi

status=$("$repo/tools/dev/tv.sh" "$tv" status)
if [[ "$status" != '{"streaming":false}' ]]; then
    echo "Expected the paired TV to be idle. Status: $status" >&2
    exit 1
fi
out="$repo/build/1440p-stream"
if [[ ! -x "$out/x264-shared" ]]; then
    "$shared/build-arm64.sh" --1440p
fi
result=$(mktemp -d "$out/run.XXXXXX")
flags=(-O3 -mcpu=cortex-a73 -mfloat-abi=softfp -mfpu=neon -Wall -Wextra -Werror -fPIC
       -DTVSTREAM_RING_WIDTH=2560 -DTVSTREAM_RING_HEIGHT=1440)
"$toolchain-gcc" "${flags[@]}" -c "$shared/shared-capture.c" -o "$result/ring.o"
"$toolchain-g++" "${flags[@]}" -std=c++17 -I"$shared" -Dmain=capture_main \
    -c "$capture/main.cpp" -o "$result/capture.o"
"$toolchain-g++" "${flags[@]}" -shared "$here/stream-capture-entry.cpp" "$result/capture.o" "$result/ring.o" \
    -ldl -lrt -o "$result/capture.so"
cp "$out/x264-shared" "$result/"
printf '%s\n' "$seconds" "$mbps" "$port" "$params:vbv-bufsize=$((mbps * 1000 / 15))" > "$result/settings"

cat > "$result/run-tv.sh" <<'REMOTE'
#!/bin/sh
set -eu
{
    read -r seconds
    read -r mbps
    read -r port
    read -r params
} < settings
receiver=${SSH_CONNECTION%% *}
lock=/var/lib/webosbrew/tv-stream/.capture-test.lock
recovery=/var/lib/webosbrew/tv-stream/.capture-recovery.lock
installed=/media/developer/apps/usr/palm/services/org.webosbrew.tvstream4k.service/tv-stream-capture
if [ -d "$recovery" ] || ! mkdir "$lock"; then
    echo "TV capture is busy." >&2
    exit 1
fi
sender=
capture=
cleanup() {
    for pid in "$capture" "$sender"; do
        if [ -n "$pid" ]; then
            kill -TERM "$pid" 2>/dev/null || :
            wait "$pid" 2>/dev/null || :
        fi
    done
    rm -f "$lock/owner"
    rmdir "$lock"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
start=$(sed 's/^.*) //' "/proc/$$/stat" | awk '{print $20}')
printf '%s %s\n' "$$" "$start" > "$lock/owner"
[ ! -d "$recovery" ]

: > ring
timeout -k 3 "$((seconds + 12))" env X264_DIRECT=1 ./x264-shared "$PWD/ring" \
    "frames://$receiver:$port" 30 "$mbps" 4 ultrafast zerolatency "$seconds" "$params" >&2 &
sender=$!
timeout -k 3 "$((seconds + 14))" env TVSTREAM_TEST_RING="$PWD/ring" \
    LD_PRELOAD="$PWD/capture.so" "$installed" >&2 &
capture=$!
wait "$sender"
sender=
REMOTE

printf 'Receiving 1440p H.264 on UDP %s. Recording and logs: %s\n' "$port" "$result"
: > "$result/stream.264"
python3 -u "$shared/frames-recv.py" "$port" "$result/stream.264" "$((seconds + 45))" \
    > "$result/receiver.log" 2>&1 &
receiver=$!
stop_receiver() {
    kill -TERM "$receiver" 2>/dev/null || :
    wait "$receiver" || :
}
trap stop_receiver EXIT
if [[ "$preview" == 1 ]]; then
    (
        tail -c +1 -f --sleep-interval=0.02 --pid="$receiver" "$result/stream.264" |
            ffplay -hide_banner -loglevel warning -autoexit -window_title "TV Stream 1440p30" \
                -x 1280 -y 720 -probesize 65536 -analyzeduration 100000 -f h264 -framerate 30 -i pipe:0
    ) > "$result/preview.log" 2>&1 &
    player=$!
fi
tar -C "$result" -cf - capture.so x264-shared run-tv.sh settings |
    ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" '
        set -eu
        stage=$(mktemp -d /tmp/tv-1440p-stream.XXXXXX)
        trap '\''rm -rf "$stage"'\'' EXIT
        cd "$stage"
        tar -xf -
        sh run-tv.sh
    ' 2>&1 | tee "$result/tv.log"
stop_receiver
trap - EXIT
if [[ "$preview" == 1 ]]; then
    wait "$player" || cat "$result/preview.log" >&2
fi
cat "$result/receiver.log"
ffprobe -v error -count_frames -select_streams v:0 \
    -show_entries stream=codec_name,width,height,nb_read_frames -of default=nw=1 "$result/stream.264"
ffmpeg -hide_banner -loglevel error -framerate 30 -f h264 -i "$result/stream.264" \
    -c:v copy -movflags +faststart "$result/stream.mp4"
