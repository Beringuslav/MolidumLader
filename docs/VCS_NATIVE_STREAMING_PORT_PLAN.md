# VCS x64 native streaming port — source-backed engineering plan

Status: research baseline only. No VCS memory offsets, native structure layouts, or hook addresses are asserted by this document.

Upstream baseline: `thelink2012/modloader@c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5`.

## 1. What must be ported from the original implementation

The upstream `std.stream` plugin is not an IMG file copier. Its responsibilities are split across these source files:

| Upstream source | Responsibility |
|---|---|
| `main.cpp` | Plugin lifecycle, resource classification, behaviour masks, install/reinstall/uninstall dispatch |
| `streaming.hpp` | Resource types, directory metadata model, model-index maps, imports, special files, stream handles |
| `streaming.cpp` | Abstract streaming lifecycle, stock-entry registration, model lookup, import and uninstall bookkeeping |
| `directory.cpp` | Read actual game CD directories, preserve archive IDs and records, register original and abstract entries |
| `backend.cpp` | Abstract file reads integrated with the game's streaming worker |
| `refresh.cpp` | Refresh existing entities/resources after an import changes |
| `data.cpp` | Redirect non-streamed data resources and special `ped.ifp` handling |

### 1.1 Behaviour and classification

Upstream `main.cpp` treats `.img` as its own first-class behaviour. Loose resource files are classified by extension and routed using behaviour masks. The common resource extensions are `.dff`, `.txd`, `.col`, and `.ifp`; `ped.ifp` has a dedicated overrider. Additional extensions such as `.ipl`, `.dat`, `.rrr`, and `.scm` are conditional on the original game implementation and must not be enabled for VCS by copying the upstream extension list verbatim.

The directory name is not a universal archive mapping. Upstream accepts loose resources at the mod root and in arbitrary subfolders; a folder whose name ends in `.img` is a special acceptance case. The extension tells the plugin what kind of resource it is, not which VCS archive owns it.

### 1.2 Native directory registration

Upstream `directory.cpp` first reads real CD directory files into temporary per-archive collections. It then asks the game to process those entries while hooks intercept directory reads and registration. When an original entry is registered, upstream records:

- the filename hash (including its extension, which is not present in the game's short directory filename field);
- the original file offset and block count;
- the archive/image ID;
- the resource type;
- the model/streaming index returned by the game's own registration path.

The original directory entry is retained as stock metadata so a replaced resource can fall back to the original file during uninstall or failed override resolution.

For new resources, upstream constructs an abstract CD directory and feeds it through the game's directory-loading path. The game allocates/registers its normal streaming model index; Mod Loader associates that index with the source mod file. This is the key distinction from simply rewriting an IMG pair: the game's streaming tables know about the new resource.

### 1.3 Runtime loading and refresh

Upstream `streaming.cpp` queues new imports and delays changes until a safe update. Before the streaming system initializes, resources are retained in a raw list and imported during initialization. After initialization, installs/uninstalls are queued for a later update. The backend tracks open abstract file handles so the streaming worker can read mod files through the same asynchronous path used by archive resources.

Upstream `refresh.cpp` rebuilds TXD associations, finds entities using affected model IDs, destroys/removes affected resources, requests the replacement models, and recreates entities that must be loaded back. This is game-trait-specific code; it cannot be enabled in VCS until the relevant VCS entity pools, model accessors, render object lifecycle, and streaming calls are proven.

### 1.4 Non-streamed resources

Upstream `data.cpp` separately redirects resources referenced through data-file directives, including IMG/CDIMAGE, COLFILE, TEXDICTION, MODELFILE, and HIERFILE, and has a dedicated `ped.ifp` path. This is distinct from the abstract streaming importer and must be audited separately for VCS.

## 2. Current VCS implementation boundary

The current `plugins/vcs/std.vcsfs/vcsfs.cpp` is a filesystem/cache adapter. It:

- registers loose-file replacements through the original Mod Loader plugin callbacks;
- builds cached archive pairs for the explicitly listed VCS archive candidates;
- merges selected GTA DAT-family files into cache files;
- redirects selected Win32 file opens/enumeration through validated IAT hooks.

The current `kArchiveSpecs` enumerates `gta3`, `mainla`, `mall`, `beach`, and `cuts`. Separate static-string inspection of the exact target executable also found `MODELS/TXD.DIR` and `MODELS/TXD.IMG`; this pair is not currently configured in `kArchiveSpecs`, and the actual on-disk TXD directory/image files have not been inspected. Therefore the plugin does not currently route `txd.img` resource folders into a TXD cache pair. This is a concrete coverage gap to resolve only after the actual pair and its format are verified.

It does **not** yet:

- read and interpret the VCS executable's live CD-directory structures;
- map original VCS archive entries to VCS model/streaming IDs;
- register new resources in the VCS native streaming directory/table;
- provide an abstract streaming file-handle backend used by the VCS streaming worker;
- restore original stock entries by model index during uninstall;
- refresh live VCS entities when a DFF/TXD/COL/IFP replacement changes.

The existing `stream_resource_classification.hpp` helper is only the common extension-classification groundwork. It is not a streaming implementation.

The current archive cache's headerless 32-byte IMG V1 assumptions remain unproven for every VCS archive. Do not silently expand that assumption to other archive formats.

## 3. VCS evidence required before native implementation

No code should patch VCS streaming state until each item below has a source-backed answer:

1. **Target identity:** the exact supported executable must pass the existing target-profile verifier.
2. **Archive directory format:** confirm the actual VCS `.dir` record size, field widths, filename encoding/termination, archive header/version, and whether compressed-size fields exist. Verify separately against representative `gta3`, `mainla`, `mall`, `beach`, and `cuts` directory files, and inspect `txd` if the statically referenced `MODELS/TXD.DIR` / `MODELS/TXD.IMG` pair is present in the target installation. Do not infer this from GTA III/VC/SA structures.
3. **Archive identity:** identify how VCS associates a directory with its archive ID/handle. Confirm the runtime source of that ID; never infer it from a resource extension.
4. **Streaming index registry:** identify the VCS table or registration function that maps a directory record to a model/resource index, including bounds, allocation behavior, and lifetime.
5. **Read path:** identify the VCS streaming request/read path, including async I/O and worker-thread ownership. Confirm how a mod file can be read without violating alignment, buffer, or thread constraints.
6. **Fallback/uninstall:** prove how a stock directory record and stock file location can be restored after removing an override.
7. **Non-streamed paths:** identify VCS handling for the upstream data directives independently of streamed DFF/TXD/COL/IFP resources.
8. **Refresh lifecycle:** identify which VCS entity types can safely be unloaded/recreated and on which thread. If not proven, limit initial implementation to startup-time imports and state that runtime refresh is unsupported.

Acceptable evidence includes exact-target disassembly with bounded function ranges, executable metadata, runtime logs from the target build, and reproducible tests against actual VCS archive files. A matching byte pattern alone is not proof of a callable function or its ABI.

## 4. Safe implementation sequence

### Phase A — read-only format and symbol validation

- Add a read-only VCS archive inspector/test tool; it must report record sizes, header bytes, entry names, offsets, and block counts without modifying game files.
- Test each known archive pair independently and record hashes and results.
- Trace the target executable's directory open/read/register flow from exact disassembly and bounded function metadata.
- Add a target-specific evidence document containing function RVAs, calling conventions, parameter/return behavior, and the instructions that prove each field access.
- Do not add runtime hooks in this phase.

### Phase B — native registration at startup

- Implement a VCS-specific backend behind the existing original plugin behaviour/lifecycle; do not replace the core loader or create a parallel mod database.
- Start with one verified resource type and startup-time import only.
- Preserve original stock entries and archive IDs, and use the game's own registration mechanism to obtain the resource index.
- Add fail-closed validation and tests for duplicate names, invalid records, index bounds, uninstall fallback, and unknown archive IDs.
- Keep the existing filesystem cache path available as a separately identified fallback until native registration is proven.

### Phase C — asynchronous file backend

- Connect mod-file reads to the verified VCS streaming worker contract.
- Test short reads, cancellation, concurrent requests, file replacement, handle closure, and shutdown.
- Never substitute synchronous file reads on a render/game thread without evidence that the engine permits it.

### Phase D — refresh and non-streamed parity

- Port resource refresh only after VCS entity and render-object lifecycles are mapped.
- Port each non-streamed directive independently and test against actual VCS data files.
- Keep unsupported upstream features visible in the parity audit rather than silently dropping them.

## 5. Acceptance criteria

Native streaming must not be marked complete until all of these pass:

- Actual VCS directory records are parsed without assumptions borrowed from GTA III/VC/SA.
- A mod resource is registered in the VCS native streaming index and loaded through the VCS streaming path.
- A base archive entry is preserved and restored after mod uninstall.
- Multiple mods targeting the same resource respect original Mod Loader priority and deterministic fallback.
- Root-level and arbitrary-subfolder loose resources work, without extension-to-archive guesses.
- Startup-time import works on a clean target installation.
- Runtime refresh is either validated for supported entity classes or explicitly reported as unsupported.
- CI tests pass and a live VCS 20th Anniversary x64 test confirms the behavior.

## 6. Source references

All paths below refer to the pinned upstream baseline unless marked VCS:

- Upstream `src/plugins/gta3/std.stream/main.cpp`
- Upstream `src/plugins/gta3/std.stream/streaming.hpp`
- Upstream `src/plugins/gta3/std.stream/streaming.cpp`
- Upstream `src/plugins/gta3/std.stream/directory.cpp`
- Upstream `src/plugins/gta3/std.stream/backend.cpp`
- Upstream `src/plugins/gta3/std.stream/refresh.cpp`
- Upstream `src/plugins/gta3/std.stream/data.cpp`
- VCS `plugins/vcs/std.vcsfs/vcsfs.cpp`
- VCS `include/modloader/vcs_x64/stream_resource_classification.hpp`
- VCS `tests/vcsfs_overlay_tests.cpp`

The original implementation is the behavioral reference. VCS-native structures and hooks must come from verified VCS evidence, not from mechanically transplanting GTA III/VC/SA addresses or layouts.
