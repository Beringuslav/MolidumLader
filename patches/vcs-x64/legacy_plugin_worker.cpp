#include <stdinc.hpp>
#include "legacy_plugin_worker.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace modloader {
namespace vcs_legacy_plugin {
namespace {
volatile LONG g_worker_sequence = 0;
SRWLOCK g_bound_workers_lock = SRWLOCK_INIT;
std::map<modloader_plugin_t*, std::shared_ptr<LegacyPluginWorker>> g_bound_workers;

std::string FullPath(const std::string& path) {
    if (path.empty()) return {};
    DWORD needed = GetFullPathNameA(path.c_str(), 0, nullptr, nullptr);
    if (!needed) return path;
    std::vector<char> buffer(static_cast<size_t>(needed) + 1);
    DWORD written = GetFullPathNameA(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    return written && written < buffer.size() ? std::string(buffer.data(), written) : path;
}
std::string QuoteArgument(const std::string& value) {
    std::string result("\"");
    size_t slashes = 0;
    for (char ch : value) {
        if (ch == '\\') {
            ++slashes;
        } else if (ch == '"') {
            result.append(slashes * 2 + 1, '\\');
            result.push_back('"');
            slashes = 0;
        } else {
            result.append(slashes, '\\');
            slashes = 0;
            result.push_back(ch);
        }
    }
    result.append(slashes * 2, '\\');
    result.push_back('"');
    return result;
}
bool ReadExactHandle(HANDLE handle, void* data, DWORD size) {
    auto* bytes = static_cast<unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!ReadFile(handle, bytes + total, size - total, &read, nullptr) || read == 0)
            return false;
        total += read;
    }
    return true;
}
bool WriteExactHandle(HANDLE handle, const void* data, DWORD size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD written = 0;
        if (!WriteFile(handle, bytes + total, size - total, &written, nullptr) || written == 0)
            return false;
        total += written;
    }
    return true;
}
std::shared_ptr<LegacyPluginWorker> FindWorker(modloader_plugin_t* plugin) {
    AcquireSRWLockShared(&g_bound_workers_lock);
    auto it = g_bound_workers.find(plugin);
    std::shared_ptr<LegacyPluginWorker> worker =
        it == g_bound_workers.end() ? std::shared_ptr<LegacyPluginWorker>() : it->second;
    ReleaseSRWLockShared(&g_bound_workers_lock);
    return worker;
}
}

std::shared_ptr<LegacyPluginWorker> LegacyPluginWorker::Start(
    const std::string& worker_executable, const std::string& module_path,
    const std::string& game_path, const std::string& plugin_directory,
    const std::string& common_app_data, const std::string& local_app_data,
    const std::string& log_file, bool log_enabled, std::string& error) {
    std::shared_ptr<LegacyPluginWorker> worker(new LegacyPluginWorker());
    if (!worker->Launch(worker_executable, module_path, game_path,
            plugin_directory, common_app_data, local_app_data, log_file,
            log_enabled, error))
        return {};
    return worker;
}

LegacyPluginWorker::~LegacyPluginWorker() {
    Stop();
}

bool LegacyPluginWorker::Launch(const std::string& worker_executable,
    const std::string& module_path, const std::string& game_path,
    const std::string& plugin_directory, const std::string& common_app_data,
    const std::string& local_app_data, const std::string& log_file,
    bool log_enabled, std::string& error) {
    const std::string worker = FullPath(worker_executable);
    const std::string module = FullPath(module_path);
    const std::string game = FullPath(game_path);
    const std::string plugin_dir = FullPath(plugin_directory);
    if (worker.empty() || module.empty() || game.empty() || plugin_dir.empty()) {
        error = "worker, plugin, game or plugin-directory path is empty";
        return false;
    }
    char pipe_name[160]{};
    const LONG sequence = InterlockedIncrement(&g_worker_sequence);
    sprintf_s(pipe_name, sizeof(pipe_name), "\\\\.\\pipe\\MolidumLegacyPlugin_%lu_%ld",
        static_cast<unsigned long>(GetCurrentProcessId()), static_cast<long>(sequence));
    pipe_ = CreateNamedPipeA(pipe_name, PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT, 1, 65536, 65536, 5000, nullptr);
    if (pipe_ == INVALID_HANDLE_VALUE) {
        error = "CreateNamedPipe failed with Win32 error " + std::to_string(GetLastError());
        return false;
    }

    const std::string command = QuoteArgument(worker) + " --pipe " + QuoteArgument(pipe_name) +
        " --module " + QuoteArgument(module) + " --game-root " + QuoteArgument(game) +
        " --plugin-dir " + QuoteArgument(plugin_dir) +
        " --common-app-data " + QuoteArgument(common_app_data) +
        " --local-app-data " + QuoteArgument(local_app_data) +
        " --log-file " + QuoteArgument(log_file) +
        " --log-enabled " + (log_enabled ? "1" : "0");
    std::vector<char> mutable_command(command.begin(), command.end());
    mutable_command.push_back('\0');
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessA(worker.c_str(), mutable_command.data(), nullptr, nullptr,
            FALSE, CREATE_NO_WINDOW, nullptr, plugin_dir.c_str(), &startup, &process)) {
        error = "CreateProcess for x86 plugin worker failed with Win32 error " +
            std::to_string(GetLastError());
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
        return false;
    }
    process_ = process.hProcess;
    CloseHandle(process.hThread);

    bool connected = false;
    for (int attempt = 0; attempt < 1000; ++attempt) {
        if (ConnectNamedPipe(pipe_, nullptr)) {
            connected = true;
            break;
        }
        const DWORD pipe_error = GetLastError();
        if (pipe_error == ERROR_PIPE_CONNECTED) {
            connected = true;
            break;
        }
        if (pipe_error != ERROR_PIPE_LISTENING && pipe_error != ERROR_NO_DATA)
            break;
        DWORD exit_code = STILL_ACTIVE;
        if (GetExitCodeProcess(process_, &exit_code) && exit_code != STILL_ACTIVE)
            break;
        Sleep(10);
    }
    if (!connected) {
        error = "x86 plugin worker did not connect to its named pipe";
        Stop();
        return false;
    }
    DWORD mode = PIPE_READMODE_BYTE | PIPE_WAIT;
    SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr);

    RequestPayload request{};
    request.operation = OperationGetPluginInfo;
    std::vector<unsigned char> response;
    MessageHeader header{};
    header.magic = kMagic;
    header.major = kMajorVersion;
    header.minor = kMinorVersion;
    header.kind = MessageRequest;
    header.header_size = sizeof(header);
    header.payload_size = sizeof(request);
    header.request_id = request_id_++;
    if (!WriteExact(&header, sizeof(header)) || !WriteExact(&request, sizeof(request))) {
        error = "could not request original plugin metadata from x86 worker";
        Stop();
        return false;
    }
    MessageHeader reply{};
    if (!ReadExact(&reply, sizeof(reply)) || !ValidateHeader(reply) ||
        reply.kind != MessageResponse || reply.request_id != header.request_id ||
        reply.payload_size < sizeof(PluginInfoPrefix) || reply.payload_size > kMaxPayloadBytes) {
        error = "x86 worker returned an invalid original plugin metadata response";
        Stop();
        return false;
    }
    response.resize(reply.payload_size);
    if (!ReadExact(response.data(), reply.payload_size)) {
        error = "could not read original plugin metadata from x86 worker";
        Stop();
        return false;
    }
    PluginInfoPrefix prefix{};
    std::memcpy(&prefix, response.data(), sizeof(prefix));
    const size_t expected_size = sizeof(prefix) + prefix.name_size + prefix.author_size +
        prefix.version_size + prefix.extension_bytes;
    if (!ValidatePluginInfo(prefix) || expected_size != response.size()) {
        error = "original plugin metadata failed protocol validation";
        Stop();
        return false;
    }
    size_t offset = sizeof(prefix);
    auto read_string = [&](uint32_t length, std::string& value) {
        value.assign(reinterpret_cast<const char*>(response.data() + offset), length);
        offset += length;
    };
    info_.major = prefix.major;
    info_.minor = prefix.minor;
    info_.revision = prefix.revision;
    info_.priority = prefix.priority;
    info_.callback_flags = prefix.callback_flags;
    read_string(prefix.name_size, info_.name);
    read_string(prefix.author_size, info_.author);
    read_string(prefix.version_size, info_.version);
    const size_t extension_end = offset + prefix.extension_bytes;
    for (uint32_t i = 0; i < prefix.extension_count; ++i) {
        if (offset >= extension_end) {
            error = "original plugin extension table is truncated";
            Stop();
            return false;
        }
        const char* begin = reinterpret_cast<const char*>(response.data() + offset);
        const size_t remaining = extension_end - offset;
        const void* terminator = std::memchr(begin, 0, remaining);
        if (!terminator) {
            error = "original plugin extension is not terminated";
            Stop();
            return false;
        }
        const size_t length = static_cast<const char*>(terminator) - begin;
        if (length == 0) {
            error = "original plugin contains an empty extension";
            Stop();
            return false;
        }
        info_.extensions.emplace_back(begin, length);
        offset += length + 1;
    }
    if (offset != extension_end) {
        error = "original plugin extension table has trailing data";
        Stop();
        return false;
    }
    info_.extension_pointers.reserve(info_.extensions.size());
    for (const auto& extension : info_.extensions)
        info_.extension_pointers.push_back(extension.c_str());
    return true;
}

bool LegacyPluginWorker::WriteExact(const void* data, DWORD size) {
    return pipe_ != INVALID_HANDLE_VALUE && WriteExactHandle(pipe_, data, size);
}
bool LegacyPluginWorker::ReadExact(void* data, DWORD size) {
    return pipe_ != INVALID_HANDLE_VALUE && ReadExactHandle(pipe_, data, size);
}

bool LegacyPluginWorker::Request(uint32_t operation, const FileRecord* file,
    const std::string* path, CallbackResult& result) {
    if (pipe_ == INVALID_HANDLE_VALUE) return false;
    RequestPayload request{};
    request.operation = operation;
    std::vector<unsigned char> payload(sizeof(request));
    if (file && path) {
        request.file_record_size = sizeof(FileRecord);
        request.trailing_data_size = static_cast<uint32_t>(path->size());
        payload.resize(sizeof(request) + sizeof(FileRecord) + path->size());
        std::memcpy(payload.data() + sizeof(request), file, sizeof(*file));
        if (!path->empty())
            std::memcpy(payload.data() + sizeof(request) + sizeof(*file), path->data(), path->size());
    }
    std::memcpy(payload.data(), &request, sizeof(request));
    MessageHeader header{};
    header.magic = kMagic;
    header.major = kMajorVersion;
    header.minor = kMinorVersion;
    header.kind = MessageRequest;
    header.header_size = sizeof(header);
    header.payload_size = static_cast<uint32_t>(payload.size());
    header.request_id = request_id_++;
    if (!WriteExact(&header, sizeof(header)) ||
        !WriteExact(payload.data(), static_cast<DWORD>(payload.size())))
        return false;
    MessageHeader reply{};
    if (!ReadExact(&reply, sizeof(reply)) || !ValidateHeader(reply) ||
        reply.kind != MessageResponse || reply.request_id != header.request_id ||
        reply.payload_size != sizeof(result))
        return false;
    return ReadExact(&result, sizeof(result)) && result.status == StatusSuccess;
}

bool LegacyPluginWorker::SimpleRequest(uint32_t operation, CallbackResult& result) {
    return Request(operation, nullptr, nullptr, result);
}
bool LegacyPluginWorker::BuildFileRecord(const modloader_file_t* file,
    FileRecord& record, std::string& path) const {
    if (!file || !file->buffer) return false;
    // VCS x64 stores full path offsets behind the extended-path flag while
    // preserving the original 8-bit ABI fields. Reconstruct the real offsets
    // through the public Mod Loader helpers, then pass the path only when the
    // complete original x86 representation can express it without truncation.
    const uint32_t length = modloader_file_path_length(file);
    if (length == 0 || length > 255) return false;
    const uint32_t relative = modloader_file_mod_relative_offset(file);
    const uint32_t filename = modloader_file_filename_offset(file);
    const uint32_t extension = modloader_file_extension_offset(file);
    if (relative > 255 || filename > 255 || extension > 255 ||
        relative > filename || filename > extension || extension > length)
        return false;
    path.assign(file->buffer, length);
    if (path.find('\0') != std::string::npos) return false;
    record = {};
    record.flags = file->flags & MODLOADER_FF_IS_DIRECTORY;
    record.path_size = length;
    record.mod_relative_offset = relative;
    record.filename_offset = filename;
    record.extension_offset = extension;
    record.hash = file->hash;
    if (file->parent) {
        record.mod_id = file->parent->id;
        record.mod_priority = file->parent->priority;
    }
    record.file_size = file->size;
    record.file_time = file->time;
    record.behaviour = file->behaviour;
    return true;
}
bool LegacyPluginWorker::FileRequest(uint32_t operation, const modloader_file_t* file,
    CallbackResult& result) {
    FileRecord record{};
    std::string path;
    if (!BuildFileRecord(file, record, path)) return false;
    return Request(operation, &record, &path, result);
}
int LegacyPluginWorker::Startup() {
    CallbackResult result{};
    if (!SimpleRequest(OperationStartup, result)) return 1;
    started_ = result.callback_result == 0;
    return result.callback_result;
}
int LegacyPluginWorker::Shutdown() {
    if (!started_) return 0;
    CallbackResult result{};
    const bool okay = SimpleRequest(OperationShutdown, result);
    started_ = false;
    return okay ? result.callback_result : 1;
}
int LegacyPluginWorker::GetBehaviour(modloader_file_t* file) {
    CallbackResult result{};
    if (!FileRequest(OperationGetBehaviour, file, result)) return MODLOADER_BEHAVIOUR_NO;
    file->behaviour = result.behaviour;
    return result.callback_result;
}
int LegacyPluginWorker::InstallFile(const modloader_file_t* file) {
    CallbackResult result{};
    return FileRequest(OperationInstallFile, file, result) ? result.callback_result : 1;
}
int LegacyPluginWorker::ReinstallFile(const modloader_file_t* file) {
    CallbackResult result{};
    return FileRequest(OperationReinstallFile, file, result) ? result.callback_result : 1;
}
int LegacyPluginWorker::UninstallFile(const modloader_file_t* file) {
    CallbackResult result{};
    return FileRequest(OperationUninstallFile, file, result) ? result.callback_result : 1;
}
void LegacyPluginWorker::Update() {
    CallbackResult result{};
    SimpleRequest(OperationUpdate, result);
}
void LegacyPluginWorker::Stop() {
    if (pipe_ == INVALID_HANDLE_VALUE && !process_) return;
    if (started_) Shutdown();
    if (pipe_ != INVALID_HANDLE_VALUE) {
        DisconnectNamedPipe(pipe_);
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    if (process_) {
        if (WaitForSingleObject(process_, 5000) != WAIT_OBJECT_0)
            TerminateProcess(process_, 0xE2);
        CloseHandle(process_);
        process_ = nullptr;
    }
}

void LegacyPluginWorker::Bind(modloader_plugin_t* plugin,
    const std::shared_ptr<LegacyPluginWorker>& worker) {
    if (!plugin || !worker) return;
    AcquireSRWLockExclusive(&g_bound_workers_lock);
    g_bound_workers[plugin] = worker;
    ReleaseSRWLockExclusive(&g_bound_workers_lock);
}
void LegacyPluginWorker::Unbind(modloader_plugin_t* plugin) {
    if (!plugin) return;
    std::shared_ptr<LegacyPluginWorker> worker;
    AcquireSRWLockExclusive(&g_bound_workers_lock);
    auto it = g_bound_workers.find(plugin);
    if (it != g_bound_workers.end()) {
        worker = it->second;
        g_bound_workers.erase(it);
    }
    ReleaseSRWLockExclusive(&g_bound_workers_lock);
    if (worker) worker->Stop();
}
bool LegacyPluginWorker::IsBound(modloader_plugin_t* plugin) {
    return !!FindWorker(plugin);
}
const char* LegacyPluginWorker::ProxyGetAuthor(modloader_plugin_t* plugin) {
    auto worker = FindWorker(plugin);
    return worker ? worker->GetAuthor() : "";
}
const char* LegacyPluginWorker::ProxyGetVersion(modloader_plugin_t* plugin) {
    auto worker = FindWorker(plugin);
    return worker ? worker->GetVersion() : "";
}
int LegacyPluginWorker::ProxyStartup(modloader_plugin_t* plugin) {
    auto worker = FindWorker(plugin);
    return worker ? worker->Startup() : 1;
}
int LegacyPluginWorker::ProxyShutdown(modloader_plugin_t* plugin) {
    auto worker = FindWorker(plugin);
    return worker ? worker->Shutdown() : 1;
}
int LegacyPluginWorker::ProxyGetBehaviour(modloader_plugin_t* plugin, modloader_file_t* file) {
    auto worker = FindWorker(plugin);
    return worker ? worker->GetBehaviour(file) : MODLOADER_BEHAVIOUR_NO;
}
int LegacyPluginWorker::ProxyInstallFile(modloader_plugin_t* plugin, const modloader_file_t* file) {
    auto worker = FindWorker(plugin);
    return worker ? worker->InstallFile(file) : 1;
}
int LegacyPluginWorker::ProxyReinstallFile(modloader_plugin_t* plugin, const modloader_file_t* file) {
    auto worker = FindWorker(plugin);
    return worker ? worker->ReinstallFile(file) : 1;
}
int LegacyPluginWorker::ProxyUninstallFile(modloader_plugin_t* plugin, const modloader_file_t* file) {
    auto worker = FindWorker(plugin);
    return worker ? worker->UninstallFile(file) : 1;
}
void LegacyPluginWorker::ProxyUpdate(modloader_plugin_t* plugin) {
    auto worker = FindWorker(plugin);
    if (worker) worker->Update();
}

} // namespace vcs_legacy_plugin
} // namespace modloader
