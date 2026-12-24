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
#include <utility>
#include <vector>

namespace modloader {
namespace vcs_x64 {

// Remote callbacks are notifications, not synchronous replacements. One IAT
// thunk owns an import slot and fans events out to independent subscribers.
// Inline hooks remain unsupported until an instruction decoder/relocator exists.
struct HookCallbackArgument {
    uint16_t value_type = vcsml_bridge::rpc::ValueInvalid;
    uint64_t value = 0;
};

struct HookCallbackEvent {
    uint32_t signature_id = vcsml_bridge::rpc::HookSignatureInvalid;
    uint16_t argument_count = 0;
    const HookCallbackArgument* arguments = nullptr;
    uint32_t phase = 0;
    uint32_t original_result = 0;
};

class RemoteHookManager {
public:
    using Callback = void (__cdecl *)(
        void* context, uint32_t callback_id, uint64_t callback_token,
        uint16_t policy, const HookCallbackEvent* event);

    RemoteHookManager() = default;
    RemoteHookManager(const RemoteHookManager&) = delete;
    RemoteHookManager& operator=(const RemoteHookManager&) = delete;

    bool Install(
        HMODULE target_module, const char* import_module, const char* symbol,
        uint32_t hook_id, uint64_t hook_token,
        uint32_t callback_id, uint64_t callback_token,
        uint32_t signature_id, uint16_t policy,
        void* context, Callback callback,
        const char** failure_reason = nullptr) {
        if (failure_reason) *failure_reason = "unspecified remote IAT hook failure";
        if (!target_module || !import_module || !import_module[0] ||
            !symbol || !symbol[0] || hook_id == 0 || hook_token == 0 ||
            callback_id == 0 || callback_token == 0 || !context || !callback ||
            !vcsml_bridge::rpc::IsSupportedHookPolicy(
                signature_id, vcsml_bridge::rpc::kHookSignatureVersion, policy))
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

        AcquireSRWLockExclusive(&states_lock_);
        State* matching = nullptr;
        bool unrestored_conflict = false;
        for (const auto& candidate : states_) {
            if (!candidate || candidate->target_module != pinned_target ||
                _stricmp(candidate->import_name.c_str(), import_module) != 0 ||
                candidate->symbol != symbol)
                continue;

            AcquireSRWLockShared(&candidate->lock);
            const bool active = candidate->active;
            const bool installed = candidate->installed;
            const bool original_matches =
                candidate->original == reinterpret_cast<Function>(original);
            const bool signature_matches = candidate->signature_id == signature_id;
            const bool patches_installed = PatchesStillInstalled(*candidate);
            ReleaseSRWLockShared(&candidate->lock);

            if (active && installed && original_matches &&
                signature_matches && patches_installed) {
                matching = candidate.get();
                break;
            }
            if (installed) {
                unrestored_conflict = true;
                break;
            }
        }

        if (matching) {
            const bool added = AddSubscriber(*matching, hook_id, hook_token,
                callback_id, callback_token, policy, context, callback);
            ReleaseSRWLockExclusive(&states_lock_);
            FreeLibrary(pinned_import);
            FreeLibrary(pinned_target);
            if (!added && failure_reason)
                *failure_reason = "matching IAT hook is active but has no free subscriber slot or the registration is duplicated";
            return added;
        }

        if (unrestored_conflict) {
            ReleaseSRWLockExclusive(&states_lock_);
            FreeLibrary(pinned_import);
            FreeLibrary(pinned_target);
            if (failure_reason)
                *failure_reason = "an earlier hook on this import could not be fully restored; refusing to stack another thunk";
            return false;
        }

        if (states_.size() >= kMaxRetainedStates) {
            ReleaseSRWLockExclusive(&states_lock_);
            FreeLibrary(pinned_import);
            FreeLibrary(pinned_target);
            if (failure_reason) *failure_reason = "remote hook state retention limit reached";
            return false;
        }

        std::unique_ptr<State> state(new (std::nothrow) State());
        if (!state) {
            ReleaseSRWLockExclusive(&states_lock_);
            FreeLibrary(pinned_import);
            FreeLibrary(pinned_target);
            if (failure_reason) *failure_reason = "could not allocate remote hook state";
            return false;
        }

        state->target_module = pinned_target;
        state->import_module = pinned_import;
        pinned_target = nullptr;
        pinned_import = nullptr;
        try {
            state->import_name = import_module;
            state->symbol = symbol;
        } catch (...) {
            ReleaseSRWLockExclusive(&states_lock_);
            if (failure_reason) *failure_reason = "could not allocate remote hook identity";
            return false;
        }
        state->original = reinterpret_cast<Function>(original);
        state->signature_id = signature_id;
        state->thunk = CreateThunk(state.get());
        if (!state->thunk ||
            !AddSubscriber(*state, hook_id, hook_token, callback_id,
                callback_token, policy, context, callback)) {
            ReleaseSRWLockExclusive(&states_lock_);
            if (failure_reason) *failure_reason = "could not create the shared hook thunk or first subscriber";
            return false;
        }

        State* raw_state = state.get();
        try {
            states_.reserve(states_.size() + 1);
            states_.push_back(std::move(state));
        } catch (...) {
            ReleaseSRWLockExclusive(&states_lock_);
            if (failure_reason) *failure_reason = "could not retain remote hook state";
            return false;
        }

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
            const bool restored = RestorePatches(*raw_state);
            AcquireSRWLockExclusive(&raw_state->lock);
            raw_state->active = false;
            raw_state->installed = !restored;
            for (Subscriber& subscriber : raw_state->subscribers)
                subscriber.active = false;
            ReleaseSRWLockExclusive(&raw_state->lock);
            ReleaseSRWLockExclusive(&states_lock_);
            if (failure_reason) {
                *failure_reason = !applied
                    ? (raw_state->patches.empty()
                        ? "IAT import scan/patch failed before a slot was recorded"
                        : (restored ? "IAT slot patching failed"
                                    : "IAT slot patching failed and rollback was incomplete"))
                    : (restored
                        ? "patched IAT slot did not contain the expected original function"
                        : "IAT original mismatch and rollback was incomplete");
            }
            return false;
        }

        AcquireSRWLockExclusive(&raw_state->lock);
        raw_state->installed = true;
        ReleaseSRWLockExclusive(&raw_state->lock);
        ReleaseSRWLockExclusive(&states_lock_);
        return true;
    }

    bool Remove(uint32_t hook_id, uint64_t hook_token, void* context) {
        if (hook_id == 0 || hook_token == 0 || !context) return false;
        State* state = nullptr;
        Subscriber* subscriber = nullptr;

        // Find and mark the subscriber in one state-lock transaction. This
        // prevents concurrent Remove calls from racing a reused subscriber slot.
        AcquireSRWLockShared(&states_lock_);
        for (const auto& candidate : states_) {
            if (!candidate) continue;
            AcquireSRWLockExclusive(&candidate->lock);
            for (Subscriber& item : candidate->subscribers) {
                if (!item.occupied || item.context != context ||
                    item.hook_id != hook_id || item.hook_token != hook_token)
                    continue;
                if (item.removing || ActiveDispatchState() == candidate.get()) {
                    ReleaseSRWLockExclusive(&candidate->lock);
                    ReleaseSRWLockShared(&states_lock_);
                    return false;
                }
                item.active = false;
                item.removing = true;
                candidate->active = HasActiveSubscribersLocked(*candidate);
                state = candidate.get();
                subscriber = &item;
                break;
            }
            ReleaseSRWLockExclusive(&candidate->lock);
            if (state) break;
        }
        ReleaseSRWLockShared(&states_lock_);
        if (!state || !subscriber) return false;

        if (!subscriber->idle_event ||
            WaitForSingleObject(subscriber->idle_event, 30000) != WAIT_OBJECT_0) {
            AcquireSRWLockExclusive(&state->lock);
            if (subscriber->occupied && subscriber->context == context &&
                subscriber->hook_id == hook_id && subscriber->hook_token == hook_token)
                subscriber->removing = false;
            ReleaseSRWLockExclusive(&state->lock);
            return false;
        }

        AcquireSRWLockExclusive(&state->lock);
        if (!subscriber->occupied || !subscriber->removing ||
            subscriber->context != context || subscriber->hook_id != hook_id ||
            subscriber->hook_token != hook_token ||
            InterlockedCompareExchange(&subscriber->active_calls, 0, 0) != 0) {
            ReleaseSRWLockExclusive(&state->lock);
            return false;
        }
        ClearSubscriber(*subscriber);
        state->active = HasActiveSubscribersLocked(*state);
        const bool remove_group = !state->active && state->installed;
        ReleaseSRWLockExclusive(&state->lock);

        if (remove_group) {
            if (!RestorePatches(*state))
                return false;
            AcquireSRWLockExclusive(&states_lock_);
            AcquireSRWLockExclusive(&state->lock);
            state->installed = false;
            ReleaseSRWLockExclusive(&state->lock);
            ReleaseSRWLockExclusive(&states_lock_);
        }
        return true;
    }

    bool RemoveAll(void* context) {
        if (!context) return false;
        std::vector<std::pair<uint32_t, uint64_t>> pending;
        AcquireSRWLockShared(&states_lock_);
        try {
            for (const auto& state : states_) {
                if (!state) continue;
                AcquireSRWLockShared(&state->lock);
                for (const Subscriber& subscriber : state->subscribers) {
                    if (subscriber.occupied && subscriber.context == context)
                        pending.emplace_back(subscriber.hook_id, subscriber.hook_token);
                }
                ReleaseSRWLockShared(&state->lock);
            }
        } catch (...) {
            ReleaseSRWLockShared(&states_lock_);
            return false;
        }
        ReleaseSRWLockShared(&states_lock_);

        bool success = true;
        for (const auto& item : pending) {
            if (!Remove(item.first, item.second, context))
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
            for (const Subscriber& subscriber : state->subscribers)
                if (subscriber.occupied && subscriber.active) ++count;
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
            for (const Subscriber& subscriber : state->subscribers) {
                if (subscriber.occupied && subscriber.active &&
                    subscriber.context == context &&
                    subscriber.callback_id == callback_id &&
                    subscriber.callback_token == callback_token) {
                    found = true;
                    break;
                }
            }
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
    using FunctionOne = DWORD (WINAPI *)(DWORD);
    using FunctionPointerUInt32 = DWORD (WINAPI *)(std::uintptr_t, DWORD);

    static constexpr std::size_t kMaxRetainedStates = 256;
    static constexpr std::size_t kMaxSubscribersPerHook = 32;

    struct Subscriber {
        uint32_t hook_id = 0;
        uint64_t hook_token = 0;
        uint32_t callback_id = 0;
        uint64_t callback_token = 0;
        uint16_t policy = 0;
        void* context = nullptr;
        Callback callback = nullptr;
        HANDLE idle_event = nullptr;
        volatile LONG active_calls = 0;
        bool occupied = false;
        bool active = false;
        bool removing = false;
    };

    struct State {
        SRWLOCK lock = SRWLOCK_INIT;
        HMODULE target_module = nullptr;
        HMODULE import_module = nullptr;
        std::string import_name;
        std::string symbol;
        Function original = nullptr;
        uint32_t signature_id = vcsml_bridge::rpc::HookSignatureInvalid;
        void* thunk = nullptr;
        HANDLE idle_event = nullptr;
        std::vector<vcsml_iat::Patch> patches;
        bool active = false;
        bool installed = false;
        Subscriber subscribers[kMaxSubscribersPerHook]{};

        ~State() {
            if (idle_event) CloseHandle(idle_event);
            for (Subscriber& subscriber : subscribers) {
                if (subscriber.idle_event) CloseHandle(subscriber.idle_event);
            }
            if (thunk) VirtualFree(thunk, 0, MEM_RELEASE);
            if (import_module) FreeLibrary(import_module);
            if (target_module) FreeLibrary(target_module);
        }
    };

    struct DispatchSubscriber {
        Subscriber* subscriber = nullptr;
        Callback callback = nullptr;
        void* context = nullptr;
        uint32_t callback_id = 0;
        uint64_t callback_token = 0;
        uint16_t policy = 0;
    };

    static bool HasActiveSubscribersLocked(const State& state) {
        for (const Subscriber& subscriber : state.subscribers)
            if (subscriber.occupied && subscriber.active)
                return true;
        return false;
    }

    static bool PatchesStillInstalled(const State& state) {
        if (state.patches.empty()) return false;
        for (const vcsml_iat::Patch& patch : state.patches) {
            if (!patch.slot || *patch.slot != patch.replacement)
                return false;
        }
        return true;
    }

    static void ClearSubscriber(Subscriber& subscriber) {
        subscriber.hook_id = 0;
        subscriber.hook_token = 0;
        subscriber.callback_id = 0;
        subscriber.callback_token = 0;
        subscriber.policy = 0;
        subscriber.context = nullptr;
        subscriber.callback = nullptr;
        subscriber.occupied = false;
        subscriber.active = false;
        subscriber.removing = false;
        InterlockedExchange(&subscriber.active_calls, 0);
        if (subscriber.idle_event) SetEvent(subscriber.idle_event);
    }

    static bool AddSubscriber(
        State& state, uint32_t hook_id, uint64_t hook_token,
        uint32_t callback_id, uint64_t callback_token, uint16_t policy,
        void* context, Callback callback) {
        AcquireSRWLockExclusive(&state.lock);
        for (const Subscriber& existing : state.subscribers) {
            if (existing.occupied && existing.context == context &&
                existing.hook_id == hook_id && existing.hook_token == hook_token) {
                ReleaseSRWLockExclusive(&state.lock);
                return false;
            }
        }

        for (Subscriber& subscriber : state.subscribers) {
            if (subscriber.occupied) continue;
            if (!subscriber.idle_event) {
                subscriber.idle_event = CreateEventW(nullptr, TRUE, TRUE, nullptr);
                if (!subscriber.idle_event) {
                    ReleaseSRWLockExclusive(&state.lock);
                    return false;
                }
            }
            subscriber.hook_id = hook_id;
            subscriber.hook_token = hook_token;
            subscriber.callback_id = callback_id;
            subscriber.callback_token = callback_token;
            subscriber.policy = policy;
            subscriber.context = context;
            subscriber.callback = callback;
            InterlockedExchange(&subscriber.active_calls, 0);
            SetEvent(subscriber.idle_event);
            subscriber.occupied = true;
            subscriber.active = true;
            state.active = true;
            ReleaseSRWLockExclusive(&state.lock);
            return true;
        }
        ReleaseSRWLockExclusive(&state.lock);
        return false;
    }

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
        unsigned char code[28]{};
        std::size_t code_size = 0;
        const std::uintptr_t state_address =
            reinterpret_cast<std::uintptr_t>(state);
        std::uintptr_t dispatch_address = 0;

        if (state->signature_id ==
                vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs) {
            unsigned char no_arguments[24] = {
                0x48, 0xB9, // mov rcx, imm64 (the private State* argument)
                0, 0, 0, 0, 0, 0, 0, 0,
                0xFF, 0x25, 0, 0, 0, 0 // jmp qword ptr [rip+0]
            };
            dispatch_address = reinterpret_cast<std::uintptr_t>(&Dispatch);
            std::memcpy(no_arguments + 2, &state_address, sizeof(state_address));
            std::memcpy(no_arguments + 16, &dispatch_address,
                sizeof(dispatch_address));
            std::memcpy(code, no_arguments, sizeof(no_arguments));
            code_size = sizeof(no_arguments);
        } else if (state->signature_id ==
                vcsml_bridge::rpc::HookSignatureWin64UInt32OneUInt32Arg) {
            // Preserve the original RCX argument in RDX, pass State in RCX,
            // then tail-jump to the matching typed dispatcher.
            unsigned char one_argument[25] = {
                0x48, 0x89, 0xCA,             // mov rdx, rcx
                0x48, 0xB9,                   // mov rcx, imm64
                0, 0, 0, 0, 0, 0, 0, 0,
                0x48, 0xB8,                   // mov rax, imm64
                0, 0, 0, 0, 0, 0, 0, 0,
                0xFF, 0xE0                    // jmp rax
            };
            dispatch_address = reinterpret_cast<std::uintptr_t>(&DispatchOne);
            std::memcpy(one_argument + 5, &state_address, sizeof(state_address));
            std::memcpy(one_argument + 15, &dispatch_address,
                sizeof(dispatch_address));
            std::memcpy(code, one_argument, sizeof(one_argument));
            code_size = sizeof(one_argument);
        } else if (state->signature_id ==
                vcsml_bridge::rpc::HookSignatureWin64PointerUInt32Args) {
            // Preserve the pointer in RDX and the uint32 argument in R8.
            unsigned char pointer_uint32[28] = {
                0x4C, 0x8B, 0xC2,             // mov r8, rdx
                0x48, 0x89, 0xCA,             // mov rdx, rcx
                0x48, 0xB9,                   // mov rcx, imm64
                0, 0, 0, 0, 0, 0, 0, 0,
                0x48, 0xB8,                   // mov rax, imm64
                0, 0, 0, 0, 0, 0, 0, 0,
                0xFF, 0xE0                    // jmp rax
            };
            dispatch_address =
                reinterpret_cast<std::uintptr_t>(&DispatchPointerUInt32);
            std::memcpy(pointer_uint32 + 8, &state_address,
                sizeof(state_address));
            std::memcpy(pointer_uint32 + 18, &dispatch_address,
                sizeof(dispatch_address));
            std::memcpy(code, pointer_uint32, sizeof(pointer_uint32));
            code_size = sizeof(pointer_uint32);
        } else {
            return nullptr;
        }

        void* memory = VirtualAlloc(nullptr, 0x1000,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!memory) return nullptr;
        std::memcpy(memory, code, code_size);
        DWORD old_protection = 0;
        if (!VirtualProtect(memory, 0x1000, PAGE_EXECUTE_READ, &old_protection)) {
            VirtualFree(memory, 0, MEM_RELEASE);
            return nullptr;
        }
        FlushInstructionCache(GetCurrentProcess(), memory, code_size);
        return memory;
    }

    static DWORD WINAPI Dispatch(State* state) {
        if (!state || !state->original) return 0;
        DispatchSubscriber snapshot[kMaxSubscribersPerHook]{};
        std::size_t count = 0;

        AcquireSRWLockExclusive(&state->lock);
        if (state->active) {
            for (Subscriber& subscriber : state->subscribers) {
                if (!subscriber.occupied || !subscriber.active ||
                    !subscriber.context || !subscriber.callback)
                    continue;
                if (InterlockedIncrement(&subscriber.active_calls) == 1)
                    ResetEvent(subscriber.idle_event);
                snapshot[count++] = DispatchSubscriber{
                    &subscriber, subscriber.callback, subscriber.context,
                    subscriber.callback_id, subscriber.callback_token,
                    subscriber.policy};
            }
        }
        ReleaseSRWLockExclusive(&state->lock);

        if (count == 0) return state->original();

        State* previous_dispatch = ActiveDispatchState();
        ActiveDispatchState() = state;
        const HookCallbackEvent before_event{
            state->signature_id, 0, nullptr,
            vcsml_bridge::rpc::HookCallbackPhaseBefore, 0};
        for (std::size_t i = 0; i < count; ++i) {
            const DispatchSubscriber& item = snapshot[i];
            if (item.policy == vcsml_bridge::rpc::HookPolicyBefore)
                InvokeCallback(item.callback, item.context, item.callback_id,
                    item.callback_token, item.policy, before_event);
        }

        const DWORD result = state->original();
        const HookCallbackEvent after_event{
            state->signature_id, 0, nullptr,
            vcsml_bridge::rpc::HookCallbackPhaseAfter, result};
        for (std::size_t i = 0; i < count; ++i) {
            const DispatchSubscriber& item = snapshot[i];
            if (item.policy == vcsml_bridge::rpc::HookPolicyAfter)
                InvokeCallback(item.callback, item.context, item.callback_id,
                    item.callback_token, item.policy, after_event);
        }
        ActiveDispatchState() = previous_dispatch;

        for (std::size_t i = 0; i < count; ++i) {
            Subscriber* subscriber = snapshot[i].subscriber;
            if (InterlockedDecrement(&subscriber->active_calls) == 0)
                SetEvent(subscriber->idle_event);
        }
        return result;
    }

    static DWORD WINAPI DispatchOne(State* state, DWORD argument) {
        if (!state || !state->original) return 0;
        DispatchSubscriber snapshot[kMaxSubscribersPerHook]{};
        std::size_t count = 0;

        AcquireSRWLockExclusive(&state->lock);
        if (state->active) {
            for (Subscriber& subscriber : state->subscribers) {
                if (!subscriber.occupied || !subscriber.active ||
                    !subscriber.context || !subscriber.callback)
                    continue;
                if (InterlockedIncrement(&subscriber.active_calls) == 1)
                    ResetEvent(subscriber.idle_event);
                snapshot[count++] = DispatchSubscriber{
                    &subscriber, subscriber.callback, subscriber.context,
                    subscriber.callback_id, subscriber.callback_token,
                    subscriber.policy};
            }
        }
        ReleaseSRWLockExclusive(&state->lock);

        const FunctionOne original =
            reinterpret_cast<FunctionOne>(state->original);
        if (count == 0) return original(argument);

        State* previous_dispatch = ActiveDispatchState();
        ActiveDispatchState() = state;
        const HookCallbackArgument arguments[1] = {{
            vcsml_bridge::rpc::ValueUInt32, argument}};
        const HookCallbackEvent before_event{
            state->signature_id, 1, arguments,
            vcsml_bridge::rpc::HookCallbackPhaseBefore, 0};
        for (std::size_t i = 0; i < count; ++i) {
            const DispatchSubscriber& item = snapshot[i];
            if (item.policy == vcsml_bridge::rpc::HookPolicyBefore)
                InvokeCallback(item.callback, item.context, item.callback_id,
                    item.callback_token, item.policy, before_event);
        }

        const DWORD result = original(argument);
        const HookCallbackEvent after_event{
            state->signature_id, 1, arguments,
            vcsml_bridge::rpc::HookCallbackPhaseAfter, result};
        for (std::size_t i = 0; i < count; ++i) {
            const DispatchSubscriber& item = snapshot[i];
            if (item.policy == vcsml_bridge::rpc::HookPolicyAfter)
                InvokeCallback(item.callback, item.context, item.callback_id,
                    item.callback_token, item.policy, after_event);
        }
        ActiveDispatchState() = previous_dispatch;

        for (std::size_t i = 0; i < count; ++i) {
            Subscriber* subscriber = snapshot[i].subscriber;
            if (InterlockedDecrement(&subscriber->active_calls) == 0)
                SetEvent(subscriber->idle_event);
        }
        return result;
    }

    static State*& ActiveDispatchState() {
        static thread_local State* current = nullptr;
        return current;
    }

    static DWORD WINAPI DispatchPointerUInt32(
        State* state, std::uintptr_t pointer_argument, DWORD uint32_argument) {
        if (!state || !state->original) return 0;
        DispatchSubscriber snapshot[kMaxSubscribersPerHook]{};
        std::size_t count = 0;

        AcquireSRWLockExclusive(&state->lock);
        if (state->active) {
            for (Subscriber& subscriber : state->subscribers) {
                if (!subscriber.occupied || !subscriber.active ||
                    !subscriber.context || !subscriber.callback)
                    continue;
                if (InterlockedIncrement(&subscriber.active_calls) == 1)
                    ResetEvent(subscriber.idle_event);
                snapshot[count++] = DispatchSubscriber{
                    &subscriber, subscriber.callback, subscriber.context,
                    subscriber.callback_id, subscriber.callback_token,
                    subscriber.policy};
            }
        }
        ReleaseSRWLockExclusive(&state->lock);

        const FunctionPointerUInt32 original =
            reinterpret_cast<FunctionPointerUInt32>(state->original);
        if (count == 0) return original(pointer_argument, uint32_argument);

        State* previous_dispatch = ActiveDispatchState();
        ActiveDispatchState() = state;
        const HookCallbackArgument arguments[2] = {
            {vcsml_bridge::rpc::ValueUInt64,
                static_cast<uint64_t>(pointer_argument)},
            {vcsml_bridge::rpc::ValueUInt32, uint32_argument}};
        const HookCallbackEvent before_event{
            state->signature_id, 2, arguments,
            vcsml_bridge::rpc::HookCallbackPhaseBefore, 0};
        for (std::size_t i = 0; i < count; ++i) {
            const DispatchSubscriber& item = snapshot[i];
            if (item.policy == vcsml_bridge::rpc::HookPolicyBefore)
                InvokeCallback(item.callback, item.context, item.callback_id,
                    item.callback_token, item.policy, before_event);
        }

        const DWORD result = original(pointer_argument, uint32_argument);
        const HookCallbackEvent after_event{
            state->signature_id, 2, arguments,
            vcsml_bridge::rpc::HookCallbackPhaseAfter, result};
        for (std::size_t i = 0; i < count; ++i) {
            const DispatchSubscriber& item = snapshot[i];
            if (item.policy == vcsml_bridge::rpc::HookPolicyAfter)
                InvokeCallback(item.callback, item.context, item.callback_id,
                    item.callback_token, item.policy, after_event);
        }
        ActiveDispatchState() = previous_dispatch;

        for (std::size_t i = 0; i < count; ++i) {
            Subscriber* subscriber = snapshot[i].subscriber;
            if (InterlockedDecrement(&subscriber->active_calls) == 0)
                SetEvent(subscriber->idle_event);
        }
        return result;
    }

    static void InvokeCallback(
        Callback callback, void* context, uint32_t callback_id,
        uint64_t callback_token, uint16_t policy,
        const HookCallbackEvent& event) {
        if (!callback) return;
        try {
            callback(context, callback_id, callback_token, policy, &event);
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
