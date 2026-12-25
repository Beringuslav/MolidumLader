#include "../plugins/vcs/std.vcsfs/vcs_pedstats_merge.hpp"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "# VCS pedstats\n"
        "CIVMALE 100.0 10.0 1 2 3 4 5.0 6.0 7\n"
        "CIVFEMALE 80.0 9.0 0 1 2 3 4.0 5.0 6\n"
        "COP 90.0 8.0 1 1 1 1 3.0 4.0 5\n";

    const std::string mod =
        "CIVMALE 120.0 11.0 4 3 2 1 7.0 8.0 9\n"
        "CIVFEMALE 80.0 9.0 0 1 2 3 4.0 5.0 6\n"
        "COP 90.0 8.0 1 1 1 1 3.0 4.0 5\n"
        "GANG1 75.0 6.0 2 2 2 2 2.0 3.0 4\n";

    std::string merged;
    assert(vcs_pedstats_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("CIVMALE 120") != std::string::npos);
    assert(merged.find("CIVMALE 100") == std::string::npos);
    assert(merged.find("CIVFEMALE 80") != std::string::npos);
    assert(merged.find("COP 90") != std::string::npos);
    assert(merged.find("GANG1 75") != std::string::npos);

    const std::size_t male = merged.find("CIVMALE 120");
    const std::size_t female = merged.find("CIVFEMALE 80");
    const std::size_t cop = merged.find("COP 90");
    const std::size_t gang = merged.find("GANG1 75");
    assert(male < female && female < cop && cop < gang);

    // With no stock file, the first mod is store.front() upstream. The README
    // store clones it, so the first value has weight two; the less-common
    // conflicting value from the second mod is dominant.
    const std::string mod_a_path = "vcs_pedstats_missing_default_a.tmp";
    const std::string mod_b_path = "vcs_pedstats_missing_default_b.tmp";
    const std::string output_path = "vcs_pedstats_missing_default_merged.tmp";
    std::remove(output_path.c_str());

    const auto write_test_file = [](const std::string& path, const std::string& text) {
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
        file << text;
        return file.good();
    };
    const std::string value_a =
        "CIVMALE 100.0 10.0 1 2 3 4 5.0 6.0 7\n";
    const std::string value_b =
        "CIVMALE 120.0 11.0 4 3 2 1 7.0 8.0 9\n";
    assert(write_test_file(mod_a_path, value_a));
    assert(write_test_file(mod_b_path, value_b));
    assert(vcs_pedstats_merge::MergeFiles(
        {mod_a_path, mod_b_path}, output_path,
        vcs_data_dominance::kNoSource));

    std::ifstream merged_file(output_path.c_str(), std::ios::binary);
    const std::string merged_from_files(
        (std::istreambuf_iterator<char>(merged_file)),
        std::istreambuf_iterator<char>());
    assert(merged_from_files.find("CIVMALE 120") != std::string::npos);
    assert(merged_from_files.find("CIVMALE 100") == std::string::npos);

    // An existing but unreadable first source remains store.front(). It is
    // ignored by dominance, but the README clone must still copy that empty
    // first slot rather than the first successfully parsed mod.
    {
        using Store = vcs_pedstats_merge::Store;
        Store first_unready;
        Store first_mod;
        Store second_mod;
        std::istringstream first_input(value_a);
        std::istringstream second_input(value_b);
        assert(gta3::parse_from_stream()(first_mod, first_input));
        assert(gta3::parse_from_stream()(second_mod, second_input));
        first_mod.set_as_ready(true);
        second_mod.set_as_ready(true);
        std::vector<Store> source_stores;
        source_stores.push_back(first_unready);
        source_stores.push_back(first_mod);
        source_stores.push_back(second_mod);
        Store merged_store;
        assert(vcs_data_dominance::MergeStores(
            source_stores, vcs_data_dominance::kNoSource,
            nullptr, merged_store));
        std::string merged_line;
        assert(Store::getline(0, merged_store.container().at(0), merged_line));
        assert(merged_line.find("CIVMALE 100") != std::string::npos);
    }

    std::remove(mod_a_path.c_str());
    std::remove(mod_b_path.c_str());
    std::remove(output_path.c_str());

    return 0;
}
