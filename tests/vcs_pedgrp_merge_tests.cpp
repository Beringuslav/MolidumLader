#include "../plugins/vcs/std.vcsfs/vcs_pedgrp_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "# VCS pedestrian groups\n"
        "cop, swat, fbi, army, medic, fireman, taxi, bus, police, paramedic, gang1, gang2, gang3, gang4, gang5, gang6\n"
        "gang1, gang2, gang3, gang4, gang5, gang6, gang7, gang8, gang9, gang10, gang11, gang12, gang13, gang14, gang15, gang16\n";

    const std::string mod =
        "cop_mod, swat_mod, fbi_mod, army_mod, medic, fireman, taxi, bus, police, paramedic, gang1, gang2, gang3, gang4, gang5, gang6\n"
        "gang1, gang2, gang3, gang4, gang5, gang6, gang7, gang8, gang9, gang10, gang11, gang12, gang13, gang14, gang15, gang16\n"
        "newped1, newped2, newped3, newped4, newped5, newped6, newped7, newped8, newped9, newped10, newped11, newped12, newped13, newped14, newped15, newped16\n";

    std::string merged;
    assert(vcs_pedgrp_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("cop_mod") != std::string::npos);
    assert(merged.find("swat_mod") != std::string::npos);
    assert(merged.find("gang1") != std::string::npos);
    assert(merged.find("newped1") != std::string::npos);
    assert(merged.find("cop,") == std::string::npos);

    const std::size_t first = merged.find("cop_mod");
    const std::size_t second = merged.find("gang1");
    const std::size_t third = merged.find("newped1");
    assert(first < second && second < third);

    return 0;
}
