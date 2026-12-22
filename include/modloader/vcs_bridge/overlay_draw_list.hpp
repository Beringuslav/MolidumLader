#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

namespace vcsml_bridge {
namespace overlay {

static const uint32_t kDrawListMagic = 0x4C44434Fu; // OCDL
static const uint16_t kDrawListVersion = 1u;
static const uint32_t kMaxDrawListBytes = 48u * 1024u;
static const uint16_t kMaxDrawCommands = 512u;
static const uint32_t kMaxDrawTextBytes = 512u;

enum DrawCommandType : uint16_t {
    DrawFillRect = 1u,
    DrawOutlineRect = 2u,
    DrawLine = 3u,
    DrawText = 4u
};

#pragma pack(push, 1)
struct DrawListHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t command_count;
    uint32_t total_size;
    uint32_t reserved;
};

struct DrawCommandHeader {
    uint16_t type;
    uint16_t flags;
    uint32_t payload_size;
};

struct DrawRectPayload {
    float x;
    float y;
    float width;
    float height;
    uint32_t color; // 0xAARRGGBB
};

struct DrawOutlineRectPayload {
    float x;
    float y;
    float width;
    float height;
    uint32_t color; // 0xAARRGGBB
    float thickness;
};

struct DrawLinePayload {
    float x1;
    float y1;
    float x2;
    float y2;
    uint32_t color; // 0xAARRGGBB
    float thickness;
};

struct DrawTextPayload {
    float x;
    float y;
    uint32_t color; // 0xAARRGGBB
    uint16_t font_size;
    uint16_t flags; // reserved; must be zero in version 1
    uint32_t text_size;
};
#pragma pack(pop)

static inline int IsFiniteBounded(float value, float minimum, float maximum) {
    return isfinite(value) && value >= minimum && value <= maximum;
}

static inline int IsValidUtf8(const uint8_t* text, uint32_t size) {
    if (!text || size == 0) return 0;
    uint32_t i = 0;
    while (i < size) {
        const uint8_t lead = text[i++];
        if (lead == 0) return 0;
        if (lead <= 0x7Fu) continue;
        uint32_t codepoint = 0;
        uint32_t continuation = 0;
        if (lead >= 0xC2u && lead <= 0xDFu) {
            codepoint = lead & 0x1Fu; continuation = 1;
        } else if (lead >= 0xE0u && lead <= 0xEFu) {
            codepoint = lead & 0x0Fu; continuation = 2;
        } else if (lead >= 0xF0u && lead <= 0xF4u) {
            codepoint = lead & 0x07u; continuation = 3;
        } else return 0;
        if (continuation > size - i) return 0;
        for (uint32_t j = 0; j < continuation; ++j) {
            const uint8_t next = text[i++];
            if ((next & 0xC0u) != 0x80u) return 0;
            codepoint = (codepoint << 6) | (next & 0x3Fu);
        }
        if ((continuation == 1 && codepoint < 0x80u) ||
            (continuation == 2 && codepoint < 0x800u) ||
            (continuation == 3 && codepoint < 0x10000u) ||
            codepoint > 0x10FFFFu ||
            (codepoint >= 0xD800u && codepoint <= 0xDFFFu))
            return 0;
    }
    return 1;
}

static inline int ValidateDrawList(const void* data, uint32_t size) {
    if (!data || size < sizeof(DrawListHeader) || size > kMaxDrawListBytes)
        return 0;
    const uint8_t* bytes = (const uint8_t*)data;
    DrawListHeader list{};
    memcpy(&list, bytes, sizeof(list));
    if (list.magic != kDrawListMagic || list.version != kDrawListVersion ||
        list.reserved != 0 || list.total_size != size ||
        list.command_count > kMaxDrawCommands)
        return 0;

    uint32_t offset = (uint32_t)sizeof(DrawListHeader);
    for (uint16_t index = 0; index < list.command_count; ++index) {
        if (offset > size || sizeof(DrawCommandHeader) > size - offset)
            return 0;
        DrawCommandHeader command{};
        memcpy(&command, bytes + offset, sizeof(command));
        offset += (uint32_t)sizeof(command);
        if (command.flags != 0 || command.payload_size > size - offset)
            return 0;
        const uint8_t* payload = bytes + offset;

        if (command.type == DrawFillRect) {
            DrawRectPayload rect{};
            if (command.payload_size != sizeof(rect)) return 0;
            memcpy(&rect, payload, sizeof(rect));
            if (!IsFiniteBounded(rect.x, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(rect.y, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(rect.width, 0.01f, 16384.0f) ||
                !IsFiniteBounded(rect.height, 0.01f, 16384.0f))
                return 0;
        } else if (command.type == DrawOutlineRect) {
            DrawOutlineRectPayload rect{};
            if (command.payload_size != sizeof(rect)) return 0;
            memcpy(&rect, payload, sizeof(rect));
            if (!IsFiniteBounded(rect.x, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(rect.y, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(rect.width, 0.01f, 16384.0f) ||
                !IsFiniteBounded(rect.height, 0.01f, 16384.0f) ||
                !IsFiniteBounded(rect.thickness, 0.1f, 64.0f))
                return 0;
        } else if (command.type == DrawLine) {
            DrawLinePayload line{};
            if (command.payload_size != sizeof(line)) return 0;
            memcpy(&line, payload, sizeof(line));
            if (!IsFiniteBounded(line.x1, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(line.y1, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(line.x2, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(line.y2, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(line.thickness, 0.1f, 64.0f))
                return 0;
        } else if (command.type == DrawText) {
            DrawTextPayload text{};
            if (command.payload_size < sizeof(text)) return 0;
            memcpy(&text, payload, sizeof(text));
            if (!IsFiniteBounded(text.x, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(text.y, -16384.0f, 16384.0f) ||
                text.font_size < 6u || text.font_size > 96u ||
                text.flags != 0 || text.text_size == 0 ||
                text.text_size > kMaxDrawTextBytes ||
                command.payload_size != sizeof(text) + text.text_size ||
                !IsValidUtf8(payload + sizeof(text), text.text_size))
                return 0;
        } else {
            return 0;
        }
        offset += command.payload_size;
    }
    return offset == size;
}

} // namespace overlay
} // namespace vcsml_bridge