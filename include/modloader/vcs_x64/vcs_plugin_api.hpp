#pragma once

#include <Windows.h>
#include <cstddef>
#include <cstdint>

namespace vcsml_vcs_plugin {

constexpr std::uint32_t kApiVersion2 = 2;
constexpr std::uint32_t kApiVersion3 = 3;

// VCSPLUGIN_Init has the same undecorated export name for both ABI versions.
// PE exports do not encode the return type. Preserve the documented public
// contract: API v3 is the default; legacy API v2 modules must identify themselves
// through VCSPLUGIN_GetApiVersion or an adjacent .vcsplugin.ini sidecar.
constexpr std::uint32_t SelectApiVersion(
    bool has_version_export,
    std::uint32_t exported_version,
    bool has_sidecar,
    std::uint32_t sidecar_version,
    std::uint32_t known_legacy_version = 0) noexcept {
    return has_version_export ? exported_version :
        (has_sidecar ? sidecar_version :
            (known_legacy_version != 0 ? known_legacy_version : kApiVersion3));
}

inline std::uint32_t ParseApiVersionValue(const char* value) noexcept {
    if (!value) return 0;
    while (*value == ' ' || *value == '\\t' ||
           *value == '\\r' || *value == '\\n')
        ++value;
    if (*value < '0' || *value > '9') return 0;

    std::uint64_t parsed = 0;
    const char* cursor = value;
    while (*cursor >= '0' && *cursor <= '9') {
        parsed = parsed * 10u + static_cast<unsigned>(*cursor - '0');
        if (parsed > 0xFFFFFFFFull) return 0;
        ++cursor;
    }
    while (*cursor == ' ' || *cursor == '\\t' ||
           *cursor == '\\r' || *cursor == '\\n')
        ++cursor;
    if (*cursor != '\\0') return 0;
    return static_cast<std::uint32_t>(parsed);
}

struct Context {
    std::uint32_t api_version;
    std::uint32_t struct_size;
    std::uintptr_t base;
    std::size_t image_size;
    HMODULE module;
    std::uint32_t file_version_ms;
    std::uint32_t file_version_ls;
    std::uint64_t binary_hash;
    std::uint32_t mods_loaded;
    std::uint32_t mods_total;
};

using InitV2 = void (__cdecl*)(const Context*);
using InitV3 = int (__cdecl*)(const Context*);
using GetApiVersion = std::uint32_t (__cdecl*)();

inline void UpdateLoadedCount(Context& context, std::uint32_t loaded) noexcept {
    InterlockedExchange(
        reinterpret_cast<volatile LONG*>(&context.mods_loaded),
        static_cast<LONG>(loaded));
}

inline void UpdateTotalCount(Context& context, std::uint32_t total) noexcept {
    InterlockedExchange(
        reinterpret_cast<volatile LONG*>(&context.mods_total),
        static_cast<LONG>(total));
}

static_assert(sizeof(void*) == 8,
    "The VCS plugin context is only used by the native x64 runtime.");
static_assert(sizeof(Context) == 56,
    "VCSPLUGIN_Context must retain the public API v2/v3 x64 layout.");
static_assert(offsetof(Context, binary_hash) == 40,
    "VCSPLUGIN_Context binary_hash ABI offset changed.");

} // namespace vcsml_vcs_plugin

using VCSPLUGIN_Context = vcsml_vcs_plugin::Context;
using VCSPLUGIN_InitV2 = vcsml_vcs_plugin::InitV2;
using VCSPLUGIN_InitV3 = vcsml_vcs_plugin::InitV3;

constexpr std::uint32_t VCSPLUGIN_API_V2 = vcsml_vcs_plugin::kApiVersion2;
constexpr std::uint32_t VCSPLUGIN_API_V3 = vcsml_vcs_plugin::kApiVersion3;
