#include "../plugins/vcs/std.vcsfs/vcs_particle_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "; VCS particle data\n"
        "FIREBALL 1 2 3 4 5 6 7 8 9 10\n"
        "WATER 6 7 8 9 10 11\n"
        ";the end\n";

    const std::string mod =
        "FIREBALL 10 11 12 13 14 15 16 17 18 19\n"
        "WATER 6 7 8 9 10 11\n"
        "NEWPARTICLE 20 21 22 23 24 25 26 27\n"
        ";the end\n";

    std::string merged;
    assert(vcs_particle_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("FIREBALL 10") != std::string::npos);
    assert(merged.find("FIREBALL 1 2 3") == std::string::npos);
    assert(merged.find("WATER 6") != std::string::npos);
    assert(merged.find("NEWPARTICLE 20") != std::string::npos);

    const std::size_t eof = merged.find(";the end");
    assert(eof != std::string::npos);
    assert(merged.find(";the end", eof + 8) == std::string::npos);

    return 0;
}
