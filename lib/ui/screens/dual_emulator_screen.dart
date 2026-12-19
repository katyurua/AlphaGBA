import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../core/emulator/emulator_engine.dart';
import '../../core/emulator/emulator_input.dart';
import '../../core/models/emulator_settings.dart';
import '../../core/models/rom_entry.dart';
import '../../core/services/debug_log_service.dart';
import '../../core/services/settings_service.dart';
import '../../l10n/app_localizations.dart';
import '../../platform/android/native_bridge.dart';
import '../theme/controller_skins.dart';
import '../widgets/app_toast.dart';
import '../widgets/virtual_controller.dart';
import '../widgets/link_debug_overlay.dart';

class _DualSlotInputAdapter implements EmulatorInput {
  final NativeBridge bridge;
  int activeSlot = 0;
  final List<int> _masks = [0, 0];

  _DualSlotInputAdapter(this.bridge);

  @override
  int get currentMask => _masks[activeSlot];

  @override
  void setKeyMask(int mask) {
    _masks[activeSlot] = mask;
    bridge.setSlotKeysFast(activeSlot, mask);
  }

  @override
  void setButtonState(GbaButton button, bool pressed) {
    if (pressed) {
      setKeyMask(_masks[activeSlot] | button.bitMask);
    } else {
      setKeyMask(_masks[activeSlot] & ~button.bitMask);
    }
  }

  @override
  void releaseAll() {
    _masks[0] = 0;
    _masks[1] = 0;
    bridge.setSlotKeysFast(0, 0);
    bridge.setSlotKeysFast(1, 0);
  }

  void switchSlot(int nextSlot) {
    if (nextSlot == activeSlot) return;
    _masks[activeSlot] = 0;
    bridge.setSlotKeysFast(activeSlot, 0);
    activeSlot = nextSlot;
  }
}

class DualEmulatorScreen extends StatefulWidget {
  final RomEntry topRom;
  final RomEntry bottomRom;
  final EmulatorEngine engine;
  final SettingsService settingsService;

  const DualEmulatorScreen({
    super.key,
    required this.topRom,
    required this.bottomRom,
    required this.engine,
    required this.settingsService,
  });

  @override
  State<DualEmulatorScreen> createState() => _DualEmulatorScreenState();
}

class _DualEmulatorScreenState extends State<DualEmulatorScreen>
    with WidgetsBindingObserver {
  final NativeBridge _bridge = NativeBridge();
  late final _DualSlotInputAdapter _dualInput;

  int? _topTexId;
  int? _bottomTexId;
  int _topW = 240;
  int _topH = 160;
  int _bottomW = 240;
  int _bottomH = 160;
  int _activeSlot = 0;
  bool _paused = false;
  double _speed = 1.0;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _dualInput = _DualSlotInputAdapter(_bridge);
    SystemChrome.setPreferredOrientations([DeviceOrientation.portraitUp]);
    SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge);
    _startDual();
  }

  Future<void> _startDual() async {
    try {
      DebugLogService.instance.info(
        'Starting dual-screen link: P1=${widget.topRom.title} | P2=${widget.bottomRom.title}',
        source: 'DualEmulator',
      );
      final settings = widget.settingsService.notifier.value;
      _bridge.initFfi();
      await NativeBridge.methodChannel.invokeMethod<void>('initialize');
      await NativeBridge.methodChannel
          .invokeMethod<void>('setMuted', {'muted': settings.audioMuted});
      await NativeBridge.methodChannel
          .invokeMethod<void>('setVolume', {'volume': settings.audioVolume});
      final dualOptions = Map<String, dynamic>.from(settings.toCoreOptionsMap());
      dualOptions['frameskip'] = 0; // Dual link mode forces exact native frames (no frameskip).
      await NativeBridge.methodChannel.invokeMethod<void>(
          'applyCoreOptions', dualOptions);
      _speed = 1.0;
      await NativeBridge.methodChannel
          .invokeMethod<void>('setSpeedMultiplier', {'speed': 1.0});

      final topTex = await NativeBridge.methodChannel.invokeMethod<int>(
        'createSlotTexture',
        {
          'slot': 0,
          'width': widget.topRom.platform.nativeWidth,
          'height': widget.topRom.platform.nativeHeight,
        },
      );
      final botTex = await NativeBridge.methodChannel.invokeMethod<int>(
        'createSlotTexture',
        {
          'slot': 1,
          'width': widget.bottomRom.platform.nativeWidth,
          'height': widget.bottomRom.platform.nativeHeight,
        },
      );

      final res =
          await NativeBridge.methodChannel.invokeMapMethod<String, dynamic>(
        'loadDualRoms',
        {
          'topRomPath': widget.topRom.romPath,
          'topSaveDir': widget.topRom.saveDir,
          'bottomRomPath': widget.bottomRom.romPath,
          'bottomSaveDir': widget.bottomRom.saveDir,
        },
      );

      if (res == null || res['ok'] != true) {
        if (!mounted) return;
        showAppNotice(context, AppLocalizations.of(context)!.romLoadFailed);
        Navigator.of(context).pop();
        return;
      }

      _topW = (res['topWidth'] as num?)?.toInt() ?? 240;
      _topH = (res['topHeight'] as num?)?.toInt() ?? 160;
      _bottomW = (res['bottomWidth'] as num?)?.toInt() ?? 240;
      _bottomH = (res['bottomHeight'] as num?)?.toInt() ?? 160;

      await NativeBridge.methodChannel.invokeMethod<void>(
          'resizeSlotTexture', {'slot': 0, 'width': _topW, 'height': _topH});
      await NativeBridge.methodChannel.invokeMethod<void>('resizeSlotTexture',
          {'slot': 1, 'width': _bottomW, 'height': _bottomH});

      await NativeBridge.methodChannel
          .invokeMethod<void>('setActiveSlot', {'slot': _activeSlot});
      await NativeBridge.methodChannel.invokeMethod<void>('startDualLoop');
      DebugLogService.instance.info(
        'Dual loop started: top=${_topW}x$_topH (tex=$topTex), bottom=${_bottomW}x$_bottomH (tex=$botTex)',
        source: 'DualEmulator',
      );

      if (!mounted) return;
      setState(() {
        _topTexId = topTex;
        _bottomTexId = botTex;
      });
    } catch (e, stack) {
      DebugLogService.instance.error(
        'Failed to start dual emulator: $e\n$stack',
        source: 'DualEmulator',
      );
      if (mounted) {
        showAppNotice(context, AppLocalizations.of(context)!.romLoadFailed);
        Navigator.of(context).pop();
      }
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.paused ||
        state == AppLifecycleState.inactive) {
      NativeBridge.methodChannel.invokeMethod<void>('pause');
    } else if (state == AppLifecycleState.resumed && !_paused) {
      NativeBridge.methodChannel.invokeMethod<void>('resume');
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _dualInput.releaseAll();
    NativeBridge.methodChannel.invokeMethod<void>('unload');
    NativeBridge.methodChannel
        .invokeMethod<void>('disposeSlotTexture', {'slot': 0});
    NativeBridge.methodChannel
        .invokeMethod<void>('disposeSlotTexture', {'slot': 1});
    super.dispose();
  }

  Future<void> _setActiveSlot(int slot) async {
    if (_activeSlot == slot) return;
    _dualInput.switchSlot(slot);
    setState(() => _activeSlot = slot);
    DebugLogService.instance.info(
      'Switched active screen to slot $slot',
      source: 'DualScreen',
    );
    await NativeBridge.methodChannel
        .invokeMethod<void>('setActiveSlot', {'slot': slot});
  }

  Future<void> _togglePause() async {
    final nextPaused = !_paused;
    DebugLogService.instance.info(
      nextPaused ? 'Dual-screen paused' : 'Dual-screen resumed',
      source: 'DualScreen',
    );
    if (_paused) {
      await NativeBridge.methodChannel.invokeMethod<void>('resume');
    } else {
      await NativeBridge.methodChannel.invokeMethod<void>('pause');
    }
    setState(() => _paused = nextPaused);
  }

  Future<void> _quickSaveActive() async {
    final ok = await NativeBridge.methodChannel.invokeMethod<bool>(
          'saveSlotState',
          {'coreSlot': _activeSlot, 'stateSlot': 1},
        ) ??
        false;
    if (ok && mounted) {
      showAppNotice(context, AppLocalizations.of(context)!.saveSuccess(1));
    }
  }

  Future<void> _quickLoadActive() async {
    final ok = await NativeBridge.methodChannel.invokeMethod<bool>(
          'loadSlotState',
          {'coreSlot': _activeSlot, 'stateSlot': 1},
        ) ??
        false;
    if (ok && mounted) {
      showAppNotice(context, AppLocalizations.of(context)!.loadSuccess(1));
    }
  }

  Widget _buildScreenCard({
    required int slot,
    required RomEntry rom,
    required int? texId,
    required int width,
    required int height,
    required SkinPalette palette,
    required bool crispFilter,
  }) {
    final active = _activeSlot == slot;
    final glowColor = slot == 0 ? Colors.cyanAccent : Colors.amberAccent;

    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: () => _setActiveSlot(slot),
      child: AnimatedContainer(
        duration: const Duration(milliseconds: 160),
        margin: const EdgeInsets.symmetric(horizontal: 14, vertical: 3),
        padding: const EdgeInsets.all(6),
        decoration: BoxDecoration(
          color: palette.bezelColor,
          borderRadius: BorderRadius.circular(14),
          border: Border.all(
            color: active
                ? glowColor
                : Colors.white.withValues(alpha: 0.14),
            width: active ? 2.4 : 1.0,
          ),
          boxShadow: active
              ? [
                  BoxShadow(
                    color: glowColor.withValues(alpha: 0.72),
                    blurRadius: 20,
                    spreadRadius: 2.5,
                  ),
                  BoxShadow(
                    color: glowColor.withValues(alpha: 0.35),
                    blurRadius: 34,
                    spreadRadius: 4,
                  ),
                ]
              : [
                  BoxShadow(
                    color: Colors.black.withValues(alpha: 0.45),
                    blurRadius: 10,
                    offset: const Offset(0, 4),
                  ),
                ],
        ),
        child: Stack(
          children: [
            Center(
              child: texId == null
                  ? const Padding(
                      padding: EdgeInsets.all(24),
                      child: CircularProgressIndicator(),
                    )
                  : AspectRatio(
                      aspectRatio: width / height,
                      child: Texture(
                        textureId: texId,
                        filterQuality:
                            crispFilter ? FilterQuality.none : FilterQuality.low,
                      ),
                    ),
            ),
            Positioned(
              top: 4,
              left: 6,
              child: Container(
                padding: const EdgeInsets.symmetric(horizontal: 7, vertical: 2),
                decoration: BoxDecoration(
                  color: active
                      ? glowColor.withValues(alpha: 0.90)
                      : Colors.black.withValues(alpha: 0.55),
                  borderRadius: BorderRadius.circular(8),
                ),
                child: Text(
                  'P${slot + 1} · ${rom.title}',
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    color: active ? Colors.black87 : Colors.white70,
                    fontSize: 10,
                    fontWeight: FontWeight.w800,
                  ),
                ),
              ),
            ),
          ],
        ),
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
        // 双屏模式下虚拟按键固定半透明浮层（可遮挡游戏画面）
        final overlayOpacity =
            (settings.controllerOpacity * 0.52).clamp(0.28, 0.58);

        return Scaffold(
          backgroundColor: palette.shellBackground,
          body: Stack(
            children: [
              SafeArea(
                child: Column(
              children: [
                Padding(
                  padding:
                      const EdgeInsets.symmetric(horizontal: 6, vertical: 2),
                  child: Row(
                    children: [
                      IconButton(
                        icon: const Icon(Icons.arrow_back_rounded,
                            color: Colors.white),
                        visualDensity: VisualDensity.compact,
                        onPressed: () => Navigator.of(context).pop(),
                      ),
                      Container(
                        padding: const EdgeInsets.symmetric(
                            horizontal: 8, vertical: 3),
                        decoration: BoxDecoration(
                          color: Colors.teal.withValues(alpha: 0.35),
                          borderRadius: BorderRadius.circular(10),
                          border: Border.all(
                            color: Colors.tealAccent.withValues(alpha: 0.55),
                          ),
                        ),
                        child: Row(
                          mainAxisSize: MainAxisSize.min,
                          children: [
                            const Icon(Icons.cable_rounded,
                                size: 13, color: Colors.tealAccent),
                            const SizedBox(width: 4),
                            Text(
                              l10n.dualLinkConnected,
                              style: const TextStyle(
                                color: Colors.tealAccent,
                                fontSize: 10.5,
                                fontWeight: FontWeight.w700,
                              ),
                            ),
                          ],
                        ),
                      ),
                      const SizedBox(width: 6),
                      GestureDetector(
                        onTap: () => _setActiveSlot(_activeSlot == 0 ? 1 : 0),
                        child: Container(
                          padding: const EdgeInsets.symmetric(
                              horizontal: 8, vertical: 3),
                          decoration: BoxDecoration(
                            color: (_activeSlot == 0
                                    ? Colors.cyanAccent
                                    : Colors.amberAccent)
                                .withValues(alpha: 0.22),
                            borderRadius: BorderRadius.circular(10),
                          ),
                          child: Text(
                            _activeSlot == 0
                                ? l10n.dualActiveTop
                                : l10n.dualActiveBottom,
                            style: TextStyle(
                              color: _activeSlot == 0
                                  ? Colors.cyanAccent
                                  : Colors.amberAccent,
                              fontSize: 10.5,
                              fontWeight: FontWeight.w800,
                            ),
                          ),
                        ),
                      ),
                      const Spacer(),
                      Container(
                        padding: const EdgeInsets.symmetric(
                            horizontal: 8, vertical: 4),
                        decoration: BoxDecoration(
                          color: Colors.white10,
                          borderRadius: BorderRadius.circular(8),
                          border: Border.all(color: Colors.white24),
                        ),
                        child: const Text(
                          '1.0x',
                          style: TextStyle(
                            color: Colors.white70,
                            fontSize: 11,
                            fontWeight: FontWeight.w700,
                          ),
                        ),
                      ),
                      IconButton(
                        icon: Icon(
                          _paused
                              ? Icons.play_arrow_rounded
                              : Icons.pause_rounded,
                          color: Colors.white,
                        ),
                        visualDensity: VisualDensity.compact,
                        onPressed: _togglePause,
                      ),
                      IconButton(
                        icon:
                            const Icon(Icons.save_rounded, color: Colors.white),
                        visualDensity: VisualDensity.compact,
                        tooltip: l10n.quickSave,
                        onPressed: _quickSaveActive,
                      ),
                      IconButton(
                        icon: const Icon(Icons.restore_rounded,
                            color: Colors.white),
                        visualDensity: VisualDensity.compact,
                        tooltip: l10n.quickLoad,
                        onPressed: _quickLoadActive,
                      ),
                    ],
                  ),
                ),
                Expanded(
                  child: Stack(
                    children: [
                      Column(
                        children: [
                          Expanded(
                            child: _buildScreenCard(
                              slot: 0,
                              rom: widget.topRom,
                              texId: _topTexId,
                              width: _topW,
                              height: _topH,
                              palette: palette,
                              crispFilter: settings.crispPixelFilter,
                            ),
                          ),
                          Expanded(
                            child: _buildScreenCard(
                              slot: 1,
                              rom: widget.bottomRom,
                              texId: _bottomTexId,
                              width: _bottomW,
                              height: _bottomH,
                              palette: palette,
                              crispFilter: settings.crispPixelFilter,
                            ),
                          ),
                          const SizedBox(height: 12),
                        ],
                      ),
                      Positioned.fill(
                        child: VirtualController(
                          input: _dualInput,
                          palette: palette,
                          hapticEnabled: settings.hapticFeedback,
                          opacity: overlayOpacity,
                          turboALabel: l10n.turboA,
                          turboBLabel: l10n.turboB,
                          layouts: settings.customLayouts,
                          isLandscape: false,
                        ),
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ),
          if (settings.linkDebugOverlay) const LinkDebugOverlay(),
        ],
      ),
    );
      },
    );
  }
}
