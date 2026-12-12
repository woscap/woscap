#!/usr/bin/env bash
# Build with Podman and run in a Distrobox based on the same image.
#
#   tools/dev/desktop.sh image          build the image from .devcontainer/Dockerfile
#   tools/dev/desktop.sh build          configure and compile into build/desktop-container
#   tools/dev/desktop.sh run-paired [TV_IP]  run against a paired Homebrew app
#   tools/dev/desktop.sh shell [ARGS]   open a shell (or run bash ARGS) in that distrobox
#   tools/dev/desktop.sh exec CMD...    run a command in the image with the repo mounted
#
# Run from the repository root.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
image=${TVSTREAM_DEV_IMAGE:-localhost/tv-stream-desktop-dev:latest}
box=${TVSTREAM_DEV_BOX:-tv-stream-desktop}
build_dir="$root/build/desktop-container"
clean_path=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin

in_image() {
  # Mount the repository at its host path so CMake caches stay valid in
  # the distrobox, which sees the same paths. Labels are disabled instead
  # of relabelling the whole checkout.
  podman run --rm --pull=never --userns=keep-id --security-opt label=disable --network=host \
    -v "$root:$root" -w "$root" -e HOME=/tmp "$image" "$@"
}

image_exists() { podman image exists "$image"; }

box_matches_image() {
  local box_image current
  box_image=$(podman inspect --format '{{.Image}}' "$box" 2>/dev/null) || return 1
  current=$(podman image inspect --format '{{.Id}}' "$image")
  [[ "$box_image" == "$current" ]]
}

ensure_box() {
  image_exists || { echo "Build the image first: $0 image" >&2; exit 1; }
  if ! box_matches_image; then
    if podman container exists "$box"; then
      echo "Recreating distrobox $box for the updated image." >&2
      distrobox rm --force "$box" >/dev/null
    fi
    distrobox create --yes --name "$box" --image "$image" >/dev/null
  fi
}

in_box() {
  ensure_box
  # A clean PATH keeps Homebrew and other host tools out of the client's
  # environment; distrobox would otherwise inherit them from the login shell.
  distrobox enter "$box" -- env -u LD_LIBRARY_PATH -u PKG_CONFIG_PATH PATH="$clean_path" "$@"
}

command=${1:-}
shift || :
case "$command" in
  image)
    podman build -t "$image" -f "$root/.devcontainer/Dockerfile" "$root/.devcontainer"
    ;;
  build)
    image_exists || { echo "Build the image first: $0 image" >&2; exit 1; }
    in_image sh -ec "
      cmake -S apps/desktop -B '$build_dir' -G Ninja -DCMAKE_BUILD_TYPE=Release
      cmake --build '$build_dir'
    "
    ;;
  run)
    # The unpaired SSH launcher sent media in plain UDP over the network.
    echo "desktop.sh run was removed; pair the TV and use: $0 run-paired [TV_IP]" >&2
    exit 2
    ;;
  run-paired)
    [[ -x "$build_dir/tv-stream-desktop" && -x "$root/build/paired/tv-stream-connect" ]] || {
      echo "Build the desktop and paired client with $0 build and tools/dev/tv.sh build." >&2
      exit 1
    }
    in_box env TVSTREAM_PAIRED=1 TVSTREAM_WATCH_PARENT=1 \
      TVSTREAM_H264_SLICES="${TVSTREAM_H264_SLICES:-1}" \
      H264_GPU_PARAMS="${H264_GPU_PARAMS:-}" X264_TRANSPORT="${X264_TRANSPORT:-frames}" \
      X264_DIRECT="${X264_DIRECT:-0}" JPEG_TILE_MOTION="${JPEG_TILE_MOTION:-0}" \
      "$build_dir/tv-stream-desktop" "$root/build/paired/tv-stream-connect" "$@"
    ;;
  shell)
    in_box bash -l "$@"
    ;;
  exec)
    image_exists || { echo "Build the image first: $0 image" >&2; exit 1; }
    in_image "$@"
    ;;
  *)
    sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//' >&2
    exit 2
    ;;
esac
