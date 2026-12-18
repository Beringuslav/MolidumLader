#include <modloader/vcs_x64/menu_table_redirect.hpp>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

using namespace modloader::vcs_x64::menu;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

void PutReference(std::vector<std::uint8_t>& code, std::size_t offset,
                  std::uintptr_t code_address, std::uintptr_t target,
                  TableReferenceKind kind) {
    std::uint8_t opcode[3]{};
    switch (kind) {
    case TableReferenceKind::RcX: opcode[0] = 0x48; opcode[1] = 0x8D; opcode[2] = 0x0D; break;
    case TableReferenceKind::RdX: opcode[0] = 0x48; opcode[1] = 0x8D; opcode[2] = 0x15; break;
    case TableReferenceKind::R8:  opcode[0] = 0x4C; opcode[1] = 0x8D; opcode[2] = 0x05; break;
    }
    std::memcpy(code.data() + offset, opcode, sizeof(opcode));
    const std::intptr_t delta = static_cast<std::intptr_t>(target) -
        static_cast<std::intptr_t>(code_address + offset + 7);
    const auto displacement = static_cast<std::int32_t>(delta);
    std::memcpy(code.data() + offset + 3, &displacement, sizeof(displacement));
}

bool Run() {
    constexpr std::uintptr_t code_address = 0x140400000ull;
    constexpr std::uintptr_t old_table = 0x140CA2E20ull;
    constexpr std::uintptr_t new_table = 0x140500000ull;
    std::vector<std::uint8_t> code(128, 0xCC);

    PutReference(code, 8, code_address, old_table, TableReferenceKind::RcX);
    PutReference(code, 32, code_address, old_table, TableReferenceKind::RcX);
    PutReference(code, 56, code_address, old_table, TableReferenceKind::RdX);
    PutReference(code, 80, code_address, old_table, TableReferenceKind::R8);
    PutReference(code, 104, code_address, new_table, TableReferenceKind::RcX);

    const TableReferenceProfile profile{{2, 1, 1}};
    TableReferenceCounts counts{};
    if (!Check(CountTableReferences(code.data(), code.size(), code_address,
                                    old_table, counts),
               "reference scan succeeds")) return false;
    if (!Check(counts.rcx == 2 && counts.rdx == 1 && counts.r8 == 1,
               "reference scan counts each supported instruction form")) return false;

    std::vector<TableReferencePatch> patches;
    if (!Check(BuildTableReferencePatches(code.data(), code.size(), code_address,
                                          old_table, new_table, profile, patches),
               "builds a complete validated patch set")) return false;
    if (!Check(patches.size() == 4, "patch set contains every reference")) return false;
    if (!Check(ApplyTableReferencePatches(code.data(), code.size(), patches),
               "applies all reference patches")) return false;

    TableReferenceCounts redirected{};
    if (!Check(CountTableReferences(code.data(), code.size(), code_address,
                                    new_table, redirected),
               "redirected references can be found")) return false;
    if (!Check(redirected.Total() == 5, "four redirected references plus the pre-existing decoy resolve to the new table")) return false;
    if (!Check(RestoreTableReferencePatches(code.data(), code.size(), patches),
               "restores all original displacements")) return false;

    TableReferenceCounts restored{};
    if (!Check(CountTableReferences(code.data(), code.size(), code_address,
                                    old_table, restored),
               "restored references can be found")) return false;
    if (!Check(restored.Total() == 4, "all original references are restored")) return false;

    TableReferenceProfile wrong_profile{{3, 1, 1}};
    if (!Check(!BuildTableReferencePatches(code.data(), code.size(), code_address,
                                           old_table, new_table, wrong_profile, patches),
               "unexpected target reference count is rejected")) return false;

    return true;
}

} // namespace

int main() {
    if (!Run()) return 1;
    std::cout << "VCS menu table redirect tests passed\n";
    return 0;
}
