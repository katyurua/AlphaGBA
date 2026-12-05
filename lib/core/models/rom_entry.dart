enum GamePlatform {
  gba,
  gbc,
  gb;

  static GamePlatform fromExtension(String ext) {
    switch (ext.toLowerCase()) {
      case '.gba':
        return GamePlatform.gba;
      case '.gbc':
        return GamePlatform.gbc;
      case '.gb':
        return GamePlatform.gb;
      default:
        return GamePlatform.gba;
    }
  }

  String get badgeLabel => name.toUpperCase();

  int get nativeWidth => this == GamePlatform.gba ? 240 : 160;
  int get nativeHeight => this == GamePlatform.gba ? 160 : 144;
}

class RomEntry {
  final String id;
  final String title;
  final String romPath;
  final String saveDir;
  final GamePlatform platform;
  final String? gameCode;
  final String? copyLabel;
  final DateTime addedAt;
  final DateTime? lastPlayedAt;

  const RomEntry({
    required this.id,
    required this.title,
    required this.romPath,
    required this.saveDir,
    required this.platform,
    this.gameCode,
    this.copyLabel,
    required this.addedAt,
    this.lastPlayedAt,
  });

  RomEntry copyWith({
    String? title,
    String? gameCode,
    DateTime? lastPlayedAt,
  }) {
    return RomEntry(
      id: id,
      title: title ?? this.title,
      romPath: romPath,
      saveDir: saveDir,
      platform: platform,
      gameCode: gameCode ?? this.gameCode,
      copyLabel: copyLabel,
      addedAt: addedAt,
      lastPlayedAt: lastPlayedAt ?? this.lastPlayedAt,
    );
  }

  Map<String, dynamic> toJson() => {
        'id': id,
        'title': title,
        'romPath': romPath,
        'saveDir': saveDir,
        'platform': platform.name,
        'gameCode': gameCode,
        'copyLabel': copyLabel,
        'addedAt': addedAt.toIso8601String(),
        'lastPlayedAt': lastPlayedAt?.toIso8601String(),
      };

  factory RomEntry.fromJson(Map<String, dynamic> json) {
    return RomEntry(
      id: json['id'] as String,
      title: json['title'] as String,
      romPath: json['romPath'] as String,
      saveDir: json['saveDir'] as String,
      platform: GamePlatform.values.firstWhere(
        (p) => p.name == json['platform'],
        orElse: () => GamePlatform.gba,
      ),
      gameCode: json['gameCode'] as String?,
      copyLabel: json['copyLabel'] as String?,
      addedAt: DateTime.parse(json['addedAt'] as String),
      lastPlayedAt: json['lastPlayedAt'] != null
          ? DateTime.parse(json['lastPlayedAt'] as String)
          : null,
    );
  }
}
