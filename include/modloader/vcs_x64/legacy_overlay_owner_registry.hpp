#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace modloader { namespace vcs_x64 {

struct LegacyOverlayOwnerState {
    std::uint64_t owner_id = 0;
    std::uint32_t generation = 0;
    bool retired = false;
};

// Serializes legacy overlay service dispatch against plugin unload. Retired
// entries remain as tombstones for the worker lifetime, so delayed requests
// cannot recreate an owner's resources after cleanup.
class LegacyOverlayOwnerRegistry {
public:
    template <typename Callback>
    bool WithActiveOwner(std::uint64_t plugin_id, Callback&& callback) {
        if (!plugin_id) return false;
        std::lock_guard<std::mutex> guard(mutex_);
        auto found = owners_.find(plugin_id);
        if (found == owners_.end()) {
            LegacyOverlayOwnerState owner{};
            owner.owner_id = next_owner_id_.fetch_add(
                1, std::memory_order_relaxed) + 1;
            owner.generation = 1;
            if (!owner.owner_id) return false;
            try {
                found = owners_.emplace(plugin_id, owner).first;
            } catch (...) {
                return false;
            }
        }
        if (found->second.retired || !found->second.owner_id ||
            !found->second.generation)
            return false;
        std::forward<Callback>(callback)(found->second);
        return true;
    }

    bool Retire(
        std::uint64_t plugin_id, LegacyOverlayOwnerState& retired_owner) {
        retired_owner = LegacyOverlayOwnerState{};
        if (!plugin_id) return false;
        std::lock_guard<std::mutex> guard(mutex_);
        auto found = owners_.find(plugin_id);
        if (found == owners_.end()) {
            LegacyOverlayOwnerState tombstone{};
            tombstone.retired = true;
            try {
                owners_.emplace(plugin_id, tombstone);
            } catch (...) {
                // No owner resources existed to reclaim.
            }
            return false;
        }
        if (found->second.retired) return false;
        retired_owner = found->second;
        found->second.retired = true;
        return retired_owner.owner_id != 0 && retired_owner.generation != 0;
    }

private:
    std::mutex mutex_;
    std::unordered_map<std::uint64_t, LegacyOverlayOwnerState> owners_;
    std::atomic<std::uint64_t> next_owner_id_{0};
};

}} // namespace modloader::vcs_x64
