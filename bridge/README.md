# VCS x86 bridge ABI

The x86 bridge is an explicit host-service interface for 32-bit modules running beside the 64-bit VCS process. It is **not** a transparent loader for arbitrary legacy x86 ASI/DLL plugins.

## Module contract

A bridge-aware x86 DLL must export all three functions using the `__cdecl` calling convention:

- `VCSML_BridgeInitialize(const VCSML_BridgeHostAPI* host)`
- `VCSML_BridgeTick(void)`
- `VCSML_BridgeShutdown(void)`

Initialization returns zero on success. The worker calls `VCSML_BridgeTick` periodically while the module is active and calls `VCSML_BridgeShutdown` before unloading the module.

The export names are defined in `include/modloader/vcs_bridge/bridge_protocol.hpp`. The worker also recognizes the leading underscore decoration used by MSVC x86 for C `__cdecl` exports.

## Host API

The protocol currently uses ABI version 1 and a 64 KiB maximum IPC message. The host API begins with `size` and `abi_version`. The first three function pointers (`log`, `read_game_file`, and `get_game_root`) are the baseline fields. Later fields are optional tail services: modules must check `size` against the end of each field before reading or calling it, so older hosts and future additions remain compatible.

Available services:

| Service | Purpose |
| --- | --- |
| `log` | Send a diagnostic message to the Mod Loader log. |
| `read_game_file` | Read a file relative to the game root, preferring the file path selected by `std.vcsfs` overlays and falling back to the physical game-root file. |
| `resolve_game_file_path` | Resolve a relative game path to the physical file selected by `std.vcsfs`, with a safe game-root fallback. Useful when a module needs normal Win32 file-handle semantics. |
| `get_game_root` | Retrieve the game installation directory. |
| `get_main_module_info` | Retrieve the x64 executable image base and size. |
| `read_main_memory` | Read bytes only from within the main executable image. |
| `write_main_memory` | Write up to 4096 bytes only within the main executable image. |
| `get_module_path` | Retrieve the bridge module's full path. |
| `read_module_file` | Read a file relative to the bridge module directory. |
| `write_module_file` | Write a file relative to the bridge module directory. |
| `get_module_info` | Retrieve the base and image size of another loaded x64 module by filename. |
| `read_module_memory` | Read bytes from within a specified loaded x64 module image. |
| `write_module_memory` | Write up to 4096 bytes within a specified loaded x64 module image. |
| `query_process_memory` | Query the memory region containing a user-mode process address. |
| `read_process_memory` | Read committed user-mode process memory (up to 64 KiB per request). |
| `write_process_memory` | Write up to 4096 bytes to a committed user-mode memory region. |

## Native x64 path translation
## x86 worker path translation

For game-root modules and their loaded dependencies, the x86 worker applies the original `std.asi` path-translation surface to imported APIs:

- File and directory APIs: `CreateDirectoryA/W`, `CreateDirectoryExA/W`, `CreateFileA/W`, `DeleteFileA/W`, `CopyFileA/W`, `MoveFileA/W`, `MoveFileExA/W`, `GetFileAttributesA/W`, `GetFileAttributesExA/W`, `FindFirstFileA/W`, `FindFirstFileExA/W`, `FindNextFileA/W`, `FindClose`.
- Module and working-directory APIs: `LoadLibraryA/W`, `LoadLibraryExA/W`, `GetModuleFileNameA/W`, `SetCurrentDirectoryA/W`, `FreeLibrary`.
- INI profile APIs: all A/W `GetPrivateProfileInt`, `GetPrivateProfileSection`, `GetPrivateProfileSectionNames`, `GetPrivateProfileString`, `GetPrivateProfileStruct`, `WritePrivateProfileSection`, `WritePrivateProfileString`, and `WritePrivateProfileStruct` variants.
- CRT APIs: `fopen`, `freopen`, `fopen_s`, `freopen_s`, `rename`, `remove`, `_access`, `_waccess`, and the corresponding `_w...` variants, plus `_open`, `_wopen`, `_sopen`, `_wsopen`, `_stat`, `_wstat`, `_stat32`, `_wstat32`, `_stat32i64`, `_wstat32i64`, `_stat64`, `_wstat64`, `_stat64i32`, `_wstat64i32`, `_stati64`, `_wstati64`, `_findfirst`, `_wfindfirst`, `_findfirst32`, `_wfindfirst32`, `_findfirst32i64`, `_wfindfirst32i64`, `_findfirst64`, `_wfindfirst64`, `_findfirst64i32`, `_wfindfirst64i32`, `_findfirsti64`, `_wfindfirsti64`, `_unlink`, `_wunlink`, `_mkdir`, `_wmkdir`, `_rmdir`, and `_wrmdir`.
- Graphics/audio path APIs: original `std.asi` D3DX file loaders, shader/effect/mesh functions, surface save functions, `D3DCompileFromFile`, `D3DReadFileToBlob`, `D3DWriteBlobToFile`, and `BASS_MusicLoad`, `BASS_SampleLoad`, `BASS_StreamCreateFile`. The x86 integration sample imports stub D3DX, D3DCompiler, and BASS exports to verify that translated input and output paths reach these APIs.

The worker resolves paths using the calling module's translation directory first, then asks the host's `resolve_game_file_path` service for the VCSFS-selected game path. In addition to static IAT imports, it hooks `GetProcAddress` and redirects recognized Win32, CRT, D3DX, D3DCompiler, and BASS exports resolved dynamically by a module. Dynamic originals are retained per caller and released when that module unloads. This still does not intercept private resolver implementations or every possible API outside the listed path surface. The general `FindNextFileA/W` and `FindClose` redirects are present; CLEO script injection and script execution remain deferred.


The native x64 loader applies caller-scoped import redirects to the module and its tracked in-game dependencies. The implemented path-aware API set includes Win32 file and directory operations (`CreateFile`, `DeleteFile`, `CopyFile`, `MoveFile`, `MoveFileEx`, `FindFirstFile`, `FindFirstFileEx`, `CreateDirectory`, file attributes, `SetCurrentDirectory` (retaining the original process-relative behavior), `GetModuleFileName`, and `LoadLibrary`, with ANSI and Unicode variants where provided), INI profile reads and writes, Direct3D/D3DX/D3DCompiler file APIs, BASS file loaders, and the original Mod Loader CRT path functions: `fopen`, `freopen`, `fopen_s`, `freopen_s`, their wide-character counterparts, `rename`, `remove`, `_wrename`, `_wremove`, `_access`, `_waccess`, `_open`, `_wopen`, `_sopen`, `_wsopen`, `_stat`, `_wstat`, `_stat32`, `_wstat32`, `_stat32i64`, `_wstat32i64`, `_stat64`, `_wstat64`, `_stat64i32`, `_wstat64i32`, `_stati64`, `_wstati64`, `_findfirst`, `_wfindfirst`, `_findfirst32`, `_wfindfirst32`, `_findfirst32i64`, `_wfindfirst32i64`, `_findfirst64`, `_wfindfirst64`, `_findfirst64i32`, `_wfindfirst64i32`, `_findfirsti64`, `_wfindfirsti64`, `_unlink`, `_wunlink`, `_mkdir`, `_wmkdir`, `_rmdir`, and `_wrmdir`.

Relative paths are resolved using the calling module's translation directory and the game's current directory context. A module's `SetCurrentDirectoryA/W` call is not itself redirected into the module folder; the resulting process-relative directory is incorporated into later module-relative file lookups, matching the original Mod Loader behavior. existing-file lookups preserve the game-root fallback when no module-local file exists. The CRT wrappers call the original import belonging to the calling module rather than substituting a `FILE*` from the loader's CRT runtime.

For `read_game_file`, the x86 worker's host request asks `std.vcsfs` for its selected loose/overlay path through the Mod Loader shared-data interface. This uses the same VCSFS selection and priority logic as the game's file redirection. If no VCSFS overlay matches, the host safely falls back to the physical game-root path. The service is for file paths; it does not expose a generic API for reading arbitrary entries from inside IMG archives.
The worker sets its current directory to the module directory while Windows loads the DLL and runs `DllMain`. Before calling `VCSML_BridgeInitialize`, it switches to the original Mod Loader translation directory; `Tick` and `Shutdown` continue in that directory. Modules in `scripts`, `plugins`, or `mss` therefore use the game root for ordinary relative file access during bridge initialization and runtime, while the explicit module-file services continue to address the DLL's own directory. CLEO plugin modules retain their containing directory, matching the original special case.

The module-file write service is an optional ABI v1 tail field. It does not change the ABI version. The host validates relative paths, rejects traversal outside the module directory, and does not create missing parent directories. The service replaces an existing target file.

The module-info and module-memory services are optional ABI v1 tail fields. Module-memory access is constrained to the image range of a currently loaded x64 module identified by its base address. The process-memory services are also optional ABI v1 tail fields; they can query, read, and write user-mode process memory outside module images, including heap regions. Queries report the region state and protection; reads are limited to 64 KiB and require committed, accessible memory. Writes are limited to 4096 bytes in one committed, accessible region, temporarily adjust page protection, and restore the original protection. Read and write requests reject kernel addresses, uncommitted regions, guard pages, and no-access pages. The bridge does not expose a cross-bitness function-call mechanism.

Byte-count-returning file services return zero on failure; consequently, a zero-length read or write is indistinguishable from failure. Callers should use non-empty payloads when they need an unambiguous success result.


## Deferred CLEO functionality

The CLEO-specific `FindNextFileA/W` and `FindClose` script-enumeration interception, CLEO script injection, and `.cs`/`.cm` script execution are not part of this ASI/DLL compatibility milestone. A path key or a `.cleo` module path does not imply a CLEO script runtime.

## Remote x64 hooks

The optional `register_hook` / `unregister_hook` host services are available only after RPC v2 feature negotiation. Hook descriptors contain data and a callback registration token; an x86 function pointer is never installed in the x64 process.

The current production backend supports **IAT hooks only**, with the explicitly described Win64 signature `HookSignatureWin64UInt32NoArgs` (no arguments, `uint32_t` result) and the `before` / `after` notification policies. The x64 host owns the IAT patch, thunk, original call, callback dispatch, and safe removal.

Inline hook descriptors are recognized by the wire-format validator but are rejected by the production host as unsupported. The standalone inline-hook helper is not a generic cross-bitness hook backend: instruction decoding and relocation are not available, and it must not be used to patch arbitrary game instructions. The `replace` policy and arbitrary function signatures are also unsupported.

A module must check the host API `size` before using the optional hook fields and must unregister hooks before releasing its callback state. The host drains active calls and retains worker state if safe removal cannot be completed.
 
## Compatibility boundary

A normal 32-bit ASI that expects to run inside the game's address space is not made compatible merely by placing it in the Mod Loader folder. A module must be built or adapted to this bridge contract. It must use host services for supported operations instead of assuming that its pointers, callbacks, imports, hooks, or memory addresses refer to the x64 VCS process.

The bridge does not emulate x86 game code inside the x64 process, translate arbitrary machine code, or automatically convert arbitrary WinAPI/CRT calls. An x86 worker also cannot directly call an x64 function pointer; cross-bitness calls require an explicit host RPC with a known signature and data-only parameters. Those capabilities require explicit module support and corresponding host services.
