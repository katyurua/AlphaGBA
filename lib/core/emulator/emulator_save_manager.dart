class SaveSlotInfo {
  final int slot;
  final bool exists;
  final DateTime? updatedAt;
  final int sizeBytes;
  final String? thumbnailPath;

  const SaveSlotInfo({
    required this.slot,
    required this.exists,
    this.updatedAt,
    this.sizeBytes = 0,
    this.thumbnailPath,
  });
}

/// 模拟器存档抽象接口（即时存档缩略图 + 卡带 SRAM 导入导出）
abstract class EmulatorSaveManager {
  Future<bool> saveState(int slot);
  Future<bool> loadState(int slot);
  Future<List<SaveSlotInfo>> listSaveSlots({
    required String saveDir,
    required String romBaseName,
    int maxSlots = 6,
  });
  Future<bool> flushBatterySave();
}
