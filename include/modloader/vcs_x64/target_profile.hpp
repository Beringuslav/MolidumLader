#pragma once

#if !defined(_WIN64)
#error VCS 20th Anniversary target profile is x64-only.
#endif

#include <Windows.h>
#include <winnt.h>

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace modloader {
namespace vcs_x64 {

struct TargetProfile {
    HMODULE module = nullptr;
    std::uintptr_t base = 0;
    std::uint32_t image_size = 0;
    std::uintptr_t entrypoint_wrapper = 0;
    std::uintptr_t scm_space_global_accessor = 0;
    std::uintptr_t scm_space_pointer_slot = 0;
    std::uintptr_t scm_process_one_command = 0;
    std::uintptr_t scm_collect_params = 0;
    std::uintptr_t scm_get_var_ptr = 0;
    std::uintptr_t scm_update_compare = 0;
    std::uintptr_t scm_start_new_script = 0;
    // Verified VCS 20th AE x64 resource/streaming entry points.
    std::uintptr_t dat_directive_parser = 0;
    std::uintptr_t streaming_setup = 0;
    std::uintptr_t gta3_img_pair_loader = 0;
    std::uintptr_t txd_img_directory_loader = 0;
    std::uintptr_t txd_img_archive_loader = 0;
    std::uintptr_t entity_constructor = 0;
    std::uintptr_t entity_destructor = 0;
    std::uintptr_t entity_vtable = 0;
    std::uintptr_t building_vtable = 0;
    std::uintptr_t treadable_vtable = 0;
    std::uintptr_t dummy_vtable = 0;
    std::uintptr_t dummy_object_vtable = 0;
    std::uintptr_t physical_vtable = 0;
    std::uintptr_t cutscene_object_vtable = 0;
    std::uintptr_t object_vtable = 0;
    std::uintptr_t projectile_vtable = 0;
    std::uintptr_t stinger_segment_vtable = 0;
    std::uintptr_t civilian_ped_vtable = 0;
    std::uintptr_t ped_vtable = 0;
    std::uintptr_t cop_ped_vtable = 0;
    std::uintptr_t emergency_ped_vtable = 0;
    std::uintptr_t player_ped_vtable = 0;
    std::uintptr_t vehicle_vtable = 0;
    std::uintptr_t automobile_vtable = 0;
    std::uintptr_t bike_vtable = 0;
    std::uintptr_t boat_vtable = 0;
    std::uintptr_t heli_vtable = 0;
    std::uintptr_t plane_vtable = 0;
    std::uintptr_t train_vtable = 0;
    PVOID* create_file_a_iat = nullptr;
    PVOID* create_file_w_iat = nullptr;
    PVOID* find_first_file_a_iat = nullptr;
    PVOID* find_first_file_ex_w_iat = nullptr;
    PVOID* read_file_iat = nullptr;
    PVOID* get_file_size_iat = nullptr;
    PVOID* set_file_pointer_ex_iat = nullptr;
    PVOID* delete_file_a_iat = nullptr;
    PVOID* get_file_attributes_a_iat = nullptr;
    PVOID* get_file_attributes_w_iat = nullptr;
    PVOID* get_file_attributes_ex_a_iat = nullptr;
    PVOID* get_file_attributes_ex_w_iat = nullptr;
    PVOID* find_first_file_ex_a_iat = nullptr;
    PVOID* bink_open_iat = nullptr;
    PVOID* bass_stream_create_file_iat = nullptr;
    PVOID* bass_music_load_iat = nullptr;
    PVOID* bass_sample_load_iat = nullptr;
};

namespace detail {

struct ParsedPattern {
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> mask;
};

inline bool ParsePattern(const char* text, ParsedPattern& out) {
    if (!text) return false;
    out.bytes.clear();
    out.mask.clear();

    const char* p = text;
    while (*p) {
        while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (!*p) break;

        if (p[0] == '?' && p[1] == '?') {
            out.bytes.push_back(0);
            out.mask.push_back(0);
            p += 2;
            continue;
        }

        char* end = nullptr;
        const unsigned long value = std::strtoul(p, &end, 16);
        if (end == p || value > 0xFF || (*end && !std::isspace(static_cast<unsigned char>(*end))))
            return false;
        out.bytes.push_back(static_cast<std::uint8_t>(value));
        out.mask.push_back(0xFF);
        p = end;
    }

    return !out.bytes.empty() && out.bytes.size() == out.mask.size();
}

inline bool PatternMatches(const std::uint8_t* address, const ParsedPattern& pattern) {
    for (std::size_t i = 0; i < pattern.bytes.size(); ++i) {
        if (pattern.mask[i] && address[i] != pattern.bytes[i]) return false;
    }
    return true;
}

inline bool FindUniquePattern(
    const std::uint8_t* base,
    const IMAGE_NT_HEADERS64* nt,
    const ParsedPattern& pattern,
    std::uint32_t& result_rva) {
    if (!base || !nt || pattern.bytes.empty()) return false;

    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    unsigned matches = 0;
    std::uint32_t found_rva = 0;

    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE) ||
            std::memcmp(section->Name, ".text", 6) != 0) continue;

        const std::uint32_t start = section->VirtualAddress;
        const std::uint32_t size = section->Misc.VirtualSize;
        if (!size || start >= nt->OptionalHeader.SizeOfImage ||
            size > nt->OptionalHeader.SizeOfImage - start ||
            size < pattern.bytes.size()) continue;

        const std::uint8_t* code = base + start;
        const std::size_t last = static_cast<std::size_t>(size) - pattern.bytes.size();
        for (std::size_t offset = 0; offset <= last; ++offset) {
            if (PatternMatches(code + offset, pattern)) {
                ++matches;
                found_rva = start + static_cast<std::uint32_t>(offset);
                if (matches > 1) return false;
            }
        }
    }

    if (matches != 1) return false;
    result_rva = found_rva;
    return true;
}

inline bool RvaRangeValid(
    std::uint32_t rva, std::size_t size, std::uint32_t image_size);

inline bool HasEmptyExceptionDirectory(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt) {
    if (!base || !nt) return false;
    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!directory.VirtualAddress ||
        directory.Size < sizeof(RUNTIME_FUNCTION) ||
        !RvaRangeValid(directory.VirtualAddress, directory.Size,
            nt->OptionalHeader.SizeOfImage))
        return false;
    for (std::uint32_t i = 0; i < directory.Size; ++i) {
        if (base[directory.VirtualAddress + i] != 0) return false;
    }
    return true;
}

inline bool HasExecutableRange(
    const IMAGE_NT_HEADERS64* nt, std::uint32_t rva, std::size_t size) {
    if (!nt || !size ||
        !RvaRangeValid(rva, size, nt->OptionalHeader.SizeOfImage))
        return false;
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const std::uint32_t start = section->VirtualAddress;
        const std::uint32_t section_size = section->Misc.VirtualSize;
        if (section_size && rva >= start &&
            rva - start <= section_size &&
            size <= static_cast<std::size_t>(section_size - (rva - start)))
            return true;
    }
    return false;
}

inline bool IsKnownTargetUnwindProfile(
    std::uint8_t flags, std::uint8_t prolog, std::uint8_t code_count) {
    return (flags == 0 && prolog == 23 && code_count == 5) ||
        (flags == 2 && prolog == 19 && code_count == 5) ||
        (flags == 3 && prolog == 19 && code_count == 5);
}

inline bool HasRuntimeFunction(
    const std::uint8_t* base,
    const IMAGE_NT_HEADERS64* nt,
    std::uint32_t target_rva,
    std::uint32_t expected_begin,
    std::uint32_t expected_end) {
    if (!base || !nt || expected_end <= expected_begin ||
        target_rva < expected_begin || target_rva >= expected_end)
        return false;
    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!directory.VirtualAddress || directory.Size < sizeof(RUNTIME_FUNCTION) ||
        directory.VirtualAddress >= nt->OptionalHeader.SizeOfImage ||
        directory.Size > nt->OptionalHeader.SizeOfImage - directory.VirtualAddress) return false;

    // This VCS executable has a present but zero-filled .pdata directory.
    // Its exact code ranges are instead anchored by the unique signatures
    // checked by the callers and the INT3 byte immediately after each range.
    if (HasEmptyExceptionDirectory(base, nt)) {
        const std::size_t range_size =
            static_cast<std::size_t>(expected_end - expected_begin) + 1;
        return HasExecutableRange(nt, expected_begin, range_size) &&
            base[expected_end] == 0xCC;
    }

    const auto* functions = reinterpret_cast<const RUNTIME_FUNCTION*>(base + directory.VirtualAddress);
    const std::size_t count = directory.Size / sizeof(RUNTIME_FUNCTION);
    for (std::size_t i = 0; i < count; ++i) {
        const RUNTIME_FUNCTION& function = functions[i];
        if (function.BeginAddress <= target_rva && target_rva < function.EndAddress) {
            return function.BeginAddress == expected_begin && function.EndAddress == expected_end;
        }
    }
    return false;
}

inline bool HasRuntimeFunctionMetadata(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uint32_t expected_begin, std::uint32_t expected_end,
    std::uint8_t expected_flags, std::uint8_t expected_prolog,
    std::uint8_t expected_code_count) {
    if (!HasRuntimeFunction(base, nt, expected_begin,
            expected_begin, expected_end))
        return false;
    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (HasEmptyExceptionDirectory(base, nt)) {
        // The callers independently verify the target function's byte
        // signature; retain the known unwind-profile constraints here.
        return HasExecutableRange(nt, expected_begin, expected_prolog) &&
            IsKnownTargetUnwindProfile(
                expected_flags, expected_prolog, expected_code_count);
    }
    const auto* functions = reinterpret_cast<const RUNTIME_FUNCTION*>(
        base + directory.VirtualAddress);
    const std::size_t count = directory.Size / sizeof(RUNTIME_FUNCTION);
    for (std::size_t i = 0; i < count; ++i) {
        const RUNTIME_FUNCTION& function = functions[i];
        if (function.BeginAddress != expected_begin ||
            function.EndAddress != expected_end)
            continue;
        if (!RvaRangeValid(function.UnwindData, 4,
                nt->OptionalHeader.SizeOfImage))
            return false;
        const std::uint8_t* unwind = base + function.UnwindData;
        return (unwind[0] & 0x07u) == 1u &&
            (unwind[0] >> 3) == expected_flags &&
            unwind[1] == expected_prolog &&
            unwind[2] == expected_code_count;
    }
    return false;
}

inline bool HasRuntimeFunctionPrologueMetadata(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uint32_t expected_begin, std::uint8_t expected_flags,
    std::uint8_t expected_prolog, std::uint8_t expected_code_count) {
    if (!base || !nt) return false;
    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (HasEmptyExceptionDirectory(base, nt)) {
        // The vtable thunk caller checks the exact 23-byte prologue before
        // reaching this fallback; this validates its executable range/profile.
        return HasExecutableRange(nt, expected_begin, expected_prolog) &&
            IsKnownTargetUnwindProfile(
                expected_flags, expected_prolog, expected_code_count);
    }
    if (!directory.VirtualAddress ||
        directory.Size < sizeof(RUNTIME_FUNCTION) ||
        directory.VirtualAddress >= nt->OptionalHeader.SizeOfImage ||
        directory.Size > nt->OptionalHeader.SizeOfImage -
            directory.VirtualAddress)
        return false;
    const auto* functions = reinterpret_cast<const RUNTIME_FUNCTION*>(
        base + directory.VirtualAddress);
    const std::size_t count = directory.Size / sizeof(RUNTIME_FUNCTION);
    for (std::size_t i = 0; i < count; ++i) {
        const RUNTIME_FUNCTION& function = functions[i];
        if (function.BeginAddress != expected_begin ||
            function.EndAddress <= expected_begin + expected_prolog ||
            !RvaRangeValid(function.UnwindData, 4,
                nt->OptionalHeader.SizeOfImage))
            continue;
        const std::uint8_t* unwind = base + function.UnwindData;
        return (unwind[0] & 0x07u) == 1u &&
            (unwind[0] >> 3) == expected_flags &&
            unwind[1] == expected_prolog &&
            unwind[2] == expected_code_count;
    }
    return false;
}

inline bool HasBaseTypeInHierarchy(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uint32_t col_rva, std::uint32_t base_type_descriptor_rva) {
    if (!RvaRangeValid(col_rva, 24, nt->OptionalHeader.SizeOfImage))
        return false;
    std::uint32_t hierarchy_rva = 0;
    std::memcpy(&hierarchy_rva, base + col_rva + 16,
        sizeof(hierarchy_rva));
    if (!RvaRangeValid(hierarchy_rva, 16,
            nt->OptionalHeader.SizeOfImage))
        return false;
    std::uint32_t hierarchy_signature = 0;
    std::memcpy(&hierarchy_signature, base + hierarchy_rva,
        sizeof(hierarchy_signature));
    if (hierarchy_signature != 0) return false;
    std::uint32_t base_count = 0;
    std::uint32_t base_array_rva = 0;
    std::memcpy(&base_count, base + hierarchy_rva + 8,
        sizeof(base_count));
    std::memcpy(&base_array_rva, base + hierarchy_rva + 12,
        sizeof(base_array_rva));
    if (!base_count || base_count > 64 ||
        !RvaRangeValid(base_array_rva,
            static_cast<std::size_t>(base_count) * sizeof(std::uint32_t),
            nt->OptionalHeader.SizeOfImage))
        return false;
    for (std::uint32_t i = 0; i < base_count; ++i) {
        std::uint32_t descriptor_rva = 0;
        std::memcpy(&descriptor_rva,
            base + base_array_rva + i * sizeof(std::uint32_t),
            sizeof(descriptor_rva));
        if (!RvaRangeValid(descriptor_rva, sizeof(std::uint32_t),
                nt->OptionalHeader.SizeOfImage))
            return false;
        std::uint32_t type_descriptor_rva = 0;
        std::memcpy(&type_descriptor_rva, base + descriptor_rva,
            sizeof(type_descriptor_rva));
        if (type_descriptor_rva == base_type_descriptor_rva)
            return true;
    }
    return false;
}

inline bool EqualAsciiNoCase(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char ca = static_cast<unsigned char>(*a++);
        unsigned char cb = static_cast<unsigned char>(*b++);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + ('a' - 'A'));
        if (ca != cb) return false;
    }
    return *a == *b;
}

inline bool RvaRangeValid(std::uint32_t rva, std::size_t size, std::uint32_t image_size) {
    return rva < image_size && size <= static_cast<std::size_t>(image_size - rva);
}

inline bool BoundedStringEquals(const char* candidate, std::size_t available, const char* expected) {
    if (!candidate || !expected) return false;
    for (std::size_t i = 0; i < available; ++i) {
        if (candidate[i] != expected[i]) return false;
        if (candidate[i] == '\0') return expected[i] == '\0';
    }
    return false;
}



inline bool IsExecutableRva(const IMAGE_NT_HEADERS64* nt, std::uint32_t rva) {
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const std::uint32_t start = section->VirtualAddress;
        const std::uint32_t size = section->Misc.VirtualSize;
        if (size && rva >= start && rva - start < size) return true;
    }
    return false;
}

inline bool HasScalarDeletingDestructorThunk(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uint32_t thunk_rva, std::uint32_t image_size) {
    static const std::uint8_t expected_prologue[23] = {
        0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24,
        0x08, 0x55, 0x57, 0x48, 0x81, 0xEC, 0xE8, 0x00,
        0x00, 0x00, 0x48, 0x8D, 0x6C, 0x24, 0x20
    };
    if (!base || !nt ||
        !RvaRangeValid(thunk_rva, 5, image_size) ||
        !IsExecutableRva(nt, thunk_rva) ||
        base[thunk_rva] != 0xE9)
        return false;

    std::int32_t displacement = 0;
    std::memcpy(&displacement, base + thunk_rva + 1,
        sizeof(displacement));
    const std::int64_t target_rva64 =
        static_cast<std::int64_t>(thunk_rva) + 5 + displacement;
    if (target_rva64 < 0 ||
        target_rva64 >= static_cast<std::int64_t>(image_size))
        return false;
    const std::uint32_t target_rva =
        static_cast<std::uint32_t>(target_rva64);
    return RvaRangeValid(target_rva, sizeof(expected_prologue), image_size) &&
        IsExecutableRva(nt, target_rva) &&
        std::memcmp(base + target_rva, expected_prologue,
            sizeof(expected_prologue)) == 0 &&
        HasRuntimeFunctionPrologueMetadata(
            base, nt, target_rva, 0, 23, 5);
}

inline bool IsSectionRange(
    const IMAGE_NT_HEADERS64* nt,
    std::uint32_t rva,
    std::size_t size,
    const char* section_name) {
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (std::memcmp(section->Name, section_name, std::strlen(section_name) + 1) != 0) continue;
        const std::uint32_t start = section->VirtualAddress;
        const std::uint32_t section_size = section->Misc.VirtualSize;
        return section_size && rva >= start && rva - start <= section_size &&
            size <= static_cast<std::size_t>(section_size - (rva - start));
    }
    return false;
}

inline bool ValidateVtable(
    const std::uint8_t* base,
    const IMAGE_NT_HEADERS64* nt,
    std::uint32_t vtable_rva,
    std::uint32_t col_rva,
    std::uint32_t type_descriptor_rva,
    const char* type_name,
    std::size_t slot_count,
    const std::uint32_t* expected_prefix,
    std::size_t prefix_count,
    std::uint32_t expected_last) {
    const std::size_t table_size = slot_count * sizeof(std::uintptr_t);
    if (!slot_count || !RvaRangeValid(vtable_rva, table_size, nt->OptionalHeader.SizeOfImage) ||
        vtable_rva < sizeof(std::uintptr_t) ||
        !IsSectionRange(nt, vtable_rva - sizeof(std::uintptr_t), table_size + sizeof(std::uintptr_t), ".rdata") ||
        !RvaRangeValid(col_rva, 6 * sizeof(std::uint32_t), nt->OptionalHeader.SizeOfImage) ||
        !RvaRangeValid(type_descriptor_rva, 16 + 1, nt->OptionalHeader.SizeOfImage)) return false;

    const std::uintptr_t col_pointer =
        *reinterpret_cast<const std::uintptr_t*>(base + vtable_rva - sizeof(std::uintptr_t));
    if (col_pointer != reinterpret_cast<std::uintptr_t>(base + col_rva)) return false;

    const auto* col = reinterpret_cast<const std::uint32_t*>(base + col_rva);
    if (col[0] != 1 || col[1] != 0 || col[2] != 0 ||
        col[3] != type_descriptor_rva || col[5] != col_rva) return false;

    const char* actual_type_name = reinterpret_cast<const char*>(base + type_descriptor_rva + 16);
    const std::size_t type_name_available =
        nt->OptionalHeader.SizeOfImage - type_descriptor_rva - 16;
    if (!BoundedStringEquals(actual_type_name, type_name_available, type_name)) return false;

    const auto* table = reinterpret_cast<const std::uintptr_t*>(base + vtable_rva);
    const std::uintptr_t image_base = reinterpret_cast<std::uintptr_t>(base);
    for (std::size_t i = 0; i < slot_count; ++i) {
        if (table[i] < image_base || table[i] - image_base >= nt->OptionalHeader.SizeOfImage) return false;
        if (!IsExecutableRva(nt, static_cast<std::uint32_t>(table[i] - image_base))) return false;
    }

    if (prefix_count > slot_count || !expected_prefix) return false;
    for (std::size_t i = 0; i < prefix_count; ++i) {
        if (table[i] != image_base + expected_prefix[i]) return false;
    }
    return table[slot_count - 1] == image_base + expected_last;
}

inline PVOID* FindImportSlot(
    std::uint8_t* base,
    const IMAGE_NT_HEADERS64* nt,
    const char* dll_name,
    const char* function_name) {
    const IMAGE_DATA_DIRECTORY& directory =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress || directory.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR) ||
        !RvaRangeValid(directory.VirtualAddress, directory.Size, nt->OptionalHeader.SizeOfImage)) return nullptr;

    auto* descriptors = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
    const std::size_t descriptor_count = directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    PVOID* found = nullptr;
    bool terminated = false;

    for (std::size_t d = 0; d < descriptor_count; ++d) {
        IMAGE_IMPORT_DESCRIPTOR& descriptor = descriptors[d];
        if (!descriptor.Name && !descriptor.FirstThunk && !descriptor.OriginalFirstThunk) {
            terminated = true;
            break;
        }
        if (!descriptor.Name || !descriptor.FirstThunk) continue;
        if (!RvaRangeValid(descriptor.Name, 1, nt->OptionalHeader.SizeOfImage)) return nullptr;

        const char* imported_dll = reinterpret_cast<const char*>(base + descriptor.Name);
        const std::size_t dll_available = nt->OptionalHeader.SizeOfImage - descriptor.Name;
        if (!std::memchr(imported_dll, '\0', dll_available)) return nullptr;
        if (!EqualAsciiNoCase(imported_dll, dll_name)) continue;
        if (!descriptor.OriginalFirstThunk) return nullptr;

        if (!RvaRangeValid(descriptor.OriginalFirstThunk, sizeof(IMAGE_THUNK_DATA64), nt->OptionalHeader.SizeOfImage) ||
            !RvaRangeValid(descriptor.FirstThunk, sizeof(IMAGE_THUNK_DATA64), nt->OptionalHeader.SizeOfImage)) return nullptr;

        auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor.OriginalFirstThunk);
        auto* iat = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor.FirstThunk);
        const std::size_t max_thunks = (nt->OptionalHeader.SizeOfImage - descriptor.OriginalFirstThunk) / sizeof(IMAGE_THUNK_DATA64);

        for (std::size_t i = 0; i < max_thunks; ++i) {
            if (!names[i].u1.AddressOfData) break;
            if (IMAGE_SNAP_BY_ORDINAL64(names[i].u1.Ordinal)) continue;

            const std::uint64_t name_rva64 = names[i].u1.AddressOfData;
            if (name_rva64 > 0xFFFFFFFFu) return nullptr;
            const std::uint32_t name_rva = static_cast<std::uint32_t>(name_rva64);
            if (!RvaRangeValid(name_rva, sizeof(WORD) + 1, nt->OptionalHeader.SizeOfImage) ||
                !RvaRangeValid(descriptor.FirstThunk + static_cast<std::uint32_t>(i * sizeof(IMAGE_THUNK_DATA64)),
                               sizeof(IMAGE_THUNK_DATA64), nt->OptionalHeader.SizeOfImage)) return nullptr;

            const auto* import_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + name_rva);
            const std::size_t name_available = nt->OptionalHeader.SizeOfImage - name_rva - sizeof(WORD);
            if (BoundedStringEquals(reinterpret_cast<const char*>(import_name->Name), name_available, function_name)) {
                if (found) return nullptr;
                found = reinterpret_cast<PVOID*>(&iat[i].u1.Function);
            }
        }
    }
    if (!terminated) return nullptr;
    return found;
}

} // namespace detail

struct BootstrapProfile {
    HMODULE module = nullptr;
    std::uintptr_t base = 0;
    PVOID* create_file_a_iat = nullptr;
    PVOID* create_file_w_iat = nullptr;
    PVOID* find_first_file_a_iat = nullptr;
    PVOID* find_first_file_ex_w_iat = nullptr;
    PVOID* direct3d_create9_iat = nullptr;
};

// Minimal, allocation-free identity check for the DllMain bootstrap path.
// Full signature, RTTI, and vtable validation remains in ValidateTarget().
inline bool ValidateBootstrapTarget(
    HMODULE module,
    BootstrapProfile& output,
    const char** failure_reason = nullptr) {
    output = BootstrapProfile{};
    if (failure_reason) *failure_reason = nullptr;
    const auto reject = [failure_reason](const char* reason) {
        if (failure_reason) *failure_reason = reason;
        return false;
    };

    if (!module) return reject("game module handle is null");
    if (module != GetModuleHandleW(nullptr))
        return reject("module handle is not the main executable");

    auto* base = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
        dos->e_lfanew > 0x100000)
        return reject("DOS header signature or e_lfanew is invalid");

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return reject("NT signature mismatch");
    if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return reject("PE machine is not AMD64");
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return reject("optional header is not PE32+");
    if (nt->FileHeader.TimeDateStamp != 0x6B2233C4u)
        return reject("PE timestamp mismatch");
    if (nt->OptionalHeader.SizeOfImage != 0x2609000u)
        return reject("PE SizeOfImage mismatch");
    if (nt->OptionalHeader.AddressOfEntryPoint != 0x3AC78Bu)
        return reject("PE entrypoint RVA mismatch");

    const std::uint32_t entry_rva = nt->OptionalHeader.AddressOfEntryPoint;
    if (!detail::RvaRangeValid(entry_rva, 5, nt->OptionalHeader.SizeOfImage))
        return reject("entrypoint RVA is outside the image");
    const std::uint8_t expected_entry_jump[5] = {0xE9, 0x30, 0x11, 0x63, 0x00};
    if (std::memcmp(base + entry_rva, expected_entry_jump, sizeof(expected_entry_jump)) != 0)
        return reject("entrypoint jump bytes mismatch");

    std::int32_t entry_displacement = 0;
    std::memcpy(&entry_displacement, base + entry_rva + 1, sizeof(entry_displacement));
    const std::int64_t wrapper_rva64 =
        static_cast<std::int64_t>(entry_rva) + 5 + entry_displacement;
    if (wrapper_rva64 != 0x9DD8C0)
        return reject("entrypoint wrapper target RVA mismatch");
    if (!detail::RvaRangeValid(static_cast<std::uint32_t>(wrapper_rva64), 19,
                               nt->OptionalHeader.SizeOfImage))
        return reject("entrypoint wrapper is outside the image");
    if (!detail::HasRuntimeFunction(base, nt, static_cast<std::uint32_t>(wrapper_rva64),
                                    0x9DD8C0, 0x9DD8D3))
        return reject("entrypoint wrapper .pdata range mismatch");

    const std::uint8_t wrapper_prefix[10] =
        {0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x83, 0xEC, 0x28, 0xE8};
    const std::uint8_t wrapper_suffix[5] = {0x48, 0x83, 0xC4, 0x28, 0xC3};
    const std::uint32_t wrapper_rva = static_cast<std::uint32_t>(wrapper_rva64);
    if (std::memcmp(base + wrapper_rva, wrapper_prefix, sizeof(wrapper_prefix)) != 0 ||
        std::memcmp(base + wrapper_rva + 14, wrapper_suffix, sizeof(wrapper_suffix)) != 0)
        return reject("entrypoint wrapper instruction signature mismatch");

    struct ImportCheck {
        const char* dll;
        const char* name;
        std::uint32_t expected_rva;
        PVOID* BootstrapProfile::*member;
    };
    const ImportCheck imports[] = {
        {"KERNEL32.dll", "CreateFileA", 0x2597358, &BootstrapProfile::create_file_a_iat},
        {"KERNEL32.dll", "CreateFileW", 0x2597588, &BootstrapProfile::create_file_w_iat},
        {"KERNEL32.dll", "FindFirstFileA", 0x25973A0, &BootstrapProfile::find_first_file_a_iat},
        {"KERNEL32.dll", "FindFirstFileExW", 0x25973F0, &BootstrapProfile::find_first_file_ex_w_iat},
        {"D3D9.dll", "Direct3DCreate9", 0x2597A78, &BootstrapProfile::direct3d_create9_iat},
    };

    BootstrapProfile candidate{};
    candidate.module = module;
    candidate.base = reinterpret_cast<std::uintptr_t>(base);
    for (const ImportCheck& check : imports) {
        PVOID* slot = detail::FindImportSlot(base, nt, check.dll, check.name);
        if (!slot || !*slot ||
            reinterpret_cast<std::uintptr_t>(slot) - candidate.base != check.expected_rva)
            return reject(check.name);
        candidate.*(check.member) = slot;
    }

    output = candidate;
    return true;
}
inline bool ValidateTarget(HMODULE module, TargetProfile& output) {
    output = TargetProfile{};
    if (!module || module != GetModuleHandleW(nullptr)) return false;

    auto* base = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) return false;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->FileHeader.TimeDateStamp != 0x6B2233C4u ||
        nt->OptionalHeader.SizeOfImage != 0x2609000u ||
        nt->OptionalHeader.AddressOfEntryPoint != 0x3AC78Bu) return false;

    const std::uint32_t image_size = nt->OptionalHeader.SizeOfImage;
    const std::uint32_t entry_rva = nt->OptionalHeader.AddressOfEntryPoint;
    if (!detail::RvaRangeValid(entry_rva, 5, image_size)) return false;

    const std::uint8_t expected_entry_jump[5] = {0xE9, 0x30, 0x11, 0x63, 0x00};
    if (std::memcmp(base + entry_rva, expected_entry_jump, sizeof(expected_entry_jump)) != 0) return false;

    std::int32_t entry_displacement = 0;
    std::memcpy(&entry_displacement, base + entry_rva + 1, sizeof(entry_displacement));
    const std::int64_t wrapper_rva64 = static_cast<std::int64_t>(entry_rva) + 5 + entry_displacement;
    if (wrapper_rva64 != 0x9DD8C0 ||
        !detail::RvaRangeValid(static_cast<std::uint32_t>(wrapper_rva64), 19, image_size)) return false;
    const std::uint32_t wrapper_rva = static_cast<std::uint32_t>(wrapper_rva64);

    detail::ParsedPattern wrapper_pattern;
    if (!detail::ParsePattern("48 89 4C 24 08 48 83 EC 28 E8 ?? ?? ?? ?? 48 83 C4 28 C3", wrapper_pattern)) return false;
    std::uint32_t wrapper_hit = 0;
    if (!detail::FindUniquePattern(base, nt, wrapper_pattern, wrapper_hit) || wrapper_hit != wrapper_rva ||
        !detail::HasRuntimeFunction(base, nt, wrapper_rva, 0x9DD8C0, 0x9DD8D3)) return false;

    struct SignatureCheck {
        const char* pattern;
        std::uint32_t hit;
        std::uint32_t function_begin;
        std::uint32_t function_end;
        std::uintptr_t TargetProfile::*member;
    };

    const SignatureCheck signatures[] = {
        {"48 8B 85 00 01 00 00 8B 00 48 8B 0D ?? ?? ?? ?? 0F B6 04 01 88 45 04", 0x52328F, 0x523270, 0x5232C8, &TargetProfile::scm_space_global_accessor},
        {"81 7D 24 F2 04 00 00 75 17 8B 55 24 48 8B 8D E0 01 00 00", 0x522F21, 0x522E80, 0x5231A5, &TargetProfile::scm_process_one_command},
        {"0F B7 85 00 01 00 00 66 89 85 C0 00 00 00 0F B7 85 00 01 00 00 66 FF C8 66 89 85 00 01 00 00", 0x50DABF, 0x50DA90, 0x50DCBC, &TargetProfile::scm_collect_params},
        {"0F B6 45 04 3D E6 00 00 00 0F 8C", 0x50E133, 0x50E100, 0x50E3D1, &TargetProfile::scm_get_var_ptr},
        {"0F B6 80 10 02 00 00 85 C0 74 2E 0F B6 85 F8 00 00 00", 0x52470A, 0x5246E0, 0x524851, &TargetProfile::scm_update_compare},
        {"48 8B 05 ?? ?? ?? ?? 48 89 45 08 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 8B 4D 08 E8 ?? ?? ?? ?? 48 8B 45 08 8B 0D", 0x52415E, 0x524140, 0x5241DA, &TargetProfile::scm_start_new_script},
        {"48 89 4C 24 08 55 57 48 81 EC 38 02 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 56 00 00 00 B8 CC CC CC CC F3 AB 48 8B 8C 24 58 02 00 00 48 8B 05 95 96 6D 00 48 33 C5 48 89 85 00 02 00 00 48 8D 0D", 0x5E4E20, 0x5E4E20, 0x5E5251, &TargetProfile::dat_directive_parser},
        {"48 89 4C 24 08 55 57 48 81 EC 48 01 00 00 48 8D 6C 24 20 48 8D 0D 6C 0A F7 01 E8 15 38 D8 FF E8 E4 9B D7 FF 48 8B 95 40 01 00 00 48 8D 0D 56 A9", 0x62DB60, 0x62DB60, 0x62E113, &TargetProfile::streaming_setup},
        {"48 89 54 24 10 48 89 4C 24 08 55 57 48 81 EC 48 01 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 1A 00 00 00 B8 CC CC CC CC F3 AB 48 8B 8C 24 68 01 00 00 48 8B 05 90 51 4A 00 48 33 C5 48 89 85 18 01 00 00 48 8D 0D BE 88 D8 01 E8 26 80 B9 FF 48 8D", 0x819320, 0x819320, 0x8193F2, &TargetProfile::gta3_img_pair_loader},
        {"40 55 57 48 81 EC B8 01 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 36 00 00 00 B8 CC CC CC CC F3 AB 48 8D 0D 40 85 D8 01 E8 A8 7C B9 FF C6 85 B4 00", 0x8196C0, 0x8196C0, 0x8197E8, &TargetProfile::txd_img_directory_loader},
        {"40 55 57 48 81 EC B8 04 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 C6 00 00 00 B8 CC CC CC CC F3 AB 48 8B 05 31 47 44 00 48 33 C5 48 89 85 80 04 00", 0x879D90, 0x879D90, 0x87A2D0, &TargetProfile::txd_img_archive_loader},
        {"48 89 4C 24 08 55 57 48 81 EC E8 00 00 00 48 8D 6C 24 20 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 85 E0 00 00 00 48 83 C0 08 48 8B C8 E8 ?? ?? ?? ?? 90 48 8B 85 E0 00 00 00 48 8D 0D ?? ?? ?? ?? 48 89 08", 0x69F950, 0x69F950, 0x69FDFF, &TargetProfile::entity_constructor},
        {"48 89 4C 24 08 55 57 48 81 EC E8 00 00 00 48 8D 6C 24 20 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 85 E0 00 00 00 48 8D 0D ?? ?? ?? ?? 48 89 08 48 8B 8D E0 00 00 00 E8 ?? ?? ?? ?? 48 8B 8D E0 00 00 00 E8 ?? ?? ?? ?? 48 8B 85 E0 00 00 00 48 83 C0 08 48 8B C8 E8 ?? ?? ?? ?? 90 48 8D A5 C8 00 00 00 5F 5D C3", 0x69FF30, 0x69FF30, 0x69FF96, &TargetProfile::entity_destructor},
    };

    TargetProfile candidate{};
    candidate.module = module;
    candidate.base = reinterpret_cast<std::uintptr_t>(base);
    candidate.image_size = image_size;
    candidate.entrypoint_wrapper = candidate.base + wrapper_rva;

    for (const SignatureCheck& check : signatures) {
        detail::ParsedPattern pattern;
        std::uint32_t hit = 0;
        if (!detail::ParsePattern(check.pattern, pattern) ||
            !detail::FindUniquePattern(base, nt, pattern, hit) || hit != check.hit ||
            !detail::HasRuntimeFunction(base, nt, hit, check.function_begin, check.function_end)) return false;
        candidate.*(check.member) = candidate.base + hit;
    }

    if (!detail::HasRuntimeFunctionMetadata(
            base, nt, 0x69F950, 0x69FDFF, 2, 19, 5) ||
        !detail::HasRuntimeFunctionMetadata(
            base, nt, 0x69FF30, 0x69FF96, 3, 19, 5))
        return false;

    const std::uint32_t scm_hit_rva = 0x52328F;
    const std::uint32_t rip_instruction_rva = scm_hit_rva + 9;
    if (!detail::RvaRangeValid(rip_instruction_rva, 7, image_size)) return false;
    std::int32_t rip_displacement = 0;
    std::memcpy(&rip_displacement, base + rip_instruction_rva + 3, sizeof(rip_displacement));
    const std::int64_t global_slot_rva64 = static_cast<std::int64_t>(rip_instruction_rva) + 7 + rip_displacement;
    if (global_slot_rva64 != 0x1925190 || !detail::RvaRangeValid(static_cast<std::uint32_t>(global_slot_rva64), sizeof(void*), image_size)) return false;

    bool global_in_data = false;
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (std::strncmp(reinterpret_cast<const char*>(section->Name), ".data", 5) == 0) {
            const std::uint32_t start = section->VirtualAddress;
            const std::uint32_t size = section->Misc.VirtualSize;
            global_in_data = start <= static_cast<std::uint32_t>(global_slot_rva64) &&
                static_cast<std::uint32_t>(global_slot_rva64) + sizeof(void*) <= start + size;
            break;
        }
    }
    if (!global_in_data) return false;
    candidate.scm_space_pointer_slot = candidate.base + static_cast<std::uintptr_t>(global_slot_rva64);

    struct ImportCheck {
        const char* name;
        std::uint32_t expected_rva;
        PVOID* TargetProfile::*member;
    };
    const ImportCheck imports[] = {
        {"CreateFileA", 0x2597358, &TargetProfile::create_file_a_iat},
        {"CreateFileW", 0x2597588, &TargetProfile::create_file_w_iat},
        {"FindFirstFileA", 0x25973A0, &TargetProfile::find_first_file_a_iat},
        {"FindFirstFileExW", 0x25973F0, &TargetProfile::find_first_file_ex_w_iat},
        {"ReadFile", 0x2597140, &TargetProfile::read_file_iat},
        {"GetFileSize", 0x2597138, &TargetProfile::get_file_size_iat},
        {"SetFilePointerEx", 0x2597150, &TargetProfile::set_file_pointer_ex_iat},
        {"DeleteFileA", 0x25971F8, &TargetProfile::delete_file_a_iat},
    };

    for (const ImportCheck& check : imports) {
        PVOID* slot = detail::FindImportSlot(base, nt, "KERNEL32.dll", check.name);
        if (!slot || !*slot || reinterpret_cast<std::uintptr_t>(slot) - candidate.base != check.expected_rva) return false;
        candidate.*(check.member) = slot;
    }

    // These imports are optional in the target executable. When present, hook
    // them so existence checks see the same loose-file/DAT/IMG overlays as opens.
    candidate.get_file_attributes_a_iat =
        detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesA");
    candidate.get_file_attributes_w_iat =
        detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesW");
    candidate.get_file_attributes_ex_a_iat =
        detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesExA");
    candidate.get_file_attributes_ex_w_iat =
        detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesExW");
    candidate.find_first_file_ex_a_iat =
        detail::FindImportSlot(base, nt, "KERNEL32.dll", "FindFirstFileExA");
    candidate.bink_open_iat =
        detail::FindImportSlot(base, nt, "binkw64.dll", "BinkOpen");
    if (!candidate.bink_open_iat)
        candidate.bink_open_iat =
            detail::FindImportSlot(base, nt, "bink2w64.dll", "BinkOpen");
    if (candidate.bink_open_iat && !*candidate.bink_open_iat)
        candidate.bink_open_iat = nullptr;
    candidate.bass_stream_create_file_iat =
        detail::FindImportSlot(base, nt, "bass.dll", "BASS_StreamCreateFile");
    candidate.bass_music_load_iat =
        detail::FindImportSlot(base, nt, "bass.dll", "BASS_MusicLoad");
    candidate.bass_sample_load_iat =
        detail::FindImportSlot(base, nt, "bass.dll", "BASS_SampleLoad");
    if (candidate.bass_stream_create_file_iat &&
        !*candidate.bass_stream_create_file_iat)
        candidate.bass_stream_create_file_iat = nullptr;
    if (candidate.bass_music_load_iat && !*candidate.bass_music_load_iat)
        candidate.bass_music_load_iat = nullptr;
    if (candidate.bass_sample_load_iat && !*candidate.bass_sample_load_iat)
        candidate.bass_sample_load_iat = nullptr;

    const std::uint32_t entity_prefix[] = {0x3AA94F, 0x3B121D, 0x3A8965, 0x3A7588};
    const std::uint32_t building_prefix[] = {0x3AA94F, 0x3AF93B, 0x3A8965, 0x3A7588};
    const std::uint32_t treadable_prefix[] = {0x3AA94F, 0x3A5BFC, 0x3A8965, 0x3A7588};
    const std::uint32_t dummy_prefix[] = {0x3AA94F, 0x3A9829, 0x3ADD0C, 0x3A4347};
    const std::uint32_t dummy_object_prefix[] = {0x3AA94F, 0x3A7EB6, 0x3ADD0C, 0x3A4347};
    const std::uint32_t physical_prefix[] = {0x3AA94F, 0x3B0967, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t cutscene_object_prefix[] = {0x3AA94F, 0x3A91FD, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t object_prefix[] = {0x3AA94F, 0x3B1E52, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t projectile_prefix[] = {0x3AA94F, 0x3ACE8E, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t stinger_segment_prefix[] = {0x3AA94F, 0x3A467B, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t civilian_ped_prefix[] = {0x3AA94F, 0x3A7DEE, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t ped_prefix[] = {0x3AA94F, 0x3ADF7D, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t cop_ped_prefix[] = {0x3AA94F, 0x3B15AB, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t emergency_ped_prefix[] = {0x3AA94F, 0x3A7F92, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t player_ped_prefix[] = {0x3AA94F, 0x3A4059, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t vehicle_prefix[] = {0x3AA94F, 0x3A7C36, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t automobile_prefix[] = {0x3AA94F, 0x3A4FE5, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t bike_prefix[] = {0x3AA94F, 0x3AC849, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t boat_prefix[] = {0x3AA94F, 0x3A65F7, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t heli_prefix[] = {0x3AE9B4, 0x3A6200, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t plane_prefix[] = {0x3AA94F, 0x3AC600, 0x3AF62F, 0x3AC0A6};
    const std::uint32_t train_prefix[] = {0x3AA94F, 0x3A81B8, 0x3AF62F, 0x3AC0A6};

    struct VtableCheck {
        std::uint32_t vtable_rva;
        std::uint32_t col_rva;
        std::uint32_t type_descriptor_rva;
        const char* type_name;
        std::size_t slot_count;
        const std::uint32_t* prefix;
        std::uint32_t last_function_rva;
        std::uintptr_t TargetProfile::*member;
    };
    const VtableCheck vtables[] = {
        {0xB72E08, 0xC3D538, 0xCC0FA8, ".?AVCEntity@@", 18, entity_prefix, 0x3A3415, &TargetProfile::entity_vtable},
        {0xB60B08, 0xC3D190, 0xCC0FF8, ".?AVCBuilding@@", 19, building_prefix, 0x3A6430, &TargetProfile::building_vtable},
        {0xB60BC8, 0xC3D230, 0xCC1020, ".?AVCTreadable@@", 19, treadable_prefix, 0x3AAD05, &TargetProfile::treadable_vtable},
        {0xB60C88, 0xC3D2D8, 0xCC1048, ".?AVCDummy@@", 18, dummy_prefix, 0x3A3415, &TargetProfile::dummy_vtable},
        {0xB60D40, 0xC3D378, 0xCC1070, ".?AVCDummyObject@@", 18, dummy_object_prefix, 0x3A3415, &TargetProfile::dummy_object_vtable},
        {0xB75040, 0xC3D5D8, 0xCC10F8, ".?AVCPhysical@@", 19, physical_prefix, 0x3B0877, &TargetProfile::physical_vtable},
        {0xB798D0, 0xC3DE20, 0xCC13F8, ".?AVCCutsceneObject@@", 19, cutscene_object_prefix, 0x3B0877, &TargetProfile::cutscene_object_vtable},
        {0xB7A420, 0xC3DF48, 0xCC1428, ".?AVCObject@@", 19, object_prefix, 0x3B0877, &TargetProfile::object_vtable},
        {0xB7BC18, 0xC3DF78, 0xCC1450, ".?AVCProjectile@@", 19, projectile_prefix, 0x3B0877, &TargetProfile::projectile_vtable},
        {0xB7C128, 0xC3E028, 0xCC1478, ".?AVCStingerSegment@@", 19, stinger_segment_prefix, 0x3B0877, &TargetProfile::stinger_segment_vtable},
        {0xB7C660, 0xC3E0D8, 0xCC14A8, ".?AVCCivilianPed@@", 22, civilian_ped_prefix, 0x3A77C7, &TargetProfile::civilian_ped_vtable},
        {0xB83C90, 0xC3E360, 0xCC14D8, ".?AVCPed@@", 22, ped_prefix, 0x3A77C7, &TargetProfile::ped_vtable},
        {0xB7CE20, 0xC3E200, 0xCC14F8, ".?AVCCopPed@@", 22, cop_ped_prefix, 0x3A77C7, &TargetProfile::cop_ped_vtable},
        {0xB7D0A8, 0xC3E2B0, 0xCC1520, ".?AVCEmergencyPed@@", 22, emergency_ped_prefix, 0x3A77C7, &TargetProfile::emergency_ped_vtable},
        {0xB8D830, 0xC3E778, 0xCC16B8, ".?AVCPlayerPed@@", 22, player_ped_prefix, 0x3A9E5F, &TargetProfile::player_ped_vtable},
        {0xBB44B8, 0xC3ECC0, 0xCC16E0, ".?AVCVehicle@@", 42, vehicle_prefix, 0x3A3B95, &TargetProfile::vehicle_vtable},
        {0xBABED8, 0xC3E8A0, 0xCC1708, ".?AVCAutomobile@@", 42, automobile_prefix, 0x3A3267, &TargetProfile::automobile_vtable},
        {0xBAE480, 0xC3E950, 0xCC1730, ".?AVCBike@@", 42, bike_prefix, 0x3AB692, &TargetProfile::bike_vtable},
        {0xBAF9B8, 0xC3EA00, 0xCC1758, ".?AVCBoat@@", 42, boat_prefix, 0x3B1D2B, &TargetProfile::boat_vtable},
        {0xBB1EF0, 0xC3EAB0, 0xCC1780, ".?AVCHeli@@", 42, heli_prefix, 0x3A3B95, &TargetProfile::heli_vtable},
        {0xBB2AD8, 0xC3EB60, 0xCC17A8, ".?AVCPlane@@", 42, plane_prefix, 0x3A3B95, &TargetProfile::plane_vtable},
        {0xBB2D08, 0xC3EC10, 0xCC17D0, ".?AVCTrain@@", 42, train_prefix, 0x3A3B95, &TargetProfile::train_vtable},
    };

    for (const VtableCheck& check : vtables) {
        if (!detail::ValidateVtable(
                base, nt, check.vtable_rva, check.col_rva, check.type_descriptor_rva,
                check.type_name, check.slot_count, check.prefix, 4, check.last_function_rva)) return false;
        candidate.*(check.member) = candidate.base + check.vtable_rva;
    }

    // All profiled concrete entity types must inherit the validated CEntity
    // base. This makes the common constructor/destructor lifecycle hooks applicable.
    const std::uint32_t entity_type_descriptor_rva =
        vtables[0].type_descriptor_rva;
    for (const VtableCheck& check : vtables) {
        if (!detail::HasBaseTypeInHierarchy(
                base, nt, check.col_rva, entity_type_descriptor_rva))
            return false;
    }

    // CEntity's slot 1 is also a scalar-deleting thunk in this executable.
    // Validate its real ABI, but leave the base slot unpatched: the base
    // destructor-body hook is the fallback for every derived destructor chain.
    if (!detail::HasScalarDeletingDestructorThunk(
            base, nt, vtables[0].prefix[1], image_size))
        return false;

    // All profiled concrete classes use the same validated scalar-deleting ABI.
    for (std::size_t i = 1; i < sizeof(vtables) / sizeof(vtables[0]); ++i) {
        if (!detail::HasScalarDeletingDestructorThunk(
                base, nt, vtables[i].prefix[1], image_size))
            return false;
    }

    output = candidate;
    return true;
}

} // namespace vcs_x64
} // namespace modloader
