#pragma once
#include <modloader/vcs_bridge/legacy_host_api.hpp>
#include <modloader/vcs_bridge/entity_api.hpp>

#ifdef __cplusplus
extern "C" {
#endif

// Legacy adapters use explicit plugin identity so calls from plugin-created
// threads remain scoped to the correct plugin and are rejected during unload.
static inline uint32_t VCSML_LegacyEntityInvoke(
    const VCSML_LegacyHostAPI* host, uint64_t plugin_id,
    uint32_t service_id, uint16_t argument_count, const void* arguments,
    uint32_t arguments_size, uint16_t result_count, void* result,
    uint32_t result_capacity, uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (!host || host->magic != VCSML_LEGACY_HOST_API_MAGIC ||
        host->abi_version != VCSML_LEGACY_HOST_API_VERSION ||
        host->struct_size < offsetof(VCSML_LegacyHostAPI,
            invoke_service_for_plugin) + sizeof(host->invoke_service_for_plugin) ||
        !host->invoke_service_for_plugin || !plugin_id ||
        !vcsml_bridge::rpc::IsEntityServiceMethod(service_id) ||
        (arguments_size && !arguments) || (result_capacity && !result) ||
        !result_size)
        return 0;
    uint32_t output_size = result_capacity;
    const uint32_t status = host->invoke_service_for_plugin(
        plugin_id, VCSML_LEGACY_HOST_SERVICE_ENTITY(service_id),
        arguments, arguments_size, result, &output_size);
    if (status != VCSML_LEGACY_HOST_SERVICE_SUCCESS ||
        output_size > result_capacity)
        return 0;
    *result_size = output_size;
    (void)argument_count;
    (void)result_count;
    return 1;
}

static inline uint32_t VCSML_LegacyEntityEnumerate(
    const VCSML_LegacyHostAPI* host, uint64_t plugin_id,
    uint32_t cursor, uint32_t max_entries,
    VCSML_EntitySnapshotEntry* entries, uint32_t entry_capacity,
    uint32_t* entries_written, uint32_t* next_cursor) {
    if (entries_written) *entries_written = 0;
    if (next_cursor) *next_cursor = 0;
    if (!entries_written || !next_cursor || !entries || !max_entries ||
        max_entries > vcsml_bridge::rpc::kMaxEntitySnapshotEntries ||
        entry_capacity < max_entries)
        return 0;
    uint8_t arguments[2 * (sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(uint32_t))] = {};
    uint32_t argument_size = 0;
    if (!VCSML_EntityAppendValue(arguments, sizeof(arguments), &argument_size,
            1, vcsml_bridge::rpc::ValueUInt32, &cursor, sizeof(cursor)) ||
        !VCSML_EntityAppendValue(arguments, sizeof(arguments), &argument_size,
            2, vcsml_bridge::rpc::ValueUInt32, &max_entries, sizeof(max_entries)))
        return 0;
    uint8_t result[3 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        2 * sizeof(uint32_t) + vcsml_bridge::rpc::kMaxEntitySnapshotBytes] = {};
    uint32_t result_size = 0;
    if (!VCSML_LegacyEntityInvoke(host, plugin_id,
            vcsml_bridge::rpc::ServiceEntitySnapshot, 2, arguments,
            argument_size, 3, result, sizeof(result), &result_size))
        return 0;
    uint32_t returned_cursor = 0, returned_count = 0;
    if (!VCSML_EntityReadValue(result, result_size, 3, 1,
            vcsml_bridge::rpc::ValueUInt32, &returned_cursor, sizeof(returned_cursor)) ||
        !VCSML_EntityReadValue(result, result_size, 3, 2,
            vcsml_bridge::rpc::ValueUInt32, &returned_count, sizeof(returned_count)) ||
        returned_count > max_entries || returned_count > entry_capacity ||
        (returned_count == 0 && returned_cursor != 0) ||
        (returned_cursor != 0 && returned_cursor <= cursor) ||
        !VCSML_EntityReadValue(result, result_size, 3, 3,
            vcsml_bridge::rpc::ValueBytes, entries,
            returned_count * sizeof(VCSML_EntitySnapshotEntry)))
        return 0;
    for (uint32_t i = 0; i < returned_count; ++i)
        if (!entries[i].handle || entries[i].kind == VCSML_ENTITY_KIND_UNKNOWN ||
            entries[i].kind > VCSML_ENTITY_KIND_TRAIN)
            return 0;
    *entries_written = returned_count;
    *next_cursor = returned_cursor;
    return 1;
}

static inline uint32_t VCSML_LegacyEntityGetPosition(
    const VCSML_LegacyHostAPI* host, uint64_t plugin_id, uint64_t handle,
    VCSML_EntityVector3* position) {
    if (position) memset(position, 0, sizeof(*position));
    if (!handle || !position) return 0;
    uint8_t arguments[sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(handle)] = {};
    uint32_t argument_size = 0;
    if (!VCSML_EntityAppendValue(arguments, sizeof(arguments), &argument_size,
            1, vcsml_bridge::rpc::ValueUInt64, &handle, sizeof(handle)))
        return 0;
    uint8_t result[3 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(float))] = {};
    uint32_t result_size = 0;
    if (!VCSML_LegacyEntityInvoke(host, plugin_id,
            vcsml_bridge::rpc::ServiceEntityGetPosition, 1, arguments,
            argument_size, 3, result, sizeof(result), &result_size) ||
        !VCSML_EntityReadValue(result, result_size, 3, 1,
            vcsml_bridge::rpc::ValueFloat32, &position->x, sizeof(float)) ||
        !VCSML_EntityReadValue(result, result_size, 3, 2,
            vcsml_bridge::rpc::ValueFloat32, &position->y, sizeof(float)) ||
        !VCSML_EntityReadValue(result, result_size, 3, 3,
            vcsml_bridge::rpc::ValueFloat32, &position->z, sizeof(float))) {
        memset(position, 0, sizeof(*position));
        return 0;
    }
    return 1;
}

static inline uint32_t VCSML_LegacyEntityGetTransform(
    const VCSML_LegacyHostAPI* host, uint64_t plugin_id, uint64_t handle,
    VCSML_EntityTransform* transform) {
    if (transform) memset(transform, 0, sizeof(*transform));
    if (!handle || !transform) return 0;
    uint8_t arguments[sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(handle)] = {};
    uint32_t argument_size = 0;
    if (!VCSML_EntityAppendValue(arguments, sizeof(arguments), &argument_size,
            1, vcsml_bridge::rpc::ValueUInt64, &handle, sizeof(handle)))
        return 0;
    uint8_t result[12 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(float))] = {};
    uint32_t result_size = 0;
    if (!VCSML_LegacyEntityInvoke(host, plugin_id,
            vcsml_bridge::rpc::ServiceEntityGetTransform, 1, arguments,
            argument_size, 12, result, sizeof(result), &result_size))
        return 0;
    float* fields[] = {
        &transform->basis_right.x, &transform->basis_right.y, &transform->basis_right.z,
        &transform->basis_up.x, &transform->basis_up.y, &transform->basis_up.z,
        &transform->basis_at.x, &transform->basis_at.y, &transform->basis_at.z,
        &transform->position.x, &transform->position.y, &transform->position.z
    };
    for (uint32_t i = 0; i < 12; ++i) {
        if (!VCSML_EntityReadValue(result, result_size, 12, i + 1,
                vcsml_bridge::rpc::ValueFloat32, fields[i], sizeof(float))) {
            memset(transform, 0, sizeof(*transform));
            return 0;
        }
    }
    return 1;
}

static inline uint32_t VCSML_LegacyEntityGetBasicInfo(
    const VCSML_LegacyHostAPI* host, uint64_t plugin_id, uint64_t handle,
    VCSML_EntityKind* kind, int32_t* model_index) {
    if (kind) *kind = VCSML_ENTITY_KIND_UNKNOWN;
    if (model_index) *model_index = -1;
    if (!handle || !kind || !model_index) return 0;
    uint8_t arguments[sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(handle)] = {};
    uint32_t argument_size = 0;
    if (!VCSML_EntityAppendValue(arguments, sizeof(arguments), &argument_size,
            1, vcsml_bridge::rpc::ValueUInt64, &handle, sizeof(handle)))
        return 0;
    uint8_t result[2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(uint32_t) + sizeof(int32_t)] = {};
    uint32_t result_size = 0;
    if (!VCSML_LegacyEntityInvoke(host, plugin_id,
            vcsml_bridge::rpc::ServiceEntityGetBasicInfo, 1, arguments,
            argument_size, 2, result, sizeof(result), &result_size) ||
        !VCSML_EntityReadValue(result, result_size, 2, 1,
            vcsml_bridge::rpc::ValueUInt32, kind, sizeof(*kind)) ||
        !VCSML_EntityReadValue(result, result_size, 2, 2,
            vcsml_bridge::rpc::ValueInt32, model_index, sizeof(*model_index)) ||
        *kind == VCSML_ENTITY_KIND_UNKNOWN || *kind > VCSML_ENTITY_KIND_TRAIN) {
        *kind = VCSML_ENTITY_KIND_UNKNOWN;
        *model_index = -1;
        return 0;
    }
    return 1;
}

#ifdef __cplusplus
}
#endif
