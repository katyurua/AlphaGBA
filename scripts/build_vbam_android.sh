#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
VBAM_DIR="$ROOT_DIR/android/app/src/main/cpp/third_party/vbam-libretro"
OUT_BASE="$ROOT_DIR/android/app/src/main/jniLibs"

# 1. Fetch source if missing
bash "$ROOT_DIR/scripts/fetch_vbam.sh"

# 2. Locate Android NDK
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}"
if [ -z "$NDK" ]; then
  SDK_ROOT="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-/usr/local/lib/android/sdk}}"
  if [ -d "$SDK_ROOT/ndk/28.2.13676358" ]; then
    NDK="$SDK_ROOT/ndk/28.2.13676358"
  elif [ -d "$SDK_ROOT/ndk" ]; then
    NDK="$(ls -d "$SDK_ROOT/ndk/"* | sort -V | tail -n1)"
  fi
fi

if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
  echo "ERROR: Android NDK not found. Set ANDROID_NDK_HOME." >&2
  exit 1
fi
echo "Using NDK: $NDK"

mkdir -p "$OUT_BASE/arm64-v8a" "$OUT_BASE/armeabi-v7a"

LIBRETRO_DIR="$VBAM_DIR/src/libretro"
PATCH_DIR="$ROOT_DIR/scripts/vbam_patches"
if [ -d "$PATCH_DIR" ]; then
  echo "Applying AlphaGBA VBA-M link bridge patches..."
  cp -f "$PATCH_DIR/vbam_link_bridge.cpp" "$LIBRETRO_DIR/vbam_link_bridge.cpp"
  cp -f "$PATCH_DIR/link.T" "$LIBRETRO_DIR/link.T"
  cp -f "$PATCH_DIR/Makefile.common" "$LIBRETRO_DIR/Makefile.common"
  cp -f "$PATCH_DIR/Android.mk" "$LIBRETRO_DIR/jni/Android.mk"
fi
if [ ! -d "$LIBRETRO_DIR" ]; then
  echo "ERROR: src/libretro directory not found in $VBAM_DIR" >&2
  exit 1
fi

JOBS="$(nproc 2>/dev/null || echo 4)"

# Prefer ndk-build when jni/Android.mk exists (standard libretro Android recipe)
if [ -f "$LIBRETRO_DIR/jni/Android.mk" ] && [ -x "$NDK/ndk-build" ]; then
  echo "Building VBA-M libretro via ndk-build (arm64-v8a, armeabi-v7a)..."
  "$NDK/ndk-build" \
    -C "$LIBRETRO_DIR/jni" \
    NDK_PROJECT_PATH="$LIBRETRO_DIR" \
    APP_BUILD_SCRIPT="$LIBRETRO_DIR/jni/Android.mk" \
    NDK_APPLICATION_MK="$LIBRETRO_DIR/jni/Application.mk" \
    APP_ABI="arm64-v8a armeabi-v7a" \
    APP_PLATFORM=android-26 \
    -j"$JOBS"

  for ABI in arm64-v8a armeabi-v7a; do
    BUILT_SO="$(find "$LIBRETRO_DIR/libs/$ABI" -maxdepth 1 -name '*.so' | head -n1 || true)"
    if [ -z "$BUILT_SO" ]; then
      echo "ERROR: ndk-build did not produce .so for $ABI" >&2
      exit 1
    fi
    cp -f "$BUILT_SO" "$OUT_BASE/$ABI/libvbam_libretro.so"
    cp -f "$BUILT_SO" "$OUT_BASE/$ABI/libvbam_libretro_slot1.so"
    echo "Copied $BUILT_SO -> $OUT_BASE/$ABI/libvbam_libretro.so (+ slot1 copy)"
  done
else
  # Fallback: Makefile with NDK LLVM toolchain
  TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
  if [ ! -d "$TOOLCHAIN" ]; then
    echo "ERROR: NDK LLVM toolchain not found at $TOOLCHAIN" >&2
    exit 1
  fi

  build_abi() {
    local ABI="$1"
    local TARGET="$2"
    local PLATFORM_FLAG="$3"
    echo "Building VBA-M libretro via Makefile for $ABI..."
    make -C "$LIBRETRO_DIR" clean || true
    make -C "$LIBRETRO_DIR" -j"$JOBS" \
      platform="$PLATFORM_FLAG" \
      CC="$TOOLCHAIN/${TARGET}26-clang" \
      CXX="$TOOLCHAIN/${TARGET}26-clang++" \
      AR="$TOOLCHAIN/llvm-ar" \
      STRIP="$TOOLCHAIN/llvm-strip"

    local BUILT_SO
    BUILT_SO="$(find "$LIBRETRO_DIR" -maxdepth 1 -name '*libretro*.so' | head -n1 || true)"
    if [ -z "$BUILT_SO" ]; then
      echo "ERROR: Makefile did not produce .so for $ABI" >&2
      exit 1
    fi
    cp -f "$BUILT_SO" "$OUT_BASE/$ABI/libvbam_libretro.so"
    cp -f "$BUILT_SO" "$OUT_BASE/$ABI/libvbam_libretro_slot1.so"
    echo "Copied $BUILT_SO -> $OUT_BASE/$ABI/libvbam_libretro.so (+ slot1 copy)"
  }

  build_abi "arm64-v8a" "aarch64-linux-android" "android-arm64"
  build_abi "armeabi-v7a" "armv7a-linux-androideabi" "android-armv7"
fi

ls -lh "$OUT_BASE/arm64-v8a/"*.so "$OUT_BASE/armeabi-v7a/"*.so
echo "VBA-M Android .so build complete."
