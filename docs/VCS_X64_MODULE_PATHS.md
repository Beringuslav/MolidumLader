# VCS x64 module path translation

This is a partial port of the path translators in upstream `std.asi/ModuleInfo.cpp`. It is not full `std.asi` parity and does not make arbitrary GTA III/VC/SA modules compatible with VCS.

## Module context and path rules

Each native x64 module gets its own path context, associated with its loaded module handle and removed during uninstall/reinstall.

- During `LoadLibraryEx`, the process working directory is temporarily changed to the directory containing the module, then restored. This allows relative file access from `DllMain` to resolve beside the module without rewriting relative paths while the module is initializing.
- The translation directory normally equals the module's containing directory.
- If the module is directly under a directory named `scripts`, `plugins`, or `mss`, the translation directory is the parent of that directory, matching the original `std.asi` rule. A module located directly beside the game executable also keeps the game root as its translation directory. Thus legacy resources beside the EXE remain addressable at their expected root-relative locations for root-level modules and modules installed directly under those three legacy folders.
- After module initialization, relative paths are resolved as `translation_directory + current_directory_relative_to_game_root + requested_path`.
- A rooted/absolute path inside the game root is checked against the module-relative candidate first, even when the matching game-root file exists. If the mod supplies that resource, the mod copy wins; if it does not, the original game-root path remains the fallback. Absolute paths outside the game root are left untouched.
- Relative paths that escape the game root are rejected. Absolute paths outside the game root are left untouched.
- The current directory must be inside the game root for relative path translation. If the game changes its working directory, that relative component is included in the translated path. This translation is for APIs whose path argument is treated as a module resource; it is not a blanket rule for every file creation API.
- When a module is unloaded, IAT entries are restored if Windows still has the module mapped. If the module has been fully unmapped, stale IAT slots are not dereferenced.

## Current IAT coverage

The current native x64 handler patches these imports:

| Group | Functions |
|---|---|
| Win32 file and directory | `CreateFileA/W`, `CreateDirectoryA/W`, `CreateDirectoryExA/W`, `FindFirstFileA/W`, `FindFirstFileExA/W`, `DeleteFileA/W`, `CopyFileA/W`, `MoveFileA/W`, `MoveFileExA/W` |
| Win32 module identity, attributes and DLL loading | `GetModuleFileNameA/W` (upstream `shell.asi`/`Render.asi` null-handle compatibility only), `GetFileAttributesA/W`, `GetFileAttributesExA/W`, `LoadLibraryA/W`, `LoadLibraryExA/W` |
| Win32 profile/INI | `GetPrivateProfileInt`, `GetPrivateProfileSection`, `GetPrivateProfileSectionNames`, `GetPrivateProfileString`, `GetPrivateProfileStruct`, `WritePrivateProfileSection`, `WritePrivateProfileString`, `WritePrivateProfileStruct` (ANSI and Unicode variants) |
| CRT file APIs | `_access`, `_waccess`, `fopen`, `freopen`, `fopen_s`, `freopen_s`, `_wfopen`, `_wfreopen`, `_wfopen_s`, `_wfreopen_s`, `rename`, `remove`, `_wrename`, `_wremove` |
| D3DX | `D3DXCreateTextureFromFile`, `D3DXCompileShaderFromFile`, `D3DXAssembleShaderFromFile`, `D3DXCreateVolumeTextureFromFile`, `D3DXCreateCubeTextureFromFile`, `D3DXLoadMeshFromX`, `D3DXCreateEffectFromFile`, `D3DXSaveSurfaceToFile` (ANSI/Unicode variants where exported) |
| D3DCompiler | `D3DCompileFromFile`, `D3DReadFileToBlob`, `D3DWriteBlobToFile` |
| BASS | `BASS_StreamCreateFile`, `BASS_MusicLoad`, `BASS_SampleLoad` from `bass.dll` |

The Win32 functions, including wildcard enumeration and file mutation operations, are matched in `KERNEL32.dll`. `CreateFileA/W` uses the requested creation disposition: relative `CREATE_NEW`, `CREATE_ALWAYS`, and `OPEN_ALWAYS` paths are mapped into the module directory even when the file does not exist yet; `OPEN_EXISTING` and `TRUNCATE_EXISTING` require a module-side file. An existing game-root file is not allowed to shadow a matching module-side resource; the module copy is selected when present, otherwise the original game-root file remains the fallback. Relative delete/copy/move source paths are resolved in the module translation directory; destination paths are mapped there when they remain inside the game root, while an existing absolute game-root destination is preserved. Search redirection builds a bounded module-local candidate. Wildcard searches (`FindFirstFile`/`FindFirstFileEx`) try the module-local pattern first for both relative and absolute paths, then fall back to the original game-root path when the mod has no matching result. This matches the upstream path-translation model; it is not intended to combine two directory listings. CRT, D3DX, and D3DCompiler functions are matched by imported symbol name across imported libraries. BASS functions are matched in `bass.dll`. Original function addresses are retained per patched IAT slot so wrappers can call the implementation that the module imported.

The CRT open wrappers now translate only to an existing module-side resource. They do not redirect a new `fopen`/`_wfopen` output file into a module directory merely because the mode writes. Likewise, profile/INI write wrappers only select an already-existing translated file; when no module-side file exists, the original path is passed through. This avoids imposing a new module-local output convention on mods whose original behavior creates files beside the game executable. The D3DX/D3DCompiler/BASS/CRT hooks are installed after module initialization, not from the early loader callback. Relative file calls made during `DllMain` therefore rely on the temporary module working directory.

## Loader notification caveat

The handler also registers `LdrRegisterDllNotification` to mirror the original `std.asi` early-import patching path for the Win32 API set. Microsoft documents that this callback occurs before dynamic linking, may change or be removed without notice, and is unsafe for calling functions in other modules:

- [LdrRegisterDllNotification](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrregisterdllnotification)
- [LdrDllNotification callback warning](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)

The callback attempts the upstream-style early IAT patch. The handler then repeats the patch after `LoadLibraryEx` returns, so runtime IAT redirection does not depend on the early patch surviving loader binding. Because the early callback invokes the patcher while loader activity is in progress, this remains experimental and requires testing on the target Windows/VCS environment. Absolute-path redirection from `DllMain` is not guaranteed; relative paths use the scoped module working directory.

## Known gaps

- `FindFirstFileA/W` and `FindFirstFileExA/W` redirect wildcard searches into the module translation directory first and fall back to the original game-root lookup when there is no module-side match. The pinned upstream `std.asi` uses this same path-translation approach; it does not merge game-root and module-folder enumerations. Upstream also registers `FindNextFileA/W` and `FindClose` translators specifically on its CLEO compatibility path, which remains outside the current VCS module handler until a compatible VCS script runtime is available.
- No general `GetModuleFileName` emulation or the full original special cases for the main executable, D3D9, and CLEO. Only the upstream `shell.asi`/`Render.asi` null-handle workaround is implemented.
- No delay-import table patching. Calls resolved later with `GetProcAddress` are not intercepted.
- No complete CRT surface beyond the listed functions; for example, `stat`, `_stat64`, and C++ filesystem internals are not translated.
- No complete set of D3DX variants or every Direct3D shader-loading API.
- BASS path translation covers only the three listed `bass.dll` imports.
- The path layer only redirects file paths. It does not adapt game memory addresses, engine hooks, render pipelines, physics, or resource formats.
- The early loader notification callback has the documented safety/timing caveats above.

CI covers compilation, IAT helper tests, and path resolver tests. It does not execute these hooks inside a live VCS game session. Real module compatibility still needs per-mod runtime testing.

