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


    enum class TestStatus { Unchanged, Added, Updated, Removed };
    using modloader::vcs_x64::MergeFileChangeStatus;
    const auto merge = [](TestStatus previous, DWORD action) {
        return MergeFileChangeStatus(previous, action,
            TestStatus::Added, TestStatus::Updated, TestStatus::Removed);
    };

    ok = Check("new file notification is Added",
        merge(TestStatus::Unchanged, FILE_ACTION_ADDED) == TestStatus::Added, true) && ok;
    ok = Check("removed file notification is Removed",
        merge(TestStatus::Unchanged, FILE_ACTION_REMOVED) == TestStatus::Removed, true) && ok;
    ok = Check("modified file notification is Updated",
        merge(TestStatus::Unchanged, FILE_ACTION_MODIFIED) == TestStatus::Updated, true) && ok;
    ok = Check("rename destination is Added",
        merge(TestStatus::Unchanged, FILE_ACTION_RENAMED_NEW_NAME) == TestStatus::Added, true) && ok;
    ok = Check("rename source is Removed",
        merge(TestStatus::Unchanged, FILE_ACTION_RENAMED_OLD_NAME) == TestStatus::Removed, true) && ok;
    ok = Check("write after add preserves Added",
        merge(TestStatus::Added, FILE_ACTION_MODIFIED) == TestStatus::Added, true) && ok;
    ok = Check("remove after add cancels the new path",
        merge(TestStatus::Added, FILE_ACTION_REMOVED) == TestStatus::Removed, true) && ok;
    ok = Check("re-add after removal forces reconciliation",
        merge(TestStatus::Removed, FILE_ACTION_ADDED) == TestStatus::Added, true) && ok;
    ok = Check("write after removal checks for recreated file",
        merge(TestStatus::Removed, FILE_ACTION_MODIFIED) == TestStatus::Added, true) && ok;
    ok = Check("remove after update wins",
        merge(TestStatus::Updated, FILE_ACTION_REMOVED) == TestStatus::Removed, true) && ok;
    ok = Check("add after update forces reconciliation",
        merge(TestStatus::Updated, FILE_ACTION_ADDED) == TestStatus::Added, true) && ok;
    ok = Check("unknown action does not corrupt journal state",
        merge(TestStatus::Updated, 0xFFFFFFFFu) == TestStatus::Updated, true) && ok;

    return ok ? 0 : 1;
}
