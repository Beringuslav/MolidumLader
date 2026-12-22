#include <Windows.h>
#include <modloader/vcs_x64/autorefresh_filter.hpp>

#include <cstdio>

namespace {

bool Check(const char* label, bool actual, bool expected) {
    if (actual == expected)
        return true;
    std::fprintf(stderr, "FAILED: %s (expected %s, got %s)\n",
        label, expected ? "true" : "false", actual ? "true" : "false");
    return false;
}

} // namespace

int main() {
    using modloader::vcs_x64::IsRuntimeLogModification;

    bool ok = true;
    ok = Check("plugin log modification",
        IsRuntimeLogModification("plugins\\carspawn.log", FILE_ACTION_MODIFIED), true) && ok;
    ok = Check("mixed-case log extension",
        IsRuntimeLogModification("plugins\\drawdistance.LOG", FILE_ACTION_MODIFIED), true) && ok;
    ok = Check("nested log modification",
        IsRuntimeLogModification("mods\\plugin\\logs\\runtime.log", FILE_ACTION_MODIFIED), true) && ok;

    ok = Check("new log file remains visible to AutoRefresh",
        IsRuntimeLogModification("plugins\\new.log", FILE_ACTION_ADDED), false) && ok;
    ok = Check("removed log file remains visible to AutoRefresh",
        IsRuntimeLogModification("plugins\\old.log", FILE_ACTION_REMOVED), false) && ok;
    ok = Check("renamed log file remains visible to AutoRefresh",
        IsRuntimeLogModification("plugins\\renamed.log", FILE_ACTION_RENAMED_NEW_NAME), false) && ok;

    ok = Check("configuration modification is preserved",
        IsRuntimeLogModification("skygfx\\settings.cfg", FILE_ACTION_MODIFIED), false) && ok;
    ok = Check("game asset modification is preserved",
        IsRuntimeLogModification("models\\vehicle.dff", FILE_ACTION_MODIFIED), false) && ok;
    ok = Check("log-like suffix is not treated as a log",
        IsRuntimeLogModification("plugins\\runtime.log.bak", FILE_ACTION_MODIFIED), false) && ok;
    ok = Check("short extension is safe and not treated as a log",
        IsRuntimeLogModification("plugins\\short.x", FILE_ACTION_MODIFIED), false) && ok;
    ok = Check("long extension is not treated as a log",
        IsRuntimeLogModification("plugins\\runtime.logg", FILE_ACTION_MODIFIED), false) && ok;
    ok = Check("old-name rename notification remains visible to AutoRefresh",
        IsRuntimeLogModification("plugins\\renamed.log", FILE_ACTION_RENAMED_OLD_NAME), false) && ok;
    ok = Check("null path is safe",
        IsRuntimeLogModification(nullptr, FILE_ACTION_MODIFIED), false) && ok;

    return ok ? 0 : 1;
}
