#pragma once

// VCS object.dat merger. The original Mod Loader keys object records by the
// case-insensitive model name. VCS adds two trailing object fields not present
// in the III/VC trait, so the complete trailing column list is preserved as
// text rather than discarded or misinterpreted.

#include <fstream>
#include <list>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "vcs_data_common.hpp"
#include "vcs_data_dominance.hpp"

namespace vcs_object_merge {

using Value = data_slice<
    modelname,
    real_t, real_t, real_t, real_t, real_t, real_t, real_t,
    std::list<std::string>>;

struct Traits : gta3::data_traits {
    static const bool has_sections = false;
    static const bool per_line_section = false;
    static const bool is_reversed_kv = false;

    using key_type = std::size_t;
    using value_type = Value;

    key_type key_from_value(const value_type& value) {
        return hash_model(get<0>(value));
    }
};

using Store = gta3::data_store<Traits,
    std::map<typename Traits::key_type, typename Traits::value_type>>;

inline std::string WithoutEofMarker(const std::string& source) {
    std::istringstream input(source);
    std::ostringstream filtered;
    std::string line;
    while (std::getline(input, line)) {
        const std::size_t first = line.find_first_not_of(" \t\r");
        if (first != std::string::npos && line[first] == '*') continue;
        filtered << line << '\n';
    }
    return filtered.str();
}

inline bool MergeTexts(
    const std::vector<std::string>& sources, std::string& output_text) {
    std::vector<Store> stores; stores.reserve(sources.size());
    for (const std::string& source : sources) {
        const std::string filtered = WithoutEofMarker(source);
        std::istringstream input(filtered);
        Store current;
        if (!gta3::parse_from_stream()(current, input)) return false;
        current.set_as_ready(true);
        stores.push_back(std::move(current));
    }
    Store merged;
    if (!vcs_data_dominance::MergeStores(stores,
            stores.empty() ? vcs_data_dominance::kNoSource : 0, nullptr, merged)) return false;
    std::ostringstream output; std::string line;
    for (const auto& item : merged.container()) {
        if (!Store::getline(item.first, item.second, line)) return false;
        output << line << '\n';
    }
    output << "*\n";
    if (!output.good()) return false;
    output_text = output.str(); return true;
}

inline bool MergeFiles(
    const std::vector<std::string>& source_paths, const std::string& output_path,
    std::size_t default_source_index = 0) {
    std::vector<Store> stores; stores.reserve(source_paths.size());
    std::size_t compact_default_index = vcs_data_dominance::kNoSource;
    for (std::size_t i = 0; i < source_paths.size(); ++i) {
        Store current;
        bool parsed = false;
        std::ifstream input_file(source_paths[i].c_str(), std::ios::binary);
        if (input_file) {
            std::ostringstream source; source << input_file.rdbuf();
            if (input_file.good() || input_file.eof()) {
                std::istringstream input(WithoutEofMarker(source.str()));
                parsed = gta3::parse_from_stream()(current, input);
            }
        }
        vcs_data_dominance::AppendSourceStore(
            stores, current, parsed, i, default_source_index, compact_default_index);
    }
    if (stores.empty()) return false;
    Store merged;
    if (!vcs_data_dominance::MergeStores(stores, compact_default_index, nullptr, merged) ||
        merged.container().empty()) return false;
    std::ofstream output(output_path.c_str(), std::ios::binary | std::ios::trunc);
    if (!output) return false;
    std::string line;
    for (const auto& item : merged.container()) {
        if (!Store::getline(item.first, item.second, line)) return false;
        output << line << '\n';
    }
    output << "*\n";
    output.flush(); if (!output) return false; output.close(); return !output.fail();
}

} // namespace vcs_object_merge
