#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <Windows.h>
#include <winternl.h>
#include <TlHelp32.h>

#pragma warning(push)
#pragma warning(disable: 4201)
#include <modloader/modloader.h>
#pragma warning(pop)
#include <modloader/vcs_bridge/bridge_protocol.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>
#include <modloader/vcs_bridge/overlay_draw_list.hpp>
#include <modloader/vcs_bridge/entity_api.hpp>
#include <modloader/vcs_bridge/legacy_host_api.hpp>

#include <modloader/vcsfs_shared_api.hpp>
#include <modloader/vcs_x64/iat_patch.hpp>
#include <modloader/vcs_x64/module_path.hpp>
#include <modloader/vcs_x64/vcs_plugin_api.hpp>
#include <modloader/vcs_x64/remote_hook_manager.hpp>
#include <modloader/vcs_x64/engine_dispatcher.hpp>
#include <modloader/vcs_x64/entity_lifecycle_hooks.hpp>
#include <modloader/vcs_x64/overlay_runtime.hpp>
#include <modloader/vcs_x64/overlay_input_router.hpp>
#include <modloader/vcs_x64/overlay_window_input.hpp>
#include <modloader/vcs_x64/overlay_window_subclass.hpp>
#include <modloader/vcs_x64/overlay_draw_list_store.hpp>
#include <modloader/vcs_x64/overlay_texture_store.hpp>
#include <modloader/vcs_x64/overlay_d3d9_renderer.hpp>
#include <modloader/vcs_x64/legacy_overlay_owner_registry.hpp>
#include <d3d9.h>

static_assert(VCSML_ENTITY_KIND_ENTITY ==
    static_cast<uint32_t>(modloader::vcs_x64::ProfiledEntityKind::Entity),
    "x86 entity API kind values must match the VCS target profile");
static_assert(VCSML_ENTITY_KIND_VEHICLE ==
    static_cast<uint32_t>(modloader::vcs_x64::ProfiledEntityKind::Vehicle),
    "x86 vehicle kind value must match the VCS target profile");
static_assert(VCSML_ENTITY_KIND_TRAIN ==
    static_cast<uint32_t>(modloader::vcs_x64::ProfiledEntityKind::Train),
    "x86 train kind value must match the VCS target profile");

#include <intrin.h>

#include <algorithm>
#include <cctype>
#include <deque>
#include <cerrno>
#include <cstdarg>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <limits>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

struct DynamicImport {
    HMODULE caller_module = nullptr;
    std::string symbol;
    ULONG_PTR original = 0;
};

struct ModulePathContext {
    HMODULE module = nullptr;
    std::string game_root;
    std::string translation_directory;
    std::wstring full_path_wide;
    std::wstring game_root_wide;
    std::string module_name;
    // Track every in-root dependency loaded by this module, together with
    // its full path so an unloaded module handle cannot be mistaken for a
    // different DLL later mapped at the same address.
    struct DependentModule {
        HMODULE module = nullptr;
        std::wstring full_path;
    };
    std::vector<DependentModule> dependent_modules;
    SRWLOCK dependent_modules_lock = SRWLOCK_INIT;
    volatile LONG loading = 1;
    bool imports_patched = false;
    bool main_executable = false;
    bool cleo_module = false;
    std::vector<vcsml_iat::Patch> patches;
    SRWLOCK patches_lock = SRWLOCK_INIT;
    std::vector<DynamicImport> dynamic_imports;
    SRWLOCK dynamic_imports_lock = SRWLOCK_INIT;
    VCSPLUGIN_Context vcs_plugin_context{};
};
HMODULE LoadLibraryAWithModuleContext(ModulePathContext* context, LPCSTR path);
HMODULE LoadLibraryWWithModuleContext(ModulePathContext* context, LPCWSTR path);
HMODULE LoadLibraryExAWithModuleContext(
    ModulePathContext* context, LPCSTR path, HANDLE file, DWORD flags);
HMODULE LoadLibraryExWWithModuleContext(
    ModulePathContext* context, LPCWSTR path, HANDLE file, DWORD flags);
ULONG_PTR FindOriginalImport(const ModulePathContext* context, HMODULE module, const char* symbol);
template <typename Function>
Function GetOriginalApi(const ModulePathContext* context, HMODULE module,
                        const char* symbol, Function fallback) {
    const ULONG_PTR original = FindOriginalImport(context, module, symbol);
    return original ? reinterpret_cast<Function>(original) : fallback;
}


class ScopedSrwExclusiveLock {
public:
    explicit ScopedSrwExclusiveLock(SRWLOCK& lock) : lock_(&lock) {
        AcquireSRWLockExclusive(lock_);
    }
    ~ScopedSrwExclusiveLock() {
        ReleaseSRWLockExclusive(lock_);
    }
    ScopedSrwExclusiveLock(const ScopedSrwExclusiveLock&) = delete;
    ScopedSrwExclusiveLock& operator=(const ScopedSrwExclusiveLock&) = delete;
private:
    SRWLOCK* lock_;
};

struct LoadedModule {
    std::string identity;
    HMODULE handle = nullptr;
    ModulePathContext* path_context = nullptr;
    bool pinned_until_process_exit = false;
    bool initialization_completed = true;
};

struct CleoScriptInfo {
    std::string identity;
    std::string relative_game_path;
    std::string full_path;
    std::string translation_directory;
    char version = 0;
    bool is_mission = false;
    std::uint64_t size = 0;
    std::uint64_t time = 0;
};

struct BridgeCallbackRegistration {
    uint64_t token = 0;
    uint32_t callback_id = 0;
    uint32_t max_argument_size = 0;
    uint16_t flags = 0;
};

struct BridgeHookCallbackNotification {
    BridgeCallbackRegistration registration;
    uint32_t signature_id = vcsml_bridge::rpc::HookSignatureInvalid;
    uint16_t argument_count = 0;
    std::vector<unsigned char> arguments;
};

struct BridgeWorker {
    std::string identity;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE process = nullptr;
    HANDLE host_thread = nullptr;
    HANDLE ready_event = nullptr;
    DWORD ready_status = ERROR_GEN_FAILURE;
    std::string game_root;
    std::string module_path;
    std::uint64_t overlay_owner_id = 0;
    std::uint32_t overlay_owner_generation = 1;
    bool initialized = false;
    volatile LONG rpc_v2_enabled = 0;
    volatile LONG shutdown_requested = 0;
    uint64_t rpc_features = 0;
    volatile LONG64 callback_token_counter = 0;
    volatile LONG64 hook_token_counter = 0;
    volatile LONG64 callback_invocation_counter = 0;
    std::vector<BridgeCallbackRegistration> callback_registrations;
    SRWLOCK callback_lock = SRWLOCK_INIT;
    std::deque<BridgeHookCallbackNotification> hook_notification_queue;
    SRWLOCK hook_notification_queue_lock = SRWLOCK_INIT;
    volatile LONG64 hook_notifications_dropped = 0;
    SRWLOCK pipe_write_lock = SRWLOCK_INIT;
};

class ScopedBridgePipeWriteLock {
public:
    explicit ScopedBridgePipeWriteLock(SRWLOCK& lock) : lock_(lock) {
        AcquireSRWLockExclusive(&lock_);
    }

    ~ScopedBridgePipeWriteLock() {
        ReleaseSRWLockExclusive(&lock_);
    }

    ScopedBridgePipeWriteLock(const ScopedBridgePipeWriteLock&) = delete;
    ScopedBridgePipeWriteLock& operator=(const ScopedBridgePipeWriteLock&) = delete;

private:
    SRWLOCK& lock_;
};

modloader_plugin_t* g_plugin = nullptr;
modloader::vcs_x64::RemoteHookManager g_remote_hook_manager;
modloader::vcs_x64::overlay::OverlayRegistry g_overlay_registry;
modloader::vcs_x64::EngineDispatcher g_engine_dispatcher;
modloader::vcs_x64::TargetProfile g_vcs_target_profile{};
modloader::vcs_x64::EntityRegistry g_entity_registry;
modloader::vcs_x64::EntityLifecycleHooks g_entity_lifecycle_hooks(g_entity_registry);
volatile LONG g_vcs_target_profile_valid = 0;
SRWLOCK g_overlay_service_lock = SRWLOCK_INIT;
class OverlayServiceLock {
public:
    OverlayServiceLock() { AcquireSRWLockExclusive(&g_overlay_service_lock); }
    ~OverlayServiceLock() { ReleaseSRWLockExclusive(&g_overlay_service_lock); }
    OverlayServiceLock(const OverlayServiceLock&) = delete;
    OverlayServiceLock& operator=(const OverlayServiceLock&) = delete;
};
modloader::vcs_x64::overlay::DrawListStore g_overlay_draw_list_store;
modloader::vcs_x64::overlay::OverlayTextureStore g_overlay_texture_store;
modloader::vcs_x64::overlay::D3D9OverlayRenderer g_overlay_renderer;
modloader::vcs_x64::overlay::InputEventQueue g_overlay_input_queue;
modloader::vcs_x64::overlay::InputRouter g_overlay_input_router(
    g_overlay_registry, g_overlay_input_queue);
// Separate ID space for VCSML bridge workers; legacy plugin owners use the
// independently synchronized LegacyOverlayOwnerRegistry.
volatile LONG64 g_bridge_overlay_owner_counter = 0;
using LegacyOverlayOwnerState =
    modloader::vcs_x64::LegacyOverlayOwnerState;
modloader::vcs_x64::LegacyOverlayOwnerRegistry g_legacy_overlay_owners;
const VCSML_LegacyHostRegistryAPI* g_legacy_host_registry = nullptr;
bool g_legacy_host_services_registered = false;
modloader::vcs_x64::overlay::WindowInputSubclass g_overlay_window_subclass(
    g_overlay_registry, g_overlay_input_router, &g_engine_dispatcher);
std::string g_game_root;
std::string g_worker_path;
std::vector<LoadedModule> g_loaded_modules;
std::vector<CleoScriptInfo> g_cleo_scripts;
SRWLOCK g_cleo_scripts_lock = SRWLOCK_INIT;
std::vector<ModulePathContext*> g_orphaned_module_path_contexts;
SRWLOCK g_orphaned_module_path_contexts_lock = SRWLOCK_INIT;
struct AsiSearchDirectory { std::string identity; std::string translation_directory; };
std::vector<AsiSearchDirectory> g_asi_search_directories;
SRWLOCK g_asi_search_directories_lock = SRWLOCK_INIT;
ModulePathContext* g_main_exe_context = nullptr;
std::vector<ModulePathContext*> g_module_path_contexts;
std::vector<ModulePathContext*> g_external_cleo_contexts;
ModulePathContext* g_cleo_runtime_context = nullptr;
HMODULE g_cleo_runtime_module = nullptr;
volatile LONG g_cleo_runtime_available = 0;
volatile LONG g_cleo_runtime_version = 0;
volatile LONG g_cleo_has_no_folder = 1;
volatile LONG g_cleo_scan_pending = 1;
void Update(modloader_plugin_t* data);
SRWLOCK g_module_path_context_lock = SRWLOCK_INIT;
std::vector<BridgeWorker*> g_bridge_workers;
volatile LONG g_bridge_counter = 0;
volatile LONG g_vcs_plugin_loaded_count = 0;
HMODULE g_std_vcsasi_process_pin = nullptr;
std::vector<std::string> g_vcs_plugin_candidates;
SRWLOCK g_vcs_plugin_candidates_lock = SRWLOCK_INIT;
bool TryDispatchQueuedRemoteHookNotification(BridgeWorker* worker);
bool StopVcsPluginLoaderThread();
bool PinStdVcsasiUntilProcessExit();
void __cdecl NotifyRemoteHookCallback(
    void* context, uint32_t callback_id, uint64_t callback_token,
    uint16_t policy,
    const modloader::vcs_x64::HookCallbackEvent* event);

const char* g_module_extensions[] = {"asi", "dll", "cleo", "cm", "cs", "cs3", "cs4", "cs5"};
constexpr std::uint64_t kModuleBehaviourMask = 0x0000000100000000ull;
constexpr std::uint64_t kCleoScriptBehaviourMask = 0x0000000200000000ull;

void Log(const char* format, ...) {
    if (!g_plugin || !g_plugin->loader || !g_plugin->loader->vLog) {
        OutputDebugStringA("std.vcsasi: ");
        OutputDebugStringA(format ? format : "(null)");
        OutputDebugStringA("\n");
        return;
    }

    va_list args;
    va_start(args, format);
    g_plugin->loader->vLog(format, args);
    va_end(args);
}

std::string LowerAscii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::string NormalizeRoot(const char* path) {
    if (!path || !path[0]) return {};

    std::string root(path);
    std::replace(root.begin(), root.end(), '/', '\\');
    while (!root.empty() && root.back() == '\\') root.pop_back();
    if (root.empty()) return {};
    root.push_back('\\');
    return root;
}

std::string GetParentDirectory(const std::string& path) {
    std::string normalized(path);
    std::replace(normalized.begin(), normalized.end(), '/', '\\');
    const std::size_t slash = normalized.find_last_of('\\');
    if (slash == std::string::npos) return {};
    if (slash == 2 && normalized.size() >= 3 && normalized[1] == ':')
        return normalized.substr(0, 3);
    return normalized.substr(0, slash);
}

class ScopedCurrentDirectory {
public:
    explicit ScopedCurrentDirectory(const std::string& directory) {
        const DWORD required = GetCurrentDirectoryA(0, nullptr);
        if (!required) return;
        std::vector<char> buffer(required);
        const DWORD length = GetCurrentDirectoryA(required, buffer.data());
        if (!length || length >= required) return;
        previous_.assign(buffer.data(), length);
        active_ = SetCurrentDirectoryA(
            vcsml_module_path::ExtendedLengthPathA(directory).c_str()) != FALSE;
    }

    ~ScopedCurrentDirectory() {
        if (active_) SetCurrentDirectoryA(previous_.c_str());
    }

    bool IsActive() const { return active_; }

private:
    std::string previous_;
    bool active_ = false;
};

bool IsAbsolutePath(const std::string& path) {
    return path.size() >= 3 &&
        ((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && path[2] == '\\';
}

bool NormalizeRelative(const char* input, std::size_t length, std::string& output) {
    output.clear();
    if (!input || length == 0) return false;

    std::size_t position = 0;
    while (position < length) {
        while (position < length && (input[position] == '\\' || input[position] == '/'))
            ++position;

        const std::size_t begin = position;
        while (position < length && input[position] != '\\' && input[position] != '/')
            ++position;

        if (begin == position) continue;

        std::string component(input + begin, position - begin);
        if (component == "." || component.empty()) continue;
        if (component == ".." || component.find(':') != std::string::npos)
            return false;

        component = LowerAscii(std::move(component));
        if (!output.empty()) output.push_back('\\');
        output += component;
    }

    return !output.empty();
}

bool GetRelativeKey(const modloader_file_t* file, std::string& key) {
    if (!file || !file->buffer ||
        (file->flags & MODLOADER_FF_IS_DIRECTORY)) {
        return false;
    }
    const uint32_t path_length = modloader_file_path_length(file);
    const uint32_t relative_offset = modloader_file_mod_relative_offset(file);
    if (relative_offset > path_length) return false;
    const std::size_t length =
        static_cast<std::size_t>(path_length - relative_offset);
    return NormalizeRelative(file->buffer + relative_offset, length, key);
}

bool BuildAbsoluteModPath(const modloader_file_t* file, std::string& path) {
    if (!file || !file->buffer || g_game_root.empty())
        return false;
    const uint32_t path_length = modloader_file_path_length(file);
    if (path_length == 0) return false;
    const std::string stored(file->buffer, path_length);
    if (stored.empty()) return false;

    if (IsAbsolutePath(stored)) {
        path = stored;
        return true;
    }

    std::string validated_relative;
    if (!NormalizeRelative(stored.data(), stored.size(), validated_relative))
        return false;

    std::string relative = stored;
    std::replace(relative.begin(), relative.end(), '/', '\\');
    while (!relative.empty() && relative.front() == '\\')
        relative.erase(relative.begin());

    path = g_game_root + relative;
    return true;
}

bool IsModuleExtension(const std::string& key) {
    const std::size_t slash = key.find_last_of('\\');
    const std::size_t dot = key.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return false;

    const std::string extension = key.substr(dot + 1);
    if (extension == "asi" || extension == "cleo")
        return true;

    // DLL candidates are filtered by PE architecture and named exports in
    // GetBehaviour/InstallFile. This keeps ordinary dependency DLLs inert.
    if (extension == "dll") return true;

    return false;
}

void RecordVcsPluginCandidate(const std::string& module_path) {
    bool added = false;
    std::uint32_t candidate_count = 0;
    AcquireSRWLockExclusive(&g_vcs_plugin_candidates_lock);
    const auto found = std::find(g_vcs_plugin_candidates.begin(),
        g_vcs_plugin_candidates.end(), module_path);
    if (found == g_vcs_plugin_candidates.end()) {
        try {
            g_vcs_plugin_candidates.push_back(module_path);
            added = true;
        } catch (...) {
            // Behaviour discovery must not throw through the original core.
        }
    }
    candidate_count = static_cast<std::uint32_t>((std::min)(
        g_vcs_plugin_candidates.size(),
        static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
    ReleaseSRWLockExclusive(&g_vcs_plugin_candidates_lock);

    if (!added) return;

    // The upstream loader keeps one shared context. A VCSPLUGIN DLL discovered
    // by a later Mod Loader rescan must therefore update the total visible
    // through every already-retained per-module context as well.
    const std::uint32_t loaded_count = static_cast<std::uint32_t>(
        InterlockedCompareExchange(&g_vcs_plugin_loaded_count, 0, 0));
    const std::uint32_t minimum_total =
        loaded_count == (std::numeric_limits<std::uint32_t>::max)()
            ? loaded_count : loaded_count + 1;
    const std::uint32_t total = (std::max)(candidate_count, minimum_total);
    for (const LoadedModule& loaded : g_loaded_modules) {
        if (!loaded.path_context) continue;
        VCSPLUGIN_Context& context = loaded.path_context->vcs_plugin_context;
        if (context.struct_size != sizeof(VCSPLUGIN_Context) ||
            (context.api_version != VCSPLUGIN_API_V2 &&
             context.api_version != VCSPLUGIN_API_V3))
            continue;
        vcsml_vcs_plugin::UpdateTotalCount(context, total);
    }
}

std::uint32_t GetVcsPluginCandidateCount() {
    AcquireSRWLockShared(&g_vcs_plugin_candidates_lock);
    const std::size_t count = g_vcs_plugin_candidates.size();
    ReleaseSRWLockShared(&g_vcs_plugin_candidates_lock);
    return static_cast<std::uint32_t>((std::min)(
        count, static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())));
}

bool IsD3D9Proxy(const std::string& key) {
    const std::size_t slash = key.find_last_of('\\');
    const std::string filename = key.substr(
        slash == std::string::npos ? 0 : slash + 1);
    return filename == "d3d9.dll";
}

bool IsCleoModule(const std::string& key) {
    const std::size_t slash = key.find_last_of('\\');
    const std::size_t dot = key.find_last_of('.');
    return dot != std::string::npos &&
        (slash == std::string::npos || dot > slash) &&
        key.substr(dot + 1) == "cleo";
}

std::string MakeIdentity(const modloader_file_t* file, const std::string& key);

bool GetCleoScriptVersionFromExtension(const std::string& key, char& version) {
    version = 0;
    const std::size_t slash = key.find_last_of('\\');
    const std::size_t dot = key.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return false;
    const std::string extension = LowerAscii(key.substr(dot + 1));
    if (extension == "cs") return true;
    if (extension.size() == 3 && extension.compare(0, 2, "cs") == 0 &&
        extension[2] >= '3' && extension[2] <= '5') {
        version = extension[2];
        return true;
    }
    return false;
}

bool IsCleoScriptExtension(const std::string& key) {
    char version = 0;
    if (GetCleoScriptVersionFromExtension(key, version)) return true;
    const std::size_t slash = key.find_last_of('\\');
    const std::size_t dot = key.find_last_of('.');
    return dot != std::string::npos &&
        (slash == std::string::npos || dot > slash) &&
        LowerAscii(key.substr(dot + 1)) == "cm";
}

bool BuildCleoScriptInfo(
    const modloader_file_t* file, const std::string& key, CleoScriptInfo& info) {
    if (!file || !IsCleoScriptExtension(key)) return false;
    std::string absolute_path;
    std::string root;
    if (!BuildAbsoluteModPath(file, absolute_path) ||
        !vcsml_module_path::FullPathA(absolute_path, info.full_path) ||
        !vcsml_module_path::FullPathA(g_game_root, root))
        return false;
    while (root.size() > 3 && root.back() == '\\') root.pop_back();
    std::replace(info.full_path.begin(), info.full_path.end(), '/', '\\');
    std::replace(root.begin(), root.end(), '/', '\\');
    if (!vcsml_module_path::IsWithinRoot(info.full_path, root)) return false;
    info.relative_game_path = info.full_path.substr(root.size() + 1);
    info.identity = MakeIdentity(file, key);
    info.size = file->size;
    info.time = file->time;
    GetCleoScriptVersionFromExtension(key, info.version);

    const std::string normalized = LowerAscii(info.relative_game_path);
    std::size_t cleo_component = std::string::npos;
    std::size_t component_start = 0;
    while (component_start < normalized.size()) {
        const std::size_t component_end = normalized.find('\\', component_start);
        const std::size_t end = component_end == std::string::npos
            ? normalized.size() : component_end;
        if (normalized.compare(component_start, end - component_start, "cleo") == 0) {
            cleo_component = component_start;
            break;
        }
        if (component_end == std::string::npos) break;
        component_start = component_end + 1;
    }

    const std::size_t dot = key.find_last_of('.');
    const std::string extension = dot == std::string::npos
        ? std::string() : LowerAscii(key.substr(dot + 1));
    info.is_mission = extension == "cm";
    if (cleo_component != std::string::npos) {
        std::string prefix = info.relative_game_path.substr(0, cleo_component);
        while (!prefix.empty() && prefix.back() == '\\') prefix.pop_back();
        info.translation_directory = prefix.empty()
            ? root : root + "\\" + prefix;
        std::string below_cleo = info.relative_game_path.substr(cleo_component + 4);
        if (!below_cleo.empty() && below_cleo.front() == '\\')
            below_cleo.erase(below_cleo.begin());
        if (below_cleo.find('\\') != std::string::npos)
            info.is_mission = true;
    } else {
        info.translation_directory = vcsml_module_path::ParentDirectory(info.full_path);
    }
    return !info.identity.empty() && !info.translation_directory.empty();
}

bool RegisterCleoScript(const CleoScriptInfo& info) {
    if (info.identity.empty()) return false;
    AcquireSRWLockExclusive(&g_cleo_scripts_lock);
    try {
        const auto found = std::find_if(g_cleo_scripts.begin(), g_cleo_scripts.end(),
            [&info](const CleoScriptInfo& entry) { return entry.identity == info.identity; });
        if (found != g_cleo_scripts.end()) *found = info;
        else g_cleo_scripts.push_back(info);
    } catch (...) {
        ReleaseSRWLockExclusive(&g_cleo_scripts_lock);
        return false;
    }
    ReleaseSRWLockExclusive(&g_cleo_scripts_lock);
    return true;
}

bool UnregisterCleoScript(const std::string& identity) {
    AcquireSRWLockExclusive(&g_cleo_scripts_lock);
    const auto found = std::find_if(g_cleo_scripts.begin(), g_cleo_scripts.end(),
        [&identity](const CleoScriptInfo& entry) { return entry.identity == identity; });
    const bool removed = found != g_cleo_scripts.end();
    if (removed) g_cleo_scripts.erase(found);
    ReleaseSRWLockExclusive(&g_cleo_scripts_lock);
    return removed;
}

std::vector<CleoScriptInfo> SnapshotCleoScripts() {
    std::vector<CleoScriptInfo> scripts;
    AcquireSRWLockShared(&g_cleo_scripts_lock);
    try { scripts = g_cleo_scripts; }
    catch (...) { scripts.clear(); }
    ReleaseSRWLockShared(&g_cleo_scripts_lock);
    return scripts;
}

bool IsReservedLoaderModule(const std::string& key) {
    const std::size_t slash = key.find_last_of('\\');
    const std::string filename = key.substr(
        slash == std::string::npos ? 0 : slash + 1);

    return filename == "modloader.asi" ||
           filename == "modloader.dll" ||
           filename == "cleo.asi" ||
           filename == "iii.cleo.asi" ||
           filename == "vc.cleo.asi";
}

bool IsIncompatibleModule(const std::string& key, std::uint64_t size) {
    struct IncompatibleModule {
        const char* filename;
        std::uint64_t size;
    };
    // Preserve the original std.asi path-translator compatibility exceptions.
    // These are exact legacy binary-size signatures, not blanket filename bans.
    static const IncompatibleModule incompatible[] = {
        {"ragdoll.asi", 198656},
        {"normalmap.asi", 83456},
        {"outfit.asi", 88064},
        {"colormod.asi", 111104},
        {"dof.asi", 110592},
        {"bullet.asi", 97280},
        {"google.asi", 112128},
        {"airlimit.asi", 79872},
        {"killlog.asi", 98816},
        {"weaponlimit.asi", 99840},
        {"maplimit.asi", 50688},
        {"gta_iv_hud.asi", 50688},
        {"handlingadder.asi", 55296}
    };

    const std::size_t slash = key.find_last_of('\\');
    const std::string filename = key.substr(
        slash == std::string::npos ? 0 : slash + 1);
    for (const IncompatibleModule& entry : incompatible) {
        if (filename == entry.filename && size == entry.size)
            return true;
    }
    return false;
}


bool IsModuleStillLoaded(HMODULE module);
bool IsSameLoadedModulePath(HMODULE module, const std::wstring& expected_path);

bool ContextOwnsModule(const ModulePathContext* context, HMODULE module) {
    if (!context || !module) return false;
    if (context->module == module) {
        return context->full_path_wide.empty() ||
            IsSameLoadedModulePath(module, context->full_path_wide);
    }

    auto* mutable_context = const_cast<ModulePathContext*>(context);
    std::wstring expected_path;
    bool found_module = false;
    AcquireSRWLockShared(&mutable_context->dependent_modules_lock);
    const auto found = std::find_if(context->dependent_modules.begin(),
        context->dependent_modules.end(),
        [module](const ModulePathContext::DependentModule& entry) {
            return entry.module == module;
        });
    if (found != context->dependent_modules.end()) {
        found_module = true;
        try {
            expected_path = found->full_path;
        } catch (...) {
            ReleaseSRWLockShared(&mutable_context->dependent_modules_lock);
            return false;
        }
    }
    ReleaseSRWLockShared(&mutable_context->dependent_modules_lock);
    if (!found_module) return false;
    return expected_path.empty() || IsSameLoadedModulePath(module, expected_path);
}

bool RecordDependentModule(
    ModulePathContext* context, HMODULE module,
    const wchar_t* full_path = nullptr, std::size_t full_path_length = 0) {
    if (!context || !module) return false;

    std::wstring resolved_path;
    try {
        if (full_path && full_path_length) {
            resolved_path.assign(full_path, full_path_length);
        } else {
            std::vector<wchar_t> path(32768);
            const DWORD length = GetModuleFileNameW(
                module, path.data(), static_cast<DWORD>(path.size()));
            if (length && length < path.size())
                resolved_path.assign(path.data(), length);
        }
    } catch (...) {
        // DLL notifications run inside the loader. Never allow an allocation
        // failure to propagate as a C++ exception through the Windows callback.
        return false;
    }

    AcquireSRWLockExclusive(&context->dependent_modules_lock);
    const auto found = std::find_if(context->dependent_modules.begin(),
        context->dependent_modules.end(),
        [module](const ModulePathContext::DependentModule& entry) {
            return entry.module == module;
        });
    if (found != context->dependent_modules.end()) {
        if (!resolved_path.empty()) {
            try {
                found->full_path = std::move(resolved_path);
            } catch (...) {
                ReleaseSRWLockExclusive(&context->dependent_modules_lock);
                return false;
            }
        }
        ReleaseSRWLockExclusive(&context->dependent_modules_lock);
        return true;
    }

    try {
        context->dependent_modules.push_back(
            ModulePathContext::DependentModule{module, std::move(resolved_path)});
    } catch (...) {
        ReleaseSRWLockExclusive(&context->dependent_modules_lock);
        return false;
    }
    ReleaseSRWLockExclusive(&context->dependent_modules_lock);
    return true;
}

void RemoveDependentModule(ModulePathContext* context, HMODULE module) {
    if (!context || !module) return;
    AcquireSRWLockExclusive(&context->dependent_modules_lock);
    context->dependent_modules.erase(
        std::remove_if(context->dependent_modules.begin(),
            context->dependent_modules.end(),
            [module](const ModulePathContext::DependentModule& entry) {
                return entry.module == module;
            }),
        context->dependent_modules.end());
    ReleaseSRWLockExclusive(&context->dependent_modules_lock);
}
ModulePathContext* FindModulePathContext(
    const void* caller_address, HMODULE* caller_module_out = nullptr) {
    if (!caller_address) return nullptr;
    HMODULE caller_module = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(caller_address), &caller_module))
        return nullptr;
    if (caller_module_out) *caller_module_out = caller_module;

    ModulePathContext* result = nullptr;
    AcquireSRWLockShared(&g_module_path_context_lock);
    for (ModulePathContext* context : g_module_path_contexts) {
        if (ContextOwnsModule(context, caller_module)) {
            result = context;
            break;
        }
    }
    ReleaseSRWLockShared(&g_module_path_context_lock);
    return result;
}

bool IsModuleLoading(const ModulePathContext* context) {
    return context && InterlockedCompareExchange(
        const_cast<volatile LONG*>(&context->loading), 0, 0) != 0;
}

bool CanTranslatePathA(const ModulePathContext* context, LPCSTR path) {
    if (!context || !path) return false;
    if (!IsModuleLoading(context)) return true;
    return vcsml_module_path::IsAbsolute(
        vcsml_module_path::NormalizeSeparators(path));
}

bool CanTranslatePathW(const ModulePathContext* context, LPCWSTR path) {
    if (!context || !path) return false;
    if (!IsModuleLoading(context)) return true;
    const std::wstring value(path);
    if (!value.empty() && (value[0] == L'\\' || value[0] == L'/'))
        return true;
    return value.size() >= 3 &&
        ((value[0] >= L'A' && value[0] <= L'Z') ||
         (value[0] >= L'a' && value[0] <= L'z')) &&
        value[1] == L':' && (value[2] == L'\\' || value[2] == L'/');
}

bool RegisterAsiSearchDirectory(const std::string& identity,
                                const std::string& translation_directory) {
    if (identity.empty() || translation_directory.empty()) return false;
    AcquireSRWLockExclusive(&g_asi_search_directories_lock);
    try {
        g_asi_search_directories.erase(
            std::remove_if(g_asi_search_directories.begin(), g_asi_search_directories.end(),
                [&identity](const AsiSearchDirectory& entry) {
                    return entry.identity == identity;
                }),
            g_asi_search_directories.end());
        g_asi_search_directories.push_back({identity, translation_directory});
    } catch (...) {
        ReleaseSRWLockExclusive(&g_asi_search_directories_lock);
        return false;
    }
    ReleaseSRWLockExclusive(&g_asi_search_directories_lock);
    return true;
}

void UnregisterAsiSearchDirectory(const std::string& identity) {
    if (identity.empty()) return;
    AcquireSRWLockExclusive(&g_asi_search_directories_lock);
    g_asi_search_directories.erase(
        std::remove_if(g_asi_search_directories.begin(), g_asi_search_directories.end(),
            [&identity](const AsiSearchDirectory& entry) {
                return entry.identity == identity;
            }),
        g_asi_search_directories.end());
    ReleaseSRWLockExclusive(&g_asi_search_directories_lock);
}

std::vector<std::string> SnapshotAsiSearchDirectories() {
    std::vector<std::string> directories;
    AcquireSRWLockShared(&g_asi_search_directories_lock);
    try {
        directories.reserve(g_asi_search_directories.size());
        for (const AsiSearchDirectory& entry : g_asi_search_directories)
            directories.push_back(entry.translation_directory);
    } catch (...) {
        directories.clear();
    }
    ReleaseSRWLockShared(&g_asi_search_directories_lock);
    return directories;
}

bool ResolveExistingCleoScriptPathA(
    const std::string& game_root, LPCSTR requested, std::string& resolved) {
    if (!requested || !requested[0]) return false;
    const std::vector<CleoScriptInfo> scripts = SnapshotCleoScripts();
    for (const CleoScriptInfo& script : scripts) {
        std::string candidate;
        if (vcsml_module_path::ResolveExistingA(
                game_root, script.translation_directory, requested, candidate)) {
            resolved = std::move(candidate);
            return true;
        }
    }
    return false;
}

bool ResolveExistingCleoScriptPathW(
    const std::string& game_root, LPCWSTR requested, std::wstring& resolved) {
    if (!requested || !requested[0]) return false;
    const std::vector<CleoScriptInfo> scripts = SnapshotCleoScripts();
    for (const CleoScriptInfo& script : scripts) {
        std::wstring candidate;
        if (vcsml_module_path::ResolveExistingW(
                game_root, script.translation_directory, requested, candidate)) {
            resolved = std::move(candidate);
            return true;
        }
    }
    return false;
}

bool ResolveExistingPathA(
    const ModulePathContext* context, LPCSTR requested, std::string& resolved) {
    if (!context || !requested || !requested[0]) return false;
    if (!context->main_executable) {
        if (context->cleo_module) {
            if (ResolveExistingCleoScriptPathA(context->game_root, requested, resolved))
                return true;
            const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
            return vcsml_module_path::ResolveExistingInSearchOrderA(
                context->game_root, directories, requested, resolved);
        }
        return vcsml_module_path::ResolveExistingA(
            context->game_root, context->translation_directory, requested, resolved);
    }
    if (vcsml_module_path::ResolveExistingA(
            context->game_root, context->game_root, requested, resolved))
        return true;
    const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
    if (vcsml_module_path::ResolveExistingInSearchOrderA(
            context->game_root, directories, requested, resolved))
        return true;
    return ResolveExistingCleoScriptPathA(context->game_root, requested, resolved);
}

bool ResolveExistingPathW(
    const ModulePathContext* context, LPCWSTR requested, std::wstring& resolved) {
    if (!context || !requested || !requested[0]) return false;
    if (!context->main_executable) {
        if (context->cleo_module) {
            if (ResolveExistingCleoScriptPathW(context->game_root, requested, resolved))
                return true;
            const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
            return vcsml_module_path::ResolveExistingInSearchOrderW(
                context->game_root, directories, requested, resolved);
        }
        return vcsml_module_path::ResolveExistingW(
            context->game_root, context->translation_directory, requested, resolved);
    }
    if (vcsml_module_path::ResolveExistingW(
            context->game_root, context->game_root, requested, resolved))
        return true;
    const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
    if (vcsml_module_path::ResolveExistingInSearchOrderW(
            context->game_root, directories, requested, resolved))
        return true;
    return ResolveExistingCleoScriptPathW(context->game_root, requested, resolved);
}

bool ShouldUseCallerModuleForGetModuleFileName(
    const ModulePathContext* context, HMODULE requested_module,
    HMODULE caller_module) {
    if (!context || !context->module || requested_module ||
        caller_module != context->module)
        return false;

    // Preserve the original std.asi compatibility workaround for these two
    // legacy plugins: a NULL module handle means the plugin itself, not the
    // VCS executable. All other modules keep the Win32 API's normal meaning.
    return context->module_name == "shell.asi" ||
        context->module_name == "render.asi";
}

void RegisterModulePathContext(ModulePathContext* context) {
    if (!context) return;
    AcquireSRWLockExclusive(&g_module_path_context_lock);
    g_module_path_contexts.push_back(context);
    ReleaseSRWLockExclusive(&g_module_path_context_lock);
}

void UnregisterModulePathContext(ModulePathContext* context) {
    if (!context) return;
    AcquireSRWLockExclusive(&g_module_path_context_lock);
    const auto found = std::find(g_module_path_contexts.begin(),
        g_module_path_contexts.end(), context);
    if (found != g_module_path_contexts.end())
        g_module_path_contexts.erase(found);
    ReleaseSRWLockExclusive(&g_module_path_context_lock);
}

void SetModulePathContextModule(ModulePathContext* context, HMODULE module) {
    if (!context) return;
    AcquireSRWLockExclusive(&g_module_path_context_lock);
    context->module = module;
    ReleaseSRWLockExclusive(&g_module_path_context_lock);
    RecordDependentModule(context, module,
        context->full_path_wide.c_str(), context->full_path_wide.size());
}

__declspec(noinline) DWORD WINAPI RedirectGetModuleFileNameA(
    HMODULE module, LPSTR filename, DWORD size) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    if (ShouldUseCallerModuleForGetModuleFileName(context, module, caller_module))
        module = context->module;
    return ::GetModuleFileNameA(module, filename, size);
}

__declspec(noinline) DWORD WINAPI RedirectGetModuleFileNameW(
    HMODULE module, LPWSTR filename, DWORD size) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    if (ShouldUseCallerModuleForGetModuleFileName(context, module, caller_module))
        module = context->module;
    return ::GetModuleFileNameW(module, filename, size);
}

// Match the original std.asi behavior: module-owned SetCurrentDirectory
// calls remain process-relative. Later file-path redirects incorporate the
// resulting current directory below the module's translation directory.
__declspec(noinline) BOOL WINAPI RedirectSetCurrentDirectoryA(LPCSTR path) {
    return ::SetCurrentDirectoryA(path);
}

__declspec(noinline) BOOL WINAPI RedirectSetCurrentDirectoryW(LPCWSTR path) {
    return ::SetCurrentDirectoryW(path);
}

__declspec(noinline) HANDLE WINAPI RedirectCreateFileA(
    LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
    DWORD creation, DWORD flags, HANDLE template_file) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HANDLE (WINAPI *)(LPCSTR, DWORD, DWORD,
        LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    Function original = GetOriginalApi(context, caller_module, "CreateFileA", &::CreateFileA);
    std::string resolved;
    bool mapped = false;
    if (CanTranslatePathA(context, path)) {
        if (context->main_executable &&
            (creation == OPEN_EXISTING || creation == TRUNCATE_EXISTING ||
             creation == OPEN_ALWAYS)) {
            mapped = ResolveExistingPathA(context, path, resolved);
            if (!mapped && creation == OPEN_ALWAYS)
                mapped = vcsml_module_path::ResolveCreatePathA(
                    context->game_root, context->game_root, path, creation, resolved);
        } else {
            const std::string& directory = context->main_executable
                ? context->game_root : context->translation_directory;
            mapped = vcsml_module_path::ResolveCreatePathA(
                context->game_root, directory, path, creation, resolved);
        }
    }
    if (mapped)
        return original(vcsml_module_path::ExtendedLengthPathA(resolved).c_str(),
            access, share, security, creation, flags, template_file);
    return original(path, access, share, security, creation, flags, template_file);
}

__declspec(noinline) HANDLE WINAPI RedirectCreateFileW(
    LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
    DWORD creation, DWORD flags, HANDLE template_file) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HANDLE (WINAPI *)(LPCWSTR, DWORD, DWORD,
        LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    Function original = GetOriginalApi(context, caller_module, "CreateFileW", &::CreateFileW);
    std::wstring resolved;
    bool mapped = false;
    if (CanTranslatePathW(context, path)) {
        if (context->main_executable &&
            (creation == OPEN_EXISTING || creation == TRUNCATE_EXISTING ||
             creation == OPEN_ALWAYS)) {
            mapped = ResolveExistingPathW(context, path, resolved);
            if (!mapped && creation == OPEN_ALWAYS)
                mapped = vcsml_module_path::ResolveCreatePathW(
                    context->game_root, context->game_root, path, creation, resolved);
        } else {
            const std::string& directory = context->main_executable
                ? context->game_root : context->translation_directory;
            mapped = vcsml_module_path::ResolveCreatePathW(
                context->game_root, directory, path, creation, resolved);
        }
    }
    if (mapped)
        return original(vcsml_module_path::ExtendedLengthPathW(resolved).c_str(),
            access, share, security, creation, flags, template_file);
    return original(path, access, share, security, creation, flags, template_file);
}


__declspec(noinline) BOOL WINAPI RedirectDeleteFileA(LPCSTR path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (CanTranslatePathA(context, path)) {
        const bool mapped = ResolveExistingPathA(context, path, resolved);
        if (mapped) return ::DeleteFileA(vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    }
    return ::DeleteFileA(path);
}

__declspec(noinline) BOOL WINAPI RedirectDeleteFileW(LPCWSTR path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (CanTranslatePathW(context, path)) {
        const bool mapped = ResolveExistingPathW(context, path, resolved);
        if (mapped) return ::DeleteFileW(vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    }
    return ::DeleteFileW(path);
}

__declspec(noinline) BOOL WINAPI RedirectCopyFileA(
    LPCSTR existing, LPCSTR target, BOOL fail_if_exists) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string source, destination;
    LPCSTR actual_source = existing;
    LPCSTR actual_destination = target;
    if (CanTranslatePathA(context, existing)) {
        const bool mapped = ResolveExistingPathA(context, existing, source);
        if (mapped) actual_source = source.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildOutputCandidateA(
            context->game_root, context->translation_directory, target, destination))
        actual_destination = destination.c_str();
    const std::string extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathA(actual_source) : std::string();
    const std::string extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathA(actual_destination) : std::string();
    return ::CopyFileA(actual_source ? extended_source.c_str() : nullptr,
                       actual_destination ? extended_destination.c_str() : nullptr,
                       fail_if_exists);
}

__declspec(noinline) BOOL WINAPI RedirectCopyFileW(
    LPCWSTR existing, LPCWSTR target, BOOL fail_if_exists) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring source, destination;
    LPCWSTR actual_source = existing;
    LPCWSTR actual_destination = target;
    if (CanTranslatePathW(context, existing)) {
        const bool mapped = ResolveExistingPathW(context, existing, source);
        if (mapped) actual_source = source.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildOutputCandidateW(
            context->game_root, context->translation_directory, target, destination))
        actual_destination = destination.c_str();
    const std::wstring extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathW(actual_source) : std::wstring();
    const std::wstring extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathW(actual_destination) : std::wstring();
    return ::CopyFileW(actual_source ? extended_source.c_str() : nullptr,
                       actual_destination ? extended_destination.c_str() : nullptr,
                       fail_if_exists);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileA(LPCSTR existing, LPCSTR target) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string source, destination;
    LPCSTR actual_source = existing;
    LPCSTR actual_destination = target;
    if (CanTranslatePathA(context, existing)) {
        const bool mapped = ResolveExistingPathA(context, existing, source);
        if (mapped) actual_source = source.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildOutputCandidateA(
            context->game_root, context->translation_directory, target, destination))
        actual_destination = destination.c_str();
    const std::string extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathA(actual_source) : std::string();
    const std::string extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathA(actual_destination) : std::string();
    return ::MoveFileA(actual_source ? extended_source.c_str() : nullptr,
                       actual_destination ? extended_destination.c_str() : nullptr);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileW(LPCWSTR existing, LPCWSTR target) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring source, destination;
    LPCWSTR actual_source = existing;
    LPCWSTR actual_destination = target;
    if (CanTranslatePathW(context, existing)) {
        const bool mapped = ResolveExistingPathW(context, existing, source);
        if (mapped) actual_source = source.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildOutputCandidateW(
            context->game_root, context->translation_directory, target, destination))
        actual_destination = destination.c_str();
    const std::wstring extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathW(actual_source) : std::wstring();
    const std::wstring extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathW(actual_destination) : std::wstring();
    return ::MoveFileW(actual_source ? extended_source.c_str() : nullptr,
                       actual_destination ? extended_destination.c_str() : nullptr);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileExA(
    LPCSTR existing, LPCSTR target, DWORD flags) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string source, destination;
    LPCSTR actual_source = existing;
    LPCSTR actual_destination = target;
    if (CanTranslatePathA(context, existing)) {
        const bool mapped = ResolveExistingPathA(context, existing, source);
        if (mapped) actual_source = source.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildOutputCandidateA(
            context->game_root, context->translation_directory, target, destination))
        actual_destination = destination.c_str();
    const std::string extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathA(actual_source) : std::string();
    const std::string extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathA(actual_destination) : std::string();
    return ::MoveFileExA(actual_source ? extended_source.c_str() : nullptr,
                         actual_destination ? extended_destination.c_str() : nullptr, flags);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileExW(
    LPCWSTR existing, LPCWSTR target, DWORD flags) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring source, destination;
    LPCWSTR actual_source = existing;
    LPCWSTR actual_destination = target;
    if (CanTranslatePathW(context, existing)) {
        const bool mapped = ResolveExistingPathW(context, existing, source);
        if (mapped) actual_source = source.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildOutputCandidateW(
            context->game_root, context->translation_directory, target, destination))
        actual_destination = destination.c_str();
    const std::wstring extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathW(actual_source) : std::wstring();
    const std::wstring extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathW(actual_destination) : std::wstring();
    return ::MoveFileExW(actual_source ? extended_source.c_str() : nullptr,
                         actual_destination ? extended_destination.c_str() : nullptr, flags);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileA(
    LPCSTR path, LPWIN32_FIND_DATAA find_data) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HANDLE (WINAPI *)(LPCSTR, LPWIN32_FIND_DATAA);
    Function original = GetOriginalApi(context, caller_module, "FindFirstFileA", &::FindFirstFileA);
    if (!CanTranslatePathA(context, path)) return original(path, find_data);

    if (context->main_executable) {
        HANDLE base_result = original(path, find_data);
        if (base_result != INVALID_HANDLE_VALUE) return base_result;
        const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
        for (const std::string& directory : directories) {
            std::string candidate;
            if (!vcsml_module_path::BuildSearchPatternA(
                    context->game_root, directory, path, candidate))
                continue;
            HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathA(candidate).c_str(), find_data);
            if (redirected != INVALID_HANDLE_VALUE) return redirected;
        }
        return INVALID_HANDLE_VALUE;
    }

    std::string candidate;
    if (vcsml_module_path::BuildSearchPatternA(
            context->game_root, context->translation_directory, path, candidate)) {
        HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathA(candidate).c_str(), find_data);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return original(path, find_data);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileW(
    LPCWSTR path, LPWIN32_FIND_DATAW find_data) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HANDLE (WINAPI *)(LPCWSTR, LPWIN32_FIND_DATAW);
    Function original = GetOriginalApi(context, caller_module, "FindFirstFileW", &::FindFirstFileW);
    if (!CanTranslatePathW(context, path)) return original(path, find_data);

    if (context->main_executable) {
        HANDLE base_result = original(path, find_data);
        if (base_result != INVALID_HANDLE_VALUE) return base_result;
        const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
        for (const std::string& directory : directories) {
            std::wstring candidate;
            if (!vcsml_module_path::BuildSearchPatternW(
                    context->game_root, directory, path, candidate))
                continue;
            HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathW(candidate).c_str(), find_data);
            if (redirected != INVALID_HANDLE_VALUE) return redirected;
        }
        return INVALID_HANDLE_VALUE;
    }

    std::wstring candidate;
    if (vcsml_module_path::BuildSearchPatternW(
            context->game_root, context->translation_directory, path, candidate)) {
        HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathW(candidate).c_str(), find_data);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return original(path, find_data);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileExA(
    LPCSTR path, FINDEX_INFO_LEVELS info_level, LPVOID find_data,
    FINDEX_SEARCH_OPS search_op, LPVOID search_filter, DWORD flags) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HANDLE (WINAPI *)(LPCSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
    Function original = GetOriginalApi(context, caller_module, "FindFirstFileExA", &::FindFirstFileExA);
    if (!CanTranslatePathA(context, path)) return original(path, info_level, find_data, search_op, search_filter, flags);

    if (context->main_executable) {
        HANDLE base_result = original(path, info_level, find_data, search_op, search_filter, flags);
        if (base_result != INVALID_HANDLE_VALUE) return base_result;
        const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
        for (const std::string& directory : directories) {
            std::string candidate;
            if (!vcsml_module_path::BuildSearchPatternA(
                    context->game_root, directory, path, candidate))
                continue;
            HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathA(candidate).c_str(),
                    info_level, find_data, search_op, search_filter, flags);
            if (redirected != INVALID_HANDLE_VALUE) return redirected;
        }
        return INVALID_HANDLE_VALUE;
    }

    std::string candidate;
    if (vcsml_module_path::BuildSearchPatternA(
            context->game_root, context->translation_directory, path, candidate)) {
        HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathA(candidate).c_str(),
                    info_level, find_data, search_op, search_filter, flags);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return original(path, info_level, find_data, search_op, search_filter, flags);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileExW(
    LPCWSTR path, FINDEX_INFO_LEVELS info_level, LPVOID find_data,
    FINDEX_SEARCH_OPS search_op, LPVOID search_filter, DWORD flags) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HANDLE (WINAPI *)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
    Function original = GetOriginalApi(context, caller_module, "FindFirstFileExW", &::FindFirstFileExW);
    if (!CanTranslatePathW(context, path)) return original(path, info_level, find_data, search_op, search_filter, flags);

    if (context->main_executable) {
        HANDLE base_result = original(path, info_level, find_data, search_op, search_filter, flags);
        if (base_result != INVALID_HANDLE_VALUE) return base_result;
        const std::vector<std::string> directories = SnapshotAsiSearchDirectories();
        for (const std::string& directory : directories) {
            std::wstring candidate;
            if (!vcsml_module_path::BuildSearchPatternW(
                    context->game_root, directory, path, candidate))
                continue;
            HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathW(candidate).c_str(),
                    info_level, find_data, search_op, search_filter, flags);
            if (redirected != INVALID_HANDLE_VALUE) return redirected;
        }
        return INVALID_HANDLE_VALUE;
    }

    std::wstring candidate;
    if (vcsml_module_path::BuildSearchPatternW(
            context->game_root, context->translation_directory, path, candidate)) {
        HANDLE redirected = original(vcsml_module_path::ExtendedLengthPathW(candidate).c_str(),
                    info_level, find_data, search_op, search_filter, flags);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return original(path, info_level, find_data, search_op, search_filter, flags);
}

__declspec(noinline) DWORD WINAPI RedirectGetFileAttributesA(LPCSTR path) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = DWORD (WINAPI *)(LPCSTR);
    Function original = GetOriginalApi(context, caller_module, "GetFileAttributesA", &::GetFileAttributesA);
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved))
        return original(vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return original(path);
}

__declspec(noinline) DWORD WINAPI RedirectGetFileAttributesW(LPCWSTR path) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = DWORD (WINAPI *)(LPCWSTR);
    Function original = GetOriginalApi(context, caller_module, "GetFileAttributesW", &::GetFileAttributesW);
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved))
        return original(vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return original(path);
}

__declspec(noinline) BOOL WINAPI RedirectGetFileAttributesExA(
    LPCSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID information) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = BOOL (WINAPI *)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
    Function original = GetOriginalApi(context, caller_module, "GetFileAttributesExA", &::GetFileAttributesExA);
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved))
        return original(vcsml_module_path::ExtendedLengthPathA(resolved).c_str(), level, information);
    return original(path, level, information);
}

__declspec(noinline) BOOL WINAPI RedirectGetFileAttributesExW(
    LPCWSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID information) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = BOOL (WINAPI *)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
    Function original = GetOriginalApi(context, caller_module, "GetFileAttributesExW", &::GetFileAttributesExW);
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved))
        return original(vcsml_module_path::ExtendedLengthPathW(resolved).c_str(), level, information);
    return original(path, level, information);
}

bool ResolveLoadLibraryFallbackA(
    ModulePathContext* context, LPCSTR path, std::string& resolved) {

    if (!CanTranslatePathA(context, path) || !path || !path[0]) return false;
    const std::string normalized = vcsml_module_path::NormalizeSeparators(path);
    const bool absolute = vcsml_module_path::IsAbsolute(normalized);
    if (absolute &&
        vcsml_module_path::GetPathAttributesA(path) != INVALID_FILE_ATTRIBUTES)
        return false;
    if (context->main_executable) {
        if (!absolute) {
            std::string game_candidate;
            if (vcsml_module_path::BuildCandidateA(
                    context->game_root, context->game_root, path, game_candidate) &&
                vcsml_module_path::GetPathAttributesA(game_candidate) != INVALID_FILE_ATTRIBUTES)
                return false;
        }
        return ResolveExistingPathA(context, path, resolved);
    }
    if (absolute)
        return vcsml_module_path::BuildAbsoluteCandidateA(
            context->game_root, context->translation_directory, path, resolved);
    return vcsml_module_path::BuildCandidateA(
        context->game_root, context->translation_directory, path, resolved);
}

bool ResolveLoadLibraryFallbackW(
    ModulePathContext* context, LPCWSTR path, std::wstring& resolved) {

    if (!CanTranslatePathW(context, path) || !path || !path[0]) return false;
    const std::wstring requested(path);
    const bool absolute =
        (requested.size() >= 2 && requested[0] == L'\\' && requested[1] == L'\\') ||
        (requested.size() >= 3 && requested[1] == L':' &&
            (requested[2] == L'\\' || requested[2] == L'/')) ||
        requested[0] == L'\\' || requested[0] == L'/';
    if (absolute &&
        vcsml_module_path::GetPathAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return false;
    if (context->main_executable) {
        if (!absolute) {
            std::wstring game_candidate;
            if (vcsml_module_path::BuildCandidateW(
                    context->game_root, context->game_root, path, game_candidate) &&
                vcsml_module_path::GetPathAttributesW(game_candidate) != INVALID_FILE_ATTRIBUTES)
                return false;
        }
        return ResolveExistingPathW(context, path, resolved);
    }
    if (absolute)
        return vcsml_module_path::BuildAbsoluteCandidateW(
            context->game_root, context->translation_directory, path, resolved);
    return vcsml_module_path::BuildCandidateW(
        context->game_root, context->translation_directory, path, resolved);
}

template <typename PathType, typename LoadFunction, typename ResolveFunction>
HMODULE LoadLibraryWithPathFallback(
    PathType original_path, LoadFunction&& load, ResolveFunction&& resolve) {
    // LINK/2012 std.asi first attempts the exact plugin-supplied path. On
    // failure it translates the argument and calls LoadLibrary a second time.
    HMODULE loaded = load(original_path);
    if (loaded || !original_path) return loaded;

    PathType fallback_path = nullptr;
    if (!resolve(fallback_path) || !fallback_path)
        return load(original_path);
    return load(fallback_path);
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryA(LPCSTR path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    if (!context) return LoadLibraryAWithModuleContext(nullptr, path);
    std::string resolved;
    std::string candidate;
    return LoadLibraryWithPathFallback<LPCSTR>(path,
        [context](LPCSTR requested) {
            return LoadLibraryAWithModuleContext(context, requested);
        },
        [context, path, &resolved, &candidate](LPCSTR& fallback) {
            if (!ResolveLoadLibraryFallbackA(context, path, resolved))
                return false;
            candidate = vcsml_module_path::ExtendedLengthPathA(resolved);
            fallback = candidate.c_str();
            return true;
        });
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryW(LPCWSTR path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    if (!context) return LoadLibraryWWithModuleContext(nullptr, path);
    std::wstring resolved;
    std::wstring candidate;
    return LoadLibraryWithPathFallback<LPCWSTR>(path,
        [context](LPCWSTR requested) {
            return LoadLibraryWWithModuleContext(context, requested);
        },
        [context, path, &resolved, &candidate](LPCWSTR& fallback) {
            if (!ResolveLoadLibraryFallbackW(context, path, resolved))
                return false;
            candidate = vcsml_module_path::ExtendedLengthPathW(resolved);
            fallback = candidate.c_str();
            return true;
        });
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryExA(
    LPCSTR path, HANDLE file, DWORD flags) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    if (!context) return LoadLibraryExAWithModuleContext(nullptr, path, file, flags);
    std::string resolved;
    std::string candidate;
    return LoadLibraryWithPathFallback<LPCSTR>(path,
        [context, file, flags](LPCSTR requested) {
            return LoadLibraryExAWithModuleContext(context, requested, file, flags);
        },
        [context, path, &resolved, &candidate](LPCSTR& fallback) {
            if (!ResolveLoadLibraryFallbackA(context, path, resolved))
                return false;
            candidate = vcsml_module_path::ExtendedLengthPathA(resolved);
            fallback = candidate.c_str();
            return true;
        });
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryExW(
    LPCWSTR path, HANDLE file, DWORD flags) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    if (!context) return LoadLibraryExWWithModuleContext(nullptr, path, file, flags);
    std::wstring resolved;
    std::wstring candidate;
    return LoadLibraryWithPathFallback<LPCWSTR>(path,
        [context, file, flags](LPCWSTR requested) {
            return LoadLibraryExWWithModuleContext(context, requested, file, flags);
        },
        [context, path, &resolved, &candidate](LPCWSTR& fallback) {
            if (!ResolveLoadLibraryFallbackW(context, path, resolved))
                return false;
            candidate = vcsml_module_path::ExtendedLengthPathW(resolved);
            fallback = candidate.c_str();
            return true;
        });
}


__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryA(
    LPCSTR path, LPSECURITY_ATTRIBUTES security) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string candidate;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildCandidateA(
            context->game_root, context->translation_directory, path, candidate))
        return ::CreateDirectoryA(vcsml_module_path::ExtendedLengthPathA(candidate).c_str(), security);
    return ::CreateDirectoryA(path, security);
}

__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryW(
    LPCWSTR path, LPSECURITY_ATTRIBUTES security) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring candidate;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildCandidateW(
            context->game_root, context->translation_directory, path, candidate))
        return ::CreateDirectoryW(vcsml_module_path::ExtendedLengthPathW(candidate).c_str(), security);
    return ::CreateDirectoryW(path, security);
}

__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryExA(
    LPCSTR template_path, LPCSTR new_path, LPSECURITY_ATTRIBUTES security) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved_template;
    std::string resolved_new;
    LPCSTR actual_template = template_path;
    LPCSTR actual_new = new_path;
    if (context) {
        if (CanTranslatePathA(context, template_path) &&
            ResolveExistingPathA(context, template_path, resolved_template))
            actual_template = resolved_template.c_str();
        if (!IsModuleLoading(context) &&
            vcsml_module_path::BuildCandidateA(context->game_root,
                context->translation_directory, new_path, resolved_new))
            actual_new = resolved_new.c_str();
    }
    const std::string extended_template = actual_template
        ? vcsml_module_path::ExtendedLengthPathA(actual_template) : std::string();
    const std::string extended_new = actual_new
        ? vcsml_module_path::ExtendedLengthPathA(actual_new) : std::string();
    return ::CreateDirectoryExA(actual_template ? extended_template.c_str() : nullptr,
                                actual_new ? extended_new.c_str() : nullptr, security);
}

__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryExW(
    LPCWSTR template_path, LPCWSTR new_path, LPSECURITY_ATTRIBUTES security) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved_template;
    std::wstring resolved_new;
    LPCWSTR actual_template = template_path;
    LPCWSTR actual_new = new_path;
    if (context) {
        if (CanTranslatePathW(context, template_path) &&
            ResolveExistingPathW(context, template_path, resolved_template))
            actual_template = resolved_template.c_str();
        if (!IsModuleLoading(context) &&
            vcsml_module_path::BuildCandidateW(context->game_root,
                context->translation_directory, new_path, resolved_new))
            actual_new = resolved_new.c_str();
    }
    const std::wstring extended_template = actual_template
        ? vcsml_module_path::ExtendedLengthPathW(actual_template) : std::wstring();
    const std::wstring extended_new = actual_new
        ? vcsml_module_path::ExtendedLengthPathW(actual_new) : std::wstring();
    return ::CreateDirectoryExW(actual_template ? extended_template.c_str() : nullptr,
                                actual_new ? extended_new.c_str() : nullptr, security);
}

__declspec(noinline) UINT WINAPI RedirectGetPrivateProfileIntA(
    LPCSTR app, LPCSTR key, INT default_value, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (CanTranslatePathA(context, file_path) && ResolveExistingPathA(context, file_path, resolved))
        return ::GetPrivateProfileIntA(app, key, default_value, vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::GetPrivateProfileIntA(app, key, default_value, file_path);
}

__declspec(noinline) UINT WINAPI RedirectGetPrivateProfileIntW(
    LPCWSTR app, LPCWSTR key, INT default_value, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (CanTranslatePathW(context, file_path) && ResolveExistingPathW(context, file_path, resolved))
        return ::GetPrivateProfileIntW(app, key, default_value, vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::GetPrivateProfileIntW(app, key, default_value, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionA(
    LPCSTR app, LPSTR returned, DWORD size, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (CanTranslatePathA(context, file_path) && ResolveExistingPathA(context, file_path, resolved))
        return ::GetPrivateProfileSectionA(app, returned, size, vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::GetPrivateProfileSectionA(app, returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionW(
    LPCWSTR app, LPWSTR returned, DWORD size, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (CanTranslatePathW(context, file_path) && ResolveExistingPathW(context, file_path, resolved))
        return ::GetPrivateProfileSectionW(app, returned, size, vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::GetPrivateProfileSectionW(app, returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionNamesA(
    LPSTR returned, DWORD size, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (CanTranslatePathA(context, file_path) && ResolveExistingPathA(context, file_path, resolved))
        return ::GetPrivateProfileSectionNamesA(returned, size, vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::GetPrivateProfileSectionNamesA(returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionNamesW(
    LPWSTR returned, DWORD size, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (CanTranslatePathW(context, file_path) && ResolveExistingPathW(context, file_path, resolved))
        return ::GetPrivateProfileSectionNamesW(returned, size, vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::GetPrivateProfileSectionNamesW(returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileStringA(
    LPCSTR app, LPCSTR key, LPCSTR default_value, LPSTR returned,
    DWORD size, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (CanTranslatePathA(context, file_path) && ResolveExistingPathA(context, file_path, resolved))
        return ::GetPrivateProfileStringA(app, key, default_value, returned,
                                          size, vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::GetPrivateProfileStringA(app, key, default_value, returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileStringW(
    LPCWSTR app, LPCWSTR key, LPCWSTR default_value, LPWSTR returned,
    DWORD size, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (CanTranslatePathW(context, file_path) && ResolveExistingPathW(context, file_path, resolved))
        return ::GetPrivateProfileStringW(app, key, default_value, returned,
                                          size, vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::GetPrivateProfileStringW(app, key, default_value, returned, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectGetPrivateProfileStructA(
    LPCSTR app, LPCSTR key, LPVOID buffer, UINT size, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (CanTranslatePathA(context, file_path) && ResolveExistingPathA(context, file_path, resolved))
        return ::GetPrivateProfileStructA(app, key, buffer, size, vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::GetPrivateProfileStructA(app, key, buffer, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectGetPrivateProfileStructW(
    LPCWSTR app, LPCWSTR key, LPVOID buffer, UINT size, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (CanTranslatePathW(context, file_path) && ResolveExistingPathW(context, file_path, resolved))
        return ::GetPrivateProfileStructW(app, key, buffer, size, vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::GetPrivateProfileStructW(app, key, buffer, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileSectionA(
    LPCSTR app, LPCSTR section, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildOutputCandidateA(
            context->game_root, context->translation_directory, file_path, resolved))
        return ::WritePrivateProfileSectionA(app, section,
            vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::WritePrivateProfileSectionA(app, section, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileSectionW(
    LPCWSTR app, LPCWSTR section, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildOutputCandidateW(
            context->game_root, context->translation_directory, file_path, resolved))
        return ::WritePrivateProfileSectionW(app, section,
            vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::WritePrivateProfileSectionW(app, section, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStringA(
    LPCSTR app, LPCSTR key, LPCSTR value, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildOutputCandidateA(
            context->game_root, context->translation_directory, file_path, resolved))
        return ::WritePrivateProfileStringA(app, key, value,
            vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::WritePrivateProfileStringA(app, key, value, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStringW(
    LPCWSTR app, LPCWSTR key, LPCWSTR value, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildOutputCandidateW(
            context->game_root, context->translation_directory, file_path, resolved))
        return ::WritePrivateProfileStringW(app, key, value,
            vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::WritePrivateProfileStringW(app, key, value, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStructA(
    LPCSTR app, LPCSTR key, LPVOID buffer, UINT size, LPCSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::string resolved;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildOutputCandidateA(
            context->game_root, context->translation_directory, file_path, resolved))
        return ::WritePrivateProfileStructA(app, key, buffer, size,
            vcsml_module_path::ExtendedLengthPathA(resolved).c_str());
    return ::WritePrivateProfileStructA(app, key, buffer, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStructW(
    LPCWSTR app, LPCWSTR key, LPVOID buffer, UINT size, LPCWSTR file_path) {
    ModulePathContext* context = FindModulePathContext(_ReturnAddress());
    std::wstring resolved;
    if (context && !IsModuleLoading(context) &&
        vcsml_module_path::BuildOutputCandidateW(
            context->game_root, context->translation_directory, file_path, resolved))
        return ::WritePrivateProfileStructW(app, key, buffer, size,
            vcsml_module_path::ExtendedLengthPathW(resolved).c_str());
    return ::WritePrivateProfileStructW(app, key, buffer, size, file_path);
}


bool RecordDynamicImport(
    ModulePathContext* context, HMODULE caller_module,
    const char* symbol, ULONG_PTR original) {
    if (!context || !caller_module || !symbol || !original) return false;
    AcquireSRWLockExclusive(&context->dynamic_imports_lock);
    for (auto it = context->dynamic_imports.rbegin();
        it != context->dynamic_imports.rend(); ++it) {
        if (it->caller_module == caller_module && it->symbol == symbol) {
            it->original = original;
            ReleaseSRWLockExclusive(&context->dynamic_imports_lock);
            return true;
        }
    }
    bool stored = false;
    try {
        context->dynamic_imports.push_back(
            DynamicImport{caller_module, symbol, original});
        stored = true;
    } catch (...) {
        // Do not return a redirect wrapper unless its original is retained.
    }
    ReleaseSRWLockExclusive(&context->dynamic_imports_lock);
    return stored;
}

ULONG_PTR FindOriginalImport(
    const ModulePathContext* context, HMODULE module, const char* symbol) {
    if (!context || !module || !symbol) return 0;

    // A GetProcAddress result belongs to the exact module handle supplied by
    // the plugin. Prefer that address over the module's static IAT entry:
    // API-set forwarding can make the dynamically resolved export differ
    // from the implementation imported by the static linker.
    ModulePathContext* mutable_context =
        const_cast<ModulePathContext*>(context);
    AcquireSRWLockShared(&mutable_context->dynamic_imports_lock);
    ULONG_PTR original = 0;
    for (auto it = context->dynamic_imports.rbegin();
        it != context->dynamic_imports.rend(); ++it) {
        if (it->caller_module == module && it->symbol == symbol) {
            original = it->original;
            break;
        }
    }
    ReleaseSRWLockShared(&mutable_context->dynamic_imports_lock);
    if (original) return original;

    AcquireSRWLockShared(&mutable_context->patches_lock);
    ULONG_PTR patched_original = 0;
    for (auto it = context->patches.rbegin(); it != context->patches.rend(); ++it) {
        if (it->module == module && it->symbol &&
            std::strcmp(it->symbol, symbol) == 0) {
            patched_original = it->original;
            break;
        }
    }
    ReleaseSRWLockShared(&mutable_context->patches_lock);
    return patched_original;
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateTextureFromFileA(
    void* device, LPCSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateTextureFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateTextureFromFileW(
    void* device, LPCWSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateTextureFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCompileShaderFromFileA(
    LPCSTR path, const void* defines, void* include, LPCSTR entry_point,
    LPCSTR profile, DWORD flags, void* shader, void* errors, void* constants) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCSTR, const void*, void*, LPCSTR,
        LPCSTR, DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCompileShaderFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(path, defines, include, entry_point, profile, flags,
                    shader, errors, constants);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCompileShaderFromFileW(
    LPCWSTR path, const void* defines, void* include, LPCWSTR entry_point,
    LPCWSTR profile, DWORD flags, void* shader, void* errors, void* constants) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCWSTR, const void*, void*, LPCWSTR,
        LPCWSTR, DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCompileShaderFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path, defines, include, entry_point, profile, flags,
                    shader, errors, constants);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXAssembleShaderFromFileA(
    LPCSTR path, void* include, DWORD flags, void* shader, void* errors) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCSTR, void*, DWORD, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXAssembleShaderFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(path, include, flags, shader, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXAssembleShaderFromFileW(
    LPCWSTR path, void* include, DWORD flags, void* shader, void* errors) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCWSTR, void*, DWORD, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXAssembleShaderFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path, include, flags, shader, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateVolumeTextureFromFileA(
    void* device, LPCSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateVolumeTextureFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateVolumeTextureFromFileW(
    void* device, LPCWSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateVolumeTextureFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateCubeTextureFromFileA(
    void* device, LPCSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateCubeTextureFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateCubeTextureFromFileW(
    void* device, LPCWSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateCubeTextureFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXLoadMeshFromXA(
    LPCSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCSTR, DWORD, void*, void*, void*, void*, DWORD*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXLoadMeshFromXA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(path, options, device, adjacency, materials,
        effect_instances, material_count, mesh);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXLoadMeshFromXW(
    LPCWSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCWSTR, DWORD, void*, void*, void*, void*, DWORD*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXLoadMeshFromXW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path, options, device, adjacency, materials,
        effect_instances, material_count, mesh);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateEffectFromFileA(
    void* device, LPCSTR path, const void* defines, void* include,
    DWORD flags, void* pool, void* effect, void* errors) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCSTR, const void*, void*,
        DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateEffectFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(device, path, defines, include, flags, pool, effect, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateEffectFromFileW(
    void* device, LPCWSTR path, const void* defines, void* include,
    DWORD flags, void* pool, void* effect, void* errors) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, const void*, void*,
        DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXCreateEffectFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(device, path, defines, include, flags, pool, effect, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXSaveSurfaceToFileA(
    LPCSTR path, DWORD format, void* surface, const void* palette, const void* rect) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCSTR, DWORD, void*, const void*, const void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXSaveSurfaceToFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildCandidateA(
            context->game_root, context->translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(path, format, surface, palette, rect);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXSaveSurfaceToFileW(
    LPCWSTR path, DWORD format, void* surface, const void* palette, const void* rect) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCWSTR, DWORD, void*, const void*, const void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DXSaveSurfaceToFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildCandidateW(
            context->game_root, context->translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path, format, surface, palette, rect);
}


__declspec(noinline) int __cdecl RedirectAccess(LPCSTR path, int mode) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR, int);
    Function original = reinterpret_cast<Function>(FindOriginalImport(context, caller_module, "_access"));
    if (!original) return -1;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(path, mode);
}

__declspec(noinline) int __cdecl RedirectWaccess(LPCWSTR path, int mode) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR, int);
    Function original = reinterpret_cast<Function>(FindOriginalImport(context, caller_module, "_waccess"));
    if (!original) return -1;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path, mode);
}

DWORD GetCrtOpenDisposition(int flags) {
    if (flags & _O_CREAT) {
        if (flags & _O_EXCL) return CREATE_NEW;
        return (flags & _O_TRUNC) ? CREATE_ALWAYS : OPEN_ALWAYS;
    }
    return (flags & _O_TRUNC) ? TRUNCATE_EXISTING : OPEN_EXISTING;
}

__declspec(noinline) int __cdecl RedirectOpen(LPCSTR path, int flags, ...) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR, int, ...);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_open"));
    if (!original) return -1;

    std::string resolved;
    if (CanTranslatePathA(context, path)) {
        const DWORD disposition = GetCrtOpenDisposition(flags);
        const bool creates_or_replaces = (flags & (_O_CREAT | _O_TRUNC)) != 0;
        const bool mapped = creates_or_replaces
            ? vcsml_module_path::ResolveCreatePathA(
                context->game_root, context->translation_directory,
                path, disposition, resolved)
            : ResolveExistingPathA(context, path, resolved);
        if (mapped) {
            resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
            path = resolved.c_str();
        }
    }

    if (flags & _O_CREAT) {
        va_list args;
        va_start(args, flags);
        const int permission = va_arg(args, int);
        va_end(args);
        return original(path, flags, permission);
    }
    return original(path, flags);
}

__declspec(noinline) int __cdecl RedirectWopen(LPCWSTR path, int flags, ...) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR, int, ...);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wopen"));
    if (!original) return -1;

    std::wstring resolved;
    if (CanTranslatePathW(context, path)) {
        const DWORD disposition = GetCrtOpenDisposition(flags);
        const bool creates_or_replaces = (flags & (_O_CREAT | _O_TRUNC)) != 0;
        const bool mapped = creates_or_replaces
            ? vcsml_module_path::ResolveCreatePathW(
                context->game_root, context->translation_directory,
                path, disposition, resolved)
            : ResolveExistingPathW(context, path, resolved);
        if (mapped) {
            resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
            path = resolved.c_str();
        }
    }

    if (flags & _O_CREAT) {
        va_list args;
        va_start(args, flags);
        const int permission = va_arg(args, int);
        va_end(args);
        return original(path, flags, permission);
    }
    return original(path, flags);
}

__declspec(noinline) int __cdecl RedirectSopen(
    LPCSTR path, int flags, int share_flag, ...) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR, int, int, ...);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_sopen"));
    if (!original) return -1;

    std::string resolved;
    if (CanTranslatePathA(context, path)) {
        const DWORD disposition = GetCrtOpenDisposition(flags);
        const bool creates_or_replaces = (flags & (_O_CREAT | _O_TRUNC)) != 0;
        const bool mapped = creates_or_replaces
            ? vcsml_module_path::ResolveCreatePathA(
                context->game_root, context->translation_directory,
                path, disposition, resolved)
            : ResolveExistingPathA(context, path, resolved);
        if (mapped) {
            resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
            path = resolved.c_str();
        }
    }

    if (flags & _O_CREAT) {
        va_list args;
        va_start(args, share_flag);
        const int permission = va_arg(args, int);
        va_end(args);
        return original(path, flags, share_flag, permission);
    }
    return original(path, flags, share_flag);
}

__declspec(noinline) int __cdecl RedirectWsopen(
    LPCWSTR path, int flags, int share_flag, ...) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR, int, int, ...);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wsopen"));
    if (!original) return -1;

    std::wstring resolved;
    if (CanTranslatePathW(context, path)) {
        const DWORD disposition = GetCrtOpenDisposition(flags);
        const bool creates_or_replaces = (flags & (_O_CREAT | _O_TRUNC)) != 0;
        const bool mapped = creates_or_replaces
            ? vcsml_module_path::ResolveCreatePathW(
                context->game_root, context->translation_directory,
                path, disposition, resolved)
            : ResolveExistingPathW(context, path, resolved);
        if (mapped) {
            resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
            path = resolved.c_str();
        }
    }

    if (flags & _O_CREAT) {
        va_list args;
        va_start(args, share_flag);
        const int permission = va_arg(args, int);
        va_end(args);
        return original(path, flags, share_flag, permission);
    }
    return original(path, flags, share_flag);
}

__declspec(noinline) int __cdecl RedirectStat(LPCSTR path, void* buffer) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_stat"));
    if (!original) return -1;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, buffer);
}

__declspec(noinline) int __cdecl RedirectWstat(LPCWSTR path, void* buffer) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wstat"));
    if (!original) return -1;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, buffer);
}

__declspec(noinline) int __cdecl RedirectStat64(LPCSTR path, void* buffer) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_stat64"));
    if (!original) return -1;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, buffer);
}

__declspec(noinline) int __cdecl RedirectWstat64(LPCWSTR path, void* buffer) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wstat64"));
    if (!original) return -1;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, buffer);
}

#define VCSML_CRT_STAT_VARIANT_REDIRECT(name, symbol, path_type, string_type, can_translate, resolve_path, extend_path) \
__declspec(noinline) int __cdecl name(path_type path, void* buffer) { \
    HMODULE caller_module = nullptr; \
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module); \
    using Function = int (__cdecl *)(path_type, void*); \
    Function original = reinterpret_cast<Function>( \
        FindOriginalImport(context, caller_module, symbol)); \
    if (!original) return -1; \
    string_type resolved; \
    if (can_translate(context, path) && resolve_path(context, path, resolved)) { \
        resolved = extend_path(resolved); \
        path = resolved.c_str(); \
    } \
    return original(path, buffer); \
}
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectStat32, "_stat32", LPCSTR, std::string, CanTranslatePathA, ResolveExistingPathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectWstat32, "_wstat32", LPCWSTR, std::wstring, CanTranslatePathW, ResolveExistingPathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectStat32I64, "_stat32i64", LPCSTR, std::string, CanTranslatePathA, ResolveExistingPathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectWstat32I64, "_wstat32i64", LPCWSTR, std::wstring, CanTranslatePathW, ResolveExistingPathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectStat64I32, "_stat64i32", LPCSTR, std::string, CanTranslatePathA, ResolveExistingPathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectWstat64I32, "_wstat64i32", LPCWSTR, std::wstring, CanTranslatePathW, ResolveExistingPathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectStati64, "_stati64", LPCSTR, std::string, CanTranslatePathA, ResolveExistingPathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_VARIANT_REDIRECT(RedirectWstati64, "_wstati64", LPCWSTR, std::wstring, CanTranslatePathW, ResolveExistingPathW, vcsml_module_path::ExtendedLengthPathW)
#undef VCSML_CRT_STAT_VARIANT_REDIRECT

__declspec(noinline) int __cdecl RedirectUnlink(LPCSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_unlink"));
    if (!original) return -1;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path);
}

__declspec(noinline) int __cdecl RedirectWunlink(LPCWSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wunlink"));
    if (!original) return -1;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path);
}

__declspec(noinline) int __cdecl RedirectMkdir(LPCSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_mkdir"));
    if (!original) return -1;
    std::string resolved;
    if (CanTranslatePathA(context, path) && vcsml_module_path::ResolveCreatePathA(
            context->game_root, context->translation_directory, path,
            CREATE_ALWAYS, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path);
}

__declspec(noinline) int __cdecl RedirectWmkdir(LPCWSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wmkdir"));
    if (!original) return -1;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && vcsml_module_path::ResolveCreatePathW(
            context->game_root, context->translation_directory, path,
            CREATE_ALWAYS, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path);
}

__declspec(noinline) int __cdecl RedirectRmdir(LPCSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_rmdir"));
    if (!original) return -1;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path);
}

__declspec(noinline) int __cdecl RedirectWrmdir(LPCWSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wrmdir"));
    if (!original) return -1;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path);
}

intptr_t RedirectFindFirstAImpl(
    ModulePathContext* context, HMODULE caller_module, const char* symbol,
    LPCSTR path, void* find_data) {
    using Function = intptr_t (__cdecl *)(LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, symbol));
    if (!original) return static_cast<intptr_t>(-1);

    std::string candidate;
    if (CanTranslatePathA(context, path) &&
        vcsml_module_path::BuildSearchPatternA(
            context->game_root, context->translation_directory, path, candidate)) {
        candidate = vcsml_module_path::ExtendedLengthPathA(candidate);
        const intptr_t translated = original(candidate.c_str(), find_data);
        if (translated != static_cast<intptr_t>(-1))
            return translated;
    }
    return original(path, find_data);
}

intptr_t RedirectFindFirstWImpl(
    ModulePathContext* context, HMODULE caller_module, const char* symbol,
    LPCWSTR path, void* find_data) {
    using Function = intptr_t (__cdecl *)(LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, symbol));
    if (!original) return static_cast<intptr_t>(-1);

    std::wstring candidate;
    if (CanTranslatePathW(context, path) &&
        vcsml_module_path::BuildSearchPatternW(
            context->game_root, context->translation_directory, path, candidate)) {
        candidate = vcsml_module_path::ExtendedLengthPathW(candidate);
        const intptr_t translated = original(candidate.c_str(), find_data);
        if (translated != static_cast<intptr_t>(-1))
            return translated;
    }
    return original(path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectFindFirst(LPCSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstAImpl(context, caller_module, "_findfirst", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectWfindFirst(LPCWSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstWImpl(context, caller_module, "_wfindfirst", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectFindFirst64(LPCSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstAImpl(context, caller_module, "_findfirst64", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectWfindFirst64(LPCWSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstWImpl(context, caller_module, "_wfindfirst64", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectFindFirstI64(LPCSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstAImpl(context, caller_module, "_findfirsti64", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectWfindFirstI64(LPCWSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstWImpl(context, caller_module, "_wfindfirsti64", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectFindFirst32(LPCSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstAImpl(context, caller_module, "_findfirst32", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectWfindFirst32(LPCWSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstWImpl(context, caller_module, "_wfindfirst32", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectFindFirst32I64(LPCSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstAImpl(context, caller_module, "_findfirst32i64", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectWfindFirst32I64(LPCWSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstWImpl(context, caller_module, "_wfindfirst32i64", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectFindFirst64I32(LPCSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstAImpl(context, caller_module, "_findfirst64i32", path, find_data);
}

__declspec(noinline) intptr_t __cdecl RedirectWfindFirst64I32(LPCWSTR path, void* find_data) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    return RedirectFindFirstWImpl(context, caller_module, "_wfindfirst64i32", path, find_data);
}


bool ResolveCrtStreamPathA(
    const ModulePathContext* context, LPCSTR path, LPCSTR mode,
    std::string& resolved) {
    if (!CanTranslatePathA(context, path)) return false;
    const char* effective_mode = mode ? mode : "r";
    const bool creates_or_replaces =
        effective_mode[0] == 'w' || effective_mode[0] == 'a';
    const DWORD disposition = effective_mode[0] == 'w'
        ? CREATE_ALWAYS
        : (effective_mode[0] == 'a' ? OPEN_ALWAYS : OPEN_EXISTING);
    return creates_or_replaces
        ? vcsml_module_path::ResolveCreatePathA(
            context->game_root, context->translation_directory,
            path, disposition, resolved)
        : ResolveExistingPathA(context, path, resolved);
}

bool ResolveCrtStreamPathW(
    const ModulePathContext* context, LPCWSTR path, LPCWSTR mode,
    std::wstring& resolved) {
    if (!CanTranslatePathW(context, path)) return false;
    const wchar_t* effective_mode = mode ? mode : L"r";
    const bool creates_or_replaces =
        effective_mode[0] == L'w' || effective_mode[0] == L'a';
    const DWORD disposition = effective_mode[0] == L'w'
        ? CREATE_ALWAYS
        : (effective_mode[0] == L'a' ? OPEN_ALWAYS : OPEN_EXISTING);
    return creates_or_replaces
        ? vcsml_module_path::ResolveCreatePathW(
            context->game_root, context->translation_directory,
            path, disposition, resolved)
        : ResolveExistingPathW(context, path, resolved);
}

__declspec(noinline) FILE* __cdecl RedirectFopen(LPCSTR path, LPCSTR mode) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = FILE* (__cdecl *)(LPCSTR, LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "fopen"));
    if (!original) return nullptr;

    std::string resolved;
    if (ResolveCrtStreamPathA(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, mode);

}

__declspec(noinline) void* __cdecl RedirectFreopen(
    LPCSTR path, LPCSTR mode, void* stream) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = void* (__cdecl *)(LPCSTR, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "freopen"));
    if (!original) return nullptr;

    std::string resolved;
    if (ResolveCrtStreamPathA(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, mode, stream);

}

__declspec(noinline) int __cdecl RedirectFopenS(
    void** stream, LPCSTR path, LPCSTR mode) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(void**, LPCSTR, LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "fopen_s"));
    if (!original) return EINVAL;

    std::string resolved;
    if (ResolveCrtStreamPathA(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode);

}

__declspec(noinline) int __cdecl RedirectFreopenS(
    void** stream, LPCSTR path, LPCSTR mode, void* old_stream) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(void**, LPCSTR, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "freopen_s"));
    if (!original) return EINVAL;

    std::string resolved;
    if (ResolveCrtStreamPathA(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode, old_stream);

}

__declspec(noinline) int __cdecl RedirectRename(LPCSTR old_path, LPCSTR new_path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR, LPCSTR);
    Function original = reinterpret_cast<Function>(FindOriginalImport(context, caller_module, "rename"));
    if (!original) return EINVAL;
    std::string resolved_old;
    std::string resolved_new;
    if (CanTranslatePathA(context, old_path) && ResolveExistingPathA(context, old_path, resolved_old)) {
        resolved_old = vcsml_module_path::ExtendedLengthPathA(resolved_old);
        old_path = resolved_old.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildCandidateA(
            context->game_root, context->translation_directory, new_path, resolved_new)) {
        resolved_new = vcsml_module_path::ExtendedLengthPathA(resolved_new);
        new_path = resolved_new.c_str();
    }
    return original(old_path, new_path);
}

__declspec(noinline) int __cdecl RedirectRemove(LPCSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCSTR);
    Function original = reinterpret_cast<Function>(FindOriginalImport(context, caller_module, "remove"));
    if (!original) return EINVAL;
    std::string resolved;
    if (CanTranslatePathA(context, path) && ResolveExistingPathA(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        }
    return original(path);
}

__declspec(noinline) FILE* __cdecl RedirectWfopen(LPCWSTR path, LPCWSTR mode) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = FILE* (__cdecl *)(LPCWSTR, LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wfopen"));
    if (!original) return nullptr;

    std::wstring resolved;
    if (ResolveCrtStreamPathW(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, mode);

}

__declspec(noinline) void* __cdecl RedirectWfreopen(
    LPCWSTR path, LPCWSTR mode, void* stream) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = void* (__cdecl *)(LPCWSTR, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wfreopen"));
    if (!original) return nullptr;

    std::wstring resolved;
    if (ResolveCrtStreamPathW(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, mode, stream);

}

__declspec(noinline) int __cdecl RedirectWfopenS(
    void** stream, LPCWSTR path, LPCWSTR mode) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(void**, LPCWSTR, LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wfopen_s"));
    if (!original) return EINVAL;

    std::wstring resolved;
    if (ResolveCrtStreamPathW(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode);

}

__declspec(noinline) int __cdecl RedirectWfreopenS(
    void** stream, LPCWSTR path, LPCWSTR mode, void* old_stream) {

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(void**, LPCWSTR, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "_wfreopen_s"));
    if (!original) return EINVAL;

    std::wstring resolved;
    if (ResolveCrtStreamPathW(context, path, mode, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode, old_stream);

}

__declspec(noinline) int __cdecl RedirectWrename(LPCWSTR old_path, LPCWSTR new_path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR, LPCWSTR);
    Function original = reinterpret_cast<Function>(FindOriginalImport(context, caller_module, "_wrename"));
    if (!original) return EINVAL;
    std::wstring resolved_old;
    std::wstring resolved_new;
    if (CanTranslatePathW(context, old_path) && ResolveExistingPathW(context, old_path, resolved_old)) {
        resolved_old = vcsml_module_path::ExtendedLengthPathW(resolved_old);
        old_path = resolved_old.c_str();
    }
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildCandidateW(
            context->game_root, context->translation_directory, new_path, resolved_new)) {
        resolved_new = vcsml_module_path::ExtendedLengthPathW(resolved_new);
        new_path = resolved_new.c_str();
    }
    return original(old_path, new_path);
}

__declspec(noinline) int __cdecl RedirectWremove(LPCWSTR path) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = int (__cdecl *)(LPCWSTR);
    Function original = reinterpret_cast<Function>(FindOriginalImport(context, caller_module, "_wremove"));
    if (!original) return EINVAL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path);
}


__declspec(noinline) HRESULT WINAPI RedirectD3DCompileFromFile(
    LPCWSTR path, const void* defines, void* include, LPCSTR entry_point,
    LPCSTR target, UINT flags1, UINT flags2, void* code, void* errors) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCWSTR, const void*, void*, LPCSTR,
        LPCSTR, UINT, UINT, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DCompileFromFile"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path, defines, include, entry_point, target,
                    flags1, flags2, code, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DReadFileToBlob(
    LPCWSTR path, void* blob) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DReadFileToBlob"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (CanTranslatePathW(context, path) && ResolveExistingPathW(context, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(path, blob);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DWriteBlobToFile(
    void* blob, LPCWSTR path, BOOL overwrite) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, BOOL);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "D3DWriteBlobToFile"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (context && !IsModuleLoading(context) && vcsml_module_path::BuildCandidateW(
            context->game_root, context->translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
        }
    return original(blob, path, overwrite);
}


__declspec(noinline) DWORD WINAPI RedirectBassStreamCreateFile(
    BOOL memory, const void* file, ULONGLONG offset, ULONGLONG length, DWORD flags) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = DWORD (WINAPI *)(BOOL, const void*, ULONGLONG, ULONGLONG, DWORD);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "BASS_StreamCreateFile"));
    if (!original) return 0;
    std::string resolved;
    if (!memory && CanTranslatePathA(context, static_cast<LPCSTR>(file)) &&
        ResolveExistingPathA(context, static_cast<LPCSTR>(file), resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        file = resolved.c_str();
        }
    return original(memory, file, offset, length, flags);
}

__declspec(noinline) DWORD WINAPI RedirectBassMusicLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD flags, DWORD frequency) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = DWORD (WINAPI *)(BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "BASS_MusicLoad"));
    if (!original) return 0;
    std::string resolved;
    if (!memory && CanTranslatePathA(context, static_cast<LPCSTR>(file)) &&
        ResolveExistingPathA(context, static_cast<LPCSTR>(file), resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        file = resolved.c_str();
        }
    return original(memory, file, offset, length, flags, frequency);
}

__declspec(noinline) DWORD WINAPI RedirectBassSampleLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD maximum, DWORD flags) {
    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(_ReturnAddress(), &caller_module);
    using Function = DWORD (WINAPI *)(BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(context, caller_module, "BASS_SampleLoad"));
    if (!original) return 0;
    std::string resolved;
    if (!memory && CanTranslatePathA(context, static_cast<LPCSTR>(file)) &&
        ResolveExistingPathA(context, static_cast<LPCSTR>(file), resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        file = resolved.c_str();
        }
    return original(memory, file, offset, length, maximum, flags);
}

std::string GetModuleBaseNameA(HMODULE module) {
    if (!module) return {};

    // A module loaded from an extended-length mod path may exceed MAX_PATH.
    // Retry with a growing buffer instead of silently disabling dynamic API
    // redirection for that module.
    DWORD capacity = MAX_PATH;
    for (;;) {
        std::vector<char> buffer(capacity, '\0');
        const DWORD length = ::GetModuleFileNameA(
            module, buffer.data(), capacity);
        if (!length) return {};
        if (length < capacity) {
            std::string full_path(buffer.data(), length);
            const std::size_t slash = full_path.find_last_of("\\\\/");
            return LowerAscii(full_path.substr(
                slash == std::string::npos ? 0 : slash + 1));
        }
        if (capacity >= 32768) return {};
        capacity = capacity >= 16384u ? 32768u : capacity * 2u;
    }
}

__declspec(noinline) FARPROC WINAPI RedirectGetProcAddress(
    HMODULE module, LPCSTR symbol);

ULONG_PTR FindDynamicPathRedirect(
    const char* symbol, const std::string& owner_name) {
    if (!symbol || owner_name.empty()) return 0;
    struct ImportRedirect {
        const char* symbol;
        ULONG_PTR replacement;
    };
    const bool win32_owner =
        owner_name == "kernel32.dll" || owner_name == "kernelbase.dll";
    const bool crt_owner =
        owner_name == "ucrtbase.dll" || owner_name == "msvcrt.dll" ||
        owner_name.compare(0, 15, "api-ms-win-crt-") == 0;
    const bool d3dx_owner = owner_name.compare(0, 6, "d3dx9_") == 0;
    const bool d3dcompiler_owner =
        owner_name.compare(0, 12, "d3dcompiler_") == 0;
    const bool bass_owner = owner_name == "bass.dll";

    if (win32_owner) {
        const ImportRedirect redirects[] = {
            {"GetProcAddress", reinterpret_cast<ULONG_PTR>(&RedirectGetProcAddress)},
            {"GetModuleFileNameA", reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameA)},
            {"GetModuleFileNameW", reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameW)},
            {"SetCurrentDirectoryA", reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryA)},
            {"SetCurrentDirectoryW", reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryW)},
            {"CreateFileA", reinterpret_cast<ULONG_PTR>(&RedirectCreateFileA)},
            {"CreateFileW", reinterpret_cast<ULONG_PTR>(&RedirectCreateFileW)},
            {"DeleteFileA", reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileA)},
            {"DeleteFileW", reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileW)},
            {"CopyFileA", reinterpret_cast<ULONG_PTR>(&RedirectCopyFileA)},
            {"CopyFileW", reinterpret_cast<ULONG_PTR>(&RedirectCopyFileW)},
            {"MoveFileA", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileA)},
            {"MoveFileW", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileW)},
            {"MoveFileExA", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExA)},
            {"MoveFileExW", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExW)},
            {"FindFirstFileA", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileA)},
            {"FindFirstFileW", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileW)},
            {"FindFirstFileExA", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExA)},
            {"FindFirstFileExW", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExW)},
            {"CreateDirectoryA", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryA)},
            {"CreateDirectoryW", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryW)},
            {"CreateDirectoryExA", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExA)},
            {"CreateDirectoryExW", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExW)},
            {"GetFileAttributesA", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesA)},
            {"GetFileAttributesW", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesW)},
            {"GetFileAttributesExA", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExA)},
            {"GetFileAttributesExW", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExW)},
            {"LoadLibraryA", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryA)},
            {"LoadLibraryW", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryW)},
            {"LoadLibraryExA", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExA)},
            {"LoadLibraryExW", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExW)},
            {"GetPrivateProfileIntA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntA)},
            {"GetPrivateProfileIntW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntW)},
            {"GetPrivateProfileSectionA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionA)},
            {"GetPrivateProfileSectionW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionW)},
            {"GetPrivateProfileSectionNamesA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesA)},
            {"GetPrivateProfileSectionNamesW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesW)},
            {"GetPrivateProfileStringA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringA)},
            {"GetPrivateProfileStringW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringW)},
            {"GetPrivateProfileStructA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructA)},
            {"GetPrivateProfileStructW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructW)},
            {"WritePrivateProfileSectionA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionA)},
            {"WritePrivateProfileSectionW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionW)},
            {"WritePrivateProfileStringA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringA)},
            {"WritePrivateProfileStringW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringW)},
            {"WritePrivateProfileStructA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructA)},
            {"WritePrivateProfileStructW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructW)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0)
                return redirect.replacement;
    }

    if (crt_owner) {
        const ImportRedirect redirects[] = {
            {"_access", reinterpret_cast<ULONG_PTR>(&RedirectAccess)},
            {"_waccess", reinterpret_cast<ULONG_PTR>(&RedirectWaccess)},
            {"_open", reinterpret_cast<ULONG_PTR>(&RedirectOpen)},
            {"_wopen", reinterpret_cast<ULONG_PTR>(&RedirectWopen)},
            {"_sopen", reinterpret_cast<ULONG_PTR>(&RedirectSopen)},
            {"_wsopen", reinterpret_cast<ULONG_PTR>(&RedirectWsopen)},
            {"_stat", reinterpret_cast<ULONG_PTR>(&RedirectStat)},
            {"_wstat", reinterpret_cast<ULONG_PTR>(&RedirectWstat)},
            {"_stat64", reinterpret_cast<ULONG_PTR>(&RedirectStat64)},
            {"_wstat64", reinterpret_cast<ULONG_PTR>(&RedirectWstat64)},
            {"_stat32", reinterpret_cast<ULONG_PTR>(&RedirectStat32)},
            {"_wstat32", reinterpret_cast<ULONG_PTR>(&RedirectWstat32)},
            {"_stat32i64", reinterpret_cast<ULONG_PTR>(&RedirectStat32I64)},
            {"_wstat32i64", reinterpret_cast<ULONG_PTR>(&RedirectWstat32I64)},
            {"_stat64i32", reinterpret_cast<ULONG_PTR>(&RedirectStat64I32)},
            {"_wstat64i32", reinterpret_cast<ULONG_PTR>(&RedirectWstat64I32)},
            {"_stati64", reinterpret_cast<ULONG_PTR>(&RedirectStati64)},
            {"_wstati64", reinterpret_cast<ULONG_PTR>(&RedirectWstati64)},
            {"_findfirst", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst)},
            {"_wfindfirst", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst)},
            {"_findfirst64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64)},
            {"_wfindfirst64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64)},
            {"_findfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstI64)},
            {"_wfindfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirstI64)},
            {"_findfirst32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32)},
            {"_wfindfirst32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32)},
            {"_findfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32I64)},
            {"_wfindfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32I64)},
            {"_findfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64I32)},
            {"_wfindfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64I32)},
            {"_unlink", reinterpret_cast<ULONG_PTR>(&RedirectUnlink)},
            {"_wunlink", reinterpret_cast<ULONG_PTR>(&RedirectWunlink)},
            {"_mkdir", reinterpret_cast<ULONG_PTR>(&RedirectMkdir)},
            {"_wmkdir", reinterpret_cast<ULONG_PTR>(&RedirectWmkdir)},
            {"_rmdir", reinterpret_cast<ULONG_PTR>(&RedirectRmdir)},
            {"_wrmdir", reinterpret_cast<ULONG_PTR>(&RedirectWrmdir)},
            {"fopen", reinterpret_cast<ULONG_PTR>(&RedirectFopen)},
            {"freopen", reinterpret_cast<ULONG_PTR>(&RedirectFreopen)},
            {"fopen_s", reinterpret_cast<ULONG_PTR>(&RedirectFopenS)},
            {"freopen_s", reinterpret_cast<ULONG_PTR>(&RedirectFreopenS)},
            {"rename", reinterpret_cast<ULONG_PTR>(&RedirectRename)},
            {"remove", reinterpret_cast<ULONG_PTR>(&RedirectRemove)},
            {"_wfopen", reinterpret_cast<ULONG_PTR>(&RedirectWfopen)},
            {"_wfreopen", reinterpret_cast<ULONG_PTR>(&RedirectWfreopen)},
            {"_wfopen_s", reinterpret_cast<ULONG_PTR>(&RedirectWfopenS)},
            {"_wfreopen_s", reinterpret_cast<ULONG_PTR>(&RedirectWfreopenS)},
            {"_wrename", reinterpret_cast<ULONG_PTR>(&RedirectWrename)},
            {"_wremove", reinterpret_cast<ULONG_PTR>(&RedirectWremove)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0)
                return redirect.replacement;
    }

    if (d3dx_owner) {
        const ImportRedirect redirects[] = {
            {"D3DXCreateTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileA)},
            {"D3DXCreateTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileW)},
            {"D3DXCompileShaderFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileA)},
            {"D3DXCompileShaderFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileW)},
            {"D3DXAssembleShaderFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileA)},
            {"D3DXAssembleShaderFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileW)},
            {"D3DXCreateVolumeTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileA)},
            {"D3DXCreateVolumeTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileW)},
            {"D3DXCreateCubeTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileA)},
            {"D3DXCreateCubeTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileW)},
            {"D3DXLoadMeshFromXA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXA)},
            {"D3DXLoadMeshFromXW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXW)},
            {"D3DXCreateEffectFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileA)},
            {"D3DXCreateEffectFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileW)},
            {"D3DXSaveSurfaceToFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileA)},
            {"D3DXSaveSurfaceToFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileW)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0)
                return redirect.replacement;
    }

    if (d3dcompiler_owner) {
        const ImportRedirect redirects[] = {
            {"D3DCompileFromFile", reinterpret_cast<ULONG_PTR>(&RedirectD3DCompileFromFile)},
            {"D3DReadFileToBlob", reinterpret_cast<ULONG_PTR>(&RedirectD3DReadFileToBlob)},
            {"D3DWriteBlobToFile", reinterpret_cast<ULONG_PTR>(&RedirectD3DWriteBlobToFile)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0)
                return redirect.replacement;
    }

    if (bass_owner) {
        const ImportRedirect redirects[] = {
            {"BASS_StreamCreateFile", reinterpret_cast<ULONG_PTR>(&RedirectBassStreamCreateFile)},
            {"BASS_MusicLoad", reinterpret_cast<ULONG_PTR>(&RedirectBassMusicLoad)},
            {"BASS_SampleLoad", reinterpret_cast<ULONG_PTR>(&RedirectBassSampleLoad)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0)
                return redirect.replacement;
    }
    return 0;
}

__declspec(noinline) FARPROC WINAPI RedirectGetProcAddress(
    HMODULE module, LPCSTR symbol) {
    FARPROC original = ::GetProcAddress(module, symbol);
    if (!original || !symbol ||
        reinterpret_cast<ULONG_PTR>(symbol) <= 0xFFFFu)
        return original;

    HMODULE caller_module = nullptr;
    ModulePathContext* context = FindModulePathContext(
        _ReturnAddress(), &caller_module);
    if (!context || !caller_module) return original;

    HMODULE owner_module = nullptr;
    const DWORD owner_flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExA(owner_flags,
            reinterpret_cast<LPCSTR>(original), &owner_module))
        return original;

    const std::string owner_name = GetModuleBaseNameA(owner_module);
    const std::string requested_module_name = GetModuleBaseNameA(module);
    ULONG_PTR replacement = FindDynamicPathRedirect(symbol, owner_name);
    // CRT exports such as _findfirst64 may be forwarded by the UCRT to an
    // API-set implementation module. Preserve the importer's requested
    // contract as a second authoritative classification source instead of
    // losing the CRT adapter merely because the final code address belongs
    // to an API-set host.
    if (!replacement)
        replacement = FindDynamicPathRedirect(symbol, requested_module_name);
    if (!replacement) return original;

    if (!RecordDynamicImport(context, caller_module, symbol,
            reinterpret_cast<ULONG_PTR>(original)))
        return original;
    return reinterpret_cast<FARPROC>(replacement);
}

bool PatchModulePathImports(ModulePathContext* context, HMODULE module, bool include_d3dx) {
    if (!context || !module) return false;
    ScopedSrwExclusiveLock patches_guard(context->patches_lock);
    context->patches.reserve(128);
    if (!vcsml_iat::ApplyAnyLibrary(module, "GetProcAddress",
            reinterpret_cast<ULONG_PTR>(&RedirectGetProcAddress),
            context->patches)) {
        vcsml_iat::RestoreModule(module, context->patches);
        return false;
    }
    struct ImportRedirect {
        const char* symbol;
        ULONG_PTR replacement;
    };
    const ImportRedirect redirects[] = {
        {"GetModuleFileNameA", reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameA)},
        {"GetModuleFileNameW", reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameW)},
        {"SetCurrentDirectoryA", reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryA)},
        {"SetCurrentDirectoryW", reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryW)},
        {"CreateFileA", reinterpret_cast<ULONG_PTR>(&RedirectCreateFileA)},
        {"CreateFileW", reinterpret_cast<ULONG_PTR>(&RedirectCreateFileW)},
        {"DeleteFileA", reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileA)},
        {"DeleteFileW", reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileW)},
        {"CopyFileA", reinterpret_cast<ULONG_PTR>(&RedirectCopyFileA)},
        {"CopyFileW", reinterpret_cast<ULONG_PTR>(&RedirectCopyFileW)},
        {"MoveFileA", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileA)},
        {"MoveFileW", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileW)},
        {"MoveFileExA", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExA)},
        {"MoveFileExW", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExW)},
        {"FindFirstFileA", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileA)},
        {"FindFirstFileW", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileW)},
        {"FindFirstFileExA", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExA)},
        {"FindFirstFileExW", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExW)},
        {"CreateDirectoryA", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryA)},
        {"CreateDirectoryW", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryW)},
        {"CreateDirectoryExA", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExA)},
        {"CreateDirectoryExW", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExW)},
        {"GetFileAttributesA", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesA)},
        {"GetFileAttributesW", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesW)},
        {"GetFileAttributesExA", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExA)},
        {"GetFileAttributesExW", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExW)},
        {"LoadLibraryA", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryA)},
        {"LoadLibraryW", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryW)},
        {"LoadLibraryExA", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExA)},
        {"LoadLibraryExW", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExW)},
        {"GetPrivateProfileIntA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntA)},
        {"GetPrivateProfileIntW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntW)},
        {"GetPrivateProfileSectionA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionA)},
        {"GetPrivateProfileSectionW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionW)},
        {"GetPrivateProfileSectionNamesA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesA)},
        {"GetPrivateProfileSectionNamesW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesW)},
        {"GetPrivateProfileStringA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringA)},
        {"GetPrivateProfileStringW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringW)},
        {"GetPrivateProfileStructA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructA)},
        {"GetPrivateProfileStructW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructW)},
        {"WritePrivateProfileSectionA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionA)},
        {"WritePrivateProfileSectionW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionW)},
        {"WritePrivateProfileStringA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringA)},
        {"WritePrivateProfileStringW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringW)},
        {"WritePrivateProfileStructA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructA)},
        {"WritePrivateProfileStructW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructW)}
    };
    for (const ImportRedirect& redirect : redirects) {
        if (!vcsml_iat::Apply(module, "KERNEL32.dll", redirect.symbol,
                redirect.replacement, context->patches)) {
            vcsml_iat::RestoreModule(module, context->patches);
            return false;
        }
    }

    if (include_d3dx) {
        const ImportRedirect d3dx_redirects[] = {
            {"D3DXCreateTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileA)},
            {"D3DXCreateTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileW)},
            {"D3DXCompileShaderFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileA)},
            {"D3DXCompileShaderFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileW)},
            {"D3DXAssembleShaderFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileA)},
            {"D3DXAssembleShaderFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileW)},
            {"D3DXCreateVolumeTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileA)},
            {"D3DXCreateVolumeTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileW)},
            {"D3DXCreateCubeTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileA)},
            {"D3DXCreateCubeTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileW)},
            {"D3DXLoadMeshFromXA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXA)},
            {"D3DXLoadMeshFromXW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXW)},
            {"D3DXCreateEffectFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileA)},
            {"D3DXCreateEffectFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileW)},
            {"D3DXSaveSurfaceToFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileA)},
            {"D3DXSaveSurfaceToFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileW)}
        };
        for (const ImportRedirect& redirect : d3dx_redirects) {
            if (!vcsml_iat::ApplyAnyLibrary(module, redirect.symbol,
                    redirect.replacement, context->patches)) {
                vcsml_iat::RestoreModule(module, context->patches);
                return false;
            }
        }
        const ImportRedirect crt_redirects[] = {
            {"_access", reinterpret_cast<ULONG_PTR>(&RedirectAccess)},
            {"_open", reinterpret_cast<ULONG_PTR>(&RedirectOpen)},
            {"_wopen", reinterpret_cast<ULONG_PTR>(&RedirectWopen)},
            {"_sopen", reinterpret_cast<ULONG_PTR>(&RedirectSopen)},
            {"_wsopen", reinterpret_cast<ULONG_PTR>(&RedirectWsopen)},
            {"_stat", reinterpret_cast<ULONG_PTR>(&RedirectStat)},
            {"_wstat", reinterpret_cast<ULONG_PTR>(&RedirectWstat)},
            {"_stat64", reinterpret_cast<ULONG_PTR>(&RedirectStat64)},
            {"_wstat64", reinterpret_cast<ULONG_PTR>(&RedirectWstat64)},
            {"_stat32", reinterpret_cast<ULONG_PTR>(&RedirectStat32)},
            {"_wstat32", reinterpret_cast<ULONG_PTR>(&RedirectWstat32)},
            {"_stat32i64", reinterpret_cast<ULONG_PTR>(&RedirectStat32I64)},
            {"_wstat32i64", reinterpret_cast<ULONG_PTR>(&RedirectWstat32I64)},
            {"_stat64i32", reinterpret_cast<ULONG_PTR>(&RedirectStat64I32)},
            {"_wstat64i32", reinterpret_cast<ULONG_PTR>(&RedirectWstat64I32)},
            {"_stati64", reinterpret_cast<ULONG_PTR>(&RedirectStati64)},
            {"_wstati64", reinterpret_cast<ULONG_PTR>(&RedirectWstati64)},
            {"_findfirst", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst)},
            {"_wfindfirst", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst)},
            {"_findfirst64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64)},
            {"_wfindfirst64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64)},
            {"_findfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstI64)},
            {"_wfindfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirstI64)},
            {"_findfirst32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32)},
            {"_wfindfirst32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32)},
            {"_findfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32I64)},
            {"_wfindfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32I64)},
            {"_findfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64I32)},
            {"_wfindfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64I32)},
            {"_unlink", reinterpret_cast<ULONG_PTR>(&RedirectUnlink)},
            {"_wunlink", reinterpret_cast<ULONG_PTR>(&RedirectWunlink)},
            {"_mkdir", reinterpret_cast<ULONG_PTR>(&RedirectMkdir)},
            {"_wmkdir", reinterpret_cast<ULONG_PTR>(&RedirectWmkdir)},
            {"_rmdir", reinterpret_cast<ULONG_PTR>(&RedirectRmdir)},
            {"_wrmdir", reinterpret_cast<ULONG_PTR>(&RedirectWrmdir)},
            {"_waccess", reinterpret_cast<ULONG_PTR>(&RedirectWaccess)},
            {"fopen", reinterpret_cast<ULONG_PTR>(&RedirectFopen)},
            {"freopen", reinterpret_cast<ULONG_PTR>(&RedirectFreopen)},
            {"fopen_s", reinterpret_cast<ULONG_PTR>(&RedirectFopenS)},
            {"freopen_s", reinterpret_cast<ULONG_PTR>(&RedirectFreopenS)},
            {"rename", reinterpret_cast<ULONG_PTR>(&RedirectRename)},
            {"remove", reinterpret_cast<ULONG_PTR>(&RedirectRemove)},
            {"_wfopen", reinterpret_cast<ULONG_PTR>(&RedirectWfopen)},
            {"_wfreopen", reinterpret_cast<ULONG_PTR>(&RedirectWfreopen)},
            {"_wfopen_s", reinterpret_cast<ULONG_PTR>(&RedirectWfopenS)},
            {"_wfreopen_s", reinterpret_cast<ULONG_PTR>(&RedirectWfreopenS)},
            {"_wrename", reinterpret_cast<ULONG_PTR>(&RedirectWrename)},
            {"_wremove", reinterpret_cast<ULONG_PTR>(&RedirectWremove)}
        };
        for (const ImportRedirect& redirect : crt_redirects) {
            if (!vcsml_iat::ApplyAnyLibrary(module, redirect.symbol,
                    redirect.replacement, context->patches)) {
                vcsml_iat::RestoreModule(module, context->patches);
                return false;
            }
        }
        const ImportRedirect d3dcompiler_redirects[] = {
            {"D3DCompileFromFile", reinterpret_cast<ULONG_PTR>(&RedirectD3DCompileFromFile)},
            {"D3DReadFileToBlob", reinterpret_cast<ULONG_PTR>(&RedirectD3DReadFileToBlob)},
            {"D3DWriteBlobToFile", reinterpret_cast<ULONG_PTR>(&RedirectD3DWriteBlobToFile)}
        };
        for (const ImportRedirect& redirect : d3dcompiler_redirects) {
            if (!vcsml_iat::ApplyAnyLibrary(module, redirect.symbol,
                    redirect.replacement, context->patches)) {
                vcsml_iat::RestoreModule(module, context->patches);
                return false;
            }
        }
        const ImportRedirect bass_redirects[] = {
            {"BASS_StreamCreateFile", reinterpret_cast<ULONG_PTR>(&RedirectBassStreamCreateFile)},
            {"BASS_MusicLoad", reinterpret_cast<ULONG_PTR>(&RedirectBassMusicLoad)},
            {"BASS_SampleLoad", reinterpret_cast<ULONG_PTR>(&RedirectBassSampleLoad)}
        };
        for (const ImportRedirect& redirect : bass_redirects) {
            if (!vcsml_iat::Apply(module, "bass.dll", redirect.symbol,
                    redirect.replacement, context->patches)) {
                vcsml_iat::RestoreModule(module, context->patches);
                return false;
            }
        }
    }
    return true;
}


struct VcsLdrDllLoadedNotificationData {
    ULONG Flags;
    PUNICODE_STRING FullDllName;
    PUNICODE_STRING BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};

struct VcsLdrDllUnloadedNotificationData {
    ULONG Flags;
    PUNICODE_STRING FullDllName;
    PUNICODE_STRING BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};

union VcsLdrDllNotificationData {
    VcsLdrDllLoadedNotificationData Loaded;
    VcsLdrDllUnloadedNotificationData Unloaded;
};

using VcsLdrDllNotificationCallback =
    VOID (CALLBACK *)(ULONG, const VcsLdrDllNotificationData*, PVOID);
using VcsLdrRegisterDllNotificationFn =
    NTSTATUS (NTAPI *)(ULONG, VcsLdrDllNotificationCallback, PVOID, PVOID*);
using VcsLdrUnregisterDllNotificationFn = NTSTATUS (NTAPI *)(PVOID);

PVOID g_cleo_dll_notification_cookie = nullptr;
VcsLdrUnregisterDllNotificationFn g_cleo_dll_notification_unregister = nullptr;

bool IsCleoNotificationName(const UNICODE_STRING* name) {
    if (!name || !name->Buffer || (name->Length % sizeof(wchar_t)) != 0)
        return false;
    const int length = static_cast<int>(name->Length / sizeof(wchar_t));
    const wchar_t* runtime_names[] = {
        L"CLEO.asi", L"III.CLEO.asi", L"VC.CLEO.asi"
    };
    for (const wchar_t* expected : runtime_names) {
        if (CompareStringOrdinal(name->Buffer, length, expected, -1, TRUE) == CSTR_EQUAL)
            return true;
    }
    return length >= 5 && CompareStringOrdinal(
        name->Buffer + length - 5, 5, L".cleo", 5, TRUE) == CSTR_EQUAL;
}

VOID CALLBACK OnCleoDllNotification(
    ULONG reason, const VcsLdrDllNotificationData* notification, PVOID) {
    if (!notification || (reason != 1 && reason != 2)) return;
    const UNICODE_STRING* base_name = reason == 1
        ? notification->Loaded.BaseDllName
        : notification->Unloaded.BaseDllName;
    if (IsCleoNotificationName(base_name))
        InterlockedExchange(&g_cleo_scan_pending, 1);
}

bool RegisterCleoModuleNotifications() {
    if (g_cleo_dll_notification_cookie) return true;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return false;
    auto register_notification = reinterpret_cast<VcsLdrRegisterDllNotificationFn>(
        GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    auto unregister_notification = reinterpret_cast<VcsLdrUnregisterDllNotificationFn>(
        GetProcAddress(ntdll, "LdrUnregisterDllNotification"));
    if (!register_notification || !unregister_notification) return false;
    PVOID cookie = nullptr;
    const NTSTATUS status = register_notification(
        0, &OnCleoDllNotification, nullptr, &cookie);
    if (status < 0 || !cookie) return false;
    g_cleo_dll_notification_cookie = cookie;
    g_cleo_dll_notification_unregister = unregister_notification;
    return true;
}

bool UnregisterCleoModuleNotifications() {
    if (!g_cleo_dll_notification_cookie) return true;
    if (!g_cleo_dll_notification_unregister ||
        g_cleo_dll_notification_unregister(g_cleo_dll_notification_cookie) < 0) {
        Log("could not unregister the CLEO module-load notification; std.vcsasi must remain resident.");
        return false;
    }
    g_cleo_dll_notification_cookie = nullptr;
    g_cleo_dll_notification_unregister = nullptr;
    return true;
}

VOID CALLBACK OnModuleDllNotification(
    ULONG reason, const VcsLdrDllNotificationData* notification, PVOID parameter) {
    if (reason != 1 || !notification || !parameter) return;
    auto* context = static_cast<ModulePathContext*>(parameter);
    const PUNICODE_STRING full_name = notification->Loaded.FullDllName;
    if (!full_name || !full_name->Buffer ||
        (full_name->Length % sizeof(wchar_t)) != 0) return;

    const HMODULE loaded_module =
        static_cast<HMODULE>(notification->Loaded.DllBase);
    const std::size_t path_length = full_name->Length / sizeof(wchar_t);
    if (vcsml_module_path::MatchesLoaderNotificationPath(
            full_name->Buffer, path_length, context->full_path_wide)) {
        SetModulePathContextModule(context, loaded_module);
        // Preserve the original std.asi early IAT interception for the ASI itself.
        context->imports_patched =
            PatchModulePathImports(context, loaded_module, true);
        return;
    }

    // Dependencies are recorded here and patched after LoadLibraryEx returns.
    if (vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
            full_name->Buffer, path_length, context->game_root_wide) &&
        RecordDependentModule(context, loaded_module,
            full_name->Buffer, path_length)) {
        // Extend the original early-import interception to in-root dependencies
        // so their DllMain sees the same path translation context.
        PatchModulePathImports(context, loaded_module, true);
    }
}

class ScopedDllNotification {
public:
    explicit ScopedDllNotification(ModulePathContext* context) {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return;
        auto register_function = reinterpret_cast<VcsLdrRegisterDllNotificationFn>(
            GetProcAddress(ntdll, "LdrRegisterDllNotification"));
        unregister_function_ =
            reinterpret_cast<VcsLdrUnregisterDllNotificationFn>(
                GetProcAddress(ntdll, "LdrUnregisterDllNotification"));
        if (!register_function || !unregister_function_) return;
        active_ = register_function(0, &OnModuleDllNotification,
            context, &cookie_) >= 0;
    }

    ~ScopedDllNotification() {
        if (active_ && unregister_function_)
            unregister_function_(cookie_);
    }

    bool IsActive() const { return active_; }

private:
    PVOID cookie_ = nullptr;
    VcsLdrUnregisterDllNotificationFn unregister_function_ = nullptr;
    bool active_ = false;
};

bool IsModuleStillLoaded(HMODULE module) {
    if (!module) return false;
    HMODULE current = nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(module), &current) != FALSE && current == module;
}

bool IsSameLoadedModulePath(HMODULE module, const std::wstring& expected_path) {
    if (!module || expected_path.empty() || !IsModuleStillLoaded(module))
        return false;
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(
        module, path.data(), static_cast<DWORD>(path.size()));
    return length != 0 && length < path.size() &&
        vcsml_module_path::MatchesLoaderNotificationPath(
            path.data(), length, expected_path);
}


bool RecordLoadedModuleIfWithinGameRoot(
    ModulePathContext* context, HMODULE module) {
    if (!context || !module) return false;
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(
        module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size() ||
        !vcsml_module_path::IsLoaderNotificationPathWithinDirectory(
            path.data(), length, context->game_root_wide))
        return false;
    return RecordDependentModule(context, module, path.data(), length);
}

void PatchCapturedDependencyImports(ModulePathContext* context) {
    if (!context) return;

    std::vector<ModulePathContext::DependentModule> dependencies;
    AcquireSRWLockShared(&context->dependent_modules_lock);
    try {
        dependencies = context->dependent_modules;
    } catch (...) {
        ReleaseSRWLockShared(&context->dependent_modules_lock);
        Log("could not snapshot the module dependency list for import patching.");
        return;
    }
    ReleaseSRWLockShared(&context->dependent_modules_lock);

    for (const auto& dependency : dependencies) {
        if (!dependency.module || dependency.module == context->module)
            continue;
        const bool still_loaded = dependency.full_path.empty()
            ? IsModuleStillLoaded(dependency.module)
            : IsSameLoadedModulePath(dependency.module, dependency.full_path);
        if (!still_loaded) continue;
        if (!PatchModulePathImports(context, dependency.module, true))
            Log("could not patch path imports in dependency module %p",
                static_cast<void*>(dependency.module));
    }
}


HMODULE LoadLibraryAWithModuleContext(ModulePathContext* context, LPCSTR path) {
    if (!context) return ::LoadLibraryA(path);
    if (IsModuleLoading(context)) return ::LoadLibraryA(path);
    HMODULE loaded = nullptr;
    {
        ScopedDllNotification notification(context);
        loaded = ::LoadLibraryA(path);
    }
    if (loaded) {
        RecordLoadedModuleIfWithinGameRoot(context, loaded);
        PatchCapturedDependencyImports(context);
    }
    return loaded;
}

HMODULE LoadLibraryWWithModuleContext(ModulePathContext* context, LPCWSTR path) {
    if (!context) return ::LoadLibraryW(path);
    if (IsModuleLoading(context)) return ::LoadLibraryW(path);
    HMODULE loaded = nullptr;
    {
        ScopedDllNotification notification(context);
        loaded = ::LoadLibraryW(path);
    }
    if (loaded) {
        RecordLoadedModuleIfWithinGameRoot(context, loaded);
        PatchCapturedDependencyImports(context);
    }
    return loaded;
}

HMODULE LoadLibraryExAWithModuleContext(
    ModulePathContext* context, LPCSTR path, HANDLE file, DWORD flags) {
    if (!context) return ::LoadLibraryExA(path, file, flags);
    if (IsModuleLoading(context)) return ::LoadLibraryExA(path, file, flags);
    HMODULE loaded = nullptr;
    {
        ScopedDllNotification notification(context);
        loaded = ::LoadLibraryExA(path, file, flags);
    }
    if (loaded) {
        RecordLoadedModuleIfWithinGameRoot(context, loaded);
        PatchCapturedDependencyImports(context);
    }
    return loaded;
}

HMODULE LoadLibraryExWWithModuleContext(
    ModulePathContext* context, LPCWSTR path, HANDLE file, DWORD flags) {
    if (!context) return ::LoadLibraryExW(path, file, flags);
    if (IsModuleLoading(context)) return ::LoadLibraryExW(path, file, flags);
    HMODULE loaded = nullptr;
    {
        ScopedDllNotification notification(context);
        loaded = ::LoadLibraryExW(path, file, flags);
    }
    if (loaded) {
        RecordLoadedModuleIfWithinGameRoot(context, loaded);
        PatchCapturedDependencyImports(context);
    }
    return loaded;
}

void RestoreModulePathImports(ModulePathContext* context) {
    if (!context) return;
    ScopedSrwExclusiveLock patches_guard(context->patches_lock);
    if (context->module) {
        const bool primary_live = context->full_path_wide.empty()
            ? IsModuleStillLoaded(context->module)
            : IsSameLoadedModulePath(context->module, context->full_path_wide);
        if (primary_live)
            vcsml_iat::RestoreModule(context->module, context->patches);
        else
            vcsml_iat::DiscardModule(context->module, context->patches);
    }
    std::vector<ModulePathContext::DependentModule> dependencies;
    AcquireSRWLockShared(&context->dependent_modules_lock);
    try {
        dependencies = context->dependent_modules;
    } catch (...) {
        ReleaseSRWLockShared(&context->dependent_modules_lock);
        Log("could not snapshot the module dependency list for import restoration.");
        return;
    }
    ReleaseSRWLockShared(&context->dependent_modules_lock);

    for (const auto& dependency : dependencies) {
        if (!dependency.module || dependency.module == context->module) continue;
        const bool still_loaded = dependency.full_path.empty()
            ? IsModuleStillLoaded(dependency.module)
            : IsSameLoadedModulePath(dependency.module, dependency.full_path);
        if (still_loaded)
            vcsml_iat::RestoreModule(dependency.module, context->patches);
        else
            vcsml_iat::DiscardModule(dependency.module, context->patches);
    }
}

bool ConvertCleoModulePathToAnsi(const std::wstring& wide, std::string& ansi) {
    const int required = WideCharToMultiByte(
        CP_ACP, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1) return false;
    std::vector<char> buffer(static_cast<std::size_t>(required));
    if (!WideCharToMultiByte(CP_ACP, 0, wide.c_str(), -1,
            buffer.data(), required, nullptr, nullptr))
        return false;
    ansi.assign(buffer.data());
    return !ansi.empty();
}

bool GetLoadedModuleFullPath(HMODULE module, std::wstring& full_path) {
    if (!module) return false;
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetModuleFileNameW(
        module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return false;
    return vcsml_module_path::FullPathW(
        std::wstring(buffer.data(), length), full_path);
}

bool HasModulePathContextForHandle(HMODULE module) {
    if (!module) return false;
    bool found = false;
    AcquireSRWLockShared(&g_module_path_context_lock);
    for (ModulePathContext* context : g_module_path_contexts) {
        if (ContextOwnsModule(context, module)) {
            found = true;
            break;
        }
    }
    ReleaseSRWLockShared(&g_module_path_context_lock);
    return found;
}

ModulePathContext* RegisterExternalCleoModule(
    HMODULE module, const std::wstring& full_path_wide,
    const std::string& full_path) {
    if (!module || !vcsml_module_path::IsWithinRoot(full_path, g_game_root))
        return nullptr;
    auto* context = new (std::nothrow) ModulePathContext();
    if (!context) return nullptr;
    context->game_root = g_game_root;
    context->translation_directory = vcsml_module_path::ParentDirectory(full_path);
    context->full_path_wide = full_path_wide;
    std::wstring root_wide;
    if (!vcsml_module_path::ToWide(g_game_root, root_wide) ||
        !vcsml_module_path::FullPathW(root_wide, context->game_root_wide)) {
        delete context;
        return nullptr;
    }
    const std::size_t slash = full_path.find_last_of("\\\\/");
    context->module_name = LowerAscii(full_path.substr(
        slash == std::string::npos ? 0 : slash + 1));
    context->cleo_module = true;
    InterlockedExchange(&context->loading, 0);
    context->patches.reserve(128);
    SetModulePathContextModule(context, module);
    RegisterModulePathContext(context);
    if (!PatchModulePathImports(context, module, true)) {
        RestoreModulePathImports(context);
        UnregisterModulePathContext(context);
        delete context;
        return nullptr;
    }
    context->imports_patched = true;
    try {
        g_external_cleo_contexts.push_back(context);
    } catch (...) {
        RestoreModulePathImports(context);
        UnregisterModulePathContext(context);
        delete context;
        return nullptr;
    }
    return context;
}

void PruneExternalCleoContexts() {
    for (std::size_t index = 0; index < g_external_cleo_contexts.size();) {
        ModulePathContext* context = g_external_cleo_contexts[index];
        if (context && context->module && IsSameLoadedModulePath(
                context->module, context->full_path_wide)) {
            ++index;
            continue;
        }
        if (context) {
            RestoreModulePathImports(context);
            UnregisterModulePathContext(context);
            if (context == g_cleo_runtime_context) {
                g_cleo_runtime_context = nullptr;
                g_cleo_runtime_module = nullptr;
                InterlockedExchange(&g_cleo_runtime_available, 0);
                InterlockedExchange(&g_cleo_runtime_version, 0);
            }
            delete context;
        }
        g_external_cleo_contexts.erase(
            g_external_cleo_contexts.begin() + index);
    }
}

void CleanupExternalCleoContexts() {
    for (auto it = g_external_cleo_contexts.rbegin();
         it != g_external_cleo_contexts.rend(); ++it) {
        ModulePathContext* context = *it;
        if (!context) continue;
        RestoreModulePathImports(context);
        UnregisterModulePathContext(context);
        delete context;
    }
    g_external_cleo_contexts.clear();
    g_cleo_runtime_context = nullptr;
    g_cleo_runtime_module = nullptr;
    InterlockedExchange(&g_cleo_runtime_available, 0);
    InterlockedExchange(&g_cleo_runtime_version, 0);
    InterlockedExchange(&g_cleo_has_no_folder, 1);
    InterlockedExchange(&g_cleo_scan_pending, 0);
}

std::uint32_t ReadCleoRuntimeVersion(HMODULE module) {
    if (!module) return 0;
    using GetCleoVersionFn = std::uint32_t (WINAPI*)();
    const char* exports[] = {
        "_CLEO_GetVersion@0", "?CLEO_GetVersion@@YAIXZ", "CLEO_GetVersion"
    };
    for (const char* name : exports) {
        FARPROC address = GetProcAddress(module, name);
        if (address)
            return reinterpret_cast<GetCleoVersionFn>(address)();
    }
    return 0;
}

bool DiscoverCleoRuntime() {
    if (g_game_root.empty()) return false;
    if (g_cleo_runtime_context && g_cleo_runtime_module &&
        IsSameLoadedModulePath(g_cleo_runtime_module,
            g_cleo_runtime_context->full_path_wide))
        return true;
    static const char* runtime_names[] = {
        "CLEO.asi", "III.CLEO.asi", "VC.CLEO.asi"
    };
    for (const char* name : runtime_names) {
        HMODULE module = GetModuleHandleA(name);
        if (!module) continue;
        std::wstring full_path_wide;
        std::string full_path;
        if (!GetLoadedModuleFullPath(module, full_path_wide) ||
            !ConvertCleoModulePathToAnsi(full_path_wide, full_path)) {
            Log("CLEO runtime was found but its module path could not be resolved: %s", name);
            continue;
        }
        ModulePathContext* context = RegisterExternalCleoModule(
            module, full_path_wide, full_path);
        if (!context) {
            Log("CLEO runtime was found but its original std.asi path translators could not be installed: %s", name);
            continue;
        }
        g_cleo_runtime_context = context;
        g_cleo_runtime_module = module;
        InterlockedExchange(&g_cleo_runtime_version,
            static_cast<LONG>(ReadCleoRuntimeVersion(module)));
        const DWORD attributes = GetFileAttributesA((g_game_root + "CLEO").c_str());
        InterlockedExchange(&g_cleo_has_no_folder,
            attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ? 1 : 0);
        InterlockedExchange(&g_cleo_runtime_available, 1);
        Log("discovered CLEO runtime through the original std.asi module lookup: %s (version 0x%08lX, CLEO folder %s).",
            name, static_cast<unsigned long>(g_cleo_runtime_version),
            g_cleo_has_no_folder ? "missing" : "present");
        return true;
    }
    return false;
}

void DiscoverLoadedCleoModules() {
    if (InterlockedCompareExchange(&g_cleo_runtime_available, 0, 0) == 0)
        return;
    HANDLE snapshot = CreateToolhelp32Snapshot(
        TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry)) {
        do {
            const std::wstring module_name(entry.szModule);
            const std::size_t dot = module_name.find_last_of(L'.');
            if (dot == std::wstring::npos ||
                CompareStringOrdinal(module_name.data() + dot,
                    static_cast<int>(module_name.size() - dot),
                    L".cleo", 5, TRUE) != CSTR_EQUAL ||
                HasModulePathContextForHandle(entry.hModule))
                continue;
            std::wstring full_path_wide;
            std::string full_path;
            if (!GetLoadedModuleFullPath(entry.hModule, full_path_wide) ||
                !ConvertCleoModulePathToAnsi(full_path_wide, full_path))
                continue;
            if (RegisterExternalCleoModule(
                    entry.hModule, full_path_wide, full_path)) {
                Log("registered an already-loaded CLEO module using the original std.asi module walk: %s",
                    full_path.c_str());
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
}

void UpdateCleoRuntimeState() {
    if (InterlockedCompareExchange(&g_cleo_runtime_available, 0, 0) == 0)
        return;
    const DWORD attributes = GetFileAttributesA((g_game_root + "CLEO").c_str());
    InterlockedExchange(&g_cleo_has_no_folder,
        attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ? 1 : 0);
}

bool HasLiveModulesInPathContext(ModulePathContext* context) {
    if (!context) return false;
    if (context->module) {
        const bool primary_live = context->full_path_wide.empty()
            ? IsModuleStillLoaded(context->module)
            : IsSameLoadedModulePath(context->module, context->full_path_wide);
        if (primary_live) return true;
    }

    std::vector<ModulePathContext::DependentModule> dependencies;
    AcquireSRWLockShared(&context->dependent_modules_lock);
    try {
        dependencies = context->dependent_modules;
    } catch (...) {
        ReleaseSRWLockShared(&context->dependent_modules_lock);
        return true; // Retain the context rather than risk dangling IAT redirects.
    }
    ReleaseSRWLockShared(&context->dependent_modules_lock);

    for (const auto& dependency : dependencies) {
        if (!dependency.module || dependency.module == context->module) continue;
        const bool still_loaded = dependency.full_path.empty()
            ? IsModuleStillLoaded(dependency.module)
            : IsSameLoadedModulePath(dependency.module, dependency.full_path);
        if (still_loaded) return true;
    }
    return false;
}

bool RetainOrphanedModulePathContext(ModulePathContext* context) {
    if (!context) return false;
    if (!PinStdVcsasiUntilProcessExit()) {
        Log("could not pin std.vcsasi while a dependency still uses its path redirects.");
        return false;
    }
    AcquireSRWLockExclusive(&g_orphaned_module_path_contexts_lock);
    try {
        g_orphaned_module_path_contexts.push_back(context);
    } catch (...) {
        ReleaseSRWLockExclusive(&g_orphaned_module_path_contexts_lock);
        // Keep the context registered and intentionally leak it until process
        // exit; removing it would leave live dependency IATs without a context.
        Log("could not track an orphaned module path context; retaining it until process exit.");
        return true;
    }
    ReleaseSRWLockExclusive(&g_orphaned_module_path_contexts_lock);
    return true;
}

void HandleFailedLoadedModuleRelease(
    LoadedModule& entry, bool& keep_process_resident) {
    ModulePathContext* context = entry.path_context;
    if (!context) {
        entry.handle = nullptr;
        return;
    }

    if (HasLiveModulesInPathContext(context)) {
        // FreeLibrary failed, but the module or one of its in-root
        // dependencies is still live. Keep the registered path context
        // and host callbacks alive until those images unload.
        keep_process_resident = true;
        if (!RetainOrphanedModulePathContext(context)) {
            // Pinning can fail only in an exceptional loader state.
            // Do not unregister or delete a context that live IATs
            // may still reference; intentionally retain it to process exit.
            Log("critical: could not pin std.vcsasi after a failed module release; retaining live path context: %s",
                entry.identity.c_str());
        }
    } else {
        RestoreModulePathImports(context);
        UnregisterModulePathContext(context);
        delete context;
        UnregisterAsiSearchDirectory(entry.identity);
    }

    entry.path_context = nullptr;
    entry.handle = nullptr;
}

void PruneOrphanedModulePathContexts() {
    std::vector<ModulePathContext*> contexts;
    AcquireSRWLockExclusive(&g_orphaned_module_path_contexts_lock);
    for (auto it = g_orphaned_module_path_contexts.begin();
         it != g_orphaned_module_path_contexts.end();) {
        if (!HasLiveModulesInPathContext(*it)) {
            try {
                contexts.push_back(*it);
            } catch (...) {
                ++it;
                continue;
            }
            it = g_orphaned_module_path_contexts.erase(it);
        } else {
            ++it;
        }
    }
    ReleaseSRWLockExclusive(&g_orphaned_module_path_contexts_lock);

    for (ModulePathContext* context : contexts) {
        if (!context) continue;
        RestoreModulePathImports(context);
        UnregisterModulePathContext(context);
        delete context;
    }
}

bool ReleaseLoadedModule(LoadedModule& entry) {
    if (entry.handle && !FreeLibrary(entry.handle)) {
        Log("FreeLibrary failed while unloading mod module.");
        return false;
    }
    if (entry.path_context) {
        ModulePathContext* context = entry.path_context;
        if (HasLiveModulesInPathContext(context)) {
            if (context->module &&
                !(context->full_path_wide.empty()
                    ? IsModuleStillLoaded(context->module)
                    : IsSameLoadedModulePath(context->module, context->full_path_wide))) {
                RemoveDependentModule(context, context->module);
                context->module = nullptr;
            }
            if (!RetainOrphanedModulePathContext(context)) {
                RestoreModulePathImports(context);
                UnregisterModulePathContext(context);
                delete context;
            }
        } else {
            RestoreModulePathImports(context);
            UnregisterModulePathContext(context);
            delete context;
        }
        entry.path_context = nullptr;
    }
    entry.handle = nullptr;
    PruneOrphanedModulePathContexts();
    return true;
}

bool ReadExact(HANDLE file, void* destination, DWORD bytes) {
    DWORD read = 0;
    return ReadFile(file, destination, bytes, &read, nullptr) != FALSE && read == bytes;
}

bool IsAmd64PeImage(const std::string& path, WORD& machine) {
    machine = 0;

    HANDLE file = CreateFileA(vcsml_module_path::ExtendedLengthPathA(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER file_size{};
    bool valid = GetFileSizeEx(file, &file_size) != FALSE;
    IMAGE_DOS_HEADER dos{};

    if (valid) {
        valid = ReadExact(file, &dos, sizeof(dos)) &&
                dos.e_magic == IMAGE_DOS_SIGNATURE &&
                dos.e_lfanew >= static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) &&
                static_cast<ULONGLONG>(dos.e_lfanew) +
                    sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + sizeof(WORD) <=
                    static_cast<ULONGLONG>(file_size.QuadPart);
    }

    if (valid) {
        LARGE_INTEGER offset{};
        offset.QuadPart = dos.e_lfanew;
        valid = SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) != FALSE;
    }

    DWORD signature = 0;
    IMAGE_FILE_HEADER header{};
    WORD optional_magic = 0;

    if (valid) valid = ReadExact(file, &signature, sizeof(signature));
    if (valid) valid = ReadExact(file, &header, sizeof(header));
    if (valid && header.SizeOfOptionalHeader < sizeof(WORD))
        valid = false;
    if (valid) {
        LARGE_INTEGER optional_offset{};
        optional_offset.QuadPart =
            static_cast<LONGLONG>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
        valid = SetFilePointerEx(file, optional_offset, nullptr, FILE_BEGIN) != FALSE &&
                ReadExact(file, &optional_magic, sizeof(optional_magic));
    }

    if (valid) {
        machine = header.Machine;
        valid = signature == IMAGE_NT_SIGNATURE &&
                header.Machine == IMAGE_FILE_MACHINE_AMD64 &&
                optional_magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    }

    CloseHandle(file);
    return valid;
}

bool HasVcsPluginInitExport(const std::string& path) {
    // DONT_RESOLVE_DLL_REFERENCES maps the PE image without running DllMain
    // or resolving dependencies. GetProcAddress can therefore inspect the
    // export table without executing an untrusted plugin during discovery.
    HMODULE image = LoadLibraryExA(
        vcsml_module_path::ExtendedLengthPathA(path).c_str(),
        nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!image) return false;
    const bool found = GetProcAddress(image, "VCSPLUGIN_Init") != nullptr;
    FreeLibrary(image);
    return found;
}

bool IsX86PeImage(const std::string& path, WORD& machine) {
    machine = 0;
    HANDLE file = CreateFileA(vcsml_module_path::ExtendedLengthPathA(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER file_size{};
    bool valid = GetFileSizeEx(file, &file_size) != FALSE;
    IMAGE_DOS_HEADER dos{};
    if (valid) {
        valid = ReadExact(file, &dos, sizeof(dos)) &&
            dos.e_magic == IMAGE_DOS_SIGNATURE &&
            dos.e_lfanew >= static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) &&
            static_cast<ULONGLONG>(dos.e_lfanew) + sizeof(DWORD) +
                sizeof(IMAGE_FILE_HEADER) + sizeof(WORD) <=
                static_cast<ULONGLONG>(file_size.QuadPart);
    }

    if (valid) {
        LARGE_INTEGER offset{};
        offset.QuadPart = dos.e_lfanew;
        valid = SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) != FALSE;
    }

    DWORD signature = 0;
    IMAGE_FILE_HEADER header{};
    WORD optional_magic = 0;
    if (valid) valid = ReadExact(file, &signature, sizeof(signature));
    if (valid) valid = ReadExact(file, &header, sizeof(header));
    if (valid && header.SizeOfOptionalHeader < sizeof(WORD)) valid = false;
    if (valid) {
        LARGE_INTEGER offset{};
        offset.QuadPart = static_cast<LONGLONG>(dos.e_lfanew) +
            sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
        valid = SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) != FALSE &&
            ReadExact(file, &optional_magic, sizeof(optional_magic));
    }

    if (valid) {
        machine = header.Machine;
        valid = signature == IMAGE_NT_SIGNATURE &&
            header.Machine == IMAGE_FILE_MACHINE_I386 &&
            optional_magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    }

    CloseHandle(file);
    return valid;
}

bool ReadPeFileRange(HANDLE file, ULONGLONG file_size,
                     ULONGLONG offset, void* destination, DWORD size) {
    if (!file || !destination || offset > file_size ||
        static_cast<ULONGLONG>(size) > file_size - offset)
        return false;
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    return SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE &&
        ReadExact(file, destination, size);
}

bool PeRvaToFileOffset(
    const IMAGE_SECTION_HEADER* sections, WORD section_count,
    DWORD size_of_headers, DWORD rva, DWORD size,
    ULONGLONG file_size, ULONGLONG& offset) {
    if (rva < size_of_headers) {
        if (size > size_of_headers - rva ||
            static_cast<ULONGLONG>(rva) + size > file_size)
            return false;
        offset = rva;
        return true;
    }

    for (WORD i = 0; i < section_count; ++i) {
        const IMAGE_SECTION_HEADER& section = sections[i];
        const DWORD extent = (std::max)(section.Misc.VirtualSize, section.SizeOfRawData);
        if (rva < section.VirtualAddress ||
            rva - section.VirtualAddress >= extent)
            continue;

        const DWORD delta = rva - section.VirtualAddress;
        if (delta > section.SizeOfRawData ||
            size > section.SizeOfRawData - delta)
            return false;
        const ULONGLONG raw_offset =
            static_cast<ULONGLONG>(section.PointerToRawData) + delta;
        if (raw_offset > file_size ||
            static_cast<ULONGLONG>(size) > file_size - raw_offset)
            return false;
        offset = raw_offset;
        return true;
    }
    return false;
}

bool HasX86BridgeExports(const std::string& path) {
    HANDLE file = CreateFileA(vcsml_module_path::ExtendedLengthPathA(path).c_str(),
        GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size{};
    bool valid = GetFileSizeEx(file, &size) != FALSE && size.QuadPart > 0;
    IMAGE_DOS_HEADER dos{};
    if (valid) {
        valid = ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
            0, &dos, sizeof(dos)) &&
            dos.e_magic == IMAGE_DOS_SIGNATURE &&
            dos.e_lfanew >= static_cast<LONG>(sizeof(IMAGE_DOS_HEADER));
    }

    DWORD signature = 0;
    IMAGE_FILE_HEADER header{};
    IMAGE_OPTIONAL_HEADER32 optional{};
    if (valid) {
        const ULONGLONG nt_offset = static_cast<ULONGLONG>(dos.e_lfanew);
        valid = ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
            nt_offset, &signature, sizeof(signature)) &&
            signature == IMAGE_NT_SIGNATURE &&
            ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
                nt_offset + sizeof(signature), &header, sizeof(header)) &&
            header.Machine == IMAGE_FILE_MACHINE_I386 &&
            header.NumberOfSections > 0 && header.NumberOfSections <= 96 &&
            header.SizeOfOptionalHeader >= sizeof(IMAGE_OPTIONAL_HEADER32) &&
            ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
                nt_offset + sizeof(signature) + sizeof(header),
                &optional, sizeof(optional)) &&
            optional.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    }

    std::vector<IMAGE_SECTION_HEADER> sections;
    IMAGE_EXPORT_DIRECTORY directory{};
    if (valid) {
        sections.resize(header.NumberOfSections);
        const ULONGLONG section_offset =
            static_cast<ULONGLONG>(dos.e_lfanew) + sizeof(signature) +
            sizeof(header) + header.SizeOfOptionalHeader;
        valid = ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
            section_offset, sections.data(),
            static_cast<DWORD>(sections.size() * sizeof(IMAGE_SECTION_HEADER)));
    }

    bool has_initialize = false;
    bool has_tick = false;
    bool has_shutdown = false;
    if (valid) {
        const IMAGE_DATA_DIRECTORY exports =
            optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        ULONGLONG directory_offset = 0;
        valid = exports.VirtualAddress != 0 &&
            exports.Size >= sizeof(directory) &&
            PeRvaToFileOffset(sections.data(), header.NumberOfSections,
                optional.SizeOfHeaders, exports.VirtualAddress,
                sizeof(directory), static_cast<ULONGLONG>(size.QuadPart),
                directory_offset) &&
            ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
                directory_offset, &directory, sizeof(directory)) &&
            directory.NumberOfNames > 0 && directory.NumberOfNames <= 65536 &&
            directory.AddressOfNames != 0;
    }

    if (valid) {
        for (DWORD i = 0; i < directory.NumberOfNames; ++i) {
            DWORD name_rva = 0;
            ULONGLONG name_offset = 0;
            const ULONGLONG names_rva =
                static_cast<ULONGLONG>(directory.AddressOfNames) +
                static_cast<ULONGLONG>(i) * sizeof(DWORD);
            if (names_rva > UINT32_MAX ||
                !PeRvaToFileOffset(sections.data(), header.NumberOfSections,
                    optional.SizeOfHeaders, static_cast<DWORD>(names_rva),
                    sizeof(name_rva), static_cast<ULONGLONG>(size.QuadPart),
                    name_offset) ||
                !ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
                    name_offset, &name_rva, sizeof(name_rva)))
                break;

            ULONGLONG string_offset = 0;
            if (!PeRvaToFileOffset(sections.data(), header.NumberOfSections,
                    optional.SizeOfHeaders, name_rva, 1,
                    static_cast<ULONGLONG>(size.QuadPart), string_offset))
                continue;

            char name[96] = {};
            bool terminated = false;
            for (DWORD character = 0; character < sizeof(name); ++character) {
                if (!ReadPeFileRange(file, static_cast<ULONGLONG>(size.QuadPart),
                        string_offset + character, &name[character], 1))
                    break;
                if (name[character] == '\0') {
                    terminated = true;
                    break;
                }
            }
            if (!terminated) continue;

            const char* export_name = name;
            if (export_name[0] == '_') ++export_name;
            if (std::strcmp(export_name, VCSML_BRIDGE_EXPORT_INITIALIZE) == 0)
                has_initialize = true;
            else if (std::strcmp(export_name, VCSML_BRIDGE_EXPORT_TICK) == 0)
                has_tick = true;
            else if (std::strcmp(export_name, VCSML_BRIDGE_EXPORT_SHUTDOWN) == 0)
                has_shutdown = true;

            if (has_initialize && has_tick && has_shutdown) break;
        }
    }

    CloseHandle(file);
    return valid && has_initialize && has_tick && has_shutdown;
}

std::string MakeIdentity(const modloader_file_t* file, const std::string& key) {
    const std::uint64_t mod_id = file && file->parent ? file->parent->id : 0;
    return std::to_string(mod_id) + ":" + key;
}

using namespace vcsml_bridge;

bool ReadPipeExact(HANDLE pipe, void* data, DWORD size,
                   BridgeWorker* notification_worker = nullptr) {
    auto* cursor = static_cast<unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!ReadFile(pipe, cursor + total, size - total, &read, nullptr)) {
            const DWORD error = GetLastError();
            // The server endpoint is intentionally created with PIPE_NOWAIT so
            // ConnectNamedPipe can be polled. An idle pipe is not a disconnect:
            // keep the host RPC thread alive until the peer sends data or closes.
            if (error == ERROR_NO_DATA || error == ERROR_PIPE_LISTENING) {
                if (total == 0 && notification_worker &&
                    TryDispatchQueuedRemoteHookNotification(notification_worker))
                    continue;
                Sleep(1);
                continue;
            }
            return false;
        }
        if (read == 0) return false;
        total += read;
    }
    return true;
}

bool ReadPipeExactTimeout(HANDLE pipe, void* data, DWORD size, DWORD timeout_ms) {
    auto* cursor = static_cast<unsigned char*>(data);
    const DWORD started = GetTickCount();
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!ReadFile(pipe, cursor + total, size - total, &read, nullptr)) {
            const DWORD error = GetLastError();
            if (error != ERROR_NO_DATA && error != ERROR_PIPE_LISTENING)
                return false;
            if (static_cast<DWORD>(GetTickCount() - started) >= timeout_ms) {
                SetLastError(ERROR_TIMEOUT);
                return false;
            }
            Sleep(1);
            continue;
        }
        if (read == 0) return false;
        total += read;
    }
    return true;
}

bool WritePipeExact(HANDLE pipe, const void* data, DWORD size,
                    DWORD timeout_ms = 5000) {
    const auto* cursor = static_cast<const unsigned char*>(data);
    const DWORD started = GetTickCount();
    DWORD total = 0;
    while (total < size) {
        DWORD written = 0;
        const BOOL okay = WriteFile(
            pipe, cursor + total, size - total, &written, nullptr);
        if (written != 0) {
            total += written;
            if (total == size) return true;
        }

        DWORD error = ERROR_SUCCESS;
        if (!okay) error = GetLastError();

        // For a byte-type PIPE_NOWAIT server handle, WriteFile may succeed
        // while writing zero bytes when the outbound buffer is full. A failed
        // call can also report the same temporary backpressure. In either
        // case the peer must be allowed to drain the pipe before retrying.
        if (okay && written != 0) continue;
        if (!okay && error != ERROR_NO_DATA && error != ERROR_PIPE_LISTENING)
            return false;

        if (timeout_ms == 0 ||
            static_cast<DWORD>(GetTickCount() - started) >= timeout_ms) {
            SetLastError(ERROR_TIMEOUT);
            return false;
        }
        Sleep(1);
    }
    return true;
}

bool SendBridgeResponse(BridgeWorker* worker, const MessageHeader& request,
                        const void* payload, DWORD payload_size) {
    if (!worker || worker->pipe == INVALID_HANDLE_VALUE ||
        payload_size > VCSML_BRIDGE_MAX_MESSAGE)
        return false;

    // Keep each response frame contiguous with respect to the shutdown writer.
    ScopedBridgePipeWriteLock write_lock(worker->pipe_write_lock);
    MessageHeader response{};
    response.magic = kMagic;
    response.version = kVersion;
    response.type = request.type | kResponseBit;
    response.payload_size = payload_size;
    response.request_id = request.request_id;
    return WritePipeExact(worker->pipe, &response, sizeof(response)) &&
        (payload_size == 0 || WritePipeExact(worker->pipe, payload, payload_size));
}

bool BuildSafeGamePath(const std::string& relative, std::string& full_path) {
    std::string normalized;
    if (!NormalizeRelative(relative.data(), relative.size(), normalized))
        return false;
    full_path = g_game_root + normalized;
    return true;
}

bool ResolveVcsfsOverlayPath(const std::string& relative, std::string& resolved_path) {
    if (!g_plugin || !g_plugin->loader || !g_plugin->loader->FindSharedData)
        return false;

    modloader_shdata_t* shared = g_plugin->loader->FindSharedData(
        VCSML_VCSFS_RESOLVE_GAME_PATH_SHARED_DATA);
    if (!shared || shared->type != MODLOADER_SHDATA_FUNCTION || !shared->f)
        return false;

    const auto resolver =
        reinterpret_cast<VCSML_VcsfsResolveGamePathFn>(shared->f);
    std::vector<char> buffer(32768, '\0');
    if (!resolver(relative.c_str(), buffer.data(),
            static_cast<uint32_t>(buffer.size())))
        return false;

    buffer.back() = '\0';
    resolved_path.assign(buffer.data());
    return !resolved_path.empty();
}

bool ResolveBridgeGameFilePath(
    const std::string& relative, std::string& full_path) {
    if (!BuildSafeGamePath(relative, full_path))
        return false;

    std::string overlay_path;
    if (ResolveVcsfsOverlayPath(relative, overlay_path))
        full_path = std::move(overlay_path);
    return true;
}

bool BuildSafeModulePath(const BridgeWorker* worker, const std::string& relative,
                         std::string& full_path) {
    if (!worker || worker->module_path.empty()) return false;
    std::string normalized;
    if (!NormalizeRelative(relative.data(), relative.size(), normalized))
        return false;
    const std::size_t slash = worker->module_path.find_last_of("\\/");
    if (slash == std::string::npos) return false;
    full_path = worker->module_path.substr(0, slash + 1) + normalized;
    return true;
}

bool ReadModuleResource(const BridgeWorker* worker, const std::string& relative,
                    std::vector<unsigned char>& contents) {
    std::string full_path;
    if (!BuildSafeModulePath(worker, relative, full_path)) return false;
    HANDLE file = CreateFileA(vcsml_module_path::ExtendedLengthPathA(full_path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size{};
    bool okay = GetFileSizeEx(file, &size) && size.QuadPart >= 0 &&
        static_cast<ULONGLONG>(size.QuadPart) <= VCSML_BRIDGE_MAX_MESSAGE;
    if (okay) {
        contents.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD read = 0;
        if (!contents.empty() &&
            (!ReadFile(file, contents.data(), static_cast<DWORD>(contents.size()),
                       &read, nullptr) || read != contents.size())) {
            contents.clear();
            okay = false;
        }
    }
    CloseHandle(file);
    return okay;
}

bool WriteModuleResource(const BridgeWorker* worker, const std::string& relative,
                         const unsigned char* data, std::size_t size) {
    if (size > VCSML_BRIDGE_MAX_MESSAGE || (size && !data)) return false;
    std::string full_path;
    if (!BuildSafeModulePath(worker, relative, full_path)) return false;
    HANDLE file = CreateFileA(vcsml_module_path::ExtendedLengthPathA(full_path).c_str(),
        GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool okay = size == 0 ||
        (WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr) && written == size);
    CloseHandle(file);
    if (!okay) DeleteFileA(vcsml_module_path::ExtendedLengthPathA(full_path).c_str());
    return okay;
}

bool GetImageInfo(HMODULE module, MainModuleInfo& info) {
    if (!module) return false;
    const auto* base = reinterpret_cast<const unsigned char*>(module);
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(base, &memory, sizeof(memory)) != sizeof(memory) ||
        memory.State != MEM_COMMIT ||
        (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
        return false;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) ||
        static_cast<std::size_t>(dos->e_lfanew) > 0x100000)
        return false;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->OptionalHeader.SizeOfImage == 0)
        return false;

    info.base_address = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(base));
    info.image_size = nt->OptionalHeader.SizeOfImage;
    return true;
}

bool GetMainImageInfo(MainModuleInfo& info) {
    return GetImageInfo(GetModuleHandleA(nullptr), info);
}

bool HashFileFnv1a64(const std::string& path, std::uint64_t& hash) {
    hash = 14695981039346656037ull;
    HANDLE file = CreateFileA(vcsml_module_path::ExtendedLengthPathA(path).c_str(),
        GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    unsigned char buffer[64 * 1024];
    bool okay = true;
    for (;;) {
        DWORD bytes_read = 0;
        if (!ReadFile(file, buffer, sizeof(buffer), &bytes_read, nullptr)) {
            okay = false;
            break;
        }
        if (bytes_read == 0) break;
        for (DWORD i = 0; i < bytes_read; ++i) {
            hash ^= buffer[i];
            hash *= 1099511628211ull;
        }
    }
    CloseHandle(file);
    if (!okay) hash = 0;
    return okay;
}

bool BuildVcsPluginContext(ModulePathContext* path_context) {
    if (!path_context) return false;
    HMODULE game_module = GetModuleHandleA(nullptr);
    MainModuleInfo image{};
    if (!game_module || !GetImageInfo(game_module, image)) return false;

    std::vector<char> executable_path(32768, '\0');
    const DWORD path_length = GetModuleFileNameA(
        game_module, executable_path.data(),
        static_cast<DWORD>(executable_path.size()));
    if (!path_length || path_length >= executable_path.size()) return false;
    std::uint64_t binary_hash = 0;
    if (!HashFileFnv1a64(std::string(executable_path.data(), path_length), binary_hash))
        return false;

    VCSPLUGIN_Context& context = path_context->vcs_plugin_context;
    context = {};
    context.struct_size = static_cast<std::uint32_t>(sizeof(context));
    context.base = static_cast<std::uintptr_t>(image.base_address);
    context.image_size = static_cast<std::size_t>(image.image_size);
    context.module = game_module;
    // The VCS 20th AE executable currently has no PE version resource.
    context.file_version_ms = 0;
    context.file_version_ls = 0;
    context.binary_hash = binary_hash;
    context.mods_loaded = static_cast<std::uint32_t>(
        InterlockedCompareExchange(&g_vcs_plugin_loaded_count, 0, 0));
    context.mods_total = GetVcsPluginCandidateCount();
    if (context.mods_total < context.mods_loaded + 1)
        context.mods_total = context.mods_loaded + 1;
    return true;
}

int CaptureVcsPluginException(
    EXCEPTION_POINTERS* exception_information,
    DWORD& exception_code,
    std::uintptr_t& exception_address) {
    exception_code = ERROR_UNHANDLED_EXCEPTION;
    exception_address = 0;
    if (exception_information && exception_information->ExceptionRecord) {
        exception_code = exception_information->ExceptionRecord->ExceptionCode;
        exception_address = reinterpret_cast<std::uintptr_t>(
            exception_information->ExceptionRecord->ExceptionAddress);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

bool QueryVcsPluginApiVersion(
    HMODULE module, std::uint32_t& version, DWORD& exception_code,
    std::uintptr_t& exception_address) {
    using QueryVersionFn = std::uint32_t (__cdecl*)();
    auto query = reinterpret_cast<QueryVersionFn>(
        GetProcAddress(module, "VCSPLUGIN_GetApiVersion"));
    if (!query) return false;
    exception_code = ERROR_SUCCESS;
    exception_address = 0;
    __try {
        version = query();
        return true;
    } __except (CaptureVcsPluginException(
        GetExceptionInformation(), exception_code, exception_address)) {
        return false;
    }
}

std::uint32_t GetVcsPluginApiVersion(
    HMODULE module, const std::string& module_path) {
    std::uint32_t version = 0;
    DWORD exception_code = ERROR_SUCCESS;
    std::uintptr_t exception_address = 0;
    if (QueryVcsPluginApiVersion(module, version, exception_code, exception_address))
        return vcsml_vcs_plugin::SelectApiVersion(true, version, false, 0);
    if (exception_code != ERROR_SUCCESS) {
        Log("VCSPLUGIN_GetApiVersion raised SEH 0x%08lX at 0x%llX; refusing ambiguous ABI selection.",
            static_cast<unsigned long>(exception_code),
            static_cast<unsigned long long>(exception_address));
        return 0;
    }

    // VCSPLUGIN_Init has the same export name for both ABIs; PE metadata
    // cannot reveal whether it returns void (API v2) or int (API v3).
    // Follow the documented public contract: unmarked modules default to v3.
    // API v2 modules normally declare their ABI through the query export
    // or sidecar. The official SkyGfx-VCS 0.10.0 filename profile is handled
    // below because that upstream release has neither marker.
    const std::string sidecar = module_path + ".vcsplugin.ini";
    const DWORD sidecar_attributes = GetFileAttributesA(sidecar.c_str());
    const bool has_sidecar = sidecar_attributes != INVALID_FILE_ATTRIBUTES &&
        (sidecar_attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    char sidecar_version_text[64] = {};
    if (has_sidecar) {
        GetPrivateProfileStringA(
            "VCSPLUGIN", "ApiVersion", "", sidecar_version_text,
            static_cast<DWORD>(sizeof(sidecar_version_text)), sidecar.c_str());
    }
    const std::uint32_t sidecar_version = has_sidecar
        ? vcsml_vcs_plugin::ParseApiVersionValue(sidecar_version_text)
        : 0;
    if (has_sidecar && sidecar_version == 0) {
        Log("VCSPLUGIN sidecar has a missing or malformed ApiVersion; refusing ambiguous ABI: %s",
            module_path.c_str());
        return 0;
    }
    const std::size_t separator = module_path.find_last_of("\\/");
    const std::string filename = separator == std::string::npos
        ? module_path : module_path.substr(separator + 1);
    // SkyGfx-VCS 0.10.0 is built against the upstream API v2 header and
    // validates ctx->api_version == 2. It has no version-query export, so
    // recognize its public DLL name as a compatibility profile. An explicit
    // sidecar remains authoritative and can override this profile.
    const std::uint32_t known_legacy_version =
        LowerAscii(filename) == "skygfx.dll" ? VCSPLUGIN_API_V2 : 0;
    const std::uint32_t selected = vcsml_vcs_plugin::SelectApiVersion(
        false, 0, has_sidecar, sidecar_version, known_legacy_version);
    if (has_sidecar) {
        Log("selected VCSPLUGIN API v%lu from sidecar: %s",
            static_cast<unsigned long>(selected), module_path.c_str());
    } else if (known_legacy_version != 0) {
        Log("recognized SkyGfx-VCS compatibility profile; selecting API v2: %s",
            module_path.c_str());
    } else {
        Log("no VCSPLUGIN API version marker; selecting documented default API v3: %s",
            module_path.c_str());
    }
    return selected;
}

bool InvokeVcsPluginInitV2(
    FARPROC entry, const VCSPLUGIN_Context* context, DWORD& exception_code,
    std::uintptr_t& exception_address) {
    exception_code = ERROR_SUCCESS;
    exception_address = 0;
    using InitFn = VCSPLUGIN_InitV2;
    __try {
        reinterpret_cast<InitFn>(entry)(context);
        return true;
    } __except (CaptureVcsPluginException(
        GetExceptionInformation(), exception_code, exception_address)) {
        return false;
    }
}

bool InvokeVcsPluginInitV3(
    FARPROC entry, const VCSPLUGIN_Context* context,
    int& result, DWORD& exception_code,
    std::uintptr_t& exception_address) {
    exception_code = ERROR_SUCCESS;
    exception_address = 0;
    result = 0;
    using InitFn = VCSPLUGIN_InitV3;
    __try {
        result = reinterpret_cast<InitFn>(entry)(context);
        return true;
    } __except (CaptureVcsPluginException(
        GetExceptionInformation(), exception_code, exception_address)) {
        return false;
    }
}

bool PinStdVcsasiUntilProcessExit() {
    if (g_std_vcsasi_process_pin) return true;
    HMODULE self = nullptr;
    if (!GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCSTR>(&PinStdVcsasiUntilProcessExit),
            &self))
        return false;
    g_std_vcsasi_process_pin = self;
    return true;
}

void InitializeVcsPlugin(
    HMODULE module, ModulePathContext* path_context,
    const std::string& module_path, bool& initialization_completed) {
    initialization_completed = false;
    FARPROC entry = GetProcAddress(module, "VCSPLUGIN_Init");
    if (!entry || !BuildVcsPluginContext(path_context)) {
        Log("VCSPLUGIN module has no usable init export or game context: %s",
            module_path.c_str());
        return;
    }

    const std::uint32_t api_version =
        GetVcsPluginApiVersion(module, module_path);
    if (api_version != VCSPLUGIN_API_V2 && api_version != VCSPLUGIN_API_V3) {
        Log("unsupported VCSPLUGIN API version %lu (expected 2 or 3): %s",
            static_cast<unsigned long>(api_version), module_path.c_str());
        return;
    }

    VCSPLUGIN_Context& context = path_context->vcs_plugin_context;
    context.api_version = api_version;

    DWORD exception_code = ERROR_SUCCESS;
    std::uintptr_t exception_address = 0;
    if (api_version == VCSPLUGIN_API_V2) {
        if (!InvokeVcsPluginInitV2(entry, &context, exception_code, exception_address)) {
            Log("VCSPLUGIN API v2 initialization raised SEH 0x%08lX at 0x%llX: %s",
                static_cast<unsigned long>(exception_code),
                static_cast<unsigned long long>(exception_address), module_path.c_str());
            return;
        }
        initialization_completed = true; // API v2 reports completion only, not plugin acceptance.
    } else {
        int result = 0;
        if (!InvokeVcsPluginInitV3(entry, &context, result, exception_code, exception_address)) {
            Log("VCSPLUGIN API v3 initialization raised SEH 0x%08lX at 0x%llX: %s",
                static_cast<unsigned long>(exception_code),
                static_cast<unsigned long long>(exception_address), module_path.c_str());
            return;
        }
        initialization_completed = result != 0;
        if (!initialization_completed) {
            Log("VCSPLUGIN API v3 initialization returned 0 (failure): %s",
                module_path.c_str());
            return;
        }
    }

    const auto loaded_count = static_cast<std::uint32_t>(
        InterlockedIncrement(&g_vcs_plugin_loaded_count));
    vcsml_vcs_plugin::UpdateLoadedCount(context, loaded_count);
    // The upstream API keeps one mutable context alive for all plugins.
    // Mod Loader retains one context per module to preserve each module's
    // selected ABI version, so propagate the shared live count to every
    // previously initialized VCSPLUGIN context.
    for (const LoadedModule& loaded : g_loaded_modules) {
        if (!loaded.path_context) continue;
        VCSPLUGIN_Context& previous = loaded.path_context->vcs_plugin_context;
        if (previous.struct_size != sizeof(VCSPLUGIN_Context) ||
            (previous.api_version != VCSPLUGIN_API_V2 &&
             previous.api_version != VCSPLUGIN_API_V3))
            continue;
        vcsml_vcs_plugin::UpdateLoadedCount(previous, loaded_count);
    }
    if (api_version == VCSPLUGIN_API_V2) {
        Log("VCSPLUGIN API v2 initializer returned normally; its void ABI does not report plugin acceptance: %s",
            module_path.c_str());
    } else {
        Log("initialized VCSPLUGIN API v3 (initializer returned nonzero): %s",
            module_path.c_str());
    }
}


bool GetLoadedModuleInfo(const char* module_name, MainModuleInfo& info) {
    if (!module_name || !module_name[0]) return false;
    HMODULE module = nullptr;
    if (!GetModuleHandleExA(0, module_name, &module)) {
        const DWORD error = GetLastError();
        Log("x86 bridge GetModuleInfo could not resolve loaded module '%s' (Win32 error 0x%08lX).",
            module_name, static_cast<unsigned long>(error));
        return false;
    }
    const bool valid = GetImageInfo(module, info);
    if (!valid)
        Log("x86 bridge GetModuleInfo resolved '%s' but its PE image information was invalid.",
            module_name);
    FreeLibrary(module);
    return valid;
}

bool IsMainImageRange(const MainModuleInfo& info, std::uint64_t address,
                      std::uint32_t size) {
    if (size == 0 || address < info.base_address) return false;
    if (info.image_size > UINT64_MAX - info.base_address) return false;
    const std::uint64_t image_end = info.base_address + info.image_size;
    if (address >= image_end || size > image_end - address) return false;
    return true;
}

bool AcquireLoadedModuleRange(std::uint64_t module_base, std::uint64_t address,
                              std::uint32_t size, HMODULE& pinned_module) {
    pinned_module = nullptr;
    if (!module_base || module_base > static_cast<std::uint64_t>(
            (std::numeric_limits<std::uintptr_t>::max)()))
        return false;
    HMODULE module = reinterpret_cast<HMODULE>(
        static_cast<std::uintptr_t>(module_base));
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCSTR>(module), &pinned_module) ||
        pinned_module != module) {
        if (pinned_module) FreeLibrary(pinned_module);
        pinned_module = nullptr;
        return false;
    }
    MainModuleInfo info{};
    if (!GetImageInfo(pinned_module, info) || info.base_address != module_base ||
        !IsMainImageRange(info, address, size)) {
        FreeLibrary(pinned_module);
        pinned_module = nullptr;
        return false;
    }
    return true;
}


bool IsUserProcessAddressRange(std::uint64_t address, std::uint32_t size) {
    if (size == 0 || address > static_cast<std::uint64_t>(
            (std::numeric_limits<std::uintptr_t>::max)()) ||
        address > UINT64_MAX - (static_cast<std::uint64_t>(size) - 1))
        return false;
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const std::uint64_t minimum = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress));
    const std::uint64_t maximum = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress));
    const std::uint64_t last = address + size - 1;
    return address >= minimum && last <= maximum;
}

bool GetProcessMemoryInfo(std::uint64_t address, VCSML_BridgeMemoryInfo& info) {
    info = {};
    if (!IsUserProcessAddressRange(address, 1)) return false;
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(reinterpret_cast<const void*>(
            static_cast<std::uintptr_t>(address)), &memory, sizeof(memory)) != sizeof(memory))
        return false;
    info.base_address = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(memory.BaseAddress));
    info.region_size = static_cast<std::uint64_t>(memory.RegionSize);
    info.state = memory.State;
    info.protect = memory.Protect;
    info.type = memory.Type;
    return true;
}

bool IsCommittedMemoryRange(std::uint64_t address, std::uint32_t size,
                            bool require_single_region) {
    if (size == 0 || address > UINT64_MAX - size) return false;
    const std::uint64_t end = address + size;
    std::uint64_t cursor = address;

    while (cursor < end) {
        MEMORY_BASIC_INFORMATION memory{};
        if (VirtualQuery(reinterpret_cast<const void*>(
                static_cast<std::uintptr_t>(cursor)), &memory, sizeof(memory)) != sizeof(memory))
            return false;
        if (memory.State != MEM_COMMIT ||
            (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
            return false;

        const std::uint64_t region_start = static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(memory.BaseAddress));
        if (memory.RegionSize > UINT64_MAX - region_start) return false;
        const std::uint64_t region_end = region_start + memory.RegionSize;
        if (cursor < region_start || cursor >= region_end) return false;
        if (require_single_region && end > region_end) return false;
        cursor = (std::min)(end, region_end);
    }

    return true;
}

bool DispatchBridgeRequest(BridgeWorker* worker, uint32_t request_type,
    std::vector<unsigned char>& payload,
    std::vector<unsigned char>& response_payload,
    bool& keep_running, bool& signal_ready) {
    bool known = true;
    switch (request_type) {
        case vcsml_bridge::Ready:
            if (payload.size() != sizeof(std::uint32_t)) {
                worker->ready_status = ERROR_INVALID_DATA;
            } else {
                std::uint32_t status = 0;
                std::memcpy(&status, payload.data(), sizeof(status));
                worker->ready_status = status;
            }
            signal_ready = true;
            break;

        case vcsml_bridge::Log:
            if (!payload.empty()) {
                const char* message = reinterpret_cast<const char*>(payload.data());
                payload.back() = 0;
                Log("[x86 bridge] %s", message);
            }
            break;

        case vcsml_bridge::GetGameRoot:
            response_payload.assign(worker->game_root.begin(), worker->game_root.end());
            response_payload.push_back(0);
            break;

        case vcsml_bridge::GetModulePath:
            response_payload.assign(worker->module_path.begin(), worker->module_path.end());
            response_payload.push_back(0);
            break;

        case vcsml_bridge::ReadModuleFile:
            if (!payload.empty()) {
                payload.back() = 0;
                const std::string relative(reinterpret_cast<const char*>(payload.data()));
                ReadModuleResource(worker, relative, response_payload);
            }
            break;

        case vcsml_bridge::WriteModuleFile:
            if (!payload.empty()) {
                const auto* terminator = static_cast<const unsigned char*>(
                    std::memchr(payload.data(), 0, payload.size()));
                if (terminator) {
                    const std::size_t path_size = static_cast<std::size_t>(
                        terminator - payload.data());
                    if (path_size > 0) {
                        const std::string relative(
                            reinterpret_cast<const char*>(payload.data()), path_size);
                        const std::size_t data_offset = path_size + 1;
                        const bool okay = WriteModuleResource(worker, relative,
                            payload.data() + data_offset, payload.size() - data_offset);
                        const std::uint32_t status = okay ? 1u : 0u;
                        response_payload.resize(sizeof(status));
                        std::memcpy(response_payload.data(), &status, sizeof(status));
                    }
                }
            }
            break;

        case vcsml_bridge::ReadGameFile:
            if (!payload.empty()) {
                payload.back() = 0;
                std::string relative(reinterpret_cast<const char*>(payload.data()));
                std::string full_path;
                if (ResolveBridgeGameFilePath(relative, full_path)) {
                    HANDLE file = CreateFileA(vcsml_module_path::ExtendedLengthPathA(full_path).c_str(), GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (file != INVALID_HANDLE_VALUE) {
                        LARGE_INTEGER size{};
                        if (GetFileSizeEx(file, &size) && size.QuadPart >= 0 &&
                            static_cast<ULONGLONG>(size.QuadPart) <= VCSML_BRIDGE_MAX_MESSAGE) {
                            response_payload.resize(static_cast<size_t>(size.QuadPart));
                            DWORD read = 0;
                            if (!response_payload.empty() &&
                                (!ReadFile(file, response_payload.data(),
                                    static_cast<DWORD>(response_payload.size()), &read, nullptr) ||
                                 read != response_payload.size())) {
                                response_payload.clear();
                            }
                        }
                        CloseHandle(file);
                    }
                }
            }
            break;

        case vcsml_bridge::ResolveGameFilePath:
            if (!payload.empty()) {
                payload.back() = 0;
                const std::string relative(
                    reinterpret_cast<const char*>(payload.data()));
                std::string full_path;
                if (ResolveBridgeGameFilePath(relative, full_path) &&
                    full_path.size() < VCSML_BRIDGE_MAX_MESSAGE) {
                    response_payload.assign(full_path.begin(), full_path.end());
                    response_payload.push_back(0);
                }
            }
            break;

        case vcsml_bridge::GetMainModuleInfo: {
            MainModuleInfo info{};
            if (GetMainImageInfo(info)) {
                response_payload.resize(sizeof(info));
                std::memcpy(response_payload.data(), &info, sizeof(info));
            }
            break;
        }

        case vcsml_bridge::GetModuleInfo: {
            if (!payload.empty()) {
                payload.back() = 0;
                MainModuleInfo info{};
                if (GetLoadedModuleInfo(
                        reinterpret_cast<const char*>(payload.data()), info)) {
                    response_payload.resize(sizeof(info));
                    std::memcpy(response_payload.data(), &info, sizeof(info));
                }
            }
            break;
        }

        case vcsml_bridge::ReadModuleMemory: {
            if (payload.size() == sizeof(ModuleMemoryRequest)) {
                ModuleMemoryRequest memory_request{};
                std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
                HMODULE pinned_module = nullptr;
                if (memory_request.size <= VCSML_BRIDGE_MAX_MESSAGE &&
                    AcquireLoadedModuleRange(memory_request.module_base,
                        memory_request.address, memory_request.size, pinned_module)) {
                    if (IsCommittedMemoryRange(memory_request.address,
                            memory_request.size, false)) {
                        response_payload.resize(memory_request.size);
                        SIZE_T bytes_read = 0;
                        if (!::ReadProcessMemory(GetCurrentProcess(),
                                reinterpret_cast<const void*>(
                                    static_cast<std::uintptr_t>(memory_request.address)),
                                response_payload.data(), memory_request.size, &bytes_read) ||
                            bytes_read != memory_request.size)
                            response_payload.clear();
                    }
                    FreeLibrary(pinned_module);
                }
            }
            break;
        }

        case vcsml_bridge::WriteModuleMemory: {
            if (payload.size() >= sizeof(ModuleMemoryRequest)) {
                ModuleMemoryRequest memory_request{};
                std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
                const std::size_t data_size = payload.size() - sizeof(memory_request);
                std::uint32_t status = 0;
                HMODULE pinned_module = nullptr;
                if (memory_request.size != 0 && memory_request.size <= 4096 &&
                    memory_request.size == data_size &&
                    AcquireLoadedModuleRange(memory_request.module_base,
                        memory_request.address, memory_request.size, pinned_module)) {
                    if (IsCommittedMemoryRange(memory_request.address,
                            memory_request.size, true)) {
                        void* destination = reinterpret_cast<void*>(
                            static_cast<std::uintptr_t>(memory_request.address));
                        DWORD old_protection = 0;
                        if (VirtualProtect(destination, memory_request.size,
                                PAGE_EXECUTE_READWRITE, &old_protection)) {
                            std::memcpy(destination,
                                payload.data() + sizeof(memory_request), memory_request.size);
                            FlushInstructionCache(GetCurrentProcess(), destination, memory_request.size);
                            DWORD ignored_protection = 0;
                            if (VirtualProtect(destination, memory_request.size,
                                    old_protection, &ignored_protection))
                                status = 1;
                        }
                    }
                    FreeLibrary(pinned_module);
                }
                response_payload.resize(sizeof(status));
                std::memcpy(response_payload.data(), &status, sizeof(status));
            }
            break;
        }


        case vcsml_bridge::QueryProcessMemory: {
            if (payload.size() == sizeof(std::uint64_t)) {
                std::uint64_t address = 0;
                std::memcpy(&address, payload.data(), sizeof(address));
                VCSML_BridgeMemoryInfo info{};
                if (GetProcessMemoryInfo(address, info)) {
                    response_payload.resize(sizeof(info));
                    std::memcpy(response_payload.data(), &info, sizeof(info));
                }
            }
            break;
        }

        case vcsml_bridge::ReadProcessMemory: {
            if (payload.size() == sizeof(MemoryRequest)) {
                MemoryRequest memory_request{};
                std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
                if (memory_request.size <= VCSML_BRIDGE_MAX_MESSAGE &&
                    IsUserProcessAddressRange(memory_request.address, memory_request.size) &&
                    IsCommittedMemoryRange(memory_request.address, memory_request.size, false)) {
                    response_payload.resize(memory_request.size);
                    SIZE_T bytes_read = 0;
                    if (!::ReadProcessMemory(GetCurrentProcess(),
                            reinterpret_cast<const void*>(
                                static_cast<std::uintptr_t>(memory_request.address)),
                            response_payload.data(), memory_request.size, &bytes_read) ||
                        bytes_read != memory_request.size)
                        response_payload.clear();
                }
            }
            break;
        }

        case vcsml_bridge::WriteProcessMemory: {
            if (payload.size() >= sizeof(MemoryRequest)) {
                MemoryRequest memory_request{};
                std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
                const std::size_t data_size = payload.size() - sizeof(memory_request);
                std::uint32_t status = 0;
                if (memory_request.size != 0 && memory_request.size <= 4096 &&
                    memory_request.size == data_size &&
                    IsUserProcessAddressRange(memory_request.address, memory_request.size) &&
                    IsCommittedMemoryRange(memory_request.address, memory_request.size, true)) {
                    void* destination = reinterpret_cast<void*>(
                        static_cast<std::uintptr_t>(memory_request.address));
                    DWORD old_protection = 0;
                    if (VirtualProtect(destination, memory_request.size,
                            PAGE_EXECUTE_READWRITE, &old_protection)) {
                        std::memcpy(destination,
                            payload.data() + sizeof(memory_request), memory_request.size);
                        FlushInstructionCache(GetCurrentProcess(), destination, memory_request.size);
                        DWORD ignored_protection = 0;
                        if (VirtualProtect(destination, memory_request.size,
                                old_protection, &ignored_protection))
                            status = 1;
                    }
                }
                response_payload.resize(sizeof(status));
                std::memcpy(response_payload.data(), &status, sizeof(status));
            }
            break;
        }

        case vcsml_bridge::ReadMainMemory: {
            if (payload.size() == sizeof(MemoryRequest)) {
                MemoryRequest memory_request{};
                std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
                MainModuleInfo info{};
                if (memory_request.size <= VCSML_BRIDGE_MAX_MESSAGE &&
                    GetMainImageInfo(info) &&
                    IsMainImageRange(info, memory_request.address, memory_request.size) &&
                    IsCommittedMemoryRange(memory_request.address, memory_request.size, false)) {
                    response_payload.resize(memory_request.size);
                    SIZE_T bytes_read = 0;
                    if (!::ReadProcessMemory(GetCurrentProcess(),
                            reinterpret_cast<const void*>(
                                static_cast<std::uintptr_t>(memory_request.address)),
                            response_payload.data(), memory_request.size, &bytes_read) ||
                        bytes_read != memory_request.size)
                        response_payload.clear();
                }
            }
            break;
        }

        case vcsml_bridge::WriteMainMemory: {
            if (payload.size() >= sizeof(MemoryRequest)) {
                MemoryRequest memory_request{};
                std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
                const std::size_t data_size = payload.size() - sizeof(memory_request);
                MainModuleInfo info{};
                std::uint32_t status = 0;
                if (memory_request.size != 0 && memory_request.size <= 4096 &&
                    memory_request.size == data_size &&
                    GetMainImageInfo(info) &&
                    IsMainImageRange(info, memory_request.address, memory_request.size) &&
                    IsCommittedMemoryRange(memory_request.address, memory_request.size, true)) {
                    void* destination = reinterpret_cast<void*>(
                        static_cast<std::uintptr_t>(memory_request.address));
                    DWORD old_protection = 0;
                    if (VirtualProtect(destination, memory_request.size,
                            PAGE_EXECUTE_READWRITE, &old_protection)) {
                        std::memcpy(destination,
                            payload.data() + sizeof(memory_request), memory_request.size);
                        FlushInstructionCache(GetCurrentProcess(), destination, memory_request.size);
                        DWORD ignored_protection = 0;
                        if (VirtualProtect(destination, memory_request.size,
                                old_protection, &ignored_protection))
                            status = 1;
                    }
                }
                response_payload.resize(sizeof(status));
                std::memcpy(response_payload.data(), &status, sizeof(status));
            }
            break;
        }

        default:
            keep_running = false;
            known = false;
            break;
        }
    return known;
}

bool AppendBridgeTypedValue(
    uint32_t field_id, uint16_t value_type, const void* value,
    uint32_t value_size, std::vector<unsigned char>& output) {
    if ((value_size != 0 && !value) ||
        value_size > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ValueHeader) ||
        output.size() > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ValueHeader) - value_size)
        return false;
    vcsml_bridge::rpc::ValueHeader header{};
    header.field_id = field_id;
    header.value_type = value_type;
    header.value_size = value_size;
    const size_t offset = output.size();
    try {
        output.resize(offset + sizeof(header) + value_size);
    } catch (...) {
        return false;
    }
    std::memcpy(output.data() + offset, &header, sizeof(header));
    if (value_size)
        std::memcpy(output.data() + offset + sizeof(header), value, value_size);
    return true;
}

bool BridgeRpcServiceGetGameRoot(
    BridgeWorker* worker, const void*, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    if (!worker || argument_size != 0) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUtf8,
            worker->game_root.data(),
            static_cast<uint32_t>(worker->game_root.size()), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceResolveGameFilePath(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    if (!arguments || argument_size < sizeof(vcsml_bridge::rpc::ValueHeader)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    vcsml_bridge::rpc::ValueHeader value{};
    std::memcpy(&value, arguments, sizeof(value));
    if (value.field_id != 1 || value.value_type != vcsml_bridge::rpc::ValueUtf8 ||
        value.flags != vcsml_bridge::rpc::ValueFlagNone ||
        value.value_size != argument_size - sizeof(value) ||
        value.value_size == 0 ||
        std::memchr(static_cast<const unsigned char*>(arguments) + sizeof(value),
            0, value.value_size) != nullptr) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    const std::string relative(
        reinterpret_cast<const char*>(
            static_cast<const unsigned char*>(arguments) + sizeof(value)),
        value.value_size);
    std::string full_path;
    if (!ResolveBridgeGameFilePath(relative, full_path)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUtf8,
            full_path.data(), static_cast<uint32_t>(full_path.size()), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceReadGameFile(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    if (!arguments || argument_size < sizeof(vcsml_bridge::rpc::ValueHeader)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    vcsml_bridge::rpc::ValueHeader value{};
    std::memcpy(&value, arguments, sizeof(value));
    if (value.field_id != 1 || value.value_type != vcsml_bridge::rpc::ValueUtf8 ||
        value.flags != vcsml_bridge::rpc::ValueFlagNone ||
        value.value_size != argument_size - sizeof(value) ||
        value.value_size == 0 ||
        std::memchr(static_cast<const unsigned char*>(arguments) + sizeof(value),
            0, value.value_size) != nullptr) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    const std::string relative(
        reinterpret_cast<const char*>(
            static_cast<const unsigned char*>(arguments) + sizeof(value)),
        value.value_size);
    std::string full_path;
    if (!ResolveBridgeGameFilePath(relative, full_path)) {
        Log("x86 bridge ReadGameFile: path resolution failed for '%s' (%s).",
            relative.c_str(), worker ? worker->identity.c_str() : "unknown module");
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    HANDLE file = CreateFileA(
        vcsml_module_path::ExtendedLengthPathA(full_path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        Log("x86 bridge ReadGameFile: cannot open '%s' for '%s' (Win32 error 0x%08lX).",
            full_path.c_str(), worker ? worker->identity.c_str() : "unknown module",
            static_cast<unsigned long>(error));
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<ULONGLONG>(size.QuadPart) >
            vcsml_bridge::rpc::kDefaultMaxPayload -
                sizeof(vcsml_bridge::rpc::ValueHeader)) {
        const DWORD error = GetLastError();
        Log("x86 bridge ReadGameFile: invalid size for '%s' (size=%lld, Win32 error 0x%08lX).",
            full_path.c_str(), static_cast<long long>(size.QuadPart),
            static_cast<unsigned long>(error));
        CloseHandle(file);
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    std::vector<unsigned char> bytes;
    try {
        bytes.resize(static_cast<size_t>(size.QuadPart));
    } catch (...) {
        CloseHandle(file);
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    DWORD read = 0;
    const bool read_ok = bytes.empty() ||
        (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
            &read, nullptr) && read == bytes.size());
    const DWORD read_error = read_ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (!read_ok) {
        Log("x86 bridge ReadGameFile: read failed for '%s' (%lu/%llu bytes, Win32 error 0x%08lX).",
            full_path.c_str(), static_cast<unsigned long>(read),
            static_cast<unsigned long long>(bytes.size()),
            static_cast<unsigned long>(read_error));
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueBytes,
            bytes.empty() ? nullptr : bytes.data(),
            static_cast<uint32_t>(bytes.size()), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}


bool ReadBridgeTypedField(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, uint16_t expected_type,
    const unsigned char*& value, uint32_t& value_size) {
    value = nullptr;
    value_size = 0;
    if (!vcsml_bridge::rpc::ValidateValueSequence(
            arguments, argument_size, expected_count))
        return false;
    const auto* bytes = static_cast<const unsigned char*>(arguments);
    uint32_t offset = 0;
    uint32_t expected_field_id = 1;
    bool found = false;
    while (offset < argument_size) {
        vcsml_bridge::rpc::ValueHeader header{};
        std::memcpy(&header, bytes + offset, sizeof(header));
        offset += static_cast<uint32_t>(sizeof(header));
        if (header.field_id != expected_field_id++ ||
            header.flags != vcsml_bridge::rpc::ValueFlagNone)
            return false;
        if (header.field_id == field_id) {
            if (header.value_type != expected_type)
                return false;
            value = bytes + offset;
            value_size = header.value_size;
            found = true;
        }
        offset += header.value_size;
    }
    return found && offset == argument_size;
}

bool ReadBridgeTypedString(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, std::string& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedField(arguments, argument_size, expected_count,
            field_id, vcsml_bridge::rpc::ValueUtf8, bytes, size) ||
        size == 0 || size > 1024 || std::memchr(bytes, 0, size) != nullptr)
        return false;
    try {
        value.assign(reinterpret_cast<const char*>(bytes), size);
    } catch (...) {
        return false;
    }
    return true;
}

bool ReadBridgeTypedBytes(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, const unsigned char*& bytes, uint32_t& size) {
    return ReadBridgeTypedField(arguments, argument_size, expected_count,
        field_id, vcsml_bridge::rpc::ValueBytes, bytes, size);
}


bool ReadBridgeTypedUInt64(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, uint64_t& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedField(arguments, argument_size, expected_count,
            field_id, vcsml_bridge::rpc::ValueUInt64, bytes, size) ||
        size != sizeof(value))
        return false;
    std::memcpy(&value, bytes, sizeof(value));
    return true;
}

bool ReadBridgeTypedUInt32(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, uint32_t& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedField(arguments, argument_size, expected_count,
            field_id, vcsml_bridge::rpc::ValueUInt32, bytes, size) ||
        size != sizeof(value))
        return false;
    std::memcpy(&value, bytes, sizeof(value));
    return true;
}

bool ReadBridgeTypedInt32(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, int32_t& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedField(arguments, argument_size, expected_count,
            field_id, vcsml_bridge::rpc::ValueInt32, bytes, size) ||
        size != sizeof(value))
        return false;
    std::memcpy(&value, bytes, sizeof(value));
    return true;
}

bool ReadBridgeTypedFloat32(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, float& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedField(arguments, argument_size, expected_count,
            field_id, vcsml_bridge::rpc::ValueFloat32, bytes, size) ||
        size != sizeof(value))
        return false;
    std::memcpy(&value, bytes, sizeof(value));
    return true;
}

bool ReadBridgeTypedBool(
    const void* arguments, uint32_t argument_size, uint16_t expected_count,
    uint32_t field_id, bool& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedField(arguments, argument_size, expected_count,
            field_id, vcsml_bridge::rpc::ValueBool, bytes, size) ||
        size != sizeof(uint8_t) || bytes[0] > 1)
        return false;
    value = bytes[0] != 0;
    return true;
}

bool IsBridgeOverlayOwnedBy(
    BridgeWorker* worker, const modloader::vcs_x64::overlay::OverlayHandle& handle) {
    if (!worker || !worker->overlay_owner_id) return false;
    modloader::vcs_x64::overlay::OverlaySnapshot snapshot{};
    return g_overlay_registry.GetSnapshot(handle, snapshot) &&
        snapshot.owner_id == worker->overlay_owner_id &&
        snapshot.owner_generation == worker->overlay_owner_generation;
}

struct EntitySnapshotDispatchContext {
    modloader::vcs_x64::EntityHandleSnapshot* output = nullptr;
    std::size_t capacity = 0;
    std::size_t cursor = 0;
    std::size_t count = 0;
    std::size_t next_cursor = 0;
};

bool CopyEntitySnapshotOnGameThread(void* context) {
    auto* request = static_cast<EntitySnapshotDispatchContext*>(context);
    if (!request) return false;
    request->count = g_entity_registry.CopySnapshotPage(
        g_vcs_target_profile, request->output, request->capacity,
        request->cursor, request->next_cursor);
    return true;
}

struct EntityBasicInfoDispatchContext {
    modloader::vcs_x64::EntityHandle handle = 0;
    modloader::vcs_x64::ProfiledEntityKind kind =
        modloader::vcs_x64::ProfiledEntityKind::Unknown;
    std::int16_t model_index = -1;
    bool found = false;
};

bool ReadEntityBasicInfoOnGameThread(void* context) {
    auto* request = static_cast<EntityBasicInfoDispatchContext*>(context);
    if (!request) return false;
    request->found = g_entity_registry.TryGetBasicInfo(
        g_vcs_target_profile, request->handle,
        request->kind, request->model_index);
    return true;
}

struct EntityPositionDispatchContext {
    modloader::vcs_x64::EntityHandle handle = 0;
    modloader::vcs_x64::VcsVector3 position{};
    bool found = false;
};

struct EntityHeadingDispatchContext {
    modloader::vcs_x64::EntityHandle handle = 0;
    float heading = 0.0f;
    bool found = false;
};

bool ReadEntityPositionOnGameThread(void* context) {
    auto* request = static_cast<EntityPositionDispatchContext*>(context);
    if (!request) return false;
    request->found = g_entity_registry.TryGetPosition(
        g_vcs_target_profile, request->handle, request->position);
    return true;
}

bool WriteEntityPositionOnGameThread(void* context) {
    auto* request = static_cast<EntityPositionDispatchContext*>(context);
    if (!request) return false;
    request->found = g_entity_registry.TrySetPosition(
        g_vcs_target_profile, request->handle, request->position);
    return true;
}

bool WriteEntityHeadingOnGameThread(void* context) {
    auto* request = static_cast<EntityHeadingDispatchContext*>(context);
    if (!request) return false;
    request->found = g_entity_registry.TrySetHeading(
        g_vcs_target_profile, request->handle, request->heading);
    return true;
}

struct EntityTransformDispatchContext {
    modloader::vcs_x64::EntityHandle handle = 0;
    modloader::vcs_x64::VcsEntityTransform transform{};
    bool found = false;
};

bool ReadEntityTransformOnGameThread(void* context) {
    auto* request = static_cast<EntityTransformDispatchContext*>(context);
    if (!request) return false;
    request->found = g_entity_registry.TryGetTransform(
        g_vcs_target_profile, request->handle, request->transform);
    return true;
}

constexpr DWORD kBridgeServiceDispatchTimeoutMs = 25000;

bool InvokeEntityOnGameThread(
    modloader::vcs_x64::EngineDispatcher::TaskCallback callback,
    void* context, uint32_t& status) {
    if (g_engine_dispatcher.OwnerThreadId() == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return false;
    }
    if (!g_engine_dispatcher.Invoke(
            callback, context, kBridgeServiceDispatchTimeoutMs)) {
        status = vcsml_bridge::rpc::StatusTimeout;
        return false;
    }
    return true;
}

struct MemoryWriteDispatchContext {
    uint64_t address = 0;
    uint32_t size = 0;
    const void* contents = nullptr;
    bool succeeded = false;
    uint32_t status = vcsml_bridge::rpc::StatusSuccess;
};

bool WriteMemoryOnGameThread(void* context) {
    auto* request = static_cast<MemoryWriteDispatchContext*>(context);
    if (!request || !IsCommittedMemoryRange(
            request->address, request->size, true)) {
        if (request) request->status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }

    void* destination = reinterpret_cast<void*>(
        static_cast<std::uintptr_t>(request->address));
    DWORD old_protection = 0;
    if (!VirtualProtect(destination, request->size,
            PAGE_EXECUTE_READWRITE, &old_protection)) {
        request->status = vcsml_bridge::rpc::StatusAccessDenied;
        return true;
    }
    std::memcpy(destination, request->contents, request->size);
    FlushInstructionCache(GetCurrentProcess(), destination, request->size);
    DWORD ignored_protection = 0;
    if (!VirtualProtect(destination, request->size,
            old_protection, &ignored_protection)) {
        request->status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }

    request->succeeded = true;
    request->status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool InvokeMemoryWriteOnGameThread(
    MemoryWriteDispatchContext& request, uint32_t& status) {
    if (g_engine_dispatcher.OwnerThreadId() == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return false;
    }
    if (!g_engine_dispatcher.Invoke(&WriteMemoryOnGameThread,
            &request, kBridgeServiceDispatchTimeoutMs)) {
        status = vcsml_bridge::rpc::StatusTimeout;
        return false;
    }
    if (!request.succeeded) {
        status = request.status;
        return false;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceEntitySnapshot(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint32_t cursor = 0;
    uint32_t max_entries = 0;
    if (!ReadBridgeTypedUInt32(arguments, argument_size, 2, 1, cursor) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 2, 2, max_entries)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (InterlockedCompareExchange(&g_vcs_target_profile_valid, 0, 0) == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return true;
    }
    if (max_entries == 0 ||
        max_entries > vcsml_bridge::rpc::kMaxEntitySnapshotEntries ||
        cursor > modloader::vcs_x64::EntityRegistry::kSlotCapacity) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }

    modloader::vcs_x64::EntityHandleSnapshot snapshots[
        vcsml_bridge::rpc::kMaxEntitySnapshotEntries]{};
    VCSML_EntitySnapshotEntry wire_entries[
        vcsml_bridge::rpc::kMaxEntitySnapshotEntries]{};
    EntitySnapshotDispatchContext dispatch{};
    dispatch.output = snapshots;
    dispatch.capacity = max_entries;
    dispatch.cursor = cursor;
    if (!InvokeEntityOnGameThread(
            &CopyEntitySnapshotOnGameThread, &dispatch, status))
        return true;
    const std::size_t count = dispatch.count;
    const std::size_t next_cursor = dispatch.next_cursor;
    for (std::size_t i = 0; i < count; ++i) {
        wire_entries[i].handle = snapshots[i].handle;
        wire_entries[i].kind = static_cast<uint32_t>(snapshots[i].kind);
    }

    const uint32_t next_cursor_value = static_cast<uint32_t>(next_cursor);
    const uint32_t count_value = static_cast<uint32_t>(count);
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
            &next_cursor_value, sizeof(next_cursor_value), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt32,
            &count_value, sizeof(count_value), result) ||
        !AppendBridgeTypedValue(3, vcsml_bridge::rpc::ValueBytes,
            wire_entries, static_cast<uint32_t>(
                count * sizeof(VCSML_EntitySnapshotEntry)), result)) {
        result.clear();
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceEntityGetBasicInfo(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t handle = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 1, 1, handle)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (InterlockedCompareExchange(&g_vcs_target_profile_valid, 0, 0) == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return true;
    }

    EntityBasicInfoDispatchContext dispatch{};
    dispatch.handle = handle;
    if (!InvokeEntityOnGameThread(
            &ReadEntityBasicInfoOnGameThread, &dispatch, status))
        return true;
    if (!dispatch.found) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    const uint32_t kind_value = static_cast<uint32_t>(dispatch.kind);
    const int32_t model_index_value = static_cast<int32_t>(dispatch.model_index);
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
            &kind_value, sizeof(kind_value), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueInt32,
            &model_index_value, sizeof(model_index_value), result)) {
        result.clear();
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceEntityGetPosition(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t handle = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 1, 1, handle)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (InterlockedCompareExchange(&g_vcs_target_profile_valid, 0, 0) == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return true;
    }

    EntityPositionDispatchContext dispatch{};
    dispatch.handle = handle;
    if (!InvokeEntityOnGameThread(
            &ReadEntityPositionOnGameThread, &dispatch, status))
        return true;
    if (!dispatch.found) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    const modloader::vcs_x64::VcsVector3& position = dispatch.position;
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueFloat32,
            &position.x, sizeof(position.x), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueFloat32,
            &position.y, sizeof(position.y), result) ||
        !AppendBridgeTypedValue(3, vcsml_bridge::rpc::ValueFloat32,
            &position.z, sizeof(position.z), result)) {
        result.clear();
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceEntitySetPosition(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t handle = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 4, 1, handle) ||
        !ReadBridgeTypedFloat32(arguments, argument_size, 4, 2, x) ||
        !ReadBridgeTypedFloat32(arguments, argument_size, 4, 3, y) ||
        !ReadBridgeTypedFloat32(arguments, argument_size, 4, 4, z)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    if (InterlockedCompareExchange(&g_vcs_target_profile_valid, 0, 0) == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return true;
    }

    EntityPositionDispatchContext dispatch{};
    dispatch.handle = handle;
    dispatch.position = modloader::vcs_x64::VcsVector3{x, y, z};
    if (!InvokeEntityOnGameThread(
            &WriteEntityPositionOnGameThread, &dispatch, status))
        return true;
    status = dispatch.found
        ? vcsml_bridge::rpc::StatusSuccess
        : vcsml_bridge::rpc::StatusNotFound;
    return true;
}

bool BridgeRpcServiceEntitySetHeading(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t handle = 0;
    float heading = 0.0f;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 2, 1, handle) ||
        !ReadBridgeTypedFloat32(arguments, argument_size, 2, 2, heading)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (!std::isfinite(heading)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    if (InterlockedCompareExchange(&g_vcs_target_profile_valid, 0, 0) == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return true;
    }

    EntityHeadingDispatchContext dispatch{};
    dispatch.handle = handle;
    dispatch.heading = heading;
    if (!InvokeEntityOnGameThread(
            &WriteEntityHeadingOnGameThread, &dispatch, status))
        return true;
    status = dispatch.found
        ? vcsml_bridge::rpc::StatusSuccess
        : vcsml_bridge::rpc::StatusNotFound;
    return true;
}

bool BridgeRpcServiceEntityGetTransform(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t handle = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 1, 1, handle)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (InterlockedCompareExchange(&g_vcs_target_profile_valid, 0, 0) == 0) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return true;
    }
    EntityTransformDispatchContext dispatch{};
    dispatch.handle = handle;
    if (!InvokeEntityOnGameThread(
            &ReadEntityTransformOnGameThread, &dispatch, status))
        return true;
    if (!dispatch.found) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    const modloader::vcs_x64::VcsEntityTransform& transform =
        dispatch.transform;
    const float fields[12] = {
        transform.basis_right.x, transform.basis_right.y, transform.basis_right.z,
        transform.basis_up.x, transform.basis_up.y, transform.basis_up.z,
        transform.basis_at.x, transform.basis_at.y, transform.basis_at.z,
        transform.position.x, transform.position.y, transform.position.z
    };
    for (uint32_t i = 0; i < 12; ++i) {
        if (!AppendBridgeTypedValue(i + 1,
                vcsml_bridge::rpc::ValueFloat32,
                &fields[i], sizeof(fields[i]), result)) {
            result.clear();
            status = vcsml_bridge::rpc::StatusOutOfRange;
            return true;
        }
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceOverlayRegister(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    int32_t z_order = 0;
    if (!worker || !worker->overlay_owner_id ||
        !ReadBridgeTypedInt32(arguments, argument_size, 1, 1, z_order)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    OverlayServiceLock service_lock;
    modloader::vcs_x64::overlay::OverlayHandle handle{};
    if (!g_overlay_registry.Register(worker->overlay_owner_id,
            worker->overlay_owner_generation, z_order, handle)) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt64,
            &handle.token, sizeof(handle.token), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt32,
            &handle.generation, sizeof(handle.generation), result)) {
        g_overlay_registry.Unregister(handle);
        result.clear();
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceOverlaySetVisible(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t token = 0;
    uint32_t generation = 0;
    bool visible = false;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 3, 1, token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 3, 2, generation) ||
        !ReadBridgeTypedBool(arguments, argument_size, 3, 3, visible)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    modloader::vcs_x64::overlay::OverlayHandle handle{};
    handle.token = token;
    handle.generation = generation;
    OverlayServiceLock service_lock;
    if (!IsBridgeOverlayOwnedBy(worker, handle)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    status = g_overlay_registry.SetVisible(handle, visible)
        ? vcsml_bridge::rpc::StatusSuccess
        : vcsml_bridge::rpc::StatusHostFailure;
    return true;
}

bool BridgeRpcServiceOverlaySetInputCapture(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t token = 0;
    uint32_t generation = 0;
    uint32_t capture = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 3, 1, token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 3, 2, generation) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 3, 3, capture)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if ((capture & ~modloader::vcs_x64::overlay::kKnownInputCapture) != 0) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    modloader::vcs_x64::overlay::OverlayHandle handle{};
    handle.token = token;
    handle.generation = generation;
    OverlayServiceLock service_lock;
    if (!IsBridgeOverlayOwnedBy(worker, handle)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    status = g_overlay_registry.SetInputCapture(handle, capture)
        ? vcsml_bridge::rpc::StatusSuccess
        : vcsml_bridge::rpc::StatusBusy;
    return true;
}

bool BridgeRpcServiceOverlayUnregister(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t token = 0;
    uint32_t generation = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 2, 1, token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 2, 2, generation)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    modloader::vcs_x64::overlay::OverlayHandle handle{};
    handle.token = token;
    handle.generation = generation;
    OverlayServiceLock service_lock;
    if (!IsBridgeOverlayOwnedBy(worker, handle)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    g_overlay_draw_list_store.Clear(handle);
    g_overlay_texture_store.RemoveOverlay(handle);
    if (!g_overlay_registry.Unregister(handle)) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceOverlaySubmitDrawList(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t token = 0;
    uint32_t generation = 0;
    const unsigned char* draw_list = nullptr;
    uint32_t draw_list_size = 0;
    if (!worker || !worker->overlay_owner_id ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 3, 1, token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 3, 2, generation) ||
        !ReadBridgeTypedField(arguments, argument_size, 3, 3,
            vcsml_bridge::rpc::ValueBytes, draw_list, draw_list_size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    modloader::vcs_x64::overlay::OverlayHandle handle{};
    handle.token = token;
    handle.generation = generation;
    OverlayServiceLock service_lock;
    if (!IsBridgeOverlayOwnedBy(worker, handle)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!vcsml_bridge::overlay::ValidateDrawList(draw_list, draw_list_size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    status = g_overlay_draw_list_store.Submit(handle,
        worker->overlay_owner_id, worker->overlay_owner_generation,
        draw_list, draw_list_size)
        ? vcsml_bridge::rpc::StatusSuccess
        : vcsml_bridge::rpc::StatusBusy;
    return true;
}

bool BridgeRpcServiceOverlayCreateTexture(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t overlay_token = 0;
    uint32_t overlay_generation = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    if (!worker || !worker->overlay_owner_id ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 4, 1, overlay_token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 4, 2, overlay_generation) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 4, 3, width) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 4, 4, height)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (width == 0 || height == 0 || width > 2048u || height > 2048u ||
        static_cast<uint64_t>(width) * height * 4u > 4u * 1024u * 1024u) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    modloader::vcs_x64::overlay::OverlayHandle overlay{};
    overlay.token = overlay_token;
    overlay.generation = overlay_generation;
    OverlayServiceLock service_lock;
    if (!IsBridgeOverlayOwnedBy(worker, overlay)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    vcsml_bridge::overlay::DrawTextureHandle texture{};
    if (!g_overlay_texture_store.Create(overlay, worker->overlay_owner_id,
            worker->overlay_owner_generation, width, height, texture)) {
        status = vcsml_bridge::rpc::StatusBusy;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt64,
            &texture.token, sizeof(texture.token), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt32,
            &texture.generation, sizeof(texture.generation), result)) {
        g_overlay_texture_store.Destroy(overlay, texture);
        result.clear();
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceOverlayWriteTexture(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t overlay_token = 0;
    uint32_t overlay_generation = 0;
    uint64_t texture_token = 0;
    uint32_t texture_generation = 0;
    uint32_t offset = 0;
    const unsigned char* rgba_bytes = nullptr;
    uint32_t byte_count = 0;
    if (!worker || !worker->overlay_owner_id ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 6, 1, overlay_token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 6, 2, overlay_generation) ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 6, 3, texture_token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 6, 4, texture_generation) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 6, 5, offset) ||
        !ReadBridgeTypedField(arguments, argument_size, 6, 6,
            vcsml_bridge::rpc::ValueBytes, rgba_bytes, byte_count)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    modloader::vcs_x64::overlay::OverlayHandle overlay{};
    overlay.token = overlay_token;
    overlay.generation = overlay_generation;
    vcsml_bridge::overlay::DrawTextureHandle texture{};
    texture.token = texture_token;
    texture.generation = texture_generation;
    OverlayServiceLock service_lock;
    if (!IsBridgeOverlayOwnedBy(worker, overlay)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    status = g_overlay_texture_store.Write(overlay, texture, offset,
        rgba_bytes, byte_count)
        ? vcsml_bridge::rpc::StatusSuccess
        : vcsml_bridge::rpc::StatusOutOfRange;
    return true;
}

bool BridgeRpcServiceOverlayDestroyTexture(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>&, uint32_t& status) {
    uint64_t overlay_token = 0;
    uint32_t overlay_generation = 0;
    uint64_t texture_token = 0;
    uint32_t texture_generation = 0;
    if (!worker || !worker->overlay_owner_id ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 4, 1, overlay_token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 4, 2, overlay_generation) ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 4, 3, texture_token) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 4, 4, texture_generation)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    modloader::vcs_x64::overlay::OverlayHandle overlay{};
    overlay.token = overlay_token;
    overlay.generation = overlay_generation;
    vcsml_bridge::overlay::DrawTextureHandle texture{};
    texture.token = texture_token;
    texture.generation = texture_generation;
    OverlayServiceLock service_lock;
    if (!IsBridgeOverlayOwnedBy(worker, overlay)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    status = g_overlay_texture_store.Destroy(overlay, texture)
        ? vcsml_bridge::rpc::StatusSuccess
        : vcsml_bridge::rpc::StatusNotFound;
    return true;
}

bool BridgeRpcServiceOverlayPollInput(
    BridgeWorker* worker, const void*, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    if (!worker || argument_size != 0 || !worker->overlay_owner_id) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    modloader::vcs_x64::overlay::InputEvent event{};
    if (!g_overlay_input_router.TryPopForOwner(worker->overlay_owner_id,
            worker->overlay_owner_generation, event)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    const uint32_t type = static_cast<uint32_t>(event.type);
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
            &type, sizeof(type), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt32,
            &event.code, sizeof(event.code), result) ||
        !AppendBridgeTypedValue(3, vcsml_bridge::rpc::ValueInt32,
            &event.x, sizeof(event.x), result) ||
        !AppendBridgeTypedValue(4, vcsml_bridge::rpc::ValueInt32,
            &event.y, sizeof(event.y), result) ||
        !AppendBridgeTypedValue(5, vcsml_bridge::rpc::ValueInt32,
            &event.value, sizeof(event.value), result) ||
        !AppendBridgeTypedValue(6, vcsml_bridge::rpc::ValueUInt32,
            &event.modifiers, sizeof(event.modifiers), result) ||
        !AppendBridgeTypedValue(7, vcsml_bridge::rpc::ValueUInt64,
            &event.sequence, sizeof(event.sequence), result)) {
        result.clear();
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceGetMainModuleInfo(
    BridgeWorker*, const void*, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    if (argument_size != 0) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    MainModuleInfo info{};
    if (!GetMainImageInfo(info)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt64,
            &info.base_address, sizeof(info.base_address), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt64,
            &info.image_size, sizeof(info.image_size), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceGetModulePath(
    BridgeWorker* worker, const void*, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    if (!worker || argument_size != 0 || worker->module_path.empty()) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUtf8,
            worker->module_path.data(),
            static_cast<uint32_t>(worker->module_path.size()), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceGetModuleInfo(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    std::string module_name;
    if (!ReadBridgeTypedString(arguments, argument_size, 1, 1, module_name)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    MainModuleInfo info{};
    if (!GetLoadedModuleInfo(module_name.c_str(), info)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt64,
            &info.base_address, sizeof(info.base_address), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt64,
            &info.image_size, sizeof(info.image_size), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceReadModuleFile(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    std::string relative_path;
    if (!ReadBridgeTypedString(arguments, argument_size, 1, 1, relative_path)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    std::vector<unsigned char> contents;
    try {
        if (!ReadModuleResource(worker, relative_path, contents)) {
            status = vcsml_bridge::rpc::StatusNotFound;
            return true;
        }
    } catch (...) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueBytes,
            contents.empty() ? nullptr : contents.data(),
            static_cast<uint32_t>(contents.size()), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceWriteModuleFile(
    BridgeWorker* worker, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    std::string relative_path;
    const unsigned char* contents = nullptr;
    uint32_t contents_size = 0;
    if (!ReadBridgeTypedString(arguments, argument_size, 2, 1, relative_path) ||
        !ReadBridgeTypedBytes(arguments, argument_size, 2, 2,
            contents, contents_size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (!WriteModuleResource(worker, relative_path, contents, contents_size)) {
        status = vcsml_bridge::rpc::StatusAccessDenied;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
            &contents_size, sizeof(contents_size), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}


bool BridgeRpcServiceQueryProcessMemory(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t address = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 1, 1, address)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    VCSML_BridgeMemoryInfo info{};
    if (!GetProcessMemoryInfo(address, info)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt64,
            &info.base_address, sizeof(info.base_address), result) ||
        !AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt64,
            &info.region_size, sizeof(info.region_size), result) ||
        !AppendBridgeTypedValue(3, vcsml_bridge::rpc::ValueUInt32,
            &info.state, sizeof(info.state), result) ||
        !AppendBridgeTypedValue(4, vcsml_bridge::rpc::ValueUInt32,
            &info.protect, sizeof(info.protect), result) ||
        !AppendBridgeTypedValue(5, vcsml_bridge::rpc::ValueUInt32,
            &info.type, sizeof(info.type), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceReadProcessMemory(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t address = 0;
    uint32_t size = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 2, 1, address) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 2, 2, size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (size == 0 || size > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix) -
            sizeof(vcsml_bridge::rpc::ValueHeader)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    if (!IsUserProcessAddressRange(address, size) ||
        !IsCommittedMemoryRange(address, size, false)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    std::vector<unsigned char> contents;
    try {
        contents.resize(size);
    } catch (...) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    SIZE_T bytes_read = 0;
    if (!::ReadProcessMemory(GetCurrentProcess(),
            reinterpret_cast<const void*>(static_cast<std::uintptr_t>(address)),
            contents.data(), size, &bytes_read) || bytes_read != size) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueBytes,
            contents.data(), size, result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceWriteProcessMemory(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t address = 0;
    const unsigned char* contents = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 2, 1, address) ||
        !ReadBridgeTypedBytes(arguments, argument_size, 2, 2, contents, size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (size == 0 || size > 4096 ||
        !IsUserProcessAddressRange(address, size) ||
        !IsCommittedMemoryRange(address, size, true)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    MemoryWriteDispatchContext dispatch{};
    dispatch.address = address;
    dispatch.size = size;
    dispatch.contents = contents;
    if (!InvokeMemoryWriteOnGameThread(dispatch, status))
        return true;
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
            &size, sizeof(size), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceReadMainMemory(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t address = 0;
    uint32_t size = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 2, 1, address) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 2, 2, size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (size == 0 || size > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix) -
            sizeof(vcsml_bridge::rpc::ValueHeader)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    MainModuleInfo info{};
    if (!GetMainImageInfo(info) || !IsMainImageRange(info, address, size) ||
        !IsCommittedMemoryRange(address, size, false)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    std::vector<unsigned char> contents;
    try {
        contents.resize(size);
    } catch (...) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    SIZE_T bytes_read = 0;
    if (!::ReadProcessMemory(GetCurrentProcess(),
            reinterpret_cast<const void*>(static_cast<std::uintptr_t>(address)),
            contents.data(), size, &bytes_read) || bytes_read != size) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueBytes,
            contents.data(), size, result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceWriteMainMemory(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t address = 0;
    const unsigned char* contents = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 2, 1, address) ||
        !ReadBridgeTypedBytes(arguments, argument_size, 2, 2, contents, size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    MainModuleInfo info{};
    if (size == 0 || size > 4096 ||
        !GetMainImageInfo(info) || !IsMainImageRange(info, address, size) ||
        !IsCommittedMemoryRange(address, size, true)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    MemoryWriteDispatchContext dispatch{};
    dispatch.address = address;
    dispatch.size = size;
    dispatch.contents = contents;
    if (!InvokeMemoryWriteOnGameThread(dispatch, status))
        return true;
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
            &size, sizeof(size), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceReadModuleMemory(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t module_base = 0;
    uint64_t address = 0;
    uint32_t size = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 3, 1, module_base) ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 3, 2, address) ||
        !ReadBridgeTypedUInt32(arguments, argument_size, 3, 3, size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (size == 0 || size > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix) -
            sizeof(vcsml_bridge::rpc::ValueHeader)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    HMODULE pinned_module = nullptr;
    if (!AcquireLoadedModuleRange(module_base, address, size, pinned_module)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!IsCommittedMemoryRange(address, size, false)) {
        FreeLibrary(pinned_module);
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    std::vector<unsigned char> contents;
    try {
        contents.resize(size);
    } catch (...) {
        FreeLibrary(pinned_module);
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    SIZE_T bytes_read = 0;
    const bool read_ok = ::ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(address)),
        contents.data(), size, &bytes_read) && bytes_read == size;
    FreeLibrary(pinned_module);
    if (!read_ok) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        return true;
    }
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueBytes,
            contents.data(), size, result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

bool BridgeRpcServiceWriteModuleMemory(
    BridgeWorker*, const void* arguments, uint32_t argument_size,
    std::vector<unsigned char>& result, uint32_t& status) {
    uint64_t module_base = 0;
    uint64_t address = 0;
    const unsigned char* contents = nullptr;
    uint32_t size = 0;
    if (!ReadBridgeTypedUInt64(arguments, argument_size, 3, 1, module_base) ||
        !ReadBridgeTypedUInt64(arguments, argument_size, 3, 2, address) ||
        !ReadBridgeTypedBytes(arguments, argument_size, 3, 3, contents, size)) {
        status = vcsml_bridge::rpc::StatusInvalidArgument;
        return true;
    }
    if (size == 0 || size > 4096) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    HMODULE pinned_module = nullptr;
    if (!AcquireLoadedModuleRange(module_base, address, size, pinned_module)) {
        status = vcsml_bridge::rpc::StatusNotFound;
        return true;
    }
    if (!IsCommittedMemoryRange(address, size, true)) {
        FreeLibrary(pinned_module);
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    MemoryWriteDispatchContext dispatch{};
    dispatch.address = address;
    dispatch.size = size;
    dispatch.contents = contents;
    const bool write_ok = InvokeMemoryWriteOnGameThread(dispatch, status);
    FreeLibrary(pinned_module);
    if (!write_ok) return true;
    if (!AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
            &size, sizeof(size), result)) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        return true;
    }
    status = vcsml_bridge::rpc::StatusSuccess;
    return true;
}

struct BridgeRpcServiceDescriptor {
    uint32_t service_id;
    uint16_t descriptor_version;
    uint16_t argument_count;
    uint16_t result_count;
    uint32_t max_argument_size;
    uint32_t max_result_size;
    bool (*handler)(BridgeWorker*, const void*, uint32_t,
        std::vector<unsigned char>&, uint32_t&);
};

const BridgeRpcServiceDescriptor kBridgeRpcServices[] = {
    {vcsml_bridge::rpc::ServiceGetGameRoot,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 0, 1, 0, 4096,
        &BridgeRpcServiceGetGameRoot},
    {vcsml_bridge::rpc::ServiceResolveGameFilePath,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 1, 2048, 32768,
        &BridgeRpcServiceResolveGameFilePath},
    {vcsml_bridge::rpc::ServiceReadGameFile,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 1, 2048,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix),
        &BridgeRpcServiceReadGameFile},
    {vcsml_bridge::rpc::ServiceGetMainModuleInfo,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 0, 2, 0, 40,
        &BridgeRpcServiceGetMainModuleInfo},
    {vcsml_bridge::rpc::ServiceGetModulePath,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 0, 1, 0, 4096,
        &BridgeRpcServiceGetModulePath},
    {vcsml_bridge::rpc::ServiceGetModuleInfo,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 2, 2048, 40,
        &BridgeRpcServiceGetModuleInfo},
    {vcsml_bridge::rpc::ServiceReadModuleFile,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 1, 2048,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix),
        &BridgeRpcServiceReadModuleFile},
    {vcsml_bridge::rpc::ServiceWriteModuleFile,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 1,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::CallPrefix), 16,
        &BridgeRpcServiceWriteModuleFile},
    {vcsml_bridge::rpc::ServiceQueryProcessMemory,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 5, 20, 100,
        &BridgeRpcServiceQueryProcessMemory},
    {vcsml_bridge::rpc::ServiceReadProcessMemory,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 1, 36,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix),
        &BridgeRpcServiceReadProcessMemory},
    {vcsml_bridge::rpc::ServiceWriteProcessMemory,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 1,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::CallPrefix), 16,
        &BridgeRpcServiceWriteProcessMemory},
    {vcsml_bridge::rpc::ServiceReadMainMemory,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 1, 36,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix),
        &BridgeRpcServiceReadMainMemory},
    {vcsml_bridge::rpc::ServiceWriteMainMemory,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 1,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::CallPrefix), 16,
        &BridgeRpcServiceWriteMainMemory},
    {vcsml_bridge::rpc::ServiceReadModuleMemory,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 3, 1, 56,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix),
        &BridgeRpcServiceReadModuleMemory},
    {vcsml_bridge::rpc::ServiceWriteModuleMemory,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 3, 1,
        vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::CallPrefix), 16,
        &BridgeRpcServiceWriteModuleMemory},
    {vcsml_bridge::rpc::ServiceOverlayRegister,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 2, 32, 64,
        &BridgeRpcServiceOverlayRegister},
    {vcsml_bridge::rpc::ServiceOverlaySetVisible,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 3, 0, 64, 0,
        &BridgeRpcServiceOverlaySetVisible},
    {vcsml_bridge::rpc::ServiceOverlaySetInputCapture,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 3, 0, 64, 0,
        &BridgeRpcServiceOverlaySetInputCapture},
    {vcsml_bridge::rpc::ServiceOverlayUnregister,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 0, 48, 0,
        &BridgeRpcServiceOverlayUnregister},
    {vcsml_bridge::rpc::ServiceOverlayPollInput,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 0, 7, 0, 160,
        &BridgeRpcServiceOverlayPollInput},
    {vcsml_bridge::rpc::ServiceOverlaySubmitDrawList,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 3, 0,
        3 * sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t) +
            sizeof(uint32_t) + vcsml_bridge::overlay::kMaxDrawListBytes,
        0, &BridgeRpcServiceOverlaySubmitDrawList},
    {vcsml_bridge::rpc::ServiceOverlayCreateTexture,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 4, 2,
        4 * sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t) +
            3 * sizeof(uint32_t),
        2 * sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t) +
            sizeof(uint32_t),
        &BridgeRpcServiceOverlayCreateTexture},
    {vcsml_bridge::rpc::ServiceOverlayWriteTexture,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 6, 0,
        6 * sizeof(vcsml_bridge::rpc::ValueHeader) + 2 * sizeof(uint64_t) +
            3 * sizeof(uint32_t) +
            vcsml_bridge::overlay::kMaxTextureChunkBytes,
        0, &BridgeRpcServiceOverlayWriteTexture},
    {vcsml_bridge::rpc::ServiceOverlayDestroyTexture,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 4, 0,
        4 * sizeof(vcsml_bridge::rpc::ValueHeader) +
            2 * sizeof(uint64_t) + 2 * sizeof(uint32_t),
        0, &BridgeRpcServiceOverlayDestroyTexture},
    {vcsml_bridge::rpc::ServiceEntitySnapshot,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 3,
        2 * sizeof(vcsml_bridge::rpc::ValueHeader) + 2 * sizeof(uint32_t),
        3 * sizeof(vcsml_bridge::rpc::ValueHeader) + 2 * sizeof(uint32_t) +
            vcsml_bridge::rpc::kMaxEntitySnapshotBytes,
        &BridgeRpcServiceEntitySnapshot},
    {vcsml_bridge::rpc::ServiceEntityGetBasicInfo,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 2,
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t),
        2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
            sizeof(uint32_t) + sizeof(int32_t),
        &BridgeRpcServiceEntityGetBasicInfo},
    {vcsml_bridge::rpc::ServiceEntityGetPosition,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 3,
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t),
        3 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(float)),
        &BridgeRpcServiceEntityGetPosition},
    {vcsml_bridge::rpc::ServiceEntityGetTransform,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 1, 12,
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t),
        12 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(float)),
        &BridgeRpcServiceEntityGetTransform},
    {vcsml_bridge::rpc::ServiceEntitySetPosition,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 4, 0,
        4 * sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t) +
            3 * sizeof(float),
        0, &BridgeRpcServiceEntitySetPosition},
    {vcsml_bridge::rpc::ServiceEntitySetHeading,
        vcsml_bridge::rpc::kServiceDescriptorVersion, 2, 0,
        2 * sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t) +
            sizeof(float),
        0, &BridgeRpcServiceEntitySetHeading}
};

const BridgeRpcServiceDescriptor* FindBridgeRpcServiceDescriptor(
    uint32_t service_id) {
    for (const BridgeRpcServiceDescriptor& candidate : kBridgeRpcServices) {
        if (candidate.service_id == service_id)
            return &candidate;
    }
    return nullptr;
}

void RemoveLegacyOverlayOwner(uint64_t plugin_id) {
    LegacyOverlayOwnerState owner{};
    if (!g_legacy_overlay_owners.Retire(plugin_id, owner))
        return;

    OverlayServiceLock service_lock;
    g_overlay_draw_list_store.ClearOwner(owner.owner_id, owner.generation);
    g_overlay_texture_store.RemoveOwner(owner.owner_id, owner.generation);
    g_overlay_registry.UnregisterOwner(owner.owner_id, owner.generation);
}

uint32_t __cdecl LegacyBridgeHostService(
    uint64_t plugin_id, uint32_t service_id, const void* input,
    uint32_t input_size, void* output, uint32_t* inout_output_size,
    void*) {
    if (!inout_output_size) return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    const uint32_t output_capacity = *inout_output_size;
    *inout_output_size = 0;
    if (!plugin_id) return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;

    if (service_id == VCSML_LEGACY_HOST_SERVICE_PLUGIN_UNLOADED) {
        if (input_size != 0 || input)
            return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
        RemoveLegacyOverlayOwner(plugin_id);
        return VCSML_LEGACY_HOST_SERVICE_SUCCESS;
    }
    if (input_size && !input)
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;

    const uint32_t service_namespace = service_id & 0xFFFF0000u;
    const uint32_t bridge_service_id = service_id & 0xFFFFu;
    const bool overlay_service =
        service_namespace == VCSML_LEGACY_HOST_SERVICE_OVERLAY_BASE;
    const bool entity_service =
        service_namespace == VCSML_LEGACY_HOST_SERVICE_ENTITY_BASE;
    if ((!overlay_service && !entity_service) ||
        (overlay_service &&
            !vcsml_bridge::rpc::IsOverlayServiceMethod(bridge_service_id)) ||
        (entity_service &&
            !vcsml_bridge::rpc::IsEntityServiceMethod(bridge_service_id)))
        return VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE;

    const BridgeRpcServiceDescriptor* descriptor =
        FindBridgeRpcServiceDescriptor(bridge_service_id);
    const vcsml_bridge::rpc::ServiceSchemaDescriptor* schema =
        vcsml_bridge::rpc::FindServiceSchema(bridge_service_id);
    if (!descriptor || !schema ||
        descriptor->descriptor_version != schema->descriptor_version ||
        descriptor->argument_count != schema->argument_count ||
        descriptor->result_count != schema->result_count ||
        input_size > descriptor->max_argument_size ||
        !vcsml_bridge::rpc::ValidateServiceArguments(
            bridge_service_id, input, input_size))
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;

    std::vector<unsigned char> result;
    uint32_t rpc_status = vcsml_bridge::rpc::StatusSuccess;
    bool handled = false;
    bool dispatched = false;
    try {
        if (overlay_service) {
            // Overlay resources are plugin-owned. Retire() uses the same
            // registry lock, so in-flight operations finish before cleanup.
            dispatched = g_legacy_overlay_owners.WithActiveOwner(
                plugin_id, [&](const LegacyOverlayOwnerState& owner) {
                    BridgeWorker worker{};
                    worker.overlay_owner_id = owner.owner_id;
                    worker.overlay_owner_generation = owner.generation;
                    handled = descriptor->handler(
                        &worker, input, input_size, result, rpc_status);
                });
        } else {
            // Entity services resolve generation-checked handles on the game
            // thread. They own no persistent overlay state.
            BridgeWorker worker{};
            dispatched = true;
            handled = descriptor->handler(
                &worker, input, input_size, result, rpc_status);
        }
    } catch (...) {
        return VCSML_LEGACY_HOST_SERVICE_FAILED;
    }
    if (!dispatched) return VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE;
    if (!handled) return VCSML_LEGACY_HOST_SERVICE_FAILED;
    if (rpc_status != vcsml_bridge::rpc::StatusSuccess) {
        if (rpc_status == vcsml_bridge::rpc::StatusInvalidArgument ||
            rpc_status == vcsml_bridge::rpc::StatusOutOfRange)
            return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
        if (rpc_status == vcsml_bridge::rpc::StatusNotFound ||
            rpc_status == vcsml_bridge::rpc::StatusUnsupportedFeature)
            return VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE;
        return VCSML_LEGACY_HOST_SERVICE_FAILED;
    }
    if (result.size() > descriptor->max_result_size ||
        !vcsml_bridge::rpc::ValidateServiceResults(
            bridge_service_id, result.empty() ? nullptr : result.data(),
            static_cast<uint32_t>(result.size())))
        return VCSML_LEGACY_HOST_SERVICE_FAILED;
    if (result.size() > output_capacity) {
        *inout_output_size = static_cast<uint32_t>(result.size());
        return VCSML_LEGACY_HOST_SERVICE_BUFFER_TOO_SMALL;
    }
    if (!result.empty() && !output)
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    if (!result.empty())
        std::memcpy(output, result.data(), result.size());
    *inout_output_size = static_cast<uint32_t>(result.size());
    return VCSML_LEGACY_HOST_SERVICE_SUCCESS;
}

bool RegisterLegacyBridgeHostServices(const char* registry_data) {
    if (g_legacy_host_services_registered) return true;
    const auto* registry =
        reinterpret_cast<const VCSML_LegacyHostRegistryAPI*>(registry_data);
    if (!registry ||
        registry->magic != VCSML_LEGACY_HOST_REGISTRY_MAGIC ||
        registry->abi_version != VCSML_LEGACY_HOST_API_VERSION ||
        registry->struct_size <
            offsetof(VCSML_LegacyHostRegistryAPI, unregister_service) +
                sizeof(registry->unregister_service) ||
        !registry->register_service || !registry->unregister_service)
        return false;

    const uint32_t service_ids[] = {
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayRegister),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlaySetVisible),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlaySetInputCapture),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayUnregister),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayPollInput),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlaySubmitDrawList),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayCreateTexture),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayWriteTexture),
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayDestroyTexture),
        VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntitySnapshot),
        VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntityGetBasicInfo),
        VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntityGetPosition),
        VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntityGetTransform),
        VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntitySetPosition),
        VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntitySetHeading),
        VCSML_LEGACY_HOST_SERVICE_PLUGIN_UNLOADED
    };
    std::size_t registered = 0;
    for (; registered < sizeof(service_ids) / sizeof(service_ids[0]); ++registered) {
        if (!registry->register_service(
                service_ids[registered], &LegacyBridgeHostService, nullptr))
            break;
    }
    if (registered != sizeof(service_ids) / sizeof(service_ids[0])) {
        while (registered) registry->unregister_service(service_ids[--registered]);
        return false;
    }
    if (!PinStdVcsasiUntilProcessExit()) {
        for (std::size_t i = 0; i < registered; ++i)
            registry->unregister_service(service_ids[i]);
        return false;
    }
    g_legacy_host_registry = registry;
    g_legacy_host_services_registered = true;
    return true;
}

bool DispatchBridgeRpcService(
    BridgeWorker* worker, uint32_t service_id,
    const std::vector<unsigned char>& payload,
    std::vector<unsigned char>& response, uint32_t& status) {
    const BridgeRpcServiceDescriptor* descriptor =
        FindBridgeRpcServiceDescriptor(service_id);
    if (!descriptor) return false;
    const vcsml_bridge::rpc::ServiceSchemaDescriptor* schema =
        vcsml_bridge::rpc::FindServiceSchema(service_id);
    if (!schema || schema->descriptor_version != descriptor->descriptor_version ||
        schema->argument_count != descriptor->argument_count ||
        schema->result_count != descriptor->result_count) {
        status = vcsml_bridge::rpc::StatusUnsupportedSchema;
        return true;
    }
    if (!worker || (worker->rpc_features &
            vcsml_bridge::rpc::FeatureSemanticAdapters) == 0 ||
        (vcsml_bridge::rpc::IsOverlayServiceMethod(service_id) &&
         (worker->rpc_features &
            vcsml_bridge::rpc::FeatureOverlayRuntime) == 0)) {
        status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        return true;
    }

    status = vcsml_bridge::rpc::StatusInvalidArgument;
    if (payload.size() < sizeof(vcsml_bridge::rpc::CallPrefix))
        return true;
    vcsml_bridge::rpc::CallPrefix prefix{};
    std::memcpy(&prefix, payload.data(), sizeof(prefix));
    const uint32_t argument_size = static_cast<uint32_t>(
        payload.size() - sizeof(prefix));
    const void* arguments = argument_size
        ? payload.data() + sizeof(prefix) : nullptr;
    if (prefix.descriptor_version != descriptor->descriptor_version ||
        !vcsml_bridge::rpc::ValidateCallPrefix(
            prefix, descriptor->argument_count) ||
        argument_size > descriptor->max_argument_size ||
        !vcsml_bridge::rpc::ValidateServiceArguments(
            service_id, arguments, argument_size))
        return true;

    uint32_t handler_status = vcsml_bridge::rpc::StatusSuccess;
    if (!descriptor->handler(worker, arguments, argument_size,
            response, handler_status)) {
        status = vcsml_bridge::rpc::StatusHostFailure;
        response.clear();
        return true;
    }
    if (handler_status != vcsml_bridge::rpc::StatusSuccess) {
        if (!response.empty()) {
            status = vcsml_bridge::rpc::StatusProtocolFailure;
            response.clear();
        } else {
            status = handler_status;
        }
        return true;
    }
    if (response.size() > descriptor->max_result_size) {
        status = vcsml_bridge::rpc::StatusOutOfRange;
        response.clear();
        return true;
    }
    if (!vcsml_bridge::rpc::ValidateServiceResults(
            service_id, response.empty() ? nullptr : response.data(),
            static_cast<uint32_t>(response.size()))) {
        status = vcsml_bridge::rpc::StatusProtocolFailure;
        response.clear();
        return true;
    }
    status = handler_status;
    return true;
}

bool IsBridgeCallbackRegistered(
    BridgeWorker* worker, const BridgeCallbackRegistration& registration) {
    if (!worker) return false;
    bool found = false;
    AcquireSRWLockShared(&worker->callback_lock);
    found = std::find_if(worker->callback_registrations.begin(),
        worker->callback_registrations.end(),
        [&registration](const BridgeCallbackRegistration& current) {
            return current.callback_id == registration.callback_id &&
                current.token == registration.token;
        }) != worker->callback_registrations.end();
    ReleaseSRWLockShared(&worker->callback_lock);
    return found;
}

bool ProcessBridgeRpcRequest(
    BridgeWorker* worker, const vcsml_bridge::rpc::MessageHeader& request,
    std::vector<unsigned char>& payload, bool& keep_running) {
    std::vector<unsigned char> response_payload;
    bool signal_ready = false;
    uint32_t rpc_status = vcsml_bridge::rpc::StatusSuccess;

    if (request.method_id == vcsml_bridge::rpc::MethodRegisterCallback) {
        if ((worker->rpc_features & vcsml_bridge::rpc::FeatureCallbacks) == 0) {
            rpc_status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        } else if (payload.size() != sizeof(vcsml_bridge::rpc::CallbackRegistrationRequest)) {
            rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
        } else {
            vcsml_bridge::rpc::CallbackRegistrationRequest registration{};
            std::memcpy(&registration, payload.data(), sizeof(registration));
            if (!vcsml_bridge::rpc::ValidateCallbackRegistration(registration)) {
                rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
            } else {
                AcquireSRWLockExclusive(&worker->callback_lock);
                const auto duplicate = std::find_if(
                    worker->callback_registrations.begin(),
                    worker->callback_registrations.end(),
                    [&registration](const BridgeCallbackRegistration& item) {
                        return item.callback_id == registration.callback_id;
                    });
                if (duplicate != worker->callback_registrations.end()) {
                    rpc_status = vcsml_bridge::rpc::StatusBusy;
                } else {
                    const uint64_t token = static_cast<uint64_t>(
                        InterlockedIncrement64(&worker->callback_token_counter));
                    if (token == 0) {
                        rpc_status = vcsml_bridge::rpc::StatusHostFailure;
                    } else {
                        try {
                            worker->callback_registrations.push_back({
                                token, registration.callback_id,
                                registration.max_argument_size, registration.flags});
                            vcsml_bridge::rpc::CallbackRegistrationResult result{};
                            result.registration_token = token;
                            response_payload.resize(sizeof(result));
                            std::memcpy(response_payload.data(), &result, sizeof(result));
                        } catch (...) {
                            rpc_status = vcsml_bridge::rpc::StatusHostFailure;
                        }
                    }
                }
                ReleaseSRWLockExclusive(&worker->callback_lock);
            }
        }
    } else if (request.method_id == vcsml_bridge::rpc::MethodUnregisterCallback) {
        if ((worker->rpc_features & vcsml_bridge::rpc::FeatureCallbacks) == 0) {
            rpc_status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        } else if (payload.size() != sizeof(vcsml_bridge::rpc::CallbackUnregistrationRequest)) {
            rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
        } else {
            vcsml_bridge::rpc::CallbackUnregistrationRequest unregistration{};
            std::memcpy(&unregistration, payload.data(), sizeof(unregistration));
            if (!vcsml_bridge::rpc::ValidateCallbackUnregistration(unregistration)) {
                rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
            } else {
                AcquireSRWLockExclusive(&worker->callback_lock);
                const auto found = std::find_if(
                    worker->callback_registrations.begin(),
                    worker->callback_registrations.end(),
                    [&unregistration](const BridgeCallbackRegistration& item) {
                        return item.callback_id == unregistration.callback_id &&
                            item.token == unregistration.registration_token;
                    });
                if (found == worker->callback_registrations.end()) {
                    rpc_status = vcsml_bridge::rpc::StatusNotFound;
                } else if (g_remote_hook_manager.HasCallback(worker,
                        unregistration.callback_id,
                        unregistration.registration_token)) {
                    rpc_status = vcsml_bridge::rpc::StatusBusy;
                } else {
                    worker->callback_registrations.erase(found);
                }
                ReleaseSRWLockExclusive(&worker->callback_lock);
            }
        }
    } else if (request.method_id == vcsml_bridge::rpc::MethodRegisterHook) {
        if ((worker->rpc_features & vcsml_bridge::rpc::FeatureRemoteHooks) == 0) {
            rpc_status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        } else if (payload.size() < sizeof(vcsml_bridge::rpc::HookRegistrationRequest)) {
            rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
        } else {
            vcsml_bridge::rpc::HookRegistrationRequest hook_request{};
            std::memcpy(&hook_request, payload.data(), sizeof(hook_request));
            const unsigned char* names = payload.data() + sizeof(hook_request);
            const uint32_t names_size = static_cast<uint32_t>(
                payload.size() - sizeof(hook_request));
            if (!vcsml_bridge::rpc::ValidateHookRegistration(
                    hook_request, names, names_size)) {
                rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
            } else if (hook_request.hook_kind !=
                    vcsml_bridge::rpc::HookKindIat) {
                // Inline hooks stay disabled until a safe instruction decoder
                // and relative/RIP-relative relocator are part of the backend.
                rpc_status = vcsml_bridge::rpc::StatusUnsupportedFeature;
            } else {
                std::string target_name;
                std::string import_name;
                std::string symbol;
                try {
                    const unsigned char* target_bytes = names;
                    const unsigned char* import_bytes =
                        target_bytes + hook_request.target_module_size;
                    const unsigned char* symbol_bytes =
                        import_bytes + hook_request.import_module_size;
                    target_name.assign(
                        reinterpret_cast<const char*>(target_bytes),
                        hook_request.target_module_size);
                    import_name.assign(
                        reinterpret_cast<const char*>(import_bytes),
                        hook_request.import_module_size);
                    symbol.assign(
                        reinterpret_cast<const char*>(symbol_bytes),
                        hook_request.symbol_size);
                } catch (...) {
                    rpc_status = vcsml_bridge::rpc::StatusHostFailure;
                }

                if (rpc_status == vcsml_bridge::rpc::StatusSuccess) {
                    BridgeCallbackRegistration callback_registration{};
                    bool callback_found = false;
                    AcquireSRWLockShared(&worker->callback_lock);
                    const auto callback = std::find_if(
                        worker->callback_registrations.begin(),
                        worker->callback_registrations.end(),
                        [&hook_request](const BridgeCallbackRegistration& item) {
                            return item.callback_id == hook_request.callback_id &&
                                item.token ==
                                    hook_request.callback_registration_token;
                        });
                    if (callback != worker->callback_registrations.end()) {
                        callback_registration = *callback;
                        callback_found = true;
                    }
                    ReleaseSRWLockShared(&worker->callback_lock);

                    if (!callback_found) {
                        rpc_status = vcsml_bridge::rpc::StatusNotFound;
                    } else if (hook_request.max_argument_size >
                            callback_registration.max_argument_size) {
                        rpc_status = vcsml_bridge::rpc::StatusOutOfRange;
                    } else if ((callback_registration.flags &
                            vcsml_bridge::rpc::CallbackFlagDropIfBusy) == 0) {
                        // Hook callbacks are nonblocking notifications. Require
                        // explicit permission to drop them under queue pressure.
                        rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
                    } else {
                        HMODULE target_module = target_name == "@main"
                            ? GetModuleHandleA(nullptr)
                            : GetModuleHandleA(target_name.c_str());
                        if (!target_module) {
                            rpc_status = vcsml_bridge::rpc::StatusNotFound;
                        } else {
                            const uint64_t hook_token = static_cast<uint64_t>(
                                InterlockedIncrement64(&worker->hook_token_counter));
                            if (hook_token == 0) {
                                rpc_status = vcsml_bridge::rpc::StatusHostFailure;
                            } else {
                                const char* hook_failure_reason = nullptr;
                                if (!g_remote_hook_manager.Install(
                                        target_module, import_name.c_str(),
                                        symbol.c_str(), hook_request.hook_id,
                                        hook_token, hook_request.callback_id,
                                        hook_request.callback_registration_token,
                                        hook_request.signature_id,
                                        hook_request.policy, worker,
                                        &NotifyRemoteHookCallback,
                                        &hook_failure_reason)) {
                                    Log("x86 bridge remote IAT hook install failed: target='%s', import='%s', symbol='%s', reason='%s'.",
                                        target_name.c_str(), import_name.c_str(),
                                        symbol.c_str(), hook_failure_reason
                                            ? hook_failure_reason : "unknown");
                                    rpc_status = vcsml_bridge::rpc::StatusHostFailure;
                                } else {
                                    vcsml_bridge::rpc::HookRegistrationResult result{};
                                    result.hook_registration_token = hook_token;
                                    response_payload.resize(sizeof(result));
                                    std::memcpy(response_payload.data(), &result,
                                        sizeof(result));
                                }
                            }
                        }
                    }
                }
            }
        }
    } else if (request.method_id == vcsml_bridge::rpc::MethodUnregisterHook) {
        if ((worker->rpc_features & vcsml_bridge::rpc::FeatureRemoteHooks) == 0) {
            rpc_status = vcsml_bridge::rpc::StatusUnsupportedFeature;
        } else if (payload.size() != sizeof(
                vcsml_bridge::rpc::HookUnregistrationRequest)) {
            rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
        } else {
            vcsml_bridge::rpc::HookUnregistrationRequest unregistration{};
            std::memcpy(&unregistration, payload.data(), sizeof(unregistration));
            if (!vcsml_bridge::rpc::ValidateHookUnregistration(unregistration)) {
                rpc_status = vcsml_bridge::rpc::StatusInvalidArgument;
            } else if (!g_remote_hook_manager.Remove(
                    unregistration.hook_id,
                    unregistration.hook_registration_token, worker)) {
                rpc_status = vcsml_bridge::rpc::StatusHostFailure;
            }
        }
    } else if (!DispatchBridgeRpcService(worker, request.method_id,
            payload, response_payload, rpc_status)) {
        const bool known = DispatchBridgeRequest(worker, request.method_id,
            payload, response_payload, keep_running, signal_ready);
        if (!known) {
            keep_running = true;
            rpc_status = vcsml_bridge::rpc::StatusUnsupportedMethod;
        }
    }

    vcsml_bridge::rpc::ResponsePrefix prefix{};
    const BridgeRpcServiceDescriptor* service_descriptor =
        FindBridgeRpcServiceDescriptor(request.method_id);
    if (service_descriptor) {
        prefix.result_schema_id = service_descriptor->service_id;
        prefix.result_schema_version = service_descriptor->descriptor_version;
    }
    if (response_payload.size() > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix)) {
        prefix.status = vcsml_bridge::rpc::StatusOutOfRange;
        response_payload.clear();
    } else {
        prefix.status = rpc_status;
    }
    std::vector<unsigned char> encoded_response(
        sizeof(prefix) + response_payload.size());
    std::memcpy(encoded_response.data(), &prefix, sizeof(prefix));
    if (!response_payload.empty())
        std::memcpy(encoded_response.data() + sizeof(prefix),
            response_payload.data(), response_payload.size());

    vcsml_bridge::rpc::MessageHeader response{};
    response.magic = vcsml_bridge::rpc::kMagic;
    response.major = vcsml_bridge::rpc::kMajorVersion;
    response.minor = vcsml_bridge::rpc::kMinorVersion;
    response.header_size = static_cast<std::uint32_t>(sizeof(response));
    response.message_kind = vcsml_bridge::rpc::Response;
    response.payload_size = static_cast<std::uint32_t>(encoded_response.size());
    response.request_id = request.request_id;
    response.method_id = request.method_id;
    {
        ScopedBridgePipeWriteLock write_lock(worker->pipe_write_lock);
        if (!WritePipeExact(worker->pipe, &response, sizeof(response), 250) ||
            (!encoded_response.empty() && !WritePipeExact(worker->pipe,
                encoded_response.data(),
                static_cast<DWORD>(encoded_response.size()), 250)))
            return false;
    }
    if (signal_ready && worker->ready_event)
        SetEvent(worker->ready_event);
    return true;
}

bool InvokeBridgeCallbackWithArguments(
    BridgeWorker* worker, const BridgeCallbackRegistration& registration,
    uint16_t argument_count, const void* arguments, uint32_t argument_size,
    uint32_t max_result_size, bool wait_for_response,
    vcsml_bridge::rpc::ResponsePrefix* result_prefix,
    std::vector<unsigned char>& result) {
    result.clear();
    if (result_prefix) *result_prefix = {};
    if (!worker || (argument_size != 0 && !arguments) ||
        argument_size > registration.max_argument_size ||
        argument_size > vcsml_bridge::rpc::kDefaultMaxPayload -
            static_cast<uint32_t>(sizeof(vcsml_bridge::rpc::CallbackEventPrefix)) ||
        max_result_size > vcsml_bridge::rpc::kDefaultMaxPayload -
            static_cast<uint32_t>(sizeof(vcsml_bridge::rpc::ResponsePrefix)))
        return false;
    // The host snapshots registrations before delivering an event. A plugin
    // may unregister between that snapshot and this call; treat that race as
    // a harmless skipped callback, as the original event path did.
    if (!IsBridgeCallbackRegistered(worker, registration))
        return true;

    vcsml_bridge::rpc::CallbackEventPrefix event{};
    event.registration_token = registration.token;
    event.callback_id = registration.callback_id;
    event.argument_count = argument_count;
    event.arguments_size = argument_size;

    std::vector<unsigned char> event_payload(
        sizeof(event) + static_cast<size_t>(argument_size));
    std::memcpy(event_payload.data(), &event, sizeof(event));
    if (argument_size)
        std::memcpy(event_payload.data() + sizeof(event), arguments, argument_size);

    vcsml_bridge::rpc::MessageHeader event_header{};
    event_header.magic = vcsml_bridge::rpc::kMagic;
    event_header.major = vcsml_bridge::rpc::kMajorVersion;
    event_header.minor = vcsml_bridge::rpc::kMinorVersion;
    event_header.header_size = static_cast<uint32_t>(sizeof(event_header));
    event_header.message_kind = vcsml_bridge::rpc::Event;
    event_header.payload_size = static_cast<uint32_t>(event_payload.size());
    event_header.request_id = 0;
    if (wait_for_response) {
        event_header.request_id = static_cast<uint64_t>(
            InterlockedIncrement64(&worker->callback_invocation_counter));
        if (event_header.request_id == 0)
            event_header.request_id = static_cast<uint64_t>(
                InterlockedIncrement64(&worker->callback_invocation_counter));
    }
    event_header.method_id = registration.callback_id;

    if (!vcsml_bridge::rpc::ValidateCallbackEventFrame(event_header, event,
            argument_size ? event_payload.data() + sizeof(event) : nullptr,
            argument_size))
        return false;
    {
        ScopedBridgePipeWriteLock write_lock(worker->pipe_write_lock);
        if (!WritePipeExact(worker->pipe, &event_header, sizeof(event_header), 5000) ||
            !WritePipeExact(worker->pipe, event_payload.data(),
                static_cast<DWORD>(event_payload.size()), 5000))
            return false;
    }
    // A zero request ID is a fire-and-forget notification. The worker's
    // callback dispatcher still executes it, but no response is expected.
    if (!wait_for_response) return true;

    const DWORD timeout_ms = 30000;
    const DWORD started = GetTickCount();
    for (;;) {
        const DWORD elapsed = static_cast<DWORD>(GetTickCount() - started);
        if (elapsed >= timeout_ms) {
            SetLastError(ERROR_TIMEOUT);
            return false;
        }
        const DWORD remaining = timeout_ms - elapsed;
        vcsml_bridge::rpc::MessageHeader incoming{};
        if (!ReadPipeExactTimeout(worker->pipe, &incoming,
                sizeof(incoming), remaining) ||
            !vcsml_bridge::rpc::ValidateHeader(incoming,
                vcsml_bridge::rpc::kDefaultMaxPayload))
            return false;

        if (incoming.message_kind == vcsml_bridge::rpc::Response) {
            if (incoming.request_id != event_header.request_id ||
                incoming.method_id != registration.callback_id ||
                incoming.flags != vcsml_bridge::rpc::HeaderFlagNone ||
                incoming.payload_size < sizeof(vcsml_bridge::rpc::ResponsePrefix))
                return false;
            std::vector<unsigned char> response(incoming.payload_size);
            if (!ReadPipeExactTimeout(worker->pipe, response.data(),
                    incoming.payload_size, remaining))
                return false;
            vcsml_bridge::rpc::ResponsePrefix prefix{};
            std::memcpy(&prefix, response.data(), sizeof(prefix));
            const uint32_t body_size = static_cast<uint32_t>(
                response.size() - sizeof(prefix));
            if (!vcsml_bridge::rpc::ValidateCallbackResponse(
                    prefix, body_size, max_result_size) ||
                prefix.status != vcsml_bridge::rpc::StatusSuccess)
                return false;
            const size_t result_offset = sizeof(prefix) + prefix.diagnostic_size;
            result.assign(response.begin() + result_offset, response.end());
            if (result_prefix) *result_prefix = prefix;
            return true;
        }

        if (incoming.message_kind == vcsml_bridge::rpc::Cancel) {
            if (incoming.payload_size != 0) return false;
            continue;
        }

        if (incoming.message_kind != vcsml_bridge::rpc::Request)
            return false;
        std::vector<unsigned char> nested_payload(incoming.payload_size);
        if (incoming.payload_size &&
            !ReadPipeExactTimeout(worker->pipe, nested_payload.data(),
                incoming.payload_size, remaining))
            return false;
        bool nested_keep_running = true;
        if (!ProcessBridgeRpcRequest(worker, incoming,
                nested_payload, nested_keep_running) || !nested_keep_running)
            return false;
    }
}

bool InvokeBridgeCallback(
    BridgeWorker* worker, const BridgeCallbackRegistration& registration,
    uint32_t event_kind) {
    const vcsml_bridge::rpc::ValueHeader argument_header{
        1, vcsml_bridge::rpc::ValueUInt32,
        vcsml_bridge::rpc::ValueFlagNone, sizeof(event_kind)};
    unsigned char arguments[sizeof(argument_header) + sizeof(event_kind)]{};
    std::memcpy(arguments, &argument_header, sizeof(argument_header));
    std::memcpy(arguments + sizeof(argument_header), &event_kind, sizeof(event_kind));
    std::vector<unsigned char> ignored_result;
    return InvokeBridgeCallbackWithArguments(worker, registration, 1,
        arguments, static_cast<uint32_t>(sizeof(arguments)),
        vcsml_bridge::rpc::kDefaultMaxPayload -
            static_cast<uint32_t>(sizeof(vcsml_bridge::rpc::ResponsePrefix)),
        true, nullptr, ignored_result);
}

bool NotifyBridgeCallback(
    BridgeWorker* worker, const BridgeCallbackRegistration& registration,
    uint32_t event_kind) {
    const vcsml_bridge::rpc::ValueHeader argument_header{
        1, vcsml_bridge::rpc::ValueUInt32,
        vcsml_bridge::rpc::ValueFlagNone, sizeof(event_kind)};
    unsigned char arguments[sizeof(argument_header) + sizeof(event_kind)]{};
    std::memcpy(arguments, &argument_header, sizeof(argument_header));
    std::memcpy(arguments + sizeof(argument_header), &event_kind, sizeof(event_kind));
    std::vector<unsigned char> ignored_result;
    return InvokeBridgeCallbackWithArguments(worker, registration, 1,
        arguments, static_cast<uint32_t>(sizeof(arguments)), 0,
        false, nullptr, ignored_result);
}

void __cdecl NotifyRemoteHookCallback(
    void* context, uint32_t callback_id, uint64_t callback_token,
    uint16_t policy,
    const modloader::vcs_x64::HookCallbackEvent* event) {
    auto* worker = static_cast<BridgeWorker*>(context);
    if (!worker || callback_id == 0 || callback_token == 0 || !event)
        return;

    const uint32_t hook_argument_count =
        vcsml_bridge::rpc::HookSignatureArgumentCount(event->signature_id);
    if (hook_argument_count == 0xFFFFFFFFu ||
        event->argument_count != hook_argument_count ||
        (hook_argument_count != 0 && !event->arguments) ||
        !vcsml_bridge::rpc::IsSupportedHookPolicy(
            event->signature_id, vcsml_bridge::rpc::kHookSignatureVersion, policy))
        return;

    const uint32_t expected_phase =
        policy == vcsml_bridge::rpc::HookPolicyBefore
        ? vcsml_bridge::rpc::HookCallbackPhaseBefore
        : vcsml_bridge::rpc::HookCallbackPhaseAfter;
    if (event->phase != expected_phase) return;

    BridgeCallbackRegistration registration{};
    bool found = false;
    AcquireSRWLockShared(&worker->callback_lock);
    const auto callback = std::find_if(
        worker->callback_registrations.begin(),
        worker->callback_registrations.end(),
        [callback_id, callback_token](const BridgeCallbackRegistration& item) {
            return item.callback_id == callback_id && item.token == callback_token;
        });
    if (callback != worker->callback_registrations.end()) {
        registration = *callback;
        found = true;
    }
    ReleaseSRWLockShared(&worker->callback_lock);
    if (!found || (registration.flags &
            vcsml_bridge::rpc::CallbackFlagDropIfBusy) == 0)
        return;

    BridgeHookCallbackNotification notification{};
    notification.registration = registration;
    notification.signature_id = event->signature_id;
    notification.argument_count = static_cast<uint16_t>(
        1u + hook_argument_count + (policy == vcsml_bridge::rpc::HookPolicyAfter ? 1u : 0u));
    uint32_t argument_size = static_cast<uint32_t>(
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint32_t));
    for (uint32_t i = 0; i < hook_argument_count; ++i) {
        const uint16_t expected_type =
            vcsml_bridge::rpc::HookSignatureArgumentType(event->signature_id, i);
        const uint32_t expected_size =
            vcsml_bridge::rpc::HookSignatureArgumentSize(event->signature_id, i);
        if (event->arguments[i].value_type != expected_type ||
            expected_type == vcsml_bridge::rpc::ValueInvalid ||
            expected_size == 0)
            return;
        argument_size += static_cast<uint32_t>(
            sizeof(vcsml_bridge::rpc::ValueHeader)) + expected_size;
    }
    if (policy == vcsml_bridge::rpc::HookPolicyAfter)
        argument_size += static_cast<uint32_t>(
            sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint32_t));
    try {
        notification.arguments.resize(argument_size);
    } catch (...) {
        InterlockedIncrement64(&worker->hook_notifications_dropped);
        return;
    }

    uint32_t offset = 0;
    const auto append_value = [&](uint32_t field_id, uint16_t value_type,
                                  uint64_t value) {
        const uint32_t value_size =
            value_type == vcsml_bridge::rpc::ValueUInt64
            ? static_cast<uint32_t>(sizeof(uint64_t))
            : static_cast<uint32_t>(sizeof(uint32_t));
        const vcsml_bridge::rpc::ValueHeader header{
            field_id, value_type, vcsml_bridge::rpc::ValueFlagNone, value_size};
        std::memcpy(notification.arguments.data() + offset, &header, sizeof(header));
        offset += static_cast<uint32_t>(sizeof(header));
        if (value_type == vcsml_bridge::rpc::ValueUInt64) {
            std::memcpy(notification.arguments.data() + offset, &value,
                sizeof(value));
            offset += sizeof(value);
        } else {
            const uint32_t value32 = static_cast<uint32_t>(value);
            std::memcpy(notification.arguments.data() + offset, &value32,
                sizeof(value32));
            offset += sizeof(value32);
        }
    };

    append_value(1, vcsml_bridge::rpc::ValueUInt32, event->phase);
    for (uint32_t i = 0; i < hook_argument_count; ++i)
        append_value(i + 2u, event->arguments[i].value_type,
            event->arguments[i].value);
    if (policy == vcsml_bridge::rpc::HookPolicyAfter)
        append_value(hook_argument_count + 2u,
            vcsml_bridge::rpc::ValueUInt32, event->original_result);

    if (offset != argument_size ||
        !vcsml_bridge::rpc::ValidateHookCallbackArguments(
            event->signature_id, vcsml_bridge::rpc::kHookSignatureVersion,
            policy, notification.arguments.data(), argument_size))
        return;

    bool queued = false;
    AcquireSRWLockExclusive(&worker->hook_notification_queue_lock);
    if (worker->hook_notification_queue.size() < 256) {
        try {
            worker->hook_notification_queue.push_back(std::move(notification));
            queued = true;
        } catch (...) { queued = false; }
    }
    ReleaseSRWLockExclusive(&worker->hook_notification_queue_lock);
    if (!queued)
        InterlockedIncrement64(&worker->hook_notifications_dropped);
}

bool TryDispatchQueuedRemoteHookNotification(BridgeWorker* worker) {
    if (!worker) return false;
    BridgeHookCallbackNotification notification{};
    bool have_notification = false;
    AcquireSRWLockExclusive(&worker->hook_notification_queue_lock);
    if (!worker->hook_notification_queue.empty()) {
        notification = std::move(worker->hook_notification_queue.front());
        worker->hook_notification_queue.pop_front();
        have_notification = true;
    }
    ReleaseSRWLockExclusive(&worker->hook_notification_queue_lock);
    if (!have_notification) return false;

    std::vector<unsigned char> ignored_result;
    if (!InvokeBridgeCallbackWithArguments(worker, notification.registration,
            notification.argument_count, notification.arguments.data(),
            static_cast<uint32_t>(notification.arguments.size()),
            0, false, nullptr, ignored_result))
        Log("remote hook event delivery failed for %s.",
            worker->identity.c_str());
    return true;
}

vcsml_bridge::rpc::HelloPayload MakeBridgeRpcOffer() {
    vcsml_bridge::rpc::HelloPayload offer{};
    offer.min_major = vcsml_bridge::rpc::kMajorVersion;
    offer.max_major = vcsml_bridge::rpc::kMajorVersion;
    offer.min_minor = vcsml_bridge::rpc::kMinorVersion;
    offer.max_minor = vcsml_bridge::rpc::kMinorVersion;
    offer.supported_features =
        vcsml_bridge::rpc::FeatureRequestMultiplexing |
        vcsml_bridge::rpc::FeatureCallbacks |
        vcsml_bridge::rpc::FeatureRemoteHooks |
        vcsml_bridge::rpc::FeatureSemanticAdapters |
        vcsml_bridge::rpc::FeatureOverlayRuntime;
    offer.required_features = 0;
    offer.max_payload_size = vcsml_bridge::rpc::kDefaultMaxPayload;
    return offer;
}

bool IsBridgeServiceReadGameFileCall(
    const std::vector<unsigned char>& payload) {
    if (payload.size() < sizeof(vcsml_bridge::rpc::CallPrefix) +
            sizeof(vcsml_bridge::rpc::ValueHeader))
        return false;
    vcsml_bridge::rpc::CallPrefix call{};
    std::memcpy(&call, payload.data(), sizeof(call));
    if (!vcsml_bridge::rpc::ValidateCallPrefix(call, 1))
        return false;
    const unsigned char* arguments = payload.data() + sizeof(call);
    const uint32_t argument_size = static_cast<uint32_t>(
        payload.size() - sizeof(call));
    if (!vcsml_bridge::rpc::ValidateValueSequence(arguments, argument_size, 1))
        return false;
    vcsml_bridge::rpc::ValueHeader value{};
    std::memcpy(&value, arguments, sizeof(value));
    return value.field_id == 1 &&
        value.value_type == vcsml_bridge::rpc::ValueUtf8 &&
        value.flags == vcsml_bridge::rpc::ValueFlagNone &&
        value.value_size == argument_size - sizeof(value) &&
        value.value_size != 0 &&
        std::memchr(arguments + sizeof(value), 0, value.value_size) == nullptr;
}

bool BridgeRpcHostLoop(BridgeWorker* worker) {
    if (!worker || worker->pipe == INVALID_HANDLE_VALUE) return false;
    for (;;) {
        vcsml_bridge::rpc::MessageHeader request{};
        if (!ReadPipeExact(worker->pipe, &request, sizeof(request), worker) ||
            !vcsml_bridge::rpc::ValidateHeader(request,
                vcsml_bridge::rpc::kDefaultMaxPayload))
            return false;
        if (request.message_kind == vcsml_bridge::rpc::Cancel) {
            if (request.payload_size != 0) return false;
            continue;
        }
        if (request.message_kind != vcsml_bridge::rpc::Request)
            return false;

        std::vector<unsigned char> payload(request.payload_size);
        if (request.payload_size &&
            !ReadPipeExact(worker->pipe, payload.data(), request.payload_size))
            return false;

        // ReadGameFile is the first production event source. Deliver it before
        // servicing the request so the callback can use nested host services
        // while the plugin's calling thread waits for this response.
        const bool legacy_file_read =
            request.method_id == vcsml_bridge::ReadGameFile &&
            payload.size() > 1 && payload.back() == 0;
        const bool typed_file_read =
            request.method_id == vcsml_bridge::rpc::ServiceReadGameFile &&
            IsBridgeServiceReadGameFileCall(payload);
        if (legacy_file_read || typed_file_read) {
            std::vector<BridgeCallbackRegistration> callbacks;
            AcquireSRWLockShared(&worker->callback_lock);
            try {
                for (const BridgeCallbackRegistration& registration :
                        worker->callback_registrations) {
                    if ((registration.flags &
                            vcsml_bridge::rpc::CallbackFlagOnGameFileRead) != 0)
                        callbacks.push_back(registration);
                }
            } catch (...) {
                ReleaseSRWLockShared(&worker->callback_lock);
                return false;
            }
            ReleaseSRWLockShared(&worker->callback_lock);

            for (const BridgeCallbackRegistration& registration : callbacks) {
                if (!NotifyBridgeCallback(worker, registration,
                        vcsml_bridge::rpc::CallbackEventReadGameFileRequest))
                    return false;
            }
        }

        bool keep_running = true;
        if (!ProcessBridgeRpcRequest(worker, request, payload, keep_running))
            return false;
        if (!keep_running) return false;
    }
}

DWORD WINAPI BridgeHostThread(void* parameter) {
    auto* worker = static_cast<BridgeWorker*>(parameter);

    for (;;) {
        MessageHeader request{};
        if (!ReadPipeExact(worker->pipe, &request, sizeof(request)))
            break;
        if (request.magic != kMagic || request.version != kVersion ||
            request.payload_size > VCSML_BRIDGE_MAX_MESSAGE)
            break;

        std::vector<unsigned char> payload(request.payload_size);
        if (request.payload_size &&
            !ReadPipeExact(worker->pipe, payload.data(), request.payload_size))
            break;

        if (request.type == vcsml_bridge::NegotiateRpcV2) {
            std::uint32_t negotiation_status =
                vcsml_bridge::rpc::NegotiationInvalidOffer;
            vcsml_bridge::rpc::NegotiatedProtocol negotiated{};
            if (payload.size() == sizeof(vcsml_bridge::rpc::HelloPayload)) {
                vcsml_bridge::rpc::HelloPayload remote_offer{};
                std::memcpy(&remote_offer, payload.data(), sizeof(remote_offer));
                const auto local_offer = MakeBridgeRpcOffer();
                negotiation_status = static_cast<std::uint32_t>(
                    vcsml_bridge::rpc::Negotiate(local_offer, remote_offer, negotiated));
            }
            if (negotiation_status != vcsml_bridge::rpc::NegotiationSuccess) {
                if (!SendBridgeResponse(worker, request, &negotiation_status,
                        sizeof(negotiation_status)))
                    break;
                continue;
            }
            if (!SendBridgeResponse(worker, request, &negotiated, sizeof(negotiated)))
                break;
            worker->rpc_features = negotiated.features;
            InterlockedExchange(&worker->rpc_v2_enabled, 1);
            const bool rpc_loop_ok = BridgeRpcHostLoop(worker);
            if (!rpc_loop_ok &&
                InterlockedCompareExchange(&worker->shutdown_requested, 0, 0) == 0 &&
                worker->process) {
                // A failed callback delivery or malformed RPC frame must not
                // leave an x86 worker running without its x64 host dispatcher.
                // Give a peer already unwinding a short grace period, then
                // terminate it rather than retaining a disconnected worker.
                if (WaitForSingleObject(worker->process, 3000) == WAIT_TIMEOUT)
                    TerminateProcess(worker->process, ERROR_BROKEN_PIPE);
            }
            return rpc_loop_ok ? 0u : 1u;
        }

        std::vector<unsigned char> response_payload;
        bool keep_running = true;
        bool signal_ready = false;

        if (!DispatchBridgeRequest(worker, request.type, payload,
                response_payload, keep_running, signal_ready))
            keep_running = false;

        if (!SendBridgeResponse(worker, request,
                response_payload.empty() ? nullptr : response_payload.data(),
                static_cast<DWORD>(response_payload.size())))
            break;
        if (signal_ready) SetEvent(worker->ready_event);
        if (!keep_running) break;
    }

    return 0;
}

std::string QuoteCommandLineArgument(const std::string& value) {
    std::string result = "\"";
    for (char ch : value) {
        if (ch == '"') result += '\\';
        result += ch;
    }
    result += '"';
    return result;
}

void RetainBridgeWorker(BridgeWorker* worker) {
    if (!worker) return;
    if (std::find(g_bridge_workers.begin(), g_bridge_workers.end(), worker) ==
        g_bridge_workers.end())
        g_bridge_workers.push_back(worker);
}

bool StopBridgeWorker(BridgeWorker* worker) {
    if (!worker) return true;
    if (!g_remote_hook_manager.RemoveAll(worker)) {
        Log("x86 bridge shutdown: remote hooks did not fully drain; retaining worker %s.",
            worker->identity.c_str());
        RetainBridgeWorker(worker);
        return false;
    }
    InterlockedExchange(&worker->shutdown_requested, 1);

    Log("x86 bridge shutdown: begin for %s.", worker->identity.c_str());
    if (worker->pipe != INVALID_HANDLE_VALUE && worker->process &&
        WaitForSingleObject(worker->process, 0) != WAIT_OBJECT_0) {
        // The server pipe was created in PIPE_NOWAIT mode. Do not call
        // SetNamedPipeHandleState on this server handle: that API is for the
        // client endpoint. Queue the small shutdown frame using the mode
        // already configured at CreateNamedPipe time.
        bool shutdown_queued = false;
        {
            ScopedBridgePipeWriteLock write_lock(worker->pipe_write_lock);
            if (InterlockedCompareExchange(&worker->rpc_v2_enabled, 0, 0) != 0) {
                vcsml_bridge::rpc::MessageHeader shutdown{};
                shutdown.magic = vcsml_bridge::rpc::kMagic;
                shutdown.major = vcsml_bridge::rpc::kMajorVersion;
                shutdown.minor = vcsml_bridge::rpc::kMinorVersion;
                shutdown.header_size = static_cast<std::uint32_t>(sizeof(shutdown));
                shutdown.message_kind = vcsml_bridge::rpc::Event;
                shutdown.flags = vcsml_bridge::rpc::HeaderFlagControl;
                shutdown_queued = WritePipeExact(worker->pipe, &shutdown, sizeof(shutdown), 250);
            } else {
                MessageHeader shutdown{};
                shutdown.magic = kMagic;
                shutdown.version = kVersion;
                shutdown.type = vcsml_bridge::Shutdown;
                shutdown_queued = WritePipeExact(worker->pipe, &shutdown, sizeof(shutdown), 250);
            }
        }
        Log("x86 bridge shutdown: command queued=%u (error=0x%08lX).",
            shutdown_queued ? 1u : 0u,
            static_cast<unsigned long>(shutdown_queued ? ERROR_SUCCESS : GetLastError()));
        if (!shutdown_queued && worker->process)
            TerminateProcess(worker->process, ERROR_CANCELLED);
    }

    bool process_stopped = !worker->process ||
        WaitForSingleObject(worker->process, 3000) == WAIT_OBJECT_0;
    Log("x86 bridge shutdown: process stopped=%u.", process_stopped ? 1u : 0u);
    if (!process_stopped && worker->process) {
        TerminateProcess(worker->process, ERROR_CANCELLED);
        process_stopped = WaitForSingleObject(worker->process, 2000) == WAIT_OBJECT_0;
    }
    if (!process_stopped) {
        Log("x86 bridge worker process did not stop; retaining process, pipe and worker state.");
        RetainBridgeWorker(worker);
        return false;
    }

    // Closing the server endpoint wakes a host thread polling a nonblocking
    // pipe after the worker has exited or has been forcibly terminated.
    if (worker->pipe != INVALID_HANDLE_VALUE) {
        DisconnectNamedPipe(worker->pipe);
    }

    if (worker->host_thread) {
        DWORD thread_wait = WaitForSingleObject(worker->host_thread, 3000);
        if (thread_wait == WAIT_TIMEOUT) {
            CancelSynchronousIo(worker->host_thread);
            thread_wait = WaitForSingleObject(worker->host_thread, 2000);
        }
        if (thread_wait != WAIT_OBJECT_0) {
            // Keep the worker state and all handles alive if its host thread
            // did not exit; closing a handle still used by that thread is unsafe.
            Log("x86 bridge host thread did not stop (wait=0x%08lX); "
                "retaining state to avoid use-after-free.",
                static_cast<unsigned long>(thread_wait));
            RetainBridgeWorker(worker);
            return false;
        }
        CloseHandle(worker->host_thread);
        worker->host_thread = nullptr;
    }

    if (worker->pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(worker->pipe);
        worker->pipe = INVALID_HANDLE_VALUE;
    }
    if (worker->ready_event) CloseHandle(worker->ready_event);
    if (worker->process) CloseHandle(worker->process);
    std::size_t removed_overlays = 0;
    std::size_t removed_draw_lists = 0;
    std::size_t removed_textures = 0;
    {
        OverlayServiceLock service_lock;
        removed_draw_lists = g_overlay_draw_list_store.ClearOwner(
            worker->overlay_owner_id, worker->overlay_owner_generation);
        removed_textures = g_overlay_texture_store.RemoveOwner(
            worker->overlay_owner_id, worker->overlay_owner_generation);
        removed_overlays = g_overlay_registry.UnregisterOwner(
            worker->overlay_owner_id, worker->overlay_owner_generation);
    }
    if (removed_draw_lists != 0)
        Log("x86 bridge shutdown: cleared %llu overlay draw list(s).",
            static_cast<unsigned long long>(removed_draw_lists));
    if (removed_textures != 0)
        Log("x86 bridge shutdown: released %llu overlay texture(s).",
            static_cast<unsigned long long>(removed_textures));
    if (removed_overlays != 0)
        Log("x86 bridge shutdown: removed %llu owned overlay(s).",
            static_cast<unsigned long long>(removed_overlays));
    Log("x86 bridge shutdown: complete.");
    delete worker;
    return true;
}

bool StartX86Bridge(const std::string& identity, const std::string& module_path) {
    const bool has_bridge_abi = HasX86BridgeExports(module_path);
    if (g_worker_path.empty() || GetFileAttributesA(vcsml_module_path::ExtendedLengthPathA(g_worker_path).c_str()) == INVALID_FILE_ATTRIBUTES) {
        Log("x86 bridge worker executable is missing: %s", g_worker_path.c_str());
        return false;
    }

    auto* worker = new BridgeWorker();
    worker->identity = identity;
    worker->overlay_owner_id = static_cast<std::uint64_t>(
        InterlockedIncrement64(&g_bridge_overlay_owner_counter));
    if (worker->overlay_owner_id == 0) {
        delete worker;
        return false;
    }
    worker->overlay_owner_generation = 1;
    worker->game_root = g_game_root;
    worker->module_path = module_path;
    worker->ready_event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!worker->ready_event) {
        delete worker;
        return false;
    }

    const LONG sequence = InterlockedIncrement(&g_bridge_counter);
    const std::string pipe_name = std::string(VCSML_BRIDGE_PIPE_PREFIX) + "_" +
        std::to_string(GetCurrentProcessId()) + "_" + std::to_string(sequence);

    worker->pipe = CreateNamedPipeA(pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, VCSML_BRIDGE_MAX_MESSAGE, VCSML_BRIDGE_MAX_MESSAGE, 5000, nullptr);
    if (worker->pipe == INVALID_HANDLE_VALUE) {
        StopBridgeWorker(worker);
        return false;
    }

    const std::string worker_executable_path =
        vcsml_module_path::ExtendedLengthPathA(g_worker_path);
    const std::string game_root_path =
        vcsml_module_path::ExtendedLengthPathA(g_game_root);
    std::string command = QuoteCommandLineArgument(worker_executable_path) +
        " --pipe " + QuoteCommandLineArgument(pipe_name) +
        " --module " + QuoteCommandLineArgument(module_path);
    std::vector<char> command_buffer(command.begin(), command.end());
    command_buffer.push_back(0);

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessA(worker_executable_path.c_str(), command_buffer.data(), nullptr, nullptr,
        FALSE, CREATE_NO_WINDOW, nullptr, game_root_path.c_str(), &startup, &process)) {
        Log("failed to start x86 bridge worker (Win32 error 0x%08lX).",
            static_cast<unsigned long>(GetLastError()));
        StopBridgeWorker(worker);
        return false;
    }

    CloseHandle(process.hThread);
    worker->process = process.hProcess;

    bool connected = false;
    for (unsigned attempt = 0; attempt < 500; ++attempt) {
        const BOOL result = ConnectNamedPipe(worker->pipe, nullptr);
        if (result || GetLastError() == ERROR_PIPE_CONNECTED) {
            connected = true;
            break;
        }
        if (GetLastError() != ERROR_PIPE_LISTENING ||
            WaitForSingleObject(worker->process, 0) == WAIT_OBJECT_0)
            break;
        Sleep(10);
    }
    if (!connected) {
        Log("x86 bridge worker did not connect to its named pipe.");
        StopBridgeWorker(worker);
        return false;
    }

    // Keep the server endpoint in PIPE_NOWAIT mode established by CreateNamedPipe.
    // ReadPipeExact explicitly polls ERROR_NO_DATA/ERROR_PIPE_LISTENING; changing
    // this server handle to PIPE_WAIT makes synchronous shutdown writes capable
    // of blocking behind an idle or stalled peer.
    
    MessageHeader hello{};
    if (!ReadPipeExact(worker->pipe, &hello, sizeof(hello)) ||
        hello.magic != kMagic || hello.version != kVersion ||
        hello.type != vcsml_bridge::Hello || hello.payload_size > 4096) {
        Log("x86 bridge worker sent an invalid handshake.");
        StopBridgeWorker(worker);
        return false;
    }

    std::vector<char> hello_payload(hello.payload_size);
    if (hello.payload_size &&
        !ReadPipeExact(worker->pipe, hello_payload.data(), hello.payload_size)) {
        StopBridgeWorker(worker);
        return false;
    }

    worker->host_thread = CreateThread(nullptr, 0, &BridgeHostThread, worker, 0, nullptr);
    if (!worker->host_thread) {
        StopBridgeWorker(worker);
        return false;
    }

    MessageHeader hello_response{};
    hello_response.magic = kMagic;
    hello_response.version = kVersion;
    hello_response.type = vcsml_bridge::Hello | kResponseBit;
    hello_response.request_id = hello.request_id;
    const auto host_rpc_offer = MakeBridgeRpcOffer();
    hello_response.payload_size = static_cast<std::uint32_t>(sizeof(host_rpc_offer));
    bool hello_response_sent = false;
    {
        ScopedBridgePipeWriteLock write_lock(worker->pipe_write_lock);
        hello_response_sent =
            WritePipeExact(worker->pipe, &hello_response, sizeof(hello_response)) &&
            WritePipeExact(worker->pipe, &host_rpc_offer, sizeof(host_rpc_offer));
    }
    if (!hello_response_sent) {
        Log("failed to complete the x86 bridge handshake: %s", module_path.c_str());
        StopBridgeWorker(worker);
        return false;
    }

    // Bridge module initialization includes bounded RPC and callback probes.
    // The per-call RPC timeout is 30 seconds; five seconds caused the host
    // to tear down a healthy worker before its initialization could report.
    const DWORD ready_wait = WaitForSingleObject(worker->ready_event, 45000);
    if (ready_wait != WAIT_OBJECT_0) {
        Log("x86 bridge worker did not complete module initialization (wait result 0x%08lX): %s",
            static_cast<unsigned long>(ready_wait), module_path.c_str());
        StopBridgeWorker(worker);
        return false;
    }

    if (worker->ready_status != 0) {
        if (worker->ready_status == ERROR_PROC_NOT_FOUND) {
            Log("x86 module exports an incomplete VCSML bridge ABI; provide all three "
                "VCSML_BridgeInitialize/Tick/Shutdown exports or none for legacy "
                "isolated loading: %s", module_path.c_str());
        } else {
            Log("x86 bridge module initialization failed (Win32/status 0x%08lX): %s",
                static_cast<unsigned long>(worker->ready_status), module_path.c_str());
        }
        StopBridgeWorker(worker);
        return false;
    }

    worker->initialized = true;
    g_bridge_workers.push_back(worker);
    if (!RegisterAsiSearchDirectory(identity,
            vcsml_module_path::TranslationDirectory(module_path, true)))
        Log("could not register x86 ASI resource-search directory: %s", module_path.c_str());
    if (has_bridge_abi) {
        Log("started VCSML x86 bridge module: %s", module_path.c_str());
    } else {
        Log("loaded legacy x86 ASI/DLL in isolated mode: DllMain and Mod Loader path translation are active; direct VCS engine calls still require semantic adapters: %s",
            module_path.c_str());
    }
    return true;
}

std::string GetFileName(const std::string& path) {
    const std::size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

BridgeWorker* FindBridgeWorker(const std::string& identity) {
    const auto found = std::find_if(g_bridge_workers.begin(), g_bridge_workers.end(),
        [&identity](const BridgeWorker* worker) {
            return worker && worker->identity == identity;
        });
    return found == g_bridge_workers.end() ? nullptr : *found;
}

bool ShouldRejectDuplicateModuleName(const std::string& module_name) {
    if (module_name.empty()) return false;
    // LINK/2012 std.asi deliberately exempts the Direct3D 9 proxy from its
    // same-filename guard: a modloader copy may coexist with the game's
    // already loaded root d3d9.dll proxy.
    return _stricmp(module_name.c_str(), "d3d9.dll") != 0;
}

bool IsModuleNameAlreadyLoaded(const std::string& module_name) {
    if (!ShouldRejectDuplicateModuleName(module_name)) return false;
    const std::string normalized = LowerAscii(module_name);
    if (GetModuleHandleA(module_name.c_str())) return true;

    for (const LoadedModule& module : g_loaded_modules) {
        if (module.path_context &&
            module.path_context->module_name == normalized)
            return true;
    }
    for (const BridgeWorker* worker : g_bridge_workers) {
        if (worker && LowerAscii(GetFileName(worker->module_path)) == normalized)
            return true;
    }
    return false;
}

bool StopBridgeByIdentity(const std::string& identity) {
    const auto found = std::find_if(g_bridge_workers.begin(), g_bridge_workers.end(),
        [&identity](const BridgeWorker* worker) {
            return worker && worker->identity == identity;
        });
    if (found == g_bridge_workers.end()) return true;

    BridgeWorker* worker = *found;
    if (!StopBridgeWorker(worker)) return false;
    g_bridge_workers.erase(found);
    UnregisterAsiSearchDirectory(identity);
    return true;
}

bool GetModuleFileNameDynamicA(HMODULE module, std::string& module_path) {
    if (!module) return false;
    std::size_t capacity = MAX_PATH;
    constexpr std::size_t kMaximumPathCapacity = 32768;
    while (capacity <= kMaximumPathCapacity) {
        std::vector<char> buffer(capacity, '\0');
        const DWORD length = GetModuleFileNameA(
            module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (!length) return false;
        if (length < buffer.size()) {
            module_path.assign(buffer.data(), length);
            return true;
        }
        if (capacity == kMaximumPathCapacity) break;
        capacity = (std::min)(capacity * 2, kMaximumPathCapacity);
    }
    return false;
}

bool BuildWorkerExecutablePath(
    const std::string& module_path, std::string& worker_path) {
    const std::size_t slash = module_path.find_last_of("\\/");
    if (slash == std::string::npos || slash + 1 >= module_path.size())
        return false;
    worker_path = module_path.substr(0, slash + 1);
    worker_path += "vcs-x86-worker.exe";
    return true;
}

int OnStartup(modloader_plugin_t* data) {

    if (!data || !data->loader || !data->loader->gamepath) return 1;
    g_plugin = data;
    g_game_root = NormalizeRoot(data->loader->gamepath);
    if (g_game_root.empty()) {
        Log("startup failed: the game root path is empty.");
        g_plugin = nullptr;
        return 1;
    }

    HMODULE self = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&OnStartup), &self)) {
        std::string module_path;
        if (GetModuleFileNameDynamicA(self, module_path))
            BuildWorkerExecutablePath(module_path, g_worker_path);
    }

    HMODULE main_module = GetModuleHandleA(nullptr);
    if (!main_module) {
        Log("startup failed: could not resolve the main executable module.");
        g_plugin = nullptr;
        return 1;
    }

    HMODULE loader_module = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&OnStartup), &loader_module) &&
        loader_module == main_module) {
        // Unit-test/static-host builds compile the loader into the executable
        // itself. Patching that image's GetProcAddress IAT would also redirect
        // the loader's own calls and recurse; a separately loaded std.vcsasi
        // DLL can safely patch the game executable.
        Log("main-executable path redirects were not installed because std.vcsasi shares the executable image.");
        return 0;
    }

    const bool target_profile_valid =
        modloader::vcs_x64::ValidateTarget(main_module, g_vcs_target_profile);
    if (!target_profile_valid) {
        Log("VCS target profile validation failed; engine entity adapters are disabled.");
    }

    auto* main_context = new ModulePathContext();
    main_context->module = main_module;
    main_context->main_executable = true;
    main_context->module_name = "gta-vcs.exe";
    main_context->game_root = g_game_root;
    main_context->translation_directory = g_game_root;
    InterlockedExchange(&main_context->loading, 0);
    std::wstring game_root_wide;
    if (!vcsml_module_path::ToWide(g_game_root, game_root_wide) ||
        !vcsml_module_path::FullPathW(game_root_wide, main_context->game_root_wide)) {
        delete main_context;
        Log("startup failed: could not normalize the game root for main-executable path translation.");
        g_plugin = nullptr;
        return 1;
    }
    main_context->patches.reserve(4096);
    SetModulePathContextModule(main_context, main_module);
    RegisterModulePathContext(main_context);
    if (!PatchModulePathImports(main_context, main_module, true)) {
        RestoreModulePathImports(main_context);
        UnregisterModulePathContext(main_context);
        delete main_context;
        Log("startup failed: could not install original std.asi path translators on the main executable.");
        g_plugin = nullptr;
        return 1;
    }
    main_context->imports_patched = true;
    g_main_exe_context = main_context;

    if (target_profile_valid) {
        if (!PinStdVcsasiUntilProcessExit()) {
            Log("could not pin std.vcsasi; VCS entity lifecycle hooks were not installed.");
        } else if (!g_entity_lifecycle_hooks.Install(g_vcs_target_profile)) {
            g_entity_registry.SetCaptureEnabled(false);
            g_entity_registry.ClearPending();
            if (g_entity_lifecycle_hooks.IsInstalled()) {
                Log("VCS entity lifecycle hook rollback was incomplete; std.vcsasi remains pinned and engine entity adapters are disabled.");
            } else {
                Log("VCS entity lifecycle hook installation failed; engine entity adapters are disabled.");
            }
        } else {
            InterlockedExchange(&g_vcs_target_profile_valid, 1);
            Log("verified VCS entity lifecycle hooks installed for 22 profiled entity types; handles are published only after the confirmed game-thread vtable is visible.");
        }
    }

    if (!RegisterLegacyBridgeHostServices(data->loader->_rsvc))
        Log("legacy x86 adapter bridge services could not be registered; legacy adapters retain their original host API only.");
    if (!RegisterCleoModuleNotifications())
        Log("CLEO DLL notifications are unavailable; runtime discovery will retry on Mod Loader updates.");
    InterlockedExchange(&g_cleo_scan_pending, 1);
    Update(data);

    Log("native x64 ASI/DLL handler initialized; main executable path translation installed; "
        "x86 bridge worker %s (VCSML ABI v1 modules only).",
        g_worker_path.empty() ? "unavailable" : "ready");
    return 0;
}

int OnShutdown(modloader_plugin_t*) {

    bool keep_process_resident = g_std_vcsasi_process_pin != nullptr;
    if (!UnregisterCleoModuleNotifications()) {
        keep_process_resident = true;
        if (!PinStdVcsasiUntilProcessExit())
            Log("critical: could not pin std.vcsasi after CLEO notification unregistration failed.");
    }
    CleanupExternalCleoContexts();
    if (g_legacy_host_services_registered) {
        keep_process_resident = true;
        if (!PinStdVcsasiUntilProcessExit())
            Log("critical: could not keep std.vcsasi resident for final legacy adapter host-service cleanup.");
        Log("legacy adapter overlay host services remain registered through final plugin unload callbacks.");
    }
    if (g_remote_hook_manager.HasRetainedStates()) {
        keep_process_resident = true;
        if (!PinStdVcsasiUntilProcessExit())
            Log("critical: could not pin std.vcsasi while retired remote hook thunks remain.");
    }
    if (!StopVcsPluginLoaderThread()) {
        keep_process_resident = true;
        if (!PinStdVcsasiUntilProcessExit())
            Log("critical: could not pin std.vcsasi while the VCSPLUGIN loader thread remains active.");
    }
    for (std::size_t index = g_bridge_workers.size(); index > 0; --index) {
        const std::size_t slot = index - 1;
        BridgeWorker* worker = g_bridge_workers[slot];
        if (!worker) {
            g_bridge_workers.erase(g_bridge_workers.begin() + slot);
            continue;
        }
        const std::string identity = worker->identity;
        if (!StopBridgeWorker(worker)) {
            keep_process_resident = true;
            Log("x86 bridge worker remains tracked because shutdown is incomplete: %s",
                identity.c_str());
            continue;
        }
        g_bridge_workers.erase(g_bridge_workers.begin() + slot);
        UnregisterAsiSearchDirectory(identity);
    }
    if (!g_bridge_workers.empty()) {
        if (!PinStdVcsasiUntilProcessExit())
            Log("critical: could not pin std.vcsasi while an x86 bridge host thread remains active.");
        keep_process_resident = true;
    }
    for (auto it = g_loaded_modules.rbegin(); it != g_loaded_modules.rend(); ++it) {
        if (it->pinned_until_process_exit) {
            keep_process_resident = true;
            Log("leaving VCSPLUGIN module and path redirects resident until process exit.");
            continue;
        }
        if (ReleaseLoadedModule(*it)) {
            UnregisterAsiSearchDirectory(it->identity);
        } else {
            HandleFailedLoadedModuleRelease(*it, keep_process_resident);
        }
    }
    g_loaded_modules.clear();
    AcquireSRWLockExclusive(&g_cleo_scripts_lock);
    g_cleo_scripts.clear();
    ReleaseSRWLockExclusive(&g_cleo_scripts_lock);
    if (g_main_exe_context && !keep_process_resident) {
        RestoreModulePathImports(g_main_exe_context);
        UnregisterModulePathContext(g_main_exe_context);
        delete g_main_exe_context;
        g_main_exe_context = nullptr;
    } else if (g_main_exe_context) {
        Log("leaving main-executable path translators resident with pinned VCSPLUGIN modules.");
    }
    if (!keep_process_resident) {
        AcquireSRWLockExclusive(&g_asi_search_directories_lock);
        g_asi_search_directories.clear();
        ReleaseSRWLockExclusive(&g_asi_search_directories_lock);
        g_game_root.clear();
    } else {
        // Pinned VCSPLUGIN modules and retained bridge workers may still use
        // their path translators until process exit. Keep the game root alive
        // so their file-path callbacks do not lose their resolution base.
        Log("retaining game-root path state while plugin modules or x86 bridge workers remain resident.");
    }
    g_worker_path.clear();
    g_plugin = nullptr;
    return 0;
}

void Update(modloader_plugin_t*) {
    if (g_game_root.empty()) return;
    PruneExternalCleoContexts();
    if (!g_cleo_runtime_context) DiscoverCleoRuntime();
    if (InterlockedCompareExchange(&g_cleo_runtime_available, 0, 0) != 0)
        DiscoverLoadedCleoModules();
    UpdateCleoRuntimeState();
    InterlockedExchange(&g_cleo_scan_pending, 0);
}

int GetBehaviour(modloader_plugin_t*, modloader_file_t* file) {
    std::string key;
    std::string module_path;
    if (!GetRelativeKey(file, key)) return MODLOADER_BEHAVIOUR_NO;
    if (IsCleoScriptExtension(key)) {
        file->behaviour = static_cast<std::uint64_t>(file->hash) |
            kCleoScriptBehaviourMask;
        return MODLOADER_BEHAVIOUR_YES;
    }
    if (!IsModuleExtension(key) || IsReservedLoaderModule(key))
        return MODLOADER_BEHAVIOUR_NO;
    if (IsIncompatibleModule(key, file->size)) {
        Log("incompatible legacy ASI binary skipped by the original std.asi compatibility rule: %s",
            key.c_str());
        return MODLOADER_BEHAVIOUR_NO;
    }

    if (BuildAbsoluteModPath(file, module_path)) {
        WORD machine = 0;
        if (IsAmd64PeImage(module_path, machine)) {
            const std::size_t dot = module_path.find_last_of('.');
            const bool is_dll = dot != std::string::npos &&
                LowerAscii(module_path.substr(dot + 1)) == "dll";
            if (is_dll && !IsD3D9Proxy(key)) {
                if (!HasVcsPluginInitExport(module_path))
                    return MODLOADER_BEHAVIOUR_NO;
                RecordVcsPluginCandidate(module_path);
            }
        } else if (machine == IMAGE_FILE_MACHINE_I386) {
            if (!IsX86PeImage(module_path, machine)) {
                Log("malformed x86 PE module skipped: %s", key.c_str());
                return MODLOADER_BEHAVIOUR_NO;
            }
            if (IsCleoModule(key)) {
                Log("x86 CLEO PE module skipped: a compatible x86 CLEO runtime is not available: %s",
                    key.c_str());
                return MODLOADER_BEHAVIOUR_NO;
            }
        } else {
            Log("invalid or unsupported PE module skipped: %s", key.c_str());
            return MODLOADER_BEHAVIOUR_NO;
        }
    } else if (LowerAscii(key.substr(key.find_last_of('.') + 1)) == "dll") {
        // DLLs are opt-in by export and cannot be accepted without inspecting
        // their PE architecture and VCSPLUGIN/bridge entry points.
        return MODLOADER_BEHAVIOUR_NO;
    }

    // Match LINK/2012 std.asi semantics: modules with the same filename
    // share one behaviour and participate in the original priority override.
    file->behaviour = static_cast<std::uint64_t>(file->hash) | kModuleBehaviourMask;
    return MODLOADER_BEHAVIOUR_YES;
}

struct VcsPluginLoadRequest {
    ModulePathContext* path_context = nullptr;
    const std::string* module_path = nullptr;
    HMODULE module = nullptr;
    DWORD load_error = ERROR_SUCCESS;
    bool initialization_completed = false;
};

HANDLE g_vcs_plugin_loader_thread = nullptr;
HANDLE g_vcs_plugin_loader_request_event = nullptr;
HANDLE g_vcs_plugin_loader_complete_event = nullptr;
HANDLE g_vcs_plugin_loader_stop_event = nullptr;
VcsPluginLoadRequest g_vcs_plugin_load_request{};
SRWLOCK g_vcs_plugin_loader_lock = SRWLOCK_INIT;

// The upstream VCS loader initializes every plugin sequentially on one
// dedicated loader thread. Keep that thread alive across Mod Loader file
// callbacks so TLS and thread-local initialization state are consistent
// between API v2/v3 modules, including plugins discovered by later rescans.
DWORD WINAPI VcsPluginModuleLoaderThread(LPVOID) {
    HANDLE events[] = {
        g_vcs_plugin_loader_stop_event,
        g_vcs_plugin_loader_request_event
    };
    for (;;) {
        const DWORD wait = WaitForMultipleObjects(
            static_cast<DWORD>(sizeof(events) / sizeof(events[0])),
            events, FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0) return 0;
        if (wait != WAIT_OBJECT_0 + 1) return GetLastError();

        VcsPluginLoadRequest& request = g_vcs_plugin_load_request;
        request.module = nullptr;
        request.load_error = ERROR_SUCCESS;
        request.initialization_completed = false;
        if (!request.path_context || !request.module_path ||
            request.module_path->empty()) {
            request.load_error = ERROR_INVALID_PARAMETER;
            SetEvent(g_vcs_plugin_loader_complete_event);
            continue;
        }

        {
            ScopedDllNotification notification(request.path_context);
            SetLastError(ERROR_SUCCESS);
            // Match gtavcs20-plugin-loader: use the default DLL search order
            // and keep the game's current directory unchanged.
            request.module = LoadLibraryExA(
                vcsml_module_path::ExtendedLengthPathA(
                    *request.module_path).c_str(),
                nullptr, 0);
            if (!request.module)
                request.load_error = GetLastError();
        }

        if (request.module) {
            if (!request.path_context->module)
                SetModulePathContextModule(request.path_context, request.module);
            PatchCapturedDependencyImports(request.path_context);
            request.path_context->imports_patched = PatchModulePathImports(
                request.path_context, request.module, true);
            if (!request.path_context->imports_patched)
                Log("VCSPLUGIN module loaded without complete Win32 path redirects: %s",
                    request.module_path->c_str());

            InitializeVcsPlugin(request.module, request.path_context,
                *request.module_path, request.initialization_completed);
        }

        SetEvent(g_vcs_plugin_loader_complete_event);
    }
}

bool EnsureVcsPluginLoaderThread() {
    if (g_vcs_plugin_loader_thread) {
        const DWORD state = WaitForSingleObject(g_vcs_plugin_loader_thread, 0);
        if (state == WAIT_TIMEOUT) return true;
        if (state != WAIT_OBJECT_0) return false;

        CloseHandle(g_vcs_plugin_loader_thread);
        g_vcs_plugin_loader_thread = nullptr;
        if (g_vcs_plugin_loader_request_event)
            CloseHandle(g_vcs_plugin_loader_request_event);
        if (g_vcs_plugin_loader_complete_event)
            CloseHandle(g_vcs_plugin_loader_complete_event);
        if (g_vcs_plugin_loader_stop_event)
            CloseHandle(g_vcs_plugin_loader_stop_event);
        g_vcs_plugin_loader_request_event = nullptr;
        g_vcs_plugin_loader_complete_event = nullptr;
        g_vcs_plugin_loader_stop_event = nullptr;
    }

    g_vcs_plugin_loader_request_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    g_vcs_plugin_loader_complete_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    g_vcs_plugin_loader_stop_event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!g_vcs_plugin_loader_request_event ||
        !g_vcs_plugin_loader_complete_event ||
        !g_vcs_plugin_loader_stop_event) {
        if (g_vcs_plugin_loader_request_event)
            CloseHandle(g_vcs_plugin_loader_request_event);
        if (g_vcs_plugin_loader_complete_event)
            CloseHandle(g_vcs_plugin_loader_complete_event);
        if (g_vcs_plugin_loader_stop_event)
            CloseHandle(g_vcs_plugin_loader_stop_event);
        g_vcs_plugin_loader_request_event = nullptr;
        g_vcs_plugin_loader_complete_event = nullptr;
        g_vcs_plugin_loader_stop_event = nullptr;
        return false;
    }

    g_vcs_plugin_loader_thread = CreateThread(
        nullptr, 0, &VcsPluginModuleLoaderThread, nullptr, 0, nullptr);
    if (!g_vcs_plugin_loader_thread) {
        if (g_vcs_plugin_loader_request_event)
            CloseHandle(g_vcs_plugin_loader_request_event);
        if (g_vcs_plugin_loader_complete_event)
            CloseHandle(g_vcs_plugin_loader_complete_event);
        if (g_vcs_plugin_loader_stop_event)
            CloseHandle(g_vcs_plugin_loader_stop_event);
        g_vcs_plugin_loader_request_event = nullptr;
        g_vcs_plugin_loader_complete_event = nullptr;
        g_vcs_plugin_loader_stop_event = nullptr;
        return false;
    }
    return true;
}

bool LoadVcsPluginModuleOnWorker(
    ModulePathContext* path_context, const std::string& module_path,
    HMODULE& module, bool& initialization_completed, DWORD& load_error) {
    ScopedSrwExclusiveLock loader_lock(g_vcs_plugin_loader_lock);
    if (!path_context || module_path.empty() || !EnsureVcsPluginLoaderThread()) {
        load_error = GetLastError();
        if (load_error == ERROR_SUCCESS) load_error = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    g_vcs_plugin_load_request = {};
    g_vcs_plugin_load_request.path_context = path_context;
    g_vcs_plugin_load_request.module_path = &module_path;
    if (!ResetEvent(g_vcs_plugin_loader_complete_event) ||
        !SetEvent(g_vcs_plugin_loader_request_event)) {
        load_error = GetLastError();
        return false;
    }

    HANDLE waits[] = {
        g_vcs_plugin_loader_complete_event,
        g_vcs_plugin_loader_thread
    };
    const DWORD wait_result = WaitForMultipleObjects(
        static_cast<DWORD>(sizeof(waits) / sizeof(waits[0])),
        waits, FALSE, INFINITE);
    if (wait_result != WAIT_OBJECT_0) {
        load_error = wait_result == WAIT_OBJECT_0 + 1
            ? ERROR_PROCESS_ABORTED : GetLastError();
        return false;
    }

    module = g_vcs_plugin_load_request.module;
    initialization_completed =
        g_vcs_plugin_load_request.initialization_completed;
    load_error = g_vcs_plugin_load_request.load_error;
    return module != nullptr;
}

bool StopVcsPluginLoaderThread() {
    ScopedSrwExclusiveLock loader_lock(g_vcs_plugin_loader_lock);
    if (!g_vcs_plugin_loader_thread) return true;
    if (!SetEvent(g_vcs_plugin_loader_stop_event)) {
        Log("could not signal the VCSPLUGIN loader thread to stop.");
        return false;
    }

    const DWORD wait_result = WaitForSingleObject(
        g_vcs_plugin_loader_thread, 5000);
    if (wait_result != WAIT_OBJECT_0) {
        Log("VCSPLUGIN loader thread did not stop (wait=0x%08lX); retaining its state.",
            static_cast<unsigned long>(wait_result));
        return false;
    }

    CloseHandle(g_vcs_plugin_loader_thread);
    CloseHandle(g_vcs_plugin_loader_request_event);
    CloseHandle(g_vcs_plugin_loader_complete_event);
    CloseHandle(g_vcs_plugin_loader_stop_event);
    g_vcs_plugin_loader_thread = nullptr;
    g_vcs_plugin_loader_request_event = nullptr;
    g_vcs_plugin_loader_complete_event = nullptr;
    g_vcs_plugin_loader_stop_event = nullptr;
    g_vcs_plugin_load_request = {};
    return true;
}

int InstallFile(modloader_plugin_t*, const modloader_file_t* file) {
    std::string key;
    if (!GetRelativeKey(file, key)) return 1;
    if (file && (file->behaviour & kCleoScriptBehaviourMask) != 0) {
        CleoScriptInfo script;
        if (!BuildCleoScriptInfo(file, key, script) || !RegisterCleoScript(script)) {
            Log("failed to register CLEO script search/path entry: %s", key.c_str());
            return 1;
        }
        Log("registered CLEO script candidate: %s%s",
            script.relative_game_path.c_str(),
            script.is_mission ? " (mission/resource only)" : "");
        return 0;
    }
    std::string full_path;
    if (!IsModuleExtension(key) || IsReservedLoaderModule(key) ||
        !BuildAbsoluteModPath(file, full_path)) {
        return 1;
    }

    const std::string identity = MakeIdentity(file, key);
    if (BridgeWorker* existing_bridge = FindBridgeWorker(identity))
        return existing_bridge->initialized ? 0 : 1;
    const auto already_loaded = std::find_if(
        g_loaded_modules.begin(), g_loaded_modules.end(),
        [&identity](const LoadedModule& entry) { return entry.identity == identity; });
    if (already_loaded != g_loaded_modules.end())
        return already_loaded->initialization_completed ? 0 : 1;

    const std::string module_name = GetFileName(full_path);
    if (IsModuleNameAlreadyLoaded(module_name)) {
        Log("skipping duplicate module filename: %s", module_name.c_str());
        return 1;
    }

    WORD machine = 0;
    const bool native_x64 = IsAmd64PeImage(full_path, machine);
    if (!native_x64) {
        if (machine == IMAGE_FILE_MACHINE_I386) {
            if (!IsX86PeImage(full_path, machine)) {
                Log("skipping malformed or non-PE32 x86 module: %s", full_path.c_str());
                return 1;
            }
            if (IsCleoModule(key)) {
                Log("skipping x86 CLEO PE module: a compatible x86 CLEO runtime is not available: %s",
                    full_path.c_str());
                return 1;
            }
            if (!StartX86Bridge(identity, full_path)) {
                Log("x86 module could not be started through the bridge: %s", full_path.c_str());
                return 1;
            }
            return 0;
        }
        Log("skipping invalid or unsupported PE module: %s", full_path.c_str());
        return 1;
    }

    const bool is_vcs_plugin_api = !IsD3D9Proxy(key) &&
        LowerAscii(full_path.substr(full_path.find_last_of('.') + 1)) == "dll" &&
        HasVcsPluginInitExport(full_path);
    if (LowerAscii(full_path.substr(full_path.find_last_of('.') + 1)) == "dll" &&
        !IsD3D9Proxy(key) && !is_vcs_plugin_api) {
        Log("skipping ordinary dependency DLL without VCSPLUGIN_Init export: %s",
            full_path.c_str());
        return 1;
    }
    if (is_vcs_plugin_api && !PinStdVcsasiUntilProcessExit()) {
        Log("could not pin std.vcsasi before loading a VCSPLUGIN module: %s",
            full_path.c_str());
        return 1;
    }

    const std::string module_directory = GetParentDirectory(full_path);
    auto* path_context = new ModulePathContext();
    path_context->game_root = g_game_root;
    std::wstring game_root_wide;
    if (!vcsml_module_path::ToWide(g_game_root, game_root_wide) ||
        !vcsml_module_path::FullPathW(game_root_wide, path_context->game_root_wide)) {
        delete path_context;
        Log("could not normalize the game root for dependency import tracking.");
        return 1;
    }
    path_context->module_name = LowerAscii(module_name);
    path_context->cleo_module = IsCleoModule(key);
    path_context->translation_directory =
        vcsml_module_path::TranslationDirectory(full_path, !IsCleoModule(key));
    if (path_context->translation_directory.empty())
        path_context->translation_directory = module_directory;
    std::wstring expected_path;
    if (!vcsml_module_path::ToWide(full_path, expected_path) ||
        !vcsml_module_path::FullPathW(expected_path, path_context->full_path_wide)) {
        delete path_context;
        Log("could not normalize the native module path for import notification: %s",
            full_path.c_str());
        return 1;
    }
    path_context->patches.reserve(4096);
    RegisterModulePathContext(path_context);

    HMODULE module = nullptr;
    bool working_directory_ready = true;
    bool initialization_completed = !is_vcs_plugin_api;
    DWORD load_error = ERROR_SUCCESS;

    if (is_vcs_plugin_api) {
        // The upstream VCS plugin loader performs LoadLibraryA and
        // VCSPLUGIN_Init on its own worker thread, without changing the
        // process current directory or altering the default DLL search path.
        if (!LoadVcsPluginModuleOnWorker(path_context, full_path,
                module, initialization_completed, load_error)) {
            InterlockedExchange(&path_context->loading, 0);
            RestoreModulePathImports(path_context);
            UnregisterModulePathContext(path_context);
            delete path_context;
            Log("failed to load VCSPLUGIN module on worker thread %s (Win32 error 0x%08lX).",
                full_path.c_str(), static_cast<unsigned long>(load_error));
            return 1;
        }
    } else {
        {
            ScopedDllNotification notification(path_context);
            ScopedCurrentDirectory current_directory(module_directory);
            working_directory_ready = current_directory.IsActive();
            if (working_directory_ready) {
                SetLastError(ERROR_SUCCESS);
                module = LoadLibraryExA(
                    vcsml_module_path::ExtendedLengthPathA(full_path).c_str(),
                    nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            }
        }
        if (module) {
            if (!path_context->module) SetModulePathContextModule(path_context, module);
            PatchCapturedDependencyImports(path_context);
            // Reapply after LoadLibrary in case this Windows build performs
            // import resolution after the LdrRegisterDllNotification callback.
            path_context->imports_patched = PatchModulePathImports(path_context, module, true);
            if (!path_context->imports_patched)
                Log("native module loaded without complete Win32 path redirects: %s",
                    full_path.c_str());
        }
    }
    InterlockedExchange(&path_context->loading, 0);

    if (!working_directory_ready) {
        RestoreModulePathImports(path_context);
        UnregisterModulePathContext(path_context);
        delete path_context;
        Log("failed to set the module working directory: %s", module_directory.c_str());
        return 1;
    }
    if (!module) {
        if (load_error == ERROR_SUCCESS) load_error = GetLastError();
        RestoreModulePathImports(path_context);
        UnregisterModulePathContext(path_context);
        delete path_context;
        Log("failed to load native x64 module %s (Win32 error 0x%08lX).",
            full_path.c_str(), static_cast<unsigned long>(load_error));
        return 1;
    }

    const bool pin_until_process_exit = is_vcs_plugin_api;

    g_loaded_modules.push_back(LoadedModule{
        identity, module, path_context,
        pin_until_process_exit, initialization_completed});
    if (!RegisterAsiSearchDirectory(identity, path_context->translation_directory))
        Log("could not register native ASI resource-search directory: %s", full_path.c_str());
    if (is_vcs_plugin_api) {
        if (!initialization_completed) {
            Log("retained VCSPLUGIN module until process exit (API initialization failed): %s",
                full_path.c_str());
        } else if (path_context->vcs_plugin_context.api_version == VCSPLUGIN_API_V2) {
            Log("retained VCSPLUGIN module until process exit (API v2 initializer returned normally; plugin acceptance is not reported): %s",
                full_path.c_str());
        } else {
            Log("retained VCSPLUGIN module until process exit (API v3 initializer returned nonzero): %s",
                full_path.c_str());
        }
        return initialization_completed ? 0 : 1;
    }
    Log("loaded native x64 module with module-local path redirects: %s",
        full_path.c_str());
    return 0;
}

int UninstallFile(modloader_plugin_t*, const modloader_file_t* file);

int ReinstallFile(modloader_plugin_t* data, const modloader_file_t* file) {
    const int unload_result = UninstallFile(data, file);
    if (unload_result != 0) return unload_result;
    return InstallFile(data, file);
}

int UninstallFile(modloader_plugin_t*, const modloader_file_t* file) {
    std::string key;
    if (!GetRelativeKey(file, key)) return 1;
    if (IsCleoScriptExtension(key) ||
        (file && (file->behaviour & kCleoScriptBehaviourMask) != 0)) {
        const std::string script_identity = MakeIdentity(file, key);
        UnregisterCleoScript(script_identity);
        Log("unregistered CLEO script candidate: %s", key.c_str());
        return 0;
    }

    const std::string identity = MakeIdentity(file, key);
    if (!StopBridgeByIdentity(identity)) {
        Log("x86 bridge module remains active because its worker did not stop: %s",
            key.c_str());
        return 1;
    }
    const auto found = std::find_if(
        g_loaded_modules.begin(), g_loaded_modules.end(),
        [&identity](const LoadedModule& entry) { return entry.identity == identity; });
    if (found == g_loaded_modules.end()) return 0;
    if (found->pinned_until_process_exit) {
        Log("VCSPLUGIN module remains resident until game exit; API has no safe shutdown callback: %s",
            key.c_str());
        return found->initialization_completed ? 0 : 1;
    }

    if (!ReleaseLoadedModule(*found)) {
        Log("module unload was deferred because Windows rejected FreeLibrary: %s",
            key.c_str());
        return 1;
    }
    g_loaded_modules.erase(found);
    UnregisterAsiSearchDirectory(identity);

    Log("unloaded mod module: %s", key.c_str());
    return 0;
}

const char* GetVersion(modloader_plugin_t*) {
    return "0.3";
}

const char* GetAuthor(modloader_plugin_t*) {
    return "VCS-ModLoader project";
}

BOOL WINAPI AttachOverlayWindow(HWND window) {
    if (!window || !IsWindow(window)) return FALSE;
    if (g_overlay_window_subclass.IsAttached())
        return g_overlay_window_subclass.Window() == window ? TRUE : FALSE;

    // The subclass callback executes from this module on the game's window
    // thread. Keep the module resident until process exit once the callback
    // is installed; unloading it while the HWND still references the callback
    // would leave a dangling function pointer in the subclass chain.
    if (!PinStdVcsasiUntilProcessExit()) {
        Log("could not pin std.vcsasi before attaching the overlay window subclass.");
        return FALSE;
    }

    if (!g_engine_dispatcher.SetWindow(window)) {
        Log("could not register the game window thread for engine dispatch (HWND=%p).",
            static_cast<void*>(window));
        return FALSE;
    }
    if (!g_overlay_window_subclass.Attach(window)) {
        g_engine_dispatcher.ClearWindow(window);
        Log("could not attach or schedule the overlay window subclass (HWND=%p).",
            static_cast<void*>(window));
        return FALSE;
    }
    if (g_overlay_window_subclass.IsAttached()) {
        Log("overlay window subclass attached (HWND=%p).",
            static_cast<void*>(window));
    } else {
        Log("overlay window subclass attachment scheduled on the window thread (HWND=%p).",
            static_cast<void*>(window));
    }
    return TRUE;
}

void LogEngineDispatchThreadMismatch() {
    Log("engine dispatch disabled: D3D9 Present thread %lu differs from game window thread %lu; no engine-facing bridge calls will run until a common owner thread is verified.",
        static_cast<unsigned long>(GetCurrentThreadId()),
        static_cast<unsigned long>(g_engine_dispatcher.WindowThreadId()));
}

} // namespace

extern "C" __declspec(dllexport)
void WINAPI VCSML_OverlayRender(IDirect3DDevice9* device) {
    const bool engine_thread_confirmed =
        g_engine_dispatcher.ConfirmRenderThread(GetCurrentThreadId());
    if (engine_thread_confirmed &&
        InterlockedCompareExchange(&g_vcs_target_profile_valid, 0, 0) != 0) {
        g_entity_registry.SetCaptureEnabled(true);
        g_entity_registry.FinalizePending(
            g_vcs_target_profile, GetCurrentThreadId());
    } else if (g_engine_dispatcher.WindowThreadId() != 0) {
        g_entity_registry.SetCaptureEnabled(false);
        g_entity_registry.ClearPending();
    }
    if (!engine_thread_confirmed &&
        g_engine_dispatcher.MarkThreadMismatchLogged()) {
        LogEngineDispatchThreadMismatch();
    }
    g_engine_dispatcher.Pump();
    g_overlay_renderer.Render(device, g_overlay_registry,
        g_overlay_draw_list_store, g_overlay_texture_store);
}

extern "C" __declspec(dllexport)
BOOL WINAPI VCSML_OverlayAttachWindow(HWND window) {
    return AttachOverlayWindow(window);
}

extern "C" __declspec(dllexport)
void GetLoaderVersion(std::uint8_t* major, std::uint8_t* minor, std::uint8_t* revision) {
    if (major) *major = MODLOADER_VERSION_MAJOR;
    if (minor) *minor = MODLOADER_VERSION_MINOR;
    if (revision) *revision = MODLOADER_VERSION_REVISION;
}

extern "C" __declspec(dllexport)
void GetPluginData(modloader_plugin_t* data) {
    if (!data) return;
    data->priority = 100;
    data->GetAuthor = &GetAuthor;
    data->GetVersion = &GetVersion;
    data->OnStartup = &OnStartup;
    data->OnShutdown = &OnShutdown;
    data->GetBehaviour = &GetBehaviour;
    data->InstallFile = &InstallFile;
    data->ReinstallFile = &ReinstallFile;
    data->UninstallFile = &UninstallFile;
    data->Update = &Update;
    data->extable = g_module_extensions;
    data->extable_len = sizeof(g_module_extensions) / sizeof(g_module_extensions[0]);
}
