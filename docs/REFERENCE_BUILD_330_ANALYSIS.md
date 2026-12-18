# Reference analysis: VCS-ModLoader build 330

This note records static inspection of the user-supplied `VCS-ModLoader-build-330.zip`. The binaries are treated as a behavioral reference only; they are not copied into this repository or loaded by this port.

## Files and architecture observed

| File | PE architecture | Observed role |
|---|---|---|
| `VCSModLoader.dll` | AMD64 / PE32+ | Main VCS loader DLL; exports a custom `VCSPLUGIN_Init` context entry point rather than the original Mod Loader `GetPluginData` API. |
| `VCSModLoader32.exe` | Intel 386 / PE32 | Separate console worker. Strings show `--pipe`, `--plugin`, `--game`, `--priority`, and `--name` arguments plus a named-pipe channel of the form `\\\\.\\pipe\\VCSML_<pid>_<id>`. |

The reference DLL contains strings for a custom native x64 plugin API, a separate legacy 32-bit worker, profile and priority handling, a file index, and verified-build file I/O redirection. Static strings also show an F1 mod menu.

## Resource and data behavior indicated by the binary

The DLL contains diagnostic strings for:

- direct file replacement;
- headerless IMG V1 folder overlays, with V1A archives explicitly not intercepted;
- path-keyed merging of the GTA DAT family and `default.dat`;
- IDE section merging, `handling.cfg`, `carcols.dat`, and additional directive handlers;
- native x64 module loading and a separate x86 worker for legacy modules.

The same binary describes some stream/data handlers and shader loading as incomplete. It also contains a warning path for an unrecognized executable fingerprint and for an unavailable VCS script runtime. These are implementation strings, not proof that each advertised feature works in a live game session.

## Relationship to this repository

This project remains a port of the original LINK/2012 Mod Loader. It uses the pinned upstream core and its original `GetLoaderVersion` / `GetPluginData` plugin ABI. The build-330 binaries use a different custom plugin context and are not a replacement for the original core.

The reference build helped confirm that IMG V1 overlays and GTA DAT-family path-keyed merging are relevant compatibility layers. This repository implements those layers through the original Mod Loader plugin lifecycle and the supplied VCS executable's verified x64 IAT profile. It does not claim the reference build's x86 worker, F1 menu, IDE/handling/carcols mergers, shader handlers, or script runtime.

## Target executable cross-check

The supplied `gta_vcs.exe` is AMD64 / PE32+, has `SizeOfImage = 0x2609000`, timestamp `0x6B2233C4`, entrypoint RVA `0x3AC78B`, SHA-256 `e8805d4fbb57817c6f020e9368e079344eae70d9c0323878696f123d7b4f88b7`, and FNV-1a 64 `0x4C051B2262126954`. Its entrypoint jump, six SCM signatures, and the eight profiled file API IAT slots were independently checked against the current target profile.

The separately supplied `Mss32.dll` is PE32 / x86 and is not imported by the supplied x64 `gta_vcs.exe`; the executable imports `libmpg123-0.dll` as its MPEG audio dependency. Neither library is required by this Mod Loader core or `std.vcsfs.dll`.

This is static file validation only. It does not establish that either loader is safe or fully functional in a running VCS session.
