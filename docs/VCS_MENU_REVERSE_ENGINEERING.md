# VCS x64 menu reverse-engineering notes

Target: GTA Vice City Stories 20th Anniversary Edition x64 executable supplied for this project.
Image base: `0x140000000`.
Menu table RVA: `0x00CA2E20`.
Menu page stride: `0x2F0`.
Menu entry stride: `0x28`.
Menu entry array offset in a page: `0x20`.
The currently audited table has 44 page slots.

## Confirmed static layout

The menu code indexes a page as:

```cpp
page = image_base + 0x00CA2E20 + current_page_index * 0x2F0;
entry = page + 0x20 + selected_entry_index * 0x28;
```

This addressing pattern is present in the executable's menu-related code (for example around RVA `0x00600AF8`, `0x00600FDC`, and `0x00601976`). The code reads the entry action as a 32-bit value at the start of the entry and accesses the entry's pointer-sized field at offset `0x10`. This is consistent with the VCS-specific `MenuEntry` layout asserted in `include/modloader/vcs_x64/menu_layout.hpp`; it is not the upstream 32-bit `CMenuEntryData` layout.

The menu context used by these paths exposes a current-page field at offset `0x1A4` and a selected-entry field at offset `0x3C` in the context object passed through the relevant routines. These are static disassembly observations, not yet a complete public CMenuManager ABI declaration.

Additional independent checks:

- A helper at RVA `0x00617310` iterates exactly `0x12` (18) entries and tests the 32-bit action field at `page + 0x20 + index * 0x28` for an empty slot. This independently confirms the 18-entry count and action-field offset.
- A navigation helper at RVA `0x00617420` reads the previous-page value from page offset `+0x08`, consistent with the VCS page header.
- A menu path at RVA `0x006C0E00` reads the active page index from global RVA `0x01BF1008` and uses the same page and entry strides. This is a separate access path to the live page table; the global's ownership and lifetime still need runtime confirmation.

## Page initialization evidence

The executable initializes the page table in the function range RVA `0x003CE040`–`0x003D243A` (PE exception/unwind metadata).

- Page 29 is at RVA `0x00CA8350`; its name is initialized from `FEM_MM` near RVA `0x003D075B`.
- Page 32 is at RVA `0x00CA8C20`; its name is initialized from `FET_PAU` near RVA `0x003D0A76`.
- `FEP_QUI` is used by the exit entries in the main and pause menu initialization paths.
- Page 43 is at RVA `0x00CAAC70`. Its title byte is initialized from a runtime value and its entry array at page offset `0x20` is cleared near RVA `0x003D23D4`. It is an empty page in the on-disk executable and must not be treated as an already implemented Mod Loader page.

The table is initialized by executable code; inspecting the raw file bytes alone will show zeroed slots before the initializer runs. Any runtime patch must therefore be delayed until after the relevant menu initialization and must validate the live table before writing.

## Extending the fixed VCS page table

A full disassembly pass found 187 direct RIP-relative LEA references to the fixed table base `0x140CA2E20` in the current target executable:

- 181 instructions encoded as `48 8D 0D disp32` (RIP-relative LEA into RCX);
- 5 instructions encoded as `48 8D 15 disp32` (RIP-relative LEA into RDX);
- 1 instruction encoded as `4C 8D 05 disp32` (RIP-relative LEA into R8).

These references are spread across menu input, navigation, drawing, and page-management code. Redirecting only the handful of references observed in the initial spot-check would leave other game paths reading the original table and produce inconsistent menu state.

The upstream extender's logical page capacity is 127, while the VCS executable has 44 built-in pages. This makes an extended 127-page VCS table a plausible compatibility boundary: preserve the first 44 game pages and provide the remaining slots to the original manager. However, the extension must redirect **all** validated table references, not just the page lookup in the menu click handler.

Commit `a90e4fa` adds a portable scanner/patch-set builder for the three observed instruction forms. It verifies the exact reference-count profile (181/5/1), checks that every new RIP displacement fits signed 32-bit range, validates the entire patch set before applying any changes, and supports restoring original displacements. The CI test uses synthetic code and verifies detection, redirection, rollback, and rejection of an unexpected reference count.

Commit `cd74233` adds `menu_table_runtime.hpp`, which allocates a 127-page replacement table within RIP-relative reach, copies the 44 existing VCS pages, and prepares the complete validated redirect set. Commit `902b5d8` wires this installer into the VCS bootstrap after target identity validation and before the loader installs its file hooks. It also restores the original references and releases the replacement table during the original Loader shutdown path. Commit `ba2d319` adds startup/shutdown diagnostics.

The integration uses the target executable's exact timestamp profile and refuses to continue if the 181/5/1 reference signature does not match. The installer temporarily changes `.text` page protection, flushes the instruction cache after patching/restoring, and rolls back the redirect set if installation cannot complete.

CI run `#204` completed successfully for commit `ba2d319`: the VCS x64 core was built, the package verifier passed, and the menu layout and table-redirection tests passed. This verifies compilation, package structure, and the synthetic redirection/rollback tests; it does **not** prove the table extension has been exercised inside a running VCS game.

## Initialization ordering and first custom page

The table extension is now deferred to the first `IDirect3DDevice9::Present` at which the live frontend signatures validate. This avoids copying the table during the earlier file-query bootstrap, before the game has populated its 44 native pages. The readiness check is retried on subsequent frames while the frontend is not ready; an actual installation attempt is made only once after the signatures match.

Only after the 127-page table has been installed does the bootstrap call `Loader::StartupMenuVcs()`. The wrapper is idempotent and now reaches the VCS-specific manager adapter through `StartupMenu()`. The adapter registers its custom pages and listeners only after the native table and page backend are ready.

The first page available to the original upstream `MenuExtender` is index 44: its upstream initializer sets the used-page count to 44, then `RegisterMenuPage()` returns the first unallocated page. The main-menu and pause-menu entries therefore target page 44, not native page 43 (the empty VCS outro slot). Layout tests assert this target.

A build regression was caught during this change: an earlier edit accidentally removed the Direct3D CreateDevice/Present hook helpers. They have been restored. CI run `#209` has compiled the original Mod Loader x64 core successfully; the workflow is finishing package upload/verification.

## Why the original MenuExtender source needs a VCS backend

The pinned upstream `MenuExtender.h/.cpp` is not binary-compatible with the VCS menu structures:

| Field | Upstream GTA III-style extender | VCS x64 |
|---|---:|---:|
| Page size | `0xE2` | `0x2F0` |
| Entries per page | 12 | 18 |
| Entry size | `0x12` | `0x28` |
| Page entry-array offset | `0x12` | `0x20` |
| Entry action | 8-bit at offset 0 | 32-bit at offset 0 |
| Entry text | offset 1 | offset 4 |
| Entry target page | 8-bit at offset 10 | 32-bit at offset 0x1C |
| Entry callback field | absent | pointer at offset 0x10 |

The upstream implementation also patches fixed 32-bit game addresses and depends on the GTA III-style controller block. It must not be compiled unchanged for VCS, and merely typedef'ing its old structs would corrupt the VCS page table.

The correct port boundary is therefore the original `TheMenu` manager and its menu behavior, backed by a VCS-specific implementation of the original `MenuExtender` contract. The backend must translate page/entry operations to the native VCS layout and provide VCS-native action, input, draw, background, and state-text dispatch. This preserves the upstream manager's role and feature logic without reusing invalid x86 structures or addresses.

CI run `#209` completed successfully for commit `47a4aef`. The original Mod Loader x64 core build, native menu layout tests, table-redirection tests, module checks, overlay tests, and package verification passed. This remains a compile/package result; no live-game menu behavior has yet been validated.

## VCS-native page backend

The first VCS-native page backend now exists in `include/modloader/vcs_x64/menu_extender_backend.hpp`. It implements the page-management part of the upstream extender contract against the real VCS x64 structures:

- allocation from the first custom page (index 44), with a hard 127-page limit;
- lookup by index or 8-byte page key, plus safe page-index validation;
- adding entries and inserting entries before existing rows;
- native change-page entries, target page indices, and previous-page links;
- upstream-style relative page-reference setup.

Its tests cover allocation bounds, invalid pointers, target navigation, entry insertion, and relative/absolute page references. CI run `#211` passed the backend build and tests.

New custom pages inherit the native `layout` field and page callback pointer from a selected template page; zero-filled pages cannot be rendered as-is. The `layout` pointer itself is optional: the target's main-menu and pause-page initializer explicitly writes null to that field, and the native draw routine at RVA `0x0060D860` checks for null and follows a default-layout-metrics fallback at RVA `0x0060D969`. Therefore the backend must preserve a null layout pointer when that is what the native template provides; waiting for a non-null pointer on `FEM_MM`/`FET_PAU`/ `FET_OPT` prevents initialization indefinitely. The two entry points also require **separate root pages** (44 for the main menu, 45 for pause): a single page has only one previous-page field, so sharing it would make one of the two Back paths return to the wrong game menu. The entry installer records/restores both previous-page values and refuses to install unless both root pages have already been registered with valid layouts.

The runtime bootstrap initializes this backend immediately after the extended table is installed, using the validated native main-menu page as its page template. Its layout field is copied verbatim, including null; the VCS draw routine has a native fallback for pages without a layout object. `GetVcsMenuExtenderBackend()` exposes the same backend to the VCS-specific adapter, and shutdown resets it before the extended table allocation is released.

CI run `#220` passed after runtime initialization, layout-template inheritance, reset handling, and the separate main/pause return-page tests were added. The original Mod Loader x64 core and package verification also passed in that run.

The VCS backend is now connected to a first VCS-specific adaptation of the original San Andreas Mod Loader manager. The implementation lives in `patches/vcs-x64/vcs_menu.cpp`; the build script copies it into the temporary upstream checkout as `src/core/extras/vcs/menu.cpp`. `Loader::StartupMenu()` and `ShutdownMenu()` now start and stop this manager instead of remaining stubs.

The adapter allocates six pages (44–49): separate manager roots for the main and pause menus, paired modifications pages, and paired selected-mod pages. It installs the exact `Modloader` entry immediately before Exit in both native menus. Both roots belong to one manager instance, while their separate previous-page paths preserve the correct return destination.

The first port includes the original manager's core workflows: basic settings and log-size controls, rescan, sorted nine-mod pagination, keyboard name filtering, per-mod enable/disable, priority changes, watcher pause/restart, and journal application when leaving the manager. Menu labels are supplied by the VCS state-text lookup hook. This is a working code integration and a successful x64 compile/package, **not yet a live-game validation or a claim of full 1:1 parity**.

Remaining gaps are the original helper-text/audio feedback behavior and further verification of VCS-native rendering/navigation in-game. F1 activation is intentionally out of scope; the manager is entered only through the main-menu and pause-menu Modloader entries. The custom pages inherit a native VCS layout; a separate background hook is not currently used by this adapter. The state-text hook resolves custom entry-name pointers directly, rather than reproducing every upstream parser callback.

## Remaining menu work

- Validate the six custom pages, their coordinates, page transitions, text rendering, and return paths in a live VCS session.
- Restore the original helper-text and frontend audio feedback behavior through verified VCS-native calls. The current backend exposes state-text and draw callbacks, but neither has yet been proven to be the native helper-text rendering path; do not treat a label substitution as helper-text parity.
- Continue comparing the adapter against the original San Andreas manager to close any remaining behavioral gaps.
- Add a verified background hook only if the inherited native layout proves insufficient.

## Why the upstream menu cannot simply be re-enabled

The original Mod Loader menu consists of two layers:

1. `menu.cpp` / `menu.hpp`: the original `TheMenu` manager UI, settings, mod list, profile priority and enable/disable workflows, watcher pausing/resuming, rescan, and journal application.
2. `MenuExtender`: page allocation, menu-entry editing, and event interception for actions, user input, drawing, backgrounds, and state text.

The upstream `MenuExtender` implementation is not architecture-neutral. It assumes the 32-bit GTA III/VC/SA menu ABI, a 12-entry page with `sizeof(CMenuEntryData) == 0x12`, the shared ControllerBlockManager allocation, and numerous fixed 32-bit code/data addresses. `AbstractFrontendBase` in upstream `menu.hpp` also reads fixed 32-bit keyboard-state addresses and calls fixed-address audio/helper-text routines.

VCS instead uses 18 entries of 0x28 bytes in a 0x2F0-byte page. The upstream `CMenuEntryData` cannot be overlaid on this structure, and compiling upstream `MenuExtender.cpp` unchanged would write to invalid addresses and corrupt the menu. The upstream `TheMenu` must be preserved, but its low-level menu ABI and event backend need a VCS x64 implementation.

## Required VCS backend before enabling TheMenu

The VCS adapter must provide the original `MenuExtender` contract (or an ABI-compatible internal adapter) for:

- allocating and registering custom menu pages without colliding with game-owned pages;
- translating upstream menu page/entry definitions to the VCS 0x2F0/0x28 layout;
- setting target/previous-page links and preserving the original page navigation rules;
- hooking action dispatch, user input, and page drawing using the current verified x64 call sites; completing the background draw hook and the full upstream-equivalent state-text parser/index handling;
- providing VCS input-state, audio feedback, helper text, and menu-manager access without upstream x86 addresses;
- installing and removing hooks safely and restoring original game state on shutdown;
- registering the invariant visible label `Modloader` without relying on a language-specific translation.

The original upstream `menu.cpp` cannot be compiled unchanged for VCS x64 because it is coupled to the GTA III/SA 32-bit menu ABI and fixed addresses. The VCS-specific adapter is therefore compiled as `src/core/extras/vcs/menu.cpp` and is wired into the same Loader startup/shutdown lifecycle. It already installs the two native entry points and routes them into one manager instance. F1 activation is intentionally out of scope; the remaining frontend affordances still require their own verified VCS integration.

## Current implementation status

- `menu_layout.hpp` remains a guarded, testable page-table helper; its unit tests alone do not prove live rendering.
- The build still excludes the upstream GTA III/SA ABI-bound `menu.cpp` and `MenuExtender.cpp`, but now copies and compiles the VCS-specific manager adapter at `src/core/extras/vcs/menu.cpp`.
- `StartupMenu()` / `ShutdownMenu()` are wired to the adapter. The manager allocates pages 44–49 and inserts `Modloader` before Exit in the main and pause menus.
- The adapter implements settings, rescan, nine-item mod pagination, keyboard filtering, mod enable/priority changes, watcher lifecycle, and journal application.
- Input/action/draw hooks and the narrow state-text lookup hook compile. The state-text hook supplies custom labels and the invariant `Modloader` title. A dedicated background hook and full helper-text/audio parity remain outstanding. F1 activation is intentionally omitted by design.
- CI run #268 built the original x64 core, passed package verification, and uploaded the package. This is build evidence only; the custom menu has not yet been tested in a live VCS session.

This document records the current implementation boundary; it is not a claim of full menu parity.


## Additional menu routine disassembly (target executable)

The target executable was re-opened and the following routine boundaries were confirmed from its x64 exception/unwind metadata. These observations narrow the backend port, but they do not yet establish a safe hook ABI.

- **RVA `0x00600AC0–0x006011C9`** is an entry-action processing routine. Its first argument is used as the menu-manager pointer (RCX); the second integer argument is used for directional adjustments (EDX). It reads the active page index from manager offset `0x1A4`, the selected entry index from `0x3C`, then reads the action dword from `page + 0x20 + selectedIndex * 0x28`. The action value is dispatched through a switch table after adding three. The `-3` case reads the entry pointer field at offset `0x10` and follows a callback pointer. This confirms the field offsets, but does not by itself identify a safe interception point for the original manager's action listeners.

- **RVA `0x00617310–0x0061737E`** takes a page index in ECX, scans exactly 18 entries, checks the action dword at each entry offset `0x20`, and returns the first empty entry index (or 18 when no empty entry is found). This independently confirms the entry capacity and action-field location.

- **RVA `0x00617420–0x006175D5`** takes the menu-manager pointer in RCX and resolves a back-navigation destination. In the ordinary path it reads the active page's previous-page dword at page offset `+0x08`; another path scans the active page's entries and compares their target-page dword at entry offset `+0x1C` with the current page. The selected index is returned as a byte. This confirms the previous-page and target-page offsets used by the VCS layout adapter.

- **RVA `0x0060D860–0x00614203`** is a large frontend routine that repeatedly reads the active page and its layout pointer at page offset `+0x10`. It contains extensive page-table access and rendering-related calls. It is a candidate area for the draw-event adapter, but the internal callback boundary and complete argument contract are not yet established.

- **RVA `0x00626530–0x006289C7`** receives the menu-manager pointer in RCX, byte-sized arguments in DL, R8B, and R9B, and two additional byte-sized arguments from the stack (at the entry stack offsets `+0x28` and `+0x30`). This five-byte argument shape is consistent with the upstream `UserInputHandler` contract (down/up/enter/exit/wheel), making it the strongest static candidate for the VCS input-event routine. The semantic order and exact interception boundary still require confirmation before it is used as a hook.

The routine boundaries above come from the supplied VCS x64 executable's unwind metadata and static disassembly. They are not runtime observations. The action and input call contracts have since been narrowed using their call sites; draw and text lookup prologues are profile-checked. Background rendering and the upstream state-text parser's per-row tracking still need further reverse engineering before full `TheMenu` parity can be claimed.

## VCS input/action hook adapter

The backend now has a VCS-native event payload compatible with the upstream `MenuExtender` event model:

- `UserInputInfo` carries the manager, active page, selected entry, down/up/enter/exit flags, wheel direction, and user data. Listeners can mutate the input flags or stop propagation.
- `ActionInfo` carries the same page/entry context plus the selected entry's action code, wheel direction, and enter flag. Listeners can mutate the action or stop the native action.
- Listener registration is page-scoped or global, uses stable list-node handles, and is cleared by backend reset.

The VCS hook profile currently maps these routines:

- Input: RVA `0x00626530`, five byte-sized input arguments after the manager pointer. The first 14 bytes are validated before the detour is installed.
- Wheel/action adjustment: RVA `0x00600AC0`, manager in RCX and integer adjustment in EDX. Its first 18 bytes are validated and copied to the trampoline as complete instructions.
- Enter/action activation: RVA `0x00625E80`, manager in RCX. Its first 14 bytes are validated before the detour is installed.

The input detour establishes a thread-local input-event scope while the original VCS input routine runs. The shared wheel routine is called both for ordinary navigation and for the common action-processing path, so the action detour checks its return address and dispatches `ActionInfo` only for the verified action call site, not for the two navigation call sites. It dispatches once per input scope and carries both wheel and enter state. Hooks are installed only after the original manager registers corresponding listeners; absent listeners leave the native routines untouched. Hook installation checks exact prologue bytes and uses the tested x64 trampoline helper.

The native event-adapter layer is now used by the VCS-specific manager implementation in `patches/vcs-x64/vcs_menu.cpp`. That adapter registers the main/pause roots, modifications and detail pages, installs the two `Modloader` entries, and registers action, input and state-text listeners. It is not the unchanged upstream `TheMenu` class: its core behavior has been adapted to VCS structures. F1, helper-text/audio parity, and live-game verification remain outstanding.

## Action-event call-site validation

A second disassembly pass resolved an ambiguity in the wheel/action hook. The routine at RVA `0x00600AC0` is shared by ordinary wheel navigation and the action-processing path, so dispatching `ActionInfo` on every entry to that routine would incorrectly report menu navigation as a mod-menu action.

The common action-processing call is the `call` at RVA `0x00628823`, whose return address is RVA `0x00628828`. The same routine is also called from wheel-navigation branches at RVAs `0x0062C710` and `0x0062C723` (return addresses `0x0062C715` and `0x0062C728`). The VCS hook now checks `_ReturnAddress()` against the exact common action return address before dispatching `ActionInfo`; ordinary wheel-navigation calls continue directly to the original routine.

The action event is dispatched once per input scope, before the native action routine, carrying both wheel and enter state. This avoids duplicate callbacks when a wheel adjustment and enter activation occur in the same frame. If a listener cancels the action, the paired native enter handler is suppressed as well. A unit-tested call-site predicate rejects the two wheel-navigation return addresses.

The same pass also preserves the VCS native 32-bit action field in `ActionInfo` rather than truncating it to the upstream GTA III 8-bit representation. This matters for VCS-native negative action values such as the dynamic callback sentinel.

These are static call-site findings from the supplied target executable; they still require live-game validation.


## VCS state-text lookup hook

The VCS text lookup routine used by menu rendering is the function at RVA `0x00895E00`. Its x64 entry receives the text database object in RCX and the GXT key in RDX; menu draw call sites pass entry-name pointers from the native page table to this routine. The first 19 bytes are:

```
48 89 54 24 10 48 89 4C 24 08 55 57 48 81 EC 28 01 00 00
```

The VCS bootstrap now has a profile-checked detour for this lookup. It is deliberately narrow: it only asks the backend to dispatch a state-text event when the key begins with `FEL_` **and** the key pointer resolves exactly to the name field of an entry on a custom page (page index 44 or higher). Native pages, unrelated text lookups, and arbitrary pointers are passed unchanged to the original routine. The event receives the resolved custom page and entry, and can replace the GXT key, return raw text, or stop lookup propagation.

This reuses the backend's pointer-safe `ResolveEntryFromGxt` check instead of guessing the row index from an unrelated global selection field. The hook is installed only after the original manager registers a state-text listener and is restored during shutdown. The target routine prologue and calling convention were confirmed by static disassembly; live-game text behavior remains unverified.


The state-text lookup hook currently resolves a custom entry only when the `FEL_` key pointer is exactly the entry's `name` field. This conservative filter avoids guessing a row from the selected-entry field, but it is **not yet equivalent** to upstream's `StateTextEntryIncreaser` mechanism, which tracks the entry currently being parsed through separate font-alignment call sites. If VCS passes a separate/static state key instead of the entry-name pointer, the current narrow hook deliberately passes it through unchanged. Do not treat this as complete state-text compatibility until the VCS row-parser sequence has been confirmed and implemented.


## Native null-layout behavior confirmed from the target executable

The target executable's page initializer at RVA `0x003CE040` initializes the main-menu page (`FEM_MM`, table index 29) and pause page (`FET_PAU`, table index 32) with a null pointer at page offset `+0x10`. The frontend draw routine at RVA `0x0060D860` explicitly tests the active page's pointer at `+0x10`; when it is null, it takes the fallback branch at RVA `0x0060D969` and uses the native default layout metric instead of dereferencing the pointer. The previous bootstrap requirement that one of `FET_OPT`, `FEM_MM`, or `FET_PAU` expose a non-null layout pointer was therefore invalid for this target and has been removed. Custom pages now preserve the template's null layout state, matching the engine's own fallback path.
