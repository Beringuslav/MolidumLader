# MolidumLader

**MolidumLader preserves the complete original Mod Loader implementation and its mechanisms** — the core, mod discovery, priorities, profiles, configuration, automatic refreshing, plugin lifecycle, behaviour API, and original plugin sources. It extends those mechanisms with target-specific integration for **GTA Vice City Stories 20th Anniversary Edition x64**; it is not a simplified replacement.

The original source and its licensing notices remain preserved in the repository. VCS-specific code is added as adapters and extensions required by the x64 target.

## Project goals

- Preserve the complete original loader mechanisms and plugin sources; do not simplify or silently replace existing behaviour.
- Keep automatic refreshing as the default filesystem update mechanism.
- Extend the loader with native GTA VCS 20th Anniversary Edition x64 runtime and resource support.
- Keep cross-architecture compatibility in an explicit bridge rather than attempting to load incompatible binaries in-process.
- Adapt resource and archive handling to verified VCS behaviour instead of assuming every GTA III/VC/SA engine detail is identical.

## Upstream and licensing

- Original project: https://github.com/thelink2012/modloader
- Original baseline commit: `c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5`
- Original author: **Denilson das Mercês Amorim (LINK/2012)**.
- The original Mod Loader is distributed under the MIT License. Its copyright and permission notice are retained in [LICENSE](LICENSE).

This repository is a fork and an independent community adaptation. New additions and modifications are not authored by the upstream author. Preserve the upstream copyright and license notice when redistributing the original code. Third-party dependencies and separately licensed components remain subject to their own terms.

## Development

The additional runtime integration is experimental and incomplete. The repository contains target profiles, hook helpers, resource handlers, module-loading support, a compatibility bridge, tests, and offline verification tools.

The presence of source code or a passing unit test does not establish compatibility in a live game or with individual third-party modules. Remaining work and known limitations are tracked in the technical notes under [docs](docs/).

The Windows build requires Visual Studio 2022 C++ tools, the Windows SDK, Premake 5, and the dependencies declared by the original project. The automated build and verification workflow is available from the repository's Actions tab.


## VCS 20th Anniversary Edition x64 development track

The `Molidum` branch is focused on **GTA Vice City Stories 20th Anniversary Edition (x64)**. It retains the complete original Mod Loader mechanisms and adds VCS-specific runtime adapters and handlers. The original GTA III/VC/SA plugin sources remain preserved; their presence does not mean those game targets are being separately tested or used as MolidumLader's runtime target.

The VCS work is separated into target-specific components:

- `include/modloader/vcs_x64/` — executable profile, validated hooks, module paths, resource classification, and native menu support.
- `patches/vcs-x64/` — VCS bootstrap and native menu integration applied conditionally to the original core during the x64 build.
- `plugins/vcs/` — native x64 resource-overlay and module-loading plugins.
- `bridge/` and `include/modloader/vcs_bridge/` — explicit IPC bridge for compatible x86 modules; this is not transparent in-process loading of arbitrary 32-bit ASI/DLL files.
- `docs/UPSTREAM_FEATURE_PARITY_AUDIT.md` — source-backed checklist of original Mod Loader features and remaining VCS port gaps.
- `docs/VCS_PLUGIN_API_COMPATIBILITY.md` — native x64 VCS plugin API v2/v3 ABI, context, lifetime, and compatibility details.
- `docs/VCS_X86_BRIDGE_B7_IN_GAME_TEST.md` — B7 in-game validation procedure for the bridge-aware x86 integration fixture.



## Installing the VCS x64 package

The `vcs-modloader-x64-package` CI artifact contains a `game-root/` directory and an English `README.txt` installation guide.

1. Close GTA VCS.
2. Make sure a compatible ASI Loader is installed for the VCS 20th Anniversary Edition x64 executable. The ASI Loader is not included in the MolidumLader package.
3. Copy the **contents** of the package's `game-root/` directory into the actual game directory containing the VCS executable. Do not copy `game-root/` as a nested folder.
4. Merge the packaged `modloader/` directory with any existing one; preserve existing mods and configuration.
5. Keep `modloader.asi` next to the game executable. Put each mod in its own subfolder inside `modloader/`; do not place loose mod files directly in `modloader/` or inside `modloader/.data/`.

The package includes the original Mod Loader core, the VCS x64 resource and module handlers, the explicit MolidumLader x86 bridge worker, and the original x86 Mod Loader plugin worker. The original plugin worker hosts modules built against the original Mod Loader plugin callback ABI in an isolated 32-bit process. The separate bridge worker accepts modules built for the explicit MolidumLader bridge ABI. Neither worker alone gives arbitrary legacy ASIs direct access to VCS x64 engine memory or in-process hooks; those require dedicated VCS x64 adapters. CI success confirms compilation, automated tests, and package checks, not every third-party mod's live-game behaviour.


## VCS plugin compatibility credits

- [gtavcs20-plugin-loader](https://github.com/0xcds4r/gtavcs20-plugin-loader) — **cds4r**. Public VCS plugin API/context reference; upstream project is MIT-licensed.
- [SkyGfx-VCS](https://github.com/gta191977649/SkyGfx-VCS) — **gta191977649 (Nurupo)**. API v2 compatibility target and graphics plugin reference. Its repository does not declare a license; no SkyGfx source code is included here.

The implementation uses the published plugin ABI and does not bundle a second plugin loader or its proxy DLL. See [VCS plugin API compatibility](docs/VCS_PLUGIN_API_COMPATIBILITY.md) for API selection, ABI details, and lifetime rules.

## Contributions

Contributions are welcome. Please keep changes focused, preserve upstream behaviour for the original supported games, and include tests or target-backed evidence for new functionality. Do not silently replace upstream functionality with approximations.
