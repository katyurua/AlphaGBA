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
        shellBackground: Color(0xFF47429E),
        bezelColor: Color(0xFF1A1B26),
        dpadColor: Color(0xFF9EA2AF),
        dpadAccent: Color(0xFF6B6F7E),
        aButtonColor: Color(0xFFA7ABB8),
        bButtonColor: Color(0xFFA7ABB8),
        shoulderColor: Color(0xFF838794),
        metaButtonColor: Color(0xFF727684),
        labelColor: Color(0xFFF3F4F6),
      );
    case ControllerSkin.glacier:
      return const SkinPalette(
        shellBackground: Color(0xFF8CA6CC),
        bezelColor: Color(0xFF1C2331),
        dpadColor: Color(0xFFDCE6F4),
        dpadAccent: Color(0xFFA8BBD6),
        aButtonColor: Color(0xFFDCE6F4),
        bButtonColor: Color(0xFFDCE6F4),
        shoulderColor: Color(0xFFBBD0EA),
        metaButtonColor: Color(0xFFA2B5CF),
        labelColor: Color(0xFF162030),
      );
    case ControllerSkin.arcticWhite:
      return const SkinPalette(
        shellBackground: Color(0xFFE5E7EB),
        bezelColor: Color(0xFF1F2937),
        dpadColor: Color(0xFF9CA3AF),
        dpadAccent: Color(0xFF6B7280),
        aButtonColor: Color(0xFF9CA3AF),
        bButtonColor: Color(0xFF9CA3AF),
        shoulderColor: Color(0xFFD1D5DB),
        metaButtonColor: Color(0xFF9CA3AF),
        labelColor: Color(0xFF111827),
      );
    case ControllerSkin.fuchsia:
      return const SkinPalette(
        shellBackground: Color(0xFFD96BA8),
        bezelColor: Color(0xFF231722),
        dpadColor: Color(0xFFF3D2E5),
        dpadAccent: Color(0xFFBD8CA8),
        aButtonColor: Color(0xFFF3D2E5),
        bButtonColor: Color(0xFFF3D2E5),
        shoulderColor: Color(0xFFE7B6D2),
        metaButtonColor: Color(0xFFC98DB0),
        labelColor: Color(0xFF2B1324),
      );
    case ControllerSkin.orangeSpice:
      return const SkinPalette(
        shellBackground: Color(0xFFE6671A),
        bezelColor: Color(0xFF1F1815),
        dpadColor: Color(0xFF9A9FA8),
        dpadAccent: Color(0xFF6B7078),
        aButtonColor: Color(0xFF9A9FA8),
        bButtonColor: Color(0xFF9A9FA8),
        shoulderColor: Color(0xFF80858E),
        metaButtonColor: Color(0xFF70757E),
        labelColor: Color(0xFFF9FAFB),
      );
    case ControllerSkin.charcoal:
      return const SkinPalette(
        shellBackground: Color(0xFF1A1D24),
        bezelColor: Color(0xFF0C0E12),
        dpadColor: Color(0xFF2F3440),
        dpadAccent: Color(0xFF1E222B),
        aButtonColor: Color(0xFF3A7AFE),
        bButtonColor: Color(0xFF2F3440),
        shoulderColor: Color(0xFF262A34),
        metaButtonColor: Color(0xFF2C303B),
        labelColor: Color(0xFFE5E9F2),
      );
    case ControllerSkin.platinumSilver:
      return const SkinPalette(
        shellBackground: Color(0xFFC2C6CC),
        bezelColor: Color(0xFF1A1C20),
        dpadColor: Color(0xFF383C45),
        dpadAccent: Color(0xFF22252B),
        aButtonColor: Color(0xFF383C45),
        bButtonColor: Color(0xFF383C45),
        shoulderColor: Color(0xFF9EA3AB),
        metaButtonColor: Color(0xFF7E838C),
        labelColor: Color(0xFFF3F4F6),
      );
    case ControllerSkin.cobaltBlue:
      return const SkinPalette(
        shellBackground: Color(0xFF1E3A8A),
        bezelColor: Color(0xFF0F172A),
        dpadColor: Color(0xFF334155),
        dpadAccent: Color(0xFF1E293B),
        aButtonColor: Color(0xFF334155),
        bButtonColor: Color(0xFF334155),
        shoulderColor: Color(0xFF475569),
        metaButtonColor: Color(0xFF334155),
        labelColor: Color(0xFFF8FAFC),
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
    case ControllerSkin.onyxBlack:
      return const SkinPalette(
        shellBackground: Color(0xFF111317),
        bezelColor: Color(0xFF060709),
        dpadColor: Color(0xFF272A30),
        dpadAccent: Color(0xFF181A1F),
        aButtonColor: Color(0xFF272A30),
        bButtonColor: Color(0xFF272A30),
        shoulderColor: Color(0xFF2D3138),
        metaButtonColor: Color(0xFF25282E),
        labelColor: Color(0xFFE5E7EB),
      );
    case ControllerSkin.pearlBlue:
      return const SkinPalette(
        shellBackground: Color(0xFF7FAEC7),
        bezelColor: Color(0xFF1A2329),
        dpadColor: Color(0xFF3B464E),
        dpadAccent: Color(0xFF242B30),
        aButtonColor: Color(0xFF3B464E),
        bButtonColor: Color(0xFF3B464E),
        shoulderColor: Color(0xFF608AA1),
        metaButtonColor: Color(0xFF52798F),
        labelColor: Color(0xFFF8FAFC),
      );
    case ControllerSkin.pearlPink:
      return const SkinPalette(
        shellBackground: Color(0xFFEBB6C9),
        bezelColor: Color(0xFF261C20),
        dpadColor: Color(0xFF4A3B42),
        dpadAccent: Color(0xFF2F2429),
        aButtonColor: Color(0xFF4A3B42),
        bButtonColor: Color(0xFF4A3B42),
        shoulderColor: Color(0xFFD497AE),
        metaButtonColor: Color(0xFFC0839A),
        labelColor: Color(0xFFFFF1F5),
      );
    case ControllerSkin.nesClassic:
      return const SkinPalette(
        shellBackground: Color(0xFFD6D3C9),
        bezelColor: Color(0xFF1C1B1A),
        dpadColor: Color(0xFF262523),
        dpadAccent: Color(0xFF141312),
        aButtonColor: Color(0xFFA61B1B),
        bButtonColor: Color(0xFFA61B1B),
        shoulderColor: Color(0xFF8C1C1C),
        metaButtonColor: Color(0xFF4B4945),
        labelColor: Color(0xFFFAF9F5),
      );
    case ControllerSkin.pikachuYellow:
      return const SkinPalette(
        shellBackground: Color(0xFFFACC15),
        bezelColor: Color(0xFF261E14),
        dpadColor: Color(0xFF78350F),
        dpadAccent: Color(0xFF451A03),
        aButtonColor: Color(0xFFDC2626),
        bButtonColor: Color(0xFF2563EB),
        shoulderColor: Color(0xFF92400E),
        metaButtonColor: Color(0xFF78350F),
        labelColor: Color(0xFFFFFBEB),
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
        labelColor: Color(0xFFFAF8F5),
      );
    case ControllerSkin.oledBlack:
      return const SkinPalette(
        shellBackground: Color(0xFF000000),
        bezelColor: Color(0xFF000000),
        dpadColor: Color(0xFF18181B),
        dpadAccent: Color(0xFF27272A),
        aButtonColor: Color(0xFF18181B),
        bButtonColor: Color(0xFF18181B),
        shoulderColor: Color(0xFF141417),
        metaButtonColor: Color(0xFF18181B),
        labelColor: Color(0xFFE4E4E7),
      );
  }
}
