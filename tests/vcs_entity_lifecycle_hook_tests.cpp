#include <Windows.h>
#include <cstdint>
#include <cstdlib>
#include <atomic>
#include <thread>
#include <cstdio>
#include <cstring>

#include <modloader/vcs_x64/entity_lifecycle_hooks.hpp>

namespace modloader { namespace vcs_x64 {
struct EntityLifecycleHooksTestAccess {
    static void SetOriginalEntityConstructorTarget(void* target) {
        EntityLifecycleHooks::SetOriginalEntityConstructorTarget(target);
    }
    static void* GetOriginalEntityConstructorTarget() {
        return EntityLifecycleHooks::GetOriginalEntityConstructorTarget();
    }
    static void SetOriginalEntityDestructorBodyTarget(void* target) {
        EntityLifecycleHooks::SetOriginalEntityDestructorBodyTarget(target);
    }
    static void* GetOriginalEntityDestructorBodyTarget() {
        return EntityLifecycleHooks::GetOriginalEntityDestructorBodyTarget();
    }
    static void* InvokeEntityConstructorDetour(void* object) {
        return EntityLifecycleHooks::EntityConstructorDetour(object);
    }
    static void* InvokeEntityDestructorBodyDetour(void* object) {
        return EntityLifecycleHooks::EntityDestructorBodyDetour(object);
    }
    static void SetActiveHooks(EntityLifecycleHooks* hooks) {
        EntityLifecycleHooks::SetActiveHooks(hooks);
    }
    static EntityLifecycleHooks* GetActiveHooks() {
        return EntityLifecycleHooks::GetActiveHooks();
    }
    static void ClearActiveHooks(EntityLifecycleHooks* expected) {
        EntityLifecycleHooks::ClearActiveHooks(expected);
    }
    static void SetOriginalDeletingDestructorTarget(
        std::size_t index, void* target) {
        EntityLifecycleHooks::SetOriginalDeletingDestructorTarget(index, target);
    }
};
}} // namespace modloader::vcs_x64

namespace {

alignas(4096) std::uint8_t g_test_code[4096]{};
// Reserve a complete, page-aligned page for synthetic vtables. VirtualProtect
// changes protection at page granularity; sharing that page with unrelated
// test globals would make those globals read-only during the hook test.
alignas(4096) std::uintptr_t g_test_vtables[256][2]{};
static_assert(sizeof(g_test_vtables) == 4096,
    "Synthetic vtable storage must occupy exactly one isolated page.");
alignas(4096) volatile LONG g_fail_next_vtable_protection_restore = 0;
alignas(4096) volatile LONG g_fail_next_inline_protection_restore = 0;
modloader::vcs_x64::EntityRegistry* g_lifecycle_registry = nullptr;
volatile LONG g_original_destructor_called = 0;
volatile LONG g_original_entity_constructor_called = 0;
volatile LONG g_original_entity_destructor_body_called = 0;
volatile LONG g_active_count_during_original = -1;

void* TestOriginalEntityConstructor(void* object) {
    InterlockedIncrement(&g_original_entity_constructor_called);
    return object;
}

void* TestOriginalEntityDestructorBody(void* object) {
    InterlockedIncrement(&g_original_entity_destructor_body_called);
    return object;
}

void* TestOriginalDeletingDestructor(void* object, unsigned int flags) {
    (void)flags;
    InterlockedExchange(&g_active_count_during_original,
        static_cast<LONG>(g_lifecycle_registry
            ? g_lifecycle_registry->ActiveCount() : -1));
    InterlockedIncrement(&g_original_destructor_called);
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
    const std::uintptr_t code_begin =
        reinterpret_cast<std::uintptr_t>(g_test_code);
    const std::uintptr_t code_end = code_begin + sizeof(g_test_code);
    const bool overlaps_code = begin < code_end && code_begin < end;
    if (InterlockedCompareExchange(
            &g_fail_next_inline_protection_restore, 0, 0) != 0 &&
        overlaps_code && protection == PAGE_EXECUTE_READ) {
        InterlockedExchange(&g_fail_next_inline_protection_restore, 0);
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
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

LONG WINAPI TestUnhandledExceptionFilter(EXCEPTION_POINTERS* exception) {
    const DWORD code = exception && exception->ExceptionRecord
        ? exception->ExceptionRecord->ExceptionCode : 0;
    const void* address = exception && exception->ExceptionRecord
        ? exception->ExceptionRecord->ExceptionAddress : nullptr;
    const void* fault_address = exception && exception->ExceptionRecord &&
        exception->ExceptionRecord->NumberParameters > 1
        ? reinterpret_cast<const void*>(
            exception->ExceptionRecord->ExceptionInformation[1]) : nullptr;
    const void* instruction = exception && exception->ContextRecord
        ? reinterpret_cast<const void*>(exception->ContextRecord->Rip) : nullptr;
    std::fprintf(stderr,
        "Entity lifecycle hook test exception 0x%08lX at %p; RIP=%p; fault=%p\n",
        static_cast<unsigned long>(code), address, instruction, fault_address);
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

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
    SetUnhandledExceptionFilter(&TestUnhandledExceptionFilter);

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
    DWORD writable_code_protection = 0;
    Require(VirtualProtect(g_test_code, sizeof(g_test_code),
        PAGE_EXECUTE_READ, &writable_code_protection) != FALSE);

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
    EntityLifecycleHooks alternate_hooks(registry, &TestVirtualProtect);
    std::atomic<bool> publication_done(false);
    std::atomic<bool> invalid_publication(false);
    std::thread publisher([&]() {
        for (std::uint32_t i = 0; i < 100000; ++i) {
            EntityLifecycleHooksTestAccess::SetActiveHooks(
                (i & 1u) ? &hooks : &alternate_hooks);
        }
        EntityLifecycleHooksTestAccess::ClearActiveHooks(&hooks);
        EntityLifecycleHooksTestAccess::ClearActiveHooks(&alternate_hooks);
        publication_done.store(true, std::memory_order_release);
    });
    std::thread observer([&]() {
        while (!publication_done.load(std::memory_order_acquire)) {
            EntityLifecycleHooks* observed =
                EntityLifecycleHooksTestAccess::GetActiveHooks();
            if (observed && observed != &hooks && observed != &alternate_hooks)
                invalid_publication.store(true, std::memory_order_relaxed);
        }
    });
    publisher.join();
    observer.join();
    Require(!invalid_publication.load(std::memory_order_relaxed));
    Require(EntityLifecycleHooksTestAccess::GetActiveHooks() == nullptr);

    Require(!hooks.Install(profile));
    Require(!hooks.IsInstalled());
    Require(g_test_vtables[0][1] == reinterpret_cast<std::uintptr_t>(thunk));
    Require(AllDerivedVtableSlotsEqual(thunk));
    Require(std::memcmp(g_test_code, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);
    Require(std::memcmp(g_test_code + 32, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);

    // A failed inline-code protection restore must be tracked and retried.
    // The target bytes must remain original and the page must regain RX access.
    profile.train_vtable = valid_train_vtable;
    InterlockedExchange(&g_fail_next_inline_protection_restore, 1);
    Require(!hooks.Install(profile));
    Require(!hooks.IsInstalled());
    Require(std::memcmp(g_test_code, kEntityPrologue,
        sizeof(kEntityPrologue)) == 0);
    MEMORY_BASIC_INFORMATION code_memory{};
    Require(VirtualQuery(g_test_code, &code_memory,
        sizeof(code_memory)) == sizeof(code_memory));
    Require((code_memory.Protect & 0xFFu) == PAGE_EXECUTE_READ);

    // A complete install must patch both inline entry points and all 22
    // deleting-destructor slots; Uninstall must restore every original.
    Require(hooks.Install(profile));
    void* retained_constructor_trampoline =
        EntityLifecycleHooksTestAccess::GetOriginalEntityConstructorTarget();
    void* retained_destructor_trampoline =
        EntityLifecycleHooksTestAccess::GetOriginalEntityDestructorBodyTarget();
    Require(retained_constructor_trampoline != nullptr);
    Require(retained_destructor_trampoline != nullptr);
    EntityLifecycleHooksTestAccess::SetOriginalEntityConstructorTarget(
        reinterpret_cast<void*>(&TestOriginalEntityConstructor));
    EntityLifecycleHooksTestAccess::SetOriginalEntityDestructorBodyTarget(
        reinterpret_cast<void*>(&TestOriginalEntityDestructorBody));
    std::fprintf(stderr, "Lifecycle test: install completed\n");
    std::fflush(stderr);
    Require(hooks.IsInstalled());
    Require(!AllDerivedVtableSlotsEqual(thunk));
    Require(g_test_vtables[0][1] == reinterpret_cast<std::uintptr_t>(thunk));

    using TestDeletingDestructor = void*(*)(void*, unsigned int);
    const auto deleting_destructor =
        reinterpret_cast<TestDeletingDestructor>(g_test_vtables[1][1]);
    g_lifecycle_registry = &registry;
    EntityLifecycleHooksTestAccess::SetOriginalDeletingDestructorTarget(
        1, reinterpret_cast<void*>(&TestOriginalDeletingDestructor));
    alignas(std::uintptr_t) std::uint8_t test_entity[0x80]{};
    const std::uintptr_t building_vtable = profile.building_vtable;
    std::memcpy(test_entity, &building_vtable, sizeof(building_vtable));
    const std::int16_t test_model_index = 123;
    std::memcpy(test_entity + kCEntityModelIndexOffset,
        &test_model_index, sizeof(test_model_index));
    const DWORD render_thread = GetCurrentThreadId();
    std::fprintf(stderr, "Lifecycle test: registering entity\n");
    std::fflush(stderr);
    Require(EntityLifecycleHooksTestAccess::InvokeEntityConstructorDetour(
        test_entity) == test_entity);
    Require(InterlockedCompareExchange(
        &g_original_entity_constructor_called, 0, 0) == 1);
    Require(registry.PendingCount() == 1);
    std::fprintf(stderr, "Lifecycle test: finalizing entity\n");
    std::fflush(stderr);
    Require(registry.FinalizePending(profile, render_thread) == 1);
    std::fprintf(stderr, "Lifecycle test: entity finalized\n");
    std::fflush(stderr);
    Require(registry.ActiveCount() == 1);
    InterlockedExchange(&g_original_destructor_called, 0);
    InterlockedExchange(&g_active_count_during_original, -1);
    std::fprintf(stderr, "Lifecycle test: invoking active detour\n");
    std::fflush(stderr);
    Require(deleting_destructor(test_entity, 0) == test_entity);
    std::fprintf(stderr, "Lifecycle test: active detour returned\n");
    std::fflush(stderr);
    Require(InterlockedCompareExchange(
        &g_original_destructor_called, 0, 0) == 1);
    Require(InterlockedCompareExchange(
        &g_active_count_during_original, -1, -1) == 0);
    Require(registry.ActiveCount() == 0);

    alignas(std::uintptr_t) std::uint8_t body_entity[0x80]{};
    std::memcpy(body_entity, &building_vtable, sizeof(building_vtable));
    Require(EntityLifecycleHooksTestAccess::InvokeEntityConstructorDetour(
        body_entity) == body_entity);
    Require(registry.FinalizePending(profile, render_thread) == 1);
    Require(registry.ActiveCount() == 1);
    Require(EntityLifecycleHooksTestAccess::InvokeEntityDestructorBodyDetour(
        body_entity) == body_entity);
    Require(InterlockedCompareExchange(
        &g_original_entity_destructor_body_called, 0, 0) == 1);
    Require(registry.ActiveCount() == 0);

    // A failed protection restore must remain tracked even after the slot
    // itself has been restored. A second Uninstall retries the protection.
    InterlockedExchange(&g_fail_next_vtable_protection_restore, 1);
    Require(!hooks.Uninstall());
    Require(hooks.IsInstalled());
    Require(AllDerivedVtableSlotsEqual(thunk));
    Require(hooks.Uninstall());
    Require(!hooks.IsInstalled());
    Require(AllDerivedVtableSlotsEqual(thunk));
    MEMORY_BASIC_INFORMATION retained_constructor_memory{};
    MEMORY_BASIC_INFORMATION retained_destructor_memory{};
    Require(VirtualQuery(retained_constructor_trampoline,
        &retained_constructor_memory, sizeof(retained_constructor_memory)) ==
            sizeof(retained_constructor_memory));
    Require(VirtualQuery(retained_destructor_trampoline,
        &retained_destructor_memory, sizeof(retained_destructor_memory)) ==
            sizeof(retained_destructor_memory));
    Require(retained_constructor_memory.State == MEM_COMMIT);
    Require(retained_destructor_memory.State == MEM_COMMIT);

    const LONG constructor_calls_before_stale =
        InterlockedCompareExchange(&g_original_entity_constructor_called, 0, 0);
    const LONG destructor_calls_before_stale =
        InterlockedCompareExchange(&g_original_entity_destructor_body_called, 0, 0);
    Require(EntityLifecycleHooksTestAccess::InvokeEntityConstructorDetour(
        test_entity) == test_entity);
    Require(InterlockedCompareExchange(
        &g_original_entity_constructor_called, 0, 0) ==
            constructor_calls_before_stale + 1);
    Require(EntityLifecycleHooksTestAccess::InvokeEntityDestructorBodyDetour(
        test_entity) == test_entity);
    Require(InterlockedCompareExchange(
        &g_original_entity_destructor_body_called, 0, 0) ==
            destructor_calls_before_stale + 1);

    Require(registry.RegisterPending(test_entity, render_thread));
    Require(registry.FinalizePending(profile, render_thread) == 1);
    Require(registry.ActiveCount() == 1);
    InterlockedExchange(&g_original_destructor_called, 0);
    InterlockedExchange(&g_active_count_during_original, -1);
    std::fprintf(stderr, "Lifecycle test: invoking stale detour after uninstall\n");
    std::fflush(stderr);
    Require(deleting_destructor(test_entity, 0) == test_entity);
    std::fprintf(stderr, "Lifecycle test: stale detour returned\n");
    std::fflush(stderr);
    Require(InterlockedCompareExchange(
        &g_original_destructor_called, 0, 0) == 1);
    Require(InterlockedCompareExchange(
        &g_active_count_during_original, -1, -1) == 1);
    Require(registry.ActiveCount() == 1);
    Require(registry.Unregister(test_entity));
    EntityLifecycleHooksTestAccess::SetOriginalDeletingDestructorTarget(
        1, reinterpret_cast<void*>(thunk));
    g_lifecycle_registry = nullptr;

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
