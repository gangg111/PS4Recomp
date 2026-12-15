#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Fetches the header and source libraries 3rdparty/shadps4-video builds against, at the commits
# shadPS4 32021e41bc52 pins as submodules, and checks each GitHub tarball against its SHA-256
# before extracting it. Output: <dest>/<name>/ for every library (default
# 3rdparty/shadps4-video-deps, which is not committed).
#
#   scripts/fetch-shadps4-video-deps.sh [dest]

set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
DEST=${1:-$REPO/3rdparty/shadps4-video-deps}

# name|owner/repo|commit|sha256 of codeload.github.com/<owner/repo>/tar.gz/<commit>
SOURCES=(
  "Vulkan-Headers|KhronosGroup/Vulkan-Headers|ee3b5caaa7e372715873c7b9c390ee1c3ca5db25|e3271e4ab8b919efa7d7d77b25ef840c35a1436678d6129db4e8148285516269"
  "VulkanMemoryAllocator|GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator|f378e7b3f18f6e2b06b957f6ba7b1c7207d2a536|ad4f3c9cc6f8695e5bf5edfe1fc8c7e636453a50fd12f3564a32f34ddb017a1d"
  "robin-map|Tessil/robin-map|4ec1bf19c6a96125ea22062f38c2cf5b958e448e|4968947bd2e908854481519ec422823af4161a286ff1e16943293b753e80cb3f"
  "xxHash|Cyan4973/xxHash|953a09abc39096da9e216b6eb0002c681cdc1199|3aff4242619bcd04b415adaac2cbc950f141082962ac6e45a26877bd729880ce"
  "abseil-cpp|abseil/abseil-cpp|76bb24329e8bf5f39704eb10d21b9a80befa7c81|ed8f7d9f39139c449e79fd19765e23c96fdb774172d32d191323d3e3ea06e5ff"
  "ext-boost|shadps4-emu/ext-boost|ca6f230e67be7cc45fc919057f07b2aee64dadc1|9e6aa8a82bfccb1593a9ca75288f5bf8e5f344258e481dbc54c38d8c999c610f"
  "imgui|shadexternals/imgui|7e1b65d26d52e9dd199d889c148c72184de647b4|322d0e762e5ad22b688f66f8df2773b4f23d6bca591364641065f7c0918577f0"
  "miniz|richgel999/miniz|174573d60290f447c13a2b1b3405de2b96e27d6c|3cb61250e4ec1890423273fe58752f1e63d9a6d0c3b58dea61e6fe6c82d6d349"
  "tracy|shadps4-emu/tracy|143a53d1985b8e52a7590a0daca30a0a7c653b42|ab18bc57f0e129bb19e64f326433e17043340d856a932a27f48d7403c7c0440c"
  "half|ROCm/half|1ddada225144cac0de8f6b5c0dd9acffd99a2e68|2d40de093038026aa30cc703faf897d290cd1f6dc0ca11bb6dc3562ab65619ea"
  "json|nlohmann/json|55f93686c01528224f448c19128836e7df245f72|67f4cdd9ca930c9c1e130af4a437c7fc98fab77a2846fc2d2a14b4943831f8ef"
)

mkdir -p "$DEST/dl"
for entry in "${SOURCES[@]}"; do
  IFS='|' read -r name repo commit sum <<<"$entry"
  file=$DEST/dl/$name-$commit.tar.gz
  [ -s "$file" ] || { curl -fsSL --retry 3 -o "$file.part" "https://codeload.github.com/$repo/tar.gz/$commit" && mv "$file.part" "$file"; }
  got=$(sha256sum "$file" | cut -d' ' -f1)
  if [ "$got" != "$sum" ]; then
    echo "sha256 mismatch for $name: $got, want $sum" >&2
    exit 1
  fi
  if [ ! -d "$DEST/$name" ]; then
    mkdir -p "$DEST/$name.part"
    tar -xzf "$file" -C "$DEST/$name.part" --strip-components=1
    mv "$DEST/$name.part" "$DEST/$name"
  fi
done

# miniz's CMake build generates miniz_export.h; miniz is compiled into the renderer statically,
# so the export macro is empty.
[ -f "$DEST/miniz/miniz_export.h" ] || printf '#pragma once\n#define MINIZ_EXPORT\n' > "$DEST/miniz/miniz_export.h"
echo "shadps4-video dependencies in $DEST"
