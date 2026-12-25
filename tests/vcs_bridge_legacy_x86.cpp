#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

using DependencyProbe = unsigned char (__cdecl *)();
using DynamicCreateFileA = HANDLE (WINAPI *)(LPCSTR, DWORD, DWORD,
    LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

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

    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    const auto dynamic_create_file = kernel32
        ? reinterpret_cast<DynamicCreateFileA>(
            GetProcAddress(kernel32, "CreateFileA"))
        : nullptr;
    if (!dynamic_create_file) return 3;
    HANDLE dynamic_probe = dynamic_create_file("bridge_dependency_probe.txt",
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dynamic_probe == INVALID_HANDLE_VALUE) return 4;
    unsigned char dynamic_result = 0;
    DWORD dynamic_bytes_read = 0;
    const BOOL dynamic_read_ok = ReadFile(dynamic_probe, &dynamic_result,
        sizeof(dynamic_result), &dynamic_bytes_read, nullptr);
    CloseHandle(dynamic_probe);
    if (!dynamic_read_ok || dynamic_bytes_read != 1 ||
        dynamic_result != static_cast<unsigned char>('m'))
        return 5;

    HANDLE marker = CreateFileA("legacy_dependency_loaded.marker",
        GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker == INVALID_HANDLE_VALUE) return 6;
    DWORD written = 0;
    const BOOL okay = WriteFile(marker, &result, sizeof(result), &written, nullptr);
    CloseHandle(marker);
    if (!okay || written != sizeof(result)) return 7;

    HANDLE dynamic_marker = CreateFileA("legacy_dynamic_path_loaded.marker",
        GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dynamic_marker == INVALID_HANDLE_VALUE) return 8;
    DWORD dynamic_written = 0;
    const BOOL dynamic_marker_ok = WriteFile(dynamic_marker, &dynamic_result,
        sizeof(dynamic_result), &dynamic_written, nullptr);
    CloseHandle(dynamic_marker);
    return dynamic_marker_ok && dynamic_written == sizeof(dynamic_result) ? 0 : 9;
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
