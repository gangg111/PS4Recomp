#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds the third-party libraries the runtime links on Android (arm64-v8a, API level 30) as
# static libraries: FreeType, mbedTLS, curl (on mbedTLS), FFmpeg, plus the stb image headers.
# The output is <prefix>/{include,lib}, by default 3rdparty/android-arm64 of this repository.
#
# Runs on Linux (or WSL) with the Linux Android NDK r26b, cmake, ninja and make:
#   scripts/build-android-deps.sh /path/to/android-ndk-r26b [work-dir] [prefix]
# Sources are downloaded into <work-dir>/dl (default: ./android-deps-work) and checked against
# the SHA-256 sums below before they are extracted.

set -euo pipefail

NDK=${1:?usage: build-android-deps.sh <ndk> [work-dir] [prefix]}
REPO=$(cd "$(dirname "$0")/.." && pwd)
WORK=${2:-$PWD/android-deps-work}
PREFIX=${3:-$REPO/3rdparty/android-arm64}
API=30
JOBS=$(nproc)

FREETYPE_VER=2.15.0
MBEDTLS_VER=3.6.8
CURL_VER=8.24.0
FFMPEG_VER=9.1
STB_COMMIT=21866938dc8288aec83f31bb02e655a0d3847cd7

# name|url|sha256. The mbedTLS and curl sums match the digests of their GitHub release assets,
# the FFmpeg tarball carries a good signature of the FFmpeg release key (FCF986EA...D67658D8);
# FreeType is GitHub's tag archive and stb is fetched at a fixed commit.
SOURCES=(
  "freetype-$FREETYPE_VER.tar.gz|https://github.com/freetype/freetype/archive/refs/tags/VER-${FREETYPE_VER//./-}.tar.gz|${SHA_FREETYPE:-87c7f1f8699b91e89f773f7dcfa505b044e1dae67f62a55d4e29c3afdcac4fb8}"
  "mbedtls-$MBEDTLS_VER.tar.bz2|https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$MBEDTLS_VER/mbedtls-$MBEDTLS_VER.tar.bz2|${SHA_MBEDTLS:-bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b}"
  "curl-$CURL_VER.tar.xz|https://curl.se/download/curl-$CURL_VER.tar.xz|${SHA_CURL:-fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174}"
  "ffmpeg-$FFMPEG_VER.tar.xz|https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz|${SHA_FFMPEG:-1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433}"
  "stb_image.h|https://raw.githubusercontent.com/nothings/stb/$STB_COMMIT/stb_image.h|${SHA_STB_IMAGE:-dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020}"
  "stb_image_write.h|https://raw.githubusercontent.com/nothings/stb/$STB_COMMIT/stb_image_write.h|${SHA_STB_IMAGE_WRITE:-5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b}"
)

TOOLCHAIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64
CC=$TOOLCHAIN/bin/aarch64-linux-android$API-clang
[ -x "$CC" ] || { echo "no NDK clang at $CC" >&2; exit 1; }
for tool in cmake ninja make; do command -v $tool >/dev/null || { echo "$tool is missing" >&2; exit 1; }; done

mkdir -p "$WORK/dl" "$WORK/src" "$WORK/build" "$PREFIX/include" "$PREFIX/lib"

fetch() {
  local name=$1 url=$2 sum=$3 file=$WORK/dl/$1
  [ -s "$file" ] || { curl -fsSL --retry 3 -o "$file.part" "$url" && mv "$file.part" "$file"; }
  local got
  got=$(sha256sum "$file" | cut -d' ' -f1)
  if [ -z "$sum" ]; then
    echo "sha256 $name $got (not pinned)"
  elif [ "$got" != "$sum" ]; then
    echo "sha256 mismatch for $name: $got, want $sum" >&2
    exit 1
  fi
}

for entry in "${SOURCES[@]}"; do
  IFS='|' read -r name url sum <<<"$entry"
  fetch "$name" "$url" "$sum"
done

extract() { # archive, directory name inside it
  [ -d "$WORK/src/$2" ] || tar -xf "$WORK/dl/$1" -C "$WORK/src"
}

CMAKE_COMMON=(
  -G Ninja
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake"
  -DANDROID_ABI=arm64-v8a
  -DANDROID_PLATFORM=android-$API
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_INSTALL_PREFIX="$PREFIX"
  -DCMAKE_INSTALL_LIBDIR=lib
  -DBUILD_SHARED_LIBS=OFF
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON
)

# FreeType: no optional dependencies (zlib comes from the NDK).
extract "freetype-$FREETYPE_VER.tar.gz" "freetype-VER-${FREETYPE_VER//./-}"
cmake -S "$WORK/src/freetype-VER-${FREETYPE_VER//./-}" -B "$WORK/build/freetype" "${CMAKE_COMMON[@]}" \
  -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON \
  -DFT_REQUIRE_ZLIB=ON
cmake --build "$WORK/build/freetype" -j "$JOBS"
cmake --install "$WORK/build/freetype"

# mbedTLS: the library only.
extract "mbedtls-$MBEDTLS_VER.tar.bz2" "mbedtls-$MBEDTLS_VER"
cmake -S "$WORK/src/mbedtls-$MBEDTLS_VER" -B "$WORK/build/mbedtls" "${CMAKE_COMMON[@]}" \
  -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DMBEDTLS_FATAL_WARNINGS=OFF
cmake --build "$WORK/build/mbedtls" -j "$JOBS"
cmake --install "$WORK/build/mbedtls"

# curl on mbedTLS, HTTP(S) only. Android has no system CA file a process can rely on; the
# runtime passes the CA directory itself.
extract "curl-$CURL_VER.tar.xz" "curl-$CURL_VER"
cmake -S "$WORK/src/curl-$CURL_VER" -B "$WORK/build/curl" "${CMAKE_COMMON[@]}" \
  -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF \
  -DCURL_USE_MBEDTLS=ON -DCURL_USE_OPENSSL=OFF -DMBEDTLS_INCLUDE_DIR="$PREFIX/include" \
  -DMBEDTLS_LIBRARY="$PREFIX/lib/libmbedtls.a" -DMBEDX509_LIBRARY="$PREFIX/lib/libmbedx509.a" \
  -DMBEDCRYPTO_LIBRARY="$PREFIX/lib/libmbedcrypto.a" \
  -DCURL_DISABLE_DICT=ON -DCURL_DISABLE_FILE=ON -DCURL_DISABLE_FTP=ON -DCURL_DISABLE_GOPHER=ON \
  -DCURL_DISABLE_IMAP=ON -DCURL_DISABLE_IPFS=ON -DCURL_DISABLE_LDAP=ON -DCURL_DISABLE_LDAPS=ON \
  -DCURL_DISABLE_MQTT=ON -DCURL_DISABLE_POP3=ON -DCURL_DISABLE_RTSP=ON -DCURL_DISABLE_SMTP=ON \
  -DCURL_DISABLE_TELNET=ON -DCURL_DISABLE_TFTP=ON -DCURL_DISABLE_WEBSOCKETS=ON -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DUSE_LIBIDN2=OFF -DUSE_NGHTTP2=OFF \
  -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DCURL_CA_BUNDLE=none -DCURL_CA_PATH=none
cmake --build "$WORK/build/curl" -j "$JOBS"
cmake --install "$WORK/build/curl"

# FFmpeg: the libraries libSceAvPlayer uses (avformat, avcodec, swscale, swresample, avutil).
extract "ffmpeg-$FFMPEG_VER.tar.xz" "ffmpeg-$FFMPEG_VER"
mkdir -p "$WORK/build/ffmpeg"
(
  cd "$WORK/build/ffmpeg"
  "$WORK/src/ffmpeg-$FFMPEG_VER/configure" \
    --prefix="$PREFIX" --target-os=android --arch=aarch64 --enable-cross-compile \
    --cc="$CC" --cxx="$TOOLCHAIN/bin/aarch64-linux-android$API-clang++" \
    --ar="$TOOLCHAIN/bin/llvm-ar" --nm="$TOOLCHAIN/bin/llvm-nm" --ranlib="$TOOLCHAIN/bin/llvm-ranlib" \
    --strip="$TOOLCHAIN/bin/llvm-strip" --sysroot="$TOOLCHAIN/sysroot" \
    --enable-static --disable-shared --enable-pic --disable-programs --disable-doc \
    --disable-avdevice --disable-avfilter --disable-network --disable-autodetect \
    --enable-zlib
  make -j "$JOBS"
  make install
)

cp "$WORK/dl/stb_image.h" "$WORK/dl/stb_image_write.h" "$PREFIX/include/"
echo "installed into $PREFIX"
