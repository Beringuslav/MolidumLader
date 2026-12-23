#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace {

void WriteMarkerA(const char* path) {
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}

void WriteMarkerDynamicallyA(const char* path) {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return;
    using CreateFileFn = HANDLE (WINAPI *)(
        LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    auto create_file = reinterpret_cast<CreateFileFn>(
        GetProcAddress(kernel32, "CreateFileA"));
    if (!create_file) return;
    HANDLE file = create_file(path, GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}

}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        WriteMarkerA("native_x64_dependency_dllmain.marker");
        WriteMarkerDynamicallyA("native_x64_dependency_dynamic_dllmain.marker");
    }
    return TRUE;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiNativeDependencyProbe(void) {
    WriteMarkerA("native_x64_dependency_runtime.marker");
    WriteMarkerDynamicallyA("native_x64_dependency_dynamic_runtime.marker");
    return TRUE;
}
