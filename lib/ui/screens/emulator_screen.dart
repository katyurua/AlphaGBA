import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:path/path.dart' as p;

import '../../core/emulator/emulator_cheat_manager.dart';
import '../../core/emulator/emulator_controller.dart';
import '../../core/emulator/emulator_engine.dart';
import '../../core/emulator/emulator_input.dart';
import '../../core/models/emulator_settings.dart';
import '../../core/models/rom_entry.dart';
import '../../core/services/cheat_storage_service.dart';
import '../../core/services/debug_log_service.dart';
import '../../core/services/settings_service.dart';
import '../../l10n/app_localizations.dart';
import '../theme/controller_skins.dart';
import '../widgets/virtual_controller.dart';
import 'settings_screen.dart';

class EmulatorScreen extends StatefulWidget {
  final RomEntry rom;
  final EmulatorEngine engine;
  final SettingsService settingsService;
  final CheatStorageService cheatStorageService;

  const EmulatorScreen({
    super.key,
    required this.rom,
    required this.engine,
    required this.settingsService,
    required this.cheatStorageService,
  });

  @override
  State<EmulatorScreen> createState() => _EmulatorScreenState();
}

class _EmulatorScreenState extends State<EmulatorScreen>
    with WidgetsBindingObserver {
  static const List<double> _speedTiers = [1.0, 2.0, 4.0, 8.0, 16.0];

  final FocusNode _focusNode = FocusNode();
  double _currentSpeed = 1.0;
  bool _paused = false;
  Timer? _autoSaveTimer;
  List<CheatCode> _cheats = [];

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _startEmulator();
    _resetAutoSaveTimer();
  }

  void _resetAutoSaveTimer() {
    _autoSaveTimer?.cancel();
    final sec = widget.settingsService.notifier.value.autoSaveIntervalSec;
    if (sec > 0) {
      _autoSaveTimer = Timer.periodic(
        Duration(seconds: sec),
        (_) => widget.engine.saveManager.flushBatterySave(),
      );
    }
  }

  Future<void> _startEmulator() async {
    try {
      final settings = widget.settingsService.notifier.value;
      DebugLogService.instance.info(
        'Starting ROM: ${widget.rom.title} (${widget.rom.romPath})',
        source: 'EmulatorScreen',
      );
      await widget.engine.controller.initialize();
      await widget.engine.audio.setMuted(settings.audioMuted);
      await widget.engine.audio.setVolume(settings.audioVolume);
      await widget.engine.controller
          .applyCoreOptions(settings.toCoreOptionsMap());
      await widget.engine.controller.setSpeedMultiplier(_currentSpeed);

      final ok = await widget.engine.controller.loadRom(
        romPath: widget.rom.romPath,
        saveDir: widget.rom.saveDir,
      );
      if (!ok) {
        if (!mounted) return;
        final l10n = AppLocalizations.of(context)!;
        ScaffoldMessenger.of(context).showSnackBar(
          SnackBar(content: Text(l10n.romLoadFailed)),
        );
        Navigator.of(context).pop();
        return;
      }

      _cheats = await widget.cheatStorageService.loadCheats(widget.rom.id);
      if (_cheats.isNotEmpty) {
        await widget.engine.cheatManager.applyCheats(_cheats);
      }
      DebugLogService.instance.info(
        'Emulator screen ready for ${widget.rom.title}',
        source: 'EmulatorScreen',
      );
    } catch (e, stack) {
      DebugLogService.instance.error(
        'Failed to start emulator: $e\n$stack',
        source: 'EmulatorScreen',
      );
      if (!mounted) return;
      final l10n = AppLocalizations.of(context)!;
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(content: Text(l10n.romLoadFailed)),
      );
      Navigator.of(context).pop();
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.paused ||
        state == AppLifecycleState.inactive) {
      widget.engine.saveManager.flushBatterySave();
      widget.engine.controller.pause();
    } else if (state == AppLifecycleState.resumed && !_paused) {
      widget.engine.controller.resume();
    }
  }

  @override
  void dispose() {
    _autoSaveTimer?.cancel();
    WidgetsBinding.instance.removeObserver(this);
    widget.engine.input.releaseAll();
    widget.engine.saveManager.flushBatterySave();
    widget.engine.controller.unload();
    _focusNode.dispose();
    super.dispose();
  }

  KeyEventResult _handleKeyEvent(FocusNode node, KeyEvent event) {
    final pressed = event is KeyDownEvent || event is KeyRepeatEvent;
    final released = event is KeyUpEvent;
    if (!pressed && !released) return KeyEventResult.ignored;

    final btn = _mapPhysicalKey(event.logicalKey);
    if (btn == null) return KeyEventResult.ignored;
    widget.engine.input.setButtonState(btn, pressed);
    return KeyEventResult.handled;
  }

  GbaButton? _mapPhysicalKey(LogicalKeyboardKey key) {
    if (key == LogicalKeyboardKey.arrowUp || key == LogicalKeyboardKey.keyW) {
      return GbaButton.up;
    }
    if (key == LogicalKeyboardKey.arrowDown || key == LogicalKeyboardKey.keyS) {
      return GbaButton.down;
    }
    if (key == LogicalKeyboardKey.arrowLeft || key == LogicalKeyboardKey.keyA) {
      return GbaButton.left;
    }
    if (key == LogicalKeyboardKey.arrowRight ||
        key == LogicalKeyboardKey.keyD) {
      return GbaButton.right;
    }
    if (key == LogicalKeyboardKey.keyZ ||
        key == LogicalKeyboardKey.gameButtonA) {
      return GbaButton.a;
    }
    if (key == LogicalKeyboardKey.keyX ||
        key == LogicalKeyboardKey.gameButtonB) {
      return GbaButton.b;
    }
    if (key == LogicalKeyboardKey.keyQ ||
        key == LogicalKeyboardKey.gameButtonLeft1) {
      return GbaButton.l;
    }
    if (key == LogicalKeyboardKey.keyE ||
        key == LogicalKeyboardKey.gameButtonRight1) {
      return GbaButton.r;
    }
    if (key == LogicalKeyboardKey.enter ||
        key == LogicalKeyboardKey.gameButtonStart) {
      return GbaButton.start;
    }
    if (key == LogicalKeyboardKey.shiftRight ||
        key == LogicalKeyboardKey.gameButtonSelect) {
      return GbaButton.select;
    }
    return null;
  }

  Future<void> _selectSpeed(double speed) async {
    if (_currentSpeed == speed) return;
    setState(() => _currentSpeed = speed);
    await widget.engine.controller.setSpeedMultiplier(speed);
  }

  Future<void> _togglePause() async {
    if (_paused) {
      await widget.engine.controller.resume();
    } else {
      await widget.engine.controller.pause();
    }
    setState(() => _paused = !_paused);
  }

  Future<void> _openSaveStatesSheet() async {
    final l10n = AppLocalizations.of(context)!;
    final romBase = p.basenameWithoutExtension(widget.rom.romPath);
    final slots = await widget.engine.saveManager.listSaveSlots(
      saveDir: widget.rom.saveDir,
      romBaseName: romBase,
    );
    if (!mounted) return;
    await showModalBottomSheet<void>(
      context: context,
      builder: (ctx) => SafeArea(
        child: ListView.builder(
          shrinkWrap: true,
          itemCount: slots.length,
          itemBuilder: (_, idx) {
            final info = slots[idx];
            return ListTile(
              leading: CircleAvatar(child: Text('${info.slot}')),
              title: Text(l10n.saveSlot(info.slot)),
              subtitle: Text(
                info.exists
                    ? info.updatedAt!.toLocal().toString().substring(0, 16)
                    : l10n.emptySlot,
              ),
              trailing: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  TextButton(
                    onPressed: () async {
                      final ok =
                          await widget.engine.saveManager.saveState(info.slot);
                      if (!ctx.mounted) return;
                      Navigator.pop(ctx);
                      if (ok && mounted) {
                        ScaffoldMessenger.of(context).showSnackBar(
                          SnackBar(content: Text(l10n.saveSuccess(info.slot))),
                        );
                      }
                    },
                    child: Text(l10n.quickSave),
                  ),
                  if (info.exists)
                    FilledButton.tonal(
                      onPressed: () async {
                        final ok = await widget.engine.saveManager
                            .loadState(info.slot);
                        if (!ctx.mounted) return;
                        Navigator.pop(ctx);
                        if (ok && mounted) {
                          ScaffoldMessenger.of(context).showSnackBar(
                            SnackBar(
                                content: Text(l10n.loadSuccess(info.slot))),
                          );
                        }
                      },
                      child: Text(l10n.quickLoad),
                    ),
                ],
              ),
            );
          },
        ),
      ),
    );
  }

  Future<void> _openCheatsSheet() async {
    final l10n = AppLocalizations.of(context)!;
    await showModalBottomSheet<void>(
      context: context,
      isScrollControlled: true,
      builder: (ctx) => StatefulBuilder(
        builder: (ctx, setSheetState) => SafeArea(
          child: Padding(
            padding: const EdgeInsets.all(16),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                Row(
                  mainAxisAlignment: MainAxisAlignment.spaceBetween,
                  children: [
                    Text(
                      l10n.cheatsTitle,
                      style: Theme.of(ctx).textTheme.titleLarge,
                    ),
                    FilledButton.icon(
                      icon: const Icon(Icons.add),
                      label: Text(l10n.addCheat),
                      onPressed: () async {
                        final added = await _showAddCheatDialog(ctx);
                        if (added != null) {
                          _cheats.add(added);
                          await widget.cheatStorageService
                              .saveCheats(widget.rom.id, _cheats);
                          await widget.engine.cheatManager.applyCheats(_cheats);
                          setSheetState(() {});
                        }
                      },
                    ),
                  ],
                ),
                const SizedBox(height: 12),
                if (_cheats.isEmpty)
                  Padding(
                    padding: const EdgeInsets.symmetric(vertical: 24),
                    child: Text(l10n.noCheats),
                  )
                else
                  ..._cheats.asMap().entries.map((e) {
                    final idx = e.key;
                    final cheat = e.value;
                    return SwitchListTile(
                      title: Text(cheat.name),
                      subtitle: Text(cheat.code),
                      value: cheat.enabled,
                      onChanged: (v) async {
                        _cheats[idx] = cheat.copyWith(enabled: v);
                        await widget.cheatStorageService
                            .saveCheats(widget.rom.id, _cheats);
                        await widget.engine.cheatManager.applyCheats(_cheats);
                        setSheetState(() {});
                      },
                    );
                  }),
              ],
            ),
          ),
        ),
      ),
    );
  }

  Future<CheatCode?> _showAddCheatDialog(BuildContext ctx) async {
    final l10n = AppLocalizations.of(ctx)!;
    final nameCtrl = TextEditingController();
    final codeCtrl = TextEditingController();
    return showDialog<CheatCode>(
      context: ctx,
      builder: (dCtx) => AlertDialog(
        title: Text(l10n.addCheat),
        content: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            TextField(
              controller: nameCtrl,
              decoration: InputDecoration(labelText: l10n.cheatName),
            ),
            const SizedBox(height: 8),
            TextField(
              controller: codeCtrl,
              decoration: InputDecoration(labelText: l10n.cheatCode),
            ),
          ],
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(dCtx),
            child: Text(l10n.cancel),
          ),
          FilledButton(
            onPressed: () {
              if (codeCtrl.text.trim().isEmpty) return;
              Navigator.pop(
                dCtx,
                CheatCode(
                  id: '${DateTime.now().microsecondsSinceEpoch}',
                  name: nameCtrl.text.trim().isEmpty
                      ? 'Cheat'
                      : nameCtrl.text.trim(),
                  code: codeCtrl.text.trim(),
                ),
              );
            },
            child: Text(l10n.confirm),
          ),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final l10n = AppLocalizations.of(context)!;
    return ValueListenableBuilder<EmulatorSettings>(
      valueListenable: widget.settingsService.notifier,
      builder: (context, settings, _) {
        final palette = getSkinPalette(settings.skin);
        final isLandscape =
            MediaQuery.of(context).orientation == Orientation.landscape;

        final screenWidget = ValueListenableBuilder<int?>(
          valueListenable: widget.engine.renderer.textureId,
          builder: (_, texId, __) {
            if (texId == null) {
              return const Center(child: CircularProgressIndicator());
            }
            return ValueListenableBuilder<int>(
              valueListenable: widget.engine.renderer.videoWidth,
              builder: (_, w, __) {
                return ValueListenableBuilder<int>(
                  valueListenable: widget.engine.renderer.videoHeight,
                  builder: (_, h, __) {
                    return AspectRatio(
                      aspectRatio: w / h,
                      child: Texture(
                        textureId: texId,
                        filterQuality: settings.crispPixelFilter
                            ? FilterQuality.none
                            : FilterQuality.low,
                      ),
                    );
                  },
                );
              },
            );
          },
        );

        final speedBar = _SpeedSelectorBar(
          tiers: _speedTiers,
          currentSpeed: _currentSpeed,
          onSelected: _selectSpeed,
        );

        final hudBar = _QuickHudBar(
          paused: _paused,
          showFps: settings.showFps,
          metricsStream: widget.engine.controller.metricsStream,
          onBack: () => Navigator.of(context).pop(),
          onTogglePause: _togglePause,
          onSaveStates: _openSaveStatesSheet,
          onCheats: _openCheatsSheet,
          onSettings: () async {
            await Navigator.of(context).push(
              MaterialPageRoute<void>(
                builder: (_) => SettingsScreen(
                  settingsService: widget.settingsService,
                  engine: widget.engine,
                ),
              ),
            );
            _resetAutoSaveTimer();
          },
          l10n: l10n,
        );

        return Focus(
          focusNode: _focusNode,
          autofocus: true,
          onKeyEvent: _handleKeyEvent,
          child: Scaffold(
            backgroundColor: palette.shellBackground,
            body: SafeArea(
              child: isLandscape
                  ? Stack(
                      children: [
                        Center(
                          child: Column(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              Flexible(
                                child: Container(
                                  padding: const EdgeInsets.all(6),
                                  decoration: BoxDecoration(
                                    color: palette.bezelColor,
                                    borderRadius: BorderRadius.circular(12),
                                  ),
                                  child: screenWidget,
                                ),
                              ),
                              const SizedBox(height: 6),
                              speedBar,
                            ],
                          ),
                        ),
                        Positioned.fill(
                          child: VirtualController(
                            input: widget.engine.input,
                            palette: palette,
                            hapticEnabled: settings.hapticFeedback,
                            isLandscape: true,
                          ),
                        ),
                        Positioned(top: 6, left: 0, right: 0, child: hudBar),
                      ],
                    )
                  : Column(
                      children: [
                        hudBar,
                        ConstrainedBox(
                          constraints: BoxConstraints(
                            maxHeight:
                                MediaQuery.of(context).size.height * 0.42,
                          ),
                          child: Container(
                            margin: const EdgeInsets.fromLTRB(12, 4, 12, 6),
                            padding: const EdgeInsets.all(8),
                            decoration: BoxDecoration(
                              color: palette.bezelColor,
                              borderRadius: BorderRadius.circular(14),
                            ),
                            child: Center(child: screenWidget),
                          ),
                        ),
                        Padding(
                          padding: const EdgeInsets.symmetric(
                              horizontal: 16, vertical: 2),
                          child: speedBar,
                        ),
                        Expanded(
                          child: VirtualController(
                            input: widget.engine.input,
                            palette: palette,
                            hapticEnabled: settings.hapticFeedback,
                            isLandscape: false,
                          ),
                        ),
                      ],
                    ),
            ),
          ),
        );
      },
    );
  }
}

class _SpeedSelectorBar extends StatelessWidget {
  final List<double> tiers;
  final double currentSpeed;
  final ValueChanged<double> onSelected;

  const _SpeedSelectorBar({
    required this.tiers,
    required this.currentSpeed,
    required this.onSelected,
  });

  @override
  Widget build(BuildContext context) {
    return Container(
      height: 36,
      padding: const EdgeInsets.all(3),
      decoration: BoxDecoration(
        color: Colors.black.withValues(alpha: 0.42),
        borderRadius: BorderRadius.circular(18),
        border: Border.all(
          color: Colors.white.withValues(alpha: 0.14),
          width: 1,
        ),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: tiers.map((speed) {
          final selected = (currentSpeed - speed).abs() < 0.01;
          return Expanded(
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => onSelected(speed),
              child: AnimatedContainer(
                duration: const Duration(milliseconds: 120),
                alignment: Alignment.center,
                decoration: BoxDecoration(
                  color: selected
                      ? Colors.amberAccent.withValues(alpha: 0.92)
                      : Colors.transparent,
                  borderRadius: BorderRadius.circular(15),
                ),
                child: Text(
                  'X${speed.toInt()}',
                  style: TextStyle(
                    color: selected ? Colors.black87 : Colors.white,
                    fontSize: 12,
                    fontWeight: FontWeight.w800,
                    letterSpacing: 0.4,
                  ),
                ),
              ),
            ),
          );
        }).toList(),
      ),
    );
  }
}

class _QuickHudBar extends StatelessWidget {
  final bool paused;
  final bool showFps;
  final Stream<EmulatorMetrics> metricsStream;
  final VoidCallback onBack;
  final VoidCallback onTogglePause;
  final VoidCallback onSaveStates;
  final VoidCallback onCheats;
  final VoidCallback onSettings;
  final AppLocalizations l10n;

  const _QuickHudBar({
    required this.paused,
    required this.showFps,
    required this.metricsStream,
    required this.onBack,
    required this.onTogglePause,
    required this.onSaveStates,
    required this.onCheats,
    required this.onSettings,
    required this.l10n,
  });

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 2),
      child: Row(
        children: [
          IconButton(
            icon: const Icon(Icons.arrow_back_rounded, color: Colors.white),
            onPressed: onBack,
          ),
          if (showFps)
            StreamBuilder<EmulatorMetrics>(
              stream: metricsStream,
              builder: (_, snap) {
                final m = snap.data;
                if (m == null) return const SizedBox.shrink();
                return Container(
                  padding:
                      const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
                  decoration: BoxDecoration(
                    color: Colors.black.withValues(alpha: 0.45),
                    borderRadius: BorderRadius.circular(10),
                  ),
                  child: Text(
                    '${m.fps.toStringAsFixed(0)} FPS · ${m.speedMultiplier.toStringAsFixed(1)}x',
                    style: const TextStyle(
                      color: Colors.white,
                      fontSize: 11,
                      fontWeight: FontWeight.w700,
                    ),
                  ),
                );
              },
            ),
          const Spacer(),
          IconButton(
            icon: Icon(
              paused ? Icons.play_arrow_rounded : Icons.pause_rounded,
              color: Colors.white,
            ),
            tooltip: paused ? l10n.resume : l10n.pause,
            onPressed: onTogglePause,
          ),
          IconButton(
            icon: const Icon(Icons.save_rounded, color: Colors.white),
            tooltip: l10n.saveStates,
            onPressed: onSaveStates,
          ),
          IconButton(
            icon: const Icon(Icons.code_rounded, color: Colors.white),
            tooltip: l10n.cheatsTitle,
            onPressed: onCheats,
          ),
          IconButton(
            icon: const Icon(Icons.tune_rounded, color: Colors.white),
            tooltip: l10n.settingsTitle,
            onPressed: onSettings,
          ),
        ],
      ),
    );
  }
}
