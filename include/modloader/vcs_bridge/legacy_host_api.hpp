#pragma once
#include <stdint.h>
#include <stddef.h>
#define VCSML_LEGACY_HOST_API_MAGIC 0x4C484150u
#define VCSML_LEGACY_HOST_REGISTRY_MAGIC 0x4C485247u
#define VCSML_LEGACY_HOST_API_VERSION 1u
#define VCSML_LEGACY_HOST_SERVICE_SUCCESS 0u
#define VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE 1u
#define VCSML_LEGACY_HOST_SERVICE_FAILED 2u
#define VCSML_LEGACY_HOST_SERVICE_BUFFER_TOO_SMALL 3u
#define VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT 4u
#define VCSML_LEGACY_HOST_SERVICE_TRANSPORT_FAILURE 5u
#define VCSML_LEGACY_HOST_SERVICE_OVERLAY_BASE 0x4C4F0000u
#define VCSML_LEGACY_HOST_SERVICE_OVERLAY(service_id) \
    (VCSML_LEGACY_HOST_SERVICE_OVERLAY_BASE | ((uint32_t)(service_id) & 0xFFFFu))
#define VCSML_LEGACY_HOST_SERVICE_ENTITY_BASE 0x4C450000u
#define VCSML_LEGACY_HOST_SERVICE_ENTITY(service_id) \
    (VCSML_LEGACY_HOST_SERVICE_ENTITY_BASE | ((uint32_t)(service_id) & 0xFFFFu))
#define VCSML_LEGACY_HOST_SERVICE_PLUGIN_UNLOADED 0x4C4FFFFFu

#define VCSML_LEGACY_HOST_SERVICE_SCM_BASE 0x4C530000u
#define VCSML_LEGACY_HOST_SERVICE_SCM(service_id) \
    (VCSML_LEGACY_HOST_SERVICE_SCM_BASE | ((uint32_t)(service_id) & 0xFFFFu))

#define VCSML_LEGACY_SCM_SERVICE_EXECUTE 1u
#define VCSML_LEGACY_SCM_MAX_ARGUMENTS 16u
#define VCSML_LEGACY_SCM_STRING_BYTES 64u

enum VCSML_LegacyScmArgumentType {
    VCSML_LEGACY_SCM_ARG_INT32 = 1,
    VCSML_LEGACY_SCM_ARG_FLOAT32 = 2,
    VCSML_LEGACY_SCM_ARG_STRING = 3,
    VCSML_LEGACY_SCM_ARG_VARIABLE = 4
};

// Float values are supplied as their IEEE-754 32-bit representation.
// VARIABLE supplies an initial SCM local value; this fire-and-forget API does
// not copy modified locals back to the x86 caller.
typedef struct VCSML_LegacyScmArgument {
    uint32_t type;
    uint32_t value;
    char text[VCSML_LEGACY_SCM_STRING_BYTES];
} VCSML_LegacyScmArgument;

typedef struct VCSML_LegacyScmCommandRequest {
    uint16_t opcode;
    uint16_t argument_count;
    VCSML_LegacyScmArgument arguments[VCSML_LEGACY_SCM_MAX_ARGUMENTS];
} VCSML_LegacyScmCommandRequest;

static_assert(sizeof(VCSML_LegacyScmArgument) == 72,
    "VCSML SCM argument layout mismatch");
static_assert(sizeof(VCSML_LegacyScmCommandRequest) == 1156,
    "VCSML SCM command request layout mismatch");

// Optional VCS extension in modloader_t::_rsvc. Existing Mod Loader fields
// and callbacks retain their original layout and meaning.
typedef uint32_t (__cdecl *VCSML_LegacyInvokeHostServiceFn)(
    uint32_t service_id, const void* input, uint32_t input_size,
    void* output, uint32_t* inout_output_size);
typedef uint32_t (__cdecl *VCSML_LegacyInvokeHostServiceForPluginFn)(
    uint64_t plugin_id, uint32_t service_id, const void* input,
    uint32_t input_size, void* output, uint32_t* inout_output_size);
typedef struct VCSML_LegacyHostAPI {
    uint32_t magic;
    uint32_t struct_size;
    uint32_t abi_version;
    VCSML_LegacyInvokeHostServiceFn invoke_service;
    // Optional append-only extension for calls made by plugin-created threads.
    // The worker rejects requests after the owning plugin starts unloading.
    VCSML_LegacyInvokeHostServiceForPluginFn invoke_service_for_plugin;
} VCSML_LegacyHostAPI;

static inline uint32_t VCSML_LegacyScmExecute(
    const VCSML_LegacyHostAPI* api,
    const VCSML_LegacyScmCommandRequest* request) {
    if (!api || api->magic != VCSML_LEGACY_HOST_API_MAGIC ||
        api->struct_size < offsetof(VCSML_LegacyHostAPI, invoke_service) +
            sizeof(api->invoke_service) ||
        !api->invoke_service || !request)
        return VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE;
    uint32_t output_size = 0;
    return api->invoke_service(
        VCSML_LEGACY_HOST_SERVICE_SCM(VCSML_LEGACY_SCM_SERVICE_EXECUTE),
        request, static_cast<uint32_t>(sizeof(*request)), nullptr, &output_size);
}

static inline uint32_t VCSML_LegacyScmExecuteForPlugin(
    const VCSML_LegacyHostAPI* api, uint64_t plugin_id,
    const VCSML_LegacyScmCommandRequest* request) {
    if (!api || api->magic != VCSML_LEGACY_HOST_API_MAGIC ||
        api->struct_size < offsetof(VCSML_LegacyHostAPI, invoke_service_for_plugin) +
            sizeof(api->invoke_service_for_plugin) ||
        !api->invoke_service_for_plugin || !plugin_id || !request)
        return VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE;
    uint32_t output_size = 0;
    return api->invoke_service_for_plugin(
        plugin_id, VCSML_LEGACY_HOST_SERVICE_SCM(VCSML_LEGACY_SCM_SERVICE_EXECUTE),
        request, static_cast<uint32_t>(sizeof(*request)), nullptr, &output_size);
}


typedef uint32_t (__cdecl *VCSML_LegacyHostServiceHandler)(
    uint64_t plugin_id, uint32_t service_id, const void* input,
    uint32_t input_size, void* output, uint32_t* inout_output_size,
    void* context);
typedef bool (__cdecl *VCSML_LegacyRegisterHostServiceFn)(
    uint32_t service_id, VCSML_LegacyHostServiceHandler handler, void* context);
typedef void (__cdecl *VCSML_LegacyUnregisterHostServiceFn)(uint32_t service_id);
typedef struct VCSML_LegacyHostRegistryAPI {
    uint32_t magic;
    uint32_t struct_size;
    uint32_t abi_version;
    VCSML_LegacyRegisterHostServiceFn register_service;
    VCSML_LegacyUnregisterHostServiceFn unregister_service;
} VCSML_LegacyHostRegistryAPI;

typedef int (__cdecl *VCSML_LegacyAdapterInitializeFn)(
    const VCSML_LegacyHostAPI* host_api);
typedef void (__cdecl *VCSML_LegacyAdapterPluginLoadFn)(
    uint64_t plugin_id, const char* module_path);
typedef void (__cdecl *VCSML_LegacyAdapterPluginUnloadFn)(
    uint64_t plugin_id);

#define VCSML_LEGACY_ADAPTER_INITIALIZE_EXPORT "VCSML_LegacyAdapterInitialize"
#define VCSML_LEGACY_ADAPTER_PLUGIN_LOAD_EXPORT "VCSML_LegacyAdapterPluginLoad"
#define VCSML_LEGACY_ADAPTER_PLUGIN_UNLOAD_EXPORT "VCSML_LegacyAdapterPluginUnload"

static_assert(offsetof(VCSML_LegacyHostAPI, invoke_service_for_plugin) + sizeof(void*) ==
    sizeof(VCSML_LegacyHostAPI), "VCSML legacy host API layout mismatch");
static_assert(offsetof(VCSML_LegacyHostRegistryAPI, unregister_service) +
    sizeof(void*) == sizeof(VCSML_LegacyHostRegistryAPI),
    "VCSML legacy host registry API layout mismatch");
