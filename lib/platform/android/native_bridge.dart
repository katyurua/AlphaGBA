import 'dart:ffi';
import 'dart:io';

import 'package:flutter/services.dart';

import '../../core/services/debug_log_service.dart';

typedef _NativeSetKeysC = Void Function(Uint16 mask);
typedef _NativeSetKeysDart = void Function(int mask);

/// 负责与 Android 原生层（Kotlin SurfaceProducer + C++ NDK libalphagba_native.so）通信。
/// 仅在 lib/platform/android/ 内部使用，对上层 UI 完全透明。
class NativeBridge {
  static const MethodChannel methodChannel =
      MethodChannel('com.alphagba.emu/core');
  static const EventChannel metricsChannel =
      EventChannel('com.alphagba.emu/metrics');

  _NativeSetKeysDart? _ffiSetKeys;

  void initFfi() {
    if (_ffiSetKeys != null || !Platform.isAndroid) return;
    try {
      final lib = DynamicLibrary.open('libalphagba_native.so');
      _ffiSetKeys = lib.lookupFunction<_NativeSetKeysC, _NativeSetKeysDart>(
          'alphagba_set_keys');
    } catch (e) {
      // Fallback to MethodChannel if FFI symbol is unavailable in unit tests
      _ffiSetKeys = null;
      DebugLogService.instance.warn(
        'FFI setKeys unavailable, using MethodChannel fallback: $e',
        source: 'NativeBridge',
      );
    }
  }

  void setKeysFast(int mask) {
    final fn = _ffiSetKeys;
    if (fn != null) {
      fn(mask);
    } else {
      methodChannel.invokeMethod<void>('setKeys', {'mask': mask});
    }
  }

  /// 读取原生层内存环形缓冲区中的日志（由 DebugLogService 调用）。
  Future<String?> fetchLogs() async {
    if (!Platform.isAndroid) return null;
    return methodChannel.invokeMethod<String>('getLogs');
  }

  /// 清空原生层日志缓冲区。
  Future<void> clearLogs() async {
    if (!Platform.isAndroid) return;
    await methodChannel.invokeMethod<void>('clearLogs');
  }
}
