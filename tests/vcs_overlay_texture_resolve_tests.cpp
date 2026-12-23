#include <modloader/vcs_x64/overlay_texture_store.hpp>

#include <cassert>
#include <cstdint>
#include <cstring>

using namespace modloader::vcs_x64::overlay;

namespace {

struct FakeDevice;

struct FakeTexture {
    void** vtable = nullptr;
    ULONG references = 0;
    FakeDevice* owner = nullptr;
    UINT width = 0;
    UINT height = 0;
    INT pitch = 0;
    bool locked = false;
    bool fail_lock = false;
    std::uint8_t pixels[128]{};
};

struct FakeDevice {
    void** vtable = nullptr;
    ULONG references = 1;
    ULONG create_texture_calls = 0;
    bool fail_create = false;
    bool fail_lock = false;
    FakeTexture* texture = nullptr;
};

alignas(4096) void* g_device_vtables[3][119]{};
alignas(4096) void* g_texture_vtables[3][22]{};
FakeTexture g_textures[3]{};
FakeDevice g_devices[3]{};

void WINAPI FakeUnused() {}

ULONG WINAPI FakeDeviceAddRef(IDirect3DDevice9* self) {
    return ++reinterpret_cast<FakeDevice*>(self)->references;
}

ULONG WINAPI FakeDeviceRelease(IDirect3DDevice9* self) {
    return --reinterpret_cast<FakeDevice*>(self)->references;
}

ULONG WINAPI FakeTextureAddRef(IDirect3DTexture9* self) {
    return ++reinterpret_cast<FakeTexture*>(self)->references;
}

ULONG WINAPI FakeTextureRelease(IDirect3DTexture9* self) {
    return --reinterpret_cast<FakeTexture*>(self)->references;
}

HRESULT WINAPI FakeTextureGetDevice(
    IDirect3DTexture9* self, IDirect3DDevice9** output) {
    if (!output) return D3DERR_INVALIDCALL;
    auto* texture = reinterpret_cast<FakeTexture*>(self);
    if (!texture->owner) return D3DERR_INVALIDCALL;
    *output = reinterpret_cast<IDirect3DDevice9*>(texture->owner);
    FakeDeviceAddRef(*output);
    return D3D_OK;
}

HRESULT WINAPI FakeTextureLockRect(
    IDirect3DTexture9* self, UINT level, D3DLOCKED_RECT* locked,
    const RECT*, DWORD) {
    auto* texture = reinterpret_cast<FakeTexture*>(self);
    if (!locked || level != 0 || texture->locked || texture->fail_lock)
        return D3DERR_INVALIDCALL;
    texture->locked = true;
    locked->Pitch = texture->pitch;
    locked->pBits = texture->pixels;
    return D3D_OK;
}

HRESULT WINAPI FakeTextureUnlockRect(IDirect3DTexture9* self, UINT level) {
    auto* texture = reinterpret_cast<FakeTexture*>(self);
    if (level != 0 || !texture->locked) return D3DERR_INVALIDCALL;
    texture->locked = false;
    return D3D_OK;
}

HRESULT WINAPI FakeCreateTexture(
    IDirect3DDevice9* self, UINT width, UINT height, UINT levels,
    DWORD usage, D3DFORMAT format, D3DPOOL pool,
    IDirect3DTexture9** output, HANDLE*) {
    auto* device = reinterpret_cast<FakeDevice*>(self);
    if (!output || !device->texture || device->fail_create ||
        levels != 1 || usage != 0 || format != D3DFMT_A8R8G8B8 ||
        pool != D3DPOOL_MANAGED || width == 0 || height == 0 ||
        width * height * 4u > sizeof(device->texture->pixels))
        return D3DERR_INVALIDCALL;

    FakeTexture* texture = device->texture;
    texture->references = 1;
    texture->owner = device;
    texture->width = width;
    texture->height = height;
    texture->pitch = static_cast<INT>(width * 4u + 8u);
    texture->locked = false;
    texture->fail_lock = device->fail_lock;
    std::memset(texture->pixels, 0xCD, sizeof(texture->pixels));
    ++device->create_texture_calls;
    *output = reinterpret_cast<IDirect3DTexture9*>(texture);
    return D3D_OK;
}

void InitializeFakes() {
    for (std::size_t i = 0; i < 3; ++i) {
        for (std::size_t slot = 0; slot < 119; ++slot)
            g_device_vtables[i][slot] = reinterpret_cast<void*>(&FakeUnused);
        for (std::size_t slot = 0; slot < 22; ++slot)
            g_texture_vtables[i][slot] = reinterpret_cast<void*>(&FakeUnused);

        g_device_vtables[i][1] = reinterpret_cast<void*>(&FakeDeviceAddRef);
        g_device_vtables[i][2] = reinterpret_cast<void*>(&FakeDeviceRelease);
        g_device_vtables[i][23] = reinterpret_cast<void*>(&FakeCreateTexture);

        g_texture_vtables[i][1] = reinterpret_cast<void*>(&FakeTextureAddRef);
        g_texture_vtables[i][2] = reinterpret_cast<void*>(&FakeTextureRelease);
        g_texture_vtables[i][3] = reinterpret_cast<void*>(&FakeTextureGetDevice);
        g_texture_vtables[i][19] = reinterpret_cast<void*>(&FakeTextureLockRect);
        g_texture_vtables[i][20] = reinterpret_cast<void*>(&FakeTextureUnlockRect);

        g_textures[i].vtable = g_texture_vtables[i];
        g_devices[i].vtable = g_device_vtables[i];
        g_devices[i].texture = &g_textures[i];
    }
}

} // namespace

int main() {
    InitializeFakes();

    OverlayTextureStore store;
    OverlayHandle overlay{};
    overlay.token = 0xA100;
    overlay.generation = 7;

    OverlayTextureStore::TextureHandle handle{};
    assert(store.Create(overlay, 0xB200, 3, 2, 2, handle));

    const std::uint8_t rgba[16] = {
        0x11, 0x22, 0x33, 0x44,  0x55, 0x66, 0x77, 0x88,
        0x99, 0xAA, 0xBB, 0xCC,  0xDD, 0xEE, 0xF0, 0x12
    };
    assert(store.Write(overlay, handle, 0, rgba, sizeof(rgba)));

    auto* device1 = reinterpret_cast<IDirect3DDevice9*>(&g_devices[0]);
    auto* texture1 = store.Resolve(device1, overlay, handle);
    assert(texture1 == reinterpret_cast<IDirect3DTexture9*>(&g_textures[0]));
    assert(g_devices[0].create_texture_calls == 1);
    assert(g_textures[0].references == 2);

    const std::uint8_t expected_first_row[] = {
        0x33, 0x22, 0x11, 0x44, 0x77, 0x66, 0x55, 0x88
    };
    assert(std::memcmp(g_textures[0].pixels, expected_first_row,
        sizeof(expected_first_row)) == 0);
    const std::uint8_t expected_second_row[] = {
        0xBB, 0xAA, 0x99, 0xCC, 0xF0, 0xEE, 0xDD, 0x12
    };
    assert(std::memcmp(g_textures[0].pixels + g_textures[0].pitch,
        expected_second_row, sizeof(expected_second_row)) == 0);
    assert(g_textures[0].pixels[8] == 0xCD);
    texture1->Release();
    assert(g_textures[0].references == 1);

    // Re-resolving on the same device reuses the cached COM texture.
    auto* cached = store.Resolve(device1, overlay, handle);
    assert(cached == texture1);
    assert(g_devices[0].create_texture_calls == 1);
    cached->Release();
    assert(g_textures[0].references == 1);

    // A different device releases the old resource and recreates it from
    // the retained CPU RGBA copy.
    auto* device2 = reinterpret_cast<IDirect3DDevice9*>(&g_devices[1]);
    auto* texture2 = store.Resolve(device2, overlay, handle);
    assert(texture2 == reinterpret_cast<IDirect3DTexture9*>(&g_textures[1]));
    assert(g_devices[1].create_texture_calls == 1);
    assert(g_textures[0].references == 0);
    assert(g_textures[1].references == 2);
    assert(std::memcmp(g_textures[1].pixels, expected_first_row,
        sizeof(expected_first_row)) == 0);
    texture2->Release();
    assert(g_textures[1].references == 1);

    // A failed LockRect is not cached; a later render-thread retry succeeds.
    auto* device3 = reinterpret_cast<IDirect3DDevice9*>(&g_devices[2]);
    g_devices[2].fail_lock = true;
    assert(store.Resolve(device3, overlay, handle) == nullptr);
    assert(g_devices[2].create_texture_calls == 1);
    assert(g_textures[2].references == 0);
    g_devices[2].fail_lock = false;
    auto* texture3 = store.Resolve(device3, overlay, handle);
    assert(texture3 == reinterpret_cast<IDirect3DTexture9*>(&g_textures[2]));
    assert(g_devices[2].create_texture_calls == 2);
    assert(g_textures[2].references == 2);
    texture3->Release();
    assert(g_textures[2].references == 1);

    // Teardown defers COM release until the render-thread collection pass.
    assert(store.Destroy(overlay, handle));
    assert(store.Size() == 0);
    assert(g_textures[2].references == 1);
    store.CollectDeferredReleases();
    assert(g_textures[2].references == 0);
    assert(store.AllocatedBytes() == 0);
    return 0;
}
