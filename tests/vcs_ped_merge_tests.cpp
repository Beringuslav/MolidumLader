#include "../plugins/vcs/std.vcsfs/vcs_ped_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "# VCS ped relationships\n"
        "CIVMALE 1.0 2.0 3.0 4.0 5.0\n"
        "Threat COP GANG1\n"
        "Avoid CIVFEMALE\n"
        "CIVFEMALE 2.0 3.0 4.0 5.0 6.0\n"
        "Threat GANG2\n";

    const std::string mod =
        "CIVMALE 6.0 7.0 8.0 9.0 10.0\n"
        "Threat COP\n"
        "COP 3.0 4.0 5.0 6.0 7.0\n"
        "Avoid CIVMALE\n";

    std::string merged;
    assert(vcs_ped_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("CIVMALE 6") != std::string::npos);
    assert(merged.find("CIVMALE 1") == std::string::npos);
    assert(merged.find("Threat COP") != std::string::npos);
    assert(merged.find("Threat COP GANG1") == std::string::npos);
    assert(merged.find("Avoid CIVFEMALE") == std::string::npos);
    assert(merged.find("Avoid CIVMALE") != std::string::npos);
    assert(merged.find("CIVFEMALE 2") == std::string::npos);
    assert(merged.find("COP 3") != std::string::npos);
    assert(merged.find("Threat GANG2") == std::string::npos);

    return 0;
}
