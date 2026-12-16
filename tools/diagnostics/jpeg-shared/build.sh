#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
jpeg="$root/build/turbojpeg-quality"
out="$root/build/4k30-test/build"
sender=jpeg-shared
dimensions=()
default_jpeg_build=turbo-arm64
if [[ ${1:-} == --1440p ]]; then
  out="$root/build/1440p-stream"
  sender=jpeg-1440p
  dimensions=(-DWOSCAP_RING_WIDTH=2560 -DWOSCAP_RING_HEIGHT=1440)
  if [[ -f "$jpeg/turbo-clang23/libturbojpeg.a" ]]; then
    default_jpeg_build=turbo-clang23
  fi
fi
jpeg_build=${JPEG_BUILD:-$default_jpeg_build}
case "$jpeg_build" in
  turbo-arm64|turbo-clang|turbo-clang23) ;;
  *) echo "Unknown JPEG_BUILD" >&2; exit 2 ;;
esac
workers=${JPEG_WORKERS:-3}
[[ "$workers" =~ ^[234]$ ]] || { echo "JPEG_WORKERS must be 2, 3, or 4." >&2; exit 2; }
mkdir -p "$out"
podman run --rm --pull=never --network=none --security-opt label=disable -v "$here/..:/diag:ro" -v "$root/apps/tv/audio:/audio:ro" \
  -e JPEG_WORKERS="$workers" -e JPEG_BUILD="$jpeg_build" -e JPEG_SENDER="$sender" \
  -v "$jpeg:/jpeg:ro" -v "$out:/out" localhost/lg-woscap-codec-benchmark:latest sh -ec '
    aarch64-linux-gnu-gcc -O3 -Wall -Wextra -Werror -mtune=cortex-a73 -static -pthread \
      "$@" \
      -DWOSCAP_JPEG_SHARED -DWOSCAP_JPEG_WORKERS="$JPEG_WORKERS" -I/audio -I/diag/jpeg-shared -I/diag/jpeg-tiles -I/diag/direct-mjpeg -I/diag/x264-shared \
      -I/jpeg/libjpeg-turbo-2.1.4 -I"/jpeg/$JPEG_BUILD" \
      /diag/jpeg-shared/main.c /diag/direct-mjpeg/direct-mjpeg.c /diag/jpeg-tiles/tile-sender.c \
      "/jpeg/$JPEG_BUILD/libturbojpeg.a" -o "/out/$JPEG_SENDER"
    if [ "$JPEG_SENDER" = jpeg-shared ]; then
      aarch64-linux-gnu-gcc -O2 -Wall -Wextra -Werror -static -pthread \
        /audio/pcm-sender.c -o /out/pcm-sender
    fi
  ' sh "${dimensions[@]}"
