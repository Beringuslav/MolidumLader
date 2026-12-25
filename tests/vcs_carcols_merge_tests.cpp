#include "../plugins/vcs/std.vcsfs/vcs_carcols_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "col\n"
        "15.15.15\n"
        "202.202.202\n"
        "end\n"
        "car\n"
        "autogyro, -15,-16, -15,-16\n"
        "admiral, 10,10, 74,74\n"
        "biplane, -15,-16, -15,-16\n"
        "end\n";

    const std::string mod =
        "col\n"
        "0.0.255\n"
        "255.255.255\n"
        "end\n"
        "car\n"
        "autogyro, 1,2\n"
        "newcar, 3,4\n"
        "end\n";

    std::string merged;
    assert(vcs_carcols_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("0 0 255") != std::string::npos);
    assert(merged.find("255 255 255") != std::string::npos);
    assert(merged.find("15 15 15") == std::string::npos);
    assert(merged.find("202 202 202") == std::string::npos);
    assert(merged.find("autogyro 1 2") != std::string::npos);
    assert(merged.find("autogyro -15 -16") == std::string::npos);
    assert(merged.find("biplane -15 -16 -15 -16") == std::string::npos);
    assert(merged.find("admiral 10 10 74 74") == std::string::npos);
    assert(merged.find("newcar 3 4") != std::string::npos);

    const std::string readme = "car\nreadme_car, 7,8\nend\n";
    std::string with_readme;
    assert(vcs_carcols_merge::MergeTexts({stock, mod, readme}, with_readme, 2));
    assert(with_readme.find("readme_car 7 8") != std::string::npos);
    assert(with_readme.find("biplane -15 -16 -15 -16") == std::string::npos);

    return 0;
}
