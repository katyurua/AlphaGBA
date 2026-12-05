import 'dart:convert';
import 'dart:io';

import 'package:file_picker/file_picker.dart';
import 'package:path/path.dart' as p;
import 'package:path_provider/path_provider.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../../platform/android/native_bridge.dart';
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
  static const _archiveExts = {'.zip', '.7z', '.rar'};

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
      allowedExtensions: ['gba', 'gbc', 'gb', 'zip', '7z', 'rar'],
      withData: false,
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
      if (!_archiveExts.contains(ext) && !_supportedExts.contains(ext)) {
        log.warn('Skipping unsupported file: ${file.name}', source: 'Library');
        continue;
      }

      final srcPath = file.path;
      if (srcPath == null) {
        log.warn('Skipping ${file.name}: no file path available',
            source: 'Library');
        continue;
      }

      try {
        if (_archiveExts.contains(ext)) {
          log.info('Extracting archive natively via libarchive: ${file.name}',
              source: 'Library');
          final extractedPaths =
              await NativeBridge.methodChannel.invokeListMethod<String>(
            'extractArchive',
            {'archivePath': srcPath, 'destDir': romsDir.path},
          );
          for (final destPath in extractedPaths ?? const <String>[]) {
            final innerExt = p.extension(destPath).toLowerCase();
            if (!_supportedExts.contains(innerExt)) continue;
            log.info('Extracted ROM: $destPath', source: 'Library');
            if (!existingPaths.contains(destPath)) {
              final romEntry = _createEntry(destPath, savesDir.path, innerExt);
              imported.add(romEntry);
              existingPaths.add(destPath);
            }
          }
        } else {
          final baseName = p.basename(file.name);
          final destPath = p.join(romsDir.path, baseName);
          if (srcPath != destPath) {
            await File(srcPath).copy(destPath);
          }
          log.info('Imported $baseName', source: 'Library');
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


  Future<RomEntry> duplicateRomForDualPlay(RomEntry source) async {
    final romsDir = await _ensureDir('roms');
    final savesDir = await _ensureDir('saves');
    final ext = p.extension(source.romPath);
    final rawBase = p.basenameWithoutExtension(source.romPath);
    final cleanBase = rawBase.replaceFirst(RegExp(r'\s*\(copy\d+\)$'), '');

    int n = 1;
    late String destPath;
    late String copyLabel;
    while (true) {
      copyLabel = 'copy$n';
      destPath = p.join(romsDir.path, '$cleanBase ($copyLabel)$ext');
      if (!File(destPath).existsSync()) break;
      n++;
    }

    await File(source.romPath).copy(destPath);
    final newEntry = RomEntry(
      id: '${DateTime.now().microsecondsSinceEpoch}_${destPath.hashCode}',
      title: '$cleanBase ($copyLabel)',
      romPath: destPath,
      saveDir: savesDir.path,
      platform: source.platform,
      gameCode: source.gameCode,
      copyLabel: copyLabel,
      addedAt: DateTime.now(),
    );

    final current = await loadLibrary();
    await _saveLibrary([newEntry, ...current]);
    DebugLogService.instance.info(
      'Created dual-play ROM copy: ${newEntry.title} -> $destPath',
      source: 'Library',
    );
    return newEntry;
  }

  Future<void> removeFromLibrary(String romId) async {
    final entries = await loadLibrary();
    entries.removeWhere((e) => e.id == romId);
    await _saveLibrary(entries);
  }
}
