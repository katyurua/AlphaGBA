import 'dart:ffi';
import 'dart:io';

import 'package:flutter/services.dart';

import '../../core/services/debug_log_service.dart';

typedef _NativeSetKeysC = Void Function(Uint16 mask);
typedef _NativeSetKeysDart = void Function(int mask);
typedef _NativeSetSlotKeysC = Void Function(Int32 slot, Uint16 mask);
typedef _NativeSetSlotKeysDart = void Function(int slot, int mask);

/// 负责与 Android 原生层（Kotlin SurfaceProducer + C++ NDK libalphagba_native.so）通信。
/// 仅在 lib/platform/android/ 内部使用，对上层 UI 完全透明。
class NativeBridge {
  static const MethodChannel methodChannel =
      MethodChannel('com.alphagba.emu/core');
  static const EventChannel metricsChannel =
      EventChannel('com.alphagba.emu/metrics');

  _NativeSetKeysDart? _ffiSetKeys;
  _NativeSetSlotKeysDart? _ffiSetSlotKeys;

  void initFfi() {
    if (_ffiSetKeys != null || !Platform.isAndroid) return;
    try {
      final lib = DynamicLibrary.open('libalphagba_native.so');
      _ffiSetKeys = lib.lookupFunction<_NativeSetKeysC, _NativeSetKeysDart>(
          'alphagba_set_keys');
      _ffiSetSlotKeys =
          lib.lookupFunction<_NativeSetSlotKeysC, _NativeSetSlotKeysDart>(
              'alphagba_set_keys_for_slot');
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

  void setSlotKeysFast(int slot, int mask) {
    final fn = _ffiSetSlotKeys;
    if (fn != null) {
      fn(slot, mask);
    } else {
      methodChannel.invokeMethod<void>(
          'setSlotKeys', {'slot': slot, 'mask': mask});
    }
  }

  /// 读取原生层内存环形缓冲区中的日志（由 DebugLogService 调用）。
  Future<String?> fetchLogs() async {
    if (!Platform.isAndroid) return null;
    return methodChannel.invokeMethod<String>('getLogs');
  }

  /// 查询原生层日志记录开关状态。
  Future<bool> getLogEnabled() async {
    if (!Platform.isAndroid) return true;
    final enabled = await methodChannel.invokeMethod<bool>('getLogEnabled');
    return enabled ?? true;
  }

  /// 设置原生层日志记录开关（即时生效并持久化）。
  Future<void> setLogEnabled(bool enabled) async {
    if (!Platform.isAndroid) return;
    await methodChannel.invokeMethod<void>('setLogEnabled', {'enabled': enabled});
  }

  /// 清空原生层日志缓冲区。
  Future<void> clearLogs() async {
    if (!Platform.isAndroid) return;
    await methodChannel.invokeMethod<void>('clearLogs');
  }

  Future<bool> lanHost({int port = 45678}) async {
    if (!Platform.isAndroid) return false;
    final ok = await methodChannel.invokeMethod<bool>('lanHost', {'port': port});
    return ok ?? false;
  }

  Future<bool> lanConnect({required String hostIp, int port = 45678}) async {
    if (!Platform.isAndroid) return false;
    final ok = await methodChannel.invokeMethod<bool>(
      'lanConnect',
      {'hostIp': hostIp, 'port': port},
    );
    return ok ?? false;
  }

  Future<void> lanStop() async {
    if (!Platform.isAndroid) return;
    await methodChannel.invokeMethod<void>('lanStop');
  }

  Future<Map<String, int>> lanGetStatus() async {
    if (!Platform.isAndroid) {
      return const {
        'state': 0,
        'role': 0,
        'rttMs': -1,
        'txCount': 0,
        'rxCount': 0,
        'port': 45678,
      };
    }
    final map = await methodChannel.invokeMapMethod<String, dynamic>('lanGetStatus');
    return {
      'state': (map?['state'] as int?) ?? 0,
      'role': (map?['role'] as int?) ?? 0,
      'rttMs': (map?['rttMs'] as int?) ?? -1,
      'txCount': (map?['txCount'] as int?) ?? 0,
      'rxCount': (map?['rxCount'] as int?) ?? 0,
      'port': (map?['port'] as int?) ?? 45678,
    };
  }

  Future<String> getLocalIp() async {
    if (!Platform.isAndroid) return '';
    return await methodChannel.invokeMethod<String>('getLocalIp') ?? '';
  }

  Future<String> getLinkDebugInfo() async {
    if (!Platform.isAndroid) return '{}';
    return await methodChannel.invokeMethod<String>('getLinkDebugInfo') ?? '{}';
  }

  Future<String> dumpDebugSnapshot() async {
    if (!Platform.isAndroid) return '{}';
    return await methodChannel.invokeMethod<String>('dumpDebugSnapshot') ?? '{}';
  }

  Future<void> setVbamLinkMode(String mode) async {
    if (!Platform.isAndroid) return;
    await methodChannel.invokeMethod<void>('setVbamLinkMode', {'mode': mode});
  }

  Future<Map<String, String>?> getLogDirectory() async {
    if (!Platform.isAndroid) return null;
    final raw = await methodChannel.invokeMapMethod<String, String>('getLogDirectory');
    return raw;
  }

  Future<Map<String, String>?> pickLogDirectory() async {
    if (!Platform.isAndroid) return null;
    final raw = await methodChannel.invokeMapMethod<String, String>('pickLogDirectory');
    return raw;
  }

  Future<Map<String, String>> saveLogToDirectory(String content) async {
    final raw = await methodChannel.invokeMapMethod<String, String>(
      'saveLogToDirectory',
      {'content': content},
    );
    return raw ?? const <String, String>{};
  }
}
