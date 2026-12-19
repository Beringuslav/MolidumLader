#pragma once

// VCS IDE merge traits derived from the original Mod Loader std.data IDE
// merger. VCS uses the VC-style section/key model with VCS-specific OBJS
// and CARS row variants, so GTA III/VC/SA game-version wrappers are resolved
// here to the actual VCS row layouts.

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

namespace vcs_ide_merge {

using boost::optional;

using objs0e = std::tuple<real_t, int>;
using objs1e = std::tuple<int, real_t, int>;
using objs2e = std::tuple<int, real_t, real_t, int>;
using objs3e = std::tuple<int, real_t, real_t, real_t, int>;

using tobj0e = std::tuple<objs0e, int16_t, int16_t>;
using tobj1e = std::tuple<objs1e, int16_t, int16_t>;
using tobj2e = std::tuple<objs2e, int16_t, int16_t>;
using tobj3e = std::tuple<objs3e, int16_t, int16_t>;

using vc3fx4e = std::tuple<texname, texname, real_t, real_t, real_t, real_t,
                           int, int, int, int, int>;
using vc3fx1e = std::tuple<int, vec3, real_t>;
using vc3fx2e = std::tuple<int, vec3, int>;
using vc3fx3e = std::tuple<int, vec3, vec3>;

using VcsObjs = data_slice<int, modelname, texname,
    either<objs3e, objs2e, objs1e, objs0e>>;
using VcsTobj = data_slice<int, modelname, texname,
    either<tobj3e, tobj2e, tobj1e, tobj0e>>;
using VcsHier = data_slice<int, modelname, texname, dummy_value, animname, real_t>;
using VcsWeap = data_slice<int, modelname, texname, animname, int, real_t, dummy_value, int>;
using VcsCars = data_slice<int, modelname, texname, std::string, std::string,
    labelname, animname, std::string, int, int, hex<uint32_t>, dummy_value,
    int, real_t, real_t, real_t>;
using VcsPeds = data_slice<int, modelname, texname, std::string, std::string,
    std::string, hex<uint32_t>, std::tuple<animname, int, int>>;
using Vcs2dfx = data_slice<int, vec3, std::tuple<int16_t, int16_t, int16_t, int>,
    int, optional<either<vc3fx4e, vc3fx3e, vc3fx2e, vc3fx1e>>>;

struct Traits : gta3::data_traits {
    static const bool has_sections = true;
    static const bool per_line_section = false;
    static const bool is_reversed_kv = false;

    using key_type = either<int, std::tuple<int, vec3, int>>;
    using value_type = gta3::data_section<
        VcsObjs, VcsTobj, VcsHier, VcsWeap, VcsCars, VcsPeds, Vcs2dfx>;

    static const gta3::section_info* sections() {
        static const auto section_list = gta3::make_section_info(
            "objs", "tobj", "hier", "weap", "cars", "peds", "2dfx");
        return section_list.data();
    }

    struct key_from_value_visitor : gta3::data_section_visitor<key_type> {
        key_type operator()(const Vcs2dfx& slice) const {
            return std::make_tuple(get<0>(slice), get<1>(slice), get<3>(slice));
        }

        template<class T>
        key_type operator()(const T& slice) const {
            return static_cast<int>(get<0>(slice));
        }

        key_type operator()(const either_blank&) const {
            throw std::invalid_argument("VCS IDE merger received an empty section.");
        }
    };

    key_type key_from_value(const value_type& value) {
        key_from_value_visitor visitor;
        return value.apply_visitor(visitor);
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

} // namespace vcs_ide_merge
