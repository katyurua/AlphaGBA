import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../../core/services/debug_log_service.dart';
import '../../platform/android/native_bridge.dart';
import '../../l10n/app_localizations.dart';
import '../widgets/app_toast.dart';

class DebugLogsScreen extends StatefulWidget {
  final DebugLogService? service;

  const DebugLogsScreen({super.key, this.service});

  @override
  State<DebugLogsScreen> createState() => _DebugLogsScreenState();
}

class _DebugLogsScreenState extends State<DebugLogsScreen> {
  static const Duration _refreshInterval = Duration(seconds: 2);

  late final DebugLogService _service =
      widget.service ?? DebugLogService.instance;
  final ScrollController _scrollController = ScrollController();

  List<DebugLogEntry> _entries = const <DebugLogEntry>[];
  Timer? _refreshTimer;
  bool _refreshing = false;

  @override
  void initState() {
    super.initState();
    _refresh();
    _refreshTimer = Timer.periodic(_refreshInterval, (_) => _refresh());
  }

  @override
  void dispose() {
    _refreshTimer?.cancel();
    _scrollController.dispose();
    super.dispose();
  }

  Future<void> _refresh() async {
    if (_refreshing) return;
    _refreshing = true;
    try {
      final entries = await _service.collectEntries();
      if (!mounted) return;
      setState(() => _entries = entries);
    } finally {
      _refreshing = false;
    }
  }

  Future<void> _copyLogs() async {
    final l10n = AppLocalizations.of(context)!;
    final text = _entries.map((entry) => entry.format()).join('\n');
    await Clipboard.setData(ClipboardData(text: text));
    if (!mounted) return;
    showAppNotice(context, l10n.debugLogsCopied);
  }

  Future<void> _clearLogs() async {
    final l10n = AppLocalizations.of(context)!;
    final confirmed = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        title: Text(l10n.debugLogsClear),
        content: Text(l10n.debugLogsClearConfirm),
        actions: [
          TextButton(
            onPressed: () => Navigator.of(ctx).pop(false),
            child: Text(l10n.cancel),
          ),
          FilledButton(
            onPressed: () => Navigator.of(ctx).pop(true),
            child: Text(l10n.debugLogsClear),
          ),
        ],
      ),
    );
    if (confirmed != true) return;
    await _service.clear();
    await _refresh();
    if (!mounted) return;
    showAppNotice(context, l10n.debugLogsCleared);
  }

  Color _levelColor(BuildContext context, DebugLogLevel level) {
    final scheme = Theme.of(context).colorScheme;
    switch (level) {
      case DebugLogLevel.error:
        return scheme.error;
      case DebugLogLevel.warning:
        return Colors.orange.shade800;
      case DebugLogLevel.debug:
        return scheme.onSurfaceVariant;
      case DebugLogLevel.info:
        return scheme.onSurface;
    }
  }

  @override
  Widget build(BuildContext context) {
    final l10n = AppLocalizations.of(context)!;
    return Scaffold(
      appBar: AppBar(
        title: Text('${l10n.debugLogs} (${_entries.length})'),
        actions: [
          IconButton(
            tooltip: 'Dump Full State',
            icon: const Icon(Icons.bug_report_rounded),
            onPressed: () async {
              final snap = await NativeBridge().dumpDebugSnapshot();
              _service.info('[UI_MANUAL_SNAPSHOT] $snap', source: 'DebugLogs');
              await _refresh();
              if (!mounted) return;
              showAppNotice(context, '已打印全部实时状态到日志');
            },
          ),
          IconButton(
            tooltip: l10n.debugLogsRefresh,
            icon: const Icon(Icons.refresh_rounded),
            onPressed: _refresh,
          ),
          IconButton(
            tooltip: l10n.debugLogsCopy,
            icon: const Icon(Icons.copy_rounded),
            onPressed: _copyLogs,
          ),
          IconButton(
            tooltip: l10n.debugLogsClear,
            icon: const Icon(Icons.delete_outline_rounded),
            onPressed: _clearLogs,
          ),
        ],
      ),
      body: _entries.isEmpty
          ? Center(
              child: Padding(
                padding: const EdgeInsets.all(32),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Icon(
                      Icons.notes_rounded,
                      size: 48,
                      color: Theme.of(context).colorScheme.outline,
                    ),
                    const SizedBox(height: 12),
                    Text(
                      l10n.debugLogsEmpty,
                      textAlign: TextAlign.center,
                      style: Theme.of(context).textTheme.bodyMedium,
                    ),
                  ],
                ),
              ),
            )
          : Scrollbar(
              controller: _scrollController,
              child: ListView.builder(
                controller: _scrollController,
                padding: const EdgeInsets.symmetric(
                  horizontal: 12,
                  vertical: 8,
                ),
                itemCount: _entries.length,
                itemBuilder: (context, index) {
                  final entry = _entries[_entries.length - 1 - index];
                  return Padding(
                    padding: const EdgeInsets.symmetric(vertical: 2),
                    child: SelectableText(
                      entry.format(),
                      style: TextStyle(
                        fontFamily: 'monospace',
                        fontSize: 11,
                        height: 1.35,
                        color: _levelColor(context, entry.level),
                      ),
                    ),
                  );
                },
              ),
            ),
    );
  }
}
