#include <modloader/vcs_x64/menu_extender_backend.hpp>
#include <modloader/vcs_x64/menu_hook_profile.hpp>

#include <cstring>
#include <iostream>

using namespace modloader::vcs_x64::menu;

namespace {
bool Check(bool value, const char* message) {
    if (!value) std::cerr << "FAIL: " << message << '\n';
    return value;
}

void SetKey(char (&destination)[8], const char* value) {
    std::memset(destination, 0, sizeof(destination));
    const std::size_t length = std::strlen(value);
    std::memcpy(destination, value, length < sizeof(destination) ? length : sizeof(destination));
}

bool Run() {
    MenuScreen screens[kMaxMenuPages]{};
    // Native VCS root pages are initialized with a null layout pointer;
    // the frontend renderer supplies its default-layout fallback.
    screens[kPauseMenuPage].layout = nullptr;
    screens[kPauseMenuPage].return_previous_page = nullptr;
    MenuExtenderBackend backend;
    if (!Check(backend.Initialize(screens, &screens[kPauseMenuPage]),
               "backend initializes with a native page using the default-layout fallback")) return false;
    if (!Check(!backend.Initialize(screens, &screens[kPauseMenuPage]),
               "duplicate initialization is rejected")) return false;
    if (!Check(backend.UsedPages() == static_cast<std::int32_t>(kScreenCount),
               "native VCS pages are reserved")) return false;

    MenuScreen* pages = backend.RegisterMenuPage(3);
    if (!Check(pages == &screens[kScreenCount], "first custom page follows 44 native pages")) return false;
    if (!Check(backend.UsedPages() == 47, "three custom pages are allocated")) return false;
    if (!Check(backend.GetPageIndex(pages) == 44, "custom page index is native table index")) return false;
    if (!Check(pages[0].layout == nullptr && pages[1].layout == nullptr,
               "custom pages preserve the native null-layout fallback")) return false;
    if (!Check(pages[0].previous_page == kNonePage,
               "new pages start with the native no-previous-page sentinel")) return false;
    if (!Check(backend.GetPageIndex(reinterpret_cast<MenuScreen*>(
                   reinterpret_cast<std::uintptr_t>(pages) + 1)) == -1,
               "unaligned page pointers are rejected")) return false;

    SetKey(pages[0].name, "ML_ROOT");
    SetKey(pages[1].name, "ML_MODS");
    SetKey(pages[2].name, "ML_CONFIG");
    if (!Check(backend.GetPage("ML_MODS") == &pages[1], "page lookup by key works")) return false;

    MenuEntry* target_entry = backend.AddTargetMenu(&pages[0], &pages[1], "ML_MODS");
    if (!Check(target_entry != nullptr, "target menu entry is created")) return false;
    if (!Check(target_entry->action == kActionChangeMenu, "target uses native change-page action")) return false;
    if (!Check(target_entry->target_menu == 45, "target index points to second custom page")) return false;
    if (!Check(pages[1].previous_page == 44, "target remembers previous custom page")) return false;
    if (!Check(target_entry->align == 3, "target entry uses menu button alignment")) return false;

    MenuEntry* before = backend.AddEntry(&pages[0]);
    if (!Check(before != nullptr, "second entry can be allocated")) return false;
    SetKey(before->name, "ML_EXIT");
    before->action = kActionGoBack;
    MenuEntry* inserted = backend.AddTargetMenuBefore(&pages[0], before, &pages[2], "ML_CONFIG");
    if (!Check(inserted == before, "target entry is inserted before existing entry")) return false;
    if (!Check(pages[0].entries[2].action == kActionGoBack &&
               EqualKey(pages[0].entries[2].name, "ML_EXIT"),
               "existing entry shifts without being overwritten")) return false;
    if (!Check(pages[2].previous_page == 44, "inserted target receives previous page")) return false;
    MenuEntry foreign{};
    if (!Check(backend.SetTargetMenu(&foreign, &pages[2], "ML_CONFIG") == nullptr,
               "foreign entry pointer is rejected")) return false;

    std::uint8_t menu_manager[0x1A8]{};
    const std::int32_t current_page = 45;
    const std::int32_t current_entry = 3;
    std::memcpy(menu_manager + kMenuManagerCurrentPageOffset,
        &current_page, sizeof(current_page));
    std::memcpy(menu_manager + kMenuManagerCurrentEntryOffset,
        &current_entry, sizeof(current_entry));
    int listener_token = 7;
    bool global_listener_called = false;
    void* global_listener = backend.RegisterUserInputListener(nullptr,
        [&global_listener_called](UserInputInfo& info) {
            global_listener_called = true;
            return info.page != nullptr && info.entry != nullptr;
        });
    bool page_listener_called = false;
    void* page_listener = backend.RegisterUserInputListener(&pages[1],
        [&page_listener_called, &listener_token, pages](UserInputInfo& info) {
            page_listener_called = true;
            if (info.page == nullptr || info.entry != &pages[1].entries[3] ||
                info.down != 1 || info.up != 0 || info.enter != 1 ||
                info.exit != 0 || info.wheel != 1) return false;
            info.wheel = -1;
            info.user = &listener_token;
            return true;
        });
    if (!Check(global_listener && page_listener && backend.HasUserInputListeners(),
               "user-input listeners register with stable handles")) return false;
    UserInputInfo input{};
    input.menumgr = menu_manager;
    input.down = 1;
    input.enter = 1;
    input.wheel = 1;
    if (!Check(backend.DispatchUserInput(input),
               "user-input dispatch propagates when listeners accept the event")) return false;
    if (!Check(global_listener_called && page_listener_called &&
               input.page == &pages[1] && input.entry == &pages[1].entries[3],
               "user-input event resolves the active native page and selected entry")) return false;
    if (!Check(input.wheel == -1 && input.user == &listener_token,
               "user-input listeners can mutate wheel direction and user data")) return false;
    if (!Check(backend.RemoveUserInputListener(page_listener) &&
               backend.RemoveUserInputListener(global_listener) &&
               !backend.HasUserInputListeners(),
               "user-input listeners can be removed safely")) return false;

    bool cancelled = false;
    backend.RegisterUserInputListener(nullptr, [](UserInputInfo&) { return false; });
    backend.RegisterUserInputListener(nullptr, [&cancelled](UserInputInfo&) {
        cancelled = true;
        return true;
    });
    UserInputInfo cancelled_input{};
    cancelled_input.menumgr = menu_manager;
    if (!Check(!backend.DispatchUserInput(cancelled_input) && !cancelled,
               "a listener can stop propagation before the native input routine")) return false;

    pages[1].entries[3].action = kActionGoBack;
    bool action_listener_called = false;
    void* action_listener = backend.RegisterActionListener(&pages[1],
        [&action_listener_called](ActionInfo& info) {
            action_listener_called = true;
            if (info.page == nullptr || info.entry == nullptr ||
                info.action != kActionGoBack ||
                info.wheel != 1 || info.enter != 0) return false;
            info.wheel = -1;
            info.enter = 1;
            return true;
        });
    if (!Check(action_listener && backend.HasActionListeners(),
               "action listeners register with stable handles")) return false;
    ActionInfo action{};
    action.menumgr = menu_manager;
    action.wheel = 1;
    if (!Check(backend.DispatchAction(action),
               "action dispatch propagates when listeners accept the event")) return false;
    if (!Check(action_listener_called && action.page == &pages[1] &&
               action.entry == &pages[1].entries[3] &&
               action.action == kActionGoBack,
               "action event resolves the active page, selected entry and native action")) return false;
    if (!Check(action.wheel == -1 && action.enter == 1,
               "action listeners can mutate wheel and enter state")) return false;
    if (!Check(backend.RemoveActionListener(action_listener) &&
               !backend.HasActionListeners(),
               "action listeners can be removed safely")) return false;
    pages[1].entries[3].action = -1;
    bool negative_action_preserved = false;
    backend.RegisterActionListener(&pages[1], [&negative_action_preserved](ActionInfo& info) {
        negative_action_preserved = info.action == -1;
        return true;
    });
    ActionInfo negative_action{};
    negative_action.menumgr = menu_manager;
    if (!Check(backend.DispatchAction(negative_action) && negative_action_preserved,
               "VCS negative native action values are preserved without byte truncation"))
        return false;
    pages[1].entries[3].action = kActionGoBack;

    if (!Check(IsMenuActionDispatchCallsite(0x140000000u, 0x140628828u),
               "verified common action call site is recognized")) return false;
    if (!Check(!IsMenuActionDispatchCallsite(0x140000000u, 0x14062C715u) &&
               !IsMenuActionDispatchCallsite(0x140000000u, 0x14062C728u),
               "menu wheel-navigation call sites are not mistaken for action dispatch"))
        return false;

    bool action_cancelled = false;
    backend.RegisterActionListener(nullptr, [](ActionInfo&) { return false; });
    backend.RegisterActionListener(nullptr, [&action_cancelled](ActionInfo&) {
        action_cancelled = true;
        return true;
    });
    ActionInfo cancelled_action{};
    cancelled_action.menumgr = menu_manager;
    if (!Check(!backend.DispatchAction(cancelled_action) && !action_cancelled,
               "an action listener can stop native action propagation")) return false;

    bool draw_listener_called = false;
    void* draw_listener = backend.RegisterDrawListener(&pages[1],
        [&draw_listener_called, pages](DrawInfo& info) {
            draw_listener_called = true;
            if (info.page == nullptr || info.entry != &pages[1].entries[3] ||
                info.drawtitle != 1) return false;
            info.drawtitle = 0;
            return true;
        });
    if (!Check(draw_listener && backend.HasDrawListeners(),
               "draw listeners register with stable handles")) return false;
    DrawInfo draw{};
    draw.menumgr = menu_manager;
    draw.drawtitle = 1;
    if (!Check(backend.DispatchDraw(draw) && draw_listener_called &&
               draw.page == &pages[1] && draw.entry == &pages[1].entries[3] &&
               draw.drawtitle == 0,
               "draw events resolve the active page and allow title mutation")) return false;
    if (!Check(backend.RemoveDrawListener(draw_listener) &&
               !backend.HasDrawListeners(),
               "draw listeners can be removed safely")) return false;
    bool draw_cancelled = false;
    backend.RegisterDrawListener(nullptr, [](DrawInfo&) { return false; });
    backend.RegisterDrawListener(nullptr, [&draw_cancelled](DrawInfo&) {
        draw_cancelled = true;
        return true;
    });
    DrawInfo cancelled_draw{};
    cancelled_draw.menumgr = menu_manager;
    if (!Check(!backend.DispatchDraw(cancelled_draw) && !draw_cancelled,
               "a draw listener can stop native draw propagation")) return false;

    int background_sprite_token = 1;
    int background_rect_token = 2;
    int background_rgba_token = 3;
    bool background_listener_called = false;
    void* background_listener = backend.RegisterBackgroundListener(&pages[1],
        [&background_listener_called, &background_sprite_token,
         &background_rect_token, &background_rgba_token](BackgroundInfo& info) {
            background_listener_called = true;
            if (info.page == nullptr || info.entry != nullptr ||
                info.sprite != &background_sprite_token ||
                info.rect != &background_rect_token || info.rgba != &background_rgba_token)
                return false;
            info.sprite = &background_rgba_token;
            info.rect = &background_sprite_token;
            return true;
        });
    if (!Check(background_listener && backend.HasBackgroundListeners(),
               "background listeners register with stable handles")) return false;
    BackgroundInfo background{};
    background.menumgr = menu_manager;
    background.sprite = &background_sprite_token;
    background.rect = &background_rect_token;
    background.rgba = &background_rgba_token;
    if (!Check(backend.DispatchBackground(background) && background_listener_called &&
               background.page == &pages[1] && background.entry == nullptr &&
               background.sprite == &background_rgba_token &&
               background.rect == &background_sprite_token,
               "background events resolve the active page and allow native draw data mutation"))
        return false;
    if (!Check(backend.RemoveBackgroundListener(background_listener) &&
               !backend.HasBackgroundListeners(),
               "background listeners can be removed safely")) return false;
    bool background_cancelled = false;
    backend.RegisterBackgroundListener(nullptr, [](BackgroundInfo&) { return false; });
    backend.RegisterBackgroundListener(nullptr, [&background_cancelled](BackgroundInfo&) {
        background_cancelled = true;
        return true;
    });
    BackgroundInfo cancelled_background{};
    cancelled_background.menumgr = menu_manager;
    if (!Check(!backend.DispatchBackground(cancelled_background) && !background_cancelled,
               "a background listener can stop native background propagation")) return false;

    MenuScreen* state_page = nullptr;
    MenuEntry* state_entry = nullptr;
    const char* state_key = pages[1].entries[3].name;
    if (!Check(backend.ResolveEntryFromGxt(state_key, state_page, state_entry) &&
               state_page == &pages[1] && state_entry == &pages[1].entries[3],
               "state-text GXT key resolves to its owning custom page and entry")) return false;
    bool state_listener_called = false;
    void* state_listener = backend.RegisterStateTextListener(&pages[1],
        [&state_listener_called, pages](StateTextInfo& info) {
            state_listener_called = true;
            if (info.page != &pages[1] || info.entry != &pages[1].entries[3] ||
                info.parsing_entry != &pages[1].entries[3] ||
                std::strcmp(info.gxtentry, "FEL_TEST") != 0) return false;
            info.gxtentry = "ML_TEST";
            return true;
        });
    if (!Check(state_listener && backend.HasStateTextListeners(),
               "state-text listeners register with stable handles")) return false;
    std::memcpy(pages[1].entries[3].name, "FEL_TEST", 8);
    StateTextInfo state{};
    state.page = &pages[1];
    state.entry = &pages[1].entries[3];
    state.parsing_entry = &pages[1].entries[3];
    state.gxtentry = pages[1].entries[3].name;
    if (!Check(backend.DispatchStateText(state) && state_listener_called &&
               std::strcmp(state.gxtentry, "ML_TEST") == 0,
               "state-text listeners can replace the GXT key for a specific entry")) return false;
    if (!Check(backend.RemoveStateTextListener(state_listener) &&
               !backend.HasStateTextListeners(),
               "state-text listeners can be removed safely")) return false;
    bool state_cancelled = false;
    backend.RegisterStateTextListener(nullptr, [](StateTextInfo&) { return false; });
    backend.RegisterStateTextListener(nullptr, [&state_cancelled](StateTextInfo&) {
        state_cancelled = true;
        return true;
    });
    StateTextInfo cancelled_state{};
    cancelled_state.page = &pages[1];
    cancelled_state.parsing_entry = &pages[1].entries[3];
    if (!Check(!backend.DispatchStateText(cancelled_state) && !state_cancelled,
               "a state-text listener can stop native text lookup propagation")) return false;

    MenuScreen* relative_pages = backend.RegisterMenuPage(3);
    if (!Check(relative_pages == &screens[47], "relative pages follow previously allocated pages")) return false;
    relative_pages[0].previous_page = -32;
    relative_pages[1].previous_page = 0;
    relative_pages[2].previous_page = kNonePage;
    relative_pages[0].entries[0].target_menu = 1;
    relative_pages[1].entries[0].target_menu = -29;
    relative_pages[2].entries[0].target_menu = kNonePage;
    backend.RelativeSetup(relative_pages, 2);
    if (!Check(relative_pages[0].previous_page == 32,
               "negative previous-page references remain absolute")) return false;
    if (!Check(relative_pages[1].previous_page == 47,
               "non-negative previous-page references become relative")) return false;
    if (!Check(relative_pages[0].entries[0].target_menu == 48,
               "non-negative target-page references become relative")) return false;
    if (!Check(relative_pages[1].entries[0].target_menu == 29,
               "negative target-page references remain absolute")) return false;
    if (!Check(relative_pages[2].previous_page == kNonePage &&
               relative_pages[2].entries[0].target_menu == kNonePage,
               "native no-page sentinel is preserved")) return false;

    MenuScreen* last_pages = backend.RegisterMenuPage(77);
    if (!Check(last_pages == &screens[50], "remaining page range can be allocated")) return false;
    if (!Check(backend.UsedPages() == 127, "all 127 slots are accounted for")) return false;
    if (!Check(backend.RegisterMenuPage() == nullptr, "page allocation cannot exceed 127")) return false;
    if (!Check(backend.GetPage(127) == nullptr, "out-of-range page lookup is rejected")) return false;

    backend.Reset();
    if (!Check(!backend.IsInitialized() && backend.GetPage(44) == nullptr,
               "reset invalidates the backend before the native table is released")) return false;
    if (!Check(backend.Initialize(screens, &screens[kPauseMenuPage]),
               "backend can be reinitialized after reset")) return false;

    return true;
}
}

int main() {
    if (!Run()) return 1;
    std::cout << "VCS MenuExtender backend tests passed\n";
    return 0;
}
