#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
source_dir=${1:-"$root/build/vc2/FFmpeg"}
if [[ ! -d "$source_dir" ]]; then
  mkdir -p "$(dirname -- "$source_dir")"
  git clone --depth 1 --branch n8.1.2 https://github.com/FFmpeg/FFmpeg.git "$source_dir"
fi
source_dir=$(realpath -- "$source_dir")
revision=38b88335f99e76ed89ff3c93f877fdefce736c13
[[ $(git -C "$source_dir" rev-parse HEAD) == "$revision" ]] || {
  printf 'Expected FFmpeg revision %s\n' "$revision" >&2
  exit 1
}
if git -C "$source_dir" apply --check "$here/ffmpeg-haar-neon.patch"; then
  git -C "$source_dir" apply "$here/ffmpeg-haar-neon.patch"
else
  git -C "$source_dir" apply --reverse --check "$here/ffmpeg-haar-neon.patch"
fi
out="$root/build/vc2"
mkdir -p "$out"
podman run --rm --pull=never --network=none \
  -v "$source_dir:/source:ro,Z" -v "$out:/out:Z" -w /out \
  localhost/lg-tv-stream-codec-benchmark:latest sh -ec '
    mkdir -p arm64
    cd arm64
    /source/configure --arch=aarch64 --target-os=linux --cross-prefix=aarch64-linux-gnu- \
      --enable-cross-compile --enable-neon --disable-autodetect --disable-doc --disable-debug \
      --disable-programs --enable-ffmpeg --disable-everything --disable-network \
      --enable-protocol=file --enable-demuxer=rawvideo --enable-decoder=rawvideo \
      --enable-encoder=vc2 --enable-muxer=dirac --enable-filter=scale,format \
      --extra-ldflags=-static --extra-cflags=-O3
    make -j4 ffmpeg
    aarch64-linux-gnu-objdump -d libavcodec/vc2enc_dwt.o > ../haar-disassembly.txt
    aarch64-linux-gnu-strip -o ../ffmpeg-vc2 ffmpeg
  '
