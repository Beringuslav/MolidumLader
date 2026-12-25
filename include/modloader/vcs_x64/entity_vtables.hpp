#pragma once

#if !defined(_WIN64)
#error VCS 20th Anniversary entity vtable helpers are x64-only.
#endif

#include "target_profile.hpp"

#include <Windows.h>
#include <cmath>
#include <cstring>

#include <cstddef>
#include <cstdint>

namespace modloader {
namespace vcs_x64 {

// VCS vtable counts and addresses are verified, but most method names are not.
// Keep raw indices until each target function has been identified from its body.
enum class ProfiledEntityKind : std::uint32_t {
    Unknown = 0,
    Entity, Building, Treadable, Dummy, DummyObject, Physical,
    CutsceneObject, Object, Projectile, StingerSegment, CivilianPed,
    Ped, CopPed, EmergencyPed, PlayerPed, Vehicle, Automobile, Bike,
    Boat, Helicopter, Plane, Train
};

struct VcsVector3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct VcsEntityTransform {
    VcsVector3 basis_right{};
    VcsVector3 basis_up{};
    VcsVector3 basis_at{};
    VcsVector3 position{};
};

enum class VtableIndex : std::size_t {
    Slot00 = 0,
    Slot01 = 1, // CEntity has a base-destructor thunk here; derived classes use scalar-deleting destructors.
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


// The object address must be live and stable; VirtualQuery protects reads but
// does not pin an engine object against concurrent destruction.
inline bool IsReadableRange(const void* address, std::size_t size) {
    if (!address || size == 0) return false;
    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(address);
    const std::uintptr_t max_value = static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (size > max_value - begin) return false;
    const std::uintptr_t end = begin + size;
    std::uintptr_t cursor = begin;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info,
                sizeof(info)) != sizeof(info) ||
            info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
            return false;
        const DWORD protection = info.Protect & 0xFFu;
        if (protection != PAGE_READONLY && protection != PAGE_READWRITE &&
            protection != PAGE_WRITECOPY && protection != PAGE_EXECUTE_READ &&
            protection != PAGE_EXECUTE_READWRITE &&
            protection != PAGE_EXECUTE_WRITECOPY)
            return false;
        const std::uintptr_t region_begin =
            reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        if (info.RegionSize > max_value - region_begin) return false;
        const std::uintptr_t region_end = region_begin + info.RegionSize;
        if (region_end <= cursor) return false;
        cursor = region_end < end ? region_end : end;
    }
    return true;
}

inline bool IsWritableRange(const void* address, std::size_t size) {
    if (!address || size == 0) return false;
    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(address);
    const std::uintptr_t max_value = static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (size > max_value - begin) return false;
    const std::uintptr_t end = begin + size;
    std::uintptr_t cursor = begin;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info,
                sizeof(info)) != sizeof(info) ||
            info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
            return false;
        const DWORD protection = info.Protect & 0xFFu;
        if (protection != PAGE_READWRITE && protection != PAGE_WRITECOPY &&
            protection != PAGE_EXECUTE_READWRITE &&
            protection != PAGE_EXECUTE_WRITECOPY)
            return false;
        const std::uintptr_t region_begin =
            reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        if (info.RegionSize > max_value - region_begin) return false;
        const std::uintptr_t region_end = region_begin + info.RegionSize;
        if (region_end <= cursor) return false;
        cursor = region_end < end ? region_end : end;
    }
    return true;
}

constexpr std::size_t kCEntityModelIndexOffset = 0x6C;
inline bool IsProfiledEntityObject(const TargetProfile& profile, const void* object);


// CEntity's constructor initializes the signed 16-bit field at +0x6C to -1;
// its teardown path reads the same field and sends it through model-info lookup.
inline bool TryGetProfiledEntityModelIndex(
    const TargetProfile& profile, const void* object, std::int16_t& output) {
    output = -1;
    if (!IsReadableRange(object, sizeof(std::uintptr_t)) ||
        !IsProfiledEntityObject(profile, object))
        return false;
    const std::uintptr_t address =
        reinterpret_cast<std::uintptr_t>(object);
    const std::uintptr_t max_value = static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (kCEntityModelIndexOffset > max_value - address) return false;
    const void* field = reinterpret_cast<const void*>(
        address + kCEntityModelIndexOffset);
    if (!IsReadableRange(field, sizeof(output))) return false;
    std::memcpy(&output, field, sizeof(output));
    return true;
}

// The object pointer must already be known-valid. This recognizes only the
// currently profiled vtables; other concrete game subclasses need their own RTTI
// entries before they can be accepted by this helper.
inline bool TryReadProfiledObjectVtable(
    const void* object, std::uintptr_t& output) {
    output = 0;
    if (!IsReadableRange(object, sizeof(output))) return false;
    std::memcpy(&output, object, sizeof(output));
    return output != 0;
}

inline std::uintptr_t GetProfiledEntityVtable(
    const TargetProfile& profile, ProfiledEntityKind kind) {
    switch (kind) {
    case ProfiledEntityKind::Entity: return profile.entity_vtable;
    case ProfiledEntityKind::Building: return profile.building_vtable;
    case ProfiledEntityKind::Treadable: return profile.treadable_vtable;
    case ProfiledEntityKind::Dummy: return profile.dummy_vtable;
    case ProfiledEntityKind::DummyObject: return profile.dummy_object_vtable;
    case ProfiledEntityKind::Physical: return profile.physical_vtable;
    case ProfiledEntityKind::CutsceneObject: return profile.cutscene_object_vtable;
    case ProfiledEntityKind::Object: return profile.object_vtable;
    case ProfiledEntityKind::Projectile: return profile.projectile_vtable;
    case ProfiledEntityKind::StingerSegment: return profile.stinger_segment_vtable;
    case ProfiledEntityKind::CivilianPed: return profile.civilian_ped_vtable;
    case ProfiledEntityKind::Ped: return profile.ped_vtable;
    case ProfiledEntityKind::CopPed: return profile.cop_ped_vtable;
    case ProfiledEntityKind::EmergencyPed: return profile.emergency_ped_vtable;
    case ProfiledEntityKind::PlayerPed: return profile.player_ped_vtable;
    case ProfiledEntityKind::Vehicle: return profile.vehicle_vtable;
    case ProfiledEntityKind::Automobile: return profile.automobile_vtable;
    case ProfiledEntityKind::Bike: return profile.bike_vtable;
    case ProfiledEntityKind::Boat: return profile.boat_vtable;
    case ProfiledEntityKind::Helicopter: return profile.heli_vtable;
    case ProfiledEntityKind::Plane: return profile.plane_vtable;
    case ProfiledEntityKind::Train: return profile.train_vtable;
    default: return 0;
    }
}

inline ProfiledEntityKind ClassifyProfiledEntity(
    const TargetProfile& profile, const void* object) {
    std::uintptr_t actual_vtable = 0;
    if (!TryReadProfiledObjectVtable(object, actual_vtable))
        return ProfiledEntityKind::Unknown;

    const ProfiledEntityKind kinds[] = {
        ProfiledEntityKind::Entity, ProfiledEntityKind::Building,
        ProfiledEntityKind::Treadable, ProfiledEntityKind::Dummy,
        ProfiledEntityKind::DummyObject, ProfiledEntityKind::Physical,
        ProfiledEntityKind::CutsceneObject, ProfiledEntityKind::Object,
        ProfiledEntityKind::Projectile, ProfiledEntityKind::StingerSegment,
        ProfiledEntityKind::CivilianPed, ProfiledEntityKind::Ped,
        ProfiledEntityKind::CopPed, ProfiledEntityKind::EmergencyPed,
        ProfiledEntityKind::PlayerPed, ProfiledEntityKind::Vehicle,
        ProfiledEntityKind::Automobile, ProfiledEntityKind::Bike,
        ProfiledEntityKind::Boat, ProfiledEntityKind::Helicopter,
        ProfiledEntityKind::Plane, ProfiledEntityKind::Train
    };
    for (ProfiledEntityKind kind : kinds) {
        const std::uintptr_t expected =
            GetProfiledEntityVtable(profile, kind);
        if (expected && actual_vtable == expected) return kind;
    }
    return ProfiledEntityKind::Unknown;
}

inline bool IsProfiledEntityObject(
    const TargetProfile& profile, const void* object) {
    return ClassifyProfiledEntity(profile, object) !=
        ProfiledEntityKind::Unknown;
}

// CEntity delegates to CPlaceable at +0x08. That subobject owns the inline
// 0x40-byte CMatrix; its position vector is the fourth row at +0x30. The
// target's CPlaceable constructor initializes this matrix, and SetMatrix
// updates it before synchronizing any external matrix link.
constexpr std::size_t kCEntityPlaceableOffset = 0x08;
constexpr std::size_t kCMatrixRightOffset = 0x00;
constexpr std::size_t kCMatrixForwardOffset = 0x10;
constexpr std::size_t kCMatrixUpOffset = 0x20;
constexpr std::size_t kCMatrixPositionOffset = 0x30;
constexpr std::size_t kCMatrixSize = 0x40;

inline bool TryGetProfiledEntityTransform(
    const TargetProfile& profile, const void* object,
    VcsEntityTransform& output) {
    output = VcsEntityTransform{};
    if (!IsReadableRange(object, sizeof(std::uintptr_t)) ||
        !IsProfiledEntityObject(profile, object))
        return false;
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(object);
    const std::uintptr_t max_value =
        static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (kCEntityPlaceableOffset > max_value - address) return false;
    const void* placeable = reinterpret_cast<const void*>(
        address + kCEntityPlaceableOffset);
    if (!IsReadableRange(placeable, kCMatrixSize)) return false;
    const auto* bytes = static_cast<const unsigned char*>(placeable);
    std::memcpy(&output.basis_right,
        bytes + kCMatrixRightOffset, sizeof(VcsVector3));
    std::memcpy(&output.basis_up,
        bytes + kCMatrixForwardOffset, sizeof(VcsVector3));
    std::memcpy(&output.basis_at,
        bytes + kCMatrixUpOffset, sizeof(VcsVector3));
    std::memcpy(&output.position, bytes + kCMatrixPositionOffset,
        sizeof(VcsVector3));
    const float values[12] = {
        output.basis_right.x, output.basis_right.y, output.basis_right.z,
        output.basis_up.x, output.basis_up.y, output.basis_up.z,
        output.basis_at.x, output.basis_at.y, output.basis_at.z,
        output.position.x, output.position.y, output.position.z
    };
    for (float value : values) {
        if (!std::isfinite(value)) {
            output = VcsEntityTransform{};
            return false;
        }
    }
    return true;
}

inline bool TryGetProfiledEntityPosition(
    const TargetProfile& profile, const void* object, VcsVector3& output) {
    output = VcsVector3{};
    if (!IsReadableRange(object, sizeof(std::uintptr_t)) ||
        !IsProfiledEntityObject(profile, object))
        return false;

    const std::uintptr_t object_address =
        reinterpret_cast<std::uintptr_t>(object);
    const std::uintptr_t max_value =
        static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (kCEntityPlaceableOffset > max_value - object_address)
        return false;
    const void* placeable = reinterpret_cast<const void*>(
        object_address + kCEntityPlaceableOffset);
    if (!IsReadableRange(placeable, kCMatrixSize))
        return false;

    const auto* matrix_bytes =
        static_cast<const unsigned char*>(placeable);
    VcsVector3 position{};
    std::memcpy(&position,
        matrix_bytes + kCMatrixPositionOffset, sizeof(position));
    if (!std::isfinite(position.x) ||
        !std::isfinite(position.y) ||
        !std::isfinite(position.z))
        return false;

    output = position;
    return true;
}

inline bool TrySetProfiledEntityPosition(
    const TargetProfile& profile, void* object, const VcsVector3& position) {
    if (!std::isfinite(position.x) ||
        !std::isfinite(position.y) ||
        !std::isfinite(position.z) ||
        !IsReadableRange(object, sizeof(std::uintptr_t)) ||
        !IsProfiledEntityObject(profile, object))
        return false;

    const std::uintptr_t object_address =
        reinterpret_cast<std::uintptr_t>(object);
    const std::uintptr_t max_value =
        static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (kCEntityPlaceableOffset > max_value - object_address)
        return false;
    const std::uintptr_t placeable_address =
        object_address + kCEntityPlaceableOffset;
    // The profiled CPlaceable stores its inline CMatrix at offset zero.
    void* matrix = reinterpret_cast<void*>(placeable_address);
    static_assert(kCMatrixPositionOffset + sizeof(VcsVector3) <= kCMatrixSize,
        "VCS matrix position must fit in the profiled matrix");
    if (!IsWritableRange(matrix, kCMatrixSize))
        return false;

    // Mirrors CPlaceable::SetPosition: update only the inline position vector.
    // Full matrix replacement has different RW-link synchronization semantics.
    auto* matrix_bytes = static_cast<unsigned char*>(matrix);
    std::memcpy(matrix_bytes + kCMatrixPositionOffset,
        &position, sizeof(position));
    return true;
}

inline bool TrySetProfiledEntityHeading(
    const TargetProfile& profile, void* object, float heading) {
    if (!std::isfinite(heading) ||
        !IsReadableRange(object, sizeof(std::uintptr_t)) ||
        !IsProfiledEntityObject(profile, object))
        return false;

    const std::uintptr_t object_address =
        reinterpret_cast<std::uintptr_t>(object);
    const std::uintptr_t max_value =
        static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (kCEntityPlaceableOffset > max_value - object_address)
        return false;
    void* matrix = reinterpret_cast<void*>(
        object_address + kCEntityPlaceableOffset);
    static_assert(kCMatrixRightOffset + sizeof(VcsVector3) <= kCMatrixSize,
        "VCS right vector must fit in the profiled matrix");
    static_assert(kCMatrixForwardOffset + sizeof(VcsVector3) <= kCMatrixSize,
        "VCS forward vector must fit in the profiled matrix");
    static_assert(kCMatrixUpOffset + sizeof(VcsVector3) <= kCMatrixSize,
        "VCS up vector must fit in the profiled matrix");
    if (!IsWritableRange(matrix, kCMatrixSize))
        return false;

    // Mirrors CPlaceable::SetHeading: reset the three basis vectors to a Z
    // rotation while preserving position and the matrix's fourth components.
    const float cosine = std::cos(heading);
    const float sine = std::sin(heading);
    const VcsVector3 right{cosine, sine, 0.0f};
    const VcsVector3 forward{-sine, cosine, 0.0f};
    const VcsVector3 up{0.0f, 0.0f, 1.0f};
    auto* matrix_bytes = static_cast<unsigned char*>(matrix);
    std::memcpy(matrix_bytes + kCMatrixRightOffset, &right, sizeof(right));
    std::memcpy(matrix_bytes + kCMatrixForwardOffset, &forward, sizeof(forward));
    std::memcpy(matrix_bytes + kCMatrixUpOffset, &up, sizeof(up));
    return true;
}

inline bool IsProfiledPedObject(
    const TargetProfile& profile, const void* object) {
    const ProfiledEntityKind kind = ClassifyProfiledEntity(profile, object);
    return kind == ProfiledEntityKind::CivilianPed ||
        kind == ProfiledEntityKind::Ped ||
        kind == ProfiledEntityKind::CopPed ||
        kind == ProfiledEntityKind::EmergencyPed ||
        kind == ProfiledEntityKind::PlayerPed;
}

inline bool IsProfiledVehicleObject(
    const TargetProfile& profile, const void* object) {
    const ProfiledEntityKind kind = ClassifyProfiledEntity(profile, object);
    return kind == ProfiledEntityKind::Vehicle ||
        kind == ProfiledEntityKind::Automobile ||
        kind == ProfiledEntityKind::Bike ||
        kind == ProfiledEntityKind::Boat ||
        kind == ProfiledEntityKind::Helicopter ||
        kind == ProfiledEntityKind::Plane ||
        kind == ProfiledEntityKind::Train;
}

inline bool IsProfiledBuildingObject(
    const TargetProfile& profile, const void* object) {
    const ProfiledEntityKind kind = ClassifyProfiledEntity(profile, object);
    return kind == ProfiledEntityKind::Building ||
        kind == ProfiledEntityKind::Treadable;
}

inline bool IsProfiledDummyObject(
    const TargetProfile& profile, const void* object) {
    const ProfiledEntityKind kind = ClassifyProfiledEntity(profile, object);
    return kind == ProfiledEntityKind::Dummy ||
        kind == ProfiledEntityKind::DummyObject;
}

inline std::size_t GetProfiledEntityVtableSlotCount(
    ProfiledEntityKind kind) {
    switch (kind) {
    case ProfiledEntityKind::Entity:
    case ProfiledEntityKind::Dummy:
    case ProfiledEntityKind::DummyObject:
        return 18;
    case ProfiledEntityKind::Building:
    case ProfiledEntityKind::Treadable:
    case ProfiledEntityKind::Physical:
    case ProfiledEntityKind::CutsceneObject:
    case ProfiledEntityKind::Object:
    case ProfiledEntityKind::Projectile:
    case ProfiledEntityKind::StingerSegment:
        return 19;
    case ProfiledEntityKind::CivilianPed:
    case ProfiledEntityKind::Ped:
    case ProfiledEntityKind::CopPed:
    case ProfiledEntityKind::EmergencyPed:
    case ProfiledEntityKind::PlayerPed:
        return 22;
    case ProfiledEntityKind::Vehicle:
    case ProfiledEntityKind::Automobile:
    case ProfiledEntityKind::Bike:
    case ProfiledEntityKind::Boat:
    case ProfiledEntityKind::Helicopter:
    case ProfiledEntityKind::Plane:
    case ProfiledEntityKind::Train:
        return 42;
    default:
        return 0;
    }
}

inline bool TryGetProfiledVirtualFunction(
    const TargetProfile& profile, const void* object, std::size_t slot,
    std::uintptr_t& output) {
    output = 0;
    const ProfiledEntityKind kind = ClassifyProfiledEntity(profile, object);
    const std::size_t slot_count = GetProfiledEntityVtableSlotCount(kind);
    const std::uintptr_t vtable = GetProfiledEntityVtable(profile, kind);
    if (!slot_count || slot >= slot_count || !vtable ||
        !profile.module || !profile.base || !profile.image_size)
        return false;

    const std::uintptr_t max_value =
        static_cast<std::uintptr_t>(~std::uintptr_t(0));
    if (slot > (max_value - vtable) / sizeof(std::uintptr_t))
        return false;
    const std::uintptr_t slot_address =
        vtable + slot * sizeof(std::uintptr_t);
    if (!IsReadableRange(reinterpret_cast<const void*>(slot_address),
            sizeof(std::uintptr_t)))
        return false;

    std::uintptr_t function = 0;
    std::memcpy(&function, reinterpret_cast<const void*>(slot_address),
        sizeof(function));
    if (!function || function < profile.base ||
        function - profile.base >= profile.image_size)
        return false;

    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(function), &info,
            sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || info.AllocationBase != profile.module ||
        (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    const DWORD protection = info.Protect & 0xFFu;
    if (protection != PAGE_EXECUTE && protection != PAGE_EXECUTE_READ &&
        protection != PAGE_EXECUTE_READWRITE &&
        protection != PAGE_EXECUTE_WRITECOPY)
        return false;

    output = function;
    return true;
}

// Low-level virtual call helper. This function does not validate the object,
// slot, function address, signature, lifetime or thread. Callers must first
// resolve the slot with TryGetProfiledVirtualFunction and independently
// establish the exact ABI, object lifetime and safe engine-thread context.
template <std::size_t Slot, typename Return, typename... Args>
inline Return CallVirtual(void* object, Args... args) {
    const auto* vtable = *reinterpret_cast<const std::uintptr_t* const*>(object);
    using Function = Return(*)(void*, Args...);
    const auto function = reinterpret_cast<Function>(vtable[Slot]);
    return function(object, args...);
}

} // namespace vcs_x64
} // namespace modloader
