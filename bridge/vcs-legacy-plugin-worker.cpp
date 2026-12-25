#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <shellapi.h>
#pragma warning(push)
#pragma warning(disable: 4201 4706 4996)
#include <modloader/modloader.hpp>
#pragma warning(pop)
#include <algorithm>
#include <cctype>
#include <modloader/vcs_bridge/legacy_plugin_protocol.hpp>
#include <modloader/vcs_bridge/legacy_host_api.hpp>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <memory>
#include <chrono>
#include <unordered_set>
#include <string>
#include <vector>
#include <utility>

using namespace modloader::vcs_legacy_plugin;

namespace {
HANDLE g_pipe = INVALID_HANDLE_VALUE;
HANDLE g_log_file = INVALID_HANDLE_VALUE;
bool g_log_enabled = false;
SRWLOCK g_worker_log_lock = SRWLOCK_INIT;
modloader_t g_loader{};
struct PluginInstance {
    HMODULE module = nullptr;
    std::string module_path;
    // The original loader fills these metadata fields after GetPluginData and
    // before OnStartup. Keep their backing strings alive for the plugin's
    // entire lifetime, just like PluginInformation::identifier and metadata.
    std::string identifier;
    std::string author;
    std::string version;
    bool metadata_loaded = false;
    bool version_is_null = false;
    bool author_is_null = false;
    // Keep the exact original C++ wrapper type at a stable map address:
    // basic_plugin::RegisterPluginData stores pointers into this object.
    modloader::plugin plugin{};
};
std::map<uint64_t, PluginInstance> g_plugins;
std::map<std::string, modloader_shdata_t> g_shared_data;
std::mutex g_pipe_write_mutex;
// Main worker responses must not be starved by plugin-created threads that
// continuously issue host-service RPCs over the same duplex pipe.
volatile LONG g_dispatch_response_pending = 0;
std::mutex g_pipe_dispatch_mutex;
std::condition_variable g_pipe_request_available;
struct PendingHostServiceResponse {
    std::mutex mutex;
    std::condition_variable available;
    MessageHeader header{};
    std::vector<unsigned char> payload;
    bool completed = false;
    bool failed = false;
};
struct IncomingPipeRequest {
    MessageHeader header{};
    std::vector<unsigned char> payload;
};
std::map<uint64_t, std::shared_ptr<PendingHostServiceResponse>> g_pending_host_responses;
std::deque<IncomingPipeRequest> g_incoming_pipe_requests;
bool g_pipe_reader_stopped = false;
volatile LONG g_pipe_reader_stop_requested = 0;
HANDLE g_pipe_reader_thread = nullptr;
// Once the host pipe loop ends, teardown is local to this worker. The x64
// host owns process-exit cleanup for any remaining overlay resources; sending
// new host-service RPCs after this point can race the host closing the pipe.
volatile LONG g_worker_session_closing = 0;
// Host-service identity is callback-thread scoped. A process-wide ID could
// misattribute an adapter call from a plugin-created thread to another plugin.
thread_local uint64_t g_active_plugin_id = 0;
std::mutex g_plugin_host_service_mutex;
std::unordered_set<uint64_t> g_unloading_plugin_ids;
volatile LONG64 g_worker_service_request_sequence = 1;

uint32_t __cdecl WorkerInvokeHostService(
    uint32_t service_id, const void* input, uint32_t input_size,
    void* output, uint32_t* inout_output_size);
uint32_t __cdecl WorkerInvokeHostServiceForPlugin(
    uint64_t plugin_id, uint32_t service_id, const void* input,
    uint32_t input_size, void* output, uint32_t* inout_output_size);

VCSML_LegacyHostAPI g_legacy_host_api = {
    VCSML_LEGACY_HOST_API_MAGIC,
    sizeof(VCSML_LegacyHostAPI),
    VCSML_LEGACY_HOST_API_VERSION,
    &WorkerInvokeHostService,
    &WorkerInvokeHostServiceForPlugin
};
std::vector<HMODULE> g_legacy_adapter_modules;

using GetLoaderVersionFn = modloader_fGetLoaderVersion;
using GetPluginDataFn = modloader_fGetPluginData;

// Match the x64 host's named-pipe policy. The server endpoint is created
// with PIPE_NOWAIT while ConnectNamedPipe is polled; either side may briefly
// report no data while its peer is scheduling the next IPC message.
constexpr DWORD kPipeIoTimeoutMs = 230000;

bool IsTransientPipeIoError(DWORD error) {
    return error == ERROR_NO_DATA || error == ERROR_PIPE_LISTENING;
}

bool ReadExact(void* data, DWORD size) {
    auto* out = static_cast<unsigned char*>(data);
    const DWORD started = GetTickCount();
    DWORD total = 0;
    while (total < size) {
        if (InterlockedCompareExchange(&g_pipe_reader_stop_requested, 0, 0) != 0) {
            SetLastError(ERROR_OPERATION_ABORTED);
            return false;
        }
        DWORD available = 0;
        if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &available, nullptr))
            return false;
        if (available == 0) {
            if (GetTickCount() - started >= kPipeIoTimeoutMs) {
                SetLastError(ERROR_TIMEOUT);
                return false;
            }
            Sleep(1);
            continue;
        }
        const DWORD chunk = (std::min)(available, size - total);
        DWORD read = 0;
        if (!ReadFile(g_pipe, out + total, chunk, &read, nullptr)) {
            const DWORD error = GetLastError();
            if (!IsTransientPipeIoError(error)) return false;
            if (GetTickCount() - started >= kPipeIoTimeoutMs) {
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

bool WriteExact(const void* data, DWORD size) {
    const auto* in = static_cast<const unsigned char*>(data);
    const DWORD started = GetTickCount();
    DWORD total = 0;
    while (total < size) {
        if (InterlockedCompareExchange(&g_pipe_reader_stop_requested, 0, 0) != 0) {
            SetLastError(ERROR_OPERATION_ABORTED);
            return false;
        }
        DWORD written = 0;
        if (!WriteFile(g_pipe, in + total, size - total, &written, nullptr)) {
            const DWORD error = GetLastError();
            if (!IsTransientPipeIoError(error)) return false;
            if (GetTickCount() - started >= kPipeIoTimeoutMs) {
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
void AppendWorkerLogLine(const char* message) {
    if (!g_log_enabled || g_log_file == INVALID_HANDLE_VALUE || !message) return;
    // This log is private to the worker process. Serialize threads in-process
    // instead of using byte-range file locks on a synchronous file handle.
    AcquireSRWLockExclusive(&g_worker_log_lock);
    // The host and the x86 worker append to the same modloader.log from
    // different processes. A seek-to-end followed by separate writes is not
    // atomic across those processes: one writer can move the shared file
    // pointer between another writer's seek and write, losing or overwriting
    // lifecycle markers. Open with FILE_APPEND_DATA and submit each complete
    // line in one WriteFile call so Windows appends it at EOF.
    std::string line(message);
    line += "\r\n";
    DWORD written = 0;
    const BOOL okay = WriteFile(g_log_file, line.data(),
        static_cast<DWORD>(line.size()), &written, nullptr);
    if (!okay || written != line.size())
        OutputDebugStringA("[MolidumLader legacy x86 plugin] Could not append a complete log line.\n");
    ReleaseSRWLockExclusive(&g_worker_log_lock);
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
DWORD WINAPI PipeReaderThread(void*) {
    DWORD reader_error = ERROR_SUCCESS;
    for (;;) {
        IncomingPipeRequest message{};
        if (!ReadExact(&message.header, sizeof(message.header))) {
            reader_error = GetLastError();
            if (InterlockedCompareExchange(&g_pipe_reader_stop_requested, 0, 0) == 0)
                WorkerLog("IPC reader could not read a message header (error=%lu).",
                    reader_error);
            break;
        }
        if (!ValidateHeader(message.header) ||
            message.header.payload_size > kMaxPayloadBytes) {
            reader_error = ERROR_INVALID_DATA;
            WorkerLog("IPC reader rejected header (kind=%u request=%llu payload=%u).",
                message.header.kind,
                static_cast<unsigned long long>(message.header.request_id),
                message.header.payload_size);
            break;
        }
        message.payload.resize(message.header.payload_size);
        if (!message.payload.empty() &&
            !ReadExact(message.payload.data(), message.header.payload_size)) {
            reader_error = GetLastError();
            if (InterlockedCompareExchange(&g_pipe_reader_stop_requested, 0, 0) == 0)
                WorkerLog("IPC reader could not read payload (request=%llu size=%u error=%lu).",
                    static_cast<unsigned long long>(message.header.request_id),
                    message.header.payload_size, reader_error);
            break;
        }

        if (message.header.kind == MessageResponse) {
            std::shared_ptr<PendingHostServiceResponse> pending;
            {
                std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
                const auto found = g_pending_host_responses.find(message.header.request_id);
                if (found != g_pending_host_responses.end())
                    pending = found->second;
            }
            if (!pending) {
                WorkerLog("Ignoring unmatched host-service response %llu.",
                    static_cast<unsigned long long>(message.header.request_id));
                continue;
            }
            {
                std::lock_guard<std::mutex> guard(pending->mutex);
                if (!pending->completed && !pending->failed) {
                    pending->header = message.header;
                    pending->payload = std::move(message.payload);
                    pending->completed = true;
                }
            }
            pending->available.notify_all();
        } else if (message.header.kind == MessageRequest) {
            WorkerLog("IPC reader queued host request id=%llu payload=%u.",
                static_cast<unsigned long long>(message.header.request_id),
                message.header.payload_size);
            {
                std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
                g_incoming_pipe_requests.push_back(std::move(message));
            }
            g_pipe_request_available.notify_one();
        } else {
            WorkerLog("Pipe reader received unsupported message kind %u.",
                message.header.kind);
            break;
        }
    }

    std::vector<std::shared_ptr<PendingHostServiceResponse>> pending_calls;
    {
        std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
        g_pipe_reader_stopped = true;
        for (const auto& entry : g_pending_host_responses)
            pending_calls.push_back(entry.second);
    }
    for (const auto& pending : pending_calls) {
        if (!pending) continue;
        {
            std::lock_guard<std::mutex> guard(pending->mutex);
            if (!pending->completed) pending->failed = true;
        }
        pending->available.notify_all();
    }
    g_pipe_request_available.notify_all();
    WorkerLog("IPC reader stopped (error=%lu).", reader_error);
    return 0;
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
    WorkerLog("IPC response %llu preparing writer priority (payload=%u).",
        static_cast<unsigned long long>(request.request_id), size);
    // Publish response intent before taking the shared writer lock. Background
    // plugin threads pause new host-service writes until this response is sent.
    InterlockedExchange(&g_dispatch_response_pending, 1);
    bool sent = false;
    {
        std::lock_guard<std::mutex> guard(g_pipe_write_mutex);
        WorkerLog("IPC response %llu acquired writer lock.",
            static_cast<unsigned long long>(request.request_id));
        MessageHeader response{};
        response.magic = kMagic;
        response.major = kMajorVersion;
        response.minor = kMinorVersion;
        response.kind = MessageResponse;
        response.header_size = sizeof(response);
        response.payload_size = size;
        response.request_id = request.request_id;
        sent = WriteExact(&response, sizeof(response)) &&
            (!size || WriteExact(payload, size));
        WorkerLog("IPC response %llu write completed=%u.",
            static_cast<unsigned long long>(request.request_id), sent ? 1u : 0u);
    }
    InterlockedExchange(&g_dispatch_response_pending, 0);
    return sent;
}
uint32_t __cdecl WorkerInvokeHostService(
    uint32_t service_id, const void* input, uint32_t input_size,
    void* output, uint32_t* inout_output_size) {
    if (InterlockedCompareExchange(&g_worker_session_closing, 0, 0) != 0)
        return HostServiceStatusUnavailable;
    if (service_id == 0 || !inout_output_size ||
        (input_size != 0 && !input) ||
        input_size > kMaxPayloadBytes - sizeof(RequestPayload) -
            sizeof(HostServiceRequest))
        return HostServiceStatusInvalidArgument;

    const uint64_t plugin_id = g_active_plugin_id;
    if (plugin_id == 0) return HostServiceStatusUnavailable;

    const uint32_t output_capacity = *inout_output_size;
    if (output_capacity > kMaxPayloadBytes - sizeof(HostServiceResponse))
        return HostServiceStatusInvalidArgument;

    RequestPayload request{};
    request.operation = OperationInvokeHostService;
    request.plugin_id = plugin_id;
    request.trailing_data_size = sizeof(HostServiceRequest) + input_size;
    HostServiceRequest service{service_id, input_size, output_capacity, 0};

    MessageHeader header{};
    header.magic = kMagic;
    header.major = kMajorVersion;
    header.minor = kMinorVersion;
    header.kind = MessageRequest;
    header.header_size = sizeof(header);
    header.payload_size = sizeof(request) + request.trailing_data_size;
    const uint64_t sequence = static_cast<uint64_t>(
        InterlockedIncrement64(&g_worker_service_request_sequence));
    header.request_id = 0x8000000000000000ull | sequence;

    std::vector<unsigned char> payload(header.payload_size);
    std::memcpy(payload.data(), &request, sizeof(request));
    std::memcpy(payload.data() + sizeof(request), &service, sizeof(service));
    if (input_size)
        std::memcpy(payload.data() + sizeof(request) + sizeof(service), input, input_size);

    auto pending = std::make_shared<PendingHostServiceResponse>();
    {
        std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
        if (g_pipe_reader_stopped)
            return HostServiceStatusTransportFailure;
        g_pending_host_responses.emplace(header.request_id, pending);
    }

    bool sent = false;
    if (sequence <= 8)
        WorkerLog("Host-service request %llu waiting for writer (service=%u).",
            static_cast<unsigned long long>(header.request_id), service.service_id);
    for (;;) {
        if (InterlockedCompareExchange(&g_dispatch_response_pending, 0, 0) != 0) {
            Sleep(1);
            continue;
        }
        std::unique_lock<std::mutex> guard(g_pipe_write_mutex);
        // Recheck after acquiring the lock: SendResponse may have announced
        // priority while this thread was waiting for the writer mutex.
        if (InterlockedCompareExchange(&g_dispatch_response_pending, 0, 0) != 0) {
            guard.unlock();
            continue;
        }
        if (sequence <= 8)
            WorkerLog("Host-service request %llu acquired writer.",
                static_cast<unsigned long long>(header.request_id));
        sent = WriteExact(&header, sizeof(header)) &&
            WriteExact(payload.data(), static_cast<DWORD>(payload.size()));
        if (sequence <= 8)
            WorkerLog("Host-service request %llu write completed=%u.",
                static_cast<unsigned long long>(header.request_id), sent ? 1u : 0u);
        break;
    }
    if (!sent) {
        std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
        g_pending_host_responses.erase(header.request_id);
        return HostServiceStatusTransportFailure;
    }

    std::vector<unsigned char> response;
    MessageHeader reply{};
    {
        std::unique_lock<std::mutex> lock(pending->mutex);
        const bool signaled = pending->available.wait_for(
            lock, std::chrono::milliseconds(230000),
            [&pending]() { return pending->completed || pending->failed; });
        if (!signaled || pending->failed || !pending->completed) {
            const bool reader_failed = pending->failed;
            lock.unlock();
            WorkerLog("Host-service response wait failed (request=%llu service=%u reader_failed=%u).",
                static_cast<unsigned long long>(header.request_id),
                service.service_id, reader_failed ? 1u : 0u);
            std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
            g_pending_host_responses.erase(header.request_id);
            return HostServiceStatusTransportFailure;
        }
        reply = pending->header;
        response = std::move(pending->payload);
    }
    {
        std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
        g_pending_host_responses.erase(header.request_id);
    }
    if (!ValidateHeader(reply) || reply.kind != MessageResponse ||
        reply.request_id != header.request_id ||
        reply.payload_size != response.size() ||
        reply.payload_size < sizeof(HostServiceResponse) ||
        reply.payload_size > kMaxPayloadBytes)
        return HostServiceStatusTransportFailure;

    HostServiceResponse result{};
    std::memcpy(&result, response.data(), sizeof(result));
    const uint32_t received_output_size = static_cast<uint32_t>(
        response.size() - sizeof(result));
    if (result.status == HostServiceStatusSuccess) {
        if (result.output_size != received_output_size)
            return HostServiceStatusTransportFailure;
    } else if (result.status == HostServiceStatusBufferTooSmall) {
        if (received_output_size != 0 || result.output_size <= output_capacity)
            return HostServiceStatusTransportFailure;
    } else if (received_output_size != 0 || result.output_size != 0) {
        return HostServiceStatusTransportFailure;
    }
    *inout_output_size = result.output_size;
    if (result.status != HostServiceStatusSuccess) return result.status;
    if (result.output_size > output_capacity ||
        (result.output_size != 0 && !output))
        return HostServiceStatusBufferTooSmall;
    if (result.output_size)
        std::memcpy(output, response.data() + sizeof(result), result.output_size);
    return HostServiceStatusSuccess;
}

uint32_t __cdecl WorkerInvokeHostServiceForPlugin(
    uint64_t plugin_id, uint32_t service_id, const void* input,
    uint32_t input_size, void* output, uint32_t* inout_output_size) {
    if (!plugin_id) return HostServiceStatusUnavailable;
    std::lock_guard<std::mutex> guard(g_plugin_host_service_mutex);
    if (g_unloading_plugin_ids.find(plugin_id) != g_unloading_plugin_ids.end())
        return HostServiceStatusUnavailable;

    const uint64_t previous_plugin_id = g_active_plugin_id;
    g_active_plugin_id = plugin_id;
    uint32_t status = HostServiceStatusFailed;
    try {
        status = WorkerInvokeHostService(
            service_id, input, input_size, output, inout_output_size);
    } catch (...) {
        status = HostServiceStatusFailed;
    }
    g_active_plugin_id = previous_plugin_id;
    return status;
}

std::string CopyPluginString(const char* value, uint32_t maximum) {
    if (!value) return {};
    size_t length = 0;
    while (length < maximum && value[length]) ++length;
    if (length == maximum) return {};
    return std::string(value, length);
}
std::string NormalizePluginPath(std::string path) {
    if (!path.empty()) {
        std::replace(path.begin(), path.end(), '/', '\\');
        for (char& character : path)
            character = static_cast<char>(std::tolower(
                static_cast<unsigned char>(character)));
        while (!path.empty() &&
            (path.back() == '/' || path.back() == '\\'))
            path.pop_back();

        while (path.size() >= 3 &&
            static_cast<unsigned char>(path[0]) == 0xEF &&
            static_cast<unsigned char>(path[1]) == 0xBB &&
            static_cast<unsigned char>(path[2]) == 0xBF)
            path.erase(0, 3);
        const auto is_original_space = [](unsigned char character) {
            return character == 0x20 || (character >= 0x09 && character <= 0x0D);
        };
        const auto first = std::find_if_not(path.begin(), path.end(),
            [&](char character) {
                return is_original_space(static_cast<unsigned char>(character));
            });
        const auto last = std::find_if_not(path.rbegin(), path.rend(),
            [&](char character) {
                return is_original_space(static_cast<unsigned char>(character));
            }).base();
        if (first >= last) path.clear();
        else path = std::string(first, last);
    }
    return path;
}
std::string BuildPluginIdentifier(const std::string& module_path) {
    char current_directory[MAX_PATH + 1]{};
    std::string relative = module_path;
    const DWORD current_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(current_directory)), current_directory);
    if (current_length && current_length < sizeof(current_directory)) {
        std::string prefix(current_directory, current_length);
        while (!prefix.empty() && (prefix.back() == '\\' || prefix.back() == '/'))
            prefix.pop_back();
        if (module_path.size() > prefix.size() &&
            _strnicmp(module_path.c_str(), prefix.c_str(), prefix.size()) == 0 &&
            (module_path[prefix.size()] == '\\' || module_path[prefix.size()] == '/')) {
            relative = module_path.substr(prefix.size() + 1);
        } else {
            const size_t separator = module_path.find_last_of("\\/");
            if (separator != std::string::npos) relative = module_path.substr(separator + 1);
        }
    }
    relative = NormalizePluginPath(std::move(relative));
    std::replace(relative.begin(), relative.end(), '\\', '.');
    if (relative.size() >= 4 &&
        _stricmp(relative.c_str() + relative.size() - 4, ".dll") == 0)
        relative.resize(relative.size() - 4);
    return relative;
}
bool BuildPluginInfo(modloader_plugin_t& plugin, std::vector<unsigned char>& output) {
    const std::string name = CopyPluginString(plugin.name, kMaxTextBytes);
    // The original core calls GetVersion/GetAuthor only after ValidatePlugin.
    // The initial load response therefore contains no version/author strings.
    const std::string author;
    const std::string version;

    PluginInfoPrefix info{};
    info.major = plugin.major;
    info.minor = plugin.minor;
    info.revision = plugin.revision;
    info.priority = plugin.priority;
    if (plugin.GetAuthor) info.callback_flags |= CallbackGetAuthor;
    if (plugin.GetVersion) info.callback_flags |= CallbackGetVersion;
    if (plugin.OnStartup) info.callback_flags |= CallbackStartup;
    if (plugin.OnShutdown) info.callback_flags |= CallbackShutdown;
    if (plugin.GetBehaviour) info.callback_flags |= CallbackGetBehaviour;
    if (plugin.InstallFile) info.callback_flags |= CallbackInstallFile;
    if (plugin.ReinstallFile) info.callback_flags |= CallbackReinstallFile;
    if (plugin.UninstallFile) info.callback_flags |= CallbackUninstallFile;
    if (plugin.Update) info.callback_flags |= CallbackUpdate;

    info.name_size = static_cast<uint32_t>(name.size());
    info.author_size = static_cast<uint32_t>(author.size());
    info.version_size = static_cast<uint32_t>(version.size());
    std::vector<std::string> extensions;
    uint32_t extension_bytes = 0;
    if (plugin.extable_len > kMaxExtensionCount ||
        (plugin.extable_len != 0 && !plugin.extable)) return false;
    if (plugin.extable) {
        for (size_t i = 0; i < plugin.extable_len; ++i) {
            if (!plugin.extable[i] || extensions.size() >= kMaxExtensionCount)
                return false;
            std::string extension = CopyPluginString(plugin.extable[i], 128);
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
bool BuildPluginMetadataResponse(uint64_t plugin_id,
    std::vector<unsigned char>& output, uint32_t& status) {
    auto it = g_plugins.find(plugin_id);
    if (it == g_plugins.end()) {
        status = StatusPluginLoadFailed;
        return false;
    }
    PluginInstance& instance = it->second;
    modloader_plugin_t& plugin = instance.plugin;
    if (!instance.metadata_loaded) {
        const char* version = plugin.GetVersion
            ? plugin.GetVersion(&plugin) : nullptr;
        const char* author = plugin.GetAuthor
            ? plugin.GetAuthor(&plugin) : nullptr;
        instance.version_is_null = plugin.GetVersion && version == nullptr;
        instance.author_is_null = plugin.GetAuthor && author == nullptr;
        instance.version = version ? CopyPluginString(version, kMaxTextBytes) : std::string();
        instance.author = author ? CopyPluginString(author, kMaxTextBytes) : std::string();
        plugin.version = plugin.GetVersion
            ? (instance.version_is_null ? nullptr : instance.version.c_str()) : "";
        plugin.author = plugin.GetAuthor
            ? (instance.author_is_null ? nullptr : instance.author.c_str()) : "";
        instance.metadata_loaded = true;
        WorkerLog("Original Mod Loader GetVersion/GetAuthor callbacks completed for %s (priority=%d).",
            instance.identifier.c_str(), plugin.priority);
    }
    PluginMetadataPrefix metadata{};
    metadata.priority = plugin.priority;
    metadata.version_size = static_cast<uint32_t>(instance.version.size());
    metadata.author_size = static_cast<uint32_t>(instance.author.size());
    if (instance.version_is_null) metadata.flags |= PluginMetadataFlagVersionIsNull;
    if (instance.author_is_null) metadata.flags |= PluginMetadataFlagAuthorIsNull;
    const size_t total = sizeof(metadata) + instance.version.size() + instance.author.size();
    if (total > kMaxPayloadBytes) {
        status = StatusOutOfMemory;
        return false;
    }
    output.resize(total);
    std::memcpy(output.data(), &metadata, sizeof(metadata));
    size_t offset = sizeof(metadata);
    if (!instance.version.empty()) {
        std::memcpy(output.data() + offset, instance.version.data(), instance.version.size());
        offset += instance.version.size();
    }
    if (!instance.author.empty())
        std::memcpy(output.data() + offset, instance.author.data(), instance.author.size());
    status = StatusSuccess;
    return true;
}

bool BuildFile(const RequestPayload& request, const unsigned char* payload,
    modloader::file& file, modloader::mod& parent, std::string& path) {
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
bool LoadPlugin(uint64_t plugin_id, const std::string& module_path,
    std::vector<unsigned char>& info, uint32_t& status) {
    if (!plugin_id || g_plugins.find(plugin_id) != g_plugins.end()) {
        status = StatusInvalidMessage;
        return false;
    }
    WorkerLog("Loading legacy x86 plugin module %s.", module_path.c_str());
    SetLastError(ERROR_SUCCESS);
    HMODULE module = LoadLibraryExA(module_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) {
        const DWORD load_error = GetLastError();
        char error_text[512]{};
        const DWORD error_text_length = load_error
            ? FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, load_error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                error_text, static_cast<DWORD>(sizeof(error_text)), nullptr)
            : 0;
        if (error_text_length != 0) {
            while (error_text[0] &&
                (error_text[strlen(error_text) - 1] == 13 ||
                 error_text[strlen(error_text) - 1] == 10))
                error_text[strlen(error_text) - 1] = 0;
        }
        WorkerLog("LoadLibraryExA failed for legacy x86 plugin %s (Win32 error %lu / 0x%08lX%s%s).",
            module_path.c_str(), load_error, load_error,
            error_text_length ? ": " : "",
            error_text_length ? error_text : "");
        status = StatusPluginLoadFailed;
        return false;
    }
    WorkerLog("LoadLibraryExA succeeded for legacy x86 plugin %s (module=%p).",
        module_path.c_str(), static_cast<void*>(module));
    auto get_version = reinterpret_cast<GetLoaderVersionFn>(
        GetProcAddress(module, "GetLoaderVersion"));
    auto get_data = reinterpret_cast<GetPluginDataFn>(
        GetProcAddress(module, "GetPluginData"));
    if (!get_version) {
        WorkerLog("Original Mod Loader plugin export missing for %s: GetLoaderVersion=0.",
            module_path.c_str());
        FreeLibrary(module);
        status = StatusMissingExport;
        return false;
    }
    if (!get_data) {
        // The original PluginInformation constructor treats GetPluginData as
        // optional. Keep the loader defaults and continue with empty callbacks.
        WorkerLog("Original Mod Loader plugin %s has no GetPluginData export; continuing with default plugin data.",
            module_path.c_str());
    }
    uint8_t major = 0, minor = 0, revision = 0;
    get_version(&major, &minor, &revision);
    if (minor < 2 || major > MODLOADER_VERSION_MAJOR ||
        (major == MODLOADER_VERSION_MAJOR && minor > MODLOADER_VERSION_MINOR)) {
        WorkerLog("Original Mod Loader plugin version rejected for %s: %u.%u.%u (worker API %u.%u).",
            module_path.c_str(), major, minor, revision,
            MODLOADER_VERSION_MAJOR, MODLOADER_VERSION_MINOR);
        FreeLibrary(module);
        status = StatusUnsupportedVersion;
        return false;
    }

    // Insert first and only then call GetPluginData. The original C++
    // wrapper stores data/interfc pointers to this exact object; moving it
    // after registration would leave those pointers dangling.
    auto inserted = g_plugins.emplace(plugin_id, PluginInstance{});
    if (!inserted.second) {
        FreeLibrary(module);
        status = StatusPluginRejected;
        return false;
    }
    PluginInstance& instance = inserted.first->second;
    instance.module = module;
    instance.module_path = module_path;
    instance.plugin = {};
    instance.plugin.pModule = module;
    instance.plugin.loader = &g_loader;
    instance.plugin.priority = 50;
    if (get_data) get_data(&instance.plugin);

    // Match the original PluginInformation constructor and LoadPlugin order:
    // GetPluginData runs first. The original x64 core later assigns its
    // normalized name, applies plugins.ini priority and validates priority
    // zero; this worker preserves the plugin's raw priority for that decision.
    // The worker sets the name for metadata callbacks, then calls
    // GetVersion/GetAuthor in the original order.
    instance.identifier = BuildPluginIdentifier(module_path);
    if (instance.identifier.empty()) {
        WorkerLog("Original Mod Loader plugin metadata rejected for %s (empty identifier).",
            module_path.c_str());
        FreeLibrary(instance.module);
        g_plugins.erase(inserted.first);
        status = StatusPluginRejected;
        return false;
    }
    instance.plugin.name = instance.identifier.c_str();

    // GetPluginData owns the plugin's initial priority. Do not read
    // plugins.ini or reject priority zero here: the original x64 Loader
    // applies its already-loaded plugins_priority map and ValidatePlugin()
    // after constructing PluginInformation, exactly as in the original core.
    // The original PluginInformation constructor calls GetPluginData first;
    // Loader::LoadPlugin sets loader-version fields immediately afterwards.
    // GetVersion/GetAuthor are deferred until the x64 core has validated the
    // plugin and synchronized any plugins.ini priority override.
    instance.plugin.major = major;
    instance.plugin.minor = minor;
    instance.plugin.revision = revision;
    WorkerLog("Original Mod Loader plugin registration metadata resolved: module=%s identifier=%s priority=%d.",
        module_path.c_str(), instance.identifier.c_str(), instance.plugin.priority);

    if (!BuildPluginInfo(instance.plugin, info)) {
        WorkerLog("Original Mod Loader plugin metadata rejected for %s (identifier=%s).",
            module_path.c_str(), instance.identifier.c_str());
        FreeLibrary(instance.module);
        g_plugins.erase(inserted.first);
        status = StatusPluginRejected;
        return false;
    }

    // Notify optional compatibility adapters after the original plugin
    // metadata is complete and before the loader can call OnStartup.
    for (HMODULE adapter : g_legacy_adapter_modules) {
        const auto on_plugin_load =
            reinterpret_cast<VCSML_LegacyAdapterPluginLoadFn>(
                GetProcAddress(adapter, VCSML_LEGACY_ADAPTER_PLUGIN_LOAD_EXPORT));
        if (on_plugin_load)
            on_plugin_load(plugin_id, module_path.c_str());
    }
    status = StatusSuccess;
    return true;
}
CallbackResult UnloadPlugin(uint64_t plugin_id) {
    // Execute() normally establishes this identity, but UnloadAllPlugins()
    // also calls UnloadPlugin during worker shutdown after the pipe loop exits.
    // Keep callbacks and cleanup host services correctly scoped in both paths.
    const uint64_t previous_plugin_id = g_active_plugin_id;
    g_active_plugin_id = plugin_id;

    CallbackResult result{};
    result.status = StatusSuccess;
    auto it = g_plugins.find(plugin_id);
    if (it == g_plugins.end()) {
        result.status = StatusPluginLoadFailed;
        g_active_plugin_id = previous_plugin_id;
        return result;
    }
    modloader::plugin& plugin = it->second.plugin;
    WorkerLog("Unloading original Mod Loader plugin %s (id=%llu, started=%u).",
        it->second.identifier.c_str(),
        static_cast<unsigned long long>(plugin_id),
        plugin.has_started ? 1u : 0u);
    if (plugin.has_started && plugin.OnShutdown)
        result.callback_result = plugin.OnShutdown(&plugin);
    plugin.has_started = 0;

    // Drain in-flight explicit plugin-scoped service calls and reject any new
    // calls from plugin-created threads before adapter/resource cleanup.
    {
        std::lock_guard<std::mutex> guard(g_plugin_host_service_mutex);
        try {
            g_unloading_plugin_ids.insert(plugin_id);
        } catch (...) {
            WorkerLog("Warning: could not record unloading plugin identity %llu.",
                static_cast<unsigned long long>(plugin_id));
        }
    }

    // Give adapters a matching cleanup point while the callback-thread plugin
    // identity is still active, so their legacy host-service calls remain valid.
    for (HMODULE adapter : g_legacy_adapter_modules) {
        const auto on_plugin_unload =
            reinterpret_cast<VCSML_LegacyAdapterPluginUnloadFn>(
                GetProcAddress(adapter, VCSML_LEGACY_ADAPTER_PLUGIN_UNLOAD_EXPORT));
        if (on_plugin_unload)
            on_plugin_unload(plugin_id);
    }

    // The host releases any overlay resources the adapter did not explicitly
    // unregister. An unavailable service is harmless for older hosts.
    uint32_t cleanup_output_size = 0;
    WorkerInvokeHostService(VCSML_LEGACY_HOST_SERVICE_PLUGIN_UNLOADED,
        nullptr, 0, nullptr, &cleanup_output_size);

    if (it->second.module) FreeLibrary(it->second.module);
    g_plugins.erase(it);
    g_active_plugin_id = previous_plugin_id;
    return result;
}
CallbackResult Execute(const RequestPayload& request, const unsigned char* trailing) {
    CallbackResult result{};
    result.status = StatusSuccess;
    auto it = g_plugins.find(request.plugin_id);
    if (it == g_plugins.end()) {
        WorkerLog("RPC operation %u referenced unknown plugin ID %llu.",
            request.operation, static_cast<unsigned long long>(request.plugin_id));
        result.status = StatusPluginLoadFailed;
        return result;
    }
    // Legacy host services invoked through the original Mod Loader API are
    // scoped to the plugin whose callback is currently executing. Keep this
    // identity thread-local: plugin-created threads must not inherit it.
    struct ActivePluginScope {
        uint64_t previous;
        explicit ActivePluginScope(uint64_t plugin_id)
            : previous(g_active_plugin_id) {
            g_active_plugin_id = plugin_id;
        }
        ~ActivePluginScope() { g_active_plugin_id = previous; }
    } active_plugin_scope(request.plugin_id);

    modloader_plugin_t& plugin = it->second.plugin;
    if (request.operation == OperationUnloadPlugin) return UnloadPlugin(request.plugin_id);
    if (request.operation == OperationStartup) {
        WorkerLog("Calling original Mod Loader OnStartup for plugin %s (module=%s, callback=%u).",
            it->second.identifier.c_str(), it->second.module_path.c_str(),
            plugin.OnStartup ? 1u : 0u);
        result.callback_result = plugin.OnStartup ? plugin.OnStartup(&plugin) : 0;
        if (result.callback_result == 0) {
            plugin.has_started = 1;
            WorkerLog("Original Mod Loader OnStartup succeeded for plugin %s (module=%s, result=%d).",
                it->second.identifier.c_str(), it->second.module_path.c_str(),
                result.callback_result);
        } else {
            WorkerLog("Original Mod Loader OnStartup rejected plugin %s (module=%s, result=%d / 0x%08lX); returning failure to the original loader for its normal UnloadPlugin path.",
                it->second.identifier.c_str(), it->second.module_path.c_str(),
                result.callback_result,
                static_cast<unsigned long>(static_cast<uint32_t>(result.callback_result)));
            // Do not unload here. Loader::StartupPlugin owns failure cleanup
            // and will call Loader::UnloadPlugin on this PluginInformation.
            // Its destructor then releases this worker plugin exactly once.
        }
        return result;
    }
    if (request.operation == OperationShutdown) {
        result.callback_result = (plugin.has_started && plugin.OnShutdown)
            ? plugin.OnShutdown(&plugin) : 0;
        plugin.has_started = 0;
        return result;
    }
    if (request.operation == OperationUpdate) {
        if (plugin.Update) plugin.Update(&plugin);
        return result;
    }
    if (request.operation == OperationSetPriority) {
        if (!trailing || request.trailing_data_size != sizeof(int32_t)) {
            result.status = StatusInvalidMessage;
            return result;
        }
        int32_t priority = 0;
        std::memcpy(&priority, trailing, sizeof(priority));
        const int32_t previous_priority = plugin.priority;
        plugin.priority = priority;
        WorkerLog("Original Mod Loader host synchronized plugin priority %d -> %d for %s.",
            previous_priority, plugin.priority, it->second.identifier.c_str());
        return result;
    }
    if (request.operation == OperationSetGameState) {
        if (!trailing || request.trailing_data_size != sizeof(GameStateRecord)) {
            WorkerLog("SetGameState rejected: invalid payload size %u.",
                request.trailing_data_size);
            result.status = StatusInvalidMessage;
            return result;
        }
        GameStateRecord state{};
        std::memcpy(&state, trailing, sizeof(state));
        if (state.has_game_started > 1 || state.has_game_loaded > 1) {
            WorkerLog("SetGameState rejected: invalid state values %u/%u.",
                state.has_game_started, state.has_game_loaded);
            result.status = StatusInvalidMessage;
            return result;
        }
        g_loader.has_game_started = state.has_game_started;
        g_loader.has_game_loaded = state.has_game_loaded;
        return result;
    }

    modloader::file file{};
    modloader::mod parent{};
    std::string path;
    if (!BuildFile(request, trailing, file, parent, path)) {
        result.status = StatusInvalidMessage;
        return result;
    }
    switch (request.operation) {
        case OperationGetBehaviour:
            result.callback_result = plugin.GetBehaviour
                ? plugin.GetBehaviour(&plugin, &file) : MODLOADER_BEHAVIOUR_NO;
            result.behaviour = file.behaviour;
            break;
        case OperationInstallFile:
            result.callback_result = plugin.InstallFile
                ? plugin.InstallFile(&plugin, &file) : 1;
            break;
        case OperationReinstallFile:
            result.callback_result = plugin.ReinstallFile
                ? plugin.ReinstallFile(&plugin, &file) : 1;
            break;
        case OperationUninstallFile:
            result.callback_result = plugin.UninstallFile
                ? plugin.UninstallFile(&plugin, &file) : 1;
            break;
        default:
            result.status = StatusInvalidMessage;
            break;
    }
    return result;
}
void UnloadAllPlugins() {
    while (!g_plugins.empty()) {
        const uint64_t id = g_plugins.begin()->first;
        UnloadPlugin(id);
    }
}

void LoadLegacyAdapters() {
    std::string adapter_directory = "vcs\\legacy-adapters";
    char configured_directory[MAX_PATH]{};
    const DWORD configured_length = GetEnvironmentVariableA(
        "VCSML_LEGACY_ADAPTER_DIR", configured_directory, MAX_PATH);
    if (configured_length > 0 && configured_length < MAX_PATH)
        adapter_directory.assign(configured_directory, configured_length);
    else if (configured_length >= MAX_PATH) {
        WorkerLog("Warning: legacy adapter directory path exceeds MAX_PATH; adapters were not loaded.");
        return;
    }

    // LOAD_WITH_ALTERED_SEARCH_PATH requires a fully qualified module path.
    // Normalize the default (worker-relative) directory and configured paths
    // alike so sibling adapter dependencies resolve consistently.
    char absolute_adapter_directory[MAX_PATH]{};
    const DWORD absolute_directory_length = GetFullPathNameA(
        adapter_directory.c_str(), MAX_PATH, absolute_adapter_directory, nullptr);
    if (!absolute_directory_length || absolute_directory_length >= MAX_PATH) {
        WorkerLog("Warning: could not resolve legacy adapter directory to an absolute path; adapters were not loaded.");
        return;
    }
    adapter_directory.assign(absolute_adapter_directory, absolute_directory_length);

    // Load dependency DLL adapters before ASI facade adapters. An ASI adapter may
    // resolve a sibling DLL from DllMain/Initialize via GetModuleHandleA.
    const char* patterns[] = {"*.dll", "*.asi"};
    for (const char* pattern : patterns) {
        const std::string search = adapter_directory + "\\" + pattern;
        WIN32_FIND_DATAA find_data{};
        HANDLE find = FindFirstFileA(search.c_str(), &find_data);
        if (find == INVALID_HANDLE_VALUE) continue;
        do {
            if ((find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                continue;
            const std::string module_path =
                adapter_directory + "\\" + find_data.cFileName;
            HMODULE module = LoadLibraryExA(
                module_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            if (!module) {
                WorkerLog("Warning: could not load legacy adapter module %s (error %lu).",
                    module_path.c_str(), GetLastError());
                continue;
            }
            const auto initialize = reinterpret_cast<VCSML_LegacyAdapterInitializeFn>(
                GetProcAddress(module, VCSML_LEGACY_ADAPTER_INITIALIZE_EXPORT));
            if (!initialize) {
                // A DLL without the adapter entry point is a dependency module,
                // not an adapter. Keep it resident so later ASI facades can
                // resolve it by import or GetModuleHandleA/GetProcAddress.
                if (std::strcmp(pattern, "*.dll") == 0) {
                    g_legacy_adapter_modules.push_back(module);
                    WorkerLog("Loaded legacy x86 adapter dependency %s.",
                        module_path.c_str());
                    continue;
                }
                WorkerLog("Warning: legacy ASI adapter %s has no %s export.",
                    module_path.c_str(), VCSML_LEGACY_ADAPTER_INITIALIZE_EXPORT);
                FreeLibrary(module);
                continue;
            }
            if (initialize(&g_legacy_host_api) != 0) {
                WorkerLog("Warning: legacy module adapter %s rejected the host API.",
                    module_path.c_str());
                FreeLibrary(module);
                continue;
            }
            g_legacy_adapter_modules.push_back(module);
            WorkerLog("Loaded legacy x86 module adapter %s.", module_path.c_str());
        } while (FindNextFileA(find, &find_data));
        FindClose(find);
    }
}

void UnloadLegacyAdapters() {
    for (auto it = g_legacy_adapter_modules.rbegin();
        it != g_legacy_adapter_modules.rend(); ++it)
        FreeLibrary(*it);
    g_legacy_adapter_modules.clear();
}

int Run(const std::string& pipe_name, const std::string& game_root,
    const std::string& plugin_directory, const std::string& common_app_data,
    const std::string& local_app_data, const std::string& log_file, bool log_enabled) {
    if (pipe_name.empty() || game_root.empty() || plugin_directory.empty()) return 2;
    if (!SetCurrentDirectoryA(plugin_directory.c_str())) return 3;
    for (int attempt = 0; attempt < 200; ++attempt) {
        g_pipe = CreateFileA(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY) Sleep(25);
        else WaitNamedPipeA(pipe_name.c_str(), 100);
    }
    if (g_pipe == INVALID_HANDLE_VALUE) return 4;
    DWORD pipe_mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    if (!SetNamedPipeHandleState(g_pipe, &pipe_mode, nullptr, nullptr)) {
        const DWORD error = GetLastError();
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        WorkerLog("Could not enable nonblocking legacy IPC (error %lu).", error);
        return 5;
    }

    g_log_enabled = log_enabled && !log_file.empty();
    if (g_log_enabled) {
        g_log_file = CreateFileA(log_file.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_log_file == INVALID_HANDLE_VALUE) {
            OutputDebugStringA("[MolidumLader legacy x86 plugin] Could not open Mod Loader log file.\n");
            g_log_enabled = false;
        }
    }
    g_loader = {};
    g_loader._rsvc = reinterpret_cast<const char*>(&g_legacy_host_api);
    g_loader.gamepath = game_root.c_str();
    g_loader.commonappdata = common_app_data.c_str();
    g_loader.localappdata = local_app_data.c_str();
    g_loader.Log = &WorkerLog;
    g_loader.vLog = &WorkerVLog;
    g_loader.Error = &WorkerError;
    g_loader.CreateSharedData = &WorkerCreateSharedData;
    g_loader.DeleteSharedData = &WorkerDeleteSharedData;
    g_loader.FindSharedData = &WorkerFindSharedData;

    // Start the single-owner reader before adapter initialization. Adapter
    // Initialize exports may synchronously call host services through the
    // original loader's optional VCS extension; without the reader, those
    // calls wait for a response that no worker thread can receive.
    {
        std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
        g_pipe_reader_stopped = false;
        InterlockedExchange(&g_pipe_reader_stop_requested, 0);
        g_incoming_pipe_requests.clear();
        g_pending_host_responses.clear();
    }
    g_pipe_reader_thread = CreateThread(
        nullptr, 0, &PipeReaderThread, nullptr, 0, nullptr);
    if (!g_pipe_reader_thread) {
        WorkerLog("Could not start the single-owner IPC reader (error %lu).",
            GetLastError());
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 5;
    }
    WorkerLog("Single-owner IPC reader started.");

    // Keep the original Mod Loader lifecycle: adapter dependencies/facades
    // are resident before the first legacy plugin's GetPluginData/OnStartup.
    // The IPC reader is already live so adapter initialization can safely use
    // the optional host-service extension.
    LoadLegacyAdapters();
    WorkerLog("Legacy adapters initialized: %llu module(s).",
        static_cast<unsigned long long>(g_legacy_adapter_modules.size()));

    for (;;) {
        IncomingPipeRequest message{};
        {
            std::unique_lock<std::mutex> lock(g_pipe_dispatch_mutex);
            g_pipe_request_available.wait(lock, []() {
                return !g_incoming_pipe_requests.empty() || g_pipe_reader_stopped;
            });
            if (g_incoming_pipe_requests.empty()) break;
            message = std::move(g_incoming_pipe_requests.front());
            g_incoming_pipe_requests.pop_front();
        }
        const MessageHeader& header = message.header;
        const std::vector<unsigned char>& payload = message.payload;
        if (header.payload_size < sizeof(RequestPayload) ||
            payload.size() != header.payload_size) {
            WorkerLog("Main dispatcher rejected request payload (id=%llu size=%u).",
                static_cast<unsigned long long>(header.request_id),
                header.payload_size);
            break;
        }
        RequestPayload request{};
        std::memcpy(&request, payload.data(), sizeof(request));
        if (!ValidateRequest(request, header.payload_size)) {
            WorkerLog("Main dispatcher rejected request (id=%llu operation=%u size=%u).",
                static_cast<unsigned long long>(header.request_id),
                request.operation, header.payload_size);
            break;
        }
        const unsigned char* trailing = payload.data() + sizeof(RequestPayload);
        WorkerLog("Main dispatcher received request id=%llu operation=%u plugin=%llu.",
            static_cast<unsigned long long>(header.request_id), request.operation,
            static_cast<unsigned long long>(request.plugin_id));

        if (request.operation == OperationLoadPlugin) {
            WorkerLog("LoadPlugin dispatch entered (id=%llu trailing=%u payload=%u).",
                static_cast<unsigned long long>(header.request_id),
                request.trailing_data_size, header.payload_size);
            const std::string module_path(
                reinterpret_cast<const char*>(trailing),
                static_cast<size_t>(request.trailing_data_size));
            WorkerLog("LoadPlugin module path decoded (%llu bytes).",
                static_cast<unsigned long long>(module_path.size()));
            const uint64_t previous_plugin_id = g_active_plugin_id;
            g_active_plugin_id = header.request_id;
            uint32_t status = StatusSuccess;
            std::vector<unsigned char> info;
            WorkerLog("Loading original Mod Loader plugin id=%llu path=%s.",
                static_cast<unsigned long long>(header.request_id), module_path.c_str());
            const bool load_succeeded = module_path.find('\0') == std::string::npos &&
                LoadPlugin(header.request_id, module_path, info, status);
            WorkerLog("Plugin load returned success=%u status=%u metadata=%u bytes.",
                load_succeeded ? 1u : 0u, status,
                static_cast<unsigned>(info.size()));
            g_active_plugin_id = previous_plugin_id;
            if (!load_succeeded) {
                CallbackResult failure{};
                failure.status = module_path.find('\0') != std::string::npos
                    ? StatusInvalidMessage : status;
                if (!SendResponse(header, &failure, sizeof(failure))) break;
            } else if (!SendResponse(header, info.data(), static_cast<uint32_t>(info.size()))) {
                break;
            }
            continue;
        }

        if (request.operation == OperationGetMetadata) {
            const uint64_t previous_plugin_id = g_active_plugin_id;
            g_active_plugin_id = request.plugin_id;
            uint32_t status = StatusSuccess;
            std::vector<unsigned char> metadata;
            const bool metadata_succeeded = BuildPluginMetadataResponse(
                request.plugin_id, metadata, status);
            g_active_plugin_id = previous_plugin_id;
            if (!metadata_succeeded) {
                CallbackResult failure{};
                failure.status = status;
                if (!SendResponse(header, &failure, sizeof(failure))) break;
            } else if (!SendResponse(header, metadata.data(),
                    static_cast<uint32_t>(metadata.size()))) {
                break;
            }
            continue;
        }

        // Execute/BuildFile receives the complete file-record-plus-path block.
        // Passing only the path suffix makes the worker decode path bytes as a FileRecord.
        const uint64_t previous_plugin_id = g_active_plugin_id;
        g_active_plugin_id = request.plugin_id;
        CallbackResult result = Execute(request,
            request.trailing_data_size ? trailing : nullptr);
        g_active_plugin_id = previous_plugin_id;
        if (!SendResponse(header, &result, sizeof(result))) break;
    }

    // The host has ended the IPC session (normally after its explicit
    // OperationShutdown callbacks). Do not issue plugin-unloaded notifications
    // or adapter cleanup RPCs while unloading modules locally: the host closes
    // this pipe as part of worker teardown and owns process-exit overlay cleanup.
    InterlockedExchange(&g_worker_session_closing, 1);
    UnloadAllPlugins();
    UnloadLegacyAdapters();
    if (g_pipe_reader_thread) {
        // Stop the reader cooperatively before cancelling synchronous I/O.
        // ReadExact/WriteExact observe this flag between nonblocking pipe polls,
        // so the thread must exit before its shared pipe/log state is released.
        InterlockedExchange(&g_pipe_reader_stop_requested, 1);
        CancelSynchronousIo(g_pipe_reader_thread);
        const DWORD reader_wait = WaitForSingleObject(g_pipe_reader_thread, 5000);
        if (reader_wait != WAIT_OBJECT_0) {
            WorkerLog("IPC reader did not terminate after cancellation (wait=0x%08lX); terminating the isolated worker without releasing shared state.",
                static_cast<unsigned long>(reader_wait));
            TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
            return static_cast<int>(ERROR_TIMEOUT);
        }
        CloseHandle(g_pipe_reader_thread);
        g_pipe_reader_thread = nullptr;
    }
    {
        std::lock_guard<std::mutex> guard(g_pipe_dispatch_mutex);
        g_pending_host_responses.clear();
        g_incoming_pipe_requests.clear();
    }
    g_shared_data.clear();
    if (g_pipe != INVALID_HANDLE_VALUE) CloseHandle(g_pipe);
    if (g_log_file != INVALID_HANDLE_VALUE) CloseHandle(g_log_file);
    g_pipe = INVALID_HANDLE_VALUE;
    g_log_file = INVALID_HANDLE_VALUE;
    return 0;
}
} // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    std::string pipe_name, game_root, plugin_directory;
    std::string common_app_data, local_app_data, log_file;
    bool log_enabled = false;
    for (int i = 1; i + 1 < argc; ++i) {
        const std::wstring key = argv[i];
        if (key == L"--pipe") pipe_name = WideToAnsi(argv[++i]);
        else if (key == L"--game-root") game_root = WideToAnsi(argv[++i]);
        else if (key == L"--plugin-dir") plugin_directory = WideToAnsi(argv[++i]);
        else if (key == L"--common-app-data") common_app_data = WideToAnsi(argv[++i]);
        else if (key == L"--local-app-data") local_app_data = WideToAnsi(argv[++i]);
        else if (key == L"--log-file") log_file = WideToAnsi(argv[++i]);
        else if (key == L"--log-enabled") log_enabled = (argv[++i] == std::wstring(L"1"));
    }
    LocalFree(argv);
    return Run(pipe_name, game_root, plugin_directory,
        common_app_data, local_app_data, log_file, log_enabled);
}
