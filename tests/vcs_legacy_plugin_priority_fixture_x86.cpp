#include <Windows.h>
#include <modloader/modloader.h>

namespace {
const char* GetVersion(modloader_plugin_t* data) {
    if (data && data->loader && data->loader->Log)
        data->loader->Log("priority fixture GetVersion called for %s with priority %d",
            data->name ? data->name : "(unnamed)", data->priority);
    return "1.0";
}

const char* GetAuthor(modloader_plugin_t* data) {
    if (data && data->loader && data->loader->Log)
        data->loader->Log("priority fixture GetAuthor called for %s with priority %d",
            data->name ? data->name : "(unnamed)", data->priority);
    return "MolidumLader priority fixture";
}

int OnStartup(modloader_plugin_t* data) {
    if (!data || !data->loader || data->priority != 50) return 1;
    if (data->loader->Log)
        data->loader->Log("priority fixture OnStartup called for %s with priority %d",
            data->name ? data->name : "(unnamed)", data->priority);
    return 0;
}

int OnShutdown(modloader_plugin_t* data) {
    if (data && data->loader && data->loader->Log)
        data->loader->Log("priority fixture OnShutdown called for %s",
            data->name ? data->name : "(unnamed)");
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
    data->priority = 0;
    data->GetVersion = &GetVersion;
    data->GetAuthor = &GetAuthor;
    data->OnStartup = &OnStartup;
    data->OnShutdown = &OnShutdown;
}
