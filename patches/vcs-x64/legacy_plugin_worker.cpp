#include "stdinc.hpp"
#include "legacy_plugin_worker.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

namespace modloader {
namespace vcs_legacy_plugin {
namespace {
SRWLOCK g_bound_workers_lock = SRWLOCK_INIT;
std::map<modloader_plugin_t*, std::shared_ptr<LegacyPluginWorker>> g_bound_workers;
SRWLOCK g_shared_session_lock = SRWLOCK_INIT;
std::weak_ptr<LegacyPluginWorkerSession> g_shared_session;
std::string g_shared_session_key;
volatile LONG g_worker_sequence = 0;
bool WriteExactHandle(HANDLE handle, const void* data, DWORD size);
struct HostServiceEntry {
    LegacyHostServiceHandler handler = nullptr;
    void* context = nullptr;
};
std::map<uint32_t, HostServiceEntry> g_host_services;
std::mutex g_host_services_mutex;

bool HandleWorkerHostServiceRequest(
    HANDLE pipe, const MessageHeader& header,
    const std::vector<unsigned char>& payload) {
    std::fprintf(stderr,
        "legacy host received nested IPC request kind=%u id=%llu payload=%zu.\\n",
        header.kind, static_cast<unsigned long long>(header.request_id), payload.size());
    if (header.kind != MessageRequest || payload.size() < sizeof(RequestPayload)) {
        std::fprintf(stderr, "legacy host rejected nested request envelope.\\n");
        return false;
    }
    RequestPayload request{};
    std::memcpy(&request, payload.data(), sizeof(request));
    if (!ValidateRequest(request, static_cast<uint32_t>(payload.size())) ||
        request.operation != OperationInvokeHostService) {
        std::fprintf(stderr,
            "legacy host rejected nested request payload (operation=%u plugin=%llu file=%u trailing=%u).\\n",
            request.operation, static_cast<unsigned long long>(request.plugin_id),
            request.file_record_size, request.trailing_data_size);
        return false;
    }

    const unsigned char* trailing = payload.data() + sizeof(RequestPayload);
    HostServiceRequest service{};
    std::memcpy(&service, trailing, sizeof(service));
    if (service.service_id == 0 || service.reserved != 0 ||
        service.input_size != request.trailing_data_size - sizeof(service) ||
        service.output_capacity > kMaxPayloadBytes - sizeof(HostServiceResponse)) {
        std::fprintf(stderr,
            "legacy host rejected service payload (service=%u input=%u trailing=%u output=%u reserved=%u).\\n",
            service.service_id, service.input_size, request.trailing_data_size,
            service.output_capacity, service.reserved);
        return false;
    }
    std::fprintf(stderr,
        "legacy host dispatching nested service=%u plugin=%llu input=%u output_capacity=%u.\\n",
        service.service_id, static_cast<unsigned long long>(request.plugin_id),
        service.input_size, service.output_capacity);

    HostServiceEntry entry{};
    {
        std::lock_guard<std::mutex> guard(g_host_services_mutex);
        const auto found = g_host_services.find(service.service_id);
        if (found != g_host_services.end()) entry = found->second;
    }

    HostServiceResponse result{};
    result.status = HostServiceStatusUnavailable;
    std::vector<unsigned char> output;
    if (entry.handler) {
        try {
            output.resize(service.output_capacity);
            uint32_t output_size = service.output_capacity;
            result.status = entry.handler(request.plugin_id, service.service_id,
                service.input_size ? trailing + sizeof(service) : nullptr,
                service.input_size, output.empty() ? nullptr : output.data(),
                &output_size, entry.context);
            if (result.status == HostServiceStatusSuccess) {
                if (output_size > service.output_capacity) {
                    result.status = HostServiceStatusBufferTooSmall;
                    result.output_size = output_size;
                    output.clear();
                } else {
                    result.output_size = output_size;
                    output.resize(output_size);
                }
            } else if (result.status == HostServiceStatusBufferTooSmall) {
                result.output_size = output_size;
                output.clear();
            } else {
                result.output_size = 0;
                output.clear();
            }
        } catch (...) {
            result.status = HostServiceStatusFailed;
            result.output_size = 0;
            output.clear();
        }
    }

    MessageHeader response{};
    response.magic = kMagic;
    response.major = kMajorVersion;
    response.minor = kMinorVersion;
    response.kind = MessageResponse;
    response.header_size = sizeof(response);
    response.payload_size = sizeof(result) + static_cast<uint32_t>(output.size());
    response.request_id = header.request_id;
    const bool header_written =
        WriteExactHandle(pipe, &response, sizeof(response));
    const bool result_written = header_written &&
        WriteExactHandle(pipe, &result, sizeof(result));
    const bool output_written = result_written &&
        (output.empty() || WriteExactHandle(pipe, output.data(),
            static_cast<DWORD>(output.size())));
    std::fprintf(stderr,
        "legacy host service reply id=%llu status=%u output=%u handler=%u writes=%u/%u/%u error=%lu.\\n",
        static_cast<unsigned long long>(header.request_id), result.status,
        result.output_size, entry.handler ? 1u : 0u,
        header_written ? 1u : 0u, result_written ? 1u : 0u,
        output_written ? 1u : 0u,
        output_written ? 0ul : static_cast<unsigned long>(GetLastError()));
    return header_written && result_written && output_written;
}

std::string FullPath(const std::string& path) {
    if (path.empty()) return {};
    char buffer[MAX_PATH]{};
    const DWORD length = GetFullPathNameA(path.c_str(), MAX_PATH, buffer, nullptr);
    return length && length < MAX_PATH ? std::string(buffer, length) : std::string();
}
std::string QuoteArgument(const std::string& value) {
    std::string result = "\"";
    size_t slashes = 0;
    for (char ch : value) {
        if (ch == '\\') { ++slashes; continue; }
        if (ch == '"') {
            result.append(slashes * 2 + 1, '\\');
            result.push_back('"');
            slashes = 0;
            continue;
        }
        result.append(slashes, '\\');
        slashes = 0;
        result.push_back(ch);
    }
    result.append(slashes * 2, '\\');
    result.push_back('"');
    return result;
}
// The server endpoint is initially created with PIPE_NOWAIT so ConnectNamedPipe
// can be polled. Keep exact reads/writes resilient to transient no-data states
// even after switching to PIPE_WAIT; a peer may still be scheduling its reply.
constexpr DWORD kLegacyPluginIpcTimeoutMs = 230000;

bool IsTransientPipeIoError(DWORD error) {
    return error == ERROR_NO_DATA || error == ERROR_PIPE_LISTENING;
}

bool ReadExactHandle(HANDLE handle, void* data, DWORD size) {
    auto* bytes = static_cast<unsigned char*>(data);
    const DWORD started = GetTickCount();
    DWORD total = 0;
    while (total < size) {
        DWORD available = 0;
        if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) {
            return false;
        }
        if (available == 0) {
            if (GetTickCount() - started >= kLegacyPluginIpcTimeoutMs) {
                SetLastError(ERROR_TIMEOUT);
                return false;
            }
            Sleep(1);
            continue;
        }
        const DWORD chunk = (std::min)(available, size - total);
        DWORD read = 0;
        if (!ReadFile(handle, bytes + total, chunk, &read, nullptr)) {
            const DWORD error = GetLastError();
            if (!IsTransientPipeIoError(error)) return false;
            if (GetTickCount() - started >= kLegacyPluginIpcTimeoutMs) {
                SetLastError(ERROR_TIMEOUT);
                return false;
            }
            Sleep(1);
            continue;
        }
        if (read == 0) {
            SetLastError(ERROR_BROKEN_PIPE);
            return false;
        }
        total += read;
    }
    return true;
}

bool WriteExactHandle(HANDLE handle, const void* data, DWORD size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    const DWORD started = GetTickCount();
    DWORD total = 0;
    while (total < size) {
        DWORD written = 0;
        if (!WriteFile(handle, bytes + total, size - total, &written, nullptr)) {
            const DWORD error = GetLastError();
            if (!IsTransientPipeIoError(error)) return false;
            if (GetTickCount() - started >= kLegacyPluginIpcTimeoutMs) {
                SetLastError(ERROR_TIMEOUT);
                return false;
            }
            Sleep(1);
            continue;
        }
        if (written == 0) return false;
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
std::string MakeSessionKey(const std::string& worker, const std::string& game,
    const std::string& plugin_dir, const std::string& common_data,
    const std::string& local_data, const std::string& log_file, bool log_enabled) {
    return FullPath(worker) + "|" + FullPath(game) + "|" + FullPath(plugin_dir) + "|" +
        common_data + "|" + local_data + "|" + FullPath(log_file) +
        (log_enabled ? "|1" : "|0");
}
}

class LegacyPluginWorkerSession {
public:
    static std::shared_ptr<LegacyPluginWorkerSession> Create(
        const std::string& worker_executable, const std::string& game_path,
        const std::string& plugin_directory, const std::string& common_app_data,
        const std::string& local_app_data, const std::string& log_file,
        bool log_enabled, std::string& error) {
        std::shared_ptr<LegacyPluginWorkerSession> session(
            new LegacyPluginWorkerSession());
        if (!session->Launch(worker_executable, game_path, plugin_directory,
                common_app_data, local_app_data, log_file, log_enabled, error))
            return {};
        return session;
    }

    ~LegacyPluginWorkerSession() { Stop(); }

    bool IsAlive() const {
        return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
    }

    bool LoadPlugin(const std::string& module_path,
        LegacyPluginWorker::PluginInfo& info, uint64_t& plugin_id,
        std::string& error) {
        const std::string module = FullPath(module_path);
        if (module.empty() || module.size() > kMaxPathBytes) {
            error = "original x86 plugin path is empty or too long";
            return false;
        }
        std::lock_guard<std::mutex> guard(io_mutex_);
        std::vector<unsigned char> response;
        uint64_t request_id = 0;
        if (!ExchangeLocked(OperationLoadPlugin, 0, nullptr, &module,
                response, &request_id)) {
            error = "x86 worker did not return plugin metadata";
            return false;
        }
        if (response.size() == sizeof(CallbackResult)) {
            CallbackResult failure{};
            std::memcpy(&failure, response.data(), sizeof(failure));
            error = "x86 worker rejected plugin load (status " +
                std::to_string(failure.status) + ")";
            return false;
        }
        auto unload_rejected_module = [&]() {
            std::vector<unsigned char> ignored;
            ExchangeLocked(OperationUnloadPlugin, request_id, nullptr, nullptr, ignored, nullptr);
        };
        if (response.size() < sizeof(PluginInfoPrefix)) {
            error = "x86 worker returned a truncated plugin metadata response";
            unload_rejected_module();
            return false;
        }
        PluginInfoPrefix prefix{};
        std::memcpy(&prefix, response.data(), sizeof(prefix));
        const size_t expected_size = sizeof(prefix) + prefix.name_size +
            prefix.author_size + prefix.version_size + prefix.extension_bytes;
        if (!ValidatePluginInfo(prefix) || expected_size != response.size()) {
            error = "original plugin metadata failed protocol validation";
            unload_rejected_module();
            return false;
        }

        size_t offset = sizeof(prefix);
        auto read_string = [&](uint32_t length, std::string& value) {
            value.assign(reinterpret_cast<const char*>(response.data() + offset), length);
            offset += length;
        };
        info.major = prefix.major;
        info.minor = prefix.minor;
        info.revision = prefix.revision;
        info.priority = prefix.priority;
        info.callback_flags = prefix.callback_flags;
        read_string(prefix.name_size, info.name);
        read_string(prefix.author_size, info.author);
        read_string(prefix.version_size, info.version);
        const size_t extension_end = offset + prefix.extension_bytes;
        for (uint32_t i = 0; i < prefix.extension_count; ++i) {
            if (offset >= extension_end) {
                error = "original plugin extension table is truncated";
                unload_rejected_module();
                return false;
            }
            const char* begin = reinterpret_cast<const char*>(response.data() + offset);
            const size_t remaining = extension_end - offset;
            const void* terminator = std::memchr(begin, 0, remaining);
            if (!terminator) {
                error = "original plugin extension is not terminated";
                unload_rejected_module();
                return false;
            }
            const size_t length = static_cast<const char*>(terminator) - begin;
            if (length == 0) {
                error = "original plugin contains an empty extension";
                unload_rejected_module();
                return false;
            }
            info.extensions.emplace_back(begin, length);
            offset += length + 1;
        }
        if (offset != extension_end) {
            error = "original plugin extension table has trailing data";
            unload_rejected_module();
            return false;
        }
        info.extension_pointers.reserve(info.extensions.size());
        for (const auto& extension : info.extensions)
            info.extension_pointers.push_back(extension.c_str());
        plugin_id = request_id;
        return true;
    }

    bool GetMetadata(uint64_t plugin_id,
        LegacyPluginWorker::PluginInfo& info, std::string& error) {
        if (!plugin_id) {
            error = "original x86 plugin metadata request has no plugin ID";
            return false;
        }
        std::lock_guard<std::mutex> guard(io_mutex_);
        std::vector<unsigned char> response;
        if (!ExchangeLocked(OperationGetMetadata, plugin_id, nullptr, nullptr,
                response, nullptr)) {
            error = "x86 worker metadata callback request failed";
            return false;
        }
        if (response.size() == sizeof(CallbackResult)) {
            CallbackResult failure{};
            std::memcpy(&failure, response.data(), sizeof(failure));
            error = "x86 worker metadata callback failed (status " +
                std::to_string(failure.status) + ")";
            return false;
        }
        if (response.size() < sizeof(PluginMetadataPrefix)) {
            error = "x86 worker returned a truncated plugin metadata callback response";
            return false;
        }
        PluginMetadataPrefix prefix{};
        std::memcpy(&prefix, response.data(), sizeof(prefix));
        const size_t expected_size = sizeof(prefix) +
            prefix.version_size + prefix.author_size;
        if (!ValidatePluginMetadata(prefix) || expected_size != response.size()) {
            error = "original plugin metadata callback response failed protocol validation";
            return false;
        }
        size_t offset = sizeof(prefix);
        info.priority = prefix.priority;
        info.version.assign(reinterpret_cast<const char*>(response.data() + offset),
            prefix.version_size);
        offset += prefix.version_size;
        info.author.assign(reinterpret_cast<const char*>(response.data() + offset),
            prefix.author_size);
        info.version_is_null = (prefix.flags & PluginMetadataFlagVersionIsNull) != 0;
        info.author_is_null = (prefix.flags & PluginMetadataFlagAuthorIsNull) != 0;
        info.metadata_loaded = true;
        return true;
    }

    bool Request(uint64_t plugin_id, uint32_t operation,
        const FileRecord* file, const std::string* path, CallbackResult& result) {
        if (!plugin_id) return false;
        std::lock_guard<std::mutex> guard(io_mutex_);
        std::vector<unsigned char> response;
        if (!ExchangeLocked(operation, plugin_id, file, path, response, nullptr) ||
            response.size() != sizeof(CallbackResult))
            return false;
        std::memcpy(&result, response.data(), sizeof(result));
        return result.status == StatusSuccess;
    }

    bool UnloadPlugin(uint64_t plugin_id) {
        CallbackResult result{};
        return Request(plugin_id, OperationUnloadPlugin, nullptr, nullptr, result);
    }

    bool SetGameState(uint64_t plugin_id, bool has_game_started, bool has_game_loaded) {
        if (!plugin_id) return false;
        std::lock_guard<std::mutex> guard(io_mutex_);
        const uint8_t started = has_game_started ? 1u : 0u;
        const uint8_t loaded = has_game_loaded ? 1u : 0u;
        if (game_state_initialized_ && last_game_started_ == started &&
            last_game_loaded_ == loaded)
            return true;

        const GameStateRecord state{started, loaded};
        const std::string payload(reinterpret_cast<const char*>(&state), sizeof(state));
        std::vector<unsigned char> response;
        if (!ExchangeLocked(OperationSetGameState, plugin_id, nullptr, &payload,
                response, nullptr)) {
            std::fprintf(stderr,
                "legacy worker SetGameState transport failed (plugin=%llu, error=%lu).\\n",
                static_cast<unsigned long long>(plugin_id),
                static_cast<unsigned long>(GetLastError()));
            return false;
        }
        if (response.size() != sizeof(CallbackResult)) {
            std::fprintf(stderr,
                "legacy worker SetGameState returned %zu bytes; expected %zu (plugin=%llu).\\n",
                response.size(), sizeof(CallbackResult),
                static_cast<unsigned long long>(plugin_id));
            return false;
        }
        CallbackResult result{};
        std::memcpy(&result, response.data(), sizeof(result));
        if (result.status != StatusSuccess) {
            std::fprintf(stderr,
                "legacy worker SetGameState rejected (plugin=%llu, status=%u).\\n",
                static_cast<unsigned long long>(plugin_id), result.status);
            return false;
        }
        last_game_started_ = started;
        last_game_loaded_ = loaded;
        game_state_initialized_ = true;
        return true;
    }

private:
    LegacyPluginWorkerSession() = default;

    bool Launch(const std::string& worker_executable, const std::string& game_path,
        const std::string& plugin_directory, const std::string& common_app_data,
        const std::string& local_app_data, const std::string& log_file,
        bool log_enabled, std::string& error) {
        const std::string worker = FullPath(worker_executable);
        const std::string game = FullPath(game_path);
        const std::string plugin_dir = FullPath(plugin_directory);
        const std::string log = log_file.empty() ? std::string() : FullPath(log_file);
        if (worker.empty() || game.empty() || plugin_dir.empty() ||
            (!log_file.empty() && log.empty())) {
            error = "worker, game, plugin-directory or log path is invalid";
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
            " --game-root " + QuoteArgument(game) +
            " --plugin-dir " + QuoteArgument(plugin_dir) +
            " --common-app-data " + QuoteArgument(common_app_data) +
            " --local-app-data " + QuoteArgument(local_app_data) +
            " --log-file " + QuoteArgument(log) +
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
        // Keep the server endpoint nonblocking. ReadExactHandle polls
        // PeekNamedPipe before every read so its timeout remains effective;
        // switching to PIPE_WAIT would let ReadFile block past that timeout.
        return true;
    }

    bool ExchangeLocked(uint32_t operation, uint64_t plugin_id,
        const FileRecord* file, const std::string* path,
        std::vector<unsigned char>& response, uint64_t* sent_request_id) {
        if (pipe_ == INVALID_HANDLE_VALUE) return false;
        RequestPayload request{};
        request.operation = operation;
        request.plugin_id = plugin_id;
        if (file) {
            if (!path || path->empty() || path->size() > kMaxPathBytes) return false;
            request.file_record_size = sizeof(FileRecord);
            request.trailing_data_size = static_cast<uint32_t>(path->size());
        } else if (path) {
            if (path->empty() || path->size() > kMaxPathBytes) return false;
            request.trailing_data_size = static_cast<uint32_t>(path->size());
        }

        MessageHeader header{};
        header.magic = kMagic;
        header.major = kMajorVersion;
        header.minor = kMinorVersion;
        header.kind = MessageRequest;
        header.header_size = sizeof(header);
        header.payload_size = sizeof(request) + request.file_record_size +
            request.trailing_data_size;
        header.request_id = request_id_++;
        if (sent_request_id) *sent_request_id = header.request_id;

        if (!WriteExactHandle(pipe_, &header, sizeof(header)) ||
            !WriteExactHandle(pipe_, &request, sizeof(request)) ||
            (file && !WriteExactHandle(pipe_, file, sizeof(*file))) ||
            (path && !WriteExactHandle(pipe_, path->data(),
                static_cast<DWORD>(path->size()))))
            return false;

        unsigned debug_message_count = 0;
        for (;;) {
            MessageHeader reply{};
            if (!ReadExactHandle(pipe_, &reply, sizeof(reply))) {
                std::fprintf(stderr, "legacy worker IPC response header read failed (error=%lu).\\n",
                    static_cast<unsigned long>(GetLastError()));
                return false;
            }
            if (debug_message_count++ < 12)
                std::fprintf(stderr,
                    "legacy worker IPC host received kind=%u request=%llu payload=%u (outer=%llu).\\n",
                    reply.kind, static_cast<unsigned long long>(reply.request_id),
                    reply.payload_size, static_cast<unsigned long long>(header.request_id));
            if (!ValidateHeader(reply) || reply.payload_size > kMaxPayloadBytes) {
                std::fprintf(stderr, "legacy worker IPC received an invalid response header.\\n");
                SetLastError(ERROR_INVALID_DATA);
                return false;
            }
            if (reply.kind == MessageRequest) {
                std::vector<unsigned char> nested_request(reply.payload_size);
                if (!nested_request.empty() &&
                    !ReadExactHandle(pipe_, nested_request.data(), reply.payload_size)) {
                    std::fprintf(stderr,
                        "legacy worker IPC nested request payload read failed (error=%lu).\\n",
                        static_cast<unsigned long>(GetLastError()));
                    return false;
                }
                if (!HandleWorkerHostServiceRequest(pipe_, reply, nested_request)) {
                    std::fprintf(stderr,
                        "legacy worker IPC nested host-service request failed (request=%llu, error=%lu).\\n",
                        static_cast<unsigned long long>(reply.request_id),
                        static_cast<unsigned long>(GetLastError()));
                    return false;
                }
                if (debug_message_count <= 12)
                    std::fprintf(stderr,
                        "legacy worker IPC host service request %llu handled.\\n",
                        static_cast<unsigned long long>(reply.request_id));
                continue;
            }
            if (reply.kind != MessageResponse || reply.request_id != header.request_id) {
                std::fprintf(stderr,
                    "legacy worker IPC response mismatch (kind=%u, got=%llu, expected=%llu).\\n",
                    reply.kind, static_cast<unsigned long long>(reply.request_id),
                    static_cast<unsigned long long>(header.request_id));
                SetLastError(ERROR_INVALID_DATA);
                return false;
            }
            response.resize(reply.payload_size);
            if (!response.empty() &&
                !ReadExactHandle(pipe_, response.data(), reply.payload_size)) {
                std::fprintf(stderr, "legacy worker IPC response payload read failed (error=%lu).\\n",
                    static_cast<unsigned long>(GetLastError()));
                return false;
            }
            return true;
        }
    }

    void Stop() {
        std::lock_guard<std::mutex> guard(io_mutex_);
        if (pipe_ != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(pipe_);
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
        if (process_) {
            DWORD wait = WaitForSingleObject(process_, 5000);
            if (wait == WAIT_TIMEOUT) {
                TerminateProcess(process_, 1);
                WaitForSingleObject(process_, 1000);
            }
            CloseHandle(process_);
            process_ = nullptr;
        }
    }

    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE process_ = nullptr;
    uint64_t request_id_ = 1;
    std::mutex io_mutex_;
    bool game_state_initialized_ = false;
    uint8_t last_game_started_ = 0;
    uint8_t last_game_loaded_ = 0;
};

namespace {
std::shared_ptr<LegacyPluginWorkerSession> AcquireSession(
    const std::string& worker_executable, const std::string& game_path,
    const std::string& plugin_directory, const std::string& common_app_data,
    const std::string& local_app_data, const std::string& log_file,
    bool log_enabled, std::string& error) {
    const std::string key = MakeSessionKey(worker_executable, game_path,
        plugin_directory, common_app_data, local_app_data, log_file, log_enabled);
    AcquireSRWLockExclusive(&g_shared_session_lock);
    std::shared_ptr<LegacyPluginWorkerSession> session = g_shared_session.lock();
    if (session && session->IsAlive() && key == g_shared_session_key) {
        ReleaseSRWLockExclusive(&g_shared_session_lock);
        return session;
    }
    session = LegacyPluginWorkerSession::Create(worker_executable, game_path,
        plugin_directory, common_app_data, local_app_data, log_file, log_enabled, error);
    if (session) {
        g_shared_session = session;
        g_shared_session_key = key;
    } else {
        g_shared_session.reset();
        g_shared_session_key.clear();
    }
    ReleaseSRWLockExclusive(&g_shared_session_lock);
    return session;
}
}

bool LegacyPluginWorker::RegisterHostService(
    uint32_t service_id, LegacyHostServiceHandler handler, void* context) {
    if (service_id == 0 || !handler) return false;
    std::lock_guard<std::mutex> guard(g_host_services_mutex);
    return g_host_services.emplace(service_id,
        HostServiceEntry{handler, context}).second;
}

void LegacyPluginWorker::UnregisterHostService(uint32_t service_id) {
    std::lock_guard<std::mutex> guard(g_host_services_mutex);
    g_host_services.erase(service_id);
}

namespace {
bool __cdecl RegisterHostServiceApi(uint32_t service_id,
    VCSML_LegacyHostServiceHandler handler, void* context) {
    return LegacyPluginWorker::RegisterHostService(service_id, handler, context);
}
void __cdecl UnregisterHostServiceApi(uint32_t service_id) {
    LegacyPluginWorker::UnregisterHostService(service_id);
}
const VCSML_LegacyHostRegistryAPI g_host_registry_api = {
    VCSML_LEGACY_HOST_REGISTRY_MAGIC,
    sizeof(VCSML_LegacyHostRegistryAPI),
    VCSML_LEGACY_HOST_API_VERSION,
    &RegisterHostServiceApi,
    &UnregisterHostServiceApi
};
}

const VCSML_LegacyHostRegistryAPI* LegacyPluginWorker::GetHostRegistryAPI() {
    return &g_host_registry_api;
}

std::shared_ptr<LegacyPluginWorker> LegacyPluginWorker::Start(
    const std::string& worker_executable, const std::string& module_path,
    const std::string& game_path, const std::string& plugin_directory,
    const std::string& common_app_data, const std::string& local_app_data,
    const std::string& log_file, bool log_enabled, std::string& error) {
    std::shared_ptr<LegacyPluginWorkerSession> session = AcquireSession(
        worker_executable, game_path, plugin_directory, common_app_data,
        local_app_data, log_file, log_enabled, error);
    if (!session) return {};

    std::shared_ptr<LegacyPluginWorker> worker(new LegacyPluginWorker());
    worker->session_ = session;
    if (!session->LoadPlugin(module_path, worker->info_, worker->plugin_id_, error)) {
        worker->session_.reset();
        return {};
    }
    return worker;
}

LegacyPluginWorker::~LegacyPluginWorker() { Stop(); }

void LegacyPluginWorker::Stop() {
    std::shared_ptr<LegacyPluginWorkerSession> session = session_;
    if (session && plugin_id_) session->UnloadPlugin(plugin_id_);
    plugin_id_ = 0;
    session_.reset();
}

bool LegacyPluginWorker::Request(uint32_t operation, const FileRecord* file,
    const std::string* path, CallbackResult& result) {
    return session_ && session_->Request(plugin_id_, operation, file, path, result);
}

bool LegacyPluginWorker::SetPriority(int32_t priority) {
    std::lock_guard<std::mutex> guard(metadata_mutex_);
    if (info_.metadata_loaded) return false;
    const std::string payload(reinterpret_cast<const char*>(&priority), sizeof(priority));
    CallbackResult result{};
    if (!Request(OperationSetPriority, nullptr, &payload, result) ||
        result.callback_result != 0)
        return false;
    info_.priority = priority;
    return true;
}

bool LegacyPluginWorker::EnsureMetadata() {
    std::lock_guard<std::mutex> guard(metadata_mutex_);
    if (info_.metadata_loaded) return true;
    if (!session_ || !plugin_id_) return false;
    std::string error;
    if (!session_->GetMetadata(plugin_id_, info_, error)) {
        std::fprintf(stderr, "legacy worker metadata request failed: %s\\n", error.c_str());
        return false;
    }
    return true;
}

bool LegacyPluginWorker::FinalizeMetadata() {
    return EnsureMetadata();
}

const char* LegacyPluginWorker::GetVersion() {
    if (!EnsureMetadata()) return nullptr;
    return info_.version_is_null ? nullptr : info_.version.c_str();
}

const char* LegacyPluginWorker::GetAuthor() {
    if (!EnsureMetadata()) return nullptr;
    return info_.author_is_null ? nullptr : info_.author.c_str();
}

bool LegacyPluginWorker::BuildFileRecord(const modloader_file_t* file,
    FileRecord& record, std::string& path) const {
    if (!file || !file->buffer) return false;
    const uint32_t length = modloader_file_path_length(file);
    if (length == 0 || length > 255) return false;
    const uint32_t relative = modloader_file_mod_relative_offset(file);
    const uint32_t filename = modloader_file_filename_offset(file);
    const uint32_t extension = modloader_file_extension_offset(file);
    if (relative > filename || filename > extension || extension > length) return false;
    path.assign(file->buffer, length);
    if (path.find('\0') != std::string::npos) return false;
    record = {};
    record.flags = file->flags;
    record.path_size = length;
    record.mod_relative_offset = relative;
    record.filename_offset = filename;
    record.extension_offset = extension;
    record.hash = file->hash;
    record.mod_id = file->parent ? file->parent->id : 0;
    record.mod_priority = file->parent ? file->parent->priority : 0;
    record.file_size = file->size;
    record.file_time = file->time;
    record.behaviour = file->behaviour;
    return true;
}

int LegacyPluginWorker::Startup() {
    CallbackResult result{};
    return Request(OperationStartup, nullptr, nullptr, result) ? result.callback_result : 1;
}
int LegacyPluginWorker::Shutdown() {
    CallbackResult result{};
    return Request(OperationShutdown, nullptr, nullptr, result) ? result.callback_result : 0;
}
int LegacyPluginWorker::GetBehaviour(modloader_file_t* file) {
    FileRecord record{};
    std::string path;
    CallbackResult result{};
    if (!BuildFileRecord(file, record, path) ||
        !Request(OperationGetBehaviour, &record, &path, result))
        return MODLOADER_BEHAVIOUR_NO;
    file->behaviour = result.behaviour;
    return result.callback_result;
}
int LegacyPluginWorker::InstallFile(const modloader_file_t* file) {
    FileRecord record{}; std::string path; CallbackResult result{};
    return BuildFileRecord(file, record, path) &&
        Request(OperationInstallFile, &record, &path, result) ? result.callback_result : 1;
}
int LegacyPluginWorker::ReinstallFile(const modloader_file_t* file) {
    FileRecord record{}; std::string path; CallbackResult result{};
    return BuildFileRecord(file, record, path) &&
        Request(OperationReinstallFile, &record, &path, result) ? result.callback_result : 1;
}
int LegacyPluginWorker::UninstallFile(const modloader_file_t* file) {
    FileRecord record{}; std::string path; CallbackResult result{};
    return BuildFileRecord(file, record, path) &&
        Request(OperationUninstallFile, &record, &path, result) ? result.callback_result : 1;
}
void LegacyPluginWorker::Update() {
    CallbackResult result{};
    Request(OperationUpdate, nullptr, nullptr, result);
}

bool LegacyPluginWorker::SetGameState(bool has_game_started, bool has_game_loaded) {
    return session_ &&
        session_->SetGameState(plugin_id_, has_game_started, has_game_loaded);
}

bool LegacyPluginWorker::BroadcastGameState(bool has_game_started, bool has_game_loaded) {
    std::vector<std::shared_ptr<LegacyPluginWorker>> workers;
    AcquireSRWLockShared(&g_bound_workers_lock);
    workers.reserve(g_bound_workers.size());
    for (const auto& entry : g_bound_workers)
        if (entry.second) workers.push_back(entry.second);
    ReleaseSRWLockShared(&g_bound_workers_lock);

    bool success = true;
    std::vector<LegacyPluginWorkerSession*> notified_sessions;
    for (const auto& worker : workers) {
        if (!worker || !worker->session_) continue;
        LegacyPluginWorkerSession* session = worker->session_.get();
        if (std::find(notified_sessions.begin(), notified_sessions.end(), session) !=
            notified_sessions.end())
            continue;
        notified_sessions.push_back(session);
        if (!worker->SetGameState(has_game_started, has_game_loaded))
            success = false;
    }
    return success;
}

void LegacyPluginWorker::Bind(modloader_plugin_t* plugin,
    const std::shared_ptr<LegacyPluginWorker>& worker) {
    if (!plugin || !worker) return;
    AcquireSRWLockExclusive(&g_bound_workers_lock);
    g_bound_workers[plugin] = worker;
    ReleaseSRWLockExclusive(&g_bound_workers_lock);
}
void LegacyPluginWorker::Unbind(modloader_plugin_t* plugin) {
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
    AcquireSRWLockShared(&g_bound_workers_lock);
    const bool found = g_bound_workers.find(plugin) != g_bound_workers.end();
    ReleaseSRWLockShared(&g_bound_workers_lock);
    return found;
}

bool LegacyPluginWorker::FinalizeMetadataForPlugin(modloader_plugin_t* plugin) {
    auto worker = FindWorker(plugin);
    if (!worker || !worker->FinalizeMetadata()) return false;
    if (plugin) plugin->priority = worker->GetInfo().priority;
    return true;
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
    return worker ? worker->Shutdown() : 0;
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
