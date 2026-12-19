#include "../plugins/vcs/std.vcsfs/vcs_surface_merge.hpp"

#include <cassert>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

static std::vector<std::vector<float>> ReadRows(const std::string& text) {
    std::vector<std::vector<float>> rows;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        std::istringstream row(line);
        std::string ignored_label;
        if (!(row >> ignored_label)) continue;
        std::vector<float> values;
        float value = 0.0f;
        while (row >> value) values.push_back(value);
        rows.push_back(values);
    }
    return rows;
}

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

    const auto rows = ReadRows(merged);
    assert(rows.size() == 4);
    assert(rows[0].size() == 1 && std::fabs(rows[0][0] - 1.0f) < 0.0001f);
    assert(rows[1].size() == 2 &&
        std::fabs(rows[1][0] - 0.7f) < 0.0001f &&
        std::fabs(rows[1][1] - 0.8f) < 0.0001f);
    assert(rows[2].size() == 3 &&
        std::fabs(rows[2][0] - 0.5f) < 0.0001f &&
        std::fabs(rows[2][1] - 0.5f) < 0.0001f &&
        std::fabs(rows[2][2] - 0.5f) < 0.0001f);
    assert(rows[3].size() == 1 && std::fabs(rows[3][0] - 0.4f) < 0.0001f);

    return 0;
}
