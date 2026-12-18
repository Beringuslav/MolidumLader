#pragma once

#if !defined(_WIN64)
#error VCS 20th Anniversary IAT hooks are x64-only.
#endif

#include <Windows.h>
#include <cstdint>

namespace modloader {
namespace vcs_x64 {

struct IatHook {
    IatHook() = default;
    IatHook(const IatHook&) = delete;
    IatHook& operator=(const IatHook&) = delete;

    PVOID* slot = nullptr;
    PVOID original = nullptr;
    PVOID replacement = nullptr;
    bool installed = false;
    bool page_protection_restored = false;
};

inline bool InstallIatHook(PVOID* slot, PVOID replacement, IatHook& hook) {
    if (!slot || !replacement || hook.installed) return false;

    DWORD old_protection = 0;
    if (!VirtualProtect(slot, sizeof(PVOID), PAGE_READWRITE, &old_protection)) return false;

    PVOID original = InterlockedExchangePointer(
        reinterpret_cast<PVOID volatile*>(slot), replacement);

    DWORD ignored_protection = 0;
    const bool protection_restored =
        VirtualProtect(slot, sizeof(PVOID), old_protection, &ignored_protection) != FALSE;
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(PVOID));

    hook.slot = slot;
    hook.original = original;
    hook.replacement = replacement;
    hook.installed = true;
    hook.page_protection_restored = protection_restored;
    return true;
}

inline bool RemoveIatHook(IatHook& hook) {
    if (!hook.installed || !hook.slot) return false;

    DWORD old_protection = 0;
    if (!VirtualProtect(hook.slot, sizeof(PVOID), PAGE_READWRITE, &old_protection)) return false;

    PVOID observed = InterlockedCompareExchangePointer(
        reinterpret_cast<PVOID volatile*>(hook.slot), hook.original, hook.replacement);

    DWORD ignored_protection = 0;
    const bool protection_restored =
        VirtualProtect(hook.slot, sizeof(PVOID), old_protection, &ignored_protection) != FALSE;
    FlushInstructionCache(GetCurrentProcess(), hook.slot, sizeof(PVOID));

    if (observed != hook.replacement) {
        hook.installed = false;
        hook.page_protection_restored = protection_restored;
        return false;
    }
    hook.installed = false;
    hook.page_protection_restored = protection_restored;
    return true;
}

} // namespace vcs_x64
} // namespace modloader
