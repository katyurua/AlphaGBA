import 'dart:convert';

import 'package:shared_preferences/shared_preferences.dart';

import '../emulator/emulator_cheat_manager.dart';

class CheatStorageService {
  String _key(String romId) => 'alphagba_cheats_$romId';

  Future<List<CheatCode>> loadCheats(String romId) async {
    final prefs = await SharedPreferences.getInstance();
    final raw = prefs.getString(_key(romId));
    if (raw == null || raw.isEmpty) return [];
    final list = jsonDecode(raw) as List<dynamic>;
    return list
        .map((e) => CheatCode.fromJson(e as Map<String, dynamic>))
        .toList();
  }

  Future<void> saveCheats(String romId, List<CheatCode> cheats) async {
    final prefs = await SharedPreferences.getInstance();
    await prefs.setString(
      _key(romId),
      jsonEncode(cheats.map((e) => e.toJson()).toList()),
    );
  }
}
