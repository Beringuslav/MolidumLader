#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <limits>
#include <vector>

#include <modloader/vcs_x64/menu_layout.hpp>
#include <modloader/vcs_x64/menu_table_redirect.hpp>

namespace modloader {
namespace vcs_x64 {
namespace menu {

constexpr std::uint32_t kExtendedScreenCount = kMaxMenuPages;
constexpr std::uint32_t kExpectedImageTimestamp = 0x6B2233C4u;

struct ExtendedMenuTableState {
    HMODULE module = nullptr;
    MenuScreen* screens = nullptr;
    MenuScreen* original_screens = nullptr;
    std::uint8_t* text = nullptr;
    std::size_t text_size = 0;
    void* allocation = nullptr;
    std::size_t allocation_size = 0;
    std::vector<TableReferencePatch> patches;
    bool installed = false;
};

inline bool GetVcsImageSections(
    HMODULE module,
    std::uint8_t*& image,
    std::size_t& image_size,
    IMAGE_SECTION_HEADER*& text_section) {
    image = nullptr;
    image_size = 0;
    text_section = nullptr;
    if (!module) return false;

    image = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) ||
        static_cast<std::size_t>(dos->e_lfanew) > 0x100000)
        return false;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->FileHeader.TimeDateStamp != kExpectedImageTimestamp ||
        nt->OptionalHeader.SizeOfImage < kScreenTableRva +
            kScreenCount * kScreenSize)
        return false;

    image_size = nt->OptionalHeader.SizeOfImage;
    auto* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        // Match the complete PE section name: a five-byte prefix also matches
        // sections such as .textbss, which may appear before the real code section.
        if (std::memcmp(section->Name, ".text", sizeof(".text")) == 0 &&
            (section->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
            const std::size_t size = (std::max)(
                static_cast<std::size_t>(section->Misc.VirtualSize),
                static_cast<std::size_t>(section->SizeOfRawData));
            if (section->VirtualAddress >= image_size ||
                size == 0 || size > image_size - section->VirtualAddress)
                return false;
            text_section = section;
            return true;
        }
    }
    return false;
}

inline bool IsVcsMenuTableReady(HMODULE module) {
    std::uint8_t* image = nullptr;
    std::size_t image_size = 0;
    IMAGE_SECTION_HEADER* text_section = nullptr;
    if (!GetVcsImageSections(module, image, image_size, text_section))
        return false;

    MenuScreen* screens = nullptr;
    return image_size <= (std::numeric_limits<std::uint32_t>::max)() &&
        ValidateMenuTable(image, static_cast<std::uint32_t>(image_size), screens);
}

inline void* AllocateMenuTableNear(
    std::size_t allocation_size,
    const std::uint8_t* text,
    std::size_t text_size,
    std::uintptr_t text_address,
    std::uintptr_t old_table_address,
    std::vector<TableReferencePatch>& patches,
    const char** failure_reason = nullptr) {
    if (failure_reason) *failure_reason = nullptr;
    const TableReferenceProfile profile{{181u, 5u, 1u}};

    // Distinguish an outdated instruction-count profile from an address-space
    // allocation failure. Both previously produced the same generic error.
    TableReferenceCounts actual_counts{};
    if (!CountTableReferences(
            text, text_size, text_address, old_table_address, actual_counts)) {
        if (failure_reason) *failure_reason = "could not scan the VCS menu-table references";
        return nullptr;
    }
    if (!MatchesTableReferenceProfile(actual_counts, profile)) {
        // Record raw instruction-form occurrences separately from instructions
        // which actually resolve to the validated table. This distinguishes a
        // wrong .text range/encoding from an incorrect target-address decode.
        TableReferenceCounts opcode_counts{};
        for (std::size_t offset = 0; offset <= text_size - (text_size >= 7 ? 7 : text_size); ++offset) {
            if (text_size - offset < 7) break;
            const std::uint8_t* instruction = text + offset;
            if (instruction[0] == 0x48 && instruction[1] == 0x8D &&
                instruction[2] == 0x0D) {
                ++opcode_counts.rcx;
            } else if (instruction[0] == 0x48 && instruction[1] == 0x8D &&
                       instruction[2] == 0x15) {
                ++opcode_counts.rdx;
            } else if (instruction[0] == 0x4C && instruction[1] == 0x8D &&
                       instruction[2] == 0x05) {
                ++opcode_counts.r8;
            }
        }
        static char profile_failure[320]{};
        const std::uintptr_t table_offset = old_table_address - text_address;
        sprintf_s(profile_failure,
            "VCS menu-table references mismatch: expected target=%zu/%zu/%zu, found=%zu/%zu/%zu; raw LEA opcodes=%zu/%zu/%zu; .text_size=0x%zX; table_minus_text=0x%llX",
            profile.expected.rcx, profile.expected.rdx, profile.expected.r8,
            actual_counts.rcx, actual_counts.rdx, actual_counts.r8,
            opcode_counts.rcx, opcode_counts.rdx, opcode_counts.r8,
            text_size, static_cast<unsigned long long>(table_offset));
        if (failure_reason) *failure_reason = profile_failure;
        return nullptr;
    }

    // Discover the exact table references once. The replacement allocation
    // must be reachable by every RIP-relative disp32 instruction.
    std::vector<TableReferencePatch> reference_patches;
    if (!BuildTableReferencePatches(
            text, text_size, text_address, old_table_address,
            old_table_address, profile, reference_patches)) {
        if (failure_reason) *failure_reason = "validated menu-table references could not be converted into patches";
        return nullptr;
    }

    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const std::uintptr_t granularity =
        system_info.dwAllocationGranularity ? system_info.dwAllocationGranularity : 0x10000u;

    // Intersect the signed disp32 reach of every reference. This avoids
    // probing addresses which cannot possibly encode all patched references.
    std::uintptr_t minimum = reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
    std::uintptr_t maximum = reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
    for (const auto& patch : reference_patches) {
        const std::uintptr_t instruction_end =
            text_address + patch.instruction_offset + 7;
        // disp32 is asymmetric: INT32_MIN reaches one byte farther backwards
        // than INT32_MAX reaches forwards. Compute both limits without
        // unsigned wraparound at the ends of the process address space.
        const std::uintptr_t negative_reach =
            static_cast<std::uintptr_t>((std::numeric_limits<std::int32_t>::max)()) + 1u;
        const std::uintptr_t positive_reach =
            static_cast<std::uintptr_t>((std::numeric_limits<std::int32_t>::max)());
        const std::uintptr_t lower = instruction_end >= negative_reach
            ? instruction_end - negative_reach : 0;
        const std::uintptr_t upper =
            instruction_end > (std::numeric_limits<std::uintptr_t>::max)() - positive_reach
                ? (std::numeric_limits<std::uintptr_t>::max)()
                : instruction_end + positive_reach;
        minimum = (std::max)(minimum, lower);
        maximum = (std::min)(maximum, upper);
    }
    if (minimum >= maximum || allocation_size == 0) {
        if (failure_reason) *failure_reason = "RIP-relative reach intersection is empty or allocation size is zero";
        return nullptr;
    }

    std::size_t free_regions = 0;
    std::size_t allocation_attempts = 0;
    DWORD last_allocation_error = ERROR_SUCCESS;
    const std::uintptr_t mask = granularity - 1u;
    std::uintptr_t cursor = minimum & ~mask;
    if (cursor < minimum) cursor += granularity;

    // Walk virtual-memory regions, not every 64-KB address. VirtualQuery
    // skips entire committed/reserved regions; only a suitable MEM_FREE
    // region is offered to VirtualAlloc.
    while (cursor < maximum) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cursor), &region, sizeof(region))) {
            if (failure_reason) *failure_reason = "VirtualQuery failed while scanning the reachable address range";
            return nullptr;
        }

        const std::uintptr_t region_base =
            reinterpret_cast<std::uintptr_t>(region.BaseAddress);
        const std::uintptr_t region_size = region.RegionSize;
        if (region_size == 0 || region_base >
            (std::numeric_limits<std::uintptr_t>::max)() - region_size)
            break;
        const std::uintptr_t region_end = region_base + region_size;

        if (region.State == MEM_FREE) {
            ++free_regions;
            std::uintptr_t candidate = region_base & ~mask;
            if (candidate < region_base) candidate += granularity;
            if (candidate < minimum) candidate = (minimum + mask) & ~mask;

            if (candidate <= maximum && candidate < region_end &&
                allocation_size <= region_end - candidate) {
                ++allocation_attempts;
                void* allocation = VirtualAlloc(
                    reinterpret_cast<void*>(candidate), allocation_size,
                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                if (allocation) {
                    std::vector<TableReferencePatch> candidate_patches = reference_patches;
                    bool encodable = true;
                    for (auto& patch : candidate_patches) {
                        const std::uintptr_t instruction_end =
                            text_address + patch.instruction_offset + 7;
                        const std::intptr_t delta =
                            static_cast<std::intptr_t>(reinterpret_cast<std::uintptr_t>(allocation)) -
                            static_cast<std::intptr_t>(instruction_end);
                        if (delta < (std::numeric_limits<std::int32_t>::min)() ||
                            delta > (std::numeric_limits<std::int32_t>::max)()) {
                            encodable = false;
                            break;
                        }
                        patch.replacement_displacement = static_cast<std::int32_t>(delta);
                    }

                    if (encodable) {
                        patches.swap(candidate_patches);
                        return allocation;
                    }
                    VirtualFree(allocation, 0, MEM_RELEASE);
                    last_allocation_error = ERROR_INVALID_ADDRESS;
                } else {
                    last_allocation_error = GetLastError();
                }
            }
        }

        if (region_end <= cursor) break;
        cursor = region_end;
        if (cursor <= maximum) {
            const std::uintptr_t remainder = cursor & mask;
            if (remainder) cursor += granularity - remainder;
        }
    }
    if (failure_reason) {
        static char allocation_failure[192]{};
        sprintf_s(allocation_failure,
            "no reachable allocation succeeded: free_regions=%zu, attempts=%zu, last_error=%lu",
            free_regions, allocation_attempts,
            static_cast<unsigned long>(last_allocation_error));
        *failure_reason = allocation_failure;
    }
    return nullptr;
}

inline bool InstallExtendedMenuTable(
    HMODULE module, ExtendedMenuTableState& state,
    const char** failure_reason = nullptr) {
    if (failure_reason) *failure_reason = nullptr;
    const auto fail = [failure_reason](const char* reason) {
        if (failure_reason) *failure_reason = reason;
        return false;
    };
    if (state.installed || state.allocation)
        return fail("menu table state is already installed or partially allocated");

    std::uint8_t* image = nullptr;
    std::size_t image_size = 0;
    IMAGE_SECTION_HEADER* text_section = nullptr;
    if (!GetVcsImageSections(module, image, image_size, text_section))
        return fail("VCS image sections failed validation");

    const std::size_t table_bytes =
        static_cast<std::size_t>(kExtendedScreenCount) * kScreenSize;
    const std::size_t table_end =
        static_cast<std::size_t>(kScreenTableRva) +
        static_cast<std::size_t>(kScreenCount) * kScreenSize;
    if (table_end > image_size) return fail("native menu table exceeds the executable image");

    auto* original_table = reinterpret_cast<MenuScreen*>(image + kScreenTableRva);
    auto* text = image + text_section->VirtualAddress;
    const std::size_t text_size = (std::max)(
        static_cast<std::size_t>(text_section->Misc.VirtualSize),
        static_cast<std::size_t>(text_section->SizeOfRawData));
    const std::uintptr_t text_address = reinterpret_cast<std::uintptr_t>(text);
    const std::uintptr_t old_table_address =
        reinterpret_cast<std::uintptr_t>(original_table);

    std::vector<TableReferencePatch> patches;
    const char* allocation_failure = nullptr;
    void* allocation = AllocateMenuTableNear(
        table_bytes, text, text_size, text_address, old_table_address, patches,
        &allocation_failure);
    if (!allocation)
        return fail(allocation_failure ? allocation_failure :
            "menu-table allocation failed without a diagnostic");

    auto* extended_table = reinterpret_cast<MenuScreen*>(allocation);
    std::memcpy(extended_table, original_table,
                static_cast<std::size_t>(kScreenCount) * kScreenSize);

    DWORD old_protection = 0;
    if (!VirtualProtect(text, text_size, PAGE_EXECUTE_READWRITE, &old_protection)) {
        VirtualFree(allocation, 0, MEM_RELEASE);
        return fail("VirtualProtect could not make the executable section writable");
    }

    const bool patched = ApplyTableReferencePatches(text, text_size, patches);
    if (!patched) {
        DWORD ignored = 0;
        VirtualProtect(text, text_size, old_protection, &ignored);
        VirtualFree(allocation, 0, MEM_RELEASE);
        return fail("menu-table reference bytes changed before patch application");
    }

    FlushInstructionCache(GetCurrentProcess(), text, text_size);
    DWORD ignored = 0;
    if (!VirtualProtect(text, text_size, old_protection, &ignored)) {
        RestoreTableReferencePatches(text, text_size, patches);
        FlushInstructionCache(GetCurrentProcess(), text, text_size);
        DWORD ignored_again = 0;
        VirtualProtect(text, text_size, old_protection, &ignored_again);
        VirtualFree(allocation, 0, MEM_RELEASE);
        return fail("failed to restore executable-section protection after patching");
    }

    state.module = module;
    state.screens = extended_table;
    state.original_screens = original_table;
    state.text = text;
    state.text_size = text_size;
    state.allocation = allocation;
    state.allocation_size = table_bytes;
    state.patches.swap(patches);
    state.installed = true;
    return true;
}

inline bool RestoreExtendedMenuTable(ExtendedMenuTableState& state) {
    if (!state.installed || !state.text || !state.allocation)
        return false;

    DWORD old_protection = 0;
    if (!VirtualProtect(state.text, state.text_size,
                        PAGE_EXECUTE_READWRITE, &old_protection))
        return false;

    const bool restored = RestoreTableReferencePatches(
        state.text, state.text_size, state.patches);
    FlushInstructionCache(GetCurrentProcess(), state.text, state.text_size);
    DWORD ignored = 0;
    const bool protection_restored =
        VirtualProtect(state.text, state.text_size, old_protection, &ignored) != FALSE;

    if (!restored || !protection_restored) return false;
    if (!VirtualFree(state.allocation, 0, MEM_RELEASE)) return false;

    state = {};
    return true;
}

} // namespace menu
} // namespace vcs_x64
} // namespace modloader
