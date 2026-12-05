# AlphaGBA (Flutter + mGBA Native Android)

High-performance GBA / GBC / GB emulator inspired by **AlphaGBA** (`hamberluo`), powered by the native **mGBA** C/C++ core statically linked into `libalphagba_native.so` with zero-copy rendering and low-latency audio.

## Architecture

- **Zero-Copy Video**: Flutter `TextureRegistry.SurfaceProducer` exposes an Android `Surface` to C++ NDK (`ANativeWindow_fromSurface`). Each displayed frame locks `ANativeWindow_Buffer` and sets `buffer.bits` directly as mGBA's `setVideoBuffer` target before `runFrame()`, then calls `ANativeWindow_unlockAndPost()`—zero intermediate `memcpy` and zero Dart-side pixel transfers.
- **Low-Overhead Audio**: Native `AAudio` (`AAUDIO_PERFORMANCE_MODE_LOW_LATENCY`) pulls `int16_t` stereo samples from a lock-free SPSC `AudioRingBuffer`.
- **Nanosecond Input**: Virtual controller & physical gamepad/keyboard update an atomic 16-bit key mask via `dart:ffi` (`alphagba_set_keys`).
- **Extreme Fast-Forward**: Supports 2x, 3x, 5x, 10x, and 16x speed by batching non-displayed frames in native C++ and posting to `ANativeWindow` at display cadence.
- **Low-Coupling Interfaces**: `lib/core/emulator/` isolates Flutter UI from `lib/platform/android/`.
- **Bilingual UI**: Built-in English (`en`) and Simplified Chinese (`zh`) via `flutter_localizations` & ARB files.

## Local Build

```bash
bash scripts/fetch_mgba.sh
flutter pub get
flutter gen-l10n
flutter build apk --release --split-per-abi
```
