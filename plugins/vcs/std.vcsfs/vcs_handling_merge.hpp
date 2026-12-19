#pragma once

// VCS handling.cfg merger. VCS uses model names (not GTA handling names) and
// has four record families: car, boat (%), bike (!) and flying ($). Keep the
// complete VCS-specific column payload intact while applying the original
// Mod Loader's section + case-insensitive model-name merge key.

#include <array>
#include <cstdlib>
#include <fstream>
#include <list>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "vcs_data_common.hpp"

namespace vcs_handling_merge {

using Value = data_slice<std::string, std::list<std::string>>;

struct Traits : gta3::data_traits {
    static const bool has_sections = false;
    static const bool per_line_section = false;
    static const bool is_reversed_kv = false;

    using key_type = std::pair<int, std::size_t>;
    using value_type = Value;

    key_type key_from_value(const value_type& value) {
        const std::string& first = get<0>(value);
        if (first == "%" || first == "!" || first == "$") {
            const auto& fields = get<1>(value);
            if (fields.empty())
                throw std::invalid_argument("VCS handling record has no model name");
            const int section = first == "%" ? 1 : (first == "!" ? 2 : 3);
            return key_type(section, hash_model(fields.front()));
        }
        return key_type(0, hash_model(first));
    }
};

using Store = gta3::data_store<Traits,
    std::map<typename Traits::key_type, typename Traits::value_type>>;

using Entry = typename Store::container_type::value_type;

inline bool WriteGroupedRecords(const Store& store, std::ostream& output) {
    std::map<std::size_t, std::array<const Entry*, 4>> groups;
    for (const auto& item : store.container()) {
        const int section = item.first.first;
        if (section < 0 || section >= 4) return false;
        auto inserted = groups.emplace(
            item.first.second, std::array<const Entry*, 4>{});
        inserted.first->second[static_cast<std::size_t>(section)] = &item;
    }

    std::string line;
    for (const auto& group : groups) {
        for (const Entry* entry : group.second) {
            if (!entry) continue;
            if (!Store::getline(entry->first, entry->second, line)) return false;
            output << line << '\n';
        }
    }
    return output.good();
}

inline bool IsNumericToken(const std::string& token) {
    char* end = nullptr;
    std::strtod(token.c_str(), &end);
    return end != token.c_str() && end && *end == '\0';
}

inline bool IsUnsignedToken(const std::string& token) {
    char* end = nullptr;
    std::strtoull(token.c_str(), &end, 16);
    return end != token.c_str() && end && *end == '\0';
}

inline bool IsNumericRange(
    const std::vector<std::string>& fields, std::size_t first, std::size_t last) {
    for (std::size_t i = first; i <= last; ++i)
        if (!IsNumericToken(fields[i])) return false;
    return true;
}

inline bool IsValidLine(const std::string& line) {
    std::istringstream input(line);
    std::vector<std::string> fields;
    std::string field;
    while (input >> field) fields.push_back(field);
    if (fields.empty()) return false;

    if (fields[0] == "%") {
        return fields.size() == 16 && IsNumericRange(fields, 2, 15);
    }
    if (fields[0] == "!") {
        return fields.size() == 17 && IsNumericRange(fields, 2, 16);
    }
    if (fields[0] == "$") {
        return fields.size() == 21 && IsNumericRange(fields, 2, 20);
    }
    if (fields[0][0] == ';' || fields[0][0] == '#') return false;
    if (fields.size() != 34 || fields[15].size() != 1 || fields[16].size() != 1)
        return false;
    return IsNumericRange(fields, 1, 14) &&
        IsNumericRange(fields, 17, 30) &&
        IsUnsignedToken(fields[31]) &&
        IsNumericRange(fields, 32, 33);
}

inline std::string WithoutEofMarker(const std::string& source) {
    std::istringstream input(source);
    std::ostringstream filtered;
    std::string line;
    while (std::getline(input, line)) {
        const std::size_t first = line.find_first_not_of(" \t\r");
        if (first != std::string::npos &&
            line.compare(first, 8, ";the end") == 0) continue;
        filtered << line << '\n';
    }
    return filtered.str();
}

inline bool MergeTexts(
    const std::vector<std::string>& sources, std::string& output_text) {
    Store merged;

    for (const std::string& source : sources) {
        Store current;
        const std::string filtered = WithoutEofMarker(source);
        std::istringstream input(filtered);
        if (!gta3::parse_from_stream()(current, input)) return false;
        merged.force_merge(current);
    }

    std::ostringstream output;
    if (!WriteGroupedRecords(merged, output)) return false;
    output << ";the end\n";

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
        std::ifstream input_file(source_path.c_str(), std::ios::binary);
        if (!input_file) continue;
        std::ostringstream source;
        source << input_file.rdbuf();
        if (!input_file.good() && !input_file.eof()) continue;

        Store current;
        const std::string filtered = WithoutEofMarker(source.str());
        std::istringstream input(filtered);
        if (!gta3::parse_from_stream()(current, input)) continue;
        merged.force_merge(current);
        loaded_any = true;
    }

    if (!loaded_any || merged.container().empty()) return false;

    std::ofstream output(output_path.c_str(), std::ios::binary | std::ios::trunc);
    if (!output) return false;

    if (!WriteGroupedRecords(merged, output)) return false;
    output << ";the end\n";

    output.flush();
    if (!output) return false;
    output.close();
    return !output.fail();
}

} // namespace vcs_handling_merge
