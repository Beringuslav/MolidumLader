#pragma once

#if !defined(_WIN64)
#error VCS x64 inline hooks are only supported on 64-bit Windows.
#endif

#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace modloader {
namespace vcs_x64 {

constexpr std::size_t kAbsoluteJumpSize = 14;
constexpr std::size_t kMaxInlinePatchSize = 32;

using InlineHookVirtualProtectFunction =
    BOOL (WINAPI*)(LPVOID, SIZE_T, DWORD, PDWORD);

struct InlineHook {
    InlineHook() = default;
    InlineHook(const InlineHook&) = delete;
    InlineHook& operator=(const InlineHook&) = delete;

    std::uint8_t* target = nullptr;
    void* detour = nullptr;
    void* trampoline = nullptr;
    std::uint8_t original[kMaxInlinePatchSize]{};
    std::size_t patch_size = 0;
    bool installed = false;
    bool cleanup_pending = false;
    bool page_protection_restored = false;
    bool target_restored = false;
    DWORD original_page_protection = 0;
    InlineHookVirtualProtectFunction virtual_protect = &::VirtualProtect;
};

inline void WriteAbsoluteJump(std::uint8_t* destination, const void* target) {
    destination[0] = 0xFF;
    destination[1] = 0x25;
    std::memset(destination + 2, 0, 4);
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(target);
    std::memcpy(destination + 6, &address, sizeof(address));
}

inline bool IsExecutableRegion(const void* address, std::size_t length) {
    if (!address || length == 0) return false;
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(address, &memory, sizeof(memory)) ||
        memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD) != 0 ||
        (memory.Protect & PAGE_NOACCESS) != 0)
        return false;

    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(address);
    const std::uintptr_t region_begin = reinterpret_cast<std::uintptr_t>(memory.BaseAddress);
    const std::uintptr_t region_end = region_begin + memory.RegionSize;
    return begin >= region_begin && begin <= region_end &&
        length <= region_end - begin &&
        (memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
            PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

inline bool InstallInlineHook(
    void* target, void* detour, const std::uint8_t* expected,
    std::size_t expected_size, InlineHook& hook,
    std::size_t patch_size = kAbsoluteJumpSize,
    InlineHookVirtualProtectFunction virtual_protect = &::VirtualProtect,
    PVOID volatile* published_trampoline = nullptr) {
    if (!target || !detour || !expected ||
        patch_size < kAbsoluteJumpSize || patch_size > kMaxInlinePatchSize ||
        expected_size < patch_size || hook.installed || hook.cleanup_pending ||
        hook.trampoline || !IsExecutableRegion(target, patch_size))
        return false;

    const InlineHookVirtualProtectFunction protect =
        virtual_protect ? virtual_protect : &::VirtualProtect;
    auto* target_bytes = static_cast<std::uint8_t*>(target);
    if (std::memcmp(target_bytes, expected, patch_size) != 0)
        return false;

    constexpr std::size_t trampoline_size = 0x1000;
    void* trampoline = VirtualAlloc(nullptr, trampoline_size,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!trampoline) return false;

    std::memcpy(trampoline, target_bytes, patch_size);
    WriteAbsoluteJump(
        static_cast<std::uint8_t*>(trampoline) + patch_size,
        target_bytes + patch_size);

    DWORD trampoline_old_protection = 0;
    if (!protect(trampoline, trampoline_size,
            PAGE_EXECUTE_READ, &trampoline_old_protection)) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), trampoline, trampoline_size);

    DWORD old_protection = 0;
    if (!protect(target_bytes, patch_size,
            PAGE_EXECUTE_READWRITE, &old_protection)) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return false;
    }

    if (std::memcmp(target_bytes, expected, patch_size) != 0) {
        DWORD ignored = 0;
        if (protect(target_bytes, patch_size, old_protection, &ignored)) {
            VirtualFree(trampoline, 0, MEM_RELEASE);
            return false;
        }

        // The target bytes were not changed, but the page is still writable.
        // Retain a cleanup record so the owner can retry protection restoration.
        hook.target = target_bytes;
        hook.detour = detour;
        hook.trampoline = trampoline;
        hook.patch_size = patch_size;
        hook.original_page_protection = old_protection;
        hook.target_restored = true;
        hook.installed = false;
        hook.cleanup_pending = true;
        hook.page_protection_restored = false;
        hook.virtual_protect = protect;
        return false;
    }

    // Publish the callable original before exposing the detour jump. A thread
    // entering the detour immediately after the patch is written can therefore
    // always forward to a valid trampoline.
    hook.trampoline = trampoline;
    if (published_trampoline)
        InterlockedExchangePointer(published_trampoline, trampoline);

    std::uint8_t patch[kMaxInlinePatchSize]{};
    std::memset(patch, 0x90, patch_size);
    WriteAbsoluteJump(patch, detour);
    std::memcpy(target_bytes, patch, patch_size);
    FlushInstructionCache(GetCurrentProcess(), target_bytes, patch_size);

    DWORD ignored = 0;
    const bool protection_restored = protect(
        target_bytes, patch_size, old_protection, &ignored) != FALSE;

    // Keep the trampoline and record the active hook even if restoring the
    // target page protection fails. This avoids leaving an untracked jump
    // that points into freed trampoline memory.
    hook.target = target_bytes;
    hook.detour = detour;
    hook.trampoline = trampoline;
    std::memcpy(hook.original, expected, patch_size);
    hook.patch_size = patch_size;
    hook.original_page_protection = old_protection;
    hook.target_restored = false;
    hook.installed = true;
    hook.cleanup_pending = false;
    hook.page_protection_restored = protection_restored;
    hook.virtual_protect = protect;
    return true;
}

inline bool RemoveInlineHook(
    InlineHook& hook, bool release_trampoline = true) {
    if ((!hook.installed && !hook.cleanup_pending) ||
        !hook.target || !hook.trampoline ||
        hook.patch_size < kAbsoluteJumpSize ||
        hook.patch_size > kMaxInlinePatchSize ||
        hook.original_page_protection == 0)
        return false;

    const InlineHookVirtualProtectFunction protect =
        hook.virtual_protect ? hook.virtual_protect : &::VirtualProtect;
    DWORD current_protection = 0;
    if (!protect(hook.target, hook.patch_size,
            PAGE_EXECUTE_READWRITE, &current_protection))
        return false;

    if (!hook.target_restored) {
        std::uint8_t expected_patch[kMaxInlinePatchSize]{};
        std::memset(expected_patch, 0x90, hook.patch_size);
        WriteAbsoluteJump(expected_patch, hook.detour);
        if (std::memcmp(hook.target, expected_patch, hook.patch_size) != 0) {
            DWORD ignored = 0;
            hook.page_protection_restored = protect(
                hook.target, hook.patch_size,
                hook.original_page_protection, &ignored) != FALSE;
            return false;
        }

        std::memcpy(hook.target, hook.original, hook.patch_size);
        FlushInstructionCache(GetCurrentProcess(), hook.target, hook.patch_size);
        hook.target_restored = true;
    }

    // Restore the protection captured before the first patch, not the
    // temporary protection observed during removal. The latter may already
    // be PAGE_EXECUTE_READWRITE after a failed restore during installation.
    DWORD ignored = 0;
    if (!protect(hook.target, hook.patch_size,
            hook.original_page_protection, &ignored)) {
        hook.page_protection_restored = false;
        // Keep the hook record and trampoline alive so Uninstall can retry.
        // The target bytes are already original, so the retry skips patch
        // comparison and only completes protection/resource cleanup.
        return false;
    }
    hook.page_protection_restored = true;

    if (release_trampoline &&
        !VirtualFree(hook.trampoline, 0, MEM_RELEASE))
        return false;

    hook.installed = false;
    hook.cleanup_pending = false;
    hook.target = nullptr;
    hook.detour = nullptr;
    hook.trampoline = nullptr;
    hook.patch_size = 0;
    hook.original_page_protection = 0;
    hook.target_restored = false;
    hook.virtual_protect = &::VirtualProtect;
    std::memset(hook.original, 0, sizeof(hook.original));
    return true;
}

} // namespace vcs_x64
} // namespace modloader
