#pragma once

// Reproduces the original Mod Loader datalib::find_dominant_data rules for
// VCS data stores. Each ordinary source remains an independent store; README
// records are merged into one additional custom store cloned from the default
// store before dominance is evaluated.

#include <algorithm>
#include <cstddef>
#include <limits>
#include <set>
#include <vector>

namespace vcs_data_dominance {

constexpr int kRemoveIfNotExistInOneCustomButInDefault = 0x0001;
constexpr int kRemoveIfNotExistInAnyCustom = 0x0002;
constexpr std::size_t kNoSource = (std::numeric_limits<std::size_t>::max)();

template<class Store>
bool MergeStores(
    const std::vector<Store>& ordinary_stores,
    std::size_t default_source_index,
    const Store* readme_entries,
    Store& output,
    int flags = kRemoveIfNotExistInOneCustomButInDefault) {
    using key_type = typename Store::key_type;
    using mapped_type = typename Store::mapped_type;

    if (ordinary_stores.empty())
        return false;

    std::vector<Store> stores = ordinary_stores;
    std::vector<bool> is_default(stores.size(), false);
    if (default_source_index < is_default.size())
        is_default[default_source_index] = true;

    if (readme_entries && !readme_entries->container().empty()) {
        // Upstream caching_stream::MakeReadmeStore() copies store.front(),
        // merges all README readers into it, then marks the result custom.
        const std::size_t clone_index =
            default_source_index < ordinary_stores.size()
                ? default_source_index : 0;
        Store readme_store = ordinary_stores[clone_index];
        readme_store.force_merge(*readme_entries);
        readme_store.set_as_ready(true);
        readme_store.set_as_default(false);
        stores.push_back(std::move(readme_store));
        is_default.push_back(false);
    }

    std::set<key_type> keys;
    for (const Store& store : stores) {
        for (const auto& item : store.container())
            keys.insert(item.first);
    }

    output.container().clear();

    struct Candidate {
        const mapped_type* value;
        std::size_t count;
        bool from_default;
    };

    for (const key_type& key : keys) {
        std::vector<Candidate> candidates;
        bool has_any_custom = false;
        bool key_missing_in_custom = false;
        bool key_present_in_default = false;

        for (std::size_t i = 0; i < stores.size(); ++i) {
            const bool is_stock = is_default[i];
            has_any_custom = has_any_custom || !is_stock;

            const auto found = stores[i].container().find(key);
            if (found == stores[i].container().end()) {
                if (!is_stock)
                    key_missing_in_custom = true;
                continue;
            }

            key_present_in_default =
                key_present_in_default || is_stock;

            auto candidate = std::find_if(
                candidates.begin(), candidates.end(),
                [&](const Candidate& current) {
                    return *current.value == found->second;
                });
            if (candidate == candidates.end()) {
                candidates.push_back(Candidate{
                    &found->second, 1, is_stock});
            } else {
                ++candidate->count;
                candidate->from_default =
                    candidate->from_default || is_stock;
            }
        }

        if (candidates.empty())
            continue;

        // These are the exact conditions from datalib/dominance.hpp.
        if ((flags & kRemoveIfNotExistInAnyCustom) &&
            key_missing_in_custom)
            continue;
        if ((flags & kRemoveIfNotExistInOneCustomButInDefault) &&
            has_any_custom && key_present_in_default &&
            key_missing_in_custom)
            continue;

        // Match the upstream min_element comparator: custom values outrank
        // the default value; among custom values, the least common wins;
        // equal weights keep the first value encountered in store order.
        std::size_t best = 0;
        for (std::size_t i = 1; i < candidates.size(); ++i) {
            const Candidate& a = candidates[best];
            const Candidate& b = candidates[i];
            // std::min_element calls comp(candidate, current_best).
            // If the current best is the default value, a custom candidate
            // precedes it; a default candidate never displaces a custom one.
            const bool b_precedes =
                (a.from_default || b.from_default)
                    ? a.from_default
                    : b.count < a.count;
            if (b_precedes)
                best = i;
        }

        output.container().emplace(key, *candidates[best].value);
    }

    output.set_as_ready(true);
    output.set_as_default(false);
    return true;
}

} // namespace vcs_data_dominance
