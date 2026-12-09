#!/bin/sh
# Build ztCord for the phone (aarch64, Arch Linux ARM) in a container.
#
#   scripts/build-aarch64.sh
#
# Uses docker when it is available, podman otherwise. The image is built once
# from packaging/Dockerfile.aarch64; the compile itself runs natively as the
# host user inside the aarch64 container, so there is no cross sysroot to make
# and the binary links against the same Arch Linux ARM libraries as the phone.
#
# Output: dist/ztcord-aarch64/usr/local/ (binary, desktop file, icon, theme,
# fixtures). To use the binary on the phone, install the runtime packages that
# its `ldd` lists (see README "aarch64 build").
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
repo=$(CDPATH= cd -- "$here/../.." && pwd)
image=${ZTCORD_BUILD_IMAGE:-ztcord-aarch64-build}

if [ -n "${CONTAINER_ENGINE:-}" ]; then
	engine=$CONTAINER_ENGINE
elif command -v docker >/dev/null 2>&1; then
	engine=docker
elif command -v podman >/dev/null 2>&1; then
	engine=podman
else
	echo "build-aarch64: install docker or podman, or set CONTAINER_ENGINE" >&2
	exit 1
fi

echo "build-aarch64: engine $engine, image $image"
# The Dockerfile copies nothing in, so the tiny packaging/ directory is the
# whole build context (the repository stays out of the daemon).
"$engine" build --platform linux/arm64 -t "$image" -f "$here/packaging/Dockerfile.aarch64" "$here/packaging"

"$engine" run --rm --platform linux/arm64 \
	--user "$(id -u):$(id -g)" \
	-e HOME=/tmp \
	-v "$repo:/repo" \
	-w /repo/apps/ztcord \
	"$image" sh -ec '
		cmake -S . -B build/aarch64 -G Ninja \
			-DCMAKE_BUILD_TYPE=Release \
			-DZRN_SDK_DIR=/repo/third_party/zrn-sdk \
			-DZRNUI_BUILD_SHARED=OFF \
			-DZRNAPP_BUILD_SHARED=OFF \
			-DZRNUI_BUILD_TESTS=OFF \
			-DZRNAPP_BUILD_TESTS=OFF \
			-DZTCORD_BUILD_TESTS=OFF
		cmake --build build/aarch64 --target ztcord
		file build/aarch64/ztcord
		ldd build/aarch64/ztcord | sed "s/^/  /"
		build/aarch64/ztcord --headless --mock --fixtures fixtures \
			--render /tmp/ztcord-aarch64-smoke.png
		rm -rf dist/ztcord-aarch64
		DESTDIR="$PWD/dist/ztcord-aarch64" cmake --install build/aarch64 --prefix /usr/local
	'

printf "built: %s\n" "$here/dist/ztcord-aarch64/usr/local/bin/ztcord"
