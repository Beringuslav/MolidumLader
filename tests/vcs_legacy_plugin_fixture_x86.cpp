#include <Windows.h>
#include <modloader/modloader.h>
#include <modloader/vcs_bridge/legacy_host_api.hpp>
#include <cstring>
#include <string.h>

namespace {
HMODULE g_dependency_module = nullptr;
const char* g_extensions[] = {"dat", nullptr};
const uint64_t kExpectedBehaviour = 0x1122334455667788ull;

struct HostServiceThreadProbe {
    const VCSML_LegacyHostAPI* host_api = nullptr;
    uint32_t status = VCSML_LEGACY_HOST_SERVICE_FAILED;
};

DWORD WINAPI InvokeHostServiceFromPluginThread(void* context) {
    auto* probe = static_cast<HostServiceThreadProbe*>(context);
    if (!probe || !probe->host_api || !probe->host_api->invoke_service)
        return 1;
    const uint32_t input = 0x13572468u;
    uint32_t output = 0;
    uint32_t output_size = sizeof(output);
    probe->status = probe->host_api->invoke_service(
        0x4D4C0001u, &input, sizeof(input), &output, &output_size);
    return 0;
}

LONG g_metadata_callback_order = 0;
bool HasExpectedPluginName(const char* name) {
    return name && std::strstr(name, "vcs_legacy_plugin_fixture_x86") != nullptr;
}
const char* GetVersion(modloader_plugin_t* data) {
    const LONG order = InterlockedIncrement(&g_metadata_callback_order);
    if (data && data->loader && data->loader->Log)
        data->loader->Log("legacy fixture GetVersion callback: name=%s order=%ld",
            data->name ? data->name : "(null)", order);
    if (!data || !HasExpectedPluginName(data->name))
        return "GetVersion saw an invalid plugin name";
    return order == 1 ? "1.2.3" : "duplicate or out-of-order GetVersion callback";
}
const char* GetAuthor(modloader_plugin_t* data) {
    const LONG order = InterlockedIncrement(&g_metadata_callback_order);
    if (data && data->loader && data->loader->Log)
        data->loader->Log("legacy fixture GetAuthor callback: name=%s order=%ld",
            data->name ? data->name : "(null)", order);
    if (!data || !HasExpectedPluginName(data->name))
        return "GetAuthor saw an invalid plugin name";
    return order == 2 ? "MolidumLader test fixture" : "duplicate or out-of-order GetAuthor callback";
}
int OnStartup(modloader_plugin_t* data) {
    if (!data || !data->loader) return 1;
    if (!HasExpectedPluginName(data->name) ||
        !data->author || std::strcmp(data->author, "MolidumLader test fixture") != 0 ||
        !data->version || std::strcmp(data->version, "1.2.3") != 0)
        return 1;
    if (data->loader->Log)
        data->loader->Log("legacy fixture game-state probe: started=%u loaded=%u",
            static_cast<unsigned>(data->loader->has_game_started),
            static_cast<unsigned>(data->loader->has_game_loaded));
    // The host integration test broadcasts the active-game state before
    // invoking OnStartup; verify that both original modloader_t flags arrive.
    if (!data->loader->gamepath || !data->loader->CreateSharedData ||
        data->loader->has_game_started != 1 ||
        data->loader->has_game_loaded != 1) return 1;

    const auto* host_api = reinterpret_cast<const VCSML_LegacyHostAPI*>(
        data->loader->_rsvc);
    const uint32_t service_input = 0x13572468u;
    uint32_t service_output = 0;
    uint32_t service_output_size = 1;
    if (!host_api || host_api->magic != VCSML_LEGACY_HOST_API_MAGIC ||
        host_api->struct_size < sizeof(VCSML_LegacyHostAPI) ||
        host_api->abi_version != VCSML_LEGACY_HOST_API_VERSION ||
        !host_api->invoke_service ||
        host_api->invoke_service(0x4D4C0001u, &service_input,
            sizeof(service_input), &service_output, &service_output_size) !=
            VCSML_LEGACY_HOST_SERVICE_BUFFER_TOO_SMALL ||
        service_output_size != sizeof(service_output))
        return 1;

    service_output_size = sizeof(service_output);
    if (host_api->invoke_service(0x4D4C0001u, &service_input,
            sizeof(service_input), &service_output, &service_output_size) !=
            VCSML_LEGACY_HOST_SERVICE_SUCCESS ||
        service_output_size != sizeof(service_output) ||
        service_output != 0x24681357u)
        return 1;

    HMODULE adapter_module = GetModuleHandleA(
        "vcs_legacy_plugin_adapter_fixture.asi");
    using AdapterValueFn = uint32_t (__cdecl*)();
    const auto adapter_value = adapter_module
        ? reinterpret_cast<AdapterValueFn>(
            GetProcAddress(adapter_module, "VcsLegacyAdapterValue"))
        : nullptr;
    if (!adapter_value || adapter_value() != 0x55667788u)
        return 1;

    // A plugin-created thread must not inherit the callback thread's active
    // plugin identity. Otherwise a late adapter call could be charged to a
    // different plugin whose callback happens to be running at the same time.
    HostServiceThreadProbe thread_probe{host_api};
    HANDLE service_thread = CreateThread(nullptr, 0,
        &InvokeHostServiceFromPluginThread, &thread_probe, 0, nullptr);
    if (!service_thread) return 1;
    const DWORD thread_wait = WaitForSingleObject(service_thread, 5000);
    CloseHandle(service_thread);
    if (thread_wait != WAIT_OBJECT_0 ||
        thread_probe.status != VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE)
        return 1;

    char dependency_path[MAX_PATH]{};
    const DWORD dependency_path_length = GetEnvironmentVariableA(
        "VCSML_LEGACY_DEPENDENCY_PATH", dependency_path, MAX_PATH);
    if (!dependency_path_length || dependency_path_length >= MAX_PATH) return 1;
    g_dependency_module = LoadLibraryA(dependency_path);
    if (!g_dependency_module || GetModuleHandleA(
            "vcs_legacy_plugin_dependency_x86.dll") != g_dependency_module) {
        if (g_dependency_module) FreeLibrary(g_dependency_module);
        g_dependency_module = nullptr;
        return 1;
    }
    using DependencyValueFn = int (__cdecl*)();
    const auto dependency_value = reinterpret_cast<DependencyValueFn>(
        GetProcAddress(g_dependency_module, "VcsLegacyDependencyValue"));
    if (!dependency_value || dependency_value() != 0x24681357) {
        FreeLibrary(g_dependency_module);
        g_dependency_module = nullptr;
        return 1;
    }
    modloader_shdata_t* shared =
        data->loader->CreateSharedData("MolidumLader.LegacyWorker.SharedData");
    if (!shared) return 1;
    shared->type = MODLOADER_SHDATA_INT;
    shared->i = 0x13572468;
    if (data->loader->Log) data->loader->Log("legacy x86 fixture startup log marker");
    return 0;
}
int OnShutdown(modloader_plugin_t* data) {
    if (g_dependency_module) {
        FreeLibrary(g_dependency_module);
        g_dependency_module = nullptr;
    }
    if (data && data->loader && data->loader->FindSharedData &&
        data->loader->DeleteSharedData) {
        modloader_shdata_t* shared =
            data->loader->FindSharedData("MolidumLader.LegacyWorker.SharedData");
        if (shared) data->loader->DeleteSharedData(shared);
    }
    return 0;
}
int GetBehaviour(modloader_plugin_t*, modloader_file_t* file) {
    if (!file || !file->buffer) return MODLOADER_BEHAVIOUR_NO;
    const uint32_t offset = modloader_file_extension_offset(file);
    if (_stricmp(file->buffer + offset, "dat") != 0)
        return MODLOADER_BEHAVIOUR_NO;
    file->behaviour = kExpectedBehaviour;
    return MODLOADER_BEHAVIOUR_YES;
}
int InstallFile(modloader_plugin_t*, const modloader_file_t* file) {
    return file && file->behaviour == kExpectedBehaviour ? 0 : 1;
}
int ReinstallFile(modloader_plugin_t*, const modloader_file_t* file) {
    return file && file->behaviour == kExpectedBehaviour ? 0 : 1;
}
int UninstallFile(modloader_plugin_t*, const modloader_file_t* file) {
    return file && file->behaviour == kExpectedBehaviour ? 0 : 1;
}
void Update(modloader_plugin_t*) {}
}

extern "C" __declspec(dllexport) void GetLoaderVersion(
    uint8_t* major, uint8_t* minor, uint8_t* revision) {
    if (major) *major = MODLOADER_VERSION_MAJOR;
    if (minor) *minor = MODLOADER_VERSION_MINOR;
    if (revision) *revision = MODLOADER_VERSION_REVISION;
}
extern "C" __declspec(dllexport) void GetPluginData(modloader_plugin_t* data) {
    if (!data) return;
    data->GetVersion = &GetVersion;
    data->GetAuthor = &GetAuthor;
    data->OnStartup = &OnStartup;
    data->OnShutdown = &OnShutdown;
    data->GetBehaviour = &GetBehaviour;
    data->InstallFile = &InstallFile;
    data->ReinstallFile = &ReinstallFile;
    data->UninstallFile = &UninstallFile;
    data->Update = &Update;
    data->extable = g_extensions;
    data->extable_len = 1;
    data->priority = 37;
}
