#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
cd "$root"
revision=e60aa56d564d0c934289a51bea7d1bc4ec2bbc04
src=build/htj2k/OpenHTJ2K
if [[ ! -d "$src/.git" ]]; then
  git init "$src"
  git -C "$src" fetch --depth 1 https://github.com/osamu620/OpenHTJ2K.git "$revision"
  git -C "$src" checkout --detach FETCH_HEAD
fi
[[ $(git -C "$src" rev-parse HEAD) == "$revision" ]] || {
  echo "OpenHTJ2K source must be at $revision" >&2
  exit 1
}
mkdir -p build/4k30-test/build
podman run --rm --pull=never --network=none --security-opt label=disable \
  -v "$root:/repo" -w /repo localhost/lg-tv-stream-codec-benchmark:latest sh -ec '
    out=build/htj2k/aarch64
    cmake -S build/htj2k/OpenHTJ2K -B "$out" \
      -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
      -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ -DCMAKE_BUILD_TYPE=Release \
      -DBUILD_SHARED_LIBS=OFF -DOPENHTJ2K_BUILD_APPS=OFF \
      -DOPENHTJ2K_BUILD_TESTS=OFF -DCMAKE_DISABLE_FIND_PACKAGE_TIFF=ON -DENABLE_ARM_NEON=ON
    cmake --build "$out" -j4

    diag=tools/diagnostics
    jpeg=build/turbojpeg-quality
    headers="$jpeg/libjpeg-turbo-2.1.4"
    turbo="$jpeg/turbo-clang23"
    for src in jpeg-shared/main direct-mjpeg/direct-mjpeg jpeg-tiles/tile-sender; do
      aarch64-linux-gnu-gcc -O3 -Wall -Wextra -Werror -mcpu=cortex-a73 -pthread \
        -DTVSTREAM_HTJ2K_SHARED -DTVSTREAM_JPEG_SHARED -DTVSTREAM_JPEG_WORKERS=3 \
        -I"$diag/htj2k" -I"$diag/jpeg-shared" -I"$diag/jpeg-tiles" -I"$diag/direct-mjpeg" \
        -I"$diag/x264-shared" -I"$headers" -I"$turbo" -c "$diag/$src.c" -o "$out/${src##*/}.o"
    done
    core=build/htj2k/OpenHTJ2K/source/core
    aarch64-linux-gnu-g++ -std=gnu++17 -O3 -Wall -Wextra -Werror -mcpu=cortex-a73 -pthread \
      -I"$core/interface" -I"$diag/jpeg-tiles" -c "$diag/htj2k/sender.cpp" -o "$out/htj2k-sender.o"
    aarch64-linux-gnu-g++ -static -pthread "$out/main.o" "$out/direct-mjpeg.o" \
      "$out/tile-sender.o" "$out/htj2k-sender.o" "$out/libopenhtj2k.a" "$turbo/libturbojpeg.a" \
      -o build/4k30-test/build/htj2k-shared
  '
