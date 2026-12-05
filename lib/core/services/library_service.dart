import 'dart:convert';
import 'dart:io';

import 'package:archive/archive_io.dart';
import 'package:file_picker/file_picker.dart';
import 'package:path/path.dart' as p;
import 'package:path_provider/path_provider.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../models/rom_entry.dart';
import 'debug_log_service.dart';


class CoverImageInfo {
  final File file;
  final int modifiedMs;
  final bool isManual;

  const CoverImageInfo({
    required this.file,
    required this.modifiedMs,
    required this.isManual,
  });
}

class LibraryService {
  static const _prefsKey = 'alphagba_rom_library_v1';
  static const _supportedExts = {'.gba', '.gbc', '.gb'};

  Future<List<RomEntry>> loadLibrary() async {
    final prefs = await SharedPreferences.getInstance();
    final raw = prefs.getString(_prefsKey);
    if (raw == null || raw.isEmpty) return [];
    final list = jsonDecode(raw) as List<dynamic>;
    final entries = list
        .map((e) => RomEntry.fromJson(e as Map<String, dynamic>))
        .where((e) => File(e.romPath).existsSync())
        .toList();
    entries.sort((a, b) {
      final aTime = a.lastPlayedAt ?? a.addedAt;
      final bTime = b.lastPlayedAt ?? b.addedAt;
      return bTime.compareTo(aTime);
    });
    return entries;
  }

  Future<void> _saveLibrary(List<RomEntry> entries) async {
    final prefs = await SharedPreferences.getInstance();
    await prefs.setString(
      _prefsKey,
      jsonEncode(entries.map((e) => e.toJson()).toList()),
    );
  }

  Future<Directory> _ensureDir(String sub) async {
    final appDir = await getApplicationDocumentsDirectory();
    final dir = Directory(p.join(appDir.path, sub));
    if (!dir.existsSync()) {
      await dir.create(recursive: true);
    }
    return dir;
  }

  Future<List<RomEntry>> importFromPicker() async {
    final log = DebugLogService.instance;
    log.info('Opening ROM file picker', source: 'Library');
    final result = await FilePicker.platform.pickFiles(
      allowMultiple: true,
      type: FileType.custom,
      allowedExtensions: ['gba', 'gbc', 'gb', 'zip'],
      // Android 的 SAF 选择器可能不返回真实文件路径（unknown_path），
      // 因此要求 file_picker 直接返回文件字节作为兜底。
      withData: true,
    );
    if (result == null || result.files.isEmpty) {
      log.info('ROM picker cancelled or returned no files', source: 'Library');
      return [];
    }
    log.info(
      'Picker returned ${result.files.length} file(s)',
      source: 'Library',
    );

    final romsDir = await _ensureDir('roms');
    final savesDir = await _ensureDir('saves');
    final current = await loadLibrary();
    final existingPaths = current.map((e) => e.romPath).toSet();
    final imported = <RomEntry>[];

    for (final file in result.files) {
      final ext = p.extension(file.name).toLowerCase();
      if (ext != '.zip' && !_supportedExts.contains(ext)) {
        log.warn('Skipping unsupported file: ${file.name}', source: 'Library');
        continue;
      }

      List<int>? bytes = file.bytes;
      if (bytes == null && file.path != null) {
        try {
          bytes = await File(file.path!).readAsBytes();
        } catch (e) {
          log.warn(
            'Failed to read ${file.path}: $e',
            source: 'Library',
          );
        }
      }
      if (bytes == null) {
        log.warn(
          'Skipping ${file.name}: no path or bytes available',
          source: 'Library',
        );
        continue;
      }
      log.debug(
        'Processing ${file.name} (${bytes.length} bytes)',
        source: 'Library',
      );

      try {
        if (ext == '.zip') {
          final archive = ZipDecoder().decodeBytes(bytes);
          for (final entry in archive) {
            if (!entry.isFile) continue;
            final innerExt = p.extension(entry.name).toLowerCase();
            if (!_supportedExts.contains(innerExt)) continue;
            final baseName = p.basename(entry.name);
            final destPath = p.join(romsDir.path, baseName);
            await File(destPath).writeAsBytes(entry.content as List<int>);
            log.info('Extracted $baseName from ${file.name}',
                source: 'Library');
            if (!existingPaths.contains(destPath)) {
              final romEntry = _createEntry(destPath, savesDir.path, innerExt);
              imported.add(romEntry);
              existingPaths.add(destPath);
            }
          }
        } else {
          final baseName = p.basename(file.name);
          final destPath = p.join(romsDir.path, baseName);
          await File(destPath).writeAsBytes(bytes);
          log.info('Imported $baseName (${bytes.length} bytes)',
              source: 'Library');
          if (!existingPaths.contains(destPath)) {
            final romEntry = _createEntry(destPath, savesDir.path, ext);
            imported.add(romEntry);
            existingPaths.add(destPath);
          }
        }
      } catch (e, stack) {
        log.error(
          'Failed to import ${file.name}: $e\n$stack',
          source: 'Library',
        );
      }
    }

    if (imported.isNotEmpty) {
      await _saveLibrary([...imported, ...current]);
    }
    log.info('Import finished: ${imported.length} new game(s)',
        source: 'Library');
    return imported;
  }

  String? _readGameCode(String romPath, GamePlatform platform) {
    try {
      final raf = File(romPath).openSync(mode: FileMode.read);
      try {
        final offset = platform == GamePlatform.gba ? 0xAC : 0x13F;
        if (raf.lengthSync() < offset + 4) return null;
        raf.setPositionSync(offset);
        final bytes = raf.readSync(4);
        final valid = bytes.every((b) => b >= 0x30 && b <= 0x5A);
        if (!valid) return null;
        return String.fromCharCodes(bytes);
      } finally {
        raf.closeSync();
      }
    } catch (_) {
      return null;
    }
  }

  RomEntry _createEntry(String destPath, String saveDir, String ext) {
    final title = p.basenameWithoutExtension(destPath);
    final platform = GamePlatform.fromExtension(ext);
    return RomEntry(
      id: '${DateTime.now().microsecondsSinceEpoch}_${title.hashCode}',
      title: title,
      romPath: destPath,
      saveDir: saveDir,
      platform: platform,
      gameCode: _readGameCode(destPath, platform),
      addedAt: DateTime.now(),
    );
  }

  Future<void> markPlayed(String romId) async {
    final entries = await loadLibrary();
    final updated = entries
        .map(
            (e) => e.id == romId ? e.copyWith(lastPlayedAt: DateTime.now()) : e)
        .toList();
    await _saveLibrary(updated);
  }


  File _manualCoverFile(RomEntry entry) {
    return File(p.join(entry.saveDir, 'covers', '${entry.id}.cover.bmp'));
  }

  /// 解析游戏封面：优先使用手动指定的独立副本（原存档被删不受影响）；
  /// 否则自动扫描 ss0..ss6 中最新修改的存档截图。
  CoverImageInfo? resolveCoverImage(RomEntry entry) {
    final manual = _manualCoverFile(entry);
    if (manual.existsSync()) {
      return CoverImageInfo(
        file: manual,
        modifiedMs: manual.statSync().modified.millisecondsSinceEpoch,
        isManual: true,
      );
    }
    final romBase = p.basenameWithoutExtension(entry.romPath);
    File? latestFile;
    DateTime? latestTime;
    for (int slot = 0; slot <= 6; slot++) {
      final f = File(p.join(entry.saveDir, '$romBase.ss$slot.bmp'));
      if (!f.existsSync()) continue;
      final mod = f.statSync().modified;
      if (latestTime == null || mod.isAfter(latestTime)) {
        latestTime = mod;
        latestFile = f;
      }
    }
    if (latestFile != null && latestTime != null) {
      return CoverImageInfo(
        file: latestFile,
        modifiedMs: latestTime.millisecondsSinceEpoch,
        isManual: false,
      );
    }
    return null;
  }

  Future<void> setManualCover(RomEntry entry, String sourceBmpPath) async {
    final src = File(sourceBmpPath);
    if (!src.existsSync()) return;
    final dest = _manualCoverFile(entry);
    if (!dest.parent.existsSync()) {
      await dest.parent.create(recursive: true);
    }
    await src.copy(dest.path);
  }

  Future<void> clearManualCover(RomEntry entry) async {
    final manual = _manualCoverFile(entry);
    if (manual.existsSync()) {
      await manual.delete();
    }
  }

  Future<void> removeFromLibrary(String romId) async {
    final entries = await loadLibrary();
    entries.removeWhere((e) => e.id == romId);
    await _saveLibrary(entries);
  }
}
