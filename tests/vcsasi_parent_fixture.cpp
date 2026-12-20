#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <cstdio>
#include <d3dcompiler.h>

extern "C" __declspec(dllimport)
BOOL WINAPI VcsasiWriteRuntimeMarker(void);

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentProbe(void) {
    return VcsasiWriteRuntimeMarker();
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicWinApiProbe(void) {
    using GetModuleHandleAFn = HMODULE (WINAPI*)(LPCSTR);
    using CreateFileAFn = HANDLE (WINAPI*)(
        LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    auto get_module_handle = reinterpret_cast<GetModuleHandleAFn>(
        GetProcAddress(kernel32, "GetModuleHandleA"));
    if (!get_module_handle || !get_module_handle("kernel32.dll"))
        return FALSE;

    auto create_file = reinterpret_cast<CreateFileAFn>(
        GetProcAddress(kernel32, "CreateFileA"));
    if (!create_file) return FALSE;

    HANDLE file = create_file("dynamic-runtime.marker", GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(file);
    return TRUE;
}


extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicWinApiWideProbe(void) {
    using CreateFileWFn = HANDLE (WINAPI*)(
        LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    auto create_file = reinterpret_cast<CreateFileWFn>(
        GetProcAddress(kernel32, "CreateFileW"));
    if (!create_file) return FALSE;

    HANDLE file = create_file(L"dynamic-runtime-wide.marker", GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(file);
    return TRUE;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtProbe(void) {
    using FopenFn = FILE* (__cdecl*)(const char*, const char*);
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    auto open_file = reinterpret_cast<FopenFn>(
        crt ? GetProcAddress(crt, "fopen") : nullptr);
    using FcloseFn = int (__cdecl*)(FILE*);
    auto close_file = reinterpret_cast<FcloseFn>(
        crt ? GetProcAddress(crt, "fclose") : nullptr);
    if (!open_file || !close_file) return FALSE;

    FILE* stream = open_file("dynamic-crt.marker", "wb");
    return stream && close_file(stream) == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtWideProbe(void) {
    using WfopenFn = FILE* (__cdecl*)(const wchar_t*, const wchar_t*);
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    auto open_file = reinterpret_cast<WfopenFn>(
        crt ? GetProcAddress(crt, "_wfopen") : nullptr);
    using FcloseFn = int (__cdecl*)(FILE*);
    auto close_file = reinterpret_cast<FcloseFn>(
        crt ? GetProcAddress(crt, "fclose") : nullptr);
    if (!open_file || !close_file) return FALSE;

    FILE* stream = open_file(L"dynamic-crt-wide.marker", L"wb");
    return stream && close_file(stream) == 0;
}


extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicD3DCompilerProbe(void) {
    HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
    if (!compiler) return FALSE;
    using CompileFn = HRESULT (WINAPI *)(
        LPCWSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR,
        UINT, UINT, ID3DBlob**, ID3DBlob**);
    auto compile = reinterpret_cast<CompileFn>(
        GetProcAddress(compiler, "D3DCompileFromFile"));
    if (!compile) {
        FreeLibrary(compiler);
        return FALSE;
    }

    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    const HRESULT result = compile(L"dynamic-shader.hlsl", nullptr, nullptr,
        "main", "ps_4_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
    if (errors) errors->Release();
    if (code) code->Release();
    FreeLibrary(compiler);
    return SUCCEEDED(result);
}
