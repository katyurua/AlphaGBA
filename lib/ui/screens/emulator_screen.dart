import 'dart:async';
import 'dart:io';

import 'package:file_picker/file_picker.dart';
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
import '../../core/services/lan_discovery_service.dart';
import '../../platform/android/native_bridge.dart';
import '../../core/services/library_service.dart';
import '../../core/services/settings_service.dart';
import '../../l10n/app_localizations.dart';
import '../theme/controller_skins.dart';
import '../widgets/virtual_controller.dart';
import '../widgets/link_debug_overlay.dart';
import 'settings_screen.dart';
import '../widgets/app_toast.dart';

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
  bool _hideTouchForGamepad = false;
  bool _editingLayout = false;
  String? _selectedControlKey;
  Timer? _autoSaveTimer;
  List<CheatCode> _cheats = [];
  final NativeBridge _lanBridge = NativeBridge();
  final LanDiscoveryService _lanDiscovery = LanDiscoveryService();
  Timer? _lanStatusTimer;
  int _lanState = 0;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _applyOrientation();
    _startEmulator();
    _resetAutoSaveTimer();
  }

  Future<void> _applyOrientation() async {
    final mode = widget.settingsService.notifier.value.orientationMode;
    switch (mode) {
      case ScreenOrientationMode.portrait:
        await SystemChrome.setPreferredOrientations([
          DeviceOrientation.portraitUp,
        ]);
        await SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge);
      case ScreenOrientationMode.landscape:
        await SystemChrome.setPreferredOrientations([
          DeviceOrientation.landscapeLeft,
          DeviceOrientation.landscapeRight,
        ]);
        await SystemChrome.setEnabledSystemUIMode(SystemUiMode.immersiveSticky);
      case ScreenOrientationMode.system:
        await SystemChrome.setPreferredOrientations(DeviceOrientation.values);
        await SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge);
    }
  }

  Future<void> _toggleOrientation(bool currentlyLandscape) async {
    final s = widget.settingsService.notifier.value;
    final nextMode = currentlyLandscape
        ? ScreenOrientationMode.portrait
        : ScreenOrientationMode.landscape;
    await widget.settingsService.update(s.copyWith(orientationMode: nextMode));
    await _applyOrientation();
  }

  void _resetAutoSaveTimer() {
    _autoSaveTimer?.cancel();
    _lanStatusTimer?.cancel();
    _lanDiscovery.dispose();
    if (_lanState != 0) {
      _lanBridge.lanStop();
    }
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
        showAppNotice(context, l10n.romLoadFailed);
        Navigator.of(context).pop();
        return;
      }

      if (settings.autoSaveLoadState) {
        await widget.engine.saveManager.loadState(0);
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
      showAppNotice(context, l10n.romLoadFailed);
      Navigator.of(context).pop();
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.paused ||
        state == AppLifecycleState.inactive) {
      if (widget.settingsService.notifier.value.autoSaveLoadState) {
        widget.engine.saveManager.saveState(0);
      }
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
    if (widget.settingsService.notifier.value.autoSaveLoadState) {
      widget.engine.saveManager.saveState(0);
    }
    widget.engine.saveManager.flushBatterySave();
    widget.engine.controller.unload();
    SystemChrome.setPreferredOrientations([DeviceOrientation.portraitUp]);
    SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge);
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

    if (pressed &&
        !_hideTouchForGamepad &&
        widget.settingsService.notifier.value.autoHideControlsOnGamepad) {
      setState(() => _hideTouchForGamepad = true);
    }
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


  Future<void> _enterLayoutEditor(bool isLandscape) async {
    widget.engine.input.releaseAll();
    if (!_paused) {
      await widget.engine.controller.pause();
    }
    setState(() {
      _hideTouchForGamepad = false;
      _editingLayout = true;
      _selectedControlKey = '${isLandscape ? 'landscape' : 'portrait'}_dpad';
    });
  }

  Future<void> _exitLayoutEditor() async {
    setState(() => _editingLayout = false);
    if (!_paused) {
      await widget.engine.controller.resume();
    }
  }

  Future<void> _updatePlacement(String key, ControlPlacement next) async {
    final s = widget.settingsService.notifier.value;
    final updated = Map<String, ControlPlacement>.from(s.customLayouts);
    updated[key] = next;
    await widget.settingsService.update(s.copyWith(customLayouts: updated));
  }

  Future<void> _resetOrientationLayout(bool isLandscape) async {
    final prefix = isLandscape ? 'landscape_' : 'portrait_';
    final s = widget.settingsService.notifier.value;
    final updated = Map<String, ControlPlacement>.from(s.customLayouts)
      ..removeWhere((k, _) => k.startsWith(prefix));
    await widget.settingsService.update(s.copyWith(customLayouts: updated));
  }

  Future<void> _togglePause() async {
    if (_paused) {
      await widget.engine.controller.resume();
    } else {
      await widget.engine.controller.pause();
    }
    setState(() => _paused = !_paused);
  }

  Future<bool> _confirmDialog(String message) async {
    final l10n = AppLocalizations.of(context)!;
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        content: Text(message),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(ctx, false),
            child: Text(l10n.cancel),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(ctx, true),
            child: Text(l10n.confirm),
          ),
        ],
      ),
    );
    return ok == true;
  }

  Future<void> _exportBatterySav(String romBase) async {
    final l10n = AppLocalizations.of(context)!;
    await widget.engine.saveManager.flushBatterySave();
    final savFile = File(p.join(widget.rom.saveDir, '$romBase.sav'));
    if (!savFile.existsSync()) {
      if (!mounted) return;
      showAppNotice(context, l10n.savNotFound);
      return;
    }
    final bytes = await savFile.readAsBytes();
    final saved = await FilePicker.platform.saveFile(
      dialogTitle: l10n.exportSav,
      fileName: '$romBase.sav',
      bytes: bytes,
    );
    if (saved != null && mounted) {
      showAppNotice(context, l10n.exportSavSuccess);
    }
  }

  Future<void> _importBatterySav(String romBase) async {
    final l10n = AppLocalizations.of(context)!;
    final result = await FilePicker.platform.pickFiles(
      type: FileType.custom,
      allowedExtensions: ['sav', 'srm'],
      withData: true,
    );
    if (result == null || result.files.isEmpty) return;
    final file = result.files.first;
    final bytes = file.bytes ??
        (file.path != null ? await File(file.path!).readAsBytes() : null);
    if (bytes == null) return;

    await widget.engine.controller.unload();
    final destSav = File(p.join(widget.rom.saveDir, '$romBase.sav'));
    await destSav.writeAsBytes(bytes, flush: true);
    if (!mounted) return;
    showAppNotice(context, l10n.importSavSuccess);
    await _startEmulator();
  }

  void _startLanStatusPolling() {
    _lanStatusTimer?.cancel();
    _lanStatusTimer = Timer.periodic(const Duration(seconds: 1), (_) async {
      final st = await _lanBridge.lanGetStatus();
      final nextState = st['state'] ?? 0;
      if (mounted && nextState != _lanState) {
        setState(() => _lanState = nextState);
      }
      if (nextState == 0 || nextState == 4) {
        _lanDiscovery.stopBroadcasting();
      }
    });
  }

  Future<void> _openLanLinkSheet() async {
    final l10n = AppLocalizations.of(context)!;
    final localIp = await _lanBridge.getLocalIp();
    final ipCtrl = TextEditingController();
    Map<String, int> status = await _lanBridge.lanGetStatus();
    if (!mounted) {
      ipCtrl.dispose();
      return;
    }

    await _lanDiscovery.startListening(excludeLocalIp: localIp);

    Timer? sheetPoll;
    try {
      await showModalBottomSheet<void>(
        context: context,
        isScrollControlled: true,
        showDragHandle: true,
        builder: (sheetCtx) {
          return StatefulBuilder(
            builder: (ctx, setSheetState) {
              sheetPoll ??= Timer.periodic(const Duration(milliseconds: 700), (_) async {
                final latest = await _lanBridge.lanGetStatus();
                status = latest;
                final nextState = latest['state'] ?? 0;
                if (mounted && nextState != _lanState) {
                  setState(() => _lanState = nextState);
                }
                if (ctx.mounted) {
                  setSheetState(() {});
                }
              });

              final state = status['state'] ?? 0;
              final role = status['role'] ?? 0;
              final rttMs = status['rttMs'] ?? -1;
              final txCount = status['txCount'] ?? 0;
              final rxCount = status['rxCount'] ?? 0;
              final port = status['port'] ?? 45678;

              String stateLabel;
              Color stateColor;
              switch (state) {
                case 1:
                  stateLabel = l10n.lanStateHosting;
                  stateColor = Colors.amber;
                case 2:
                  stateLabel = l10n.lanStateConnecting;
                  stateColor = Colors.amber;
                case 3:
                  stateLabel = '${l10n.lanStateConnected} (${role == 0 ? 'P1' : 'P2'})';
                  stateColor = Colors.green;
                case 4:
                  stateLabel = l10n.lanStateError;
                  stateColor = Colors.redAccent;
                default:
                  stateLabel = l10n.lanStateIdle;
                  stateColor = Colors.grey;
              }

              return SafeArea(
                child: Padding(
                  padding: EdgeInsets.only(
                    left: 16,
                    right: 16,
                    bottom: MediaQuery.of(ctx).viewInsets.bottom + 16,
                  ),
                  child: Column(
                    mainAxisSize: MainAxisSize.min,
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      Row(
                        children: [
                          Icon(Icons.wifi_tethering_rounded, color: stateColor),
                          const SizedBox(width: 8),
                          Expanded(
                            child: Text(
                              l10n.lanLinkTitle,
                              style: Theme.of(ctx).textTheme.titleMedium?.copyWith(
                                    fontWeight: FontWeight.w700,
                                  ),
                            ),
                          ),
                          Container(
                            padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
                            decoration: BoxDecoration(
                              color: stateColor.withValues(alpha: 0.16),
                              borderRadius: BorderRadius.circular(12),
                            ),
                            child: Text(
                              stateLabel,
                              style: TextStyle(
                                color: stateColor,
                                fontSize: 12,
                                fontWeight: FontWeight.w600,
                              ),
                            ),
                          ),
                        ],
                      ),
                      const SizedBox(height: 6),
                      Text(
                        l10n.lanOnlyGbaHint,
                        style: Theme.of(ctx).textTheme.bodySmall,
                      ),
                      const SizedBox(height: 12),
                      if (localIp.isNotEmpty)
                        Container(
                          padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 8),
                          decoration: BoxDecoration(
                            color: Theme.of(ctx).colorScheme.surfaceContainerHighest,
                            borderRadius: BorderRadius.circular(10),
                          ),
                          child: Row(
                            children: [
                              Text('${l10n.lanLocalIp}: ', style: const TextStyle(fontSize: 12)),
                              SelectableText(
                                '$localIp:$port',
                                style: const TextStyle(
                                  fontSize: 13,
                                  fontWeight: FontWeight.w700,
                                ),
                              ),
                            ],
                          ),
                        ),
                      if (state == 3) ...[
                        const SizedBox(height: 8),
                        Text(
                          'RTT: ${rttMs >= 0 ? '${rttMs} ms' : '--'}  ·  TX: $txCount  ·  RX: $rxCount',
                          style: Theme.of(ctx).textTheme.bodySmall,
                        ),
                      ],
                      const SizedBox(height: 12),
                      if (state == 0 || state == 4) ...[
                        FilledButton.icon(
                          icon: const Icon(Icons.podcasts_rounded),
                          label: Text(l10n.lanCreateRoom),
                          onPressed: () async {
                            final ok = await _lanBridge.lanHost(port: 45678);
                            if (ok) {
                              await _lanDiscovery.startBroadcasting(
                                tcpPort: 45678,
                                romName: widget.rom.title,
                              );
                              _startLanStatusPolling();
                            }
                            final latest = await _lanBridge.lanGetStatus();
                            status = latest;
                            if (mounted) setState(() => _lanState = latest['state'] ?? 0);
                            if (ctx.mounted) setSheetState(() {});
                          },
                        ),
                        const SizedBox(height: 12),
                        Text(
                          l10n.lanNearbyRooms,
                          style: Theme.of(ctx).textTheme.labelLarge,
                        ),
                        const SizedBox(height: 6),
                        StreamBuilder<List<LanRoomInfo>>(
                          stream: _lanDiscovery.roomsStream,
                          builder: (_, snap) {
                            final rooms = snap.data ?? const [];
                            if (rooms.isEmpty) {
                              return Padding(
                                padding: const EdgeInsets.symmetric(vertical: 8),
                                child: Text(
                                  l10n.lanNoRoomsFound,
                                  style: Theme.of(ctx).textTheme.bodySmall,
                                ),
                              );
                            }
                            return Column(
                              children: rooms.map((r) {
                                return Card(
                                  margin: const EdgeInsets.only(bottom: 6),
                                  child: ListTile(
                                    dense: true,
                                    leading: const Icon(Icons.videogame_asset_rounded),
                                    title: Text(r.romName),
                                    subtitle: Text('${r.hostIp}:${r.port}'),
                                    trailing: FilledButton.tonal(
                                      onPressed: () async {
                                        await _lanBridge.lanConnect(
                                          hostIp: r.hostIp,
                                          port: r.port,
                                        );
                                        _startLanStatusPolling();
                                        final latest = await _lanBridge.lanGetStatus();
                                        status = latest;
                                        if (mounted) setState(() => _lanState = latest['state'] ?? 0);
                                        if (ctx.mounted) setSheetState(() {});
                                      },
                                      child: Text(l10n.lanConnect),
                                    ),
                                  ),
                                );
                              }).toList(),
                            );
                          },
                        ),
                        const SizedBox(height: 8),
                        Row(
                          children: [
                            Expanded(
                              child: TextField(
                                controller: ipCtrl,
                                decoration: InputDecoration(
                                  isDense: true,
                                  labelText: l10n.lanJoinByIp,
                                  hintText: l10n.lanHostIpHint,
                                  border: const OutlineInputBorder(),
                                ),
                              ),
                            ),
                            const SizedBox(width: 8),
                            FilledButton(
                              onPressed: () async {
                                final raw = ipCtrl.text.trim();
                                if (raw.isEmpty) return;
                                final parts = raw.split(':');
                                final hostIp = parts[0].trim();
                                final targetPort = parts.length > 1
                                    ? (int.tryParse(parts[1].trim()) ?? 45678)
                                    : 45678;
                                await _lanBridge.lanConnect(
                                  hostIp: hostIp,
                                  port: targetPort,
                                );
                                _startLanStatusPolling();
                                final latest = await _lanBridge.lanGetStatus();
                                status = latest;
                                if (mounted) setState(() => _lanState = latest['state'] ?? 0);
                                if (ctx.mounted) setSheetState(() {});
                              },
                              child: Text(l10n.lanConnect),
                            ),
                          ],
                        ),
                      ] else ...[
                        OutlinedButton.icon(
                          icon: const Icon(Icons.link_off_rounded),
                          label: Text(l10n.lanDisconnect),
                          onPressed: () async {
                            _lanDiscovery.stopBroadcasting();
                            await _lanBridge.lanStop();
                            _lanStatusTimer?.cancel();
                            final latest = await _lanBridge.lanGetStatus();
                            status = latest;
                            if (mounted) setState(() => _lanState = 0);
                            if (ctx.mounted) setSheetState(() {});
                          },
                        ),
                      ],
                    ],
                  ),
                ),
              );
            },
          );
        },
      );
    } finally {
      sheetPoll?.cancel();
      _lanDiscovery.stopListening();
      ipCtrl.dispose();
    }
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
      isScrollControlled: true,
      builder: (ctx) => SafeArea(
        child: Padding(
          padding: const EdgeInsets.only(bottom: 12),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Padding(
                padding: const EdgeInsets.fromLTRB(16, 12, 16, 4),
                child: Row(
                  children: [
                    Text(
                      l10n.saveStates,
                      style: Theme.of(ctx).textTheme.titleMedium?.copyWith(
                            fontWeight: FontWeight.w700,
                          ),
                    ),
                    const Spacer(),
                    TextButton.icon(
                      icon: const Icon(Icons.upload_file_rounded, size: 18),
                      label: Text(l10n.importSav),
                      onPressed: () async {
                        Navigator.pop(ctx);
                        await _importBatterySav(romBase);
                      },
                    ),
                    TextButton.icon(
                      icon: const Icon(Icons.download_rounded, size: 18),
                      label: Text(l10n.exportSav),
                      onPressed: () async {
                        Navigator.pop(ctx);
                        await _exportBatterySav(romBase);
                      },
                    ),
                  ],
                ),
              ),
              const Divider(height: 1),
              Flexible(
                child: ListView.builder(
                  shrinkWrap: true,
                  itemCount: slots.length,
                  itemBuilder: (_, idx) {
                    final info = slots[idx];
                    final thumb = info.thumbnailPath != null
                        ? File(info.thumbnailPath!)
                        : null;
                    return ListTile(
                      leading: thumb != null && thumb.existsSync()
                          ? ClipRRect(
                              borderRadius: BorderRadius.circular(6),
                              child: Image.file(
                                thumb,
                                width: 54,
                                height: 36,
                                fit: BoxFit.cover,
                                filterQuality: FilterQuality.none,
                              ),
                            )
                          : CircleAvatar(child: Text('${info.slot}')),
                      title: Text(l10n.saveSlot(info.slot)),
                      subtitle: Text(
                        info.exists
                            ? info.updatedAt!
                                .toLocal()
                                .toString()
                                .substring(0, 16)
                            : l10n.emptySlot,
                      ),
                      trailing: Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          if (thumb != null && thumb.existsSync())
                            IconButton(
                              icon: const Icon(Icons.photo_library_outlined, size: 20),
                              tooltip: l10n.setAsCover,
                              onPressed: () async {
                                await LibraryService().setManualCover(widget.rom, thumb.path);
                                final manualDest = File(p.join(widget.rom.saveDir, 'covers', '${widget.rom.id}.cover.bmp'));
                                await FileImage(manualDest).evict();
                                if (!ctx.mounted) return;
                                Navigator.pop(ctx);
                                if (mounted) {
                                  showAppNotice(context, l10n.coverSetSuccess);
                                }
                              },
                            ),
                          TextButton(
                            onPressed: () async {
                              if (info.exists) {
                                final confirmed = await _confirmDialog(
                                  l10n.confirmOverwriteSave(info.slot),
                                );
                                if (!confirmed) return;
                              }
                              final ok = await widget.engine.saveManager
                                  .saveState(info.slot);
                              if (!ctx.mounted) return;
                              Navigator.pop(ctx);
                              if (ok && mounted) {
                                showAppNotice(context, l10n.saveSuccess(info.slot));
                              }
                            },
                            child: Text(l10n.quickSave),
                          ),
                          if (info.exists)
                            FilledButton.tonal(
                              onPressed: () async {
                                final confirmed = await _confirmDialog(
                                  l10n.confirmLoadSave(info.slot),
                                );
                                if (!confirmed) return;
                                final ok = await widget.engine.saveManager
                                    .loadState(info.slot);
                                if (!ctx.mounted) return;
                                Navigator.pop(ctx);
                                if (ok && mounted) {
                                  showAppNotice(context, l10n.loadSuccess(info.slot));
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
            ],
          ),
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
        final showTouch = !_hideTouchForGamepad || !settings.autoHideControlsOnGamepad;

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
          isLandscape: isLandscape,
          metricsStream: widget.engine.controller.metricsStream,
          onBack: () => Navigator.of(context).pop(),
          onToggleOrientation: () => _toggleOrientation(isLandscape),
          onTogglePause: _togglePause,
          onEditLayout: () => _enterLayoutEditor(isLandscape),
          lanState: _lanState,
          onLanLink: _openLanLinkSheet,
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
            await _applyOrientation();
          },
          l10n: l10n,
        );

        return Focus(
          focusNode: _focusNode,
          autofocus: true,
          onKeyEvent: _handleKeyEvent,
          child: Scaffold(
            backgroundColor: palette.shellBackground,
            body: Stack(
              children: [
                SafeArea(
                  child: isLandscape
                  ? Column(
                      children: [
                        if (!_editingLayout) hudBar,
                        Expanded(
                          child: LayoutBuilder(
                            builder: (context, constraints) {
                              final vw = widget.engine.renderer.videoWidth.value;
                              final vh = widget.engine.renderer.videoHeight.value;
                              final aspect = vh > 0 ? vw / vh : 1.5;
                              final maxBezelH =
                                  (constraints.maxHeight - 44).clamp(100.0, constraints.maxHeight);
                              final innerH = (maxBezelH - 16).clamp(80.0, maxBezelH);
                              final bezelW = innerH * aspect + 16;

                              return Stack(
                                children: [
                                  Center(
                                    child: Column(
                                      mainAxisSize: MainAxisSize.min,
                                      children: [
                                        Flexible(
                                          child: Container(
                                            padding: const EdgeInsets.all(8),
                                            decoration: BoxDecoration(
                                              color: palette.bezelColor,
                                              borderRadius: BorderRadius.circular(14),
                                              border: Border.all(
                                                color: Colors.white.withValues(alpha: 0.12),
                                                width: 1.2,
                                              ),
                                              boxShadow: [
                                                BoxShadow(
                                                  color: Colors.black.withValues(alpha: 0.52),
                                                  blurRadius: 18,
                                                  offset: const Offset(0, 8),
                                                ),
                                              ],
                                            ),
                                            child: screenWidget,
                                          ),
                                        ),
                                        const SizedBox(height: 6),
                                        ConstrainedBox(
                                          constraints:
                                              const BoxConstraints(maxWidth: 320),
                                          child: speedBar,
                                        ),
                                      ],
                                    ),
                                  ),
                                  if (showTouch)
                                    Positioned.fill(
                                      child: VirtualController(
                                        input: widget.engine.input,
                                        palette: palette,
                                        hapticEnabled: settings.hapticFeedback,
                                        opacity: settings.controllerOpacity,
                                        turboALabel: l10n.turboA,
                                        turboBLabel: l10n.turboB,
                                        layouts: settings.customLayouts,
                                        editingMode: _editingLayout,
                                        selectedGroupKey: _selectedControlKey,
                                        onSelectGroup: (k) =>
                                            setState(() => _selectedControlKey = k),
                                        onUpdatePlacement: _updatePlacement,
                                        isLandscape: true,
                                        landscapeBezelWidth: bezelW,
                                      ),
                                    )
                                  else
                                    Positioned(
                                      bottom: 12,
                                      right: 12,
                                      child: FloatingActionButton.small(
                                        onPressed: () =>
                                            setState(() => _hideTouchForGamepad = false),
                                        tooltip: l10n.showTouchControls,
                                        child: const Icon(Icons.gamepad_rounded),
                                      ),
                                    ),
                                  if (_editingLayout)
                                    Positioned(
                                      top: 4,
                                      left: 0,
                                      right: 0,
                                      child: _LayoutEditorBar(
                                        l10n: l10n,
                                        selectedPlacement: _selectedControlKey != null
                                            ? settings.placementFor(_selectedControlKey!)
                                            : const ControlPlacement(),
                                        onScaleChanged: (s) {
                                          if (_selectedControlKey != null) {
                                            final cur = settings.placementFor(_selectedControlKey!);
                                            _updatePlacement(_selectedControlKey!, cur.copyWith(scale: s));
                                          }
                                        },
                                        onReset: () => _resetOrientationLayout(isLandscape),
                                        onDone: _exitLayoutEditor,
                                      ),
                                    ),
                                ],
                              );
                            },
                          ),
                        ),
                      ],
                    )
                  : Column(
                      children: [
                        _editingLayout
                            ? _LayoutEditorBar(
                                l10n: l10n,
                                selectedPlacement: _selectedControlKey != null
                                    ? settings.placementFor(_selectedControlKey!)
                                    : const ControlPlacement(),
                                onScaleChanged: (s) {
                                  if (_selectedControlKey != null) {
                                    final cur = settings.placementFor(_selectedControlKey!);
                                    _updatePlacement(_selectedControlKey!, cur.copyWith(scale: s));
                                  }
                                },
                                onReset: () => _resetOrientationLayout(isLandscape),
                                onDone: _exitLayoutEditor,
                              )
                            : hudBar,
                        ConstrainedBox(
                          constraints: BoxConstraints(
                            maxHeight:
                                MediaQuery.of(context).size.height * 0.42,
                          ),
                          child: Container(
                            margin: const EdgeInsets.fromLTRB(12, 4, 12, 6),
                            padding: const EdgeInsets.fromLTRB(12, 10, 12, 10),
                            decoration: BoxDecoration(
                              color: palette.bezelColor,
                              borderRadius: BorderRadius.circular(16),
                              border: Border.all(
                                color: Colors.white.withValues(alpha: 0.12),
                                width: 1.2,
                              ),
                              boxShadow: [
                                BoxShadow(
                                  color: Colors.black.withValues(alpha: 0.48),
                                  blurRadius: 16,
                                  offset: const Offset(0, 7),
                                ),
                              ],
                            ),
                            child: Stack(
                              children: [
                                Center(child: screenWidget),
                                Positioned(
                                  top: 2,
                                  right: 2,
                                  child: Container(
                                    width: 7,
                                    height: 7,
                                    decoration: BoxDecoration(
                                      shape: BoxShape.circle,
                                      color: _currentSpeed > 1.2
                                          ? Colors.amberAccent
                                          : Colors.greenAccent,
                                      boxShadow: [
                                        BoxShadow(
                                          color: (_currentSpeed > 1.2
                                                  ? Colors.amberAccent
                                                  : Colors.greenAccent)
                                              .withValues(alpha: 0.75),
                                          blurRadius: 6,
                                        ),
                                      ],
                                    ),
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                        Padding(
                          padding: const EdgeInsets.symmetric(
                              horizontal: 16, vertical: 2),
                          child: speedBar,
                        ),
                        Expanded(
                          child: showTouch
                              ? VirtualController(
                                  input: widget.engine.input,
                                  palette: palette,
                                  hapticEnabled: settings.hapticFeedback,
                                  opacity: settings.controllerOpacity,
                                  turboALabel: l10n.turboA,
                                  turboBLabel: l10n.turboB,
                                  layouts: settings.customLayouts,
                                  editingMode: _editingLayout,
                                  selectedGroupKey: _selectedControlKey,
                                  onSelectGroup: (k) =>
                                      setState(() => _selectedControlKey = k),
                                  onUpdatePlacement: _updatePlacement,
                                  isLandscape: false,
                                )
                              : Center(
                                  child: OutlinedButton.icon(
                                    onPressed: () => setState(
                                        () => _hideTouchForGamepad = false),
                                    icon: const Icon(Icons.gamepad_rounded),
                                    label: Text(l10n.showTouchControls),
                                  ),
                                ),
                        ),
                      ],
                    ),
                ),
                if (settings.linkDebugOverlay) const LinkDebugOverlay(),
              ],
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
        color: Colors.black.withValues(alpha: 0.48),
        borderRadius: BorderRadius.circular(18),
        border: Border.all(
          color: Colors.white.withValues(alpha: 0.16),
          width: 1,
        ),
        boxShadow: [
          BoxShadow(
            color: Colors.black.withValues(alpha: 0.32),
            blurRadius: 8,
            offset: const Offset(0, 3),
          ),
        ],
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
  final bool isLandscape;
  final Stream<EmulatorMetrics> metricsStream;
  final VoidCallback onBack;
  final VoidCallback onToggleOrientation;
  final VoidCallback onTogglePause;
  final VoidCallback onEditLayout;
  final int lanState;
  final VoidCallback onLanLink;
  final VoidCallback onSaveStates;
  final VoidCallback onCheats;
  final VoidCallback onSettings;
  final AppLocalizations l10n;

  const _QuickHudBar({
    required this.paused,
    required this.showFps,
    required this.isLandscape,
    required this.metricsStream,
    required this.onBack,
    required this.onToggleOrientation,
    required this.onTogglePause,
    required this.onEditLayout,
    required this.lanState,
    required this.onLanLink,
    required this.onSaveStates,
    required this.onCheats,
    required this.onSettings,
    required this.l10n,
  });

  @override
  Widget build(BuildContext context) {
    final iconSize = isLandscape ? 20.0 : 24.0;
    final density = isLandscape ? VisualDensity.compact : VisualDensity.standard;
    final pad = isLandscape
        ? const EdgeInsets.symmetric(horizontal: 6, vertical: 0)
        : const EdgeInsets.symmetric(horizontal: 8, vertical: 2);

    return Container(
      height: isLandscape ? 38 : null,
      padding: pad,
      child: Row(
        children: [
          IconButton(
            icon: const Icon(Icons.arrow_back_rounded, color: Colors.white),
            iconSize: iconSize,
            visualDensity: density,
            onPressed: onBack,
          ),
          if (showFps)
            StreamBuilder<EmulatorMetrics>(
              stream: metricsStream,
              builder: (_, snap) {
                final m = snap.data;
                if (m == null) return const SizedBox.shrink();
                return Container(
                  padding: EdgeInsets.symmetric(
                    horizontal: isLandscape ? 7 : 8,
                    vertical: isLandscape ? 3 : 4,
                  ),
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
              isLandscape
                  ? Icons.stay_current_portrait_rounded
                  : Icons.stay_current_landscape_rounded,
              color: Colors.white,
            ),
            iconSize: iconSize,
            visualDensity: density,
            tooltip: l10n.toggleOrientation,
            onPressed: onToggleOrientation,
          ),
          IconButton(
            icon: Icon(
              paused ? Icons.play_arrow_rounded : Icons.pause_rounded,
              color: Colors.white,
            ),
            iconSize: iconSize,
            visualDensity: density,
            tooltip: paused ? l10n.resume : l10n.pause,
            onPressed: onTogglePause,
          ),
          IconButton(
            icon: const Icon(Icons.open_with_rounded, color: Colors.white),
            iconSize: iconSize,
            visualDensity: density,
            tooltip: l10n.editLayout,
            onPressed: onEditLayout,
          ),
          IconButton(
            icon: Icon(
              Icons.wifi_tethering_rounded,
              color: lanState == 3
                  ? Colors.greenAccent
                  : (lanState == 1 || lanState == 2)
                      ? Colors.amberAccent
                      : Colors.white,
            ),
            iconSize: iconSize,
            visualDensity: density,
            tooltip: l10n.lanLinkTitle,
            onPressed: onLanLink,
          ),
          IconButton(
            icon: const Icon(Icons.save_rounded, color: Colors.white),
            iconSize: iconSize,
            visualDensity: density,
            tooltip: l10n.saveStates,
            onPressed: onSaveStates,
          ),
          IconButton(
            icon: const Icon(Icons.code_rounded, color: Colors.white),
            iconSize: iconSize,
            visualDensity: density,
            tooltip: l10n.cheatsTitle,
            onPressed: onCheats,
          ),
          IconButton(
            icon: const Icon(Icons.tune_rounded, color: Colors.white),
            iconSize: iconSize,
            visualDensity: density,
            tooltip: l10n.settingsTitle,
            onPressed: onSettings,
          ),
        ],
      ),
    );
  }
}

class _LayoutEditorBar extends StatelessWidget {
  final AppLocalizations l10n;
  final ControlPlacement selectedPlacement;
  final ValueChanged<double> onScaleChanged;
  final VoidCallback onReset;
  final VoidCallback onDone;

  const _LayoutEditorBar({
    required this.l10n,
    required this.selectedPlacement,
    required this.onScaleChanged,
    required this.onReset,
    required this.onDone,
  });

  @override
  Widget build(BuildContext context) {
    return Container(
      margin: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
      padding: const EdgeInsets.fromLTRB(12, 8, 12, 6),
      decoration: BoxDecoration(
        color: Colors.black.withValues(alpha: 0.78),
        borderRadius: BorderRadius.circular(14),
        border: Border.all(color: Colors.amberAccent.withValues(alpha: 0.6)),
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Row(
            children: [
              Expanded(
                child: Text(
                  l10n.layoutEditorHint,
                  style: const TextStyle(color: Colors.white, fontSize: 12),
                ),
              ),
              TextButton(
                onPressed: onReset,
                child: Text(l10n.resetLayout,
                    style: const TextStyle(color: Colors.white70)),
              ),
              const SizedBox(width: 4),
              FilledButton(
                onPressed: onDone,
                child: Text(l10n.done),
              ),
            ],
          ),
          Row(
            children: [
              Text(
                l10n.selectedControlScale(
                    selectedPlacement.scale.toStringAsFixed(2)),
                style: const TextStyle(
                    color: Colors.amberAccent,
                    fontSize: 12,
                    fontWeight: FontWeight.w700),
              ),
              Expanded(
                child: Slider(
                  value: selectedPlacement.scale.clamp(0.65, 1.60),
                  min: 0.65,
                  max: 1.60,
                  onChanged: onScaleChanged,
                ),
              ),
            ],
          ),
        ],
      ),
    );
  }
}
