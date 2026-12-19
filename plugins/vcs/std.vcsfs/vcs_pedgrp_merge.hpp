#pragma once

// VCS pedgrp.dat uses the fixed-length group rows handled by the original
// III/VC std.data merger. The SA-only per-model expansion is intentionally
// not enabled for VCS.

#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "vcs_data_common.hpp"

namespace vcs_pedgrp_merge {

using Value = data_slice<either<std::vector<modelname>, udata<modelname>>>;

struct Traits : gta3::data_traits {
    static const bool has_sections = false;
    static const bool per_line_section = false;
    static const bool is_reversed_kv = false;

    using key_type = std::pair<int, std::size_t>;
    using value_type = Value;

    key_type key_from_value(const value_type&) {
        return std::make_pair(group_line++, std::size_t(0));
    }

    int group_line = 0;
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

inline bool MergeFiles(
    const std::vector<std::string>& source_paths,
    const std::string& output_path) {
    Store merged;
    bool loaded_any = false;

    for (const std::string& source_path : source_paths) {
        Store current;
        if (!gta3::parse_from_file()(current, source_path.c_str())) continue;
        merged.force_merge(current);
        loaded_any = true;
    }

    if (!loaded_any || merged.container().empty()) return false;

    std::ofstream output(output_path.c_str(), std::ios::binary | std::ios::trunc);
    if (!output) return false;

    std::string line;
    for (const auto& item : merged.container()) {
        if (!Store::getline(item.first, item.second, line)) return false;
        output << line << '\n';
    }

    output.flush();
    if (!output) return false;
    output.close();
    return !output.fail();
}

} // namespace vcs_pedgrp_merge
