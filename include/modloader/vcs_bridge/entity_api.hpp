#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <modloader/vcs_bridge/bridge_protocol.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t VCSML_EntityKind;
#define VCSML_ENTITY_KIND_UNKNOWN 0u
#define VCSML_ENTITY_KIND_ENTITY 1u
#define VCSML_ENTITY_KIND_BUILDING 2u
#define VCSML_ENTITY_KIND_TREADABLE 3u
#define VCSML_ENTITY_KIND_DUMMY 4u
#define VCSML_ENTITY_KIND_DUMMY_OBJECT 5u
#define VCSML_ENTITY_KIND_PHYSICAL 6u
#define VCSML_ENTITY_KIND_CUTSCENE_OBJECT 7u
#define VCSML_ENTITY_KIND_OBJECT 8u
#define VCSML_ENTITY_KIND_PROJECTILE 9u
#define VCSML_ENTITY_KIND_STINGER_SEGMENT 10u
#define VCSML_ENTITY_KIND_CIVILIAN_PED 11u
#define VCSML_ENTITY_KIND_PED 12u
#define VCSML_ENTITY_KIND_COP_PED 13u
#define VCSML_ENTITY_KIND_EMERGENCY_PED 14u
#define VCSML_ENTITY_KIND_PLAYER_PED 15u
#define VCSML_ENTITY_KIND_VEHICLE 16u
#define VCSML_ENTITY_KIND_AUTOMOBILE 17u
#define VCSML_ENTITY_KIND_BIKE 18u
#define VCSML_ENTITY_KIND_BOAT 19u
#define VCSML_ENTITY_KIND_HELICOPTER 20u
#define VCSML_ENTITY_KIND_PLANE 21u
#define VCSML_ENTITY_KIND_TRAIN 22u

#pragma pack(push, 1)
typedef struct VCSML_EntitySnapshotEntry {
    uint64_t handle;
    VCSML_EntityKind kind;
} VCSML_EntitySnapshotEntry;

typedef struct VCSML_EntityVector3 {
    float x;
    float y;
    float z;
} VCSML_EntityVector3;

typedef struct VCSML_EntityTransform {
    VCSML_EntityVector3 basis_right;
    VCSML_EntityVector3 basis_up;
    VCSML_EntityVector3 basis_at;
    VCSML_EntityVector3 position;
} VCSML_EntityTransform;
#pragma pack(pop)

#ifdef __cplusplus
static_assert(sizeof(VCSML_EntitySnapshotEntry) ==
    vcsml_bridge::rpc::kEntitySnapshotWireEntrySize,
    "VCS entity snapshot wire entry ABI mismatch");
#endif

static inline uint32_t VCSML_EntityInvoke(
    const VCSML_BridgeHostAPI* host, uint32_t service_id,
    uint16_t argument_count, const void* arguments, uint32_t arguments_size,
    uint16_t result_count, void* result, uint32_t result_capacity,
    uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (!host || host->abi_version != VCSML_BRIDGE_ABI_VERSION ||
        host->size < offsetof(VCSML_BridgeHostAPI, invoke_service) +
            sizeof(host->invoke_service) ||
        !host->invoke_service || !result_size)
        return 0;
    if (!host->invoke_service(service_id,
            vcsml_bridge::rpc::kServiceDescriptorVersion,
            argument_count, arguments, arguments_size,
            result_count, result, result_capacity, result_size) ||
        *result_size > result_capacity) {
        *result_size = 0;
        return 0;
    }
    return 1;
}

static inline uint32_t VCSML_EntityAppendValue(
    uint8_t* output, uint32_t capacity, uint32_t* offset,
    uint32_t field_id, uint16_t type, const void* value, uint32_t value_size) {
    if (!output || !offset || (value_size && !value) ||
        *offset > capacity ||
        sizeof(vcsml_bridge::rpc::ValueHeader) > capacity - *offset ||
        value_size > capacity - *offset -
            sizeof(vcsml_bridge::rpc::ValueHeader))
        return 0;
    vcsml_bridge::rpc::ValueHeader header = {};
    header.field_id = field_id;
    header.value_type = type;
    header.value_size = value_size;
    memcpy(output + *offset, &header, sizeof(header));
    *offset += (uint32_t)sizeof(header);
    if (value_size) memcpy(output + *offset, value, value_size);
    *offset += value_size;
    return 1;
}

static inline uint32_t VCSML_EntityReadValue(
    const void* input, uint32_t input_size, uint16_t expected_count,
    uint32_t field_id, uint16_t expected_type, void* output,
    uint32_t output_size) {
    if (!input || !output ||
        !vcsml_bridge::rpc::ValidateValueSequence(
            input, input_size, expected_count))
        return 0;
    const uint8_t* bytes = (const uint8_t*)input;
    uint32_t offset = 0;
    for (uint16_t i = 0; i < expected_count; ++i) {
        vcsml_bridge::rpc::ValueHeader header = {};
        memcpy(&header, bytes + offset, sizeof(header));
        offset += (uint32_t)sizeof(header);
        if (header.field_id == field_id) {
            if (header.value_type != expected_type ||
                header.value_size != output_size)
                return 0;
            if (output_size) memcpy(output, bytes + offset, output_size);
            return 1;
        }
        offset += header.value_size;
    }
    return 0;
}

// Returns one page of generation-checked handles. Pass next_cursor back into
// the next call; a zero next_cursor means enumeration is complete.
static inline void VCSML_EntityClearSnapshotEntries(
    VCSML_EntitySnapshotEntry* entries, uint32_t max_entries,
    uint32_t entry_capacity) {
    if (!entries) return;
    const uint32_t clear_count =
        max_entries < entry_capacity ? max_entries : entry_capacity;
    if (clear_count <= vcsml_bridge::rpc::kMaxEntitySnapshotEntries)
        memset(entries, 0, clear_count * sizeof(*entries));
}

static inline uint32_t VCSML_EntityEnumerate(
    const VCSML_BridgeHostAPI* host, uint32_t cursor,
    uint32_t max_entries, VCSML_EntitySnapshotEntry* entries,
    uint32_t entry_capacity, uint32_t* entries_written,
    uint32_t* next_cursor) {
    if (entries_written) *entries_written = 0;
    if (next_cursor) *next_cursor = 0;
    VCSML_EntityClearSnapshotEntries(entries, max_entries, entry_capacity);
    if (!entries || !entries_written || !next_cursor ||
        max_entries == 0 ||
        max_entries > vcsml_bridge::rpc::kMaxEntitySnapshotEntries ||
        max_entries > entry_capacity)
        return 0;

    uint8_t arguments[
        2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        2 * sizeof(uint32_t)] = {};
    uint32_t argument_offset = 0;
    if (!VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 1, vcsml_bridge::rpc::ValueUInt32,
            &cursor, (uint32_t)sizeof(cursor)) ||
        !VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 2, vcsml_bridge::rpc::ValueUInt32,
            &max_entries, (uint32_t)sizeof(max_entries)))
        return 0;

    uint8_t result[
        3 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        2 * sizeof(uint32_t) +
        vcsml_bridge::rpc::kMaxEntitySnapshotBytes] = {};
    uint32_t result_size = 0;
    if (!VCSML_EntityInvoke(host,
            vcsml_bridge::rpc::ServiceEntitySnapshot,
            2, arguments, argument_offset, 3,
            result, (uint32_t)sizeof(result), &result_size))
        return 0;

    uint32_t returned_cursor = 0;
    uint32_t returned_count = 0;
    VCSML_EntitySnapshotEntry decoded[
        vcsml_bridge::rpc::kMaxEntitySnapshotEntries] = {};
    if (!VCSML_EntityReadValue(result, result_size, 3, 1,
            vcsml_bridge::rpc::ValueUInt32, &returned_cursor,
            (uint32_t)sizeof(returned_cursor)) ||
        !VCSML_EntityReadValue(result, result_size, 3, 2,
            vcsml_bridge::rpc::ValueUInt32, &returned_count,
            (uint32_t)sizeof(returned_count)) ||
        returned_count > max_entries ||
        returned_count > entry_capacity ||
        (returned_count == 0 && returned_cursor != 0) ||
        (returned_cursor != 0 && returned_cursor <= cursor) ||
        !VCSML_EntityReadValue(result, result_size, 3, 3,
            vcsml_bridge::rpc::ValueBytes, decoded,
            (uint32_t)(returned_count * sizeof(VCSML_EntitySnapshotEntry))))
        return 0;

    for (uint32_t i = 0; i < returned_count; ++i) {
        if (!decoded[i].handle ||
            decoded[i].kind == VCSML_ENTITY_KIND_UNKNOWN ||
            decoded[i].kind > VCSML_ENTITY_KIND_TRAIN)
            return 0;
    }
    if (returned_count)
        memcpy(entries, decoded,
            returned_count * sizeof(VCSML_EntitySnapshotEntry));
    *entries_written = returned_count;
    *next_cursor = returned_cursor;
    return 1;
}

static inline uint32_t VCSML_EntityGetPosition(
    const VCSML_BridgeHostAPI* host, uint64_t handle,
    VCSML_EntityVector3* position) {
    if (position) memset(position, 0, sizeof(*position));
    if (!handle || !position) return 0;

    uint8_t arguments[
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(handle)] = {};
    uint32_t argument_offset = 0;
    if (!VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 1, vcsml_bridge::rpc::ValueUInt64,
            &handle, (uint32_t)sizeof(handle)))
        return 0;

    uint8_t result[
        3 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(float))] = {};
    uint32_t result_size = 0;
    if (!VCSML_EntityInvoke(host,
            vcsml_bridge::rpc::ServiceEntityGetPosition,
            1, arguments, argument_offset, 3,
            result, (uint32_t)sizeof(result), &result_size) ||
        !VCSML_EntityReadValue(result, result_size, 3, 1,
            vcsml_bridge::rpc::ValueFloat32, &position->x,
            (uint32_t)sizeof(position->x)) ||
        !VCSML_EntityReadValue(result, result_size, 3, 2,
            vcsml_bridge::rpc::ValueFloat32, &position->y,
            (uint32_t)sizeof(position->y)) ||
        !VCSML_EntityReadValue(result, result_size, 3, 3,
            vcsml_bridge::rpc::ValueFloat32, &position->z,
            (uint32_t)sizeof(position->z))) {
        memset(position, 0, sizeof(*position));
        return 0;
    }
    return 1;
}

static inline uint32_t VCSML_EntitySetPosition(
    const VCSML_BridgeHostAPI* host, uint64_t handle,
    const VCSML_EntityVector3* position) {
    if (!handle || !position) return 0;
    uint8_t arguments[
        4 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(handle) + 3 * sizeof(float)] = {};
    uint32_t argument_offset = 0;
    if (!VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 1, vcsml_bridge::rpc::ValueUInt64,
            &handle, (uint32_t)sizeof(handle)) ||
        !VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 2, vcsml_bridge::rpc::ValueFloat32,
            &position->x, (uint32_t)sizeof(position->x)) ||
        !VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 3, vcsml_bridge::rpc::ValueFloat32,
            &position->y, (uint32_t)sizeof(position->y)) ||
        !VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 4, vcsml_bridge::rpc::ValueFloat32,
            &position->z, (uint32_t)sizeof(position->z)))
        return 0;
    uint32_t result_size = 0;
    return VCSML_EntityInvoke(host,
        vcsml_bridge::rpc::ServiceEntitySetPosition,
        4, arguments, argument_offset, 0, nullptr, 0, &result_size);
}

static inline uint32_t VCSML_EntitySetHeading(
    const VCSML_BridgeHostAPI* host, uint64_t handle, float heading) {
    if (!handle) return 0;
    uint8_t arguments[
        2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(handle) + sizeof(heading)] = {};
    uint32_t argument_offset = 0;
    if (!VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 1, vcsml_bridge::rpc::ValueUInt64,
            &handle, (uint32_t)sizeof(handle)) ||
        !VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 2, vcsml_bridge::rpc::ValueFloat32,
            &heading, (uint32_t)sizeof(heading)))
        return 0;
    uint32_t result_size = 0;
    return VCSML_EntityInvoke(host,
        vcsml_bridge::rpc::ServiceEntitySetHeading,
        2, arguments, argument_offset, 0, nullptr, 0, &result_size);
}

static inline uint32_t VCSML_EntityGetTransform(
    const VCSML_BridgeHostAPI* host, uint64_t handle,
    VCSML_EntityTransform* transform) {
    if (transform) memset(transform, 0, sizeof(*transform));
    if (!handle || !transform) return 0;
    uint8_t arguments[
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(handle)] = {};
    uint32_t argument_offset = 0;
    if (!VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 1, vcsml_bridge::rpc::ValueUInt64,
            &handle, (uint32_t)sizeof(handle)))
        return 0;
    uint8_t result[
        12 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(float))] = {};
    uint32_t result_size = 0;
    if (!VCSML_EntityInvoke(host,
            vcsml_bridge::rpc::ServiceEntityGetTransform,
            1, arguments, argument_offset, 12,
            result, (uint32_t)sizeof(result), &result_size))
        return 0;
    float* fields[12] = {
        &transform->basis_right.x, &transform->basis_right.y,
        &transform->basis_right.z, &transform->basis_up.x,
        &transform->basis_up.y, &transform->basis_up.z,
        &transform->basis_at.x, &transform->basis_at.y,
        &transform->basis_at.z, &transform->position.x,
        &transform->position.y, &transform->position.z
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

static inline uint32_t VCSML_EntityGetBasicInfo(
    const VCSML_BridgeHostAPI* host, uint64_t handle,
    VCSML_EntityKind* kind, int32_t* model_index) {
    if (kind) *kind = VCSML_ENTITY_KIND_UNKNOWN;
    if (model_index) *model_index = -1;
    if (!handle || !kind || !model_index) return 0;

    uint8_t arguments[
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(handle)] = {};
    uint32_t argument_offset = 0;
    if (!VCSML_EntityAppendValue(arguments, (uint32_t)sizeof(arguments),
            &argument_offset, 1, vcsml_bridge::rpc::ValueUInt64,
            &handle, (uint32_t)sizeof(handle)))
        return 0;

    uint8_t result[
        2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(uint32_t) + sizeof(int32_t)] = {};
    uint32_t result_size = 0;
    if (!VCSML_EntityInvoke(host,
            vcsml_bridge::rpc::ServiceEntityGetBasicInfo,
            1, arguments, argument_offset, 2,
            result, (uint32_t)sizeof(result), &result_size))
        return 0;

    if (!VCSML_EntityReadValue(result, result_size, 2, 1,
            vcsml_bridge::rpc::ValueUInt32, kind, (uint32_t)sizeof(*kind)) ||
        !VCSML_EntityReadValue(result, result_size, 2, 2,
            vcsml_bridge::rpc::ValueInt32, model_index,
            (uint32_t)sizeof(*model_index)) ||
        *kind == VCSML_ENTITY_KIND_UNKNOWN ||
        *kind > VCSML_ENTITY_KIND_TRAIN) {
        *kind = VCSML_ENTITY_KIND_UNKNOWN;
        *model_index = -1;
        return 0;
    }
    return 1;
}

#ifdef __cplusplus
}
#endif
