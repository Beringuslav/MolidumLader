#include <stdinc.hpp>
#include "loader.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <modloader/vcs_x64/menu_extender_backend.hpp>
#include <modloader/vcs_x64/menu_layout.hpp>

using namespace modloader;
using namespace modloader::vcs_x64::menu;

extern MenuExtenderBackend* GetVcsMenuExtenderBackend();

namespace {

constexpr std::size_t kModsPerPage = 9;
constexpr std::uint64_t kMegabyte = 1024ull * 1024ull;
constexpr std::size_t kModsControlFirst = kModsPerPage;
constexpr std::size_t kModsSearchEntry = kModsControlFirst + 3;
constexpr std::size_t kModsPageInfoEntry = kModsControlFirst + 4;
constexpr std::chrono::seconds kSearchTimeout(2);

static_assert(kModsPageInfoEntry < kEntryCount,
    "Mod Loader search and page-status entries must fit the native VCS menu page");

enum class MenuCommand {
    OpenMods,
    ToggleEnableMenu,
    ToggleEnablePlugins,
    ToggleEnableLog,
    ToggleImmediateFlush,
    ToggleAutoRefresh,
    ChangeMaxLogSize,
    Rescan,
    ExitManager,
    ModsPrevious,
    ModsNext,
    ModEnabled,
    ModPriority
};

} // namespace

class VcsMenuManager {
public:
    explicit VcsMenuManager(Loader& owner) : loader_(owner) {}
    ~VcsMenuManager() { Stop(); }

    bool Start() {
        if (!loader_.bEnableMenu) {
            loader_.Log("Menu disabled, not injecting one");
            return false;
        }
        backend_ = GetVcsMenuExtenderBackend();
        if (!backend_) {
            loader_.Log("VCS menu: MenuExtender backend is unavailable during manager startup");
            return false;
        }
        if (!backend_->IsInitialized()) {
            loader_.Log("VCS menu: MenuExtender backend exists but is not initialized");
            return false;
        }

        MenuScreen* roots = backend_->RegisterMenuPage(2);
        MenuScreen* pages = backend_->RegisterMenuPage(4);
        if (!roots || !pages ||
            backend_->GetPageIndex(roots) != kModLoaderRootPage ||
            backend_->GetPageIndex(roots + 1) != kModLoaderPauseRootPage ||
            backend_->GetPageIndex(pages) != kModLoaderPauseRootPage + 1) {
            loader_.Log("VCS menu: failed to allocate the original manager pages (expected page indices 44-49)");
            return false;
        }

        root_start_ = roots;
        root_pause_ = roots + 1;
        mods_start_ = pages;
        mods_pause_ = pages + 1;
        detail_start_ = pages + 2;
        detail_pause_ = pages + 3;

        // Native VCS pages may intentionally have a null layout pointer.
        // The frontend renderer handles that state with its default metrics;
        // custom manager pages inherit the same native fallback.
        MenuScreen* page_template = backend_->GetPage("FET_OPT");
        if (!page_template)
            page_template = backend_->GetPage(kStartMenuPage);
        if (!page_template) {
            loader_.Log("VCS menu: no validated native page template is available");
            return false;
        }

        ConfigurePage(root_start_, "ML_VCS", page_template);
        ConfigurePage(root_pause_, "ML_VCS", page_template);
        ConfigurePage(mods_start_, "VCSMODS", page_template);
        ConfigurePage(mods_pause_, "VCSMODS", page_template);
        ConfigurePage(detail_start_, "VCSDETL", page_template);
        ConfigurePage(detail_pause_, "VCSDETL", page_template);

        BuildRootPage(root_start_, mods_start_);
        BuildRootPage(root_pause_, mods_pause_);
        BuildModsPage(mods_start_, detail_start_);
        BuildModsPage(mods_pause_, detail_pause_);
        BuildDetailPage(detail_start_);
        BuildDetailPage(detail_pause_);

        if (!InstallMenuEntries(backend_->GetPage(0), menu_patch_)) {
            loader_.Log("VCS menu: failed to insert Modloader into the main and pause menus; check FEP_QUI entries and free row slots");
            return false;
        }

        action_handle_ = backend_->RegisterActionListener(
            nullptr, [this](ActionInfo& info) { return OnAction(info); });
        input_handle_ = backend_->RegisterUserInputListener(
            nullptr, [this](UserInputInfo& info) { return OnUserInput(info); });
        state_handle_ = backend_->RegisterStateTextListener(
            nullptr, [this](StateTextInfo& info) { return OnStateText(info); });

        if (!action_handle_ || !input_handle_ || !state_handle_) {
            loader_.Log("VCS menu: failed to register one or more native menu listeners");
            return false;
        }

        loader_.Log("VCS menu: original Mod Loader manager pages registered (main, modifications, mod details)");
        return true;
    }

    bool MaintainEntries() {
        if (!backend_ || !backend_->IsInitialized()) return false;
        const bool ok = MaintainMenuEntries(backend_->GetPage(0), menu_patch_);
        if (!ok && !menu_entries_warning_logged_) {
            loader_.Log("VCS menu: native Mod Loader menu rows need repair, but the current frontend rows are not in a safe state");
            menu_entries_warning_logged_ = true;
        }
        if (ok) menu_entries_warning_logged_ = false;
        return ok;
    }

    void Stop() {
        EndSession();
        if (backend_) {
            if (state_handle_) backend_->RemoveStateTextListener(state_handle_);
            if (input_handle_) backend_->RemoveUserInputListener(input_handle_);
            if (action_handle_) backend_->RemoveActionListener(action_handle_);
        }
        state_handle_ = nullptr;
        input_handle_ = nullptr;
        action_handle_ = nullptr;
        if (menu_patch_.installed) RestoreMenuEntries(menu_patch_);
        backend_ = nullptr;
    }

private:
    void ConfigurePage(MenuScreen* page, const char* title, const MenuScreen* layout) {
        std::memset(page->name, 0, sizeof(page->name));
        std::memcpy(page->name, title, std::min(std::strlen(title), sizeof(page->name)));
        page->layout = layout->layout;
        page->return_previous_page = layout->return_previous_page;
        page->previous_page = kNonePage;
        for (MenuEntry& entry : page->entries) std::memset(&entry, 0, sizeof(entry));
    }

    void SetEntry(MenuScreen* page, std::size_t index, const char* key,
                  const std::string& label, std::int32_t action,
                  std::int32_t target = kNonePage) {
        if (!page || index >= kEntryCount) return;
        MenuEntry& entry = page->entries[index];
        std::memset(&entry, 0, sizeof(entry));
        entry.action = action;
        std::memset(entry.name, 0, sizeof(entry.name));
        std::memcpy(entry.name, key, std::min(std::strlen(key), sizeof(entry.name)));
        entry.target_menu = target;
        entry.align = 1;
        entry.x = 57;
        entry.y = static_cast<std::uint16_t>(66 + index * 18);
        labels_[&entry] = label;
    }

    void SetTargetEntry(MenuScreen* page, std::size_t index, const char* key,
                        const std::string& label, MenuScreen* target) {
        if (!page || !target || index >= kEntryCount) return;
        MenuEntry* entry = backend_->SetTargetMenu(
            &page->entries[index], target, key, page);
        if (!entry) return;
        labels_[entry] = label;
        entry->x = 57;
        entry->y = static_cast<std::uint16_t>(66 + index * 18);
        entry->align = 1;
    }

    void SetBackEntry(MenuScreen* page, std::size_t index, const char* key,
                      const std::string& label) {
        SetEntry(page, index, key, label, kActionGoBack, kNonePage);
    }

    void PositionEntry(MenuScreen* page, std::size_t index,
                       std::uint16_t x, std::uint16_t y,
                       std::uint8_t align = 1) {
        if (!page || index >= kEntryCount) return;
        MenuEntry& entry = page->entries[index];
        entry.x = x;
        entry.y = y;
        entry.align = align;
    }

    void Bind(MenuEntry* entry, MenuCommand command) {
        if (entry) commands_[entry] = command;
    }

    void BuildRootPage(MenuScreen* page, MenuScreen* mods_page) {
        // Keep the original San Andreas Mod Loader presentation order while
        // letting VCS own the page structure, navigation and input handling.
        SetEntry(page, 0, "VCSM0002", ToggleLabel("Enable menu", loader_.bEnableMenu), kActionNothing);
        SetEntry(page, 1, "VCSM0003", ToggleLabel("Enable plugins", loader_.bEnablePlugins), kActionNothing);
        SetEntry(page, 2, "VCSM0004", ToggleLabel("Enable logging", loader_.bEnableLog), kActionNothing);
        SetEntry(page, 3, "VCSM0005", ToggleLabel("Immediate log flush", loader_.bImmediateFlush), kActionNothing);
        SetEntry(page, 4, "VCSM0007", MaxLogLabel(), kActionNothing);
        SetEntry(page, 5, "VCSM0008", "Rescan modifications", kActionNothing);
        SetEntry(page, 6, "VCSM0006", ToggleLabel("Automatic refresh", loader_.bAutoRefresh), kActionNothing);
        SetTargetEntry(page, 7, "VCSM0001", "Modifications", mods_page);
        SetBackEntry(page, 8, "VCSM0009", "Back");

        // Match the San Andreas manager's left-column rhythm. VCS still owns
        // the page ABI, selection and navigation; only the content geometry
        // follows the upstream manager presentation.
        for (std::size_t i = 0; i < 8; ++i)
            PositionEntry(page, i, 57, static_cast<std::uint16_t>(100 + i * 30));
        PositionEntry(page, 8, 490, 380, 1);

        Bind(&page->entries[0], MenuCommand::ToggleEnableMenu);
        Bind(&page->entries[1], MenuCommand::ToggleEnablePlugins);
        Bind(&page->entries[2], MenuCommand::ToggleEnableLog);
        Bind(&page->entries[3], MenuCommand::ToggleImmediateFlush);
        Bind(&page->entries[4], MenuCommand::ChangeMaxLogSize);
        Bind(&page->entries[5], MenuCommand::Rescan);
        Bind(&page->entries[6], MenuCommand::ToggleAutoRefresh);
        Bind(&page->entries[7], MenuCommand::OpenMods);
        Bind(&page->entries[8], MenuCommand::ExitManager);
    }

    void BuildModsPage(MenuScreen* page, MenuScreen* detail_page) {
        page->previous_page = backend_->GetPageIndex(
            page == mods_start_ ? root_start_ : root_pause_);

        for (std::size_t i = 0; i < kModsPerPage; ++i) {
            const std::string key = "VCSM" + std::to_string(10 + i);
            SetTargetEntry(page, i, key.c_str(), "", detail_page);
            row_indices_[&page->entries[i]] = i;
        }

        SetEntry(page, kModsControlFirst, "VCSM019", "Previous page", kActionNothing);
        SetBackEntry(page, kModsControlFirst + 1, "VCSM020", "Back");
        SetEntry(page, kModsControlFirst + 2, "VCSM021", "Next page", kActionNothing);
        SetEntry(page, kModsSearchEntry, "VCSM022", "Search: type to filter", kActionNothing);
        SetEntry(page, kModsPageInfoEntry, "VCSM023", "Page 0 / 0", kActionNothing);

        // Nine modification rows follow the original SA list's vertical
        // spacing. Search feedback stays above the list and the page counter
        // remains separate from the bottom navigation controls.
        for (std::size_t i = 0; i < kModsPerPage; ++i)
            PositionEntry(page, i, 30, static_cast<std::uint16_t>(90 + i * 30));
        PositionEntry(page, kModsControlFirst, 30, 380, 1);
        PositionEntry(page, kModsControlFirst + 1, 320, 380, 3);
        PositionEntry(page, kModsControlFirst + 2, 500, 380, 1);
        PositionEntry(page, kModsSearchEntry, 30, 58, 1);
        PositionEntry(page, kModsPageInfoEntry, 250, 410, 3);

        Bind(&page->entries[kModsControlFirst], MenuCommand::ModsPrevious);
        Bind(&page->entries[kModsControlFirst + 2], MenuCommand::ModsNext);
    }

    void BuildDetailPage(MenuScreen* page) {
        page->previous_page = backend_->GetPageIndex(
            page == detail_start_ ? mods_start_ : mods_pause_);
        SetEntry(page, 0, "VCSM030", "Enabled: unavailable", kActionNothing);
        SetEntry(page, 1, "VCSM031", "Priority: unavailable", kActionNothing);
        SetBackEntry(page, 2, "VCSM032", "Back");
        PositionEntry(page, 0, 60, 110);
        PositionEntry(page, 1, 60, 140);
        PositionEntry(page, 2, 490, 380, 1);
        Bind(&page->entries[0], MenuCommand::ModEnabled);
        Bind(&page->entries[1], MenuCommand::ModPriority);
    }

    static std::string ToggleLabel(const char* label, bool value) {
        return std::string(label) + ": " + (value ? "ON" : "OFF");
    }

    std::string MaxLogLabel() const {
        return "Maximum log size: " +
            std::to_string(loader_.maxBytesInLog / kMegabyte) + " MB";
    }

    void RefreshRootLabels(MenuScreen* page) {
        labels_[&page->entries[0]] = ToggleLabel("Enable menu", loader_.bEnableMenu);
        labels_[&page->entries[1]] = ToggleLabel("Enable plugins", loader_.bEnablePlugins);
        labels_[&page->entries[2]] = ToggleLabel("Enable logging", loader_.bEnableLog);
        labels_[&page->entries[3]] = ToggleLabel("Immediate log flush", loader_.bImmediateFlush);
        labels_[&page->entries[4]] = MaxLogLabel();
        labels_[&page->entries[6]] = ToggleLabel("Automatic refresh", loader_.bAutoRefresh);
    }

    void RefreshRootLabels() {
        RefreshRootLabels(root_start_);
        RefreshRootLabels(root_pause_);
    }

    void RefreshDetailLabels() {
        if (!working_mod_) return;
        const std::string& name = working_mod_->GetName();
        const bool enabled = !working_mod_->Parent().Profile().IsOnIgnoringList(name);
        const int priority = working_mod_->Parent().Profile().GetPriority(name);
        const std::string title = name.size() > 32 ? name.substr(0, 29) + "..." : name;
        labels_[&detail_start_->entries[0]] = ToggleLabel("Enabled", enabled);
        labels_[&detail_pause_->entries[0]] = ToggleLabel("Enabled", enabled);
        labels_[&detail_start_->entries[1]] = "Priority: " + std::to_string(priority);
        labels_[&detail_pause_->entries[1]] = "Priority: " + std::to_string(priority);
        labels_[&detail_start_->entries[2]] = "Back";
        labels_[&detail_pause_->entries[2]] = "Back";
    }

    void RetrieveModsList() {
        mods_.clear();
        for (auto& mod : loader_.mods.GetModsByName()) mods_.emplace_back(mod);
    }

    void RetrieveModsList(const std::string& query) {
        if (query.empty()) return RetrieveModsList();
        mods_.clear();
        std::string normalized = query;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        std::vector<std::string> keywords;
        std::size_t begin = 0;
        while (begin < normalized.size()) {
            const std::size_t end = normalized.find(' ', begin);
            const std::string token = normalized.substr(begin,
                end == std::string::npos ? std::string::npos : end - begin);
            if (!token.empty()) keywords.emplace_back(token);
            if (end == std::string::npos) break;
            begin = end + 1;
        }

        for (auto& mod : loader_.mods.GetModsByName()) {
            std::string name = mod.get().GetName();
            std::transform(name.begin(), name.end(), name.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const bool matches = std::all_of(keywords.begin(), keywords.end(),
                [&name](const std::string& token) {
                    return name.find(token) != std::string::npos;
                });
            if (matches) mods_.emplace_back(mod);
        }
    }

    bool BuildCurrentModsPage(int increment = 0) {
        // The selected-mod pointer refers into current_page_mods_; invalidate it
        // before rebuilding that reference list so a stale detail selection can
        // never outlive a page change, search update, or rescan.
        working_mod_ = nullptr;
        const std::size_t total = (mods_.size() + kModsPerPage - 1) / kModsPerPage;
        if (total == 0) {
            current_mods_page_ = 0;
            current_page_mods_.clear();
            RefreshModRows();
            return false;
        }

        const int page_count = static_cast<int>(total);
        current_mods_page_ = (current_mods_page_ + increment) % page_count;
        if (current_mods_page_ < 0) current_mods_page_ += page_count;

        current_page_mods_.clear();
        const std::size_t first = static_cast<std::size_t>(current_mods_page_) * kModsPerPage;
        for (std::size_t i = 0; i < kModsPerPage && first + i < mods_.size(); ++i)
            current_page_mods_.emplace_back(mods_[first + i]);
        RefreshModRows();
        return true;
    }

    void RefreshModRows() {
        for (std::size_t i = 0; i < kModsPerPage; ++i) {
            MenuEntry& start_entry = mods_start_->entries[i];
            MenuEntry& pause_entry = mods_pause_->entries[i];
            if (i < current_page_mods_.size()) {
                const std::string& name = current_page_mods_[i].get().GetName();
                labels_[&start_entry] = name;
                labels_[&pause_entry] = name;
                start_entry.action = kActionChangeMenu;
                pause_entry.action = kActionChangeMenu;
            } else {
                labels_[&start_entry].clear();
                labels_[&pause_entry].clear();
                start_entry.action = kActionNothing;
                pause_entry.action = kActionNothing;
            }
        }

        // Match the upstream manager's typed-search helper with an explicit
        // visible line. The native VCS menu has no SA-style helper-text API.
        const std::string search_label = search_text_.empty()
            ? "Search: type to filter"
            : "Search: " + search_text_ + "_";
        labels_[&mods_start_->entries[kModsSearchEntry]] = search_label;
        labels_[&mods_pause_->entries[kModsSearchEntry]] = search_label;

        const std::size_t total_pages =
            (mods_.size() + kModsPerPage - 1) / kModsPerPage;
        const std::string page_label = "Page " +
            std::to_string(total_pages == 0 ? 0 : current_mods_page_ + 1) +
            " / " + std::to_string(total_pages);
        labels_[&mods_start_->entries[kModsPageInfoEntry]] = page_label;
        labels_[&mods_pause_->entries[kModsPageInfoEntry]] = page_label;

        if (current_page_mods_.empty()) {
            const std::string empty_label = search_text_.empty()
                ? "No modifications found"
                : "No modifications match search";
            labels_[&mods_start_->entries[0]] = empty_label;
            labels_[&mods_pause_->entries[0]] = empty_label;
        }

        labels_[&mods_start_->entries[kModsControlFirst]] = "Previous page";
        labels_[&mods_pause_->entries[kModsControlFirst]] = "Previous page";
        labels_[&mods_start_->entries[kModsControlFirst + 1]] = "Back";
        labels_[&mods_pause_->entries[kModsControlFirst + 1]] = "Back";
        labels_[&mods_start_->entries[kModsControlFirst + 2]] = "Next page";
        labels_[&mods_pause_->entries[kModsControlFirst + 2]] = "Next page";
    }

    void ProcessKeyboardSearch() {
        const auto now = std::chrono::steady_clock::now();
        BYTE keyboard[256]{};
        GetKeyboardState(keyboard);

        bool changed = false;
        if (KeyJustPressed(VK_BACK)) {
            if (!search_text_.empty()) {
                search_text_.pop_back();
                changed = true;
            }
        }
        if (KeyJustPressed(VK_SPACE)) {
            if (!search_text_.empty() && search_text_.back() != ' ') {
                search_text_.push_back(' ');
                changed = true;
            }
        }

        for (int key = '0'; key <= 'Z'; ++key) {
            if (!((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z'))) continue;
            if (!KeyJustPressed(key)) continue;
            WCHAR translated[8]{};
            const UINT scan = MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC);
            const int count = ToUnicode(static_cast<UINT>(key), scan, keyboard,
                                        translated, 8, 0);
            if (count > 0 && translated[0] >= 32 && translated[0] <= 126) {
                search_text_.push_back(static_cast<char>(
                    std::tolower(static_cast<unsigned char>(translated[0]))));
                changed = true;
            }
        }

        if (changed) {
            last_search_input_ = now;
            current_mods_page_ = 0;
            RetrieveModsList(search_text_);
            BuildCurrentModsPage();
        } else if (!search_text_.empty() &&
                   now - last_search_input_ >= kSearchTimeout) {
            search_text_.clear();
            current_mods_page_ = 0;
            RetrieveModsList();
            BuildCurrentModsPage();
        }
    }

    bool KeyJustPressed(int key) {
        if (key < 0 || key >= 256) return false;
        const bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
        const bool pressed = down && !key_down_[static_cast<std::size_t>(key)];
        key_down_[static_cast<std::size_t>(key)] = down;
        return pressed;
    }

    void BeginSession() {
        if (session_active_) return;
        session_active_ = true;
        changed_mods_.clear();
        loader_.PauseWatcher();
    }

    void EndSession() {
        if (!session_active_) return;
        if (!changed_mods_.empty()) {
            loader_.UpdateFromJournal(changed_mods_);
            changed_mods_.clear();
        }
        loader_.RestartWatcher();
        session_active_ = false;
    }

    void SelectMod(std::size_t index, bool pause_branch) {
        if (index >= current_page_mods_.size()) return;
        working_mod_ = &current_page_mods_[index].get();
        RefreshDetailLabels();
        (void)pause_branch;
    }

    bool OnAction(ActionInfo& info) {
        if (!info.entry) return true;

        if (EqualKey(info.entry->name, kModLoaderLabel) && info.enter) {
            BeginSession();
            return true;
        }

        const auto found = commands_.find(info.entry);
        if (found == commands_.end()) return true;

        const MenuCommand command = found->second;
        // These transitions are prepared in OnUserInput before VCS changes
        // the current page/entry. Let the native frontend perform navigation.
        if (command == MenuCommand::OpenMods ||
            command == MenuCommand::ExitManager) return true;

        if (command == MenuCommand::Rescan) {
            if (info.enter) {
                changed_mods_.clear();
                loader_.ScanAndUpdate();
                RetrieveModsList();
                BuildCurrentModsPage();
            }
            return false;
        }

        if (command == MenuCommand::ModsPrevious ||
            command == MenuCommand::ModsNext) {
            if (info.wheel != 0 || info.enter) {
                BuildCurrentModsPage(command == MenuCommand::ModsNext ? 1 : -1);
            }
            return false;
        }

        if (!info.enter && info.wheel == 0) return false;

        switch (command) {
        // Boolean entries are activated by Enter only. Wheel input belongs to
        // stateful entries (log size and mod priority) and must never toggle
        // unrelated settings as a side effect of native VCS wheel handling.
        case MenuCommand::ToggleEnableMenu:
            if (!info.enter) break;
            loader_.bEnableMenu = !loader_.bEnableMenu;
            loader_.SaveBasicConfig();
            RefreshRootLabels();
            break;
        case MenuCommand::ToggleEnablePlugins:
            if (!info.enter) break;
            loader_.bEnablePlugins = !loader_.bEnablePlugins;
            loader_.SaveBasicConfig();
            RefreshRootLabels();
            break;
        case MenuCommand::ToggleEnableLog:
            if (!info.enter) break;
            loader_.bEnableLog = !loader_.bEnableLog;
            loader_.SaveBasicConfig();
            RefreshRootLabels();
            break;
        case MenuCommand::ToggleImmediateFlush:
            if (!info.enter) break;
            loader_.bImmediateFlush = !loader_.bImmediateFlush;
            loader_.SaveBasicConfig();
            RefreshRootLabels();
            break;
        case MenuCommand::ToggleAutoRefresh:
            if (!info.enter) break;
            loader_.bAutoRefresh = !loader_.bAutoRefresh;
            loader_.SaveBasicConfig();
            RefreshRootLabels();
            break;
        case MenuCommand::ChangeMaxLogSize: {
            // Match the upstream integer-entry semantics: Enter alone does not
            // change the value; only the native VCS wheel input adjusts it.
            if (info.wheel != 0) {
                const int wheel_steps = info.wheel > 0
                    ? static_cast<int>(info.wheel)
                    : -static_cast<int>(info.wheel);
                const std::uint64_t delta =
                    static_cast<std::uint64_t>(wheel_steps) * kMegabyte;
                if (info.wheel < 0)
                    loader_.maxBytesInLog = loader_.maxBytesInLog > kMegabyte + delta
                        ? loader_.maxBytesInLog - delta : kMegabyte;
                else
                    loader_.maxBytesInLog = std::min<std::uint64_t>(
                        loader_.maxBytesInLog + delta, 100 * kMegabyte);
                loader_.SaveBasicConfig();
                RefreshRootLabels();
            }
            break;
        }
        case MenuCommand::ModEnabled:
            // Enable/disable is handled in OnUserInput before native page
            // navigation so the selected ModInformation remains valid.
            break;
        case MenuCommand::ModPriority: {
            // Mirror the upstream SetupStatefulEntry callback: priority is
            // changed by the native horizontal wheel/action input, then the
            // profile is saved and the visible value refreshed.
            if (info.wheel == 0 || !working_mod_) break;
            const std::string& name = working_mod_->GetName();
            auto& profile = working_mod_->Parent().Profile();
            const int maximum = loader_.mods.GetPriorityLimit();
            const int current = profile.GetPriority(name);
            const int next = std::max(0, std::min(maximum,
                current + static_cast<int>(info.wheel)));
            if (next != current) {
                profile.SetPriority(name, next);
                changed_mods_[name] = Loader::Status::Updated;
                loader_.SaveFolderConfig();
                RefreshDetailLabels();
                loader_.Log("VCS menu: modification '%s' priority changed %d -> %d",
                    name.c_str(), current, next);
            }
            break;
        }
        default:
            break;
        }
        return false;
    }

    bool OnUserInput(UserInputInfo& info) {
        const bool root_page = info.page == root_start_ || info.page == root_pause_;
        const bool mods_page = info.page == mods_start_ || info.page == mods_pause_;
        const bool detail_page = info.page == detail_start_ || info.page == detail_pause_;
        const bool pause_branch = info.page == root_pause_ || info.page == mods_pause_;

        // The VCS frontend exposes the highlighted source entry here, before
        // its native page transition. Resolve it by the same entry bindings
        // used by the manager instead of relying on a hard-coded row number.
        if (root_page && info.exit) EndSession();

        if (info.enter && info.entry) {
            const auto command = commands_.find(info.entry);
            if (root_page && command != commands_.end()) {
                if (command->second == MenuCommand::OpenMods) {
                    BeginSession();
                    search_text_.clear();
                    current_mods_page_ = 0;
                    RetrieveModsList();
                    if (!BuildCurrentModsPage()) {
                        loader_.Log("VCS menu: original Mod Loader manager found no modifications to display");
                        return false;
                    }
                    loader_.Log("VCS menu: original mod list populated with %u modifications",
                        static_cast<unsigned>(mods_.size()));
                } else if (command->second == MenuCommand::ExitManager) {
                    EndSession();
                }
            }

            if (mods_page) {
                const auto row = row_indices_.find(info.entry);
                if (row != row_indices_.end()) {
                    SelectMod(row->second, pause_branch);
                    if (working_mod_) {
                        loader_.Log("VCS menu: selected modification row %u ('%s')",
                            static_cast<unsigned>(row->second),
                            working_mod_->GetName().c_str());
                    }
                }
            }
        }

        if (detail_page && info.entry && working_mod_) {
            // The original Mod Loader's stateful entries are driven by
            // ActionInfo::wheel. VCS dispatches user input before its native
            // action/page transition, so consume the same inputs here while
            // the selected detail entry and working_mod_ are still valid.
            if (info.entry == &info.page->entries[0] && info.enter) {
                const std::string& name = working_mod_->GetName();
                auto& profile = working_mod_->Parent().Profile();
                const bool enabled = !profile.IsOnIgnoringList(name);
                if (enabled) profile.IgnoreMod(name);
                else profile.UnignoreMod(name);
                changed_mods_[name] = Loader::Status::Updated;
                loader_.SaveFolderConfig();
                RefreshDetailLabels();
                loader_.Log("VCS menu: modification '%s' enabled state changed to %s",
                    name.c_str(), enabled ? "OFF" : "ON");
                return false;
            }

        }

        if (mods_page) {
            ProcessKeyboardSearch();

            // The upstream ModsPageEvents consumes left/right input to cycle
            // through pages instead of allowing native menu scrolling.
            if (info.wheel > 0) {
                BuildCurrentModsPage(1);
                return false;
            }
            if (info.wheel < 0) {
                BuildCurrentModsPage(-1);
                return false;
            }
        }
        return true;
    }

    bool OnStateText(StateTextInfo& info) {
        if (!info.parsing_entry) return true;
        const auto found = labels_.find(info.parsing_entry);
        if (found == labels_.end()) return true;

        // The VCS frontend state-text routine returns UTF-16, not an ANSI/UTF-8
        // byte string. Keep a per-entry wide buffer alive for the renderer.
        std::wstring& wide = wide_labels_[info.parsing_entry];
        wide.clear();
        if (!found->second.empty()) {
            const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                found->second.data(), static_cast<int>(found->second.size()),
                nullptr, 0);
            if (required > 0) {
                wide.resize(static_cast<std::size_t>(required));
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                    found->second.data(), static_cast<int>(found->second.size()),
                    &wide[0], required);
            } else {
                const int fallback = MultiByteToWideChar(CP_ACP, 0,
                    found->second.data(), static_cast<int>(found->second.size()),
                    nullptr, 0);
                if (fallback > 0) {
                    wide.resize(static_cast<std::size_t>(fallback));
                    MultiByteToWideChar(CP_ACP, 0, found->second.data(),
                        static_cast<int>(found->second.size()), &wide[0], fallback);
                }
            }
        }
        info.text = wide.c_str();
        return true;
    }

    Loader& loader_;
    MenuExtenderBackend* backend_ = nullptr;
    MenuScreen* root_start_ = nullptr;
    MenuScreen* root_pause_ = nullptr;
    MenuScreen* mods_start_ = nullptr;
    MenuScreen* mods_pause_ = nullptr;
    MenuScreen* detail_start_ = nullptr;
    MenuScreen* detail_pause_ = nullptr;
    MenuPatchState menu_patch_{};

    void* action_handle_ = nullptr;
    void* input_handle_ = nullptr;
    void* state_handle_ = nullptr;

    std::unordered_map<MenuEntry*, std::string> labels_;
    std::unordered_map<MenuEntry*, std::wstring> wide_labels_;
    std::unordered_map<MenuEntry*, MenuCommand> commands_;
    std::unordered_map<MenuEntry*, std::size_t> row_indices_;

    ref_list<Loader::ModInformation> mods_;
    ref_list<Loader::ModInformation> current_page_mods_;
    Loader::Journal changed_mods_;
    Loader::ModInformation* working_mod_ = nullptr;
    int current_mods_page_ = 0;
    std::string search_text_;
    std::chrono::steady_clock::time_point last_search_input_{};
    std::array<bool, 256> key_down_{};
    bool session_active_ = false;
    bool menu_entries_warning_logged_ = false;
};

namespace {
std::unique_ptr<VcsMenuManager> g_vcs_menu;
} // namespace

void StartVcsMenu(Loader& loader) {
    if (g_vcs_menu) return;
    auto menu = std::make_unique<VcsMenuManager>(loader);
    if (menu->Start()) g_vcs_menu = std::move(menu);
}

void MaintainVcsMenuEntries() {
    if (g_vcs_menu) g_vcs_menu->MaintainEntries();
}

void StopVcsMenu() {
    if (g_vcs_menu) {
        g_vcs_menu->Stop();
        g_vcs_menu.reset();
    }
}
