#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <modloader/vcs_bridge/iat_patch.hpp>
#if defined(_WIN64)
#include <modloader/vcs_x64/remote_hook_manager.hpp>
#endif
#include <iostream>
#include <cstring>
#include <stdexcept>

namespace {
HANDLE WINAPI TestCreateFileA(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                              DWORD, DWORD, HANDLE) {
    return INVALID_HANDLE_VALUE;
}
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}


void TestPatchRecordReservation() {
    std::vector<vcsml_iat::Patch> patches;
    Require(vcsml_iat::ReservePatchRecord(patches),
        "Could not reserve the first IAT patch record.");
    Require(patches.capacity() >= 1 && patches.empty(),
        "IAT patch record reservation changed entries or failed to reserve capacity.");
    patches.push_back(vcsml_iat::Patch{});
    const std::size_t old_capacity = patches.capacity();
    Require(vcsml_iat::ReservePatchRecord(patches),
        "Could not reserve capacity for a subsequent IAT patch record.");
    Require(patches.capacity() >= 2 && patches.size() == 1 &&
            patches.capacity() >= old_capacity,
        "Subsequent IAT patch reservation corrupted existing records.");
}

#if defined(_WIN64)
struct RemoteHookCapture {
    LONG before_calls = 0;
    LONG after_calls = 0;
    DWORD last_result = 0;
    uint64_t last_arguments[4]{};
    uint16_t last_argument_types[4]{};
    uint32_t last_signature_id = vcsml_bridge::rpc::HookSignatureInvalid;
    uint16_t last_argument_count = 0;
    modloader::vcs_x64::RemoteHookManager* manager = nullptr;
    uint32_t hook_id = 0;
    uint64_t hook_token = 0;
    bool attempt_self_remove = false;
    bool self_remove_succeeded = true;
    HANDLE callback_entered = nullptr;
    HANDLE callback_release = nullptr;
};

void __cdecl CaptureRemoteHook(
    void* context, uint32_t hook_id, uint64_t hook_token,
    uint16_t, const modloader::vcs_x64::HookCallbackEvent* event) {
    auto* capture = static_cast<RemoteHookCapture*>(context);
    if (!capture || !event) return;
    capture->last_signature_id = event->signature_id;
    capture->last_argument_count = event->argument_count;
    if (event->arguments) {
        const uint16_t count = event->argument_count < 4
            ? event->argument_count : 4;
        for (uint16_t i = 0; i < count; ++i) {
            capture->last_argument_types[i] = event->arguments[i].value_type;
            capture->last_arguments[i] = event->arguments[i].value;
        }
    }
    if (event->phase == vcsml_bridge::rpc::HookCallbackPhaseBefore)
        InterlockedIncrement(&capture->before_calls);
    else if (event->phase == vcsml_bridge::rpc::HookCallbackPhaseAfter) {
        capture->last_result = event->original_result;
        InterlockedIncrement(&capture->after_calls);
    }
    if (capture->attempt_self_remove && capture->manager) {
        capture->attempt_self_remove = false;
        capture->self_remove_succeeded =
            capture->manager->Remove(hook_id, hook_token, capture);
    }
    if (capture->callback_entered && capture->callback_release) {
        SetEvent(capture->callback_entered);
        WaitForSingleObject(capture->callback_release, 5000);
    }
}

DWORD WINAPI ExternalGetTickCountStub() {
    return 0x13572468u;
}

DWORD WINAPI InvokeImportedGetTickCount(LPVOID) {
    return GetTickCount();
}

struct RemoteHookRemoveAttempt {
    modloader::vcs_x64::RemoteHookManager* manager = nullptr;
    RemoteHookCapture* capture = nullptr;
    volatile LONG result = -1;
};

DWORD WINAPI RemoveRemoteHookThread(LPVOID parameter) {
    auto* attempt = static_cast<RemoteHookRemoveAttempt*>(parameter);
    const bool removed = attempt->manager->Remove(31, 505, attempt->capture);
    InterlockedExchange(&attempt->result, removed ? 1 : 0);
    return 0;
}

void TestRemoteGetTickCountHook() {
    HMODULE target = GetModuleHandleW(nullptr);
    Require(target != nullptr, "Could not resolve the remote hook test executable.");
    modloader::vcs_x64::RemoteHookManager manager;

    RemoteHookCapture before{};
    before.manager = &manager;
    before.attempt_self_remove = true;
    Require(manager.Install(target, "kernel32.dll", "GetTickCount",
            11, 101, 12, 202, vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::HookPolicyBefore,
            &before, &CaptureRemoteHook),
        "Could not install the GetTickCount before-hook.");

    std::vector<vcsml_iat::Patch> external_patches;
    const bool external_applied = vcsml_iat::Apply(target, "KERNEL32.dll",
        "GetTickCount", reinterpret_cast<ULONG_PTR>(&ExternalGetTickCountStub),
        external_patches);
    if (!external_applied || external_patches.empty()) {
        vcsml_iat::Restore(external_patches);
        Require(false, "Could not install a synthetic external IAT hook for conflict testing.");
    }
    const std::vector<vcsml_iat::Patch> external_patch_snapshot = external_patches;
    RemoteHookCapture external_conflict{};
    Require(!manager.Install(target, "KERNEL32.dll", "GetTickCount",
            13, 103, 14, 204, vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::HookPolicyBefore,
            &external_conflict, &CaptureRemoteHook),
        "Remote hook manager accepted a subscriber after an external hook replaced its IAT slot.");
    vcsml_iat::Restore(external_patches);
    for (const vcsml_iat::Patch& patch : external_patch_snapshot) {
        if (!patch.slot || *patch.slot != patch.original)
            ExitProcess(1);
    }

    RemoteHookCapture duplicate{};
    Require(manager.Install(target, "KERNEL32.dll", "GetTickCount",
            13, 103, 14, 204, vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::HookPolicyBefore,
            &duplicate, &CaptureRemoteHook),
        "A second plugin could not subscribe to the same IAT import.");
    Require(manager.ActiveCount() == 2,
        "The shared IAT hook did not retain both active subscribers.");

    (void)GetTickCount();
    Require(before.before_calls == 1 && before.after_calls == 0 &&
            duplicate.before_calls == 1 && duplicate.after_calls == 0,
        "The shared IAT thunk did not notify both before-hook subscribers.");
    Require(!before.self_remove_succeeded,
        "A hook must not synchronously unregister itself from its callback.");
    Require(manager.Remove(11, 101, &before),
        "Could not remove the first GetTickCount before-hook subscriber.");
    const LONG before_removed = before.before_calls;
    const LONG duplicate_before_removed = duplicate.before_calls;
    (void)GetTickCount();
    Require(before.before_calls == before_removed &&
            duplicate.before_calls == duplicate_before_removed + 1,
        "Removing one subscriber disrupted or retained the wrong hook callback.");
    Require(manager.Remove(13, 103, &duplicate),
        "Could not remove the second GetTickCount before-hook subscriber.");
    const LONG duplicate_removed = duplicate.before_calls;
    (void)GetTickCount();
    Require(duplicate.before_calls == duplicate_removed,
        "The shared IAT hook remained active after its final subscriber was removed.");

    RemoteHookCapture after{};
    after.manager = &manager;
    Require(manager.Install(target, "kernel32.dll", "GetTickCount",
            21, 303, 22, 404, vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::HookPolicyAfter,
            &after, &CaptureRemoteHook),
        "Could not install the GetTickCount after-hook.");
    const DWORD returned = GetTickCount();
    Require(after.after_calls == 1 && after.before_calls == 0,
        "After-hook callback was not invoked exactly once.");
    Require(after.last_result == returned,
        "After-hook callback did not receive the original API result.");
    Require(after.last_signature_id ==
            vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs &&
            after.last_argument_count == 0,
        "No-argument hook callback reported an incorrect signature.");
    Require(manager.HasCallback(&after, 22, 404),
        "An active remote hook did not retain its callback registration.");

    RemoteHookCapture one_argument{};
    Require(manager.Install(target, "kernel32.dll", "GetProcessVersion",
            41, 707, 42, 808,
            vcsml_bridge::rpc::HookSignatureWin64UInt32OneUInt32Arg,
            vcsml_bridge::rpc::HookPolicyAfter,
            &one_argument, &CaptureRemoteHook),
        "Could not install the one-argument GetProcessVersion hook.");
    const DWORD process_id = GetCurrentProcessId();
    const DWORD process_version = GetProcessVersion(process_id);
    Require(one_argument.after_calls == 1 && one_argument.before_calls == 0,
        "One-argument hook callback was not invoked exactly once.");
    Require(one_argument.last_signature_id ==
            vcsml_bridge::rpc::HookSignatureWin64UInt32OneUInt32Arg &&
            one_argument.last_argument_count == 1 &&
            one_argument.last_argument_types[0] == vcsml_bridge::rpc::ValueUInt32 &&
            one_argument.last_arguments[0] == process_id,
        "One-argument hook callback did not preserve the original uint32 argument.");
    Require(one_argument.last_result == process_version,
        "One-argument after-hook did not preserve the original uint32 result.");
    Require(manager.Remove(41, 707, &one_argument),
        "Could not remove the one-argument GetProcessVersion hook.");

    RemoteHookCapture pointer_and_size{};
    Require(manager.Install(target, "kernel32.dll", "GetConsoleTitleA",
            51, 909, 52, 1010,
            vcsml_bridge::rpc::HookSignatureWin64PointerUInt32Args,
            vcsml_bridge::rpc::HookPolicyAfter,
            &pointer_and_size, &CaptureRemoteHook),
        "Could not install the pointer-plus-uint32 GetConsoleTitleA hook.");
    char console_title[128]{};
    const DWORD console_title_length =
        GetConsoleTitleA(console_title, static_cast<DWORD>(sizeof(console_title)));
    Require(pointer_and_size.after_calls == 1 &&
            pointer_and_size.before_calls == 0,
        "Pointer-plus-uint32 hook callback was not invoked exactly once.");
    Require(pointer_and_size.last_signature_id ==
            vcsml_bridge::rpc::HookSignatureWin64PointerUInt32Args &&
            pointer_and_size.last_argument_count == 2 &&
            pointer_and_size.last_argument_types[0] == vcsml_bridge::rpc::ValueUInt64 &&
            pointer_and_size.last_arguments[0] ==
                reinterpret_cast<uint64_t>(console_title) &&
            pointer_and_size.last_argument_types[1] == vcsml_bridge::rpc::ValueUInt32 &&
            pointer_and_size.last_arguments[1] == sizeof(console_title),
        "Pointer-plus-uint32 hook callback did not preserve typed arguments.");
    Require(pointer_and_size.last_result == console_title_length,
        "Pointer-plus-uint32 after-hook did not preserve the original result.");
    Require(manager.Remove(51, 909, &pointer_and_size),
        "Could not remove the pointer-plus-uint32 GetConsoleTitleA hook.");

    Require(manager.RemoveAll(&after),
        "RemoveAll did not drain the worker's remote hooks.");
    Require(manager.ActiveCount() == 0 && manager.HasRetainedStates() &&
            !manager.HasCallback(&after, 22, 404),
        "RemoveAll did not deactivate hooks while retaining retired thunks.");
    const LONG after_removed = after.after_calls;
    (void)GetTickCount();
    Require(after.after_calls == after_removed,
        "An after-hook callback ran after RemoveAll restored the IAT.");

    RemoteHookCapture concurrent{};
    concurrent.callback_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    concurrent.callback_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Require(concurrent.callback_entered && concurrent.callback_release,
        "Could not create concurrent hook-removal test events.");
    Require(manager.Install(target, "kernel32.dll", "GetTickCount",
            31, 505, 32, 606, vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::HookPolicyAfter,
            &concurrent, &CaptureRemoteHook),
        "Could not install the concurrent hook-removal fixture.");

    HANDLE call_thread = CreateThread(nullptr, 0,
        &InvokeImportedGetTickCount, nullptr, 0, nullptr);
    if (!call_thread) ExitProcess(1);
    if (WaitForSingleObject(concurrent.callback_entered, 5000) != WAIT_OBJECT_0) {
        SetEvent(concurrent.callback_release);
        WaitForSingleObject(call_thread, 5000);
        manager.Remove(31, 505, &concurrent);
        CloseHandle(call_thread);
        CloseHandle(concurrent.callback_entered);
        CloseHandle(concurrent.callback_release);
        Require(false, "Concurrent hook-removal callback did not enter.");
    }

    RemoteHookRemoveAttempt first_remove{&manager, &concurrent, -1};
    RemoteHookRemoveAttempt second_remove{&manager, &concurrent, -1};
    HANDLE first_remove_thread = CreateThread(nullptr, 0,
        &RemoveRemoteHookThread, &first_remove, 0, nullptr);
    if (!first_remove_thread) ExitProcess(1);
    Sleep(50);
    HANDLE second_remove_thread = CreateThread(nullptr, 0,
        &RemoveRemoteHookThread, &second_remove, 0, nullptr);
    if (!second_remove_thread) ExitProcess(1);

    SetEvent(concurrent.callback_release);
    HANDLE concurrent_threads[] = {
        call_thread, first_remove_thread, second_remove_thread};
    if (WaitForMultipleObjects(3, concurrent_threads, TRUE, 5000) != WAIT_OBJECT_0)
        ExitProcess(1);

    const LONG first_result =
        InterlockedCompareExchange(&first_remove.result, 0, 0);
    const LONG second_result =
        InterlockedCompareExchange(&second_remove.result, 0, 0);
    CloseHandle(call_thread);
    CloseHandle(first_remove_thread);
    CloseHandle(second_remove_thread);
    CloseHandle(concurrent.callback_entered);
    CloseHandle(concurrent.callback_release);

    Require((first_result == 1) != (second_result == 1),
        "Concurrent Remove calls did not produce exactly one successful unregister.");
    Require(manager.ActiveCount() == 0,
        "Concurrent hook removal left an active remote subscriber.");
    const LONG concurrent_removed = concurrent.after_calls;
    (void)GetTickCount();
    Require(concurrent.after_calls == concurrent_removed,
        "A callback ran after concurrent removal completed.");
}
#endif

void TestModuleScopedRestore() {
    auto* slots = static_cast<ULONG_PTR*>(VirtualAlloc(
        nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Require(slots != nullptr, "Could not allocate module-scoped IAT test slots.");
    try {
        HMODULE first_module =
            reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x1000));
        HMODULE second_module =
            reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x2000));
        slots[0] = 0x2222;
        slots[1] = 0x4444;
        std::vector<vcsml_iat::Patch> patches;
        patches.push_back(vcsml_iat::Patch{
            first_module, &slots[0], 0x1111, 0x2222, "CreateFileA"});
        patches.push_back(vcsml_iat::Patch{
            second_module, &slots[1], 0x3333, 0x4444, "CreateFileA"});

        vcsml_iat::RestoreModule(first_module, patches);
        Require(slots[0] == 0x1111,
            "Restoring one module did not restore its own IAT slot.");
        Require(slots[1] == 0x4444,
            "Restoring one module incorrectly changed another module's IAT slot.");
        Require(patches.size() == 1 && patches[0].module == second_module,
            "Module-scoped restoration removed another module's patch records.");

        vcsml_iat::RestoreModule(second_module, patches);
        Require(slots[1] == 0x3333 && patches.empty(),
            "The remaining module's IAT patch was not restored independently.");
    } catch (...) {
        VirtualFree(slots, 0, MEM_RELEASE);
        throw;
    }
    VirtualFree(slots, 0, MEM_RELEASE);
}

void TestBoundImportWithoutOriginalThunk() {
    constexpr std::size_t image_size = 0x2000;
    auto* image = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, image_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Require(image != nullptr, "Could not allocate synthetic PE image.");

    auto cleanup = [&]() { VirtualFree(image, 0, MEM_RELEASE); };
    try {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x80;

        auto* nt = reinterpret_cast<vcsml_iat::NativeNtHeaders*>(image + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.Machine = vcsml_iat::NativeMachine;
        nt->OptionalHeader.Magic = vcsml_iat::NativeOptionalHeaderMagic;
        nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(image_size);
        nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = 0x300;
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size =
            2 * sizeof(IMAGE_IMPORT_DESCRIPTOR);

        auto* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(image + 0x300);
        descriptor[0].Name = 0x500;
        descriptor[0].FirstThunk = 0x600;
        descriptor[0].OriginalFirstThunk = 0; // Simulate a bound import with no ILT.
        std::memcpy(image + 0x500, "KERNEL32.dll", sizeof("KERNEL32.dll"));

        HMODULE kernel32 = GetModuleHandleA("KERNEL32.dll");
        Require(kernel32 != nullptr, "Could not locate KERNEL32.dll.");
        const auto original = reinterpret_cast<ULONG_PTR>(
            GetProcAddress(kernel32, "CreateFileA"));
        Require(original != 0, "Could not resolve CreateFileA.");

        auto* iat = reinterpret_cast<vcsml_iat::NativeThunkData*>(image + 0x600);
        iat[0].u1.Function = original;
        iat[1].u1.Function = 0;

        std::vector<vcsml_iat::Patch> patches;
        Require(vcsml_iat::Apply(reinterpret_cast<HMODULE>(image),
            "KERNEL32.dll", "CreateFileA",
            reinterpret_cast<ULONG_PTR>(&TestCreateFileA), patches),
            "Bound-import IAT traversal or patch operation failed.");
        Require(patches.size() == 1,
            "Expected the bound import without OriginalFirstThunk to be patched.");
        Require(iat[0].u1.Function ==
            reinterpret_cast<ULONG_PTR>(&TestCreateFileA),
            "Bound import slot does not contain replacement.");

        vcsml_iat::Restore(patches);
        Require(iat[0].u1.Function == original,
            "Bound import slot was not restored.");

        Require(vcsml_iat::ApplyAnyLibrary(reinterpret_cast<HMODULE>(image),
            "CreateFileA", reinterpret_cast<ULONG_PTR>(&TestCreateFileA), patches),
            "Wildcard-library IAT patch operation failed.");
        Require(patches.size() == 1 && patches[0].symbol &&
            std::strcmp(patches[0].symbol, "CreateFileA") == 0,
            "Wildcard-library patch did not retain the imported symbol.");
        Require(iat[0].u1.Function ==
            reinterpret_cast<ULONG_PTR>(&TestCreateFileA),
            "Wildcard-library import slot does not contain replacement.");
        vcsml_iat::Restore(patches);
        Require(iat[0].u1.Function == original,
            "Wildcard-library import slot was not restored.");
    } catch (...) {
        cleanup();
        throw;
    }
    cleanup();
}
}

int main() {
    try {
        TestBoundImportWithoutOriginalThunk();
        TestPatchRecordReservation();
#if defined(_WIN64)
        TestRemoteGetTickCountHook();
#endif
        TestModuleScopedRestore();

        std::cout << "VCS x64 IAT patch tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VCS x64 IAT patch tests failed: " << error.what() << "\n";
        return 1;
    }
}
