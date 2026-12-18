# Original Mod Loader feature parity audit for VCS x64

Audit baseline: upstream submodule commit `c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5` (LINK/2012 Mod Loader, branch master). This document records source-backed responsibilities that the VCS port must preserve. It is not a claim that the VCS port already implements them.

## Non-negotiable integration rule

The upstream Mod Loader core remains the loader and manager. VCS support must be implemented as architecture-aware adaptations of the existing core and its plugin contracts. Do not replace the manager, bypass plugin priorities/behaviours, or create a parallel mod database. Keep the original discovery, profiles, configuration, install/reinstall/uninstall, watcher, plugin lifecycle, and menu paths.

## Original plugin lifecycle

Source: `src/core/plugins.cpp`.

- Read `plugins.ini` and apply per-plugin priorities.
- Discover DLL plugins recursively under the plugin directory.
- Validate `GetLoaderVersion`, retrieve `GetPluginData`, reject priority zero, call startup/shutdown, sort plugins by priority, and rebuild extension dispatch.
- Dispatch behaviour discovery and install/reinstall/uninstall/update through the registered plugin API.
- Preserve the original plugin API and its lifecycle. VCS-specific plugins are extensions of this lifecycle, not replacements.

## Original `std.asi` responsibilities

Sources: `src/plugins/gta3/std.asi/asi.cpp`, `ModuleInfo.cpp`, `asi.h`, and `args_translator/*`.

- Handles `.asi`, `.dll`, `.cleo`, `.cm`, `.cs`, `.cs3`, `.cs4`, and `.cs5` behaviours.
- Loads modules from their mod folders, tracks their module handles, handles duplicate module detection, and unloads/restores import hooks on removal.
- Special-cases the main executable, D3D9 modules, CLEO, and selected known incompatible binaries.
- Detects already-loaded CLEO modules and CLEO versions; tracks script files.
- Uses DLL-load notifications so imports can be patched early enough for module initialization, with a legacy fallback.
- Patches each module's PE import table. This is not a simple global current-directory change: the translator identifies the calling module and translates supported API path arguments into that module's mod-folder path.
- Translator coverage includes ANSI and Unicode Win32 file/directory APIs, file enumeration, module filename and library loading, profile/INI APIs, and file attributes. There are also targeted CLEO and third-party compatibility hacks.
- Module folder and translation folder are not always identical: modules under `scripts`, `plugins`, or `mss` use the parent folder for path translation.

### VCS x64 status

The current `std.vcsasi.dll` is a VCS-specific module handler using the original plugin lifecycle. It loads native AMD64 modules, routes x86 modules to the separate worker, detects duplicate filenames, and now partially ports the original module path translator. The current IAT path set covers Win32 file/directory/attributes/LoadLibrary and profile APIs, common CRT file/rename/remove APIs, selected D3DX and D3DCompiler shader/resource APIs, and BASS file APIs. It preserves the `scripts`, `plugins`, and `mss` translation-directory rule and uses a scoped module working directory during load. Exact coverage and limitations are documented in [VCS_X64_MODULE_PATHS.md](VCS_X64_MODULE_PATHS.md).

The `LdrRegisterDllNotification` callback mirrors upstream's early import-patching strategy, but Microsoft documents that this callback runs before dynamic linking, may change or be removed, and is unsafe for calling functions in other modules. The VCS port therefore reapplies the IAT hooks after `LoadLibrary`; relative `DllMain` paths rely on the scoped module working directory. Absolute-path redirection during `DllMain` is not guaranteed. This path remains experimental and requires target-OS testing.

The original translator is still incomplete: general module-filename emulation, delay-load/dynamically resolved APIs, additional CRT and third-party translators, and CLEO/script runtime remain outstanding. The narrow upstream Ryosuke `GetModuleFileName(NULL)` compatibility workaround for `shell.asi` and `Render.asi` is now ported; this does not imply the remaining module-filename or CLEO behaviours are complete. Basic module-local wildcard enumeration through `FindFirstFileA/W` and `FindFirstFileExA/W` has been ported. Importantly, the pinned upstream `std.asi` source does **not** implement a merged enumeration of mod-folder and game-root directory results: it translates the `FindFirstFile` search pattern to the selected module's translation directory when that path exists, and otherwise leaves the original lookup in place. Upstream also registers `FindNextFileA/W` and `FindClose` translators for its CLEO compatibility path; these are not evidence of a two-directory merge. Native loading and partial path translation are not equivalent to full original `std.asi`.

## Original `std.stream` responsibilities

Sources: `src/plugins/gta3/std.stream/main.cpp`, `backend.cpp`, `directory.cpp`, `streaming.cpp`, `data.cpp`, and `refresh.cpp`.

The pinned upstream source is explicit about the contract:

- `main.cpp` registers the original extension set: `img`, `dff`, `txd`, `col`, `ipl`, `dat`, `ifp`, `rrr`, and `scm`. Its resource-type resolver applies game-specific conditions (for example, `ipl`, `dat`, `rrr`, and `scm` are enabled by the upstream SA branch); this list must not be copied as an unconditional VCS capability claim.
- An `.img` file is itself a first-class behaviour. The plugin registers it through `AddImgFile` / `RemImgFile`, allowing the streaming backend to consider the actual archive file.
- A resource can be supplied in the ordinary Mod Loader layout or inside a directory whose name has an `.img` extension. The parent-directory rule is part of upstream discovery; it does not mean that every resource extension maps to one globally hard-coded archive name.
- `streaming.cpp` and `directory.cpp` read the game's actual CD directory records, retain the archive/image ID, filename hash, offset, block count and resource type, and register stock entries against the game's streaming model IDs.
- Imported resources are registered through an abstract CD directory and the game's directory/streaming interfaces. The backend manages model indices, stream information, buffer sizing, fallback to stock resources, active file handles, refresh and uninstall.
- `data.cpp` additionally detours non-streamed resources referenced by data files. Upstream's documented responsibilities include detouring `IMG/CDIMAGE`, `COLFILE`, `TEXDICTION`, `MODELFILE`, and `HIERFILE` directives, as well as the special `ped.ifp` override.
- The upstream source does **not** contain a static rule saying `.dff/.col -> gta3.img`, `.txd -> txd.img`, or `.ifp -> cuts.img`. Archive identity comes from the game's real directory/streaming registration, not from those extension guesses.

### VCS x64 status

Detailed source-backed engineering sequence, VCS evidence requirements, and acceptance criteria are recorded in [VCS native streaming port plan](VCS_NATIVE_STREAMING_PORT_PLAN.md).

The current `std.vcsfs.dll` remains a partial filesystem/cache adapter, not the native streaming backend. The resource router still derives archive identity only for the currently enumerated VCS archive-pair cache path; it does not implement upstream abstract streaming. A new `stream_resource_classification.hpp` helper now records the common upstream resource classes (`img`, `dff`, `txd`, `col`, `ifp`) and the dedicated `ped.ifp` case, with tests for root-level and arbitrary-folder loose resources such as `xyz\\car.dff`. This is classification groundwork only: it is not yet connected to a VCS native streaming importer, model-index registry, abstract CD directory, refresh queue, or live resource loading. Game-specific `ipl`, `dat`, `rrr`, and `scm` behaviours remain deliberately disabled until their VCS semantics are verified. The current VCS archive-pair cache list is limited to `gta3`, `mainla`, `mall`, `beach`, and `cuts`. Separate static-string analysis of the target executable also found `MODELS/TXD.DIR` and `MODELS/TXD.IMG`, but that pair is not present in the plugin's `kArchiveSpecs` and has not been verified from actual on-disk files. Do not silently claim TXD archive support or add the pair until its files and format are inspected. The generated archive cache still assumes a headerless, 32-byte IMG V1 directory format that has not been validated against all VCS archive directories, and it does not replace the original native streaming registration / refresh backend.

The VCS game data supplied for this project names `MODELS\\BEACH.IMG`, `MODELS\\MAINLA.IMG`, and `MODELS\\MALL.IMG` through `gta_vcs.dat`; the installed game archive set reported during development also includes `gta3.dir/.img`, `mainla.dir/.img`, `mall.dir/.img`, `beach.dir/.img`, and `anim\\cuts.dir/.img`. These names identify real candidate archive pairs, but they do not prove which archive owns an arbitrary resource filename or establish the directory binary format.

Porting rule: retain every upstream resource behaviour and special case, but resolve VCS archive identity through validated VCS CD-directory/streaming metadata. Do not delete an upstream feature, invent a replacement archive name, or route all files of one extension to a guessed archive. Until the VCS directory format and native streaming registration are validated, keep the current cache adapter explicitly experimental and do not claim full `std.stream` parity.

## Original `std.data` responsibilities

Sources: `src/plugins/gta3/std.data/main.cpp`, `data.hpp`, `data_traits.hpp`, `cache.hpp`, `vfs.hpp`, and `data_traits/*.cpp`.

- Registers data-file behaviours and merges files using trait-specific parsers, keys, sections, and conflict rules.
- Supports IDE and IPL/ZON merging as special path-keyed behaviours, binary IPL exclusion, decision data, readme parsing/caching, lazy GTA DAT handling, and refresh/reinstall policies.
- Trait implementations cover (among others) GTA DAT, animation groups, AR stats, carcols, carmods, chase, clothes, cull zones, decisions, fist fighting, flight, fonts, furniture, handling, IDE, IPL, melee, object, particle, ped, pedstats, plants, popcycle, procobj, roadblox, shopping, spath, statdisp, stream.ini, surface, surface audio/info, timecyc, tracks, train, water, waterpro, weapon, and xxxgrp data.
- Several mergers perform structured record-level merges; they are not equivalent to concatenating text or merging only GTA DAT directives.

### VCS x64 status

The current VCS data path merges selected GTA DAT section directives and DEFAULT.DAT entries. It does not yet port the trait-specific IDE/IPL or the other structured data mergers/readme system. This is a known feature gap, not full `std.data` parity.

## Menu and user-facing manager

Source family: `src/core/extras/gta3/menu.cpp`, `menu.hpp`, and `MenuExtender/*`.

The original in-game manager/menu is part of the user-facing Mod Loader experience and must be retained in the VCS port, with VCS-specific menu integration rather than disabling it. The VCS integration exposes the manager from the native VCS main menu and pause menu, both targeting the same manager instance with source-menu-aware return handling. F1 is intentionally not part of this port. VCS owns menu navigation/input and page structures; the original manager remains responsible for mod data, settings, descriptions, priorities, and lifecycle. Remaining UI parity gaps must be tracked separately from the intentionally omitted F1 shortcut.

## x86-to-x64 compatibility boundary

A PE32 x86 DLL cannot be loaded into the PE32+ VCS process. The current x86 worker is an explicit bridge ABI, not a transparent loader for arbitrary legacy ASIs. A worker process and IPC do not by themselves reproduce in-process hooks, memory patching, game-function calls, render-thread callbacks, or Direct3D interfaces.

The bridge can host bridge-aware x86 modules that use its exported services. Broad compatibility for legacy engine-hook mods (graphics, shaders, widescreen/aspect ratio, physics, etc.) requires x64-side VCS adapters for the relevant engine/render APIs and per-mod compatibility work. Do not claim those mods work merely because the x86 worker starts.

## Implementation order

1. Preserve and validate the upstream core/plugin lifecycle on VCS x64, including manager/menu integration.
2. Port original `std.asi` behaviour in architecture-aware form: native x64 module handling, safe x64 PE import-table translation, lifecycle restoration, then CLEO/script functionality where a VCS runtime exists.
3. Port the original `std.stream` engine-facing streaming backend to VCS structures and validated VCS hooks; retain current IMG cache only as a tested compatibility path, not as a substitute.
4. Port `std.data` trait-by-trait, starting with VCS-relevant data formats and preserving the upstream parser/merge semantics.
5. Expand the x86 bridge with documented host services and VCS x64 adapters; test real representative legacy mods individually. Keep unsupported arbitrary x86 hooks explicitly unsupported until an adapter exists.
6. Run CI tests and then live VCS runtime tests. A successful compile or IPC smoke test is not a live-game compatibility result.

## Current truth

The VCS port is an experimental integration. GitHub Actions run [#12](https://github.com/Beringuslav/MolidumLader/actions/runs/50352687030) successfully compiled the original Mod Loader core in the VCS x64 profile, built the VCS plugins and x86 bridge worker, passed the automated IPC/hook/path/menu/module/overlay tests, and packaged the artifacts. See [VCS x64 CI validation](VCS_X64_CI_VALIDATION.md) for the run SHA, artifact sizes and digests, and explicit limits of that evidence.

This successful CI run is not a live VCS session and does not establish feature parity. The port is not yet feature-complete relative to original Mod Loader; native VCS streaming registration, full `std.data` trait merging, remaining `std.asi` translator/runtime work, and live-game menu/module validation remain outstanding. This audit is the baseline for closing those gaps without replacing the original loader.
