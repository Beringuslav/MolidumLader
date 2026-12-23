#pragma once

#include <stdint.h>

// Optional VCS x86-worker extension carried in modloader_t::_rsvc.
// Legacy plugins may ignore this deprecated reserved field. An adapter must
// check struct_size and abi_version before using the function pointer.
#define VCSML_LEGACY_HOST_API_VERSION 1u

#define VCSML_LEGACY_HOST_SERVICE_SUCCESS 0u
#define VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE 1u
#define VCSML_LEGACY_HOST_SERVICE_FAILED 2u
#define VCSML_LEGACY_HOST_SERVICE_BUFFER_TOO_SMALL 3u
#define VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT 4u
#define VCSML_LEGACY_HOST_SERVICE_TRANSPORT_FAILURE 5u

typedef uint32_t (__cdecl *VCSML_LegacyInvokeHostServiceFn)(
    uint32_t service_id,
    const void* input,
    uint32_t input_size,
    void* output,
    uint32_t* inout_output_size);

typedef struct VCSML_LegacyHostAPI {
    uint32_t struct_size;
    uint32_t abi_version;
    VCSML_LegacyInvokeHostServiceFn invoke_service;
} VCSML_LegacyHostAPI;

static_assert(sizeof(VCSML_LegacyHostAPI) == 8 + sizeof(void*),
    "VCSML legacy host API layout mismatch");
