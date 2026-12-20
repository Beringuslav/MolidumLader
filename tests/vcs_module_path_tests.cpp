#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <modloader/vcs_x64/module_path.hpp>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

bool MakeDirectory(const std::string& path) {
    const std::string extended = vcsml_module_path::ExtendedLengthPathA(path);
    return CreateDirectoryA(extended.c_str(), nullptr) != FALSE ||
        GetLastError() == ERROR_ALREADY_EXISTS;
}

void WriteFileContents(const std::string& path, const char* contents) {
    const std::string extended = vcsml_module_path::ExtendedLengthPathA(path);
    HANDLE file = CreateFileA(extended.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(file != INVALID_HANDLE_VALUE, "Could not create path resolver fixture.");
    DWORD written = 0;
    const DWORD size = static_cast<DWORD>(std::strlen(contents));
    const BOOL okay = WriteFile(file, contents, size, &written, nullptr);
    CloseHandle(file);
    Require(okay != FALSE && written == size, "Could not write path resolver fixture.");
}

void TestLoaderNotificationPathMatching() {
    const std::wstring dos = L"C:\\mods\\sample.asi";
    Require(vcsml_module_path::MatchesLoaderNotificationPath(
        dos.c_str(), dos.size(), dos),
        "A DOS loader-notification path did not match.");

    const std::wstring extended = L"\\\\?\\C:\\mods\\sample.asi";
    Require(vcsml_module_path::MatchesLoaderNotificationPath(
        extended.c_str(), extended.size(), dos),
        "An extended drive path did not match its DOS path.");

    const std::wstring nt = L"\\??\\C:\\mods\\sample.asi";
    Require(vcsml_module_path::MatchesLoaderNotificationPath(
        nt.c_str(), nt.size(), dos),
        "An NT drive path did not match its DOS path.");

    const std::wstring unc = L"\\\\server\\share\\mods\\sample.asi";
    const std::wstring extended_unc = L"\\\\?\\UNC\\server\\share\\mods\\sample.asi";
    Require(vcsml_module_path::MatchesLoaderNotificationPath(
        extended_unc.c_str(), extended_unc.size(), unc),
        "An extended UNC path did not match its DOS UNC path.");

    Require(!vcsml_module_path::MatchesLoaderNotificationPath(
        L"C:\\mods\\other.asi", std::wcslen(L"C:\\mods\\other.asi"), dos),
        "A different module path matched the notification target.");
}


void TestLoaderNotificationDirectoryMatching() {
    const std::wstring root = L"C:\\Games\\VCS";
    const std::wstring dos = L"C:\\Games\\VCS\\modloader\\sample\\dependency.dll";
    const std::wstring extended = L"\\\\?\\C:\\Games\\VCS\\modloader\\sample\\dependency.dll";
    const std::wstring nt = L"\\??\\C:\\Games\\VCS\\modloader\\sample\\dependency.dll";
    Require(vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        dos.c_str(), dos.size(), root),
        "A dependency below the game root was not recognized.");
    Require(vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        extended.c_str(), extended.size(), root),
        "An extended dependency path below the game root was not recognized.");
    Require(vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        nt.c_str(), nt.size(), root),
        "An NT dependency path below the game root was not recognized.");
    const std::wstring sibling = L"C:\\Games\\VCS2\\modloader\\dependency.dll";
    Require(!vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        sibling.c_str(), sibling.size(), root),
        "A sibling directory sharing the game-root prefix was incorrectly accepted.");
    const std::wstring system = L"C:\\Windows\\System32\\dependency.dll";
    Require(!vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        system.c_str(), system.size(), root),
        "A system dependency outside the game root was incorrectly accepted.");

    const std::wstring unc_root = L"\\\\server\\share\\VCS";
    const std::wstring unc = L"\\\\?\\UNC\\server\\share\\VCS\\plugins\\dependency.dll";
    Require(vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        unc.c_str(), unc.size(), unc_root),
        "An extended UNC dependency path was not recognized.");

    const std::wstring dos_unc = L"\\\\server\\share\\VCS\\plugins\\dependency.dll";
    Require(vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        dos_unc.c_str(), dos_unc.size(), unc_root),
        "A DOS UNC dependency path was not recognized.");
    const std::wstring drive_root = L"C:\\";
    const std::wstring drive_root_dependency = L"C:\\plugins\\dependency.dll";
    Require(vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
        drive_root_dependency.c_str(), drive_root_dependency.size(), drive_root),
        "A dependency below a drive-root game directory was not recognized.");
}

void TestExtendedLengthPaths() {
    const std::string short_path = "C:\\mods\\plugin.asi";
    Require(vcsml_module_path::ExtendedLengthPathA(short_path) == short_path,
        "A short ANSI path must remain unchanged.");

    const std::string long_path =
        "C:\\mods\\" + std::string(MAX_PATH, 'a') + "\\plugin.asi";
    const std::string extended = vcsml_module_path::ExtendedLengthPathA(long_path);
    Require(extended.compare(0, 4, "\\\\?\\") == 0 && extended.substr(4) == long_path,
        "A long ANSI drive path must receive the extended-length prefix.");

    const std::string unc_path =
        "\\\\server\\share\\" + std::string(MAX_PATH, 'b') + "\\plugin.asi";
    const std::string extended_unc = vcsml_module_path::ExtendedLengthPathA(unc_path);
    Require(extended_unc.compare(0, 8, "\\\\?\\UNC\\") == 0 &&
            extended_unc.substr(8) == unc_path.substr(2),
        "A long ANSI UNC path must receive the extended UNC prefix.");

    const std::wstring long_path_w =
        L"C:\\mods\\" + std::wstring(MAX_PATH, L'c') + L"\\plugin.asi";
    const std::wstring extended_w = vcsml_module_path::ExtendedLengthPathW(long_path_w);
    Require(extended_w.compare(0, 4, L"\\\\?\\") == 0 &&
            extended_w.substr(4) == long_path_w,
        "A long UTF-16 drive path must receive the extended-length prefix.");
}

void TestLongPathResolution(const std::string& root) {
    std::string module_directory = root + "\\long_mod";
    Require(MakeDirectory(module_directory), "Could not create long-path test root.");
    for (char segment = 'a'; segment <= 'h'; ++segment) {
        module_directory += "\\" + std::string(40, segment);
        Require(MakeDirectory(module_directory),
            "Could not create a long module directory segment.");
    }

    const std::string module_file = module_directory + "\\long-plugin.asi";
    const std::string resource_file = module_directory + "\\resource.ini";
    WriteFileContents(module_file, "module");
    WriteFileContents(resource_file, "long-resource");

    std::string resolved;
    Require(module_directory.size() + std::strlen("\\resource.ini") > MAX_PATH,
        "Long-path fixture did not exceed MAX_PATH.");
    Require(vcsml_module_path::ResolveExistingA(
        root, module_directory, "resource.ini", resolved),
        "ANSI resolver did not find a resource beyond MAX_PATH.");
    Require(resolved == resource_file,
        "ANSI long-path resolver returned an unexpected path.");

    std::wstring wide_resolved;
    Require(vcsml_module_path::ResolveExistingW(
        root, module_directory, L"resource.ini", wide_resolved),
        "UTF-16 resolver did not find a resource beyond MAX_PATH.");
    std::wstring expected_wide;
    Require(vcsml_module_path::ToWide(resource_file, expected_wide),
        "Could not convert the expected long resource path.");
    Require(_wcsicmp(wide_resolved.c_str(), expected_wide.c_str()) == 0,
        "UTF-16 long-path resolver returned an unexpected path.");

    DeleteFileA(vcsml_module_path::ExtendedLengthPathA(resource_file).c_str());
    DeleteFileA(vcsml_module_path::ExtendedLengthPathA(module_file).c_str());
    for (int segment = 0; segment < 8; ++segment) {
        const std::size_t end = module_directory.find_last_of('\\');
        if (end == std::string::npos) break;
        RemoveDirectoryA(vcsml_module_path::ExtendedLengthPathA(
            module_directory.c_str()).c_str());
        module_directory.resize(end);
    }
    RemoveDirectoryA((root + "\\long_mod").c_str());
}

void TestGameRootRelativeFallback(const std::string& root) {
    const std::string cwd_directory = root + "\\cwd";
    const std::string cwd_file = cwd_directory + "\\cwd.ini";
    WriteFileContents(cwd_file, "root-cwd-resource");
    char previous[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(MAX_PATH, previous);
    Require(previous_length != 0 && previous_length < MAX_PATH,
        "Could not save the working directory for game-root fallback test.");
    Require(SetCurrentDirectoryA(cwd_directory.c_str()) != FALSE,
        "Could not set the CWD for game-root fallback test.");
    std::string relative;
    Require(vcsml_module_path::BuildGameRootRelativePathA(root, "cwd.ini", relative),
        "Could not build a game-root-relative path from the current directory.");
    Require(relative == "cwd\\cwd.ini",
        "Game-root fallback omitted the current working directory.");
    Require(vcsml_module_path::BuildGameRootRelativePathA(
        root, cwd_file.c_str(), relative) && relative == "cwd\\cwd.ini",
        "Absolute game-root paths were not reduced to a safe relative path.");
    Require(!vcsml_module_path::BuildGameRootRelativePathA(
        root, "..\\..\\outside-root.ini", relative),
        "A relative path escaping the game root was accepted.");
    Require(SetCurrentDirectoryA(previous) != FALSE,
        "Could not restore the working directory after game-root fallback test.");
    DeleteFileA(cwd_file.c_str());
}

void TestOrderedMainExecutableFallback(const std::string& root) {
    const std::string first_mod = root + "\\mods\\first";
    const std::string second_mod = root + "\\mods\\second";
    Require(MakeDirectory(root + "\\mods"),
        "Could not create ordered-search fixture root.");
    Require(MakeDirectory(first_mod) && MakeDirectory(second_mod),
        "Could not create ordered-search fixture directories.");

    const std::string first_file = first_mod + "\\shared.ini";
    const std::string second_file = second_mod + "\\shared.ini";
    WriteFileContents(first_file, "first-priority");
    WriteFileContents(second_file, "second-priority");

    const std::vector<std::string> ordered = { first_mod, second_mod };
    std::string resolved;
    Require(vcsml_module_path::ResolveExistingInSearchOrderA(
        root, ordered, "shared.ini", resolved),
        "Ordered ANSI fallback did not find an existing ASI resource.");
    Require(resolved == first_file,
        "Ordered ANSI fallback did not preserve Mod Loader installation priority.");

    std::wstring wide_resolved;
    Require(vcsml_module_path::ResolveExistingInSearchOrderW(
        root, ordered, L"shared.ini", wide_resolved),
        "Ordered UTF-16 fallback did not find an existing ASI resource.");
    std::wstring expected_wide;
    Require(vcsml_module_path::ToWide(first_file, expected_wide),
        "Could not convert the first-priority fixture path.");
    Require(_wcsicmp(wide_resolved.c_str(), expected_wide.c_str()) == 0,
        "Ordered UTF-16 fallback did not preserve the ANSI search order.");

    const std::vector<std::string> reversed = { second_mod, first_mod };
    Require(vcsml_module_path::ResolveExistingInSearchOrderA(
        root, reversed, "shared.ini", resolved) && resolved == second_file,
        "Reversing the ordered directories did not change the winning override.");

    DeleteFileA(first_file.c_str());
    DeleteFileA(second_file.c_str());
    RemoveDirectoryA(first_mod.c_str());
    RemoveDirectoryA(second_mod.c_str());
    RemoveDirectoryA((root + "\\mods").c_str());
}

void TestSpecialDirectories(const std::string& root) {
    Require(vcsml_module_path::TranslationDirectory(
        root + "\\legacy-root.asi") == root,
        "A root-level module must keep the game root as its translation directory.");
    Require(vcsml_module_path::TranslationDirectory(
        root + "\\scripts\\legacy.asi") == root,
        "scripts module must translate resources from its parent directory.");
    Require(vcsml_module_path::TranslationDirectory(
        root + "\\plugins\\legacy.asi") == root,
        "plugins module must translate resources from its parent directory.");
    Require(vcsml_module_path::TranslationDirectory(
        root + "\\mss\\legacy.dll") == root,
        "mss module must translate resources from its parent directory.");
    Require(vcsml_module_path::TranslationDirectory(
        root + "\\scripts\\legacy.cleo", false) == root + "\\scripts",
        "A .cleo plugin must retain its containing directory instead of applying the ASI scripts-folder rule.");
    WriteFileContents(root + "\\legacy-root-resource.dat", "legacy-game-root");
    for (const std::string& module_path : {
            root + "\\legacy-root.asi", root + "\\scripts\\legacy.asi",
            root + "\\plugins\\legacy.asi", root + "\\mss\\legacy.dll"}) {
        const std::string translation =
            vcsml_module_path::TranslationDirectory(module_path);
        Require(translation == root,
            "Legacy root or special-folder module did not retain the game root translation directory.");
        std::string translated;
        Require(vcsml_module_path::ResolveExistingA(
            root, translation, "legacy-root-resource.dat", translated),
            "Legacy root-relative resource was not resolved for this module.");
        Require(translated == root + "\\legacy-root-resource.dat",
            "Legacy root-relative resource was redirected away from the game directory.");
    }
    DeleteFileA((root + "\\legacy-root-resource.dat").c_str());
    Require(vcsml_module_path::TranslationDirectory(
        root + "\\mods\\sample\\sample.asi") == root + "\\mods\\sample",
        "Ordinary modules must use their own containing directory.");
}

void TestRelativeResolution(const std::string& root) {
    const std::string module_dir = root + "\\mods\\sample";
    const std::string translation = vcsml_module_path::TranslationDirectory(
        module_dir + "\\sample.asi");

    std::string resolved;
    WriteFileContents(root + "\\settings.ini", "base-game-root");

    const std::string already_translated_path =
        module_dir + "\\settings.ini";
    Require(vcsml_module_path::ResolveExistingA(
        root, translation, already_translated_path.c_str(), resolved),
        "Could not resolve an absolute path already inside the module directory.");
    Require(resolved == already_translated_path,
        "An absolute module-local path was translated a second time.");

    std::wstring already_translated_wide;
    Require(vcsml_module_path::ToWide(already_translated_path, already_translated_wide),
        "Could not convert the absolute module-local path.");
    std::wstring already_translated_wide_result;
    Require(vcsml_module_path::ResolveExistingW(
        root, translation, already_translated_wide.c_str(), already_translated_wide_result),
        "Wide lookup could not resolve an absolute path already inside the module directory.");
    std::wstring expected_already_translated_wide;
    Require(vcsml_module_path::ToWide(
        already_translated_path, expected_already_translated_wide),
        "Could not convert the expected absolute module-local path.");
    Require(_wcsicmp(already_translated_wide_result.c_str(),
        expected_already_translated_wide.c_str()) == 0,
        "Wide absolute module-local path was translated a second time.");

    Require(vcsml_module_path::ResolveCreatePathA(
        root, translation, already_translated_path.c_str(),
        OPEN_EXISTING, resolved) && resolved == already_translated_path,
        "ANSI CreateFile lookup rewrote an already translated absolute path.");
    std::wstring already_translated_create;
    Require(vcsml_module_path::ResolveCreatePathW(
        root, translation, already_translated_wide.c_str(),
        OPEN_EXISTING, already_translated_create) &&
        _wcsicmp(already_translated_create.c_str(),
            expected_already_translated_wide.c_str()) == 0,
        "Wide CreateFile lookup rewrote an already translated absolute path.");
    Require(vcsml_module_path::ResolveExistingA(root, translation,
        "settings.ini", resolved), "Could not resolve an existing module-local file.");
    Require(resolved == module_dir + "\\settings.ini",
        "Mod resource did not override the matching game-root file.");

    Require(vcsml_module_path::ResolveExistingA(root, translation,
        "..\\shared\\common.ini", resolved),
        "Could not resolve a relative path that stays inside the game root.");
    Require(resolved == root + "\\mods\\shared\\common.ini",
        "Parent-relative resource resolved to an unexpected path.");

    std::string candidate;
    Require(vcsml_module_path::BuildSearchPatternA(root, translation,
        "*.ini", candidate),
        "Could not build a module-local wildcard search pattern.");
    Require(candidate == module_dir + "\\*.ini",
        "Relative wildcard search pattern resolved to an unexpected path.");
    Require(vcsml_module_path::BuildSearchPatternA(root, translation,
        (root + "\\assets\\*.ini").c_str(), candidate),
        "Could not redirect an absolute wildcard search pattern.");
    Require(candidate == module_dir + "\\assets\\*.ini",
        "Absolute wildcard search pattern resolved to an unexpected path.");

    std::wstring wide_pattern;
    Require(vcsml_module_path::BuildSearchPatternW(root, translation,
        L"assets\\*.ini", wide_pattern),
        "Could not build a wide-character wildcard search pattern.");
    std::wstring expected_pattern;
    Require(vcsml_module_path::ToWide(module_dir + "\\assets\\*.ini", expected_pattern),
        "Could not convert expected wildcard search pattern.");
    Require(_wcsicmp(wide_pattern.c_str(), expected_pattern.c_str()) == 0,
        "Wide wildcard search pattern resolved to an unexpected path.");

    Require(!vcsml_module_path::BuildCandidateA(root, translation,
        "..\\..\\..\\outside.txt", candidate),
        "Path traversal outside the game root was not rejected.");
    Require(!vcsml_module_path::BuildCandidateA(root, translation,
        "C:\\Windows\\win.ini", candidate),
        "Absolute paths must not be rewritten as module-relative paths.");

    std::string create_path;
    Require(vcsml_module_path::ResolveCreatePathA(
        root, translation, "created-by-mod.dat", CREATE_ALWAYS, create_path),
        "CREATE_ALWAYS did not resolve a new module-local file.");
    Require(create_path == module_dir + "\\created-by-mod.dat",
        "CREATE_ALWAYS resolved to an unexpected module path.");
    Require(!vcsml_module_path::ResolveCreatePathA(
        root, translation, "missing-existing-only.dat", OPEN_EXISTING, create_path),
        "OPEN_EXISTING must not redirect to a nonexistent module file.");

    std::wstring wide_create_path;
    Require(vcsml_module_path::ResolveCreatePathW(
        root, translation, L"created-by-mod-wide.dat", CREATE_NEW, wide_create_path),
        "CREATE_NEW did not resolve a wide-character module-local file.");
    std::wstring expected_create_path;
    Require(vcsml_module_path::ToWide(module_dir + "\\created-by-mod-wide.dat", expected_create_path),
        "Could not convert expected create path.");
    Require(_wcsicmp(wide_create_path.c_str(), expected_create_path.c_str()) == 0,
        "Wide-character create path resolved to an unexpected location.");

    const std::string absolute_output_missing = root + "\\assets\\new-output.dat";
    Require(vcsml_module_path::BuildOutputCandidateA(
        root, translation, absolute_output_missing.c_str(), candidate),
        "Could not redirect a missing absolute output path.");
    Require(candidate == module_dir + "\\assets\\new-output.dat",
        "Missing absolute output path resolved to an unexpected module path.");

    const std::string absolute_output_existing = root + "\\assets\\existing.ini";
    WriteFileContents(absolute_output_existing, "preserve-game-root");
    Require(!vcsml_module_path::BuildOutputCandidateA(
        root, translation, absolute_output_existing.c_str(), candidate),
        "An existing absolute output path must remain in the game root.");

    std::string relative_output;
    Require(vcsml_module_path::BuildOutputCandidateA(
        root, translation, "new-config\\settings.ini", relative_output),
        "Could not build a relative ANSI output path.");
    Require(relative_output == module_dir + "\\new-config\\settings.ini",
        "Relative ANSI output path resolved to an unexpected module path.");

    std::wstring wide_output;
    Require(vcsml_module_path::BuildOutputCandidateW(
        root, translation, L"assets\\new-output.dat", wide_output),
        "Could not build a wide-character module-local output path.");
    std::wstring expected_output;
    Require(vcsml_module_path::ToWide(module_dir + "\\assets\\new-output.dat", expected_output),
        "Could not convert expected output path.");
    Require(_wcsicmp(wide_output.c_str(), expected_output.c_str()) == 0,
        "Wide-character output path resolved to an unexpected location.");

    const std::string absolute_override = root + "\\assets\\absolute.ini";
    WriteFileContents(absolute_override, "base-game-root-absolute");
    Require(vcsml_module_path::ResolveExistingA(root, translation,
        absolute_override.c_str(), resolved),
        "Could not resolve an absolute game-root path through the module directory.");
    Require(resolved == module_dir + "\\assets\\absolute.ini",
        "Mod resource did not override the matching absolute game-root file.");

    std::wstring absolute_override_wide;
    Require(vcsml_module_path::ToWide(absolute_override, absolute_override_wide),
        "Could not convert absolute mod-override path.");
    std::wstring wide_absolute_override;
    Require(vcsml_module_path::ResolveExistingW(root, translation,
        absolute_override_wide.c_str(), wide_absolute_override),
        "Wide absolute lookup did not find the mod replacement.");
    std::wstring expected_absolute_override;
    Require(vcsml_module_path::ToWide(module_dir + "\\assets\\absolute.ini",
        expected_absolute_override),
        "Could not convert expected wide absolute override path.");
    Require(_wcsicmp(wide_absolute_override.c_str(),
        expected_absolute_override.c_str()) == 0,
        "Wide absolute lookup did not prefer the mod replacement.");

    const std::string absolute_existing = root + "\\assets\\existing.ini";
    WriteFileContents(absolute_existing, "game-root-only");
    Require(!vcsml_module_path::ResolveExistingA(root, translation,
        absolute_existing.c_str(), resolved),
        "A game-root-only absolute file must remain the fallback when the mod has no replacement.");
    std::wstring absolute_existing_wide;
    Require(vcsml_module_path::ToWide(absolute_existing, absolute_existing_wide),
        "Could not convert game-root-only absolute path.");
    std::wstring wide_fallback;
    Require(!vcsml_module_path::ResolveExistingW(root, translation,
        absolute_existing_wide.c_str(), wide_fallback),
        "Wide absolute lookup must preserve game-root fallback when the mod has no replacement.");

    const std::string create_override = root + "\\assets\\create-override.dat";
    WriteFileContents(root + "\\assets\\create-override.dat", "base-game-root");
    WriteFileContents(module_dir + "\\assets\\create-override.dat", "mod-copy");
    Require(vcsml_module_path::ResolveCreatePathA(root, translation,
        create_override.c_str(), OPEN_EXISTING, resolved),
        "CreateFile path lookup did not select an existing absolute mod replacement.");
    Require(resolved == module_dir + "\\assets\\create-override.dat",
        "CreateFile path lookup selected the game-root file instead of the mod replacement.");
    std::wstring create_override_wide;
    Require(vcsml_module_path::ToWide(create_override, create_override_wide),
        "Could not convert absolute CreateFile override path.");
    std::wstring create_override_resolved;
    Require(vcsml_module_path::ResolveCreatePathW(root, translation,
        create_override_wide.c_str(), OPEN_EXISTING, create_override_resolved),
        "Wide CreateFile lookup did not select the absolute mod replacement.");
    std::wstring expected_create_override;
    Require(vcsml_module_path::ToWide(
        module_dir + "\\assets\\create-override.dat", expected_create_override),
        "Could not convert expected CreateFile override path.");
    Require(_wcsicmp(create_override_resolved.c_str(),
        expected_create_override.c_str()) == 0,
        "Wide CreateFile lookup selected the wrong absolute path.");
    Require(!vcsml_module_path::ResolveCreatePathA(root, translation,
        absolute_existing.c_str(), OPEN_EXISTING, resolved),
        "CreateFile lookup must fall back to a game-root-only file when the mod has no replacement.");

    DeleteFileA(create_override.c_str());
    DeleteFileA((module_dir + "\\assets\\create-override.dat").c_str());
    DeleteFileA(absolute_existing.c_str());
    DeleteFileA(absolute_override.c_str());

    Require(SetCurrentDirectoryA((root + "\\cwd").c_str()) != FALSE,
        "Could not switch to the game-root working subdirectory.");
    Require(vcsml_module_path::ResolveExistingA(root, translation,
        "cwd.ini", resolved),
        "Current-directory-relative module resource was not resolved.");
    Require(resolved == module_dir + "\\cwd\\cwd.ini",
        "Current-directory-relative resource resolved to an unexpected path.");
    Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not restore the game-root working directory.");

    std::wstring wide_resolved;
    Require(vcsml_module_path::ResolveExistingW(root, translation,
        L"settings.ini", wide_resolved),
        "Could not resolve an existing wide-character module-local file.");
    std::wstring expected_wide;
    Require(vcsml_module_path::ToWide(module_dir + "\\settings.ini", expected_wide),
        "Could not convert expected wide-character fixture path.");
    Require(_wcsicmp(wide_resolved.c_str(), expected_wide.c_str()) == 0,
        "Wide-character relative lookup did not prefer the mod resource.");

    DeleteFileA((module_dir + "\\settings.ini").c_str());
    Require(!vcsml_module_path::ResolveExistingA(root, translation,
        "settings.ini", resolved),
        "Relative lookup must leave the original game-root path as fallback when the mod copy is absent.");
    Require(GetFileAttributesA((root + "\\settings.ini").c_str()) != INVALID_FILE_ATTRIBUTES,
        "The original game-root fallback file was unexpectedly removed.");
    std::wstring wide_relative_fallback;
    Require(!vcsml_module_path::ResolveExistingW(root, translation,
        L"settings.ini", wide_relative_fallback),
        "Wide relative lookup must leave the original game-root path as fallback when the mod copy is absent.");
    Require(GetFileAttributesA((root + "\\settings.ini").c_str()) != INVALID_FILE_ATTRIBUTES,
        "The original game-root fallback file was unexpectedly removed.");
}
}

int main() {
    char temp_path[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0, "Could not obtain temporary directory.");

    char temp_name[MAX_PATH] = {};
    Require(GetTempFileNameA(temp_path, "vmp", 0, temp_name) != 0,
        "Could not create temporary directory name.");
    DeleteFileA(temp_name);
    const std::string root = temp_name;
    Require(MakeDirectory(root), "Could not create temporary root.");

    const DWORD old_required = GetCurrentDirectoryA(0, nullptr);
    Require(old_required != 0, "Could not obtain the original working directory.");
    std::vector<char> old_buffer(old_required);
    const DWORD old_length = GetCurrentDirectoryA(old_required, old_buffer.data());
    Require(old_length != 0 && old_length < old_required,
        "Could not save the original working directory.");
    const std::string old_directory(old_buffer.data(), old_length);

    const std::string mods = root + "\\mods";
    const std::string module_dir = mods + "\\sample";
    const std::string shared = mods + "\\shared";
    const std::string scripts = root + "\\scripts";
    const std::string plugins = root + "\\plugins";
    const std::string mss = root + "\\mss";
    const std::string cwd = root + "\\cwd";
    const std::string module_assets = module_dir + "\\assets";
    const std::string module_cwd = module_dir + "\\cwd";
    const std::string root_assets = root + "\\assets";

    auto cleanup = [&]() {
        SetCurrentDirectoryA(old_directory.c_str());
        DeleteFileA((module_dir + "\\settings.ini").c_str());
        DeleteFileA((root + "\\settings.ini").c_str());
        DeleteFileA((shared + "\\common.ini").c_str());
        DeleteFileA((module_assets + "\\absolute.ini").c_str());
        DeleteFileA((module_cwd + "\\cwd.ini").c_str());
        DeleteFileA((root_assets + "\\existing.ini").c_str());
        RemoveDirectoryA(module_assets.c_str());
        RemoveDirectoryA(module_cwd.c_str());
        RemoveDirectoryA(module_dir.c_str());
        RemoveDirectoryA(shared.c_str());
        RemoveDirectoryA(mods.c_str());
        RemoveDirectoryA(scripts.c_str());
        RemoveDirectoryA(plugins.c_str());
        RemoveDirectoryA(mss.c_str());
        RemoveDirectoryA(cwd.c_str());
        RemoveDirectoryA(root_assets.c_str());
        RemoveDirectoryA(root.c_str());
    };

    try {
        Require(MakeDirectory(mods) && MakeDirectory(module_dir) &&
            MakeDirectory(shared) && MakeDirectory(scripts) &&
            MakeDirectory(plugins) && MakeDirectory(mss) &&
            MakeDirectory(cwd) && MakeDirectory(module_assets) &&
            MakeDirectory(module_cwd) && MakeDirectory(root_assets),
            "Could not create path resolver fixture directories.");

        WriteFileContents(module_dir + "\\settings.ini", "module-local");
        WriteFileContents(shared + "\\common.ini", "shared-resource");
        WriteFileContents(module_assets + "\\absolute.ini", "module-absolute-fallback");
        WriteFileContents(module_cwd + "\\cwd.ini", "cwd-relative");

        Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
            "Could not set game-root working directory.");

        TestExtendedLengthPaths();
        TestLoaderNotificationPathMatching();
        TestLoaderNotificationDirectoryMatching();
        TestLongPathResolution(root);
        TestOrderedMainExecutableFallback(root);
        TestGameRootRelativeFallback(root);
        TestSpecialDirectories(root);
        TestRelativeResolution(root);

        cleanup();
        std::puts("VCS module path tests passed.");
        return 0;
    } catch (const std::exception& error) {
        cleanup();
        std::fprintf(stderr, "VCS module path tests failed: %s\n", error.what());
        return 1;
    }
}
