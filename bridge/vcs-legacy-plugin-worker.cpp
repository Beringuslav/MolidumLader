#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <shellapi.h>
#include <modloader/modloader.h>
#include <modloader/vcs_bridge/legacy_plugin_protocol.hpp>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <utility>

using namespace modloader::vcs_legacy_plugin;

namespace {
HANDLE g_pipe = INVALID_HANDLE_VALUE;
HANDLE g_log_file = INVALID_HANDLE_VALUE;
bool g_log_enabled = false;
HMODULE g_module = nullptr;
modloader_t g_loader{};
modloader_plugin_t g_plugin{};
std::map<std::string, modloader_shdata_t> g_shared_data;

using GetLoaderVersionFn = modloader_fGetLoaderVersion;
using GetPluginDataFn = modloader_fGetPluginData;

bool ReadExact(void* data, DWORD size) {
    auto* out = static_cast<unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!ReadFile(g_pipe, out + total, size - total, &read, nullptr) || read == 0)
            return false;
        total += read;
    }
    return true;
}
bool WriteExact(const void* data, DWORD size) {
    const auto* in = static_cast<const unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD written = 0;
        if (!WriteFile(g_pipe, in + total, size - total, &written, nullptr) || written == 0)
            return false;
        total += written;
    }
    return true;
}
void AppendWorkerLogLine(const char* message) {
    if (!g_log_enabled || g_log_file == INVALID_HANDLE_VALUE || !message) return;

    // Lock one shared byte so multiple x86 plugin workers append whole lines
    // without interleaving. LockFileEx requires GENERIC_READ or GENERIC_WRITE.
    OVERLAPPED lock{};
    if (!LockFileEx(g_log_file, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &lock))
        return;

    LARGE_INTEGER end{};
    bool okay = SetFilePointerEx(g_log_file, end, nullptr, FILE_END) != FALSE;
    auto write_all = [&](const char* data, DWORD size) {
        DWORD total = 0;
        while (okay && total < size) {
            DWORD written = 0;
            if (!WriteFile(g_log_file, data + total, size - total, &written, nullptr) ||
                written == 0) {
                okay = false;
                break;
            }
            total += written;
        }
    };
    write_all(message, static_cast<DWORD>(std::strlen(message)));
    static const char newline[] = "\r\n";
    write_all(newline, sizeof(newline) - 1);
    UnlockFileEx(g_log_file, 0, 1, 0, &lock);
}
void WorkerVLog(const char* format, va_list args) {
    char buffer[2048]{};
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format ? format : "(null)", args);
    OutputDebugStringA("[MolidumLader legacy x86 plugin] ");
    OutputDebugStringA(buffer);
    OutputDebugStringA("\n");
    AppendWorkerLogLine(buffer);
}
void WorkerLog(const char* format, ...) {
    va_list args;
    va_start(args, format);
    WorkerVLog(format, args);
    va_end(args);
}
void WorkerError(const char* format, ...) {
    char buffer[2048]{};
    va_list args;
    va_start(args, format);
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format ? format : "(null)", args);
    va_end(args);
    OutputDebugStringA("[MolidumLader legacy x86 plugin error] ");
    OutputDebugStringA(buffer);
    OutputDebugStringA("\n");
    MessageBoxA(nullptr, buffer, "Mod Loader", MB_ICONERROR | MB_OK);
}
modloader_shdata_t* WorkerCreateSharedData(const char* name) {
    if (!name || !*name) return nullptr;
    auto result = g_shared_data.emplace(name, modloader_shdata_t{});
    return result.second ? &result.first->second : nullptr;
}
void WorkerDeleteSharedData(modloader_shdata_t* data) {
    if (!data) return;
    for (auto it = g_shared_data.begin(); it != g_shared_data.end(); ++it) {
        if (&it->second == data) {
            g_shared_data.erase(it);
            return;
        }
    }
}
modloader_shdata_t* WorkerFindSharedData(const char* name) {
    if (!name) return nullptr;
    auto it = g_shared_data.find(name);
    return it == g_shared_data.end() ? nullptr : &it->second;
}
std::string WideToAnsi(const wchar_t* value) {
    if (!value) return {};
    const int count = WideCharToMultiByte(CP_ACP, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (count <= 1) return {};
    std::string result(static_cast<size_t>(count), '\0');
    if (!WideCharToMultiByte(CP_ACP, 0, value, -1, &result[0], count, nullptr, nullptr))
        return {};
    result.resize(static_cast<size_t>(count - 1));
    return result;
}
bool SendResponse(const MessageHeader& request, const void* payload, uint32_t size) {
    MessageHeader response{};
    response.magic = kMagic;
    response.major = kMajorVersion;
    response.minor = kMinorVersion;
    response.kind = MessageResponse;
    response.header_size = sizeof(response);
    response.payload_size = size;
    response.request_id = request.request_id;
    return WriteExact(&response, sizeof(response)) && (!size || WriteExact(payload, size));
}
std::string CopyPluginString(const char* value, uint32_t maximum) {
    if (!value) return {};
    size_t length = 0;
    while (length < maximum && value[length]) ++length;
    if (length == maximum) return {};
    return std::string(value, length);
}
bool BuildPluginInfo(std::vector<unsigned char>& output) {
    const std::string name = CopyPluginString(g_plugin.name, kMaxTextBytes);
    const std::string author = g_plugin.GetAuthor
        ? CopyPluginString(g_plugin.GetAuthor(&g_plugin), kMaxTextBytes) : std::string();
    const std::string version = g_plugin.GetVersion
        ? CopyPluginString(g_plugin.GetVersion(&g_plugin), kMaxTextBytes) : std::string();

    PluginInfoPrefix info{};
    info.major = g_plugin.major;
    info.minor = g_plugin.minor;
    info.revision = g_plugin.revision;
    info.priority = g_plugin.priority;
    if (g_plugin.GetAuthor) info.callback_flags |= CallbackGetAuthor;
    if (g_plugin.GetVersion) info.callback_flags |= CallbackGetVersion;
    if (g_plugin.OnStartup) info.callback_flags |= CallbackStartup;
    if (g_plugin.OnShutdown) info.callback_flags |= CallbackShutdown;
    if (g_plugin.GetBehaviour) info.callback_flags |= CallbackGetBehaviour;
    if (g_plugin.InstallFile) info.callback_flags |= CallbackInstallFile;
    if (g_plugin.ReinstallFile) info.callback_flags |= CallbackReinstallFile;
    if (g_plugin.UninstallFile) info.callback_flags |= CallbackUninstallFile;
    if (g_plugin.Update) info.callback_flags |= CallbackUpdate;
    info.name_size = static_cast<uint32_t>(name.size());
    info.author_size = static_cast<uint32_t>(author.size());
    info.version_size = static_cast<uint32_t>(version.size());

    std::vector<std::string> extensions;
    uint32_t extension_bytes = 0;
    if (g_plugin.extable_len > kMaxExtensionCount ||
        (g_plugin.extable_len != 0 && !g_plugin.extable)) return false;
    if (g_plugin.extable) {
        for (size_t i = 0; i < g_plugin.extable_len; ++i) {
            if (!g_plugin.extable[i] || extensions.size() >= kMaxExtensionCount)
                return false;
            std::string extension = CopyPluginString(g_plugin.extable[i], 128);
            if (extension.empty() || extension.size() + 1 > kMaxExtensionBytes - extension_bytes)
                return false;
            extension_bytes += static_cast<uint32_t>(extension.size() + 1);
            extensions.push_back(std::move(extension));
        }
    }
    info.extension_count = static_cast<uint32_t>(extensions.size());
    info.extension_bytes = extension_bytes;
    const size_t total = sizeof(info) + name.size() + author.size() +
        version.size() + extension_bytes;
    if (total > kMaxPayloadBytes) return false;
    output.resize(total);
    size_t offset = 0;
    std::memcpy(output.data() + offset, &info, sizeof(info)); offset += sizeof(info);
    auto append = [&](const std::string& value) {
        if (!value.empty()) std::memcpy(output.data() + offset, value.data(), value.size());
        offset += value.size();
    };
    append(name); append(author); append(version);
    for (const auto& extension : extensions) {
        std::memcpy(output.data() + offset, extension.c_str(), extension.size() + 1);
        offset += extension.size() + 1;
    }
    return true;
}
bool BuildFile(const RequestPayload& request, const unsigned char* payload,
               modloader_file_t& file, modloader_mod_t& parent, std::string& path) {
    if (request.file_record_size != sizeof(FileRecord) || !payload) return false;
    FileRecord record{};
    std::memcpy(&record, payload, sizeof(record));
    const unsigned char* path_bytes = payload + sizeof(record);
    if (!ValidateFileRecord(record, request.trailing_data_size) ||
        record.path_size > 255 || record.mod_relative_offset > 255 ||
        record.filename_offset > 255 || record.extension_offset > 255 ||
        std::memchr(path_bytes, 0, record.path_size) != nullptr)
        return false;
    path.assign(reinterpret_cast<const char*>(path_bytes), record.path_size);
    parent.id = record.mod_id;
    parent.priority = record.mod_priority;
    parent._pad1 = 0;
    file = {};
    file.flags = record.flags;
    file.buffer = path.c_str();
    file.pos_eos = static_cast<uint8_t>(record.path_size);
    file.pos_filedir = static_cast<uint8_t>(record.mod_relative_offset);
    file.pos_filename = static_cast<uint8_t>(record.filename_offset);
    file.pos_filext = static_cast<uint8_t>(record.extension_offset);
    file.hash = record.hash;
    file._rsv1 = 0;
    file.parent = &parent;
    file.size = record.file_size;
    file.time = record.file_time;
    file.behaviour = record.behaviour;
    return true;
}
CallbackResult Execute(const RequestPayload& request, const unsigned char* trailing) {
    CallbackResult result{};
    result.status = StatusSuccess;
    if (request.operation == OperationGetPluginInfo ||
        request.operation == OperationStartup ||
        request.operation == OperationShutdown ||
        request.operation == OperationUpdate) {
        if (request.operation == OperationGetPluginInfo) {
            result.status = StatusInvalidMessage;
        } else if (request.operation == OperationStartup) {
            result.callback_result = g_plugin.OnStartup ? g_plugin.OnStartup(&g_plugin) : 0;
            if (result.callback_result == 0) g_plugin.has_started = 1;
        } else if (request.operation == OperationShutdown) {
            result.callback_result = (g_plugin.has_started && g_plugin.OnShutdown)
                ? g_plugin.OnShutdown(&g_plugin) : 0;
            g_plugin.has_started = 0;
        } else if (g_plugin.Update) {
            g_plugin.Update(&g_plugin);
        }
        return result;
    }

    modloader_file_t file{};
    modloader_mod_t parent{};
    std::string path;
    if (!BuildFile(request, trailing, file, parent, path)) {
        result.status = StatusInvalidMessage;
        return result;
    }
    switch (request.operation) {
        case OperationGetBehaviour:
            result.callback_result = g_plugin.GetBehaviour
                ? g_plugin.GetBehaviour(&g_plugin, &file) : MODLOADER_BEHAVIOUR_NO;
            result.behaviour = file.behaviour;
            break;
        case OperationInstallFile:
            result.callback_result = g_plugin.InstallFile
                ? g_plugin.InstallFile(&g_plugin, &file) : 1;
            break;
        case OperationReinstallFile:
            result.callback_result = g_plugin.ReinstallFile
                ? g_plugin.ReinstallFile(&g_plugin, &file) : 1;
            break;
        case OperationUninstallFile:
            result.callback_result = g_plugin.UninstallFile
                ? g_plugin.UninstallFile(&g_plugin, &file) : 1;
            break;
        default:
            result.status = StatusInvalidMessage;
            break;
    }
    return result;
}
int Run(const std::string& pipe_name, const std::string& module_path,
        const std::string& game_root, const std::string& plugin_directory,
        const std::string& common_app_data, const std::string& local_app_data,
        const std::string& log_file, bool log_enabled) {
    if (pipe_name.empty() || module_path.empty() || game_root.empty() ||
        plugin_directory.empty()) return 2;
    if (!SetCurrentDirectoryA(plugin_directory.c_str())) return 3;
    for (int attempt = 0; attempt < 200; ++attempt) {
        g_pipe = CreateFileA(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY) Sleep(25);
        else WaitNamedPipeA(pipe_name.c_str(), 100);
    }
    if (g_pipe == INVALID_HANDLE_VALUE) return 4;

    g_module = LoadLibraryExA(module_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_module) return 5;
    auto get_version = reinterpret_cast<GetLoaderVersionFn>(
        GetProcAddress(g_module, "GetLoaderVersion"));
    auto get_data = reinterpret_cast<GetPluginDataFn>(
        GetProcAddress(g_module, "GetPluginData"));
    if (!get_version || !get_data) return 6;

    uint8_t major = 0, minor = 0, revision = 0;
    get_version(&major, &minor, &revision);
    if (minor < 2 || major > MODLOADER_VERSION_MAJOR ||
        (major == MODLOADER_VERSION_MAJOR && minor > MODLOADER_VERSION_MINOR))
        return 7;

    g_log_enabled = log_enabled && !log_file.empty();
    if (g_log_enabled) {
        g_log_file = CreateFileA(log_file.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_log_file == INVALID_HANDLE_VALUE) {
            OutputDebugStringA("[MolidumLader legacy x86 plugin] Could not open Mod Loader log file.\n");
            g_log_enabled = false;
        }
    }

    g_loader.gamepath = game_root.c_str();
    g_loader.commonappdata = common_app_data.c_str();
    g_loader.localappdata = local_app_data.c_str();
    g_loader.Log = &WorkerLog;
    g_loader.vLog = &WorkerVLog;
    g_loader.Error = &WorkerError;
    g_loader.CreateSharedData = &WorkerCreateSharedData;
    g_loader.DeleteSharedData = &WorkerDeleteSharedData;
    g_loader.FindSharedData = &WorkerFindSharedData;
    g_plugin = {};
    g_plugin.major = major;
    g_plugin.minor = minor;
    g_plugin.revision = revision;
    g_plugin.pModule = g_module;
    g_plugin.loader = &g_loader;
    g_plugin.priority = 50;
    get_data(&g_plugin);

    for (;;) {
        MessageHeader header{};
        if (!ReadExact(&header, sizeof(header))) break;
        if (!ValidateHeader(header) || header.kind != MessageRequest ||
            header.payload_size < sizeof(RequestPayload)) break;
        std::vector<unsigned char> payload(header.payload_size);
        if (!ReadExact(payload.data(), header.payload_size)) break;
        RequestPayload request{};
        std::memcpy(&request, payload.data(), sizeof(request));
        if (!ValidateRequest(request, header.payload_size)) break;
        const unsigned char* trailing = payload.data() + sizeof(RequestPayload);
        if (request.operation == OperationGetPluginInfo) {
            std::vector<unsigned char> info;
            if (!BuildPluginInfo(info)) {
                CallbackResult error{}; error.status = StatusPluginRejected;
                if (!SendResponse(header, &error, sizeof(error))) break;
            } else if (!SendResponse(header, info.data(), static_cast<uint32_t>(info.size()))) {
                break;
            }
            continue;
        }
        CallbackResult result = Execute(request, trailing);
        if (!SendResponse(header, &result, sizeof(result))) break;
        if (request.operation == OperationShutdown) break;
    }

    if (g_plugin.has_started && g_plugin.OnShutdown)
        g_plugin.OnShutdown(&g_plugin);
    if (g_module) FreeLibrary(g_module);
    if (g_pipe != INVALID_HANDLE_VALUE) CloseHandle(g_pipe);
    if (g_log_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log_file);
        g_log_file = INVALID_HANDLE_VALUE;
    }
    return 0;
}
} // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    std::string pipe_name, module_path, game_root, plugin_directory;
    std::string common_app_data, local_app_data, log_file;
    bool log_enabled = false;
    for (int i = 1; i + 1 < argc; ++i) {
        const std::wstring key = argv[i];
        if (key == L"--pipe") pipe_name = WideToAnsi(argv[++i]);
        else if (key == L"--module") module_path = WideToAnsi(argv[++i]);
        else if (key == L"--game-root") game_root = WideToAnsi(argv[++i]);
        else if (key == L"--plugin-dir") plugin_directory = WideToAnsi(argv[++i]);
        else if (key == L"--common-app-data") common_app_data = WideToAnsi(argv[++i]);
        else if (key == L"--local-app-data") local_app_data = WideToAnsi(argv[++i]);
        else if (key == L"--log-file") log_file = WideToAnsi(argv[++i]);
        else if (key == L"--log-enabled") log_enabled = (argv[++i] == std::wstring(L"1"));
    }
    LocalFree(argv);
    return Run(pipe_name, module_path, game_root, plugin_directory,
        common_app_data, local_app_data, log_file, log_enabled);
}
