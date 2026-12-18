# VCS-native menu input and row-layout audit

Target: GTA Vice City Stories 20th Anniversary Edition x64.
Scope: the current VCS-native menu adapter and its verified frontend hook boundary.

## Native input contract currently implemented

The VCS frontend input hook is installed at the profile-checked routine RVA `0x00626530`.
Its current native signature is:

```cpp
void(__fastcall*)(
    void* menu_manager,
    std::uint8_t down,
    std::uint8_t up,
    std::uint8_t enter,
    std::uint8_t exit,
    std::int8_t wheel);
```

The VCS backend's `UserInputInfo` mirrors exactly those five input values, together with the menu manager, active page, selected entry, and optional user data. It does **not** contain a character, Unicode code point, text buffer, or text-editing event.

The input detour dispatches the event to registered listeners before calling the original VCS routine. This is the correct boundary for directional navigation and menu-level actions; it is not, by itself, a text-input API.

## Search implementation limitation

The current `VcsMenuManager::ProcessKeyboardSearch()` obtains key state through Win32 `GetKeyboardState` / `GetAsyncKeyState`, then translates a restricted ASCII key set through `MapVirtualKeyW` / `ToUnicode`.

This implementation is not native VCS text input. It:
- polls global keyboard state rather than consuming a VCS text-entry event;
- only accepts ASCII digits and A-Z plus space/backspace;
- does not provide complete Unicode, locale, or IME behavior;
- may observe keys independently of the game's own input focus and repeat policy.

Do not describe this as native VCS input, and do not replace it with a fabricated field in `UserInputInfo`. A correct native search port requires locating and validating the separate VCS text-entry path (including its focus/activation rules and character encoding) before wiring it to the original manager's search buffer.

The current disassembly profile confirms the menu input routine and the common action-dispatch call site, but does not yet identify a verified text-entry callback. The ordinary input hook must remain responsible for VCS directional navigation and confirmation; the Mod Loader adapter must not implement a parallel navigation loop.

## Native row geometry limitation

The current adapter's `SetEntry()` and `SetTargetEntry()` assign fixed coordinates (`x = 57`, `y = 66 + index * 18`) and force an alignment value. Those values are adapter-authored, not proven to be inherited from the active VCS page layout.

Custom pages correctly inherit a native VCS `layout` pointer and `return_previous_page` callback. That inheritance alone does not prove that the hardcoded per-entry coordinates match every native page style or resolution.

Before changing row geometry, inspect the target executable's actual coordinate/alignment consumption and the initialized live entries of the selected native template page. Any replacement must preserve the VCS `MenuEntry` ABI and native navigation. Do not copy VC/SA entry structures or invent a new coordinate system.

## Verified constraints that remain unchanged

- VCS page and entry structures remain `0x2F0` and `0x28` bytes, with 18 entries per page.
- The manager continues to paginate modifications in groups of 9, independently of VCS's 18-entry native page capacity.
- Main-menu and pause-menu entry points continue to use separate root pages and return paths while sharing one manager instance.
- The native VCS input routine remains responsible for directional navigation, selection, and transitions.
- No F1 entry point is part of the design.
- The original Mod Loader's search feature must be preserved; the current ASCII polling implementation is a temporary incomplete adapter, not a reason to remove search.

## Next reverse-engineering work

1. Trace the VCS frontend's text-entry / keyboard-character path independently of the directional menu input routine.
2. Confirm how the game activates text entry, reports characters, handles backspace, and ends or times out input.
3. Inspect the live native page entry coordinates and alignment values, then trace where the frontend consumes them.
4. Only after those checks, update the adapter and add tests for the verified contract.
5. Validate the result in the running VCS x64 game; CI compilation and synthetic backend tests are not runtime validation.
