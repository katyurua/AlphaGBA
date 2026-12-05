import 'package:flutter/material.dart';

import '../../l10n/app_localizations.dart';

class AboutScreen extends StatelessWidget {
  const AboutScreen({super.key});

  @override
  Widget build(BuildContext context) {
    final l10n = AppLocalizations.of(context)!;
    final theme = Theme.of(context);
    final scheme = theme.colorScheme;

    return Scaffold(
      appBar: AppBar(title: Text(l10n.aboutTitle)),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          Card(
            elevation: 0,
            color: scheme.surfaceContainerHighest,
            shape:
                RoundedRectangleBorder(borderRadius: BorderRadius.circular(18)),
            child: Padding(
              padding: const EdgeInsets.all(20),
              child: Column(
                children: [
                  Container(
                    width: 64,
                    height: 64,
                    decoration: BoxDecoration(
                      color: scheme.primary,
                      borderRadius: BorderRadius.circular(16),
                    ),
                    alignment: Alignment.center,
                    child: const Icon(
                      Icons.sports_esports_rounded,
                      size: 36,
                      color: Colors.white,
                    ),
                  ),
                  const SizedBox(height: 12),
                  Text(
                    'AlphaGBA',
                    style: theme.textTheme.headlineSmall?.copyWith(
                      fontWeight: FontWeight.w900,
                    ),
                  ),
                  const SizedBox(height: 4),
                  Text(
                    'v0.1.0',
                    style: theme.textTheme.labelMedium?.copyWith(
                      color: scheme.onSurfaceVariant,
                    ),
                  ),
                  const SizedBox(height: 8),
                  Text(
                    l10n.aboutSubtitle,
                    textAlign: TextAlign.center,
                    style: theme.textTheme.bodyMedium?.copyWith(
                      color: scheme.onSurfaceVariant,
                    ),
                  ),
                ],
              ),
            ),
          ),
          const SizedBox(height: 20),
          Text(
            l10n.corePinnedTitle,
            style: theme.textTheme.labelLarge?.copyWith(
              color: scheme.primary,
              fontWeight: FontWeight.w800,
            ),
          ),
          const SizedBox(height: 8),
          Card(
            color: scheme.primaryContainer,
            shape:
                RoundedRectangleBorder(borderRadius: BorderRadius.circular(16)),
            child: Padding(
              padding: const EdgeInsets.all(16),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Row(
                    children: [
                      Icon(Icons.push_pin_rounded,
                          size: 18, color: scheme.onPrimaryContainer),
                      const SizedBox(width: 8),
                      Expanded(
                        child: Text(
                          'mGBA (0.10.3) — Core Emulation Engine',
                          style: theme.textTheme.titleMedium?.copyWith(
                            fontWeight: FontWeight.w800,
                            color: scheme.onPrimaryContainer,
                          ),
                        ),
                      ),
                    ],
                  ),
                  const SizedBox(height: 6),
                  Text(
                    l10n.licenseLabel('Mozilla Public License 2.0 (MPL-2.0)'),
                    style: theme.textTheme.labelMedium?.copyWith(
                      fontWeight: FontWeight.w700,
                      color: scheme.onPrimaryContainer,
                    ),
                  ),
                  const SizedBox(height: 6),
                  Text(
                    'Copyright © 2013–2026 Jeffrey Pfau & mGBA Contributors.\n'
                    'Powers GBA, GBC, and GB CPU/PPU/APU emulation, save states, and cheat execution.',
                    style: theme.textTheme.bodySmall?.copyWith(
                      color: scheme.onPrimaryContainer,
                    ),
                  ),
                ],
              ),
            ),
          ),
          const SizedBox(height: 20),
          Text(
            l10n.otherLicensesTitle,
            style: theme.textTheme.labelLarge?.copyWith(
              color: scheme.primary,
              fontWeight: FontWeight.w800,
            ),
          ),
          const SizedBox(height: 8),
          const _LicenseTile(
            name: 'Flutter & Dart SDK',
            license: 'BSD 3-Clause License',
            description: 'Cross-platform UI framework, Impeller renderer, and dart:ffi.',
          ),
          const _LicenseTile(
            name: 'Android NDK / OpenSL ES',
            license: 'Apache License 2.0',
            description: 'Native C/C++ ANativeWindow zero-copy surface & OpenSL ES audio.',
          ),
          const _LicenseTile(
            name: 'libarchive (3.7.7) & XZ Utils / liblzma (5.4.7)',
            license: 'New BSD License / 0BSD',
            description: 'Native C/C++ multi-format archive extraction (.zip, .7z, .rar).',
          ),
          const _LicenseTile(
            name: 'file_picker / path_provider / shared_preferences / archive / ffi',
            license: 'MIT / BSD 3-Clause',
            description: 'ROM file import, ZIP extraction, settings persistence, and FFI bindings.',
          ),
          const SizedBox(height: 16),
          OutlinedButton.icon(
            icon: const Icon(Icons.article_outlined),
            label: Text(l10n.viewAllLicenses),
            onPressed: () {
              showLicensePage(
                context: context,
                applicationName: 'AlphaGBA',
                applicationVersion: 'v0.1.0',
              );
            },
          ),
        ],
      ),
    );
  }
}

class _LicenseTile extends StatelessWidget {
  final String name;
  final String license;
  final String description;

  const _LicenseTile({
    required this.name,
    required this.license,
    required this.description,
  });

  @override
  Widget build(BuildContext context) {
    return Card(
      margin: const EdgeInsets.only(bottom: 8),
      child: ListTile(
        title: Text(name, style: const TextStyle(fontWeight: FontWeight.w700)),
        subtitle: Text('$license\n$description'),
        isThreeLine: true,
      ),
    );
  }
}
