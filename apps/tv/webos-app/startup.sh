#!/bin/sh
set -eu
directory=$(dirname "$(readlink -f "$0")")
[ -x "$directory/manage.sh" ] || exit 0
[ -d "$directory/.tv-stream-state" ] || exit 0
exec "$directory/manage.sh" boot
