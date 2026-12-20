#include <Windows.h>

namespace {

DWORD ReadFirstByte(LPCSTR path) {
    if (!path || !path[0]) return 0;
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 0;
    unsigned char value = 0;
    DWORD bytes_read = 0;
    const BOOL okay = ReadFile(file, &value, 1, &bytes_read, nullptr);
    CloseHandle(file);
    return okay && bytes_read == 1 ? value : 0;
}

} // namespace

extern "C" __declspec(dllexport) HRESULT WINAPI D3DXCreateTextureFromFileA(
    void* device, LPCSTR path, void* texture) {
    (void)device;
    (void)texture;
    return static_cast<HRESULT>(ReadFirstByte(path));
}

extern "C" __declspec(dllexport) HRESULT WINAPI D3DXCompileShaderFromFileA(
    LPCSTR path, const void* defines, void* include, LPCSTR entry,
    LPCSTR target, DWORD flags, void* shader, void* errors, void* constants) {
    (void)defines;
    (void)include;
    (void)entry;
    (void)target;
    (void)flags;
    (void)shader;
    (void)errors;
    (void)constants;
    return static_cast<HRESULT>(ReadFirstByte(path));
}

extern "C" __declspec(dllexport) DWORD WINAPI BASS_MusicLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD flags, DWORD frequency) {
    (void)offset;
    (void)length;
    (void)flags;
    (void)frequency;
    return memory ? 0 : ReadFirstByte(static_cast<LPCSTR>(file));
}

extern "C" __declspec(dllexport) DWORD WINAPI BASS_SampleLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD max, DWORD flags) {
    (void)offset;
    (void)length;
    (void)max;
    (void)flags;
    return memory ? 0 : ReadFirstByte(static_cast<LPCSTR>(file));
}

extern "C" __declspec(dllexport) DWORD WINAPI BASS_StreamCreateFile(
    BOOL memory, const void* file, ULONGLONG offset,
    ULONGLONG length, DWORD flags) {
    (void)offset;
    (void)length;
    (void)flags;
    return memory ? 0 : ReadFirstByte(static_cast<LPCSTR>(file));
}
