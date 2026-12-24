#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    const char* marker_name = nullptr;
    if (reason == DLL_PROCESS_ATTACH)
        marker_name = "legacy_dllmain_attach.marker";
    else if (reason == DLL_PROCESS_DETACH)
        marker_name = "legacy_dllmain_detach.marker";
    if (marker_name) {
        HANDLE marker = CreateFileA(marker_name, GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);
    }
    return TRUE;
}
