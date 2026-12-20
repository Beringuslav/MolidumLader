#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace {

void CreateMarker(const char* path) {
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
}

}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        CreateMarker("dllmain.marker");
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
