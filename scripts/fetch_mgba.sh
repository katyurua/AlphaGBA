#!/usr/bin/env bash
set -euo pipefail

DEST="android/app/src/main/cpp/third_party/mgba"
mkdir -p "$(dirname "$DEST")"
if [ ! -d "$DEST" ]; then
  git clone --depth 1 --branch 0.10.3 https://github.com/mgba-emu/mgba.git "$DEST"
fi
echo "mGBA source ready at $DEST"
