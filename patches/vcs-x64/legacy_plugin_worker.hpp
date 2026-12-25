#pragma once
#include <Windows.h>
#include <modloader/modloader.h>
#include <modloader/vcs_bridge/legacy_plugin_protocol.hpp>
#include <modloader/vcs_bridge/legacy_host_api.hpp>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace modloader {
namespace vcs_legacy_plugin {

class LegacyPluginWorkerSession;

using LegacyHostServiceHandler = VCSML_LegacyHostServiceHandler;

class LegacyPluginWorker {
public:
    // Host services are called synchronously from an x86 plugin callback.
    // Handlers must be bounded and must not re-enter this worker session.
    static bool RegisterHostService(uint32_t service_id,
        LegacyHostServiceHandler handler, void* context);
    static void UnregisterHostService(uint32_t service_id);
    static const VCSML_LegacyHostRegistryAPI* GetHostRegistryAPI();
    struct PluginInfo {
        uint8_t major = 0;
        uint8_t minor = 0;
        uint8_t revision = 0;
        int32_t priority = 50;
        uint32_t callback_flags = 0;
        std::string name;
        std::string author;
        std::string version;
        bool metadata_loaded = false;
        bool version_is_null = false;
        bool author_is_null = false;
        std::vector<std::string> extensions;
        std::vector<const char*> extension_pointers;
    };

    static std::shared_ptr<LegacyPluginWorker> Start(
        const std::string& worker_executable,
        const std::string& module_path,
        const std::string& game_path,
        const std::string& plugin_directory,
        const std::string& common_app_data,
        const std::string& local_app_data,
        const std::string& log_file,
        bool log_enabled,
        std::string& error);
    ~LegacyPluginWorker();

    const PluginInfo& GetInfo() const { return info_; }
    const char* GetAuthor();
    const char* GetVersion();
    bool SetPriority(int32_t priority);
    bool FinalizeMetadata();
    static bool FinalizeMetadataForPlugin(modloader_plugin_t* plugin);
    const char** ExtensionTable() { return info_.extension_pointers.empty() ? nullptr : info_.extension_pointers.data(); }
    size_t ExtensionCount() const { return info_.extension_pointers.size(); }

    int Startup();
    int Shutdown();
    int GetBehaviour(modloader_file_t* file);
    int InstallFile(const modloader_file_t* file);
    int ReinstallFile(const modloader_file_t* file);
    int UninstallFile(const modloader_file_t* file);
    void Update();
    bool SetGameState(bool has_game_started, bool has_game_loaded);
    static bool BroadcastGameState(bool has_game_started, bool has_game_loaded);
    void Stop();

    static void Bind(modloader_plugin_t* plugin, const std::shared_ptr<LegacyPluginWorker>& worker);
    static void Unbind(modloader_plugin_t* plugin);
    static bool IsBound(modloader_plugin_t* plugin);

    static const char* ProxyGetAuthor(modloader_plugin_t* plugin);
    static const char* ProxyGetVersion(modloader_plugin_t* plugin);
    static int ProxyStartup(modloader_plugin_t* plugin);
    static int ProxyShutdown(modloader_plugin_t* plugin);
    static int ProxyGetBehaviour(modloader_plugin_t* plugin, modloader_file_t* file);
    static int ProxyInstallFile(modloader_plugin_t* plugin, const modloader_file_t* file);
    static int ProxyReinstallFile(modloader_plugin_t* plugin, const modloader_file_t* file);
    static int ProxyUninstallFile(modloader_plugin_t* plugin, const modloader_file_t* file);
    static void ProxyUpdate(modloader_plugin_t* plugin);

private:
    LegacyPluginWorker() = default;
    bool Request(uint32_t operation, const FileRecord* file,
        const std::string* path, CallbackResult& result);
    bool EnsureMetadata();
    bool BuildFileRecord(const modloader_file_t* file, FileRecord& record,
        std::string& path) const;

    PluginInfo info_;
    std::mutex metadata_mutex_;
    std::shared_ptr<LegacyPluginWorkerSession> session_;
    uint64_t plugin_id_ = 0;
};

} // namespace vcs_legacy_plugin
} // namespace modloader
