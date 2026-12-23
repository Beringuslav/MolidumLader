#include <modloader/vcs_x64/entity_registry.hpp>
#include <cassert>
#include <cstdint>
#include <cstring>

using namespace modloader::vcs_x64;

namespace {
std::uintptr_t g_entity_vtable[18]{};
}

int main() {
    TargetProfile profile{};
    profile.module = GetModuleHandleW(nullptr);
    profile.base = reinterpret_cast<std::uintptr_t>(profile.module);
    profile.image_size = 0x10000000u;
    profile.entity_vtable = reinterpret_cast<std::uintptr_t>(g_entity_vtable);

    alignas(std::uintptr_t) std::uint8_t object[0x80]{};
    const std::uintptr_t vtable = profile.entity_vtable;
    std::memcpy(object, &vtable, sizeof(vtable));
    const std::int16_t expected_model_index = 321;
    std::memcpy(object + kCEntityModelIndexOffset,
        &expected_model_index, sizeof(expected_model_index));

    EntityRegistry registry;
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
    assert(registry.TryGetKind(first_handle, kind));
    assert(kind == ProfiledEntityKind::Entity);

    std::int16_t model_index = -1;
    assert(registry.TryGetModelIndex(profile, first_handle, model_index));
    assert(model_index == expected_model_index);

    EntityHandleSnapshot snapshot[2]{};
    assert(registry.CopySnapshot(snapshot, 2) == 1);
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
    return 0;
}
