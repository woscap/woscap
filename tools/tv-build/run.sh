#!/usr/bin/env bash
# Run a command in the pinned build image (Containerfile), so that nothing is
# built or tested with the PC's own compilers, interpreters or libraries.
#
#   run.sh [--tools] [--net] CMD...    --tools: the image without the codec libraries
#   run.sh [--tools] --image           build the image and print its ID
#   --browsers instead of --tools: the Chromium versions of old TVs (tv.sh test app)
#   --dev instead of --tools: the comparison image, with the PC's GPU (container.sh)
#
# The checkout is mounted at its own path and is the only host directory the
# command can see. There is no network without --net. Build scripts start with
#   [[ -n ${WOSCAP_BUILDER:-} ]] || exec PATH/run.sh "$0" "$@"
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
stage=builder
network=none
gpu=()
while :; do
    case "${1:-}" in
        --tools) stage=tools ;;
        --net) network= ;;
        --browsers) stage=browsers ;;
        --dev)
            stage=dev
            [[ ! -e /dev/dri ]] || gpu=(--device /dev/dri --group-add keep-groups)
            ;;
        *) break ;;
    esac
    shift
done
(( $# )) || { sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
[[ -z ${WOSCAP_BUILDER:-} ]] || exec "$@"

mkdir -p "$root/build/cache"
id=$(mktemp "$root/build/cache/image.XXXXXX")
trap 'rm -f "$id"' EXIT
# Unchanged images come from Podman's cache in about a second. A first build takes minutes.
log="$root/build/cache/image-$stage.log"
echo "Preparing the pinned build image (log: $log)" >&2
podman build --target "$stage" --iidfile "$id" -t "localhost/woscap-build:$stage" "$here" >"$log" 2>&1 || {
    tail -n 30 "$log" >&2
    exit 1
}
image=$(<"$id")
rm -f "$id"
if [[ $1 == --image ]]; then
    printf '%s\n' "$image"
    exit
fi
directory=$(pwd -P)
[[ "$directory/" == "$root/"* ]] || directory=$root
pass=()
for name in GPU_BUILD_DIR TV_WIDTH TV_HEIGHT TV_SENDER_ONLY H264_GPU_BINARY JPEG_WORKERS MALIOC \
    WOSCAP_FUZZ_SECONDS WOSCAP_GO_FUZZ_TIME; do
    [[ -z ${!name:-} ]] || pass+=(-e "$name")
done
exec podman run --rm -i --pull=never --userns=keep-id --security-opt label=disable ${network:+--network="$network"} \
    -v "$root:$root" -w "$directory" "${gpu[@]}" "${pass[@]}" -e HOME=/tmp \
    -e GOCACHE="$root/build/cache/go" -e GOMODCACHE="$root/build/cache/modules" "$image" "$@"
