#include <modloader/vcs_x64/entity_vtables.hpp>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

using namespace modloader::vcs_x64;

namespace {
void DummyEntityVirtual(void*) {}
}

int main() {
    TargetProfile profile{};
    HMODULE module = GetModuleHandleW(nullptr);
    assert(module != nullptr);
    profile.module = module;
    profile.base = reinterpret_cast<std::uintptr_t>(module);
    profile.image_size = 0x10000000u;

    std::uintptr_t entity_vtable[18]{};
    std::uintptr_t building_vtable[19]{};
    std::uintptr_t treadable_vtable[19]{};
    std::uintptr_t dummy_vtable[18]{};
    std::uintptr_t dummy_object_vtable[18]{};
    std::uintptr_t physical_vtable[19]{};
    std::uintptr_t cutscene_object_vtable[19]{};
    std::uintptr_t object_vtable[19]{};
    std::uintptr_t projectile_vtable[19]{};
    std::uintptr_t stinger_vtable[19]{};
    std::uintptr_t civilian_ped_vtable[22]{};
    std::uintptr_t ped_vtable[22]{};
    std::uintptr_t cop_ped_vtable[22]{};
    std::uintptr_t emergency_ped_vtable[22]{};
    std::uintptr_t player_ped_vtable[22]{};
    std::uintptr_t vehicle_vtable[42]{};
    std::uintptr_t automobile_vtable[42]{};
    std::uintptr_t bike_vtable[42]{};
    std::uintptr_t boat_vtable[42]{};
    std::uintptr_t heli_vtable[42]{};
    std::uintptr_t plane_vtable[42]{};
    std::uintptr_t train_vtable[42]{};

    entity_vtable[3] = reinterpret_cast<std::uintptr_t>(&DummyEntityVirtual);
    profile.entity_vtable = reinterpret_cast<std::uintptr_t>(entity_vtable);
    profile.building_vtable = reinterpret_cast<std::uintptr_t>(building_vtable);
    profile.treadable_vtable = reinterpret_cast<std::uintptr_t>(treadable_vtable);
    profile.dummy_vtable = reinterpret_cast<std::uintptr_t>(dummy_vtable);
    profile.dummy_object_vtable = reinterpret_cast<std::uintptr_t>(dummy_object_vtable);
    profile.physical_vtable = reinterpret_cast<std::uintptr_t>(physical_vtable);
    profile.cutscene_object_vtable = reinterpret_cast<std::uintptr_t>(cutscene_object_vtable);
    profile.object_vtable = reinterpret_cast<std::uintptr_t>(object_vtable);
    profile.projectile_vtable = reinterpret_cast<std::uintptr_t>(projectile_vtable);
    profile.stinger_segment_vtable = reinterpret_cast<std::uintptr_t>(stinger_vtable);
    profile.civilian_ped_vtable = reinterpret_cast<std::uintptr_t>(civilian_ped_vtable);
    profile.ped_vtable = reinterpret_cast<std::uintptr_t>(ped_vtable);
    profile.cop_ped_vtable = reinterpret_cast<std::uintptr_t>(cop_ped_vtable);
    profile.emergency_ped_vtable = reinterpret_cast<std::uintptr_t>(emergency_ped_vtable);
    profile.player_ped_vtable = reinterpret_cast<std::uintptr_t>(player_ped_vtable);
    profile.vehicle_vtable = reinterpret_cast<std::uintptr_t>(vehicle_vtable);
    profile.automobile_vtable = reinterpret_cast<std::uintptr_t>(automobile_vtable);
    profile.bike_vtable = reinterpret_cast<std::uintptr_t>(bike_vtable);
    profile.boat_vtable = reinterpret_cast<std::uintptr_t>(boat_vtable);
    profile.heli_vtable = reinterpret_cast<std::uintptr_t>(heli_vtable);
    profile.plane_vtable = reinterpret_cast<std::uintptr_t>(plane_vtable);
    profile.train_vtable = reinterpret_cast<std::uintptr_t>(train_vtable);

    struct ClassificationCase {
        std::uintptr_t vtable;
        ProfiledEntityKind expected_kind;
        std::size_t expected_slots;
    };
    const ClassificationCase cases[] = {
        {profile.entity_vtable, ProfiledEntityKind::Entity, 18},
        {profile.building_vtable, ProfiledEntityKind::Building, 19},
        {profile.treadable_vtable, ProfiledEntityKind::Treadable, 19},
        {profile.dummy_vtable, ProfiledEntityKind::Dummy, 18},
        {profile.dummy_object_vtable, ProfiledEntityKind::DummyObject, 18},
        {profile.physical_vtable, ProfiledEntityKind::Physical, 19},
        {profile.cutscene_object_vtable, ProfiledEntityKind::CutsceneObject, 19},
        {profile.object_vtable, ProfiledEntityKind::Object, 19},
        {profile.projectile_vtable, ProfiledEntityKind::Projectile, 19},
        {profile.stinger_segment_vtable, ProfiledEntityKind::StingerSegment, 19},
        {profile.civilian_ped_vtable, ProfiledEntityKind::CivilianPed, 22},
        {profile.ped_vtable, ProfiledEntityKind::Ped, 22},
        {profile.cop_ped_vtable, ProfiledEntityKind::CopPed, 22},
        {profile.emergency_ped_vtable, ProfiledEntityKind::EmergencyPed, 22},
        {profile.player_ped_vtable, ProfiledEntityKind::PlayerPed, 22},
        {profile.vehicle_vtable, ProfiledEntityKind::Vehicle, 42},
        {profile.automobile_vtable, ProfiledEntityKind::Automobile, 42},
        {profile.bike_vtable, ProfiledEntityKind::Bike, 42},
        {profile.boat_vtable, ProfiledEntityKind::Boat, 42},
        {profile.heli_vtable, ProfiledEntityKind::Helicopter, 42},
        {profile.plane_vtable, ProfiledEntityKind::Plane, 42},
        {profile.train_vtable, ProfiledEntityKind::Train, 42}
    };

    alignas(std::uintptr_t) std::uint8_t object[0x80]{};
    const std::int16_t expected_model_index = 321;
    std::memcpy(object + kCEntityModelIndexOffset,
        &expected_model_index, sizeof(expected_model_index));

    for (const ClassificationCase& item : cases) {
        std::memcpy(object, &item.vtable, sizeof(item.vtable));
        assert(ClassifyProfiledEntity(profile, object) == item.expected_kind);
        assert(IsProfiledEntityObject(profile, object));
        assert(GetProfiledEntityVtableSlotCount(item.expected_kind) ==
            item.expected_slots);

        std::int16_t model_index = -1;
        assert(TryGetProfiledEntityModelIndex(profile, object, model_index));
        assert(model_index == expected_model_index);
    }

    std::memcpy(object, &profile.civilian_ped_vtable,
        sizeof(profile.civilian_ped_vtable));
    assert(IsProfiledPedObject(profile, object));
    assert(!IsProfiledVehicleObject(profile, object));

    std::memcpy(object, &profile.automobile_vtable,
        sizeof(profile.automobile_vtable));
    assert(IsProfiledVehicleObject(profile, object));
    assert(!IsProfiledPedObject(profile, object));

    std::memcpy(object, &profile.building_vtable,
        sizeof(profile.building_vtable));
    assert(IsProfiledBuildingObject(profile, object));

    std::memcpy(object, &profile.dummy_vtable,
        sizeof(profile.dummy_vtable));
    assert(IsProfiledDummyObject(profile, object));

    std::memcpy(object, &profile.entity_vtable,
        sizeof(profile.entity_vtable));
    const VcsEntityTransform expected_transform{
        VcsVector3{1.0f, 2.0f, 3.0f},
        VcsVector3{4.0f, 5.0f, 6.0f},
        VcsVector3{7.0f, 8.0f, 9.0f},
        VcsVector3{10.0f, 11.0f, 12.0f}
    };
    const float matrix[16] = {
        1.0f, 2.0f, 3.0f, 0.0f,
        4.0f, 5.0f, 6.0f, 0.0f,
        7.0f, 8.0f, 9.0f, 0.0f,
        10.0f, 11.0f, 12.0f, 0.0f
    };
    std::memcpy(object + kCEntityPlaceableOffset, matrix, sizeof(matrix));
    VcsEntityTransform actual_transform{};
    assert(TryGetProfiledEntityTransform(
        profile, object, actual_transform));
    assert(actual_transform.basis_right.x == expected_transform.basis_right.x);
    assert(actual_transform.basis_right.y == expected_transform.basis_right.y);
    assert(actual_transform.basis_right.z == expected_transform.basis_right.z);
    assert(actual_transform.basis_up.x == expected_transform.basis_up.x);
    assert(actual_transform.basis_up.y == expected_transform.basis_up.y);
    assert(actual_transform.basis_up.z == expected_transform.basis_up.z);
    assert(actual_transform.basis_at.x == expected_transform.basis_at.x);
    assert(actual_transform.basis_at.y == expected_transform.basis_at.y);
    assert(actual_transform.basis_at.z == expected_transform.basis_at.z);
    assert(actual_transform.position.x == expected_transform.position.x);
    assert(actual_transform.position.y == expected_transform.position.y);
    assert(actual_transform.position.z == expected_transform.position.z);

    const VcsVector3 new_position{21.5f, -32.25f, 43.75f};
    assert(TrySetProfiledEntityPosition(profile, object, new_position));
    VcsVector3 actual_position{};
    assert(TryGetProfiledEntityPosition(profile, object, actual_position));
    assert(actual_position.x == new_position.x);
    assert(actual_position.y == new_position.y);
    assert(actual_position.z == new_position.z);
    VcsEntityTransform after_position_write{};
    assert(TryGetProfiledEntityTransform(
        profile, object, after_position_write));
    assert(after_position_write.basis_right.x == expected_transform.basis_right.x);
    assert(after_position_write.basis_up.y == expected_transform.basis_up.y);
    assert(after_position_write.basis_at.z == expected_transform.basis_at.z);

    const VcsVector3 invalid_position{
        std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
    assert(!TrySetProfiledEntityPosition(profile, object, invalid_position));
    assert(TryGetProfiledEntityPosition(profile, object, actual_position));
    assert(actual_position.x == new_position.x);

    float invalid_matrix[16];
    std::memcpy(invalid_matrix, matrix, sizeof(matrix));
    invalid_matrix[4] = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(object + kCEntityPlaceableOffset,
        invalid_matrix, sizeof(invalid_matrix));
    actual_transform.position.x = 99.0f;
    assert(!TryGetProfiledEntityTransform(
        profile, object, actual_transform));
    assert(actual_transform.basis_right.x == 0.0f);
    assert(actual_transform.basis_up.x == 0.0f);
    assert(actual_transform.basis_at.z == 0.0f);
    assert(actual_transform.position.x == 0.0f &&
        actual_transform.position.y == 0.0f &&
        actual_transform.position.z == 0.0f);

    std::uintptr_t virtual_function = 0;
    assert(TryGetProfiledVirtualFunction(
        profile, object, 3, virtual_function));
    assert(virtual_function ==
        reinterpret_cast<std::uintptr_t>(&DummyEntityVirtual));
    assert(!TryGetProfiledVirtualFunction(
        profile, object, 18, virtual_function));
    assert(virtual_function == 0);

    const std::uintptr_t unknown_vtable = 0x12345678u;
    std::memcpy(object, &unknown_vtable, sizeof(unknown_vtable));
    assert(ClassifyProfiledEntity(profile, object) ==
        ProfiledEntityKind::Unknown);
    assert(!IsProfiledEntityObject(profile, object));
    assert(!TrySetProfiledEntityPosition(
        profile, object, VcsVector3{1.0f, 2.0f, 3.0f}));
    std::int16_t rejected_model_index = -1;
    assert(!TryGetProfiledEntityModelIndex(
        profile, object, rejected_model_index));
    assert(rejected_model_index == -1);
    assert(ClassifyProfiledEntity(profile, nullptr) ==
        ProfiledEntityKind::Unknown);
    assert(GetProfiledEntityVtableSlotCount(
        ProfiledEntityKind::Unknown) == 0);
    return 0;
}
