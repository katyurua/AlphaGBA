import 'dart:async';
import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../platform/android/native_bridge.dart';

/// 可拖动、半透明的联机调试悬浮窗。
/// 实时展示每个实例（Slot 0/1）以及中间层（LinkBroker / GBSIOLockstep / LAN Transport）的全部联机状态。
class LinkDebugOverlay extends StatefulWidget {
  const LinkDebugOverlay({super.key});

  @override
  State<LinkDebugOverlay> createState() => _LinkDebugOverlayState();
}

class _LinkDebugOverlayState extends State<LinkDebugOverlay> {
  final NativeBridge _bridge = NativeBridge();
  Timer? _timer;
  Offset _offset = const Offset(10, 56);
  bool _collapsed = false;
  bool _frozen = false;
  String _rawJson = '{}';
  Map<String, dynamic> _data = const {};

  @override
  void initState() {
    super.initState();
    _poll();
    _timer = Timer.periodic(const Duration(milliseconds: 250), (_) {
      if (!_frozen) _poll();
    });
  }

  Future<void> _poll() async {
    try {
      final raw = await _bridge.getLinkDebugInfo();
      final decoded = jsonDecode(raw);
      if (mounted && decoded is Map<String, dynamic>) {
        setState(() {
          _rawJson = raw;
          _data = decoded;
        });
      }
    } catch (_) {}
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final mode = (_data['mode'] as String?) ?? 'NONE';
    final broker = (_data['broker'] as Map<String, dynamic>?) ?? const {};
    final gbLock = (_data['gbLockstep'] as Map<String, dynamic>?) ?? const {};
    final lan = (_data['lan'] as Map<String, dynamic>?) ?? const {};
    final slots = (_data['slots'] as List<dynamic>?) ?? const [];

    final Color modeColor = switch (mode) {
      'LAN_GBA' => Colors.cyanAccent,
      'DUAL_GBA_BROKER' => Colors.greenAccent,
      'DUAL_GB_LOCKSTEP' => Colors.amberAccent,
      _ => Colors.white70,
    };

    return Positioned(
      left: _offset.dx,
      top: _offset.dy,
      child: GestureDetector(
        onPanUpdate: (details) {
          final size = MediaQuery.of(context).size;
          setState(() {
            _offset = Offset(
              (_offset.dx + details.delta.dx).clamp(0.0, size.width - 140),
              (_offset.dy + details.delta.dy).clamp(0.0, size.height - 40),
            );
          });
        },
        child: Material(
          color: Colors.transparent,
          child: Container(
            width: _collapsed ? 175 : 292,
            constraints: BoxConstraints(
              maxHeight: MediaQuery.of(context).size.height * 0.65,
            ),
            decoration: BoxDecoration(
              color: const Color(0xD80B0F14),
              borderRadius: BorderRadius.circular(10),
              border: Border.all(
                color: modeColor.withValues(alpha: 0.55),
                width: 1,
              ),
            ),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                // 标题栏（拖动区域）
                Container(
                  padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
                  decoration: BoxDecoration(
                    color: modeColor.withValues(alpha: 0.14),
                    borderRadius: const BorderRadius.vertical(top: Radius.circular(9)),
                  ),
                  child: Row(
                    children: [
                      Icon(Icons.bug_report_rounded, size: 13, color: modeColor),
                      const SizedBox(width: 4),
                      Expanded(
                        child: Text(
                          mode,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            color: modeColor,
                            fontSize: 10.5,
                            fontWeight: FontWeight.w700,
                            fontFamily: 'monospace',
                          ),
                        ),
                      ),
                      if (!_collapsed) ...[
                        _MiniIconBtn(
                          icon: _frozen ? Icons.play_arrow_rounded : Icons.pause_rounded,
                          tooltip: _frozen ? 'Resume' : 'Freeze',
                          onTap: () => setState(() => _frozen = !_frozen),
                        ),
                        _MiniIconBtn(
                          icon: Icons.copy_rounded,
                          tooltip: 'Copy JSON',
                          onTap: () {
                            Clipboard.setData(ClipboardData(text: _rawJson));
                            ScaffoldMessenger.maybeOf(context)?.showSnackBar(
                              const SnackBar(
                                content: Text('Copied link debug JSON'),
                                duration: Duration(milliseconds: 900),
                              ),
                            );
                          },
                        ),
                      ],
                      _MiniIconBtn(
                        icon: _collapsed ? Icons.expand_more_rounded : Icons.remove_rounded,
                        tooltip: _collapsed ? 'Expand' : 'Collapse',
                        onTap: () => setState(() => _collapsed = !_collapsed),
                      ),
                    ],
                  ),
                ),
                if (!_collapsed)
                  Flexible(
                    child: SingleChildScrollView(
                      padding: const EdgeInsets.all(8),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          _MonoText(
                            'core: active=${_data['activeCore'] ?? 'mgba'} req=${_data['reqCore'] ?? 'mgba'} vbamSO=${_data['vbamReady'] ?? false}',
                          ),
                          const SizedBox(height: 4),
                          if (mode == 'LAN_GBA' || lan['active'] == true) ...[
                            const _SectionLabel('MIDDLE · LAN TRANSPORT', Colors.cyanAccent),
                            _MonoText(
                              'state=${lan['state']} role=${lan['role'] == 0 ? 'P1(Host)' : 'P2(Cli)'} port=${lan['port']}\n'
                              'rtt=${lan['rttMs']}ms  seq=${lan['seq']}  tx=${lan['tx']}  rx=${lan['rx']}\n'
                              'localTx=${lan['localTx']} remoteTx=${lan['remoteTx']}\n'
                              'inMulti: L=${lan['localMulti']} P=${lan['peerMulti']}  Q: out=${lan['outQ']} rx=${lan['rxQ']}',
                            ),
                            const SizedBox(height: 6),
                          ],
                          if (mode == 'DUAL_GBA_BROKER' || broker['active'] == true) ...[
                            const _SectionLabel('MIDDLE · LINK BROKER', Colors.greenAccent),
                            _MonoText(
                              'conn=${broker['conn']} irqEn=${broker['irqEn']} inFlight=${broker['inFlight']}\n'
                              'skew=${broker['skew']} cyc  stepSlot=${broker['activeSlot']}\n'
                              'tx=${broker['tx']}  lastPkt=${broker['lastPkt']}\n'
                              'seq=${broker['seq']} ack=${broker['ackSeq']} xfer=${broker['xfer']}\n'
                              'done=${broker['masterDone']} deliv=${broker['slaveDeliv']} Q=${broker['qSize']} drop=${broker['qDrop']}\n'
                              'txW=${broker['txW']} cntW=${broker['cntW']} othW=${broker['otherW']}',
                            ),
                            const SizedBox(height: 6),
                          ],
                          if (mode == 'DUAL_GB_LOCKSTEP') ...[
                            const _SectionLabel('MIDDLE · GB LOCKSTEP', Colors.amberAccent),
                            _MonoText(
                              'cycles=${gbLock['cycles']}\n'
                              'wait=${gbLock['wait']} sigSeq=${gbLock['sigSeq']} att=${gbLock['attached']}',
                            ),
                            const SizedBox(height: 6),
                          ],
                          for (final item in slots)
                            if (item is Map<String, dynamic> && item['loaded'] == true) ...[
                              _SectionLabel(
                                'SLOT ${item['slot']} · ${item['plat'] ?? '?'} (${item['fps']}fps ${item['spd']}x)',
                                Colors.lightBlueAccent,
                              ),
                              if (item['plat'] == 'GBA')
                                _MonoText(
                                  'run=${item['run']} pause=${item['pause']} fc=${item['fc']} sioMode=${item['sioMode']}\n'
                                  'SIOCNT=${item['SIOCNT']} RCNT=${item['RCNT']} SEND=${item['SEND']}\n'
                                  'MULTI=${item['MULTI']}\n'
                                  'IE=${item['IE']} IF=${item['IF']} IME=${item['IME']}\n'
                                  'evSched=${item['evSched']} txPend=${item['txPend']}\n'
                                  'lastSeq=${item['lastSeq']} ackSeq=${item['ackSeq']}',
                                )
                              else
                                _MonoText(
                                  'run=${item['run']} pause=${item['pause']} fc=${item['fc']}\n'
                                  'SB=${item['SB']} SC=${item['SC']}',
                                ),
                              const SizedBox(height: 6),
                            ],
                        ],
                      ),
                    ),
                  ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class _SectionLabel extends StatelessWidget {
  final String text;
  final Color color;
  const _SectionLabel(this.text, this.color);

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 2),
      child: Text(
        text,
        style: TextStyle(
          color: color,
          fontSize: 9.5,
          fontWeight: FontWeight.w700,
          fontFamily: 'monospace',
        ),
      ),
    );
  }
}

class _MonoText extends StatelessWidget {
  final String text;
  const _MonoText(this.text);

  @override
  Widget build(BuildContext context) {
    return Text(
      text,
      style: const TextStyle(
        color: Colors.white,
        fontSize: 9.5,
        height: 1.32,
        fontFamily: 'monospace',
      ),
    );
  }
}

class _MiniIconBtn extends StatelessWidget {
  final IconData icon;
  final String tooltip;
  final VoidCallback onTap;

  const _MiniIconBtn({
    required this.icon,
    required this.tooltip,
    required this.onTap,
  });

  @override
  Widget build(BuildContext context) {
    return InkWell(
      onTap: onTap,
      borderRadius: BorderRadius.circular(6),
      child: Padding(
        padding: const EdgeInsets.all(2),
        child: Tooltip(
          message: tooltip,
          child: Icon(icon, size: 14, color: Colors.white70),
        ),
      ),
    );
  }
}
