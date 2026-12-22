#pragma once

#include <Windows.h>
#include <cstring>

namespace modloader {
namespace vcs_x64 {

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

} // namespace vcs_x64
} // namespace modloader
