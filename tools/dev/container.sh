#!/usr/bin/env bash
# Development container for host-side codec tools and benchmarks.
#
#   tools/dev/container.sh image          build the image from .devcontainer/Dockerfile
#   tools/dev/container.sh shell [ARGS]   open a shell (or run bash ARGS) in that distrobox
#   tools/dev/container.sh exec CMD...    run a command in the image with the repo mounted
#
# Run from the repository root.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
image=${WOSCAP_DEV_IMAGE:-localhost/woscap-dev:latest}
box=${WOSCAP_DEV_BOX:-woscap-dev}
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
  # A clean PATH keeps Homebrew and other host tools out of the container
  # environment; distrobox would otherwise inherit them from the login shell.
  distrobox enter "$box" -- env -u LD_LIBRARY_PATH -u PKG_CONFIG_PATH PATH="$clean_path" "$@"
}

command=${1:-}
shift || :
case "$command" in
  image)
    podman build -t "$image" -f "$root/.devcontainer/Dockerfile" "$root/.devcontainer"
    ;;
  shell)
    in_box bash -l "$@"
    ;;
  exec)
    image_exists || { echo "Build the image first: $0 image" >&2; exit 1; }
    in_image "$@"
    ;;
  *)
    sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//' >&2
    exit 2
    ;;
esac
