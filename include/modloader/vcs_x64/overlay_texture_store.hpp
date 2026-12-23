#pragma once

#if !defined(_WIN64)
#error The VCS overlay texture store is host-side and requires a 64-bit Windows process.
#endif

#include <Windows.h>
#include <d3d9.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <modloader/vcs_bridge/overlay_draw_list.hpp>
#include <modloader/vcs_x64/overlay_runtime.hpp>

namespace modloader { namespace vcs_x64 { namespace overlay {

constexpr std::size_t kMaxOverlayTextures = 256;
constexpr std::uint32_t kMaxOverlayTextureDimension = 2048;
constexpr std::uint32_t kMaxOverlayTextureBytes = 4u * 1024u * 1024u;
constexpr std::uint64_t kMaxOverlayTextureStorageBytes = 16ull * 1024ull * 1024ull;

class OverlayTextureStore {
public:
    using TextureHandle = vcsml_bridge::overlay::DrawTextureHandle;

    OverlayTextureStore() = default;
    OverlayTextureStore(const OverlayTextureStore&) = delete;
    OverlayTextureStore& operator=(const OverlayTextureStore&) = delete;

    ~OverlayTextureStore() {
        for (Slot& slot : slots_) {
            if (slot.texture) slot.texture->Release();
            slot.texture = nullptr;
        }
    }

    // Called by the D3D9 render thread. RPC teardown marks resources as
    // retiring; their COM Release is deferred until this render-thread pass.
    void CollectDeferredReleases() {
        IDirect3DTexture9* pending[kMaxOverlayTextures]{};
        Slot* pending_slots[kMaxOverlayTextures]{};
        std::size_t pending_count = 0;
        AcquireSRWLockExclusive(&lock_);
        for (Slot& slot : slots_) {
            if (!slot.retiring) continue;
            pending[pending_count] = slot.texture;
            pending_slots[pending_count] = &slot;
            slot.texture = nullptr;
            ++pending_count;
        }
        ReleaseSRWLockExclusive(&lock_);

        for (std::size_t i = 0; i < pending_count; ++i) {
            if (pending[i]) pending[i]->Release();
        }

        AcquireSRWLockExclusive(&lock_);
        for (std::size_t i = 0; i < pending_count; ++i) {
            Slot* slot = pending_slots[i];
            if (deferred_bytes_ >= slot->byte_size)
                deferred_bytes_ -= slot->byte_size;
            ResetSlot(*slot);
        }
        ReleaseSRWLockExclusive(&lock_);
    }

    bool Create(const OverlayHandle& overlay, std::uint64_t owner_id,
                std::uint32_t owner_generation, std::uint32_t width,
                std::uint32_t height, TextureHandle& output) {
        output = {};
        if (!overlay.IsValid() || owner_id == 0 || owner_generation == 0 ||
            width == 0 || height == 0 ||
            width > kMaxOverlayTextureDimension ||
            height > kMaxOverlayTextureDimension)
            return false;
        const std::uint64_t byte_count =
            static_cast<std::uint64_t>(width) * height * 4u;
        if (byte_count == 0 || byte_count > kMaxOverlayTextureBytes)
            return false;

        AcquireSRWLockExclusive(&lock_);
        if (allocated_bytes_ + deferred_bytes_ + byte_count >
            kMaxOverlayTextureStorageBytes) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        Slot* selected = nullptr;
        for (Slot& slot : slots_) {
            if (!slot.occupied && !slot.retiring) {
                selected = &slot;
                break;
            }
        }
        if (!selected) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        try {
            selected->rgba.resize(static_cast<std::size_t>(byte_count));
        } catch (...) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        const LONG64 token = InterlockedIncrement64(&next_token_);
        if (token <= 0) {
            std::vector<std::uint8_t>().swap(selected->rgba);
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        std::uint32_t generation = selected->generation + 1u;
        if (generation == 0) generation = 1u;
        selected->generation = generation;
        selected->token = static_cast<std::uint64_t>(token);
        selected->overlay = overlay;
        selected->owner_id = owner_id;
        selected->owner_generation = owner_generation;
        selected->width = width;
        selected->height = height;
        selected->byte_size = static_cast<std::uint32_t>(byte_count);
        selected->written_bytes = 0;
        selected->occupied = true;
        selected->ready = false;
        selected->retiring = false;
        selected->texture = nullptr;
        allocated_bytes_ += byte_count;

        output.token = selected->token;
        output.generation = selected->generation;
        output.reserved = 0;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    // Uploads must be contiguous and ordered. A texture is renderable only
    // after its complete RGBA8 byte range has been received.
    bool Write(const OverlayHandle& overlay, const TextureHandle& handle,
               std::uint32_t offset, const void* data, std::uint32_t size) {
        if (!overlay.IsValid() || !handle.token || !handle.generation ||
            handle.reserved != 0 || !data || size == 0 ||
            size > vcsml_bridge::overlay::kMaxTextureChunkBytes)
            return false;
        AcquireSRWLockExclusive(&lock_);
        Slot* slot = FindSlot(overlay, handle);
        if (!slot || slot->ready || offset != slot->written_bytes ||
            offset > slot->byte_size || size > slot->byte_size - offset) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        std::memcpy(slot->rgba.data() + offset, data, size);
        slot->written_bytes += size;
        slot->ready = slot->written_bytes == slot->byte_size;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool Destroy(const OverlayHandle& overlay, const TextureHandle& handle) {
        if (!overlay.IsValid() || !handle.token || !handle.generation ||
            handle.reserved != 0)
            return false;
        AcquireSRWLockExclusive(&lock_);
        Slot* slot = FindSlot(overlay, handle);
        if (!slot) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        RetireSlot(*slot);
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    std::size_t RemoveOverlay(const OverlayHandle& overlay) {
        if (!overlay.IsValid()) return 0;
        AcquireSRWLockExclusive(&lock_);
        std::size_t removed = 0;
        for (Slot& slot : slots_) {
            if (slot.occupied && SameOverlay(slot.overlay, overlay)) {
                RetireSlot(slot);
                ++removed;
            }
        }
        ReleaseSRWLockExclusive(&lock_);
        return removed;
    }

    std::size_t RemoveOwner(std::uint64_t owner_id,
                            std::uint32_t owner_generation) {
        if (owner_id == 0 || owner_generation == 0) return 0;
        AcquireSRWLockExclusive(&lock_);
        std::size_t removed = 0;
        for (Slot& slot : slots_) {
            if (slot.occupied && slot.owner_id == owner_id &&
                slot.owner_generation == owner_generation) {
                RetireSlot(slot);
                ++removed;
            }
        }
        ReleaseSRWLockExclusive(&lock_);
        return removed;
    }

    // Returns an AddRef'd texture. The renderer must Release it after drawing.
    IDirect3DTexture9* Resolve(IDirect3DDevice9* device,
                               const OverlayHandle& overlay,
                               const TextureHandle& handle) {
        if (!device || !overlay.IsValid() || !handle.token ||
            !handle.generation || handle.reserved != 0)
            return nullptr;
        AcquireSRWLockExclusive(&lock_);
        Slot* slot = FindSlot(overlay, handle);
        if (!slot || !slot->ready) {
            ReleaseSRWLockExclusive(&lock_);
            return nullptr;
        }

        if (slot->texture) {
            IDirect3DDevice9* texture_device = nullptr;
            const HRESULT get_device = slot->texture->GetDevice(&texture_device);
            const bool same_device = SUCCEEDED(get_device) &&
                texture_device == device;
            if (texture_device) texture_device->Release();
            if (same_device) {
                slot->texture->AddRef();
                IDirect3DTexture9* result = slot->texture;
                ReleaseSRWLockExclusive(&lock_);
                return result;
            }
            // Resolve runs on the render thread, so releasing an obsolete
            // device resource here respects D3D9 thread affinity.
            slot->texture->Release();
            slot->texture = nullptr;
        }

        IDirect3DTexture9* texture = nullptr;
        HRESULT result = device->CreateTexture(slot->width, slot->height, 1,
            0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr);
        if (FAILED(result) || !texture) {
            if (texture) texture->Release();
            ReleaseSRWLockExclusive(&lock_);
            return nullptr;
        }

        D3DLOCKED_RECT locked{};
        result = texture->LockRect(0, &locked, nullptr, 0);
        if (FAILED(result) || !locked.pBits ||
            locked.Pitch < static_cast<INT>(slot->width * 4u)) {
            if (SUCCEEDED(result)) texture->UnlockRect(0);
            texture->Release();
            ReleaseSRWLockExclusive(&lock_);
            return nullptr;
        }

        const std::uint8_t* source = slot->rgba.data();
        auto* destination = static_cast<std::uint8_t*>(locked.pBits);
        for (std::uint32_t y = 0; y < slot->height; ++y) {
            const std::uint8_t* source_row =
                source + static_cast<std::size_t>(y) * slot->width * 4u;
            std::uint8_t* destination_row =
                destination + static_cast<std::size_t>(y) * locked.Pitch;
            for (std::uint32_t x = 0; x < slot->width; ++x) {
                const std::size_t pixel = static_cast<std::size_t>(x) * 4u;
                destination_row[pixel + 0] = source_row[pixel + 2];
                destination_row[pixel + 1] = source_row[pixel + 1];
                destination_row[pixel + 2] = source_row[pixel + 0];
                destination_row[pixel + 3] = source_row[pixel + 3];
            }
        }
        result = texture->UnlockRect(0);
        if (FAILED(result)) {
            texture->Release();
            ReleaseSRWLockExclusive(&lock_);
            return nullptr;
        }

        slot->texture = texture;
        slot->texture->AddRef();
        IDirect3DTexture9* output = slot->texture;
        ReleaseSRWLockExclusive(&lock_);
        return output;
    }

    std::uint64_t AllocatedBytes() const {
        AcquireSRWLockShared(&lock_);
        const std::uint64_t result = allocated_bytes_ + deferred_bytes_;
        ReleaseSRWLockShared(&lock_);
        return result;
    }

    std::size_t Size() const {
        AcquireSRWLockShared(&lock_);
        std::size_t count = 0;
        for (const Slot& slot : slots_) if (slot.occupied) ++count;
        ReleaseSRWLockShared(&lock_);
        return count;
    }

private:
    struct Slot {
        OverlayHandle overlay{};
        std::uint64_t owner_id = 0;
        std::uint32_t owner_generation = 0;
        std::uint64_t token = 0;
        std::uint32_t generation = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t byte_size = 0;
        std::uint32_t written_bytes = 0;
        bool occupied = false;
        bool ready = false;
        bool retiring = false;
        std::vector<std::uint8_t> rgba;
        IDirect3DTexture9* texture = nullptr;
    };

    static bool SameOverlay(const OverlayHandle& left,
                            const OverlayHandle& right) {
        return left.token == right.token &&
            left.generation == right.generation;
    }

    Slot* FindSlot(const OverlayHandle& overlay,
                   const TextureHandle& handle) {
        for (Slot& slot : slots_) {
            if (slot.occupied && slot.token == handle.token &&
                slot.generation == handle.generation &&
                SameOverlay(slot.overlay, overlay))
                return &slot;
        }
        return nullptr;
    }

    void RetireSlot(Slot& slot) {
        if (slot.occupied && allocated_bytes_ >= slot.byte_size)
            allocated_bytes_ -= slot.byte_size;
        std::vector<std::uint8_t>().swap(slot.rgba);
        if (slot.texture) {
            deferred_bytes_ += slot.byte_size;
            slot.overlay = {};
            slot.owner_id = 0;
            slot.owner_generation = 0;
            slot.token = 0;
            slot.width = 0;
            slot.height = 0;
            slot.written_bytes = 0;
            slot.occupied = false;
            slot.ready = false;
            slot.retiring = true;
            return;
        }
        ResetSlot(slot);
    }

    void ResetSlot(Slot& slot) {
        std::uint32_t next_generation = slot.generation + 1u;
        if (next_generation == 0) next_generation = 1u;
        slot = Slot{};
        slot.generation = next_generation;
    }

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    volatile LONG64 next_token_ = 0;
    std::uint64_t allocated_bytes_ = 0;
    std::uint64_t deferred_bytes_ = 0;
    Slot slots_[kMaxOverlayTextures]{};
};

}}} // namespace modloader::vcs_x64::overlay
