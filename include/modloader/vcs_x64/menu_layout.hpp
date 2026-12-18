#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace modloader {
namespace vcs_x64 {
namespace menu {

constexpr std::uint32_t kScreenTableRva = 0x00CA2E20u;
constexpr std::uint32_t kScreenCount = 44u;
constexpr std::uint32_t kMaxMenuPages = 127u;
constexpr std::uint32_t kScreenSize = 0x2F0u;
constexpr std::uint32_t kEntryCount = 18u;
constexpr std::uint32_t kEntrySize = 0x28u;

constexpr std::int32_t kStartMenuPage = 29;
constexpr std::int32_t kPauseMenuPage = 32;
constexpr std::int32_t kGraphicsSettingsPage = 41;
constexpr std::int32_t kDetectJoystickPage = 42;
constexpr std::int32_t kOutroPage = 43;
// Upstream MenuExtender starts allocating custom pages after the 44 native VCS pages.
constexpr std::int32_t kModLoaderRootPage = 44;
constexpr std::int32_t kModLoaderPauseRootPage = 45;
constexpr std::int32_t kNonePage = 33;

constexpr std::size_t kMenuManagerCurrentEntryOffset = 0x3Cu;
constexpr std::size_t kMenuManagerCurrentPageOffset = 0x1A4u;

constexpr std::int32_t kActionNothing = 0;
constexpr std::int32_t kActionChangeMenu = 4;
constexpr std::int32_t kActionGoBack = 34;
constexpr std::int32_t kActionCfoDynamic = -1;

constexpr char kModLoaderLabel[8] = "ML_VCS";
// Display text is deliberately invariant across every supported game language.
constexpr char kModLoaderDisplayText[] = "Modloader";
static_assert(sizeof(kModLoaderDisplayText) - 1 == 9, "Modloader display text must remain exact");

struct MenuEntry {
    std::int32_t action;
    char name[8];
    std::uint32_t alignment_padding;
    void* cfo;
    std::int32_t save_slot;
    std::int32_t target_menu;
    std::uint16_t x;
    std::uint16_t y;
    std::uint8_t align;
    std::uint8_t tail_padding[3];
};

struct MenuScreen {
    char name[8];
    std::int32_t previous_page;
    std::uint32_t alignment_padding;
    void* layout;
    void (*return_previous_page)();
    MenuEntry entries[kEntryCount];
};

struct MenuEntryBackup {
    MenuScreen* screen = nullptr;
    MenuScreen* target_screen = nullptr;
    std::uint32_t index = 0;
    std::int32_t original_target_previous_page = 0;
    std::int32_t expected_target_previous_page = 0;
    MenuEntry original_exit{};
    bool installed = false;
};

struct MenuPatchState {
    MenuEntryBackup start;
    MenuEntryBackup pause;
    bool installed = false;
};

static_assert(sizeof(MenuEntry) == kEntrySize, "Unexpected VCS CMenuEntry size");
static_assert(offsetof(MenuScreen, entries) == 0x20, "Unexpected VCS CMenuScreen header size");
static_assert(sizeof(MenuScreen) == kScreenSize, "Unexpected VCS CMenuScreen size");

inline bool EqualKey(const char* actual, const char* expected) {
    return actual && expected && std::memcmp(actual, expected, 8) == 0;
}

inline bool IsEmptyEntry(const MenuEntry& entry) {
    return entry.action == kActionNothing &&
        entry.name[0] == '\0' &&
        entry.cfo == nullptr &&
        entry.save_slot == 0 &&
        entry.target_menu == 0 &&
        entry.x == 0 &&
        entry.y == 0 &&
        entry.align == 0;
}

inline bool IsEmptyScreen(const MenuScreen& screen) {
    if (screen.name[0] != '\0' || screen.layout || screen.return_previous_page) return false;
    for (const MenuEntry& entry : screen.entries) {
        if (!IsEmptyEntry(entry)) return false;
    }
    return true;
}

inline bool ValidateExitEntry(
    const MenuScreen& screen,
    std::uint32_t expected_index) {
    if (expected_index >= kEntryCount) return false;
    const MenuEntry& entry = screen.entries[expected_index];
    return entry.action == kActionChangeMenu &&
        EqualKey(entry.name, "FEP_QUI") &&
        entry.target_menu == 28;
}

inline bool ValidateMenuTable(
    const std::uint8_t* image_base,
    std::uint32_t image_size,
    MenuScreen*& output) {
    output = nullptr;
    const std::uint64_t table_end =
        static_cast<std::uint64_t>(kScreenTableRva) +
        static_cast<std::uint64_t>(kScreenCount) * kScreenSize;
    if (!image_base || table_end > image_size) return false;

    auto* screens = reinterpret_cast<MenuScreen*>(
        const_cast<std::uint8_t*>(image_base) + kScreenTableRva);

    if (!EqualKey(screens[kStartMenuPage].name, "FEM_MM") ||
        !EqualKey(screens[kPauseMenuPage].name, "FET_PAU") ||
        !EqualKey(screens[kGraphicsSettingsPage].name, "FET_GFX") ||
        !EqualKey(screens[kDetectJoystickPage].name, "FET_JOD") ||
        !ValidateExitEntry(screens[kStartMenuPage], 2) ||
        !ValidateExitEntry(screens[kPauseMenuPage], 6) ||
        !IsEmptyScreen(screens[kOutroPage])) return false;

    output = screens;
    return true;
}

inline bool InstallEntryBeforeExit(
    MenuScreen* screens,
    MenuScreen& screen,
    std::uint32_t exit_index,
    std::int32_t target_page,
    MenuEntryBackup& backup) {
    if (!screens || backup.installed || exit_index + 1 >= kEntryCount ||
        !ValidateExitEntry(screen, exit_index) ||
        !IsEmptyEntry(screen.entries[exit_index + 1]) ||
        target_page < kScreenCount || target_page >= kMaxMenuPages) return false;

    std::int32_t source_page = -1;
    for (std::int32_t i = 0; i < kMaxMenuPages; ++i) {
        if (&screens[i] == &screen) {
            source_page = i;
            break;
        }
    }
    if (source_page < 0) return false;

    for (const MenuEntry& entry : screen.entries) {
        if (EqualKey(entry.name, kModLoaderLabel)) return false;
    }

    MenuScreen* target_screen = &screens[target_page];
    // The native VCS frontend supports pages with a null layout pointer
    // and renders them through its default-layout fallback.
    if (target_screen->name[0] == '\0') return false;
    backup.screen = &screen;
    backup.target_screen = target_screen;
    backup.index = exit_index;
    backup.original_target_previous_page = target_screen->previous_page;
    backup.expected_target_previous_page = source_page;
    backup.original_exit = screen.entries[exit_index];

    screen.entries[exit_index + 1] = screen.entries[exit_index];

    MenuEntry inserted{};
    inserted.action = kActionChangeMenu;
    std::memcpy(inserted.name, kModLoaderLabel, sizeof(kModLoaderLabel));
    inserted.cfo = nullptr;
    inserted.save_slot = 0;
    inserted.target_menu = target_page;
    inserted.x = backup.original_exit.x;
    inserted.y = backup.original_exit.y;
    inserted.align = backup.original_exit.align;
    screen.entries[exit_index] = inserted;
    target_screen->previous_page = source_page;

    backup.installed = true;
    return true;
}

inline bool RestoreEntry(MenuEntryBackup& backup) {
    if (!backup.installed || !backup.screen ||
        backup.index + 1 >= kEntryCount) return false;

    MenuEntry& inserted = backup.screen->entries[backup.index];
    MenuEntry& shifted_exit = backup.screen->entries[backup.index + 1];
    if (inserted.action != kActionChangeMenu ||
        !EqualKey(inserted.name, kModLoaderLabel) ||
        std::memcmp(&shifted_exit, &backup.original_exit, sizeof(MenuEntry)) != 0) return false;

    backup.screen->entries[backup.index] = backup.original_exit;
    std::memset(&backup.screen->entries[backup.index + 1], 0, sizeof(MenuEntry));
    if (backup.target_screen &&
        backup.target_screen->previous_page == backup.expected_target_previous_page) {
        backup.target_screen->previous_page = backup.original_target_previous_page;
    }
    backup.installed = false;
    backup.screen = nullptr;
    backup.target_screen = nullptr;
    return true;
}

// Call only after the original menu manager has registered and populated pages 44 and 45.
inline bool InstallMenuEntries(MenuScreen* screens, MenuPatchState& state) {
    if (!screens || state.installed) return false;

    if (!InstallEntryBeforeExit(
            screens, screens[kStartMenuPage], 2, kModLoaderRootPage, state.start)) return false;

    if (!InstallEntryBeforeExit(
            screens, screens[kPauseMenuPage], 6, kModLoaderPauseRootPage, state.pause)) {
        RestoreEntry(state.start);
        return false;
    }

    state.installed = true;
    return true;
}

// Revalidate the two native menu rows while the frontend is alive. The game may
// rebuild its menu table after frontend transitions; in that case the original
// Exit Game row is restored and the Mod Loader row must be inserted again.
inline bool EnsureMenuEntry(
    MenuScreen* screens,
    MenuScreen& screen,
    std::uint32_t exit_index,
    std::int32_t target_page,
    MenuEntryBackup& backup) {
    if (!screens) return false;

    if (backup.installed) {
        const MenuEntry& inserted = screen.entries[exit_index];
        const MenuEntry& shifted_exit = screen.entries[exit_index + 1];
        if (inserted.action == kActionChangeMenu &&
            EqualKey(inserted.name, kModLoaderLabel) &&
            inserted.target_menu == target_page &&
            std::memcmp(&shifted_exit, &backup.original_exit, sizeof(MenuEntry)) == 0)
            return true;

        // A native frontend rebuild puts Exit Game back in its original slot.
        // Discard only our stale backup when that exact clean state is present.
        if (!ValidateExitEntry(screen, exit_index) ||
            !IsEmptyEntry(screen.entries[exit_index + 1]))
            return false;
        backup = {};
    }

    return InstallEntryBeforeExit(screens, screen, exit_index, target_page, backup);
}

inline bool MaintainMenuEntries(MenuScreen* screens, MenuPatchState& state) {
    if (!screens) return false;
    const bool start_ok = EnsureMenuEntry(
        screens, screens[kStartMenuPage], 2, kModLoaderRootPage, state.start);
    const bool pause_ok = EnsureMenuEntry(
        screens, screens[kPauseMenuPage], 6, kModLoaderPauseRootPage, state.pause);
    state.installed = start_ok && pause_ok;
    return state.installed;
}

inline bool RestoreMenuEntries(MenuPatchState& state) {
    if (!state.installed) return false;
    const bool pause_restored = RestoreEntry(state.pause);
    const bool start_restored = RestoreEntry(state.start);
    state.installed = !(pause_restored && start_restored);
    return pause_restored && start_restored;
}

} // namespace menu
} // namespace vcs_x64
} // namespace modloader
