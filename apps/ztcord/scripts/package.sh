#!/bin/sh
# Build ztCord and stage an install tree for a ztOS device.
#
#   scripts/package.sh [preset]     preset defaults to host-release
#
# The staged tree is dist/ztcord-<preset>/ with the binary, its .desktop
# file, the icon and the demo fixtures under /usr/local. Pack it with the
# same tools ztOS uses for its other apps, or rsync it onto the phone:
#
#   rsync -a dist/ztcord-host-release/usr/local/ root@phone:/usr/local/
set -eu

preset=${1:-host-release}
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build="$here/build/$preset"
stage="$here/dist/ztcord-$preset"

cd "$here"
cmake --preset "$preset"
cmake --build --preset "$preset"

rm -rf "$stage"
DESTDIR="$stage" cmake --install "$build" --prefix /usr/local

printf 'staged: %s\n' "$stage"
find "$stage" -type f -printf '  %P\n' | sort
