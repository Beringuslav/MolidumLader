#define _CRT_SECURE_NO_WARNINGS
#include <Windows.h>
#include <modloader/vcs_bridge/bridge_protocol.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>
#include <modloader/vcs_bridge/overlay_draw_list.hpp>
#include <modloader/vcs_bridge/overlay_api.hpp>
#include <modloader/vcs_bridge/entity_api.hpp>
#include <modloader/vcs_x64/module_path.hpp>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <cstring>
#include <cwchar>
#include <io.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <string>

extern "C" __declspec(dllimport) HRESULT WINAPI D3DXCreateTextureFromFileA(
    void* device, LPCSTR path, void* texture);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DXCompileShaderFromFileA(
    LPCSTR path, const void* defines, void* include, LPCSTR entry,
    LPCSTR target, DWORD flags, void* shader, void* errors, void* constants);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DXLoadMeshFromXA(
    LPCSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DXLoadMeshFromXW(
    LPCWSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DXSaveSurfaceToFileA(
    LPCSTR path, DWORD format, void* surface, const void* palette, const void* rect);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DXSaveSurfaceToFileW(
    LPCWSTR path, DWORD format, void* surface, const void* palette, const void* rect);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DCompileFromFile(
    LPCWSTR path, const void* defines, void* include, LPCSTR entry_point,
    LPCSTR target, UINT flags1, UINT flags2, void* code, void* errors);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DReadFileToBlob(
    LPCWSTR path, void* blob);
extern "C" __declspec(dllimport) HRESULT WINAPI D3DWriteBlobToFile(
    void* blob, LPCWSTR path, BOOL overwrite);
extern "C" __declspec(dllimport) DWORD WINAPI BASS_MusicLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD flags, DWORD frequency);
extern "C" __declspec(dllimport) DWORD WINAPI BASS_SampleLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD max, DWORD flags);
extern "C" __declspec(dllimport) DWORD WINAPI BASS_StreamCreateFile(
    BOOL memory, const void* file, ULONGLONG offset,
    ULONGLONG length, DWORD flags);

static const VCSML_BridgeHostAPI* g_host = nullptr;
static unsigned g_ticks = 0;
static char g_game_root[MAX_PATH] = {};
static char g_module_path[MAX_PATH] = {};
static bool g_init_translation_directory_active = false;
static bool g_entity_rpc_validation_pending = false;
static volatile LONG g_callback_probe_completed = 0;
static uint64_t g_callback_registration_token = 0;
static HANDLE g_callback_probe_entered_event = nullptr;
static volatile LONG g_callback_unregister_result = -1;
static volatile LONG g_remote_hook_callback_completed = 0;
static HANDLE g_remote_hook_callback_event = nullptr;
static uint32_t g_remote_hook_callback_result = 0;

// Typed memory-write services are intentionally dispatched on the confirmed
// VCS render/game thread. BridgeInitialize runs before the first Present, so
// retain the validated image identities and run this integration probe from
// BridgeTick after the host has had time to confirm its dispatcher owner.
static bool g_typed_memory_validation_pending = false;
static uint32_t g_typed_memory_validation_attempts = 0;
static uint64_t g_typed_memory_image_base = 0;
static uint64_t g_typed_memory_kernel_base = 0;
static unsigned char g_typed_memory_signature[2] = {};

struct ConcurrentRpcProbe {
    char expected_root[MAX_PATH] = {};
    volatile LONG failures = 0;
};

DWORD WINAPI ConcurrentRpcProbeThread(void* parameter) {
    auto* probe = static_cast<ConcurrentRpcProbe*>(parameter);
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        char root[MAX_PATH] = {};
        if (!g_host || !g_host->get_game_root(root,
                static_cast<uint32_t>(sizeof(root))) ||
            _stricmp(root, probe->expected_root) != 0) {
            InterlockedIncrement(&probe->failures);
            break;
        }
    }
    return 0;
}

bool VerifyConcurrentRpcCalls() {
    const DWORD thread_count = 8;
    ConcurrentRpcProbe probe{};
    strncpy_s(probe.expected_root, sizeof(probe.expected_root),
        g_game_root, _TRUNCATE);
    HANDLE threads[8] = {};
    DWORD created = 0;
    for (; created < thread_count; ++created) {
        threads[created] = CreateThread(nullptr, 0,
            ConcurrentRpcProbeThread, &probe, 0, nullptr);
        if (!threads[created]) break;
    }
    if (created != thread_count) {
        if (created) WaitForMultipleObjects(created, threads, TRUE, 35000);
        for (DWORD i = 0; i < created; ++i) CloseHandle(threads[i]);
        return false;
    }
    // SendRpcMessage has a 30-second per-call bound. Allow its first failed
    // request to unwind, then join every thread before module teardown.
    const DWORD wait = WaitForMultipleObjects(thread_count, threads, TRUE, 35000);
    for (DWORD i = 0; i < thread_count; ++i) CloseHandle(threads[i]);
    return wait == WAIT_OBJECT_0 &&
        InterlockedCompareExchange(&probe.failures, 0, 0) == 0;
}

struct ScopedCurrentDirectory {
    char previous[MAX_PATH] = {};
    bool valid = false;

    ScopedCurrentDirectory() {
        const DWORD length = GetCurrentDirectoryA(
            static_cast<DWORD>(sizeof(previous)), previous);
        valid = length != 0 && length < sizeof(previous);
    }

    bool Set(const char* path) {
        return valid && path && SetCurrentDirectoryA(path) != FALSE;
    }

    ~ScopedCurrentDirectory() {
        if (valid) SetCurrentDirectoryA(previous);
    }
};

bool IsCurrentDirectoryPath(const char* expected_path) {
    if (!expected_path || !expected_path[0]) return false;

    const DWORD current_length = GetCurrentDirectoryA(0, nullptr);
    if (!current_length) return false;
    std::string current_directory(current_length, '\0');
    const DWORD copied = GetCurrentDirectoryA(
        current_length, &current_directory[0]);
    if (!copied || copied >= current_length) return false;
    current_directory.resize(copied);

    // Windows may canonicalize repeated separators when setting the worker's
    // current directory. Compare canonical absolute paths rather than their
    // original textual spellings.
    std::string expected_full, current_full;
    std::string expected_normalized, current_normalized;
    if (!vcsml_module_path::FullPathA(expected_path, expected_full) ||
        !vcsml_module_path::FullPathA(current_directory, current_full) ||
        !vcsml_module_path::NormalizeAbsolutePathA(
            expected_full, expected_normalized) ||
        !vcsml_module_path::NormalizeAbsolutePathA(
            current_full, current_normalized))
        return false;

    while (expected_normalized.size() > 3 &&
        expected_normalized.back() == '\\')
        expected_normalized.pop_back();
    while (current_normalized.size() > 3 &&
        current_normalized.back() == '\\')
        current_normalized.pop_back();
    return _stricmp(
        current_normalized.c_str(), expected_normalized.c_str()) == 0;
}

bool IsSpecialTranslationParent(const char* module_path) {
    if (!module_path) return false;
    const char* file_separator = std::strrchr(module_path, '\\');
    const char* alternate_separator = std::strrchr(module_path, '/');
    if (!file_separator || (alternate_separator && alternate_separator > file_separator))
        file_separator = alternate_separator;
    if (!file_separator) return false;

    const char* parent_start = file_separator;
    while (parent_start > module_path &&
        parent_start[-1] != '\\' && parent_start[-1] != '/')
        --parent_start;
    const std::size_t parent_length =
        static_cast<std::size_t>(file_separator - parent_start);
    return (parent_length == 7 &&
            _strnicmp(parent_start, "scripts", parent_length) == 0) ||
        (parent_length == 7 &&
            _strnicmp(parent_start, "plugins", parent_length) == 0) ||
        (parent_length == 3 &&
            _strnicmp(parent_start, "mss", parent_length) == 0);
}

bool IsCurrentDirectoryTranslationDirectory(const char* module_path) {
    if (!module_path || !module_path[0]) return false;
    char expected[MAX_PATH] = {};
    strncpy_s(expected, module_path, _TRUNCATE);
    char* separator = std::strrchr(expected, '\\');
    char* alternate = std::strrchr(expected, '/');
    if (!separator || (alternate && alternate > separator)) separator = alternate;
    if (!separator) return false;
    *separator = '\0';

    const char* directory_name = std::strrchr(expected, '\\');
    if (!directory_name) directory_name = std::strrchr(expected, '/');
    directory_name = directory_name ? directory_name + 1 : expected;
    if (_stricmp(directory_name, "scripts") == 0 ||
        _stricmp(directory_name, "plugins") == 0 ||
        _stricmp(directory_name, "mss") == 0)
        return IsCurrentDirectoryPath(g_game_root);
    return IsCurrentDirectoryPath(expected);
}

bool IsCurrentDirectoryGameRoot() {
    char current_directory[MAX_PATH] = {};
    const DWORD current_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(current_directory)), current_directory);
    if (!current_length || current_length >= sizeof(current_directory)) return false;
    size_t root_length = std::strlen(g_game_root);
    while (root_length > 3 &&
        (g_game_root[root_length - 1] == '\\' || g_game_root[root_length - 1] == '/'))
        g_game_root[--root_length] = '\0';
    return _stricmp(current_directory, g_game_root) == 0;
}

bool VerifyLoadedDependency(HMODULE module, const std::string& expected_path) {
    if (!module) {
        const DWORD error = GetLastError();
        if (g_host && g_host->log) {
            char message[160] = {};
            std::snprintf(message, sizeof(message),
                "bridge sample: dependency LoadLibrary returned null (error=%lu)",
                static_cast<unsigned long>(error));
            g_host->log(message);
        }
        return false;
    }
    char loaded_path[32768] = {};
    char normalized_loaded_path[32768] = {};
    char normalized_expected_path[32768] = {};
    const DWORD loaded_length = GetModuleFileNameA(
        module, loaded_path, static_cast<DWORD>(sizeof(loaded_path)));
    const DWORD loaded_full_length = loaded_length
        ? GetFullPathNameA(loaded_path,
            static_cast<DWORD>(sizeof(normalized_loaded_path)),
            normalized_loaded_path, nullptr) : 0;
    const DWORD expected_full_length = GetFullPathNameA(
        expected_path.c_str(), static_cast<DWORD>(sizeof(normalized_expected_path)),
        normalized_expected_path, nullptr);
    if (!loaded_length || loaded_length >= sizeof(loaded_path) ||
        !loaded_full_length || loaded_full_length >= sizeof(normalized_loaded_path) ||
        !expected_full_length || expected_full_length >= sizeof(normalized_expected_path) ||
        _stricmp(normalized_loaded_path, normalized_expected_path) != 0) {
        if (g_host && g_host->log) {
            char message[1024] = {};
            std::snprintf(message, sizeof(message),
                "bridge sample: dependency path mismatch (loaded='%s', expected='%s')",
                normalized_loaded_path, normalized_expected_path);
            g_host->log(message);
        }
        FreeLibrary(module);
        return false;
    }
    using DependencyProbe = unsigned char (__cdecl *)();
    auto probe = reinterpret_cast<DependencyProbe>(
        GetProcAddress(module, "VCSML_BridgeDependencyProbe"));
    if (!probe) {
        if (g_host && g_host->log)
            g_host->log("bridge sample: dependency probe export was not found");
        FreeLibrary(module);
        return false;
    }
    const unsigned char probe_byte = probe();
    if (probe_byte != 'm' && g_host && g_host->log) {
        char message[160] = {};
        std::snprintf(message, sizeof(message),
            "bridge sample: dependency probe returned 0x%02X, expected 0x6D",
            static_cast<unsigned>(probe_byte));
        g_host->log(message);
    }
    FreeLibrary(module);
    return probe_byte == 'm';
}

DWORD WINAPI CallbackUnregisterProbeThread(void*) {
    if (!g_callback_probe_entered_event ||
        WaitForSingleObject(g_callback_probe_entered_event, 5000) != WAIT_OBJECT_0) {
        InterlockedExchange(&g_callback_unregister_result, 0);
        return 1;
    }
    const bool unregistered = g_host && g_host->unregister_callback &&
        g_host->unregister_callback(0xB3B3u, g_callback_registration_token) != 0;
    InterlockedExchange(&g_callback_unregister_result, unregistered ? 1 : 0);
    return unregistered ? 0u : 1u;
}

int __cdecl BridgeCallbackRegistrationProbe(
    uint32_t callback_id, const void* arguments, uint32_t arguments_size,
    void* result, uint32_t result_capacity, uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (callback_id != 0xB3B3u || !arguments ||
        arguments_size != sizeof(vcsml_bridge::rpc::ValueHeader) +
            sizeof(uint32_t) || !result || !result_size)
        return 0;
    vcsml_bridge::rpc::ValueHeader marker_value{};
    std::memcpy(&marker_value, arguments, sizeof(marker_value));
    if (marker_value.field_id != 1 ||
        marker_value.value_type != vcsml_bridge::rpc::ValueUInt32 ||
        marker_value.flags != vcsml_bridge::rpc::ValueFlagNone ||
        marker_value.value_size != sizeof(uint32_t))
        return 0;
    uint32_t marker = 0;
    std::memcpy(&marker,
        static_cast<const unsigned char*>(arguments) + sizeof(marker_value),
        sizeof(marker));
    if (marker != vcsml_bridge::rpc::CallbackEventReadGameFileRequest || !g_host || !g_host->get_game_root ||
        !g_host->unregister_callback || g_callback_registration_token == 0)
        return 0;
    // Unregistering the callback from its own executor must fail immediately;
    // otherwise the callback would wait for itself to become idle.
    if (g_host->unregister_callback(
            callback_id, g_callback_registration_token) != 0)
        return 0;
    if (!g_callback_probe_entered_event || !SetEvent(g_callback_probe_entered_event))
        return 0;
    char root[MAX_PATH] = {};
    if (!g_host->get_game_root(root, sizeof(root)) ||
        _stricmp(root, g_game_root) != 0)
        return 0;
    const uint32_t length = static_cast<uint32_t>(std::strlen(root));
    const uint32_t encoded_size = static_cast<uint32_t>(
        sizeof(vcsml_bridge::rpc::ValueHeader)) + length;
    if (encoded_size > result_capacity) return 0;
    // Keep the callback active long enough for the independent plugin thread
    // to issue unregister; the host must acknowledge removal while this call
    // is still in flight, and the worker must wait for this callback to drain.
    Sleep(250);
    vcsml_bridge::rpc::ValueHeader root_value{};
    root_value.field_id = 1;
    root_value.value_type = vcsml_bridge::rpc::ValueUtf8;
    root_value.value_size = length;
    std::memcpy(result, &root_value, sizeof(root_value));
    std::memcpy(static_cast<unsigned char*>(result) + sizeof(root_value),
        root, length);
    *result_size = encoded_size;
    InterlockedExchange(&g_callback_probe_completed, 1);
    return 1;
}

int __cdecl BridgeRemoteHookCallbackProbe(
    uint32_t callback_id, const void* arguments, uint32_t arguments_size,
    void*, uint32_t, uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (callback_id != 0xB4B4u || !arguments ||
        !result_size || !g_host || !g_host->get_game_root ||
        !g_remote_hook_callback_event ||
        !vcsml_bridge::rpc::ValidateHookCallbackArguments(
            vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::kHookSignatureVersion,
            vcsml_bridge::rpc::HookPolicyAfter, arguments, arguments_size))
        return 0;

    const auto* bytes = static_cast<const unsigned char*>(arguments);
    uint32_t phase = 0;
    std::memcpy(&phase, bytes + sizeof(vcsml_bridge::rpc::ValueHeader),
        sizeof(phase));
    if (phase != vcsml_bridge::rpc::HookCallbackPhaseAfter)
        return 0;

    // A hook notification is fire-and-forget, but the callback must still be
    // able to issue an independent nested RPC without blocking the x64 hook.
    char root[MAX_PATH] = {};
    if (!g_host->get_game_root(root, sizeof(root)) ||
        _stricmp(root, g_game_root) != 0)
        return 0;

    InterlockedExchange(&g_remote_hook_callback_completed, 1);
    return SetEvent(g_remote_hook_callback_event) ? 1 : 0;
}


bool FindTypedResultField(
    const void* data, uint32_t data_size, uint16_t expected_count,
    uint32_t field_id, uint16_t expected_type,
    const unsigned char*& value, uint32_t& value_size) {
    value = nullptr;
    value_size = 0;
    if (!vcsml_bridge::rpc::ValidateValueSequence(
            data, data_size, expected_count))
        return false;
    const auto* bytes = static_cast<const unsigned char*>(data);
    uint32_t offset = 0;
    uint32_t expected_field_id = 1;
    bool found = false;
    while (offset < data_size) {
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
    return found && offset == data_size;
}


void AppendTypedArgument(
    unsigned char* output, uint32_t& offset, uint32_t field_id,
    uint16_t value_type, const void* value, uint32_t value_size) {
    vcsml_bridge::rpc::ValueHeader header{};
    header.field_id = field_id;
    header.value_type = value_type;
    header.value_size = value_size;
    std::memcpy(output + offset, &header, sizeof(header));
    offset += static_cast<uint32_t>(sizeof(header));
    if (value_size) {
        std::memcpy(output + offset, value, value_size);
        offset += value_size;
    }
}

bool TestTypedMemoryServices(
    const VCSML_BridgeHostAPI* host, uint64_t image_base,
    uint64_t module_base, const unsigned char signature[2]) {
    unsigned char arguments[128] = {};
    unsigned char result[128] = {};
    uint32_t argument_size = 0;
    uint32_t result_size = 0;
    const unsigned char* value = nullptr;
    uint32_t value_size = 0;

    AppendTypedArgument(arguments, argument_size, 1,
        vcsml_bridge::rpc::ValueUInt64, &image_base, sizeof(image_base));
    if (!host->invoke_service(vcsml_bridge::rpc::ServiceQueryProcessMemory,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 1,
            arguments, argument_size, 5, result, sizeof(result), &result_size))
        return false;
    VCSML_BridgeMemoryInfo legacy_info{};
    if (!host->query_process_memory(image_base, &legacy_info))
        return false;
    uint64_t typed_base = 0;
    uint64_t typed_region_size = 0;
    uint32_t typed_state = 0;
    uint32_t typed_protect = 0;
    uint32_t typed_type = 0;
    if (!FindTypedResultField(result, result_size, 5, 1,
            vcsml_bridge::rpc::ValueUInt64, value, value_size) ||
        value_size != sizeof(typed_base))
        return false;
    std::memcpy(&typed_base, value, sizeof(typed_base));
    if (!FindTypedResultField(result, result_size, 5, 2,
            vcsml_bridge::rpc::ValueUInt64, value, value_size) ||
        value_size != sizeof(typed_region_size))
        return false;
    std::memcpy(&typed_region_size, value, sizeof(typed_region_size));
    if (!FindTypedResultField(result, result_size, 5, 3,
            vcsml_bridge::rpc::ValueUInt32, value, value_size) ||
        value_size != sizeof(typed_state))
        return false;
    std::memcpy(&typed_state, value, sizeof(typed_state));
    if (!FindTypedResultField(result, result_size, 5, 4,
            vcsml_bridge::rpc::ValueUInt32, value, value_size) ||
        value_size != sizeof(typed_protect))
        return false;
    std::memcpy(&typed_protect, value, sizeof(typed_protect));
    if (!FindTypedResultField(result, result_size, 5, 5,
            vcsml_bridge::rpc::ValueUInt32, value, value_size) ||
        value_size != sizeof(typed_type))
        return false;
    std::memcpy(&typed_type, value, sizeof(typed_type));
    if (typed_base != legacy_info.base_address ||
        typed_region_size != legacy_info.region_size ||
        typed_state != legacy_info.state ||
        typed_protect != legacy_info.protect ||
        typed_type != legacy_info.type)
        return false;

    const uint32_t read_size = 2;
    argument_size = 0;
    AppendTypedArgument(arguments, argument_size, 1,
        vcsml_bridge::rpc::ValueUInt64, &image_base, sizeof(image_base));
    AppendTypedArgument(arguments, argument_size, 2,
        vcsml_bridge::rpc::ValueUInt32, &read_size, sizeof(read_size));
    result_size = 0;
    if (!host->invoke_service(vcsml_bridge::rpc::ServiceReadMainMemory,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 2,
            arguments, argument_size, 1, result, sizeof(result), &result_size) ||
        !FindTypedResultField(result, result_size, 1, 1,
            vcsml_bridge::rpc::ValueBytes, value, value_size) ||
        value_size != read_size || std::memcmp(value, signature, read_size) != 0)
        return false;

    argument_size = 0;
    AppendTypedArgument(arguments, argument_size, 1,
        vcsml_bridge::rpc::ValueUInt64, &image_base, sizeof(image_base));
    AppendTypedArgument(arguments, argument_size, 2,
        vcsml_bridge::rpc::ValueBytes, signature, read_size);
    result_size = 0;
    if (!host->invoke_service(vcsml_bridge::rpc::ServiceWriteMainMemory,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 2,
            arguments, argument_size, 1, result, sizeof(result), &result_size) ||
        !FindTypedResultField(result, result_size, 1, 1,
            vcsml_bridge::rpc::ValueUInt32, value, value_size) ||
        value_size != sizeof(uint32_t))
        return false;
    uint32_t written = 0;
    std::memcpy(&written, value, sizeof(written));
    if (written != read_size) return false;

    argument_size = 0;
    AppendTypedArgument(arguments, argument_size, 1,
        vcsml_bridge::rpc::ValueUInt64, &image_base, sizeof(image_base));
    AppendTypedArgument(arguments, argument_size, 2,
        vcsml_bridge::rpc::ValueUInt32, &read_size, sizeof(read_size));
    result_size = 0;
    if (!host->invoke_service(vcsml_bridge::rpc::ServiceReadProcessMemory,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 2,
            arguments, argument_size, 1, result, sizeof(result), &result_size) ||
        !FindTypedResultField(result, result_size, 1, 1,
            vcsml_bridge::rpc::ValueBytes, value, value_size) ||
        value_size != read_size || std::memcmp(value, signature, read_size) != 0)
        return false;

    argument_size = 0;
    AppendTypedArgument(arguments, argument_size, 1,
        vcsml_bridge::rpc::ValueUInt64, &image_base, sizeof(image_base));
    AppendTypedArgument(arguments, argument_size, 2,
        vcsml_bridge::rpc::ValueBytes, signature, read_size);
    result_size = 0;
    if (!host->invoke_service(vcsml_bridge::rpc::ServiceWriteProcessMemory,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 2,
            arguments, argument_size, 1, result, sizeof(result), &result_size) ||
        !FindTypedResultField(result, result_size, 1, 1,
            vcsml_bridge::rpc::ValueUInt32, value, value_size) ||
        value_size != sizeof(uint32_t))
        return false;
    std::memcpy(&written, value, sizeof(written));
    if (written != read_size) return false;

    argument_size = 0;
    AppendTypedArgument(arguments, argument_size, 1,
        vcsml_bridge::rpc::ValueUInt64, &module_base, sizeof(module_base));
    AppendTypedArgument(arguments, argument_size, 2,
        vcsml_bridge::rpc::ValueUInt64, &module_base, sizeof(module_base));
    AppendTypedArgument(arguments, argument_size, 3,
        vcsml_bridge::rpc::ValueUInt32, &read_size, sizeof(read_size));
    result_size = 0;
    if (!host->invoke_service(vcsml_bridge::rpc::ServiceReadModuleMemory,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 3,
            arguments, argument_size, 1, result, sizeof(result), &result_size) ||
        !FindTypedResultField(result, result_size, 1, 1,
            vcsml_bridge::rpc::ValueBytes, value, value_size) ||
        value_size != read_size || value[0] != 'M' || value[1] != 'Z')
        return false;

    argument_size = 0;
    AppendTypedArgument(arguments, argument_size, 1,
        vcsml_bridge::rpc::ValueUInt64, &module_base, sizeof(module_base));
    AppendTypedArgument(arguments, argument_size, 2,
        vcsml_bridge::rpc::ValueUInt64, &module_base, sizeof(module_base));
    AppendTypedArgument(arguments, argument_size, 3,
        vcsml_bridge::rpc::ValueBytes, signature, read_size);
    result_size = 0;
    if (!host->invoke_service(vcsml_bridge::rpc::ServiceWriteModuleMemory,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 3,
            arguments, argument_size, 1, result, sizeof(result), &result_size) ||
        !FindTypedResultField(result, result_size, 1, 1,
            vcsml_bridge::rpc::ValueUInt32, value, value_size) ||
        value_size != sizeof(uint32_t))
        return false;
    std::memcpy(&written, value, sizeof(written));
    return written == read_size;
}

enum class EntityRpcValidationResult {
    Unavailable,
    Success,
    InvalidFixture
};

EntityRpcValidationResult ValidateEntitySemanticRpc() {
    if (!g_host) return EntityRpcValidationResult::Unavailable;
    VCSML_EntitySnapshotEntry entities[4]{};
    uint32_t entities_written = 0;
    uint32_t next_cursor = 0;
    if (!VCSML_EntityEnumerate(g_host, 0, 4, entities, 4,
            &entities_written, &next_cursor))
        return EntityRpcValidationResult::Unavailable;
    if (entities_written > 4)
        return EntityRpcValidationResult::InvalidFixture;

    uint32_t validated_entities = 0;
    for (uint32_t i = 0; i < entities_written; ++i) {
        const bool fixture_entity =
            entities[i].handle == 0x1122334455667788ull ||
            entities[i].handle == 0x8877665544332211ull;
        if (entities[i].handle == 0 ||
            entities[i].kind == VCSML_ENTITY_KIND_UNKNOWN) {
            if (fixture_entity) return EntityRpcValidationResult::InvalidFixture;
            continue;
        }
        bool duplicate = false;
        for (uint32_t previous = 0; previous < i; ++previous) {
            if (entities[previous].handle == entities[i].handle) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            if (fixture_entity) return EntityRpcValidationResult::InvalidFixture;
            continue;
        }

        VCSML_EntityKind entity_kind = VCSML_ENTITY_KIND_UNKNOWN;
        int32_t entity_model_index = -1;
        if (!VCSML_EntityGetBasicInfo(g_host, entities[i].handle,
                &entity_kind, &entity_model_index) ||
            entity_kind != entities[i].kind) {
            if (fixture_entity) return EntityRpcValidationResult::InvalidFixture;
            continue;
        }

        VCSML_EntityVector3 entity_position{};
        VCSML_EntityTransform entity_transform{};
        if (!VCSML_EntityGetPosition(g_host, entities[i].handle,
                &entity_position) ||
            !VCSML_EntityGetTransform(g_host, entities[i].handle,
                &entity_transform)) {
            if (fixture_entity) return EntityRpcValidationResult::InvalidFixture;
            continue;
        }

        const float values[15] = {
            entity_position.x, entity_position.y, entity_position.z,
            entity_transform.basis_right.x,
            entity_transform.basis_right.y,
            entity_transform.basis_right.z,
            entity_transform.basis_up.x,
            entity_transform.basis_up.y,
            entity_transform.basis_up.z,
            entity_transform.basis_at.x,
            entity_transform.basis_at.y,
            entity_transform.basis_at.z,
            entity_transform.position.x,
            entity_transform.position.y,
            entity_transform.position.z
        };
        bool finite = true;
        for (float value : values)
            if (!std::isfinite(value)) finite = false;
        if (!finite) {
            if (fixture_entity) return EntityRpcValidationResult::InvalidFixture;
            continue;
        }

        // The IPC host fixture uses two fixed opaque handles and deterministic
        // values. Real target handles are checked only for valid decoded floats.
        if (fixture_entity &&
            (entity_position.x != 12.5f ||
             entity_position.y != -34.25f ||
             entity_position.z != 56.75f ||
             entity_transform.basis_right.x != 1.0f ||
             entity_transform.basis_up.y != 1.0f ||
             entity_transform.basis_at.z != 1.0f ||
             entity_transform.position.x != 12.5f ||
             entity_transform.position.y != -34.25f ||
             entity_transform.position.z != 56.75f))
            return EntityRpcValidationResult::InvalidFixture;
        ++validated_entities;
    }

    if (!validated_entities)
        return EntityRpcValidationResult::Unavailable;
    g_host->log("bridge sample completed x86 entity enumeration, basic-info, position and transform RPC cycles");
    return EntityRpcValidationResult::Success;
}

extern "C" __declspec(dllexport)
int __cdecl VCSML_BridgeInitialize(const VCSML_BridgeHostAPI* host) {
    if (!host || host->size < offsetof(VCSML_BridgeHostAPI, write_process_memory) +
            sizeof(host->write_process_memory) ||
        host->abi_version != VCSML_BRIDGE_ABI_VERSION ||
        !host->log || !host->get_game_root || !host->read_game_file ||
        !host->get_main_module_info || !host->read_main_memory ||
        !host->write_main_memory || !host->get_module_path ||
        !host->read_module_file || !host->write_module_file ||
        !host->get_module_info || !host->read_module_memory ||
        !host->write_module_memory || !host->query_process_memory ||
        !host->read_process_memory || !host->write_process_memory)
        return 1;

    g_host = host;
    char root[MAX_PATH] = {};
    if (!g_host->get_game_root(root, sizeof(root))) return 2;
    size_t root_size = std::strlen(root);
    if (root_size >= sizeof(g_game_root)) root_size = sizeof(g_game_root) - 1;
    std::memcpy(g_game_root, root, root_size);
    g_game_root[root_size] = '\0';

    // Capture the module identity and verify the worker's initial translated
    // current directory before any later probe can fail. The shutdown callback
    // also runs after a failed initialization, so its diagnostic must not depend
    // on reaching the later path-translation tests below.
    if (!g_host->get_module_path(g_module_path, sizeof(g_module_path)) ||
        (!std::strstr(g_module_path, "bridge_sample_x86.dll") &&
         !std::strstr(g_module_path, "bridge_sample_x86.asi")))
        return 151;
    g_init_translation_directory_active =
        IsCurrentDirectoryTranslationDirectory(g_module_path);
    if (!g_init_translation_directory_active) {
        char current_directory[MAX_PATH] = {};
        const DWORD current_length = GetCurrentDirectoryA(
            static_cast<DWORD>(sizeof(current_directory)), current_directory);
        const std::string expected_directory =
            vcsml_module_path::TranslationDirectory(g_module_path, true);
        char message[1024] = {};
        std::snprintf(message, sizeof(message),
            "bridge sample: module CWD mismatch (expected='%s', actual='%s')",
            expected_directory.c_str(),
            current_length && current_length < sizeof(current_directory)
                ? current_directory : "<unavailable>");
        g_host->log(message);
        return 152;
    }

    if (!VerifyConcurrentRpcCalls()) return 120;

    const bool invoke_service_present =
        host->size >= offsetof(VCSML_BridgeHostAPI, invoke_service) +
            sizeof(host->invoke_service) && host->invoke_service;
    const bool remote_hooks_fields_present =
        host->size >= offsetof(VCSML_BridgeHostAPI, unregister_hook) +
            sizeof(host->unregister_hook);
    if (remote_hooks_fields_present &&
        ((host->register_hook == nullptr) != (host->unregister_hook == nullptr)))
        return 22;
    // The host may expose the optional hook API only after RPC feature
    // negotiation. The actual x64 IAT hook manager is covered by its native
    // tests; this x86 fixture only verifies ABI-tail consistency here.

    if (invoke_service_present) {
        char cancel_test_flag[8] = {};
        const bool expect_rpc_cancel = GetEnvironmentVariableA(
            "VCSML_BRIDGE_TEST_EXPECT_RPC_CANCEL", cancel_test_flag,
            static_cast<DWORD>(sizeof(cancel_test_flag))) != 0;
        unsigned char service_result[sizeof(vcsml_bridge::rpc::ValueHeader) + MAX_PATH] = {};
        uint32_t service_result_size = 0;
        const bool service_succeeded = host->invoke_service(
            vcsml_bridge::rpc::ServiceGetGameRoot,
            vcsml_bridge::rpc::kServiceDescriptorVersion, 0,
            nullptr, 0, 1, service_result, sizeof(service_result),
            &service_result_size);
        if (expect_rpc_cancel) {
            if (service_succeeded)
                return 129;
        } else {
            if (!service_succeeded ||
                !vcsml_bridge::rpc::ValidateValueSequence(
                    service_result, service_result_size, 1) ||
                service_result_size < sizeof(vcsml_bridge::rpc::ValueHeader))
                return 127;
            vcsml_bridge::rpc::ValueHeader service_root_value{};
            std::memcpy(&service_root_value, service_result, sizeof(service_root_value));
            if (service_root_value.field_id != 1 ||
                service_root_value.value_type != vcsml_bridge::rpc::ValueUtf8 ||
                service_root_value.value_size != service_result_size -
                    sizeof(vcsml_bridge::rpc::ValueHeader) ||
                service_root_value.value_size != std::strlen(g_game_root) ||
                std::memcmp(service_result + sizeof(service_root_value),
                    g_game_root, service_root_value.value_size) != 0)
                return 128;
        }
    }

    if (invoke_service_present) {
        const char read_path[] = "bridge_probe.txt";
        vcsml_bridge::rpc::ValueHeader read_argument{};
        read_argument.field_id = 1;
        read_argument.value_type = vcsml_bridge::rpc::ValueUtf8;
        read_argument.value_size = sizeof(read_path) - 1;
        unsigned char read_arguments[sizeof(read_argument) + sizeof(read_path) - 1] = {};
        std::memcpy(read_arguments, &read_argument, sizeof(read_argument));
        std::memcpy(read_arguments + sizeof(read_argument),
            read_path, sizeof(read_path) - 1);
        unsigned char read_result[sizeof(vcsml_bridge::rpc::ValueHeader) + 64] = {};
        uint32_t read_result_size = 0;
        if (!host->invoke_service(vcsml_bridge::rpc::ServiceReadGameFile,
                vcsml_bridge::rpc::kServiceDescriptorVersion, 1,
                read_arguments, sizeof(read_arguments), 1,
                read_result, sizeof(read_result), &read_result_size))
            return 148;
        if (!vcsml_bridge::rpc::ValidateValueSequence(
                read_result, read_result_size, 1))
            return 149;
        if (read_result_size < sizeof(vcsml_bridge::rpc::ValueHeader))
            return 150;
        vcsml_bridge::rpc::ValueHeader read_value{};
        std::memcpy(&read_value, read_result, sizeof(read_value));
        const char expected_file[] = "bridge-test-ok";
        if (read_value.field_id != 1 ||
            read_value.value_type != vcsml_bridge::rpc::ValueBytes ||
            read_value.value_size != read_result_size -
                sizeof(vcsml_bridge::rpc::ValueHeader) ||
            read_value.value_size != sizeof(expected_file) - 1 ||
            std::memcmp(read_result + sizeof(read_value),
                expected_file, sizeof(expected_file) - 1) != 0)
            return 132;
    }


    if (invoke_service_present) {
        unsigned char module_info_result[
            2u * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t))] = {};
        uint32_t module_info_result_size = 0;
        const unsigned char* base_value = nullptr;
        const unsigned char* image_size_value = nullptr;
        uint32_t base_value_size = 0;
        uint32_t image_size_value_size = 0;
        uint64_t typed_base = 0;
        uint64_t typed_image_size = 0;
        uint64_t legacy_base = 0;
        uint64_t legacy_image_size = 0;
        if (!host->invoke_service(vcsml_bridge::rpc::ServiceGetMainModuleInfo,
                vcsml_bridge::rpc::kServiceDescriptorVersion, 0,
                nullptr, 0, 2, module_info_result, sizeof(module_info_result),
                &module_info_result_size) ||
            !FindTypedResultField(module_info_result, module_info_result_size,
                2, 1, vcsml_bridge::rpc::ValueUInt64,
                base_value, base_value_size) ||
            base_value_size != sizeof(typed_base) ||
            !FindTypedResultField(module_info_result, module_info_result_size,
                2, 2, vcsml_bridge::rpc::ValueUInt64,
                image_size_value, image_size_value_size) ||
            image_size_value_size != sizeof(typed_image_size) ||
            !g_host->get_main_module_info(&legacy_base, &legacy_image_size))
            return 138;
        std::memcpy(&typed_base, base_value, sizeof(typed_base));
        std::memcpy(&typed_image_size, image_size_value, sizeof(typed_image_size));
        if (typed_base != legacy_base || typed_image_size != legacy_image_size)
            return 139;
    }

    if (invoke_service_present) {
        char legacy_module_path[MAX_PATH] = {};
        if (!g_host->get_module_path(legacy_module_path, sizeof(legacy_module_path)))
            return 140;
        unsigned char module_path_result[
            sizeof(vcsml_bridge::rpc::ValueHeader) + MAX_PATH] = {};
        uint32_t module_path_result_size = 0;
        const unsigned char* path_value = nullptr;
        uint32_t path_value_size = 0;
        if (!host->invoke_service(vcsml_bridge::rpc::ServiceGetModulePath,
                vcsml_bridge::rpc::kServiceDescriptorVersion, 0,
                nullptr, 0, 1, module_path_result, sizeof(module_path_result),
                &module_path_result_size) ||
            !FindTypedResultField(module_path_result, module_path_result_size,
                1, 1, vcsml_bridge::rpc::ValueUtf8,
                path_value, path_value_size) ||
            path_value_size != std::strlen(legacy_module_path) ||
            std::memcmp(path_value, legacy_module_path, path_value_size) != 0)
            return 141;
    }

    if (invoke_service_present) {
        const char module_name[] = "kernel32.dll";
        vcsml_bridge::rpc::ValueHeader module_argument{};
        module_argument.field_id = 1;
        module_argument.value_type = vcsml_bridge::rpc::ValueUtf8;
        module_argument.value_size = sizeof(module_name) - 1;
        unsigned char module_arguments[
            sizeof(module_argument) + sizeof(module_name) - 1] = {};
        std::memcpy(module_arguments, &module_argument, sizeof(module_argument));
        std::memcpy(module_arguments + sizeof(module_argument),
            module_name, sizeof(module_name) - 1);
        unsigned char module_info_result[
            2u * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t))] = {};
        uint32_t module_info_result_size = 0;
        const unsigned char* base_value = nullptr;
        const unsigned char* size_value = nullptr;
        uint32_t base_value_size = 0;
        uint32_t size_value_size = 0;
        uint64_t typed_base = 0;
        uint64_t typed_size = 0;
        uint64_t legacy_base = 0;
        uint64_t legacy_size = 0;
        if (!host->invoke_service(vcsml_bridge::rpc::ServiceGetModuleInfo,
                vcsml_bridge::rpc::kServiceDescriptorVersion, 1,
                module_arguments, sizeof(module_arguments), 2,
                module_info_result, sizeof(module_info_result),
                &module_info_result_size) ||
            !FindTypedResultField(module_info_result, module_info_result_size,
                2, 1, vcsml_bridge::rpc::ValueUInt64,
                base_value, base_value_size) || base_value_size != sizeof(typed_base) ||
            !FindTypedResultField(module_info_result, module_info_result_size,
                2, 2, vcsml_bridge::rpc::ValueUInt64,
                size_value, size_value_size) || size_value_size != sizeof(typed_size) ||
            !g_host->get_module_info(module_name, &legacy_base, &legacy_size))
            return 142;
        std::memcpy(&typed_base, base_value, sizeof(typed_base));
        std::memcpy(&typed_size, size_value, sizeof(typed_size));
        if (typed_base != legacy_base || typed_size != legacy_size)
            return 143;
    }

    if (invoke_service_present) {
        const char module_file_path[] = "bridge_module_probe.txt";
        vcsml_bridge::rpc::ValueHeader path_argument{};
        path_argument.field_id = 1;
        path_argument.value_type = vcsml_bridge::rpc::ValueUtf8;
        path_argument.value_size = sizeof(module_file_path) - 1;
        unsigned char arguments[
            sizeof(path_argument) + sizeof(module_file_path) - 1] = {};
        std::memcpy(arguments, &path_argument, sizeof(path_argument));
        std::memcpy(arguments + sizeof(path_argument),
            module_file_path, sizeof(module_file_path) - 1);
        unsigned char result[sizeof(vcsml_bridge::rpc::ValueHeader) + 64] = {};
        uint32_t result_size = 0;
        const unsigned char* file_value = nullptr;
        uint32_t file_value_size = 0;
        const char expected[] = "module-local-ok";
        if (!host->invoke_service(vcsml_bridge::rpc::ServiceReadModuleFile,
                vcsml_bridge::rpc::kServiceDescriptorVersion, 1,
                arguments, sizeof(arguments), 1, result, sizeof(result),
                &result_size) ||
            !FindTypedResultField(result, result_size, 1, 1,
                vcsml_bridge::rpc::ValueBytes, file_value, file_value_size) ||
            file_value_size != sizeof(expected) - 1 ||
            std::memcmp(file_value, expected, sizeof(expected) - 1) != 0)
            return 144;
    }

    if (invoke_service_present) {
        const char module_file_path[] = "bridge_typed_write_probe.txt";
        const char contents[] = "typed-module-write-ok";
        vcsml_bridge::rpc::ValueHeader path_argument{};
        path_argument.field_id = 1;
        path_argument.value_type = vcsml_bridge::rpc::ValueUtf8;
        path_argument.value_size = sizeof(module_file_path) - 1;
        vcsml_bridge::rpc::ValueHeader data_argument{};
        data_argument.field_id = 2;
        data_argument.value_type = vcsml_bridge::rpc::ValueBytes;
        data_argument.value_size = sizeof(contents) - 1;
        unsigned char arguments[
            sizeof(path_argument) + sizeof(module_file_path) - 1 +
            sizeof(data_argument) + sizeof(contents) - 1] = {};
        std::size_t offset = 0;
        std::memcpy(arguments + offset, &path_argument, sizeof(path_argument));
        offset += sizeof(path_argument);
        std::memcpy(arguments + offset, module_file_path, sizeof(module_file_path) - 1);
        offset += sizeof(module_file_path) - 1;
        std::memcpy(arguments + offset, &data_argument, sizeof(data_argument));
        offset += sizeof(data_argument);
        std::memcpy(arguments + offset, contents, sizeof(contents) - 1);
        unsigned char result[sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint32_t)] = {};
        uint32_t result_size = 0;
        const unsigned char* written_value = nullptr;
        uint32_t written_value_size = 0;
        uint32_t written = 0;
        if (!host->invoke_service(vcsml_bridge::rpc::ServiceWriteModuleFile,
                vcsml_bridge::rpc::kServiceDescriptorVersion, 2,
                arguments, sizeof(arguments), 1, result, sizeof(result),
                &result_size) ||
            !FindTypedResultField(result, result_size, 1, 1,
                vcsml_bridge::rpc::ValueUInt32,
                written_value, written_value_size) ||
            written_value_size != sizeof(written))
            return 145;
        std::memcpy(&written, written_value, sizeof(written));
        char readback[64] = {};
        if (written != sizeof(contents) - 1 ||
            g_host->read_module_file(module_file_path, readback,
                sizeof(readback)) != sizeof(contents) - 1 ||
            std::memcmp(readback, contents, sizeof(contents) - 1) != 0)
            return 146;
    }

    const bool callback_api_present =
        host->size >= offsetof(VCSML_BridgeHostAPI, unregister_callback) +
            sizeof(host->unregister_callback);
    if (callback_api_present &&
        ((host->register_callback == nullptr) !=
            (host->unregister_callback == nullptr)))
        return 121;

    // Callback execution is exercised by the dedicated RPC IPC host, which
    // advertises FeatureCallbacks and sends a correlated EVENT. The production
    // host must leave these optional entries null until it has a real event
    // source; registration-only support is not reported as callback support.
    uint64_t callback_token = 0;
    const bool callback_api_available = callback_api_present &&
        host->register_callback && host->unregister_callback;
    char file_data[64] = {};
    if (callback_api_available &&
        (!host->register_callback(0xB3B3u,
            vcsml_bridge::rpc::CallbackFlagOnGameFileRead,
            static_cast<uint32_t>(sizeof(vcsml_bridge::rpc::ValueHeader) +
                sizeof(uint32_t)),
            &BridgeCallbackRegistrationProbe, &callback_token) || callback_token == 0))
        return 122;
    if (callback_api_available) {
        g_callback_registration_token = callback_token;
        g_callback_probe_entered_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_callback_probe_entered_event) return 123;
        HANDLE unregister_thread = CreateThread(nullptr, 0,
            CallbackUnregisterProbeThread, nullptr, 0, nullptr);
        if (!unregister_thread) {
            CloseHandle(g_callback_probe_entered_event);
            g_callback_probe_entered_event = nullptr;
            return 124;
        }

        const uint32_t file_size = g_host->read_game_file(
            "bridge_probe.txt", file_data, sizeof(file_data));
        const DWORD unregister_wait = WaitForSingleObject(unregister_thread, 5000);
        CloseHandle(unregister_thread);
        CloseHandle(g_callback_probe_entered_event);
        g_callback_probe_entered_event = nullptr;
        if (unregister_wait != WAIT_OBJECT_0 ||
            InterlockedCompareExchange(&g_callback_unregister_result, -1, -1) != 1)
            return 125;
        const char expected[] = "bridge-test-ok";
        if (file_size != sizeof(expected) - 1 ||
            std::memcmp(file_data, expected, sizeof(expected) - 1) != 0)
            return 3;
        if (InterlockedCompareExchange(&g_callback_probe_completed, 0, 0) != 1)
            return 126;
    } else {
        const uint32_t file_size = g_host->read_game_file(
            "bridge_probe.txt", file_data, sizeof(file_data));
        const char expected[] = "bridge-test-ok";
        if (file_size != sizeof(expected) - 1 ||
            std::memcmp(file_data, expected, sizeof(expected) - 1) != 0)
            return 3;
    }

    const bool remote_hook_api_present =
        host->size >= offsetof(VCSML_BridgeHostAPI, unregister_hook) +
            sizeof(host->unregister_hook);
    if (remote_hook_api_present &&
        ((host->register_hook == nullptr) != (host->unregister_hook == nullptr)))
        return 133;
    if (remote_hook_api_present && host->register_hook && host->unregister_hook) {
        const uint32_t callback_argument_capacity = static_cast<uint32_t>(
            2u * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint32_t)));
        uint64_t remote_callback_token = 0;
        g_remote_hook_callback_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_remote_hook_callback_event) return 134;
        if (!host->register_callback ||
            !host->register_callback(0xB4B4u,
                vcsml_bridge::rpc::CallbackFlagDropIfBusy,
                callback_argument_capacity, &BridgeRemoteHookCallbackProbe,
                &remote_callback_token) || remote_callback_token == 0) {
            CloseHandle(g_remote_hook_callback_event);
            g_remote_hook_callback_event = nullptr;
            return 135;
        }

        uint64_t remote_hook_token = 0;
        // In the game, std.vcsasi.dll is a separate loaded module and
        // provides a known GetTickCount IAT import. The native integration
        // harness compiles the host into its own executable, so use @main
        // there when the plugin DLL is not present.
        // Resolve the actual host module before choosing the IAT target; log any fallback.
        const char* hook_target_module = "@main";
        uint64_t host_module_base = 0;
        uint64_t host_module_size = 0;
        if (!host->get_module_info) {
            g_host->log("bridge sample: get_module_info is unavailable; using @main for the remote-hook fixture");
        } else if (!host->get_module_info("std.vcsasi.dll",
                &host_module_base, &host_module_size) ||
            host_module_base == 0 || host_module_size == 0) {
            g_host->log("bridge sample: host could not resolve loaded module 'std.vcsasi.dll'; using @main for the remote-hook fixture");
        } else {
            hook_target_module = "std.vcsasi.dll";
            char target_message[192] = {};
            std::snprintf(target_message, sizeof(target_message),
                "bridge sample: remote-hook fixture target resolved to std.vcsasi.dll (base=0x%llX, size=0x%llX)",
                static_cast<unsigned long long>(host_module_base),
                static_cast<unsigned long long>(host_module_size));
            g_host->log(target_message);
        }

        const uint32_t hook_registered = host->register_hook(
            0xC4C4u, vcsml_bridge::rpc::HookKindIat,
            vcsml_bridge::rpc::HookPolicyAfter,
            vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::kHookSignatureVersion,
            hook_target_module, "kernel32.dll", "GetTickCount",
            0xB4B4u, remote_callback_token, callback_argument_capacity,
            &remote_hook_token);
        if (!hook_registered || remote_hook_token == 0) {
            host->unregister_callback(0xB4B4u, remote_callback_token);
            CloseHandle(g_remote_hook_callback_event);
            g_remote_hook_callback_event = nullptr;
            return 136;
        }

        const DWORD callback_wait = WaitForSingleObject(
            g_remote_hook_callback_event, 5000);
        const bool callback_valid = callback_wait == WAIT_OBJECT_0 &&
            InterlockedCompareExchange(
                &g_remote_hook_callback_completed, 0, 0) == 1;
        const bool hook_unregistered =
            host->unregister_hook(0xC4C4u, remote_hook_token) != 0;
        const bool callback_unregistered =
            host->unregister_callback(0xB4B4u, remote_callback_token) != 0;
        CloseHandle(g_remote_hook_callback_event);
        g_remote_hook_callback_event = nullptr;
        if (!callback_valid || !hook_unregistered || !callback_unregistered)
            return 137;
        g_host->log("bridge sample: remote IAT hook installed, callback invoked, and hook/callback unregistered successfully");
    }

    if (host->size < offsetof(VCSML_BridgeHostAPI, resolve_game_file_path) +
            sizeof(host->resolve_game_file_path) ||
        !host->resolve_game_file_path)
        return 22;
    char resolved_game_path[MAX_PATH] = {};
    if (!host->resolve_game_file_path("bridge_resolve_probe.txt",
            resolved_game_path, sizeof(resolved_game_path)) ||
        GetFileAttributesA(resolved_game_path) == INVALID_FILE_ATTRIBUTES)
        return 23;

    if (invoke_service_present) {
        const char requested_path[] = "bridge_resolve_probe.txt";
        vcsml_bridge::rpc::ValueHeader path_argument{};
        path_argument.field_id = 1;
        path_argument.value_type = vcsml_bridge::rpc::ValueUtf8;
        path_argument.value_size = sizeof(requested_path) - 1;
        unsigned char typed_arguments[sizeof(path_argument) + sizeof(requested_path) - 1] = {};
        std::memcpy(typed_arguments, &path_argument, sizeof(path_argument));
        std::memcpy(typed_arguments + sizeof(path_argument),
            requested_path, sizeof(requested_path) - 1);
        unsigned char typed_result[sizeof(vcsml_bridge::rpc::ValueHeader) + MAX_PATH] = {};
        uint32_t typed_result_size = 0;
        if (!host->invoke_service(vcsml_bridge::rpc::ServiceResolveGameFilePath,
                vcsml_bridge::rpc::kServiceDescriptorVersion, 1,
                typed_arguments, sizeof(typed_arguments), 1,
                typed_result, sizeof(typed_result), &typed_result_size) ||
            !vcsml_bridge::rpc::ValidateValueSequence(
                typed_result, typed_result_size, 1) ||
            typed_result_size < sizeof(vcsml_bridge::rpc::ValueHeader))
            return 129;
        vcsml_bridge::rpc::ValueHeader resolved_value{};
        std::memcpy(&resolved_value, typed_result, sizeof(resolved_value));
        if (resolved_value.field_id != 1 ||
            resolved_value.value_type != vcsml_bridge::rpc::ValueUtf8 ||
            resolved_value.value_size != typed_result_size -
                sizeof(vcsml_bridge::rpc::ValueHeader) ||
            resolved_value.value_size != std::strlen(resolved_game_path) ||
            std::memcmp(typed_result + sizeof(resolved_value),
                resolved_game_path, resolved_value.value_size) != 0)
            return 130;
    }

    if (GetFileAttributesA("bridge_module_probe.txt") == INVALID_FILE_ATTRIBUTES)
        return 25;
    if (GetFileAttributesA("bridge_resolve_probe.txt") == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(L"bridge_resolve_probe.txt") == INVALID_FILE_ATTRIBUTES)
        return 26;

    HANDLE resolved_file_a = CreateFileA("bridge_resolve_probe.txt",
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (resolved_file_a == INVALID_HANDLE_VALUE) return 27;
    char first_byte_a = 0;
    DWORD bytes_read_a = 0;
    const BOOL read_a = ReadFile(resolved_file_a, &first_byte_a, 1,
        &bytes_read_a, nullptr);
    CloseHandle(resolved_file_a);
    if (!read_a || bytes_read_a != 1 || first_byte_a != 'r') return 28;

    HANDLE resolved_file_w = CreateFileW(L"bridge_resolve_probe.txt",
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (resolved_file_w == INVALID_HANDLE_VALUE) return 29;
    char first_byte_w = 0;
    DWORD bytes_read_w = 0;
    const BOOL read_w = ReadFile(resolved_file_w, &first_byte_w, 1,
        &bytes_read_w, nullptr);
    CloseHandle(resolved_file_w);
    if (!read_w || bytes_read_w != 1 || first_byte_w != 'r') return 30;
    if (host->write_module_file("bridge_resolve_path_probe.txt",
            resolved_game_path,
            static_cast<uint32_t>(std::strlen(resolved_game_path))) !=
            std::strlen(resolved_game_path))
        return 24;

    char module_path[MAX_PATH] = {};
    if (!g_host->get_module_path(module_path, sizeof(module_path)) ||
        (!std::strstr(module_path, "bridge_sample_x86.dll") &&
         !std::strstr(module_path, "bridge_sample_x86.asi")))
        return 8;

    strncpy_s(g_module_path, module_path, _TRUNCATE);
    const bool special_translation_parent =
        IsSpecialTranslationParent(g_module_path);
    const char expected_probe_byte =
        special_translation_parent ? 'r' : 'm';
    // Exercise path translation when both GetProcAddress and the CRT open
    // function are resolved dynamically rather than through the static IAT.
    HMODULE crt_module = GetModuleHandleA("ucrtbase.dll");
    if (!crt_module) crt_module = GetModuleHandleA("msvcrt.dll");
    if (!crt_module) return 90;
    using DynamicOpenFn = int (__cdecl *)(LPCSTR, int, ...);
    auto dynamic_open = reinterpret_cast<DynamicOpenFn>(
        GetProcAddress(crt_module, "_open"));
    if (!dynamic_open) return 91;
    const int dynamic_fd = dynamic_open("bridge_module_probe.txt", _O_RDONLY);
    if (dynamic_fd < 0) return 92;
    char dynamic_byte = 0;
    const int dynamic_read = _read(dynamic_fd, &dynamic_byte, 1);
    _close(dynamic_fd);
    if (dynamic_read != 1 || dynamic_byte != expected_probe_byte) return 93;

    // Also resolve a Win32 file API dynamically and verify module-local precedence.
    HMODULE kernel32_module = GetModuleHandleA("kernel32.dll");
    using DynamicCreateFileFn = HANDLE (WINAPI *)(LPCSTR, DWORD, DWORD,
        LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    auto dynamic_create_file = reinterpret_cast<DynamicCreateFileFn>(
        GetProcAddress(kernel32_module, "CreateFileA"));
    if (!dynamic_create_file) return 94;
    HANDLE dynamic_win32_file = dynamic_create_file("bridge_module_probe.txt",
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dynamic_win32_file == INVALID_HANDLE_VALUE) return 95;
    char dynamic_win32_byte = 0;
    DWORD dynamic_win32_read = 0;
    const BOOL dynamic_win32_ok = ReadFile(dynamic_win32_file,
        &dynamic_win32_byte, 1, &dynamic_win32_read, nullptr);
    CloseHandle(dynamic_win32_file);
    if (!dynamic_win32_ok || dynamic_win32_read != 1 ||
        dynamic_win32_byte != expected_probe_byte) return 96;

    // Exercise dynamic CRT metadata and directory-enumeration imports. Keep
    // phase markers so an IPC failure identifies the exact native CRT call.
    host->log("bridge sample: resolving dynamic CRT _stat64");
    using DynamicStat64Fn = int (__cdecl *)(LPCSTR, struct _stat64*);
    auto dynamic_stat64 = reinterpret_cast<DynamicStat64Fn>(
        GetProcAddress(crt_module, "_stat64"));
    if (!dynamic_stat64) return 97;
    host->log("bridge sample: invoking dynamic CRT _stat64");
    struct _stat64 dynamic_stat{};
    const int dynamic_stat_result =
        dynamic_stat64("bridge_module_probe.txt", &dynamic_stat);
    host->log("bridge sample: dynamic CRT _stat64 returned");
    if (dynamic_stat_result != 0 ||
        dynamic_stat.st_size != static_cast<__int64>(std::strlen("module-local-ok")))
        return 98;

    // The UCRT's default _stat alias is exported as _stat64i32.
    host->log("bridge sample: invoking static CRT _stat alias");
    struct _stat static_stat{};
    if (_stat("bridge_module_probe.txt", &static_stat) != 0 ||
        static_stat.st_size != static_cast<decltype(static_stat.st_size)>(std::strlen("module-local-ok")))
        return 104;

    host->log("bridge sample: resolving dynamic CRT _stat64i32");
    using DynamicStat64I32Fn = int (__cdecl *)(LPCSTR, struct _stat64i32*);
    auto dynamic_stat64i32 = reinterpret_cast<DynamicStat64I32Fn>(
        GetProcAddress(crt_module, "_stat64i32"));
    if (!dynamic_stat64i32) return 105;
    struct _stat64i32 dynamic_stat64i32_data{};
    if (dynamic_stat64i32("bridge_module_probe.txt", &dynamic_stat64i32_data) != 0 ||
        dynamic_stat64i32_data.st_size != static_cast<decltype(dynamic_stat64i32_data.st_size)>(std::strlen("module-local-ok")))
        return 106;

    host->log("bridge sample: invoking static CRT _wstat64i32");
    struct _stat64i32 static_wstat_data{};
    if (_wstat64i32(L"bridge_module_probe.txt", &static_wstat_data) != 0 ||
        static_wstat_data.st_size != static_cast<decltype(static_wstat_data.st_size)>(std::strlen("module-local-ok")))
        return 107;

    host->log("bridge sample: resolving dynamic CRT _wstat64i32");
    using DynamicWstat64I32Fn =
        int (__cdecl *)(LPCWSTR, struct _stat64i32*);
    auto dynamic_wstat64i32 = reinterpret_cast<DynamicWstat64I32Fn>(
        GetProcAddress(crt_module, "_wstat64i32"));
    if (!dynamic_wstat64i32) return 108;
    struct _stat64i32 dynamic_wstat64i32_data{};
    if (dynamic_wstat64i32(L"bridge_module_probe.txt",
            &dynamic_wstat64i32_data) != 0 ||
        dynamic_wstat64i32_data.st_size != static_cast<decltype(dynamic_wstat64i32_data.st_size)>(std::strlen("module-local-ok")))
        return 109;

    // The UCRT's public _findfirst alias is exported as _findfirst64i32.
    // Test both the statically imported alias and the exact dynamic export.
    host->log("bridge sample: invoking static CRT _findfirst64i32");
    struct _finddata64i32_t static_find_data{};
    const intptr_t static_find_handle =
        _findfirst64i32("bridge_module_probe.txt", &static_find_data);
    if (static_find_handle == static_cast<intptr_t>(-1)) return 99;
    _findclose(static_find_handle);
    if (std::strcmp(static_find_data.name, "bridge_module_probe.txt") != 0 ||
        static_find_data.size != std::strlen("module-local-ok"))
        return 100;

    host->log("bridge sample: resolving dynamic CRT _findfirst64i32");
    using DynamicFindFirst64I32Fn =
        intptr_t (__cdecl *)(LPCSTR, struct _finddata64i32_t*);
    auto dynamic_find_first64i32 = reinterpret_cast<DynamicFindFirst64I32Fn>(
        GetProcAddress(crt_module, "_findfirst64i32"));
    if (!dynamic_find_first64i32) return 101;
    host->log("bridge sample: invoking dynamic CRT _findfirst64i32");
    struct _finddata64i32_t dynamic_find_data{};
    const intptr_t dynamic_find_handle =
        dynamic_find_first64i32("bridge_module_probe.txt", &dynamic_find_data);
    host->log("bridge sample: dynamic CRT _findfirst64i32 returned");
    if (dynamic_find_handle == static_cast<intptr_t>(-1)) return 102;
    _findclose(dynamic_find_handle);
    if (std::strcmp(dynamic_find_data.name, "bridge_module_probe.txt") != 0 ||
        dynamic_find_data.size != std::strlen("module-local-ok"))
        return 103;

    host->log("bridge sample: invoking static CRT _wfindfirst64i32");
    struct _wfinddata64i32_t static_wfind_data{};
    const intptr_t static_wfind_handle =
        _wfindfirst64i32(L"bridge_module_probe.txt", &static_wfind_data);
    if (static_wfind_handle == static_cast<intptr_t>(-1)) return 110;
    _findclose(static_wfind_handle);
    if (std::wcscmp(static_wfind_data.name, L"bridge_module_probe.txt") != 0 ||
        static_wfind_data.size != std::strlen("module-local-ok"))
        return 111;

    host->log("bridge sample: resolving dynamic CRT _wfindfirst64i32");
    using DynamicWFindFirst64I32Fn =
        intptr_t (__cdecl *)(LPCWSTR, struct _wfinddata64i32_t*);
    auto dynamic_wfind_first64i32 = reinterpret_cast<DynamicWFindFirst64I32Fn>(
        GetProcAddress(crt_module, "_wfindfirst64i32"));
    if (!dynamic_wfind_first64i32) return 112;
    host->log("bridge sample: invoking dynamic CRT _wfindfirst64i32");
    struct _wfinddata64i32_t dynamic_wfind_data{};
    const intptr_t dynamic_wfind_handle =
        dynamic_wfind_first64i32(L"bridge_module_probe.txt", &dynamic_wfind_data);
    if (dynamic_wfind_handle == static_cast<intptr_t>(-1)) return 113;
    _findclose(dynamic_wfind_handle);
    if (std::wcscmp(dynamic_wfind_data.name, L"bridge_module_probe.txt") != 0 ||
        dynamic_wfind_data.size != std::strlen("module-local-ok"))
        return 114;

    const char* expected_profile =
        special_translation_parent ? "root-profile" : "module-profile";
    const wchar_t* expected_profile_w =
        special_translation_parent ? L"root-profile" : L"module-profile";
    g_init_translation_directory_active =
        IsCurrentDirectoryTranslationDirectory(g_module_path);
    if (!g_init_translation_directory_active) return 12;

    // Leave the plugin's translation directory as the process CWD. Every
    // path test below must still resolve against this module's own directory.
    ScopedCurrentDirectory restore_directory;
    if (!restore_directory.Set(g_game_root)) return 31;

    char dependency_path[MAX_PATH] = {};
    const DWORD dependency_path_length = GetEnvironmentVariableA(
        "VCSML_BRIDGE_TEST_DEPENDENCY", dependency_path,
        static_cast<DWORD>(sizeof(dependency_path)));
    if (dependency_path_length >= sizeof(dependency_path))
        return 71;
    if (dependency_path_length) {
        std::string dependency_directory(dependency_path);
        const std::size_t dependency_separator =
            dependency_directory.find_last_of("\\\\/");
        if (dependency_separator == std::string::npos) return 71;
        dependency_directory.resize(dependency_separator);
        {
            ScopedCurrentDirectory dependency_working_directory;
            if (!dependency_working_directory.Set(dependency_directory.c_str()))
                return 71;
            HMODULE dependency = LoadLibraryA(dependency_path);
            if (!dependency) return 72;
            using DependencyProbe = unsigned char (__cdecl *)();
            auto dependency_probe = reinterpret_cast<DependencyProbe>(
                GetProcAddress(dependency, "VCSML_BridgeDependencyProbe"));
            if (!dependency_probe) {
                FreeLibrary(dependency);
                return 73;
            }
            const unsigned char dependency_probe_byte = dependency_probe();
            FreeLibrary(dependency);
            if (dependency_probe_byte != 'm') return 74;
        }
    }

    // Exercise LoadLibrary fallback when the DLL exists only beside this mod.
    // CI may override the path to exercise an external dependency directory;
    // the in-game fixture defaults to the dependency shipped beside this DLL.
    char module_dependency_path[MAX_PATH] = {};
    const DWORD module_dependency_path_length = GetEnvironmentVariableA(
        "VCSML_BRIDGE_TEST_MODULE_DEPENDENCY", module_dependency_path,
        static_cast<DWORD>(sizeof(module_dependency_path)));
    if (module_dependency_path_length >= sizeof(module_dependency_path))
        return 84;
    std::string dependency_full_path;
    if (module_dependency_path_length) {
        dependency_full_path.assign(module_dependency_path);
    } else {
        const std::string module_full_path(g_module_path);
        const std::size_t module_separator =
            module_full_path.find_last_of("\\\\/");
        if (module_separator == std::string::npos)
            return 84;
        dependency_full_path =
            module_full_path.substr(0, module_separator + 1) +
            "bridge_dependency_x86.dll";
    }
    const std::size_t dependency_separator =
        dependency_full_path.find_last_of("\\\\/");
    if (dependency_separator == std::string::npos ||
        dependency_separator + 1 >= dependency_full_path.size())
        return 84;
    const std::string dependency_name =
        dependency_full_path.substr(dependency_separator + 1);
    const DWORD dependency_attributes =
        GetFileAttributesA(dependency_full_path.c_str());
    {
        char message[1024] = {};
        std::snprintf(message, sizeof(message),
            "bridge sample: dependency candidate attributes=0x%08lX path='%s'",
            static_cast<unsigned long>(dependency_attributes),
            dependency_full_path.c_str());
        host->log(message);
    }

    const std::wstring dependency_name_w(
        dependency_name.begin(), dependency_name.end());
    host->log("bridge sample: verifying module-local LoadLibraryA dependency");
    if (!VerifyLoadedDependency(
            LoadLibraryA(dependency_name.c_str()), dependency_full_path)) {
        host->log("bridge sample: LoadLibraryA dependency verification failed");
        return 86;
    }
    if (!VerifyLoadedDependency(
            LoadLibraryW(dependency_name_w.c_str()), dependency_full_path)) {
        host->log("bridge sample: LoadLibraryW dependency verification failed");
        return 87;
    }
    if (!VerifyLoadedDependency(
            LoadLibraryExA(dependency_name.c_str(), nullptr, 0),
            dependency_full_path)) {
        host->log("bridge sample: LoadLibraryExA dependency verification failed");
        return 88;
    }
    if (!VerifyLoadedDependency(
            LoadLibraryExW(dependency_name_w.c_str(), nullptr, 0),
            dependency_full_path)) {
        host->log("bridge sample: LoadLibraryExW dependency verification failed");
        return 89;
    }
    host->log("bridge sample: module-local dependency verified through LoadLibraryA/W and LoadLibraryExA/W");

    if (GetFileAttributesA("bridge_module_probe.txt") == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(L"bridge_module_probe.txt") == INVALID_FILE_ATTRIBUTES)
        return 32;


    HANDLE module_path_file = CreateFileA("bridge_module_probe.txt",
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (module_path_file == INVALID_HANDLE_VALUE) return 33;
    char module_path_first_byte = 0;
    DWORD module_path_bytes = 0;
    const BOOL module_path_read = ReadFile(module_path_file,
        &module_path_first_byte, 1, &module_path_bytes, nullptr);
    CloseHandle(module_path_file);
    if (!module_path_read || module_path_bytes != 1 ||
        module_path_first_byte != expected_probe_byte)
        return 34;

    // Main-executable and plugin path translation must preserve the
    // game-root-relative current directory while resolving into the mod.
    std::string module_directory(g_module_path);
    const std::size_t module_separator =
        module_directory.find_last_of("\\\\/");
    if (module_separator == std::string::npos) return 75;
    module_directory.resize(module_separator);
    const std::string root_cwd_probe_directory =
        std::string(g_game_root) + "\\bridge_cwd_probe";
    const std::string module_cwd_probe_directory =
        module_directory + "\\bridge_cwd_probe";
    const auto verify_cwd_probe = [expected_probe_byte]() {
        if (GetFileAttributesA("bridge_cwd_probe.txt") ==
                INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesW(L"bridge_cwd_probe.txt") ==
                INVALID_FILE_ATTRIBUTES)
            return false;
        HANDLE ansi_file = CreateFileA("bridge_cwd_probe.txt",
            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (ansi_file == INVALID_HANDLE_VALUE) return false;
        char ansi_byte = 0;
        DWORD ansi_read = 0;
        const BOOL ansi_ok = ReadFile(ansi_file, &ansi_byte, 1, &ansi_read, nullptr);
        CloseHandle(ansi_file);
        if (!ansi_ok || ansi_read != 1 || ansi_byte != expected_probe_byte)
            return false;
        HANDLE wide_file = CreateFileW(L"bridge_cwd_probe.txt",
            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (wide_file == INVALID_HANDLE_VALUE) return false;
        char wide_byte = 0;
        DWORD wide_read = 0;
        const BOOL wide_ok = ReadFile(wide_file, &wide_byte, 1, &wide_read, nullptr);
        CloseHandle(wide_file);
        return wide_ok && wide_read == 1 && wide_byte == expected_probe_byte;
    };
    {
        ScopedCurrentDirectory cwd_restore;
        if (!cwd_restore.Set(root_cwd_probe_directory.c_str()) ||
            !verify_cwd_probe())
            return 76;
    }
    {
        ScopedCurrentDirectory cwd_restore;
        if (!cwd_restore.Set(module_cwd_probe_directory.c_str()) ||
            !verify_cwd_probe())
            return 77;
    }

    {
        ScopedCurrentDirectory cwd_restore;
        if (!cwd_restore.Set("bridge_root_only_cwd")) return 78;
        if (GetFileAttributesA("bridge_root_only_probe.txt") ==
                INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesW(L"bridge_root_only_probe.txt") ==
                INVALID_FILE_ATTRIBUTES)
            return 79;
        HANDLE ansi_root_file = CreateFileA("bridge_root_only_probe.txt",
            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (ansi_root_file == INVALID_HANDLE_VALUE) return 80;
        char ansi_root_byte = 0;
        DWORD ansi_root_read = 0;
        const BOOL ansi_root_ok =
            ReadFile(ansi_root_file, &ansi_root_byte, 1, &ansi_root_read, nullptr);
        CloseHandle(ansi_root_file);
        if (!ansi_root_ok || ansi_root_read != 1 || ansi_root_byte != 'r') return 81;
        HANDLE wide_root_file = CreateFileW(L"bridge_root_only_probe.txt",
            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (wide_root_file == INVALID_HANDLE_VALUE) return 82;
        char wide_root_byte = 0;
        DWORD wide_root_read = 0;
        const BOOL wide_root_ok =
            ReadFile(wide_root_file, &wide_root_byte, 1, &wide_root_read, nullptr);
        CloseHandle(wide_root_file);
        if (!wide_root_ok || wide_root_read != 1 || wide_root_byte != 'r') return 83;
    }

    HANDLE module_path_file_w = CreateFileW(L"bridge_module_probe.txt",
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (module_path_file_w == INVALID_HANDLE_VALUE) return 35;
    char module_path_first_byte_w = 0;
    DWORD module_path_bytes_w = 0;
    const BOOL module_path_read_w = ReadFile(module_path_file_w,
        &module_path_first_byte_w, 1, &module_path_bytes_w, nullptr);
    CloseHandle(module_path_file_w);
    if (!module_path_read_w || module_path_bytes_w != 1 ||
        module_path_first_byte_w != expected_probe_byte)
        return 36;

    char profile_a[64] = {};
    if (!GetPrivateProfileStringA("bridge", "path", "", profile_a,
            static_cast<DWORD>(sizeof(profile_a)), "bridge_profile.ini") ||
        std::strcmp(profile_a, expected_profile) != 0)
        return 37;
    wchar_t profile_w[64] = {};
    if (!GetPrivateProfileStringW(L"bridge", L"path", L"", profile_w,
            static_cast<DWORD>(sizeof(profile_w) / sizeof(profile_w[0])),
            L"bridge_profile.ini") ||
        std::wcscmp(profile_w, expected_profile_w) != 0)
        return 38;

    FILE* ansi_crt_file = std::fopen("bridge_module_probe.txt", "rb");
    if (!ansi_crt_file) return 39;
    char ansi_crt_byte = 0;
    const size_t ansi_crt_read = std::fread(&ansi_crt_byte, 1, 1, ansi_crt_file);
    std::fclose(ansi_crt_file);
    if (ansi_crt_read != 1 || ansi_crt_byte != expected_probe_byte) return 40;

    FILE* wide_crt_file = _wfopen(L"bridge_module_probe.txt", L"rb");
    if (!wide_crt_file) return 41;
    char wide_crt_byte = 0;
    const size_t wide_crt_read = std::fread(&wide_crt_byte, 1, 1, wide_crt_file);
    std::fclose(wide_crt_file);
    if (wide_crt_read != 1 || wide_crt_byte != expected_probe_byte) return 42;

    const HRESULT d3dx_texture_result = D3DXCreateTextureFromFileA(
        nullptr, "bridge_module_probe.txt", nullptr);
    if (static_cast<unsigned>(d3dx_texture_result) !=
        static_cast<unsigned char>(expected_probe_byte))
        return 45;
    const HRESULT d3dx_shader_result = D3DXCompileShaderFromFileA(
        "bridge_module_probe.txt", nullptr, nullptr, "main", "ps_3_0",
        0, nullptr, nullptr, nullptr);
    if (static_cast<unsigned>(d3dx_shader_result) !=
        static_cast<unsigned char>(expected_probe_byte))
        return 46;
    const HRESULT d3dx_mesh_a_result = D3DXLoadMeshFromXA(
        "bridge_module_probe.txt", 0, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr);
    if (static_cast<unsigned>(d3dx_mesh_a_result) !=
        static_cast<unsigned char>(expected_probe_byte))
        return 69;
    const HRESULT d3dx_mesh_w_result = D3DXLoadMeshFromXW(
        L"bridge_module_probe.txt", 0, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr);
    if (static_cast<unsigned>(d3dx_mesh_w_result) !=
        static_cast<unsigned char>(expected_probe_byte))
        return 70;
    if (BASS_MusicLoad(FALSE, "bridge_module_probe.txt",
            0, 0, 0, 44100) != static_cast<unsigned char>(expected_probe_byte))
        return 47;
    if (BASS_SampleLoad(FALSE, "bridge_module_probe.txt",
            0, 0, 1, 0) != static_cast<unsigned char>(expected_probe_byte))
        return 48;
    if (BASS_StreamCreateFile(FALSE, "bridge_module_probe.txt",
            0, 0, 0) != static_cast<unsigned char>(expected_probe_byte))
        return 49;

    {
        ScopedCurrentDirectory game_root_directory;
        if (!game_root_directory.Set(g_game_root)) return 50;
        if (D3DXSaveSurfaceToFileA("bridge_d3dx_save_probe_a.bin",
                0, nullptr, nullptr, nullptr) != S_OK)
            return 51;
        if (GetFileAttributesA("bridge_d3dx_save_probe_a.bin") ==
                INVALID_FILE_ATTRIBUTES)
            return 52;
        if (D3DXSaveSurfaceToFileW(L"bridge_d3dx_save_probe_w.bin",
                0, nullptr, nullptr, nullptr) != S_OK)
            return 53;
        if (GetFileAttributesW(L"bridge_d3dx_save_probe_w.bin") ==
                INVALID_FILE_ATTRIBUTES)
            return 54;
        const HRESULT d3d_compile_result = D3DCompileFromFile(
            L"bridge_module_probe.txt", nullptr, nullptr, "main", "ps_5_0",
            0, 0, nullptr, nullptr);
        if (static_cast<unsigned>(d3d_compile_result) !=
            static_cast<unsigned char>(expected_probe_byte))
            return 65;
        const HRESULT d3d_read_result =
            D3DReadFileToBlob(L"bridge_module_probe.txt", nullptr);
        if (static_cast<unsigned>(d3d_read_result) !=
            static_cast<unsigned char>(expected_probe_byte))
            return 66;
        if (D3DWriteBlobToFile(nullptr, L"bridge_d3d_write_probe.bin", TRUE) != S_OK)
            return 67;
        if (GetFileAttributesW(L"bridge_d3d_write_probe.bin") ==
                INVALID_FILE_ATTRIBUTES)
            return 68;

        if (_access("bridge_module_probe.txt", 0) != 0) return 55;
        if (_waccess(L"bridge_module_probe.txt", 0) != 0) return 56;
        if (!CopyFileA("bridge_module_probe.txt", "bridge_copy_probe_a.txt", FALSE))
            return 57;
        if (!CopyFileW(L"bridge_module_probe.txt", L"bridge_copy_probe_w.txt", FALSE))
            return 58;
        if (!MoveFileExA("bridge_copy_probe_a.txt", "bridge_move_probe_a.txt",
                MOVEFILE_REPLACE_EXISTING))
            return 59;
        if (!MoveFileW(L"bridge_copy_probe_w.txt", L"bridge_move_probe_w.txt"))
            return 60;
        WIN32_FIND_DATAA find_ex_data_a{};
        HANDLE find_ex_a = FindFirstFileExA("bridge_move_probe_a.txt",
            FindExInfoStandard, &find_ex_data_a, FindExSearchNameMatch, nullptr, 0);
        if (find_ex_a == INVALID_HANDLE_VALUE) return 61;
        FindClose(find_ex_a);
        WIN32_FIND_DATAW find_ex_data_w{};
        HANDLE find_ex_w = FindFirstFileExW(L"bridge_move_probe_w.txt",
            FindExInfoStandard, &find_ex_data_w, FindExSearchNameMatch, nullptr, 0);
        if (find_ex_w == INVALID_HANDLE_VALUE) return 62;
        FindClose(find_ex_w);
        if (!DeleteFileA("bridge_move_probe_a.txt")) return 63;
        if (!DeleteFileW(L"bridge_move_probe_w.txt")) return 64;
    }

    WIN32_FIND_DATAA find_data_a{};
    HANDLE find_a = FindFirstFileA("bridge_module_probe.txt", &find_data_a);
    if (find_a == INVALID_HANDLE_VALUE) return 43;
    FindClose(find_a);
    WIN32_FIND_DATAW find_data_w{};
    HANDLE find_w = FindFirstFileW(L"bridge_module_probe.txt", &find_data_w);
    if (find_w == INVALID_HANDLE_VALUE) return 44;
    FindClose(find_w);

    char module_data[64] = {};
    const uint32_t module_size = g_host->read_module_file(
        "bridge_module_probe.txt", module_data, sizeof(module_data));
    const char module_expected[] = "module-local-ok";
    if (module_size != sizeof(module_expected) - 1 ||
        std::memcmp(module_data, module_expected, sizeof(module_expected) - 1) != 0)
        return 9;

    if (g_host->read_module_file("../bridge_probe.txt", module_data,
                                 sizeof(module_data)) != 0)
        return 10;

    const char write_probe[] = "bridge-module-write-ok";
    if (g_host->write_module_file("bridge_write_probe.txt", write_probe,
            static_cast<uint32_t>(sizeof(write_probe) - 1)) != sizeof(write_probe) - 1)
        return 13;
    if (g_host->write_module_file("../bridge_probe.txt", write_probe,
            static_cast<uint32_t>(sizeof(write_probe) - 1)) != 0)
        return 14;

    uint64_t image_base = 0;
    uint64_t image_size = 0;
    if (!g_host->get_main_module_info(&image_base, &image_size) ||
        image_base == 0 || image_size == 0)
        return 4;

    unsigned char signature[2] = {};
    if (g_host->read_main_memory(image_base, signature, sizeof(signature)) != sizeof(signature) ||
        signature[0] != 'M' || signature[1] != 'Z')
        return 5;

    if (g_host->write_main_memory(image_base, signature, sizeof(signature)) != sizeof(signature))
        return 6;

    VCSML_BridgeMemoryInfo process_memory_info{};
    if (!g_host->query_process_memory(image_base, &process_memory_info) ||
        process_memory_info.state != MEM_COMMIT ||
        process_memory_info.type != MEM_IMAGE)
        return 19;
    unsigned char process_signature[2] = {};
    if (g_host->read_process_memory(image_base, process_signature,
            sizeof(process_signature)) != sizeof(process_signature) ||
        process_signature[0] != 'M' || process_signature[1] != 'Z')
        return 20;
    if (g_host->write_process_memory(image_base, process_signature,
            sizeof(process_signature)) != sizeof(process_signature))
        return 21;

    uint64_t kernel_base = 0;
    uint64_t kernel_size = 0;
    if (!g_host->get_module_info("kernel32.dll", &kernel_base, &kernel_size) ||
        kernel_base == 0 || kernel_size == 0)
        return 15;
    unsigned char kernel_signature[2] = {};
    if (g_host->read_module_memory(kernel_base, kernel_base, kernel_signature,
            sizeof(kernel_signature)) != sizeof(kernel_signature) ||
        kernel_signature[0] != 'M' || kernel_signature[1] != 'Z')
        return 16;
    if (g_host->write_module_memory(kernel_base, kernel_base, kernel_signature,
            sizeof(kernel_signature)) != sizeof(kernel_signature))
        return 17;
    if (invoke_service_present) {
        g_typed_memory_image_base = image_base;
        g_typed_memory_kernel_base = kernel_base;
        std::memcpy(g_typed_memory_signature, signature,
            sizeof(g_typed_memory_signature));
        g_typed_memory_validation_attempts = 0;
        g_typed_memory_validation_pending = true;
        g_host->log("bridge sample: typed memory service validation deferred until the VCS render/game thread is confirmed");
    }
    if (g_host->read_module_memory(kernel_base, kernel_base + kernel_size,
            kernel_signature, sizeof(kernel_signature)) != 0 ||
        g_host->write_module_memory(kernel_base, kernel_base + kernel_size,
            kernel_signature, sizeof(kernel_signature)) != 0)
        return 18;

    unsigned char outside[2] = {};
    if (g_host->read_main_memory(image_base - 1, outside, sizeof(outside)) != 0 ||
        g_host->write_main_memory(image_base + image_size, signature, sizeof(signature)) != 0)
        return 7;

    if (invoke_service_present) {
        VCSML_OverlayHandle overlay{};
        if (!VCSML_OverlayRegister(g_host, 17, &overlay) ||
            !overlay.token || !overlay.generation)
            return 160;
        if (!VCSML_OverlaySetVisible(g_host, overlay, 1))
            return 161;
        // New overlays default to CaptureNone. Keep that default so the
        // fixture never intercepts the game's keyboard or mouse controls.

        VCSML_OverlayTextureHandle texture{};
        if (!VCSML_OverlayCreateTexture(g_host, overlay, 2, 2, &texture))
            return 163;
        static const std::uint8_t rgba_texture[16] = {
            0xFF, 0x40, 0x20, 0xFF,  0x20, 0xE0, 0x40, 0xFF,
            0x20, 0x60, 0xFF, 0xFF,  0xF0, 0xD0, 0x20, 0xFF
        };
        if (!VCSML_OverlayWriteTexture(g_host, overlay, texture, 0,
                rgba_texture, sizeof(rgba_texture)))
            return 164;

        static const char label[] = "Bridge x86 - live overlay";
        vcsml_bridge::overlay::DrawVertex mesh_vertices[3] = {
            {216.0f, 30.0f, 0.0f, 0.0f, 0xFFFFFFFFu},
            {264.0f, 30.0f, 1.0f, 0.0f, 0xFFFFFFFFu},
            {240.0f, 78.0f, 0.5f, 1.0f, 0xFFFFFFFFu}
        };
        const std::uint16_t mesh_indices[3] = {0, 1, 2};
        vcsml_bridge::overlay::DrawMeshPayload mesh{};
        mesh.clip_left = 208.0f;
        mesh.clip_top = 24.0f;
        mesh.clip_right = 272.0f;
        mesh.clip_bottom = 84.0f;
        mesh.texture.token = texture.token;
        mesh.texture.generation = texture.generation;
        mesh.vertex_count = 3;
        mesh.index_count = 3;
        const uint32_t mesh_payload_size = static_cast<uint32_t>(
            sizeof(mesh) + sizeof(mesh_vertices) + sizeof(mesh_indices));

        static const uint32_t draw_list_size = static_cast<uint32_t>(
            sizeof(vcsml_bridge::overlay::DrawListHeader) +
            sizeof(vcsml_bridge::overlay::DrawCommandHeader) +
            sizeof(vcsml_bridge::overlay::DrawRectPayload) +
            sizeof(vcsml_bridge::overlay::DrawCommandHeader) +
            sizeof(vcsml_bridge::overlay::DrawTextPayload) + sizeof(label) - 1 +
            sizeof(vcsml_bridge::overlay::DrawCommandHeader) + mesh_payload_size);
        unsigned char draw_list[draw_list_size] = {};
        vcsml_bridge::overlay::DrawListHeader draw_header{};
        draw_header.magic = vcsml_bridge::overlay::kDrawListMagic;
        draw_header.version = vcsml_bridge::overlay::kDrawListVersion;
        draw_header.command_count = 3;
        draw_header.total_size = draw_list_size;
        uint32_t draw_offset = 0;
        std::memcpy(draw_list + draw_offset, &draw_header, sizeof(draw_header));
        draw_offset += static_cast<uint32_t>(sizeof(draw_header));

        vcsml_bridge::overlay::DrawCommandHeader rectangle_command{};
        rectangle_command.type = vcsml_bridge::overlay::DrawFillRect;
        rectangle_command.payload_size =
            sizeof(vcsml_bridge::overlay::DrawRectPayload);
        std::memcpy(draw_list + draw_offset, &rectangle_command,
            sizeof(rectangle_command));
        draw_offset += static_cast<uint32_t>(sizeof(rectangle_command));
        vcsml_bridge::overlay::DrawRectPayload rectangle{};
        rectangle.x = 24.0f;
        rectangle.y = 24.0f;
        rectangle.width = 252.0f;
        rectangle.height = 72.0f;
        rectangle.color = 0xD0203040u;
        std::memcpy(draw_list + draw_offset, &rectangle, sizeof(rectangle));
        draw_offset += static_cast<uint32_t>(sizeof(rectangle));

        vcsml_bridge::overlay::DrawCommandHeader text_command{};
        text_command.type = vcsml_bridge::overlay::DrawText;
        text_command.payload_size = static_cast<uint32_t>(
            sizeof(vcsml_bridge::overlay::DrawTextPayload) + sizeof(label) - 1);
        std::memcpy(draw_list + draw_offset, &text_command, sizeof(text_command));
        draw_offset += static_cast<uint32_t>(sizeof(text_command));
        vcsml_bridge::overlay::DrawTextPayload text{};
        text.x = 34.0f;
        text.y = 40.0f;
        text.color = 0xFFFFFFFFu;
        text.font_size = 16;
        text.text_size = static_cast<uint32_t>(sizeof(label) - 1);
        std::memcpy(draw_list + draw_offset, &text, sizeof(text));
        draw_offset += static_cast<uint32_t>(sizeof(text));
        std::memcpy(draw_list + draw_offset, label, sizeof(label) - 1);
        draw_offset += static_cast<uint32_t>(sizeof(label) - 1);

        vcsml_bridge::overlay::DrawCommandHeader mesh_command{};
        mesh_command.type = vcsml_bridge::overlay::DrawMesh;
        mesh_command.payload_size = mesh_payload_size;
        std::memcpy(draw_list + draw_offset, &mesh_command, sizeof(mesh_command));
        draw_offset += static_cast<uint32_t>(sizeof(mesh_command));
        std::memcpy(draw_list + draw_offset, &mesh, sizeof(mesh));
        draw_offset += static_cast<uint32_t>(sizeof(mesh));
        std::memcpy(draw_list + draw_offset, mesh_vertices, sizeof(mesh_vertices));
        draw_offset += static_cast<uint32_t>(sizeof(mesh_vertices));
        std::memcpy(draw_list + draw_offset, mesh_indices, sizeof(mesh_indices));
        draw_offset += static_cast<uint32_t>(sizeof(mesh_indices));

        if (draw_offset != draw_list_size ||
            !VCSML_OverlaySubmitDrawList(g_host, overlay,
                draw_list, draw_list_size))
            return 165;
        g_host->log("bridge sample registered a persistent x86 overlay and uploaded an RGBA texture; it remains visible until worker shutdown");
    }

    g_entity_rpc_validation_pending = false;
    if (invoke_service_present) {
        const EntityRpcValidationResult validation =
            ValidateEntitySemanticRpc();
        if (validation == EntityRpcValidationResult::InvalidFixture)
            return 169;
        g_entity_rpc_validation_pending =
            validation == EntityRpcValidationResult::Unavailable;
        if (g_entity_rpc_validation_pending)
            g_host->log("bridge sample: entity semantic RPC validation deferred until the game/render owner thread is confirmed and live entities are available");
    }

    g_host->log("bridge ABI sample read game files and accessed the x64 main image");
    return 0;
}

extern "C" __declspec(dllexport)
void __cdecl VCSML_BridgeTick(void) {
    ++g_ticks;
    if (g_typed_memory_validation_pending && (g_ticks % 60u) == 0u) {
        ++g_typed_memory_validation_attempts;
        if (TestTypedMemoryServices(g_host, g_typed_memory_image_base,
                g_typed_memory_kernel_base, g_typed_memory_signature)) {
            g_typed_memory_validation_pending = false;
            g_host->log("bridge sample completed typed process, main-image and module memory RPC validation on the confirmed VCS render/game thread");
        } else if (g_typed_memory_validation_attempts >= 30u) {
            g_typed_memory_validation_pending = false;
            g_host->log("bridge sample: typed memory RPC validation failed after 30 deferred attempts; inspect host-service status and game-thread dispatcher diagnostics");
        }
    }
    if (g_entity_rpc_validation_pending && (g_ticks % 60u) == 0u) {
        const EntityRpcValidationResult validation =
            ValidateEntitySemanticRpc();
        if (validation == EntityRpcValidationResult::Success) {
            g_entity_rpc_validation_pending = false;
        } else if (validation == EntityRpcValidationResult::InvalidFixture) {
            g_host->log("bridge sample: deferred entity RPC fixture validation failed");
            g_entity_rpc_validation_pending = false;
        }
    }
}

extern "C" __declspec(dllexport)
void __cdecl VCSML_BridgeShutdown(void) {
    g_typed_memory_validation_pending = false;
    g_entity_rpc_validation_pending = false;
    // Do not issue host RPCs from the shutdown callback. The host may already
    // have stopped servicing worker requests; it owns and removes all overlay
    // resources after the worker process exits.

    const bool translated_directory_active =
        g_init_translation_directory_active &&
        IsCurrentDirectoryTranslationDirectory(g_module_path);

    HANDLE marker = CreateFileA("bridge_shutdown_probe.txt", GENERIC_WRITE,
        0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker != INVALID_HANDLE_VALUE) {
        char current_directory[MAX_PATH] = {};
        const DWORD current_length = GetCurrentDirectoryA(
            static_cast<DWORD>(sizeof(current_directory)), current_directory);
        char diagnostic[1024] = {};
        const char* data = "shutdown-ok";
        std::size_t size = std::strlen(data);
        if (!translated_directory_active) {
            std::snprintf(diagnostic, sizeof(diagnostic),
                "shutdown-cwd-failed;init=%u;cwd=%s;module=%s",
                g_init_translation_directory_active ? 1u : 0u,
                current_length && current_length < sizeof(current_directory)
                    ? current_directory : "<unavailable>",
                g_module_path);
            data = diagnostic;
            size = std::strlen(diagnostic);
        }
        DWORD written = 0;
        WriteFile(marker, data, static_cast<DWORD>(size), &written, nullptr);
        CloseHandle(marker);
    }
    g_host = nullptr;
}
