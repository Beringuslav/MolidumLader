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

### 6.5 Current implementation status — implementation baseline present, compatibility incomplete

The overlay path has advanced beyond the earlier bootstrap-only state:

- The VCS bootstrap tracks D3D9 device instances and generations and installs host-side hooks for `CreateDevice`, `Present`, `Reset`, and `Release`. Active Present dispatches are tracked so a retiring device is not finalized while a frame callback is in flight.
- On successful device creation, the bootstrap attempts to attach the game's focus/device window to the shared input subclass.
- The bootstrap resolves and pins `std.vcsasi.dll`, calls its `VCSML_OverlayRender(IDirect3DDevice9*)` export from the Present path, and uses `VCSML_OverlayAttachWindow(HWND)` to connect window input. The renderer is therefore connected to the game's D3D9 frame path; it is not merely an unreferenced helper.
- `OverlayRegistry` provides generation-scoped ownership, visibility, z-order and input-capture arbitration. `DrawListStore` provides bounded double-buffered draw-list storage with reader leases and owner cleanup. The input queue/router and chain-safe window subclass translate keyboard, text and mouse messages into pointer-free events.
- The x86 facade exposes versioned overlay registration, visibility, capture, input polling, draw-list submission, texture creation/chunked upload/destruction and unregister operations through the RPC service layer. Overlay and texture handles are opaque generation-scoped tokens; HWNDs, COM pointers and x86 addresses are not serialized.
- Draw-list version 2 adds indexed triangle meshes with 16-bit indices, per-vertex `0xAARRGGBB` color and normalized UVs, per-command clip rectangles in overlay-local pixel coordinates, and an opaque texture handle. Version 1 primitive/text draw lists remain accepted for compatibility.
- The host texture store accepts row-major RGBA8 textures up to 2048x2048 and 4 MiB each, with a 16 MiB aggregate storage budget and 256 resource slots. Uploads are sequential chunks of at most 32 KiB. D3D9 textures are created lazily on the render path as managed A8R8G8B8 resources; the CPU copy is retained for device recreation and resources are removed with their owning overlay/worker.
- The window input path now broadcasts focus-gained/focus-lost lifecycle events to every visible overlay and emits mouse-leave events. Losing OS mouse capture clears only mouse capture, leaving keyboard/text capture independent; focus loss still clears all capture classes. Focus broadcasts use a fixed-capacity snapshot and do not allocate in the window procedure. Committed `WM_IME_CHAR` characters join the ordinary UTF-16 text event path.
- The host D3D9 renderer consumes validated version-1 primitives/text and version-2 indexed triangle meshes, preserves painter order, applies per-mesh scissor rectangles, resolves overlay-owned textures and captures/restores a D3D9 state block.
- The header-only C++ `vcs_bridge/overlay_draw_list_builder.hpp` helper constructs bounded version-2 mesh lists, checks vertex/index/clip/texture-handle inputs and validates the finished byte stream. Its test fixture is compiled and run in both x64 and x86 CI configurations. It accepts 16-bit indices; callers using 32-bit index streams must split/rebase them before submission.
- The header-only `vcs_bridge/imgui_draw_data_adapter.hpp` template translates ImGui 1.71+-style draw-data fields into the bounded mesh builder: display position/scale, clip rectangles, packed vertex colors, texture handles through a caller-supplied resolver, and both 16- and 32-bit index streams (split/rebased to 16-bit meshes). It ignores the ImGui reset-render-state callback and rejects other user callbacks. The x64/x86 runtime tests use mock structures matching the ImGui data layout, and compile-only checks use pinned upstream Dear ImGui 1.91.9b headers on both architectures. A separate x64 integration fixture builds real upstream ImGui draw data with triangle and font-text commands, uploads the actual RGBA font atlas through the bounded CPU texture-store API, and resolves its generation-scoped handle. It does not create a D3D9 texture or render through the game's Present path.

This is a real shared overlay baseline with a bounded ImGui draw-data adapter, but it is **not equivalent to general Dear ImGui or arbitrary D3D9 compatibility**. The draw-list contract is MolidumLader's own bounded format; it does not accept native `ImDrawData` across RPC, ImGui context pointers, plugin-owned COM objects, arbitrary callbacks, shader/effect state or plugin D3D9 callbacks. The adapter is templated against the ImGui 1.71+ data layout, has mock-layout unit coverage and compile-only checks against pinned upstream 1.91.9b headers on x64/x86. A real upstream ImGui 1.91.9b fixture also generates triangle and font-text draw data and uploads its RGBA atlas through the CPU texture store on x64. The D3D9 texture store now has a dedicated fake-COM integration test for `Resolve`: device-specific texture creation, RGBA-to-A8R8G8B8 upload with padded pitch, same-device cache reuse, recreation after device change, failed-lock retry, and deferred render-thread release. This verifies the texture-store COM contract without claiming a real GPU draw. Actual texture sampling and drawing through the game's Present hook, plus in-game validation, remain outstanding. The plugin still supplies texture-ID mapping and calls the texture API; arbitrary user callbacks are rejected.

The overlay implementation also does not by itself translate the engine-facing renderer assumptions of ProperShaders. Its D3D9 imports and ImGui-related strings establish dependencies to investigate, not proof that the VCS renderer exposes the same device, resources, render states or callback timing.

### 6.6 Remaining overlay and renderer work

The following work is still required before a legacy menu-driven plugin can be declared compatible:

- Cross-thread window attachment is marshalled to the owning thread with a thread-specific `WH_CALLWNDPROC` hook and a bounded synchronous private message; the subclass is installed only from that thread. Verify the actual VCS window/message-pump behavior in-game, including timeout and cleanup if the owner thread stops pumping before attachment completes.
- Add explicit integration tests around the complete bootstrap-to-`std.vcsasi` render/input path. Existing unit tests cover registry arbitration, draw-list storage/validation, input translation and subclass forwarding separately; they do not prove the full in-game chain.
- Add target-backed tests for device loss/reset and in-flight draw-list leases. The texture store retains RGBA8 CPU data, uses managed D3D9 textures and recreates a texture when the active device identity changes; this still needs validation against the actual game's Reset/Release behavior.
- Extend the version-2 draw-list/resource ABI only through versioned descriptors and opaque resource handles. Do not pass D3D9 COM pointers or ImGui native structures across the x86/x64 boundary.
- Extend the real Dear ImGui 1.91.9b fixture to cover the host D3D9 texture `Resolve` path and verify actual rendering through the game's Present hook. The current fixture validates upstream draw-list generation/conversion and CPU atlas upload only. Custom draw callbacks remain unsupported; multi-viewport windows, DPI transitions, cursor shape, full IME composition and third-party backend behavior remain open.
- Add full IME composition and cursor-shape support; committed `WM_IME_CHAR` is routed as text, but composition strings, candidate-window state and cursor-shape requests are not yet exposed.
- Verify that input capture, focus loss, window deactivation, subclass chaining, multiple overlays and worker shutdown never block Present or the window procedure on synchronous worker IPC.
- Keep each overlay independently owned. Unregistering one worker must not clear another worker's overlay, draw list, capture state or window integration.

The current implementation supports an extensible overlay transport and a limited host renderer. It does **not** yet prove that ProperShaders' menu, a third-party ImGui menu, or Proper Vehicle Damage's editor can render and receive input correctly in VCS.

## 7. Implementation sequence

1. **C1 — dependency inventory: completed as a static reference-mod inventory.** The current record covers the observed PE32 architecture, imports/exports, executable assumptions and broad engine/UI dependency classes for Proper Vehicle Damage and ProperShaders. Runtime semantics and exact hook contracts remain unverified.
2. **C2 — target-profile and renderer audit: partially implemented.** The VCS profile validates the target image and selected SCM/resource entry points and verifies entity vtable locations. The D3D9 bootstrap tracks device creation, Present, Reset and Release and connects the overlay renderer/input subclass. The semantic meaning of most entity vtable slots, full window-thread behavior and the plugin-facing renderer contract still require verification.
3. **C3 — read-only semantic API: partially implemented.** The host tracks generation-checked handles for 22 profiled entity types and exposes paged enumeration, basic-info (kind/model index), position and full transform reads to x86 bridge clients and explicit legacy x86 adapters. Position and transform use typed RPC with opaque handles; the transform contains three basis vectors and position (12 floats), read from the verified inline CMatrix. The x86 client, host IPC fixture and 32-bit legacy-worker adapter fixture cover typed decoding, opaque-handle preservation and plugin-scoped service routing; unavailable profile/handle reads remain non-fatal to plugin startup. Physical, ped, vehicle-specific and mutation APIs are not exposed yet; live-game behavior still requires acceptance testing.
4. **C4 — event/hook layer: baseline only.** RPC callbacks and host-owned IAT hooks exist for the explicitly supported Win64 no-argument `uint32_t` signature with before/after notification. This does not provide arbitrary signatures, bridge-managed inline hooks, safe synchronous replacement callbacks or the engine event set required by vehicle/physics mods.
5. **C5 — mutation and performance path: not implemented for legacy vehicle/physics compatibility.** No verified VCS vehicle damage/repair/wheel/force semantic API or bounded high-frequency physics data plane is exposed yet.
6. **C6 — compatibility fixtures: partial.** Protocol, callback, hook, target-profile, entity registry, overlay registry, draw-list, input translation and window-subclass unit fixtures exist. Add target-backed semantic fixtures, end-to-end bootstrap/render/input tests, and failure/concurrency tests for the engine adapters.
7. **C7 — shared overlay runtime: version-2 geometry/resource and template ImGui adapter baseline implemented, acceptance incomplete.** The x86 overlay facade, host registry, bounded draw-list store, input routing/window subclass and D3D9 renderer are connected to the bootstrap Present/device path. Version 2 adds indexed triangle meshes, per-command clipping and overlay-owned RGBA8 textures. The template adapter translates ImGui-layout draw data; upstream 1.91.9b headers compile on x64/x86 and a real x64 ImGui draw-data/font-atlas CPU-upload fixture passes. A dedicated fake-COM test covers the D3D9 texture Resolve/upload/cache/recreation path. The B7 x86 fixture now keeps a visible panel, text label and textured triangle alive through Present until worker shutdown, providing an end-to-end in-game renderer check. The fixture deliberately leaves input capture at the registry's default `CaptureNone`; the host's worker-owner teardown removes the draw list, texture and overlay even when the worker does not issue cleanup RPCs. Actual game rendering, full input integration, target-backed device-reset validation and third-party menu acceptance remain open until the live-game test is reviewed.

Each stage must have native tests and CI verification before the next stage is marked complete. A green CI result does not replace the eventual VCS in-game acceptance test.

## 8. Reverse-engineering and authorship boundary

Third-party plugins are external copyrighted works. Static inspection may be used only to identify compatibility requirements and observable binary contracts. Do not copy or publish their implementation, include their binaries in the repository or release packages, or claim their authorship. Implement independent, documented adapters based on verified engine semantics. Any use of third-party source or assets requires separate permission and license review.

## 9. Current conclusion

The bridge foundation is real and useful, but it is not yet a transparent compatibility runtime for legacy x86 engine plugins. The project goal remains support for representative engine-dependent mods, including vehicle/physics and graphics/rendering plugins. The next milestone is to extend the read-only semantic layer only where target layouts and call contexts are verified (physical, ped and vehicle data), and to complete renderer/input integration and safe host-owned hooks. Mutating physics and rendering paths follow only after their target semantics and execution contexts are verified.


## Verified target binary and entity layout notes

The supplied `gta_vcs.exe` was inspected directly. Its PE32+ image matches the target profile's machine, timestamp, image size and entry point checks. The SHA-256 observed during this audit is `e8805d4fbb57817c6f020e9368e079344eae70d9c0323878696f123d7b4f88b7`.

The `CEntity` constructor at RVA `0x69F950` writes the profiled `CEntity` vtable and initializes the 32-bit flag words at `+0x60` and `+0x64`, the signed 16-bit field at `+0x6C` to `-1`, and pointer-sized fields at `+0x58` and `+0x70` to null. The virtual teardown path reads the signed field at `+0x6C` and sends it through the model-info lookup/release path, independently corroborating that it is the model index. Other fields and flag bits remain unnamed until their use sites are identified. These observations are not a complete `CEntity` layout and must not be used to write into game objects.

The entity helper layer checks readable memory before inspecting an object vptr, classifies the 22 exact RTTI/vtable-profiled entity types, reports their verified vtable slot counts, and can resolve a slot to an executable function address only after checking the vtable slot, target image range and executable page. It also provides a read-only model-index accessor. These are inspection primitives, not an engine-object lifetime API: `VirtualQuery` does not provide an engine-owned reference or prevent the game from destroying an object concurrently. Callers must still use a stable object on a verified game thread. The classifier and resolver do not call virtual methods or expose raw object pointers across the bridge. The separate low-level `CallVirtual` helper remains caller-controlled and must not be used until the exact slot signature, object lifetime and game-thread context have been verified. No meanings are assigned to unverified slots, flags or fields. The generation-checked entity lifecycle API provides paged enumeration and basic-info queries (kind and model index), while typed x86 RPC also exposes position and full transform reads through opaque generation handles. Position and transform reads are guarded by target-profile and readable-memory checks; transform values are checked for finiteness. Physical, ped, vehicle-specific and mutation semantics remain unimplemented.


## Game-thread dispatch gate

The host now has a bounded synchronous dispatcher for engine-facing bridge work. Requests from worker threads are queued, wake the game window with `WM_NULL`, and are executed by the window subclass or D3D9 Present pump. The queue is bounded to 64 requests; a pump handles at most eight per pass. Queued work has a 230-second default deadline, and a timed-out request is cancelled before its caller-owned context can be released. Work already executing is allowed to finish so callback context cannot become dangling.

The dispatcher is deliberately **not enabled merely because a window exists**. It first compares the window-owning thread with the thread that calls the VCS D3D9 Present callback. Engine-facing work remains disabled if those thread IDs differ; the mismatch is logged once. This avoids guessing that an arbitrary worker, window, or render thread is safe for engine access. The equality check is a runtime gate, not proof that every engine function is thread-safe; each adapter still needs a verified call context and ABI. The in-game test must confirm the target's actual thread relationship before any engine RPC service is enabled.


## Verified entity lifecycle tracking baseline

The target profile now resolves the `CEntity` constructor at RVA `0x69F950` and base destructor body at RVA `0x69FF30` from unique code signatures and exact `.pdata` function ranges. Their unwind metadata is also checked (constructor: handler flags 2, 19-byte prologue, 5 unwind codes; destructor body: handler flags 3, 19-byte prologue, 5 unwind codes). The 14-byte hook prologues are verified against the executable before patching.

RTTI class-hierarchy metadata confirms that all 22 profiled concrete entity types inherit from `CEntity` (with `CEntity` itself present in its own hierarchy). The target profile checks this relationship rather than assuming it from class names.

The base `CEntity` vtable slot 1 is at RVA `0x3B121D` and jumps to RVA `0x69FFB0`. It has the same 23-byte x64 `(this, flags)` scalar-deleting-destructor prologue and `.pdata` metadata (no language handler, 23-byte prologue, 5 unwind codes) as the 21 derived-class slot-1 thunks. The prior 44-byte/`0x3A7588` description was an indexing error: RVA `0x3A7588` is `CEntity` slot 3, not its destructor slot. The base slot 1 is validated with the same scalar-deleting-thunk validator but deliberately left unpatched because its target calls the base destructor body at RVA `0x69FF30`, which is already hooked as the fallback. The 21 derived slot-1 thunks are patched to unregister before derived destruction begins.

At runtime, `std.vcsasi` pins itself before installing the constructor hook, base-destructor fallback hook and per-vtable deleting-destructor detours. The base constructor hook records a pending object; the render-thread registry may initially publish it as the profiled base `Entity` type, then refresh the stable handle's kind when the derived vtable becomes visible. Unknown worker-thread vtables remain pending for a bounded grace period. Basic-info, kind and snapshot queries refresh base-`Entity` entries against the current profiled vtable. Scalar-deleting-destructor detours invalidate the handle before derived destruction starts; the base-destructor hook is an idempotent fallback. The registry never returns raw object pointers through its public handle/snapshot interface.

The registry finalizes pending objects on the confirmed game window/Present thread even when the base constructor ran on a worker thread. If a worker-created object's vtable is temporarily unknown, its pending entry is retained for up to 120 render frames; same-thread unknown objects are rejected immediately. Because the hooked constructor is the base `CEntity` constructor, a worker-created object may first be classified as the base `Entity` type and later receive its derived vtable. Basic-info, kind and snapshot queries reclassify base-`Entity` handles and refresh their stored kind when a verified derived vtable appears. The base constructor initializes the model-index field to `-1`, so an early read is a valid base value rather than an uninitialized derived field. Destructor hooks remove pending or active entries before teardown. The registry exposes local handle, kind, model-index and snapshot primitives. The x86 bridge exposes paged enumeration, basic-info, position and transform reads through typed RPC and opaque generation handles; raw engine pointers are never transferred. Position and transform services are guarded by the active target profile, generation-checked handles and readable-memory checks; transform values must be finite. Physical, ped, vehicle-specific and mutation services remain unimplemented. Objects that already existed before the hooks were installed are not discovered by this lifecycle path, so complete world coverage still requires a validated pool/enumeration source or proof that installation precedes entity creation. The bridge RPC tests exercise the typed x86 client, paging, basic-info, position and transform decoding against deterministic host fixtures. The target's actual thread relationship, entity coverage and hook behavior still require the later in-game acceptance test.


## Original Mod Loader parity audit — CLEO scripts and plugins

This section records a source-level comparison against the original LINK/2012
`std.asi`. It is a compatibility requirement, not a claim that CLEO script
execution is already available in VCS 20th Anniversary Edition.

### Original behavior that must be preserved where the target runtime exists

The original `src/plugins/gta3/std.asi/asi.cpp` declares these file extensions:
`asi`, `dll`, `cleo`, `cm`, `cs`, `cs3`, `cs4`, and `cs5`.

Its behavior is split into two distinct categories:

- Native modules (`.asi`, `.cleo`, and the special `d3d9.dll` case) use the
  module behavior mask and the `ModuleInfo` lifecycle. The loader discovers
  the main CLEO ASI and already-loaded `.cleo` modules, then applies the
  original per-module import/path translators.
- CLEO scripts (`.cs`, `.cs3`, `.cs4`, `.cs5`, and `.cm`) use a
  separate script behavior mask and `CsInfo` registry. `CsInfo` records the
  compatibility version, mission classification and path-translation base.
  Install adds the file to the script registry; uninstall removes it; a
  rescan/reinstall does not load it as a native DLL.

The original `args_translator/hacks/FindCleoScripts.hpp` is a separate,
essential part of this behavior. It intercepts CLEO's `FindFirstFileA`,
`FindNextFileA`, and `FindClose` search sequence for versioned `*.cs*`
patterns. It preserves real filesystem results and appends eligible scripts
from the Mod Loader registry through tracked pseudo-search handles. It filters
scripts by requested CLEO compatibility version and excludes custom missions
from ordinary script enumeration. `.cm` and scripts classified as missions
remain distinct from ordinary CLEO scripts. This is not equivalent to merely
redirecting `FindFirstFile` paths.

### Current VCS implementation gap

At the audited branch head, `plugins/vcs/std.vcsasi/vcsasi.cpp` exposes only
`asi`, `dll`, and `cleo` in `g_module_extensions`. It has no equivalent
`CsInfo` registry, no script behavior mask or install/uninstall lifecycle,
and no equivalent of the original CLEO search-injection hook. Its current
`FindFirstFileA/W` redirects resolve module-local and registered mod search
directories; they do not merge registered CLEO script entries into a CLEO
runtime's search results.

There is an additional architecture boundary: the current x86 module path
requires explicit VCSML bridge exports. A conventional PE32 `.cleo` module
without those exports is therefore not made executable merely because the
extension is recognized. The original implementation loaded `.cleo` modules
inside a 32-bit game process and also discovered modules already loaded by
CLEO. That lifecycle cannot be copied literally into the x64 process.

### Required adaptation before claiming parity

1. Keep native-module handling and CLEO script handling separate. Do not send
   `.cs*` or `.cm` files through PE architecture checks or `LoadLibrary`.
2. Reproduce the original script metadata semantics: `.cs` version none,
   `.cs3`, `.cs4`, and `.cs5` version filtering, `.cm` custom missions,
   CLEO-folder path rules, and mission/subfolder classification.
3. Implement a bounded, thread-safe search-session abstraction for the
   target CLEO runtime. It must merge physical search results with eligible
   VFS/Mod Loader script entries, preserve Win32 enumeration semantics and
   close/retire every search session safely. Do not reuse the original
   pointer-as-HANDLE pseudo-handle technique without a 64-bit-safe handle
   registry and collision protection.
4. Identify and validate whether the VCS target has a compatible CLEO runtime
   and which exact search APIs/ABI it uses. If no such runtime is present,
   retain script files as discoverable resources but report script execution
   as unsupported; do not claim that they ran.
5. For `.cleo` native plugins, provide a real x86 compatibility route or a
   native x64 port/adapter that implements the required CLEO/plugin contract.
   Do not treat the presence of VCSML bridge exports as equivalent to general
   legacy CLEO compatibility.
6. Add tests for extension classification, script metadata, version filtering,
   mission exclusion, mixed physical/VFS enumeration, duplicate names,
   concurrent searches, early `FindClose`, refresh/uninstall during an open
   search, and x86/x64 ABI boundaries. Live-game testing must then verify the
   actual target CLEO runtime and script execution.

The uploaded RagDoll sample is a GTA San Andreas compatibility reference only.
Its presence does not establish that the VCS target has a CLEO runtime, and it
must not be used to infer or copy a third-party implementation. The correct
project requirement is to preserve the original Mod Loader's script and module
semantics and adapt them to a verified VCS runtime contract.
