#include <modloader/modloader.h>
#include <cstring>
#include <string.h>

namespace {
const char* g_extensions[] = {"dat", nullptr};
const uint64_t kExpectedBehaviour = 0x1122334455667788ull;

const char* GetVersion(modloader_plugin_t*) { return "1.2.3"; }
const char* GetAuthor(modloader_plugin_t*) { return "MolidumLader test fixture"; }
int OnStartup(modloader_plugin_t* data) {
    if (!data || !data->loader || !data->loader->gamepath ||
        !data->loader->CreateSharedData ||
        !data->loader->has_game_started || !data->loader->has_game_loaded) return 1;
    modloader_shdata_t* shared =
        data->loader->CreateSharedData("MolidumLader.LegacyWorker.SharedData");
    if (!shared) return 1;
    shared->type = MODLOADER_SHDATA_INT;
    shared->i = 0x13572468;
    if (data->loader->Log) data->loader->Log("legacy x86 fixture startup log marker");
    return 0;
}
int OnShutdown(modloader_plugin_t* data) {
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
