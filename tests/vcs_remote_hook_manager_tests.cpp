#include <Windows.h>
#include <cstdint>
#include <cstdio>

#include <modloader/vcs_x64/remote_hook_manager.hpp>

namespace {

int failures = 0;

void Require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

struct HookProbe {
    volatile LONG before_calls = 0;
    volatile LONG after_calls = 0;
    volatile LONG callback_failures = 0;
    volatile LONG block_callback = 0;
    volatile LONG last_result = 0;
    HANDLE entered_event = nullptr;
    HANDLE release_event = nullptr;
};

void __cdecl OnHook(
    void* context, uint32_t callback_id, uint64_t callback_token,
    uint16_t policy, uint32_t phase, uint32_t original_result) {
    auto* probe = static_cast<HookProbe*>(context);
    if (!probe || callback_id != 77 || callback_token != 201)
        return;

    if (InterlockedCompareExchange(&probe->block_callback, 0, 0) != 0) {
        if (probe->entered_event) SetEvent(probe->entered_event);
        if (probe->release_event)
            WaitForSingleObject(probe->release_event, 10000);
    }

    if (policy == vcsml_bridge::rpc::HookPolicyBefore &&
        phase == vcsml_bridge::rpc::HookCallbackPhaseBefore &&
        original_result == 0) {
        InterlockedIncrement(&probe->before_calls);
        return;
    }
    if (policy == vcsml_bridge::rpc::HookPolicyAfter &&
        phase == vcsml_bridge::rpc::HookCallbackPhaseAfter) {
        InterlockedExchange(&probe->last_result,
            static_cast<LONG>(original_result));
        InterlockedIncrement(&probe->after_calls);
        return;
    }
    InterlockedIncrement(&probe->callback_failures);
}

__declspec(noinline) DWORD CallImportedGetTickCount() {
    return ::GetTickCount();
}

struct CallArguments {
    DWORD result = 0;
};

DWORD WINAPI CallThread(void* parameter) {
    auto* arguments = static_cast<CallArguments*>(parameter);
    arguments->result = CallImportedGetTickCount();
    return 0;
}

struct RemoveArguments {
    modloader::vcs_x64::RemoteHookManager* manager = nullptr;
    HookProbe* probe = nullptr;
    HANDLE done_event = nullptr;
    volatile LONG result = 0;
};

DWORD WINAPI RemoveThread(void* parameter) {
    auto* arguments = static_cast<RemoveArguments*>(parameter);
    const bool removed = arguments->manager->Remove(
        3, 203, arguments->probe);
    InterlockedExchange(&arguments->result, removed ? 1 : 0);
    SetEvent(arguments->done_event);
    return 0;
}

} // namespace

int main() {
    using modloader::vcs_x64::RemoteHookManager;
    using namespace vcsml_bridge::rpc;

    RemoteHookManager manager;
    HookProbe probe{};
    probe.entered_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    probe.release_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Require(probe.entered_event != nullptr && probe.release_event != nullptr,
        "Could not create callback lifetime test events.");
    if (!probe.entered_event || !probe.release_event) return 1;

    HMODULE executable = GetModuleHandleA(nullptr);
    Require(executable != nullptr, "Could not resolve the test executable module.");

    const bool before_installed = manager.Install(
        executable, "KERNEL32.dll", "GetTickCount",
        1, 201, 77, 201, HookPolicyBefore, &probe, &OnHook);
    Require(before_installed, "Could not install the Win64 IAT Before hook.");
    if (before_installed) {
        const DWORD before_result = CallImportedGetTickCount();
        Require(before_result != 0 || GetTickCount() == 0,
            "The original GetTickCount call did not return.");
        Require(InterlockedCompareExchange(&probe.before_calls, 0, 0) == 1,
            "The Before callback was not delivered exactly once.");
        Require(InterlockedCompareExchange(&probe.after_calls, 0, 0) == 0,
            "The Before policy unexpectedly delivered an After callback.");
        Require(!manager.Install(executable, "KERNEL32.dll", "GetTickCount",
            2, 202, 77, 201, HookPolicyBefore, &probe, &OnHook),
            "A duplicate active IAT hook was accepted.");
        Require(manager.Remove(1, 201, &probe),
            "Could not remove the Win64 IAT Before hook.");
        const LONG before_after_remove =
            InterlockedCompareExchange(&probe.before_calls, 0, 0);
        CallImportedGetTickCount();
        Require(InterlockedCompareExchange(&probe.before_calls, 0, 0) ==
                before_after_remove,
            "The removed Before hook still received notifications.");
    }

    const bool after_installed = manager.Install(
        executable, "KERNEL32.dll", "GetTickCount",
        2, 202, 77, 201, HookPolicyAfter, &probe, &OnHook);
    Require(after_installed, "Could not install the Win64 IAT After hook.");
    if (after_installed) {
        const DWORD result = CallImportedGetTickCount();
        Require(InterlockedCompareExchange(&probe.after_calls, 0, 0) == 1,
            "The After callback was not delivered exactly once.");
        Require(static_cast<DWORD>(
            InterlockedCompareExchange(&probe.last_result, 0, 0)) == result,
            "The After callback did not receive the original return value.");
        Require(manager.Remove(2, 202, &probe),
            "Could not remove the Win64 IAT After hook.");
    }

    InterlockedExchange(&probe.block_callback, 1);
    ResetEvent(probe.entered_event);
    ResetEvent(probe.release_event);
    const bool lifetime_installed = manager.Install(
        executable, "KERNEL32.dll", "GetTickCount",
        3, 203, 77, 201, HookPolicyAfter, &probe, &OnHook);
    Require(lifetime_installed, "Could not install the in-flight lifetime hook.");
    if (lifetime_installed) {
        CallArguments call_arguments{};
        HANDLE call_thread = CreateThread(nullptr, 0,
            CallThread, &call_arguments, 0, nullptr);
        Require(call_thread != nullptr, "Could not create the hook invocation thread.");
        if (call_thread) {
            Require(WaitForSingleObject(probe.entered_event, 5000) == WAIT_OBJECT_0,
                "The callback did not enter the in-flight test.");
            RemoveArguments remove_arguments{};
            remove_arguments.manager = &manager;
            remove_arguments.probe = &probe;
            remove_arguments.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            HANDLE remove_thread = CreateThread(nullptr, 0,
                RemoveThread, &remove_arguments, 0, nullptr);
            Require(remove_thread != nullptr, "Could not create the hook removal thread.");
            if (remove_thread) {
                Sleep(50);
                Require(WaitForSingleObject(remove_arguments.done_event, 0) == WAIT_TIMEOUT,
                    "Hook removal returned before the active callback drained.");
                SetEvent(probe.release_event);
                Require(WaitForSingleObject(call_thread, 5000) == WAIT_OBJECT_0,
                    "The hook invocation thread did not finish.");
                Require(WaitForSingleObject(remove_thread, 5000) == WAIT_OBJECT_0,
                    "The hook removal thread did not finish.");
                Require(InterlockedCompareExchange(&remove_arguments.result, 0, 0) == 1,
                    "Hook removal failed after the callback drained.");
                CloseHandle(remove_thread);
            } else {
                SetEvent(probe.release_event);
                WaitForSingleObject(call_thread, 5000);
            }
            if (remove_arguments.done_event) CloseHandle(remove_arguments.done_event);
            CloseHandle(call_thread);
        } else {
            SetEvent(probe.release_event);
            Require(manager.Remove(3, 203, &probe),
                "Could not remove the lifetime hook after thread creation failed.");
        }
    }

    Require(InterlockedCompareExchange(&probe.callback_failures, 0, 0) == 0,
        "A hook callback received an invalid phase or descriptor.");
    Require(manager.ActiveCount() == 0,
        "The remote hook manager retained an active hook after cleanup.");

    CloseHandle(probe.entered_event);
    CloseHandle(probe.release_event);

    if (failures != 0) {
        std::fprintf(stderr, "%d remote hook manager test(s) failed.\n", failures);
        return 1;
    }
    std::puts("VCS remote hook manager tests passed.");
    return 0;
}
