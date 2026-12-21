#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <cstdio>
#include <cerrno>
#include <d3dcompiler.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <cstring>
#include <cwchar>
#include <sys/stat.h>
#include <share.h>

extern "C" __declspec(dllimport)
BOOL WINAPI VcsasiWriteRuntimeMarker(void);

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentProbe(void) {
    return VcsasiWriteRuntimeMarker();
}

namespace {
HMODULE g_vcsasi_dllmain_dependency = nullptr;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;

    char dependency_path[MAX_PATH] = {};
    if (!GetEnvironmentVariableA(
            "VCSASI_PARENT_DLLMAIN_LOAD_PATH",
            dependency_path, MAX_PATH))
        return TRUE;

    char marker_path[MAX_PATH] = {};
    if (GetEnvironmentVariableA(
            "VCSASI_PARENT_DLLMAIN_MARKER_PATH",
            marker_path, MAX_PATH))
        SetEnvironmentVariableA("VCSASI_DLLMAIN_MARKER_PATH", marker_path);

    char dynamic_marker_path[MAX_PATH] = {};
    if (GetEnvironmentVariableA(
            "VCSASI_PARENT_DLLMAIN_DYNAMIC_PATH",
            dynamic_marker_path, MAX_PATH))
        SetEnvironmentVariableA("VCSASI_DLLMAIN_DYNAMIC_PATH", dynamic_marker_path);

    // Exercise a nested LoadLibrary while the parent is still inside DllMain.
    g_vcsasi_dllmain_dependency = LoadLibraryA(dependency_path);

    SetEnvironmentVariableA("VCSASI_DLLMAIN_MARKER_PATH", nullptr);
    SetEnvironmentVariableA("VCSASI_DLLMAIN_DYNAMIC_PATH", nullptr);
    return TRUE;
}

extern "C" __declspec(dllexport)
HMODULE WINAPI VcsasiParentGetDllMainDependency(void) {
    return g_vcsasi_dllmain_dependency;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentReleaseDllMainDependency(void) {
    if (!g_vcsasi_dllmain_dependency) return TRUE;
    HMODULE dependency = g_vcsasi_dllmain_dependency;
    g_vcsasi_dllmain_dependency = nullptr;
    return FreeLibrary(dependency);
}

extern "C" __declspec(dllexport)
HMODULE WINAPI VcsasiParentLoadDependencyDuringRuntime(LPCSTR path) {
    if (!path || !path[0]) return nullptr;
    return LoadLibraryA(path);
}

static char g_vcsasi_fixture_d3dx_path[MAX_PATH] = {};
static char g_vcsasi_fixture_bass_path[MAX_PATH] = {};
static char g_vcsasi_fixture_bass_music_path[MAX_PATH] = {};
static char g_vcsasi_fixture_bass_sample_path[MAX_PATH] = {};

extern "C" __declspec(dllexport)
LPCSTR WINAPI VcsasiFixtureGetD3DXPath(void) {
    return g_vcsasi_fixture_d3dx_path;
}

static wchar_t g_vcsasi_fixture_d3dx_wide_path[MAX_PATH] = {};

static HRESULT VcsasiFixtureRecordD3DXAnsiPath(LPCSTR path) {
    if (!path || !path[0]) return E_INVALIDARG;
    return strncpy_s(g_vcsasi_fixture_d3dx_path, path, _TRUNCATE) == 0
        ? S_OK : E_FAIL;
}

static HRESULT VcsasiFixtureRecordD3DXWidePath(LPCWSTR path) {
    if (!path || !path[0]) return E_INVALIDARG;
    return wcsncpy_s(g_vcsasi_fixture_d3dx_wide_path, path, _TRUNCATE) == 0
        ? S_OK : E_FAIL;
}

extern "C" __declspec(dllexport)
LPCSTR WINAPI VcsasiFixtureGetLastD3DXAnsiPath(void) {
    return g_vcsasi_fixture_d3dx_path;
}

extern "C" __declspec(dllexport)
LPCWSTR WINAPI VcsasiFixtureGetLastD3DXWidePath(void) {
    return g_vcsasi_fixture_d3dx_wide_path;
}

extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateTextureFromFileA(void*, LPCSTR path, void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateTextureFromFileW(void*, LPCWSTR path, void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCompileShaderFromFileA(
    LPCSTR path, const void*, void*, LPCSTR, LPCSTR, DWORD, void*, void*, void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCompileShaderFromFileW(
    LPCWSTR path, const void*, void*, LPCWSTR, LPCWSTR, DWORD, void*, void*, void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXAssembleShaderFromFileA(LPCSTR path, void*, DWORD, void*, void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXAssembleShaderFromFileW(LPCWSTR path, void*, DWORD, void*, void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateVolumeTextureFromFileA(void*, LPCSTR path, void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateVolumeTextureFromFileW(void*, LPCWSTR path, void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateCubeTextureFromFileA(void*, LPCSTR path, void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateCubeTextureFromFileW(void*, LPCWSTR path, void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXLoadMeshFromXA(
    LPCSTR path, DWORD, void*, void*, void*, void*, DWORD*, void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXLoadMeshFromXW(
    LPCWSTR path, DWORD, void*, void*, void*, void*, DWORD*, void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateEffectFromFileA(
    void*, LPCSTR path, const void*, void*, DWORD, void*, void*, void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXCreateEffectFromFileW(
    void*, LPCWSTR path, const void*, void*, DWORD, void*, void*, void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXSaveSurfaceToFileA(
    LPCSTR path, DWORD, void*, const void*, const void*) {
    return VcsasiFixtureRecordD3DXAnsiPath(path);
}
extern "C" __declspec(dllexport)
HRESULT WINAPI D3DXSaveSurfaceToFileW(
    LPCWSTR path, DWORD, void*, const void*, const void*) {
    return VcsasiFixtureRecordD3DXWidePath(path);
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicD3DXProbeAll(
    LPCSTR module_path, LPCSTR input_path, LPCWSTR input_path_wide,
    LPCSTR output_path, LPCWSTR output_path_wide,
    LPSTR observed_ansi, DWORD observed_ansi_chars,
    LPWSTR observed_wide, DWORD observed_wide_chars) {
    const DWORD required_chars = 8u * MAX_PATH;
    if (!module_path || !input_path || !input_path_wide ||
        !output_path || !output_path_wide || !observed_ansi ||
        observed_ansi_chars < required_chars || !observed_wide ||
        observed_wide_chars < required_chars)
        return 1;

    HMODULE d3dx = LoadLibraryA(module_path);
    if (!d3dx) return 2;
    using GetAnsiPathFn = LPCSTR (WINAPI *)(void);
    using GetWidePathFn = LPCWSTR (WINAPI *)(void);
    auto get_ansi_path = reinterpret_cast<GetAnsiPathFn>(
        GetProcAddress(d3dx, "VcsasiFixtureGetLastD3DXAnsiPath"));
    auto get_wide_path = reinterpret_cast<GetWidePathFn>(
        GetProcAddress(d3dx, "VcsasiFixtureGetLastD3DXWidePath"));
    if (!get_ansi_path || !get_wide_path) return 3;

    const char* ansi_symbols[] = {
        "D3DXCreateTextureFromFileA", "D3DXCompileShaderFromFileA",
        "D3DXAssembleShaderFromFileA", "D3DXCreateVolumeTextureFromFileA",
        "D3DXCreateCubeTextureFromFileA", "D3DXLoadMeshFromXA",
        "D3DXCreateEffectFromFileA", "D3DXSaveSurfaceToFileA"
    };
    for (DWORD i = 0; i < _countof(ansi_symbols); ++i) {
        FARPROC address = GetProcAddress(d3dx, ansi_symbols[i]);
        if (!address) return 10u + i;
        const LPCSTR path = i == 7 ? output_path : input_path;
        HRESULT result = E_FAIL;
        switch (i) {
        case 0: case 3: case 4: {
            using Fn = HRESULT (WINAPI *)(void*, LPCSTR, void*);
            result = reinterpret_cast<Fn>(address)(nullptr, path, nullptr);
            break;
        }
        case 1: {
            using Fn = HRESULT (WINAPI *)(LPCSTR, const void*, void*,
                LPCSTR, LPCSTR, DWORD, void*, void*, void*);
            result = reinterpret_cast<Fn>(address)(
                path, nullptr, nullptr, "main", "ps_2_0", 0, nullptr, nullptr, nullptr);
            break;
        }
        case 2: {
            using Fn = HRESULT (WINAPI *)(LPCSTR, void*, DWORD, void*, void*);
            result = reinterpret_cast<Fn>(address)(path, nullptr, 0, nullptr, nullptr);
            break;
        }
        case 5: {
            using Fn = HRESULT (WINAPI *)(LPCSTR, DWORD, void*, void*, void*,
                void*, DWORD*, void*);
            DWORD material_count = 0;
            result = reinterpret_cast<Fn>(address)(
                path, 0, nullptr, nullptr, nullptr, nullptr, &material_count, nullptr);
            break;
        }
        case 6: {
            using Fn = HRESULT (WINAPI *)(void*, LPCSTR, const void*, void*,
                DWORD, void*, void*, void*);
            result = reinterpret_cast<Fn>(address)(
                nullptr, path, nullptr, nullptr, 0, nullptr, nullptr, nullptr);
            break;
        }
        case 7: {
            using Fn = HRESULT (WINAPI *)(LPCSTR, DWORD, void*, const void*, const void*);
            result = reinterpret_cast<Fn>(address)(path, 0, nullptr, nullptr, nullptr);
            break;
        }
        }
        if (FAILED(result)) return 30u + i;
        const LPCSTR observed = get_ansi_path();
        if (!observed || strncpy_s(observed_ansi + i * MAX_PATH,
                MAX_PATH, observed, _TRUNCATE) != 0)
            return 50u + i;
    }

    const wchar_t* wide_symbols[] = {
        L"D3DXCreateTextureFromFileW", L"D3DXCompileShaderFromFileW",
        L"D3DXAssembleShaderFromFileW", L"D3DXCreateVolumeTextureFromFileW",
        L"D3DXCreateCubeTextureFromFileW", L"D3DXLoadMeshFromXW",
        L"D3DXCreateEffectFromFileW", L"D3DXSaveSurfaceToFileW"
    };
    for (DWORD i = 0; i < _countof(wide_symbols); ++i) {
        char symbol[64] = {};
        if (WideCharToMultiByte(CP_ACP, 0, wide_symbols[i], -1,
                symbol, static_cast<int>(sizeof(symbol)), nullptr, nullptr) == 0)
            return 70u + i;
        FARPROC address = GetProcAddress(d3dx, symbol);
        if (!address) return 80u + i;
        const LPCWSTR path = i == 7 ? output_path_wide : input_path_wide;
        HRESULT result = E_FAIL;
        switch (i) {
        case 0: case 3: case 4: {
            using Fn = HRESULT (WINAPI *)(void*, LPCWSTR, void*);
            result = reinterpret_cast<Fn>(address)(nullptr, path, nullptr);
            break;
        }
        case 1: {
            using Fn = HRESULT (WINAPI *)(LPCWSTR, const void*, void*,
                LPCWSTR, LPCWSTR, DWORD, void*, void*, void*);
            result = reinterpret_cast<Fn>(address)(
                path, nullptr, nullptr, L"main", L"ps_2_0", 0, nullptr, nullptr, nullptr);
            break;
        }
        case 2: {
            using Fn = HRESULT (WINAPI *)(LPCWSTR, void*, DWORD, void*, void*);
            result = reinterpret_cast<Fn>(address)(path, nullptr, 0, nullptr, nullptr);
            break;
        }
        case 5: {
            using Fn = HRESULT (WINAPI *)(LPCWSTR, DWORD, void*, void*, void*,
                void*, DWORD*, void*);
            DWORD material_count = 0;
            result = reinterpret_cast<Fn>(address)(
                path, 0, nullptr, nullptr, nullptr, nullptr, &material_count, nullptr);
            break;
        }
        case 6: {
            using Fn = HRESULT (WINAPI *)(void*, LPCWSTR, const void*, void*,
                DWORD, void*, void*, void*);
            result = reinterpret_cast<Fn>(address)(
                nullptr, path, nullptr, nullptr, 0, nullptr, nullptr, nullptr);
            break;
        }
        case 7: {
            using Fn = HRESULT (WINAPI *)(LPCWSTR, DWORD, void*, const void*, const void*);
            result = reinterpret_cast<Fn>(address)(path, 0, nullptr, nullptr, nullptr);
            break;
        }
        }
        if (FAILED(result)) return 100u + i;
        const LPCWSTR observed = get_wide_path();
        if (!observed || wcsncpy_s(observed_wide + i * MAX_PATH,
                MAX_PATH, observed, _TRUNCATE) != 0)
            return 120u + i;
    }

    FreeLibrary(d3dx);
    return 0;
}


extern "C" __declspec(dllexport)
DWORD WINAPI BASS_StreamCreateFile(
    BOOL memory, const void* file, ULONGLONG, ULONGLONG, DWORD) {
    if (memory || !file) return 0;
    const char* path = static_cast<const char*>(file);
    if (!path[0] || strncpy_s(g_vcsasi_fixture_bass_path, path, _TRUNCATE) != 0)
        return 0;
    return 1;
}

extern "C" __declspec(dllexport)
LPCSTR WINAPI VcsasiFixtureGetBassPath(void) {
    return g_vcsasi_fixture_bass_path;
}

extern "C" __declspec(dllexport)
DWORD WINAPI BASS_MusicLoad(
    BOOL memory, const void* file, ULONGLONG, DWORD, DWORD, DWORD) {
    if (memory || !file) return 0;
    const char* path = static_cast<const char*>(file);
    if (!path[0] || strncpy_s(g_vcsasi_fixture_bass_music_path,
            path, _TRUNCATE) != 0) return 0;
    return 1;
}

extern "C" __declspec(dllexport)
LPCSTR WINAPI VcsasiFixtureGetBassMusicPath(void) {
    return g_vcsasi_fixture_bass_music_path;
}

extern "C" __declspec(dllexport)
DWORD WINAPI BASS_SampleLoad(
    BOOL memory, const void* file, ULONGLONG, DWORD, DWORD, DWORD) {
    if (memory || !file) return 0;
    const char* path = static_cast<const char*>(file);
    if (!path[0] || strncpy_s(g_vcsasi_fixture_bass_sample_path,
            path, _TRUNCATE) != 0) return 0;
    return 1;
}

extern "C" __declspec(dllexport)
LPCSTR WINAPI VcsasiFixtureGetBassSamplePath(void) {
    return g_vcsasi_fixture_bass_sample_path;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicPrivateProfileReadProbe(
    LPCSTR profile_path, LPCWSTR profile_path_wide,
    LPCSTR profile_absolute_path, LPCWSTR profile_absolute_path_wide) {
    if (!profile_path || !profile_path_wide ||
        !profile_absolute_path || !profile_absolute_path_wide) return 1;
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return 2;

    using GetIntAFn = UINT (WINAPI *)(LPCSTR, LPCSTR, INT, LPCSTR);
    using GetIntWFn = UINT (WINAPI *)(LPCWSTR, LPCWSTR, INT, LPCWSTR);
    using GetSectionAFn = DWORD (WINAPI *)(LPCSTR, LPSTR, DWORD, LPCSTR);
    using GetSectionWFn = DWORD (WINAPI *)(LPCWSTR, LPWSTR, DWORD, LPCWSTR);
    using GetSectionNamesAFn = DWORD (WINAPI *)(LPSTR, DWORD, LPCSTR);
    using GetSectionNamesWFn = DWORD (WINAPI *)(LPWSTR, DWORD, LPCWSTR);

    auto get_int_a = reinterpret_cast<GetIntAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileIntA"));
    auto get_int_w = reinterpret_cast<GetIntWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileIntW"));
    auto get_section_a = reinterpret_cast<GetSectionAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionA"));
    auto get_section_w = reinterpret_cast<GetSectionWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionW"));
    auto get_section_names_a = reinterpret_cast<GetSectionNamesAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionNamesA"));
    auto get_section_names_w = reinterpret_cast<GetSectionNamesWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionNamesW"));
    if (!get_int_a || !get_int_w || !get_section_a || !get_section_w ||
        !get_section_names_a || !get_section_names_w)
        return 3;

    const UINT int_a_relative = get_int_a("Config", "Value", -1, profile_path);
    if (int_a_relative != 42) {
        const UINT int_a_absolute = get_int_a(
            "Config", "Value", -1, profile_absolute_path);
        return 0x10000u | ((int_a_relative & 0xFFu) << 8) |
            (int_a_absolute & 0xFFu);
    }
    const UINT int_w_relative = get_int_w(
        L"Config", L"Value", -1, profile_path_wide);
    if (int_w_relative != 42) {
        const UINT int_w_absolute = get_int_w(
            L"Config", L"Value", -1, profile_absolute_path_wide);
        return 0x20000u | ((int_w_relative & 0xFFu) << 8) |
            (int_w_absolute & 0xFFu);
    }

    char section_a[512] = {};
    wchar_t section_w[512] = {};
    const DWORD section_a_length = get_section_a(
        "Config", section_a, static_cast<DWORD>(sizeof(section_a)), profile_path);
    const DWORD section_w_length = get_section_w(
        L"Config", section_w,
        static_cast<DWORD>(sizeof(section_w) / sizeof(wchar_t)),
        profile_path_wide);
    bool section_a_has_value = false;
    bool section_a_has_other = false;
    for (const char* entry = section_a; *entry;
         entry += strlen(entry) + 1) {
        section_a_has_value = section_a_has_value ||
            strcmp(entry, "Value=42") == 0;
        section_a_has_other = section_a_has_other ||
            strcmp(entry, "Other=module") == 0;
    }
    bool section_w_has_value = false;
    bool section_w_has_other = false;
    for (const wchar_t* entry = section_w; *entry;
         entry += wcslen(entry) + 1) {
        section_w_has_value = section_w_has_value ||
            wcscmp(entry, L"Value=42") == 0;
        section_w_has_other = section_w_has_other ||
            wcscmp(entry, L"Other=module") == 0;
    }
    if (!section_a_length || !section_a_has_value || !section_a_has_other)
        return 12;
    if (!section_w_length || !section_w_has_value || !section_w_has_other)
        return 13;

    char section_names_a[256] = {};
    wchar_t section_names_w[256] = {};
    const DWORD names_a_length = get_section_names_a(
        section_names_a, static_cast<DWORD>(sizeof(section_names_a)), profile_path);
    const DWORD names_w_length = get_section_names_w(
        section_names_w,
        static_cast<DWORD>(sizeof(section_names_w) / sizeof(wchar_t)),
        profile_path_wide);
    if (!names_a_length || !strstr(section_names_a, "Config")) return 14;
    if (!names_w_length || !wcsstr(section_names_w, L"Config")) return 15;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicGetModuleFileNameProbe(
    LPSTR ansi_path, DWORD ansi_capacity,
    LPWSTR wide_path, DWORD wide_capacity) {
    if (!ansi_path || !ansi_capacity || !wide_path || !wide_capacity)
        return 1;
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return 2;
    using GetModuleFileNameAFn = DWORD (WINAPI *)(HMODULE, LPSTR, DWORD);
    using GetModuleFileNameWFn = DWORD (WINAPI *)(HMODULE, LPWSTR, DWORD);
    auto get_ansi = reinterpret_cast<GetModuleFileNameAFn>(
        GetProcAddress(kernel32, "GetModuleFileNameA"));
    auto get_wide = reinterpret_cast<GetModuleFileNameWFn>(
        GetProcAddress(kernel32, "GetModuleFileNameW"));
    if (!get_ansi || !get_wide) return 3;
    char ansi_buffer[MAX_PATH] = {};
    wchar_t wide_buffer[MAX_PATH] = {};
    const DWORD ansi_length = get_ansi(nullptr, ansi_buffer, MAX_PATH);
    const DWORD wide_length = get_wide(nullptr, wide_buffer, MAX_PATH);
    if (!ansi_length || ansi_length >= MAX_PATH ||
        !wide_length || wide_length >= MAX_PATH)
        return 4;
    if (strncpy_s(ansi_path, ansi_capacity, ansi_buffer, _TRUNCATE) != 0 ||
        wcsncpy_s(wide_path, wide_capacity, wide_buffer, _TRUNCATE) != 0)
        return 5;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicGraphicsAudioProbe(
    LPCSTR d3dx_module_path, LPCSTR bass_module_path, LPCSTR requested_path,
    LPSTR d3dx_observed, DWORD d3dx_capacity,
    LPSTR bass_stream_observed, DWORD bass_stream_capacity,
    LPSTR bass_music_observed, DWORD bass_music_capacity,
    LPSTR bass_sample_observed, DWORD bass_sample_capacity) {
    if (!d3dx_module_path || !bass_module_path || !requested_path ||
        !d3dx_observed || !d3dx_capacity ||
        !bass_stream_observed || !bass_stream_capacity ||
        !bass_music_observed || !bass_music_capacity ||
        !bass_sample_observed || !bass_sample_capacity)
        return 1;

    HMODULE d3dx = LoadLibraryA(d3dx_module_path);
    if (!d3dx) return 2;
    using D3DXCreateTextureFn = HRESULT (WINAPI *)(void*, LPCSTR, void*);
    using GetPathFn = LPCSTR (WINAPI *)(void);
    auto create_texture = reinterpret_cast<D3DXCreateTextureFn>(
        GetProcAddress(d3dx, "D3DXCreateTextureFromFileA"));
    auto get_d3dx_path = reinterpret_cast<GetPathFn>(
        GetProcAddress(d3dx, "VcsasiFixtureGetD3DXPath"));
    if (!create_texture || !get_d3dx_path) return 3;
    if (FAILED(create_texture(nullptr, requested_path, nullptr))) return 4;
    const LPCSTR d3dx_path = get_d3dx_path();
    if (!d3dx_path || strncpy_s(d3dx_observed, d3dx_capacity,
            d3dx_path, _TRUNCATE) != 0) return 5;

    HMODULE bass = LoadLibraryA(bass_module_path);
    if (!bass) return 6;
    using BassStreamCreateFileFn = DWORD (WINAPI *)(
        BOOL, const void*, ULONGLONG, ULONGLONG, DWORD);
    using BassMusicLoadFn = DWORD (WINAPI *)(
        BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
    using BassSampleLoadFn = DWORD (WINAPI *)(
        BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
    auto create_stream = reinterpret_cast<BassStreamCreateFileFn>(
        GetProcAddress(bass, "BASS_StreamCreateFile"));
    auto music_load = reinterpret_cast<BassMusicLoadFn>(
        GetProcAddress(bass, "BASS_MusicLoad"));
    auto sample_load = reinterpret_cast<BassSampleLoadFn>(
        GetProcAddress(bass, "BASS_SampleLoad"));
    auto get_bass_stream_path = reinterpret_cast<GetPathFn>(
        GetProcAddress(bass, "VcsasiFixtureGetBassPath"));
    auto get_bass_music_path = reinterpret_cast<GetPathFn>(
        GetProcAddress(bass, "VcsasiFixtureGetBassMusicPath"));
    auto get_bass_sample_path = reinterpret_cast<GetPathFn>(
        GetProcAddress(bass, "VcsasiFixtureGetBassSamplePath"));
    if (!create_stream || !music_load || !sample_load ||
        !get_bass_stream_path || !get_bass_music_path || !get_bass_sample_path)
        return 7;
    if (create_stream(FALSE, requested_path, 0, 0, 0) == 0) return 8;
    if (music_load(FALSE, requested_path, 0, 0, 0, 44100) == 0) return 9;
    if (sample_load(FALSE, requested_path, 0, 0, 1, 0) == 0) return 10;

    const LPCSTR stream_path = get_bass_stream_path();
    const LPCSTR music_path = get_bass_music_path();
    const LPCSTR sample_path = get_bass_sample_path();
    if (!stream_path || strncpy_s(bass_stream_observed, bass_stream_capacity,
            stream_path, _TRUNCATE) != 0) return 11;
    if (!music_path || strncpy_s(bass_music_observed, bass_music_capacity,
            music_path, _TRUNCATE) != 0) return 12;
    if (!sample_path || strncpy_s(bass_sample_observed, bass_sample_capacity,
            sample_path, _TRUNCATE) != 0) return 13;
    return 0;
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

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtOpenProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using OpenFn = int (__cdecl*)(const char*, int, ...);
    using CloseFn = int (__cdecl*)(int);
    auto open_file = reinterpret_cast<OpenFn>(
        crt ? GetProcAddress(crt, "_open") : nullptr);
    auto close_file = reinterpret_cast<CloseFn>(
        crt ? GetProcAddress(crt, "_close") : nullptr);
    if (!open_file || !close_file) return FALSE;
    const int fd = open_file("dynamic-crt-open.marker",
        _O_CREAT | _O_WRONLY | _O_TRUNC, _S_IREAD | _S_IWRITE);
    return fd >= 0 && close_file(fd) == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtWideOpenProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using OpenFn = int (__cdecl*)(const wchar_t*, int, ...);
    using CloseFn = int (__cdecl*)(int);
    auto open_file = reinterpret_cast<OpenFn>(
        crt ? GetProcAddress(crt, "_wopen") : nullptr);
    auto close_file = reinterpret_cast<CloseFn>(
        crt ? GetProcAddress(crt, "_close") : nullptr);
    if (!open_file || !close_file) return FALSE;
    const int fd = open_file(L"dynamic-crt-wide-open.marker",
        _O_CREAT | _O_WRONLY | _O_TRUNC, _S_IREAD | _S_IWRITE);
    return fd >= 0 && close_file(fd) == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtUnlinkProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using UnlinkFn = int (__cdecl*)(const char*);
    auto unlink_file = reinterpret_cast<UnlinkFn>(
        crt ? GetProcAddress(crt, "_unlink") : nullptr);
    return unlink_file && unlink_file("dynamic-crt-open.marker") == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtMkdirProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using MkdirFn = int (__cdecl*)(const char*);
    auto make_directory = reinterpret_cast<MkdirFn>(
        crt ? GetProcAddress(crt, "_mkdir") : nullptr);
    return make_directory && make_directory("dynamic-crt-dir") == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtRmdirProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using RmdirFn = int (__cdecl*)(const char*);
    auto remove_directory = reinterpret_cast<RmdirFn>(
        crt ? GetProcAddress(crt, "_rmdir") : nullptr);
    return remove_directory && remove_directory("dynamic-crt-dir") == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtSopenProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using OpenFn = int (__cdecl*)(const char*, int, int, ...);
    using CloseFn = int (__cdecl*)(int);
    auto open_file = reinterpret_cast<OpenFn>(
        crt ? GetProcAddress(crt, "_sopen") : nullptr);
    auto close_file = reinterpret_cast<CloseFn>(
        crt ? GetProcAddress(crt, "_close") : nullptr);
    if (!open_file || !close_file) return FALSE;
    const int fd = open_file("dynamic-crt-sopen.marker",
        _O_CREAT | _O_WRONLY | _O_TRUNC, _SH_DENYNO, _S_IREAD | _S_IWRITE);
    return fd >= 0 && close_file(fd) == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtWsopenProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using OpenFn = int (__cdecl*)(const wchar_t*, int, int, ...);
    using CloseFn = int (__cdecl*)(int);
    auto open_file = reinterpret_cast<OpenFn>(
        crt ? GetProcAddress(crt, "_wsopen") : nullptr);
    auto close_file = reinterpret_cast<CloseFn>(
        crt ? GetProcAddress(crt, "_close") : nullptr);
    if (!open_file || !close_file) return FALSE;
    const int fd = open_file(L"dynamic-crt-wsopen.marker",
        _O_CREAT | _O_WRONLY | _O_TRUNC, _SH_DENYNO, _S_IREAD | _S_IWRITE);
    return fd >= 0 && close_file(fd) == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtStatProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using StatFn = int (__cdecl*)(const char*, struct _stat64*);
    auto stat_file = reinterpret_cast<StatFn>(
        crt ? GetProcAddress(crt, "_stat64") : nullptr);
    struct _stat64 info = {};
    return stat_file && stat_file("dynamic-crt-wide-open.marker", &info) == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtWstatProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    using StatFn = int (__cdecl*)(const wchar_t*, struct _stat64*);
    auto stat_file = reinterpret_cast<StatFn>(
        crt ? GetProcAddress(crt, "_wstat64") : nullptr);
    struct _stat64 info = {};
    return stat_file && stat_file(L"dynamic-crt-wide-open.marker", &info) == 0;
}

static char g_dynamic_crt_findfirst_name[MAX_PATH] = {};

struct VcsasiWideFindData64 {
    unsigned int attrib;
    long long time_create;
    long long time_access;
    long long time_write;
    long long size;
    wchar_t name[MAX_PATH];
};

extern "C" __declspec(dllexport)
LPCSTR WINAPI VcsasiParentDynamicCrtFindFirstName(void) {
    return g_dynamic_crt_findfirst_name;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtFindFirstResult(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) crt = LoadLibraryA("ucrtbase.dll");
    if (!crt) crt = LoadLibraryA("msvcrt.dll");
    if (!crt) return 1;
    using FindFirstFn = intptr_t (__cdecl*)(const char*, __finddata64_t*);
    using FindCloseFn = int (__cdecl*)(intptr_t);
    auto find_first = reinterpret_cast<FindFirstFn>(GetProcAddress(crt, "_findfirst64"));
    auto find_close = reinterpret_cast<FindCloseFn>(GetProcAddress(crt, "_findclose"));
    if (!find_first) return 2;
    if (!find_close) return 3;
    __finddata64_t data = {};
    SetLastError(ERROR_SUCCESS);
    const intptr_t handle = find_first("dynamic-crt-enum-*.marker", &data);
    if (handle == static_cast<intptr_t>(-1)) return 100 + GetLastError();
    strncpy_s(g_dynamic_crt_findfirst_name, data.name, _TRUNCATE);
    const bool found = std::strcmp(data.name, "dynamic-crt-enum-module.marker") == 0;
    const int close_result = find_close(handle);
    if (close_result != 0) return 4;
    return found ? 0 : 5;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtFindFirstProbe(void) {
    return VcsasiParentDynamicCrtFindFirstResult() == 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtStat64I32Result(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return 1;
    using StatFn = int (__cdecl *)(const char*, struct _stat64i32*);
    auto stat_file = reinterpret_cast<StatFn>(
        GetProcAddress(crt, "_stat64i32"));
    if (!stat_file) return 2;
    struct _stat64i32 info = {};
    errno = 0;
    if (stat_file("dynamic-crt-enum-module.marker", &info) != 0)
        return 100u + static_cast<DWORD>(errno);
    if (info.st_size != static_cast<decltype(info.st_size)>(
            std::strlen("module-crt-enumeration-fixture")))
        return 3;
    return 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtStat64I32Probe(void) {
    return VcsasiParentDynamicCrtStat64I32Result() == 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentStaticCrtStatAliasProbe(void) {
    struct _stat info = {};
    return _stat("dynamic-crt-enum-module.marker", &info) == 0 &&
        info.st_size > 0;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtFindFirst64I32Probe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return FALSE;
    using FindFirstFn = intptr_t (__cdecl *)(const char*, struct _finddata64i32_t*);
    using FindCloseFn = int (__cdecl *)(intptr_t);
    auto find_first = reinterpret_cast<FindFirstFn>(
        GetProcAddress(crt, "_findfirst64i32"));
    auto find_close = reinterpret_cast<FindCloseFn>(
        GetProcAddress(crt, "_findclose"));
    if (!find_first || !find_close) return FALSE;
    struct _finddata64i32_t data = {};
    const intptr_t handle = find_first("dynamic-crt-enum-*.marker", &data);
    if (handle == static_cast<intptr_t>(-1)) return FALSE;
    const bool found =
        std::strcmp(data.name, "dynamic-crt-enum-module.marker") == 0;
    return find_close(handle) == 0 && found;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentStaticCrtFindFirst64I32Probe(void) {
    struct _finddata64i32_t data = {};
    const intptr_t handle =
        _findfirst64i32("dynamic-crt-enum-*.marker", &data);
    if (handle == static_cast<intptr_t>(-1)) return FALSE;
    const bool found =
        std::strcmp(data.name, "dynamic-crt-enum-module.marker") == 0;
    return _findclose(handle) == 0 && found;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtWFindFirst64I32Probe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return FALSE;
    using FindFirstFn =
        intptr_t (__cdecl *)(const wchar_t*, struct _wfinddata64i32_t*);
    using FindCloseFn = int (__cdecl *)(intptr_t);
    auto find_first = reinterpret_cast<FindFirstFn>(
        GetProcAddress(crt, "_wfindfirst64i32"));
    auto find_close = reinterpret_cast<FindCloseFn>(
        GetProcAddress(crt, "_findclose"));
    if (!find_first || !find_close) return FALSE;
    struct _wfinddata64i32_t data = {};
    const intptr_t handle =
        find_first(L"dynamic-crt-wide-enum-*.marker", &data);
    if (handle == static_cast<intptr_t>(-1)) return FALSE;
    const bool found =
        std::wcscmp(data.name, L"dynamic-crt-wide-enum-module.marker") == 0;
    return find_close(handle) == 0 && found;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentStaticCrtWFindFirst64I32Probe(void) {
    struct _wfinddata64i32_t data = {};
    const intptr_t handle =
        _wfindfirst64i32(L"dynamic-crt-wide-enum-*.marker", &data);
    if (handle == static_cast<intptr_t>(-1)) return FALSE;
    const bool found =
        std::wcscmp(data.name, L"dynamic-crt-wide-enum-module.marker") == 0;
    return _findclose(handle) == 0 && found;
}

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentDynamicCrtWFindFirstProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) crt = LoadLibraryA("ucrtbase.dll");
    if (!crt) crt = LoadLibraryA("msvcrt.dll");
    using FindFirstFn = intptr_t (__cdecl*)(const wchar_t*, void*);
    using FindCloseFn = int (__cdecl*)(intptr_t);
    auto find_first = reinterpret_cast<FindFirstFn>(
        crt ? GetProcAddress(crt, "_wfindfirst64") : nullptr);
    auto find_close = reinterpret_cast<FindCloseFn>(
        crt ? GetProcAddress(crt, "_findclose") : nullptr);
    if (!find_first || !find_close) return FALSE;
    VcsasiWideFindData64 data = {};
    const intptr_t handle = find_first(L"dynamic-crt-wide-enum-*.marker", &data);
    if (handle == static_cast<intptr_t>(-1)) return FALSE;
    const bool found = std::wcscmp(data.name, L"dynamic-crt-wide-enum-module.marker") == 0;
    return find_close(handle) == 0 && found;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicWinApiExtendedProbe(void) {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return 1;

    using CreateFileAFn = HANDLE (WINAPI*)(
        LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    using CopyFileAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, BOOL);
    using GetFileAttributesExAFn = BOOL (WINAPI*)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
    using FindFirstFileExAFn = HANDLE (WINAPI*)(
        LPCSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
    using MoveFileExAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, DWORD);
    using DeleteFileAFn = BOOL (WINAPI*)(LPCSTR);
    using WritePrivateProfileStringAFn = BOOL (WINAPI*)(
        LPCSTR, LPCSTR, LPCSTR, LPCSTR);
    using GetPrivateProfileStringAFn = DWORD (WINAPI*)(
        LPCSTR, LPCSTR, LPCSTR, LPSTR, DWORD, LPCSTR);
    using WritePrivateProfileSectionAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPCSTR);
    using WritePrivateProfileStructAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPVOID, UINT, LPCSTR);
    using GetPrivateProfileStructAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPVOID, UINT, LPCSTR);

    auto create_file = reinterpret_cast<CreateFileAFn>(
        GetProcAddress(kernel32, "CreateFileA"));
    auto copy_file = reinterpret_cast<CopyFileAFn>(
        GetProcAddress(kernel32, "CopyFileA"));
    auto get_attributes = reinterpret_cast<GetFileAttributesExAFn>(
        GetProcAddress(kernel32, "GetFileAttributesExA"));
    auto find_first = reinterpret_cast<FindFirstFileExAFn>(
        GetProcAddress(kernel32, "FindFirstFileExA"));
    auto move_file = reinterpret_cast<MoveFileExAFn>(
        GetProcAddress(kernel32, "MoveFileExA"));
    auto delete_file = reinterpret_cast<DeleteFileAFn>(
        GetProcAddress(kernel32, "DeleteFileA"));
    auto write_profile = reinterpret_cast<WritePrivateProfileStringAFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStringA"));
    auto read_profile = reinterpret_cast<GetPrivateProfileStringAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStringA"));
    auto write_profile_section = reinterpret_cast<WritePrivateProfileSectionAFn>(
        GetProcAddress(kernel32, "WritePrivateProfileSectionA"));
    auto write_profile_struct = reinterpret_cast<WritePrivateProfileStructAFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStructA"));
    auto read_profile_struct = reinterpret_cast<GetPrivateProfileStructAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStructA"));
    if (!create_file || !copy_file || !get_attributes || !find_first ||
        !move_file || !delete_file || !write_profile || !read_profile ||
        !write_profile_section || !write_profile_struct || !read_profile_struct)
        return 2;

    HANDLE source = create_file("dynamic-winapi-source.marker", GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (source == INVALID_HANDLE_VALUE) return 3;
    static const char payload[] = "dynamic-winapi";
    DWORD written = 0;
    const BOOL write_ok = WriteFile(source, payload,
        static_cast<DWORD>(sizeof(payload) - 1), &written, nullptr);
    CloseHandle(source);
    if (!write_ok || written != sizeof(payload) - 1) return 4;

    if (!copy_file("dynamic-winapi-source.marker",
            "dynamic-winapi-copy.marker", FALSE)) return 5;
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!get_attributes("dynamic-winapi-copy.marker",
            GetFileExInfoStandard, &attributes)) return 6;

    WIN32_FIND_DATAA find_data{};
    HANDLE search = find_first("dynamic-winapi-copy.marker",
        FindExInfoStandard, &find_data, FindExSearchNameMatch, nullptr, 0);
    if (search == INVALID_HANDLE_VALUE) return 7;
    const BOOL found = std::strcmp(find_data.cFileName,
        "dynamic-winapi-copy.marker") == 0;
    FindClose(search);
    if (!found) return 8;

    if (!move_file("dynamic-winapi-copy.marker",
            "dynamic-winapi-moved.marker", MOVEFILE_REPLACE_EXISTING)) return 9;
    if (!delete_file("dynamic-winapi-moved.marker")) return 10;

    if (!write_profile("dynamic", "key", "value", "dynamic-winapi.ini"))
        return 11;
    char value[32] = {};
    const DWORD length = read_profile("dynamic", "key", "", value,
        static_cast<DWORD>(sizeof(value)), "dynamic-winapi.ini");
    if (length != 5 || std::strcmp(value, "value") != 0) return 12;

    const char section_data[] = "key=value\0\0";
    if (!write_profile_section("dynamic", section_data, "dynamic-winapi-section.ini"))
        return 13;
    unsigned char struct_value[] = {0x13, 0x37, 0x42, 0x99};
    unsigned char struct_readback[sizeof(struct_value)] = {};
    if (!write_profile_struct("dynamic", "blob", struct_value,
            static_cast<UINT>(sizeof(struct_value)), "dynamic-winapi-struct.ini"))
        return 14;
    if (!read_profile_struct("dynamic", "blob", struct_readback,
            static_cast<UINT>(sizeof(struct_readback)), "dynamic-winapi-struct.ini") ||
        std::memcmp(struct_value, struct_readback, sizeof(struct_value)) != 0)
        return 15;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicWinApiWideExtendedProbe(void) {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return 101;

    using CreateFileWFn = HANDLE (WINAPI*)(
        LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    using CopyFileWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, BOOL);
    using GetFileAttributesExWFn = BOOL (WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
    using FindFirstFileExWFn = HANDLE (WINAPI*)(
        LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
    using MoveFileExWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
    using DeleteFileWFn = BOOL (WINAPI*)(LPCWSTR);
    using WritePrivateProfileStringWFn = BOOL (WINAPI*)(
        LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR);
    using GetPrivateProfileStringWFn = DWORD (WINAPI*)(
        LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, DWORD, LPCWSTR);
    using WritePrivateProfileSectionWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR);
    using WritePrivateProfileStructWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPVOID, UINT, LPCWSTR);
    using GetPrivateProfileStructWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPVOID, UINT, LPCWSTR);

    auto create_file = reinterpret_cast<CreateFileWFn>(
        GetProcAddress(kernel32, "CreateFileW"));
    auto copy_file = reinterpret_cast<CopyFileWFn>(
        GetProcAddress(kernel32, "CopyFileW"));
    auto get_attributes = reinterpret_cast<GetFileAttributesExWFn>(
        GetProcAddress(kernel32, "GetFileAttributesExW"));
    auto find_first = reinterpret_cast<FindFirstFileExWFn>(
        GetProcAddress(kernel32, "FindFirstFileExW"));
    auto move_file = reinterpret_cast<MoveFileExWFn>(
        GetProcAddress(kernel32, "MoveFileExW"));
    auto delete_file = reinterpret_cast<DeleteFileWFn>(
        GetProcAddress(kernel32, "DeleteFileW"));
    auto write_profile = reinterpret_cast<WritePrivateProfileStringWFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStringW"));
    auto read_profile = reinterpret_cast<GetPrivateProfileStringWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStringW"));
    auto write_profile_section = reinterpret_cast<WritePrivateProfileSectionWFn>(
        GetProcAddress(kernel32, "WritePrivateProfileSectionW"));
    auto write_profile_struct = reinterpret_cast<WritePrivateProfileStructWFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStructW"));
    auto read_profile_struct = reinterpret_cast<GetPrivateProfileStructWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStructW"));
    if (!create_file || !copy_file || !get_attributes || !find_first ||
        !move_file || !delete_file || !write_profile || !read_profile ||
        !write_profile_section || !write_profile_struct || !read_profile_struct)
        return 102;

    HANDLE source = create_file(L"dynamic-winapi-wide-source.marker", GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (source == INVALID_HANDLE_VALUE) return 103;
    static const char payload[] = "dynamic-winapi-wide";
    DWORD written = 0;
    const BOOL write_ok = WriteFile(source, payload,
        static_cast<DWORD>(sizeof(payload) - 1), &written, nullptr);
    CloseHandle(source);
    if (!write_ok || written != sizeof(payload) - 1) return 104;

    if (!copy_file(L"dynamic-winapi-wide-source.marker",
            L"dynamic-winapi-wide-copy.marker", FALSE)) return 105;
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!get_attributes(L"dynamic-winapi-wide-copy.marker",
            GetFileExInfoStandard, &attributes)) return 106;

    WIN32_FIND_DATAW find_data{};
    HANDLE search = find_first(L"dynamic-winapi-wide-copy.marker",
        FindExInfoStandard, &find_data, FindExSearchNameMatch, nullptr, 0);
    if (search == INVALID_HANDLE_VALUE) return 107;
    const BOOL found = std::wcscmp(find_data.cFileName,
        L"dynamic-winapi-wide-copy.marker") == 0;
    FindClose(search);
    if (!found) return 108;

    if (!move_file(L"dynamic-winapi-wide-copy.marker",
            L"dynamic-winapi-wide-moved.marker", MOVEFILE_REPLACE_EXISTING)) return 109;
    if (!delete_file(L"dynamic-winapi-wide-moved.marker")) return 110;

    if (!write_profile(L"dynamic", L"key", L"value", L"dynamic-winapi-wide.ini"))
        return 111;
    wchar_t value[32] = {};
    const DWORD length = read_profile(L"dynamic", L"key", L"", value,
        static_cast<DWORD>(sizeof(value) / sizeof(value[0])),
        L"dynamic-winapi-wide.ini");
    if (length != 5 || std::wcscmp(value, L"value") != 0) return 112;

    const wchar_t section_data[] = L"key=value\0\0";
    if (!write_profile_section(L"dynamic", section_data, L"dynamic-winapi-wide-section.ini"))
        return 113;
    unsigned char struct_value[] = {0x13, 0x37, 0x42, 0x99};
    unsigned char struct_readback[sizeof(struct_value)] = {};
    if (!write_profile_struct(L"dynamic", L"blob", struct_value,
            static_cast<UINT>(sizeof(struct_value)), L"dynamic-winapi-wide-struct.ini"))
        return 114;
    if (!read_profile_struct(L"dynamic", L"blob", struct_readback,
            static_cast<UINT>(sizeof(struct_readback)), L"dynamic-winapi-wide-struct.ini") ||
        std::memcmp(struct_value, struct_readback, sizeof(struct_value)) != 0)
        return 115;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicWinApiDirectoryProbe(
    LPCSTR existing_path, LPCSTR new_path,
    LPCSTR template_path, LPCSTR new_ex_path) {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return 1;
    using CreateDirectoryAFn = BOOL (WINAPI*)(LPCSTR, LPSECURITY_ATTRIBUTES);
    using CreateDirectoryExAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPSECURITY_ATTRIBUTES);
    auto create_directory = reinterpret_cast<CreateDirectoryAFn>(
        GetProcAddress(kernel32, "CreateDirectoryA"));
    auto create_directory_ex = reinterpret_cast<CreateDirectoryExAFn>(
        GetProcAddress(kernel32, "CreateDirectoryExA"));
    if (!create_directory || !create_directory_ex) return 2;
    SetLastError(ERROR_SUCCESS);
    if (create_directory(existing_path, nullptr) != FALSE ||
        GetLastError() != ERROR_ALREADY_EXISTS) return 3;
    if (create_directory(new_path, nullptr) == FALSE) return 4;
    if (create_directory_ex(template_path, new_ex_path, nullptr) == FALSE) return 5;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicWinApiWideDirectoryProbe(
    LPCWSTR existing_path, LPCWSTR new_path,
    LPCWSTR template_path, LPCWSTR new_ex_path) {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return 101;
    using CreateDirectoryWFn = BOOL (WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
    using CreateDirectoryExWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPSECURITY_ATTRIBUTES);
    auto create_directory = reinterpret_cast<CreateDirectoryWFn>(
        GetProcAddress(kernel32, "CreateDirectoryW"));
    auto create_directory_ex = reinterpret_cast<CreateDirectoryExWFn>(
        GetProcAddress(kernel32, "CreateDirectoryExW"));
    if (!create_directory || !create_directory_ex) return 102;
    SetLastError(ERROR_SUCCESS);
    if (create_directory(existing_path, nullptr) != FALSE ||
        GetLastError() != ERROR_ALREADY_EXISTS) return 103;
    if (create_directory(new_path, nullptr) == FALSE) return 104;
    if (create_directory_ex(template_path, new_ex_path, nullptr) == FALSE) return 105;
    return 0;
}

extern "C" __declspec(dllexport)
FARPROC WINAPI VcsasiParentDynamicResolve(HMODULE module, LPCSTR symbol) {
    return GetProcAddress(module, symbol);
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtStreamCreateProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return 1;

    using FopenSFn = int (__cdecl *)(FILE**, const char*, const char*);
    using FreopenFn = FILE* (__cdecl *)(const char*, const char*, FILE*);
    using FreopenSFn = int (__cdecl *)(FILE**, const char*, const char*, FILE*);
    using WfopenSFn = int (__cdecl *)(FILE**, const wchar_t*, const wchar_t*);
    using WfreopenFn = FILE* (__cdecl *)(const wchar_t*, const wchar_t*, FILE*);
    using WfreopenSFn = int (__cdecl *)(FILE**, const wchar_t*, const wchar_t*, FILE*);
    using FcloseFn = int (__cdecl *)(FILE*);

    auto fopen_s = reinterpret_cast<FopenSFn>(GetProcAddress(crt, "fopen_s"));
    auto freopen = reinterpret_cast<FreopenFn>(GetProcAddress(crt, "freopen"));
    auto freopen_s = reinterpret_cast<FreopenSFn>(GetProcAddress(crt, "freopen_s"));
    auto wfopen_s = reinterpret_cast<WfopenSFn>(GetProcAddress(crt, "_wfopen_s"));
    auto wfreopen = reinterpret_cast<WfreopenFn>(GetProcAddress(crt, "_wfreopen"));
    auto wfreopen_s = reinterpret_cast<WfreopenSFn>(GetProcAddress(crt, "_wfreopen_s"));
    auto fclose = reinterpret_cast<FcloseFn>(GetProcAddress(crt, "fclose"));
    if (!fopen_s || !freopen || !freopen_s || !wfopen_s ||
        !wfreopen || !wfreopen_s || !fclose)
        return 2;

    FILE* stream = nullptr;
    if (fopen_s(&stream, "dynamic-crt-fopen-s.marker", "wb") != 0 || !stream)
        return 3;
    if (fclose(stream) != 0) return 4;

    stream = nullptr;
    if (fopen_s(&stream, "dynamic-crt-freopen-initial.marker", "wb") != 0 || !stream)
        return 5;
    stream = freopen("dynamic-crt-freopen.marker", "wb", stream);
    if (!stream) return 6;
    if (fclose(stream) != 0) return 7;

    stream = nullptr;
    if (fopen_s(&stream, "dynamic-crt-freopen-s-initial.marker", "wb") != 0 || !stream)
        return 8;
    if (freopen_s(&stream, "dynamic-crt-freopen-s.marker", "wb", stream) != 0 || !stream)
        return 9;
    if (fclose(stream) != 0) return 10;

    stream = nullptr;
    if (wfopen_s(&stream, L"dynamic-crt-wfopen-s.marker", L"wb") != 0 || !stream)
        return 11;
    if (fclose(stream) != 0) return 12;

    stream = nullptr;
    if (fopen_s(&stream, "dynamic-crt-wfreopen-initial.marker", "wb") != 0 || !stream)
        return 13;
    stream = wfreopen(L"dynamic-crt-wfreopen.marker", L"wb", stream);
    if (!stream) return 14;
    if (fclose(stream) != 0) return 15;

    stream = nullptr;
    if (fopen_s(&stream, "dynamic-crt-wfreopen-s-initial.marker", "wb") != 0 || !stream)
        return 16;
    if (wfreopen_s(&stream, L"dynamic-crt-wfreopen-s.marker", L"wb", stream) != 0 || !stream)
        return 17;
    if (fclose(stream) != 0) return 18;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtAccessStatProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return 0x80000001u;

    DWORD checked = 0;
    using AccessFn = int (__cdecl *)(const char*, int);
    using WaccessFn = int (__cdecl *)(const wchar_t*, int);
    auto access_file = reinterpret_cast<AccessFn>(
        GetProcAddress(crt, "_access"));
    if (access_file) {
        if (access_file("dynamic-crt-enum-module.marker", 0) != 0)
            return 0x80000002u;
        ++checked;
    }
    auto waccess_file = reinterpret_cast<WaccessFn>(
        GetProcAddress(crt, "_waccess"));
    if (waccess_file) {
        if (waccess_file(L"dynamic-crt-wide-enum-module.marker", 0) != 0)
            return 0x80000003u;
        ++checked;
    }

    const char* ansi_stat_symbols[] = {
        "_stat", "_stat32", "_stat32i64", "_stat64i32", "_stat64", "_stati64"
    };
    const wchar_t* wide_stat_paths[] = {
        L"dynamic-crt-wide-enum-module.marker"
    };
    const char* ansi_path = "dynamic-crt-enum-module.marker";
    alignas(16) unsigned char stat_buffer[512] = {};
    for (const char* symbol : ansi_stat_symbols) {
        using StatFn = int (__cdecl *)(const char*, void*);
        auto stat_file = reinterpret_cast<StatFn>(GetProcAddress(crt, symbol));
        if (!stat_file) continue;
        std::memset(stat_buffer, 0, sizeof(stat_buffer));
        if (stat_file(ansi_path, stat_buffer) != 0)
            return 0x80000010u + checked;
        ++checked;
    }

    const char* wide_stat_symbols[] = {
        "_wstat", "_wstat32", "_wstat32i64", "_wstat64i32", "_wstat64", "_wstati64"
    };
    for (const char* symbol : wide_stat_symbols) {
        using WstatFn = int (__cdecl *)(const wchar_t*, void*);
        auto stat_file = reinterpret_cast<WstatFn>(GetProcAddress(crt, symbol));
        if (!stat_file) continue;
        std::memset(stat_buffer, 0, sizeof(stat_buffer));
        if (stat_file(wide_stat_paths[0], stat_buffer) != 0)
            return 0x80000020u + checked;
        ++checked;
    }
    return checked;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtWideMkdirProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return 1;
    using MkdirFn = int (__cdecl *)(const wchar_t*);
    auto make_directory = reinterpret_cast<MkdirFn>(
        GetProcAddress(crt, "_wmkdir"));
    if (!make_directory) return 2;
    return make_directory(L"dynamic-crt-wide-dir") == 0 ? 0 : 3;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtWideUnlinkRmdirProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return 1;
    using UnlinkFn = int (__cdecl *)(const wchar_t*);
    using RmdirFn = int (__cdecl *)(const wchar_t*);
    auto unlink_file = reinterpret_cast<UnlinkFn>(
        GetProcAddress(crt, "_wunlink"));
    auto remove_directory = reinterpret_cast<RmdirFn>(
        GetProcAddress(crt, "_wrmdir"));
    if (!unlink_file || !remove_directory) return 2;
    if (unlink_file(L"dynamic-crt-wide-dir\\wide.marker") != 0) return 3;
    if (remove_directory(L"dynamic-crt-wide-dir") != 0) return 4;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtRenameRemoveProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return 1;

    using RenameFn = int (__cdecl *)(const char*, const char*);
    using RemoveFn = int (__cdecl *)(const char*);
    using WrenameFn = int (__cdecl *)(const wchar_t*, const wchar_t*);
    using WremoveFn = int (__cdecl *)(const wchar_t*);
    auto rename_file = reinterpret_cast<RenameFn>(
        GetProcAddress(crt, "rename"));
    auto remove_file = reinterpret_cast<RemoveFn>(
        GetProcAddress(crt, "remove"));
    auto wrename_file = reinterpret_cast<WrenameFn>(
        GetProcAddress(crt, "_wrename"));
    auto wremove_file = reinterpret_cast<WremoveFn>(
        GetProcAddress(crt, "_wremove"));
    if (!rename_file || !remove_file || !wrename_file || !wremove_file)
        return 2;

    if (rename_file("dynamic-crt-rename-source.marker",
            "dynamic-crt-rename-dest.marker") != 0)
        return 3;
    if (remove_file("dynamic-crt-rename-dest.marker") != 0)
        return 4;
    if (wrename_file(L"dynamic-crt-wide-rename-source.marker",
            L"dynamic-crt-wide-rename-dest.marker") != 0)
        return 5;
    if (wremove_file(L"dynamic-crt-wide-rename-dest.marker") != 0)
        return 6;
    return 0;
}

extern "C" __declspec(dllexport)
DWORD WINAPI VcsasiParentDynamicCrtFindFirstVariantsProbe(void) {
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    if (!crt) crt = GetModuleHandleA("msvcrt.dll");
    if (!crt) return 0x80000001u;

    using FindFirstAFn = intptr_t (__cdecl *)(const char*, void*);
    using FindFirstWFn = intptr_t (__cdecl *)(const wchar_t*, void*);
    using FindCloseFn = int (__cdecl *)(intptr_t);
    auto find_close = reinterpret_cast<FindCloseFn>(
        GetProcAddress(crt, "_findclose"));
    if (!find_close) return 0x80000002u;

    const char* ansi_symbols[] = {
        "_findfirst", "_findfirst64", "_findfirsti64",
        "_findfirst32", "_findfirst32i64", "_findfirst64i32"
    };
    const char* wide_symbols[] = {
        "_wfindfirst", "_wfindfirst64", "_wfindfirsti64",
        "_wfindfirst32", "_wfindfirst32i64", "_wfindfirst64i32"
    };
    DWORD checked = 0;
    alignas(16) unsigned char find_data[1024] = {};

    for (const char* symbol : ansi_symbols) {
        auto find_first = reinterpret_cast<FindFirstAFn>(
            GetProcAddress(crt, symbol));
        if (!find_first) continue;
        std::memset(find_data, 0, sizeof(find_data));
        const intptr_t handle =
            find_first("dynamic-crt-enum-module.marker", find_data);
        if (handle == static_cast<intptr_t>(-1))
            return 0x80000010u + checked;
        if (find_close(handle) != 0)
            return 0x80000020u + checked;
        ++checked;
    }

    for (const char* symbol : wide_symbols) {
        auto find_first = reinterpret_cast<FindFirstWFn>(
            GetProcAddress(crt, symbol));
        if (!find_first) continue;
        std::memset(find_data, 0, sizeof(find_data));
        const intptr_t handle =
            find_first(L"dynamic-crt-wide-enum-module.marker", find_data);
        if (handle == static_cast<intptr_t>(-1))
            return 0x80000030u + checked;
        if (find_close(handle) != 0)
            return 0x80000040u + checked;
        ++checked;
    }
    return checked;
}
