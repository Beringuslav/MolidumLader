#include <Windows.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <modloader/vcs_x64/entity_lifecycle_hooks.hpp>

namespace {

alignas(4096) std::uint8_t g_test_code[4096]{};
alignas(64) std::uintptr_t g_test_vtables[22][2]{};

const std::uint8_t kEntityPrologue[14] = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x57,
    0x48, 0x81, 0xEC, 0xE8, 0x00, 0x00, 0x00
};

const std::uint8_t kDeletingDestructorBody[23] = {
    0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24,
    0x08, 0x55, 0x57, 0x48, 0x81, 0xEC, 0xE8, 0x00,
    0x00, 0x00, 0x48, 0x8D, 0x6C, 0x24, 0x20
};

void Require(bool condition) {
    if (!condition) std::abort();
}

void SetProfileVtables(modloader::vcs_x64::TargetProfile& profile) {
    const std::uintptr_t tables[22] = {
        reinterpret_cast<std::uintptr_t>(g_test_vtables[0]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[1]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[2]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[3]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[4]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[5]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[6]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[7]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[8]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[9]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[10]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[11]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[12]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[13]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[14]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[15]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[16]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[17]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[18]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[19]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[20]),
        reinterpret_cast<std::uintptr_t>(g_test_vtables[21])
    };
    profile.entity_vtable = tables[0];
    profile.building_vtable = tables[1];
    profile.treadable_vtable = tables[2];
    profile.dummy_vtable = tables[3];
    profile.dummy_object_vtable = tables[4];
    profile.physical_vtable = tables[5];
    profile.cutscene_object_vtable = tables[6];
    profile.projectile_vtable = tables[7];
    profile.stinger_segment_vtable = tables[8];
    profile.civilian_ped_vtable = tables[9];
    profile.ped_vtable = tables[10];
    profile.cop_ped_vtable = tables[11];
    profile.emergency_ped_vtable = tables[12];
    profile.player_ped_vtable = tables[13];
    profile.vehicle_vtable = tables[14];
    profile.automobile_vtable = tables[15];
    profile.bike_vtable = tables[16];
    profile.boat_vtable = tables[17];
    profile.heli_vtable = tables[18];
    profile.plane_vtable = tables[19];
    profile.train_vtable = tables[20];
    // Keep slot 21 as a second train-like profile entry is not valid. The
    // profile contains exactly 21 non-entity types plus Entity = 22 entries.
}

bool AllVtableSlotsEqual(void* expected) {
    for (const auto& table : g_test_vtables) {
        if (reinterpret_cast<void*>(table[1]) != expected) return false;
    }
    return true;
}

} // namespace

int main() {
    using namespace modloader::vcs_x64;

    HMODULE module = GetModuleHandleW(nullptr);
    Require(module != nullptr);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    Require(dos->e_magic == IMAGE_DOS_SIGNATURE);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        reinterpret_cast<const std::uint8_t*>(module) + dos->e_lfanew);
    Require(nt->Signature == IMAGE_NT_SIGNATURE);
    Require(nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC);

    DWORD original_code_protection = 0;
    Require(VirtualProtect(g_test_code, sizeof(g_test_code),
        PAGE_EXECUTE_READWRITE, &original_code_protection) != FALSE);

    std::memcpy(g_test_code, kEntityPrologue, sizeof(kEntityPrologue));
    std::memcpy(g_test_code + 32, kEntityPrologue, sizeof(kEntityPrologue));

    std::uint8_t* thunk = g_test_code + 64;
    std::uint8_t* destructor_body = g_test_code + 128;
    thunk[0] = 0xE9;
    const std::int32_t displacement = static_cast<std::int32_t>(
        destructor_body - (thunk + 5));
    std::memcpy(thunk + 1, &displacement, sizeof(displacement));
    std::memcpy(destructor_body, kDeletingDestructorBody,
        sizeof(kDeletingDestructorBody));
    FlushInstructionCache(GetCurrentProcess(), g_test_code,
        sizeof(g_test_code));

    for (auto& table : g_test_vtables) {
        table[0] = 0;
        table[1] = reinterpret_cast<std::uintptr_t>(thunk);
    }

    TargetProfile profile{};
    profile.module = module;
    profile.base = reinterpret_cast<std::uintptr_t>(module);
    profile.image_size = nt->OptionalHeader.SizeOfImage;
    profile.entity_constructor = reinterpret_cast<std::uintptr_t>(g_test_code);
    profile.entity_destructor = reinterpret_cast<std::uintptr_t>(g_test_code + 32);
    SetProfileVtables(profile);

    // All 22 vtable fields must be populated. The profile's 22nd entry is
    // Train; the array is indexed Entity, then the remaining 21 kinds.
    profile.train_vtable =
        reinterpret_cast<std::uintptr_t>(g_test_vtables[21]);

    // Force failure on the final vtable after both inline hooks and the first
    // 21 vtable slots have been patched. Install must roll everything back.
    const std::uintptr_t valid_train_vtable = profile.train_vtable;
    profile.train_vtable = 0;
    EntityRegistry registry;
    EntityLifecycleHooks hooks(registry);
    Require(!hooks.Install(profile));
    Require(!hooks.IsInstalled());
    Require(AllVtableSlotsEqual(thunk));
    Require(std::memcmp(g_test_code, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);
    Require(std::memcmp(g_test_code + 32, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);

    // A complete install must patch both inline entry points and all 22
    // deleting-destructor slots; Uninstall must restore every original.
    profile.train_vtable = valid_train_vtable;
    Require(hooks.Install(profile));
    Require(hooks.IsInstalled());
    Require(!AllVtableSlotsEqual(thunk));
    Require(hooks.Uninstall());
    Require(!hooks.IsInstalled());
    Require(AllVtableSlotsEqual(thunk));
    Require(std::memcmp(g_test_code, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);
    Require(std::memcmp(g_test_code + 32, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);

    DWORD ignored = 0;
    Require(VirtualProtect(g_test_code, sizeof(g_test_code),
        original_code_protection, &ignored) != FALSE);
    return 0;
}
