#pragma once

#if !defined(_WIN64)
#error The VCS D3D9 device registry is host-side and requires a 64-bit Windows process.
#endif

#include <Windows.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace modloader { namespace vcs_x64 { namespace d3d9 {

enum class DeviceState : std::uint32_t {
    Ready = 1,
    Resetting = 2,
    Lost = 3,
    Retiring = 4
};

// Opaque host-local identity. It is not a COM pointer and must never cross
// the x86 bridge boundary.
struct DeviceHandle {
    std::uint64_t token = 0;
    std::uint32_t generation = 0;
    std::uint32_t reserved = 0;

    bool IsValid() const noexcept {
        return token != 0 && generation != 0 && reserved == 0;
    }
};

struct DeviceSnapshot {
    DeviceHandle handle{};
    std::uintptr_t device_identity = 0;
    std::uintptr_t vtable_identity = 0;
    std::uint32_t device_generation = 0;
    std::uint32_t active_dispatches = 0;
    DeviceState state = DeviceState::Lost;
};

// Tracks host-owned D3D9 device lifetimes. The registry does not AddRef or
// Release COM objects, invoke D3D9, allocate GPU resources, or perform IPC.
// Callers must hold their own valid COM reference while using a device.
// Dispatch leases prevent registry teardown while a host callback is active.
class DeviceRegistry {
public:
    DeviceRegistry() = default;
    DeviceRegistry(const DeviceRegistry&) = delete;
    DeviceRegistry& operator=(const DeviceRegistry&) = delete;

    bool Attach(std::uintptr_t device_identity, std::uintptr_t vtable_identity,
                DeviceHandle& output) {
        output = {};
        if (device_identity == 0 || vtable_identity == 0) return false;

        AcquireSRWLockExclusive(&lock_);
        if (next_token_ == 0 || next_generation_ == 0 ||
            FindByIdentity(device_identity) != entries_.end()) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        Entry entry{};
        entry.handle.token = next_token_++;
        entry.handle.generation = next_generation_++;
        entry.device_identity = device_identity;
        entry.vtable_identity = vtable_identity;
        entry.device_generation = 1;
        entry.state = DeviceState::Ready;
        try {
            entries_.push_back(entry);
        } catch (...) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        output = entry.handle;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool BeginDispatch(const DeviceHandle& handle, DeviceSnapshot* snapshot = nullptr) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() || found->state != DeviceState::Ready ||
            found->active_dispatches == UINT32_MAX) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        ++found->active_dispatches;
        if (snapshot) FillSnapshot(*found, *snapshot);
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool EndDispatch(const DeviceHandle& handle) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() || found->active_dispatches == 0) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        --found->active_dispatches;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    // Stops new render callbacks immediately. The output indicates whether
    // all existing callbacks have drained; callers must not reset GPU
    // resources until CanCompleteReset() becomes true.
    bool BeginReset(const DeviceHandle& handle, bool& quiescent) {
        quiescent = false;
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() ||
            (found->state != DeviceState::Ready && found->state != DeviceState::Lost)) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        found->state_before_reset = found->state;
        found->state = DeviceState::Resetting;
        quiescent = found->active_dispatches == 0;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool CanCompleteReset(const DeviceHandle& handle) const {
        if (!handle.IsValid()) return false;
        AcquireSRWLockShared(&lock_);
        const auto found = FindConst(handle);
        const bool ready = found != entries_.end() &&
            found->state == DeviceState::Resetting &&
            found->active_dispatches == 0;
        ReleaseSRWLockShared(&lock_);
        return ready;
    }

    // A successful Reset advances the resource generation. A failed Reset
    // leaves the device lost and blocks render dispatch until another reset.
    bool CompleteReset(const DeviceHandle& handle, bool succeeded) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() ||
            found->state != DeviceState::Resetting ||
            found->active_dispatches != 0 ||
            (succeeded && found->device_generation == UINT32_MAX)) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        if (succeeded) {
            ++found->device_generation;
            found->state = DeviceState::Ready;
        } else {
            found->state = DeviceState::Lost;
        }
        found->state_before_reset = DeviceState::Lost;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool AbortReset(const DeviceHandle& handle) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() || found->state != DeviceState::Resetting ||
            (found->state_before_reset != DeviceState::Ready &&
             found->state_before_reset != DeviceState::Lost)) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        found->state = found->state_before_reset;
        found->state_before_reset = DeviceState::Lost;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool MarkLost(const DeviceHandle& handle) {
        return MarkLost(handle, 0);
    }

    // A delayed Present result must not mark a newer, successfully reset
    // device generation as lost.
    bool MarkLost(const DeviceHandle& handle, std::uint32_t expected_generation) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() || found->state != DeviceState::Ready ||
            (expected_generation != 0 && found->device_generation != expected_generation)) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        found->state = DeviceState::Lost;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }
    // Retiring prevents new callbacks. The device may be detached only after
    // all dispatch leases have been released.
    bool BeginRetire(const DeviceHandle& handle, bool& quiescent) {
        quiescent = false;
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() || found->state == DeviceState::Retiring) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        found->state = DeviceState::Retiring;
        quiescent = found->active_dispatches == 0;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool FinalizeRetire(const DeviceHandle& handle) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() ||
            found->state != DeviceState::Retiring ||
            found->active_dispatches != 0) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        entries_.erase(found);
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool GetSnapshot(const DeviceHandle& handle, DeviceSnapshot& output) const {
        output = {};
        if (!handle.IsValid()) return false;
        AcquireSRWLockShared(&lock_);
        const auto found = FindConst(handle);
        if (found == entries_.end()) {
            ReleaseSRWLockShared(&lock_);
            return false;
        }
        FillSnapshot(*found, output);
        ReleaseSRWLockShared(&lock_);
        return true;
    }

    std::size_t Size() const {
        AcquireSRWLockShared(&lock_);
        const std::size_t size = entries_.size();
        ReleaseSRWLockShared(&lock_);
        return size;
    }

private:
    struct Entry {
        DeviceHandle handle{};
        std::uintptr_t device_identity = 0;
        std::uintptr_t vtable_identity = 0;
        std::uint32_t device_generation = 0;
        std::uint32_t active_dispatches = 0;
        DeviceState state = DeviceState::Lost;
        DeviceState state_before_reset = DeviceState::Lost;
    };

    using Iterator = std::vector<Entry>::iterator;
    using ConstIterator = std::vector<Entry>::const_iterator;

    Iterator Find(const DeviceHandle& handle) {
        return std::find_if(entries_.begin(), entries_.end(),
            [&handle](const Entry& entry) {
                return entry.handle.token == handle.token &&
                    entry.handle.generation == handle.generation;
            });
    }

    ConstIterator FindConst(const DeviceHandle& handle) const {
        return std::find_if(entries_.cbegin(), entries_.cend(),
            [&handle](const Entry& entry) {
                return entry.handle.token == handle.token &&
                    entry.handle.generation == handle.generation;
            });
    }

    Iterator FindByIdentity(std::uintptr_t identity) {
        return std::find_if(entries_.begin(), entries_.end(),
            [identity](const Entry& entry) {
                return entry.device_identity == identity;
            });
    }

    static void FillSnapshot(const Entry& entry, DeviceSnapshot& output) {
        output.handle = entry.handle;
        output.device_identity = entry.device_identity;
        output.vtable_identity = entry.vtable_identity;
        output.device_generation = entry.device_generation;
        output.active_dispatches = entry.active_dispatches;
        output.state = entry.state;
    }

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::vector<Entry> entries_;
    std::uint64_t next_token_ = 1;
    std::uint32_t next_generation_ = 1;
};

}}} // namespace modloader::vcs_x64::d3d9
