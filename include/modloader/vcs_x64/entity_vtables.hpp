#pragma once

#if !defined(_WIN64)
#error VCS 20th Anniversary entity vtable helpers are x64-only.
#endif

#include "target_profile.hpp"

#include <cstddef>
#include <cstdint>

namespace modloader {
namespace vcs_x64 {

// VCS vtable counts and addresses are verified, but most method names are not.
// Keep raw indices until each target function has been identified from its body.
enum class VtableIndex : std::size_t {
    Slot00 = 0,
    Slot01 = 1, // CEntity slot 1 is confirmed as a scalar-deleting destructor.
    Slot02 = 2,
    Slot03 = 3,
    Slot04 = 4,
    Slot05 = 5,
    Slot06 = 6,
    Slot07 = 7,
    Slot08 = 8,
    Slot09 = 9,
    Slot10 = 10,
    Slot11 = 11,
    Slot12 = 12,
    Slot13 = 13,
    Slot14 = 14,
    Slot15 = 15,
    Slot16 = 16,
    Slot17 = 17,
    Slot18 = 18,
    Slot19 = 19,
    Slot20 = 20,
    Slot21 = 21,
    Slot22 = 22,
    Slot23 = 23,
    Slot24 = 24,
    Slot25 = 25,
    Slot26 = 26,
    Slot27 = 27,
    Slot28 = 28,
    Slot29 = 29,
    Slot30 = 30,
    Slot31 = 31,
    Slot32 = 32,
    Slot33 = 33,
    Slot34 = 34,
    Slot35 = 35,
    Slot36 = 36,
    Slot37 = 37,
    Slot38 = 38,
    Slot39 = 39,
    Slot40 = 40,
    Slot41 = 41
};

// The object pointer must already be known-valid. This recognizes only the
// currently profiled vtables; other concrete game subclasses need their own RTTI
// entries before they can be accepted by this helper.
inline bool IsProfiledEntityObject(const TargetProfile& profile, const void* object) {
    if (!object) return false;
    const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(object);
    return vtable == reinterpret_cast<const std::uintptr_t*>(profile.entity_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.building_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.treadable_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.dummy_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.dummy_object_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.physical_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.cutscene_object_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.object_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.projectile_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.stinger_segment_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.civilian_ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.cop_ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.emergency_ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.player_ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.vehicle_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.automobile_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.bike_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.boat_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.heli_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.plane_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.train_vtable);
}

inline bool IsProfiledPedObject(const TargetProfile& profile, const void* object) {
    if (!object) return false;
    const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(object);
    return vtable == reinterpret_cast<const std::uintptr_t*>(profile.civilian_ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.cop_ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.emergency_ped_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.player_ped_vtable);
}

inline bool IsProfiledVehicleObject(const TargetProfile& profile, const void* object) {
    if (!object) return false;
    const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(object);
    return vtable == reinterpret_cast<const std::uintptr_t*>(profile.vehicle_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.automobile_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.bike_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.boat_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.heli_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.plane_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.train_vtable);
}

inline bool IsProfiledBuildingObject(const TargetProfile& profile, const void* object) {
    if (!object) return false;
    const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(object);
    return vtable == reinterpret_cast<const std::uintptr_t*>(profile.building_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.treadable_vtable);
}

inline bool IsProfiledDummyObject(const TargetProfile& profile, const void* object) {
    if (!object) return false;
    const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(object);
    return vtable == reinterpret_cast<const std::uintptr_t*>(profile.dummy_vtable) ||
        vtable == reinterpret_cast<const std::uintptr_t*>(profile.dummy_object_vtable);
}

// Calls a validated object's virtual method. On Windows x64, MSVC uses the
// unified x64 calling convention; the first explicit parameter is the object.
// The caller must select the correct return/argument types and validate the
// object class before calling a slot.
template <std::size_t Slot, typename Return, typename... Args>
inline Return CallVirtual(void* object, Args... args) {
    const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(object);
    using Function = Return(*)(void*, Args...);
    const auto function = reinterpret_cast<Function>(vtable[Slot]);
    return function(object, args...);
}

} // namespace vcs_x64
} // namespace modloader
