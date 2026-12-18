# MolidumLader

**MolidumLader** is a community development fork of the original [LINK/2012 Mod Loader](https://github.com/thelink2012/modloader), with an ongoing port for **GTA Vice City Stories 20th Anniversary Edition (x64)**.

The original Mod Loader source remains at the repository root and is the foundation of this project. VCS-specific code is being integrated into that codebase; this project is not a clean-room replacement or a simplified reimplementation.

## Project goals

- Preserve the original Mod Loader core, mod discovery, priorities, profiles, configuration, watcher, plugin lifecycle, and behaviour API.
- Adapt the loader to the 64-bit VCS executable using verified x64-specific hooks and native VCS structures.
- Keep VCS-specific changes isolated from the original GTA III / Vice City / San Andreas targets wherever possible.
- Support native x64 VCS modules and provide a separate, explicit IPC bridge for compatible x86 modules. The bridge is not an in-process emulator for arbitrary 32-bit ASI plugins.
- Follow the original Mod Loader's resource and archive behaviour instead of inventing extension-to-archive rules.

## Upstream and licensing

- Original project: https://github.com/thelink2012/modloader
- Original baseline commit: `c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5`
- Original author: **Denilson das Mercês Amorim (LINK/2012)**.
- The original Mod Loader is distributed under the MIT License. Its copyright and permission notice are retained in [LICENSE](LICENSE).

This repository is a fork and an independent community adaptation. VCS-specific additions and modifications are not authored by the upstream author. Preserve the upstream copyright and license notice when redistributing the original code. Third-party dependencies and separately licensed components remain subject to their own terms.

## VCS x64 implementation

The VCS port is experimental and incomplete. The repository currently contains:

- VCS executable target profiles and validation helpers.
- x64 IAT and inline-hook support.
- VCS native menu research, layout and table-redirection components.
- A VCS bootstrap and menu implementation.
- A native x64 ASI/DLL module plugin.
- A separate x86 bridge worker and its versioned IPC contract.
- VCS file-overlay/resource-handler work, including tests and reverse-engineering notes.
- Offline target and package verification tools.

The presence of source code or a passing unit test does not establish in-game compatibility. Live-game behaviour, resource/archive semantics, native menu rendering, and compatibility with individual mods still require verification. The port must not be described as feature-complete relative to upstream until the remaining items in the [upstream feature-parity audit](docs/UPSTREAM_FEATURE_PARITY_AUDIT.md) are implemented and tested.

## Build

The VCS x64 build workflow is in [`.github/workflows/vcs-x64-profile-compile.yml`](.github/workflows/vcs-x64-profile-compile.yml).

The build preparation script applies the VCS-specific changes to a temporary working tree based on the original source revision and builds the original Mod Loader core for x64:

```powershell
./tools/prepare-upstream-x64.ps1
```

The expected output directory is `build/vcs-x64`. The build requires a Windows environment with Visual Studio 2022 C++ tools, the Windows SDK, Premake 5, and the dependencies declared by the original project.

## Documentation

- [Installation notes](docs/INSTALLATION.md)
- [VCS target analysis](docs/VCS_20TH_TARGET_ANALYSIS.md)
- [Upstream feature-parity audit](docs/UPSTREAM_FEATURE_PARITY_AUDIT.md)
- [VCS x64 upstream audit](docs/VCS_X64_UPSTREAM_AUDIT.md)
- [VCS resource overlay notes](docs/VCS_LOOSE_FILE_OVERLAY.md)
- [Native VCS menu reverse engineering](docs/VCS_MENU_REVERSE_ENGINEERING.md)
- [Native module path translation](docs/VCS_X64_MODULE_PATHS.md)
- [x86 bridge ABI](docs/VCS_X86_BRIDGE_ABI.md)

## Contributions

Contributions are welcome. Please keep changes focused, preserve upstream behaviour for the original supported games, and include tests or target-backed evidence for VCS-specific changes. Do not silently replace upstream functionality with approximations.
