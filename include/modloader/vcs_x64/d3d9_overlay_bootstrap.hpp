#pragma once

#if !defined(_WIN64)
#error The VCS D3D9 overlay bootstrap requires a 64-bit Windows process.
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d9.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <modloader/vcs_x64/d3d9_device_registry.hpp>

namespace modloader { namespace vcs_x64 { namespace d3d9 {

class OverlayBootstrap {
public:
    using RenderCallback = void (WINAPI*)(IDirect3DDevice9*);

    static constexpr std::size_t kD3D9VtableEntries = 17;
    static constexpr std::size_t kDeviceVtableEntries = 119;
    static constexpr std::size_t kMaxD3D9Objects = 4;
    static constexpr std::size_t kMaxDevices = 8;

    OverlayBootstrap() = default;
    OverlayBootstrap(const OverlayBootstrap&) = delete;
    OverlayBootstrap& operator=(const OverlayBootstrap&) = delete;

    bool Initialize(RenderCallback callback) {
        if (ActiveBootstrap() && ActiveBootstrap() != this) return false;
        ActiveBootstrap() = this;
        InterlockedExchangePointer(
            &render_callback_, reinterpret_cast<PVOID>(callback));
        return true;
    }

    void DisableRendering() {
        InterlockedExchangePointer(&render_callback_, nullptr);
    }

    bool Attach(IDirect3D9* object) {
        if (!object || ActiveBootstrap() != this) return false;
        AcquireSRWLockExclusive(&lock_);
        D3D9State* existing = FindD3D9Locked(object);
        if (existing) {
            ReleaseSRWLockExclusive(&lock_);
            return true;
        }

        D3D9State* selected = nullptr;
        for (D3D9State& state : d3d9_states_) {
            if (InterlockedCompareExchange(&state.active, 0, 0) == 0) {
                selected = &state;
                break;
            }
        }
        if (!selected) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        void** original = *reinterpret_cast<void***>(object);
        void** clone = CloneVtable(original, kD3D9VtableEntries);
        if (!clone) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        selected->object = object;
        selected->original_vtable = original;
        selected->clone_vtable = clone;
        selected->create_device =
            reinterpret_cast<CreateDeviceFunction>(original[16]);
        selected->release = reinterpret_cast<ReleaseFunction>(original[2]);
        selected->owner = this;
        clone[16] = reinterpret_cast<void*>(&CreateDeviceDetour);
        clone[2] = reinterpret_cast<void*>(&D3D9ReleaseDetour);
        if (!ProtectVtableReadOnly(clone, kD3D9VtableEntries)) {
            VirtualFree(clone, 0, MEM_RELEASE);
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        InterlockedExchange(&selected->retired, 0);
        InterlockedExchange(&selected->active, 1);

        if (!ReplaceVtable(object, original, clone)) {
            InterlockedExchange(&selected->active, 0);
            VirtualFree(clone, 0, MEM_RELEASE);
            *selected = D3D9State{};
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool GetDeviceSnapshot(IDirect3DDevice9* device,
                           DeviceSnapshot& output) const {
        output = {};
        if (!device) return false;
        DeviceStateEntry* state = FindDevice(device);
        return state && registry_.GetSnapshot(state->handle, output);
    }

    std::size_t DeviceCount() const {
        return registry_.Size();
    }

private:
    using CreateDeviceFunction = HRESULT (WINAPI*)(
        IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD,
        D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
    using D3D9ReleaseFunction = ULONG (WINAPI*)(IDirect3D9*);
    using PresentFunction = HRESULT (WINAPI*)(
        IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
    using ResetFunction = HRESULT (WINAPI*)(
        IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
    using DeviceReleaseFunction = ULONG (WINAPI*)(IDirect3DDevice9*);

    struct D3D9State {
        IDirect3D9* object = nullptr;
        void** original_vtable = nullptr;
        void** clone_vtable = nullptr;
        CreateDeviceFunction create_device = nullptr;
        D3D9D3D9ReleaseFunction release = nullptr;
        OverlayBootstrap* owner = nullptr;
        volatile LONG active = 0;
        volatile LONG retired = 0;
    };

    struct DeviceStateEntry {
        IDirect3DDevice9* object = nullptr;
        void** original_vtable = nullptr;
        void** clone_vtable = nullptr;
        PresentFunction present = nullptr;
        ResetFunction reset = nullptr;
        DeviceReleaseFunction release = nullptr;
        DeviceHandle handle{};
        OverlayBootstrap* owner = nullptr;
        volatile LONG active = 0;
        volatile LONG retired = 0;
        volatile LONG cleanup_started = 0;
        // -1 means no Reset is waiting for an in-flight Present dispatch.
        volatile LONG pending_reset_result = -1;
    };

    static OverlayBootstrap*& ActiveBootstrap() {
        static OverlayBootstrap* active = nullptr;
        return active;
    }

    static bool IsReadableRange(const void* address, std::size_t size) {
        if (!address || size == 0) return false;
        const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(address);
        if (begin > UINTPTR_MAX - size) return false;
        const std::uintptr_t end = begin + size;
        MEMORY_BASIC_INFORMATION info{};
        std::uintptr_t cursor = begin;
        while (cursor < end) {
            if (VirtualQuery(reinterpret_cast<const void*>(cursor),
                    &info, sizeof(info)) != sizeof(info) ||
                info.State != MEM_COMMIT ||
                (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
                return false;
            const std::uintptr_t region_begin =
                reinterpret_cast<std::uintptr_t>(info.BaseAddress);
            if (info.RegionSize > UINTPTR_MAX - region_begin) return false;
            const std::uintptr_t region_end = region_begin + info.RegionSize;
            if (region_end <= cursor) return false;
            cursor = region_end < end ? region_end : end;
        }
        return true;
    }

    static void** CloneVtable(void** original, std::size_t count) {
        if (!IsReadableRange(original, count * sizeof(void*))) return nullptr;
        void** clone = static_cast<void**>(VirtualAlloc(nullptr,
            count * sizeof(void*), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!clone) return nullptr;
        std::memcpy(clone, original, count * sizeof(void*));
        return clone;
    }

    static bool ProtectVtableReadOnly(void** clone, std::size_t count) {
        DWORD ignored = 0;
        return clone && count != 0 &&
            VirtualProtect(clone, count * sizeof(void*),
                PAGE_READONLY, &ignored) != FALSE;
    }

    static bool ReplaceVtable(void* object, void** expected, void** replacement) {
        if (!object || !expected || !replacement) return false;
        void*** slot = reinterpret_cast<void***>(object);
        DWORD old_protection = 0;
        if (!VirtualProtect(slot, sizeof(void*),
                PAGE_READWRITE, &old_protection))
            return false;
        void* observed = InterlockedCompareExchangePointer(
            reinterpret_cast<PVOID volatile*>(slot), replacement, expected);
        DWORD ignored = 0;
        const bool restored = VirtualProtect(
            slot, sizeof(void*), old_protection, &ignored) != FALSE;
        if (observed != expected || !restored) {
            DWORD writable = 0;
            if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &writable)) {
                InterlockedCompareExchangePointer(
                    reinterpret_cast<PVOID volatile*>(slot), expected, replacement);
                VirtualProtect(slot, sizeof(void*), old_protection, &ignored);
            }
            return false;
        }
        return true;
    }

    D3D9State* FindD3D9Locked(IDirect3D9* object) {
        for (D3D9State& state : d3d9_states_) {
            if (InterlockedCompareExchange(&state.active, 0, 0) != 0 &&
                InterlockedCompareExchange(&state.retired, 0, 0) == 0 &&
                state.object == object)
                return &state;
        }
        return nullptr;
    }

    D3D9State* FindD3D9(IDirect3D9* object) {
        AcquireSRWLockShared(&lock_);
        D3D9State* result = FindD3D9Locked(object);
        ReleaseSRWLockShared(&lock_);
        return result;
    }

    DeviceStateEntry* FindDevice(IDirect3DDevice9* object) const {
        AcquireSRWLockShared(&lock_);
        DeviceStateEntry* result = nullptr;
        for (const DeviceStateEntry& state : device_states_) {
            if (InterlockedCompareExchange(
                    const_cast<volatile LONG*>(&state.active), 0, 0) != 0 &&
                InterlockedCompareExchange(
                    const_cast<volatile LONG*>(&state.retired), 0, 0) == 0 &&
                state.object == object) {
                result = const_cast<DeviceStateEntry*>(&state);
                break;
            }
        }
        ReleaseSRWLockShared(&lock_);
        return result;
    }

    bool AttachDevice(IDirect3DDevice9* object) {
        if (!object) return false;
        AcquireSRWLockExclusive(&lock_);
        for (DeviceStateEntry& state : device_states_) {
            if (InterlockedCompareExchange(&state.active, 0, 0) != 0 &&
                InterlockedCompareExchange(&state.retired, 0, 0) == 0 &&
                state.object == object) {
                ReleaseSRWLockExclusive(&lock_);
                return true;
            }
        }

        DeviceStateEntry* selected = nullptr;
        for (DeviceStateEntry& state : device_states_) {
            if (InterlockedCompareExchange(&state.active, 0, 0) == 0) {
                selected = &state;
                break;
            }
        }
        if (!selected) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        void** original = *reinterpret_cast<void***>(object);
        void** clone = CloneVtable(original, kDeviceVtableEntries);
        if (!clone) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        clone[17] = reinterpret_cast<void*>(&PresentDetour);
        clone[16] = reinterpret_cast<void*>(&ResetDetour);
        clone[2] = reinterpret_cast<void*>(&DeviceReleaseDetour);
        if (!ProtectVtableReadOnly(clone, kDeviceVtableEntries)) {
            VirtualFree(clone, 0, MEM_RELEASE);
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        DeviceHandle handle{};
        if (!registry_.Attach(reinterpret_cast<std::uintptr_t>(object),
                reinterpret_cast<std::uintptr_t>(original), handle)) {
            VirtualFree(clone, 0, MEM_RELEASE);
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }

        selected->object = object;
        selected->original_vtable = original;
        selected->clone_vtable = clone;
        selected->present = reinterpret_cast<PresentFunction>(original[17]);
        selected->reset = reinterpret_cast<ResetFunction>(original[16]);
        selected->release = reinterpret_cast<DeviceReleaseFunction>(original[2]);
        selected->handle = handle;
        selected->owner = this;
        InterlockedExchange(&selected->retired, 0);
        InterlockedExchange(&selected->cleanup_started, 0);
        InterlockedExchange(&selected->pending_reset_result, -1);
        InterlockedExchange(&selected->active, 1);

        if (!ReplaceVtable(object, original, clone)) {
            InterlockedExchange(&selected->active, 0);
            bool quiescent = false;
            if (registry_.BeginRetire(handle, quiescent) && quiescent)
                registry_.FinalizeRetire(handle);
            VirtualFree(clone, 0, MEM_RELEASE);
            *selected = DeviceStateEntry{};
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    static HRESULT WINAPI CreateDeviceDetour(
        IDirect3D9* self, UINT adapter, D3DDEVTYPE type, HWND focus_window,
        DWORD behavior_flags, D3DPRESENT_PARAMETERS* parameters,
        IDirect3DDevice9** output) {
        OverlayBootstrap* owner = ActiveBootstrap();
        D3D9State* state = owner ? owner->FindD3D9(self) : nullptr;
        if (!state || !state->create_device) return D3DERR_INVALIDCALL;
        const HRESULT result = state->create_device(self, adapter, type,
            focus_window, behavior_flags, parameters, output);
        if (SUCCEEDED(result) && output && *output) {
            if (!owner->AttachDevice(*output)) {
                // Preserve the game's successful device creation. Overlay
                // rendering stays unavailable for this device if hooking fails.
                InterlockedExchange(&owner->device_hook_failures_, 1);
            }
        }
        return result;
    }

    static ULONG WINAPI D3D9ReleaseDetour(IDirect3D9* self) {
        OverlayBootstrap* owner = ActiveBootstrap();
        D3D9State* state = owner ? owner->FindD3D9(self) : nullptr;
        if (!state || !state->release) return 0;
        const D3D9ReleaseFunction original = state->release;
        const ULONG references = original(self);
        if (references == 0) {
            InterlockedExchange(&state->retired, 1);
            VirtualFree(state->clone_vtable, 0, MEM_RELEASE);
            state->clone_vtable = nullptr;
            InterlockedExchange(&state->active, 0);
        }
        return references;
    }

    static HRESULT WINAPI PresentDetour(
        IDirect3DDevice9* self, const RECT* source, const RECT* destination,
        HWND override_window, const RGNDATA* dirty_region) {
        OverlayBootstrap* owner = ActiveBootstrap();
        DeviceStateEntry* state = owner ? owner->FindDevice(self) : nullptr;
        if (!state || !state->present) return D3DERR_INVALIDCALL;

        DeviceSnapshot snapshot{};
        const bool dispatch = owner->registry_.BeginDispatch(
            state->handle, &snapshot);
        if (dispatch) {
            RenderCallback callback = reinterpret_cast<RenderCallback>(
                InterlockedCompareExchangePointer(
                    &owner->render_callback_, nullptr, nullptr));
            if (callback &&
                InterlockedCompareExchange(&state->retired, 0, 0) == 0)
                callback(self);
        }

        const HRESULT result = state->present(
            self, source, destination, override_window, dirty_region);
        if (dispatch) {
            if (result == D3DERR_DEVICELOST ||
                result == D3DERR_DEVICENOTRESET)
                owner->registry_.MarkLost(state->handle,
                    snapshot.device_generation);
            owner->registry_.EndDispatch(state->handle);
            owner->CompletePendingReset(state);
            if (InterlockedCompareExchange(&state->retired, 0, 0) != 0)
                owner->TryFinalizeDevice(state);
        }
        return result;
    }

    static HRESULT WINAPI ResetDetour(
        IDirect3DDevice9* self, D3DPRESENT_PARAMETERS* parameters) {
        OverlayBootstrap* owner = ActiveBootstrap();
        DeviceStateEntry* state = owner ? owner->FindDevice(self) : nullptr;
        if (!state || !state->reset) return D3DERR_INVALIDCALL;

        bool quiescent = false;
        if (!owner->registry_.BeginReset(state->handle, quiescent))
            return state->reset(self, parameters);

        const HRESULT result = state->reset(self, parameters);
        if (!owner->registry_.CompleteReset(state->handle, SUCCEEDED(result))) {
            if (quiescent) {
                owner->registry_.AbortReset(state->handle);
            } else {
                InterlockedExchange(&state->pending_reset_result,
                    SUCCEEDED(result) ? 1 : 0);
                owner->CompletePendingReset(state);
            }
        }
        return result;
    }

    static ULONG WINAPI DeviceReleaseDetour(IDirect3DDevice9* self) {
        OverlayBootstrap* owner = ActiveBootstrap();
        DeviceStateEntry* state = owner ? owner->FindDevice(self) : nullptr;
        if (!state || !state->release) return 0;
        const DeviceReleaseFunction original = state->release;
        const ULONG references = original(self);
        if (references == 0) {
            bool quiescent = false;
            if (owner->registry_.BeginRetire(state->handle, quiescent)) {
                InterlockedExchange(&state->retired, 1);
                if (quiescent) owner->TryFinalizeDevice(state);
            }
        }
        return references;
    }

    void CompletePendingReset(DeviceStateEntry* state) {
        if (!state) return;
        const LONG pending = InterlockedCompareExchange(
            &state->pending_reset_result, -1, -1);
        if (pending < 0) return;
        DeviceSnapshot snapshot{};
        if (!registry_.GetSnapshot(state->handle, snapshot) ||
            snapshot.state != DeviceState::Resetting ||
            snapshot.active_dispatches != 0)
            return;
        if (registry_.CompleteReset(state->handle, pending != 0))
            InterlockedCompareExchange(
                &state->pending_reset_result, -1, pending);
    }

    void TryFinalizeDevice(DeviceStateEntry* state) {
        if (!state ||
            InterlockedCompareExchange(&state->cleanup_started, 1, 0) != 0)
            return;
        if (!registry_.FinalizeRetire(state->handle)) {
            InterlockedExchange(&state->cleanup_started, 0);
            return;
        }
        void** clone = state->clone_vtable;
        state->clone_vtable = nullptr;
        if (clone) VirtualFree(clone, 0, MEM_RELEASE);
        AcquireSRWLockExclusive(&lock_);
        state->object = nullptr;
        state->original_vtable = nullptr;
        state->present = nullptr;
        state->reset = nullptr;
        state->release = nullptr;
        state->handle = {};
        state->owner = nullptr;
        InterlockedExchange(&state->active, 0);
        InterlockedExchange(&state->cleanup_started, 0);
        ReleaseSRWLockExclusive(&lock_);
    }

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    DeviceRegistry registry_;
    D3D9State d3d9_states_[kMaxD3D9Objects]{};
    DeviceStateEntry device_states_[kMaxDevices]{};
    PVOID volatile render_callback_ = nullptr;
    volatile LONG device_hook_failures_ = 0;
};

}}} // namespace modloader::vcs_x64::d3d9
