# GTA Vice City Stories 20th Anniversary Edition — executable analysis

This report is based on the actual `gta_vcs.exe` supplied for this project, not only on a log or a guessed build label.

## Exact file identity

| Field | Verified value |
|---|---:|
| File size | 10,205,696 bytes |
| PE machine | `0x8664` — AMD64 |
| Optional header | `0x20B` — PE32+ |
| Preferred image base | `0x140000000` |
| PE timestamp | `0x6B2233C4` |
| `SizeOfImage` | `0x2609000` |
| SHA-256 | `e8805d4fbb57817c6f020e9368e079344eae70d9c0323878696f123d7b4f88b7` |
| FNV-1a 64 | `0x4C051B2262126954` |

The FNV-1a value matches the previously recorded `FastFix2` fingerprint. The file identity is now independently confirmed from the executable bytes. This approves the identity of this exact file for research; it does **not** by itself approve runtime hooks or prove that a particular hook is safe.

The earlier runtime log reported a loaded image base of `0x7FF7C6E40000`. That is a runtime address. All addresses below are RVAs and must be rebased using the actual module base; they are not absolute process addresses.

## Static target-profile validation

The current `target_profile.hpp` checks were independently reproduced against this supplied executable and all passed:

- exact AMD64 / PE32+ identity, timestamp, image size, preferred image base, and entrypoint jump;
- unique entrypoint wrapper and matching `.pdata` function range;
- all five bootstrap IAT slots, including `D3D9!Direct3DCreate9`;
- all six SCM signatures and their expected function bounds;
- the RIP-relative SCM space pointer slot at RVA `0x1925190`, located inside `.data`;
- all eight profiled KERNEL32 file API IAT slots;
- all 22 RTTI-backed entity-family vtables, including COL pointers/fields, TypeDescriptor names, executable slot ranges, prefixes, and final slots.

This validates the static identity and structural assumptions used by the current profile against the exact uploaded file. It is not a live-process test and does not prove that the bootstrap or any resource/data hook works during gameplay.

## Build and engine evidence

The PE debug directory contains an RSDS CodeView record with:

- PDB path: `E:\WORK\GTA VC Stories\GTA Vice City Stories_\gta_vcs.pdb`
- PDB GUID: `EC8FF629-33E4-48D4-AB71-89D014433B71`
- PDB age: `5`

The embedded source paths also include `GTA VC Stories\CPP_NEW`, `fakerw`, and `vendor\librw`. This is direct evidence that this target is built from the VCS-specific C++/reVC-derived code tree. It is not the original 32-bit Vice City executable.

The executable imports `libmpg123-0.dll` as a dependency. The supplied `libmpg123-0.dll` is AMD64 / PE32+. The supplied `Mss32.dll` is I386 / PE32 and is **not** in the executable's direct import table. Do not treat `Mss32.dll` as a required VCS x64 dependency or load it into the x64 process based on its presence in the game folder.

Other direct imports include `d3d9.dll`, `KERNEL32.dll`, `USER32.dll`, `ADVAPI32.dll`, `ole32.dll`, `OpenAL32.dll`, `XINPUT9_1_0.dll`, `DDRAW.dll`, `WINMM.dll`, and `DINPUT8.dll`.

## PE entrypoint and early-startup candidate

The PE entrypoint RVA is \`0x3AC78B\`. It is a five-byte relative jump (\`E9 30 11 63 00\`) to RVA \`0x9DD8C0\`. The jump bytes occur once in the file.

The destination is a small wrapper in \`.text\`. Its byte pattern also occurs once, and the \`.pdata\` table gives the function range \`0x9DD8C0–0x9DD8D3\`. The wrapper calls the routine at RVA \`0x9DD5D0\` and returns. This is a verified PE-entrypoint call chain and a useful target-identity signature. The current bootstrap validates the jump, wrapper signature, function bounds, and executable identity, but **does not overwrite or detour the entrypoint**. Startup is initiated through verified IAT hooks instead. Do not copy the original GTA III/VC/SA fixed \`WinMain\` addresses.

### File API import slots

The main executable has direct imports for file operations through \`KERNEL32.dll\`. Their IAT slot RVAs are:

| API | IAT slot RVA |
|---|---:|
| \`CreateFileA\` | \`0x2597358\` |
| \`CreateFileW\` | \`0x2597588\` |
| \`FindFirstFileA\` | \`0x25973A0\` |
| \`FindFirstFileExW\` | \`0x25973F0\` |
| \`ReadFile\` | \`0x2597140\` |
| \`GetFileSize\` | \`0x2597138\` |
| \`SetFilePointerEx\` | \`0x2597150\` |
| \`DeleteFileA\` | \`0x25971F8\` |

The first four slots are used by the current \`std.vcsfs.dll\` plugin for exact loose-file replacement and IMG V1 archive-path redirection after full target validation. The remaining four slots are verified profile entries but are not currently hooked. The main executable does not directly import \`GetFileAttributesA/W\`. Other modules may perform their own imports or resolve APIs dynamically, so these slots do not prove that every file access passes through the main executable's IAT.

## VCS archive and data-file paths

Static string inspection of the supplied executable found these archive path pairs:

| Directory file | Image file |
|---|---|
| \`MODELS/GTA3.DIR\` | \`MODELS/GTA3.IMG\` |
| \`MODELS/TXD.DIR\` | \`MODELS/TXD.IMG\` |
| \`ANIM/CUTS.DIR\` | \`ANIM/CUTS.IMG\` |

The executable also contains \`DATA/GTA_VCS.DAT\` and \`DATA/DEFAULT.DAT\`. These are the current targets for future data-file merging.

The current VCS x64 plugin does **not** implement the statically observed \`TXD.DIR/TXD.IMG\` pair: its \`kArchiveSpecs\` currently lists only \`gta3\`, \`mainla\`, \`mall\`, \`beach\`, and \`cuts\`. Its archive routing is based on the parent \`.img\` directory name, not on resource extension. Consequently, a mod resource placed under \`txd.img\` is not currently routed to a TXD cache pair. The static executable strings prove that the target contains those path names, but do not prove that the corresponding on-disk pair exists in every installation or establish its directory format. The current plugin builds cache pairs only for its five enumerated specs and redirects those configured archive paths through validated file IAT hooks.

The current archive builder uses the headerless IMG V1 layout: 32-byte directory entries and 2048-byte sectors. This choice is based on the original upstream III/VC \`DirectoryInfo\` layout and the supplied experimental build's V1-only overlay diagnostic. The target executable's actual \`.dir\` files were not supplied and have **not** been inspected directly. The plugin rejects \`VER1\`/\`VER2\` headers and checks base entry offsets and sizes against the corresponding \`.img\` length, but the V1 format assumption still requires live-game confirmation. V1A and VER2 archives are not supported.

## SCM runtime signatures verified against this executable

The following byte signatures were scanned in executable PE sections. Each body signature has exactly one match in this exact file. The `.pdata` exception/unwind table independently supplies the function range containing each match.

| Reverse-engineering label | Unique hit RVA | `.pdata` function range |
|---|---:|---:|
| SCM script-space global access | `0x52328F` | `0x523270–0x5232C8` |
| Process one SCM command | `0x522F21` | `0x522E80–0x5231A5` |
| Collect SCM parameters | `0x50DABF` | `0x50DA90–0x50DCBC` |
| Get SCM variable pointer | `0x50E133` | `0x50E100–0x50E3D1` |
| Update SCM compare flag | `0x52470A` | `0x5246E0–0x524851` |
| Start a new SCM script | `0x52415E` | `0x524140–0x5241DA` |

The script-space global access signature contains a RIP-relative `48 8B 0D disp32` instruction. Resolving that displacement identifies a pointer slot at RVA `0x1925190` inside `.data`. This address is in the virtual, zero-initialized part of `.data` and is not backed by bytes in the on-disk file. Its live pointer value must therefore be read from the running process; it cannot be inferred from the static file.

Disassembly of the command-processing function confirms accesses to the running-script `current_ip` field at offset `+0x14` and `not_flag` at offset `+0x210`. These are useful layout facts, not permission to assume that every field or the complete script structure has been validated.

### Signature quality

The longer body signatures above are unique in the supplied executable. A short function-prologue pattern used in an earlier experiment matched **33** locations, so it is not a unique function identifier and must not be used by itself to select a hook target.

The repeatable verifier is `tools/verify-vcs-target.py`. It checks the PE identity, entrypoint jump/wrapper, unique signature counts, exact RVAs, `.pdata` function ranges, the script-space global slot, the eight KERNEL32 IAT slots, and the Direct3DCreate9 IAT slot. It is read-only and does not execute or patch the game.

## MSVC RTTI and entity vtables

The executable contains MSVC RTTI TypeDescriptors and Complete Object Locators for 22 entity-family classes. Their base-class arrays give these inheritance chains:

- §CEntity§ → §CPlaceable§
- §CBuilding§ → §CEntity§; §CTreadable§ → §CBuilding§ → §CEntity§
- §CDummy§ → §CEntity§; §CDummyObject§ → §CDummy§ → §CEntity§
- §CPhysical§ → §CEntity§
- §CObject§ → §CPhysical§; §CCutsceneObject§, §CProjectile§, and §CStingerSegment§ derive from §CObject§
- §CPed§ → §CPhysical§; §CCivilianPed§, §CCopPed§, and §CEmergencyPed§ derive from §CPed§; §CPlayerPed§ also derives from §CPed§
- §CVehicle§ → §CPhysical§; §CAutomobile§, §CBike§, §CBoat§, §CHeli§, §CPlane§, and §CTrain§ derive from §CVehicle§

The corresponding RTTI-backed vtable RVAs and contiguous executable-entry counts are:

| Class | Vtable RVA | Entries |
|---|---:|---:|
| §CEntity§ | §0xB72E08§ | 18 |
| §CBuilding§ | §0xB60B08§ | 19 |
| §CTreadable§ | §0xB60BC8§ | 19 |
| §CDummy§ | §0xB60C88§ | 18 |
| §CDummyObject§ | §0xB60D40§ | 18 |
| §CPhysical§ | §0xB75040§ | 19 |
| §CCutsceneObject§ | §0xB798D0§ | 19 |
| §CObject§ | §0xB7A420§ | 19 |
| §CProjectile§ | §0xB7BC18§ | 19 |
| §CStingerSegment§ | §0xB7C128§ | 19 |
| §CCivilianPed§ | §0xB7C660§ | 22 |
| §CPed§ | §0xB83C90§ | 22 |
| §CCopPed§ | §0xB7CE20§ | 22 |
| §CEmergencyPed§ | §0xB7D0A8§ | 22 |
| §CPlayerPed§ | §0xB8D830§ | 22 |
| §CVehicle§ | §0xBB44B8§ | 42 |
| §CAutomobile§ | §0xBABED8§ | 42 |
| §CBike§ | §0xBAE480§ | 42 |
| §CBoat§ | §0xBAF9B8§ | 42 |
| §CHeli§ | §0xBB1EF0§ | 42 |
| §CPlane§ | §0xBB2AD8§ | 42 |
| §CTrain§ | §0xBB2D08§ | 42 |

Twenty-one of the 22 vtables share the first function entry at RVA §0x3AA94F§; §CHeli§ uses §0x3AE9B4§ in that slot. The second entries are class-specific. The §CEntity§ second entry at §0x3B121D§ is a thunk to a function that receives the object pointer and a flags argument, calls the non-deleting destructor, and conditionally invokes the deallocation path. This is consistent with a scalar-deleting destructor. The first entry is a separate common function and is not yet assigned a method name.

An independent offline validation against the user-supplied `gta_vcs.exe` reproduced the target profile's checks for all 22 tables: the preceding Complete Object Locator pointer, COL fields, TypeDescriptor name, executable range of every slot, four-entry function prefix, and final slot all matched. The vtable slot counts and inheritance hierarchies are verified, but the target's full virtual method order has **not** been proven to match reVC. Do not assign reVC method names to VCS slot numbers based only on class hierarchy or slot counts. The current C++ helper therefore exposes raw numeric slot indices; only slot 1's destructor-related behavior has been identified so far. The other slots need individual function-body analysis and signature validation before they can be used as named engine methods.

This is a strong structural cross-reference for inheritance, not proof that every field offset or implementation detail is identical to reVC. The target executable's PDB file itself was not supplied. Vtable dispatch can avoid some hard-coded function addresses, but only after the object's vtable, slot identity, and exact method signature have been validated. These 22 vtables cover the entity, building, dummy, object, ped, and vehicle classes listed above. They are still not a guarantee that every possible runtime object or mod-defined subclass is covered; additional RTTI profiles are required before treating unlisted classes as recognized.

The vtable data is useful for the next original-ModLoader port step: implementing VCS-specific wrappers for entity, ped, and vehicle operations while preserving the original plugin-facing semantics. Do not copy 32-bit object layouts or assume that a matching vtable order proves matching structure sizes.

Reference declarations used for the structural comparison: [reVC Entity.h](https://github.com/mrxenginner/reVC/blob/miami/src/entities/Entity.h), [Physical.h](https://github.com/mrxenginner/reVC/blob/miami/src/entities/Physical.h), [Ped.h](https://github.com/mrxenginner/reVC/blob/miami/src/peds/Ped.h), and [Vehicle.h](https://github.com/mrxenginner/reVC/blob/miami/src/vehicles/Vehicle.h).

## What this proves — and what it does not

Confirmed by static inspection:

- This exact executable is AMD64 / PE32+ and matches the recorded FNV-1a fingerprint.
- The SCM-related code patterns listed above occur uniquely in its executable section.
- The `.pdata` table gives bounded function ranges for those matches.
- The script-space global pointer slot resolves to RVA `0x1925190` in `.data`.

Not yet confirmed:

- Live values and lifetimes of the script-space pointer and script objects.
- Thread affinity, re-entrancy, and safe hook timing.
- The complete VCS scripting ABI and all structure fields.
- Any compatibility between classic GTA III / VC / SA SCM or CLEO bytecode and this runtime.
- Resource streaming, IMG, DFF/TXD/IFP, data-file semantics, menu integration, or plugin ABI compatibility.
- Successful loading or operation of `modloader.asi` in the game.

No game-facing hook should be enabled solely because a static signature matches. Runtime validation and a controlled in-game test are still required.

## Supplied experimental build archive

The separately supplied `VCS-ModLoader-build-330.zip` contains `VCSModLoader.dll` (AMD64) and `VCSModLoader32.exe` (I386). This is a DLL-plus-worker artifact from an experimental architecture. It is not the required single `modloader.asi` deliverable and is not being treated as the final architecture for this repository.

## Next implementation boundary

The original core now builds as x64, the x64 plugin is integrated through the original plugin lifecycle, and the package artifact has been inspected to confirm that it contains both AMD64 / PE32+ binaries and the original plugin exports.

1. Load the package in the exact VCS 20th Anniversary Edition x64 build through Ultimate ASI Loader and inspect the startup log.
2. Test first-file-query startup, the D3D9 Present watcher callback, exact loose-file replacement, and fallback to original game files.
3. Verify that the three generated IMG V1 cache pairs load correctly. The actual target \`.dir\` files and live streaming behavior still need confirmation.
4. Port the original \`std.data\` merger for \`GTA_VCS.DAT\`, \`DEFAULT.DAT\`, and compatible IDE/IPL directives.
5. Continue porting the remaining original \`std.stream\` behaviors, including engine-level streaming updates and live refresh, using VCS-verified x64 structures and hooks.
6. Keep incompatible 32-bit binary plugins fail-closed. Do not report compatibility until each relevant handler has been ported and tested in VCS.

The initial x64 baseline failed in the original x86 inline assembly. The current workflow uses a conditional VCS x64 build path that avoids linking the x86-only translator and legacy game hooks for the VCS target, while leaving the pinned upstream source and its original 32-bit behavior intact. The original core now compiles successfully as x64; this is not yet a live-game test.
