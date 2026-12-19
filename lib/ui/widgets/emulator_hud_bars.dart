import 'package:flutter/material.dart';

import '../../core/emulator/emulator_controller.dart';
import '../../core/models/emulator_settings.dart';
import '../../l10n/app_localizations.dart';

class SpeedSelectorBar extends StatelessWidget {
  final List<double> tiers;
  final double currentSpeed;
  final ValueChanged<double> onSelected;

  const SpeedSelectorBar({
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

class QuickHudBar extends StatelessWidget {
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

  const QuickHudBar({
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

class LayoutEditorBar extends StatelessWidget {
  final AppLocalizations l10n;
  final ControlPlacement selectedPlacement;
  final ValueChanged<double> onScaleChanged;
  final VoidCallback onReset;
  final VoidCallback onDone;

  const LayoutEditorBar({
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
