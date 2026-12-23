#include <windows.h>
#include <cstring>
#include <modloader/vcs_bridge/legacy_host_api.hpp>
#include <modloader/vcs_bridge/legacy_overlay_api.hpp>
#include <map>

namespace {
const VCSML_LegacyHostAPI* g_host_api = nullptr;
const VCSML_BridgeHostAPI* g_overlay_host_api = nullptr;
std::map<uint64_t, VCSML_OverlayHandle> g_plugin_overlay_handles;
uint64_t g_auto_cleanup_plugin_id = 0;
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
    g_overlay_host_api = VCSML_LegacyOverlayBindHostAPI(host_api);
    return g_overlay_host_api ? 0 : 1;
}

namespace {
struct AdapterHostServiceThreadCall {
    const VCSML_LegacyHostAPI* host_api = nullptr;
    uint64_t plugin_id = 0;
    const void* input = nullptr;
    uint32_t input_size = 0;
    uint32_t output = 0;
    uint32_t output_size = sizeof(uint32_t);
    uint32_t status = VCSML_LEGACY_HOST_SERVICE_FAILED;
};
DWORD WINAPI InvokeAdapterHostServiceThread(void* context) {
    auto* call = static_cast<AdapterHostServiceThreadCall*>(context);
    if (!call || !call->host_api ||
        !call->host_api->invoke_service_for_plugin)
        return 1;
    call->status = call->host_api->invoke_service_for_plugin(
        call->plugin_id, 0x4D4C0003u, call->input, call->input_size,
        &call->output, &call->output_size);
    return 0;
}
}

extern "C" __declspec(dllexport) void __cdecl
VCSML_LegacyAdapterPluginLoad(uint64_t plugin_id, const char* module_path) {
    if (!g_host_api || !g_host_api->invoke_service ||
        !g_host_api->invoke_service_for_plugin || !g_overlay_host_api ||
        !plugin_id || !module_path || !module_path[0])
        return;
    VCSML_OverlayHandle overlay_handle{};
    if (!VCSML_OverlayRegister(g_overlay_host_api, 17, &overlay_handle))
        return;
    g_plugin_overlay_handles[plugin_id] = overlay_handle;
    if (!g_auto_cleanup_plugin_id)
        g_auto_cleanup_plugin_id = plugin_id;
    char payload[sizeof(uint32_t) + MAX_PATH] = {};
    const uint32_t event = 0xAABBCCDDu;
    const size_t path_size = std::strlen(module_path) + 1;
    if (path_size > MAX_PATH) return;
    std::memcpy(payload, &event, sizeof(event));
    std::memcpy(payload + sizeof(event), module_path, path_size);
    AdapterHostServiceThreadCall call{};
    call.host_api = g_host_api;
    call.plugin_id = plugin_id;
    call.input = payload;
    call.input_size = static_cast<uint32_t>(sizeof(event) + path_size);
    HANDLE thread = CreateThread(nullptr, 0,
        &InvokeAdapterHostServiceThread, &call, 0, nullptr);
    if (!thread) return;
    const DWORD wait = WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
    if (wait != WAIT_OBJECT_0 ||
        call.status != VCSML_LEGACY_HOST_SERVICE_SUCCESS ||
        call.output_size != sizeof(call.output) ||
        call.output != 0x0F0E0D0Cu)
        return;
}

extern "C" __declspec(dllexport) void __cdecl
VCSML_LegacyAdapterPluginUnload(uint64_t plugin_id) {
    if (!g_host_api || !g_host_api->invoke_service ||
        !g_overlay_host_api || !plugin_id)
        return;
    const auto overlay = g_plugin_overlay_handles.find(plugin_id);
    if (overlay == g_plugin_overlay_handles.end())
        return;
    // Leave the first plugin's overlay registered so the worker's mandatory
    // plugin-unloaded host notification must reclaim it.
    if (plugin_id != g_auto_cleanup_plugin_id &&
        !VCSML_OverlayUnregister(g_overlay_host_api, overlay->second))
        return;
    g_plugin_overlay_handles.erase(overlay);
    const uint32_t event = 0xDDCCBBAAu;
    uint32_t output = 0;
    uint32_t output_size = sizeof(output);
    g_host_api->invoke_service(0x4D4C0003u, &event, sizeof(event),
        &output, &output_size);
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
