import 'package:flutter/material.dart';

import '../../core/emulator/emulator_engine.dart';
import '../../core/models/rom_entry.dart';
import '../../core/services/cheat_storage_service.dart';
import '../../core/services/library_service.dart';
import '../../core/services/settings_service.dart';
import '../../l10n/app_localizations.dart';
import 'emulator_screen.dart';
import 'settings_screen.dart';
import '../widgets/app_toast.dart';

class LibraryScreen extends StatefulWidget {
  final EmulatorEngine engine;
  final LibraryService libraryService;
  final SettingsService settingsService;
  final CheatStorageService cheatStorageService;

  const LibraryScreen({
    super.key,
    required this.engine,
    required this.libraryService,
    required this.settingsService,
    required this.cheatStorageService,
  });

  @override
  State<LibraryScreen> createState() => _LibraryScreenState();
}

class _LibraryScreenState extends State<LibraryScreen> {
  List<RomEntry> _games = [];
  GamePlatform? _filter;
  String _query = '';
  bool _loading = true;

  @override
  void initState() {
    super.initState();
    _refresh();
  }

  Future<void> _refresh() async {
    final list = await widget.libraryService.loadLibrary();
    for (final g in list) {
      final cover = widget.libraryService.resolveCoverImage(g);
      if (cover != null) {
        await FileImage(cover.file).evict();
      }
    }
    PaintingBinding.instance.imageCache.clear();
    if (mounted) {
      setState(() {
        _games = list;
        _loading = false;
      });
    }
  }

  Future<void> _importRoms() async {
    final l10n = AppLocalizations.of(context)!;
    try {
      final imported = await widget.libraryService.importFromPicker();
      if (!mounted) return;
      if (imported.isNotEmpty) {
        await _refresh();
        if (!mounted) return;
        showAppNotice(context, l10n.romImported(imported.length));
      }
    } catch (_) {
      if (!mounted) return;
      showAppNotice(context, l10n.romImportFailed);
    }
  }

  Future<void> _launchGame(RomEntry entry) async {
    await widget.libraryService.markPlayed(entry.id);
    if (!mounted) return;
    await Navigator.of(context).push(
      MaterialPageRoute<void>(
        builder: (_) => EmulatorScreen(
          rom: entry,
          engine: widget.engine,
          settingsService: widget.settingsService,
          cheatStorageService: widget.cheatStorageService,
        ),
      ),
    );
    await _refresh();
  }

  Future<void> _showGameOptions(RomEntry entry, CoverImageInfo? cover) async {
    final l10n = AppLocalizations.of(context)!;
    await showModalBottomSheet<void>(
      context: context,
      builder: (ctx) => SafeArea(
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            if (cover != null && cover.isManual)
              ListTile(
                leading: const Icon(Icons.auto_awesome_rounded),
                title: Text(l10n.resetAutoCover),
                onTap: () async {
                  Navigator.pop(ctx);
                  await widget.libraryService.clearManualCover(entry);
                  await _refresh();
                  if (!mounted) return;
                  showAppNotice(context, l10n.autoCoverRestored);
                },
              ),
            ListTile(
              leading: Icon(Icons.delete_outline_rounded,
                  color: Theme.of(context).colorScheme.error),
              title: Text(l10n.deleteGame),
              onTap: () async {
                Navigator.pop(ctx);
                await _confirmDelete(entry);
              },
            ),
          ],
        ),
      ),
    );
  }

  Future<void> _confirmDelete(RomEntry entry) async {
    final l10n = AppLocalizations.of(context)!;
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        title: Text(l10n.deleteGame),
        content: Text(l10n.deleteGameConfirm(entry.title)),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(ctx, false),
            child: Text(l10n.cancel),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(ctx, true),
            child: Text(l10n.confirm),
          ),
        ],
      ),
    );
    if (ok == true) {
      await widget.libraryService.removeFromLibrary(entry.id);
      await _refresh();
    }
  }

  @override
  Widget build(BuildContext context) {
    final l10n = AppLocalizations.of(context)!;
    final lastPlayed = _games.where((g) => g.lastPlayedAt != null).firstOrNull;
    final lastCover = lastPlayed != null
        ? widget.libraryService.resolveCoverImage(lastPlayed)
        : null;
    final filtered = _games.where((g) {
      if (_filter != null && g.platform != _filter) return false;
      if (_query.isNotEmpty &&
          !g.title.toLowerCase().contains(_query.toLowerCase())) {
        return false;
      }
      return true;
    }).toList();

    return Scaffold(
      appBar: AppBar(
        title: Row(
          children: [
            Container(
              padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
              decoration: BoxDecoration(
                color: Theme.of(context).colorScheme.primaryContainer,
                borderRadius: BorderRadius.circular(8),
              ),
              child: const Text(
                'AlphaGBA',
                style: TextStyle(fontWeight: FontWeight.w900, fontSize: 16),
              ),
            ),
            const SizedBox(width: 10),
            Text(l10n.libraryTitle),
          ],
        ),
        actions: [
          IconButton(
            icon: const Icon(Icons.settings_rounded),
            tooltip: l10n.settingsTitle,
            onPressed: () {
              Navigator.of(context).push(
                MaterialPageRoute<void>(
                  builder: (_) => SettingsScreen(
                    settingsService: widget.settingsService,
                    engine: widget.engine,
                  ),
                ),
              );
            },
          ),
        ],
      ),
      body: Column(
        children: [
          if (lastPlayed != null && _query.isEmpty && _filter == null)
            Padding(
              padding: const EdgeInsets.fromLTRB(16, 8, 16, 4),
              child: Card(
                color: Theme.of(context).colorScheme.primaryContainer,
                shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(16)),
                child: ListTile(
                  leading: lastCover != null
                      ? ClipRRect(
                          borderRadius: BorderRadius.circular(8),
                          child: Image.file(
                            lastCover.file,
                            key: ValueKey(
                                'hero_${lastPlayed.id}_${lastCover.modifiedMs}'),
                            width: 54,
                            height: 36,
                            fit: BoxFit.cover,
                            filterQuality: FilterQuality.none,
                          ),
                        )
                      : const CircleAvatar(
                          child: Icon(Icons.play_arrow_rounded),
                        ),
                  title: Text(
                    lastPlayed.title,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: const TextStyle(fontWeight: FontWeight.w700),
                  ),
                  subtitle: Text(
                    '${l10n.continuePlaying} · ${lastPlayed.platform.badgeLabel}'
                    '${lastPlayed.gameCode != null ? ' · ${lastPlayed.gameCode}' : ''}',
                  ),
                  trailing: FilledButton(
                    onPressed: () => _launchGame(lastPlayed),
                    child: Text(l10n.playNow),
                  ),
                  onTap: () => _launchGame(lastPlayed),
                ),
              ),
            ),
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 8, 16, 8),
            child: TextField(
              decoration: InputDecoration(
                hintText: l10n.searchHint,
                prefixIcon: const Icon(Icons.search),
                filled: true,
                border: OutlineInputBorder(
                  borderRadius: BorderRadius.circular(14),
                  borderSide: BorderSide.none,
                ),
                contentPadding: const EdgeInsets.symmetric(vertical: 0),
              ),
              onChanged: (v) => setState(() => _query = v),
            ),
          ),
          SingleChildScrollView(
            scrollDirection: Axis.horizontal,
            padding: const EdgeInsets.symmetric(horizontal: 16),
            child: Row(
              children: [
                _FilterChip(
                  label: l10n.filterAll,
                  selected: _filter == null,
                  onSelected: () => setState(() => _filter = null),
                ),
                const SizedBox(width: 8),
                _FilterChip(
                  label: l10n.filterGba,
                  selected: _filter == GamePlatform.gba,
                  onSelected: () => setState(() => _filter = GamePlatform.gba),
                ),
                const SizedBox(width: 8),
                _FilterChip(
                  label: l10n.filterGbc,
                  selected: _filter == GamePlatform.gbc,
                  onSelected: () => setState(() => _filter = GamePlatform.gbc),
                ),
                const SizedBox(width: 8),
                _FilterChip(
                  label: l10n.filterGb,
                  selected: _filter == GamePlatform.gb,
                  onSelected: () => setState(() => _filter = GamePlatform.gb),
                ),
              ],
            ),
          ),
          const SizedBox(height: 8),
          Expanded(
            child: _loading
                ? const Center(child: CircularProgressIndicator())
                : filtered.isEmpty
                    ? Center(
                        child: Padding(
                          padding: const EdgeInsets.all(32),
                          child: Column(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              Icon(
                                Icons.videogame_asset_outlined,
                                size: 64,
                                color: Theme.of(context).colorScheme.outline,
                              ),
                              const SizedBox(height: 16),
                              Text(
                                l10n.noGamesTitle,
                                style: Theme.of(context).textTheme.titleLarge,
                              ),
                              const SizedBox(height: 8),
                              Text(
                                l10n.noGamesSubtitle,
                                textAlign: TextAlign.center,
                                style: Theme.of(context)
                                    .textTheme
                                    .bodyMedium
                                    ?.copyWith(
                                      color: Theme.of(context)
                                          .colorScheme
                                          .onSurfaceVariant,
                                    ),
                              ),
                            ],
                          ),
                        ),
                      )
                    : GridView.builder(
                        padding: const EdgeInsets.all(16),
                        gridDelegate:
                            const SliverGridDelegateWithMaxCrossAxisExtent(
                          maxCrossAxisExtent: 200,
                          mainAxisSpacing: 12,
                          crossAxisSpacing: 12,
                          childAspectRatio: 0.92,
                        ),
                        itemCount: filtered.length,
                        itemBuilder: (context, idx) {
                          final game = filtered[idx];
                          final cover =
                              widget.libraryService.resolveCoverImage(game);
                          return _GameCard(
                            game: game,
                            cover: cover,
                            onTap: () => _launchGame(game),
                            onLongPress: () => _showGameOptions(game, cover),
                          );
                        },
                      ),
          ),
        ],
      ),
      floatingActionButton: FloatingActionButton.extended(
        onPressed: _importRoms,
        icon: const Icon(Icons.add),
        label: Text(l10n.importRom),
      ),
    );
  }
}

class _FilterChip extends StatelessWidget {
  final String label;
  final bool selected;
  final VoidCallback onSelected;

  const _FilterChip({
    required this.label,
    required this.selected,
    required this.onSelected,
  });

  @override
  Widget build(BuildContext context) {
    return ChoiceChip(
      label: Text(label),
      selected: selected,
      onSelected: (_) => onSelected(),
    );
  }
}

class _GameCard extends StatelessWidget {
  final RomEntry game;
  final CoverImageInfo? cover;
  final VoidCallback onTap;
  final VoidCallback onLongPress;

  const _GameCard({
    required this.game,
    required this.cover,
    required this.onTap,
    required this.onLongPress,
  });

  Color _platformColor(GamePlatform p) {
    switch (p) {
      case GamePlatform.gba:
        return const Color(0xFF4F46E5);
      case GamePlatform.gbc:
        return const Color(0xFF0D9488);
      case GamePlatform.gb:
        return const Color(0xFF65A30D);
    }
  }

  @override
  Widget build(BuildContext context) {
    final badgeColor = _platformColor(game.platform);
    return Card(
      clipBehavior: Clip.antiAlias,
      elevation: 2,
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(16)),
      child: InkWell(
        onTap: onTap,
        onLongPress: onLongPress,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Expanded(
              child: Container(
                decoration: BoxDecoration(
                  gradient: LinearGradient(
                    colors: [
                      badgeColor.withValues(alpha: 0.85),
                      badgeColor.withValues(alpha: 0.45),
                    ],
                    begin: Alignment.topLeft,
                    end: Alignment.bottomRight,
                  ),
                ),
                child: Stack(
                  fit: StackFit.expand,
                  children: [
                    if (cover != null)
                      Image.file(
                        cover!.file,
                        key: ValueKey('${game.id}_${cover!.modifiedMs}'),
                        fit: BoxFit.cover,
                        filterQuality: FilterQuality.none,
                      )
                    else
                      Center(
                        child: Icon(
                          Icons.sports_esports_rounded,
                          size: 48,
                          color: Colors.white.withValues(alpha: 0.85),
                        ),
                      ),
                    if (game.gameCode != null)
                      Positioned(
                        bottom: 8,
                        left: 8,
                        child: Container(
                          padding: const EdgeInsets.symmetric(
                              horizontal: 6, vertical: 2),
                          decoration: BoxDecoration(
                            color: Colors.black.withValues(alpha: 0.55),
                            borderRadius: BorderRadius.circular(6),
                          ),
                          child: Text(
                            game.gameCode!,
                            style: const TextStyle(
                              color: Colors.white,
                              fontSize: 10,
                              fontWeight: FontWeight.w700,
                            ),
                          ),
                        ),
                      ),
                    Positioned(
                      top: 8,
                      right: 8,
                      child: Container(
                        padding: const EdgeInsets.symmetric(
                            horizontal: 8, vertical: 3),
                        decoration: BoxDecoration(
                          color: Colors.black.withValues(alpha: 0.55),
                          borderRadius: BorderRadius.circular(8),
                        ),
                        child: Text(
                          game.platform.badgeLabel,
                          style: const TextStyle(
                            color: Colors.white,
                            fontSize: 11,
                            fontWeight: FontWeight.w800,
                          ),
                        ),
                      ),
                    ),
                  ],
                ),
              ),
            ),
            Padding(
              padding: const EdgeInsets.all(10),
              child: Text(
                game.title,
                maxLines: 2,
                overflow: TextOverflow.ellipsis,
                style: Theme.of(context).textTheme.titleSmall?.copyWith(
                      fontWeight: FontWeight.w700,
                    ),
              ),
            ),
          ],
        ),
      ),
    );
  }
}
