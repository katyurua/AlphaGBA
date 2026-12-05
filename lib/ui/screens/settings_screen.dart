import 'package:flutter/material.dart';
import '../../l10n/app_localizations.dart';

import '../../core/emulator/emulator_engine.dart';
import '../../core/models/emulator_settings.dart';
import '../../core/services/settings_service.dart';
import '../theme/controller_skins.dart';
import 'debug_logs_screen.dart';

class SettingsScreen extends StatelessWidget {
  final SettingsService settingsService;
  final EmulatorEngine engine;

  const SettingsScreen({
    super.key,
    required this.settingsService,
    required this.engine,
  });

  String _skinLabel(AppLocalizations l10n, ControllerSkin skin) {
    switch (skin) {
      case ControllerSkin.classicIndigo:
        return l10n.skinClassicIndigo;
      case ControllerSkin.glacier:
        return l10n.skinGlacier;
      case ControllerSkin.flameRed:
        return l10n.skinFlameRed;
      case ControllerSkin.charcoal:
        return l10n.skinCharcoal;
      case ControllerSkin.retroDmg:
        return l10n.skinRetroDmg;
    }
  }

  @override
  Widget build(BuildContext context) {
    final l10n = AppLocalizations.of(context)!;
    return Scaffold(
      appBar: AppBar(title: Text(l10n.settingsTitle)),
      body: ValueListenableBuilder<EmulatorSettings>(
        valueListenable: settingsService.notifier,
        builder: (context, settings, _) {
          return ListView(
            children: [
              ListTile(
                leading: const Icon(Icons.language_rounded),
                title: Text(l10n.language),
                trailing: DropdownButton<String?>(
                  value: settings.localeCode,
                  underline: const SizedBox.shrink(),
                  items: [
                    DropdownMenuItem(
                      value: null,
                      child: Text(l10n.languageSystem),
                    ),
                    DropdownMenuItem(
                      value: 'en',
                      child: Text(l10n.languageEn),
                    ),
                    DropdownMenuItem(
                      value: 'zh',
                      child: Text(l10n.languageZh),
                    ),
                  ],
                  onChanged: (v) {
                    settingsService.update(
                      v == null
                          ? settings.copyWith(clearLocale: true)
                          : settings.copyWith(localeCode: v),
                    );
                  },
                ),
              ),
              const Divider(height: 1),
              ListTile(
                leading: const Icon(Icons.palette_rounded),
                title: Text(l10n.controllerSkin),
                subtitle: Text(_skinLabel(l10n, settings.skin)),
              ),
              Padding(
                padding:
                    const EdgeInsets.symmetric(horizontal: 16, vertical: 6),
                child: Wrap(
                  spacing: 10,
                  runSpacing: 10,
                  children: ControllerSkin.values.map((skin) {
                    final pal = getSkinPalette(skin);
                    final selected = settings.skin == skin;
                    return ChoiceChip(
                      avatar:
                          CircleAvatar(backgroundColor: pal.shellBackground),
                      label: Text(_skinLabel(l10n, skin)),
                      selected: selected,
                      onSelected: (_) =>
                          settingsService.update(settings.copyWith(skin: skin)),
                    );
                  }).toList(),
                ),
              ),
              const Divider(height: 1),
              ListTile(
                leading: const Icon(Icons.speed_rounded),
                title: Text(l10n.fastForwardSpeed),
                trailing: DropdownButton<double>(
                  value: settings.fastForwardSpeed,
                  underline: const SizedBox.shrink(),
                  items: const [2.0, 3.0, 5.0, 10.0, 16.0]
                      .map((s) => DropdownMenuItem(
                            value: s,
                            child: Text('${s.toStringAsFixed(0)}x'),
                          ))
                      .toList(),
                  onChanged: (v) {
                    if (v == null) return;
                    settingsService
                        .update(settings.copyWith(fastForwardSpeed: v));
                  },
                ),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.volume_off_rounded),
                title: Text(l10n.audioMuted),
                value: settings.audioMuted,
                onChanged: (v) async {
                  await engine.audio.setMuted(v);
                  await settingsService
                      .update(settings.copyWith(audioMuted: v));
                },
              ),
              ListTile(
                leading: const Icon(Icons.volume_up_rounded),
                title: Text(l10n.audioVolume),
                subtitle: Slider(
                  value: settings.audioVolume,
                  onChanged: settings.audioMuted
                      ? null
                      : (v) async {
                          await engine.audio.setVolume(v);
                          await settingsService
                              .update(settings.copyWith(audioVolume: v));
                        },
                ),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.vibration_rounded),
                title: Text(l10n.hapticFeedback),
                value: settings.hapticFeedback,
                onChanged: (v) => settingsService
                    .update(settings.copyWith(hapticFeedback: v)),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.monitor_heart_rounded),
                title: Text(l10n.showFps),
                value: settings.showFps,
                onChanged: (v) =>
                    settingsService.update(settings.copyWith(showFps: v)),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.grid_on_rounded),
                title: Text(l10n.pixelFilter),
                value: settings.crispPixelFilter,
                onChanged: (v) => settingsService
                    .update(settings.copyWith(crispPixelFilter: v)),
              ),
              const Divider(height: 1),
              ListTile(
                leading: const Icon(Icons.bug_report_rounded),
                title: Text(l10n.debugLogs),
                trailing: const Icon(Icons.chevron_right_rounded),
                onTap: () => Navigator.of(context).push(
                  MaterialPageRoute<void>(
                    builder: (_) => const DebugLogsScreen(),
                  ),
                ),
              ),
            ],
          );
        },
      ),
    );
  }
}
