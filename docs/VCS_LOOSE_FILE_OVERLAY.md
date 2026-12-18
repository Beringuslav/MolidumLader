# VCS x64 loose-file and IMG V1 overlay

**std.vcsfs** is the first VCS-specific resource handler built on the original Mod Loader C plugin API. It does not replace the original loader or introduce a separate mod manager.

## Loose-file behavior

- The original `modloader.asi` core validates the loaded VCS 20th Anniversary Edition x64 executable before installing its bootstrap hooks.
- The bootstrap starts the original loader on the first intercepted game file query or Direct3D 9 initialization.
- The original loader scans mods and loads the x64 `std.vcsfs.dll` through its normal plugin lifecycle.
- The plugin redirects exact read-only game-relative paths to the selected mod file through the validated game IAT hooks.
- Write/create requests pass through to the original game path. If opening a mod file fails, the plugin falls back to the original game path.
- The plugin explicitly declines `.asi`, `.dll`, `.cleo`, `.exe`, `.cs`, `.cm`, and `.scm` files; the loose-file fallback does not claim to load binary plugins or script runtimes.
- The original Mod Loader file-buffer API stores path offsets in 8-bit fields. The x64 adaptation skips mod-relative paths that exceed 255 bytes instead of truncating their offsets.

## IMG V1 archive overlays

The VCS executable contains paths for three paired archives:

| Directory | Image | Resource extensions |
|---|---|---|
| `models/gta3.dir` | `models/gta3.img` | `.dff`, `.col` |
| `models/txd.dir` | `models/txd.img` | `.txd` |
| `anim/cuts.dir` | `anim/cuts.img` | `.ifp` (except direct `ped.ifp`) |

When the core installs a streamed resource, the plugin uses an archive-and-filename behavior key so the original Mod Loader's priority and uninstall/reinstall lifecycle select the active resource. On the first request for a known archive pair, it:

1. Reads the base `.dir` file as headerless 32-byte IMG V1 directory entries.
2. Copies the base `.img` to `modloader/.data/cache/vcs-stream/vcsml_<archive>.img`.
3. Appends mod resources on 2048-byte boundaries and updates or adds their directory entries.
4. Writes the matching `vcsml_<archive>.dir` file.
5. Redirects game reads of the original `.dir` and `.img` paths to the generated cache pair.

A whole-archive override must provide both matching `.dir` and `.img` files from the same mod; an incomplete or cross-mod pair is ignored. A complete pair takes precedence over loose resource overlays. The cache is built lazily before the game's first archive open. Once either an explicit pair or a generated cache has been used, subsequent watcher changes are recorded for the next launch; the active archive route is not switched while the game may have it open.

### IMG format limits and evidence

- The current implementation supports only the headerless IMG V1 layout: 32-byte entries, 2048-byte sectors, and filenames shorter than 24 bytes.
- It rejects a `VER2` directory and skips resource files whose sector count exceeds 65,535.
- It validates base entry offsets and sizes against the base `.img` length before building a cache.
- The VCS executable contains the three archive path pairs listed above. The V1 choice is based on the original upstream III/VC directory layout and the supplied V1-only overlay reference. The target game's actual `.dir` files have not yet been inspected, so this format assumption still needs runtime confirmation.
- Changes to an archive after it has been opened require a game restart. Full live streaming refresh is not implemented.

## Original plugin behavior still to port

The upstream `std.stream` plugin has a deeper game-facing backend: it updates the engine's streaming directory/model structures and supports additional resource behaviors. The current VCS implementation materializes merged IMG V1 cache files; it is not yet a complete port of that engine-level backend.

## GTA DAT and DEFAULT DAT merging

The plugin also has a first path-keyed merger for the target's `data/GTA_VCS.DAT` and `data/DEFAULT.DAT`:

- `gta.dat`, `gta_vc.dat`, `gta3.dat`, and `gta_vcs.dat` mod files feed the VCS GTA DAT merger, allowing the original III/VC/SA file naming to target the VCS data file.
- `default.dat` mod files feed the VCS default-data merger.
- Directives are keyed by section and normalized path. The `COLFILE` level number is retained in the directive value, matching the original upstream path-keyed merger.
- Section order follows the original upstream GTA DAT trait order: IMG, CDIMAGE, TEXDICTION, MODELFILE, IDE, COLFILE, MAPZONE, IPL, HIERFILE, SPLASH, EXIT. `EXIT` is retained as a path directive, not treated as an end-of-file marker.
- Mod files are applied in ascending Mod Loader priority and same-priority mod-folder name order, so a later/higher-priority entry replaces an earlier entry with the same section/path key.
- Unknown or malformed directives fail the cache build and leave the original game DAT file in use; the adapter does not silently discard unrecognized lines.
- The merged file is written to `modloader/.data/cache/vcs-data/` and redirected through the same validated file IAT hooks.
- As with IMG caches, changes after the game has opened a merged DAT file require a restart.

This is the generic GTA DAT section merger, not the complete upstream `std.data` trait system. Trait-specific IDE/IPL merging, `handling.cfg`, `carcols.dat`, weapon/ped data, readme integration, and the remaining data-file traits are not yet ported. The actual VCS DAT files were not supplied for direct format inspection, so the merger still needs live-game validation.

## Build and validation status

The original core and x64 `std.vcsfs.dll` compile in GitHub Actions. The package is verified to contain both AMD64 / PE32+ binaries and the original plugin exports.

**No live VCS game session has yet verified the bootstrap, D3D9 watcher callback, loose-file redirection, IMG V1 cache loading, or source-game mod compatibility.** Compilation and static executable validation are not runtime proof.
