# VCS native plugin API compatibility

`std.vcsasi` recognizes a native x64 DLL as a VCS plugin only when its PE export table contains the exact named export `VCSPLUGIN_Init`. It does not promote arbitrary dependency DLLs to top-level plugins. The original `d3d9.dll` proxy exception remains separate.

The DLL is discovered through the original Mod Loader file/behaviour pipeline. For `VCSPLUGIN` modules, `std.vcsasi` loads each module and calls `VCSPLUGIN_Init` sequentially on one persistent dedicated loader thread, using the default Windows DLL search order and leaving the process current directory unchanged (the game directory), matching the upstream loader's thread and loading sequence. The existing module-path context and import redirects remain active for the plugin and its in-root dependencies. Ordinary native ASI modules retain the original Mod Loader's module-directory loading behavior. Profiles, priorities, and the original module filename behaviour remain owned by the original Mod Loader core.

## Supported public ABI layouts

The public `VCSPLUGIN_Context` layout is defined in `include/modloader/vcs_x64/vcs_plugin_api.hpp` and statically checked for x64 size and offsets.

| API | Initializer type | Result contract |
| --- | --- | --- |
| v2 | `void (__cdecl *)(const VCSPLUGIN_Context*)` | Returning normally means only that the call completed without a caught exception. The ABI has no result value, so the host cannot observe whether the plugin accepted the context or enabled its features. |
| v3 | `int (__cdecl *)(const VCSPLUGIN_Context*)` | `0` means failure; any nonzero result is accepted, matching the upstream loader implementation. Plugins should return the documented success value `1`. |

The upstream README documents `1` for success and `0` for failure; its loader implementation tests the result as a boolean (`if (result)`), so `std.vcsasi` preserves that behavior and accepts any nonzero result. New plugins should still return `1` as documented.

The context contains the actual main executable module handle, its loaded image base and `SizeOfImage`, the FNV-1a 64-bit hash of the executable file on disk, version-resource fields, and Mod Loader plugin counters. The current VCS executable has no version resource, so both version fields are zero. `mods_total` is based on the VCS API DLL candidates discovered by the Mod Loader scan. `mods_loaded` increments when an API v3 initializer returns nonzero, or when an API v2 initializer returns normally without a caught exception; API v2 has no result value, so that count cannot prove that the plugin accepted its context or enabled its features. Because plugins such as the upstream `modlist.dll` retain the context pointer and read counters later, `std.vcsasi` propagates both `mods_loaded` and `mods_total` updates to all retained VCSPLUGIN contexts, including when a later Mod Loader rescan discovers another candidate, while preserving each module's selected API version.

The hash is calculated from the actual executable file returned by `GetModuleFileNameA(GetModuleHandle(nullptr), ...)`, not from a guessed build identifier.

## Selecting the initializer ABI

The PE export name does not encode the initializer's return type. Calling a v2 `void` initializer as if it were the v3 `int` initializer (or the reverse) is not a valid way to detect the ABI.

Selection therefore follows this order:

1. If the DLL exports the optional Molidum extension `VCSPLUGIN_GetApiVersion()` returning `2` or `3`, that value is used.
2. Otherwise, `std.vcsasi` reads the sidecar file `<plugin-dll-path>.vcsplugin.ini`, section `[VCSPLUGIN]`, key `ApiVersion`.
3. Otherwise, the built-in compatibility profile recognizes the official `SkyGfx.dll` from **SkyGfx-VCS 0.10.0** as API v2. That release is built against the upstream API v2 header and validates `ctx->api_version == 2`.
4. If no explicit marker or known profile is present, the documented default is API v3.

The SkyGfx profile avoids requiring a manually created sidecar for the official plugin filename. An explicit sidecar still takes precedence, so a different build can override the built-in profile. For other v2 plugins, place this sidecar next to the DLL. For example, for `OtherPlugin.dll`:

```ini
[VCSPLUGIN]
ApiVersion=2
```

Name the file `OtherPlugin.dll.vcsplugin.ini`. Do not edit the plugin DLL or its source just to change the selected calling convention.

## Lifetime and unload safety

The public VCS plugin API does not define a standard shutdown callback. A plugin may install engine hooks whose targets point into its own code. Consequently, API v2/v3 modules are pinned until game-process exit. The `std.vcsasi` host module is pinned as well, so dependency notifications and path-redirect callbacks cannot point into an unloaded host. Mod removal, profile changes, or a Mod Loader reinstall do not call `FreeLibrary` on these modules and do not initialize them a second time. A restart is required to apply removal or replacement.

Ordinary native ASI modules retain the existing Mod Loader unload/reinstall path. DLLs loaded as dependencies of a plugin remain associated with the owning module's path context and are tracked by the dependency notification mechanism. If the parent ASI is removed while another loaded module still references one of its dependencies, the path context is retained until that dependency unloads; this prevents the still-loaded dependency's IAT redirects from outliving their context.

## Original Mod Loader plugin API on x86

The original Mod Loader plugin callback contract remains in use for legacy x86 plugin DLLs. The x86 worker supplies the original `modloader_t` interface, including `Log`, `vLog`, `Error`, shared-data functions, game paths, and the original plugin lifecycle callbacks. All legacy plugin DLLs attached to one game session share the same x86 worker process; therefore they retain shared-data visibility and ordinary in-process `LoadLibrary` / `GetModuleHandle` / `GetProcAddress` relationships with one another.

The original `has_game_started` and `has_game_loaded` fields are synchronized from the VCS x64 game-state profile. The adapter reports the game as started from the frontend state onward and as loaded only after the playing-game state, the game's not-loaded flag, and player-ped availability agree. State transitions are written to the main `modloader.log` so live-game validation can distinguish menu, loading, and active gameplay.

This preserves the original plugin API within the legacy x86 plugin group. It does not make an x86 plugin able to inspect arbitrary modules or pointers in the separate x64 game process; those dependencies still require a declared host adapter or a native x64 implementation.

The VCS host adapter additionally exposes read-only entity services to explicit legacy x86 adapters through `vcs_bridge/legacy_entity_api.hpp`: paged entity enumeration, entity kind/model-index lookup, position and transform reads. Each call supplies its plugin ID and uses generation-checked opaque entity handles; the x64 side validates the typed request and performs engine reads through the game-thread dispatcher. No x64 object pointers cross the process boundary. This does not add vehicle/physics mutation or make an unadapted classic ASI automatically compatible. The 32-bit worker integration fixture now calls the position API from its adapter load callback and verifies the returned typed values, opaque handle and per-plugin identity against a host-side test service. This proves the legacy adapter-to-host RPC path end to end in the test harness; it is not a live VCS engine read.

## Legacy x86 module adapters

The original plugin API worker can load explicit adapter modules from
`.data/plugins/vcs/legacy-adapters` (or the test-only
`VCSML_LEGACY_ADAPTER_DIR` override). Adapter files may use the `.asi` or
`.dll` extension; their file name is the module name visible to legacy
plugins through the normal `GetModuleHandleA/W` and `GetProcAddress` APIs.

An adapter must export `VCSML_LegacyAdapterInitialize`. The worker calls it
after loading the adapter and passes the worker's `VCSML_LegacyHostAPI`.
Adapter exports can then invoke registered x64 host services using bounded,
explicitly marshalled input and output buffers. Native x64 plugins register
those services through the host registry exposed in `modloader_t::_rsvc`.

This is a compatibility mechanism, not automatic x86-to-x64 binary execution.
An adapter must implement the target module's actual exported semantics; it
must not fabricate success or forward raw process pointers across the
architecture boundary. Adapters are loaded before legacy plugin DLLs and are
unloaded after those plugins shut down.

## x86 boundary

This API integration is native x64 only. It does not make an arbitrary x86 ASI/DLL executable inside the VCS process. The separate x86 bridge still requires its explicit bridge ABI; legacy x86 modules that directly call GTA III/VC/SA engine addresses need a matching x86 runtime adapter or a native x64 port. The bridge worker is a separate 32-bit process and exposes game operations through VCSML bridge ABI v1; it is not a transparent 32-bit loader or an automatic thunk for arbitrary 32-bit pointers, hard-coded engine addresses, or inline hooks. A module must be built for that bridge ABI (or have a plugin-specific adapter) before it can be accepted.

## Compatibility references and credits

- [gtavcs20-plugin-loader](https://github.com/0xcds4r/gtavcs20-plugin-loader) by **cds4r** — public VCS plugin context and API v3 reference. The upstream project declares the MIT License. MolidumLader implements compatibility with the public ABI; it does not bundle the competing loader or its proxy DLL.
- [SkyGfx-VCS](https://github.com/gta191977649/SkyGfx-VCS) by **gta191977649 (Nurupo)** — API v2 compatibility target and reference for the VCS graphics plugin. Its repository does not declare a license; no SkyGfx source code is copied into MolidumLader.

Passing the ABI tests proves the structure and calling conventions of the test fixtures. It does not prove that every third-party plugin supports the current executable build, that its game hooks are valid, or that its in-game features work. Those still require live-game testing with the actual plugin binaries.
