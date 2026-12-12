#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
source_dir="$root/build/kvazaar-src"
out="$root/build/4k30-test/build"
test "$(git -C "$source_dir" rev-parse HEAD)" = f49af6386c9c7cddaa9d00e85cfe30cfe1d6a60f
mkdir -p "$out"
podman run --rm --pull=never --network=none \
  -v "$source_dir:/kvazaar:ro,Z" -v "$here/../x264-shared:/bench:ro,Z" -v "$out:/out:Z" \
  localhost/lg-tv-stream-encoder:latest sh -ec '
    cp -r /kvazaar/src /tmp/kv
    cd /tmp/kv
    sed -e s/@PROJECT_VERSION@/2.3.1/g -e s/@KVZ_COMPILER_STRING@/GCC/g \
      -e s/@CMAKE_BUILD_DATE@/benchmark/g version.h.in > version.h
    find . -name "*.c" ! -name encmain.c ! -name cli.c ! -name yuv_io.c \
      ! -path "./extras/*" ! -path "./threadwrapper/*" -print0 |
      xargs -0 -P 4 -n 1 sh -ec '"'"'
        aarch64-linux-gnu-gcc -O3 -DNDEBUG -DCMAKE_BUILD -DKVZ_DLL_EXPORTS \
          -I. -Iextras -Istrategies -pthread -c "$1" -o "${1%.c}.o"
      '"'"' sh
    aarch64-linux-gnu-gcc -O3 -I. -c extras/libmd5.c -o extras/libmd5.o
    find . -name "*.o" -exec aarch64-linux-gnu-ar rcs /tmp/libkvazaar.a {} +
    mkdir -p /tmp/pc /tmp/ffmpeg
    cat > /tmp/pc/kvazaar.pc <<PC
Name: kvazaar
Description: Kvazaar HEVC encoder
Version: 2.3.1
Libs: -L/tmp -lkvazaar -lm -pthread
Cflags: -I/tmp/kv
PC
    tar -C /src -cf /tmp/ffmpeg-src.tar --exclude="*.o" --exclude="*.a" .
    tar -C /tmp/ffmpeg -xf /tmp/ffmpeg-src.tar
    cd /tmp/ffmpeg
    make distclean >/dev/null
    PKG_CONFIG_LIBDIR=/tmp/pc ./configure --host-cc=gcc --arch=aarch64 --target-os=linux \
      --cross-prefix=aarch64-linux-gnu- --enable-cross-compile --disable-autodetect \
      --pkg-config=/usr/bin/pkg-config --pkg-config-flags=--static --extra-ldflags=-static \
      --disable-doc --disable-programs --disable-everything --enable-network \
      --enable-libkvazaar --enable-encoder=libkvazaar --enable-muxer=mpegts \
      --enable-bsf=hevc_mp4toannexb --enable-protocol=udp,file
    make -j4 libavformat/libavformat.a libavcodec/libavcodec.a libavutil/libavutil.a
    aarch64-linux-gnu-gcc -O3 -Wall -Wextra -Werror -DBENCH_KVAZAAR -static -I. /bench/encoder.c \
      -Wl,--start-group libavformat/libavformat.a libavcodec/libavcodec.a libavutil/libavutil.a \
      /tmp/libkvazaar.a -Wl,--end-group -lm -ldl -pthread -o /out/kvazaar-shared
  '
