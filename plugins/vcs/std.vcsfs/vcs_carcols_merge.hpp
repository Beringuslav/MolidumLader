#pragma once

// VCS carcols merger based on the original Mod Loader std.data carcols trait.
// VCS car assignments contain signed sentinel colour IDs (for example -15/-16),
// so the pair fields are signed 16-bit values rather than the unsigned VC/SA
// layout used by the unmodified upstream trait.

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>
#include <boost/optional.hpp>

#include <datalib.hpp>
#include <utility.hpp>

namespace vcs_carcols_merge {

using boost::optional;

using Col = data_slice<rgb, optional<udata<int>>>;
using Car = data_slice<modelname,
    std::vector<std::tuple<int16_t, int16_t>>>;

struct Traits : gta3::data_traits {
    static const bool has_sections = true;
    static const bool per_line_section = false;
    static const bool is_reversed_kv = false;

    using key_type = std::pair<bool, std::size_t>;
    using value_type = gta3::data_section<Col, Car>;

    std::size_t colindex = 0;

    static const gta3::section_info* sections() {
        static const auto section_list = gta3::make_section_info("col", "car");
        return section_list.data();
    }

    static const gta3::section_info* ColSection() {
        static const auto* section = gta3::section_info::by_name(sections(), "col");
        return section;
    }

    struct key_from_value_visitor : gta3::data_section_visitor<std::size_t> {
        template<class T>
        std::size_t operator()(const T& slice) const {
            return hash_model(get<0>(slice));
        }

        std::size_t operator()(const Col& slice) const {
            return static_cast<std::size_t>(get(get<1>(slice).get()));
        }

        std::size_t operator()(const either_blank&) const {
            throw std::invalid_argument("VCS carcols merger received an empty section.");
        }
    };

    key_type key_from_value(const value_type& value) {
        key_from_value_visitor visitor;
        return key_type(value.section() != ColSection(),
            value.apply_visitor(visitor));
    }

    template<class StoreType>
    static bool setbyline(
        StoreType& store,
        value_type& data,
        const gta3::section_info* section,
        const std::string& line) {
        std::string adjusted_line;
        const std::string* line_to_parse = &line;

        if (section == ColSection()) {
            adjusted_line = line;
            std::replace(adjusted_line.begin(), adjusted_line.end(), '.', ' ');
            line_to_parse = &adjusted_line;
        }

        if (!gta3::data_traits::setbyline(
                store, data, section, *line_to_parse))
            return false;

        if (section == ColSection()) {
            data.get_slice<Col>().set<1>(
                make_udata<int>(static_cast<int>(store.traits().colindex++)));
        }
        return true;
    }
};

using Store = gta3::data_store<Traits,
    std::map<typename Traits::key_type, typename Traits::value_type>>;

template<class Stream>
bool WriteStore(const Store& store, Stream& output) {
    const gta3::section_info* current_section = nullptr;
    std::string line;

    for (const auto& item : store.container()) {
        const gta3::section_info* section =
            Store::section_by_kv(item.first, item.second);
        if (section != current_section) {
            if (current_section) output << "end\n";
            if (!section) return false;
            output << section->name << '\n';
            current_section = section;
        }

        if (Store::getline(item.first, item.second, line))
            output << line << '\n';
    }

    if (current_section) output << "end\n";
    return output.good();
}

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
    if (!WriteStore(merged, output)) return false;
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
    if (!WriteStore(merged, output)) return false;
    output.flush();
    if (!output) return false;
    output.close();
    return !output.fail();
}

} // namespace vcs_carcols_merge
