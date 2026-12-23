#pragma once

#if !defined(_WIN64)
#error VCS game lifecycle adapter is x64-only.
#endif

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include <modloader/vcs_x64/target_profile.hpp>

namespace modloader {
namespace vcs_x64 {

enum class VcsGameState : std::int32_t {
    Startup = 0,
    InitLogoMpeg = 1,
    LogoMpeg = 2,
    InitIntroMpeg = 3,
    IntroMpeg = 4,
    InitOnce = 5,
    InitFrontend = 6,
    Frontend = 7,
    InitPlayingGame = 8,
    PlayingGame = 9
};

struct VcsGameLifecycleFlags {
    bool has_game_started = false;
    bool has_game_loaded = false;
};

inline VcsGameLifecycleFlags DeriveVcsGameLifecycleFlags(
    std::int32_t state, bool game_not_loaded, bool player_available) noexcept {
    const bool valid_state =
        state >= static_cast<std::int32_t>(VcsGameState::Startup) &&
        state <= static_cast<std::int32_t>(VcsGameState::PlayingGame);
    VcsGameLifecycleFlags flags{};
    flags.has_game_started = valid_state &&
        state >= static_cast<std::int32_t>(VcsGameState::Frontend);
    flags.has_game_loaded =
        state == static_cast<std::int32_t>(VcsGameState::PlayingGame) &&
        !game_not_loaded && player_available;
    return flags;
}

struct VcsGameLifecycleProfile {
    std::uintptr_t game_state = 0;
    std::uintptr_t game_not_loaded = 0;
    std::uintptr_t get_player_ped = 0;
};

namespace lifecycle_detail {

inline bool IsReadableNonExecutableRva(
    const IMAGE_NT_HEADERS64* nt, std::uint32_t rva, std::size_t size) {
    if (!nt || !detail::RvaRangeValid(rva, size, nt->OptionalHeader.SizeOfImage))
        return false;
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        const std::uint32_t start = section->VirtualAddress;
        const std::uint32_t virtual_size = section->Misc.VirtualSize;
        const std::uint32_t raw_size = section->SizeOfRawData;
        const std::uint32_t section_size = (std::max)(virtual_size, raw_size);
        if (!section_size || rva < start || rva - start > section_size ||
            size > static_cast<std::size_t>(section_size - (rva - start)))
            continue;
        const DWORD flags = section->Characteristics;
        return (flags & IMAGE_SCN_MEM_READ) != 0 &&
            (flags & IMAGE_SCN_MEM_EXECUTE) == 0;
    }
    return false;
}

inline bool ResolveDataRva(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uint32_t rva, std::size_t size, std::uintptr_t& output) {
    output = 0;
    if (!base || !IsReadableNonExecutableRva(nt, rva, size)) return false;
    output = reinterpret_cast<std::uintptr_t>(base + rva);
    return true;
}

inline bool ResolveRipGlobal(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    const char* signature, std::uint8_t displacement_offset,
    std::uint8_t next_instruction_offset, std::size_t value_size,
    std::uintptr_t& output) {
    output = 0;
    if (!base || !nt || !signature) return false;

    detail::ParsedPattern parsed{};
    std::uint32_t match_rva = 0;
    if (!detail::ParsePattern(signature, parsed) ||
        !detail::FindUniquePattern(base, nt, parsed, match_rva) ||
        !detail::RvaRangeValid(
            match_rva + displacement_offset, sizeof(std::int32_t),
            nt->OptionalHeader.SizeOfImage))
        return false;

    std::int32_t displacement = 0;
    std::memcpy(&displacement, base + match_rva + displacement_offset,
        sizeof(displacement));
    const std::int64_t target_rva =
        static_cast<std::int64_t>(match_rva) +
        static_cast<std::int64_t>(next_instruction_offset) + displacement;
    if (target_rva < 0 ||
        target_rva > static_cast<std::int64_t>(UINT32_MAX) ||
        !IsReadableNonExecutableRva(
            nt, static_cast<std::uint32_t>(target_rva), value_size))
        return false;

    output = reinterpret_cast<std::uintptr_t>(
        base + static_cast<std::uint32_t>(target_rva));
    return true;
}

inline bool ResolveCallTarget(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uint32_t function_rva, std::uint32_t call_offset,
    std::uint32_t& target_rva) {
    target_rva = 0;
    const std::uint32_t call_rva = function_rva + call_offset;
    if (!detail::RvaRangeValid(call_rva, 5, nt->OptionalHeader.SizeOfImage) ||
        base[call_rva] != 0xE8)
        return false;

    std::int32_t displacement = 0;
    std::memcpy(&displacement, base + call_rva + 1, sizeof(displacement));
    const std::int64_t target =
        static_cast<std::int64_t>(call_rva) + 5 + displacement;
    if (target < 0 || target > static_cast<std::int64_t>(UINT32_MAX) ||
        !detail::IsExecutableRva(nt, static_cast<std::uint32_t>(target)))
        return false;
    target_rva = static_cast<std::uint32_t>(target);
    return true;
}

inline bool FollowJumpThunks(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uint32_t& function_rva) {
    for (unsigned depth = 0; depth < 8; ++depth) {
        if (!detail::RvaRangeValid(function_rva, 7, nt->OptionalHeader.SizeOfImage))
            return false;
        const std::uint8_t* code = base + function_rva;
        std::int64_t target = -1;

        if (code[0] == 0xE9) {
            std::int32_t displacement = 0;
            std::memcpy(&displacement, code + 1, sizeof(displacement));
            target = static_cast<std::int64_t>(function_rva) + 5 + displacement;
        } else if (code[0] == 0xEB) {
            const auto displacement = static_cast<std::int8_t>(code[1]);
            target = static_cast<std::int64_t>(function_rva) + 2 + displacement;
        } else if (code[0] == 0xFF && code[1] == 0x25) {
            std::int32_t displacement = 0;
            std::memcpy(&displacement, code + 2, sizeof(displacement));
            const std::int64_t slot =
                static_cast<std::int64_t>(function_rva) + 6 + displacement;
            if (slot < 0 || slot > static_cast<std::int64_t>(UINT32_MAX) ||
                !detail::RvaRangeValid(static_cast<std::uint32_t>(slot),
                    sizeof(std::uintptr_t), nt->OptionalHeader.SizeOfImage))
                return false;
            std::uintptr_t absolute_target = 0;
            std::memcpy(&absolute_target, base + static_cast<std::uint32_t>(slot),
                sizeof(absolute_target));
            const std::uintptr_t image_base =
                reinterpret_cast<std::uintptr_t>(base);
            if (absolute_target < image_base ||
                absolute_target - image_base >= nt->OptionalHeader.SizeOfImage)
                return false;
            target = static_cast<std::int64_t>(absolute_target - image_base);
        } else if (code[0] == 0x48 && code[1] == 0xFF && code[2] == 0x25) {
            std::int32_t displacement = 0;
            std::memcpy(&displacement, code + 3, sizeof(displacement));
            const std::int64_t slot =
                static_cast<std::int64_t>(function_rva) + 7 + displacement;
            if (slot < 0 || slot > static_cast<std::int64_t>(UINT32_MAX) ||
                !detail::RvaRangeValid(static_cast<std::uint32_t>(slot),
                    sizeof(std::uintptr_t), nt->OptionalHeader.SizeOfImage))
                return false;
            std::uintptr_t absolute_target = 0;
            std::memcpy(&absolute_target, base + static_cast<std::uint32_t>(slot),
                sizeof(absolute_target));
            const std::uintptr_t image_base =
                reinterpret_cast<std::uintptr_t>(base);
            if (absolute_target < image_base ||
                absolute_target - image_base >= nt->OptionalHeader.SizeOfImage)
                return false;
            target = static_cast<std::int64_t>(absolute_target - image_base);
        } else {
            return detail::IsExecutableRva(nt, function_rva);
        }

        if (target < 0 || target > static_cast<std::int64_t>(UINT32_MAX) ||
            !detail::IsExecutableRva(nt, static_cast<std::uint32_t>(target)))
            return false;
        function_rva = static_cast<std::uint32_t>(target);
    }
    return false;
}

inline bool ResolveGetPlayerPed(
    const std::uint8_t* base, const IMAGE_NT_HEADERS64* nt,
    std::uintptr_t& output) {
    output = 0;
    static const char* signature =
        "40 55 57 48 81 EC F8 00 00 00 48 8D 6C 24 30 "
        "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0";
    detail::ParsedPattern parsed{};
    std::uint32_t near_rva = 0;
    if (!detail::ParsePattern(signature, parsed) ||
        !detail::FindUniquePattern(base, nt, parsed, near_rva))
        return false;

    std::uint32_t find_vehicle_rva = 0;
    if (!ResolveCallTarget(base, nt, near_rva, 0x1B, find_vehicle_rva) ||
        !FollowJumpThunks(base, nt, find_vehicle_rva))
        return false;

    std::uint32_t get_player_ped_rva = 0;
    if (!ResolveCallTarget(base, nt, find_vehicle_rva, 0x1B,
            get_player_ped_rva) ||
        !FollowJumpThunks(base, nt, get_player_ped_rva))
        return false;

    output = reinterpret_cast<std::uintptr_t>(base + get_player_ped_rva);
    return true;
}

inline bool ReadMemory(
    std::uintptr_t address, void* output, std::size_t size) {
    if (!address || !output || !size) return false;
    SIZE_T bytes_read = 0;
    return ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<const void*>(address), output, size, &bytes_read) != FALSE &&
        bytes_read == size;
}

inline bool IsPlayerAvailable(std::uintptr_t get_player_ped) {
    if (!get_player_ped) return false;
    using GetPlayerPedFn = void* (__fastcall*)();
    __try {
        return reinterpret_cast<GetPlayerPedFn>(get_player_ped)() != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace lifecycle_detail

inline bool ResolveVcsGameLifecycleProfile(
    HMODULE module, VcsGameLifecycleProfile& output) {
    output = VcsGameLifecycleProfile{};
    if (!module || module != GetModuleHandleW(nullptr)) return false;

    const auto* base = reinterpret_cast<const std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
        dos->e_lfanew > 0x100000)
        return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return false;

    const bool state_resolved = lifecycle_detail::ResolveRipGlobal(
        base, nt, "83 3D ?? ?? ?? ?? 09 75 0F BA 01 00 00 00",
        2, 7, sizeof(std::int32_t), output.game_state);
    const bool not_loaded_resolved = lifecycle_detail::ResolveRipGlobal(
        base, nt, "0F B6 05 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? 0F BE 85",
        3, 7, sizeof(std::uint8_t), output.game_not_loaded);
    lifecycle_detail::ResolveGetPlayerPed(base, nt, output.get_player_ped);
    return state_resolved && not_loaded_resolved;
}

inline bool ReadVcsGameLifecycleFlags(
    const VcsGameLifecycleProfile& profile, VcsGameLifecycleFlags& output) {
    output = VcsGameLifecycleFlags{};
    std::int32_t state = -1;
    std::uint8_t game_not_loaded = 1;
    if (!lifecycle_detail::ReadMemory(
            profile.game_state, &state, sizeof(state)) ||
        !lifecycle_detail::ReadMemory(
            profile.game_not_loaded, &game_not_loaded, sizeof(game_not_loaded)))
        return false;

    const bool player_available =
        state == static_cast<std::int32_t>(VcsGameState::PlayingGame) &&
        game_not_loaded == 0 &&
        lifecycle_detail::IsPlayerAvailable(profile.get_player_ped);
    output = DeriveVcsGameLifecycleFlags(
        state, game_not_loaded != 0, player_available);
    return true;
}

} // namespace vcs_x64
} // namespace modloader
