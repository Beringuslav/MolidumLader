#pragma once

#include <stdint.h>
#include <stddef.h>
#include <cstring>

namespace vcsml_bridge {
namespace rpc {

static const uint32_t kMagic = 0x32504352u; // RCP2
static const uint16_t kMajorVersion = 2u;
static const uint16_t kMinorVersion = 0u;
static const uint32_t kDefaultMaxPayload = 64u * 1024u;
static const uint32_t kMaxHeaderSize = 256u;

enum MessageKind : uint32_t {
    Hello = 1,
    Request = 2,
    Response = 3,
    Event = 4,
    Cancel = 5,
    ProtocolError = 6
};

enum HeaderFlags : uint32_t {
    HeaderFlagNone = 0,
    HeaderFlagControl = 1u << 0,
    HeaderFlagOptionalExtension = 1u << 1
};
static const uint32_t kKnownHeaderFlags =
    HeaderFlagControl | HeaderFlagOptionalExtension;

enum Feature : uint64_t {
    FeatureTypedValues = 1ull << 0,
    FeatureRequestMultiplexing = 1ull << 1,
    FeatureCallbacks = 1ull << 2,
    FeatureRemoteHooks = 1ull << 3,
    FeatureSemanticAdapters = 1ull << 4
};

enum ValueType : uint16_t {
    ValueInvalid = 0,
    ValueBool = 1,
    ValueInt8 = 2,
    ValueUInt8 = 3,
    ValueInt16 = 4,
    ValueUInt16 = 5,
    ValueInt32 = 6,
    ValueUInt32 = 7,
    ValueInt64 = 8,
    ValueUInt64 = 9,
    ValueFloat32 = 10,
    ValueFloat64 = 11,
    ValueUtf8 = 12,
    ValueBytes = 13,
    ValueArray = 14,
    ValueStructure = 15,
    ValueOpaqueToken = 16
};

enum ValueFlags : uint16_t {
    ValueFlagNone = 0,
    ValueFlagOptional = 1u << 0,
    ValueFlagInput = 1u << 1,
    ValueFlagOutput = 1u << 2
};
static const uint16_t kKnownValueFlags =
    ValueFlagOptional | ValueFlagInput | ValueFlagOutput;

enum Status : uint32_t {
    StatusSuccess = 0,
    StatusUnsupportedMethod = 1,
    StatusUnsupportedSchema = 2,
    StatusInvalidArgument = 3,
    StatusAccessDenied = 4,
    StatusOutOfRange = 5,
    StatusNotFound = 6,
    StatusBusy = 7,
    StatusTimeout = 8,
    StatusCancelled = 9,
    StatusHostFailure = 10,
    StatusProtocolFailure = 11,
    StatusUnsupportedFeature = 12
};

enum NegotiationResult : uint32_t {
    NegotiationSuccess = 0,
    NegotiationInvalidOffer = 1,
    NegotiationUnsupportedVersion = 2,
    NegotiationMissingRequiredFeature = 3
};

enum CallbackMethod : uint32_t {
    MethodRegisterCallback = 0x1000u,
    MethodUnregisterCallback = 0x1001u
};

enum ServiceMethod : uint32_t {
    ServiceGetGameRoot = 0x2000u,
    ServiceResolveGameFilePath = 0x2001u,
    ServiceReadGameFile = 0x2002u
};
static const uint16_t kServiceDescriptorVersion = 1u;

enum CallbackFlags : uint16_t {
    CallbackFlagNone = 0,
    CallbackFlagThreadSafe = 1u << 0,
    // Subscribe to the host's ReadGameFile service-request event.
    CallbackFlagOnGameFileRead = 1u << 1
};
static const uint16_t kKnownCallbackFlags =
    CallbackFlagThreadSafe | CallbackFlagOnGameFileRead;

enum CallbackEventKind : uint32_t {
    CallbackEventReadGameFileRequest = 1u
};
static const uint16_t kCallbackDescriptorVersion = 1u;

#pragma pack(push, 1)
struct MessageHeader {
    uint32_t magic;
    uint16_t major;
    uint16_t minor;
    uint32_t header_size;
    uint32_t message_kind;
    uint32_t flags;
    uint32_t payload_size;
    uint64_t request_id;
    uint32_t method_id;
    uint32_t reserved;
};

struct HelloPayload {
    uint16_t min_major;
    uint16_t max_major;
    uint16_t min_minor;
    uint16_t max_minor;
    uint64_t supported_features;
    uint64_t required_features;
    uint32_t max_payload_size;
    uint32_t reserved;
};

struct NegotiatedProtocol {
    uint16_t major;
    uint16_t minor;
    uint32_t max_payload_size;
    uint64_t features;
    uint32_t reserved;
};

struct CallPrefix {
    uint16_t descriptor_version;
    uint16_t argument_count;
    uint32_t call_flags;
};

inline bool ValidateCallPrefix(
    const CallPrefix& call, uint16_t expected_argument_count) {
    return call.descriptor_version == kServiceDescriptorVersion &&
        call.argument_count == expected_argument_count &&
        call.call_flags == 0;
}

struct ResponsePrefix {
    uint32_t status;
    uint32_t result_schema_id;
    uint16_t result_schema_version;
    uint16_t flags;
    uint32_t diagnostic_size;
};

struct ValueHeader {
    uint32_t field_id;
    uint16_t value_type;
    uint16_t flags;
    uint32_t value_size;
};

struct CallbackRegistrationRequest {
    uint32_t callback_id;
    uint16_t descriptor_version;
    uint16_t flags;
    uint32_t max_argument_size;
    uint32_t reserved;
};

struct CallbackUnregistrationRequest {
    uint64_t registration_token;
    uint32_t callback_id;
    uint32_t reserved;
};

struct CallbackRegistrationResult {
    uint64_t registration_token;
};

struct CallbackEventPrefix {
    uint64_t registration_token;
    uint32_t callback_id;
    uint16_t argument_count;
    uint16_t flags;
    uint32_t arguments_size;
    uint32_t reserved;
};

#pragma pack(pop)

static_assert(sizeof(MessageHeader) == 40, "RPC v2 message header layout mismatch");
static_assert(offsetof(MessageHeader, request_id) == 24, "RPC v2 request ID offset mismatch");
static_assert(offsetof(MessageHeader, method_id) == 32, "RPC v2 method ID offset mismatch");
static_assert(sizeof(HelloPayload) == 32, "RPC v2 hello payload layout mismatch");
static_assert(sizeof(NegotiatedProtocol) == 20, "RPC v2 negotiated protocol layout mismatch");
static_assert(sizeof(CallPrefix) == 8, "RPC v2 call prefix layout mismatch");
static_assert(sizeof(ResponsePrefix) == 16, "RPC v2 response prefix layout mismatch");
static_assert(sizeof(ValueHeader) == 12, "RPC v2 value header layout mismatch");
static_assert(sizeof(CallbackRegistrationRequest) == 16,
    "RPC callback registration layout mismatch");
static_assert(sizeof(CallbackUnregistrationRequest) == 16,
    "RPC callback unregistration layout mismatch");
static_assert(sizeof(CallbackRegistrationResult) == 8,
    "RPC callback registration result layout mismatch");
static_assert(sizeof(CallbackEventPrefix) == 24,
    "RPC callback event layout mismatch");


inline bool IsKnownMessageKind(uint32_t kind) {
    return kind >= Hello && kind <= ProtocolError;
}

inline bool ValidateHeader(const MessageHeader& header, uint32_t max_payload) {
    if (header.magic != kMagic || header.major != kMajorVersion ||
        header.header_size != sizeof(MessageHeader) ||
        header.payload_size > max_payload ||
        (header.flags & ~kKnownHeaderFlags) != 0 ||
        header.reserved != 0 || !IsKnownMessageKind(header.message_kind))
        return false;

    if ((header.message_kind == Request || header.message_kind == Response ||
         header.message_kind == Cancel) && header.request_id == 0)
        return false;

    if ((header.message_kind == Request || header.message_kind == Response) &&
        header.method_id == 0)
        return false;

    if ((header.message_kind == Hello || header.message_kind == Cancel ||
         header.message_kind == ProtocolError) && header.method_id != 0)
        return false;

    if (header.message_kind == Event) {
        const bool shutdown_control =
            header.flags == HeaderFlagControl && header.request_id == 0 &&
            header.method_id == 0 && header.payload_size == 0;
        const bool callback_event =
            header.flags == HeaderFlagNone && header.method_id != 0;
        if (!shutdown_control && !callback_event)
            return false;
    }

    return true;
}

inline bool ValidateHello(const HelloPayload& offer) {
    return offer.min_major != 0 &&
        offer.min_major <= offer.max_major &&
        offer.min_minor <= offer.max_minor &&
        offer.max_payload_size != 0 &&
        offer.max_payload_size <= kDefaultMaxPayload &&
        offer.reserved == 0 &&
        (offer.required_features & ~offer.supported_features) == 0;
}

inline NegotiationResult Negotiate(
    const HelloPayload& local, const HelloPayload& remote,
    NegotiatedProtocol& negotiated) {
    negotiated = {};
    if (!ValidateHello(local) || !ValidateHello(remote))
        return NegotiationInvalidOffer;

    const uint16_t major_min = local.min_major > remote.min_major
        ? local.min_major : remote.min_major;
    const uint16_t major_max = local.max_major < remote.max_major
        ? local.max_major : remote.max_major;
    if (major_min > major_max)
        return NegotiationUnsupportedVersion;

    const uint16_t minor_min = local.min_minor > remote.min_minor
        ? local.min_minor : remote.min_minor;
    const uint16_t minor_max = local.max_minor < remote.max_minor
        ? local.max_minor : remote.max_minor;
    if (minor_min > minor_max)
        return NegotiationUnsupportedVersion;

    const uint64_t features = local.supported_features & remote.supported_features;
    if (((local.required_features | remote.required_features) & ~features) != 0)
        return NegotiationMissingRequiredFeature;

    negotiated.major = major_max;
    negotiated.minor = minor_max;
    negotiated.max_payload_size = local.max_payload_size < remote.max_payload_size
        ? local.max_payload_size : remote.max_payload_size;
    negotiated.features = features;
    negotiated.reserved = 0;
    return NegotiationSuccess;
}

inline bool ValidateCallbackRegistration(
    const CallbackRegistrationRequest& request) {
    return request.callback_id != 0 &&
        request.descriptor_version == kCallbackDescriptorVersion &&
        (request.flags & ~kKnownCallbackFlags) == 0 &&
        request.max_argument_size <= kDefaultMaxPayload -
            static_cast<uint32_t>(sizeof(CallbackEventPrefix)) &&
        ((request.flags & CallbackFlagOnGameFileRead) == 0 ||
            request.max_argument_size >= sizeof(ValueHeader) + sizeof(uint32_t)) &&
        request.reserved == 0;
}

inline bool ValidateCallbackUnregistration(
    const CallbackUnregistrationRequest& request) {
    return request.registration_token != 0 &&
        request.callback_id != 0 && request.reserved == 0;
}

inline bool ValidateValueSequence(
    const void* bytes, uint32_t byte_count, uint16_t expected_count) {
    if (byte_count != 0 && bytes == nullptr)
        return false;

    const unsigned char* cursor = static_cast<const unsigned char*>(bytes);
    uint32_t offset = 0;
    uint16_t count = 0;
    while (offset < byte_count) {
        if (byte_count - offset < sizeof(ValueHeader))
            return false;

        ValueHeader value{};
        std::memcpy(&value, cursor + offset, sizeof(value));
        offset += static_cast<uint32_t>(sizeof(ValueHeader));

        if (value.field_id == 0 || value.value_type == ValueInvalid ||
            value.value_type > ValueOpaqueToken ||
            (value.flags & ~kKnownValueFlags) != 0 ||
            value.value_size > byte_count - offset)
            return false;

        offset += value.value_size;
        if (count == UINT16_MAX)
            return false;
        ++count;
    }

    return offset == byte_count && count == expected_count;
}

inline bool ValidateCallbackEvent(
    const CallbackEventPrefix& event, const void* arguments,
    uint32_t payload_size) {
    if (event.registration_token == 0 || event.callback_id == 0 ||
        event.flags != 0 || event.reserved != 0 ||
        event.arguments_size != payload_size ||
        (event.arguments_size != 0 && arguments == nullptr))
        return false;
    return ValidateValueSequence(arguments, event.arguments_size,
        event.argument_count);
}

// A callback EVENT uses MessageHeader.request_id as its invocation ID.
// A nonzero ID requires a RESPONSE; zero denotes a fire-and-forget notification.
// The response repeats the callback ID in method_id and carries the ordinary
// ResponsePrefix followed by the callback's typed result sequence.
inline bool ValidateCallbackEventFrame(
    const MessageHeader& header, const CallbackEventPrefix& event,
    const void* arguments, uint32_t argument_payload_size) {
    return header.message_kind == Event &&
        header.flags == HeaderFlagNone &&
        header.method_id == event.callback_id &&
        header.payload_size == sizeof(CallbackEventPrefix) +
            argument_payload_size &&
        ValidateCallbackEvent(event, arguments, argument_payload_size);
}

} // namespace rpc
} // namespace vcsml_bridge
