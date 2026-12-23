#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <modloader/vcs_bridge/bridge_protocol.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VCSML_OverlayHandle {
    uint64_t token;
    uint32_t generation;
    uint32_t reserved;
} VCSML_OverlayHandle;

/* Opaque, generation-checked texture handle scoped to one registered overlay. */
typedef struct VCSML_OverlayTextureHandle {
    uint64_t token;
    uint32_t generation;
    uint32_t reserved;
} VCSML_OverlayTextureHandle;

enum VCSML_OverlayInputCapture {
    VCSML_OVERLAY_CAPTURE_NONE = 0,
    VCSML_OVERLAY_CAPTURE_KEYBOARD = 1u << 0,
    VCSML_OVERLAY_CAPTURE_MOUSE = 1u << 1,
    VCSML_OVERLAY_CAPTURE_TEXT = 1u << 2
};

enum VCSML_OverlayInputEventType {
    VCSML_OVERLAY_EVENT_KEY_DOWN = 1,
    VCSML_OVERLAY_EVENT_KEY_UP = 2,
    VCSML_OVERLAY_EVENT_TEXT = 3,
    VCSML_OVERLAY_EVENT_MOUSE_MOVE = 4,
    VCSML_OVERLAY_EVENT_MOUSE_BUTTON_DOWN = 5,
    VCSML_OVERLAY_EVENT_MOUSE_BUTTON_UP = 6,
    VCSML_OVERLAY_EVENT_MOUSE_WHEEL = 7,
    VCSML_OVERLAY_EVENT_FOCUS_GAINED = 8,
    VCSML_OVERLAY_EVENT_FOCUS_LOST = 9,
    VCSML_OVERLAY_EVENT_MOUSE_LEAVE = 10
};

typedef struct VCSML_OverlayInputEvent {
    uint32_t type;
    uint32_t code;
    int32_t x;
    int32_t y;
    int32_t value;
    uint32_t modifiers;
    uint64_t sequence;
} VCSML_OverlayInputEvent;

static inline uint32_t VCSML_OverlayInvoke(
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
    return host->invoke_service(service_id,
        vcsml_bridge::rpc::kServiceDescriptorVersion,
        argument_count, arguments, arguments_size,
        result_count, result, result_capacity, result_size);
}

static inline uint32_t VCSML_OverlayAppendValue(
    uint8_t* output, uint32_t capacity, uint32_t* offset,
    uint32_t field_id, uint16_t type, const void* value, uint32_t value_size) {
    if (!output || !offset || (value_size && !value) ||
        *offset > capacity || sizeof(vcsml_bridge::rpc::ValueHeader) >
            capacity - *offset ||
        value_size > capacity - *offset -
            sizeof(vcsml_bridge::rpc::ValueHeader))
        return 0;
    vcsml_bridge::rpc::ValueHeader header = {};
    header.field_id = field_id;
    header.value_type = type;
    header.value_size = value_size;
    memcpy(output + *offset, &header, sizeof(header));
    *offset += sizeof(header);
    if (value_size) memcpy(output + *offset, value, value_size);
    *offset += value_size;
    return 1;
}

static inline uint32_t VCSML_OverlayReadValue(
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
        offset += sizeof(header);
        if (header.field_id == field_id) {
            if (header.value_type != expected_type ||
                header.value_size != output_size)
                return 0;
            memcpy(output, bytes + offset, output_size);
            return 1;
        }
        offset += header.value_size;
    }
    return 0;
}

static inline uint32_t VCSML_OverlayRegister(
    const VCSML_BridgeHostAPI* host, int32_t z_order,
    VCSML_OverlayHandle* output) {
    if (output) memset(output, 0, sizeof(*output));
    if (!output) return 0;
    uint8_t arguments[sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(z_order)] = {};
    uint32_t offset = 0;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset,
            1, vcsml_bridge::rpc::ValueInt32, &z_order, sizeof(z_order)))
        return 0;
    uint8_t result[sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t) +
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint32_t)] = {};
    uint32_t result_size = 0;
    if (!VCSML_OverlayInvoke(host, vcsml_bridge::rpc::ServiceOverlayRegister,
            1, arguments, offset, 2, result, sizeof(result), &result_size))
        return 0;
    return result_size == sizeof(result) &&
        VCSML_OverlayReadValue(result, result_size, 2, 1,
            vcsml_bridge::rpc::ValueUInt64, &output->token,
            sizeof(output->token)) &&
        VCSML_OverlayReadValue(result, result_size, 2, 2,
            vcsml_bridge::rpc::ValueUInt32, &output->generation,
            sizeof(output->generation)) &&
        output->token != 0 && output->generation != 0;
}

static inline uint32_t VCSML_OverlaySetVisible(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayHandle handle,
    uint32_t visible) {
    if (!handle.token || !handle.generation || visible > 1) return 0;
    uint8_t arguments[sizeof(vcsml_bridge::rpc::ValueHeader) * 3 +
        sizeof(uint64_t) + sizeof(uint32_t) + sizeof(uint8_t)] = {};
    uint32_t offset = 0;
    const uint8_t visible_byte = (uint8_t)visible;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &handle.token, sizeof(handle.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &handle.generation, sizeof(handle.generation)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 3,
            vcsml_bridge::rpc::ValueBool, &visible_byte, sizeof(visible_byte)))
        return 0;
    uint32_t result_size = 0;
    return VCSML_OverlayInvoke(host, vcsml_bridge::rpc::ServiceOverlaySetVisible,
        3, arguments, offset, 0, NULL, 0, &result_size) && result_size == 0;
}

static inline uint32_t VCSML_OverlaySetInputCapture(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayHandle handle,
    uint32_t capture_flags) {
    if (!handle.token || !handle.generation ||
        (capture_flags & ~(VCSML_OVERLAY_CAPTURE_KEYBOARD |
            VCSML_OVERLAY_CAPTURE_MOUSE | VCSML_OVERLAY_CAPTURE_TEXT)) != 0)
        return 0;
    uint8_t arguments[sizeof(vcsml_bridge::rpc::ValueHeader) * 3 +
        sizeof(uint64_t) + sizeof(uint32_t) * 2] = {};
    uint32_t offset = 0;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &handle.token, sizeof(handle.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &handle.generation, sizeof(handle.generation)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 3,
            vcsml_bridge::rpc::ValueUInt32, &capture_flags, sizeof(capture_flags)))
        return 0;
    uint32_t result_size = 0;
    return VCSML_OverlayInvoke(host,
        vcsml_bridge::rpc::ServiceOverlaySetInputCapture,
        3, arguments, offset, 0, NULL, 0, &result_size) && result_size == 0;
}

static inline uint32_t VCSML_OverlayPollInput(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayInputEvent* output) {
    if (output) memset(output, 0, sizeof(*output));
    if (!output) return 0;
    uint8_t result[7 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint64_t))] = {};
    uint32_t result_size = 0;
    if (!VCSML_OverlayInvoke(host,
            vcsml_bridge::rpc::ServiceOverlayPollInput,
            0, NULL, 0, 7, result, sizeof(result), &result_size))
        return 0;
    return VCSML_OverlayReadValue(result, result_size, 7, 1,
            vcsml_bridge::rpc::ValueUInt32, &output->type, sizeof(output->type)) &&
        VCSML_OverlayReadValue(result, result_size, 7, 2,
            vcsml_bridge::rpc::ValueUInt32, &output->code, sizeof(output->code)) &&
        VCSML_OverlayReadValue(result, result_size, 7, 3,
            vcsml_bridge::rpc::ValueInt32, &output->x, sizeof(output->x)) &&
        VCSML_OverlayReadValue(result, result_size, 7, 4,
            vcsml_bridge::rpc::ValueInt32, &output->y, sizeof(output->y)) &&
        VCSML_OverlayReadValue(result, result_size, 7, 5,
            vcsml_bridge::rpc::ValueInt32, &output->value, sizeof(output->value)) &&
        VCSML_OverlayReadValue(result, result_size, 7, 6,
            vcsml_bridge::rpc::ValueUInt32, &output->modifiers, sizeof(output->modifiers)) &&
        VCSML_OverlayReadValue(result, result_size, 7, 7,
            vcsml_bridge::rpc::ValueUInt64, &output->sequence, sizeof(output->sequence));
}


static inline uint32_t VCSML_OverlaySubmitDrawList(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayHandle handle,
    const void* draw_list, uint32_t draw_list_size) {
    if (!handle.token || !handle.generation ||
        !vcsml_bridge::overlay::ValidateDrawList(draw_list, draw_list_size))
        return 0;
    uint8_t arguments[
        3 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(uint64_t) + sizeof(uint32_t) +
        vcsml_bridge::overlay::kMaxDrawListBytes] = {};
    uint32_t offset = 0;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &handle.token, sizeof(handle.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &handle.generation, sizeof(handle.generation)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 3,
            vcsml_bridge::rpc::ValueBytes, draw_list, draw_list_size))
        return 0;
    uint32_t result_size = 0;
    return VCSML_OverlayInvoke(host,
        vcsml_bridge::rpc::ServiceOverlaySubmitDrawList,
        3, arguments, offset, 0, NULL, 0, &result_size) && result_size == 0;
}

/* Creates a row-major RGBA8 texture. Upload it in ordered chunks with
   VCSML_OverlayWriteTexture; it becomes drawable after the final byte. */
static inline uint32_t VCSML_OverlayCreateTexture(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayHandle overlay,
    uint32_t width, uint32_t height, VCSML_OverlayTextureHandle* output) {
    if (output) memset(output, 0, sizeof(*output));
    if (!output || !overlay.token || !overlay.generation ||
        overlay.reserved != 0 || width == 0 || height == 0 ||
        width > 2048u || height > 2048u ||
        (uint64_t)width * height * 4u > 4u * 1024u * 1024u)
        return 0;
    uint8_t arguments[4 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(uint64_t) + 3 * sizeof(uint32_t)] = {};
    uint32_t offset = 0;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &overlay.token, sizeof(overlay.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &overlay.generation, sizeof(overlay.generation)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 3,
            vcsml_bridge::rpc::ValueUInt32, &width, sizeof(width)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 4,
            vcsml_bridge::rpc::ValueUInt32, &height, sizeof(height)))
        return 0;
    uint8_t result[2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        sizeof(uint64_t) + sizeof(uint32_t)] = {};
    uint32_t result_size = 0;
    if (!VCSML_OverlayInvoke(host,
            vcsml_bridge::rpc::ServiceOverlayCreateTexture,
            4, arguments, offset, 2, result, sizeof(result), &result_size) ||
        result_size != sizeof(result) ||
        !VCSML_OverlayReadValue(result, result_size, 2, 1,
            vcsml_bridge::rpc::ValueUInt64, &output->token,
            sizeof(output->token)) ||
        !VCSML_OverlayReadValue(result, result_size, 2, 2,
            vcsml_bridge::rpc::ValueUInt32, &output->generation,
            sizeof(output->generation)) ||
        output->token == 0 || output->generation == 0) {
        memset(output, 0, sizeof(*output));
        return 0;
    }
    return 1;
}

static inline uint32_t VCSML_OverlayWriteTexture(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayHandle overlay,
    VCSML_OverlayTextureHandle texture, uint32_t offset,
    const void* rgba_bytes, uint32_t byte_count) {
    if (!overlay.token || !overlay.generation || overlay.reserved != 0 ||
        !texture.token || !texture.generation || texture.reserved != 0 ||
        !rgba_bytes || byte_count == 0 ||
        byte_count > vcsml_bridge::overlay::kMaxTextureChunkBytes)
        return 0;
    uint8_t arguments[6 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        2 * sizeof(uint64_t) + 3 * sizeof(uint32_t) +
        vcsml_bridge::overlay::kMaxTextureChunkBytes] = {};
    uint32_t write_offset = 0;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &write_offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &overlay.token, sizeof(overlay.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &write_offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &overlay.generation, sizeof(overlay.generation)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &write_offset, 3,
            vcsml_bridge::rpc::ValueUInt64, &texture.token, sizeof(texture.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &write_offset, 4,
            vcsml_bridge::rpc::ValueUInt32, &texture.generation, sizeof(texture.generation)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &write_offset, 5,
            vcsml_bridge::rpc::ValueUInt32, &offset, sizeof(offset)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &write_offset, 6,
            vcsml_bridge::rpc::ValueBytes, rgba_bytes, byte_count))
        return 0;
    uint32_t result_size = 0;
    return VCSML_OverlayInvoke(host,
        vcsml_bridge::rpc::ServiceOverlayWriteTexture,
        6, arguments, write_offset, 0, NULL, 0, &result_size) && result_size == 0;
}

static inline uint32_t VCSML_OverlayDestroyTexture(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayHandle overlay,
    VCSML_OverlayTextureHandle texture) {
    if (!overlay.token || !overlay.generation || overlay.reserved != 0 ||
        !texture.token || !texture.generation || texture.reserved != 0)
        return 0;
    uint8_t arguments[4 * sizeof(vcsml_bridge::rpc::ValueHeader) +
        2 * sizeof(uint64_t) + 2 * sizeof(uint32_t)] = {};
    uint32_t offset = 0;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &overlay.token, sizeof(overlay.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &overlay.generation, sizeof(overlay.generation)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 3,
            vcsml_bridge::rpc::ValueUInt64, &texture.token, sizeof(texture.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 4,
            vcsml_bridge::rpc::ValueUInt32, &texture.generation, sizeof(texture.generation)))
        return 0;
    uint32_t result_size = 0;
    return VCSML_OverlayInvoke(host,
        vcsml_bridge::rpc::ServiceOverlayDestroyTexture,
        4, arguments, offset, 0, NULL, 0, &result_size) && result_size == 0;
}

static inline uint32_t VCSML_OverlayUnregister(
    const VCSML_BridgeHostAPI* host, VCSML_OverlayHandle handle) {
    if (!handle.token || !handle.generation) return 0;
    uint8_t arguments[sizeof(vcsml_bridge::rpc::ValueHeader) * 2 +
        sizeof(uint64_t) + sizeof(uint32_t)] = {};
    uint32_t offset = 0;
    if (!VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &handle.token, sizeof(handle.token)) ||
        !VCSML_OverlayAppendValue(arguments, sizeof(arguments), &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &handle.generation, sizeof(handle.generation)))
        return 0;
    uint32_t result_size = 0;
    return VCSML_OverlayInvoke(host,
        vcsml_bridge::rpc::ServiceOverlayUnregister,
        2, arguments, offset, 0, NULL, 0, &result_size) && result_size == 0;
}

#ifdef __cplusplus
}
#endif
