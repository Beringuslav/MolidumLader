#pragma once
#if !defined(_WIN64)
#error The VCS overlay registry is host-side and requires a 64-bit Windows process.
#endif
#include <Windows.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace modloader { namespace vcs_x64 { namespace overlay {

enum InputCapture : std::uint32_t {
    CaptureNone = 0, CaptureKeyboard = 1u << 0,
    CaptureMouse = 1u << 1, CaptureText = 1u << 2
};
constexpr std::uint32_t kKnownInputCapture =
    CaptureKeyboard | CaptureMouse | CaptureText;

// Keep registration capacity aligned with the draw-list store. A successfully
// registered overlay must always have a render-list slot available.
constexpr std::size_t kMaxRegisteredOverlays = 64;

struct OverlayHandle {
    std::uint64_t token = 0;
    std::uint32_t generation = 0;
    std::uint32_t reserved = 0;
    bool IsValid() const noexcept {
        return token != 0 && generation != 0 && reserved == 0;
    }
};

struct OverlaySnapshot {
    OverlayHandle handle{};
    std::uint64_t owner_id = 0;
    std::uint32_t owner_generation = 0;
    std::uint32_t input_capture = CaptureNone;
    std::int32_t z_order = 0;
    bool visible = false;
    std::uint32_t reserved = 0;
};

// Host-local overlay ownership and input arbitration. No plugin pointers,
// HWNDs, COM interfaces or worker addresses cross this registry boundary.
// Never perform IPC or renderer work while holding the registry lock.
class OverlayRegistry {
public:
    OverlayRegistry() = default;
    OverlayRegistry(const OverlayRegistry&) = delete;
    OverlayRegistry& operator=(const OverlayRegistry&) = delete;

    bool Register(std::uint64_t owner_id, std::uint32_t owner_generation,
                  std::int32_t z_order, OverlayHandle& output) {
        output = {};
        if (owner_id == 0 || owner_generation == 0) return false;
        AcquireSRWLockExclusive(&lock_);
        if (entries_.size() >= kMaxRegisteredOverlays || next_token_ == 0) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        Entry entry{};
        entry.handle.token = next_token_++;
        entry.handle.generation = next_generation_++;
        if (entry.handle.generation == 0)
            entry.handle.generation = next_generation_++;
        entry.owner_id = owner_id;
        entry.owner_generation = owner_generation;
        entry.z_order = z_order;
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

    bool Unregister(const OverlayHandle& handle) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end()) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        entries_.erase(found);
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    std::size_t UnregisterOwner(std::uint64_t owner_id,
                                std::uint32_t owner_generation) {
        if (owner_id == 0 || owner_generation == 0) return 0;
        AcquireSRWLockExclusive(&lock_);
        const std::size_t before = entries_.size();
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
            [owner_id, owner_generation](const Entry& entry) {
                return entry.owner_id == owner_id &&
                    entry.owner_generation == owner_generation;
            }), entries_.end());
        const std::size_t removed = before - entries_.size();
        ReleaseSRWLockExclusive(&lock_);
        return removed;
    }

    bool SetVisible(const OverlayHandle& handle, bool visible) {
        if (!handle.IsValid()) return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end()) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        found->visible = visible;
        if (!visible) found->input_capture = CaptureNone;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    // Clear only selected capture classes when the OS changes mouse capture;
    // keyboard/text capture remains independent.
    std::size_t ClearInputCaptureFlags(std::uint32_t capture_mask) {
        if (capture_mask == CaptureNone ||
            (capture_mask & ~kKnownInputCapture) != 0)
            return 0;
        AcquireSRWLockExclusive(&lock_);
        std::size_t cleared = 0;
        for (Entry& entry : entries_) {
            const std::uint32_t previous = entry.input_capture;
            entry.input_capture &= ~capture_mask;
            if (entry.input_capture != previous) ++cleared;
        }
        ReleaseSRWLockExclusive(&lock_);
        return cleared;
    }

    // Called on host-side focus loss/deactivation. A background window
    // must never keep swallowing game input through stale overlay capture.
    std::size_t ClearAllInputCapture() {
        return ClearInputCaptureFlags(kKnownInputCapture);
    }

    bool SetInputCapture(const OverlayHandle& handle,
                         std::uint32_t capture_flags) {
        if (!handle.IsValid() || (capture_flags & ~kKnownInputCapture) != 0)
            return false;
        AcquireSRWLockExclusive(&lock_);
        const auto found = Find(handle);
        if (found == entries_.end() ||
            (!found->visible && capture_flags != CaptureNone)) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        found->input_capture = capture_flags;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool FindInputTarget(std::uint32_t input_kind,
                         OverlayHandle& output) const {
        output = {};
        OverlaySnapshot snapshot{};
        if (!FindInputTargetSnapshot(input_kind, snapshot)) return false;
        output = snapshot.handle;
        return true;
    }

    bool FindInputTargetSnapshot(std::uint32_t input_kind,
                                 OverlaySnapshot& output) const {
        output = {};
        if (input_kind == CaptureNone ||
            (input_kind & ~kKnownInputCapture) != 0 ||
            (input_kind & (input_kind - 1u)) != 0)
            return false;
        AcquireSRWLockShared(&lock_);
        const Entry* selected = nullptr;
        for (const Entry& entry : entries_) {
            if (!entry.visible || (entry.input_capture & input_kind) == 0)
                continue;
            if (!selected || entry.z_order > selected->z_order ||
                (entry.z_order == selected->z_order &&
                 entry.handle.token > selected->handle.token))
                selected = &entry;
        }
        const bool found = selected != nullptr;
        if (found) FillSnapshot(*selected, output);
        ReleaseSRWLockShared(&lock_);
        return found;
    }

    bool GetSnapshot(const OverlayHandle& handle,
                     OverlaySnapshot& output) const {
        output = {};
        if (!handle.IsValid()) return false;
        AcquireSRWLockShared(&lock_);
        const auto found = FindConst(handle);
        if (found == entries_.cend()) {
            ReleaseSRWLockShared(&lock_);
            return false;
        }
        FillSnapshot(*found, output);
        ReleaseSRWLockShared(&lock_);
        return true;
    }

    // Bounded, allocation-free snapshot for window-procedure lifecycle events.
    // The registry capacity guarantees that the full visible set fits in the
    // caller's fixed-size array.
    std::size_t CopyVisibleSnapshots(
        OverlaySnapshot* output, std::size_t capacity) const {
        AcquireSRWLockShared(&lock_);
        std::size_t total = 0;
        for (const Entry& entry : entries_) {
            if (!entry.visible) continue;
            if (output && total < capacity) FillSnapshot(entry, output[total]);
            ++total;
        }
        ReleaseSRWLockShared(&lock_);
        return total;
    }

    bool SnapshotVisible(std::vector<OverlaySnapshot>& output) const {
        output.clear();
        AcquireSRWLockShared(&lock_);
        try {
            output.reserve(entries_.size());
            for (const Entry& entry : entries_) {
                if (!entry.visible) continue;
                OverlaySnapshot item{};
                item.handle = entry.handle;
                item.owner_id = entry.owner_id;
                item.owner_generation = entry.owner_generation;
                item.input_capture = entry.input_capture;
                item.z_order = entry.z_order;
                item.visible = entry.visible;
                output.push_back(item);
            }
        } catch (...) {
            ReleaseSRWLockShared(&lock_);
            output.clear();
            return false;
        }
        ReleaseSRWLockShared(&lock_);
        std::sort(output.begin(), output.end(),
            [](const OverlaySnapshot& left, const OverlaySnapshot& right) {
                if (left.z_order != right.z_order)
                    return left.z_order < right.z_order;
                return left.handle.token < right.handle.token;
            });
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
        OverlayHandle handle{};
        std::uint64_t owner_id = 0;
        std::uint32_t owner_generation = 0;
        std::uint32_t input_capture = CaptureNone;
        std::int32_t z_order = 0;
        bool visible = false;
    };
    using Iterator = std::vector<Entry>::iterator;
    using ConstIterator = std::vector<Entry>::const_iterator;

    static void FillSnapshot(const Entry& entry, OverlaySnapshot& output) {
        output.handle = entry.handle;
        output.owner_id = entry.owner_id;
        output.owner_generation = entry.owner_generation;
        output.input_capture = entry.input_capture;
        output.z_order = entry.z_order;
        output.visible = entry.visible;
    }

    ConstIterator FindConst(const OverlayHandle& handle) const {
        return std::find_if(entries_.cbegin(), entries_.cend(),
            [&handle](const Entry& entry) {
                return entry.handle.token == handle.token &&
                    entry.handle.generation == handle.generation;
            });
    }

    Iterator Find(const OverlayHandle& handle) {
        return std::find_if(entries_.begin(), entries_.end(),
            [&handle](const Entry& entry) {
                return entry.handle.token == handle.token &&
                    entry.handle.generation == handle.generation;
            });
    }
    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::vector<Entry> entries_;
    std::uint64_t next_token_ = 1;
    std::uint32_t next_generation_ = 1;
};

}}} // namespace modloader::vcs_x64::overlay
