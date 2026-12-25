#pragma once

#if !defined(_WIN64)
#error VCS entity handles are host-side and require a 64-bit Windows process.
#endif

#include <modloader/vcs_x64/entity_vtables.hpp>

namespace modloader { namespace vcs_x64 {

using EntityHandle = std::uint64_t;

struct EntityHandleSnapshot {
    EntityHandle handle = 0;
    ProfiledEntityKind kind = ProfiledEntityKind::Unknown;
};

class EntityRegistry {
public:
    static constexpr std::size_t kSlotCapacity = 16384;
    static constexpr std::size_t kPendingCapacity = 8192;
    static constexpr std::uint32_t kMaxPendingFrames = 120;

    EntityRegistry() = default;
    EntityRegistry(const EntityRegistry&) = delete;
    EntityRegistry& operator=(const EntityRegistry&) = delete;

    void SetCaptureEnabled(bool enabled) {
        InterlockedExchange(&capture_enabled_, enabled ? 1 : 0);
    }

    bool RegisterPending(void* object, DWORD constructor_thread) {
        if (!object || !constructor_thread ||
            InterlockedCompareExchange(&capture_enabled_, 0, 0) == 0)
            return false;

        AcquireSRWLockExclusive(&lock_);
        if (InterlockedCompareExchange(&capture_enabled_, 0, 0) == 0) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        if (FindActiveIndex(object) != kSlotCapacity) {
            ReleaseSRWLockExclusive(&lock_);
            return true;
        }

        const std::size_t start = HashPending(object);
        std::size_t first_tombstone = kPendingCapacity;
        for (std::size_t offset = 0; offset < kPendingCapacity; ++offset) {
            const std::size_t index =
                (start + offset) & (kPendingCapacity - 1);
            PendingEntry& pending = pending_[index];
            if (pending.state == kPendingActive &&
                pending.object == object) {
                pending.thread_id = constructor_thread;
                pending.frames_waited = 0;
                ReleaseSRWLockExclusive(&lock_);
                return true;
            }
            if (pending.state == kPendingTombstone &&
                first_tombstone == kPendingCapacity)
                first_tombstone = index;
            if (pending.state == kPendingEmpty) {
                const std::size_t target =
                    first_tombstone == kPendingCapacity
                        ? index : first_tombstone;
                PendingEntry& destination = pending_[target];
                destination.object = object;
                destination.thread_id = constructor_thread;
                destination.frames_waited = 0;
                destination.state = kPendingActive;
                ++pending_count_;
                ReleaseSRWLockExclusive(&lock_);
                return true;
            }
        }
        if (first_tombstone != kPendingCapacity) {
            PendingEntry& destination = pending_[first_tombstone];
            destination.object = object;
            destination.thread_id = constructor_thread;
            destination.frames_waited = 0;
            destination.state = kPendingActive;
            ++pending_count_;
            ReleaseSRWLockExclusive(&lock_);
            return true;
        }
        ReleaseSRWLockExclusive(&lock_);
        return false;
    }

    std::size_t FinalizePending(
        const TargetProfile& profile, DWORD owner_thread) {
        if (!owner_thread || owner_thread != GetCurrentThreadId()) return 0;
        std::size_t finalized = 0;
        AcquireSRWLockExclusive(&lock_);
        if (pending_count_ != 0) {
            for (PendingEntry& pending : pending_) {
                if (pending.state != kPendingActive) continue;
                // The constructor hook may run on a worker thread. A base
                // vtable can still be transitional while a derived constructor
                // completes, so unknown worker entries remain pending briefly.
                if (!IsReadableRange(pending.object,
                        sizeof(std::uintptr_t))) {
                    ClearPendingEntry(pending);
                    continue;
                }
                const ProfiledEntityKind kind =
                    ClassifyProfiledEntity(profile, pending.object);
                if (kind == ProfiledEntityKind::Unknown) {
                    if (pending.thread_id != owner_thread &&
                        ++pending.frames_waited <= kMaxPendingFrames)
                        continue;
                    ClearPendingEntry(pending);
                    continue;
                }
                if (InsertActive(pending.object, kind)) {
                    ++finalized;
                    ClearPendingEntry(pending);
                } else if (++pending.frames_waited > kMaxPendingFrames) {
                    ClearPendingEntry(pending);
                }
            }
        }
        ReleaseSRWLockExclusive(&lock_);
        return finalized;
    }

    bool Unregister(void* object) {
        if (!object) return false;
        bool removed = false;
        AcquireSRWLockExclusive(&lock_);
        const std::size_t index = FindActiveIndex(object);
        if (index != kSlotCapacity) {
            Entry& entry = entries_[index];
            entry.object = nullptr;
            entry.kind = ProfiledEntityKind::Unknown;
            entry.state = kTombstone;
            if (++entry.generation == 0) entry.generation = 1;
            removed = true;
        }
        const std::size_t pending_index = FindPendingIndex(object);
        if (pending_index != kPendingCapacity) {
            ClearPendingEntry(pending_[pending_index]);
            removed = true;
        }
        ReleaseSRWLockExclusive(&lock_);
        return removed;
    }

    bool TryGetModelIndex(
        const TargetProfile& profile, EntityHandle handle,
        std::int16_t& output) const {
        output = -1;
        std::size_t index = 0;
        std::uint32_t generation = 0;
        if (!DecodeHandle(handle, index, generation)) return false;
        AcquireSRWLockShared(&lock_);
        const Entry& entry = entries_[index];
        const bool valid = entry.state == kActive &&
            entry.generation == generation && entry.object &&
            TryGetProfiledEntityModelIndex(profile, entry.object, output);
        ReleaseSRWLockShared(&lock_);
        return valid;
    }

    bool TryGetPosition(
        const TargetProfile& profile, EntityHandle handle,
        VcsVector3& output) const {
        output = VcsVector3{};
        std::size_t index = 0;
        std::uint32_t generation = 0;
        if (!DecodeHandle(handle, index, generation)) return false;
        AcquireSRWLockShared(&lock_);
        const Entry& entry = entries_[index];
        const bool valid = entry.state == kActive &&
            entry.generation == generation && entry.object &&
            TryGetProfiledEntityPosition(profile, entry.object, output);
        ReleaseSRWLockShared(&lock_);
        if (!valid) output = VcsVector3{};
        return valid;
    }

    bool TrySetPosition(
        const TargetProfile& profile, EntityHandle handle,
        const VcsVector3& position) {
        std::size_t index = 0;
        std::uint32_t generation = 0;
        if (!DecodeHandle(handle, index, generation)) return false;
        AcquireSRWLockExclusive(&lock_);
        Entry& entry = entries_[index];
        const bool valid = entry.state == kActive &&
            entry.generation == generation && entry.object &&
            TrySetProfiledEntityPosition(profile, entry.object, position);
        ReleaseSRWLockExclusive(&lock_);
        return valid;
    }

    bool TrySetHeading(
        const TargetProfile& profile, EntityHandle handle, float heading) {
        std::size_t index = 0;
        std::uint32_t generation = 0;
        if (!DecodeHandle(handle, index, generation)) return false;
        AcquireSRWLockExclusive(&lock_);
        Entry& entry = entries_[index];
        const bool valid = entry.state == kActive &&
            entry.generation == generation && entry.object &&
            TrySetProfiledEntityHeading(profile, entry.object, heading);
        ReleaseSRWLockExclusive(&lock_);
        return valid;
    }

    bool TryGetTransform(
        const TargetProfile& profile, EntityHandle handle,
        VcsEntityTransform& output) const {
        output = VcsEntityTransform{};
        std::size_t index = 0;
        std::uint32_t generation = 0;
        if (!DecodeHandle(handle, index, generation)) return false;
        AcquireSRWLockShared(&lock_);
        const Entry& entry = entries_[index];
        const bool valid = entry.state == kActive &&
            entry.generation == generation && entry.object &&
            TryGetProfiledEntityTransform(profile, entry.object, output);
        ReleaseSRWLockShared(&lock_);
        if (!valid) output = VcsEntityTransform{};
        return valid;
    }

    bool TryGetBasicInfo(
        const TargetProfile& profile, EntityHandle handle,
        ProfiledEntityKind& kind, std::int16_t& model_index) const {
        kind = ProfiledEntityKind::Unknown;
        model_index = -1;
        std::size_t index = 0;
        std::uint32_t generation = 0;
        if (!DecodeHandle(handle, index, generation)) return false;
        AcquireSRWLockExclusive(&lock_);
        Entry& entry = entries_[index];
        bool valid = entry.state == kActive &&
            entry.generation == generation && entry.object;
        if (valid) {
            const ProfiledEntityKind current_kind =
                ClassifyProfiledEntity(profile, entry.object);
            valid = current_kind != ProfiledEntityKind::Unknown;
            if (valid) {
                entry.kind = current_kind;
                valid = TryGetProfiledEntityModelIndex(
                    profile, entry.object, model_index);
            }
            if (valid) kind = current_kind;
            else model_index = -1;
        }
        ReleaseSRWLockExclusive(&lock_);
        return valid;
    }

    bool TryGetKind(
        const TargetProfile& profile, EntityHandle handle,
        ProfiledEntityKind& output) const {
        output = ProfiledEntityKind::Unknown;
        std::size_t index = 0;
        std::uint32_t generation = 0;
        if (!DecodeHandle(handle, index, generation)) return false;
        AcquireSRWLockExclusive(&lock_);
        Entry& entry = entries_[index];
        bool valid = entry.state == kActive &&
            entry.generation == generation && entry.object;
        if (valid) {
            output = ClassifyProfiledEntity(profile, entry.object);
            valid = output != ProfiledEntityKind::Unknown;
            if (valid) entry.kind = output;
            else output = ProfiledEntityKind::Unknown;
        }
        ReleaseSRWLockExclusive(&lock_);
        return valid;
    }

    bool TryGetHandle(void* object, EntityHandle& output) const {
        output = 0;
        if (!object) return false;
        AcquireSRWLockShared(&lock_);
        const std::size_t index = FindActiveIndex(object);
        const bool valid = index != kSlotCapacity;
        if (valid) output = MakeHandle(index, entries_[index].generation);
        ReleaseSRWLockShared(&lock_);
        return valid;
    }

    std::size_t CopySnapshot(
        const TargetProfile& profile,
        EntityHandleSnapshot* output, std::size_t capacity) const {
        AcquireSRWLockExclusive(&lock_);
        std::size_t total = 0;
        for (std::size_t i = 0; i < kSlotCapacity; ++i) {
            Entry& entry = entries_[i];
            if (entry.state != kActive || !entry.object) continue;
            if (!output) {
                ++total;
                continue;
            }
            ProfiledEntityKind current_kind = entry.kind;
            if (current_kind == ProfiledEntityKind::Entity) {
                current_kind = ClassifyProfiledEntity(profile, entry.object);
                if (current_kind == ProfiledEntityKind::Unknown) continue;
                entry.kind = current_kind;
            }
            if (total < capacity) {
                output[total].handle = MakeHandle(i, entry.generation);
                output[total].kind = current_kind;
            }
            ++total;
        }
        ReleaseSRWLockExclusive(&lock_);
        return total;
    }

    std::size_t CopySnapshotPage(
        const TargetProfile& profile,
        EntityHandleSnapshot* output, std::size_t capacity,
        std::size_t cursor, std::size_t& next_cursor) const {
        next_cursor = 0;
        if (!output || capacity == 0 || cursor >= kSlotCapacity) return 0;
        AcquireSRWLockExclusive(&lock_);
        std::size_t copied = 0;
        std::size_t index = cursor;
        for (; index < kSlotCapacity && copied < capacity; ++index) {
            Entry& entry = entries_[index];
            if (entry.state != kActive || !entry.object) continue;
            ProfiledEntityKind current_kind = entry.kind;
            if (current_kind == ProfiledEntityKind::Entity) {
                current_kind = ClassifyProfiledEntity(profile, entry.object);
                if (current_kind == ProfiledEntityKind::Unknown) continue;
                entry.kind = current_kind;
            }
            output[copied].handle = MakeHandle(index, entry.generation);
            output[copied].kind = current_kind;
            ++copied;
        }
        if (copied == capacity) {
            for (std::size_t probe = index; probe < kSlotCapacity; ++probe) {
                const Entry& entry = entries_[probe];
                if (entry.state == kActive && entry.object) {
                    next_cursor = probe;
                    break;
                }
            }
        }
        ReleaseSRWLockExclusive(&lock_);
        return copied;
    }

    std::size_t ActiveCount() const {
        AcquireSRWLockShared(&lock_);
        std::size_t count = 0;
        for (const Entry& entry : entries_) {
            if (entry.state == kActive && entry.object) ++count;
        }
        ReleaseSRWLockShared(&lock_);
        return count;
    }

    std::size_t PendingCount() const {
        AcquireSRWLockShared(&lock_);
        const std::size_t count = pending_count_;
        ReleaseSRWLockShared(&lock_);
        return count;
    }

    void ClearPending() {
        AcquireSRWLockExclusive(&lock_);
        for (PendingEntry& pending : pending_)
            pending = PendingEntry{};
        pending_count_ = 0;
        ReleaseSRWLockExclusive(&lock_);
    }


private:
    enum SlotState : std::uint8_t {
        kEmpty = 0, kActive = 1, kTombstone = 2
    };

    enum PendingSlotState : std::uint8_t {
        kPendingEmpty = 0, kPendingActive = 1, kPendingTombstone = 2
    };

    struct Entry {
        void* object = nullptr;
        std::uint32_t generation = 1;
        ProfiledEntityKind kind = ProfiledEntityKind::Unknown;
        std::uint8_t state = kEmpty;
    };

    struct PendingEntry {
        void* object = nullptr;
        DWORD thread_id = 0;
        std::uint32_t frames_waited = 0;
        std::uint8_t state = kPendingEmpty;
    };

    static EntityHandle MakeHandle(
        std::size_t index, std::uint32_t generation) {
        return (static_cast<EntityHandle>(generation) << 32) |
            (static_cast<EntityHandle>(index) + 1);
    }

    static bool DecodeHandle(
        EntityHandle handle, std::size_t& index, std::uint32_t& generation) {
        const std::uint32_t low =
            static_cast<std::uint32_t>(handle & 0xFFFFFFFFu);
        generation = static_cast<std::uint32_t>(handle >> 32);
        if (!low || !generation) return false;
        index = static_cast<std::size_t>(low - 1);
        return index < kSlotCapacity;
    }

    static std::size_t HashObject(const void* object) {
        return (reinterpret_cast<std::uintptr_t>(object) >> 4) &
            (kSlotCapacity - 1);
    }

    static std::size_t HashPending(const void* object) {
        return (reinterpret_cast<std::uintptr_t>(object) >> 4) &
            (kPendingCapacity - 1);
    }

    std::size_t FindActiveIndex(const void* object) const {
        const std::size_t start = HashObject(object);
        for (std::size_t offset = 0; offset < kSlotCapacity; ++offset) {
            const std::size_t index = (start + offset) & (kSlotCapacity - 1);
            const Entry& entry = entries_[index];
            if (entry.state == kEmpty) return kSlotCapacity;
            if (entry.state == kActive && entry.object == object)
                return index;
        }
        return kSlotCapacity;
    }

    std::size_t FindPendingIndex(const void* object) const {
        const std::size_t start = HashPending(object);
        for (std::size_t offset = 0; offset < kPendingCapacity; ++offset) {
            const std::size_t index =
                (start + offset) & (kPendingCapacity - 1);
            const PendingEntry& pending = pending_[index];
            if (pending.state == kPendingEmpty)
                return kPendingCapacity;
            if (pending.state == kPendingActive &&
                pending.object == object)
                return index;
        }
        return kPendingCapacity;
    }

    bool InsertActive(void* object, ProfiledEntityKind kind) {
        const std::size_t start = HashObject(object);
        std::size_t first_tombstone = kSlotCapacity;
        for (std::size_t offset = 0; offset < kSlotCapacity; ++offset) {
            const std::size_t index = (start + offset) & (kSlotCapacity - 1);
            Entry& entry = entries_[index];
            if (entry.state == kActive && entry.object == object) {
                entry.kind = kind;
                return true;
            }
            if (entry.state == kTombstone &&
                first_tombstone == kSlotCapacity)
                first_tombstone = index;
            if (entry.state == kEmpty) {
                const std::size_t target =
                    first_tombstone == kSlotCapacity ? index : first_tombstone;
                Entry& destination = entries_[target];
                destination.object = object;
                destination.kind = kind;
                destination.state = kActive;
                return true;
            }
        }
        if (first_tombstone != kSlotCapacity) {
            Entry& destination = entries_[first_tombstone];
            destination.object = object;
            destination.kind = kind;
            destination.state = kActive;
            return true;
        }
        return false;
    }

    void ClearPendingEntry(PendingEntry& pending) {
        if (pending.state == kPendingActive && pending_count_ != 0)
            --pending_count_;
        pending.object = nullptr;
        pending.thread_id = 0;
        pending.frames_waited = 0;
        pending.state = kPendingTombstone;
    }

    static_assert((kSlotCapacity & (kSlotCapacity - 1)) == 0,
        "Entity registry capacity must be a power of two.");
    static_assert((kPendingCapacity & (kPendingCapacity - 1)) == 0,
        "Pending entity registry capacity must be a power of two.");

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    mutable Entry entries_[kSlotCapacity]{};
    PendingEntry pending_[kPendingCapacity]{};
    std::size_t pending_count_ = 0;
    volatile LONG capture_enabled_ = 1;

};

}} // namespace modloader::vcs_x64
