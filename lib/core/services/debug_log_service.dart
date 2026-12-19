import 'dart:async';
import 'dart:developer' as developer;
import 'dart:io';

import 'package:path/path.dart' as p;
import 'package:path_provider/path_provider.dart';

/// 日志级别，与原生层的 D/I/W/E 标记一一对应。
enum DebugLogLevel {
  debug,
  info,
  warning,
  error;

  String get letter {
    switch (this) {
      case DebugLogLevel.debug:
        return 'D';
      case DebugLogLevel.info:
        return 'I';
      case DebugLogLevel.warning:
        return 'W';
      case DebugLogLevel.error:
        return 'E';
    }
  }

  int get developerLevel {
    switch (this) {
      case DebugLogLevel.debug:
        return 500;
      case DebugLogLevel.info:
        return 800;
      case DebugLogLevel.warning:
        return 900;
      case DebugLogLevel.error:
        return 1000;
    }
  }
}

class DebugLogEntry {
  final int sequence;
  final DateTime timestamp;
  final DebugLogLevel level;
  final String source;
  final String message;

  const DebugLogEntry({
    required this.sequence,
    required this.timestamp,
    required this.level,
    required this.source,
    required this.message,
  });

  String get formattedTime {
    String two(int value) => value.toString().padLeft(2, '0');
    return '${two(timestamp.hour)}:${two(timestamp.minute)}:'
        '${two(timestamp.second)}.'
        '${timestamp.millisecond.toString().padLeft(3, '0')}';
  }

  String format() => '$formattedTime ${level.letter} [$source] $message';
}

/// 读取原生层环形缓冲区中的日志（多行文本）。
typedef NativeLogsProvider = Future<String?> Function();

/// 清空原生层日志缓冲区。
typedef NativeLogsClearer = Future<void> Function();

/// 应用内调试日志聚合服务。
///
/// Flutter 侧日志保存在内存环形缓冲区中；原生层日志由注册的
/// [NativeLogsProvider] 按需读取。日志页面把两者合并后按时间排序展示。
class DebugLogService {
  DebugLogService();

  static final DebugLogService instance = DebugLogService();

  static const int maxEntries = 10000;
  static const int maxCombinedEntries = 20000;
  static const Duration nativeReadTimeout = Duration(seconds: 2);

  static final RegExp _nativeLinePattern = RegExp(
    r'^(\d{2}):(\d{2}):(\d{2})\.(\d{3})\s+([DIWE])\s?(.*)$',
  );

  final List<DebugLogEntry> _entries = <DebugLogEntry>[];
  final StreamController<List<DebugLogEntry>> _changes =
      StreamController<List<DebugLogEntry>>.broadcast();

  NativeLogsProvider? _nativeLogsProvider;
  NativeLogsClearer? _nativeLogsClearer;
  int _sequence = 0;
  File? _logFile;

  /// Flutter 侧日志变化通知（每次新增日志时推送当前快照）。
  Stream<List<DebugLogEntry>> get changes => _changes.stream;

  /// 当前 Flutter 侧日志快照（不含原生日志）。
  List<DebugLogEntry> get entries => List<DebugLogEntry>.unmodifiable(_entries);

  bool get hasNativeHooks => _nativeLogsProvider != null;


  Future<void> initPersistence() async {
    try {
      final dir = await getApplicationDocumentsDirectory();
      final file = File(p.join(dir.path, 'alphagba_flutter.log'));
      if (file.existsSync()) {
        final lines = file.readAsLinesSync();
        final tail = lines.length > maxEntries
            ? lines.sublist(lines.length - maxEntries)
            : lines;
        for (final line in tail) {
          final parsed = _parsePersistedLine(line);
          if (parsed != null) _entries.add(parsed);
        }
        if (lines.length > maxEntries) {
          file.writeAsStringSync('${tail.join('\n')}\n', flush: true);
        }
      }
      _logFile = file;
    } catch (_) {
      // 测试环境无 path_provider 时静默降级为纯内存模式
    }
  }

  DebugLogEntry? _parsePersistedLine(String line) {
    final m = RegExp(r'^(\d{2}):(\d{2}):(\d{2})\.(\d{3})\s+([DIWE])\s+\[([^\]]+)\]\s*(.*)$')
        .firstMatch(line);
    if (m == null) return null;
    final now = DateTime.now();
    return DebugLogEntry(
      sequence: _sequence++,
      timestamp: DateTime(
        now.year,
        now.month,
        now.day,
        int.parse(m.group(1)!),
        int.parse(m.group(2)!),
        int.parse(m.group(3)!),
        int.parse(m.group(4)!),
      ),
      level: _levelFromLetter(m.group(5)!),
      source: m.group(6)!,
      message: m.group(7) ?? '',
    );
  }

  void registerNativeHooks({
    required NativeLogsProvider provider,
    required NativeLogsClearer clearer,
  }) {
    _nativeLogsProvider = provider;
    _nativeLogsClearer = clearer;
  }

  void unregisterNativeHooks() {
    _nativeLogsProvider = null;
    _nativeLogsClearer = null;
  }

  void log(
    DebugLogLevel level,
    String message, {
    String source = 'Flutter',
  }) {
    final entry = DebugLogEntry(
      sequence: _sequence++,
      timestamp: DateTime.now(),
      level: level,
      source: source,
      message: message,
    );
    _entries.add(entry);
    if (_entries.length > maxEntries) {
      _entries.removeRange(0, _entries.length - maxEntries);
    }
    try {
      _logFile?.writeAsStringSync('${entry.format()}\n',
          mode: FileMode.append, flush: true);
    } catch (_) {}
    developer.log(message,
        name: 'AlphaGBA/$source', level: level.developerLevel);
    _emit();
  }

  void debug(String message, {String source = 'Flutter'}) =>
      log(DebugLogLevel.debug, message, source: source);

  void info(String message, {String source = 'Flutter'}) =>
      log(DebugLogLevel.info, message, source: source);

  void warn(String message, {String source = 'Flutter'}) =>
      log(DebugLogLevel.warning, message, source: source);

  void error(String message, {String source = 'Flutter'}) =>
      log(DebugLogLevel.error, message, source: source);

  /// 合并原生与 Flutter 日志，按时间升序排列。
  Future<List<DebugLogEntry>> collectEntries({
    bool includeNative = true,
  }) async {
    final combined = <DebugLogEntry>[];
    if (includeNative && _nativeLogsProvider != null) {
      combined.addAll(await _readNativeEntries());
    }
    combined.addAll(_entries);
    combined.sort((a, b) {
      final byTime = a.timestamp.compareTo(b.timestamp);
      return byTime != 0 ? byTime : a.sequence.compareTo(b.sequence);
    });
    if (combined.length > maxCombinedEntries) {
      combined.removeRange(0, combined.length - maxCombinedEntries);
    }
    return combined;
  }

  Future<void> clear() async {
    _entries.clear();
    try {
      if (_logFile != null && _logFile!.existsSync()) {
        _logFile!.writeAsStringSync('', flush: true);
      }
    } catch (_) {}
    final clearer = _nativeLogsClearer;
    if (clearer != null) {
      try {
        await clearer().timeout(nativeReadTimeout);
      } catch (e) {
        // 清空原生日志失败不能影响本地日志清空，仅记录错误。
        log(
          DebugLogLevel.error,
          'Failed to clear native logs: $e',
          source: 'DebugLog',
        );
      }
    }
    _emit();
  }

  Future<List<DebugLogEntry>> _readNativeEntries() async {
    final provider = _nativeLogsProvider;
    if (provider == null) return const <DebugLogEntry>[];
    try {
      final raw = await provider().timeout(nativeReadTimeout);
      if (raw == null || raw.trim().isEmpty) return const <DebugLogEntry>[];
      return _parseNativeLogs(raw);
    } catch (e) {
      log(
        DebugLogLevel.error,
        'Failed to read native logs: $e',
        source: 'DebugLog',
      );
      return const <DebugLogEntry>[];
    }
  }

  List<DebugLogEntry> _parseNativeLogs(String raw) {
    final entries = <DebugLogEntry>[];
    final now = DateTime.now();
    for (final line in raw.split('\n')) {
      if (line.trim().isEmpty) continue;
      final match = _nativeLinePattern.firstMatch(line);
      if (match == null) {
        entries.add(
          DebugLogEntry(
            sequence: _sequence++,
            timestamp: now,
            level: DebugLogLevel.info,
            source: 'Native',
            message: line,
          ),
        );
        continue;
      }
      final timestamp = DateTime(
        now.year,
        now.month,
        now.day,
        int.parse(match.group(1)!),
        int.parse(match.group(2)!),
        int.parse(match.group(3)!),
        int.parse(match.group(4)!),
      );
      entries.add(
        DebugLogEntry(
          sequence: _sequence++,
          timestamp: timestamp,
          level: _levelFromLetter(match.group(5)!),
          source: 'Native',
          message: match.group(6) ?? '',
        ),
      );
    }
    return entries;
  }

  DebugLogLevel _levelFromLetter(String letter) {
    switch (letter) {
      case 'D':
        return DebugLogLevel.debug;
      case 'W':
        return DebugLogLevel.warning;
      case 'E':
        return DebugLogLevel.error;
      case 'I':
      default:
        return DebugLogLevel.info;
    }
  }

  void _emit() {
    if (!_changes.isClosed) {
      _changes.add(List<DebugLogEntry>.unmodifiable(_entries));
    }
  }
}
