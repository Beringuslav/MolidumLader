#include <modloader/vcs_x64/overlay_texture_store.hpp>
#include <cassert>
#include <cstdint>
#include <vector>

using namespace modloader::vcs_x64::overlay;

int main() {
    OverlayTextureStore store;
    OverlayHandle overlay{};
    overlay.token = 100;
    overlay.generation = 4;
    OverlayHandle other_overlay{};
    other_overlay.token = 101;
    other_overlay.generation = 4;

    OverlayTextureStore::TextureHandle texture{};
    assert(store.Create(overlay, 900, 2, 4, 4, texture));
    assert(texture.token != 0 && texture.generation != 0 && texture.reserved == 0);
    assert(store.Size() == 1 && store.AllocatedBytes() == 64);

    std::uint8_t rgba[64]{};
    for (std::size_t i = 0; i < sizeof(rgba); ++i)
        rgba[i] = static_cast<std::uint8_t>(i);
    assert(!store.Write(overlay, texture, 1, rgba, 16));
    assert(!store.Write(other_overlay, texture, 0, rgba, 16));
    assert(!store.Write(overlay, texture, 0, rgba, 0));
    assert(store.Write(overlay, texture, 0, rgba, 32));
    assert(!store.Write(overlay, texture, 0, rgba, 16));
    assert(store.Write(overlay, texture, 32, rgba + 32, 32));
    assert(!store.Write(overlay, texture, 64, rgba, 1));
    assert(store.Resolve(nullptr, overlay, texture) == nullptr);
    assert(!store.Destroy(other_overlay, texture));
    assert(store.Destroy(overlay, texture));
    assert(store.Size() == 0 && store.AllocatedBytes() == 0);
    assert(!store.Destroy(overlay, texture));

    // An unfinished texture is not renderable and is removed with its overlay.
    OverlayTextureStore::TextureHandle unfinished{};
    assert(store.Create(overlay, 900, 2, 8, 8, unfinished));
    assert(store.Size() == 1 && store.AllocatedBytes() == 256);
    assert(store.RemoveOverlay(overlay) == 1);
    assert(store.Size() == 0 && store.AllocatedBytes() == 0);

    // Texture allocations are bounded independently of a plugin's requests.
    OverlayTextureStore::TextureHandle oversized{};
    assert(!store.Create(overlay, 900, 2, 2048, 2048, oversized));
    OverlayTextureStore::TextureHandle first{}, second{}, third{}, fourth{}, fifth{};
    assert(store.Create(overlay, 900, 2, 1024, 1024, first));
    assert(store.Create(overlay, 900, 2, 1024, 1024, second));
    assert(store.Create(overlay, 900, 2, 1024, 1024, third));
    assert(store.Create(overlay, 900, 2, 1024, 1024, fourth));
    assert(store.AllocatedBytes() == kMaxOverlayTextureStorageBytes);
    assert(!store.Create(overlay, 900, 2, 1, 1, fifth));
    assert(store.RemoveOwner(900, 2) == 4);
    assert(store.Size() == 0 && store.AllocatedBytes() == 0);

    // Stale generations and foreign owners cannot write into a reused slot.
    OverlayTextureStore::TextureHandle replacement{};
    assert(store.Create(overlay, 900, 2, 2, 2, replacement));
    assert(replacement.token != first.token);
    assert(!store.Write(overlay, first, 0, rgba, 16));
    assert(store.Write(overlay, replacement, 0, rgba, 16));
    assert(store.RemoveOwner(900, 2) == 1);
    assert(store.Size() == 0);
    store.CollectDeferredReleases();
    assert(store.AllocatedBytes() == 0);
    return 0;
}
