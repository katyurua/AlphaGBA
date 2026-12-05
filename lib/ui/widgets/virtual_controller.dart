import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../core/emulator/emulator_input.dart';
import '../theme/controller_skins.dart';

class VirtualController extends StatefulWidget {
  final EmulatorInput input;
  final SkinPalette palette;
  final bool hapticEnabled;
  final bool isLandscape;
  final double opacity;
  final String turboALabel;
  final String turboBLabel;

  const VirtualController({
    super.key,
    required this.input,
    required this.palette,
    required this.hapticEnabled,
    required this.isLandscape,
    this.opacity = 0.9,
    this.turboALabel = 'TA',
    this.turboBLabel = 'TB',
  });

  @override
  State<VirtualController> createState() => _VirtualControllerState();
}

class _VirtualControllerState extends State<VirtualController> {
  bool _turboA = false;
  bool _turboB = false;
  Timer? _turboTimer;
  bool _turboPhase = false;

  void _triggerHaptic() {
    if (widget.hapticEnabled) {
      HapticFeedback.selectionClick();
    }
  }

  void _syncTurboTimer() {
    if (!_turboA && !_turboB) {
      _turboTimer?.cancel();
      _turboTimer = null;
      _turboPhase = false;
      return;
    }
    _turboTimer ??= Timer.periodic(const Duration(milliseconds: 34), (_) {
      _turboPhase = !_turboPhase;
      if (_turboA) {
        widget.input.setButtonState(GbaButton.a, _turboPhase);
      }
      if (_turboB) {
        widget.input.setButtonState(GbaButton.b, _turboPhase);
      }
    });
  }

  void _toggleTurboA() {
    _triggerHaptic();
    setState(() => _turboA = !_turboA);
    if (!_turboA) {
      widget.input.setButtonState(GbaButton.a, false);
    }
    _syncTurboTimer();
  }

  void _toggleTurboB() {
    _triggerHaptic();
    setState(() => _turboB = !_turboB);
    if (!_turboB) {
      widget.input.setButtonState(GbaButton.b, false);
    }
    _syncTurboTimer();
  }

  @override
  void dispose() {
    _turboTimer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final palette = widget.palette;
    final op = widget.opacity.clamp(0.25, 1.0);

    return Opacity(
      opacity: op,
      child: widget.isLandscape
          ? Padding(
              padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 10),
              child: Column(
                mainAxisAlignment: MainAxisAlignment.spaceBetween,
                children: [
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    children: [
                      _ShoulderButton(
                        label: 'L',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.l, p);
                        },
                      ),
                      _ShoulderButton(
                        label: 'R',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.r, p);
                        },
                      ),
                    ],
                  ),
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    crossAxisAlignment: CrossAxisAlignment.end,
                    children: [
                      _DPad(
                        size: 138,
                        palette: palette,
                        onDirectionChanged: (mask) {
                          _triggerHaptic();
                          final clean = widget.input.currentMask &
                              ~(GbaButton.up.bitMask |
                                  GbaButton.down.bitMask |
                                  GbaButton.left.bitMask |
                                  GbaButton.right.bitMask);
                          widget.input.setKeyMask(clean | mask);
                        },
                      ),
                      Column(
                        mainAxisSize: MainAxisSize.min,
                        crossAxisAlignment: CrossAxisAlignment.end,
                        children: [
                          Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              _TurboToggleChip(
                                label: widget.turboBLabel,
                                active: _turboB,
                                palette: palette,
                                onTap: _toggleTurboB,
                              ),
                              const SizedBox(width: 8),
                              _TurboToggleChip(
                                label: widget.turboALabel,
                                active: _turboA,
                                palette: palette,
                                onTap: _toggleTurboA,
                              ),
                            ],
                          ),
                          const SizedBox(height: 6),
                          _AbCluster(
                            palette: palette,
                            onA: (p) {
                              if (p) _triggerHaptic();
                              widget.input.setButtonState(GbaButton.a, p);
                            },
                            onB: (p) {
                              if (p) _triggerHaptic();
                              widget.input.setButtonState(GbaButton.b, p);
                            },
                          ),
                        ],
                      ),
                    ],
                  ),
                  Row(
                    mainAxisAlignment: MainAxisAlignment.center,
                    children: [
                      _MetaPillButton(
                        label: 'SELECT',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.select, p);
                        },
                      ),
                      const SizedBox(width: 24),
                      _MetaPillButton(
                        label: 'START',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.start, p);
                        },
                      ),
                    ],
                  ),
                ],
              ),
            )
          : Container(
              padding: const EdgeInsets.fromLTRB(16, 8, 16, 16),
              child: Column(
                mainAxisAlignment: MainAxisAlignment.spaceBetween,
                children: [
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    children: [
                      _ShoulderButton(
                        label: 'L',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.l, p);
                        },
                      ),
                      Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          _TurboToggleChip(
                            label: widget.turboBLabel,
                            active: _turboB,
                            palette: palette,
                            onTap: _toggleTurboB,
                          ),
                          const SizedBox(width: 8),
                          _TurboToggleChip(
                            label: widget.turboALabel,
                            active: _turboA,
                            palette: palette,
                            onTap: _toggleTurboA,
                          ),
                        ],
                      ),
                      _ShoulderButton(
                        label: 'R',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.r, p);
                        },
                      ),
                    ],
                  ),
                  Row(
                    mainAxisAlignment: MainAxisAlignment.spaceBetween,
                    crossAxisAlignment: CrossAxisAlignment.center,
                    children: [
                      _DPad(
                        size: 152,
                        palette: palette,
                        onDirectionChanged: (mask) {
                          _triggerHaptic();
                          final clean = widget.input.currentMask &
                              ~(GbaButton.up.bitMask |
                                  GbaButton.down.bitMask |
                                  GbaButton.left.bitMask |
                                  GbaButton.right.bitMask);
                          widget.input.setKeyMask(clean | mask);
                        },
                      ),
                      _AbCluster(
                        palette: palette,
                        onA: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.a, p);
                        },
                        onB: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.b, p);
                        },
                      ),
                    ],
                  ),
                  Row(
                    mainAxisAlignment: MainAxisAlignment.center,
                    children: [
                      _MetaPillButton(
                        label: 'SELECT',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.select, p);
                        },
                      ),
                      const SizedBox(width: 28),
                      _MetaPillButton(
                        label: 'START',
                        palette: palette,
                        onChanged: (p) {
                          if (p) _triggerHaptic();
                          widget.input.setButtonState(GbaButton.start, p);
                        },
                      ),
                    ],
                  ),
                ],
              ),
            ),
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
              // Base cross
              Container(
                width: armWidth,
                height: widget.size,
                decoration: BoxDecoration(
                  color: widget.palette.dpadColor.withValues(alpha: 0.92),
                  borderRadius: BorderRadius.circular(10),
                  border: Border.all(
                    color: widget.palette.dpadAccent,
                    width: 2,
                  ),
                ),
              ),
              Container(
                width: widget.size,
                height: armWidth,
                decoration: BoxDecoration(
                  color: widget.palette.dpadColor.withValues(alpha: 0.92),
                  borderRadius: BorderRadius.circular(10),
                  border: Border.all(
                    color: widget.palette.dpadAccent,
                    width: 2,
                  ),
                ),
              ),
              // Up arm highlight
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
              // Down arm highlight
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
              // Left arm highlight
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
              // Right arm highlight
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
              // Center pivot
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

class _TurboToggleChip extends StatelessWidget {
  final String label;
  final bool active;
  final SkinPalette palette;
  final VoidCallback onTap;

  const _TurboToggleChip({
    required this.label,
    required this.active,
    required this.palette,
    required this.onTap,
  });

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      onTap: onTap,
      child: AnimatedContainer(
        duration: const Duration(milliseconds: 100),
        padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 5),
        decoration: BoxDecoration(
          color: active
              ? Colors.amberAccent.withValues(alpha: 0.92)
              : palette.metaButtonColor.withValues(alpha: 0.8),
          borderRadius: BorderRadius.circular(14),
          border: Border.all(
            color: active
                ? Colors.amber
                : Colors.white.withValues(alpha: 0.2),
          ),
        ),
        child: Text(
          label,
          style: TextStyle(
            color: active ? Colors.black87 : palette.labelColor,
            fontSize: 11,
            fontWeight: FontWeight.w800,
          ),
        ),
      ),
    );
  }
}

class _AbCluster extends StatelessWidget {
  final SkinPalette palette;
  final ValueChanged<bool> onA;
  final ValueChanged<bool> onB;

  const _AbCluster({
    required this.palette,
    required this.onA,
    required this.onB,
  });

  @override
  Widget build(BuildContext context) {
    return SizedBox(
      width: 142,
      height: 112,
      child: Stack(
        children: [
          Positioned(
            left: 4,
            bottom: 8,
            child: _CircleActionButton(
              label: 'B',
              color: palette.bButtonColor,
              labelColor: palette.labelColor,
              onChanged: onB,
            ),
          ),
          Positioned(
            right: 4,
            top: 8,
            child: _CircleActionButton(
              label: 'A',
              color: palette.aButtonColor,
              labelColor: palette.labelColor,
              onChanged: onA,
            ),
          ),
        ],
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
                .withValues(alpha: _pressed ? 0.65 : 0.88),
            borderRadius: BorderRadius.circular(18),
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
                .withValues(alpha: _pressed ? 0.65 : 0.9),
            borderRadius: BorderRadius.circular(20),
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
