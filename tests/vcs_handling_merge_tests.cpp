#include "../plugins/vcs/std.vcsfs/vcs_handling_merge.hpp"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "; VCS handling data\n"
        "infernus 100 200 0.3 1 2 3 80 0.8 0.9 0.5 5 180 20 1 F P 10 0.5 0 35 1.0 0.1 0.2 0.3 -0.2 0.5 0.4 0.2 1.5 10000 0x1234 1 2\n"
        "% infernus 1 2 3 4 5 6 7 8 9 10 11 12 13 14\n"
        "! infernus 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15\n"
        "$ infernus 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19\n"
        ";the end\n";

    const std::string mod =
        "INFERNUS 110 210 0.4 2 3 4 81 0.9 0.8 0.6 6 190 21 2 F P 11 0.6 1 36 1.1 0.2 0.3 0.4 -0.3 0.6 0.5 0.3 1.6 11000 0x5678 2 3\n"
        "% infernus 2 3 4 5 6 7 8 9 10 11 12 13 14 15\n"
        "! infernus 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n"
        "$ infernus 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20\n"
        "newcar 90 190 0.2 1 1 1 70 0.7 0.8 0.4 4 170 19 1 F P 9 0.4 0 34 0.9 0.1 0.1 0.2 -0.1 0.4 0.3 0.1 1.4 9000 0x1111 1 1\n"
        ";the end\n";

    assert(vcs_handling_merge::IsValidLine("infernus 100 200 0.3 1 2 3 80 0.8 0.9 0.5 5 180 20 1 F P 10 0.5 0 35 1.0 0.1 0.2 0.3 -0.2 0.5 0.4 0.2 1.5 10000 0x1234 1 2"));
    assert(vcs_handling_merge::IsValidLine("% infernus 1 2 3 4 5 6 7 8 9 10 11 12 13 14"));
    assert(vcs_handling_merge::IsValidLine("! infernus 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15"));
    assert(vcs_handling_merge::IsValidLine("$ infernus 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19"));
    assert(!vcs_handling_merge::IsValidLine("This is an ordinary README sentence"));

    std::string merged;
    assert(vcs_handling_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("INFERNUS 110") != std::string::npos);
    assert(merged.find("infernus 100") == std::string::npos);
    assert(merged.find("newcar 90") != std::string::npos);
    assert(merged.find("% infernus 2") != std::string::npos);
    assert(merged.find("! infernus 2") != std::string::npos);
    assert(merged.find("$ infernus 2") != std::string::npos);
    const std::size_t mainRecord = merged.find("INFERNUS 110");
    const std::size_t boatRecord = merged.find("% infernus 2");
    const std::size_t bikeRecord = merged.find("! infernus 2");
    const std::size_t flyingRecord = merged.find("$ infernus 2");
    assert(mainRecord < boatRecord && boatRecord < bikeRecord && bikeRecord < flyingRecord);

    const std::size_t eof = merged.find(";the end");
    assert(eof != std::string::npos);
    assert(merged.find(";the end", eof + 8) == std::string::npos);

    // Missing stock handling data must retain its own default-store slot.
    // Two conflicting custom stores tie and the first store wins. Cloning the
    // first mod instead would double its count and let the less-common second
    // vehicle record incorrectly win.
    const std::string missing_base = "vcs_handling_missing_default_base.tmp";
    const std::string mod_a_path = "vcs_handling_missing_default_a.tmp";
    const std::string mod_b1_path = "vcs_handling_missing_default_b1.tmp";
    const std::string mod_b2_path = "vcs_handling_missing_default_b2.tmp";
    const std::string output_path = "vcs_handling_missing_default_merged.tmp";
    std::remove(missing_base.c_str());
    std::remove(output_path.c_str());

    const auto write_test_file = [](const std::string& path, const std::string& text) {
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
        file << text;
        file.flush();
        return file.good();
    };
    const std::string handling_a =
        "INFERNUS 110 210 0.4 2 3 4 81 0.9 0.8 0.6 6 190 21 2 F P 11 0.6 1 36 1.1 0.2 0.3 0.4 -0.3 0.6 0.5 0.3 1.6 11000 0x5678 2 3\n";
    const std::string handling_b =
        "INFERNUS 120 220 0.5 3 4 5 82 1.0 0.7 0.7 7 200 22 3 F P 12 0.7 2 37 1.2 0.3 0.4 0.5 -0.4 0.7 0.6 0.4 1.7 12000 0x6789 3 4\n";
    assert(write_test_file(mod_a_path, handling_a));
    assert(write_test_file(mod_b1_path, handling_b));
    assert(write_test_file(mod_b2_path, handling_b));
    assert(vcs_handling_merge::MergeFiles(
        {missing_base, mod_a_path, mod_b1_path, mod_b2_path}, output_path));

    std::ifstream merged_file(output_path.c_str(), std::ios::binary);
    const std::string merged_from_files(
        (std::istreambuf_iterator<char>(merged_file)),
        std::istreambuf_iterator<char>());
    assert(merged_from_files.find("INFERNUS 120") != std::string::npos);
    assert(merged_from_files.find("INFERNUS 110") == std::string::npos);

    std::remove(mod_a_path.c_str());
    std::remove(mod_b1_path.c_str());
    std::remove(mod_b2_path.c_str());
    std::remove(output_path.c_str());

    return 0;
}
