#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
legacy=${TVSTREAM_LEGACY_LAUNCHER:-"$root/../tv-stream/tv-stream.sh"}
run_legacy() {
  if [[ ! -x "$legacy" ]]; then
    printf 'Legacy TV launcher is missing at %s. Set TVSTREAM_LEGACY_LAUNCHER to its path.\n' "$legacy" >&2
    exit 1
  fi
  exec "$legacy" "$@"
}
args=("$@")
tv=${1:-}
if [[ -z "$tv" ]]; then exit 2; fi
shift
codec=h264
size=1280x720
quality=50
bitrate=20
input=
send_only=0
audio=1
shared_pcm=0
while (( $# )); do
  case "$1" in
    --list-inputs|--panel) run_legacy "${args[@]}" ;;
    --send-only) send_only=1; shift ;;
    --video-only) audio=0; shift ;;
    --shared-pcm) shared_pcm=1; shift ;;
    --codec|--resolution|--quality|--input|--bitrate)
      (( $# >= 2 )) || exit 2
      case "$1" in
        --codec) codec=$2 ;;
        --resolution)
          case "$2" in
            720p) size=1280x720 ;;
            1080p) size=1920x1080 ;;
            *) exit 2 ;;
          esac ;;
        --quality) quality=$2 ;;
        --bitrate) bitrate=$2 ;;
        --input) input=$2 ;;
      esac
      shift 2 ;;
    *) exit 2 ;;
  esac
done
if [[ "$send_only" == 1 && -n "${TVSTREAM_DIRECT_MJPEG:-}" ]]; then
  # The GUI owns the write end. EOF also arrives when the GUI is killed.
  sender_group=$$
  (
    while IFS= read -r; do :; done
    kill -TERM -- "-$sender_group" 2>/dev/null || :
  ) <&0 &
  exec </dev/null
fi
release_capture() {
  # 720p H.264 and the 1080p JPEG modes use separate TV capture services
  # (tvstream and tvstream4k). A service keeps HDMI capture after its session
  # ends, even after a stop request, and the other service then receives no
  # frames. Restart the other mode's service; webOS starts it on demand.
  ssh -n -o BatchMode=yes -o ConnectTimeout=5 "root@$tv" \
    "for p in \$(ps -ef | grep '[o]rg.webosbrew.$1.service/hyperion-webos' | awk '{print \$2}'); do kill \$p; done" || :
}

if [[ -z "${STREAM_RECEIVER:-}" ]]; then
  STREAM_RECEIVER=$(ip -j -4 route get "$tv" | python3 -c 'import json, sys; route = json.load(sys.stdin)[0]; print(route.get("prefsrc") or route["src"])')
fi
export STREAM_RECEIVER

# Run a video sender command and, when the client asked for shared PCM,
# send HDMI audio alongside it as separate raw PCM (as the JPEG modes do)
# rather than muxed into the video. The client plays it with its jitter
# buffer.
run_with_pcm() {
  local pcm= video status=0
  if [[ "$audio" == 1 && "$shared_pcm" == 1 ]]; then
    local pcm_sender=${TVSTREAM_PCM_SENDER:-"$root/build/4k30-test/build/pcm-sender"}
    if [[ ! -x "$pcm_sender" ]]; then
      echo "Build the PCM sender first: tools/diagnostics/jpeg-shared/build.sh" >&2
      exit 1
    fi
    scp -q -o BatchMode=yes "$pcm_sender" "root@$tv:/tmp/tvstream-pcm-sender"
    ssh -n -tt -o BatchMode=yes -o ServerAliveInterval=5 "root@$tv" \
      "exec /tmp/tvstream-pcm-sender $STREAM_RECEIVER $(( ${STREAM_PORT:-5600} + 1 ))" &
    pcm=$!
  fi
  "$@" &
  video=$!
  finish() {
    trap '' INT TERM
    kill -TERM "$video" $pcm 2>/dev/null || :
    wait "$video" $pcm 2>/dev/null || :
  }
  trap 'finish; exit 0' INT TERM
  wait "$video" || status=$?
  finish
  exit "$status"
}

if [[ "$send_only" == 1 && "$codec" == h264 ]]; then
  release_capture tvstream4k
  # The legacy launcher does not know --shared-pcm.
  legacy_args=()
  for argument in "${args[@]}"; do
    [[ "$argument" == --shared-pcm ]] || legacy_args+=("$argument")
  done
  if [[ "$audio" != 1 || "$shared_pcm" != 1 ]]; then
    run_legacy "${legacy_args[@]}"
  fi
  [[ -x "$legacy" ]] || run_legacy
  run_with_pcm "$legacy" "${legacy_args[@]}" --video-only
fi
if [[ "$send_only" == 1 && ( "$codec" == h264-software || "$codec" == h264-software-60 ) ]]; then
  export X264_TRANSPORT=${X264_TRANSPORT:-frames}
  case "$X264_TRANSPORT" in
    frames|mpegts) ;;
    *) echo "Unsupported X264_TRANSPORT: $X264_TRANSPORT (expected frames or mpegts)" >&2; exit 2 ;;
  esac
  release_capture tvstream
  fps=30
  encode_options=deblock=1:cabac=1
  if [[ "$codec" == h264-software-60 ]]; then
    fps=60
    encode_options=cabac=0:nf=1:merange=4
  fi
  export STREAM_FPS="$fps" X264_MBPS="$bitrate" X264_THREADS=4 X264_PRESET=ultrafast X264_TUNE=zerolatency
  vbv_kbit=$(( bitrate * 1000 * 2 / fps ))
  export X264_PARAMS=${X264_PARAMS:-$encode_options:intra-refresh=1:keyint=$fps:vbv-bufsize=$vbv_kbit}
  export STREAM_PORT=${STREAM_PORT:-5600}
  export TVSTREAM_HDMI_INPUT="$input" DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-86400}
  run_with_pcm "$here/../x264-shared/run.sh" "root@$tv"
fi
if [[ "$send_only" == 1 && "$codec" == h264-gpu-60 ]]; then
  # Same capture runner as x264, with the GPU encoder in place of x264-shared.
  # Whole-pixel motion costs no quality in games and saves 3 ms per frame.
  # qp=14 lets calm scenes use the spare bitrate.
  export X264_SHARED_BINARY=${H264_GPU_BINARY:-"$root/build/gpu-mpeg2/gpu-shared"}
  [[ -x "$X264_SHARED_BINARY" ]] || { echo "Build the GPU sender first: tools/diagnostics/gpu-mpeg2/build-gpu.sh" >&2; exit 1; }
  release_capture tvstream
  export X264_TRANSPORT=frames X264_DIRECT=0 X264_RT=0 X264_STATIC_HINTS=0 X264_SYNC_SEND=0
  export STREAM_FPS=60 X264_MBPS="$bitrate" X264_THREADS=3 X264_PARAMS=${H264_GPU_PARAMS:-half=0:qp=14}
  export STREAM_PORT=${STREAM_PORT:-5600}
  export TVSTREAM_HDMI_INPUT="$input" DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-86400}
  run_with_pcm "$here/../x264-shared/run.sh" "root@$tv"
fi
if [[ "$send_only" != 1 || ( "$codec" == mjpeg && "$audio" == 1 && "$shared_pcm" == 0 ) ]]; then
  run_legacy "${args[@]}"
fi
case "$codec" in
  mjpeg) mode=0 ;;
  mjpeg-optimized) mode=1 ;;
  mjpeg-adaptive) mode=2 ;;
  mjpeg-tiles) mode=3 ;;
  htj2k)
    mode=5
    [[ "$size" == 1920x1080 ]] || { echo "HTJ2K requires 1080p." >&2; exit 2; }
    [[ "$bitrate" =~ ^([1-9]|[1-5][0-9]|60)$ ]] ||
      { echo "HTJ2K wire budget must be 1–60 Mbps." >&2; exit 2; }
    export JPEG_SHARED_BINARY=${HTJ2K_SHARED_BINARY:-"$root/build/4k30-test/build/htj2k-shared"}
    [[ -x "$JPEG_SHARED_BINARY" ]] || { echo "Build the HTJ2K sender: tools/diagnostics/htj2k/build-arm64.sh" >&2; exit 1; }
    export JPEG_TARGET_MBPS="$bitrate"
    quality=100 ;;
  mjpeg-tiles-adaptive)
    # Leave room under the 92 Mbps pacing rate for audio and bursts.
    mode=4
    export JPEG_TARGET_MBPS=${JPEG_TARGET_MBPS:-60} ;;
  *) echo "Unsupported stream codec $codec" >&2; exit 2 ;;
esac
release_capture tvstream
if [[ "$size" == 1920x1080 ]]; then
  export JPEG_Q="$quality" JPEG_OPT="$mode" JPEG_AUDIO="$((audio && shared_pcm))" STREAM_PORT=${STREAM_PORT:-5600}
  export TVSTREAM_HDMI_INPUT="$input" DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-86400}
  exec "$here/../jpeg-shared/run.sh" "root@$tv"
fi
[[ "$mode" == 0 ]] || { echo "This JPEG mode requires 1080p." >&2; exit 2; }
export STOP_PICCAP=1 CAPTURE=local ENCODER=mjpeg STREAM_SIZE="$size" STREAM_FPS=60
export HDMI_AUDIO=0 PICCAP_VSYNC=off LATEST_FRAME=0 MJPEG_QUALITY="$quality" PLAYBACK=none
# test-direct.sh accepts at most 999 s; it is not patched like the 1080p runners.
export TVSTREAM_HDMI_INPUT="$input" DIRECT_PREVIEW_SECONDS=${DIRECT_PREVIEW_SECONDS:-999}
exec "$root/build/4k30-test/test-direct.sh" "root@$tv"
