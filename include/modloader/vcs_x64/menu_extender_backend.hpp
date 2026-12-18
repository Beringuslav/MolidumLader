#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <list>
#include <utility>

#include <modloader/vcs_x64/menu_layout.hpp>

namespace modloader {
namespace vcs_x64 {
namespace menu {

// Mirrors the upstream MenuExtender UserInputInfo payload using VCS-native
// page and entry records.
struct UserInputInfo {
    void* menumgr = nullptr;
    MenuScreen* page = nullptr;
    MenuEntry* entry = nullptr;
    void* user = nullptr;
    std::uint8_t down = 0;
    std::uint8_t up = 0;
    std::uint8_t enter = 0;
    std::uint8_t exit = 0;
    std::int8_t wheel = 0;
};

struct BackgroundInfo {
    void* menumgr = nullptr;
    MenuScreen* page = nullptr;
    MenuEntry* entry = nullptr;
    void* user = nullptr;
    void* sprite = nullptr;
    void* rect = nullptr;
    void* rgba = nullptr;
};

struct StateTextInfo {
    void* ctext = nullptr;
    MenuScreen* page = nullptr;
    MenuEntry* entry = nullptr;
    MenuEntry* parsing_entry = nullptr;
    void* user = nullptr;
    const char* gxtentry = nullptr;
    const wchar_t* text = nullptr;
};

struct DrawInfo {
    void* menumgr = nullptr;
    MenuScreen* page = nullptr;
    MenuEntry* entry = nullptr;
    void* user = nullptr;
    std::uint8_t drawtitle = 0;
};

struct ActionInfo {
    void* menumgr = nullptr;
    MenuScreen* page = nullptr;
    MenuEntry* entry = nullptr;
    void* user = nullptr;
    std::int32_t action = 0;
    std::int8_t wheel = 0;
    std::uint8_t enter = 0;
};

// VCS-native page/entry backend for the original Mod Loader menu manager.
// Event/action dispatch is supplied by the VCS frontend hook backend.
class MenuExtenderBackend {
public:
    bool Initialize(MenuScreen* screens, const MenuScreen* page_template,
                    const char** failure_reason = nullptr) {
        if (failure_reason) *failure_reason = nullptr;
        const auto fail = [failure_reason](const char* reason) {
            if (failure_reason) *failure_reason = reason;
            return false;
        };
        if (!screens) return fail("native menu screen table is null");
        if (!page_template) return fail("native menu layout template is null");
        if (initialized_) return fail("MenuExtender backend is already initialized");

        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(screens);
        const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(page_template);
        const std::uintptr_t table_bytes =
            static_cast<std::uintptr_t>(kScreenCount) * sizeof(MenuScreen);
        if (base > (std::numeric_limits<std::uintptr_t>::max)() - table_bytes)
            return fail("native menu screen table address range overflowed");
        const std::uintptr_t end = base + table_bytes;
        if (address < base || address >= end)
            return fail("layout template is outside the 44-page native VCS table");
        if ((address - base) % sizeof(MenuScreen) != 0)
            return fail("layout template is not aligned to a native VCS page");
        // A null layout is a valid native VCS state: the frontend draw
        // routine explicitly falls back to its default layout metrics.
        // Preserve the template's pointer verbatim, including nullptr.

        screens_ = screens;
        user_input_listeners_.clear();
        action_listeners_.clear();
        draw_listeners_.clear();
        background_listeners_.clear();
        state_text_listeners_.clear();
        template_layout_ = page_template->layout;
        template_return_previous_page_ = page_template->return_previous_page;
        used_pages_ = static_cast<std::int32_t>(kScreenCount);
        initialized_ = true;
        return true;
    }

    MenuScreen* RegisterMenuPage(std::int32_t quantity = 1) {
        if (!initialized_ || quantity <= 0 || quantity > static_cast<std::int32_t>(kMaxMenuPages) - used_pages_)
            return nullptr;

        MenuScreen* result = screens_ + used_pages_;
        std::memset(result, 0, static_cast<std::size_t>(quantity) * sizeof(MenuScreen));
        for (std::int32_t i = 0; i < quantity; ++i) {
            result[i].previous_page = kNonePage;
            result[i].layout = template_layout_;
            result[i].return_previous_page = template_return_previous_page_;
        }
        used_pages_ += quantity;
        return result;
    }

    MenuScreen* GetPage(std::int32_t index) const {
        return initialized_ && index >= 0 && index < used_pages_
            ? screens_ + index : nullptr;
    }

    MenuScreen* GetPage(const char* key) const {
        return GetPage(key, screens_, static_cast<std::size_t>(used_pages_));
    }

    MenuScreen* GetPage(const char* key, MenuScreen* pages, std::size_t count) const {
        if (!key || !pages) return nullptr;
        for (std::size_t i = 0; i < count; ++i) {
            if (EqualKey(pages[i].name, key)) return pages + i;
        }
        return nullptr;
    }

    std::int32_t GetPageIndex(const MenuScreen* page) const {
        if (!initialized_ || !page) return -1;
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(screens_);
        const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(page);
        const std::uintptr_t end =
            base + static_cast<std::size_t>(used_pages_) * sizeof(MenuScreen);
        if (address < base || address >= end ||
            (address - base) % sizeof(MenuScreen) != 0) return -1;
        return static_cast<std::int32_t>((address - base) / sizeof(MenuScreen));
    }

    MenuEntry* AddEntry(MenuScreen* page) const {
        if (!OwnsPage(page)) return nullptr;
        for (MenuEntry& entry : page->entries) {
            if (IsEmptyEntry(entry)) return &entry;
        }
        return nullptr;
    }

    MenuEntry* AddEntryBefore(MenuScreen* page, MenuEntry* before) const {
        if (!OwnsPage(page) || !OwnsEntry(page, before)) return nullptr;
        MenuEntry* begin = page->entries;
        MenuEntry* end = begin + kEntryCount;
        const std::uintptr_t before_address = reinterpret_cast<std::uintptr_t>(before);
        const std::uintptr_t begin_address = reinterpret_cast<std::uintptr_t>(begin);
        const std::uintptr_t end_address = reinterpret_cast<std::uintptr_t>(end);
        if (before_address < begin_address || before_address >= end_address ||
            (before_address - begin_address) % sizeof(MenuEntry) != 0 ||
            !IsEmptyEntry(*(end - 1))) return nullptr;

        const std::size_t index = (before_address - begin_address) / sizeof(MenuEntry);
        const std::size_t move_count = kEntryCount - index - 1;
        if (move_count != 0)
            std::memmove(before + 1, before, move_count * sizeof(MenuEntry));
        std::memset(before, 0, sizeof(MenuEntry));
        return before;
    }

    MenuEntry* AddTargetMenu(
        MenuScreen* page, MenuScreen* target, const char* text) const {
        if (!OwnsPage(page) || GetPageIndex(target) < 0 || !text) return nullptr;
        return SetTargetMenu(AddEntry(page), target, text, page);
    }

    MenuEntry* AddTargetMenuBefore(
        MenuScreen* page, MenuEntry* before,
        MenuScreen* target, const char* text) const {
        if (!OwnsPage(page) || GetPageIndex(target) < 0 || !text) return nullptr;
        return SetTargetMenu(AddEntryBefore(page, before), target, text, page);
    }

    MenuEntry* SetTargetMenu(
        MenuEntry* entry, MenuScreen* target,
        const char* text, MenuScreen* previous = nullptr) const {
        if (!entry || !OwnsEntry(entry) || !target ||
            GetPageIndex(target) < 0 || !text) return nullptr;

        if (previous) {
            const std::int32_t previous_index = GetPageIndex(previous);
            if (previous_index < 0) return nullptr;
            target->previous_page = previous_index;
        }

        entry->action = kActionChangeMenu;
        std::memset(entry->name, 0, sizeof(entry->name));
        const std::size_t length = std::strlen(text);
        const std::size_t copy_length =
            length < sizeof(entry->name) ? length : sizeof(entry->name);
        std::memcpy(entry->name, text, copy_length);
        entry->cfo = nullptr;
        entry->save_slot = 0;
        entry->target_menu = GetPageIndex(target);
        entry->align = 3;
        return entry;
    }

    void RelativeSetup(MenuScreen* pages, std::size_t count) const {
        const std::int32_t base = GetPageIndex(pages);
        if (base < 0 || count == 0 ||
            count > static_cast<std::size_t>(used_pages_ - base)) return;

        for (std::size_t i = 0; i < count; ++i) {
            MenuScreen& page = pages[i];
            if (page.previous_page != kNonePage) {
                page.previous_page = page.previous_page < 0
                    ? -page.previous_page : base + page.previous_page;
            }

            for (MenuEntry& entry : page.entries) {
                if (entry.target_menu != kNonePage) {
                    entry.target_menu = entry.target_menu < 0
                        ? -entry.target_menu : base + entry.target_menu;
                }
            }
        }
    }

    void* RegisterUserInputListener(
        MenuScreen* page, std::function<bool(UserInputInfo&)> handler) {
        if (!initialized_ || !handler || (page && !OwnsPage(page))) return nullptr;
        user_input_listeners_.push_back(UserInputListener{page, std::move(handler)});
        return &user_input_listeners_.back();
    }

    bool RemoveUserInputListener(void* handle) {
        if (!handle) return false;
        for (auto it = user_input_listeners_.begin(); it != user_input_listeners_.end(); ++it) {
            if (&*it == handle) {
                user_input_listeners_.erase(it);
                return true;
            }
        }
        return false;
    }

    bool DispatchUserInput(UserInputInfo& info) const {
        if (!initialized_ || !info.menumgr) return true;

        PopulateCurrentEntry(info.menumgr, info.page, info.entry);

        for (const UserInputListener& listener : user_input_listeners_) {
            if (listener.page && listener.page != info.page) continue;
            if (!listener.handler(info)) return false;
        }
        return true;
    }

    bool HasUserInputListeners() const {
        return !user_input_listeners_.empty();
    }

    void* RegisterActionListener(
        MenuScreen* page, std::function<bool(ActionInfo&)> handler) {
        if (!initialized_ || !handler || (page && !OwnsPage(page))) return nullptr;
        action_listeners_.push_back(ActionListener{page, std::move(handler)});
        return &action_listeners_.back();
    }

    bool RemoveActionListener(void* handle) {
        if (!handle) return false;
        for (auto it = action_listeners_.begin(); it != action_listeners_.end(); ++it) {
            if (&*it == handle) {
                action_listeners_.erase(it);
                return true;
            }
        }
        return false;
    }

    bool DispatchAction(ActionInfo& info) const {
        if (!initialized_ || !info.menumgr) return true;
        PopulateCurrentEntry(info.menumgr, info.page, info.entry);
        if (info.entry) info.action = info.entry->action;
        for (const ActionListener& listener : action_listeners_) {
            if (listener.page && listener.page != info.page) continue;
            if (!listener.handler(info)) return false;
        }
        return true;
    }

    bool HasActionListeners() const {
        return !action_listeners_.empty();
    }

    void* RegisterDrawListener(
        MenuScreen* page, std::function<bool(DrawInfo&)> handler) {
        if (!initialized_ || !handler || (page && !OwnsPage(page))) return nullptr;
        draw_listeners_.push_back(DrawListener{page, std::move(handler)});
        return &draw_listeners_.back();
    }

    bool RemoveDrawListener(void* handle) {
        if (!handle) return false;
        for (auto it = draw_listeners_.begin(); it != draw_listeners_.end(); ++it) {
            if (&*it == handle) {
                draw_listeners_.erase(it);
                return true;
            }
        }
        return false;
    }

    bool DispatchDraw(DrawInfo& info) const {
        if (!initialized_ || !info.menumgr) return true;
        PopulateCurrentEntry(info.menumgr, info.page, info.entry);
        for (const DrawListener& listener : draw_listeners_) {
            if (listener.page && listener.page != info.page) continue;
            if (!listener.handler(info)) return false;
        }
        return true;
    }

    bool HasDrawListeners() const {
        return !draw_listeners_.empty();
    }

    void* RegisterBackgroundListener(
        MenuScreen* page, std::function<bool(BackgroundInfo&)> handler) {
        if (!initialized_ || !handler || (page && !OwnsPage(page))) return nullptr;
        background_listeners_.push_back(BackgroundListener{page, std::move(handler)});
        return &background_listeners_.back();
    }

    bool RemoveBackgroundListener(void* handle) {
        if (!handle) return false;
        for (auto it = background_listeners_.begin(); it != background_listeners_.end(); ++it) {
            if (&*it == handle) {
                background_listeners_.erase(it);
                return true;
            }
        }
        return false;
    }

    bool DispatchBackground(BackgroundInfo& info) const {
        if (!initialized_ || !info.menumgr) return true;
        PopulateCurrentEntry(info.menumgr, info.page, info.entry);
        info.entry = nullptr;
        for (const BackgroundListener& listener : background_listeners_) {
            if (listener.page && listener.page != info.page) continue;
            if (!listener.handler(info)) return false;
        }
        return true;
    }

    bool HasBackgroundListeners() const {
        return !background_listeners_.empty();
    }

    void* RegisterStateTextListener(
        MenuScreen* page, std::function<bool(StateTextInfo&)> handler) {
        if (!initialized_ || !handler || (page && !OwnsPage(page))) return nullptr;
        state_text_listeners_.push_back(StateTextListener{page, std::move(handler)});
        return &state_text_listeners_.back();
    }

    bool RemoveStateTextListener(void* handle) {
        if (!handle) return false;
        for (auto it = state_text_listeners_.begin(); it != state_text_listeners_.end(); ++it) {
            if (&*it == handle) {
                state_text_listeners_.erase(it);
                return true;
            }
        }
        return false;
    }

    bool DispatchStateText(StateTextInfo& info) const {
        if (!initialized_ || !info.page || !info.parsing_entry) return true;
        for (const StateTextListener& listener : state_text_listeners_) {
            if (listener.page && listener.page != info.page) continue;
            if (!listener.handler(info)) return false;
        }
        return true;
    }

    bool ResolveEntryFromGxt(
        const char* gxtentry, MenuScreen*& page, MenuEntry*& entry) const {
        page = nullptr;
        entry = nullptr;
        if (!initialized_ || !gxtentry || !screens_) return false;

        const std::uintptr_t name_address =
            reinterpret_cast<std::uintptr_t>(gxtentry);
        if (name_address < offsetof(MenuEntry, name)) return false;
        const std::uintptr_t entry_address =
            name_address - offsetof(MenuEntry, name);
        const std::uintptr_t screens_address =
            reinterpret_cast<std::uintptr_t>(screens_);
        if (entry_address < screens_address) return false;

        const std::uintptr_t offset = entry_address - screens_address;
        const std::uintptr_t page_index = offset / sizeof(MenuScreen);
        const std::uintptr_t page_offset = offset % sizeof(MenuScreen);
        if (page_index < kScreenCount ||
            page_index >= static_cast<std::uintptr_t>(used_pages_) ||
            page_offset < offsetof(MenuScreen, entries))
            return false;

        const std::uintptr_t entries_offset =
            page_offset - offsetof(MenuScreen, entries);
        if (entries_offset % sizeof(MenuEntry) != 0) return false;
        const std::uintptr_t entry_index = entries_offset / sizeof(MenuEntry);
        if (entry_index >= kEntryCount) return false;

        page = &screens_[page_index];
        entry = &page->entries[entry_index];
        return entry->name == gxtentry;
    }

    bool HasStateTextListeners() const {
        return !state_text_listeners_.empty();
    }

    std::int32_t UsedPages() const { return used_pages_; }
    bool IsInitialized() const { return initialized_; }

    void Reset() {
        user_input_listeners_.clear();
        action_listeners_.clear();
        draw_listeners_.clear();
        background_listeners_.clear();
        state_text_listeners_.clear();
        screens_ = nullptr;
        template_layout_ = nullptr;
        template_return_previous_page_ = nullptr;
        used_pages_ = 0;
        initialized_ = false;
    }

private:
    bool OwnsPage(const MenuScreen* page) const {
        return GetPageIndex(page) >= 0;
    }

    bool OwnsEntry(const MenuEntry* entry) const {
        if (!entry || !initialized_) return false;
        for (std::int32_t i = 0; i < used_pages_; ++i) {
            if (OwnsEntry(screens_ + i, entry)) return true;
        }
        return false;
    }

    bool OwnsEntry(const MenuScreen* page, const MenuEntry* entry) const {
        if (!OwnsPage(page) || !entry) return false;
        const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(page->entries);
        const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(entry);
        const std::uintptr_t end = begin + sizeof(page->entries);
        return address >= begin && address < end &&
            (address - begin) % sizeof(MenuEntry) == 0;
    }

    struct UserInputListener {
        MenuScreen* page = nullptr;
        std::function<bool(UserInputInfo&)> handler;
    };

    struct ActionListener {
        MenuScreen* page = nullptr;
        std::function<bool(ActionInfo&)> handler;
    };

    struct DrawListener {
        MenuScreen* page = nullptr;
        std::function<bool(DrawInfo&)> handler;
    };

    struct BackgroundListener {
        MenuScreen* page = nullptr;
        std::function<bool(BackgroundInfo&)> handler;
    };

    struct StateTextListener {
        MenuScreen* page = nullptr;
        std::function<bool(StateTextInfo&)> handler;
    };

    void PopulateCurrentEntry(void* menu_manager,
                              MenuScreen*& page, MenuEntry*& entry) const {
        page = nullptr;
        entry = nullptr;
        if (!menu_manager) return;
        const auto* manager = static_cast<const std::uint8_t*>(menu_manager);
        std::int32_t page_index = -1;
        std::int32_t entry_index = -1;
        std::memcpy(&page_index, manager + kMenuManagerCurrentPageOffset, sizeof(page_index));
        std::memcpy(&entry_index, manager + kMenuManagerCurrentEntryOffset, sizeof(entry_index));
        page = GetPage(page_index);
        if (page && entry_index >= 0 &&
            entry_index < static_cast<std::int32_t>(kEntryCount))
            entry = &page->entries[entry_index];
    }

    std::list<UserInputListener> user_input_listeners_;
    std::list<ActionListener> action_listeners_;
    std::list<DrawListener> draw_listeners_;
    std::list<BackgroundListener> background_listeners_;
    std::list<StateTextListener> state_text_listeners_;
    MenuScreen* screens_ = nullptr;
    void* template_layout_ = nullptr;
    void (*template_return_previous_page_)() = nullptr;
    std::int32_t used_pages_ = 0;
    bool initialized_ = false;
};

} // namespace menu
} // namespace vcs_x64
} // namespace modloader
