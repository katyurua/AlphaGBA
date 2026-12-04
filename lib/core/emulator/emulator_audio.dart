/// 模拟器原生音频抽象接口
abstract class EmulatorAudio {
  Future<void> setMuted(bool muted);
  Future<void> setVolume(double volume);
}
