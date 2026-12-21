#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace vcsml_iat {

#if defined(_WIN64)
using NativeNtHeaders = IMAGE_NT_HEADERS64;
using NativeThunkData = IMAGE_THUNK_DATA64;
constexpr WORD NativeMachine = IMAGE_FILE_MACHINE_AMD64;
constexpr WORD NativeOptionalHeaderMagic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
constexpr ULONG_PTR NativeOrdinalFlag = static_cast<ULONG_PTR>(IMAGE_ORDINAL_FLAG64);
#else
using NativeNtHeaders = IMAGE_NT_HEADERS32;
using NativeThunkData = IMAGE_THUNK_DATA32;
constexpr WORD NativeMachine = IMAGE_FILE_MACHINE_I386;
constexpr WORD NativeOptionalHeaderMagic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
constexpr ULONG_PTR NativeOrdinalFlag = static_cast<ULONG_PTR>(IMAGE_ORDINAL_FLAG32);
#endif

struct Patch {
    HMODULE module = nullptr;
    ULONG_PTR* slot = nullptr;
    ULONG_PTR original = 0;
    ULONG_PTR replacement = 0;
    const char* symbol = nullptr;
};

inline bool ReservePatchRecord(std::vector<Patch>& patches) noexcept {
    // Reserve before changing an IAT slot. Patch is trivially copyable, so
    // push_back cannot allocate or throw after this succeeds.
    try {
        if (patches.size() == patches.max_size()) return false;
        patches.reserve(patches.size() + 1);
        return true;
    } catch (...) {
        return false;
    }
}

inline bool RangeInside(std::size_t offset, std::size_t length, std::size_t image_size) {
    return offset <= image_size && length <= image_size - offset;
}

inline bool BoundedString(const std::uint8_t* base, std::size_t offset,
                          std::size_t image_size, const char*& value) {
    if (offset >= image_size) return false;
    const auto* begin = reinterpret_cast<const char*>(base + offset);
    const std::size_t remaining = image_size - offset;
    if (std::memchr(begin, '\0', remaining) == nullptr) return false;
    value = begin;
    return true;
}

inline bool ReadableImage(HMODULE module, std::uint8_t*& base, std::size_t& image_size) {
    if (!module) return false;
    base = reinterpret_cast<std::uint8_t*>(module);
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(base, &memory, sizeof(memory)) != sizeof(memory) ||
        memory.State != MEM_COMMIT || (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) ||
        static_cast<std::size_t>(dos->e_lfanew) > 0x100000)
        return false;

    const auto* nt = reinterpret_cast<const NativeNtHeaders*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != NativeMachine ||
        nt->OptionalHeader.Magic != NativeOptionalHeaderMagic ||
        nt->OptionalHeader.SizeOfImage < sizeof(IMAGE_DOS_HEADER))
        return false;

    image_size = nt->OptionalHeader.SizeOfImage;
    return true;
}

template<class Callback>
inline bool VisitImports(HMODULE module, Callback callback) {
    std::uint8_t* base = nullptr;
    std::size_t image_size = 0;
    if (!ReadableImage(module, base, image_size)) return false;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const NativeNtHeaders*>(base + dos->e_lfanew);
    const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (directory.VirtualAddress == 0 || directory.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR))
        return true;
    if (!RangeInside(directory.VirtualAddress, directory.Size, image_size))
        return false;

    auto* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
    const std::size_t max_descriptors = directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    bool terminated = false;

    for (std::size_t i = 0; i < max_descriptors; ++i, ++descriptor) {
        if (descriptor->Name == 0) { terminated = true; break; }
        const char* imported_library = nullptr;
        if (!BoundedString(base, descriptor->Name, image_size, imported_library))
            return false;
        if (descriptor->FirstThunk == 0 ||
            !RangeInside(descriptor->FirstThunk, sizeof(NativeThunkData), image_size))
            return false;

        auto* iat = reinterpret_cast<NativeThunkData*>(base + descriptor->FirstThunk);
        NativeThunkData* names = nullptr;
        const bool has_names = descriptor->OriginalFirstThunk != 0;
        if (has_names) {
            if (!RangeInside(descriptor->OriginalFirstThunk,
                             sizeof(NativeThunkData), image_size)) return false;
            names = reinterpret_cast<NativeThunkData*>(base + descriptor->OriginalFirstThunk);
        }

        const std::size_t max_thunks =
            (image_size - descriptor->FirstThunk) / sizeof(NativeThunkData);
        const std::size_t max_names = has_names
            ? (image_size - descriptor->OriginalFirstThunk) / sizeof(NativeThunkData)
            : max_thunks;
        bool thunk_terminated = false;
        for (std::size_t n = 0; n < max_thunks; ++n) {
            if (iat[n].u1.Function == 0) { thunk_terminated = true; break; }
            const char* symbol = nullptr;
            if (has_names) {
                if (n >= max_names) return false;
                const std::uint64_t address =
                    static_cast<std::uint64_t>(names[n].u1.AddressOfData);
                if (address & static_cast<std::uint64_t>(NativeOrdinalFlag)) continue;
                if (address == 0 || address > UINT32_MAX) return false;
                const auto rva = static_cast<std::uint32_t>(address);
                if (!RangeInside(rva, sizeof(WORD), image_size)) return false;
                if (!BoundedString(base, static_cast<std::size_t>(rva) + sizeof(WORD),
                                   image_size, symbol))
                    return false;
            }
            if (!callback(reinterpret_cast<ULONG_PTR*>(&iat[n].u1.Function),
                          imported_library, symbol))
                return false;
        }
        if (!thunk_terminated) return false;
    }
    return terminated;
}

inline bool Apply(HMODULE module, const char* library, const char* symbol,
                  ULONG_PTR replacement, std::vector<Patch>& patches) {
    if (!library || !symbol || replacement == 0) return false;
    HMODULE imported_module = GetModuleHandleA(library);
    const ULONG_PTR imported_address = imported_module
        ? reinterpret_cast<ULONG_PTR>(GetProcAddress(imported_module, symbol))
        : 0;
    return VisitImports(module, [&](ULONG_PTR* slot, const char* imported_library,
                                    const char* imported_symbol) {
        if (_stricmp(imported_library, library) != 0) return true;
        if (imported_symbol) {
            if (std::strcmp(imported_symbol, symbol) != 0) return true;
        } else if (imported_address == 0 || *slot != imported_address) {
            // Some linkers omit OriginalFirstThunk. In that case identify the
            // import by its resolved address, as the original std.asi does.
            return true;
        }
        if (*slot == replacement) return true;
        // A failed vector allocation after the IAT write would leave an
        // untracked patch. Secure the bookkeeping capacity first.
        if (!ReservePatchRecord(patches)) return false;

        DWORD old_protection = 0;
        if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old_protection))
            return false;
        const ULONG_PTR original = *slot;
        *slot = replacement;
        DWORD ignored = 0;
        const bool restored = VirtualProtect(slot, sizeof(*slot), old_protection, &ignored) != FALSE;
        if (!restored) {
            DWORD writable = 0;
            if (VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &writable)) {
                *slot = original;
                VirtualProtect(slot, sizeof(*slot), writable, &ignored);
            }
            return false;
        }
        patches.push_back(Patch{module, slot, original, replacement, symbol});
        return true;
    });
}

inline bool ApplyAnyLibrary(HMODULE module, const char* symbol,
                            ULONG_PTR replacement, std::vector<Patch>& patches) {
    if (!symbol || replacement == 0) return false;
    return VisitImports(module, [&](ULONG_PTR* slot, const char* imported_library,
                                    const char* imported_symbol) {
        if (imported_symbol) {
            if (std::strcmp(imported_symbol, symbol) != 0) return true;
        } else {
            HMODULE imported_module = GetModuleHandleA(imported_library);
            const ULONG_PTR imported_address = imported_module
                ? reinterpret_cast<ULONG_PTR>(GetProcAddress(imported_module, symbol))
                : 0;
            if (imported_address == 0 || *slot != imported_address) return true;
        }
        if (*slot == replacement) return true;
        // A failed vector allocation after the IAT write would leave an
        // untracked patch. Secure the bookkeeping capacity first.
        if (!ReservePatchRecord(patches)) return false;

        DWORD old_protection = 0;
        if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old_protection))
            return false;
        const ULONG_PTR original = *slot;
        *slot = replacement;
        DWORD ignored = 0;
        const bool restored = VirtualProtect(slot, sizeof(*slot), old_protection, &ignored) != FALSE;
        if (!restored) {
            DWORD writable = 0;
            if (VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &writable)) {
                *slot = original;
                VirtualProtect(slot, sizeof(*slot), writable, &ignored);
            }
            return false;
        }
        patches.push_back(Patch{module, slot, original, replacement, symbol});
        return true;
    });
}

inline void RestoreModule(HMODULE module, std::vector<Patch>& patches) {
    if (!module) return;
    for (auto it = patches.rbegin(); it != patches.rend(); ++it) {
        if (it->module != module || !it->slot ||
            *it->slot != it->replacement) continue;
        DWORD old_protection = 0;
        if (!VirtualProtect(it->slot, sizeof(*it->slot), PAGE_READWRITE, &old_protection))
            continue;
        *it->slot = it->original;
        DWORD ignored = 0;
        VirtualProtect(it->slot, sizeof(*it->slot), old_protection, &ignored);
    }
    patches.erase(std::remove_if(patches.begin(), patches.end(),
        [module](const Patch& patch) { return patch.module == module; }),
        patches.end());
}

inline void DiscardModule(HMODULE module, std::vector<Patch>& patches) {
    if (!module) return;
    patches.erase(std::remove_if(patches.begin(), patches.end(),
        [module](const Patch& patch) { return patch.module == module; }),
        patches.end());
}

inline void Restore(std::vector<Patch>& patches) {
    for (auto it = patches.rbegin(); it != patches.rend(); ++it) {
        if (!it->slot || *it->slot != it->replacement) continue;
        DWORD old_protection = 0;
        if (!VirtualProtect(it->slot, sizeof(*it->slot), PAGE_READWRITE, &old_protection))
            continue;
        *it->slot = it->original;
        DWORD ignored = 0;
        VirtualProtect(it->slot, sizeof(*it->slot), old_protection, &ignored);
    }
    patches.clear();
}

} // namespace vcsml_iat
