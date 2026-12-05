import 'dart:ui' show PlatformDispatcher;

import 'package:flutter/material.dart';
import 'l10n/app_localizations.dart';

import 'core/emulator/emulator_engine.dart';
import 'core/models/emulator_settings.dart';
import 'core/services/cheat_storage_service.dart';
import 'core/services/debug_log_service.dart';
import 'core/services/library_service.dart';
import 'core/services/settings_service.dart';
import 'platform/android/android_emulator_factory.dart';
import 'ui/screens/library_screen.dart';

Future<void> main() async {
  WidgetsFlutterBinding.ensureInitialized();

  final debugLog = DebugLogService.instance;
  await debugLog.initPersistence();
  FlutterError.onError = (details) {
    debugLog.error(
      '${details.exceptionAsString()}\n${details.stack ?? ''}',
      source: 'FlutterError',
    );
    FlutterError.presentError(details);
  };
  PlatformDispatcher.instance.onError = (error, stack) {
    debugLog.error('$error\n$stack', source: 'Platform');
    return true;
  };
  debugLog.info('AlphaGBA starting', source: 'App');

  final settingsService = SettingsService();
  await settingsService.load();
  debugLog.info('Settings loaded', source: 'App');

  final libraryService = LibraryService();
  final cheatStorageService = CheatStorageService();
  final EmulatorEngine engine = createAndroidEmulatorEngine();

  runApp(AlphaGbaApp(
    engine: engine,
    libraryService: libraryService,
    settingsService: settingsService,
    cheatStorageService: cheatStorageService,
  ));
}

class AlphaGbaApp extends StatelessWidget {
  final EmulatorEngine engine;
  final LibraryService libraryService;
  final SettingsService settingsService;
  final CheatStorageService cheatStorageService;

  const AlphaGbaApp({
    super.key,
    required this.engine,
    required this.libraryService,
    required this.settingsService,
    required this.cheatStorageService,
  });

  @override
  Widget build(BuildContext context) {
    return ValueListenableBuilder<EmulatorSettings>(
      valueListenable: settingsService.notifier,
      builder: (context, settings, _) {
        return MaterialApp(
          onGenerateTitle: (ctx) => AppLocalizations.of(ctx)!.appTitle,
          debugShowCheckedModeBanner: false,
          locale:
              settings.localeCode != null ? Locale(settings.localeCode!) : null,
          localizationsDelegates: AppLocalizations.localizationsDelegates,
          supportedLocales: AppLocalizations.supportedLocales,
          theme: ThemeData(
            colorSchemeSeed: const Color(0xFF4F46E5),
            useMaterial3: true,
            brightness: Brightness.light,
          ),
          darkTheme: ThemeData(
            colorSchemeSeed: const Color(0xFF6366F1),
            useMaterial3: true,
            brightness: Brightness.dark,
          ),
          themeMode: ThemeMode.system,
          home: LibraryScreen(
            engine: engine,
            libraryService: libraryService,
            settingsService: settingsService,
            cheatStorageService: cheatStorageService,
          ),
        );
      },
    );
  }
}
