#include "../plugins/vcs/std.vcsfs/vcs_ide_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "objs\n"
        "310 hash_00000000, generic, 1, 80, 0\n"
        "320, wheel_rim, generic, 2, 20, 70, 0\n"
        "end\n"
        "peds\n"
        "0 null generic PLAYER1, STAT_PLAYER, player, 0, null, 9, 9\n"
        "end\n"
        "cars\n"
        "170 6atv, 6atv, car, HANDLING, 6WEELAT, null, ignore, 1, 7, 1f10, 325, 0.7, 0.7, 0.15\n"
        "end\n"
        "weap\n"
        "330, cellphone, cellphone, null, 1, 50, 0\n"
        "end\n"
        "hier\n"
        "1 csplay player, null, 2000.0\n"
        "end\n";

    const std::string mod =
        "objs\n"
        "310 replacement_model, generic, 1, 90, 0\n"
        "311 added_model, generic, 1, 100, 0\n"
        "end\n"
        "weap\n"
        "330 cellphone_mod, cellphone, null, 1, 55, 0\n"
        "end\n";

    std::string merged;
    assert(vcs_ide_merge::MergeTexts({stock, mod}, merged));
    assert(merged.find("310 replacement_model") != std::string::npos);
    assert(merged.find("310 hash_00000000") == std::string::npos);
    assert(merged.find("311 added_model") != std::string::npos);
    assert(merged.find("330 cellphone_mod") != std::string::npos);
    // Original std.data removes default keys absent from any custom store.
    assert(merged.find("170 6atv") == std::string::npos);
    assert(merged.find("0 null generic PLAYER1") == std::string::npos);
    assert(merged.find("1 csplay player") == std::string::npos);

    const std::string readme =
        "objs\n310 readme_model, generic, 1, 95, 0\nend\n";
    std::string readme_only;
    assert(vcs_ide_merge::MergeTexts({stock, readme}, readme_only, 1));
    assert(readme_only.find("310 readme_model") != std::string::npos);
    assert(readme_only.find("320, wheel_rim") != std::string::npos);

    std::string readme_conflict;
    assert(vcs_ide_merge::MergeTexts({stock, mod, readme}, readme_conflict, 2));
    assert(readme_conflict.find("310 replacement_model") != std::string::npos);
    assert(readme_conflict.find("310 readme_model") == std::string::npos);

    const std::size_t first_id = merged.find("310 replacement_model");
    const std::size_t second_id = merged.find("311 added_model");
    assert(first_id != std::string::npos && second_id != std::string::npos);
    assert(first_id < second_id);

    return 0;
}
