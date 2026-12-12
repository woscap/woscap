#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
source_dir=${1:-"$root/build/jpegli/source"}
revision=c7d342c25d3587ac0110c915989ad94f414b6c8d
if [[ ! -d "$source_dir" ]]; then
  mkdir -p "$(dirname -- "$source_dir")"
  git clone https://github.com/google/jpegli.git "$source_dir"
  git -C "$source_dir" checkout --detach "$revision"
  git -C "$source_dir" submodule update --init --depth 1 -- third_party/highway third_party/libjpeg-turbo third_party/skcms
fi
source_dir=$(realpath -- "$source_dir")
[[ $(git -C "$source_dir" rev-parse HEAD) == "$revision" ]] || {
  printf 'Expected Jpegli revision %s\n' "$revision" >&2
  exit 1
}
out="$root/build/jpegli"
mkdir -p "$out"
podman run --rm --pull=never --network=none \
  -v "$source_dir:/src:ro,Z" -v "$here:/bench:ro,Z" -v "$out:/out:Z" \
  localhost/lg-tv-stream-codec-benchmark:latest sh -ec '
    cmake -S /bench -B /out/arm64-bench -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
      -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
      -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DJPEGLI_ENABLE_TOOLS=OFF \
      -DJPEGLI_ENABLE_BENCHMARK=OFF -DJPEGLI_ENABLE_SKCMS=ON -DJPEGLI_ENABLE_SJPEG=OFF \
      -DJPEGLI_ENABLE_JPEGLI_LIBJPEG=OFF -DBUILD_SHARED_LIBS=OFF
    cmake --build /out/arm64-bench --target jpegli-bench turbo-bench -j6
    aarch64-linux-gnu-nm -C /out/arm64-bench/jpegli-bench > /out/jpegli-symbols.txt
    for codec in jpegli turbo; do
      aarch64-linux-gnu-strip -o "/out/$codec-bench" "/out/arm64-bench/$codec-bench"
    done
  '
