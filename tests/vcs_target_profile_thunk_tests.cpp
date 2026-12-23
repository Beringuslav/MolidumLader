#include <modloader/vcs_x64/target_profile.hpp>
#include <modloader/vcs_x64/game_lifecycle.hpp>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

void* __fastcall FakeGetPlayerPed() {
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(1));
}

struct SyntheticHeaders {
    IMAGE_NT_HEADERS64 nt{};
    IMAGE_SECTION_HEADER sections[3]{};
};

constexpr std::uint32_t kImageSize = 0x4000;
constexpr std::uint32_t kTextRva = 0x1000;
constexpr std::uint32_t kThunkRva = 0x1000;
constexpr std::uint32_t kTargetRva = 0x1100;
constexpr std::uint32_t kExceptionRva = 0x2000;
constexpr std::uint32_t kUnwindRva = 0x2100;

const std::uint8_t kDeletingDestructorPrologue[23] = {
    0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24,
    0x08, 0x55, 0x57, 0x48, 0x81, 0xEC, 0xE8, 0x00,
    0x00, 0x00, 0x48, 0x8D, 0x6C, 0x24, 0x20
};

struct Fixture {
    std::vector<std::uint8_t> image;
    SyntheticHeaders headers;

    Fixture() : image(kImageSize, 0) {
        headers.nt.FileHeader.NumberOfSections = 3;
        headers.nt.FileHeader.SizeOfOptionalHeader =
            sizeof(IMAGE_OPTIONAL_HEADER64);
        headers.nt.OptionalHeader.SizeOfImage = kImageSize;
        headers.nt.OptionalHeader.DataDirectory[
            IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress = kExceptionRva;
        headers.nt.OptionalHeader.DataDirectory[
            IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size = sizeof(RUNTIME_FUNCTION);

        std::memcpy(headers.sections[0].Name, ".text", 6);
        headers.sections[0].Misc.VirtualSize = 0x1000;
        headers.sections[0].VirtualAddress = kTextRva;
        headers.sections[0].Characteristics =
            IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;

        std::memcpy(headers.sections[1].Name, ".pdata", 7);
        headers.sections[1].Misc.VirtualSize = 0x1000;
        headers.sections[1].VirtualAddress = kExceptionRva;
        headers.sections[1].Characteristics = IMAGE_SCN_MEM_READ;

        std::memcpy(headers.sections[2].Name, ".data", 6);
        headers.sections[2].Misc.VirtualSize = 0x800;
        headers.sections[2].VirtualAddress = 0x3000;
        headers.sections[2].Characteristics =
            IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;

        RUNTIME_FUNCTION function{};
        function.BeginAddress = kTargetRva;
        function.EndAddress = 0x1200;
        function.UnwindData = kUnwindRva;
        std::memcpy(image.data() + kExceptionRva,
            &function, sizeof(function));

        // UNWIND_INFO: version 1, no flags, 23-byte prologue, 5 unwind codes.
        image[kUnwindRva + 0] = 0x01;
        image[kUnwindRva + 1] = 23;
        image[kUnwindRva + 2] = 5;
        image[kUnwindRva + 3] = 0x25;
        std::memcpy(image.data() + kTargetRva,
            kDeletingDestructorPrologue, sizeof(kDeletingDestructorPrologue));
        image[0x1200] = 0xCC;

        image[kThunkRva] = 0xE9;
        const std::int32_t displacement =
            static_cast<std::int32_t>(kTargetRva) -
            static_cast<std::int32_t>(kThunkRva + 5);
        std::memcpy(image.data() + kThunkRva + 1,
            &displacement, sizeof(displacement));
    }

    bool Valid() const {
        return modloader::vcs_x64::detail::HasScalarDeletingDestructorThunk(
            image.data(), &headers.nt, kThunkRva, kImageSize);
    }
};

} // namespace

int main() {
    Fixture fixture;
    assert(fixture.Valid());

    // The target VCS executable ships a present but zero-filled exception
    // directory. Its unique code signatures and INT3 range markers are the
    // fallback proof for profiled functions when .pdata has no entries.
    Fixture empty_pdata;
    std::memset(empty_pdata.image.data() + kExceptionRva, 0,
        sizeof(RUNTIME_FUNCTION));
    assert(empty_pdata.Valid());
    assert(modloader::vcs_x64::detail::HasRuntimeFunction(
        empty_pdata.image.data(), &empty_pdata.headers.nt,
        kTargetRva + 4, kTargetRva, 0x1200));
    assert(modloader::vcs_x64::detail::HasRuntimeFunctionMetadata(
        empty_pdata.image.data(), &empty_pdata.headers.nt,
        kTargetRva, 0x1200, 0, 23, 5));
    empty_pdata.image[0x1200] = 0x90;
    assert(!modloader::vcs_x64::detail::HasRuntimeFunction(
        empty_pdata.image.data(), &empty_pdata.headers.nt,
        kTargetRva + 4, kTargetRva, 0x1200));
    empty_pdata.image[0x1200] = 0xCC;

    // A partially populated or malformed exception directory must not use
    // the empty-directory fallback.
    empty_pdata.image[kExceptionRva] = 0x01;
    assert(!modloader::vcs_x64::detail::HasRuntimeFunction(
        empty_pdata.image.data(), &empty_pdata.headers.nt,
        kTargetRva + 4, kTargetRva, 0x1200));

    using namespace modloader::vcs_x64;
    const auto startup = DeriveVcsGameLifecycleFlags(0, false, false);
    assert(!startup.has_game_started && !startup.has_game_loaded);
    const auto frontend = DeriveVcsGameLifecycleFlags(7, false, false);
    assert(frontend.has_game_started && !frontend.has_game_loaded);
    const auto loading = DeriveVcsGameLifecycleFlags(8, false, true);
    assert(loading.has_game_started && !loading.has_game_loaded);
    const auto not_loaded = DeriveVcsGameLifecycleFlags(9, true, true);
    assert(not_loaded.has_game_started && !not_loaded.has_game_loaded);
    const auto no_player = DeriveVcsGameLifecycleFlags(9, false, false);
    assert(no_player.has_game_started && !no_player.has_game_loaded);
    const auto playing = DeriveVcsGameLifecycleFlags(9, false, true);
    assert(playing.has_game_started && playing.has_game_loaded);
    const auto invalid_state = DeriveVcsGameLifecycleFlags(10, false, true);
    assert(!invalid_state.has_game_started && !invalid_state.has_game_loaded);

    const std::uint8_t state_signature[] = {
        0x83, 0x3D, 0, 0, 0, 0, 0x09, 0x75, 0x0F,
        0xBA, 0x01, 0x00, 0x00, 0x00
    };
    constexpr std::uint32_t state_pattern_rva = 0x1300;
    constexpr std::uint32_t state_global_rva = 0x3020;
    std::memcpy(fixture.image.data() + state_pattern_rva,
        state_signature, sizeof(state_signature));
    const std::int32_t state_displacement = static_cast<std::int32_t>(
        state_global_rva - (state_pattern_rva + 7));
    std::memcpy(fixture.image.data() + state_pattern_rva + 2,
        &state_displacement, sizeof(state_displacement));
    std::uintptr_t resolved_state = 0;
    assert(lifecycle_detail::ResolveRipGlobal(
        fixture.image.data(), &fixture.headers.nt,
        "83 3D ?? ?? ?? ?? 09 75 0F BA 01 00 00 00",
        2, 7, sizeof(std::int32_t), resolved_state));
    assert(resolved_state == reinterpret_cast<std::uintptr_t>(
        fixture.image.data() + state_global_rva));

    // Duplicate signatures and out-of-image targets must fail closed.
    std::memcpy(fixture.image.data() + 0x1400,
        state_signature, sizeof(state_signature));
    const std::int32_t duplicate_displacement = static_cast<std::int32_t>(
        state_global_rva - (0x1400 + 7));
    std::memcpy(fixture.image.data() + 0x1402,
        &duplicate_displacement, sizeof(duplicate_displacement));
    assert(!lifecycle_detail::ResolveRipGlobal(
        fixture.image.data(), &fixture.headers.nt,
        "83 3D ?? ?? ?? ?? 09 75 0F BA 01 00 00 00",
        2, 7, sizeof(std::int32_t), resolved_state));
    std::memset(fixture.image.data() + 0x1400, 0, sizeof(state_signature));
    const std::int32_t invalid_displacement = static_cast<std::int32_t>(
        kImageSize + 0x100 - (state_pattern_rva + 7));
    std::memcpy(fixture.image.data() + state_pattern_rva + 2,
        &invalid_displacement, sizeof(invalid_displacement));
    assert(!lifecycle_detail::ResolveRipGlobal(
        fixture.image.data(), &fixture.headers.nt,
        "83 3D ?? ?? ?? ?? 09 75 0F BA 01 00 00 00",
        2, 7, sizeof(std::int32_t), resolved_state));

    const std::uint8_t near_code[] = {
        0x40, 0x55, 0x57, 0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00,
        0x48, 0x8D, 0x6C, 0x24, 0x30, 0x48, 0x8D, 0x0D, 0, 0, 0, 0,
        0xE8, 0, 0, 0, 0, 0xE8, 0, 0, 0, 0, 0x48, 0x85, 0xC0
    };
    constexpr std::uint32_t near_rva = 0x1500;
    constexpr std::uint32_t first_stub_rva = 0x1600;
    constexpr std::uint32_t first_body_rva = 0x1700;
    constexpr std::uint32_t getter_stub_rva = 0x1800;
    constexpr std::uint32_t getter_body_rva = 0x1900;
    std::memcpy(fixture.image.data() + near_rva, near_code, sizeof(near_code));
    fixture.image[near_rva + 0x1B] = 0xE8;
    const std::int32_t first_call = static_cast<std::int32_t>(
        first_stub_rva - (near_rva + 0x20));
    std::memcpy(fixture.image.data() + near_rva + 0x1C,
        &first_call, sizeof(first_call));
    fixture.image[first_stub_rva] = 0xE9;
    const std::int32_t first_jump = static_cast<std::int32_t>(
        first_body_rva - (first_stub_rva + 5));
    std::memcpy(fixture.image.data() + first_stub_rva + 1,
        &first_jump, sizeof(first_jump));
    fixture.image[first_body_rva + 0x1B] = 0xE8;
    const std::int32_t getter_call = static_cast<std::int32_t>(
        getter_stub_rva - (first_body_rva + 0x20));
    std::memcpy(fixture.image.data() + first_body_rva + 0x1C,
        &getter_call, sizeof(getter_call));
    fixture.image[getter_stub_rva] = 0xE9;
    const std::int32_t getter_jump = static_cast<std::int32_t>(
        getter_body_rva - (getter_stub_rva + 5));
    std::memcpy(fixture.image.data() + getter_stub_rva + 1,
        &getter_jump, sizeof(getter_jump));
    std::uintptr_t resolved_get_player_ped = 0;
    assert(lifecycle_detail::ResolveGetPlayerPed(
        fixture.image.data(), &fixture.headers.nt, resolved_get_player_ped));
    assert(resolved_get_player_ped == reinterpret_cast<std::uintptr_t>(
        fixture.image.data() + getter_body_rva));

    std::int32_t live_state = 9;
    std::uint8_t live_not_loaded = 0;
    VcsGameLifecycleProfile live_profile{};
    live_profile.game_state = reinterpret_cast<std::uintptr_t>(&live_state);
    live_profile.game_not_loaded = reinterpret_cast<std::uintptr_t>(&live_not_loaded);
    live_profile.get_player_ped = reinterpret_cast<std::uintptr_t>(&FakeGetPlayerPed);
    VcsGameLifecycleFlags live_flags{};
    assert(ReadVcsGameLifecycleFlags(live_profile, live_flags));
    assert(live_flags.has_game_started && live_flags.has_game_loaded);
    live_not_loaded = 1;
    assert(ReadVcsGameLifecycleFlags(live_profile, live_flags));
    assert(live_flags.has_game_started && !live_flags.has_game_loaded);

    // A changed target prologue must not be accepted.
    fixture.image[kTargetRva + 14] ^= 0x01;
    assert(!fixture.Valid());
    fixture.image[kTargetRva + 14] ^= 0x01;
    assert(fixture.Valid());

    // The target's unwind metadata is part of the ABI validation.
    fixture.image[kUnwindRva + 1] = 44;
    assert(!fixture.Valid());
    fixture.image[kUnwindRva + 1] = 23;
    assert(fixture.Valid());

    // Only an executable E9 thunk inside the target image is accepted.
    fixture.image[kThunkRva] = 0x90;
    assert(!fixture.Valid());
    fixture.image[kThunkRva] = 0xE9;
    assert(fixture.Valid());

    const std::int32_t out_of_image =
        static_cast<std::int32_t>(kImageSize + 0x100) -
        static_cast<std::int32_t>(kThunkRva + 5);
    std::memcpy(fixture.image.data() + kThunkRva + 1,
        &out_of_image, sizeof(out_of_image));
    assert(!fixture.Valid());
    return 0;
}
