# VCS-native menu integration contract

## Non-negotiable boundary

The menu system in GTA Vice City Stories 20th Anniversary Edition is the owner of
menu navigation and menu ABI. The Mod Loader manager must be adapted to that
system; the game menu must not be adapted to the old GTA III/VC/SA menu ABI.

The following VCS-native properties are authoritative and must not be replaced
with upstream 32-bit menu structures:

- the 127-slot extended page table, retaining all 44 native VCS pages;
- the VCS page stride (0x2F0), 18 entries per page, and 0x28-byte entry stride;
- the VCS page header and entry offsets validated in
  `menu_layout.hpp`;
- native page-change/back actions and the VCS frontend's selected-page and
  selected-entry state;
- VCS-native input, action, draw, and text-resolution call paths.

The original Mod Loader's logical manager is independent of the physical number
of entries on one VCS page. Its nine-mod pagination must remain nine mods per
logical page; the manager can allocate as many VCS pages as the extended page
table permits.

## Responsibilities

### VCS frontend

VCS owns:

- menu page and entry structures and their memory layout;
- input interpretation, focus/selection, navigation and wheel movement;
- native page transitions and back navigation;
- frontend drawing and text lookup;
- entry placement and presentation conventions.

Do not poll or synthesize navigation keys to replace the native menu input
system. Do not copy GTA III/VC/SA menu structs, page sizes, entry sizes,
controller layouts, or fixed addresses into the VCS x64 target.

### Original Mod Loader manager

The upstream manager owns:

- the manager's logical pages and workflows;
- basic settings and their persistence;
- sorted modification discovery and search;
- nine-mod logical pagination;
- selected-mod enable/disable and priority changes;
- profile/folder configuration updates;
- filesystem watcher pause/restart and journal application;
- plugin controls and all other upstream manager behavior.

The manager may request a native VCS page transition by setting up a valid
VCS-native entry through the VCS backend. It must not implement a parallel
navigation engine.

### VCS x64 adapter

The adapter translates the upstream manager's page, entry, state-text, helper,
and action requirements into the VCS-native backend. It must not silently drop
an upstream feature merely because the VCS page has a different number of
physical entries.

The main-menu and pause-menu entry points must continue to open the same manager
instance. They require separate root pages so each path returns to the exact
native menu from which the user entered. The display label is exactly
`Modloader` in every language. There is no F1 entry point; it was explicitly
dropped.

## Current implementation facts

The current adapter in `patches/vcs-x64/vcs_menu.cpp` uses VCS `MenuScreen`
and `MenuEntry` records allocated from the extended VCS table. The backend
dispatches input and actions through VCS hook paths and lets the game's original
input/action routines perform page movement and selection. Main and pause roots
are separate, but belong to one `VcsMenuManager` instance.

The current adapter already retains the nine-mod logical page size and the
original manager's core settings, rescan, filtering, per-mod enable/priority,
watcher and journal workflows. This is not yet proof of full upstream menu
parity or successful in-game operation.

## Required follow-up before claiming native-menu parity

1. Audit every VCS page/entry field written by the adapter against the VCS x64
   ABI and the live native page initialization. No old GTA III/VC/SA structure
   may cross this boundary.
2. Replace hard-coded presentation assumptions with values verified from
   native VCS pages or a documented VCS layout profile. Do not guess entry
   geometry, alignment, or helper-text placement.
3. Preserve native input/navigation. Search text must eventually use a verified
   VCS text-entry/input path; global Win32 key polling is not a substitute for
   VCS navigation or a proven frontend text-input API.
4. Port the upstream helper-text, stateful-entry and audio-feedback semantics
   through VCS-native callbacks where the corresponding VCS routines are
   verified.
5. Test main-menu entry, pause-menu entry, all page transitions, back paths,
   keyboard and controller navigation, wheel actions, long mod lists, search,
   settings persistence, and exit/journal behavior in the actual game.
6. Keep CI build/package results distinct from runtime validation.

## Architecture decision

The source of menu navigation and structures is VCS. The source of manager
behavior is the original Mod Loader. The adapter is the only translation layer
between them. Similarity between VC and VCS is useful for reverse-engineering
and presentation references, but it does not authorize importing VC's menu ABI
or navigation implementation into VCS.


## Native page layout-pointer contract

The native page `layout` pointer at page offset `+0x10` is optional. The target's own initializer leaves it null on the main-menu and pause pages, and the native frontend draw routine checks for null and uses its default-layout fallback. The VCS backend therefore copies the selected native template's layout pointer verbatim, including `nullptr`; it must not wait for a non-null pointer or reject a custom page solely because it uses that native fallback. The page template itself must still be a validated native page, and the VCS-native callback/return fields must be inherited unchanged.
