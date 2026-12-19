enum EmulatorCoreType {
  mgba,
  vbam;

  String get displayName => switch (this) {
        EmulatorCoreType.mgba => 'mGBA',
        EmulatorCoreType.vbam => 'VBA-M',
      };
}

enum VbamLinkMode {
  broker,   // 0258: 2-thread FIFO lockstep broker (default)
  cableIpc; // 0304: upstream StartCableIPC/UpdateCableIPC shared struct

  String get displayName => switch (this) {
        VbamLinkMode.broker => 'FIFO 锁步桥接 (默认/0258)',
        VbamLinkMode.cableIpc => '原生 CableIPC (备选/0304)',
      };
}

enum ControllerSkin {
  classicIndigo,
  glacier,
  arcticWhite,
  fuchsia,
  orangeSpice,
  charcoal,
  platinumSilver,
  cobaltBlue,
  flameRed,
  onyxBlack,
  pearlBlue,
  pearlPink,
  nesClassic,
  pikachuYellow,
  retroDmg,
  oledBlack,
}

enum LibrarySortField {
  addedAt,
  lastPlayedAt,
  name,
  platform,
}

enum ScreenOrientationMode {
  portrait,
  landscape,
  system,
}

class ControlPlacement {
  final double offsetX;
  final double offsetY;
  final double scale;

  const ControlPlacement({
    this.offsetX = 0.0,
    this.offsetY = 0.0,
    this.scale = 1.0,
  });

  ControlPlacement copyWith({
    double? offsetX,
    double? offsetY,
    double? scale,
  }) {
    return ControlPlacement(
      offsetX: offsetX ?? this.offsetX,
      offsetY: offsetY ?? this.offsetY,
      scale: (scale ?? this.scale).clamp(0.65, 1.60),
    );
  }

  Map<String, dynamic> toJson() => {
        'dx': offsetX,
        'dy': offsetY,
        's': scale,
      };

  factory ControlPlacement.fromJson(Map<String, dynamic> json) {
    return ControlPlacement(
      offsetX: (json['dx'] as num?)?.toDouble() ?? 0.0,
      offsetY: (json['dy'] as num?)?.toDouble() ?? 0.0,
      scale: ((json['s'] as num?)?.toDouble() ?? 1.0).clamp(0.65, 1.60),
    );
  }
}

class EmulatorSettings {
  final String? localeCode; // null = system, 'en', 'zh'
  final ControllerSkin skin;
  final ScreenOrientationMode orientationMode;
  final LibrarySortField sortField;
  final bool sortDescending;
  final double fastForwardSpeed; // default speed preset
  final bool audioMuted;
  final double audioVolume; // 0.0 - 1.0
  final bool muteDuringFastForward;
  final int audioBufferSize; // 512, 1024, 2048, 4096
  final int audioSampleRate; // 32768, 44100, 48000
  final bool hapticFeedback;
  final double controllerOpacity; // 0.3 - 1.0
  final bool autoHideControlsOnGamepad;
  final bool showFps;
  final bool crispPixelFilter;
  final Map<String, ControlPlacement> customLayouts;

  // mGBA 核心级设置
  final bool interframeBlending;
  final int frameskip; // -1 = Auto (60fps), 0 = Off, 1..4 = Manual
  final bool skipBios;
  final String idleOptimization; // 'detect', 'remove', 'ignore'
  final bool allowOpposingDirections;
  final String gbModel; // 'Autodetect', 'DMG', 'CGB', 'SGB', 'AGB'
  final bool sgbBorders;
  final int autoSaveIntervalSec; // 0 (off), 15, 30, 60
  final bool autoSaveLoadState; // manual toggle, default false
  final bool experimentalDualScreen; // experimental dual-screen link mode
  final bool linkDebugOverlay; // show floating link-play debug overlay
  final EmulatorCoreType singleCore; // default: mgba
  final EmulatorCoreType dualCore; // default: vbam
  final VbamLinkMode vbamLinkMode; // default: broker (0258)

  const EmulatorSettings({
    this.localeCode,
    this.skin = ControllerSkin.classicIndigo,
    this.orientationMode = ScreenOrientationMode.portrait,
    this.sortField = LibrarySortField.addedAt,
    this.sortDescending = true,
    this.fastForwardSpeed = 4.0,
    this.audioMuted = false,
    this.audioVolume = 1.0,
    this.muteDuringFastForward = false,
    this.audioBufferSize = 2048,
    this.audioSampleRate = 48000,
    this.hapticFeedback = true,
    this.controllerOpacity = 0.9,
    this.autoHideControlsOnGamepad = true,
    this.showFps = true,
    this.crispPixelFilter = true,
    this.customLayouts = const {},
    this.interframeBlending = false,
    this.frameskip = 0,
    this.skipBios = true,
    this.idleOptimization = 'detect',
    this.allowOpposingDirections = false,
    this.gbModel = 'Autodetect',
    this.sgbBorders = true,
    this.autoSaveIntervalSec = 30,
    this.autoSaveLoadState = false,
    this.experimentalDualScreen = false,
    this.linkDebugOverlay = false,
    this.singleCore = EmulatorCoreType.mgba,
    this.dualCore = EmulatorCoreType.vbam,
    this.vbamLinkMode = VbamLinkMode.broker,
  });

  ControlPlacement placementFor(String key) =>
      customLayouts[key] ?? const ControlPlacement();

  EmulatorSettings copyWith({
    String? localeCode,
    bool clearLocale = false,
    ControllerSkin? skin,
    ScreenOrientationMode? orientationMode,
    LibrarySortField? sortField,
    bool? sortDescending,
    double? fastForwardSpeed,
    bool? audioMuted,
    double? audioVolume,
    bool? muteDuringFastForward,
    int? audioBufferSize,
    int? audioSampleRate,
    bool? hapticFeedback,
    double? controllerOpacity,
    bool? autoHideControlsOnGamepad,
    bool? showFps,
    bool? crispPixelFilter,
    Map<String, ControlPlacement>? customLayouts,
    bool? interframeBlending,
    int? frameskip,
    bool? skipBios,
    String? idleOptimization,
    bool? allowOpposingDirections,
    String? gbModel,
    bool? sgbBorders,
    int? autoSaveIntervalSec,
    bool? autoSaveLoadState,
    bool? experimentalDualScreen,
    bool? linkDebugOverlay,
    EmulatorCoreType? singleCore,
    EmulatorCoreType? dualCore,
    VbamLinkMode? vbamLinkMode,
  }) {
    return EmulatorSettings(
      localeCode: clearLocale ? null : (localeCode ?? this.localeCode),
      skin: skin ?? this.skin,
      orientationMode: orientationMode ?? this.orientationMode,
      sortField: sortField ?? this.sortField,
      sortDescending: sortDescending ?? this.sortDescending,
      fastForwardSpeed: fastForwardSpeed ?? this.fastForwardSpeed,
      audioMuted: audioMuted ?? this.audioMuted,
      audioVolume: audioVolume ?? this.audioVolume,
      muteDuringFastForward:
          muteDuringFastForward ?? this.muteDuringFastForward,
      audioBufferSize: audioBufferSize ?? this.audioBufferSize,
      audioSampleRate: audioSampleRate ?? this.audioSampleRate,
      hapticFeedback: hapticFeedback ?? this.hapticFeedback,
      controllerOpacity: controllerOpacity ?? this.controllerOpacity,
      autoHideControlsOnGamepad:
          autoHideControlsOnGamepad ?? this.autoHideControlsOnGamepad,
      showFps: showFps ?? this.showFps,
      crispPixelFilter: crispPixelFilter ?? this.crispPixelFilter,
      customLayouts: customLayouts ?? this.customLayouts,
      interframeBlending: interframeBlending ?? this.interframeBlending,
      frameskip: frameskip ?? this.frameskip,
      skipBios: skipBios ?? this.skipBios,
      idleOptimization: idleOptimization ?? this.idleOptimization,
      allowOpposingDirections:
          allowOpposingDirections ?? this.allowOpposingDirections,
      gbModel: gbModel ?? this.gbModel,
      sgbBorders: sgbBorders ?? this.sgbBorders,
      autoSaveIntervalSec: autoSaveIntervalSec ?? this.autoSaveIntervalSec,
      autoSaveLoadState: autoSaveLoadState ?? this.autoSaveLoadState,
      experimentalDualScreen:
          experimentalDualScreen ?? this.experimentalDualScreen,
      linkDebugOverlay: linkDebugOverlay ?? this.linkDebugOverlay,
      singleCore: singleCore ?? this.singleCore,
      dualCore: dualCore ?? this.dualCore,
      vbamLinkMode: vbamLinkMode ?? this.vbamLinkMode,
    );
  }

  Map<String, dynamic> toCoreOptionsMap() => {
        'interframeBlending': interframeBlending,
        'frameskip': frameskip,
        'skipBios': skipBios,
        'idleOptimization': idleOptimization,
        'allowOpposingDirections': allowOpposingDirections,
        'muteDuringFastForward': muteDuringFastForward,
        'audioBufferSize': audioBufferSize,
        'audioSampleRate': audioSampleRate,
        'gbModel': gbModel,
        'sgbBorders': sgbBorders,
        'crispPixelFilter': crispPixelFilter,
        'singleCore': singleCore.name,
        'dualCore': dualCore.name,
        'vbamLinkMode': vbamLinkMode.name,
      };

  Map<String, dynamic> toJson() => {
        'localeCode': localeCode,
        'skin': skin.name,
        'orientationMode': orientationMode.name,
        'sortField': sortField.name,
        'sortDescending': sortDescending,
        'fastForwardSpeed': fastForwardSpeed,
        'audioMuted': audioMuted,
        'audioVolume': audioVolume,
        'muteDuringFastForward': muteDuringFastForward,
        'audioBufferSize': audioBufferSize,
        'audioSampleRate': audioSampleRate,
        'hapticFeedback': hapticFeedback,
        'controllerOpacity': controllerOpacity,
        'autoHideControlsOnGamepad': autoHideControlsOnGamepad,
        'showFps': showFps,
        'crispPixelFilter': crispPixelFilter,
        'customLayouts': customLayouts.map((k, v) => MapEntry(k, v.toJson())),
        'interframeBlending': interframeBlending,
        'frameskip': frameskip,
        'skipBios': skipBios,
        'idleOptimization': idleOptimization,
        'allowOpposingDirections': allowOpposingDirections,
        'gbModel': gbModel,
        'sgbBorders': sgbBorders,
        'autoSaveIntervalSec': autoSaveIntervalSec,
        'autoSaveLoadState': autoSaveLoadState,
        'experimentalDualScreen': experimentalDualScreen,
        'linkDebugOverlay': linkDebugOverlay,
        'singleCore': singleCore.name,
        'dualCore': dualCore.name,
        'vbamLinkMode': vbamLinkMode.name,
      };

  factory EmulatorSettings.fromJson(Map<String, dynamic> json) {
    final rawLayouts = json['customLayouts'] as Map<String, dynamic>?;
    final parsedLayouts = <String, ControlPlacement>{};
    if (rawLayouts != null) {
      rawLayouts.forEach((k, v) {
        if (v is Map<String, dynamic>) {
          parsedLayouts[k] = ControlPlacement.fromJson(v);
        }
      });
    }
    return EmulatorSettings(
      localeCode: json['localeCode'] as String?,
      skin: ControllerSkin.values.firstWhere(
        (s) => s.name == json['skin'],
        orElse: () => ControllerSkin.classicIndigo,
      ),
      orientationMode: ScreenOrientationMode.values.firstWhere(
        (m) => m.name == json['orientationMode'],
        orElse: () => ScreenOrientationMode.portrait,
      ),
      sortField: LibrarySortField.values.firstWhere(
        (f) => f.name == json['sortField'],
        orElse: () => LibrarySortField.addedAt,
      ),
      sortDescending: json['sortDescending'] as bool? ?? true,
      fastForwardSpeed: (json['fastForwardSpeed'] as num?)?.toDouble() ?? 4.0,
      audioMuted: json['audioMuted'] as bool? ?? false,
      audioVolume: (json['audioVolume'] as num?)?.toDouble() ?? 1.0,
      muteDuringFastForward: json['muteDuringFastForward'] as bool? ?? false,
      audioBufferSize: (json['audioBufferSize'] as num?)?.toInt() ?? 2048,
      audioSampleRate: (json['audioSampleRate'] as num?)?.toInt() ?? 48000,
      hapticFeedback: json['hapticFeedback'] as bool? ?? true,
      controllerOpacity:
          (json['controllerOpacity'] as num?)?.toDouble() ?? 0.9,
      autoHideControlsOnGamepad:
          json['autoHideControlsOnGamepad'] as bool? ?? true,
      showFps: json['showFps'] as bool? ?? true,
      crispPixelFilter: json['crispPixelFilter'] as bool? ?? true,
      customLayouts: parsedLayouts,
      interframeBlending: json['interframeBlending'] as bool? ?? false,
      frameskip: (json['frameskip'] as num?)?.toInt() ?? 0,
      skipBios: json['skipBios'] as bool? ?? true,
      idleOptimization: json['idleOptimization'] as String? ?? 'detect',
      allowOpposingDirections:
          json['allowOpposingDirections'] as bool? ?? false,
      gbModel: json['gbModel'] as String? ?? 'Autodetect',
      sgbBorders: json['sgbBorders'] as bool? ?? true,
      autoSaveIntervalSec:
          (json['autoSaveIntervalSec'] as num?)?.toInt() ?? 30,
      autoSaveLoadState: json['autoSaveLoadState'] as bool? ?? false,
      experimentalDualScreen:
          json['experimentalDualScreen'] as bool? ?? false,
      linkDebugOverlay: json['linkDebugOverlay'] as bool? ?? false,
      singleCore: EmulatorCoreType.values.firstWhere(
        (e) => e.name == json['singleCore'],
        orElse: () => EmulatorCoreType.mgba,
      ),
      dualCore: EmulatorCoreType.values.firstWhere(
        (e) => e.name == json['dualCore'],
        orElse: () => EmulatorCoreType.vbam,
      ),
      vbamLinkMode: VbamLinkMode.values.firstWhere(
        (e) => e.name == json['vbamLinkMode'],
        orElse: () => VbamLinkMode.broker,
      ),
    );
  }
}
