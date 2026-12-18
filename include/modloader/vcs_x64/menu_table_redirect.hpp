#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace modloader {
namespace vcs_x64 {
namespace menu {

enum class TableReferenceKind : std::uint8_t {
    RcX = 0, // 48 8D 0D disp32
    RdX = 1, // 48 8D 15 disp32
    R8  = 2  // 4C 8D 05 disp32
};

struct TableReferenceCounts {
    std::size_t rcx = 0;
    std::size_t rdx = 0;
    std::size_t r8 = 0;

    std::size_t Total() const { return rcx + rdx + r8; }
};

struct TableReferencePatch {
    std::size_t instruction_offset = 0;
    std::int32_t original_displacement = 0;
    std::int32_t replacement_displacement = 0;
    TableReferenceKind kind = TableReferenceKind::RcX;
};

struct TableReferenceProfile {
    TableReferenceCounts expected;
};

inline bool DecodeTableReference(
    const std::uint8_t* code,
    std::size_t code_size,
    std::size_t offset,
    std::uintptr_t code_address,
    std::uintptr_t target_address,
    TableReferenceKind& kind,
    std::int32_t& displacement) {
    if (!code || offset > code_size || code_size - offset < 7) return false;

    const std::uint8_t* instruction = code + offset;
    if (instruction[0] == 0x48 && instruction[1] == 0x8D &&
        instruction[2] == 0x0D) {
        kind = TableReferenceKind::RcX;
    } else if (instruction[0] == 0x48 && instruction[1] == 0x8D &&
               instruction[2] == 0x15) {
        kind = TableReferenceKind::RdX;
    } else if (instruction[0] == 0x4C && instruction[1] == 0x8D &&
               instruction[2] == 0x05) {
        kind = TableReferenceKind::R8;
    } else {
        return false;
    }

    std::memcpy(&displacement, instruction + 3, sizeof(displacement));
    const std::uintptr_t instruction_end = code_address + offset + 7;
    const std::uintptr_t resolved = static_cast<std::uintptr_t>(
        static_cast<std::intptr_t>(instruction_end) + displacement);
    return resolved == target_address;
}

inline bool CountTableReferences(
    const std::uint8_t* code,
    std::size_t code_size,
    std::uintptr_t code_address,
    std::uintptr_t target_address,
    TableReferenceCounts& counts) {
    counts = {};
    if (!code || code_size < 7) return false;

    for (std::size_t offset = 0; offset <= code_size - 7; ++offset) {
        TableReferenceKind kind{};
        std::int32_t displacement = 0;
        if (!DecodeTableReference(code, code_size, offset, code_address,
                                  target_address, kind, displacement))
            continue;

        switch (kind) {
        case TableReferenceKind::RcX: ++counts.rcx; break;
        case TableReferenceKind::RdX: ++counts.rdx; break;
        case TableReferenceKind::R8:  ++counts.r8; break;
        }
    }
    return true;
}

inline bool MatchesTableReferenceProfile(
    const TableReferenceCounts& actual,
    const TableReferenceProfile& profile) {
    return actual.rcx == profile.expected.rcx &&
        actual.rdx == profile.expected.rdx &&
        actual.r8 == profile.expected.r8;
}

inline bool BuildTableReferencePatches(
    const std::uint8_t* code,
    std::size_t code_size,
    std::uintptr_t code_address,
    std::uintptr_t old_table_address,
    std::uintptr_t new_table_address,
    const TableReferenceProfile& profile,
    std::vector<TableReferencePatch>& patches) {
    patches.clear();
    TableReferenceCounts counts{};
    if (!CountTableReferences(code, code_size, code_address,
                              old_table_address, counts) ||
        !MatchesTableReferenceProfile(counts, profile))
        return false;

    std::vector<TableReferencePatch> pending;
    pending.reserve(counts.Total());

    for (std::size_t offset = 0; offset <= code_size - 7; ++offset) {
        TableReferenceKind kind{};
        std::int32_t original = 0;
        if (!DecodeTableReference(code, code_size, offset, code_address,
                                  old_table_address, kind, original))
            continue;

        const std::uintptr_t instruction_end = code_address + offset + 7;
        const std::intptr_t delta =
            static_cast<std::intptr_t>(new_table_address) -
            static_cast<std::intptr_t>(instruction_end);
        if (delta < (std::numeric_limits<std::int32_t>::min)() ||
            delta > (std::numeric_limits<std::int32_t>::max)())
            return false;

        pending.push_back(TableReferencePatch{
            offset, original, static_cast<std::int32_t>(delta), kind});
    }

    if (pending.size() != profile.expected.Total()) return false;
    patches.swap(pending);
    return true;
}

inline bool ApplyTableReferencePatches(
    std::uint8_t* code,
    std::size_t code_size,
    const std::vector<TableReferencePatch>& patches) {
    if (!code) return false;
    for (const auto& patch : patches) {
        if (patch.instruction_offset > code_size ||
            code_size - patch.instruction_offset < 7)
            return false;
        std::int32_t current = 0;
        std::memcpy(&current, code + patch.instruction_offset + 3, sizeof(current));
        if (current != patch.original_displacement) return false;
    }

    for (const auto& patch : patches) {
        std::memcpy(code + patch.instruction_offset + 3,
                    &patch.replacement_displacement,
                    sizeof(patch.replacement_displacement));
    }
    return true;
}

inline bool RestoreTableReferencePatches(
    std::uint8_t* code,
    std::size_t code_size,
    const std::vector<TableReferencePatch>& patches) {
    if (!code) return false;
    for (const auto& patch : patches) {
        if (patch.instruction_offset > code_size ||
            code_size - patch.instruction_offset < 7)
            return false;
        std::int32_t current = 0;
        std::memcpy(&current, code + patch.instruction_offset + 3, sizeof(current));
        if (current != patch.replacement_displacement) return false;
    }

    for (const auto& patch : patches) {
        std::memcpy(code + patch.instruction_offset + 3,
                    &patch.original_displacement,
                    sizeof(patch.original_displacement));
    }
    return true;
}

} // namespace menu
} // namespace vcs_x64
} // namespace modloader
