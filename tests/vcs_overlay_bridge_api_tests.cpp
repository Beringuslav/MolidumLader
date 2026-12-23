#include <modloader/vcs_bridge/overlay_api.hpp>
#include <cassert>
#include <cstdint>
#include <cstring>

namespace {
uint32_t g_last_service = 0;
uint16_t g_last_arguments = 0;
uint32_t g_last_payload_size = 0;
uint32_t g_calls = 0;
bool g_fail = false;
bool g_poll_empty = false;

uint32_t __cdecl FakeInvoke(
    uint32_t service_id, uint16_t descriptor_version, uint16_t argument_count,
    const void* arguments, uint32_t arguments_size, uint16_t result_count,
    void* result, uint32_t result_capacity, uint32_t* result_size) {
    ++g_calls;
    g_last_service = service_id;
    g_last_arguments = argument_count;
    g_last_payload_size = arguments_size;
    if (g_fail || descriptor_version != vcsml_bridge::rpc::kServiceDescriptorVersion ||
        !result_size || (arguments_size && !arguments))
        return 0;
    if (service_id == vcsml_bridge::rpc::ServiceOverlayRegister) {
        if (argument_count != 1 || result_count != 2 ||
            result_capacity < sizeof(vcsml_bridge::rpc::ValueHeader) + 8 +
                sizeof(vcsml_bridge::rpc::ValueHeader) + 4)
            return 0;
        const uint64_t token = 0x123456789ull;
        const uint32_t generation = 7;
        uint32_t offset = 0;
        auto* bytes = static_cast<uint8_t*>(result);
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &token, sizeof(token)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &generation, sizeof(generation)));
        *result_size = offset;
        return 1;
    }
    if (service_id == vcsml_bridge::rpc::ServiceOverlayCreateTexture) {
        if (argument_count != 4 || result_count != 2 ||
            !vcsml_bridge::rpc::ValidateServiceArguments(
                service_id, arguments, arguments_size) ||
            result_capacity < 2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
                sizeof(uint64_t) + sizeof(uint32_t))
            return 0;
        const uint64_t token = 0xABCDEF123ull;
        const uint32_t generation = 9;
        uint32_t offset = 0;
        auto* bytes = static_cast<uint8_t*>(result);
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 1,
            vcsml_bridge::rpc::ValueUInt64, &token, sizeof(token)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &generation, sizeof(generation)));
        *result_size = offset;
        return 1;
    }
    if (service_id == vcsml_bridge::rpc::ServiceOverlayWriteTexture ||
        service_id == vcsml_bridge::rpc::ServiceOverlayDestroyTexture) {
        if (result_count != 0 || result_capacity != 0 || result != nullptr ||
            !vcsml_bridge::rpc::ValidateServiceArguments(
                service_id, arguments, arguments_size))
            return 0;
        *result_size = 0;
        return 1;
    }
    if (service_id == vcsml_bridge::rpc::ServiceOverlaySubmitDrawList) {
        if (argument_count != 3 || result_count != 0 || result_capacity != 0 ||
            result != nullptr || !vcsml_bridge::rpc::ValidateServiceArguments(
                service_id, arguments, arguments_size)) return 0;
        *result_size = 0;
        return 1;
    }
    if (service_id == vcsml_bridge::rpc::ServiceOverlayPollInput) {
        if (g_poll_empty) return 0;
        if (argument_count != 0 || result_count != 7 ||
            result_capacity < 7 * sizeof(vcsml_bridge::rpc::ValueHeader) +
                sizeof(uint32_t) * 5 + sizeof(uint64_t) * 2)
            return 0;
        const uint32_t type = VCSML_OVERLAY_EVENT_MOUSE_MOVE;
        const uint32_t code = 0;
        const int32_t x = 640, y = 360, value = 0;
        const uint32_t modifiers = 3;
        const uint64_t sequence = 42;
        uint32_t offset = 0;
        auto* bytes = static_cast<uint8_t*>(result);
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 1,
            vcsml_bridge::rpc::ValueUInt32, &type, sizeof(type)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 2,
            vcsml_bridge::rpc::ValueUInt32, &code, sizeof(code)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 3,
            vcsml_bridge::rpc::ValueInt32, &x, sizeof(x)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 4,
            vcsml_bridge::rpc::ValueInt32, &y, sizeof(y)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 5,
            vcsml_bridge::rpc::ValueInt32, &value, sizeof(value)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 6,
            vcsml_bridge::rpc::ValueUInt32, &modifiers, sizeof(modifiers)));
        assert(VCSML_OverlayAppendValue(bytes, result_capacity, &offset, 7,
            vcsml_bridge::rpc::ValueUInt64, &sequence, sizeof(sequence)));
        *result_size = offset;
        return 1;
    }
    if (result_count != 0 || result_capacity != 0 || result != nullptr)
        return 0;
    *result_size = 0;
    return 1;
}
}

int main() {
    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.invoke_service = &FakeInvoke;

    VCSML_OverlayHandle handle{};
    assert(VCSML_OverlayRegister(&host, 25, &handle));
    assert(handle.token == 0x123456789ull && handle.generation == 7);
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlayRegister);
    assert(g_last_arguments == 1 && g_last_payload_size ==
        sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(int32_t));

    assert(VCSML_OverlaySetVisible(&host, handle, 1));
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlaySetVisible);
    assert(VCSML_OverlaySetInputCapture(&host, handle,
        VCSML_OVERLAY_CAPTURE_KEYBOARD | VCSML_OVERLAY_CAPTURE_MOUSE));
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlaySetInputCapture);

    // Draw-list submission is validated locally and sent as bounded bytes.
    uint8_t draw_list[sizeof(vcsml_bridge::overlay::DrawListHeader) +
        sizeof(vcsml_bridge::overlay::DrawCommandHeader) +
        sizeof(vcsml_bridge::overlay::DrawRectPayload)] = {};
    vcsml_bridge::overlay::DrawListHeader draw_header{};
    draw_header.magic = vcsml_bridge::overlay::kDrawListMagic;
    draw_header.version = vcsml_bridge::overlay::kDrawListVersion;
    draw_header.command_count = 1;
    draw_header.total_size = sizeof(draw_list);
    vcsml_bridge::overlay::DrawCommandHeader draw_command{};
    draw_command.type = vcsml_bridge::overlay::DrawFillRect;
    draw_command.payload_size = sizeof(vcsml_bridge::overlay::DrawRectPayload);
    vcsml_bridge::overlay::DrawRectPayload draw_rect{};
    draw_rect.x = 10.0f; draw_rect.y = 20.0f;
    draw_rect.width = 100.0f; draw_rect.height = 40.0f;
    draw_rect.color = 0xFF00FF00u;
    std::memcpy(draw_list, &draw_header, sizeof(draw_header));
    std::memcpy(draw_list + sizeof(draw_header), &draw_command, sizeof(draw_command));
    std::memcpy(draw_list + sizeof(draw_header) + sizeof(draw_command),
        &draw_rect, sizeof(draw_rect));
    assert(vcsml_bridge::overlay::ValidateDrawList(draw_list, sizeof(draw_list)));
    assert(VCSML_OverlaySubmitDrawList(&host, handle, draw_list, sizeof(draw_list)));
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlaySubmitDrawList);

    VCSML_OverlayTextureHandle texture{};
    assert(VCSML_OverlayCreateTexture(&host, handle, 2, 2, &texture));
    assert(texture.token == 0xABCDEF123ull && texture.generation == 9);
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlayCreateTexture);
    const uint8_t rgba[16] = {
        255, 0, 0, 255, 0, 255, 0, 255,
        0, 0, 255, 255, 255, 255, 255, 255
    };
    assert(VCSML_OverlayWriteTexture(&host, handle, texture, 0, rgba, sizeof(rgba)));
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlayWriteTexture);
    assert(VCSML_OverlayDestroyTexture(&host, handle, texture));
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlayDestroyTexture);
    assert(!VCSML_OverlayCreateTexture(&host, handle, 2049, 2, &texture));

    assert(VCSML_OverlayUnregister(&host, handle));
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlayUnregister);

    // Poll results are decoded field-by-field without exposing native pointers.
    VCSML_OverlayInputEvent event{};
    assert(VCSML_OverlayPollInput(&host, &event));
    assert(event.type == VCSML_OVERLAY_EVENT_MOUSE_MOVE);
    assert(event.x == 640 && event.y == 360);
    assert(event.modifiers == 3 && event.sequence == 42);
    g_poll_empty = true;
    assert(!VCSML_OverlayPollInput(&host, &event));
    assert(event.type == 0 && event.sequence == 0);

    const uint32_t calls_before_invalid = g_calls;
    assert(!VCSML_OverlaySubmitDrawList(&host, handle, nullptr, 0));
    assert(!VCSML_OverlaySetVisible(&host, handle, 2));
    assert(!VCSML_OverlaySetInputCapture(&host, handle, 0x80000000u));
    assert(!VCSML_OverlayUnregister(&host, VCSML_OverlayHandle{}));
    assert(g_calls == calls_before_invalid);

    g_fail = true;
    assert(!VCSML_OverlayRegister(&host, 0, &handle));
    assert(handle.token == 0 && handle.generation == 0);

    VCSML_BridgeHostAPI too_small{};
    too_small.size = static_cast<uint32_t>(
        offsetof(VCSML_BridgeHostAPI, invoke_service));
    too_small.abi_version = VCSML_BRIDGE_ABI_VERSION;
    assert(!VCSML_OverlayRegister(&too_small, 0, &handle));
    return 0;
}
