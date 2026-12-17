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

image=$(tools/tv-build/run.sh --image)
run=(podman run --rm --pull=never --userns=keep-id --security-opt label=disable
     -v "$root/apps:/src/apps:ro"
     -v "$root/third_party:/src/third_party:ro" -v "$root/tools:/src/tools:ro"
     -v "$root/LICENSE:/src/LICENSE:ro" -v "$root/licenses:/src/licenses:ro"
     -v "$root/site:/src/site:ro"
     -v "$out:/src/build" -w /src -e HOME=/tmp -e GOCACHE=/src/build/cache
     -e GOMODCACHE=/src/build/modules)
"${run[@]}" "$image" tools/dev/go-modules.sh >&2
ipk=$("${run[@]}" --network=none "$image" bash -ec '
    umask 022
    make -j4 -f tools/tv-build/Makefile all site >&2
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
rm -rf "$root/build/site"
cp -r "$out/site" "$root/build/site"
package="$out/paired/${ipk##*/}"
# Git reads the checkout here; the image only sees the sources it builds.
dirty=$(git status --porcelain --untracked-files=normal)
"${run[@]}" --network=none "$image" python3 tools/tv-build/evidence.py "build/paired/${ipk##*/}" \
    "$(git rev-parse HEAD)" "${dirty:+dirty}"
printf '%s\n' "$package"
