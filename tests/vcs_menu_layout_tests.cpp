#include <modloader/vcs_x64/menu_layout.hpp>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

using namespace modloader::vcs_x64::menu;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

void SetKey(char (&destination)[8], const char* value) {
    std::memset(destination, 0, sizeof(destination));
    std::memcpy(destination, value, std::strlen(value));
}

void BuildExit(MenuScreen& screen, std::uint32_t index) {
    MenuEntry& entry = screen.entries[index];
    entry.action = kActionChangeMenu;
    SetKey(entry.name, "FEP_QUI");
    entry.target_menu = 28;
    entry.align = 3;
}

bool Run() {
    if (!Check(std::strcmp(kModLoaderDisplayText, "Modloader") == 0,
               "display name remains exactly Modloader in every language")) return false;

    constexpr std::size_t image_size =
        static_cast<std::size_t>(kScreenTableRva) +
        static_cast<std::size_t>(kMaxMenuPages) * kScreenSize;

    std::vector<std::uint8_t> image(image_size, 0);
    auto* screens = reinterpret_cast<MenuScreen*>(image.data() + kScreenTableRva);

    SetKey(screens[kStartMenuPage].name, "FEM_MM");
    SetKey(screens[kPauseMenuPage].name, "FET_PAU");
    SetKey(screens[kGraphicsSettingsPage].name, "FET_GFX");
    SetKey(screens[kDetectJoystickPage].name, "FET_JOD");
    BuildExit(screens[kStartMenuPage], 2);
    BuildExit(screens[kPauseMenuPage], 6);
    SetKey(screens[kModLoaderRootPage].name, "ML_F0HH");
    SetKey(screens[kModLoaderPauseRootPage].name, "ML_F0HP");
    MenuScreen* validated = nullptr;
    if (!Check(ValidateMenuTable(image.data(), static_cast<std::uint32_t>(image.size()), validated),
               "validated VCS menu table")) return false;
    if (!Check(validated == screens, "returned exact screen table")) return false;

    MenuPatchState patch{};
    if (!Check(InstallMenuEntries(screens, patch), "installed both Mod Loader entries with native null-layout pages")) return false;
    if (!Check(patch.installed, "patch state marked installed")) return false;
    if (!Check(EqualKey(screens[kStartMenuPage].entries[2].name, kModLoaderLabel),
               "startup entry is before Exit Game")) return false;
    if (!Check(screens[kStartMenuPage].entries[2].target_menu == kModLoaderRootPage,
               "startup entry targets the Mod Loader page")) return false;
    if (!Check(EqualKey(screens[kStartMenuPage].entries[3].name, "FEP_QUI"),
               "startup Exit Game shifted down")) return false;
    if (!Check(EqualKey(screens[kPauseMenuPage].entries[6].name, kModLoaderLabel),
               "pause entry is before Exit Game")) return false;
    if (!Check(screens[kStartMenuPage].entries[2].target_menu == kModLoaderRootPage,
               "main menu targets its own Mod Loader root page")) return false;
    if (!Check(screens[kPauseMenuPage].entries[6].target_menu == kModLoaderPauseRootPage,
               "pause menu targets its own Mod Loader root page")) return false;
    if (!Check(screens[kModLoaderRootPage].previous_page == kStartMenuPage,
               "main root page returns to the main menu")) return false;
    if (!Check(screens[kModLoaderPauseRootPage].previous_page == kPauseMenuPage,
               "pause root page returns to the pause menu")) return false;
    if (!Check(EqualKey(screens[kPauseMenuPage].entries[7].name, "FEP_QUI"),
               "pause Exit Game shifted down")) return false;

    if (!Check(RestoreMenuEntries(patch), "restored both original menu pages")) return false;
    if (!Check(!patch.installed, "patch state marked restored")) return false;
    if (!Check(EqualKey(screens[kStartMenuPage].entries[2].name, "FEP_QUI"),
               "startup Exit Game restored")) return false;
    if (!Check(IsEmptyEntry(screens[kStartMenuPage].entries[3]),
               "startup spare row cleared")) return false;
    if (!Check(EqualKey(screens[kPauseMenuPage].entries[6].name, "FEP_QUI"),
               "pause Exit Game restored")) return false;
    if (!Check(screens[kModLoaderRootPage].previous_page == 0 &&
               screens[kModLoaderPauseRootPage].previous_page == 0,
               "both Mod Loader root pages restore their original previous-page values")) return false;
    if (!Check(IsEmptyEntry(screens[kPauseMenuPage].entries[7]),
               "pause spare row cleared")) return false;

    MenuPatchState duplicate{};
    if (!Check(InstallMenuEntries(screens, duplicate), "second clean install succeeds")) return false;
    MenuPatchState duplicate_attempt{};
    if (!Check(!InstallMenuEntries(screens, duplicate_attempt),
               "duplicate install is rejected")) return false;
    if (!Check(RestoreMenuEntries(duplicate), "second install restores")) return false;

    // Simulate the frontend rebuilding its native menu rows after the manager
    // has been registered. The next maintenance pass must restore both entries.
    MenuPatchState maintained{};
    if (!Check(MaintainMenuEntries(screens, maintained), "maintenance installs missing entries")) return false;
    if (!Check(RestoreMenuEntries(maintained), "maintenance setup restores cleanly")) return false;
    if (!Check(MaintainMenuEntries(screens, maintained), "maintenance reinstalls after native reset")) return false;
    screens[kStartMenuPage].entries[2] = screens[kStartMenuPage].entries[3];
    std::memset(&screens[kStartMenuPage].entries[3], 0, sizeof(MenuEntry));
    if (!Check(MaintainMenuEntries(screens, maintained), "maintenance repairs a reset main-menu row")) return false;
    if (!Check(EqualKey(screens[kStartMenuPage].entries[2].name, kModLoaderLabel),
               "repaired main-menu row again precedes Exit Game")) return false;
    if (!Check(EqualKey(screens[kPauseMenuPage].entries[6].name, kModLoaderLabel),
               "pause-menu row remains installed during main-menu repair")) return false;

    std::vector<std::uint8_t> bad_image = image;
    auto* bad_screens = reinterpret_cast<MenuScreen*>(bad_image.data() + kScreenTableRva);
    SetKey(bad_screens[kPauseMenuPage].name, "NOT_PAUSE");
    MenuScreen* rejected = nullptr;
    if (!Check(!ValidateMenuTable(bad_image.data(), static_cast<std::uint32_t>(bad_image.size()), rejected),
               "wrong target page signature is rejected")) return false;
    if (!Check(rejected == nullptr, "failed validation does not return a pointer")) return false;

    if (!Check(!ValidateMenuTable(image.data(), kScreenTableRva, rejected),
               "truncated image is rejected")) return false;

    return true;
}

} // namespace

int main() {
    if (!Run()) return 1;
    std::cout << "VCS native menu layout tests passed\n";
    return 0;
}
