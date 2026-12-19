import 'package:flutter/material.dart';

import '../../core/emulator/emulator_engine.dart';
import '../../core/models/emulator_settings.dart';
import '../../core/services/settings_service.dart';
import '../../l10n/app_localizations.dart';
import '../theme/controller_skins.dart';
import 'about_screen.dart';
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
      case ControllerSkin.arcticWhite:
        return l10n.skinArcticWhite;
      case ControllerSkin.fuchsia:
        return l10n.skinFuchsia;
      case ControllerSkin.orangeSpice:
        return l10n.skinOrangeSpice;
      case ControllerSkin.charcoal:
        return l10n.skinCharcoal;
      case ControllerSkin.platinumSilver:
        return l10n.skinPlatinumSilver;
      case ControllerSkin.cobaltBlue:
        return l10n.skinCobaltBlue;
      case ControllerSkin.flameRed:
        return l10n.skinFlameRed;
      case ControllerSkin.onyxBlack:
        return l10n.skinOnyxBlack;
      case ControllerSkin.pearlBlue:
        return l10n.skinPearlBlue;
      case ControllerSkin.pearlPink:
        return l10n.skinPearlPink;
      case ControllerSkin.nesClassic:
        return l10n.skinNesClassic;
      case ControllerSkin.pikachuYellow:
        return l10n.skinPikachuYellow;
      case ControllerSkin.retroDmg:
        return l10n.skinRetroDmg;
      case ControllerSkin.oledBlack:
        return l10n.skinOledBlack;
    }
  }

  Future<void> _updateAndSync(EmulatorSettings next) async {
    await settingsService.update(next);
    await engine.controller.applyCoreOptions(next.toCoreOptionsMap());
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
              Container(
                margin: const EdgeInsets.fromLTRB(16, 12, 16, 4),
                decoration: BoxDecoration(
                  color: Colors.amber.withValues(alpha: 0.12),
                  borderRadius: BorderRadius.circular(14),
                  border: Border.all(
                    color: Colors.amber.withValues(alpha: 0.65),
                    width: 1.4,
                  ),
                ),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Padding(
                      padding: const EdgeInsets.fromLTRB(14, 10, 14, 2),
                      child: Row(
                        children: [
                          const Icon(Icons.science_rounded,
                              color: Colors.amber, size: 20),
                          const SizedBox(width: 8),
                          Text(
                            l10n.experimentalFeatures,
                            style: Theme.of(context)
                                .textTheme
                                .titleSmall
                                ?.copyWith(
                                  fontWeight: FontWeight.w800,
                                  color: Colors.amber.shade700,
                                ),
                          ),
                          const SizedBox(width: 8),
                          Container(
                            padding: const EdgeInsets.symmetric(
                                horizontal: 7, vertical: 2),
                            decoration: BoxDecoration(
                              color: Colors.amber,
                              borderRadius: BorderRadius.circular(6),
                            ),
                            child: Text(
                              l10n.experimentalBadge,
                              style: const TextStyle(
                                color: Colors.black87,
                                fontSize: 10,
                                fontWeight: FontWeight.w900,
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                    SwitchListTile(
                      secondary: const Icon(Icons.splitscreen_rounded),
                      title: Text(l10n.dualScreenLinkMode),
                      subtitle: Text(l10n.dualScreenLinkDesc),
                      value: settings.experimentalDualScreen,
                      onChanged: (v) => settingsService.update(
                        settings.copyWith(experimentalDualScreen: v),
                      ),
                    ),
                  ],
                ),
              ),
              _SectionHeader(title: l10n.sectionGeneral),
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
              ListTile(
                leading: const Icon(Icons.screen_rotation_rounded),
                title: Text(l10n.screenOrientation),
                trailing: DropdownButton<ScreenOrientationMode>(
                  value: settings.orientationMode,
                  underline: const SizedBox.shrink(),
                  items: [
                    DropdownMenuItem(
                      value: ScreenOrientationMode.portrait,
                      child: Text(l10n.orientationPortrait),
                    ),
                    DropdownMenuItem(
                      value: ScreenOrientationMode.landscape,
                      child: Text(l10n.orientationLandscape),
                    ),
                    DropdownMenuItem(
                      value: ScreenOrientationMode.system,
                      child: Text(l10n.orientationSystem),
                    ),
                  ],
                  onChanged: (v) {
                    if (v != null) {
                      settingsService
                          .update(settings.copyWith(orientationMode: v));
                    }
                  },
                ),
              ),
              ListTile(
                leading: const Icon(Icons.palette_rounded),
                title: Text(l10n.controllerSkin),
                subtitle: Text(_skinLabel(l10n, settings.skin)),
              ),
              Padding(
                padding:
                    const EdgeInsets.symmetric(horizontal: 16, vertical: 6),
                child: Wrap(
                  spacing: 8,
                  runSpacing: 8,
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
              ListTile(
                leading: const Icon(Icons.opacity_rounded),
                title: Text(l10n.controllerOpacity),
                subtitle: Slider(
                  value: settings.controllerOpacity,
                  min: 0.3,
                  max: 1.0,
                  divisions: 7,
                  onChanged: (v) => settingsService
                      .update(settings.copyWith(controllerOpacity: v)),
                ),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.sports_esports_outlined),
                title: Text(l10n.autoHideGamepad),
                value: settings.autoHideControlsOnGamepad,
                onChanged: (v) => settingsService.update(
                    settings.copyWith(autoHideControlsOnGamepad: v)),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.vibration_rounded),
                title: Text(l10n.hapticFeedback),
                value: settings.hapticFeedback,
                onChanged: (v) => settingsService
                    .update(settings.copyWith(hapticFeedback: v)),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.gamepad_rounded),
                title: Text(l10n.allowOpposingDirections),
                value: settings.allowOpposingDirections,
                onChanged: (v) => _updateAndSync(
                    settings.copyWith(allowOpposingDirections: v)),
              ),
              const Divider(height: 1),
              _SectionHeader(title: l10n.sectionCore),
              ListTile(
                leading: const Icon(Icons.memory_rounded),
                title: Text(l10n.singleCoreLabel),
                trailing: DropdownButton<EmulatorCoreType>(
                  value: settings.singleCore,
                  underline: const SizedBox.shrink(),
                  items: EmulatorCoreType.values
                      .map((c) => DropdownMenuItem(
                            value: c,
                            child: Text(c.displayName),
                          ))
                      .toList(),
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(singleCore: v));
                    }
                  },
                ),
              ),
              ListTile(
                leading: const Icon(Icons.cable_rounded),
                title: Text(l10n.dualCoreLabel),
                trailing: DropdownButton<EmulatorCoreType>(
                  value: settings.dualCore,
                  underline: const SizedBox.shrink(),
                  items: EmulatorCoreType.values
                      .map((c) => DropdownMenuItem(
                            value: c,
                            child: Text(c.displayName),
                          ))
                      .toList(),
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(dualCore: v));
                    }
                  },
                ),
              ),
              ListTile(
                leading: const Icon(Icons.sync_alt_rounded),
                title: const Text('VBA-M 联机方式'),
                subtitle: Text(
                  settings.vbamLinkMode == VbamLinkMode.broker
                      ? '默认 0258 双线程 FIFO 锁步（已优化流畅度与结束握手）'
                      : '备选 0304 上游原生 StartCableIPC/UpdateCableIPC 共享结构',
                  style: const TextStyle(fontSize: 11),
                ),
                trailing: DropdownButton<VbamLinkMode>(
                  value: settings.vbamLinkMode,
                  underline: const SizedBox.shrink(),
                  items: VbamLinkMode.values
                      .map((m) => DropdownMenuItem(
                            value: m,
                            child: Text(
                              m == VbamLinkMode.broker ? 'FIFO 桥接 (默认)' : '原生 CableIPC',
                              style: const TextStyle(fontSize: 13),
                            ),
                          ))
                      .toList(),
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(vbamLinkMode: v));
                    }
                  },
                ),
              ),
              Padding(
                padding: const EdgeInsets.fromLTRB(16, 0, 16, 8),
                child: Text(
                  l10n.coreSwitchHint,
                  style: Theme.of(context).textTheme.bodySmall,
                ),
              ),
              const Divider(height: 1),
              _SectionHeader(title: l10n.sectionVideo),
              SwitchListTile(
                secondary: const Icon(Icons.bug_report_rounded),
                title: Text(l10n.linkDebugOverlayTitle),
                subtitle: Text(l10n.linkDebugOverlayDesc),
                value: settings.linkDebugOverlay,
                onChanged: (v) =>
                    settingsService.update(settings.copyWith(linkDebugOverlay: v)),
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
                onChanged: (v) =>
                    _updateAndSync(settings.copyWith(crispPixelFilter: v)),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.layers_rounded),
                title: Text(l10n.interframeBlending),
                subtitle: Text(l10n.interframeBlendingDesc),
                value: settings.interframeBlending,
                onChanged: (v) =>
                    _updateAndSync(settings.copyWith(interframeBlending: v)),
              ),
              const Divider(height: 1),
              _SectionHeader(title: l10n.sectionAudio),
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
                secondary: const Icon(Icons.fast_forward_rounded),
                title: Text(l10n.muteDuringFastForward),
                value: settings.muteDuringFastForward,
                onChanged: (v) =>
                    _updateAndSync(settings.copyWith(muteDuringFastForward: v)),
              ),
              ListTile(
                leading: const Icon(Icons.memory_rounded),
                title: Text(l10n.audioBufferSize),
                trailing: DropdownButton<int>(
                  value: settings.audioBufferSize,
                  underline: const SizedBox.shrink(),
                  items: const [512, 1024, 2048, 4096]
                      .map((v) => DropdownMenuItem(value: v, child: Text('$v')))
                      .toList(),
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(audioBufferSize: v));
                    }
                  },
                ),
              ),
              ListTile(
                leading: const Icon(Icons.graphic_eq_rounded),
                title: Text(l10n.audioSampleRate),
                trailing: DropdownButton<int>(
                  value: settings.audioSampleRate,
                  underline: const SizedBox.shrink(),
                  items: const [32768, 44100, 48000]
                      .map((v) =>
                          DropdownMenuItem(value: v, child: Text('$v Hz')))
                      .toList(),
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(audioSampleRate: v));
                    }
                  },
                ),
              ),
              const Divider(height: 1),
              _SectionHeader(title: l10n.sectionEmulation),
              ListTile(
                leading: const Icon(Icons.skip_next_rounded),
                title: Text(l10n.frameskip),
                trailing: DropdownButton<int>(
                  value: settings.frameskip,
                  underline: const SizedBox.shrink(),
                  items: [
                    DropdownMenuItem(
                        value: -1, child: Text(l10n.frameskipAuto)),
                    DropdownMenuItem(value: 0, child: Text(l10n.frameskipOff)),
                    for (final f in [1, 2, 3, 4])
                      DropdownMenuItem(value: f, child: Text('$f')),
                  ],
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(frameskip: v));
                    }
                  },
                ),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.flash_on_rounded),
                title: Text(l10n.skipBios),
                value: settings.skipBios,
                onChanged: (v) =>
                    _updateAndSync(settings.copyWith(skipBios: v)),
              ),
              ListTile(
                leading: const Icon(Icons.speed_rounded),
                title: Text(l10n.idleOptimization),
                trailing: DropdownButton<String>(
                  value: settings.idleOptimization,
                  underline: const SizedBox.shrink(),
                  items: [
                    DropdownMenuItem(
                        value: 'detect', child: Text(l10n.idleOptDetect)),
                    DropdownMenuItem(
                        value: 'remove', child: Text(l10n.idleOptRemove)),
                    DropdownMenuItem(
                        value: 'ignore', child: Text(l10n.idleOptIgnore)),
                  ],
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(idleOptimization: v));
                    }
                  },
                ),
              ),
              const Divider(height: 1),
              _SectionHeader(title: l10n.sectionHardware),
              ListTile(
                leading: const Icon(Icons.devices_rounded),
                title: Text(l10n.gbModel),
                trailing: DropdownButton<String>(
                  value: settings.gbModel,
                  underline: const SizedBox.shrink(),
                  items: [
                    DropdownMenuItem(
                        value: 'Autodetect', child: Text(l10n.gbModelAuto)),
                    const DropdownMenuItem(value: 'DMG', child: Text('DMG')),
                    const DropdownMenuItem(value: 'CGB', child: Text('CGB')),
                    const DropdownMenuItem(value: 'SGB', child: Text('SGB')),
                    const DropdownMenuItem(value: 'AGB', child: Text('AGB')),
                  ],
                  onChanged: (v) {
                    if (v != null) {
                      _updateAndSync(settings.copyWith(gbModel: v));
                    }
                  },
                ),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.crop_free_rounded),
                title: Text(l10n.sgbBorders),
                value: settings.sgbBorders,
                onChanged: (v) =>
                    _updateAndSync(settings.copyWith(sgbBorders: v)),
              ),
              SwitchListTile(
                secondary: const Icon(Icons.restore_page_rounded),
                title: Text(l10n.autoSaveLoadState),
                subtitle: Text(l10n.autoSaveLoadStateDesc),
                value: settings.autoSaveLoadState,
                onChanged: (v) => settingsService
                    .update(settings.copyWith(autoSaveLoadState: v)),
              ),
              ListTile(
                leading: const Icon(Icons.save_as_rounded),
                title: Text(l10n.autoSaveInterval),
                trailing: DropdownButton<int>(
                  value: settings.autoSaveIntervalSec,
                  underline: const SizedBox.shrink(),
                  items: [
                    DropdownMenuItem(value: 0, child: Text(l10n.autoSaveOff)),
                    for (final sec in [15, 30, 60])
                      DropdownMenuItem(
                          value: sec, child: Text(l10n.secondsValue(sec))),
                  ],
                  onChanged: (v) {
                    if (v != null) {
                      settingsService
                          .update(settings.copyWith(autoSaveIntervalSec: v));
                    }
                  },
                ),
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
              ListTile(
                leading: const Icon(Icons.info_outline_rounded),
                title: Text(l10n.aboutTitle),
                trailing: const Icon(Icons.chevron_right_rounded),
                onTap: () => Navigator.of(context).push(
                  MaterialPageRoute<void>(
                    builder: (_) => const AboutScreen(),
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

class _SectionHeader extends StatelessWidget {
  final String title;
  const _SectionHeader({required this.title});

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.fromLTRB(16, 14, 16, 4),
      child: Text(
        title,
        style: Theme.of(context).textTheme.labelLarge?.copyWith(
              color: Theme.of(context).colorScheme.primary,
              fontWeight: FontWeight.w700,
            ),
      ),
    );
  }
}
