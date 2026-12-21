#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

// Keep DllMain free of file I/O. The worker installs this module's import
// redirects after LoadLibrary returns, so path-sensitive work belongs in the
// exported probe called by the bridge-aware sample after loading completes.
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) {
    return TRUE;
}

extern "C" __declspec(dllexport)
unsigned char __cdecl VCSML_BridgeDependencyProbe() {
    HANDLE file = CreateFileA("bridge_dependency_probe.txt",
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return 0;

    unsigned char probe_byte = 0;
    DWORD bytes_read = 0;
    const BOOL okay = ReadFile(file, &probe_byte, 1, &bytes_read, nullptr);
    CloseHandle(file);
    return okay && bytes_read == 1 ? probe_byte : 0;
}
