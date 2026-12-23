#include <Windows.h>
#include <modloader/modloader.h>

namespace {
const char* GetVersion(modloader_plugin_t*) { return "1.0"; }
const char* GetAuthor(modloader_plugin_t*) { return "MolidumLader shared-data peer fixture"; }
int OnStartup(modloader_plugin_t* data) {
    if (!data || !data->loader || !data->loader->FindSharedData) return 1;
    HMODULE dependency = GetModuleHandleA("vcs_legacy_plugin_dependency_x86.dll");
    if (!dependency) return 1;
    using DependencyValueFn = int (__cdecl*)();
    const auto dependency_value = reinterpret_cast<DependencyValueFn>(
        GetProcAddress(dependency, "VcsLegacyDependencyValue"));
    if (!dependency_value || dependency_value() != 0x24681357) return 1;
    modloader_shdata_t* shared =
        data->loader->FindSharedData("MolidumLader.LegacyWorker.SharedData");
    return shared && shared->type == MODLOADER_SHDATA_INT &&
        shared->i == 0x13572468 ? 0 : 1;
}
int OnShutdown(modloader_plugin_t*) { return 0; }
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
    data->priority = 36;
}
