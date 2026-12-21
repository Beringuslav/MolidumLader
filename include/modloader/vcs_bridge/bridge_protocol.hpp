#pragma once

#include <stdint.h>

#define VCSML_BRIDGE_ABI_VERSION 1u
#define VCSML_BRIDGE_MAX_MESSAGE (64u * 1024u)
#define VCSML_BRIDGE_PIPE_PREFIX "\\\\.\\pipe\\VCSModLoaderBridge"

#define VCSML_BRIDGE_EXPORT_INITIALIZE "VCSML_BridgeInitialize"
#define VCSML_BRIDGE_EXPORT_TICK       "VCSML_BridgeTick"
#define VCSML_BRIDGE_EXPORT_SHUTDOWN   "VCSML_BridgeShutdown"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (__cdecl *VCSML_BridgeLogFn)(const char* message);
typedef uint32_t (__cdecl *VCSML_BridgeReadGameFileFn)(
    const char* relative_path, void* buffer, uint32_t buffer_size);
typedef uint32_t (__cdecl *VCSML_BridgeGetGameRootFn)(
    char* buffer, uint32_t buffer_size);
typedef uint32_t (__cdecl *VCSML_BridgeGetMainModuleInfoFn)(
    uint64_t* base_address, uint64_t* image_size);
typedef uint32_t (__cdecl *VCSML_BridgeReadMainMemoryFn)(
    uint64_t address, void* buffer, uint32_t size);
typedef uint32_t (__cdecl *VCSML_BridgeWriteMainMemoryFn)(
    uint64_t address, const void* buffer, uint32_t size);
typedef uint32_t (__cdecl *VCSML_BridgeGetModulePathFn)(
    char* buffer, uint32_t buffer_size);
typedef uint32_t (__cdecl *VCSML_BridgeReadModuleFileFn)(
    const char* relative_path, void* buffer, uint32_t buffer_size);
typedef uint32_t (__cdecl *VCSML_BridgeWriteModuleFileFn)(
    const char* relative_path, const void* buffer, uint32_t data_size);
typedef uint32_t (__cdecl *VCSML_BridgeGetModuleInfoFn)(
    const char* module_name, uint64_t* base_address, uint64_t* image_size);
typedef uint32_t (__cdecl *VCSML_BridgeReadModuleMemoryFn)(
    uint64_t module_base, uint64_t address, void* buffer, uint32_t size);
#pragma pack(push, 1)
typedef struct VCSML_BridgeMemoryInfo {
    uint64_t base_address;
    uint64_t region_size;
    uint32_t state;
    uint32_t protect;
    uint32_t type;
    uint32_t reserved;
} VCSML_BridgeMemoryInfo;
#pragma pack(pop)

typedef uint32_t (__cdecl *VCSML_BridgeWriteModuleMemoryFn)(
    uint64_t module_base, uint64_t address, const void* buffer, uint32_t size);
typedef uint32_t (__cdecl *VCSML_BridgeQueryProcessMemoryFn)(
    uint64_t address, VCSML_BridgeMemoryInfo* info);
typedef uint32_t (__cdecl *VCSML_BridgeReadProcessMemoryFn)(
    uint64_t address, void* buffer, uint32_t size);
typedef uint32_t (__cdecl *VCSML_BridgeWriteProcessMemoryFn)(
    uint64_t address, const void* buffer, uint32_t size);
typedef uint32_t (__cdecl *VCSML_BridgeResolveGameFilePathFn)(
    const char* relative_path, char* output_path, uint32_t output_capacity);

typedef int (__cdecl *VCSML_BridgeCallbackFn)(
    uint32_t callback_id, const void* arguments, uint32_t arguments_size,
    void* result, uint32_t result_capacity, uint32_t* result_size);
typedef uint32_t (__cdecl *VCSML_BridgeRegisterCallbackFn)(
    uint32_t callback_id, uint16_t flags, uint32_t max_argument_size,
    VCSML_BridgeCallbackFn callback, uint64_t* registration_token);
typedef uint32_t (__cdecl *VCSML_BridgeUnregisterCallbackFn)(
    uint32_t callback_id, uint64_t registration_token);
typedef uint32_t (__cdecl *VCSML_BridgeInvokeServiceFn)(
    uint32_t service_id, uint16_t descriptor_version, uint16_t argument_count,
    const void* arguments, uint32_t arguments_size, uint16_t result_count,
    void* result, uint32_t result_capacity, uint32_t* result_size);

typedef uint32_t (__cdecl *VCSML_BridgeRegisterHookFn)(
    uint32_t hook_id, uint16_t hook_kind, uint16_t policy,
    uint32_t signature_id, uint16_t signature_version,
    const char* target_module, const char* import_module, const char* symbol,
    uint32_t callback_id, uint64_t callback_registration_token,
    uint32_t max_argument_size, uint64_t* hook_registration_token);
typedef uint32_t (__cdecl *VCSML_BridgeUnregisterHookFn)(
    uint32_t hook_id, uint64_t hook_registration_token);

typedef struct VCSML_BridgeHostAPI {
    uint32_t size;
    uint32_t abi_version;
    VCSML_BridgeLogFn log;
    VCSML_BridgeReadGameFileFn read_game_file;
    VCSML_BridgeGetGameRootFn get_game_root;
    // Optional ABI v1 tail services; check size before using these fields.
    VCSML_BridgeGetMainModuleInfoFn get_main_module_info;
    VCSML_BridgeReadMainMemoryFn read_main_memory;
    VCSML_BridgeWriteMainMemoryFn write_main_memory;
    VCSML_BridgeGetModulePathFn get_module_path;
    VCSML_BridgeReadModuleFileFn read_module_file;
    // Optional ABI v1 tail service; writes are confined to the module directory.
    VCSML_BridgeWriteModuleFileFn write_module_file;
    // Optional ABI v1 tail services for other loaded x64 module images.
    VCSML_BridgeGetModuleInfoFn get_module_info;
    VCSML_BridgeReadModuleMemoryFn read_module_memory;
    VCSML_BridgeWriteModuleMemoryFn write_module_memory;
    // Optional ABI v1 tail services for committed user-mode process memory.
    VCSML_BridgeQueryProcessMemoryFn query_process_memory;
    VCSML_BridgeReadProcessMemoryFn read_process_memory;
    VCSML_BridgeWriteProcessMemoryFn write_process_memory;
    // Optional ABI v1 tail service; resolves through std.vcsfs overlays.
    VCSML_BridgeResolveGameFilePathFn resolve_game_file_path;
    // Optional callback services; check size before using these fields.
    VCSML_BridgeRegisterCallbackFn register_callback;
    VCSML_BridgeUnregisterCallbackFn unregister_callback;
    // Optional RPC v2 descriptor-based host service registry.
    VCSML_BridgeInvokeServiceFn invoke_service;
    // Optional RPC v2 remote-hook registration; available only when negotiated.
    VCSML_BridgeRegisterHookFn register_hook;
    VCSML_BridgeUnregisterHookFn unregister_hook;
} VCSML_BridgeHostAPI;

typedef int (__cdecl *VCSML_BridgeInitializeFn)(const VCSML_BridgeHostAPI* host);
typedef void (__cdecl *VCSML_BridgeTickFn)(void);
typedef void (__cdecl *VCSML_BridgeShutdownFn)(void);

#ifdef __cplusplus
}
#endif

namespace vcsml_bridge {

static const uint32_t kMagic = 0x4C4D4356u; // "VCML"
static const uint32_t kVersion = 1u;
static const uint32_t kResponseBit = 0x80000000u;

enum MessageType : uint32_t {
    Hello = 1,
    Ready = 2,
    Log = 3,
    GetGameRoot = 4,
    ReadGameFile = 5,
    GetMainModuleInfo = 6,
    ReadMainMemory = 7,
    WriteMainMemory = 8,
    GetModulePath = 9,
    ReadModuleFile = 10,
    Shutdown = 11,
    WriteModuleFile = 12,
    GetModuleInfo = 13,
    ReadModuleMemory = 14,
    WriteModuleMemory = 15,
    QueryProcessMemory = 16,
    ReadProcessMemory = 17,
    WriteProcessMemory = 18,
    ResolveGameFilePath = 19,
    NegotiateRpcV2 = 20
};

#pragma pack(push, 1)
struct MainModuleInfo {
    uint64_t base_address;
    uint64_t image_size;
};

struct MemoryRequest {
    uint64_t address;
    uint32_t size;
};

struct ModuleMemoryRequest {
    uint64_t module_base;
    uint64_t address;
    uint32_t size;
};
#pragma pack(pop)

static_assert(sizeof(MainModuleInfo) == 16, "Bridge module-info ABI mismatch");
static_assert(sizeof(MemoryRequest) == 12, "Bridge memory-request ABI mismatch");
static_assert(sizeof(ModuleMemoryRequest) == 20, "Bridge module-memory ABI mismatch");
static_assert(sizeof(VCSML_BridgeMemoryInfo) == 32, "Bridge process-memory-info ABI mismatch");

#pragma pack(push, 1)
struct MessageHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t type;
    uint32_t payload_size;
    uint32_t request_id;
};
#pragma pack(pop)

static_assert(sizeof(MessageHeader) == 20, "Bridge message header ABI mismatch");

} // namespace vcsml_bridge
