#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>
#include <MinHook.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>

namespace {
using Direct3DCreate9Fn = IDirect3D9* (WINAPI*)(UINT);
using CreateDeviceFn = HRESULT (STDMETHODCALLTYPE*)(
    IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD,
    D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
using PresentFn = HRESULT (STDMETHODCALLTYPE*)(
    IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);

Direct3DCreate9Fn g_original_direct3d_create9 = nullptr;
CreateDeviceFn g_original_create_device = nullptr;
PresentFn g_original_present = nullptr;
std::atomic<bool> g_create_device_hooked{false};
std::atomic<bool> g_present_hooked{false};
std::atomic<bool> g_logged_first_frame{false};

struct Vertex {
    float x, y, z, rhw;
    DWORD color;
};

void Log(const char* message) {
    HANDLE file = CreateFileA("VCS-TextTest.log", FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME now{};
    GetLocalTime(&now);
    char line[384]{};
    const int length = sprintf_s(line,
        "[%04u-%02u-%02u %02u:%02u:%02u] %s\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
        now.wSecond, message ? message : "");
    DWORD written = 0;
    WriteFile(file, line, static_cast<DWORD>(length), &written, nullptr);
    CloseHandle(file);
}

// Minimal 5x7 diagnostic font. This deliberately avoids Windows fonts and
// D3DX dependencies so the test plugin has no extra runtime requirements.
const std::uint8_t* Glyph(char c) {
    static constexpr std::uint8_t blank[7] = {0,0,0,0,0,0,0};
    static constexpr std::uint8_t V[7] = {17,17,17,17,10,10,4};
    static constexpr std::uint8_t C[7] = {14,17,16,16,16,17,14};
    static constexpr std::uint8_t S[7] = {15,16,16,14,1,1,30};
    static constexpr std::uint8_t T[7] = {31,4,4,4,4,4,4};
    static constexpr std::uint8_t E[7] = {31,16,16,30,16,16,31};
    static constexpr std::uint8_t X[7] = {17,10,4,4,4,10,17};
    switch (c) {
    case 'V': return V;
    case 'C': return C;
    case 'S': return S;
    case 'T': return T;
    case 'E': return E;
    case 'X': return X;
    default: return blank;
    }
}

void DrawDiagnosticText(IDirect3DDevice9* device) {
    if (!device) return;

    constexpr char text[] = "VCS TEXT TEST";
    constexpr float origin_x = 40.0f;
    constexpr float origin_y = 42.0f;
    constexpr float pixel = 4.0f;
    constexpr float advance = 24.0f;
    constexpr DWORD color = D3DCOLOR_ARGB(255, 80, 235, 190);

    // 13 characters, at most 5x7 pixels each, six vertices per lit pixel.
    std::array<Vertex, 13 * 5 * 7 * 6> vertices{};
    std::size_t count = 0;

    for (std::size_t character = 0; text[character] != '\0'; ++character) {
        const std::uint8_t* rows = Glyph(text[character]);
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 5; ++column) {
                if ((rows[row] & (1u << (4 - column))) == 0) continue;
                const float left = origin_x + static_cast<float>(character) * advance
                    + static_cast<float>(column) * pixel;
                const float top = origin_y + static_cast<float>(row) * pixel;
                const float right = left + pixel - 0.5f;
                const float bottom = top + pixel - 0.5f;
                const Vertex quad[6] = {
                    {left, top, 0.0f, 1.0f, color},
                    {right, top, 0.0f, 1.0f, color},
                    {left, bottom, 0.0f, 1.0f, color},
                    {left, bottom, 0.0f, 1.0f, color},
                    {right, top, 0.0f, 1.0f, color},
                    {right, bottom, 0.0f, 1.0f, color}
                };
                for (const Vertex& vertex : quad) vertices[count++] = vertex;
            }
        }
    }

    IDirect3DStateBlock9* state = nullptr;
    if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &state)) || !state) return;
    if (FAILED(state->Capture())) {
        state->Release();
        return;
    }

    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
    device->SetTexture(0, nullptr);
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST,
        static_cast<UINT>(count / 3), vertices.data(), sizeof(Vertex));

    state->Apply();
    state->Release();
}

HRESULT STDMETHODCALLTYPE PresentDetour(
    IDirect3DDevice9* device, const RECT* source, const RECT* destination,
    HWND override_window, const RGNDATA* dirty_region) {
    DrawDiagnosticText(device);
    if (!g_logged_first_frame.exchange(true))
        Log("Direct3D9 Present hook active; diagnostic text submitted.");
    return g_original_present(device, source, destination,
                              override_window, dirty_region);
}

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(
    IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND focus_window,
    DWORD behavior, D3DPRESENT_PARAMETERS* parameters,
    IDirect3DDevice9** output_device) {
    const HRESULT result = g_original_create_device(
        d3d, adapter, type, focus_window, behavior, parameters, output_device);
    if (SUCCEEDED(result) && output_device && *output_device &&
        !g_present_hooked.exchange(true)) {
        void* target = (*reinterpret_cast<void***>(*output_device))[17];
        if (MH_CreateHook(target, &PresentDetour,
                reinterpret_cast<void**>(&g_original_present)) == MH_OK &&
            MH_EnableHook(target) == MH_OK) {
            Log("IDirect3DDevice9::Present hook installed.");
        } else {
            g_present_hooked.store(false);
            Log("ERROR: could not install Present hook.");
        }
    }
    return result;
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdk_version) {
    IDirect3D9* d3d = g_original_direct3d_create9(sdk_version);
    if (d3d && !g_create_device_hooked.exchange(true)) {
        void* target = (*reinterpret_cast<void***>(d3d))[16];
        if (MH_CreateHook(target, &CreateDeviceDetour,
                reinterpret_cast<void**>(&g_original_create_device)) == MH_OK &&
            MH_EnableHook(target) == MH_OK) {
            Log("IDirect3D9::CreateDevice hook installed.");
        } else {
            g_create_device_hooked.store(false);
            Log("ERROR: could not install CreateDevice hook.");
        }
    }
    return d3d;
}

DWORD WINAPI InitializePlugin(void*) {
    Log("VCS-TextTest ASI loaded; initializing Direct3D9 diagnostic overlay.");
    const MH_STATUS init_status = MH_Initialize();
    if (init_status != MH_OK && init_status != MH_ERROR_ALREADY_INITIALIZED) {
        Log("ERROR: MinHook initialization failed.");
        return 1;
    }

    HMODULE d3d9 = GetModuleHandleA("d3d9.dll");
    if (!d3d9) d3d9 = LoadLibraryA("d3d9.dll");
    if (!d3d9) {
        Log("ERROR: d3d9.dll could not be loaded.");
        return 1;
    }

    auto target = reinterpret_cast<void*>(
        GetProcAddress(d3d9, "Direct3DCreate9"));
    if (!target || MH_CreateHook(target, &Direct3DCreate9Detour,
            reinterpret_cast<void**>(&g_original_direct3d_create9)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        Log("ERROR: Direct3DCreate9 hook installation failed.");
        return 1;
    }

    Log("Direct3DCreate9 hook installed; waiting for the game device.");
    return 0;
}
} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        HANDLE thread = CreateThread(nullptr, 0, InitializePlugin, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    }
    return TRUE;
}
