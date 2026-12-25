#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

using DependencyProbe = unsigned char (__cdecl *)();

DWORD WINAPI ProbeLegacyDependency(LPVOID) {
    // Let LoadLibrary return to the worker so its DLL notifications and
    // import-path redirects are installed before the dependency does I/O.
    Sleep(150);
    HMODULE dependency = LoadLibraryA("bridge_dependency_x86.dll");
    if (!dependency) return 1;

    const auto probe = reinterpret_cast<DependencyProbe>(
        GetProcAddress(dependency, "VCSML_BridgeDependencyProbe"));
    const unsigned char result = probe ? probe() : 0;
    FreeLibrary(dependency);
    if (result != static_cast<unsigned char>('m')) return 2;

    HANDLE marker = CreateFileA("legacy_dependency_loaded.marker",
        GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker == INVALID_HANDLE_VALUE) return 3;
    DWORD written = 0;
    const BOOL okay = WriteFile(marker, &result, sizeof(result), &written, nullptr);
    CloseHandle(marker);
    return okay && written == sizeof(result) ? 0 : 4;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    const char* marker_name = nullptr;
    if (reason == DLL_PROCESS_ATTACH) {
        marker_name = "legacy_dllmain_attach.marker";
        HANDLE thread = CreateThread(nullptr, 0, &ProbeLegacyDependency,
            nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    } else if (reason == DLL_PROCESS_DETACH) {
        marker_name = "legacy_dllmain_detach.marker";
    }
    if (marker_name) {
        HANDLE marker = CreateFileA(marker_name, GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);
    }
    return TRUE;
}
