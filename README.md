# MolidumLader

**MolidumLader** is a community development fork of the original [LINK/2012 Mod Loader](https://github.com/thelink2012/modloader), focused on extending its runtime, resource-loading, and architecture support while preserving the original project as its foundation.

The original source remains in the repository. New functionality is developed as an adaptation of the existing loader—not as a clean-room replacement or a simplified reimplementation.

## Project goals

- Preserve the original loader core, mod discovery, priorities, profiles, configuration, watcher, plugin lifecycle, and behaviour API.
- Keep target-specific extensions isolated from the original supported game targets wherever possible.
- Add native support for additional runtime environments and executable architectures.
- Keep cross-architecture compatibility in a separate, explicit bridge rather than attempting to load incompatible binaries in-process.
- Follow the original loader's resource and archive behaviour instead of introducing unsupported assumptions.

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

The `Molidum` branch contains an experimental adaptation for **GTA Vice City Stories 20th Anniversary Edition (x64)**. It is developed on top of the original Mod Loader core at the pinned baseline above; the original loader remains in the repository and is not replaced by a standalone imitation.

The VCS work is separated into target-specific components:

- `include/modloader/vcs_x64/` — executable profile, validated hooks, module paths, resource classification, and native menu support.
- `patches/vcs-x64/` — VCS bootstrap and native menu integration applied conditionally to the original core during the x64 build.
- `plugins/vcs/` — native x64 resource-overlay and module-loading plugins.
- `bridge/` and `include/modloader/vcs_bridge/` — explicit IPC bridge for compatible x86 modules; this is not transparent in-process loading of arbitrary 32-bit ASI/DLL files.
- `docs/UPSTREAM_FEATURE_PARITY_AUDIT.md` — source-backed checklist of original Mod Loader features and remaining VCS port gaps.
- `docs/VCS_PLUGIN_API_COMPATIBILITY.md` — native x64 VCS plugin API v2/v3 ABI, context, lifetime, and compatibility details.
- `docs/VCS_X86_BRIDGE_B7_IN_GAME_TEST.md` — B7 in-game validation procedure for the bridge-aware x86 integration fixture.



## VCS plugin compatibility credits

- [gtavcs20-plugin-loader](https://github.com/0xcds4r/gtavcs20-plugin-loader) — **cds4r**. Public VCS plugin API/context reference; upstream project is MIT-licensed.
- [SkyGfx-VCS](https://github.com/gta191977649/SkyGfx-VCS) — **gta191977649 (Nurupo)**. API v2 compatibility target and graphics plugin reference. Its repository does not declare a license; no SkyGfx source code is included here.

The implementation uses the published plugin ABI and does not bundle a second plugin loader or its proxy DLL. See [VCS plugin API compatibility](docs/VCS_PLUGIN_API_COMPATIBILITY.md) for API selection, ABI details, and lifetime rules.

## Contributions

Contributions are welcome. Please keep changes focused, preserve upstream behaviour for the original supported games, and include tests or target-backed evidence for new functionality. Do not silently replace upstream functionality with approximations.
