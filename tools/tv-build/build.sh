#!/usr/bin/env bash
# Host entry point for tv.sh build-ipk. Keep experimental outputs separate.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
cd "$root"
[[ $(uname -m) == x86_64 ]] || { echo 'The TV builder requires Linux x86-64.' >&2; exit 1; }
out="$root/build/tv"
mkdir -p "$out/paired"
exec 9>"$out/.lock"
flock -n 9 || { echo "Another TV build is running in $out" >&2; exit 1; }

image=localhost/woscap-builder
podman build --iidfile "$out/image.id" -t "$image" tools/tv-build >&2
image=$(<"$out/image.id")
run=(podman run --rm --pull=never --userns=keep-id --security-opt label=disable
     -v "$root/apps/paired:/src/apps/paired:ro" -v "$root/apps/tv:/src/apps/tv:ro"
     -v "$root/third_party:/src/third_party:ro" -v "$root/tools:/src/tools:ro"
     -v "$root/LICENSE:/src/LICENSE:ro" -v "$root/licenses:/src/licenses:ro"
     -v "$out:/src/build" -w /src -e HOME=/tmp -e GOCACHE=/src/build/cache
     -e GOMODCACHE=/src/build/modules)
"${run[@]}" "$image" sh -ec 'tools/dev/quic-go.sh && cd apps/paired && go mod download && go mod verify' >&2
ipk=$("${run[@]}" --network=none "$image" bash -ec '
    umask 022
    make -j4 -f tools/tv-build/Makefile >&2
    ipk=$(H264_GPU_BINARY=/src/build/gpu-mpeg2/gpu-shared tools/dev/tv-package.sh "$@")
    python3 tools/tv-build/verify.py "$ipk"
    cd "$(dirname "$ipk")"
    sha256sum "$(basename "$ipk")" >"$(basename "$ipk").sha256"
    echo "$ipk"
' bash "$@")
# The PC helper must speak the same protocol as the TV's controller and worker:
# install the one this build made, and stage the browser site from the same tree.
mkdir -p "$root/build/paired"
cp -f "$out/paired/woscap" "$root/build/paired/woscap.new"
mv -f "$root/build/paired/woscap.new" "$root/build/paired/woscap"
python3 "$root/tools/release/build-site.py" >&2
package="$out/paired/${ipk##*/}"
python3 tools/tv-build/evidence.py "$package"
printf '%s\n' "$package"
