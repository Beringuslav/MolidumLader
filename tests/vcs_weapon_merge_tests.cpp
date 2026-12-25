#include "../plugins/vcs/std.vcsfs/vcs_weapon_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "# VCS weapon data\n"
        "Colt45 INSTANT_HIT 35.0 200 500 17 20 100.0 0.1 1.0 0.0 0.0 0.0 0.0 pistol 0.1 0.2 0.3 0.4 0.5 0.6 0.7 100 101 1234 4\n"
        "Python INSTANT_HIT 40.0 180 400 12 35 90.0 0.2 1.2 0.0 0.0 0.0 0.0 pistol 0.2 0.3 0.4 0.5 0.6 0.7 0.8 102 103 5678 4\n"
        "ENDWEAPONDATA\n";

    const std::string mod =
        "Colt45 INSTANT_HIT 45.0 250 450 20 30 110.0 0.2 1.5 0.1 0.0 0.0 0.0 pistol 0.3 0.4 0.5 0.6 0.7 0.8 0.9 104 105 9999 5\n"
        "LaserScope PROJECTILE 75.0 100 300 5 80 150.0 0.4 2.0 0.0 0.0 0.0 0.0 rifle 0.4 0.5 0.6 0.7 0.8 0.9 1.0 106 107 4321 6\n"
        "ENDWEAPONDATA\n";

    const std::string readme =
        "ReadmeWeapon INSTANT_HIT 30.0 150 350 10 15 80.0 0.1 0.8 0.0 0.0 0.0 0.0 pistol 0.1 0.2 0.3 0.4 0.5 0.6 0.7 108 109 2468 3\n";

    assert(vcs_weapon_merge::IsValidReadmeLine("Colt45 INSTANT_HIT 35.0 200 500 17 20 100.0 0.1 1.0 0.0 0.0 0.0 0.0 pistol 0.1 0.2 0.3 0.4 0.5 0.6 0.7 100 101 1234 4"));
    assert(!vcs_weapon_merge::IsValidReadmeLine("this is not a weapon record"));

    std::string merged;
    assert(vcs_weapon_merge::MergeTexts({stock, mod, readme}, merged, 2));

    assert(merged.find("Colt45 INSTANT_HIT 45") != std::string::npos);
    assert(merged.find("Colt45 INSTANT_HIT 35") == std::string::npos);
    assert(merged.find("Python INSTANT_HIT 40") == std::string::npos);
    assert(merged.find("LaserScope PROJECTILE 75") != std::string::npos);
    assert(merged.find("ReadmeWeapon INSTANT_HIT 30") != std::string::npos);

    const std::string competing_mod =
        "Colt45 INSTANT_HIT 46.0 260 460 21 31 111.0 0.3 1.6 0.2 0.0 0.0 0.0 pistol 0.4 0.5 0.6 0.7 0.8 0.9 1.0 112 113 9998 6\\n";
    std::string first_store_wins;
    assert(vcs_weapon_merge::MergeTexts(
        {stock, mod, competing_mod, readme}, first_store_wins, 3));
    assert(first_store_wins.find("Colt45 INSTANT_HIT 45") != std::string::npos);
    assert(first_store_wins.find("Colt45 INSTANT_HIT 46") == std::string::npos);

    std::string least_common_wins;
    assert(vcs_weapon_merge::MergeTexts(
        {stock, mod, mod, competing_mod, readme}, least_common_wins, 4));
    assert(least_common_wins.find("Colt45 INSTANT_HIT 46") != std::string::npos);
    assert(least_common_wins.find("Colt45 INSTANT_HIT 45") == std::string::npos);

    // The original std.data creates the README store from a copy of the
    // default store. With no ordinary mod file, stock records therefore
    // remain present while README-only records are added.
    std::string readme_only;
    assert(vcs_weapon_merge::MergeTexts({stock, readme}, readme_only, 1));
    assert(readme_only.find("Python INSTANT_HIT 40") != std::string::npos);
    assert(readme_only.find("ReadmeWeapon INSTANT_HIT 30") != std::string::npos);

    const std::string later_readme =
        "ReadmeWeapon INSTANT_HIT 31.0 160 360 11 16 81.0 0.2 0.9 0.0 0.0 0.0 0.0 pistol 0.2 0.3 0.4 0.5 0.6 0.7 0.8 110 111 2469 4\\n";
    std::string duplicate_readme;
    assert(vcs_weapon_merge::MergeTexts(
        {stock, readme + later_readme}, duplicate_readme, 1));
    assert(duplicate_readme.find("ReadmeWeapon INSTANT_HIT 31") != std::string::npos);
    assert(duplicate_readme.find("ReadmeWeapon INSTANT_HIT 30") == std::string::npos);

    const std::size_t eof = merged.find("ENDWEAPONDATA");
    assert(eof != std::string::npos);
    assert(merged.find("ENDWEAPONDATA", eof + 1) == std::string::npos);

    return 0;
}
