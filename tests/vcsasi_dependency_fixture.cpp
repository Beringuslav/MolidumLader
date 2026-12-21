#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace {

void CreateMarker(const char* path) {
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
}

void CreateDynamicMarkerFromDllMain(void) {
    char path[MAX_PATH] = {};
    if (!GetEnvironmentVariableA(
            "VCSASI_DLLMAIN_DYNAMIC_PATH", path, MAX_PATH))
        return;

    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return;
    using CreateFileFn = HANDLE (WINAPI *)(
        LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    auto create_file = reinterpret_cast<CreateFileFn>(
        GetProcAddress(kernel32, "CreateFileA"));
    if (!create_file) return;

    HANDLE file = create_file(path, GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
}

}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        char marker_path[MAX_PATH] = {};
        if (GetEnvironmentVariableA(
                "VCSASI_DLLMAIN_MARKER_PATH", marker_path, MAX_PATH)) {
            CreateMarker(marker_path);
        } else {
            CreateMarker("dllmain.marker");
        }
        CreateDynamicMarkerFromDllMain();
    }
    return TRUE;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiWriteRuntimeMarker(void) {
    HANDLE file = CreateFileA("runtime.marker", GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(file);
    return TRUE;
}
