import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../models/emulator_settings.dart';

class SettingsService {
  static const _prefsKey = 'alphagba_settings_v1';
  final ValueNotifier<EmulatorSettings> notifier =
      ValueNotifier(const EmulatorSettings());

  Future<void> load() async {
    final prefs = await SharedPreferences.getInstance();
    final raw = prefs.getString(_prefsKey);
    if (raw == null || raw.isEmpty) return;
    try {
      notifier.value =
          EmulatorSettings.fromJson(jsonDecode(raw) as Map<String, dynamic>);
    } catch (_) {
      notifier.value = const EmulatorSettings();
    }
  }

  Future<void> update(EmulatorSettings next) async {
    notifier.value = next;
    final prefs = await SharedPreferences.getInstance();
    await prefs.setString(_prefsKey, jsonEncode(next.toJson()));
  }
}
