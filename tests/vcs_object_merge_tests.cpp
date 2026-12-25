#include "../plugins/vcs/std.vcsfs/vcs_object_merge.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    const std::string stock =
        "; VCS object data\n"
        "obj_a, 100.0, 20.0, 0.3, 0.4, 50.0, 0.6, 1.0, 2, 3, 0, 17, 18\n"
        "obj_b, 80.0, 15.0, 0.2, 0.5, 40.0, 0.4, 0.8, 1, 2, 0, 7, 8\n"
        "* ;end of file\n";

    const std::string mod =
        "obj_a, 110.0, 21.0, 0.5, 0.6, 60.0, 0.7, 1.5, 4, 5, 1, 27, 28\n"
        "obj_c, 90.0, 16.0, 0.4, 0.7, 45.0, 0.5, 0.9, 3, 4, 1, 37, 38\n"
        "*\n";

    std::string merged;
    assert(vcs_object_merge::MergeTexts({stock, mod}, merged));

    assert(merged.find("obj_a") != std::string::npos);
    assert(merged.find("110") != std::string::npos);
    assert(merged.find("100") == std::string::npos);
    assert(merged.find("obj_b") == std::string::npos);
    assert(merged.find("obj_c") != std::string::npos);
    assert(merged.find("27") != std::string::npos);
    assert(merged.find("28") != std::string::npos);

    const std::size_t eof = merged.find("*\n");
    assert(eof != std::string::npos);
    assert(merged.find("*\n", eof + 2) == std::string::npos);

    return 0;
}
