# Legacy GTA engine semantic adapters — Etap C

Status: architecture/design specification. This document describes the compatibility boundary and the next implementation steps. It does not claim that arbitrary legacy x86 ASI/DLL files are currently supported.

## 1. Purpose

A primary compatibility goal of MolidumLader is to support meaningful legacy GTA III/VC/SA x86 ASI/DLL mods in VCS 20th Anniversary Edition x64, including mods that depend on engine internals, physics, RenderWare and graphics APIs. This is a required project direction, not an optional convenience feature. Compatibility must be delivered through explicit, independently implemented adapters and validated contracts; merely loading an x86 file or redirecting file paths is not sufficient.

The current x86 bridge is a separate-process service boundary. It can host modules that explicitly implement the VCSML bridge ABI, but it cannot make a conventional x86 ASI execute transparently inside the x64 VCS address space. The design below describes the additional compatibility layers required to reach the project goal; it does not lower that goal to the current bridge's limitations.

Legacy GTA III/VC/SA plugins may depend on several independent contracts:

- a particular 32-bit executable image, base address, version and code signatures;
- hard-coded function/global addresses and game-specific calling conventions;
- native x86 object layouts, pointers, vtables and object lifetimes;
- inline code hooks and callbacks on game, render, physics or input threads;
- RenderWare resources and mutable geometry;
- timing-sensitive simulation work which cannot be implemented as synchronous per-call IPC.

File redirection and process-memory read/write do not translate these contracts. A raw x86 pointer, vtable, function pointer, C++ object or exception is never a valid x64 host object.

## 2. Current implementation boundary

The current bridge provides a useful foundation:

- versioned RPC framing, typed data values and bounded payload validation;
- request correlation, cancellation and callback dispatch;
- game-root and VCSFS-aware file services;
- module metadata and module-local file services;
- validated process, main-image and loaded-module memory inspection;
- a limited x64 IAT hook backend.

The current typed service registry contains file, module and memory operations. The negotiated `FeatureSemanticAdapters` bit currently gates that typed host-service path; it must not be interpreted as proof that GTA engine semantic adapters are implemented.

The current remote hook backend supports only the explicitly described Win64 no-argument `uint32_t` IAT signature with before/after notification. It does not provide inline detours, arbitrary signatures, replace policy, or an x86 callback address executable in the VCS process.

The VCS target profile validates the current executable and contains selected SCM, DAT, streaming and image-loading entry points plus verified entity vtable locations. Most entity vtable slots are intentionally unnamed until their function bodies and calling contracts have been verified. This is not yet a vehicle/physics/RenderWare API.

## 3. Required architecture

### 3.1 Target profile and capability registry

Every adapter must bind to a validated target profile, not to an assumed executable name or a raw address supplied by a worker.

A profile entry must identify:

- target image identity and supported build;
- validated code/data ranges;
- function signature and calling convention;
- required thread/context;
- structure schema version and field semantics;
- capability dependencies and failure behavior.

A profile that does not validate must expose no engine operations. Unknown or partially verified functions must remain unavailable rather than being guessed from nearby addresses or vtable indices.

### 3.2 Opaque engine object handles

Engine objects must cross the bridge as host-owned opaque handles, never as pointers.

A handle must include or resolve to:

- a stable token and generation;
- an object kind (entity, physical, ped, vehicle, wheel, render resource, etc.);
- host-side lifetime validation;
- invalidation on destruction, world reset or profile shutdown.

The host validates the handle on every operation. Reused object addresses must not make an old handle valid again.

### 3.3 Versioned semantic data

Expose explicit, versioned data contracts rather than copying native C++ structures.

Initial candidate schemas:

- base entity snapshot: identity, model, transform and lifecycle state;
- physical snapshot: velocity, mass-related values and collision state;
- ped snapshot: occupant and player-related state needed by supported operations;
- vehicle snapshot: subtype, health, handling values and wheel descriptors;
- collision/impact event: participating handles, contact data and validated scalar values;
- render-resource descriptor: opaque resource identity and supported operations.

Every field needs a documented unit, coordinate space, valid range, optionality and target-profile support. A field that cannot be translated faithfully must be omitted or reported unsupported; it must not be filled with a guessed equivalent.

### 3.4 Host-owned engine operations

Engine calls execute in the x64 game process through native adapters. Workers request stable operation IDs with typed arguments and receive typed results/statuses.

Operations must declare:

- schema and method version;
- argument/result types and bounds;
- allowed thread/context;
- synchronous or queued execution;
- reentrancy and timeout policy;
- object/resource lifetime requirements.

The first useful operation families should be read-only object inspection and lifecycle queries. Mutating operations (damage, repair, handling, wheel/force changes and render-resource updates) are added only after the relevant VCS semantics and safety conditions are verified.

### 3.5 Host-owned hooks and events

The x64 host owns every detour and calls only x64 code. A worker callback is a data notification, not a detour address.

A hook/event descriptor must identify the target profile, validated function, exact x64 signature, event schema, thread context and failure policy. Unknown signatures or unsafe contexts fail registration without patching code.

The host must never synchronously wait for a worker while holding engine, loader, render, physics or hook-registry locks. High-frequency callbacks must be nonblocking and bounded.

### 3.6 Control plane and data plane

RPC is appropriate for registration, configuration, metadata, infrequent queries and lifecycle operations. It is not appropriate for a synchronous round trip per vertex, contact point or physics substep.

If a supported adapter needs high-frequency exchange, use a separately designed bounded shared-memory data plane (for example, versioned ring buffers with sequence numbers, ownership rules, backpressure and loss accounting). The x64 host remains authoritative for game state and applies validated commands at safe native points. No shared-memory format may contain process pointers or compiler-native object layouts.

## 4. Compatibility classes

Each discovered legacy dependency must be classified separately:

| Legacy dependency | Required treatment |
|---|---|
| File/path access | Existing path translation and VCSFS services where the API is covered |
| Ordinary Win32/CRT behavior | Native worker behavior; path APIs translated only where explicitly supported |
| Executable identity and code signatures | Validated source-ABI profile or an explicit compatibility shim; never pretend the x64 VCS image is a 32-bit classic executable |
| Hard-coded engine addresses | Semantic mapping to validated host operations; raw addresses are not portable |
| Engine objects and vtables | Opaque handles plus versioned field/method schemas |
| Inline hooks | Host-owned x64 detours with exact signatures and validated contexts |
| RenderWare and mutable geometry | Dedicated host-side resource adapter; no raw x86 RenderWare pointers |
| Timing-sensitive physics | Native host integration or a bounded data plane, not per-operation synchronous RPC |

A plugin that has no bridge exports and expects direct access to a classic 32-bit game image is not made compatible by loading it into the current worker. Such plugins remain in scope for the compatibility goal, but require a deliberate compatibility path for the engine contracts they actually use. Depending on the contract, this may require x86 ABI shims in the worker, x64 host-owned engine adapters, a renderer/resource adapter, event translation, or a carefully bounded compatibility runtime. There is no universal safe thunk for arbitrary legacy machine code, so support must be built by dependency class and verified against representative mods.

## 5. C1 reference-mod inventory (static binary observations)

The following user-supplied third-party binaries were inspected locally as compatibility samples. The binaries themselves, their code, assets and implementation are not included in this repository. These observations identify external contracts to support; they are not permission to copy or redistribute either mod.

### Proper Vehicle Damage (legacy x86 ASI)

- PE32 / x86 DLL image; preferred image base `0x10000000`; no exported bridge entry points were found.
- Imports include Win32 process/memory, file, threading and synchronization functions, plus USER32, SHELL32 and IMM32 APIs.
- Embedded identification strings explicitly recognize classic GTA San Andreas 1.0 US, Vice City 1.0 and GTA III 1.0 executable variants and include an unsupported-executable path.
- Binary strings indicate engine-facing collision/impact, melee, repair, wheel/tyre-force and vehicle-damage integration, alongside a Jolt-based vehicle/physics implementation and an editor UI.
- Compatibility implications: executable/profile translation, engine object and vehicle semantics, collision/impact events, safe host-owned hooks, mutation APIs and a bounded high-frequency physics data path. These requirements cannot be satisfied by the current file/module/memory services alone.

### ProperShaders (San Andreas alpha ASI supplied for analysis)

- PE32 / x86 DLL image; preferred image base `0x10000000`.
- Imports `d3d9.dll` (`Direct3DCreate9`, `Direct3DCreate9Ex`) and `d3dx9_43.dll` functions for effects, textures, shader constants and matrix/vector operations, in addition to Win32/UI APIs.
- Exports a substantial `PS_*` API for renderer state, world/vehicle pipelines, depth/deferred buffers, lighting, feature queries and settings reload; it also exports `ML_AddJsonFile` and `ML_RemoveJsonFile`. Dependent plugins may rely on these exports, so compatibility includes preserving or translating the public API contract, not just starting the ASI.
- Embedded resource/configuration strings identify shader binaries (`.cso`), textures (`.dds`), configuration files and D3D9 proxy/depth-buffer behavior.
- Compatibility implications: Direct3D device/proxy lifecycle, renderer-thread-safe host hooks, shader/effect and texture resource translation, RenderWare-to-host-renderer integration, file/config overlays, and a versioned x86-facing export shim for dependent plugins. The exact VCS renderer backend and equivalent resource semantics must be verified before implementation; D3D9 symbols alone do not prove that VCS uses a compatible D3D9 device.

### What this inventory does and does not establish

These are static PE/import/export/string observations. They do not prove successful runtime behavior, exact hook targets, every structure layout, every supported classic executable revision, or the complete semantics of either mod. Those details require independent target analysis and tests. The inventory is intentionally about compatibility requirements, not a reconstruction of third-party source code.

## 6. Implementation sequence

1. **C1 — dependency inventory:** record PE architecture, imports, exports, executable assumptions, engine-facing behavior categories and unknowns. Keep third-party binaries and implementation details out of the repository.
2. **C2 — profile audit:** verify the VCS target profile and identify the first engine functions/structures whose semantics can be proven from the VCS executable.
3. **C3 — read-only semantic API:** implement target capability discovery, opaque handles and versioned snapshots for the first verified object classes.
4. **C4 — event/hook layer:** add host-owned hooks for a small number of verified signatures and safe execution contexts, with deterministic teardown tests.
5. **C5 — mutation and performance path:** add only proven operations and, where required, a separately tested shared-memory data plane.
6. **C6 — compatibility fixtures:** test schemas, stale handles, invalid objects, unsupported profiles, callback pressure, thread restrictions, shutdown and failure recovery without depending on an unverified third-party binary.

Each stage must have native tests and CI verification before the next stage is merged. A green CI result does not replace the eventual in-game acceptance test.

## 7. Reverse-engineering and authorship boundary

Third-party plugins are external copyrighted works. Static inspection may be used only to identify compatibility requirements and observable binary contracts. Do not copy or publish their implementation, include their binaries in the repository or release packages, or claim their authorship. Implement independent, documented adapters based on verified engine semantics. Any use of third-party source or assets requires separate permission and license review.

## 8. Current conclusion

The bridge foundation is real and useful, but it is not yet a transparent compatibility runtime for legacy x86 engine plugins. The project goal remains support for representative engine-dependent mods, including vehicle/physics and graphics/rendering plugins. The next milestone is to turn the two reference-mod inventories into independently testable capability requirements, then audit the VCS renderer and engine profiles before implementing read-only semantic APIs, renderer/resource translation, and safe host-owned hooks. Mutating physics and rendering paths follow only after their target semantics and execution contexts are verified.
