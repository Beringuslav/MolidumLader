#include <windows.h>
#include <modloader/vcs_bridge/legacy_host_api.hpp>

namespace {
const VCSML_LegacyHostAPI* g_host_api = nullptr;
}

extern "C" __declspec(dllexport) int __cdecl VCSML_LegacyAdapterInitialize(
    const VCSML_LegacyHostAPI* host_api) {
    if (!host_api || host_api->magic != VCSML_LEGACY_HOST_API_MAGIC ||
        host_api->struct_size < sizeof(VCSML_LegacyHostAPI) ||
        host_api->abi_version != VCSML_LEGACY_HOST_API_VERSION ||
        !host_api->invoke_service)
        return 1;
    HMODULE dependency = GetModuleHandleA(
        "vcs_legacy_plugin_adapter_dependency.dll");
    using DependencyValueFn = uint32_t (__cdecl*)();
    const auto dependency_value = dependency
        ? reinterpret_cast<DependencyValueFn>(
            GetProcAddress(dependency, "VcsLegacyAdapterDependencyValue"))
        : nullptr;
    if (!dependency_value || dependency_value() != 0xA1B2C3D4u)
        return 1;
    g_host_api = host_api;
    return 0;
}

extern "C" __declspec(dllexport) uint32_t __cdecl VcsLegacyAdapterValue() {
    if (!g_host_api || !g_host_api->invoke_service) return 0;
    const uint32_t input = 0x11223344u;
    uint32_t output = 0;
    uint32_t output_size = sizeof(output);
    if (g_host_api->invoke_service(0x4D4C0002u, &input, sizeof(input),
            &output, &output_size) != VCSML_LEGACY_HOST_SERVICE_SUCCESS ||
        output_size != sizeof(output))
        return 0;
    HMODULE dependency = GetModuleHandleA(
        "vcs_legacy_plugin_adapter_dependency.dll");
    using DependencyValueFn = uint32_t (__cdecl*)();
    const auto dependency_value = dependency
        ? reinterpret_cast<DependencyValueFn>(
            GetProcAddress(dependency, "VcsLegacyAdapterDependencyValue"))
        : nullptr;
    return dependency_value && dependency_value() == 0xA1B2C3D4u
        ? output : 0;
}
