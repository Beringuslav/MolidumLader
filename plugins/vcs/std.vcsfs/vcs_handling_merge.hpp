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
#include "vcs_data_dominance.hpp"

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

struct VehicleBundle {
    bool has_main = false;
    bool has_boat = false;
    bool has_bike = false;
    bool has_plane = false;
    Value main;
    Value boat;
    Value bike;
    Value plane;

    bool operator==(const VehicleBundle& other) const {
        return has_main == other.has_main &&
            has_boat == other.has_boat &&
            has_bike == other.has_bike &&
            has_plane == other.has_plane &&
            (!has_main || main == other.main) &&
            (!has_boat || boat == other.boat) &&
            (!has_bike || bike == other.bike) &&
            (!has_plane || plane == other.plane);
    }
};

using VehicleMap = std::map<std::size_t, VehicleBundle>;

inline VehicleMap BuildVehicleMap(const Store& source) {
    VehicleMap vehicles;
    for (const auto& item : source.container()) {
        VehicleBundle& vehicle = vehicles[item.first.second];
        switch (item.first.first) {
        case 0:
            vehicle.main = item.second;
            vehicle.has_main = true;
            break;
        case 1:
            vehicle.boat = item.second;
            vehicle.has_boat = true;
            break;
        case 2:
            vehicle.bike = item.second;
            vehicle.has_bike = true;
            break;
        case 3:
            vehicle.plane = item.second;
            vehicle.has_plane = true;
            break;
        default:
            break;
        }
    }

    // Match handling_traits::premerge(): boat/bike/plane records are attached
    // to a main vehicle record; orphaned non-main records are not independent.
    for (auto it = vehicles.begin(); it != vehicles.end();) {
        if (!it->second.has_main)
            it = vehicles.erase(it);
        else
            ++it;
    }
    return vehicles;
}

inline bool WriteHandlingRecord(
    int section, std::size_t model_hash, const Value& value,
    std::ostream& output) {
    const Traits::key_type key(section, model_hash);
    std::string line;
    if (!Store::getline(key, value, line)) return false;
    output << line << '\n';
    return output.good();
}

inline bool WriteGroupedRecords(const VehicleMap& vehicles, std::ostream& output) {
    for (const auto& item : vehicles) {
        const VehicleBundle& vehicle = item.second;
        if (!vehicle.has_main ||
            !WriteHandlingRecord(0, item.first, vehicle.main, output))
            return false;
        if (vehicle.has_boat &&
            !WriteHandlingRecord(1, item.first, vehicle.boat, output))
            return false;
        if (vehicle.has_bike &&
            !WriteHandlingRecord(2, item.first, vehicle.bike, output))
            return false;
        if (vehicle.has_plane &&
            !WriteHandlingRecord(3, item.first, vehicle.plane, output))
            return false;
    }
    return output.good();
}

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

inline bool MergeVehicleStores(
    const std::vector<Store>& ordinary_stores,
    std::size_t default_source_index,
    const Store* readme_entries,
    VehicleMap& merged) {
    if (ordinary_stores.empty()) return false;

    std::vector<VehicleMap> vehicle_stores;
    vehicle_stores.reserve(ordinary_stores.size() + 1);
    std::size_t ready_default_index = vcs_data_dominance::kNoSource;
    for (std::size_t i = 0; i < ordinary_stores.size(); ++i) {
        if (!ordinary_stores[i].ready())
            continue;
        if (i == default_source_index)
            ready_default_index = vehicle_stores.size();
        vehicle_stores.push_back(BuildVehicleMap(ordinary_stores[i]));
    }

    // MakeReadmeStore clones store.front(), even when the stock file is absent.
    if (ordinary_stores.size() > 1 ||
        (readme_entries && !readme_entries->container().empty())) {
        Store readme_store = ordinary_stores.front();
        if (readme_entries && !readme_entries->container().empty())
            readme_store.force_merge(*readme_entries);
        readme_store.set_as_ready(true);
        readme_store.set_as_default(false);
        vehicle_stores.push_back(BuildVehicleMap(readme_store));
    }

    return vcs_data_dominance::SelectDominantMaps(
        vehicle_stores, ready_default_index, merged);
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

    VehicleMap merged;
    if (!MergeVehicleStores(
            ordinary_stores, default_source_index,
            has_readme_store ? &readme_entries : nullptr, merged))
        return false;

    std::ostringstream output;
    if (!WriteGroupedRecords(merged, output)) return false;
    output << ";the end\n";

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

    VehicleMap merged;
    if (!MergeVehicleStores(
            ordinary_stores, compact_default_index,
            has_readme_store ? &readme_entries : nullptr, merged) ||
        merged.empty())
        return false;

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
