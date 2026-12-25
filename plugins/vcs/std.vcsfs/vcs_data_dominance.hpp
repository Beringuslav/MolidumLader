#pragma once

// Reproduces the original Mod Loader datalib::find_dominant_data rules for
// VCS data stores. Every file actually listed by the cache keeps its own slot.
// A missing stock file is not listed; an existing but unreadable file remains
// unready. The README store is cloned from the first listed store.

#include <algorithm>
#include <cstddef>
#include <limits>
#include <vector>
#include <utility>

namespace vcs_data_dominance {

// Preserve every source that was actually listed by the upstream cache.
// Missing paths are omitted by the caller; a listed but unreadable file keeps
// an unready slot so MakeReadmeStore can still clone store.front() faithfully.
template<class Store>
void AppendSourceStore(
    std::vector<Store>& stores,
    Store& current,
    bool parsed,
    std::size_t source_index,
    std::size_t default_source_index,
    std::size_t& compact_default_index) {
    if (source_index == default_source_index)
        compact_default_index = stores.size();
    if (parsed)
        current.set_as_ready(true);
    else
        current.clear();
    stores.push_back(std::move(current));
}

constexpr int kRemoveIfNotExistInOneCustomButInDefault = 0x0001;
constexpr int kRemoveIfNotExistInAnyCustom = 0x0002;
constexpr std::size_t kNoSource = (std::numeric_limits<std::size_t>::max)();

template<class Map>
bool SelectDominantMaps(
    std::vector<Map>& stores,
    std::size_t default_source_index,
    Map& output,
    int flags = kRemoveIfNotExistInOneCustomButInDefault) {
    using key_type = typename Map::key_type;
    using mapped_type = typename Map::mapped_type;

    if (stores.empty())
        return false;

    std::vector<bool> is_default(stores.size(), false);
    if (default_source_index < is_default.size())
        is_default[default_source_index] = true;

    // Match store_merger's key collection: ordered stores retain first-seen
    // key order (linear_map traits), while map-backed output stores sort on
    // insertion themselves. Do not require operator< on opaque linear-map keys.
    std::vector<key_type> keys;
    for (Map& store : stores) {
        for (const auto& item : store) {
            if (std::find(keys.begin(), keys.end(), item.first) == keys.end())
                keys.push_back(static_cast<const key_type&>(item.first));
        }
    }

    output.clear();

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

            const auto found = stores[i].find(key);
            if (found == stores[i].end()) {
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

        // Copy the original datalib::find_dominant_data comparator exactly.
        // std::min_element keeps the first candidate when dominance weights tie.
        const auto dominant = std::min_element(
            candidates.begin(), candidates.end(),
            [](const Candidate& a, const Candidate& b) {
                return (a.from_default || b.from_default)
                    ? b.from_default
                    : a.count < b.count;
            });

        output.emplace(key, *dominant->value);
    }

    return true;
}

template<class Store>
bool MergeStores(
    const std::vector<Store>& ordinary_stores,
    std::size_t default_source_index,
    const Store* readme_entries,
    Store& output,
    int flags = kRemoveIfNotExistInOneCustomButInDefault) {
    if (ordinary_stores.empty())
        return false;

    // Unready source slots do not vote in dominance. Keep their original
    // positions until after the README clone has been made from store.front().
    std::vector<Store> stores;
    stores.reserve(ordinary_stores.size() + 1);
    std::size_t ready_default_index = kNoSource;
    for (std::size_t i = 0; i < ordinary_stores.size(); ++i) {
        if (!ordinary_stores[i].ready())
            continue;
        if (i == default_source_index)
            ready_default_index = stores.size();
        stores.push_back(ordinary_stores[i]);
    }

    if (ordinary_stores.size() > 1 ||
        (readme_entries && !readme_entries->container().empty())) {
        Store readme_store = ordinary_stores.front();
        if (readme_entries && !readme_entries->container().empty())
            readme_store.force_merge(*readme_entries);
        readme_store.set_as_ready(true);
        readme_store.set_as_default(false);
        stores.push_back(std::move(readme_store));
    }

    using map_type = typename Store::container_type;
    std::vector<map_type> maps;
    maps.reserve(stores.size());
    for (const Store& store : stores)
        maps.push_back(store.container());

    if (!SelectDominantMaps(
            maps, ready_default_index, output.container(), flags))
        return false;

    output.set_as_ready(true);
    output.set_as_default(false);
    return true;
}

// Keep nullptr call sites type-safe: the store type is already deduced from
// ordinary_stores, but template deduction cannot infer it from nullptr_t.
template<class Store>
bool MergeStores(
    const std::vector<Store>& ordinary_stores,
    std::size_t default_source_index,
    std::nullptr_t,
    Store& output,
    int flags = kRemoveIfNotExistInOneCustomButInDefault) {
    return MergeStores(
        ordinary_stores, default_source_index,
        static_cast<const Store*>(nullptr), output, flags);
}

} // namespace vcs_data_dominance
