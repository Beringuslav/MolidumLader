#include <windows.h>
#include <cstring>
#include <modloader/vcs_bridge/legacy_host_api.hpp>
#include <modloader/vcs_bridge/legacy_entity_api.hpp>
#include <modloader/vcs_bridge/legacy_overlay_api.hpp>
#include <map>
#include <new>

namespace {
constexpr uint32_t kBackgroundServiceId = 0x4D4C0004u;
constexpr uint64_t kLegacyEntityProbeHandle = 0xE123456789ABCDEFull;
const VCSML_LegacyHostAPI* g_host_api = nullptr;
const VCSML_BridgeHostAPI* g_overlay_host_api = nullptr;
std::map<uint64_t, VCSML_OverlayHandle> g_plugin_overlay_handles;
uint64_t g_auto_cleanup_plugin_id = 0;

struct AdapterBackgroundServiceThread {
    const VCSML_LegacyHostAPI* host_api = nullptr;
    uint64_t plugin_id = 0;
    HANDLE thread = nullptr;
    volatile LONG stop_requested = 0;
    volatile LONG successful_calls = 0;
    volatile LONG terminal_status =
        static_cast<LONG>(VCSML_LEGACY_HOST_SERVICE_FAILED);
};
std::map<uint64_t, AdapterBackgroundServiceThread*> g_plugin_service_threads;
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
DWORD WINAPI InvokeAdapterBackgroundServiceThread(void* context) {
    auto* call = static_cast<AdapterBackgroundServiceThread*>(context);
    if (!call || !call->host_api ||
        !call->host_api->invoke_service_for_plugin)
        return ERROR_INVALID_PARAMETER;

    const uint32_t input = 0xA5A5A5A5u;
    for (;;) {
        if (InterlockedCompareExchange(&call->stop_requested, 0, 0))
            return ERROR_CANCELLED;

        uint32_t output = 0;
        uint32_t output_size = sizeof(output);
        const uint32_t status = call->host_api->invoke_service_for_plugin(
            call->plugin_id, kBackgroundServiceId, &input, sizeof(input),
            &output, &output_size);
        if (status != VCSML_LEGACY_HOST_SERVICE_SUCCESS) {
            InterlockedExchange(&call->terminal_status,
                static_cast<LONG>(status));
            return status == VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE
                ? ERROR_SUCCESS : ERROR_GEN_FAILURE;
        }
        if (output_size != sizeof(output) || output != 0x5A5A5A5Au) {
            InterlockedExchange(&call->terminal_status,
                static_cast<LONG>(VCSML_LEGACY_HOST_SERVICE_FAILED));
            return ERROR_INVALID_DATA;
        }
        InterlockedIncrement(&call->successful_calls);
        Sleep(1);
    }
}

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

    // Keep a plugin-scoped host call active across the lifetime of the plugin.
    // Unload must drain the current call, reject the next one, and let this
    // thread exit before the adapter reports its unload callback complete.
    auto* background = new (std::nothrow) AdapterBackgroundServiceThread();
    if (!background) return;
    background->host_api = g_host_api;
    background->plugin_id = plugin_id;
    background->thread = CreateThread(nullptr, 0,
        &InvokeAdapterBackgroundServiceThread, background, 0, nullptr);
    if (!background->thread) {
        delete background;
        return;
    }
    bool registered_thread = false;
    try {
        registered_thread =
            g_plugin_service_threads.emplace(plugin_id, background).second;
    } catch (...) {
        registered_thread = false;
    }
    if (!registered_thread) {
        InterlockedExchange(&background->stop_requested, 1);
        WaitForSingleObject(background->thread, 5000);
        CloseHandle(background->thread);
        delete background;
        return;
    }
    for (unsigned attempt = 0; attempt < 5000 &&
            InterlockedCompareExchange(&background->successful_calls, 0, 0) == 0 &&
            WaitForSingleObject(background->thread, 0) == WAIT_TIMEOUT;
            ++attempt)
        Sleep(1);
    if (InterlockedCompareExchange(&background->successful_calls, 0, 0) == 0) {
        InterlockedExchange(&background->stop_requested, 1);
        const DWORD wait = WaitForSingleObject(background->thread, 5000);
        if (wait == WAIT_OBJECT_0) {
            CloseHandle(background->thread);
            delete background;
            g_plugin_service_threads.erase(plugin_id);
        }
        return;
    }
    VCSML_EntityVector3 entity_position{};
    const uint32_t entity_api_succeeded =
        VCSML_LegacyEntityGetPosition(g_host_api, plugin_id,
            kLegacyEntityProbeHandle, &entity_position) &&
        entity_position.x == 321.25f && entity_position.y == -45.5f &&
        entity_position.z == 6.75f ? 1u : 0u;

    char payload[2 * sizeof(uint32_t) + MAX_PATH] = {};
    const uint32_t event = 0xAABBCCDDu;
    const size_t path_size = std::strlen(module_path) + 1;
    if (path_size > MAX_PATH) return;
    std::memcpy(payload, &event, sizeof(event));
    std::memcpy(payload + sizeof(event), &entity_api_succeeded,
        sizeof(entity_api_succeeded));
    std::memcpy(payload + sizeof(event) + sizeof(entity_api_succeeded),
        module_path, path_size);
    AdapterHostServiceThreadCall call{};
    call.host_api = g_host_api;
    call.plugin_id = plugin_id;
    call.input = payload;
    call.input_size = static_cast<uint32_t>(
        sizeof(event) + sizeof(entity_api_succeeded) + path_size);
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
    bool background_service_rejected = false;
    const auto background = g_plugin_service_threads.find(plugin_id);
    if (background != g_plugin_service_threads.end()) {
        AdapterBackgroundServiceThread* state = background->second;
        DWORD wait = state && state->thread
            ? WaitForSingleObject(state->thread, 5000) : WAIT_FAILED;
        if (wait != WAIT_OBJECT_0 && state) {
            InterlockedExchange(&state->stop_requested, 1);
            wait = state->thread
                ? WaitForSingleObject(state->thread, 5000) : WAIT_FAILED;
        }
        background_service_rejected =
            wait == WAIT_OBJECT_0 &&
            InterlockedCompareExchange(&state->terminal_status, 0, 0) ==
                static_cast<LONG>(VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE) &&
            InterlockedCompareExchange(&state->successful_calls, 0, 0) > 0;
        if (wait == WAIT_OBJECT_0) {
            if (state->thread) CloseHandle(state->thread);
            delete state;
            g_plugin_service_threads.erase(background);
        }
    }

    const auto overlay = g_plugin_overlay_handles.find(plugin_id);
    if (overlay == g_plugin_overlay_handles.end())
        return;
    // Leave the first plugin's overlay registered so the worker's mandatory
    // plugin-unloaded host notification must reclaim it.
    if (plugin_id != g_auto_cleanup_plugin_id &&
        !VCSML_OverlayUnregister(g_overlay_host_api, overlay->second))
        return;
    g_plugin_overlay_handles.erase(overlay);
    const uint32_t payload[2] = {
        0xDDCCBBAAu, background_service_rejected ? 1u : 0u
    };
    uint32_t output = 0;
    uint32_t output_size = sizeof(output);
    g_host_api->invoke_service(0x4D4C0003u, payload, sizeof(payload),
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
