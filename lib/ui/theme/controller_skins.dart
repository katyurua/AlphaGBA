import 'package:flutter/material.dart';

import '../../core/models/emulator_settings.dart';

class SkinPalette {
  final Color shellBackground;
  final Color bezelColor;
  final Color dpadColor;
  final Color dpadAccent;
  final Color aButtonColor;
  final Color bButtonColor;
  final Color shoulderColor;
  final Color metaButtonColor;
  final Color labelColor;

  const SkinPalette({
    required this.shellBackground,
    required this.bezelColor,
    required this.dpadColor,
    required this.dpadAccent,
    required this.aButtonColor,
    required this.bButtonColor,
    required this.shoulderColor,
    required this.metaButtonColor,
    required this.labelColor,
  });
}

SkinPalette getSkinPalette(ControllerSkin skin) {
  switch (skin) {
    case ControllerSkin.classicIndigo:
      return const SkinPalette(
        shellBackground: Color(0xFF393688),
        bezelColor: Color(0xFF1A1B26),
        dpadColor: Color(0xFF8E929E),
        dpadAccent: Color(0xFF6B6F7A),
        aButtonColor: Color(0xFF9EA2AE),
        bButtonColor: Color(0xFF9EA2AE),
        shoulderColor: Color(0xFF7D818D),
        metaButtonColor: Color(0xFF6F7380),
        labelColor: Color(0xFFEAECEF),
      );
    case ControllerSkin.glacier:
      return const SkinPalette(
        shellBackground: Color(0xFF8BA4C7),
        bezelColor: Color(0xFF1C2331),
        dpadColor: Color(0xFFD5E1F2),
        dpadAccent: Color(0xFFAABBD4),
        aButtonColor: Color(0xFFD5E1F2),
        bButtonColor: Color(0xFFD5E1F2),
        shoulderColor: Color(0xFFB8C9E0),
        metaButtonColor: Color(0xFFA2B5CF),
        labelColor: Color(0xFF162030),
      );
    case ControllerSkin.flameRed:
      return const SkinPalette(
        shellBackground: Color(0xFFB71C1C),
        bezelColor: Color(0xFF1A1414),
        dpadColor: Color(0xFF2B2B2B),
        dpadAccent: Color(0xFF171717),
        aButtonColor: Color(0xFF2B2B2B),
        bButtonColor: Color(0xFF2B2B2B),
        shoulderColor: Color(0xFF383838),
        metaButtonColor: Color(0xFF424242),
        labelColor: Color(0xFFF5F5F5),
      );
    case ControllerSkin.charcoal:
      return const SkinPalette(
        shellBackground: Color(0xFF17191E),
        bezelColor: Color(0xFF0D0E12),
        dpadColor: Color(0xFF2D313B),
        dpadAccent: Color(0xFF1E2129),
        aButtonColor: Color(0xFF3A7AFE),
        bButtonColor: Color(0xFF2D313B),
        shoulderColor: Color(0xFF252830),
        metaButtonColor: Color(0xFF2B2E38),
        labelColor: Color(0xFFE2E6F0),
      );
    case ControllerSkin.retroDmg:
      return const SkinPalette(
        shellBackground: Color(0xFFC8C5B8),
        bezelColor: Color(0xFF4F5540),
        dpadColor: Color(0xFF2C2B29),
        dpadAccent: Color(0xFF1D1C1A),
        aButtonColor: Color(0xFF8F2250),
        bButtonColor: Color(0xFF8F2250),
        shoulderColor: Color(0xFF9C988B),
        metaButtonColor: Color(0xFF7B776B),
        labelColor: Color(0xFF252320),
      );
  }
}
