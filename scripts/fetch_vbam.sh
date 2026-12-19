#!/usr/bin/env bash
set -euo pipefail

THIRD_PARTY="android/app/src/main/cpp/third_party"
mkdir -p "$THIRD_PARTY"

if [ ! -d "$THIRD_PARTY/vbam-libretro" ]; then
  git clone --depth 1 https://github.com/libretro/vbam-libretro.git "$THIRD_PARTY/vbam-libretro"
fi

echo "VBA-M libretro source ready in $THIRD_PARTY/vbam-libretro"
echo "To build libvbam_libretro.so for Android NDK, run make inside src/libretro with platform=android-armv7 / android-arm64 and copy the resulting .so to android/app/src/main/jniLibs/<abi>/libvbam_libretro.so."
