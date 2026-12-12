#!/usr/bin/env bash
# Cross-compile the yah264 CLI as a static AArch64 binary for the LG B5.
# Expects a checkout in build/yah264/src (pin the revision you test).
# Output: build/yah264/yah264.
#
# Uses Debian Trixie (GCC 14, Meson 1.7): yah264's NEON dot-product kernels
# use per-function target attributes that GCC 12 cannot inline. The B5's
# Cortex-A73 has no dot-product unit, so those kernels never run there;
# runtime CPU detection keeps it on plain NEON.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../../.." && pwd)
src="$root/build/yah264/src"
out="$root/build/yah264"
[[ -d "$src" ]] || { echo "Clone yah264 into $src first." >&2; exit 1; }
podman run --rm --pull=never -v "$src:/src:ro,Z" -v "$out:/out:Z" \
  docker.io/library/debian:trixie-slim sh -ec '
    apt-get -qq update >/dev/null
    apt-get -qq install -y --no-install-recommends gcc-aarch64-linux-gnu libc6-dev-arm64-cross \
      binutils-aarch64-linux-gnu meson ninja-build >/dev/null 2>&1
    cat > /tmp/cross.txt <<CROSS
[binaries]
c = '"'"'aarch64-linux-gnu-gcc'"'"'
ar = '"'"'aarch64-linux-gnu-ar'"'"'
strip = '"'"'aarch64-linux-gnu-strip'"'"'
[host_machine]
system = '"'"'linux'"'"'
cpu_family = '"'"'aarch64'"'"'
cpu = '"'"'cortex-a73'"'"'
endian = '"'"'little'"'"'
[built-in options]
c_args = ['"'"'-mtune=cortex-a73'"'"']
c_link_args = ['"'"'-static'"'"']
CROSS
    meson setup /tmp/build /src --cross-file /tmp/cross.txt --buildtype=release -Ddefault_library=static \
      -Dsve=disabled -Dgpu=disabled -Dvideotoolbox=disabled >/tmp/setup.log || { tail -30 /tmp/setup.log; exit 1; }
    ninja -C /tmp/build cli/y264 >/tmp/ninja.log 2>&1 || { grep -E "error|FAILED" /tmp/ninja.log | head -20; exit 1; }
    aarch64-linux-gnu-gcc --version | head -1
    cp /tmp/build/cli/y264 /out/yah264
    aarch64-linux-gnu-strip /out/yah264
  '
file "$out/yah264"
