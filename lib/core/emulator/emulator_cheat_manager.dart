class CheatCode {
  final String id;
  final String name;
  final String code;
  final bool enabled;

  const CheatCode({
    required this.id,
    required this.name,
    required this.code,
    this.enabled = true,
  });

  CheatCode copyWith({String? name, String? code, bool? enabled}) {
    return CheatCode(
      id: id,
      name: name ?? this.name,
      code: code ?? this.code,
      enabled: enabled ?? this.enabled,
    );
  }

  Map<String, dynamic> toJson() => {
        'id': id,
        'name': name,
        'code': code,
        'enabled': enabled,
      };

  factory CheatCode.fromJson(Map<String, dynamic> json) => CheatCode(
        id: json['id'] as String,
        name: json['name'] as String,
        code: json['code'] as String,
        enabled: json['enabled'] as bool? ?? true,
      );
}

/// 金手指抽象接口
abstract class EmulatorCheatManager {
  Future<void> applyCheats(List<CheatCode> cheats);
  Future<void> clearCheats();
}
