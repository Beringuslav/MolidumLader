#include <Windows.h>
#include <modloader/vcs_x64/entity_registry.hpp>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>

using namespace modloader::vcs_x64;

namespace {
std::uintptr_t g_entity_vtable[18]{};
alignas(std::uintptr_t) std::uint8_t g_pending_collision_objects[3][0x20000]{};

constexpr std::size_t kConcurrentEntityCount = 256;
alignas(std::uintptr_t) std::uint8_t
    g_concurrent_entities[kConcurrentEntityCount][0x80]{};

struct ConcurrentRegistrationContext {
    EntityRegistry* registry = nullptr;
    std::uintptr_t entity_vtable = 0;
    volatile LONG registered = 0;
    volatile LONG failed = 0;
    volatile LONG worker_thread = 0;
};

DWORD WINAPI RegisterEntitiesOnWorker(void* parameter) {
    auto* context =
        static_cast<ConcurrentRegistrationContext*>(parameter);
    const DWORD worker_thread = GetCurrentThreadId();
    InterlockedExchange(&context->worker_thread,
        static_cast<LONG>(worker_thread));

    for (std::size_t i = 0; i < kConcurrentEntityCount; ++i) {
        std::uint8_t* object = g_concurrent_entities[i];
        std::memcpy(object, &context->entity_vtable,
            sizeof(context->entity_vtable));
        const std::int16_t model_index =
            static_cast<std::int16_t>(100 + (i % 1000));
        std::memcpy(object + kCEntityModelIndexOffset,
            &model_index, sizeof(model_index));
        if (context->registry->RegisterPending(object, worker_thread))
            InterlockedIncrement(&context->registered);
        else
            InterlockedIncrement(&context->failed);
    }
    return 0;
}
}

int main() {
    TargetProfile profile{};
    profile.module = GetModuleHandleW(nullptr);
    profile.base = reinterpret_cast<std::uintptr_t>(profile.module);
    profile.image_size = 0x10000000u;
    profile.entity_vtable = reinterpret_cast<std::uintptr_t>(g_entity_vtable);
    static std::uintptr_t g_vehicle_vtable[42]{};
    profile.vehicle_vtable = reinterpret_cast<std::uintptr_t>(g_vehicle_vtable);

    alignas(std::uintptr_t) std::uint8_t object[0x80]{};
    const std::uintptr_t vtable = profile.entity_vtable;
    std::memcpy(object, &vtable, sizeof(vtable));
    const std::int16_t expected_model_index = 321;
    std::memcpy(object + kCEntityModelIndexOffset,
        &expected_model_index, sizeof(expected_model_index));
    const VcsEntityTransform expected_transform{
        VcsVector3{1.0f, 0.0f, 0.0f},
        VcsVector3{0.0f, 1.0f, 0.0f},
        VcsVector3{0.0f, 0.0f, 1.0f},
        VcsVector3{123.25f, -456.5f, 78.75f}
    };
    const float matrix[16] = {
        expected_transform.basis_right.x, expected_transform.basis_right.y,
        expected_transform.basis_right.z, 0.0f,
        expected_transform.basis_up.x, expected_transform.basis_up.y,
        expected_transform.basis_up.z, 0.0f,
        expected_transform.basis_at.x, expected_transform.basis_at.y,
        expected_transform.basis_at.z, 0.0f,
        expected_transform.position.x, expected_transform.position.y,
        expected_transform.position.z, 0.0f
    };
    std::memcpy(object + kCEntityPlaceableOffset, matrix, sizeof(matrix));

    static EntityRegistry registry;
    const DWORD owner_thread = GetCurrentThreadId();
    assert(registry.RegisterPending(object, owner_thread));
    assert(registry.RegisterPending(object, owner_thread));
    assert(registry.PendingCount() == 1);
    assert(registry.FinalizePending(profile, owner_thread + 1) == 0);
    assert(registry.PendingCount() == 1);
    assert(registry.FinalizePending(profile, owner_thread) == 1);
    assert(registry.PendingCount() == 0);
    assert(registry.ActiveCount() == 1);

    EntityHandle first_handle = 0;
    assert(registry.TryGetHandle(object, first_handle));
    ProfiledEntityKind kind = ProfiledEntityKind::Unknown;
    assert(registry.TryGetKind(profile, first_handle, kind));
    assert(kind == ProfiledEntityKind::Entity);

    std::int16_t model_index = -1;
    assert(registry.TryGetModelIndex(profile, first_handle, model_index));
    assert(model_index == expected_model_index);

    VcsVector3 position{};
    assert(registry.TryGetPosition(profile, first_handle, position));
    assert(position.x == expected_transform.position.x);
    assert(position.y == expected_transform.position.y);
    assert(position.z == expected_transform.position.z);
    const VcsVector3 updated_position{900.5f, -901.25f, 902.75f};
    assert(registry.TrySetPosition(profile, first_handle, updated_position));
    assert(registry.TryGetPosition(profile, first_handle, position));
    assert(position.x == updated_position.x);
    assert(position.y == updated_position.y);
    assert(position.z == updated_position.z);
    VcsEntityTransform transform{};
    assert(registry.TryGetTransform(profile, first_handle, transform));
    assert(transform.basis_right.x == expected_transform.basis_right.x);
    assert(transform.basis_up.y == expected_transform.basis_up.y);
    assert(transform.basis_at.z == expected_transform.basis_at.z);
    assert(transform.position.x == updated_position.x);
    assert(transform.position.y == updated_position.y);
    assert(transform.position.z == updated_position.z);

    ProfiledEntityKind basic_kind = ProfiledEntityKind::Unknown;
    std::int16_t basic_model_index = -1;
    assert(registry.TryGetBasicInfo(
        profile, first_handle, basic_kind, basic_model_index));
    assert(basic_kind == ProfiledEntityKind::Entity);
    assert(basic_model_index == expected_model_index);

    EntityHandleSnapshot snapshot[2]{};
    assert(registry.CopySnapshot(profile, snapshot, 2) == 1);
    assert(snapshot[0].handle == first_handle);
    assert(snapshot[0].kind == ProfiledEntityKind::Entity);

    assert(registry.Unregister(object));
    assert(registry.ActiveCount() == 0);
    assert(!registry.TryGetModelIndex(profile, first_handle, model_index));
    assert(!registry.TryGetPosition(profile, first_handle, position));
    assert(position.x == 0.0f && position.y == 0.0f && position.z == 0.0f);
    assert(!registry.TrySetPosition(profile, first_handle, updated_position));
    assert(!registry.TryGetTransform(profile, first_handle, transform));
    assert(transform.position.x == 0.0f && transform.basis_right.x == 0.0f);

    assert(registry.RegisterPending(object, owner_thread));
    assert(registry.FinalizePending(profile, owner_thread) == 1);
    EntityHandle second_handle = 0;
    assert(registry.TryGetHandle(object, second_handle));
    assert(second_handle != first_handle);
    assert(!registry.TryGetModelIndex(profile, first_handle, model_index));

    registry.SetCaptureEnabled(false);
    assert(!registry.RegisterPending(object, owner_thread));
    registry.SetCaptureEnabled(true);
    assert(registry.Unregister(object));

    const std::uintptr_t unknown_vtable = 0x12345678u;
    std::memcpy(object, &unknown_vtable, sizeof(unknown_vtable));
    assert(registry.RegisterPending(object, owner_thread));
    assert(registry.FinalizePending(profile, owner_thread) == 0);
    assert(registry.PendingCount() == 0);
    assert(registry.ActiveCount() == 0);

    // Three object addresses deliberately collide in the pending hash table.
    void* collision_objects[3] = {
        g_pending_collision_objects[0],
        g_pending_collision_objects[1],
        g_pending_collision_objects[2]
    };
    for (void* collision_object : collision_objects)
        std::memcpy(collision_object, &vtable, sizeof(vtable));
    assert(registry.RegisterPending(collision_objects[0], owner_thread));
    assert(registry.RegisterPending(collision_objects[1], owner_thread));
    assert(registry.PendingCount() == 2);
    assert(registry.Unregister(collision_objects[0]));
    assert(registry.PendingCount() == 1);
    assert(registry.RegisterPending(collision_objects[2], owner_thread));
    assert(registry.PendingCount() == 2);
    assert(registry.FinalizePending(profile, owner_thread) == 2);
    assert(registry.ActiveCount() == 2);
    EntityHandle collision_handle_b = 0;
    EntityHandle collision_handle_c = 0;
    assert(registry.TryGetHandle(collision_objects[1], collision_handle_b));
    assert(registry.TryGetHandle(collision_objects[2], collision_handle_c));
    EntityHandleSnapshot first_page[1]{};
    EntityHandleSnapshot second_page[1]{};
    std::size_t next_cursor = 0;
    assert(registry.CopySnapshotPage(profile, first_page, 1, 0, next_cursor) == 1);
    assert(next_cursor > 0);
    std::size_t final_cursor = 0;
    assert(registry.CopySnapshotPage(
        profile, second_page, 1, next_cursor, final_cursor) == 1);
    assert(final_cursor == 0);
    assert(first_page[0].handle != second_page[0].handle);
    assert(registry.Unregister(collision_objects[1]));
    assert(registry.Unregister(collision_objects[2]));
    assert(registry.ActiveCount() == 0);

    // Worker-created entities can be observed while the constructor is
    // still transitioning its vtable. Keep unknown entries pending, then
    // refresh the stable handle's kind when the derived vtable appears.
    const std::uintptr_t transitional_vtable = 0x1;
    std::memcpy(object, &transitional_vtable, sizeof(transitional_vtable));
    assert(registry.RegisterPending(object, owner_thread + 1));
    assert(registry.PendingCount() == 1);
    assert(registry.FinalizePending(profile, owner_thread) == 0);
    assert(registry.PendingCount() == 1);
    std::memcpy(object, &vtable, sizeof(vtable));
    assert(registry.FinalizePending(profile, owner_thread) == 1);
    assert(registry.PendingCount() == 0);
    assert(registry.ActiveCount() == 1);

    EntityHandle worker_handle = 0;
    assert(registry.TryGetHandle(object, worker_handle));
    assert(registry.TryGetBasicInfo(
        profile, worker_handle, basic_kind, basic_model_index));
    assert(basic_kind == ProfiledEntityKind::Entity);
    const std::uintptr_t vehicle_vtable = profile.vehicle_vtable;
    std::memcpy(object, &vehicle_vtable, sizeof(vehicle_vtable));
    assert(registry.TryGetBasicInfo(
        profile, worker_handle, basic_kind, basic_model_index));
    assert(basic_kind == ProfiledEntityKind::Vehicle);
    assert(registry.TryGetKind(profile, worker_handle, kind));
    assert(kind == ProfiledEntityKind::Vehicle);
    EntityHandleSnapshot worker_snapshot[1]{};
    assert(registry.CopySnapshot(profile, worker_snapshot, 1) == 1);
    assert(worker_snapshot[0].kind == ProfiledEntityKind::Vehicle);
    EntityHandleSnapshot worker_page[1]{};
    std::size_t worker_next_cursor = 0;
    assert(registry.CopySnapshotPage(
        profile, worker_page, 1, 0, worker_next_cursor) == 1);
    assert(worker_page[0].kind == ProfiledEntityKind::Vehicle);
    assert(registry.Unregister(object));
    assert(registry.ActiveCount() == 0);

    // Exercise real cross-thread registration while the render/owner thread
    // finalizes entries. The old test only supplied a fabricated thread ID.
    EntityRegistry concurrent_registry;
    ConcurrentRegistrationContext context{};
    context.registry = &concurrent_registry;
    context.entity_vtable = vtable;
    HANDLE worker = CreateThread(nullptr, 0,
        &RegisterEntitiesOnWorker, &context, 0, nullptr);
    assert(worker != nullptr);
    if (!worker) return 1;

    while (WaitForSingleObject(worker, 0) == WAIT_TIMEOUT) {
        concurrent_registry.FinalizePending(profile, owner_thread);
        SwitchToThread();
    }
    assert(WaitForSingleObject(worker, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(worker);

    assert(static_cast<DWORD>(context.worker_thread) != owner_thread);
    assert(context.registered == static_cast<LONG>(kConcurrentEntityCount));
    assert(context.failed == 0);
    // The worker can finish after the final in-loop pump. Drain any entries
    // registered in that interval before asserting that the queue is empty.
    concurrent_registry.FinalizePending(profile, owner_thread);
    assert(concurrent_registry.PendingCount() == 0);
    assert(concurrent_registry.ActiveCount() == kConcurrentEntityCount);

    for (std::size_t i = 0; i < kConcurrentEntityCount; ++i) {
        EntityHandle handle = 0;
        assert(concurrent_registry.TryGetHandle(
            g_concurrent_entities[i], handle));
        assert(handle != 0);
        assert(concurrent_registry.Unregister(g_concurrent_entities[i]));
    }
    assert(concurrent_registry.ActiveCount() == 0);
    return 0;
}
