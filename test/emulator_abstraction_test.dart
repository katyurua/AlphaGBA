import 'package:flutter_test/flutter_test.dart';
import 'package:alphagba/core/emulator/emulator_input.dart';
import 'package:alphagba/core/models/emulator_settings.dart';
import 'package:alphagba/core/models/rom_entry.dart';

void main() {
  test('GbaButton bitmasks match mGBA input order', () {
    expect(GbaButton.a.bitMask, 1 << 0);
    expect(GbaButton.b.bitMask, 1 << 1);
    expect(GbaButton.select.bitMask, 1 << 2);
    expect(GbaButton.start.bitMask, 1 << 3);
    expect(GbaButton.right.bitMask, 1 << 4);
    expect(GbaButton.left.bitMask, 1 << 5);
    expect(GbaButton.up.bitMask, 1 << 6);
    expect(GbaButton.down.bitMask, 1 << 7);
    expect(GbaButton.r.bitMask, 1 << 8);
    expect(GbaButton.l.bitMask, 1 << 9);
  });

  test('EmulatorSettings JSON round-trip', () {
    const s = EmulatorSettings(
      localeCode: 'zh',
      skin: ControllerSkin.flameRed,
      fastForwardSpeed: 10.0,
      audioMuted: true,
    );
    final decoded = EmulatorSettings.fromJson(s.toJson());
    expect(decoded.localeCode, 'zh');
    expect(decoded.skin, ControllerSkin.flameRed);
    expect(decoded.fastForwardSpeed, 10.0);
    expect(decoded.audioMuted, true);
  });

  test('GamePlatform detects GBA/GBC/GB dimensions', () {
    expect(GamePlatform.fromExtension('.gba').nativeWidth, 240);
    expect(GamePlatform.fromExtension('.gbc').nativeWidth, 160);
    expect(GamePlatform.fromExtension('.gb').nativeHeight, 144);
  });
}
