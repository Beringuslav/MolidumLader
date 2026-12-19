#include "../plugins/vcs/std.vcsfs/vcs_pedstats_merge.hpp"

#include <cassert>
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

    return 0;
}
