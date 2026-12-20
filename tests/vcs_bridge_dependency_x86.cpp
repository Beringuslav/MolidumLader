#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace {
unsigned char g_dependency_probe_byte = 0;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        HANDLE file = CreateFileA("bridge_dependency_probe.txt",
            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD read = 0;
            ReadFile(file, &g_dependency_probe_byte, 1, &read, nullptr);
            CloseHandle(file);
            if (read != 1) g_dependency_probe_byte = 0;
        }
    }
    return TRUE;
}

extern "C" __declspec(dllexport)
unsigned char __cdecl VCSML_BridgeDependencyProbe() {
    return g_dependency_probe_byte;
}
