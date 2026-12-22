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
    assert(VCSML_OverlayUnregister(&host, handle));
    assert(g_last_service == vcsml_bridge::rpc::ServiceOverlayUnregister);

    // Empty polls are reported as no event by the host; a successful event
    // response is decoded field-by-field without exposing native pointers.
    VCSML_OverlayInputEvent event{};
    assert(VCSML_OverlayPollInput(&host, &event) == 0);

    const uint32_t calls_before_invalid = g_calls;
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
