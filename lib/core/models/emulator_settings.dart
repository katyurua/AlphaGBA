enum ControllerSkin {
  classicIndigo,
  glacier,
  flameRed,
  charcoal,
  retroDmg,
}

class EmulatorSettings {
  final String? localeCode; // null = system, 'en', 'zh'
  final ControllerSkin skin;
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

  // mGBA 核心级设置
  final bool interframeBlending;
  final int frameskip; // 0..4
  final bool skipBios;
  final String idleOptimization; // 'detect', 'remove', 'ignore'
  final bool allowOpposingDirections;
  final String gbModel; // 'Autodetect', 'DMG', 'CGB', 'SGB', 'AGB'
  final bool sgbBorders;
  final int autoSaveIntervalSec; // 0 (off), 15, 30, 60
  final bool autoSaveLoadState; // manual toggle, default false

  const EmulatorSettings({
    this.localeCode,
    this.skin = ControllerSkin.classicIndigo,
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
    this.interframeBlending = false,
    this.frameskip = 0,
    this.skipBios = true,
    this.idleOptimization = 'detect',
    this.allowOpposingDirections = false,
    this.gbModel = 'Autodetect',
    this.sgbBorders = true,
    this.autoSaveIntervalSec = 30,
    this.autoSaveLoadState = false,
  });

  EmulatorSettings copyWith({
    String? localeCode,
    bool clearLocale = false,
    ControllerSkin? skin,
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
    bool? interframeBlending,
    int? frameskip,
    bool? skipBios,
    String? idleOptimization,
    bool? allowOpposingDirections,
    String? gbModel,
    bool? sgbBorders,
    int? autoSaveIntervalSec,
    bool? autoSaveLoadState,
  }) {
    return EmulatorSettings(
      localeCode: clearLocale ? null : (localeCode ?? this.localeCode),
      skin: skin ?? this.skin,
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
      };

  Map<String, dynamic> toJson() => {
        'localeCode': localeCode,
        'skin': skin.name,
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
        'interframeBlending': interframeBlending,
        'frameskip': frameskip,
        'skipBios': skipBios,
        'idleOptimization': idleOptimization,
        'allowOpposingDirections': allowOpposingDirections,
        'gbModel': gbModel,
        'sgbBorders': sgbBorders,
        'autoSaveIntervalSec': autoSaveIntervalSec,
        'autoSaveLoadState': autoSaveLoadState,
      };

  factory EmulatorSettings.fromJson(Map<String, dynamic> json) {
    return EmulatorSettings(
      localeCode: json['localeCode'] as String?,
      skin: ControllerSkin.values.firstWhere(
        (s) => s.name == json['skin'],
        orElse: () => ControllerSkin.classicIndigo,
      ),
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
    );
  }
}
