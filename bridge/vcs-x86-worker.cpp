#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <Windows.h>
#include <shellapi.h>
#include <modloader/vcs_x64/module_path.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "bridge_protocol.hpp"

namespace {

using namespace vcsml_bridge;

bool IsCleoModulePath(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    return dot != std::string::npos && _stricmp(path.c_str() + dot, ".cleo") == 0;
}

HANDLE g_pipe = INVALID_HANDLE_VALUE;
SRWLOCK g_pipe_lock = SRWLOCK_INIT;
uint32_t g_request_id = 1;
HMODULE g_module = nullptr;
std::string g_module_path;
VCSML_BridgeTickFn g_tick = nullptr;
VCSML_BridgeShutdownFn g_shutdown = nullptr;

bool ReadExact(HANDLE handle, void* data, DWORD size) {
    auto* cursor = static_cast<unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!ReadFile(handle, cursor + total, size - total, &read, nullptr) || read == 0)
            return false;
        total += read;
    }
    return true;
}

bool WriteExact(HANDLE handle, const void* data, DWORD size) {
    const auto* cursor = static_cast<const unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD written = 0;
        if (!WriteFile(handle, cursor + total, size - total, &written, nullptr) || written == 0)
            return false;
        total += written;
    }
    return true;
}

bool SendMessage(uint32_t type, const void* payload, uint32_t payload_size,
                 std::vector<unsigned char>& response) {
    AcquireSRWLockExclusive(&g_pipe_lock);
    struct PipeLockGuard {
        ~PipeLockGuard() { ReleaseSRWLockExclusive(&g_pipe_lock); }
    } guard;

    if (g_pipe == INVALID_HANDLE_VALUE || payload_size > VCSML_BRIDGE_MAX_MESSAGE)
        return false;

    MessageHeader header{};
    header.magic = kMagic;
    header.version = kVersion;
    header.type = type;
    header.payload_size = payload_size;
    header.request_id = g_request_id++;

    if (!WriteExact(g_pipe, &header, sizeof(header)) ||
        (payload_size && !WriteExact(g_pipe, payload, payload_size)))
        return false;

    MessageHeader reply{};
    if (!ReadExact(g_pipe, &reply, sizeof(reply)) ||
        reply.magic != kMagic || reply.version != kVersion ||
        reply.type != (type | kResponseBit) ||
        reply.request_id != header.request_id ||
        reply.payload_size > VCSML_BRIDGE_MAX_MESSAGE)
        return false;

    response.resize(reply.payload_size);
    return reply.payload_size == 0 ||
        ReadExact(g_pipe, response.data(), reply.payload_size);
}

void __cdecl HostLog(const char* message) {
    if (!message) return;
    const size_t length = std::min<std::size_t>(std::strlen(message), 4096);
    std::vector<unsigned char> ignored;
    SendMessage(Log, message, static_cast<uint32_t>(length + 1), ignored);
}

uint32_t __cdecl HostGetGameRoot(char* buffer, uint32_t buffer_size) {
    if (!buffer || buffer_size == 0) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetGameRoot, nullptr, 0, response) || response.empty())
        return 0;

    const size_t count = std::min<std::size_t>(buffer_size - 1, response.size() - 1);
    std::memcpy(buffer, response.data(), count);
    buffer[count] = '\0';
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostReadGameFile(const char* relative_path, void* buffer,
                                  uint32_t buffer_size) {
    if (!relative_path || !buffer || buffer_size == 0) return 0;
    const size_t length = std::strlen(relative_path);
    if (length == 0 || length >= 1024) return 0;

    std::vector<unsigned char> response;
    if (!SendMessage(ReadGameFile, relative_path,
                     static_cast<uint32_t>(length + 1), response))
        return 0;

    const size_t count = std::min<std::size_t>(buffer_size, response.size());
    if (count) std::memcpy(buffer, response.data(), count);
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostResolveGameFilePath(const char* relative_path,
                                         char* output_path,
                                         uint32_t output_capacity) {
    if (!relative_path || !output_path || output_capacity == 0) return 0;
    const size_t length = std::strlen(relative_path);
    if (length == 0 || length >= 1024) return 0;

    std::vector<unsigned char> response;
    if (!SendMessage(ResolveGameFilePath, relative_path,
            static_cast<uint32_t>(length + 1), response) ||
        response.empty() || response.back() != 0 ||
        response.size() > output_capacity)
        return 0;

    std::memcpy(output_path, response.data(), response.size());
    return static_cast<uint32_t>(response.size() - 1);
}

FARPROC FindBridgeExport(HMODULE module, const char* name) {
    FARPROC result = GetProcAddress(module, name);
    if (result) return result;

    // MSVC x86 decorates __cdecl C exports with a leading underscore.
    std::string decorated("_");
    decorated += name;
    return GetProcAddress(module, decorated.c_str());
}

uint32_t __cdecl HostGetModulePath(char* buffer, uint32_t buffer_size) {
    if (!buffer || buffer_size == 0) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetModulePath, nullptr, 0, response) || response.empty())
        return 0;
    const size_t count = std::min<std::size_t>(buffer_size - 1, response.size() - 1);
    std::memcpy(buffer, response.data(), count);
    buffer[count] = '\0';
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostReadModuleFile(const char* relative_path, void* buffer,
                                    uint32_t buffer_size) {
    if (!relative_path || !buffer || buffer_size == 0) return 0;
    const size_t length = std::strlen(relative_path);
    if (length == 0 || length >= 1024) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(ReadModuleFile, relative_path,
                     static_cast<uint32_t>(length + 1), response))
        return 0;
    const size_t count = std::min<std::size_t>(buffer_size, response.size());
    if (count) std::memcpy(buffer, response.data(), count);
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostWriteModuleFile(const char* relative_path,
                                     const void* buffer, uint32_t data_size) {
    if (!relative_path || (data_size && !buffer)) return 0;
    const size_t path_size = std::strlen(relative_path);
    if (path_size == 0 || path_size >= 1024 ||
        data_size > VCSML_BRIDGE_MAX_MESSAGE - path_size - 1)
        return 0;
    std::vector<unsigned char> payload(path_size + 1 + data_size);
    std::memcpy(payload.data(), relative_path, path_size + 1);
    if (data_size) std::memcpy(payload.data() + path_size + 1, buffer, data_size);
    std::vector<unsigned char> response;
    if (!SendMessage(WriteModuleFile, payload.data(),
            static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;
    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? data_size : 0;
}

uint32_t __cdecl HostGetModuleInfo(const char* module_name,
                                     uint64_t* base_address, uint64_t* image_size) {
    if (!module_name || !module_name[0] || !base_address || !image_size ||
        std::strlen(module_name) >= 1024)
        return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetModuleInfo, module_name,
            static_cast<uint32_t>(std::strlen(module_name) + 1), response) ||
        response.size() != sizeof(MainModuleInfo))
        return 0;
    MainModuleInfo info{};
    std::memcpy(&info, response.data(), sizeof(info));
    *base_address = info.base_address;
    *image_size = info.image_size;
    return 1;
}

uint32_t __cdecl HostReadModuleMemory(uint64_t module_base, uint64_t address,
                                      void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > VCSML_BRIDGE_MAX_MESSAGE) return 0;
    ModuleMemoryRequest request{module_base, address, size};
    std::vector<unsigned char> response;
    if (!SendMessage(ReadModuleMemory, &request, sizeof(request), response) ||
        response.size() != size)
        return 0;
    std::memcpy(buffer, response.data(), size);
    return size;
}


uint32_t __cdecl HostQueryProcessMemory(
    uint64_t address, VCSML_BridgeMemoryInfo* info) {
    if (!info) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(vcsml_bridge::QueryProcessMemory, &address, sizeof(address), response) ||
        response.size() != sizeof(*info))
        return 0;
    std::memcpy(info, response.data(), sizeof(*info));
    return 1;
}

uint32_t __cdecl HostReadProcessMemory(
    uint64_t address, void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > VCSML_BRIDGE_MAX_MESSAGE) return 0;
    MemoryRequest request{address, size};
    std::vector<unsigned char> response;
    if (!SendMessage(vcsml_bridge::ReadProcessMemory, &request, sizeof(request), response) ||
        response.size() != size)
        return 0;
    std::memcpy(buffer, response.data(), size);
    return size;
}

uint32_t __cdecl HostWriteProcessMemory(
    uint64_t address, const void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > 4096 ||
        size > VCSML_BRIDGE_MAX_MESSAGE - sizeof(MemoryRequest))
        return 0;
    MemoryRequest request{address, size};
    std::vector<unsigned char> payload(sizeof(request) + size);
    std::memcpy(payload.data(), &request, sizeof(request));
    std::memcpy(payload.data() + sizeof(request), buffer, size);
    std::vector<unsigned char> response;
    if (!SendMessage(vcsml_bridge::WriteProcessMemory, payload.data(),
            static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;
    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? size : 0;
}

uint32_t __cdecl HostWriteModuleMemory(uint64_t module_base, uint64_t address,
                                       const void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > 4096 ||
        size > VCSML_BRIDGE_MAX_MESSAGE - sizeof(ModuleMemoryRequest))
        return 0;
    ModuleMemoryRequest request{module_base, address, size};
    std::vector<unsigned char> payload(sizeof(request) + size);
    std::memcpy(payload.data(), &request, sizeof(request));
    std::memcpy(payload.data() + sizeof(request), buffer, size);
    std::vector<unsigned char> response;
    if (!SendMessage(WriteModuleMemory, payload.data(),
            static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;
    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? size : 0;
}

uint32_t __cdecl HostGetMainModuleInfo(uint64_t* base_address, uint64_t* image_size) {
    if (!base_address || !image_size) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetMainModuleInfo, nullptr, 0, response) ||
        response.size() != sizeof(MainModuleInfo))
        return 0;

    MainModuleInfo info{};
    std::memcpy(&info, response.data(), sizeof(info));
    *base_address = info.base_address;
    *image_size = info.image_size;
    return 1;
}

uint32_t __cdecl HostReadMainMemory(uint64_t address, void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > VCSML_BRIDGE_MAX_MESSAGE) return 0;
    MemoryRequest request{address, size};
    std::vector<unsigned char> response;
    if (!SendMessage(ReadMainMemory, &request, sizeof(request), response) ||
        response.size() != size)
        return 0;
    std::memcpy(buffer, response.data(), size);
    return size;
}

uint32_t __cdecl HostWriteMainMemory(uint64_t address, const void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > 4096 ||
        size > VCSML_BRIDGE_MAX_MESSAGE - sizeof(MemoryRequest))
        return 0;

    MemoryRequest request{address, size};
    std::vector<unsigned char> payload(sizeof(request) + size);
    std::memcpy(payload.data(), &request, sizeof(request));
    std::memcpy(payload.data() + sizeof(request), buffer, size);

    std::vector<unsigned char> response;
    if (!SendMessage(WriteMainMemory, payload.data(),
        static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;

    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? size : 0;
}

bool ProbeBridgeExports(const char* path) {
    HMODULE probe = LoadLibraryExA(path, nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!probe) return false;

    const bool valid =
        FindBridgeExport(probe, VCSML_BRIDGE_EXPORT_INITIALIZE) != nullptr &&
        FindBridgeExport(probe, VCSML_BRIDGE_EXPORT_TICK) != nullptr &&
        FindBridgeExport(probe, VCSML_BRIDGE_EXPORT_SHUTDOWN) != nullptr;

    FreeLibrary(probe);
    return valid;
}

int Run(const char* pipe_name, const char* module_path) {
    if (!pipe_name || !module_path) return 10;
    g_module_path = module_path;
    const size_t module_separator = g_module_path.find_last_of("\\/");
    if (module_separator == std::string::npos) return 16;
    const std::string module_directory = g_module_path.substr(0, module_separator);
    const std::string translation_directory =
        vcsml_module_path::TranslationDirectory(
            g_module_path, !IsCleoModulePath(g_module_path));
    if (module_directory.empty() || translation_directory.empty() ||
        !SetCurrentDirectoryA(module_directory.c_str()))
        return 16;

    g_pipe = CreateFileA(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_pipe == INVALID_HANDLE_VALUE) return 11;

    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(g_pipe, &mode, nullptr, nullptr);

    std::vector<unsigned char> ignored;
    if (!SendMessage(Hello, module_path,
                     static_cast<uint32_t>(std::strlen(module_path) + 1), ignored)) {
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 12;
    }

    const auto send_ready_error = [&ignored](uint32_t error) {
        return SendMessage(Ready, &error, sizeof(error), ignored);
    };

    if (!ProbeBridgeExports(module_path)) {
        send_ready_error(ERROR_PROC_NOT_FOUND);
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 13;
    }

    g_module = LoadLibraryExA(module_path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_module) {
        send_ready_error(GetLastError());
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 14;
    }

    auto initialize = reinterpret_cast<VCSML_BridgeInitializeFn>(
        FindBridgeExport(g_module, VCSML_BRIDGE_EXPORT_INITIALIZE));
    g_tick = reinterpret_cast<VCSML_BridgeTickFn>(
        FindBridgeExport(g_module, VCSML_BRIDGE_EXPORT_TICK));
    g_shutdown = reinterpret_cast<VCSML_BridgeShutdownFn>(
        FindBridgeExport(g_module, VCSML_BRIDGE_EXPORT_SHUTDOWN));

    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.log = &HostLog;
    host.read_game_file = &HostReadGameFile;
    host.get_game_root = &HostGetGameRoot;
    host.get_main_module_info = &HostGetMainModuleInfo;
    host.read_main_memory = &HostReadMainMemory;
    host.write_main_memory = &HostWriteMainMemory;
    host.get_module_path = &HostGetModulePath;
    host.read_module_file = &HostReadModuleFile;
    host.write_module_file = &HostWriteModuleFile;
    host.get_module_info = &HostGetModuleInfo;
    host.read_module_memory = &HostReadModuleMemory;
    host.write_module_memory = &HostWriteModuleMemory;
    host.query_process_memory = &HostQueryProcessMemory;
    host.read_process_memory = &HostReadProcessMemory;
    host.write_process_memory = &HostWriteProcessMemory;
    host.resolve_game_file_path = &HostResolveGameFilePath;

    bool initialize_called = false;
    int init_result = 0;
    if (!SetCurrentDirectoryA(translation_directory.c_str())) {
        const DWORD error = GetLastError();
        init_result = static_cast<int>(error ? error : ERROR_PATH_NOT_FOUND);
    } else {
        initialize_called = true;
        init_result = initialize(&host);
    }
    const uint32_t ready_payload = static_cast<uint32_t>(init_result);
    if (!SendMessage(Ready, &ready_payload, sizeof(ready_payload), ignored) ||
        init_result != 0) {
        if (initialize_called && g_shutdown) g_shutdown();
        FreeLibrary(g_module);
        g_module = nullptr;
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 15;
    }

    bool running = true;
    while (running) {
        DWORD available = 0;
        if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available >= sizeof(MessageHeader)) {
            MessageHeader command{};
            if (!ReadExact(g_pipe, &command, sizeof(command)) ||
                command.magic != kMagic || command.version != kVersion ||
                command.type != Shutdown || command.payload_size != 0)
                break;
            running = false;
            continue;
        }
        if (g_tick) g_tick();
        Sleep(16);
    }

    if (g_shutdown) g_shutdown();
    if (g_module) FreeLibrary(g_module);
    g_module = nullptr;
    CloseHandle(g_pipe);
    g_pipe = INVALID_HANDLE_VALUE;
    return 0;
}

} // namespace

int main() {
    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv_w) return 2;

    std::string pipe_name;
    std::string module_path;
    auto to_ansi = [](const wchar_t* value) {
        if (!value) return std::string();
        const int required = WideCharToMultiByte(CP_ACP, 0, value, -1, nullptr, 0, nullptr, nullptr);
        if (required <= 1) return std::string();
        std::string result(static_cast<size_t>(required), '\0');
        WideCharToMultiByte(CP_ACP, 0, value, -1, &result[0], required, nullptr, nullptr);
        result.resize(static_cast<size_t>(required - 1));
        return result;
    };

    for (int i = 1; i + 1 < argc; ++i) {
        const std::wstring arg = argv_w[i];
        if (arg == L"--pipe") pipe_name = to_ansi(argv_w[++i]);
        else if (arg == L"--module") module_path = to_ansi(argv_w[++i]);
    }
    LocalFree(argv_w);

    return Run(pipe_name.c_str(), module_path.c_str());
}
