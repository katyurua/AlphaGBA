import 'package:flutter/foundation.dart';

/// 零拷贝纹理渲染抽象接口
/// 原生层将帧缓冲直接写入 Surface / SurfaceTexture，Flutter 通过 textureId 合成。
abstract class EmulatorRenderer {
  ValueListenable<int?> get textureId;
  ValueListenable<int> get videoWidth;
  ValueListenable<int> get videoHeight;

  Future<int> createTexture({required int width, required int height});
  Future<void> resizeTexture({required int width, required int height});
  Future<void> dispose();
}
