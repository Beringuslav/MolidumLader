#include "../plugins/vcs/std.vcsfs/vcs_surface_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "; surface adhesion table\n"
        "Rubber 0.8\n"
        "Hard 0.7 0.8\n"
        "Road 0.6 0.7 0.8\n";

    const std::string mod =
        "Rubber 1.0\n"
        "Hard 0.7 0.8\n"
        "Road 0.5 0.5 0.5\n"
        "Sand 0.4\n";

    std::string merged;
    assert(vcs_surface_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("_ 1") != std::string::npos);
    assert(merged.find("_ 0.7 0.8") != std::string::npos);
    assert(merged.find("_ 0.5 0.5 0.5") != std::string::npos);
    assert(merged.find("_ 0.4") != std::string::npos);
    assert(merged.find("_ 0.6 0.7 0.8") == std::string::npos);

    return 0;
}
