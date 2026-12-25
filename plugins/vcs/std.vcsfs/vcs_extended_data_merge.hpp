#pragma once

// VCS ports of the original std.data keyed mergers for data files present in
// VCS PC data sets. The record keys and merge ordering follow the upstream
// data_traits; no GTA III/VC/SA executable addresses are used here.

#include <array>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "vcs_data_common.hpp"
#include "vcs_data_dominance.hpp"

namespace vcs_procobj_merge {

struct Traits : gta3::data_traits {
    static const bool is_reversed_kv = true;
    static const bool has_sections = false;
    static const bool per_line_section = false;

    using key_type = data_slice<
        insen<std::string>, modelname, real_t, real_t, int, int,
        real_t, real_t, real_t, real_t, real_t, real_t, int, int>;
    using value_type = dummy_value;

    value_type value_from_key(const key_type&) {
        return dummy_value();
    }
};

using Store = gta3::data_store<Traits,
    linear_map<typename Traits::key_type, typename Traits::value_type>>;

inline bool MergeTexts(
    const std::vector<std::string>& sources, std::string& output_text,
    const std::vector<bool>* source_ready = nullptr) {
    // Upstream registers procobj.dat only for SA. VCS has no equivalent
    // verified trait contract, so keep its VCS-specific exact-record union
    // rather than applying unverified upstream dominance semantics.
    Store merged;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (source_ready && i < source_ready->size() && !(*source_ready)[i])
            continue;
        Store current;
        std::istringstream input(sources[i]);
        if (!gta3::parse_from_stream()(current, input))
            continue;
        merged.force_merge(current);
    }

    std::ostringstream output;
    std::string line;
    for (const auto& item : merged.container()) {
        if (!Store::getline(item.first, item.second, line)) return false;
        output << line << '\n';
    }
    if (!output.good()) return false;
    output_text = output.str();
    return true;
}

} // namespace vcs_procobj_merge

namespace vcs_surfaceaudio_merge {

struct Traits : gta3::data_traits {
    static const bool is_reversed_kv = false;
    static const bool has_sections = false;
    static const bool per_line_section = false;

    using key_type = std::size_t;
    using value_type = data_slice<std::string, std::array<bool, 9>>;

    key_type key_from_value(const value_type& value) {
        return modloader::hash(get<0>(value));
    }
};

using Store = gta3::data_store<Traits,
    std::map<typename Traits::key_type, typename Traits::value_type>>;

inline bool MergeTexts(
    const std::vector<std::string>& sources, std::string& output_text,
    std::size_t default_source_index = 0,
    const std::vector<bool>* source_ready = nullptr) {
    std::vector<Store> stores; stores.reserve(sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        Store current;
        bool parsed = !source_ready || i >= source_ready->size() || (*source_ready)[i];
        if (parsed) {
            std::istringstream input(sources[i]);
            parsed = gta3::parse_from_stream()(current, input);
        }
        if (parsed)
            current.set_as_ready(true);
        else
            current.clear();
        stores.push_back(std::move(current));
    }
    Store merged;
    if (!vcs_data_dominance::MergeStores(
            stores, default_source_index, nullptr, merged)) return false;
    std::ostringstream output; std::string line;
    for (const auto& item : merged.container()) {
        if (!Store::getline(item.first, item.second, line)) return false;
        output << line << '\n';
    }
    if (!output.good()) return false; output_text = output.str(); return true;
}

} // namespace vcs_surfaceaudio_merge

namespace vcs_surfaceinfo_merge {

struct Traits : gta3::data_traits {
    static const bool is_reversed_kv = false;
    static const bool has_sections = false;
    static const bool per_line_section = false;

    using key_type = std::size_t;
    using value_type = data_slice<
        std::string, std::string, real_t, real_t,
        std::string, std::string, pack<char, 29>, std::string>;

    key_type key_from_value(const value_type& value) {
        return modloader::hash(get<0>(value));
    }
};

using Store = gta3::data_store<Traits,
    std::map<typename Traits::key_type, typename Traits::value_type>>;

inline bool MergeTexts(
    const std::vector<std::string>& sources, std::string& output_text,
    std::size_t default_source_index = 0,
    const std::vector<bool>* source_ready = nullptr) {
    using Value = Traits::value_type; using Map = std::map<std::size_t, Value>;
    std::vector<Map> source_stores; source_stores.reserve(sources.size());
    std::vector<bool> source_is_ready; source_is_ready.reserve(sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        Map current;
        bool parsed = !source_ready || i >= source_ready->size() || (*source_ready)[i];
        if (parsed) {
            std::istringstream lines(sources[i]); std::string line;
            while (std::getline(lines, line)) {
                gta3::trim_config_line(line); if (line.empty()) continue;
                std::istringstream record(line);
                std::string surface_name, texture_name, first_material, second_material, trailing_value;
                real_t first_value, second_value; pack<char, 29> fixed_values{};
                if (!(record >> surface_name >> texture_name >> first_value >> second_value >> first_material >> second_material)) { parsed = false; break; }
                for (char& value : fixed_values) if (!(record >> value)) { parsed = false; break; }
                if (!parsed || !(record >> trailing_value)) { parsed = false; break; }
                record >> std::ws; if (!record.eof()) { parsed = false; break; }
                Value value(surface_name, texture_name, first_value, second_value,
                    first_material, second_material, fixed_values, trailing_value);
                current.emplace(modloader::hash(surface_name), std::move(value));
            }
        }
        if (!parsed) current.clear();
        source_stores.push_back(std::move(current));
        source_is_ready.push_back(parsed);
    }

    std::vector<Map> stores;
    stores.reserve(source_stores.size() + 1);
    std::size_t ready_default_index = vcs_data_dominance::kNoSource;
    for (std::size_t i = 0; i < source_stores.size(); ++i) {
        if (!source_is_ready[i]) continue;
        if (i == default_source_index) ready_default_index = stores.size();
        stores.push_back(source_stores[i]);
    }
    // MakeReadmeStore clones the first listed store, even when it was unready.
    if (source_stores.size() > 1)
        stores.push_back(source_stores.front());

    Map merged;
    if (!vcs_data_dominance::SelectDominantMaps(
            stores, ready_default_index, merged)) return false;
    std::ostringstream output; std::string line;
    for (const auto& item : merged) {
        if (!item.second.get(line)) return false;
        output << line << '\n';
    }
    if (!output.good()) return false; output_text = output.str(); return true;
}

} // namespace vcs_surfaceinfo_merge
