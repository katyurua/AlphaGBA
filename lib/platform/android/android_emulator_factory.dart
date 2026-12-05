import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:path/path.dart' as p;

import '../../core/emulator/emulator_audio.dart';
import '../../core/emulator/emulator_cheat_manager.dart';
import '../../core/emulator/emulator_controller.dart';
import '../../core/emulator/emulator_engine.dart';
import '../../core/emulator/emulator_input.dart';
import '../../core/emulator/emulator_renderer.dart';
import '../../core/emulator/emulator_save_manager.dart';
import '../../core/services/debug_log_service.dart';
import 'native_bridge.dart';

class AndroidTextureRenderer implements EmulatorRenderer {
  final NativeBridge _bridge;
  final ValueNotifier<int?> _textureId = ValueNotifier<int?>(null);
  final ValueNotifier<int> _videoWidth = ValueNotifier<int>(240);
  final ValueNotifier<int> _videoHeight = ValueNotifier<int>(160);

  AndroidTextureRenderer(this._bridge);

  @override
  ValueListenable<int?> get textureId => _textureId;

  @override
  ValueListenable<int> get videoWidth => _videoWidth;

  @override
  ValueListenable<int> get videoHeight => _videoHeight;

  @override
  Future<int> createTexture({required int width, required int height}) async {
    final log = DebugLogService.instance;
    log.info('Creating texture ${width}x$height', source: 'Renderer');
    _videoWidth.value = width;
    _videoHeight.value = height;
    try {
      final id = await NativeBridge.methodChannel.invokeMethod<int>(
        'createTexture',
        {'width': width, 'height': height},
      );
      _textureId.value = id;
      log.info('Texture created: id=$id (${width}x$height)',
          source: 'Renderer');
      return id!;
    } catch (e) {
      log.error('createTexture failed: $e', source: 'Renderer');
      rethrow;
    }
  }

  @override
  Future<void> resizeTexture({required int width, required int height}) async {
    DebugLogService.instance
        .debug('Resizing texture to ${width}x$height', source: 'Renderer');
    _videoWidth.value = width;
    _videoHeight.value = height;
    await NativeBridge.methodChannel.invokeMethod<void>(
      'resizeTexture',
      {'width': width, 'height': height},
    );
  }

  @override
  Future<void> dispose() async {
    DebugLogService.instance.debug('Disposing texture', source: 'Renderer');
    if (_textureId.value != null) {
      await NativeBridge.methodChannel.invokeMethod<void>('disposeTexture');
      _textureId.value = null;
    }
    _bridge.setKeysFast(0);
  }
}

class AndroidMgbaController implements EmulatorController {
  final NativeBridge _bridge;
  final AndroidTextureRenderer _renderer;
  final StreamController<EmulatorStatus> _statusCtrl =
      StreamController<EmulatorStatus>.broadcast();
  Stream<EmulatorMetrics>? _metricsBroadcast;
  EmulatorStatus _status = EmulatorStatus.uninitialized;

  AndroidMgbaController(this._bridge, this._renderer);

  @override
  EmulatorStatus get status => _status;

  @override
  Stream<EmulatorStatus> get statusStream => _statusCtrl.stream;

  @override
  Stream<EmulatorMetrics> get metricsStream {
    _metricsBroadcast ??= NativeBridge.metricsChannel
        .receiveBroadcastStream()
        .map((dynamic event) {
      final map = Map<String, dynamic>.from(event as Map);
      return EmulatorMetrics(
        fps: (map['fps'] as num?)?.toDouble() ?? 0.0,
        speedMultiplier: (map['speed'] as num?)?.toDouble() ?? 1.0,
        videoWidth: (map['width'] as num?)?.toInt() ?? 240,
        videoHeight: (map['height'] as num?)?.toInt() ?? 160,
      );
    }).asBroadcastStream();
    return _metricsBroadcast!;
  }

  void _setStatus(EmulatorStatus next) {
    _status = next;
    if (!_statusCtrl.isClosed) {
      _statusCtrl.add(next);
    }
  }

  @override
  Future<void> initialize() async {
    DebugLogService.instance
        .info('Initializing native emulator', source: 'Emulator');
    try {
      _bridge.initFfi();
      await NativeBridge.methodChannel.invokeMethod<void>('initialize');
      _setStatus(EmulatorStatus.idle);
      DebugLogService.instance
          .info('Native emulator initialized', source: 'Emulator');
    } catch (e, stack) {
      DebugLogService.instance
          .error('initialize failed: $e\n$stack', source: 'Emulator');
      _setStatus(EmulatorStatus.error);
      rethrow;
    }
  }

  @override
  Future<bool> loadRom(
      {required String romPath, required String saveDir}) async {
    final log = DebugLogService.instance;
    log.info('Loading ROM: $romPath', source: 'Emulator');
    log.debug('Save directory: $saveDir', source: 'Emulator');
    try {
      final result =
          await NativeBridge.methodChannel.invokeMapMethod<String, dynamic>(
        'loadRom',
        {'romPath': romPath, 'saveDir': saveDir},
      );
      final ok = result?['ok'] as bool? ?? false;
      if (ok) {
        final width = (result?['width'] as num?)?.toInt() ?? 240;
        final height = (result?['height'] as num?)?.toInt() ?? 160;
        log.info('Native ROM load OK: ${width}x$height', source: 'Emulator');
        if (_renderer.textureId.value == null) {
          await _renderer.createTexture(width: width, height: height);
        } else {
          await _renderer.resizeTexture(width: width, height: height);
        }
        await NativeBridge.methodChannel.invokeMethod<void>('startLoop');
        _setStatus(EmulatorStatus.running);
        log.info(
          'Emulation loop started (texture=${_renderer.textureId.value})',
          source: 'Emulator',
        );
      } else {
        log.error('Native ROM load failed: $romPath', source: 'Emulator');
        _setStatus(EmulatorStatus.error);
      }
      return ok;
    } catch (e, stack) {
      log.error('loadRom threw: $e\n$stack', source: 'Emulator');
      _setStatus(EmulatorStatus.error);
      rethrow;
    }
  }

  @override
  Future<void> resume() async {
    DebugLogService.instance.debug('Resume', source: 'Emulator');
    await NativeBridge.methodChannel.invokeMethod<void>('resume');
    _setStatus(EmulatorStatus.running);
  }

  @override
  Future<void> pause() async {
    DebugLogService.instance.debug('Pause', source: 'Emulator');
    await NativeBridge.methodChannel.invokeMethod<void>('pause');
    _setStatus(EmulatorStatus.paused);
  }

  @override
  Future<void> reset() async {
    DebugLogService.instance.info('Reset', source: 'Emulator');
    await NativeBridge.methodChannel.invokeMethod<void>('reset');
    _setStatus(EmulatorStatus.running);
  }

  @override
  Future<void> unload() async {
    DebugLogService.instance.info('Unload', source: 'Emulator');
    await NativeBridge.methodChannel.invokeMethod<void>('unload');
    _setStatus(EmulatorStatus.idle);
  }

  @override
  Future<void> setSpeedMultiplier(double multiplier) async {
    await NativeBridge.methodChannel.invokeMethod<void>(
      'setSpeedMultiplier',
      {'speed': multiplier},
    );
  }

  @override
  Future<void> applyCoreOptions(Map<String, dynamic> options) async {
    await NativeBridge.methodChannel.invokeMethod<void>(
      'applyCoreOptions',
      options,
    );
  }

  @override
  Future<void> dispose() async {
    await unload();
    await _statusCtrl.close();
  }
}

class FfiEmulatorInput implements EmulatorInput {
  final NativeBridge _bridge;
  int _mask = 0;

  FfiEmulatorInput(this._bridge);

  @override
  int get currentMask => _mask;

  @override
  void setButtonState(GbaButton button, bool pressed) {
    final next = pressed ? (_mask | button.bitMask) : (_mask & ~button.bitMask);
    if (next != _mask) {
      _mask = next;
      _bridge.setKeysFast(_mask);
    }
  }

  @override
  void setKeyMask(int mask) {
    if (mask != _mask) {
      _mask = mask;
      _bridge.setKeysFast(_mask);
    }
  }

  @override
  void releaseAll() {
    if (_mask != 0) {
      _mask = 0;
      _bridge.setKeysFast(0);
    }
  }
}

class AndroidSaveManager implements EmulatorSaveManager {
  @override
  Future<bool> saveState(int slot) async {
    return (await NativeBridge.methodChannel
            .invokeMethod<bool>('saveState', {'slot': slot})) ??
        false;
  }

  @override
  Future<bool> loadState(int slot) async {
    return (await NativeBridge.methodChannel
            .invokeMethod<bool>('loadState', {'slot': slot})) ??
        false;
  }

  @override
  Future<List<SaveSlotInfo>> listSaveSlots({
    required String saveDir,
    required String romBaseName,
    int maxSlots = 6,
  }) async {
    final list = <SaveSlotInfo>[];
    for (int slot = 1; slot <= maxSlots; slot++) {
      final file = File(p.join(saveDir, '$romBaseName.ss$slot'));
      if (file.existsSync()) {
        final stat = file.statSync();
        final thumbFile = File(p.join(saveDir, '$romBaseName.ss$slot.bmp'));
        list.add(SaveSlotInfo(
          slot: slot,
          exists: true,
          updatedAt: stat.modified,
          sizeBytes: stat.size,
          thumbnailPath: thumbFile.existsSync() ? thumbFile.path : null,
        ));
      } else {
        list.add(SaveSlotInfo(slot: slot, exists: false));
      }
    }
    return list;
  }

  @override
  Future<bool> flushBatterySave() async {
    return (await NativeBridge.methodChannel
            .invokeMethod<bool>('flushBatterySave')) ??
        false;
  }
}

class AndroidAudioController implements EmulatorAudio {
  @override
  Future<void> setMuted(bool muted) async {
    await NativeBridge.methodChannel
        .invokeMethod<void>('setMuted', {'muted': muted});
  }

  @override
  Future<void> setVolume(double volume) async {
    await NativeBridge.methodChannel
        .invokeMethod<void>('setVolume', {'volume': volume});
  }
}

class AndroidCheatManager implements EmulatorCheatManager {
  @override
  Future<void> applyCheats(List<CheatCode> cheats) async {
    final enabled = cheats
        .where((c) => c.enabled)
        .map((c) => {'name': c.name, 'code': c.code})
        .toList();
    await NativeBridge.methodChannel
        .invokeMethod<void>('applyCheats', {'cheats': enabled});
  }

  @override
  Future<void> clearCheats() async {
    await NativeBridge.methodChannel.invokeMethod<void>('clearCheats');
  }
}

EmulatorEngine createAndroidEmulatorEngine() {
  final bridge = NativeBridge();
  DebugLogService.instance.registerNativeHooks(
    provider: bridge.fetchLogs,
    clearer: bridge.clearLogs,
  );
  DebugLogService.instance
      .info('Android emulator engine created', source: 'Engine');
  final renderer = AndroidTextureRenderer(bridge);
  final controller = AndroidMgbaController(bridge, renderer);
  final input = FfiEmulatorInput(bridge);
  final saveManager = AndroidSaveManager();
  final audio = AndroidAudioController();
  final cheatManager = AndroidCheatManager();

  return EmulatorEngine(
    controller: controller,
    renderer: renderer,
    input: input,
    saveManager: saveManager,
    audio: audio,
    cheatManager: cheatManager,
  );
}
