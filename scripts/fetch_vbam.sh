#!/usr/bin/env bash
set -euo pipefail

THIRD_PARTY="android/app/src/main/cpp/third_party"
TARGET_DIR="$THIRD_PARTY/vbam-libretro"
mkdir -p "$THIRD_PARTY"

# Fetch official VBA-M v2.2.3 source (matches user-provided visualboyadvance-m-2.2.3.zip)
if [ ! -f "$TARGET_DIR/src/libretro/jni/Android.mk" ] || [ ! -f "$TARGET_DIR/src/core/gba/gbaLink.h" ]; then
  rm -rf "$TARGET_DIR"
  git clone --depth 1 --branch v2.2.3 https://github.com/visualboyadvance-m/visualboyadvance-m.git "$TARGET_DIR"
fi

echo "VBA-M v2.2.3 source ready in $TARGET_DIR"
