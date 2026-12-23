#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <modloader/vcs_x64/inline_hook.hpp>

namespace {

int failures = 0;

void Require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

void DummyDetour() {}

bool IsAbsoluteJump(const std::uint8_t* code, const void* destination) {
    if (code[0] != 0xFF || code[1] != 0x25 ||
        code[2] != 0 || code[3] != 0 || code[4] != 0 || code[5] != 0)
        return false;
    std::uintptr_t actual = 0;
    std::memcpy(&actual, code + 6, sizeof(actual));
    return actual == reinterpret_cast<std::uintptr_t>(destination);
}

} // namespace

int main() {
    using namespace modloader::vcs_x64;

    auto* memory = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    Require(memory != nullptr, "Could not allocate synthetic executable memory.");
    if (!memory) return 1;

    const std::uint8_t prologue[kAbsoluteJumpSize] = {
        0x44, 0x88, 0x4C, 0x24, 0x20,
        0x44, 0x88, 0x44, 0x24, 0x18,
        0x88, 0x54, 0x24, 0x10
    };
    std::memcpy(memory, prologue, sizeof(prologue));

    InlineHook hook;
    const bool installed = InstallInlineHook(memory,
        reinterpret_cast<void*>(&DummyDetour), prologue, sizeof(prologue), hook);
    Require(installed, "Could not install a validated absolute inline hook.");
    if (installed) {
        Require(hook.installed && hook.trampoline != nullptr,
            "Installed hook state is incomplete.");
        Require(IsAbsoluteJump(memory, reinterpret_cast<void*>(&DummyDetour)),
            "Target does not contain the expected absolute detour jump.");
        Require(std::memcmp(hook.trampoline, prologue, sizeof(prologue)) == 0,
            "Trampoline did not preserve the displaced instructions.");
        Require(IsAbsoluteJump(
            static_cast<const std::uint8_t*>(hook.trampoline) + kAbsoluteJumpSize,
            memory + kAbsoluteJumpSize),
            "Trampoline does not jump back to the original function.");

        Require(RemoveInlineHook(hook), "Could not restore the original function bytes.");
        Require(std::memcmp(memory, prologue, sizeof(prologue)) == 0,
            "Original function bytes were not restored.");
        Require(!hook.installed && hook.trampoline == nullptr,
            "Removed hook retained active state.");
    }


    // Exercise the trampoline as executable code, not just as a byte buffer.
    // The displaced prologue is intentionally position-independent and ends
    // on an instruction boundary; the original function returns 42.
    auto* executable = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    Require(executable != nullptr, "Could not allocate executable trampoline test memory.");
    if (executable) {
        const std::uint8_t executable_prologue[kAbsoluteJumpSize] = {
            0x48, 0x83, 0xEC, 0x28,             // sub rsp, 28h
            0xB8, 0x2A, 0x00, 0x00, 0x00,       // mov eax, 42
            0x48, 0x83, 0xC4, 0x28,             // add rsp, 28h
            0x90                                // nop
        };
        std::memcpy(executable, executable_prologue,
            sizeof(executable_prologue));
        executable[kAbsoluteJumpSize] = 0xC3; // ret
        FlushInstructionCache(GetCurrentProcess(), executable,
            kAbsoluteJumpSize + 1);
        DWORD executable_old_protection = 0;
        Require(VirtualProtect(executable, 0x1000, PAGE_EXECUTE_READ,
            &executable_old_protection) != FALSE,
            "Could not make trampoline test target read/execute.");

        InlineHook executable_hook;
        const bool executable_installed = InstallInlineHook(
            executable, reinterpret_cast<void*>(&DummyDetour),
            executable_prologue, sizeof(executable_prologue), executable_hook);
        Require(executable_installed,
            "Could not install executable trampoline test hook.");
        if (executable_installed) {
            using TestFunction = int(*)();
            const auto trampoline_function =
                reinterpret_cast<TestFunction>(executable_hook.trampoline);
            Require(executable_hook.original_page_protection == PAGE_EXECUTE_READ,
                "Hook did not remember the target's original page protection.");
            MEMORY_BASIC_INFORMATION installed_memory{};
            Require(VirtualQuery(executable, &installed_memory,
                sizeof(installed_memory)) == sizeof(installed_memory) &&
                (installed_memory.Protect & 0xFFu) == PAGE_EXECUTE_READ,
                "Hook installation did not restore the target's read/execute protection.");
            Require(trampoline_function() == 42,
                "Executable trampoline did not preserve original function behavior.");

            // Simulate another patcher changing the target while leaving its
            // page writable. Removal must not overwrite that change and must
            // still restore the protection captured before our installation.
            DWORD collision_protection = 0;
            Require(VirtualProtect(executable, 0x1000,
                PAGE_EXECUTE_READWRITE, &collision_protection) != FALSE,
                "Could not prepare the hook-collision test.");
            executable[0] = 0xCC;
            Require(!RemoveInlineHook(executable_hook),
                "Hook removal overwrote a target changed by another patcher.");
            Require(executable[0] == 0xCC,
                "Hook collision handling modified the competing patch.");
            MEMORY_BASIC_INFORMATION collision_memory{};
            Require(VirtualQuery(executable, &collision_memory,
                sizeof(collision_memory)) == sizeof(collision_memory) &&
                (collision_memory.Protect & 0xFFu) == PAGE_EXECUTE_READ,
                "Hook collision handling left the target page writable.");

            std::uint8_t expected_detour[kAbsoluteJumpSize]{};
            std::memset(expected_detour, 0x90, sizeof(expected_detour));
            WriteAbsoluteJump(expected_detour,
                reinterpret_cast<void*>(&DummyDetour));
            DWORD patch_protection = 0;
            Require(VirtualProtect(executable, 0x1000,
                PAGE_EXECUTE_READWRITE, &patch_protection) != FALSE,
                "Could not restore the synthetic detour for cleanup.");
            std::memcpy(executable, expected_detour, sizeof(expected_detour));
            DWORD restored_test_protection = 0;
            Require(VirtualProtect(executable, 0x1000,
                PAGE_EXECUTE_READ, &restored_test_protection) != FALSE,
                "Could not restore read/execute protection for cleanup.");

            Require(RemoveInlineHook(executable_hook),
                "Could not remove executable trampoline test hook.");
            MEMORY_BASIC_INFORMATION removed_memory{};
            Require(VirtualQuery(executable, &removed_memory,
                sizeof(removed_memory)) == sizeof(removed_memory) &&
                (removed_memory.Protect & 0xFFu) == PAGE_EXECUTE_READ,
                "Hook removal did not preserve the target's original page protection.");
            const auto original_function =
                reinterpret_cast<TestFunction>(executable);
            Require(original_function() == 42,
                "Restored target did not preserve original function behavior.");
        }
        VirtualFree(executable, 0, MEM_RELEASE);
    }

    std::uint8_t mismatch[kAbsoluteJumpSize]{};
    InlineHook rejected;
    Require(!InstallInlineHook(memory, reinterpret_cast<void*>(&DummyDetour),
        mismatch, sizeof(mismatch), rejected),
        "Hook installation accepted a mismatched target signature.");
    Require(std::memcmp(memory, prologue, sizeof(prologue)) == 0,
        "Rejected hook modified the target bytes.");

    VirtualFree(memory, 0, MEM_RELEASE);

    auto* memory18 = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    Require(memory18 != nullptr, "Could not allocate 18-byte hook test memory.");
    if (memory18) {
        const std::uint8_t prologue18[18] = {
            0x89, 0x54, 0x24, 0x10,
            0x48, 0x89, 0x4C, 0x24, 0x08,
            0x55, 0x57,
            0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00
        };
        std::memcpy(memory18, prologue18, sizeof(prologue18));
        InlineHook hook18;
        const bool installed18 = InstallInlineHook(memory18,
            reinterpret_cast<void*>(&DummyDetour), prologue18,
            sizeof(prologue18), hook18, sizeof(prologue18));
        Require(installed18, "Could not install an 18-byte instruction-aligned hook.");
        if (installed18) {
            Require(IsAbsoluteJump(memory18, reinterpret_cast<void*>(&DummyDetour)),
                "18-byte target does not begin with the absolute detour jump.");
            Require(memory18[14] == 0x90 && memory18[15] == 0x90 &&
                    memory18[16] == 0x90 && memory18[17] == 0x90,
                "Bytes after the absolute jump were not padded with NOPs.");
            Require(std::memcmp(hook18.trampoline, prologue18, sizeof(prologue18)) == 0,
                "18-byte trampoline did not preserve the complete displaced prologue.");
            Require(IsAbsoluteJump(
                static_cast<const std::uint8_t*>(hook18.trampoline) + sizeof(prologue18),
                memory18 + sizeof(prologue18)),
                "18-byte trampoline does not jump back after the full prologue.");
            Require(RemoveInlineHook(hook18),
                "Could not restore the 18-byte instruction-aligned hook.");
            Require(std::memcmp(memory18, prologue18, sizeof(prologue18)) == 0,
                "18-byte original prologue was not restored.");
        }
        VirtualFree(memory18, 0, MEM_RELEASE);
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d inline hook test(s) failed.\n", failures);
        return 1;
    }
    std::puts("VCS x64 inline hook tests passed.");
    return 0;
}
