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
  bool _saving = false;
  bool _logEnabled = true;
  String? _logDirName;

  @override
  void initState() {
    super.initState();
    _loadSavedDir();
    _loadLogEnabled();
    _refresh();
    _refreshTimer = Timer.periodic(_refreshInterval, (_) => _refresh());
  }

  Future<void> _loadSavedDir() async {
    final info = await NativeBridge().getLogDirectory();
    if (!mounted) return;
    setState(() => _logDirName = info?['name']);
  }

  Future<void> _loadLogEnabled() async {
    final enabled = await NativeBridge().getLogEnabled();
    if (!mounted) return;
    setState(() => _logEnabled = enabled);
  }

  Future<void> _toggleLogEnabled(bool value) async {
    setState(() => _logEnabled = value);
    await NativeBridge().setLogEnabled(value);
    if (!mounted) return;
    showAppNotice(context, value ? '已开启原生日志记录' : '已关闭原生日志记录');
  }

  Future<bool> _pickLogDirectory() async {
    final picked = await NativeBridge().pickLogDirectory();
    if (!mounted) return false;
    if (picked == null) return false;
    setState(() => _logDirName = picked['name']);
    showAppNotice(context, '已设置日志保存目录：${picked['name']}');
    return true;
  }

  Future<void> _saveLogsToDirectory() async {
    if (_saving) return;
    setState(() => _saving = true);
    try {
      // Ensure a persistent directory is chosen once.
      var dirInfo = await NativeBridge().getLogDirectory();
      if (dirInfo == null) {
        final ok = await _pickLogDirectory();
        if (!ok) return;
        dirInfo = await NativeBridge().getLogDirectory();
        if (dirInfo == null) return;
      }

      // Collect latest full logs before saving.
      final entries = await _service.collectEntries();
      final text = entries.map((e) => e.format()).join('\n');
      final saved = await NativeBridge().saveLogToDirectory(text);
      if (!mounted) return;
      final fileName = saved['fileName'] ?? 'alphagba_log.txt';
      final dirName = saved['dirName'] ?? _logDirName ?? '';
      showAppNotice(context, '已保存：$fileName${dirName.isNotEmpty ? '（$dirName）' : ''}');
    } on PlatformException catch (e) {
      if (!mounted) return;
      if (e.code == 'NO_DIRECTORY' || e.code == 'PERMISSION_LOST') {
        final ok = await _pickLogDirectory();
        if (ok) {
          await _saveLogsToDirectory();
        }
      } else {
        showAppNotice(context, '保存失败：${e.message ?? e.code}');
      }
    } catch (e) {
      if (!mounted) return;
      showAppNotice(context, '保存失败：$e');
    } finally {
      if (mounted) setState(() => _saving = false);
    }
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
            tooltip: _logDirName == null
                ? '保存日志（首次选择目录）'
                : '保存到：$_logDirName',
            icon: _saving
                ? const SizedBox(
                    width: 18,
                    height: 18,
                    child: CircularProgressIndicator(strokeWidth: 2),
                  )
                : const Icon(Icons.save_alt_rounded),
            onPressed: _saving ? null : _saveLogsToDirectory,
          ),
          IconButton(
            tooltip: _logDirName == null
                ? '选择日志保存目录'
                : '更改日志目录（当前：$_logDirName）',
            icon: const Icon(Icons.folder_open_rounded),
            onPressed: _pickLogDirectory,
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
      body: Column(
        children: [
          SwitchListTile(
            dense: true,
            title: const Text('原生日志记录'),
            subtitle: Text(_logEnabled ? '已开启（写入 logcat 与日志文件）' : '已关闭（跳过所有原生日志输出）'),
            value: _logEnabled,
            onChanged: _toggleLogEnabled,
          ),
          const Divider(height: 1),
          Expanded(
            child: _entries.isEmpty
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
          ),
        ],
      ),
    );
  }
}
