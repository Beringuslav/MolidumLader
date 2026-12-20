#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace vcsml_module_path {

inline std::string NormalizeSeparators(std::string path) {
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}
inline std::string ExtendedLengthPathA(const std::string& path) {
    if (path.size() < MAX_PATH || path.compare(0, 4, "\\\\?\\") == 0)
        return path;
    if (path.size() >= 2 && path[0] == '\\' && path[1] == '\\')
        return "\\\\?\\UNC\\" + path.substr(2);
    if (path.size() >= 3 && path[1] == ':' &&
        (path[2] == '\\' || path[2] == '/'))
        return "\\\\?\\" + path;
    return path;
}

inline std::wstring ExtendedLengthPathW(const std::wstring& path) {
    if (path.size() < MAX_PATH || path.compare(0, 4, L"\\\\?\\") == 0)
        return path;
    if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\')
        return L"\\\\?\\UNC\\" + path.substr(2);
    if (path.size() >= 3 && path[1] == L':' &&
        (path[2] == L'\\' || path[2] == L'/'))
        return L"\\\\?\\" + path;
    return path;
}

inline bool MatchesLoaderNotificationPath(const wchar_t* actual,
                                           std::size_t actual_length,
                                           const std::wstring& expected_path) {
    if (!actual) return false;
    const wchar_t* expected = expected_path.c_str();
    std::size_t expected_length = expected_path.size();

    // Ldr notifications can report DOS, NT (\??\), or extended (\\?\) paths.
    if (actual_length >= 4 &&
        ((actual[0] == L'\\' && actual[1] == L'\\' &&
          actual[2] == L'?' && actual[3] == L'\\') ||
         (actual[0] == L'\\' && actual[1] == L'?' &&
          actual[2] == L'?' && actual[3] == L'\\'))) {
        actual += 4;
        actual_length -= 4;
    }

    // Extended UNC paths have "UNC\\server\\share" after the prefix.
    if (actual_length >= 4 && _wcsnicmp(actual, L"UNC\\", 4) == 0) {
        if (expected_length < 2 || expected[0] != L'\\' || expected[1] != L'\\')
            return false;
        actual += 4;
        actual_length -= 4;
        expected += 2;
        expected_length -= 2;
    }

    return actual_length == expected_length &&
        _wcsnicmp(actual, expected, actual_length) == 0;
}



inline bool IsLoaderNotificationPathWithinDirectory(
    const wchar_t* actual, std::size_t actual_length,
    const std::wstring& expected_directory) {
    if (!actual || expected_directory.empty()) return false;

    // Ldr notifications can report DOS, NT (\??\), or extended (\\?\) paths.
    if (actual_length >= 4 &&
        ((actual[0] == L'\\' && actual[1] == L'\\' &&
          actual[2] == L'?' && actual[3] == L'\\') ||
         (actual[0] == L'\\' && actual[1] == L'?' &&
          actual[2] == L'?' && actual[3] == L'\\'))) {
        actual += 4;
        actual_length -= 4;
    }

    const wchar_t* expected = expected_directory.c_str();
    std::size_t expected_length = expected_directory.size();
    if (actual_length >= 4 && _wcsnicmp(actual, L"UNC\\", 4) == 0) {
        if (expected_length < 2 || expected[0] != L'\\' ||
            expected[1] != L'\\') return false;
        actual += 4;
        actual_length -= 4;
        expected += 2;
        expected_length -= 2;
    } else if (actual_length >= 2 &&
               actual[0] == L'\\' && actual[1] == L'\\') {
        if (expected_length < 2 || expected[0] != L'\\' ||
            expected[1] != L'\\') return false;
        actual += 2;
        actual_length -= 2;
        expected += 2;
        expected_length -= 2;
    } else if (expected_length >= 2 &&
               expected[0] == L'\\' && expected[1] == L'\\') {
        return false;
    }

    while (expected_length > 2 &&
        (expected[expected_length - 1] == L'\\' ||
         expected[expected_length - 1] == L'/'))
        --expected_length;
    if (actual_length <= expected_length ||
        _wcsnicmp(actual, expected, expected_length) != 0)
        return false;
    return actual[expected_length] == L'\\' ||
        actual[expected_length] == L'/';
}

inline std::string ParentDirectory(const std::string& path) {
    const std::string normalized = NormalizeSeparators(path);
    const std::size_t slash = normalized.find_last_of('\\');
    if (slash == std::string::npos) return {};
    if (slash == 2 && normalized.size() >= 3 && normalized[1] == ':')
        return normalized.substr(0, 3);
    return normalized.substr(0, slash);
}

inline bool IsSpecialParent(const std::string& directory) {
    return _stricmp(directory.c_str(), "scripts") == 0 ||
           _stricmp(directory.c_str(), "plugins") == 0 ||
           _stricmp(directory.c_str(), "mss") == 0;
}

// LINK/2012 std.asi keeps the module folder for loading but translates its
// resources one directory higher for modules stored in scripts/plugins/mss.
inline std::string TranslationDirectory(const std::string& module_path,
                                         bool apply_asi_special_parent = true) {
    const std::string folder = ParentDirectory(module_path);
    if (folder.empty() || !apply_asi_special_parent) return folder;
    const std::size_t slash = folder.find_last_of('\\');
    const std::string leaf = slash == std::string::npos
        ? folder : folder.substr(slash + 1);
    return IsSpecialParent(leaf) ? ParentDirectory(folder) : folder;
}

inline bool IsAbsolute(const std::string& path) {
    if (path.size() >= 3 &&
        ((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && path[2] == '\\')
        return true;
    return !path.empty() && path[0] == '\\';
}

inline bool NormalizeAbsolutePathA(const std::string& input, std::string& output) {
    std::string path = NormalizeSeparators(input);
    if (path.compare(0, 8, "\\\\?\\UNC\\") == 0) path = "\\\\" + path.substr(8);
    else if (path.compare(0, 4, "\\\\?\\") == 0) path.erase(0, 4);
    std::string root, remainder;
    if (path.size() >= 3 && path[1] == ':' && path[2] == '\\') {
        root = path.substr(0, 3); remainder = path.substr(3);
    } else if (path.size() >= 2 && path[0] == '\\' && path[1] == '\\') {
        const auto server = path.find('\\', 2);
        if (server == std::string::npos || server == 2) return false;
        const auto share = path.find('\\', server + 1);
        if (share == server + 1) return false;
        root = share == std::string::npos ? path : path.substr(0, share);
        if (share != std::string::npos) remainder = path.substr(share + 1);
    } else return false;
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= remainder.size()) {
        const auto end = remainder.find('\\', start);
        const auto part = remainder.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part == ".") {}
        else if (part == "..") { if (parts.empty()) return false; parts.pop_back(); }
        else parts.push_back(part);
        if (end == std::string::npos) break;
        start = end + 1;
    }
    output = root;
    for (const auto& part : parts) { if (!output.empty() && output.back() != '\\') output.push_back('\\'); output += part; }
    return true;
}

inline bool FullPathA(const std::string& input, std::string& output) {
    auto resolve = [](const std::string& value, std::string& result) {
        const std::string extended = ExtendedLengthPathA(value);
        const DWORD required = GetFullPathNameA(extended.c_str(), 0, nullptr, nullptr);
        if (!required) return false;
        std::vector<char> buffer(required);
        const DWORD length = GetFullPathNameA(
            extended.c_str(), required, buffer.data(), nullptr);
        if (!length || length >= required) return false;
        result.assign(buffer.data(), length);
        if (result.compare(0, 8, "\\\\?\\UNC\\") == 0)
            result = "\\\\" + result.substr(8);
        else if (result.compare(0, 4, "\\\\?\\") == 0)
            result.erase(0, 4);
        return true;
    };

    if (resolve(input, output)) return true;
    const std::string normalized = NormalizeSeparators(input);
    if (IsAbsolute(normalized)) return NormalizeAbsolutePathA(normalized, output);
    const DWORD cwd_required = GetCurrentDirectoryA(0, nullptr);
    if (!cwd_required) return false;
    std::vector<char> cwd_buffer(cwd_required);
    const DWORD cwd_length = GetCurrentDirectoryA(cwd_required, cwd_buffer.data());
    if (!cwd_length || cwd_length >= cwd_required) return false;
    const std::string anchored = std::string(cwd_buffer.data(), cwd_length) + "\\" + input;
    if (resolve(anchored, output)) return true;
    return NormalizeAbsolutePathA(anchored, output);
}

inline DWORD GetPathAttributesA(const std::string& path) {
    const std::string extended = ExtendedLengthPathA(path);
    return GetFileAttributesA(extended.c_str());
}

inline DWORD GetPathAttributesW(const std::wstring& path) {
    const std::wstring extended = ExtendedLengthPathW(path);
    return GetFileAttributesW(extended.c_str());
}

inline bool IsWithinRoot(const std::string& candidate, const std::string& game_root) {
    std::string root = NormalizeSeparators(game_root);
    std::string path = NormalizeSeparators(candidate);
    while (!root.empty() && root.back() == '\\') root.pop_back();
    if (path.size() <= root.size() ||
        _strnicmp(path.c_str(), root.c_str(), root.size()) != 0)
        return false;
    return path[root.size()] == '\\';
}

// Preserve absolute paths that an outer path wrapper has already redirected
// into this module's translation directory. Rewriting them again would
// duplicate the mod-folder prefix (for example, mod\mod\texture.txd).
inline bool ResolveAlreadyTranslatedPathA(
    const std::string& translation_directory,
    const char* requested, std::string& resolved) {
    resolved.clear();
    if (!requested || !IsAbsolute(NormalizeSeparators(requested)))
        return false;
    std::string full, module_root;
    if (!FullPathA(requested, full) ||
        !FullPathA(translation_directory, module_root) ||
        !IsWithinRoot(full, module_root))
        return false;
    resolved = std::move(full);
    return true;
}

inline bool ToWide(const std::string& input, std::wstring& output);
inline bool FullPathW(const std::wstring& input, std::wstring& output);
inline bool IsWithinRoot(const std::wstring& candidate, const std::wstring& game_root);

inline bool ResolveAlreadyTranslatedPathW(
    const std::string& translation_directory,
    const wchar_t* requested, std::wstring& resolved) {
    resolved.clear();
    if (!requested || !requested[0]) return false;
    const std::wstring value(requested);
    const bool absolute =
        (value.size() >= 2 && value[0] == L'\\' && value[1] == L'\\') ||
        (value.size() >= 3 && value[1] == L':' &&
            (value[2] == L'\\' || value[2] == L'/')) ||
        value[0] == L'\\' || value[0] == L'/';
    if (!absolute) return false;
    std::wstring translation_wide, full, module_root;
    if (!ToWide(translation_directory, translation_wide) ||
        !FullPathW(value, full) ||
        !FullPathW(translation_wide, module_root) ||
        !IsWithinRoot(full, module_root))
        return false;
    resolved = std::move(full);
    return true;
}

inline bool CurrentDirectoryRelativeA(const std::string& game_root,
                                      std::string& relative) {
    relative.clear();
    const DWORD required = GetCurrentDirectoryA(0, nullptr);
    if (!required) return false;
    std::vector<char> buffer(required);
    const DWORD length = GetCurrentDirectoryA(required, buffer.data());
    if (!length || length >= required) return false;

    std::string current;
    std::string root;
    if (!FullPathA(std::string(buffer.data(), length), current) ||
        !FullPathA(game_root, root))
        return false;
    current = NormalizeSeparators(std::move(current));
    root = NormalizeSeparators(std::move(root));
    while (!root.empty() && root.back() == '\\') root.pop_back();
    if (_stricmp(current.c_str(), root.c_str()) == 0) return true;
    // The process working directory is not guaranteed to be the game root
    // (for example, launchers and test runners may start the game elsewhere).
    // In that case resolve relative resources from the module translation
    // directory instead of rejecting an otherwise valid module-local path.
    if (current.size() <= root.size() ||
        _strnicmp(current.c_str(), root.c_str(), root.size()) != 0 ||
        current[root.size()] != '\\')
        return true;
    relative = current.substr(root.size() + 1);
    return true;
}

inline bool CurrentDirectoryRelativeW(const std::string& game_root,
                                      std::wstring& relative) {
    relative.clear();
    const DWORD required = GetCurrentDirectoryW(0, nullptr);
    if (!required) return false;
    std::vector<wchar_t> buffer(required);
    const DWORD length = GetCurrentDirectoryW(required, buffer.data());
    if (!length || length >= required) return false;

    std::wstring root_wide;
    if (!ToWide(game_root, root_wide)) return false;
    std::wstring current;
    std::wstring root;
    if (!FullPathW(std::wstring(buffer.data(), length), current) ||
        !FullPathW(root_wide, root))
        return false;
    std::replace(current.begin(), current.end(), L'/', L'\\');
    std::replace(root.begin(), root.end(), L'/', L'\\');
    while (!root.empty() && root.back() == L'\\') root.pop_back();
    if (_wcsicmp(current.c_str(), root.c_str()) == 0) return true;
    // Keep the wide resolver consistent with the ANSI resolver when the
    // process working directory is outside the game's installation folder.
    if (current.size() <= root.size() ||
        _wcsnicmp(current.c_str(), root.c_str(), root.size()) != 0 ||
        current[root.size()] != L'\\')
        return true;
    relative = current.substr(root.size() + 1);
    return true;
}

inline bool BuildAbsoluteCandidateA(const std::string& game_root,
                                    const std::string& translation_directory,
                                    const char* requested, std::string& candidate) {
    if (ResolveAlreadyTranslatedPathA(
            translation_directory, requested, candidate))
        return true;
    std::string absolute;
    std::string root;
    if (!FullPathA(requested, absolute) || !FullPathA(game_root, root))
        return false;
    absolute = NormalizeSeparators(std::move(absolute));
    root = NormalizeSeparators(std::move(root));
    while (!root.empty() && root.back() == '\\') root.pop_back();
    if (!IsWithinRoot(absolute, root)) return false;
    const std::string relative = absolute.substr(root.size() + 1);
    std::string full;
    if (!FullPathA(translation_directory + "\\" + relative, full) ||
        !IsWithinRoot(full, root))
        return false;
    candidate = std::move(full);
    return true;
}

inline bool BuildAbsoluteCandidateW(const std::string& game_root,
                                    const std::string& translation_directory,
                                    const wchar_t* requested, std::wstring& candidate) {
    std::wstring root_wide;
    std::wstring directory_wide;
    if (!ToWide(game_root, root_wide) ||
        !ToWide(translation_directory, directory_wide))
        return false;
    if (ResolveAlreadyTranslatedPathW(
            translation_directory, requested, candidate))
        return true;
    std::wstring absolute;
    std::wstring root;
    if (!FullPathW(requested, absolute) || !FullPathW(root_wide, root))
        return false;
    std::replace(absolute.begin(), absolute.end(), L'/', L'\\');
    std::replace(root.begin(), root.end(), L'/', L'\\');
    while (!root.empty() && root.back() == L'\\') root.pop_back();
    if (!IsWithinRoot(absolute, root)) return false;
    const std::wstring relative = absolute.substr(root.size() + 1);
    std::wstring full;
    if (!FullPathW(directory_wide + L"\\" + relative, full) ||
        !IsWithinRoot(full, root))
        return false;
    candidate = std::move(full);
    return true;
}

inline bool BuildCandidateA(const std::string& game_root,
                            const std::string& translation_directory,
                            const char* requested, std::string& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    const std::string relative = NormalizeSeparators(requested);
    if (IsAbsolute(relative) || relative.find(':') != std::string::npos) return false;

    std::string current_relative;
    if (!CurrentDirectoryRelativeA(game_root, current_relative)) return false;
    std::string joined = translation_directory + "\\";
    if (!current_relative.empty()) joined += current_relative + "\\";
    joined += relative;

    std::string full;
    if (!FullPathA(joined, full) || !IsWithinRoot(full, game_root))
        return false;
    candidate = std::move(full);
    return true;
}

inline bool BuildSearchPatternA(const std::string& game_root,
                                const std::string& translation_directory,
                                const char* requested, std::string& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    const std::string normalized = NormalizeSeparators(requested);
    if (IsAbsolute(normalized))
        return BuildAbsoluteCandidateA(game_root, translation_directory, requested, candidate);
    return BuildCandidateA(game_root, translation_directory, requested, candidate);
}


inline bool BuildCandidateW(const std::string& game_root,
                            const std::string& translation_directory,
                            const wchar_t* requested, std::wstring& candidate);

inline bool BuildOutputCandidateA(const std::string& game_root,
                                  const std::string& translation_directory,
                                  const char* requested, std::string& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    const std::string normalized = NormalizeSeparators(requested);
    if (IsAbsolute(normalized)) {
        if (GetPathAttributesA(requested) != INVALID_FILE_ATTRIBUTES)
            return false;
        return BuildAbsoluteCandidateA(game_root, translation_directory, requested, candidate);
    }
    return BuildCandidateA(game_root, translation_directory, requested, candidate);
}

inline bool BuildOutputCandidateW(const std::string& game_root,
                                  const std::string& translation_directory,
                                  const wchar_t* requested, std::wstring& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    const std::wstring value(requested);
    const bool absolute = (value.size() >= 2 && value[0] == L'\\' && value[1] == L'\\') ||
        (value.size() >= 3 && value[1] == L':' && (value[2] == L'\\' || value[2] == L'/')) ||
        value[0] == L'\\' || value[0] == L'/';
    if (absolute) {
        if (GetPathAttributesW(std::wstring(requested)) != INVALID_FILE_ATTRIBUTES)
            return false;
        return BuildAbsoluteCandidateW(game_root, translation_directory, requested, candidate);
    }
    return BuildCandidateW(game_root, translation_directory, requested, candidate);
}


inline bool ResolveCreatePathA(const std::string& game_root,
                               const std::string& translation_directory,
                               const char* requested, DWORD creation_disposition,
                               std::string& resolved) {
    resolved.clear();
    if (!requested || !requested[0]) return false;
    const std::string normalized = NormalizeSeparators(requested);
    const bool absolute = IsAbsolute(normalized);
    if (absolute) {
        if (!BuildAbsoluteCandidateA(game_root, translation_directory, requested, resolved))
            return false;
        if (GetPathAttributesA(resolved) != INVALID_FILE_ATTRIBUTES)
            return true;
        if (GetPathAttributesA(requested) != INVALID_FILE_ATTRIBUTES)
            return false;
    } else if (!BuildCandidateA(game_root, translation_directory, requested, resolved)) {
        return false;
    }
    if (creation_disposition == CREATE_NEW ||
        creation_disposition == CREATE_ALWAYS ||
        creation_disposition == OPEN_ALWAYS)
        return true;
    return GetPathAttributesA(resolved) != INVALID_FILE_ATTRIBUTES;
}

inline bool ResolveCreatePathW(const std::string& game_root,
                               const std::string& translation_directory,
                               const wchar_t* requested, DWORD creation_disposition,
                               std::wstring& resolved) {
    resolved.clear();
    if (!requested || !requested[0]) return false;
    const std::wstring value(requested);
    const bool absolute = (value.size() >= 2 && value[0] == L'\\' && value[1] == L'\\') ||
        (value.size() >= 3 && value[1] == L':' && (value[2] == L'\\' || value[2] == L'/')) ||
        value[0] == L'\\' || value[0] == L'/';
    if (absolute) {
        if (!BuildAbsoluteCandidateW(game_root, translation_directory, requested, resolved))
            return false;
        if (GetPathAttributesW(resolved) != INVALID_FILE_ATTRIBUTES)
            return true;
        if (GetPathAttributesW(std::wstring(requested)) != INVALID_FILE_ATTRIBUTES)
            return false;
    } else if (!BuildCandidateW(game_root, translation_directory, requested, resolved)) {
        return false;
    }
    if (creation_disposition == CREATE_NEW ||
        creation_disposition == CREATE_ALWAYS ||
        creation_disposition == OPEN_ALWAYS)
        return true;
    return GetPathAttributesW(resolved) != INVALID_FILE_ATTRIBUTES;
}

inline bool ResolveExistingA(const std::string& game_root,
                             const std::string& translation_directory,
                             const char* requested, std::string& resolved) {
    std::string candidate;
    if (!requested || !requested[0]) return false;
    if (IsAbsolute(NormalizeSeparators(requested))) {
        if (!BuildAbsoluteCandidateA(game_root, translation_directory, requested, candidate))
            return false;
    } else if (!BuildCandidateA(game_root, translation_directory, requested, candidate)) {
        return false;
    }
    if (GetPathAttributesA(candidate) == INVALID_FILE_ATTRIBUTES)
        return false;
    resolved = std::move(candidate);
    return true;
}

// Search an ordered set of loaded ASI translation directories. The caller
// is responsible for attempting the original game-root path first, matching
// LINK/2012 std.asi's main-executable lookup contract. Directories must be
// supplied in Mod Loader installation/priority order; the first existing
// match wins.
inline bool ResolveExistingInSearchOrderA(
    const std::string& game_root,
    const std::vector<std::string>& translation_directories,
    const char* requested, std::string& resolved) {
    if (!requested || !requested[0]) return false;
    for (const std::string& directory : translation_directories) {
        std::string candidate;
        if (directory.empty() ||
            !ResolveExistingA(game_root, directory, requested, candidate))
            continue;
        resolved = std::move(candidate);
        return true;
    }
    return false;
}

inline bool BuildGameRootRelativePathA(
    const std::string& game_root, const char* requested,
    std::string& relative) {
    relative.clear();
    if (!requested || !requested[0]) return false;
    const std::string normalized = NormalizeSeparators(requested);
    std::string full_path;
    if (IsAbsolute(normalized)) {
        if (!FullPathA(normalized, full_path)) return false;
    } else {
        if (normalized.find(':') != std::string::npos) return false;
        std::string current_relative;
        if (!CurrentDirectoryRelativeA(game_root, current_relative)) return false;
        std::string joined = game_root + "\\";
        if (!current_relative.empty()) joined += current_relative + "\\";
        joined += normalized;
        if (!FullPathA(joined, full_path)) return false;
    }
    std::string root;
    if (!FullPathA(game_root, root) || !IsWithinRoot(full_path, root)) return false;
    while (root.size() > 3 && root.back() == '\\') root.pop_back();
    relative = full_path.substr(root.size() + 1);
    return !relative.empty();
}

inline bool ToWide(const std::string& input, std::wstring& output) {
    const int required = MultiByteToWideChar(CP_ACP, 0, input.c_str(), -1, nullptr, 0);
    if (required <= 1) return false;
    std::vector<wchar_t> buffer(static_cast<std::size_t>(required));
    if (!MultiByteToWideChar(CP_ACP, 0, input.c_str(), -1, buffer.data(), required))
        return false;
    output.assign(buffer.data());
    return true;
}

inline bool NormalizeAbsolutePathW(const std::wstring& input, std::wstring& output) {
    std::wstring path = input;
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.compare(0, 8, L"\\\\?\\UNC\\") == 0) path = L"\\\\" + path.substr(8);
    else if (path.compare(0, 4, L"\\\\?\\") == 0) path.erase(0, 4);
    std::wstring root, remainder;
    if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\') {
        root = path.substr(0, 3); remainder = path.substr(3);
    } else if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') {
        const auto server = path.find(L'\\', 2);
        if (server == std::wstring::npos || server == 2) return false;
        const auto share = path.find(L'\\', server + 1);
        if (share == server + 1) return false;
        root = share == std::wstring::npos ? path : path.substr(0, share);
        if (share != std::wstring::npos) remainder = path.substr(share + 1);
    } else return false;
    std::vector<std::wstring> parts;
    std::size_t start = 0;
    while (start <= remainder.size()) {
        const auto end = remainder.find(L'\\', start);
        const auto part = remainder.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (part.empty() || part == L".") {}
        else if (part == L"..") { if (parts.empty()) return false; parts.pop_back(); }
        else parts.push_back(part);
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    output = root;
    for (const auto& part : parts) { if (!output.empty() && output.back() != L'\\') output.push_back(L'\\'); output += part; }
    return true;
}

inline bool FullPathW(const std::wstring& input, std::wstring& output) {
    auto resolve = [](const std::wstring& value, std::wstring& result) {
        const std::wstring extended = ExtendedLengthPathW(value);
        const DWORD required = GetFullPathNameW(extended.c_str(), 0, nullptr, nullptr);
        if (!required) return false;
        std::vector<wchar_t> buffer(required);
        const DWORD length = GetFullPathNameW(
            extended.c_str(), required, buffer.data(), nullptr);
        if (!length || length >= required) return false;
        result.assign(buffer.data(), length);
        if (result.compare(0, 8, L"\\\\?\\UNC\\") == 0)
            result = L"\\\\" + result.substr(8);
        else if (result.compare(0, 4, L"\\\\?\\") == 0)
            result.erase(0, 4);
        return true;
    };

    if (resolve(input, output)) return true;
    std::wstring normalized = input;
    std::replace(normalized.begin(), normalized.end(), L'/', L'\\');
    const bool absolute = (!normalized.empty() &&
        (normalized[0] == L'\\' || normalized[0] == L'/')) ||
        (normalized.size() >= 3 && normalized[1] == L':' &&
         (normalized[2] == L'\\' || normalized[2] == L'/'));
    if (absolute) return NormalizeAbsolutePathW(normalized, output);
    const DWORD cwd_required = GetCurrentDirectoryW(0, nullptr);
    if (!cwd_required) return false;
    std::vector<wchar_t> cwd_buffer(cwd_required);
    const DWORD cwd_length = GetCurrentDirectoryW(cwd_required, cwd_buffer.data());
    if (!cwd_length || cwd_length >= cwd_required) return false;
    const std::wstring anchored = std::wstring(cwd_buffer.data(), cwd_length) + L"\\" + input;
    if (resolve(anchored, output)) return true;
    return NormalizeAbsolutePathW(anchored, output);
}

inline bool IsWithinRoot(const std::wstring& candidate, const std::wstring& game_root) {
    std::wstring root = game_root;
    std::wstring path = candidate;
    std::replace(root.begin(), root.end(), L'/', L'\\');
    std::replace(path.begin(), path.end(), L'/', L'\\');
    while (!root.empty() && root.back() == L'\\') root.pop_back();
    if (path.size() <= root.size() ||
        _wcsnicmp(path.c_str(), root.c_str(), root.size()) != 0)
        return false;
    return path[root.size()] == L'\\';
}

inline bool BuildCandidateW(const std::string& game_root,
                            const std::string& translation_directory,
                            const wchar_t* requested, std::wstring& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    const std::wstring relative(requested);
    if ((relative.size() >= 2 && relative[0] == L'\\' && relative[1] == L'\\') ||
        (relative.size() >= 3 && relative[1] == L':' && relative[2] == L'\\') ||
        relative[0] == L'\\' || relative[0] == L'/' ||
        relative.find(L':') != std::wstring::npos)
        return false;

    std::wstring root_wide;
    std::wstring directory_wide;
    std::wstring current_relative;
    if (!ToWide(game_root, root_wide) ||
        !ToWide(translation_directory, directory_wide) ||
        !CurrentDirectoryRelativeW(game_root, current_relative))
        return false;

    std::wstring joined = directory_wide + L"\\";
    if (!current_relative.empty()) joined += current_relative + L"\\";
    joined += relative;
    std::replace(joined.begin(), joined.end(), L'/', L'\\');
    std::wstring full;
    if (!FullPathW(joined, full) || !IsWithinRoot(full, root_wide))
        return false;
    candidate = std::move(full);
    return true;
}

inline bool BuildSearchPatternW(const std::string& game_root,
                                const std::string& translation_directory,
                                const wchar_t* requested, std::wstring& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    const std::wstring value(requested);
    const bool absolute = (value.size() >= 2 && value[0] == L'\\' && value[1] == L'\\') ||
        (value.size() >= 3 && value[1] == L':' && (value[2] == L'\\' || value[2] == L'/')) ||
        value[0] == L'\\' || value[0] == L'/';
    if (absolute)
        return BuildAbsoluteCandidateW(game_root, translation_directory, requested, candidate);
    return BuildCandidateW(game_root, translation_directory, requested, candidate);
}

inline bool ResolveExistingW(const std::string& game_root,
                             const std::string& translation_directory,
                             const wchar_t* requested, std::wstring& resolved) {
    std::wstring candidate;
    if (!requested || !requested[0]) return false;
    const std::wstring requested_path(requested);
    const bool absolute = (requested_path.size() >= 2 &&
        requested_path[0] == L'\\' && requested_path[1] == L'\\') ||
        (requested_path.size() >= 3 && requested_path[1] == L':' &&
         requested_path[2] == L'\\') || requested_path[0] == L'\\' ||
        requested_path[0] == L'/';
    if (absolute) {
        if (!BuildAbsoluteCandidateW(game_root, translation_directory, requested, candidate))
            return false;
    } else if (!BuildCandidateW(game_root, translation_directory, requested, candidate)) {
        return false;
    }
    if (GetPathAttributesW(candidate) == INVALID_FILE_ATTRIBUTES)
        return false;
    resolved = std::move(candidate);
    return true;
}

// UTF-16 counterpart of ResolveExistingInSearchOrderA. Keep the directory
// order identical so ANSI and wide WinAPI callers resolve the same mod.
inline bool ResolveExistingInSearchOrderW(
    const std::string& game_root,
    const std::vector<std::string>& translation_directories,
    const wchar_t* requested, std::wstring& resolved) {
    if (!requested || !requested[0]) return false;
    for (const std::string& directory : translation_directories) {
        std::wstring candidate;
        if (directory.empty() ||
            !ResolveExistingW(game_root, directory, requested, candidate))
            continue;
        resolved = std::move(candidate);
        return true;
    }
    return false;
}

} // namespace vcsml_module_path
