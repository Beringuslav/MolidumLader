#pragma once

#if !defined(_WIN64)
#error VCS x64 remote hooks are only supported on 64-bit Windows.
#endif

#include <Windows.h>
#include <modloader/vcs_bridge/iat_patch.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace modloader {
namespace vcs_x64 {

// The first production adapter intentionally supports only IAT hooks using
// the explicitly defined Win64 no-argument uint32_t signature. Inline hooks
// remain unsupported until an instruction decoder/relocator is available.
class RemoteHookManager {
public:
    using Callback = void (__cdecl *)(
        void* context, uint32_t callback_id, uint64_t callback_token,
        uint16_t policy, uint32_t phase, uint32_t original_result);

    RemoteHookManager() = default;
    RemoteHookManager(const RemoteHookManager&) = delete;
    RemoteHookManager& operator=(const RemoteHookManager&) = delete;

    bool Install(
        HMODULE target_module, const char* import_module, const char* symbol,
        uint32_t hook_id, uint64_t hook_token,
        uint32_t callback_id, uint64_t callback_token,
        uint16_t policy, void* context, Callback callback,
        const char** failure_reason = nullptr) {
        if (failure_reason) *failure_reason = "unspecified remote IAT hook failure";
        if (!target_module || !import_module || !import_module[0] ||
            !symbol || !symbol[0] || hook_id == 0 || hook_token == 0 ||
            callback_id == 0 || callback_token == 0 || !context || !callback ||
            (policy != vcsml_bridge::rpc::HookPolicyBefore &&
             policy != vcsml_bridge::rpc::HookPolicyAfter))
            return false;

        std::uint8_t* image_base = nullptr;
        std::size_t image_size = 0;
        if (!vcsml_iat::ReadableImage(target_module, image_base, image_size))
            return false;

        HMODULE pinned_target = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCSTR>(target_module), &pinned_target))
            return false;

        HMODULE pinned_import = nullptr;
        if (!GetModuleHandleExA(0, import_module, &pinned_import)) {
            FreeLibrary(pinned_target);
            return false;
        }
        FARPROC original = GetProcAddress(pinned_import, symbol);
        if (!original) {
            FreeLibrary(pinned_import);
            FreeLibrary(pinned_target);
            return false;
        }

        std::unique_ptr<State> state(new (std::nothrow) State());
        if (!state) {
            FreeLibrary(pinned_import);
            FreeLibrary(pinned_target);
            return false;
        }
        state->target_module = pinned_target;
        state->import_module = pinned_import;
        state->import_name = import_module;
        state->symbol = symbol;
        state->hook_id = hook_id;
        state->hook_token = hook_token;
        state->callback_id = callback_id;
        state->callback_token = callback_token;
        state->policy = policy;
        state->context = context;
        state->callback = callback;
        state->original = reinterpret_cast<Function>(original);
        state->idle_event = CreateEventW(nullptr, TRUE, TRUE, nullptr);
        if (!state->idle_event) return false;
        state->thunk = CreateThunk(state.get());
        if (!state->thunk) return false;

        State* raw_state = state.get();
        AcquireSRWLockExclusive(&states_lock_);
        bool duplicate = false;
        for (const auto& existing : states_) {
            if (!existing || existing->target_module != pinned_target ||
                _stricmp(existing->import_name.c_str(), import_module) != 0 ||
                existing->symbol != symbol)
                continue;
            AcquireSRWLockShared(&existing->lock);
            const bool existing_active = existing->active;
            ReleaseSRWLockShared(&existing->lock);
            if (existing_active) {
                duplicate = true;
                break;
            }
        }
        bool stored = false;
        if (!duplicate && states_.size() < kMaxRetainedStates) {
            AcquireSRWLockExclusive(&raw_state->lock);
            raw_state->active = true;
            ReleaseSRWLockExclusive(&raw_state->lock);
            try {
                states_.reserve(states_.size() + 1);
                states_.push_back(std::move(state));
                stored = true;
            } catch (...) {
                stored = false;
            }
        }
        ReleaseSRWLockExclusive(&states_lock_);
        if (!stored) return false;
        const bool applied = vcsml_iat::Apply(
            raw_state->target_module, raw_state->import_name.c_str(),
            raw_state->symbol.c_str(),
            reinterpret_cast<ULONG_PTR>(raw_state->thunk), raw_state->patches);
        bool original_matches = !raw_state->patches.empty();
        for (const vcsml_iat::Patch& patch : raw_state->patches) {
            if (patch.original != reinterpret_cast<ULONG_PTR>(original)) {
                original_matches = false;
                break;
            }
        }
        if (!applied || !original_matches) {
            if (failure_reason) {
                *failure_reason = !applied
                    ? (raw_state->patches.empty()
                        ? "IAT import scan/patch failed before a slot was recorded"
                        : "IAT slot patching failed")
                    : (raw_state->patches.empty()
                        ? "target module has no matching IAT slot for the requested import"
                        : "patched IAT slot did not contain the expected original function");
            }
            AcquireSRWLockExclusive(&raw_state->lock);
            raw_state->active = false;
            ReleaseSRWLockExclusive(&raw_state->lock);
            RestorePatches(*raw_state);
            WaitForSingleObject(raw_state->idle_event, 30000);
            raw_state->context = nullptr;
            raw_state->callback = nullptr;
            return false;
        }
        raw_state->installed = true;
        return true;
    }

    bool Remove(uint32_t hook_id, uint64_t hook_token, void* context) {
        if (hook_id == 0 || hook_token == 0 || !context) return false;
        State* state = nullptr;
        AcquireSRWLockShared(&states_lock_);
        for (const auto& candidate : states_) {
            if (candidate && candidate->hook_id == hook_id &&
                candidate->hook_token == hook_token) {
                AcquireSRWLockShared(&candidate->lock);
                const bool context_matches = candidate->context == context;
                ReleaseSRWLockShared(&candidate->lock);
                if (context_matches) {
                    state = candidate.get();
                    break;
                }
            }
        }
        ReleaseSRWLockShared(&states_lock_);
        if (!state || ActiveDispatchState() == state) return false;

        AcquireSRWLockExclusive(&state->lock);
        state->active = false;
        ReleaseSRWLockExclusive(&state->lock);

        if (!RestorePatches(*state))
            return false;
        if (WaitForSingleObject(state->idle_event, 30000) != WAIT_OBJECT_0)
            return false;

        AcquireSRWLockExclusive(&state->lock);
        state->context = nullptr;
        state->callback = nullptr;
        state->installed = false;
        ReleaseSRWLockExclusive(&state->lock);
        return true;
    }

    bool RemoveAll(void* context) {
        if (!context) return false;
        std::vector<State*> pending;
        AcquireSRWLockShared(&states_lock_);
        try {
            for (const auto& state : states_) {
                if (!state) continue;
                AcquireSRWLockShared(&state->lock);
                const bool matches = state->context == context;
                ReleaseSRWLockShared(&state->lock);
                if (matches) pending.push_back(state.get());
            }
        } catch (...) {
            ReleaseSRWLockShared(&states_lock_);
            return false;
        }
        ReleaseSRWLockShared(&states_lock_);

        bool success = true;
        for (State* state : pending) {
            if (!Remove(state->hook_id, state->hook_token, context))
                success = false;
        }
        return success;
    }

    std::size_t ActiveCount() const {
        std::size_t count = 0;
        AcquireSRWLockShared(&states_lock_);
        for (const auto& state : states_) {
            if (!state) continue;
            AcquireSRWLockShared(&state->lock);
            if (state->active) ++count;
            ReleaseSRWLockShared(&state->lock);
        }
        ReleaseSRWLockShared(&states_lock_);
        return count;
    }

    bool HasCallback(
        void* context, uint32_t callback_id, uint64_t callback_token) const {
        if (!context || callback_id == 0 || callback_token == 0)
            return false;
        bool found = false;
        AcquireSRWLockShared(&states_lock_);
        for (const auto& state : states_) {
            if (!state) continue;
            AcquireSRWLockShared(&state->lock);
            found = state->active && state->context == context &&
                state->callback_id == callback_id &&
                state->callback_token == callback_token;
            ReleaseSRWLockShared(&state->lock);
            if (found) break;
        }
        ReleaseSRWLockShared(&states_lock_);
        return found;
    }

    // Retired thunks remain allocated until manager destruction. The owner
    // must keep its containing module resident until process exit after the
    // first installation, because another thread may already have fetched
    // an IAT target immediately before it was restored.
    bool HasRetainedStates() const {
        AcquireSRWLockShared(&states_lock_);
        const bool retained = !states_.empty();
        ReleaseSRWLockShared(&states_lock_);
        return retained;
    }

private:
    using Function = DWORD (WINAPI *)();

    struct State {
        SRWLOCK lock = SRWLOCK_INIT;
        HMODULE target_module = nullptr;
        HMODULE import_module = nullptr;
        std::string import_name;
        std::string symbol;
        uint32_t hook_id = 0;
        uint64_t hook_token = 0;
        uint32_t callback_id = 0;
        uint64_t callback_token = 0;
        uint16_t policy = 0;
        void* context = nullptr;
        Callback callback = nullptr;
        Function original = nullptr;
        void* thunk = nullptr;
        HANDLE idle_event = nullptr;
        std::vector<vcsml_iat::Patch> patches;
        uint32_t active_calls = 0;
        bool active = false;
        bool installed = false;

        ~State() {
            if (idle_event) CloseHandle(idle_event);
            if (thunk) VirtualFree(thunk, 0, MEM_RELEASE);
            if (import_module) FreeLibrary(import_module);
            if (target_module) FreeLibrary(target_module);
        }
    };

    static constexpr std::size_t kMaxRetainedStates = 256;

    static std::string BaseName(HMODULE module) {
        char path[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameA(module, path, MAX_PATH);
        if (!length || length >= MAX_PATH) return {};
        const char* slash = std::strrchr(path, '\\');
        const char* alternate = std::strrchr(path, '/');
        if (!slash || (alternate && alternate > slash)) slash = alternate;
        return slash ? std::string(slash + 1) : std::string(path);
    }

    static void* CreateThunk(State* state) {
        if (!state) return nullptr;
        unsigned char code[24] = {
            0x48, 0xB9, // mov rcx, imm64 (the private State* argument)
            0, 0, 0, 0, 0, 0, 0, 0,
            0xFF, 0x25, 0, 0, 0, 0 // jmp qword ptr [rip+0]
        };
        const std::uintptr_t state_address =
            reinterpret_cast<std::uintptr_t>(state);
        const std::uintptr_t dispatch_address =
            reinterpret_cast<std::uintptr_t>(&Dispatch);
        std::memcpy(code + 2, &state_address, sizeof(state_address));
        std::memcpy(code + 16, &dispatch_address, sizeof(dispatch_address));

        void* memory = VirtualAlloc(nullptr, 0x1000,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!memory) return nullptr;
        std::memcpy(memory, code, sizeof(code));
        DWORD old_protection = 0;
        if (!VirtualProtect(memory, 0x1000, PAGE_EXECUTE_READ, &old_protection)) {
            VirtualFree(memory, 0, MEM_RELEASE);
            return nullptr;
        }
        FlushInstructionCache(GetCurrentProcess(), memory, sizeof(code));
        return memory;
    }

    static DWORD WINAPI Dispatch(State* state) {
        if (!state || !state->original) return 0;
        Callback callback = nullptr;
        void* context = nullptr;
        uint32_t callback_id = 0;
        uint64_t callback_token = 0;
        uint16_t policy = 0;

        AcquireSRWLockExclusive(&state->lock);
        if (state->active && state->context && state->callback) {
            if (state->active_calls++ == 0)
                ResetEvent(state->idle_event);
            callback = state->callback;
            context = state->context;
            callback_id = state->callback_id;
            callback_token = state->callback_token;
            policy = state->policy;
        }
        ReleaseSRWLockExclusive(&state->lock);

        if (!callback) return state->original();

        State* previous_dispatch = ActiveDispatchState();
        ActiveDispatchState() = state;
        if (policy == vcsml_bridge::rpc::HookPolicyBefore)
            InvokeCallback(callback, context, callback_id, callback_token,
                policy, vcsml_bridge::rpc::HookCallbackPhaseBefore, 0);

        const DWORD result = state->original();

        if (policy == vcsml_bridge::rpc::HookPolicyAfter)
            InvokeCallback(callback, context, callback_id, callback_token,
                policy, vcsml_bridge::rpc::HookCallbackPhaseAfter, result);
        ActiveDispatchState() = previous_dispatch;

        AcquireSRWLockExclusive(&state->lock);
        if (state->active_calls) --state->active_calls;
        if (state->active_calls == 0)
            SetEvent(state->idle_event);
        ReleaseSRWLockExclusive(&state->lock);
        return result;
    }

    static State*& ActiveDispatchState() {
        static thread_local State* current = nullptr;
        return current;
    }

    static void InvokeCallback(
        Callback callback, void* context, uint32_t callback_id,
        uint64_t callback_token, uint16_t policy, uint32_t phase,
        uint32_t original_result) {
        if (!callback) return;
        try {
            callback(context, callback_id, callback_token,
                policy, phase, original_result);
        } catch (...) {
            // Never unwind a plugin exception through a foreign Win64 hook.
        }
    }

    static bool RestorePatches(State& state) {
        if (state.patches.empty()) return true;
        std::vector<vcsml_iat::Patch> backup = state.patches;
        vcsml_iat::Restore(state.patches);
        bool restored = true;
        for (const vcsml_iat::Patch& patch : backup) {
            if (!patch.slot || *patch.slot != patch.original) {
                restored = false;
                break;
            }
        }
        if (!restored) {
            state.patches.swap(backup);
            return false;
        }
        return true;
    }

    mutable SRWLOCK states_lock_ = SRWLOCK_INIT;
    std::vector<std::unique_ptr<State>> states_;
};

} // namespace vcs_x64
} // namespace modloader
