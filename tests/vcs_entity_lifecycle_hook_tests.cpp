#include <Windows.h>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <limits>

#include <modloader/vcs_x64/entity_lifecycle_hooks.hpp>

namespace {

alignas(4096) std::uint8_t g_test_code[4096]{};
alignas(64) std::uintptr_t g_test_vtables[22][2]{};
alignas(4096) volatile LONG g_fail_next_vtable_protection_restore = 0;
modloader::vcs_x64::EntityRegistry* g_lifecycle_registry = nullptr;
volatile LONG g_original_destructor_called = 0;
volatile LONG g_active_count_during_original = -1;

void* TestOriginalDeletingDestructor(void* object, unsigned int flags) {
    (void)flags;
    InterlockedExchange(&g_active_count_during_original,
        static_cast<LONG>(g_lifecycle_registry
            ? g_lifecycle_registry->ActiveCount() : -1));
    InterlockedExchange(&g_original_destructor_called, 1);
    return object;
}

BOOL WINAPI TestVirtualProtect(
    LPVOID address, SIZE_T size, DWORD protection, PDWORD old_protection) {
    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(address);
    const std::uintptr_t end = begin + size;
    const std::uintptr_t table_begin =
        reinterpret_cast<std::uintptr_t>(g_test_vtables);
    const std::uintptr_t table_end =
        table_begin + sizeof(g_test_vtables);
    const bool overlaps_vtables = begin < table_end && table_begin < end;
    if (InterlockedCompareExchange(
            &g_fail_next_vtable_protection_restore, 0, 0) != 0 &&
        overlaps_vtables && protection == PAGE_READONLY) {
        InterlockedExchange(&g_fail_next_vtable_protection_restore, 0);
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return ::VirtualProtect(address, size, protection, old_protection);
}

const std::uint8_t kEntityPrologue[14] = {
    0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x57,
    0x48, 0x81, 0xEC, 0xE8, 0x00, 0x00, 0x00
};

const std::uint8_t kDeletingDestructorBody[23] = {
    0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24,
    0x08, 0x55, 0x57, 0x48, 0x81, 0xEC, 0xE8, 0x00,
    0x00, 0x00, 0x48, 0x8D, 0x6C, 0x24, 0x20
};

void RequireImpl(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "Entity lifecycle hook test failed at line %d: %s\n",
            line, expression);
        std::abort();
    }
}
#define Require(expression) RequireImpl((expression), #expression, __LINE__)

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
    profile.object_vtable = tables[7];
    profile.projectile_vtable = tables[8];
    profile.stinger_segment_vtable = tables[9];
    profile.civilian_ped_vtable = tables[10];
    profile.ped_vtable = tables[11];
    profile.cop_ped_vtable = tables[12];
    profile.emergency_ped_vtable = tables[13];
    profile.player_ped_vtable = tables[14];
    profile.vehicle_vtable = tables[15];
    profile.automobile_vtable = tables[16];
    profile.bike_vtable = tables[17];
    profile.boat_vtable = tables[18];
    profile.heli_vtable = tables[19];
    profile.plane_vtable = tables[20];
    profile.train_vtable = tables[21];
}

bool AllDerivedVtableSlotsEqual(void* expected) {
    for (std::size_t i = 1; i < 22; ++i) {
        if (reinterpret_cast<void*>(g_test_vtables[i][1]) != expected)
            return false;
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

    // The synthetic scalar-deleting body restores its stack frame and tail
    // jumps to a real C++ callback. This lets the test invoke the patched
    // vtable slot and verify that the detour unregisters before the original.
    const std::uint8_t epilogue[] = {
        0x48, 0x81, 0xC4, 0xE8, 0x00, 0x00, 0x00, // add rsp, 0E8h
        0x5F,                                     // pop rdi
        0x5D,                                     // pop rbp
        0xE9, 0x00, 0x00, 0x00, 0x00              // jmp rel32
    };
    std::memcpy(destructor_body + sizeof(kDeletingDestructorBody),
        epilogue, sizeof(epilogue));
    std::uint8_t* callback_jump =
        destructor_body + sizeof(kDeletingDestructorBody) + 9;
    const std::uintptr_t callback_address =
        reinterpret_cast<std::uintptr_t>(&TestOriginalDeletingDestructor);
    const std::uintptr_t next_instruction =
        reinterpret_cast<std::uintptr_t>(callback_jump) + 5;
    const std::int64_t callback_displacement =
        static_cast<std::int64_t>(callback_address) -
        static_cast<std::int64_t>(next_instruction);
    Require(callback_displacement >= (std::numeric_limits<std::int32_t>::min)() &&
        callback_displacement <= (std::numeric_limits<std::int32_t>::max)());
    const std::int32_t callback_rel32 =
        static_cast<std::int32_t>(callback_displacement);
    std::memcpy(callback_jump + 1, &callback_rel32, sizeof(callback_rel32));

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

    // Force failure on the final vtable after both inline hooks and the first
    // 21 vtable slots have been patched. Install must roll everything back.
    const std::uintptr_t valid_train_vtable = profile.train_vtable;
    profile.train_vtable = 0;
    DWORD original_vtable_protection = 0;
    Require(VirtualProtect(g_test_vtables, sizeof(g_test_vtables),
        PAGE_READONLY, &original_vtable_protection) != FALSE);

    EntityRegistry registry;
    EntityLifecycleHooks hooks(registry, &TestVirtualProtect);
    Require(!hooks.Install(profile));
    Require(!hooks.IsInstalled());
    Require(g_test_vtables[0][1] == reinterpret_cast<std::uintptr_t>(thunk));
    Require(AllDerivedVtableSlotsEqual(thunk));
    Require(std::memcmp(g_test_code, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);
    Require(std::memcmp(g_test_code + 32, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);

    // A complete install must patch both inline entry points and all 22
    // deleting-destructor slots; Uninstall must restore every original.
    profile.train_vtable = valid_train_vtable;
    Require(hooks.Install(profile));
    Require(hooks.IsInstalled());
    Require(!AllDerivedVtableSlotsEqual(thunk));
    Require(g_test_vtables[0][1] == reinterpret_cast<std::uintptr_t>(thunk));

    // Invoke a patched derived deleting-destructor slot. The original target
    // records the active registry count; it must already be zero here.
    alignas(std::uintptr_t) std::uint8_t test_entity[0x80]{};
    const std::uintptr_t building_vtable = profile.building_vtable;
    std::memcpy(test_entity, &building_vtable, sizeof(building_vtable));
    const std::int16_t test_model_index = 123;
    std::memcpy(test_entity + kCEntityModelIndexOffset,
        &test_model_index, sizeof(test_model_index));
    const DWORD render_thread = GetCurrentThreadId();
    Require(registry.RegisterPending(test_entity, render_thread));
    Require(registry.FinalizePending(profile, render_thread) == 1);
    Require(registry.ActiveCount() == 1);
    g_lifecycle_registry = &registry;
    InterlockedExchange(&g_original_destructor_called, 0);
    InterlockedExchange(&g_active_count_during_original, -1);
    using TestDeletingDestructor = void*(*)(void*, unsigned int);
    const auto deleting_destructor =
        reinterpret_cast<TestDeletingDestructor>(g_test_vtables[1][1]);
    Require(deleting_destructor(test_entity, 0) == test_entity);
    Require(InterlockedCompareExchange(
        &g_original_destructor_called, 0, 0) == 1);
    Require(InterlockedCompareExchange(
        &g_active_count_during_original, -1, -1) == 0);
    Require(registry.ActiveCount() == 0);
    g_lifecycle_registry = nullptr;

    // A failed protection restore must remain tracked even after the slot
    // itself has been restored. A second Uninstall retries the protection.
    InterlockedExchange(&g_fail_next_vtable_protection_restore, 1);
    Require(!hooks.Uninstall());
    Require(hooks.IsInstalled());
    Require(AllDerivedVtableSlotsEqual(thunk));
    Require(hooks.Uninstall());
    Require(!hooks.IsInstalled());
    Require(AllDerivedVtableSlotsEqual(thunk));
    Require(std::memcmp(g_test_code, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);
    Require(std::memcmp(g_test_code + 32, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);

    MEMORY_BASIC_INFORMATION vtable_memory{};
    Require(VirtualQuery(g_test_vtables, &vtable_memory,
        sizeof(vtable_memory)) == sizeof(vtable_memory));
    Require((vtable_memory.Protect & 0xFFu) == PAGE_READONLY);

    DWORD ignored = 0;
    Require(VirtualProtect(g_test_vtables, sizeof(g_test_vtables),
        original_vtable_protection, &ignored) != FALSE);
    Require(VirtualProtect(g_test_code, sizeof(g_test_code),
        original_code_protection, &ignored) != FALSE);
    return 0;
}
