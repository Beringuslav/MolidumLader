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
- Binary strings indicate engine-facing collision/impact, melee, repair, wheel/tyre-force and vehicle-damage integration, alongside a Jolt-based vehicle/physics implementation and an editor UI. Its imports also include window-procedure subclassing and keyboard/mouse state APIs, so editor input and focus behavior are part of compatibility.
- Compatibility implications: executable/profile translation, engine object and vehicle semantics, collision/impact events, safe host-owned hooks, mutation APIs and a bounded high-frequency physics data path. These requirements cannot be satisfied by the current file/module/memory services alone.

### ProperShaders (San Andreas alpha ASI supplied for analysis)

- PE32 / x86 DLL image; preferred image base `0x10000000`.
- Imports `d3d9.dll` (`Direct3DCreate9`, `Direct3DCreate9Ex`) and `d3dx9_43.dll` functions for effects, textures, shader constants and matrix/vector operations, in addition to Win32/UI APIs.
- Exports a substantial `PS_*` API for renderer state, world/vehicle pipelines, depth/deferred buffers, lighting, feature queries and settings reload; it also exports `ML_AddJsonFile` and `ML_RemoveJsonFile`. Dependent plugins may rely on these exports, so compatibility includes preserving or translating the public API contract, not just starting the ASI.
- Embedded resource/configuration strings identify shader binaries (`.cso`), textures (`.dds`), configuration files and D3D9 proxy/depth-buffer behavior.
- Compatibility implications: Direct3D device/proxy lifecycle, renderer-thread-safe host hooks, shader/effect and texture resource translation, RenderWare-to-host-renderer integration, file/config overlays, and a versioned x86-facing export shim for dependent plugins. The exact VCS renderer backend and equivalent resource semantics must be verified before implementation; D3D9 symbols alone do not prove that VCS uses a compatible D3D9 device.

### What this inventory does and does not establish

These are static PE/import/export/string observations. They do not prove successful runtime behavior, exact hook targets, every structure layout, every supported classic executable revision, or the complete semantics of either mod. Those details require independent target analysis and tests. The inventory is intentionally about compatibility requirements, not a reconstruction of third-party source code.

## 6. Shared in-game UI and overlay compatibility

In-game configuration menus are a first-class legacy-mod dependency, not a feature unique to ProperShaders. Both inspected samples contain editor/UI-related code, and ProperShaders exposes a substantial runtime API whose settings are expected to be changed while the game is running. A compatibility result that loads a plugin but leaves its menu invisible, non-interactive or unable to update settings is incomplete.

### 6.1 Separate UI contract from renderer backend

The compatibility runtime must separate four contracts:

1. **Overlay lifecycle:** create/destroy, show/hide, focus, z-order, ownership and device-reset notifications. Each plugin keeps its own menu, state, labels, layout and configuration; MolidumLader must not replace those with a loader-owned menu.
2. **Input routing:** keyboard, mouse buttons, cursor position, wheel, text input, focus loss and window activation. Input is routed to the active overlay first only when it requests capture; otherwise the original game procedure receives the event unchanged. Capture must be released on hide, focus loss, module unload and device loss.
3. **Rendering contract:** frame begin/end, display metrics, clipping, texture/resource handles, draw data and device lifecycle. No raw x86 pointers, COM interface pointers, ImGui context pointers or compiler-native draw structures may cross the process boundary.
4. **Settings and persistence:** runtime changes remain owned by the plugin. The host provides only the documented file/path and lifecycle services; it must not silently reinterpret plugin settings or claim that a setting was applied when the plugin reports a restart requirement.

### 6.2 Legacy x86 UI execution boundary

The current x86 bridge is out-of-process. Therefore an x86 plugin cannot subclass the VCS x64 window with its own SetWindowLongA/W call, receive the game's native window messages directly, or use an x86 IDirect3DDevice9 pointer as if it were a VCS x64 renderer object.

A future compatibility path must provide an explicit x86-facing facade and a host-owned x64 implementation. The facade may expose only versioned, validated handles and serialized events/commands. All window hooks, renderer hooks, device resources and actual game-window interaction remain in the x64 process. IPC must be bounded and nonblocking on render/input-sensitive paths; a render callback must never wait synchronously for a worker while holding renderer or window-procedure locks.

### 6.3 Dear ImGui and Direct3D 9 compatibility

The ProperShaders sample imports D3D9/D3DX9 entry points and contains Dear ImGui-related runtime strings. This establishes a D3D9/UI dependency in that plugin; it does not establish that the VCS x64 game exposes a compatible D3D9 device or that its renderer can accept D3D9 resources.

The implementation must first identify and validate the actual VCS renderer, device lifecycle, presentation path, window ownership and supported resource-sharing mechanism. Only then can we select a backend. Candidate approaches to evaluate are:

- a host-native overlay renderer, with an x86 compatibility facade that translates supported UI draw data and input events;
- a deliberately scoped D3D9 compatibility device/proxy, if the VCS renderer and resource-sharing path make that viable;
- a separate UI surface composed by the host, if cross-process GPU sharing is supported and its synchronization can be proven safe.

These are alternatives to investigate, not claims that any is implemented or already compatible. A generic D3D9 proxy cannot be declared complete from the import table alone: COM interface methods, state blocks, textures, shaders, device loss/reset, presentation and plugin-specific render callbacks must be inventoried and tested.

### 6.4 Multiple overlays and input arbitration

The host must support multiple independently owned overlays without assuming that only one mod uses ImGui. Registration must be keyed by module identity and generation, not by plugin filename. Input arbitration must define deterministic priority, visibility, focus and capture rules. Unregistering or unloading one plugin must not remove another plugin's window hook, renderer callback, textures or input state.

At minimum, tests must cover:
- two overlays visible at once and deterministic draw order;
- keyboard-only, mouse-only and combined capture;
- forwarding uncaptured input to the game;
- focus loss, hide, unload and device-reset cleanup;
- stale overlay/resource handles and duplicate registration;
- bounded queue saturation and dropped-event accounting;
- worker timeout or crash without stalling the game render/input thread;
- no cross-process raw pointers or unbounded allocations.

### 6.5 Current implementation status

The VCS target bootstrap validates the main executable's Direct3DCreate9 import at IAT RVA 0x2597A78. The existing vcs_bootstrap.cpp then hooks IDirect3D9::CreateDevice (vtable slot 16) and IDirect3DDevice9::Present (vtable slot 17); BootstrapPresent is an existing host frame boundary and currently calls Loader::TickVcs before forwarding to the original Present method. This is useful verified D3D9 integration, not yet a reusable plugin overlay backend. The existing Present path does not expose per-plugin draw callbacks, a shared input-capture router, a device-state isolation contract or a remote x86 D3D9 COM facade. The current native plugin API and x86 RPC bridge do not yet expose a shared overlay lifecycle, input-routing or draw-data contract. The inspected vcsasi.cpp has no plugin-facing window-procedure/input registration path.


### 6.6 Source-level audit of the current D3D9 and input hooks

The current implementation has a narrower lifetime and ownership model than a reusable overlay backend requires:

- `BootstrapDirect3DCreate9` obtains the game's `IDirect3D9` object and installs `BootstrapCreateDevice` into vtable slot 16. The hook state is held in one global `g_create_device_hook`; there is no per-`IDirect3D9` instance registry or explicit handling for a second implementation with a different vtable.
- `BootstrapCreateDevice` forwards the original call and, on success, installs `BootstrapPresent` into `IDirect3DDevice9::Present` (slot 17). A single global `g_present_hook` is used. Once marked installed, later devices are treated as already covered without checking their vtable or runtime identity.
- The bootstrap does not currently hook `IDirect3DDevice9::Reset` (slot 16) or `IUnknown::Release` (slot 2), retain a device reference, track device generations, or expose a device-created/device-lost/reset lifecycle to plugins. It also does not preserve presentation parameters or identify the render thread beyond executing from the game's Present call.
- `BootstrapPresent` currently performs frontend-table/menu setup when ready, calls `Loader::TickVcs`, and forwards to the original Present. There is no per-plugin render dispatch, no D3D state save/restore boundary, and no resource registry with reset-aware destruction/recreation.
- The existing native menu input/draw detours target the VCS frontend's own menu-manager routines. They are not a general Win32 window-procedure hook and must not be reused as though they supplied arbitrary plugin overlay input.
- A source audit of `plugins/vcs/std.vcsasi/vcsasi.cpp` found no plugin-facing `WndProc` subclass, window-message registration, keyboard/mouse polling or D3D9 device/render callback API. Its `d3d9.dll` handling is a module-name/loading exception for proxy coexistence, not a D3D9 proxy implementation.

These observations are constraints for C7, not a reason to patch the current menu hooks in place. The overlay backend needs its own host-owned device registry and explicit lifetime protocol. It must install hooks transactionally, distinguish devices by stable host-side identity/generation, and avoid freeing hook state while a Present/Reset/Release dispatch is in flight. Device reset must invalidate GPU resources without invalidating plugin registrations; device destruction must retire resources and detach the device only after active dispatches have drained. Multiple-device and alternate-vtable behavior must be covered by fixtures before runtime enablement.

Input requires a separate host-owned window/input router. It must capture only registered overlay requests, preserve the original window procedure and forwarding behavior, and safely chain with other subclasses. The legacy x86 process receives serialized input events and capture acknowledgements only; it never receives the game's HWND/WndProc or native x64 pointers. Because synchronous IPC from a window procedure or Present can stall the game, capture decisions must be based on host-local state updated asynchronously, with bounded queues and explicit stale-state behavior.

Consequently, **legacy in-game menus and overlays are not yet supported by the bridge**. This remains a required compatibility milestone. Do not mark ProperShaders or other menu-driven legacy mods compatible until their menu can open during gameplay, render correctly, receive input without breaking game controls, and apply/persist settings according to the plugin's own behavior.

## 7. Implementation sequence

1. **C1 — dependency inventory:** record PE architecture, imports, exports, executable assumptions, engine-facing behavior categories and unknowns. Keep third-party binaries and implementation details out of the repository.
2. **C2 — profile audit:** verify the VCS target profile and identify the actual renderer, window ownership, presentation/device lifecycle, input path, and the first engine functions/structures whose semantics can be proven from the VCS executable.
3. **C3 — read-only semantic API:** implement target capability discovery, opaque handles and versioned snapshots for the first verified object classes.
4. **C4 — event/hook layer:** add host-owned hooks for a small number of verified signatures and safe execution contexts, with deterministic teardown tests.
5. **C5 — mutation and performance path:** add only proven operations and, where required, a separately tested shared-memory data plane.
6. **C6 — compatibility fixtures:** test schemas, stale handles, invalid objects, unsupported profiles, callback pressure, thread restrictions, shutdown and failure recovery without depending on an unverified third-party binary.
7. **C7 — shared overlay runtime:** implement the versioned overlay lifecycle/input contract, host-owned renderer backend and x86 facade only after the VCS renderer and cross-process resource path are verified; test multiple independent overlays and complete teardown.

Each stage must have native tests and CI verification before the next stage is merged. A green CI result does not replace the eventual in-game acceptance test.

## 8. Reverse-engineering and authorship boundary

Third-party plugins are external copyrighted works. Static inspection may be used only to identify compatibility requirements and observable binary contracts. Do not copy or publish their implementation, include their binaries in the repository or release packages, or claim their authorship. Implement independent, documented adapters based on verified engine semantics. Any use of third-party source or assets requires separate permission and license review.

## 9. Current conclusion

The bridge foundation is real and useful, but it is not yet a transparent compatibility runtime for legacy x86 engine plugins. The project goal remains support for representative engine-dependent mods, including vehicle/physics and graphics/rendering plugins. The next milestone is to audit the VCS renderer, window/input ownership and engine profiles before implementing read-only semantic APIs, renderer/resource translation, shared in-game overlays and safe host-owned hooks. Mutating physics and rendering paths follow only after their target semantics and execution contexts are verified.
