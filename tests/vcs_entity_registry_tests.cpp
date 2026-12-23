#include <modloader/vcs_x64/entity_registry.hpp>
#include <cassert>
#include <cstdint>
#include <cstring>

using namespace modloader::vcs_x64;

namespace {
std::uintptr_t g_entity_vtable[18]{};
alignas(std::uintptr_t) std::uint8_t g_pending_collision_objects[3][0x20000]{};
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
    return 0;
}
