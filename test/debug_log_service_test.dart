import 'package:flutter_test/flutter_test.dart';
import 'package:alphagba/core/services/debug_log_service.dart';

void main() {
  test('debug log ring buffer keeps only the newest entries', () {
    final service = DebugLogService();
    const total = DebugLogService.maxEntries + 10;
    for (var i = 0; i < total; i++) {
      service.info('entry $i', source: 'Test');
    }
    expect(service.entries.length, DebugLogService.maxEntries);
    expect(service.entries.first.message, 'entry 10');
    expect(service.entries.last.message, 'entry ${total - 1}');
  });

  test('collects native and Flutter logs sorted by time', () async {
    final service = DebugLogService();
    service.registerNativeHooks(
      provider: () async => '00:00:00.001 I First native\n'
          '00:00:00.002 E Second native',
      clearer: () async {},
    );
    service.info('Flutter entry', source: 'Test');

    final combined = await service.collectEntries();
    expect(combined.length, 3);
    expect(combined[0].source, 'Native');
    expect(combined[0].level, DebugLogLevel.info);
    expect(combined[0].message, 'First native');
    expect(combined[1].level, DebugLogLevel.error);
    expect(combined[1].format(), contains('E [Native] Second native'));
    expect(combined[2].source, 'Test');
  });

  test('clear removes Flutter entries and invokes native clearer', () async {
    var cleared = false;
    final service = DebugLogService();
    service.registerNativeHooks(
      provider: () async => '',
      clearer: () async {
        cleared = true;
      },
    );
    service.warn('to be cleared');
    expect(service.entries, isNotEmpty);

    await service.clear();
    expect(service.entries, isEmpty);
    expect(cleared, isTrue);
  });
}
