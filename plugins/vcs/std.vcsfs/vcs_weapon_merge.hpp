#pragma once

// VCS weapon.dat merger based on the original std.data 3VC weapon traits.
// VCS uses the VC-style 26-column record layout (including fire offset,
// flags and slot), but does not have the GTA III-only extra string column.
// The VCS flags column is retained as text to preserve the game's exact value.

#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "vcs_data_common.hpp"
#include "vcs_data_dominance.hpp"

namespace vcs_weapon_merge {

using Value = data_slice<
    std::string, std::string, real_t,
    int, int, int, int,
    real_t, real_t, real_t, real_t, real_t, real_t, real_t,
    std::string, pack<real_t, 3>,
    real_t, real_t, real_t, real_t,
    int, int, std::string, int>;

struct Traits : gta3::data_traits {
    static const bool has_sections = false;
    static const bool per_line_section = false;
    static const bool is_reversed_kv = false;

    using key_type = std::size_t;
    using value_type = Value;

    key_type key_from_value(const value_type& value) {
        return modloader::hash(get<0>(value));
    }
};

using Store = gta3::data_store<Traits,
    std::map<typename Traits::key_type, typename Traits::value_type>>;

// Original std.data adds README records one reader result at a time and
// force-merges those stores in README listing order. Parsing all README lines
// into one map would keep the first duplicate because data_store::insert uses
// emplace; replaying one line per store preserves the original last-reader-wins
// behavior inside the aggregated README store.
inline bool ParseReadmeEntries(const std::string& source, Store& entries) {
    std::istringstream lines(source);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.empty()) continue;
        Store one_line;
        std::istringstream input(line);
        if (!gta3::parse_from_stream()(one_line, input)) return false;
        entries.force_merge(one_line);
    }
    return true;
}

inline bool IsReadmeNumber(const std::string& token) {
    char* end = nullptr;
    std::strtod(token.c_str(), &end);
    return end != token.c_str() && end && *end == '\0';
}

inline bool IsReadmeInteger(const std::string& token) {
    char* end = nullptr;
    std::strtol(token.c_str(), &end, 10);
    return end != token.c_str() && end && *end == '\0';
}

inline bool IsReadmeHex(const std::string& token) {
    char* end = nullptr;
    std::strtoul(token.c_str(), &end, 16);
    return end != token.c_str() && end && *end == '\0';
}

inline bool IsValidReadmeLine(const std::string& line) {
    std::istringstream input(line);
    std::vector<std::string> fields;
    std::string field;
    while (input >> field) fields.push_back(field);
    if (fields.size() != 26) return false;

    const std::string& fire_type = fields[1];
    if (!(fire_type == "MELEE" || fire_type == "INSTANT_HIT" ||
          fire_type == "PROJECTILE" || fire_type == "AREA_EFFECT" ||
          fire_type == "CAMERA")) return false;

    if (!IsReadmeNumber(fields[2])) return false;
    for (std::size_t i = 3; i <= 6; ++i)
        if (!IsReadmeInteger(fields[i])) return false;
    for (std::size_t i = 7; i <= 13; ++i)
        if (!IsReadmeNumber(fields[i])) return false;
    for (std::size_t i = 15; i <= 21; ++i)
        if (!IsReadmeNumber(fields[i])) return false;
    return IsReadmeInteger(fields[22]) && IsReadmeInteger(fields[23]) &&
        IsReadmeHex(fields[24]) && IsReadmeInteger(fields[25]);
}

inline std::string WithoutEofMarker(const std::string& source) {
    std::istringstream input(source);
    std::ostringstream filtered;
    std::string line;
    while (std::getline(input, line)) {
        const std::size_t first = line.find_first_not_of(" \t\r");
        if (first != std::string::npos &&
            line.compare(first, 14, "ENDWEAPONDATA") == 0) continue;
        filtered << line << '\n';
    }
    return filtered.str();
}

inline bool MergeTexts(
    const std::vector<std::string>& sources,
    std::string& output_text,
    std::size_t readme_source_index = vcs_data_dominance::kNoSource,
    std::size_t default_source_index = 0) {
    std::vector<Store> ordinary_stores;
    Store readme_entries;
    bool has_readme_store = false;

    for (std::size_t i = 0; i < sources.size(); ++i) {
        const std::string filtered = WithoutEofMarker(sources[i]);
        if (i == readme_source_index) {
            if (!ParseReadmeEntries(filtered, readme_entries)) return false;
            has_readme_store = true;
            continue;
        }

        Store current;
        std::istringstream input(filtered);
        if (!gta3::parse_from_stream()(current, input)) return false;
        current.set_as_ready(true);
        ordinary_stores.push_back(std::move(current));
    }

    Store merged;
    if (!vcs_data_dominance::MergeStores(
            ordinary_stores, default_source_index,
            has_readme_store ? &readme_entries : nullptr, merged))
        return false;

    std::ostringstream output;
    std::string line;
    for (const auto& item : merged.container()) {
        if (!Store::getline(item.first, item.second, line)) return false;
        output << line << '\n';
    }
    output << "ENDWEAPONDATA\n";

    if (!output.good()) return false;
    output_text = output.str();
    return true;
}

inline bool MergeFiles(
    const std::vector<std::string>& source_paths,
    const std::string& output_path,
    std::size_t readme_source_index = vcs_data_dominance::kNoSource,
    std::size_t default_source_index = 0) {
    std::vector<Store> ordinary_stores;
    Store readme_entries;
    bool has_readme_store = false;
    std::size_t compact_default_index = vcs_data_dominance::kNoSource;

    for (std::size_t i = 0; i < source_paths.size(); ++i) {
        if (i == readme_source_index) {
            std::ifstream readme_file(source_paths[i].c_str(), std::ios::binary);
            if (!readme_file) continue;
            std::ostringstream readme_text;
            readme_text << readme_file.rdbuf();
            if (!readme_file.good() && !readme_file.eof()) continue;
            if (!ParseReadmeEntries(
                    WithoutEofMarker(readme_text.str()), readme_entries))
                continue;
            has_readme_store = true;
            continue;
        }

        Store current;
        bool parsed = false;
        std::ifstream input_file(source_paths[i].c_str(), std::ios::binary);
        if (input_file) {
            std::ostringstream source;
            source << input_file.rdbuf();
            if (input_file.good() || input_file.eof()) {
                std::istringstream input(WithoutEofMarker(source.str()));
                parsed = gta3::parse_from_stream()(current, input);
            }
        }
        vcs_data_dominance::AppendSourceStore(
            ordinary_stores, current, parsed, i,
            default_source_index, compact_default_index);
    }

    if (ordinary_stores.empty()) return false;

    Store merged;
    if (!vcs_data_dominance::MergeStores(
            ordinary_stores, compact_default_index,
            has_readme_store ? &readme_entries : nullptr, merged) ||
        merged.container().empty())
        return false;

    std::ofstream output(output_path.c_str(), std::ios::binary | std::ios::trunc);
    if (!output) return false;

    std::string line;
    for (const auto& item : merged.container()) {
        if (!Store::getline(item.first, item.second, line)) return false;
        output << line << '\n';
    }
    output << "ENDWEAPONDATA\n";

    output.flush();
    if (!output) return false;
    output.close();
    return !output.fail();
}

} // namespace vcs_weapon_merge
