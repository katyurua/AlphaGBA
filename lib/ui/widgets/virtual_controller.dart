import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../core/emulator/emulator_input.dart';
import '../../core/models/emulator_settings.dart';
import '../theme/controller_skins.dart';

class VirtualController extends StatelessWidget {
  final EmulatorInput input;
  final SkinPalette palette;
  final bool hapticEnabled;
  final bool isLandscape;
  final double opacity;
  final String turboALabel;
  final String turboBLabel;
  final Map<String, ControlPlacement> layouts;
  final bool editingMode;
  final String? selectedGroupKey;
  final ValueChanged<String>? onSelectGroup;
  final void Function(String key, ControlPlacement next)? onUpdatePlacement;
  final double? landscapeBezelWidth;

  const VirtualController({
    super.key,
    required this.input,
    required this.palette,
    required this.hapticEnabled,
    required this.isLandscape,
    this.opacity = 0.9,
    this.turboALabel = 'TA',
    this.turboBLabel = 'TB',
    this.layouts = const {},
    this.editingMode = false,
    this.selectedGroupKey,
    this.onSelectGroup,
    this.onUpdatePlacement,
    this.landscapeBezelWidth,
  });

  String _key(String group) => '${isLandscape ? 'landscape' : 'portrait'}_$group';

  ControlPlacement _placement(String group) =>
      layouts[_key(group)] ?? const ControlPlacement();

  void _triggerHaptic() {
    if (hapticEnabled && !editingMode) {
      HapticFeedback.selectionClick();
    }
  }

  Widget _wrapSlot(String group, Widget child) {
    final fullKey = _key(group);
    return _EditableControlSlot(
      groupKey: fullKey,
      placement: _placement(group),
      editingMode: editingMode,
      selected: selectedGroupKey == fullKey,
      onSelect: () => onSelectGroup?.call(fullKey),
      onUpdate: (next) => onUpdatePlacement?.call(fullKey, next),
      child: child,
    );
  }

  @override
  Widget build(BuildContext context) {
    final op = editingMode ? 1.0 : opacity.clamp(0.25, 1.0);

    final lBtn = _wrapSlot(
      'l',
      _ShoulderButton(
        label: 'L',
        palette: palette,
        onChanged: (p) {
          if (p) _triggerHaptic();
          input.setButtonState(GbaButton.l, p);
        },
      ),
    );

    final rBtn = _wrapSlot(
      'r',
      _ShoulderButton(
        label: 'R',
        palette: palette,
        onChanged: (p) {
          if (p) _triggerHaptic();
          input.setButtonState(GbaButton.r, p);
        },
      ),
    );

    final dpadSize = isLandscape ? 134.0 : 152.0;
    final dpad = _wrapSlot(
      'dpad',
      _DPad(
        size: dpadSize,
        palette: palette,
        onDirectionChanged: (mask) {
          _triggerHaptic();
          final clean = input.currentMask &
              ~(GbaButton.up.bitMask |
                  GbaButton.down.bitMask |
                  GbaButton.left.bitMask |
                  GbaButton.right.bitMask);
          input.setKeyMask(clean | mask);
        },
      ),
    );

    final abCluster = _wrapSlot(
      'ab',
      _AbTurboCluster(
        palette: palette,
        input: input,
        turboALabel: turboALabel,
        turboBLabel: turboBLabel,
        onHaptic: _triggerHaptic,
      ),
    );

    final selectBtn = _MetaPillButton(
      label: 'SELECT',
      palette: palette,
      onChanged: (p) {
        if (p) _triggerHaptic();
        input.setButtonState(GbaButton.select, p);
      },
    );

    final startBtn = _MetaPillButton(
      label: 'START',
      palette: palette,
      onChanged: (p) {
        if (p) _triggerHaptic();
        input.setButtonState(GbaButton.start, p);
      },
    );

    final metaRow = _wrapSlot(
      'meta',
      Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          selectBtn,
          const SizedBox(width: 28),
          startBtn,
        ],
      ),
    );

    return Opacity(
      opacity: op,
      child: isLandscape
          ? LayoutBuilder(
              builder: (context, constraints) {
                final w = constraints.maxWidth;
                final h = constraints.maxHeight;
                final sideWidth = landscapeBezelWidth != null
                    ? ((w - landscapeBezelWidth!) / 2)
                    : (w * 0.24);
                final selectOffset = (sideWidth - 88)
                    .clamp(16.0, (w / 2 - 190).clamp(16.0, 320.0));
                final startOffset = (sideWidth - 82)
                    .clamp(16.0, (w / 2 - 190).clamp(16.0, 320.0));
                final dpadTop = ((h - dpadSize) * 0.44).clamp(66.0, 128.0);
                final abTop = ((h - 152.0) * 0.44).clamp(62.0, 118.0);

                return Stack(
                  children: [
                    Positioned(
                      left: 18,
                      top: 14,
                      child: lBtn,
                    ),
                    Positioned(
                      right: 18,
                      top: 14,
                      child: rBtn,
                    ),
                    Positioned(
                      left: 18,
                      top: dpadTop,
                      child: dpad,
                    ),
                    Positioned(
                      right: 18,
                      top: abTop,
                      child: abCluster,
                    ),
                    Positioned(
                      left: selectOffset,
                      bottom: 10,
                      child: _wrapSlot('select', selectBtn),
                    ),
                    Positioned(
                      right: startOffset,
                      bottom: 10,
                      child: _wrapSlot('start', startBtn),
                    ),
                  ],
                );
              },
            )
          : Container(
              padding: const EdgeInsets.fromLTRB(16, 8, 16, 16),
              child: Column(
                mainAxisAlignment: MainAxisAlignment.spaceBetween,
                children: [
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    children: [lBtn, rBtn],
                  ),
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    crossAxisAlignment: CrossAxisAlignment.center,
                    children: [dpad, abCluster],
                  ),
                  Center(child: metaRow),
                ],
              ),
            ),
    );
  }
}

class _EditableControlSlot extends StatefulWidget {
  final String groupKey;
  final ControlPlacement placement;
  final bool editingMode;
  final bool selected;
  final VoidCallback onSelect;
  final ValueChanged<ControlPlacement> onUpdate;
  final Widget child;

  const _EditableControlSlot({
    required this.groupKey,
    required this.placement,
    required this.editingMode,
    required this.selected,
    required this.onSelect,
    required this.onUpdate,
    required this.child,
  });

  @override
  State<_EditableControlSlot> createState() => _EditableControlSlotState();
}

class _EditableControlSlotState extends State<_EditableControlSlot> {
  double _startScale = 1.0;

  @override
  Widget build(BuildContext context) {
    final content = Transform.translate(
      offset: Offset(widget.placement.offsetX, widget.placement.offsetY),
      child: Transform.scale(
        scale: widget.placement.scale,
        child: widget.editingMode
            ? Container(
                padding: const EdgeInsets.all(4),
                decoration: BoxDecoration(
                  color: widget.selected
                      ? Colors.amberAccent.withValues(alpha: 0.16)
                      : Colors.white.withValues(alpha: 0.08),
                  borderRadius: BorderRadius.circular(14),
                  border: Border.all(
                    color: widget.selected
                        ? Colors.amberAccent
                        : Colors.white.withValues(alpha: 0.55),
                    width: widget.selected ? 2.2 : 1.2,
                  ),
                ),
                child: AbsorbPointer(child: widget.child),
              )
            : widget.child,
      ),
    );

    if (!widget.editingMode) return content;

    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: widget.onSelect,
      onScaleStart: (_) {
        widget.onSelect();
        _startScale = widget.placement.scale;
      },
      onScaleUpdate: (details) {
        final nextScale = (_startScale * details.scale).clamp(0.65, 1.60);
        widget.onUpdate(
          widget.placement.copyWith(
            offsetX: widget.placement.offsetX + details.focalPointDelta.dx,
            offsetY: widget.placement.offsetY + details.focalPointDelta.dy,
            scale: nextScale,
          ),
        );
      },
      child: content,
    );
  }
}

/// 零延迟多指触控十字键：直接使用 Listener 追踪 pointerId，无 GestureArena 延迟，
/// 且每个方向臂均有清晰的按下高亮与按压缩放视觉反馈。
class _DPad extends StatefulWidget {
  final double size;
  final SkinPalette palette;
  final ValueChanged<int> onDirectionChanged;

  const _DPad({
    required this.size,
    required this.palette,
    required this.onDirectionChanged,
  });

  @override
  State<_DPad> createState() => _DPadState();
}

class _DPadState extends State<_DPad> {
  int _lastMask = 0;
  int? _activePointer;

  void _updateFromOffset(Offset local) {
    final center = Offset(widget.size / 2, widget.size / 2);
    final dx = local.dx - center.dx;
    final dy = local.dy - center.dy;
    final deadzone = widget.size * 0.13;

    int mask = 0;
    if (dx.abs() > deadzone) {
      mask |= dx < 0 ? GbaButton.left.bitMask : GbaButton.right.bitMask;
    }
    if (dy.abs() > deadzone) {
      mask |= dy < 0 ? GbaButton.up.bitMask : GbaButton.down.bitMask;
    }
    if (mask != _lastMask) {
      _lastMask = mask;
      widget.onDirectionChanged(mask);
      setState(() {});
    }
  }

  void _release() {
    _activePointer = null;
    if (_lastMask != 0) {
      _lastMask = 0;
      widget.onDirectionChanged(0);
      setState(() {});
    }
  }

  @override
  Widget build(BuildContext context) {
    final armWidth = widget.size * 0.34;
    final armLen = (widget.size - armWidth) / 2;

    final upPressed = (_lastMask & GbaButton.up.bitMask) != 0;
    final downPressed = (_lastMask & GbaButton.down.bitMask) != 0;
    final leftPressed = (_lastMask & GbaButton.left.bitMask) != 0;
    final rightPressed = (_lastMask & GbaButton.right.bitMask) != 0;
    final anyPressed = _lastMask != 0;

    return Listener(
      behavior: HitTestBehavior.opaque,
      onPointerDown: (e) {
        _activePointer = e.pointer;
        _updateFromOffset(e.localPosition);
      },
      onPointerMove: (e) {
        if (e.pointer == _activePointer) {
          _updateFromOffset(e.localPosition);
        }
      },
      onPointerUp: (e) {
        if (e.pointer == _activePointer) _release();
      },
      onPointerCancel: (e) {
        if (e.pointer == _activePointer) _release();
      },
      child: AnimatedScale(
        scale: anyPressed ? 0.96 : 1.0,
        duration: const Duration(milliseconds: 45),
        child: SizedBox(
          width: widget.size,
          height: widget.size,
          child: Stack(
            alignment: Alignment.center,
            children: [
              Container(
                width: armWidth,
                height: widget.size,
                decoration: BoxDecoration(
                  color: widget.palette.dpadColor.withValues(alpha: 0.94),
                  borderRadius: BorderRadius.circular(11),
                  border: Border.all(
                    color: widget.palette.dpadAccent,
                    width: 2,
                  ),
                  boxShadow: [
                    BoxShadow(
                      color: Colors.black.withValues(alpha: 0.38),
                      blurRadius: 10,
                      offset: const Offset(0, 4),
                    ),
                  ],
                ),
              ),
              Container(
                width: widget.size,
                height: armWidth,
                decoration: BoxDecoration(
                  color: widget.palette.dpadColor.withValues(alpha: 0.94),
                  borderRadius: BorderRadius.circular(11),
                  border: Border.all(
                    color: widget.palette.dpadAccent,
                    width: 2,
                  ),
                  boxShadow: [
                    BoxShadow(
                      color: Colors.black.withValues(alpha: 0.34),
                      blurRadius: 10,
                      offset: const Offset(0, 4),
                    ),
                  ],
                ),
              ),
              Positioned(
                top: 2,
                child: _DpadArmHighlight(
                  width: armWidth - 4,
                  height: armLen,
                  pressed: upPressed,
                  icon: Icons.keyboard_arrow_up_rounded,
                  palette: widget.palette,
                ),
              ),
              Positioned(
                bottom: 2,
                child: _DpadArmHighlight(
                  width: armWidth - 4,
                  height: armLen,
                  pressed: downPressed,
                  icon: Icons.keyboard_arrow_down_rounded,
                  palette: widget.palette,
                ),
              ),
              Positioned(
                left: 2,
                child: _DpadArmHighlight(
                  width: armLen,
                  height: armWidth - 4,
                  pressed: leftPressed,
                  icon: Icons.keyboard_arrow_left_rounded,
                  palette: widget.palette,
                ),
              ),
              Positioned(
                right: 2,
                child: _DpadArmHighlight(
                  width: armLen,
                  height: armWidth - 4,
                  pressed: rightPressed,
                  icon: Icons.keyboard_arrow_right_rounded,
                  palette: widget.palette,
                ),
              ),
              Container(
                width: armWidth * 0.68,
                height: armWidth * 0.68,
                decoration: BoxDecoration(
                  color: widget.palette.dpadAccent.withValues(alpha: 0.72),
                  shape: BoxShape.circle,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _DpadArmHighlight extends StatelessWidget {
  final double width;
  final double height;
  final bool pressed;
  final IconData icon;
  final SkinPalette palette;

  const _DpadArmHighlight({
    required this.width,
    required this.height,
    required this.pressed,
    required this.icon,
    required this.palette,
  });

  @override
  Widget build(BuildContext context) {
    return AnimatedContainer(
      duration: const Duration(milliseconds: 50),
      width: width,
      height: height,
      decoration: BoxDecoration(
        color: pressed
            ? Colors.amberAccent.withValues(alpha: 0.78)
            : Colors.transparent,
        borderRadius: BorderRadius.circular(8),
      ),
      alignment: Alignment.center,
      child: Icon(
        icon,
        size: 20,
        color: pressed
            ? Colors.black87
            : palette.labelColor.withValues(alpha: 0.45),
      ),
    );
  }
}

/// 4 键布局：A / B（直径 64）与其紧邻上方的长按连发 TA / TB（同样直径 64）
class _AbTurboCluster extends StatelessWidget {
  final SkinPalette palette;
  final EmulatorInput input;
  final String turboALabel;
  final String turboBLabel;
  final VoidCallback onHaptic;

  const _AbTurboCluster({
    required this.palette,
    required this.input,
    required this.turboALabel,
    required this.turboBLabel,
    required this.onHaptic,
  });

  @override
  Widget build(BuildContext context) {
    return SizedBox(
      width: 152,
      height: 152,
      child: Stack(
        children: [
          Positioned(
            left: 2,
            top: 14,
            child: _TurboHoldButton(
              label: turboBLabel,
              color: palette.bButtonColor,
              labelColor: palette.labelColor,
              onTick: (pressed) {
                if (pressed) onHaptic();
                input.setButtonState(GbaButton.b, pressed);
              },
            ),
          ),
          Positioned(
            right: 2,
            top: 0,
            child: _TurboHoldButton(
              label: turboALabel,
              color: palette.aButtonColor,
              labelColor: palette.labelColor,
              onTick: (pressed) {
                if (pressed) onHaptic();
                input.setButtonState(GbaButton.a, pressed);
              },
            ),
          ),
          Positioned(
            left: 2,
            bottom: 0,
            child: _CircleActionButton(
              label: 'B',
              color: palette.bButtonColor,
              labelColor: palette.labelColor,
              onChanged: (p) {
                if (p) onHaptic();
                input.setButtonState(GbaButton.b, p);
              },
            ),
          ),
          Positioned(
            right: 2,
            bottom: 14,
            child: _CircleActionButton(
              label: 'A',
              color: palette.aButtonColor,
              labelColor: palette.labelColor,
              onChanged: (p) {
                if (p) onHaptic();
                input.setButtonState(GbaButton.a, p);
              },
            ),
          ),
        ],
      ),
    );
  }
}

class _TurboHoldButton extends StatefulWidget {
  final String label;
  final Color color;
  final Color labelColor;
  final ValueChanged<bool> onTick;

  const _TurboHoldButton({
    required this.label,
    required this.color,
    required this.labelColor,
    required this.onTick,
  });

  @override
  State<_TurboHoldButton> createState() => _TurboHoldButtonState();
}

class _TurboHoldButtonState extends State<_TurboHoldButton> {
  bool _pressed = false;
  Timer? _timer;
  bool _phase = false;

  void _startHold() {
    if (_pressed) return;
    setState(() => _pressed = true);
    _phase = true;
    widget.onTick(true);
    _timer?.cancel();
    _timer = Timer.periodic(const Duration(milliseconds: 34), (_) {
      _phase = !_phase;
      widget.onTick(_phase);
    });
  }

  void _stopHold() {
    _timer?.cancel();
    _timer = null;
    if (_pressed) {
      setState(() => _pressed = false);
    }
    _phase = false;
    widget.onTick(false);
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return Listener(
      onPointerDown: (_) => _startHold(),
      onPointerUp: (_) => _stopHold(),
      onPointerCancel: (_) => _stopHold(),
      child: AnimatedScale(
        scale: _pressed ? 0.92 : 1.0,
        duration: const Duration(milliseconds: 50),
        child: Container(
          width: 64,
          height: 64,
          decoration: BoxDecoration(
            color: widget.color.withValues(alpha: _pressed ? 0.72 : 0.88),
            shape: BoxShape.circle,
            border: Border.all(
              color: _pressed
                  ? Colors.amberAccent
                  : Colors.white.withValues(alpha: 0.25),
              width: 1.5,
            ),
            boxShadow: [
              BoxShadow(
                color: Colors.black.withValues(alpha: 0.35),
                blurRadius: 6,
                offset: const Offset(0, 3),
              ),
            ],
          ),
          alignment: Alignment.center,
          child: Text(
            widget.label,
            style: TextStyle(
              color: widget.labelColor,
              fontSize: 16,
              fontWeight: FontWeight.w800,
            ),
          ),
        ),
      ),
    );
  }
}

class _CircleActionButton extends StatefulWidget {
  final String label;
  final Color color;
  final Color labelColor;
  final ValueChanged<bool> onChanged;

  const _CircleActionButton({
    required this.label,
    required this.color,
    required this.labelColor,
    required this.onChanged,
  });

  @override
  State<_CircleActionButton> createState() => _CircleActionButtonState();
}

class _CircleActionButtonState extends State<_CircleActionButton> {
  bool _pressed = false;

  @override
  Widget build(BuildContext context) {
    return Listener(
      onPointerDown: (_) {
        setState(() => _pressed = true);
        widget.onChanged(true);
      },
      onPointerUp: (_) {
        setState(() => _pressed = false);
        widget.onChanged(false);
      },
      onPointerCancel: (_) {
        setState(() => _pressed = false);
        widget.onChanged(false);
      },
      child: AnimatedScale(
        scale: _pressed ? 0.92 : 1.0,
        duration: const Duration(milliseconds: 50),
        child: Container(
          width: 64,
          height: 64,
          decoration: BoxDecoration(
            color: widget.color.withValues(alpha: _pressed ? 0.72 : 0.92),
            shape: BoxShape.circle,
            boxShadow: [
              BoxShadow(
                color: Colors.black.withValues(alpha: 0.35),
                blurRadius: 6,
                offset: const Offset(0, 3),
              ),
            ],
          ),
          alignment: Alignment.center,
          child: Text(
            widget.label,
            style: TextStyle(
              color: widget.labelColor,
              fontSize: 22,
              fontWeight: FontWeight.w800,
            ),
          ),
        ),
      ),
    );
  }
}

class _ShoulderButton extends StatefulWidget {
  final String label;
  final SkinPalette palette;
  final ValueChanged<bool> onChanged;

  const _ShoulderButton({
    required this.label,
    required this.palette,
    required this.onChanged,
  });

  @override
  State<_ShoulderButton> createState() => _ShoulderButtonState();
}

class _ShoulderButtonState extends State<_ShoulderButton> {
  bool _pressed = false;

  @override
  Widget build(BuildContext context) {
    return Listener(
      onPointerDown: (_) {
        setState(() => _pressed = true);
        widget.onChanged(true);
      },
      onPointerUp: (_) {
        setState(() => _pressed = false);
        widget.onChanged(false);
      },
      onPointerCancel: (_) {
        setState(() => _pressed = false);
        widget.onChanged(false);
      },
      child: AnimatedScale(
        scale: _pressed ? 0.94 : 1.0,
        duration: const Duration(milliseconds: 50),
        child: Container(
          width: 84,
          height: 36,
          decoration: BoxDecoration(
            color: widget.palette.shoulderColor
                .withValues(alpha: _pressed ? 0.65 : 0.92),
            borderRadius: BorderRadius.circular(18),
            border: Border.all(
              color: Colors.white.withValues(alpha: 0.18),
              width: 1,
            ),
            boxShadow: _pressed
                ? []
                : [
                    BoxShadow(
                      color: Colors.black.withValues(alpha: 0.32),
                      blurRadius: 7,
                      offset: const Offset(0, 3),
                    ),
                  ],
          ),
          alignment: Alignment.center,
          child: Text(
            widget.label,
            style: TextStyle(
              color: widget.palette.labelColor,
              fontWeight: FontWeight.w700,
              fontSize: 15,
            ),
          ),
        ),
      ),
    );
  }
}

class _MetaPillButton extends StatefulWidget {
  final String label;
  final SkinPalette palette;
  final ValueChanged<bool> onChanged;

  const _MetaPillButton({
    required this.label,
    required this.palette,
    required this.onChanged,
  });

  @override
  State<_MetaPillButton> createState() => _MetaPillButtonState();
}

class _MetaPillButtonState extends State<_MetaPillButton> {
  bool _pressed = false;

  @override
  Widget build(BuildContext context) {
    return Listener(
      onPointerDown: (_) {
        setState(() => _pressed = true);
        widget.onChanged(true);
      },
      onPointerUp: (_) {
        setState(() => _pressed = false);
        widget.onChanged(false);
      },
      onPointerCancel: (_) {
        setState(() => _pressed = false);
        widget.onChanged(false);
      },
      child: AnimatedScale(
        scale: _pressed ? 0.94 : 1.0,
        duration: const Duration(milliseconds: 50),
        child: Container(
          padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 8),
          decoration: BoxDecoration(
            color: widget.palette.metaButtonColor
                .withValues(alpha: _pressed ? 0.65 : 0.92),
            borderRadius: BorderRadius.circular(20),
            border: Border.all(
              color: Colors.white.withValues(alpha: 0.16),
              width: 1,
            ),
            boxShadow: _pressed
                ? []
                : [
                    BoxShadow(
                      color: Colors.black.withValues(alpha: 0.30),
                      blurRadius: 6,
                      offset: const Offset(0, 2),
                    ),
                  ],
          ),
          child: Text(
            widget.label,
            style: TextStyle(
              color: widget.palette.labelColor,
              fontSize: 11,
              fontWeight: FontWeight.w700,
              letterSpacing: 0.8,
            ),
          ),
        ),
      ),
    );
  }
}
