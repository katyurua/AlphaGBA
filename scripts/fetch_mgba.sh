#!/usr/bin/env bash
set -euo pipefail

THIRD_PARTY="android/app/src/main/cpp/third_party"
mkdir -p "$THIRD_PARTY"

if [ ! -d "$THIRD_PARTY/mgba" ]; then
  git clone --depth 1 --branch 0.10.3 https://github.com/mgba-emu/mgba.git "$THIRD_PARTY/mgba"
fi
if [ ! -d "$THIRD_PARTY/xz" ]; then
  git clone --depth 1 --branch v5.4.7 https://github.com/tukaani-project/xz.git "$THIRD_PARTY/xz"
fi
if [ ! -d "$THIRD_PARTY/libarchive" ]; then
  git clone --depth 1 --branch v3.7.7 https://github.com/libarchive/libarchive.git "$THIRD_PARTY/libarchive"
fi

echo "Native third-party sources ready in $THIRD_PARTY"
