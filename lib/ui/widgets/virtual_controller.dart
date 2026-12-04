import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../core/emulator/emulator_input.dart';
import '../theme/controller_skins.dart';

class VirtualController extends StatelessWidget {
  final EmulatorInput input;
  final SkinPalette palette;
  final bool hapticEnabled;
  final bool isLandscape;

  const VirtualController({
    super.key,
    required this.input,
    required this.palette,
    required this.hapticEnabled,
    required this.isLandscape,
  });

  void _triggerHaptic() {
    if (hapticEnabled) {
      HapticFeedback.selectionClick();
    }
  }

  @override
  Widget build(BuildContext context) {
    if (isLandscape) {
      return Padding(
        padding: const EdgeInsets.symmetric(horizontal: 18, vertical: 12),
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
                    input.setButtonState(GbaButton.l, p);
                  },
                ),
                _ShoulderButton(
                  label: 'R',
                  palette: palette,
                  onChanged: (p) {
                    if (p) _triggerHaptic();
                    input.setButtonState(GbaButton.r, p);
                  },
                ),
              ],
            ),
            Row(
              mainAxisAlignment: MainAxisAlignment.spaceBetween,
              crossAxisAlignment: CrossAxisAlignment.end,
              children: [
                _DPad(
                  size: 136,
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
                _AbCluster(
                  palette: palette,
                  onA: (p) {
                    if (p) _triggerHaptic();
                    input.setButtonState(GbaButton.a, p);
                  },
                  onB: (p) {
                    if (p) _triggerHaptic();
                    input.setButtonState(GbaButton.b, p);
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
                    input.setButtonState(GbaButton.select, p);
                  },
                ),
                const SizedBox(width: 24),
                _MetaPillButton(
                  label: 'START',
                  palette: palette,
                  onChanged: (p) {
                    if (p) _triggerHaptic();
                    input.setButtonState(GbaButton.start, p);
                  },
                ),
              ],
            ),
          ],
        ),
      );
    }

    return Container(
      padding: const EdgeInsets.fromLTRB(16, 10, 16, 18),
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
                  input.setButtonState(GbaButton.l, p);
                },
              ),
              _ShoulderButton(
                label: 'R',
                palette: palette,
                onChanged: (p) {
                  if (p) _triggerHaptic();
                  input.setButtonState(GbaButton.r, p);
                },
              ),
            ],
          ),
          Row(
            mainAxisAlignment: MainAxisAlignment.spaceBetween,
            crossAxisAlignment: CrossAxisAlignment.center,
            children: [
              _DPad(
                size: 148,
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
              _AbCluster(
                palette: palette,
                onA: (p) {
                  if (p) _triggerHaptic();
                  input.setButtonState(GbaButton.a, p);
                },
                onB: (p) {
                  if (p) _triggerHaptic();
                  input.setButtonState(GbaButton.b, p);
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
                  input.setButtonState(GbaButton.select, p);
                },
              ),
              const SizedBox(width: 28),
              _MetaPillButton(
                label: 'START',
                palette: palette,
                onChanged: (p) {
                  if (p) _triggerHaptic();
                  input.setButtonState(GbaButton.start, p);
                },
              ),
            ],
          ),
        ],
      ),
    );
  }
}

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

  void _updateFromOffset(Offset local) {
    final center = Offset(widget.size / 2, widget.size / 2);
    final dx = local.dx - center.dx;
    final dy = local.dy - center.dy;
    final deadzone = widget.size * 0.14;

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
    if (_lastMask != 0) {
      _lastMask = 0;
      widget.onDirectionChanged(0);
      setState(() {});
    }
  }

  @override
  Widget build(BuildContext context) {
    final armWidth = widget.size * 0.34;
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onPanStart: (d) => _updateFromOffset(d.localPosition),
      onPanUpdate: (d) => _updateFromOffset(d.localPosition),
      onPanEnd: (_) => _release(),
      onPanCancel: _release,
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
                color: widget.palette.dpadColor.withValues(alpha: 0.9),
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
                color: widget.palette.dpadColor.withValues(alpha: 0.9),
                borderRadius: BorderRadius.circular(10),
                border: Border.all(
                  color: widget.palette.dpadAccent,
                  width: 2,
                ),
              ),
            ),
            Container(
              width: armWidth * 0.72,
              height: armWidth * 0.72,
              decoration: BoxDecoration(
                color: widget.palette.dpadAccent.withValues(alpha: 0.65),
                shape: BoxShape.circle,
              ),
            ),
          ],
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
    );
  }
}
