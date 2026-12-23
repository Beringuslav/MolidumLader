# VCS x86 bridge — extensible RPC design (Etap B)

Status: design specification plus implementation record. The original target design below is retained for architectural context; the current implementation status is summarized here so that planned capabilities are not confused with shipped behavior.

## Current implementation status

| Area | Current state |
| --- | --- |
| RPC v2 framing and negotiation | Implemented: version/feature negotiation, bounded payloads, typed values, request IDs, response schemas, and validation. |
| Multiplexing and timeout handling | Implemented: one reader, pending-request correlation, serialized frame writes, per-request deadlines, and best-effort CANCEL delivery. |
| Bidirectional callbacks | Implemented: registration tokens, bounded callback queue, dedicated dispatcher, callback responses, nested host RPC, and unregister/drain handling. |
| x64 host services | Implemented baseline: game-root/path resolution, VCSFS-aware file access, module metadata and module-local files, validated main-image/process-memory services, read-only entity paging/basic info, and overlay registration/input/draw-list/texture resources. |
| Remote hooks | Implemented baseline: x64 IAT hooks with before/after notification for the explicitly supported Win64 no-argument `uint32_t` signature. |
| Inline hooks and arbitrary signatures | Not implemented by the RPC host. Inline descriptors are recognized by the wire validator but rejected by the host; generic machine-code relocation and arbitrary function signatures are not available. |
| Semantic GTA III/VC/SA engine adapters | Deferred to Etap C. The bridge does not translate arbitrary legacy engine structures, vtables, hard-coded addresses, or x86 function pointers. |
| ABI and concurrency tests | Implemented in protocol, host/worker IPC, native module, and x86 fixture tests; live-game acceptance remains tied to the B7 runtime criteria. |

The bridge is therefore a functioning, extensible cross-bitness service boundary, not a transparent loader for arbitrary legacy x86 ASI/DLL files. The limitations in the final rows are deliberate compatibility boundaries, not claims of automatic legacy-plugin support.

## 1. Goals and compatibility

The existing x86 worker uses bridge ABI v1. Its exported module contract and the existing VCSML_BridgeHostAPI layout remain supported:

- VCSML_BridgeInitialize, VCSML_BridgeTick, and VCSML_BridgeShutdown keep their current signatures.
- The current v1 message header, message identifiers, payload layouts, and 64 KiB message limit are not reinterpreted.
- Existing v1 modules continue to use the current request/response services.
- New capabilities use an explicitly negotiated RPC extension. They are never inferred from a larger v1 structure or an unknown v1 message type.

The first implementation milestone is additive: define and test the v2 wire format and negotiation while keeping the v1 path operational. Later, v2 can be exposed through size-checked optional tail fields or a separately versioned extension table. The existing ABI version must not be silently changed.

The bridge is a cross-process service boundary, not a transparent x86 execution environment inside the VCS process. An x86 pointer, function pointer, C++ object, vtable, exception, or compiler-specific structure is never valid as an x64 process pointer.

## 2. Transport envelope

RPC v2 uses a distinct fixed-width envelope. All integer fields are little-endian. The receiver validates the complete header and payload length before allocating or dispatching a message. The current v2.0 implementation rejects extended headers; the field is reserved for a future minor version that implements safe extension skipping.

| Field | Width | Meaning |
| --- | ---: | --- |
| magic | u32 | Protocol signature, distinct from v1 if the wire layout differs. |
| major / minor | u16 / u16 | Negotiated protocol version. Unknown major versions are rejected. |
| header_size | u32 | Exactly 40 bytes in v2.0. Future extensions require a minor-version parser that can safely skip them. |
| message_kind | u32 | HELLO, REQUEST, RESPONSE, EVENT, CANCEL, or PROTOCOL_ERROR. |
| flags | u32 | Defined flags only; unknown mandatory flags cause rejection. |
| payload_size | u32 | Exact payload byte count, bounded by the negotiated maximum. |
| request_id | u64 | Nonzero for a request/response pair and for a callback EVENT that expects a result; zero for unsolicited events and connection control. |
| method_id | u32 | Stable numeric method identifier. |
| reserved | u32 | Must be zero in this revision. |

The initial negotiated payload ceiling remains 64 KiB, matching v1. Raising it requires explicit negotiation and bounded allocation on both sides. The transport is byte-stream based, so readers handle partial headers and payloads and writers serialize complete frames.

### Message kinds

- HELLO: protocol range, feature bits, worker identity, and supported limits.
- REQUEST: method ID, call flags, and typed argument payload.
- RESPONSE: matching request ID and method ID, status code, and typed result payload.
- EVENT: unsolicited host-to-worker notification, including callback delivery and lifecycle notifications.
- CANCEL: cancellation of a pending request or callback wait, identified by request ID.
- PROTOCOL_ERROR: connection-level failure with a stable error code. Malformed frames are not ordinary method failures.

The peers negotiate the highest mutually supported minor version and the intersection of feature bits. An unknown required feature fails negotiation; an unknown optional feature is disabled.

## 3. Typed calls and ABI descriptors

A method is identified by a stable numeric ID, not by a C++ symbol name or pointer. Each method descriptor defines:

- descriptor schema version and method ID;
- direction (worker-to-host or host-to-worker);
- call flags (synchronous, asynchronous, callback-capable, cancellable);
- argument count and each argument's type, direction, size, and alignment;
- result type and maximum encoded size;
- optional structure schema IDs and versions;
- thread-affinity requirements and timeout policy.

The initial value vocabulary is data-only: fixed-width signed and unsigned integers; IEEE-754 32-bit and 64-bit floating-point values; UTF-8 strings with explicit byte lengths; byte buffers with explicit lengths; arrays of supported values; structures described by schema ID/version and field IDs; and opaque bridge tokens for host-owned resources.

No raw pointer, size_t, compiler-dependent long, C++ class, STL container, exception object, vtable, or function pointer is serialized. Pointer-like resources cross the boundary only as opaque tokens whose ownership and lifetime are defined by the creating service.

### Structure evolution

A structure is encoded by schema ID, schema version, and field-ID/length/value records. Receivers validate required fields and skip unknown optional fields by length. Removing a field or changing its meaning requires a new schema version. Padding bytes and native compiler layout are never part of the wire contract.

For fixed-layout fast paths, the descriptor explicitly states width, alignment, packing, and byte order, with compile-time size/offset assertions in both x86 and x64 builds. A native C/C++ struct is not copied wholesale unless explicitly declared as a fixed wire structure.

### Results and errors

Every response carries a status independent of its result value. The initial status set includes success, unsupported method, unsupported schema, invalid argument, access denied, out of range, resource not found, busy, timeout, cancelled, host failure, and protocol failure. A successful zero, false, empty string, or empty buffer remains distinguishable from failure.

Errors may include a bounded diagnostic string, but callers branch on the numeric status code, not localized text.

## 4. Bidirectional callbacks

Callbacks are registered by the worker using a callback ID and descriptor. The host stores the registration against the worker connection and returns an opaque registration token. Unregistration invalidates the token and prevents new deliveries; in-flight deliveries are drained or cancelled before the worker is released.

The host delivers callbacks as EVENT frames. An event contains the registration token, callback ID, and typed arguments. The EVENT header uses the callback ID as method_id. Its request_id is the invocation ID: a nonzero value requires a RESPONSE with the same request_id and callback ID as method_id; request_id zero denotes a fire-and-forget notification. The response payload uses the ordinary ResponsePrefix followed by the callback's typed result sequence. There is no separate callback-result RPC method or duplicate invocation ID in the payload. Callback IDs are scoped to one worker connection and cannot be reused while an invocation is in flight.

The transport reader never executes plugin code. It validates and demultiplexes frames, then queues callback work to a dedicated callback executor. This allows a callback to call a host service without deadlocking the pipe reader. Callback execution is serialized by default; concurrent execution requires an explicit thread-safe declaration by the module.

Callback invocation has a deadline and cancellation path. If a callback times out, faults, or the worker exits, the host receives a defined failure and must not continue using callback-owned state. A callback never runs while a transport, worker-registry, or hook-registry lock is held.

## 5. Concurrency and request multiplexing

The current v1 implementation serializes a complete request/response exchange under one exclusive pipe lock. This supports its synchronous request model but prevents concurrent calls and cannot safely execute reentrant callbacks.

RPC v2 requires:

1. one transport reader per connection, responsible only for framing, validation, and demultiplexing;
2. a short-duration write lock protecting complete outbound frames;
3. a pending-request table keyed by 64-bit request ID;
4. one completion object per pending request, with timeout and cancellation;
5. a callback executor separate from the reader;
6. bounded queues and explicit backpressure;
7. shutdown that rejects new work, cancels pending requests, drains callback work, and only then releases handles and worker state.

Request IDs are monotonically allocated per connection and are not reused while pending. Unknown IDs, duplicate responses, mismatched method IDs, or invalid frame kinds are protocol errors. The host must not hold its global plugin or worker-list lock while waiting for an RPC result.

The v1 transport remains serialized. Multiplexing is enabled only after v2 negotiation; it is not retrofitted into the v1 byte stream.

## 6. Host services and semantic translation

A host method is a narrow service with a documented semantic contract. Initial service families should cover module/game metadata, VCSFS-aware file resolution and bounded file access, validated process/module memory inspection, logging, resource registration and lifetime, callback registration, and hook registration/removal.

Service implementations execute in the x64 process and validate every address, length, token, schema, and module lifetime. A worker request cannot bypass existing host-side range checks by supplying an arbitrary x64 pointer.

A service describes VCS behavior; it does not pretend that a GTA III/VC/SA engine object has the same layout or meaning in VCS. Where a legacy concept has a VCS equivalent, an adapter translates fields and semantics. Where no equivalent exists, the service returns UNSUPPORTED_METHOD or UNSUPPORTED_SCHEMA. Copying an x86 game structure into x64 memory is not a valid translation.

## 7. Hook execution on the x64 side

An x86 module cannot install an inline hook in the x64 process by sending an x86 detour address. The callback address exists only in the worker process and is never executable in the host.

The target hook API registers a data-described hook: target module identity and validated target address or symbol; supported hook kind and exact x64 calling-convention descriptor; argument and result descriptors; callback registration token; hook policy (before, after, or replace); reentrancy policy; and timeout/failure policy.

The x64 host owns target validation, instruction decoding, trampoline allocation, patching, instruction-cache handling, and uninstallation. The x64 detour runs in the VCS process. When the hook requires x86 plugin logic, the detour marshals only declared data fields to the worker callback and applies the returned action/result according to the hook descriptor.

This is not a universal thunk for arbitrary native signatures. Initial support is limited to explicitly implemented signatures and safe execution contexts. Hooks on latency-sensitive, loader, render, audio, or other restricted threads must not synchronously wait on an x86 callback unless the descriptor and host implementation prove that the wait is safe. Unsupported signatures, unsafe contexts, unknown instruction patterns, or unavailable callback workers fail registration without patching the target.

Hook removal prevents new entries, safely retires in-flight invocations, restores original bytes, releases trampolines, and invalidates callback tokens only after no detour can reference them.

## 8. Security, lifetime, and failure handling

The named pipe remains local-only and rejects remote clients. The host binds a connection to the worker process it launched and validates that process identity before accepting requests. Every payload is bounded and every variable-length field is checked for overflow and termination rules.

Worker termination, pipe closure, malformed frames, callback timeout, host shutdown, and module unload are separate failure paths. They complete pending calls with an explicit failure and must not leave a detour, callback token, thread, or module pointer referring to freed state.

The bridge does not grant arbitrary remote code execution. Memory services remain explicitly bounded and validated; hook operations require registered capabilities and host-side policy checks.

## 9. B0 audit — current ABI v1

The following describes the implementation at the Etap B starting point (branch Molidum, commit 58c83f97c6ffe61f380a71afbeb93f039e021b50). It is an audit of the existing code, not a claim that the v2 design is implemented.

### Wire and call flow

- The v1 wire header is 20 bytes: five 32-bit fields (magic, version, type, payload_size, request_id). The protocol magic is VCML, the wire version is 1, and responses set the high response bit in type.
- The v1 payload ceiling is 64 KiB. Message types are a fixed enum; there is no generic method ID, typed argument descriptor, result schema, or method registry.
- The x86 worker allocates a 32-bit request ID and performs a complete write-then-read exchange inside one exclusive SRW lock. Only one request/response can be outstanding on a worker connection. The request ID counter has no explicit wraparound handling.
- The x64 host starts one BridgeHostThread per worker. That thread reads one complete request, dispatches a fixed switch statement, and writes its response before reading the next request.
- Host responses and the shutdown command share the same byte stream. The host has a separate write lock so response frames and shutdown frames do not interleave.
- The worker's main thread runs the plugin Tick callback and polls for the host Shutdown command between ticks. A synchronous host-service call blocks that worker thread until its response arrives. While waiting, the worker recognizes Shutdown and defers it; there is no general unsolicited-event dispatcher.
- The only current host-to-worker control command is Shutdown. There is no host-initiated callback/event registry and no correlated callback-result path.

### Existing ABI surface

- The x86 DLL exports VCSML_BridgeInitialize, VCSML_BridgeTick, and VCSML_BridgeShutdown. These callbacks execute in the isolated x86 worker process, not in the x64 game process.
- VCSML_BridgeHostAPI is a size-prefixed ABI v1 table. The first three entries are log, read_game_file, and get_game_root; later services are optional tail fields guarded by the size member.
- Existing host services cover logging, game-root and module-path queries, VCSFS-aware game-file resolution/read, module-local file read/write, x64 executable/module metadata, and bounded main-image/module/process memory operations.
- The memory services transfer address values as 64-bit integers and data buffers as bytes. They do not invoke x64 functions and do not convert an x86 function pointer into an x64 callable address.
- The worker applies its path-import translation to supported Win32, CRT, D3DX, D3DCompiler, and BASS path APIs, including recognized dynamically resolved exports. This is a path compatibility layer, not a general RPC call translator.

### Lifetime, locking, and current tests

- The host creates a local-only named pipe with remote clients rejected, launches the worker process, completes the HELLO handshake, then starts the host request thread. The handshake identifies the module path; the current startup path does not establish a general authenticated RPC session or a negotiated method capability table.
- The worker loads the x86 DLL and its dependencies, runs initialization, periodically calls Tick, and invokes Shutdown before unloading on the normal stop path.
- If the worker process or host thread cannot be stopped safely, the host retains the worker state and handles rather than freeing state that may still be in use.
- Existing bridge integration tests cover the v1 handshake and service exchange, module/game path behavior, module-file persistence, initialization/tick/shutdown behavior, and rejection of an x86 DLL without the bridge exports.
- The workflow also runs separate x64 inline-hook unit tests. Those tests validate the existing x64 hook helper; they do not prove that an x86 worker can register or execute a hook in the VCS process.
- Current bridge tests do not establish concurrent outstanding RPC calls, host-to-worker callbacks, callback reentrancy, request cancellation, mixed-version negotiation, or bridge-managed x64 hook installation/removal. These remain Etap B work.

### B0 conclusions

The existing v1 path is a useful, working service tunnel and must remain intact. It is not yet a universal RPC system. In particular, adding callbacks on top of the current single-threaded read/write exchange would deadlock or race unless the transport is first changed to demultiplex frames and execute plugin callbacks away from the reader thread. Likewise, hook execution must be implemented as an x64-owned detour plus a typed callback contract; an x86 address cannot be installed as an x64 detour.

## 10. B2a — v2 transport upgrade

The first runtime migration keeps the existing exported VCSML_BridgeHostAPI v1 table and its service payload layouts unchanged. The host includes an optional RPC v2 offer in the existing v1 HELLO response. A new worker that recognizes the offer sends the v1 NegotiateRpcV2 control message; after a successful response, both sides switch that pipe to the v2 envelope. An older worker ignores the additional HELLO payload and continues using v1. A new worker receiving an empty HELLO response from an older host also stays on v1.

In this first transport step, the existing service message IDs are used as v2 method IDs and their existing payloads/results remain byte-for-byte unchanged. The v2 response envelope adds a status prefix around the legacy result bytes. This avoids changing the plugin-facing ABI while the dispatcher is migrated.

B2a was an intermediate checkpoint: it did not advertise optional feature bits and kept calls serialized under the existing worker pipe lock. B2b below supersedes that transport behavior by enabling request multiplexing only after the worker's response reader has started. Callback delivery, generic typed-value service descriptors, and bridge-managed hooks remain separate milestones.

## B2b — request multiplexing

After v2 negotiation, the worker starts one dedicated pipe reader. Calls from plugin threads allocate independent 64-bit request IDs, register pending completions, and serialize only outbound frame writes. The reader validates response frames and routes each result to the matching pending call. A late response for a request that already timed out is discarded; it cannot complete a different call.

The pending table and write path use separate locks. The reader never executes plugin code while holding the pending-table lock. Each call has a 30-second bounded response wait; timeout removes its pending entry and sends a zero-payload CANCEL frame. Cancellation is advisory in this milestone: the serial host dispatcher consumes CANCEL between service calls and does not preempt a service call already executing. Any late response is discarded by request ID. The host currently reads and dispatches requests in arrival order, returning correlated responses in that order. The worker nevertheless supports multiple outstanding calls and safely demultiplexes their responses; parallel host service execution and out-of-order responses are future extensions, not claimed by B2b.

The worker advertises FeatureRequestMultiplexing as required for its v2 upgrade, and the host advertises the same capability. If negotiation cannot provide it, the worker stays on the v1 transport. The dedicated reader owns all v2 inbound traffic, including shutdown events; the worker's main tick loop no longer polls the same pipe and races the reader. Shutdown stops the reader and waits for pending callers to drain before unloading the x86 module; if that bounded drain fails, the worker leaves the module mapped until its process exits rather than unloading code that may still be executing.

The x86 integration sample exercises this path with eight simultaneous plugin threads, each issuing eight game-root service calls. The IPC smoke-test host deliberately delays those service responses so calls overlap in flight. The complete workflow builds the worker for x86 and the host for x64 and runs the IPC test. This milestone proves concurrent client callers and request correlation, not callback delivery, generic typed-value services, or bridge-managed hooks.

## B3b — runtime callback registration lifecycle

The x86 worker exposes optional tail entries in the existing VCSML_BridgeHostAPI for registering and unregistering a callback handler. Existing ABI v1 fields retain their offsets; callers must check the extended structure size before using the new entries. Registration sends the versioned callback descriptor over RPC v2, receives a connection-scoped opaque token, and stores the worker-local handler only after the host accepts the registration. If local storage fails after host registration, the worker sends an unregister request as rollback. Unregistration verifies the local callback ID/token pair, asks the host to remove the matching registration, and removes the local handler only after success.

The x64 host keeps registrations per worker, rejects duplicate callback IDs, validates descriptor versions/flags/reserved fields, issues opaque tokens, and requires the exact token and callback ID for removal. The isolated IPC test host advertises FeatureCallbacks and exercises registration, EVENT delivery, callback execution, a nested GetGameRoot RPC, correlated result return, and unregistration. The production std.vcsasi host does not advertise FeatureCallbacks yet: it has registration bookkeeping but no general game-event source that can invoke worker callbacks. The worker therefore exposes the optional callback API entries only when the feature was negotiated. This is deliberate capability gating, not a claim that production callback delivery is complete.

## B3c — callback runtime capability boundary

The worker runtime has a dedicated pipe reader, a bounded callback queue, and a separate dispatcher that executes plugin callbacks outside the reader thread. The IPC smoke-test host exercises correlated callback EVENT delivery, nested host RPC, callback results, self-unregister rejection, and unregister while a callback is in flight. The worker removes a handler only after the host acknowledges unregister and waits for active executions to drain. Production integration and its first event producer are described in B3d.

## B3d — production callback event source

The production x64 host now advertises FeatureCallbacks and exposes the optional registration entries only after successful negotiation. Callback registrations may subscribe to the host's ReadGameFile request event with CallbackFlagOnGameFileRead. The event carries CallbackEventReadGameFileRequest as a typed UInt32 argument and uses the registered callback ID/token. This is a real event produced by the VCSFS-aware host service, not a registration-only stub.

The host waits for the correlated callback response while servicing nested RPC requests on the same worker connection. Nested requests use the ordinary validated host-service dispatcher, including callback unregister; they do not recursively emit another ReadGameFile event. Callback registrations are removed before the unregister response is sent, so no later service request can begin another delivery. The worker independently drains the active callback before returning from unregister.

The production event source currently covers ReadGameFile requests only. It does not claim that arbitrary game-loop, render, audio, or engine hook events are available. Additional event producers can use the same callback transport after their execution context and lifetime rules are defined and tested.

A callback delivery has a 30-second response deadline. If the callback response does not arrive, the host RPC loop fails closed; the host thread gives the worker a short shutdown grace period and terminates the worker if it remains alive without a functioning host dispatcher. On the worker side, any transport/protocol failure completes pending RPC calls and requests worker shutdown, so the x86 plugin does not continue ticking against a disconnected host. A normal host-requested shutdown is separately marked and is allowed to unwind without the failure termination path.
## B4a — descriptor-based host service registry

RPC v2 now exposes an optional `invoke_service` tail entry in VCSML_BridgeHostAPI. It accepts a service method ID, descriptor version, typed argument count and sequence, expected result count, and caller-owned result buffer. The entry is available only when RPC v2 is active; older ABI v1 fields and offsets remain unchanged.

The production x64 host dispatches registered service descriptors before falling back to the original fixed service switch. Each descriptor defines its method ID, descriptor version, argument count, payload/result bounds, and handler. The initial generic services are GetGameRoot, ResolveGameFilePath, and ReadGameFile. They use CallPrefix plus typed ValueHeader records and return typed results; file contents use ValueBytes. The x86 sample verifies all three methods, compares the generic path resolver with the fixed ABI v1 entry, and checks the byte-for-byte file payload. The fixed ABI v1 services remain supported unchanged. The production callback event source also recognizes typed ReadGameFile service requests, so callback delivery is not limited to the legacy fixed entry.

The x86 sample exercises the generic GetGameRoot service through the new API, and the IPC host verifies the same wire contract. This is the initial registry foundation; additional service families, memory/resource semantics, and hook registration remain separate B4/B5 work.
## B3a — callback wire contract

The callback wire contract defines fixed-width registration, unregistration, and event records without changing the existing ABI v1 prefix. Registration identifies a worker-local callback ID and a versioned descriptor; the host returns an opaque per-connection registration token. Callback EVENT payloads carry that token, callback ID, and a bounded typed-value argument sequence. The event header carries the invocation ID in request_id and the callback ID in method_id. A nonzero invocation ID requires a RESPONSE correlated by the same request_id and callback ID; zero is reserved for notifications. The normal ResponsePrefix carries status and the response body carries the typed result sequence. A separate callback-result method or duplicate invocation ID in the payload is deliberately not part of this contract.

The shared protocol header validates registration flags, descriptor version, reserved fields, token/ID requirements, event frame kind/flags/method correlation, and exact argument byte counts. The protocol test executable is built and run by both x86 and x64 toolchains, so the callback wire contract is checked independently of native pointer width. This substep defines framing only; it does not claim that the worker can yet receive, execute, or return callbacks at runtime.

## 12. Implementation sequence and acceptance tests

Implementation is split into independently testable changes. Each commit must pass the complete GitHub Actions workflow before the next change begins.

1. B0 — audit and freeze v1: document current wire layouts, message ownership, lock ordering, worker lifetime, and v1 compatibility tests.
2. B1 — v2 wire contract: add the versioned envelope, typed-value descriptors, status codes, negotiation helpers, and x86/x64 layout tests.
3. B2a — transport upgrade: negotiate v2 after the v1 handshake and route existing service IDs through v2 frames while preserving their v1 payload layouts.
4. B2b — request dispatcher: dedicated reader/demultiplexer, pending requests, serialized writes, 30-second call timeout, cancellation, and concurrent-call tests. Host service dispatch remains serialized.
5. B3 — callbacks: add registration, event delivery, callback executor, reentrancy, timeout, unregister, and shutdown-race tests.
6. B4 — host service registry: add descriptor-driven service registration and semantic VCS adapters, retaining existing v1 host services.
7. B5 — x64 hook service: implement only explicitly supported signatures and execution contexts, with install/remove/failure and in-flight lifetime tests.
8. B6 — ABI and stress tests: run x86/x64 layout checks, mixed-version negotiation, malformed-frame tests, concurrent callers, callback reentrancy, cancellation, worker crash, and repeated start/stop stress.
9. B7 — integration: validate representative bridge-aware x86 modules and document unsupported legacy assumptions for Etap C.

The stage is complete only when these tests pass and the bridge features work in the actual VCS x64 process. A successful compile or smoke test alone is insufficient.


## B5a — remote hook wire contract

The first B5 substep defines a versioned, data-only registration contract for hooks. A request identifies the target module, optional imported module for IAT hooks, symbol, hook kind, explicit Win64 calling convention, a nonzero signature schema ID and version, before/after/replace policy, callback ID, and the callback registration token. A signature ID is mandatory because byte limits alone do not describe an ABI; the host must map it to one explicitly implemented argument/result layout. Names are bounded printable ASCII and are transmitted as a length-delimited concatenation without pointers or native function addresses. IAT descriptors require an imported-module identity; inline descriptors forbid it. Unregistration uses an opaque host-issued hook token.

The protocol validator rejects unknown kinds, policies, calling conventions and flags; empty or oversized names; path-bearing module identities; inconsistent IAT/inline fields; missing callback capabilities; nonzero reserved fields; and mismatched payload lengths. The x86 and x64 protocol test builds validate the same wire layout. This is only the wire-contract milestone: the production host does not advertise FeatureRemoteHooks, and no hook is installed by this contract alone.

The existing x64 inline helper is not yet a safe general trampoline engine: it copies displaced bytes verbatim and does not decode or relocate relative branches, calls, or RIP-relative operands. Its current tests verify byte copying and jump layout, not execution of relocated instructions. B5 runtime must therefore use a decoder/relocator or restrict supported prologues through a real instruction-boundary validator before enabling inline hooks. No arbitrary x86 callback address may be used as an x64 detour.


### Callback result bounds (B5b prerequisite)

The production host now preserves the callback response body and its schema
metadata instead of discarding the worker's result. The host-side invocation
helper accepts an explicit maximum result size, rejects responses whose
diagnostic prefix or result body exceeds the negotiated bound, and treats a
callback that was concurrently unregistered after the host took its event
snapshot as a skipped delivery rather than a broken worker connection.
The existing game-file-read notification retains the protocol maximum; a
future remote hook descriptor must pass its signature-specific result limit.
This does not yet install or advertise remote hooks.


### Explicit hook signature registry

Hook descriptors are now validated against an explicit signature registry:
`HookSignatureWin64UInt32NoArgs` version 1 describes a Win64 function with
no parameters and a 32-bit unsigned return value. Unknown signature IDs and
unsupported versions are rejected instead of being accepted merely because
their fields are nonzero. This is a wire-level ABI schema only; the production
host still does not advertise `FeatureRemoteHooks` until a matching native
detour adapter and its lifetime handling are implemented and tested.


### Hook callback argument schema

For the currently defined `HookSignatureWin64UInt32NoArgs` v1, callback
notifications have a fixed typed layout. A Before notification carries field
1 as `UInt32( HookCallbackPhaseBefore )`. An After notification carries field
1 as `UInt32( HookCallbackPhaseAfter )` and field 2 as the original function's
`UInt32` return value. The descriptor rejects Replace for this signature until
a synchronous callback-return adapter can preserve the target function's ABI.
The descriptor also requires `max_result_size=0` for these notification-only
policies. This defines and tests the event schema; it does not yet install a
production IAT or inline detour.


The descriptor validator also enforces the minimum callback argument capacity
for the selected policy: one typed `UInt32` phase field for Before and two
typed `UInt32` fields for After. The protocol tests use `GetTickCount` as the
matching no-argument, `UInt32`-returning example symbol.


### Asynchronous callback notifications for host events

The production ReadGameFile event source now sends a callback EVENT with
`request_id=0`. The worker dispatches it on its callback thread and does not
send a RESPONSE; nested host-service requests from the callback continue over
the normal RPC request path. The host can therefore finish the originating
file-read service without synchronously waiting for callback execution. The
IPC smoke test now exercises this notification path, including callback
self-unregister rejection, concurrent unregister from a second worker thread,
and a nested GetGameRoot request. Correlated callback requests and typed
callback results remain available in the protocol for future synchronous
hook policies, but are not used by this notification source.


### Bounded best-effort callback notifications

Callbacks may opt into `CallbackFlagDropIfBusy`. When the worker's bounded
callback queue reaches its 256-event capacity, it may drop only a fire-and-forget
EVENT (`request_id=0`) carrying that registration flag. Correlated callback
requests are never dropped because their caller is waiting for a response.
Callbacks without the opt-in flag retain the existing connection-failure
behavior on queue exhaustion. Allocation failures and dispatcher shutdown are
not treated as queue-full drops.


The first production remote-hook adapter accepts the special target-module
name `@main), which resolves to the current process executable. The initial
supported signature is the x64 Win64 no-argument DWORD-returning schema, and
the first production target is `kernel32.dll!GetTickCount`. Hook events use
fire-and-forget notifications; the callback registration must opt into
`CallbackFlagDropIfBusy`. Only the after phase is meaningful for this
asynchronous notification path; before/replace and inline execution remain
unavailable.


## Verified implementation checkpoint — 2026-12-21

The current branch has passing CI coverage for the following Etap B integration and stress cases:

- Descriptor-driven validation exercises every registered typed service schema for arguments and results, including malformed types, flags, lengths, and truncated values.
- RPC header tests cover malformed headers, request/response identifiers, control events, and valid/invalid CANCEL frames.
- The x86 worker is exercised with both an RPC v2-capable host and a legacy host that sends no RPC v2 offer; the latter must remain on the v1 transport.
- The bridge sample exercises concurrent host-service callers and nested host-service calls from callback execution.
- The module integration test repeats normal x86 worker install/uninstall cycles, then force-terminates a worker after initialization and verifies cleanup.
- The same bridge-aware x86 sample is loaded once as an ASI and once as a standalone DLL.

## B6 completion — end-to-end RPC cancellation

B6 is complete. Workflow #992 (https://github.com/Beringuslav/MolidumLader/actions/runs/50913967892), commit 772d0a48f950717b7eaa1e520f558c77d13dec9a, finished with the complete workflow conclusion SUCCESS. All 43 workflow steps passed, including the x86 bridge IPC smoke test and the final VCS x64 core/package verification.

The cancellation test builds a dedicated x86 worker with a 1000 ms RPC deadline (the production worker retains its 30000 ms default). The test host deliberately holds ServiceGetGameRoot beyond that deadline, then validates the received CANCEL frame against the pending request: valid RPC header, matching 64-bit request ID, method_id=0, and payload_size=0. The #992 log records "verified RPC CANCEL for request=67"; the same run also records "VCS x86 bridge IPC smoke test passed." The worker's expected cancellation failure is asserted by the sample rather than treated as a successful service response. This closes the B6 end-to-end cancellation gap.

B7 and the overall stage remain incomplete until the bridge-aware x86 sample runs inside the actual GTA Vice City Stories 20th Anniversary Edition x64 process with the production Mod Loader core, std.vcsasi, std.vcsfs, and packaged worker. The in-game fixture artifact and its test procedure are documented in docs/VCS_X86_BRIDGE_B7_IN_GAME_TEST.md. A green isolated IPC test is not a substitute for that game-process validation.


## Overlay draw-list v2 and texture-resource services

The overlay service extension is additive to RPC v2. Existing draw-list version 1 (rectangles, lines and text) remains accepted. Version 2 adds indexed triangle meshes with 16-bit indices, per-vertex color/UV data, a per-command clip rectangle and an opaque generation-scoped texture handle.

The header-only C++ helper `modloader/vcs_bridge/overlay_draw_list_builder.hpp` provides a bounded mesh-list builder for adapters. It serializes version-2 mesh commands and validates its finished output before it is passed to `VCSML_OverlaySubmitDrawList`. It accepts 16-bit indices; adapters for 32-bit index sources must split and rebase their triangles. The builder is tested under both x64 and x86 toolchains.

The companion `modloader/vcs_bridge/imgui_draw_data_adapter.hpp` is a header-only template adapter for ImGui 1.71+-style draw data. It translates display offsets/scaling, clip rectangles and packed vertex colors, asks a plugin-supplied resolver to map texture IDs to host handles, and splits both 16- and 32-bit index streams into bounded 16-bit meshes. It skips the reset-render-state callback and rejects other user callbacks. Its runtime CI tests use mock structures matching the expected data layout, while a separate compile-only test checks the adapter against pinned upstream Dear ImGui 1.91.9b headers on x64 and x86. The plugin remains responsible for creating/uploading the font atlas and mapping its texture ID.

Texture lifecycle is host-owned:
- `ServiceOverlayCreateTexture` reserves an RGBA8 texture for one registered overlay.
- `ServiceOverlayWriteTexture` accepts ordered chunks of at most 32 KiB. A texture is not renderable until its full byte range has been written.
- `ServiceOverlayDestroyTexture` releases the resource. Unregistering an overlay or stopping its worker also releases its textures.
- The host limits each texture to 2048x2048 and 4 MiB, with a 16 MiB aggregate CPU-data budget and 256 resource slots. D3D9 resources are created lazily on the render path; no COM pointer crosses RPC.

The adapter serializes ImGui draw data into the host's own bounded representation; native ImGui structures, callback pointers and D3D9 interfaces never cross RPC. This is a partial plugin-side adapter baseline, not proof of compatibility with an upstream ImGui release, arbitrary backends or user callbacks.
