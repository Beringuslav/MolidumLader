#pragma once

#if !defined(_WIN64)
#error VCS entity lifecycle hooks require a 64-bit Windows process.
#endif

#include <modloader/vcs_x64/entity_registry.hpp>
#include <modloader/vcs_x64/inline_hook.hpp>

#include <cstring>

namespace modloader { namespace vcs_x64 {

struct EntityLifecycleHooksTestAccess;

class EntityLifecycleHooks {
    friend struct EntityLifecycleHooksTestAccess;
public:
    using VirtualProtectFunction =
        BOOL (WINAPI*)(LPVOID, SIZE_T, DWORD, PDWORD);

    explicit EntityLifecycleHooks(
        EntityRegistry& registry,
        VirtualProtectFunction virtual_protect = &::VirtualProtect)
        : registry_(registry),
          virtual_protect_(virtual_protect ? virtual_protect : &::VirtualProtect) {}

    EntityLifecycleHooks(const EntityLifecycleHooks&) = delete;
    EntityLifecycleHooks& operator=(const EntityLifecycleHooks&) = delete;

    bool Install(const TargetProfile& profile) {
        if (IsInstalled() || GetActiveHooks() ||
            !profile.module || !profile.base || !profile.image_size ||
            !profile.entity_constructor || !profile.entity_destructor)
            return false;

        profile_ = profile;
        SetActiveHooks(this);
        static const std::uint8_t expected_prologue[14] = {
            0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x57,
            0x48, 0x81, 0xEC, 0xE8, 0x00, 0x00, 0x00
        };

        const bool constructor_installed = InstallInlineHook(
            reinterpret_cast<void*>(profile_.entity_constructor),
            reinterpret_cast<void*>(&EntityConstructorDetour),
            expected_prologue, sizeof(expected_prologue),
            constructor_hook_, kAbsoluteJumpSize, virtual_protect_);
        if (constructor_hook_.trampoline)
            SetOriginalEntityConstructorTarget(constructor_hook_.trampoline);
        if (!constructor_installed ||
            !constructor_hook_.page_protection_restored) {
            if (constructor_hook_.installed || constructor_hook_.cleanup_pending)
                RemoveInlineHook(constructor_hook_);
            if (!constructor_hook_.installed &&
                !constructor_hook_.cleanup_pending) ClearActiveHooks(this);
            return false;
        }
        const bool destructor_installed = InstallInlineHook(
            reinterpret_cast<void*>(profile_.entity_destructor),
            reinterpret_cast<void*>(&EntityDestructorBodyDetour),
            expected_prologue, sizeof(expected_prologue),
            destructor_body_hook_, kAbsoluteJumpSize, virtual_protect_);
        if (destructor_body_hook_.trampoline)
            SetOriginalEntityDestructorBodyTarget(
                destructor_body_hook_.trampoline);
        if (!destructor_installed ||
            !destructor_body_hook_.page_protection_restored) {
            Uninstall();
            return false;
        }

        const ProfiledEntityKind kinds[kVtableCount] = {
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

        // CEntity slot 1 has the same scalar-deleting ABI as derived
        // classes, but remains unpatched: the base destructor-body hook is
        // the fallback for every derived destructor chain.
        for (std::size_t i = 1; i < kVtableCount; ++i) {
            if (!PatchDeletingDestructor(
                    i, GetProfiledEntityVtable(profile_, kinds[i]))) {
                Uninstall();
                return false;
            }
        }
        installed_ = true;
        return true;
    }

    bool Uninstall() {
        bool success = true;
        for (std::size_t index = patch_count_; index > 0; --index) {
            VtablePatch& patch = patches_[index - 1];
            if (!patch.installed && patch.protection_restored) continue;
            DWORD current_protection = 0;
            if (!virtual_protect_(patch.slot, sizeof(void*),
                    PAGE_READWRITE, &current_protection)) {
                success = false;
                continue;
            }
            if (patch.installed) {
                void* current = InterlockedCompareExchangePointer(
                    reinterpret_cast<PVOID volatile*>(patch.slot),
                    patch.original, patch.detour);
                if (current != patch.detour && current != patch.original) {
                    success = false;
                } else {
                    patch.installed = false;
                }
            }
            DWORD ignored = 0;
            if (!virtual_protect_(patch.slot, sizeof(void*),
                    patch.original_protection, &ignored)) {
                patch.protection_restored = false;
                success = false;
            } else {
                patch.protection_restored = true;
            }
        }

        for (std::size_t index = 0; index < patch_count_; ++index) {
            const VtablePatch& patch = patches_[index];
            if (patch.installed || !patch.protection_restored)
                return false;
        }

        if ((destructor_body_hook_.installed ||
                destructor_body_hook_.cleanup_pending) &&
            !RemoveInlineHook(destructor_body_hook_, false))
            success = false;
        if ((constructor_hook_.installed || constructor_hook_.cleanup_pending) &&
            !RemoveInlineHook(constructor_hook_, false))
            success = false;

        const bool any_hook_remains = destructor_body_hook_.installed ||
            destructor_body_hook_.cleanup_pending ||
            constructor_hook_.installed || constructor_hook_.cleanup_pending;
        if (!any_hook_remains) {
            installed_ = false;
            if (GetActiveHooks() == this) ClearActiveHooks(this);
            patch_count_ = 0;
        }
        return success && !any_hook_remains;
    }

    bool IsInstalled() const {
        if (installed_ || constructor_hook_.installed ||
            constructor_hook_.cleanup_pending || destructor_body_hook_.installed ||
            destructor_body_hook_.cleanup_pending)
            return true;
        for (std::size_t index = 0; index < patch_count_; ++index) {
            const VtablePatch& patch = patches_[index];
            if (patch.installed || !patch.protection_restored)
                return true;
        }
        return false;
    }

private:
    using EntityConstructor = void*(*)(void*);
    using EntityDestructor = void*(*)(void*);
    using DeletingDestructor = void*(*)(void*, unsigned int);
    static constexpr std::size_t kVtableCount = 22;

    struct VtablePatch {
        std::uintptr_t vtable = 0;
        void** slot = nullptr;
        void* original = nullptr;
        void* detour = nullptr;
        bool installed = false;
        DWORD original_protection = 0;
        bool protection_restored = true;
    };

    static PVOID volatile* ActiveHooksStorage() {
        static PVOID volatile hooks = nullptr;
        return &hooks;
    }

    static EntityLifecycleHooks* GetActiveHooks() {
        return static_cast<EntityLifecycleHooks*>(
            InterlockedCompareExchangePointer(
                ActiveHooksStorage(), nullptr, nullptr));
    }

    static void SetActiveHooks(EntityLifecycleHooks* hooks) {
        InterlockedExchangePointer(ActiveHooksStorage(), hooks);
    }

    static void ClearActiveHooks(EntityLifecycleHooks* expected) {
        InterlockedCompareExchangePointer(
            ActiveHooksStorage(), nullptr, expected);
    }

    static PVOID volatile* OriginalEntityConstructorTargetStorage() {
        static PVOID volatile target = nullptr;
        return &target;
    }

    static void SetOriginalEntityConstructorTarget(void* target) {
        InterlockedExchangePointer(
            OriginalEntityConstructorTargetStorage(), target);
    }

    static void* GetOriginalEntityConstructorTarget() {
        return InterlockedCompareExchangePointer(
            OriginalEntityConstructorTargetStorage(), nullptr, nullptr);
    }

    static PVOID volatile* OriginalEntityDestructorBodyTargetStorage() {
        static PVOID volatile target = nullptr;
        return &target;
    }

    static void SetOriginalEntityDestructorBodyTarget(void* target) {
        InterlockedExchangePointer(
            OriginalEntityDestructorBodyTargetStorage(), target);
    }

    static void* GetOriginalEntityDestructorBodyTarget() {
        return InterlockedCompareExchangePointer(
            OriginalEntityDestructorBodyTargetStorage(), nullptr, nullptr);
    }

    static PVOID volatile* OriginalDeletingDestructorTargets() {
        static PVOID volatile targets[kVtableCount]{};
        return targets;
    }

    static void SetOriginalDeletingDestructorTarget(
        std::size_t index, void* target) {
        if (index >= kVtableCount) return;
        InterlockedExchangePointer(
            &OriginalDeletingDestructorTargets()[index], target);
    }

    static void* GetOriginalDeletingDestructorTarget(std::size_t index) {
        if (index >= kVtableCount) return nullptr;
        return InterlockedCompareExchangePointer(
            &OriginalDeletingDestructorTargets()[index], nullptr, nullptr);
    }

    bool IsExecutableTarget(void* address) const {
        if (!address) return false;
        const std::uintptr_t function =
            reinterpret_cast<std::uintptr_t>(address);
        if (function < profile_.base ||
            function - profile_.base >= profile_.image_size)
            return false;
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
            info.State != MEM_COMMIT ||
            info.AllocationBase != profile_.module ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
            return false;
        const DWORD protection = info.Protect & 0xFFu;
        return protection == PAGE_EXECUTE ||
            protection == PAGE_EXECUTE_READ ||
            protection == PAGE_EXECUTE_READWRITE ||
            protection == PAGE_EXECUTE_WRITECOPY;
    }

    bool IsScalarDeletingDestructorThunk(void* address) const {
        if (!IsExecutableTarget(address)) return false;
        std::uint8_t opcode = 0;
        std::memcpy(&opcode, address, sizeof(opcode));
        if (opcode != 0xE9) return false;
        std::int32_t displacement = 0;
        std::memcpy(&displacement,
            static_cast<const std::uint8_t*>(address) + 1,
            sizeof(displacement));
        const std::int64_t target64 =
            static_cast<std::int64_t>(
                reinterpret_cast<std::uintptr_t>(address)) +
            5 + displacement;
        if (target64 < static_cast<std::int64_t>(profile_.base) ||
            target64 - static_cast<std::int64_t>(profile_.base) >=
                profile_.image_size)
            return false;
        void* target = reinterpret_cast<void*>(
            static_cast<std::uintptr_t>(target64));
        if (!IsExecutableTarget(target)) return false;
        static const std::uint8_t expected_prologue[23] = {
            0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24,
            0x08, 0x55, 0x57, 0x48, 0x81, 0xEC, 0xE8, 0x00,
            0x00, 0x00, 0x48, 0x8D, 0x6C, 0x24, 0x20
        };
        return std::memcmp(target, expected_prologue,
            sizeof(expected_prologue)) == 0;
    }

    template <std::size_t Index>
    static void* DeletingDestructorDetour(
        void* object, unsigned int flags) {
        EntityLifecycleHooks* self = GetActiveHooks();
        if (self && object)
            self->registry_.Unregister(object);

        // A thread may already have fetched this vtable detour when rollback
        // restores the slot and clears ActiveHooks. Always forward to the
        // original game function even when the hook owner is no longer active.
        const auto original = reinterpret_cast<DeletingDestructor>(
            GetOriginalDeletingDestructorTarget(Index));
        return original ? original(object, flags) : object;
    }

    static void* GetDeletingDestructorDetour(std::size_t index) {
        switch (index) {
        case 0: return reinterpret_cast<void*>(&DeletingDestructorDetour<0>);
        case 1: return reinterpret_cast<void*>(&DeletingDestructorDetour<1>);
        case 2: return reinterpret_cast<void*>(&DeletingDestructorDetour<2>);
        case 3: return reinterpret_cast<void*>(&DeletingDestructorDetour<3>);
        case 4: return reinterpret_cast<void*>(&DeletingDestructorDetour<4>);
        case 5: return reinterpret_cast<void*>(&DeletingDestructorDetour<5>);
        case 6: return reinterpret_cast<void*>(&DeletingDestructorDetour<6>);
        case 7: return reinterpret_cast<void*>(&DeletingDestructorDetour<7>);
        case 8: return reinterpret_cast<void*>(&DeletingDestructorDetour<8>);
        case 9: return reinterpret_cast<void*>(&DeletingDestructorDetour<9>);
        case 10: return reinterpret_cast<void*>(&DeletingDestructorDetour<10>);
        case 11: return reinterpret_cast<void*>(&DeletingDestructorDetour<11>);
        case 12: return reinterpret_cast<void*>(&DeletingDestructorDetour<12>);
        case 13: return reinterpret_cast<void*>(&DeletingDestructorDetour<13>);
        case 14: return reinterpret_cast<void*>(&DeletingDestructorDetour<14>);
        case 15: return reinterpret_cast<void*>(&DeletingDestructorDetour<15>);
        case 16: return reinterpret_cast<void*>(&DeletingDestructorDetour<16>);
        case 17: return reinterpret_cast<void*>(&DeletingDestructorDetour<17>);
        case 18: return reinterpret_cast<void*>(&DeletingDestructorDetour<18>);
        case 19: return reinterpret_cast<void*>(&DeletingDestructorDetour<19>);
        case 20: return reinterpret_cast<void*>(&DeletingDestructorDetour<20>);
        case 21: return reinterpret_cast<void*>(&DeletingDestructorDetour<21>);
        default: return nullptr;
        }
    }

    bool PatchDeletingDestructor(std::size_t index, std::uintptr_t vtable) {
        if (index >= kVtableCount || !vtable) return false;
        void** slot = reinterpret_cast<void**>(
            vtable + sizeof(std::uintptr_t));
        if (!IsReadableRange(slot, sizeof(void*))) return false;

        void* original = nullptr;
        std::memcpy(&original, slot, sizeof(original));
        if (!IsScalarDeletingDestructorThunk(original)) return false;
        void* detour = GetDeletingDestructorDetour(index);
        if (!detour) return false;
        SetOriginalDeletingDestructorTarget(index, original);

        VtablePatch& patch = patches_[index];
        patch.vtable = vtable;
        patch.slot = slot;
        patch.original = original;
        patch.detour = detour;
        patch.installed = false;
        patch.protection_restored = true;

        DWORD old_protection = 0;
        if (!virtual_protect_(slot, sizeof(void*),
                PAGE_READWRITE, &old_protection)) {
            patch = VtablePatch{};
            return false;
        }
        patch.original_protection = old_protection;
        if (patch_count_ <= index) patch_count_ = index + 1;

        void* observed = InterlockedCompareExchangePointer(
            reinterpret_cast<PVOID volatile*>(slot), detour, original);
        if (observed != original) {
            DWORD ignored = 0;
            patch.protection_restored = virtual_protect_(
                slot, sizeof(void*), patch.original_protection, &ignored) != FALSE;
            if (patch.protection_restored)
                patch = VtablePatch{};
            return false;
        }
        patch.installed = true;

        DWORD ignored = 0;
        patch.protection_restored = virtual_protect_(
            slot, sizeof(void*), patch.original_protection, &ignored) != FALSE;
        return patch.protection_restored;
    }

    static void* EntityConstructorDetour(void* object) {
        EntityLifecycleHooks* self = GetActiveHooks();
        const auto original = reinterpret_cast<EntityConstructor>(
            GetOriginalEntityConstructorTarget());
        void* result = original ? original(object) : object;
        if (self && result)
            self->registry_.RegisterPending(result, GetCurrentThreadId());
        return result;
    }

    static void* EntityDestructorBodyDetour(void* object) {
        EntityLifecycleHooks* self = GetActiveHooks();
        if (self) self->registry_.Unregister(object);
        const auto original = reinterpret_cast<EntityDestructor>(
            GetOriginalEntityDestructorBodyTarget());
        return original ? original(object) : object;
    }

    EntityRegistry& registry_;
    VirtualProtectFunction virtual_protect_ = &::VirtualProtect;
    TargetProfile profile_{};
    InlineHook constructor_hook_{};
    InlineHook destructor_body_hook_{};
    VtablePatch patches_[kVtableCount]{};
    std::size_t patch_count_ = 0;
    bool installed_ = false;
};

}} // namespace modloader::vcs_x64
