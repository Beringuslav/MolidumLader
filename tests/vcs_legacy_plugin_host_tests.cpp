#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include "legacy_plugin_worker.hpp"
#include <cstdio>
#include <cstring>
#include <string>

using namespace modloader;
using namespace modloader::vcs_legacy_plugin;

namespace {
bool Check(bool value, const char* message) {
    if (!value) std::fprintf(stderr, "legacy plugin worker test failed: %s\n", message);
    return value;
}
}
int main(int argc, char** argv) {
    if (!Check(argc == 3, "expected worker executable and x86 plugin fixture paths"))
        return 1;
    char cwd[MAX_PATH]{};
    if (!Check(GetCurrentDirectoryA(MAX_PATH, cwd) != 0, "could not get current directory"))
        return 1;

    std::string error;
    std::shared_ptr<LegacyPluginWorker> worker = LegacyPluginWorker::Start(
        argv[1], argv[2], cwd, cwd, "", "", error);
    if (!Check(static_cast<bool>(worker), error.empty() ? "worker failed to start" : error.c_str()))
        return 1;

    const LegacyPluginWorker::PluginInfo& info = worker->GetInfo();
    bool okay = Check(info.priority == 37, "plugin priority mismatch") &&
        Check(info.major == MODLOADER_VERSION_MAJOR && info.minor == MODLOADER_VERSION_MINOR,
            "plugin version mismatch") &&
        Check(info.version == "1.2.3", "plugin version string mismatch") &&
        Check(info.author == "MolidumLader test fixture", "plugin author mismatch") &&
        Check((info.callback_flags & (CallbackStartup | CallbackShutdown |
            CallbackGetBehaviour | CallbackInstallFile | CallbackReinstallFile |
            CallbackUninstallFile | CallbackUpdate)) ==
            (CallbackStartup | CallbackShutdown | CallbackGetBehaviour |
            CallbackInstallFile | CallbackReinstallFile | CallbackUninstallFile |
            CallbackUpdate), "original callback table was not preserved") &&
        Check(worker->ExtensionCount() == 1 && worker->ExtensionTable() &&
            std::strcmp(worker->ExtensionTable()[0], "dat") == 0,
            "plugin extension table mismatch");

    modloader_plugin_t proxy{};
    proxy.pThis = &proxy;
    LegacyPluginWorker::Bind(&proxy, worker);
    proxy.GetAuthor = &LegacyPluginWorker::ProxyGetAuthor;
    proxy.GetVersion = &LegacyPluginWorker::ProxyGetVersion;
    proxy.OnStartup = &LegacyPluginWorker::ProxyStartup;
    proxy.OnShutdown = &LegacyPluginWorker::ProxyShutdown;
    proxy.GetBehaviour = &LegacyPluginWorker::ProxyGetBehaviour;
    proxy.InstallFile = &LegacyPluginWorker::ProxyInstallFile;
    proxy.ReinstallFile = &LegacyPluginWorker::ProxyReinstallFile;
    proxy.UninstallFile = &LegacyPluginWorker::ProxyUninstallFile;
    proxy.Update = &LegacyPluginWorker::ProxyUpdate;
    proxy.extable = worker->ExtensionTable();
    proxy.extable_len = worker->ExtensionCount();

    okay = okay && Check(std::strcmp(proxy.GetAuthor(&proxy), info.author.c_str()) == 0,
        "author proxy failed") &&
        Check(std::strcmp(proxy.GetVersion(&proxy), info.version.c_str()) == 0,
            "version proxy failed") &&
        Check(proxy.OnStartup(&proxy) == 0, "OnStartup proxy failed");

    const std::string path = "modloader\\mods\\legacy-fixture\\handled.dat";
    modloader_mod_t parent{};
    parent.id = 1234;
    parent.priority = 50;
    modloader_file_t file{};
    file.buffer = path.c_str();
    file.pos_eos = static_cast<uint8_t>(path.size());
    file.pos_filedir = 16;
    file.pos_filename = static_cast<uint8_t>(path.find_last_of("\\/") + 1);
    file.pos_filext = static_cast<uint8_t>(path.find_last_of('.') + 1);
    file.hash = 0x12345678u;
    file.parent = &parent;
    file.size = 512;
    file.time = 987654321;

    if (okay) {
        const int behaviour = proxy.GetBehaviour(&proxy, &file);
        okay = Check(behaviour == MODLOADER_BEHAVIOUR_YES &&
            file.behaviour == 0x1122334455667788ull,
            "GetBehaviour proxy did not preserve its result and behaviour id");
    }
    if (okay) okay = Check(proxy.InstallFile(&proxy, &file) == 0,
        "InstallFile proxy failed");
    if (okay) okay = Check(proxy.ReinstallFile(&proxy, &file) == 0,
        "ReinstallFile proxy failed");
    if (okay) okay = Check(proxy.UninstallFile(&proxy, &file) == 0,
        "UninstallFile proxy failed");
    if (okay) {
        proxy.Update(&proxy);
        okay = Check(proxy.OnShutdown(&proxy) == 0, "OnShutdown proxy failed");
    }

    LegacyPluginWorker::Unbind(&proxy);
    worker.reset();
    if (okay) std::puts("original Mod Loader x86 plugin worker integration tests passed");
    return okay ? 0 : 1;
}
