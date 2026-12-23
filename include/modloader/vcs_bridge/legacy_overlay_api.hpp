#pragma once

#include <stdint.h>
#include <stddef.h>

#include <modloader/vcs_bridge/legacy_host_api.hpp>
#include <modloader/vcs_bridge/overlay_api.hpp>

#ifdef __cplusplus
extern "C" {
#endif

static const VCSML_LegacyHostAPI* g_vcsml_legacy_overlay_host_api = NULL;
static VCSML_BridgeHostAPI g_vcsml_legacy_overlay_bridge_host_api = {};

static uint32_t __cdecl VCSML_LegacyOverlayInvokeService(
    uint32_t service_id, uint16_t descriptor_version,
    uint16_t argument_count, const void* arguments,
    uint32_t arguments_size, uint16_t result_count,
    void* result, uint32_t result_capacity, uint32_t* result_size) {
    if (result_size) *result_size = 0;
    const VCSML_LegacyHostAPI* legacy = g_vcsml_legacy_overlay_host_api;
    if (!legacy || !legacy->invoke_service || !result_size ||
        (arguments_size && !arguments) || (result_capacity && !result) ||
        !vcsml_bridge::rpc::IsOverlayServiceMethod(service_id))
        return 0;

    const vcsml_bridge::rpc::ServiceSchemaDescriptor* schema =
        vcsml_bridge::rpc::FindServiceSchema(service_id);
    if (!schema || schema->descriptor_version != descriptor_version ||
        schema->argument_count != argument_count ||
        schema->result_count != result_count ||
        !vcsml_bridge::rpc::ValidateServiceArguments(
            service_id, arguments, arguments_size))
        return 0;

    uint32_t output_size = result_capacity;
    const uint32_t status = legacy->invoke_service(
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(service_id),
        arguments, arguments_size, result, &output_size);
    *result_size = output_size;
    return status == VCSML_LEGACY_HOST_SERVICE_SUCCESS &&
        output_size <= result_capacity;
}

static inline const VCSML_BridgeHostAPI* VCSML_LegacyOverlayBindHostAPI(
    const VCSML_LegacyHostAPI* legacy_host_api) {
    g_vcsml_legacy_overlay_host_api = NULL;
    g_vcsml_legacy_overlay_bridge_host_api = {};
    if (!legacy_host_api ||
        legacy_host_api->magic != VCSML_LEGACY_HOST_API_MAGIC ||
        legacy_host_api->abi_version != VCSML_LEGACY_HOST_API_VERSION ||
        legacy_host_api->struct_size <
            offsetof(VCSML_LegacyHostAPI, invoke_service) +
                sizeof(legacy_host_api->invoke_service) ||
        !legacy_host_api->invoke_service)
        return NULL;

    g_vcsml_legacy_overlay_host_api = legacy_host_api;
    g_vcsml_legacy_overlay_bridge_host_api.size =
        (uint32_t)sizeof(g_vcsml_legacy_overlay_bridge_host_api);
    g_vcsml_legacy_overlay_bridge_host_api.abi_version =
        VCSML_BRIDGE_ABI_VERSION;
    g_vcsml_legacy_overlay_bridge_host_api.invoke_service =
        &VCSML_LegacyOverlayInvokeService;
    return &g_vcsml_legacy_overlay_bridge_host_api;
}

#ifdef __cplusplus
}
#endif
