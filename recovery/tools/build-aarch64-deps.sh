#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REC_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${REC_DIR}/build"
SYSROOT="${BUILD_DIR}/aarch64-sysroot"
SRC_DIR="${BUILD_DIR}/deps-src"
TOOLCHAIN="${REC_DIR}/cmake/toolchain-aarch64.cmake"

if [[ -f "${SYSROOT}/lib/libz.a" && \
      -f "${SYSROOT}/lib/libpng16.a" && \
      -f "${SYSROOT}/lib/libfreetype.a" && \
      -f "${SYSROOT}/lib/pkgconfig/zlib.pc" && \
      -f "${SYSROOT}/lib/pkgconfig/libpng.pc" && \
      -f "${SYSROOT}/lib/pkgconfig/freetype2.pc" ]]; then
    echo "aarch64 static deps already cached in ${SYSROOT}"
    exit 0
fi

mkdir -p "${SRC_DIR}" "${SYSROOT}/lib/pkgconfig"

fetch_tarball() {
    local url="$1"
    local dst="$2"
    if [[ ! -s "${dst}" ]]; then
        echo "Downloading $(basename "${dst}")..."
        curl -fL --retry 3 --connect-timeout 15 -o "${dst}.tmp" "${url}"
        mv "${dst}.tmp" "${dst}"
    fi
}

ZLIB_TAR="${SRC_DIR}/zlib-1.3.1.tar.gz"
PNG_TAR="${SRC_DIR}/libpng-1.6.44.tar.gz"
FT_TAR="${SRC_DIR}/freetype-2.13.3.tar.gz"

fetch_tarball "https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz" "${ZLIB_TAR}"
fetch_tarball "https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.44.tar.gz" "${PNG_TAR}"
fetch_tarball "https://github.com/freetype/freetype/archive/refs/tags/VER-2-13-3.tar.gz" "${FT_TAR}"

rm -rf "${SRC_DIR}/zlib-1.3.1" "${SRC_DIR}/libpng-1.6.44" "${SRC_DIR}/freetype-VER-2-13-3"
tar -xzf "${ZLIB_TAR}" -C "${SRC_DIR}"
tar -xzf "${PNG_TAR}" -C "${SRC_DIR}"
tar -xzf "${FT_TAR}" -C "${SRC_DIR}"

COMMON_CMAKE_ARGS=(
    -G Ninja
    -DCMAKE_BUILD_TYPE=Release
    "-DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN}"
    "-DZT_AARCH64_SYSROOT=${SYSROOT}"
    "-DCMAKE_INSTALL_PREFIX=${SYSROOT}"
    -DCMAKE_INSTALL_LIBDIR=lib
    "-DCMAKE_C_FLAGS=-O2 -ffunction-sections -fdata-sections"
)

# 1. zlib
cmake -S "${SRC_DIR}/zlib-1.3.1" -B "${SRC_DIR}/build-zlib" \
    "${COMMON_CMAKE_ARGS[@]}" \
    -DBUILD_SHARED_LIBS=OFF \
    -DZLIB_BUILD_EXAMPLES=OFF
cmake --build "${SRC_DIR}/build-zlib"
cmake --install "${SRC_DIR}/build-zlib"
rm -f "${SYSROOT}"/lib/libz.so*
if [[ ! -e "${SYSROOT}/lib/pkgconfig/zlib.pc" && -f "${SYSROOT}/share/pkgconfig/zlib.pc" ]]; then
    cp "${SYSROOT}/share/pkgconfig/zlib.pc" "${SYSROOT}/lib/pkgconfig/zlib.pc"
fi

# 2. libpng
cmake -S "${SRC_DIR}/libpng-1.6.44" -B "${SRC_DIR}/build-libpng" \
    "${COMMON_CMAKE_ARGS[@]}" \
    -DPNG_SHARED=OFF \
    -DPNG_STATIC=ON \
    -DPNG_TESTS=OFF \
    -DPNG_TOOLS=OFF \
    -DPNG_HARDWARE_OPTIMIZATIONS=ON \
    "-DZLIB_ROOT=${SYSROOT}" \
    "-DZLIB_INCLUDE_DIR=${SYSROOT}/include" \
    "-DZLIB_LIBRARY=${SYSROOT}/lib/libz.a"
cmake --build "${SRC_DIR}/build-libpng"
cmake --install "${SRC_DIR}/build-libpng"
if [[ ! -e "${SYSROOT}/lib/pkgconfig/libpng.pc" && -e "${SYSROOT}/lib/pkgconfig/libpng16.pc" ]]; then
    ln -sf libpng16.pc "${SYSROOT}/lib/pkgconfig/libpng.pc"
fi

# 3. freetype2
cmake -S "${SRC_DIR}/freetype-VER-2-13-3" -B "${SRC_DIR}/build-freetype" \
    "${COMMON_CMAKE_ARGS[@]}" \
    -DBUILD_SHARED_LIBS=OFF \
    -DFT_DISABLE_HARFBUZZ=ON \
    -DFT_DISABLE_BZIP2=ON \
    -DFT_DISABLE_BROTLI=ON \
    -DFT_DISABLE_PNG=ON \
    -DFT_REQUIRE_ZLIB=ON \
    "-DZLIB_INCLUDE_DIR=${SYSROOT}/include" \
    "-DZLIB_LIBRARY=${SYSROOT}/lib/libz.a"
cmake --build "${SRC_DIR}/build-freetype"
cmake --install "${SRC_DIR}/build-freetype"

find "${SYSROOT}/lib" -maxdepth 1 -name '*.so*' -delete

for f in \
    "${SYSROOT}/lib/libz.a" \
    "${SYSROOT}/lib/libpng16.a" \
    "${SYSROOT}/lib/libfreetype.a" \
    "${SYSROOT}/lib/pkgconfig/zlib.pc" \
    "${SYSROOT}/lib/pkgconfig/libpng.pc" \
    "${SYSROOT}/lib/pkgconfig/freetype2.pc"; do
    if [[ ! -f "${f}" ]]; then
        echo "ERROR: Missing expected static dependency artifact: ${f}" >&2
        exit 1
    fi
done

echo "Built static aarch64 deps in ${SYSROOT}"
