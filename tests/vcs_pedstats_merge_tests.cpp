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

    // A missing stock file still occupies the default store slot upstream.
    // With no default values, two conflicting custom stores tie and the first
    // store wins. Cloning the first mod instead would double its count and let
    // the less-common second value incorrectly win.
    const std::string missing_base = "vcs_pedstats_missing_default_base.tmp";
    const std::string mod_a_path = "vcs_pedstats_missing_default_a.tmp";
    const std::string mod_b1_path = "vcs_pedstats_missing_default_b1.tmp";
    const std::string mod_b2_path = "vcs_pedstats_missing_default_b2.tmp";
    const std::string output_path = "vcs_pedstats_missing_default_merged.tmp";
    std::remove(missing_base.c_str());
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
    assert(write_test_file(mod_b1_path, value_b));
    assert(write_test_file(mod_b2_path, value_b));
    assert(vcs_pedstats_merge::MergeFiles(
        {missing_base, mod_a_path, mod_b1_path, mod_b2_path}, output_path));

    std::ifstream merged_file(output_path.c_str(), std::ios::binary);
    const std::string merged_from_files(
        (std::istreambuf_iterator<char>(merged_file)),
        std::istreambuf_iterator<char>());
    assert(merged_from_files.find("CIVMALE 120") != std::string::npos);
    assert(merged_from_files.find("CIVMALE 100") == std::string::npos);

    std::remove(mod_a_path.c_str());
    std::remove(mod_b1_path.c_str());
    std::remove(mod_b2_path.c_str());
    std::remove(output_path.c_str());

    return 0;
}
