import 'emulator_audio.dart';
import 'emulator_cheat_manager.dart';
import 'emulator_controller.dart';
import 'emulator_input.dart';
import 'emulator_renderer.dart';
import 'emulator_save_manager.dart';

/// 模拟器引擎聚合门面（UI 层仅依赖此抽象门面，不感知具体平台实现）
class EmulatorEngine {
  final EmulatorController controller;
  final EmulatorRenderer renderer;
  final EmulatorInput input;
  final EmulatorSaveManager saveManager;
  final EmulatorAudio audio;
  final EmulatorCheatManager cheatManager;

  const EmulatorEngine({
    required this.controller,
    required this.renderer,
    required this.input,
    required this.saveManager,
    required this.audio,
    required this.cheatManager,
  });

  Future<void> dispose() async {
    await controller.dispose();
    await renderer.dispose();
  }
}
