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
  final double fastForwardSpeed; // 2.0, 3.0, 5.0, 10.0, 16.0
  final bool audioMuted;
  final double audioVolume; // 0.0 - 1.0
  final bool hapticFeedback;
  final bool showFps;
  final bool crispPixelFilter;

  const EmulatorSettings({
    this.localeCode,
    this.skin = ControllerSkin.classicIndigo,
    this.fastForwardSpeed = 5.0,
    this.audioMuted = false,
    this.audioVolume = 1.0,
    this.hapticFeedback = true,
    this.showFps = true,
    this.crispPixelFilter = true,
  });

  EmulatorSettings copyWith({
    String? localeCode,
    bool clearLocale = false,
    ControllerSkin? skin,
    double? fastForwardSpeed,
    bool? audioMuted,
    double? audioVolume,
    bool? hapticFeedback,
    bool? showFps,
    bool? crispPixelFilter,
  }) {
    return EmulatorSettings(
      localeCode: clearLocale ? null : (localeCode ?? this.localeCode),
      skin: skin ?? this.skin,
      fastForwardSpeed: fastForwardSpeed ?? this.fastForwardSpeed,
      audioMuted: audioMuted ?? this.audioMuted,
      audioVolume: audioVolume ?? this.audioVolume,
      hapticFeedback: hapticFeedback ?? this.hapticFeedback,
      showFps: showFps ?? this.showFps,
      crispPixelFilter: crispPixelFilter ?? this.crispPixelFilter,
    );
  }

  Map<String, dynamic> toJson() => {
        'localeCode': localeCode,
        'skin': skin.name,
        'fastForwardSpeed': fastForwardSpeed,
        'audioMuted': audioMuted,
        'audioVolume': audioVolume,
        'hapticFeedback': hapticFeedback,
        'showFps': showFps,
        'crispPixelFilter': crispPixelFilter,
      };

  factory EmulatorSettings.fromJson(Map<String, dynamic> json) {
    return EmulatorSettings(
      localeCode: json['localeCode'] as String?,
      skin: ControllerSkin.values.firstWhere(
        (s) => s.name == json['skin'],
        orElse: () => ControllerSkin.classicIndigo,
      ),
      fastForwardSpeed: (json['fastForwardSpeed'] as num?)?.toDouble() ?? 5.0,
      audioMuted: json['audioMuted'] as bool? ?? false,
      audioVolume: (json['audioVolume'] as num?)?.toDouble() ?? 1.0,
      hapticFeedback: json['hapticFeedback'] as bool? ?? true,
      showFps: json['showFps'] as bool? ?? true,
      crispPixelFilter: json['crispPixelFilter'] as bool? ?? true,
    );
  }
}
