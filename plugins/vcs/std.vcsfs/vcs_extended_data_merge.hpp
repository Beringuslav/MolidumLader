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
    const std::vector<std::string>& sources, std::string& output_text) {
    Store merged;
    for (const std::string& source : sources) {
        Store current;
        std::istringstream input(source);
        if (!gta3::parse_from_stream()(current, input)) return false;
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
    const std::vector<std::string>& sources, std::string& output_text) {
    Store merged;
    for (const std::string& source : sources) {
        Store current;
        std::istringstream input(source);
        if (!gta3::parse_from_stream()(current, input)) return false;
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
    const std::vector<std::string>& sources, std::string& output_text) {
    Store merged;
    for (const std::string& source : sources) {
        Store current;
        std::istringstream input(source);
        if (!gta3::parse_from_stream()(current, input)) return false;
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

} // namespace vcs_surfaceinfo_merge
