# VCS 20th Anniversary Edition x64 port — upstream audit

This repository extends the original LINK/2012 Mod Loader. The upstream implementation remains the source of truth for its mod discovery, profiles, priorities, file installation, plugin lifecycle, behaviours, and GTA III/VC/SA compatibility rules.

Upstream revision audited: `thelink2012/modloader@c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5`.

Target: GTA Vice City Stories 20th Anniversary Edition, AMD64 / PE32+.
ASI entry: Ultimate ASI Loader x64 (`dinput8.dll`); deliverable remains one `modloader.asi`.

## Confirmed upstream mechanisms to preserve

- Core loader and filesystem/profile machinery: `src/core/`.
- Original address translator: `src/translator/translator.cpp` and the GTA III, VC, SA translation tables.
- Original plugin ABI and behaviour lifecycle: `include/modloader/modloader.h`, `include/modloader/modloader.hpp`, `src/core/plugins.cpp`.
- Standard GTA III/VC/SA plugin modules under `src/plugins/vcs/std.*`, including `std.asi`.
- Original mod folder, profile, priority, install/reinstall/uninstall, watcher and configuration semantics.

No replacement manager or parallel loader is part of this port.

## Hard x64 blockers found in upstream

1. `premake5.lua` selects the legacy `v141_xp` toolset and passes `/arch:IA32`.
2. `release.lua` invokes MSBuild with `/p:platform=Win32`.
3. `src/translator/translator.cpp` currently selects only III/VC/SA target tables; it has no VCS target resolver. The `0x00000000u` and `0xffffffffu` map sentinels delimit the original 32-bit source-address domain. They are not, by themselves, proof that the translator cannot store 64-bit target addresses: upstream `memory_pointer_raw` stores its raw value in `uintptr_t`. The VCS port must preserve 32-bit source keys while providing verified 64-bit VCS target values.
4. Existing III/VC/SA translation tables describe source-game addresses and some contain x86-specific code. They are not VCS target mappings.
5. The VC/III emulation code in `src/translator/gta3/vc/10.hpp` and `src/translator/gta3/3/10.hpp` uses MSVC inline x86 assembly (`_asm`, `pushad`, 32-bit register assumptions).
6. The original `std.asi` module contains fixed 32-bit hook addresses and assumes that a compatible in-process module can be loaded. A 32-bit ASI/CLEO binary cannot be loaded as a DLL into the 64-bit VCS process.
7. Plugin code and game-specific behaviours use original game layouts, calling conventions, and addresses. A successful x64 compile alone cannot establish runtime compatibility.

## Additional x64 limitations in the original injector

The original injector's pointer container is pointer-width-aware, but its branch-writing and branch-decoding helpers are not a complete x64 hook layer:

- §GetRelativeOffset§ returns §int§ and computes a displacement that is later narrowed to §int32_t§. It does not check whether the destination is within the signed 32-bit relative range.
- §MakeJMP§ and §MakeCALL§ always write the five-byte §E9 rel32§ / §E8 rel32§ form. They do not allocate a nearby trampoline or provide a far 64-bit absolute jump.
- §GetBranchDestination§ handles §FF 15§ / §FF 25§ as if the pointer operand were an absolute address at §instruction + 2§. In PE32+ code these are commonly RIP-relative indirect branches, so that decoder is not valid for those x64 forms.
- §function_hooker§ is built around the five-byte §scoped_call§ / §MakeCALL§ path. It must not be assumed safe when the ASI module and game code are more than ±2 GiB apart.
- The optional §deps/injector/include/injector/assembly.hpp§ explicitly rejects builds where §_M_IX86§ is not defined. It is an x86-only register-pack / inline-assembly facility.

Therefore, merely changing Premake from Win32 to x64 and widening §uintptr_t§ is insufficient. The VCS port needs a verified x64 branch/detour implementation with range checks and correct RIP-relative decoding, or a separately validated IAT-hook path for APIs such as the VCS executable's §CreateFileA/W§ imports. The original injector files and public APIs should remain available for the original 32-bit game builds; the VCS x64 path should be added conditionally rather than silently changing the legacy behavior.

## Port rules

- Do not alter the original mod folder/profile/configuration semantics to work around engine incompatibility.
- Keep upstream III/VC/SA tables as source-game descriptions; do not reinterpret their 32-bit values as VCS addresses.
- Add VCS target resolution only from verified VCS executable analysis and verified runtime signatures/locations. Do not approve a target build from a candidate fingerprint alone.
- Keep unsupported binary plugin loads fail-closed. A 32-bit plugin must never be passed to `LoadLibrary` in the x64 process.
- Preserve the original plugin API where binary-compatible; where the old ABI embeds 32-bit assumptions, introduce a deliberate compatibility boundary rather than silently changing structure layout.
- Port x86 assembly/hook sites individually to x64 implementations only after the VCS equivalent and calling convention are verified.
- Keep the final product as one `modloader.asi` loaded by Ultimate ASI Loader x64.

## Exact VCS executable evidence

The actual supplied `gta_vcs.exe` has now been analyzed byte-for-byte. See [VCS_20TH_TARGET_ANALYSIS.md](VCS_20TH_TARGET_ANALYSIS.md) and the read-only verifier [verify-vcs-target.py](../tools/verify-vcs-target.py).

Verified identity:

- AMD64 PE32+, preferred image base `0x140000000`.
- `SizeOfImage = 0x2609000`.
- PE timestamp `0x6B2233C4`.
- SHA-256 `e8805d4fbb57817c6f020e9368e079344eae70d9c0323878696f123d7b4f88b7`.
- FNV-1a 64 `0x4C051B2262126954`, matching the previously recorded FastFix2 fingerprint.
- PDB record points to `GTA VC Stories\GTA Vice City Stories_\gta_vcs.pdb`; embedded source paths reference `CPP_NEW` and `vendor\librw`.

The supplied `libmpg123-0.dll` is AMD64 and is directly imported by the executable. The supplied `Mss32.dll` is I386 and is not a direct import of this executable. It must not be assumed to be a VCS x64 dependency.

### SCM functions located in the exact target

The following SCM-related signatures each match exactly once in the executable section, and each match falls inside a bounded .pdata function entry:

| Function label | Unique hit RVA | Function range |
|---|---:|---:|
| Script-space global access | `0x52328F` | `0x523270–0x5232C8` |
| Process one command | `0x522F21` | `0x522E80–0x5231A5` |
| Collect parameters | `0x50DABF` | `0x50DA90–0x50DCBC` |
| Get variable pointer | `0x50E133` | `0x50E100–0x50E3D1` |
| Update compare flag | `0x52470A` | `0x5246E0–0x524851` |
| Start new script | `0x52415E` | `0x524140–0x5241DA` |

The script-space global pointer slot resolves to RVA `0x1925190` in `.data`. It is in the zero-initialized virtual tail of that section, so its live pointer value cannot be read from the file image. Disassembly confirms the script `current_ip` field at `+0x14` and `not_flag` at `+0x210`. This is useful static evidence, not complete validation of the SCM ABI or safe runtime hook behavior.

The longer body signatures are unique. A generic function prologue tested during the earlier experiment matched 33 locations and is not safe as a standalone function selector.

## Initial x64 build blocker and current build path

The first Windows x64 baseline attempt generated a Visual Studio 2022 solution but failed in the original VC translator table:

- `src/translator/gta3/vc/10.hpp` contains MSVC inline x86 assembly in `vcemu_CStreaming__RemoveAllUnusedModels` and `vcemu_CDirectory_FindItem2` (`_asm`, `pushad`, 32-bit registers).
- MSVC's x64 compiler does not support that inline assembly. The first diagnostics are syntax errors at the assembly instructions; subsequent `map` undeclared diagnostics are parser-cascade errors, not independent missing declarations.

That baseline failure identified the boundary: the VCS x64 core must not link the original 32-bit address translator or game-specific x86 exception/menu hooks. The original source and its III/VC/SA translator remain pinned and unchanged for their original 32-bit builds.

The current build path applies a conditional VCS x64 patch to a **temporary CI checkout** of the pinned upstream commit:

- Premake selects VS2022 / x64 and defines `MODLOADER_VCS_X64` only for the original `modloader` core project.
- The VCS target does not link the x86 `addr` translator project.
- The VCS target excludes the original x86-only `exception.cpp` handler and GTA III menu hook sources. The VCS branch supplies no-op menu methods because the GTA III menu hooks are not valid in VCS.
- The original `Loader::Tick` is conditionally adapted to avoid reading the GTA III/VC/SA game-state address. The VCS bootstrap calls the original watcher tick from a verified D3D9 Present callback.
- The original 32-bit source files and default Premake behavior are not rewritten in the repository. The build patch is applied only to the CI submodule working tree.

GitHub Actions has now successfully built the original core as an AMD64 `modloader.asi`. This is a compile result, not a live-game validation result.

## Current VCS x64 integration

The repository now contains the following VCS-specific additions while retaining the original Mod Loader core and plugin lifecycle:

- `include/modloader/vcs_x64/target_profile.hpp` — fail-closed validation of the exact supplied VCS executable. It checks the AMD64 PE identity, entrypoint jump and wrapper, unique SCM signatures, `.pdata` function ranges, the RIP-relative script-space pointer slot, eight verified `KERNEL32.dll` IAT slots, and 22 RTTI-backed entity-family vtables. The bootstrap profile also checks the verified `D3D9.dll!Direct3DCreate9` IAT slot.
- `include/modloader/vcs_x64/iat_hook.hpp` — an atomic IAT/vtable pointer patch and restore primitive. Restoration uses compare-exchange so it does not overwrite a later hook installed by another component.
- `include/modloader/vcs_x64/entity_vtables.hpp` — RTTI-verified entity-family vtable validation, class-family vptr checks, raw virtual slot indices, and generic x64 virtual dispatch. Only one destructor-related behavior has been identified so far; other method names remain unassigned.
- `patches/vcs-x64/vcs_bootstrap.cpp` / `.hpp` — temporary file-query bootstrap hooks plus a persistent Direct3DCreate9 hook. On the first file query or D3D9 initialization, the bootstrap removes its temporary file hooks and calls the original `Loader::Startup`. The original plugin lifecycle then loads the x64 resource plugin. The Direct3D9 CreateDevice/Present vtable hooks call the original loader's watcher tick on the render/game thread.
- `plugins/vcs/std.vcsfs/vcsfs.cpp` — an x64 plugin using the original Mod Loader C plugin API. It registers exact loose-file replacements, DFF/COL/TXD and non-ped IFP resources, and GTA DAT-family mod files through the original GetBehaviour/InstallFile/ReinstallFile/UninstallFile callbacks. It builds read-only IMG V1 cache pairs for the three known VCS archives and path-keyed merged cache files for `GTA_VCS.DAT` / `DEFAULT.DAT`, then redirects their opens through the validated file IAT hooks.
- `tools/prepare-upstream-x64.ps1` — reproducible CI-time patch and x64 build of the pinned upstream core.
- `tools/verify-vcs-target.py` — read-only offline verifier for the exact target executable.
- `.github/workflows/vcs-x64-profile-compile.yml` — compiles the helper headers, builds the x64 loose-file plugin, builds the original core as x64, and packages the output.

The original core build and the x64 plugin both compile successfully in GitHub Actions. The successful package artifact was downloaded and inspected; it contains:

- `modloader.asi` (PE32+ AMD64 DLL/ASI)
- `modloader/.data/plugins/vcs/std.vcsfs.dll` (PE32+ AMD64 plugin)

The artifact upload explicitly includes the hidden `.data` directory. Both binaries were confirmed x64, and the plugin has no external C++ runtime DLL dependency.

The plugin uses priority 100 as a fallback handler, leaving lower-numbered specialized original plugins first in the order. The core remains responsible for profiles, priorities, and file install/uninstall lifecycle.

### Original plugins that still need a VCS backend

The pinned upstream already contains the behaviors that should be ported rather than replaced:

- `std.stream` registers IMG and streamed resource types such as DFF, TXD, COL, IPL, DAT, IFP, RRR, and SCM. Its `CAbstractStreaming` backend updates the game's streaming directory/model structures, handles IMG entries, and processes refreshes. The generic file classification and install/reinstall/uninstall behavior are useful, but the backend uses GTA III/VC/SA structures, fixed addresses, and x86 assembly hooks.
- `std.data` contains the original data-merger framework and traits for GTA data files, IDE/IPL and related formats. Its merge/store behavior is reusable, but its game-facing `OpenFileDetour` and model-info hooks use fixed 32-bit addresses.
- `std.asi` contains the legacy in-process ASI/plugin-loading behavior. A 32-bit copy cannot be loaded into VCS x64, so it must not be silently reused.

The current `std.vcsfs` plugin is the first VCS x64 adaptation of three original Mod Loader behaviors: exact loose-file replacement, a cache-based IMG V1 resource overlay, and the GTA DAT-family path-keyed merger. It does not yet port the full `std.stream` engine-level streaming backend or the complete `std.data` trait system. The IMG adapter uses the original VC-compatible 32-byte entry layout (32-bit sector offset, 16-bit sector size, 16-bit compressed-size field, 24-byte filename), but the target's actual `.dir` files have not yet been inspected. The GTA DAT merger uses the original upstream section ordering and key semantics; unknown or malformed lines cause a safe fallback to the original data file.

### Runtime scope still missing

- Live-game verification of loose-file, IMG V1, and GTA DAT cache redirection.
- IMG V2/VER2, V1A, and archive pairs outside the three known VCS paths.
- The remaining original `std.stream` behaviors: binary IPL, RRR, SCM, node data, engine-level streaming registration, and live refresh.
- The remaining original `std.data` traits: IDE/IPL record merging, `handling.cfg`, `carcols.dat`, weapon/ped data, and other data-file formats.
- Wildcard directory enumeration and merged directory listings.
- The original in-game F1 menu. The current x64 build disables the legacy GTA III/VC/SA menu hooks.
- VCS mappings for `has_game_started` and `has_game_loaded`; both remain false in the current x64 tick path, so plugins depending on those flags are not compatible yet.
- Arbitrary 32-bit ASI/CLEO/plugin DLLs and CLEO/SCM script runtimes, source-game engine addresses, object layouts, or binary plugin APIs.
- Automatic conversion of resources whose formats or semantics differ in VCS.

A 32-bit plugin DLL cannot be loaded into the 64-bit VCS process. Binary plugin compatibility therefore requires individually ported x64 implementations or a deliberate compatibility design; the current port does not claim that arbitrary binary plugins work.

The x64 build and static target checks are successful. **No live VCS game session has yet verified the bootstrap, D3D9 watcher callback, loose-file redirection, IMG cache loading, GTA DAT merging, or source-game mod compatibility.** Compilation, target fingerprinting, and file discovery are not runtime proof.

## Work sequence

1. Load the latest package in the exact VCS 20th Anniversary Edition x64 build through Ultimate ASI Loader and inspect the startup log.
2. Validate first-file-query startup and the D3D9 Present watcher callback.
3. Test one loose-file replacement, one DFF/TXD/COL resource through each IMG archive, and a minimal `gta.dat` / `default.dat` merge.
4. Inspect the target's actual `.dir`, `.img`, `GTA_VCS.DAT`, and `DEFAULT.DAT` files to confirm the assumed on-disk formats and supported directives.
5. Port the remaining original `std.stream` and `std.data` behaviors using VCS-verified x64 structures and hooks.
6. Keep incompatible 32-bit binary plugins fail-closed; do not report compatibility until each relevant handler has been ported and tested in VCS.

This document records confirmed source and executable research plus the current compile-tested integration. It does not claim that full runtime compatibility has already been implemented or tested.
