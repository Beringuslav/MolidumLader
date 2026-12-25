#include <Windows.h>
#include <modloader/modloader.h>

// The original Mod Loader requires GetLoaderVersion, but GetPluginData is
// optional. This fixture intentionally exports no GetPluginData symbol.

extern "C" __declspec(dllexport) void GetLoaderVersion(
    uint8_t* major, uint8_t* minor, uint8_t* revision) {
    if (major) *major = MODLOADER_VERSION_MAJOR;
    if (minor) *minor = MODLOADER_VERSION_MINOR;
    if (revision) *revision = MODLOADER_VERSION_REVISION;
}
