import 'dart:async';

enum EmulatorStatus {
  uninitialized,
  idle,
  running,
  paused,
  error,
}

class EmulatorMetrics {
  final double fps;
  final double speedMultiplier;
  final int videoWidth;
  final int videoHeight;

  const EmulatorMetrics({
    this.fps = 0.0,
    this.speedMultiplier = 1.0,
    this.videoWidth = 240,
    this.videoHeight = 160,
  });
}

/// 模拟器生命周期与调度抽象接口
/// Flutter UI 仅通过该接口控制原生模拟器，不执行任何模拟逻辑。
abstract class EmulatorController {
  EmulatorStatus get status;
  Stream<EmulatorStatus> get statusStream;
  Stream<EmulatorMetrics> get metricsStream;

  Future<void> initialize();
  Future<bool> loadRom({required String romPath, required String saveDir});
  Future<void> resume();
  Future<void> pause();
  Future<void> reset();
  Future<void> unload();
  Future<void> setSpeedMultiplier(double multiplier);
  Future<void> applyCoreOptions(Map<String, dynamic> options);
  Future<void> dispose();
}
