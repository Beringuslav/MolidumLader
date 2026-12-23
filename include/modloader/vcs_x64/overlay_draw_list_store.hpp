#pragma once

#if !defined(_WIN64)
#error The VCS overlay draw-list store is host-side and requires a 64-bit Windows process.
#endif

#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <modloader/vcs_bridge/overlay_draw_list.hpp>
#include <modloader/vcs_x64/overlay_runtime.hpp>

namespace modloader { namespace vcs_x64 { namespace overlay {

constexpr std::size_t kMaxStoredOverlayDrawLists = kMaxRegisteredOverlays;
constexpr std::size_t kOverlayDrawListBuffers = 2;

struct DrawListLease {
    OverlayHandle handle{};
    const std::uint8_t* data = nullptr;
    std::uint32_t size = 0;
    std::uint64_t revision = 0;
    std::uint32_t slot_index = UINT32_MAX;
    std::uint32_t buffer_index = UINT32_MAX;
    bool valid = false;
};

// Bounded double-buffered storage. Writers never overwrite a buffer while a
// renderer holds a lease; a busy submit is rejected rather than blocking.
class DrawListStore {
public:
    DrawListStore() = default;
    DrawListStore(const DrawListStore&) = delete;
    DrawListStore& operator=(const DrawListStore&) = delete;

    bool Submit(const OverlayHandle& handle, std::uint64_t owner_id,
                std::uint32_t owner_generation, const void* data,
                std::uint32_t size) {
        if (!handle.IsValid() || owner_id == 0 || owner_generation == 0 ||
            !vcsml_bridge::overlay::ValidateDrawList(data, size)) {
            InterlockedIncrement64(&dropped_);
            return false;
        }
        AcquireSRWLockExclusive(&lock_);
        Slot* selected = nullptr;
        std::size_t selected_index = 0;
        for (std::size_t i = 0; i < kMaxStoredOverlayDrawLists; ++i) {
            if (slots_[i].occupied && SameHandle(slots_[i].handle, handle)) {
                selected = &slots_[i];
                selected_index = i;
                break;
            }
            if (!slots_[i].occupied && !selected) {
                selected = &slots_[i];
                selected_index = i;
            }
        }
        if (!selected || selected->retiring ||
            (selected->occupied &&
             (selected->owner_id != owner_id ||
              selected->owner_generation != owner_generation))) {
            ReleaseSRWLockExclusive(&lock_);
            InterlockedIncrement64(&dropped_);
            return false;
        }
        if (!selected->occupied) {
            selected->occupied = true;
            selected->handle = handle;
            selected->owner_id = owner_id;
            selected->owner_generation = owner_generation;
            selected->active_buffer = 1;
        }
        const std::uint32_t target = 1u - selected->active_buffer;
        if (selected->readers[target] != 0) {
            ReleaseSRWLockExclusive(&lock_);
            InterlockedIncrement64(&dropped_);
            return false;
        }
        std::memcpy(selected->buffers[target], data, size);
        selected->sizes[target] = size;
        selected->active_buffer = target;
        ++selected->revision;
        if (selected->revision == 0) ++selected->revision;
        (void)selected_index;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool Acquire(const OverlayHandle& handle, DrawListLease& output) {
        output = {};
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        for (std::size_t i = 0; i < kMaxStoredOverlayDrawLists; ++i) {
            Slot& slot = slots_[i];
            if (!slot.occupied || slot.retiring || !SameHandle(slot.handle, handle))
                continue;
            const std::uint32_t buffer = slot.active_buffer;
            if (slot.sizes[buffer] == 0 || slot.readers[buffer] == UINT32_MAX) {
                ReleaseSRWLockExclusive(&lock_);
                return false;
            }
            ++slot.readers[buffer];
            output.handle = slot.handle;
            output.data = slot.buffers[buffer];
            output.size = slot.sizes[buffer];
            output.revision = slot.revision;
            output.slot_index = static_cast<std::uint32_t>(i);
            output.buffer_index = buffer;
            output.valid = true;
            ReleaseSRWLockExclusive(&lock_);
            return true;
        }
        ReleaseSRWLockExclusive(&lock_);
        return false;
    }

    bool Release(DrawListLease& lease) {
        if (!lease.valid || lease.slot_index >= kMaxStoredOverlayDrawLists ||
            lease.buffer_index >= kOverlayDrawListBuffers) return false;
        AcquireSRWLockExclusive(&lock_);
        Slot& slot = slots_[lease.slot_index];
        if (!slot.occupied || !SameHandle(slot.handle, lease.handle) ||
            slot.readers[lease.buffer_index] == 0) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        --slot.readers[lease.buffer_index];
        if (slot.retiring && slot.readers[0] == 0 && slot.readers[1] == 0)
            ResetSlot(slot);
        ReleaseSRWLockExclusive(&lock_);
        lease = {};
        return true;
    }

    bool Clear(const OverlayHandle& handle) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        for (Slot& slot : slots_) {
            if (!slot.occupied || !SameHandle(slot.handle, handle)) continue;
            RetireSlot(slot);
            ReleaseSRWLockExclusive(&lock_);
            return true;
        }
        ReleaseSRWLockExclusive(&lock_);
        return false;
    }

    std::size_t ClearOwner(std::uint64_t owner_id, std::uint32_t owner_generation) {
        if (owner_id == 0 || owner_generation == 0) return 0;
        AcquireSRWLockExclusive(&lock_);
        std::size_t cleared = 0;
        for (Slot& slot : slots_) {
            if (!slot.occupied || slot.owner_id != owner_id ||
                slot.owner_generation != owner_generation) continue;
            RetireSlot(slot);
            ++cleared;
        }
        ReleaseSRWLockExclusive(&lock_);
        return cleared;
    }

    std::size_t Size() const {
        AcquireSRWLockShared(&lock_);
        std::size_t count = 0;
        for (const Slot& slot : slots_) if (slot.occupied) ++count;
        ReleaseSRWLockShared(&lock_);
        return count;
    }

    std::uint64_t DroppedCount() const {
        return static_cast<std::uint64_t>(
            InterlockedCompareExchange64(
                const_cast<volatile LONG64*>(&dropped_), 0, 0));
    }

private:
    struct Slot {
        OverlayHandle handle{};
        std::uint64_t owner_id = 0;
        std::uint32_t owner_generation = 0;
        std::uint32_t active_buffer = 0;
        std::uint32_t readers[kOverlayDrawListBuffers]{};
        std::uint32_t sizes[kOverlayDrawListBuffers]{};
        std::uint64_t revision = 0;
        bool occupied = false;
        bool retiring = false;
        std::uint8_t buffers[kOverlayDrawListBuffers]
            [vcsml_bridge::overlay::kMaxDrawListBytes]{};
    };

    static bool SameHandle(const OverlayHandle& left, const OverlayHandle& right) {
        return left.token == right.token && left.generation == right.generation;
    }

    static void ResetSlot(Slot& slot) {
        slot.handle = {};
        slot.owner_id = 0;
        slot.owner_generation = 0;
        slot.active_buffer = 0;
        slot.readers[0] = slot.readers[1] = 0;
        slot.sizes[0] = slot.sizes[1] = 0;
        slot.revision = 0;
        slot.retiring = false;
        slot.occupied = false;
    }

    static void RetireSlot(Slot& slot) {
        slot.retiring = true;
        if (slot.readers[0] == 0 && slot.readers[1] == 0)
            ResetSlot(slot);
    }

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    Slot slots_[kMaxStoredOverlayDrawLists]{};
    volatile LONG64 dropped_ = 0;
};

}}} // namespace modloader::vcs_x64::overlay