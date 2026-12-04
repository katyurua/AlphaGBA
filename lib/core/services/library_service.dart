import 'dart:convert';
import 'dart:io';

import 'package:archive/archive_io.dart';
import 'package:file_picker/file_picker.dart';
import 'package:path/path.dart' as p;
import 'package:path_provider/path_provider.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../models/rom_entry.dart';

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
    final result = await FilePicker.platform.pickFiles(
      allowMultiple: true,
      type: FileType.custom,
      allowedExtensions: ['gba', 'gbc', 'gb', 'zip'],
    );
    if (result == null || result.files.isEmpty) return [];

    final romsDir = await _ensureDir('roms');
    final savesDir = await _ensureDir('saves');
    final current = await loadLibrary();
    final existingPaths = current.map((e) => e.romPath).toSet();
    final imported = <RomEntry>[];

    for (final file in result.files) {
      final srcPath = file.path;
      if (srcPath == null) continue;
      final ext = p.extension(srcPath).toLowerCase();

      if (ext == '.zip') {
        final bytes = await File(srcPath).readAsBytes();
        final archive = ZipDecoder().decodeBytes(bytes);
        for (final entry in archive) {
          if (!entry.isFile) continue;
          final innerExt = p.extension(entry.name).toLowerCase();
          if (!_supportedExts.contains(innerExt)) continue;
          final baseName = p.basename(entry.name);
          final destPath = p.join(romsDir.path, baseName);
          await File(destPath).writeAsBytes(entry.content as List<int>);
          if (!existingPaths.contains(destPath)) {
            final romEntry = _createEntry(destPath, savesDir.path, innerExt);
            imported.add(romEntry);
            existingPaths.add(destPath);
          }
        }
      } else if (_supportedExts.contains(ext)) {
        final baseName = p.basename(srcPath);
        final destPath = p.join(romsDir.path, baseName);
        if (srcPath != destPath) {
          await File(srcPath).copy(destPath);
        }
        if (!existingPaths.contains(destPath)) {
          final romEntry = _createEntry(destPath, savesDir.path, ext);
          imported.add(romEntry);
          existingPaths.add(destPath);
        }
      }
    }

    if (imported.isNotEmpty) {
      await _saveLibrary([...imported, ...current]);
    }
    return imported;
  }

  RomEntry _createEntry(String destPath, String saveDir, String ext) {
    final title = p.basenameWithoutExtension(destPath);
    return RomEntry(
      id: '${DateTime.now().microsecondsSinceEpoch}_${title.hashCode}',
      title: title,
      romPath: destPath,
      saveDir: saveDir,
      platform: GamePlatform.fromExtension(ext),
      addedAt: DateTime.now(),
    );
  }

  Future<void> markPlayed(String romId) async {
    final entries = await loadLibrary();
    final updated = entries
        .map((e) => e.id == romId ? e.copyWith(lastPlayedAt: DateTime.now()) : e)
        .toList();
    await _saveLibrary(updated);
  }

  Future<void> removeFromLibrary(String romId) async {
    final entries = await loadLibrary();
    entries.removeWhere((e) => e.id == romId);
    await _saveLibrary(entries);
  }
}
