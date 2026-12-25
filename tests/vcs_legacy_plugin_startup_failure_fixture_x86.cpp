#include <Windows.h>
#include <modloader/modloader.h>

namespace {
int OnStartup(modloader_plugin_t* data) {
    if (data && data->loader && data->loader->Log)
        data->loader->Log(
            "legacy startup-failure fixture OnStartup marker: returning 37");
    return 37;
}

int OnShutdown(modloader_plugin_t* data) {
    if (data && data->loader && data->loader->Log)
        data->loader->Log(
            "legacy startup-failure fixture OnShutdown SHOULD NOT RUN");
    return 0;
}
}

extern "C" __declspec(dllexport) void GetLoaderVersion(
    uint8_t* major, uint8_t* minor, uint8_t* revision) {
    if (major) *major = MODLOADER_VERSION_MAJOR;
    if (minor) *minor = MODLOADER_VERSION_MINOR;
    if (revision) *revision = MODLOADER_VERSION_REVISION;
}

extern "C" __declspec(dllexport) void GetPluginData(modloader_plugin_t* data) {
    if (!data) return;
    data->OnStartup = &OnStartup;
    data->OnShutdown = &OnShutdown;
}
