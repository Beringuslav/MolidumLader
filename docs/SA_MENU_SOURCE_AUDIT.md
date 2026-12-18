# GTA San Andreas Mod Loader menu source audit

## Source of truth

The pinned PC upstream revision is `thelink2012/modloader@c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5`.

There is no separate `src/core/extras/sa/menu.cpp` in that revision. The PC manager is implemented in:

- `src/core/extras/gta3/menu.cpp` — `TheMenu`, static page definitions, dynamic mod listing/search/pagination, profile changes, watcher lifecycle and journal application.
- `src/core/extras/gta3/menu.hpp` — `AbstractFrontend`, `MenuPage`, `MenuEntry`, event registration, state text, helper text and stateful entries.
- `src/core/extras/gta3/MenuExtender/` — low-level page and event extension.

Despite the legacy `gta3` directory name, the same PC source contains an explicit GTA SA address profile. In `src/translator/gta3/sa/10us.hpp`, the `AbstractFrontend | TheMenu` profile maps the SA `aScreens` table at `0x8CE008`, `FrontEndMenuManager` at `0xBA6748`, frontend audio at `0xB6BC90`, helper/message functions, and the original menu input/action/draw call sites. Therefore the correct source to port is this original PC `TheMenu` manager with its SA behavior—not a newly invented GTA III menu and not a separate VCS-specific reduced manager.

## Original PC/SA manager behavior to preserve

The source manager has three logical screens:

1. Mod Loader main/options page.
2. Modifications page, with a dynamic list.
3. Selected modification/configuration page.

The main page exposes the original basic settings and actions:

- Enable/disable the Mod Loader menu.
- Enable/disable Mod Loader plugins.
- Enable/disable logging.
- Toggle immediate log flushing.
- Toggle automatic filesystem refresh.
- Change the maximum log size in MB.
- Rescan modifications.
- Pause the filesystem watcher while the menu is being used; restart it on exit.
- Apply accumulated mod changes through the loader journal when leaving the manager.

The modifications page:

- Retrieves mods sorted by name.
- Supports live keyboard text filtering.
- Splits the results into pages and wraps next/previous navigation.
- Preserves the original nine-mod rows per dynamic page and its previous/next controls.

The selected-mod page:

- Displays the selected mod's name.
- Toggles the mod through its profile's ignore list.
- Changes its priority within the profile's configured priority limit.
- Saves folder/profile configuration and records changes in the journal for application when leaving the manager.

The menu's state labels and helper text are part of the manager behavior, not decoration. The port must preserve their state updates, input semantics, and lifecycle.

## VCS implementation boundary

VCS has 18 physical entries per native page, but that is not a limit on the manager's logical screens or number of mods. The VCS page table has been extended to 127 pages. The VCS adapter now maps the manager's screens onto native VCS pages 44–49. The main and pause menus receive separate root pages so each returns to its own game menu, while both roots share one manager instance. The modifications list retains the original nine-mod pagination and keyboard filtering; it is not constrained by VCS's 18 physical entries per page.

The original PC `MenuExtender` structs and fixed-address hooks cannot be compiled unchanged for VCS x64. The build therefore copies `patches/vcs-x64/vcs_menu.cpp` into the upstream build as `src/core/extras/vcs/menu.cpp`. It uses the VCS-native backend and the VCS 0x2F0 page / 0x28 entry layout while adapting the original settings, mod list, profile enable/priority, watcher and journal workflows.

The invariant visible entry label is exactly `Modloader`. Main-menu and pause-menu entries are now installed immediately before Exit and route to the same manager instance, with separate return paths. F1 is not yet connected; it requires a verified VCS gameplay-to-frontend transition rather than another unverified keyboard toggle.

## Android port: reference only

`RAZORRZR0/modloader-android` has an Android-specific `android/menu.cpp` built around Android game screens, touch scrolling, Java text input and Android symbols. It adds an INI editor, debug/cheat page, restart-needed rows and other mobile affordances. It is useful as a reference for optional future UI ideas, but it is not the PC GTA SA manager source and its Android ABI/code must not be copied into the VCS x64 target.

## Current status

The VCS build still excludes the upstream PC menu implementation because its original MenuExtender ABI is 32-bit and GTA-specific, but a VCS-specific manager adapter is now compiled and wired into Loader startup/shutdown. It allocates pages 44–49, inserts `Modloader` before Exit in the main and pause menus, and implements the core settings, rescan, sorted nine-mod pagination, keyboard filtering, per-mod enable/priority, watcher lifecycle and journal workflows. The state-text hook supplies the custom labels and page titles.

The F1 entry point, original helper-text/audio feedback, and live-game validation remain incomplete. CI run #268 built and packaged the VCS x64 core successfully; this verifies compilation and package structure, not that the menu has been opened and tested inside VCS. Do not claim full menu parity until the remaining behaviors and in-game navigation have been verified.
