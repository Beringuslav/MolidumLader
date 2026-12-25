#pragma once

// VCS ped.dat merger ported from the original Mod Loader ped_traits.
// VCS uses the III/VC-style Threat/Avoid relationships and the five-float
// ped-type record; it does not use the SA-only relationship layout.

#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "vcs_data_common.hpp"
#include "vcs_data_dominance.hpp"

namespace vcs_ped_merge {
enum class PedRelationship : std::uint8_t {
    None,
    Threat,
    Avoid
};
}

template<>
struct enum_map<vcs_ped_merge::PedRelationship> {
    static std::map<std::string, vcs_ped_merge::PedRelationship>& map() {
        static std::map<std::string, vcs_ped_merge::PedRelationship> values = {
            {"Threat", vcs_ped_merge::PedRelationship::Threat},
            {"Avoid", vcs_ped_merge::PedRelationship::Avoid}
        };
        return values;
    }
};

namespace vcs_ped_merge {

using RelationshipRecord = std::tuple<PedRelationship, std::set<std::string>>;
using PedTypeRecord = std::tuple<std::string, pack<real_t, 5>>;
using Value = data_slice<either<RelationshipRecord, PedTypeRecord>>;

struct Traits : gta3::data_traits {
    static const bool has_sections = false;
    static const bool per_line_section = false;
    static const bool is_reversed_kv = false;

    using key_type = std::pair<std::size_t, PedRelationship>;
    using value_type = Value;

    struct KeyVisitor : gta3::data_section_visitor<key_type> {
        Traits& traits;

        explicit KeyVisitor(Traits& owner) : traits(owner) {}

        key_type operator()(const RelationshipRecord& record) const {
            return key_type(traits.pedtype, std::get<0>(record));
        }

        key_type operator()(const PedTypeRecord& record) const {
            traits.pedtype = modloader::hash(std::get<0>(record));
            return key_type(traits.pedtype, PedRelationship::None);
        }

        key_type operator()(const either_blank&) const {
            throw std::invalid_argument("blank VCS ped.dat record");
        }
    };

    key_type key_from_value(const value_type& value) {
        KeyVisitor visitor(*this);
        return get<0>(value).apply_visitor(visitor);
    }

    std::size_t pedtype = 0;
};

using Store = gta3::data_store<Traits,
    std::map<typename Traits::key_type, typename Traits::value_type>>;

inline bool MergeTexts(
    const std::vector<std::string>& sources, std::string& output_text) {
    std::vector<Store> stores; stores.reserve(sources.size());
    for (const std::string& source : sources) {
        
        std::istringstream input(source);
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
        const bool parsed =
            gta3::parse_from_file()(current, source_paths[i].c_str());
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
    
    output.flush(); if (!output) return false; output.close(); return !output.fail();
}

} // namespace vcs_ped_merge
