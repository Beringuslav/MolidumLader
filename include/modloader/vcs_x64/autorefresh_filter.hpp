#pragma once

#include <Windows.h>
#include <cstring>
#include <string>

namespace modloader {
namespace vcs_x64 {

// Convert a counted UTF-16 notification path without imposing MAX_PATH.
// FILE_NOTIFY_INFORMATION names are not null-terminated.
inline bool ConvertNotificationPathToAnsi(
    const wchar_t* path, int path_length, std::string& converted_path) {
    if (!path || path_length <= 0) {
        converted_path.clear();
        return false;
    }
    const int required = WideCharToMultiByte(
        CP_ACP, 0, path, path_length, nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        converted_path.clear();
        return false;
    }
    std::string candidate(static_cast<std::size_t>(required), '\0');
    const int written = WideCharToMultiByte(
        CP_ACP, 0, path, path_length, &candidate[0], required, nullptr, nullptr);
    if (written != required) {
        converted_path.clear();
        return false;
    }
    converted_path.swap(candidate);
    return true;
}

// Runtime log files are output, not game resources. Their contents can change
// while a plugin is running; those writes must not schedule a mod rescan.
// Creation, deletion and rename notifications are deliberately preserved.
inline bool IsRuntimeLogModification(const char* path, DWORD action) {
    if (!path || action != FILE_ACTION_MODIFIED)
        return false;

    const char* filename = path;
    const char* backslash = std::strrchr(path, '\\');
    const char* forwardslash = std::strrchr(path, '/');
    const char* separator = backslash;
    if (forwardslash && (!separator || forwardslash > separator))
        separator = forwardslash;
    if (separator)
        filename = separator + 1;

    const char* extension = std::strrchr(filename, '.');
    if (!extension || std::strlen(extension) != 4)
        return false;

    const char l = extension[1] >= 'A' && extension[1] <= 'Z'
        ? static_cast<char>(extension[1] - 'A' + 'a') : extension[1];
    const char o = extension[2] >= 'A' && extension[2] <= 'Z'
        ? static_cast<char>(extension[2] - 'A' + 'a') : extension[2];
    const char g = extension[3] >= 'A' && extension[3] <= 'Z'
        ? static_cast<char>(extension[3] - 'A' + 'a') : extension[3];

    return l == 'l' && o == 'o' && g == 'g';
}


/*
 * Merge file-level notifications without losing the final filesystem intent.
 * Added/removed states are retained across metadata writes. A write after a
 * removal is treated as an add so the game-thread reconciliation checks the
 * actual path and reinstalls a recreated file even if its metadata is identical.
 */
template <class Status>
inline Status MergeFileChangeStatus(Status previous, DWORD action,
                                    Status added, Status updated, Status removed) {
    switch (action) {
        case FILE_ACTION_ADDED:
        case FILE_ACTION_RENAMED_NEW_NAME:
            return added;
        case FILE_ACTION_REMOVED:
        case FILE_ACTION_RENAMED_OLD_NAME:
            return removed;
        case FILE_ACTION_MODIFIED:
            return (previous == added || previous == removed) ? added : updated;
        default:
            return previous;
    }
}

} // namespace vcs_x64
} // namespace modloader
