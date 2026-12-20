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

DWORD ReadFirstByteW(LPCWSTR path) {
    if (!path || !path[0]) return 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ,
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

namespace {

bool WriteMarkerA(LPCSTR path) {
    if (!path || !path[0]) return false;
    HMODULE kernel = GetModuleHandleA("kernel32.dll");
    using CreateFileFn = HANDLE (WINAPI *)(LPCSTR, DWORD, DWORD,
        LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    const auto create_file = kernel ? reinterpret_cast<CreateFileFn>(
        GetProcAddress(kernel, "CreateFileA")) : nullptr;
    if (!create_file) return false;
    HANDLE file = create_file(path, GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    static const char marker[] = "d3dx-save-a";
    DWORD written = 0;
    const BOOL okay = WriteFile(file, marker,
        static_cast<DWORD>(sizeof(marker) - 1), &written, nullptr);
    CloseHandle(file);
    return okay && written == sizeof(marker) - 1;
}

bool WriteMarkerW(LPCWSTR path) {
    if (!path || !path[0]) return false;
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    using CreateFileFn = HANDLE (WINAPI *)(LPCWSTR, DWORD, DWORD,
        LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    const auto create_file = kernel ? reinterpret_cast<CreateFileFn>(
        GetProcAddress(kernel, "CreateFileW")) : nullptr;
    if (!create_file) return false;
    HANDLE file = create_file(path, GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    static const wchar_t marker[] = L"d3dx-save-w";
    DWORD written = 0;
    const BOOL okay = WriteFile(file, marker,
        static_cast<DWORD>((sizeof(marker) / sizeof(marker[0]) - 1) * sizeof(wchar_t)),
        &written, nullptr);
    CloseHandle(file);
    return okay && written ==
        (sizeof(marker) / sizeof(marker[0]) - 1) * sizeof(wchar_t);
}

} // namespace

extern "C" __declspec(dllexport) HRESULT WINAPI D3DXSaveSurfaceToFileA(
    LPCSTR path, DWORD format, void* surface, const void* palette, const void* rect) {
    (void)format;
    (void)surface;
    (void)palette;
    (void)rect;
    return WriteMarkerA(path) ? S_OK : E_FAIL;
}

extern "C" __declspec(dllexport) HRESULT WINAPI D3DXSaveSurfaceToFileW(
    LPCWSTR path, DWORD format, void* surface, const void* palette, const void* rect) {
    (void)format;
    (void)surface;
    (void)palette;
    (void)rect;
    return WriteMarkerW(path) ? S_OK : E_FAIL;
}

extern "C" __declspec(dllexport) HRESULT WINAPI D3DCompileFromFile(
    LPCWSTR path, const void* defines, void* include, LPCSTR entry_point,
    LPCSTR target, UINT flags1, UINT flags2, void* code, void* errors) {
    (void)defines;
    (void)include;
    (void)entry_point;
    (void)target;
    (void)flags1;
    (void)flags2;
    (void)code;
    (void)errors;
    return static_cast<HRESULT>(ReadFirstByteW(path));
}

extern "C" __declspec(dllexport) HRESULT WINAPI D3DReadFileToBlob(
    LPCWSTR path, void* blob) {
    (void)blob;
    return static_cast<HRESULT>(ReadFirstByteW(path));
}

extern "C" __declspec(dllexport) HRESULT WINAPI D3DWriteBlobToFile(
    void* blob, LPCWSTR path, BOOL overwrite) {
    (void)blob;
    (void)overwrite;
    return WriteMarkerW(path) ? S_OK : E_FAIL;
}

extern "C" __declspec(dllexport) HRESULT WINAPI D3DXLoadMeshFromXA(
    LPCSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh) {
    (void)options;
    (void)device;
    (void)adjacency;
    (void)materials;
    (void)effect_instances;
    (void)material_count;
    (void)mesh;
    return static_cast<HRESULT>(ReadFirstByte(path));
}

extern "C" __declspec(dllexport) HRESULT WINAPI D3DXLoadMeshFromXW(
    LPCWSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh) {
    (void)options;
    (void)device;
    (void)adjacency;
    (void)materials;
    (void)effect_instances;
    (void)material_count;
    (void)mesh;
    return static_cast<HRESULT>(ReadFirstByteW(path));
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
