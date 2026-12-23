#include <modloader/vcs_x64/d3d9_overlay_bootstrap.hpp>

#include <cassert>
#include <cstdint>

using namespace modloader::vcs_x64::d3d9;

namespace {

struct FakeD3D9 {
    void** vtable = nullptr;
    ULONG references = 1;
};

struct FakeDevice {
    void** vtable = nullptr;
    ULONG references = 1;
    LONG present_calls = 0;
    LONG reset_calls = 0;
};

alignas(4096) void* g_d3d9_vtable[OverlayBootstrap::kD3D9VtableEntries]{};
alignas(4096) void* g_device_vtable[OverlayBootstrap::kDeviceVtableEntries]{};
FakeD3D9 g_d3d9{};
FakeDevice g_device{};
HRESULT g_present_result = D3D_OK;
HRESULT g_reset_result = D3D_OK;
LONG g_render_calls = 0;

void WINAPI FakeUnused() {}

ULONG WINAPI FakeD3D9Release(IDirect3D9* self) {
    auto* object = reinterpret_cast<FakeD3D9*>(self);
    return --object->references;
}

ULONG WINAPI FakeDeviceRelease(IDirect3DDevice9* self) {
    auto* object = reinterpret_cast<FakeDevice*>(self);
    return --object->references;
}

HRESULT WINAPI FakeCreateDevice(
    IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD,
    D3DPRESENT_PARAMETERS*, IDirect3DDevice9** output) {
    if (!output) return D3DERR_INVALIDCALL;
    g_device.references = 1;
    *output = reinterpret_cast<IDirect3DDevice9*>(&g_device);
    return D3D_OK;
}

HRESULT WINAPI FakePresent(
    IDirect3DDevice9* self, const RECT*, const RECT*, HWND, const RGNDATA*) {
    auto* object = reinterpret_cast<FakeDevice*>(self);
    InterlockedIncrement(&object->present_calls);
    return g_present_result;
}

HRESULT WINAPI FakeReset(
    IDirect3DDevice9* self, D3DPRESENT_PARAMETERS*) {
    auto* object = reinterpret_cast<FakeDevice*>(self);
    InterlockedIncrement(&object->reset_calls);
    return g_reset_result;
}

void WINAPI RenderOverlay(IDirect3DDevice9* device) {
    assert(device == reinterpret_cast<IDirect3DDevice9*>(&g_device));
    InterlockedIncrement(&g_render_calls);
}

void InitializeFakeObjects() {
    for (std::size_t i = 0; i < OverlayBootstrap::kD3D9VtableEntries; ++i)
        g_d3d9_vtable[i] = reinterpret_cast<void*>(&FakeUnused);
    for (std::size_t i = 0; i < OverlayBootstrap::kDeviceVtableEntries; ++i)
        g_device_vtable[i] = reinterpret_cast<void*>(&FakeUnused);

    g_d3d9_vtable[2] = reinterpret_cast<void*>(&FakeD3D9Release);
    g_d3d9_vtable[16] = reinterpret_cast<void*>(&FakeCreateDevice);
    g_device_vtable[2] = reinterpret_cast<void*>(&FakeDeviceRelease);
    g_device_vtable[16] = reinterpret_cast<void*>(&FakeReset);
    g_device_vtable[17] = reinterpret_cast<void*>(&FakePresent);

    g_d3d9.vtable = g_d3d9_vtable;
    g_d3d9.references = 1;
    g_device.vtable = g_device_vtable;
    g_device.references = 1;
    g_device.present_calls = 0;
    g_device.reset_calls = 0;
    g_present_result = D3D_OK;
    g_reset_result = D3D_OK;
    g_render_calls = 0;
}

} // namespace

int main() {
    InitializeFakeObjects();

    OverlayBootstrap bootstrap;
    assert(bootstrap.Initialize(&RenderOverlay));
    auto* d3d9 = reinterpret_cast<IDirect3D9*>(&g_d3d9);
    assert(bootstrap.Attach(d3d9));
    assert(bootstrap.Attach(d3d9)); // attaching the same COM object is idempotent

    D3DPRESENT_PARAMETERS parameters{};
    IDirect3DDevice9* device = nullptr;
    assert(d3d9->CreateDevice(0, D3DDEVTYPE_HAL, nullptr, 0,
        &parameters, &device) == D3D_OK);
    assert(device == reinterpret_cast<IDirect3DDevice9*>(&g_device));
    assert(bootstrap.DeviceCount() == 1);

    DeviceSnapshot snapshot{};
    assert(bootstrap.GetDeviceSnapshot(device, snapshot));
    assert(snapshot.state == DeviceState::Ready);
    assert(snapshot.device_generation == 1);

    // Present draws the overlay before forwarding to the original device.
    assert(device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK);
    assert(g_render_calls == 1);
    assert(g_device.present_calls == 1);

    // DEVICELOST disables overlay dispatch but preserves the original Present.
    g_present_result = D3DERR_DEVICELOST;
    assert(device->Present(nullptr, nullptr, nullptr, nullptr) == D3DERR_DEVICELOST);
    assert(g_render_calls == 2);
    assert(g_device.present_calls == 2);
    assert(bootstrap.GetDeviceSnapshot(device, snapshot));
    assert(snapshot.state == DeviceState::Lost);

    g_present_result = D3D_OK;
    assert(device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK);
    assert(g_render_calls == 2); // lost devices are not rendered

    // A successful Reset advances the device generation and re-enables draws.
    g_reset_result = D3D_OK;
    assert(device->Reset(&parameters) == D3D_OK);
    assert(bootstrap.GetDeviceSnapshot(device, snapshot));
    assert(snapshot.state == DeviceState::Ready);
    assert(snapshot.device_generation == 2);
    assert(device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK);
    assert(g_render_calls == 3);

    // A failed Reset keeps the device unavailable until a later success.
    g_reset_result = D3DERR_DEVICELOST;
    assert(device->Reset(&parameters) == D3DERR_DEVICELOST);
    assert(bootstrap.GetDeviceSnapshot(device, snapshot));
    assert(snapshot.state == DeviceState::Lost);
    assert(snapshot.device_generation == 2);
    assert(device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK);
    assert(g_render_calls == 3);

    g_reset_result = D3D_OK;
    assert(device->Reset(&parameters) == D3D_OK);
    assert(bootstrap.GetDeviceSnapshot(device, snapshot));
    assert(snapshot.state == DeviceState::Ready);
    assert(snapshot.device_generation == 3);

    // Disabling the renderer leaves the game's Present path intact.
    bootstrap.DisableRendering();
    assert(device->Present(nullptr, nullptr, nullptr, nullptr) == D3D_OK);
    assert(g_render_calls == 3);
    assert(g_device.present_calls == 6);

    // Final COM releases retire the device registry entry and the D3D9 hook.
    assert(device->Release() == 0);
    assert(bootstrap.DeviceCount() == 0);
    assert(d3d9->Release() == 0);
    return 0;
}
