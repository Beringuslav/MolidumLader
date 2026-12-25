#pragma once

#include <stdint.h>
#include <stddef.h>
#include <cstring>
#include <modloader/vcs_bridge/overlay_draw_list.hpp>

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
    FeatureSemanticAdapters = 1ull << 4,
    FeatureOverlayRuntime = 1ull << 5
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
    ServiceReadGameFile = 0x2002u,
    ServiceGetMainModuleInfo = 0x2003u,
    ServiceGetModulePath = 0x2004u,
    ServiceGetModuleInfo = 0x2005u,
    ServiceReadModuleFile = 0x2006u,
    ServiceWriteModuleFile = 0x2007u,
    ServiceQueryProcessMemory = 0x2008u,
    ServiceReadProcessMemory = 0x2009u,
    ServiceWriteProcessMemory = 0x200Au,
    ServiceReadMainMemory = 0x200Bu,
    ServiceWriteMainMemory = 0x200Cu,
    ServiceReadModuleMemory = 0x200Du,
    ServiceWriteModuleMemory = 0x200Eu,
    ServiceOverlayRegister = 0x2010u,
    ServiceOverlaySetVisible = 0x2011u,
    ServiceOverlaySetInputCapture = 0x2012u,
    ServiceOverlayUnregister = 0x2013u,
    ServiceOverlayPollInput = 0x2014u,
    ServiceOverlaySubmitDrawList = 0x2015u,
    ServiceEntitySnapshot = 0x2016u,
    ServiceEntityGetBasicInfo = 0x2017u,
    ServiceOverlayCreateTexture = 0x2018u,
    ServiceOverlayWriteTexture = 0x2019u,
    ServiceOverlayDestroyTexture = 0x201Au,
    ServiceEntityGetPosition = 0x201Bu,
    ServiceEntityGetTransform = 0x201Cu,
    ServiceEntitySetPosition = 0x201Du,
    ServiceEntitySetHeading = 0x201Eu
};

inline bool IsServiceMethod(uint32_t method_id) {
    return method_id >= ServiceGetGameRoot &&
        method_id <= ServiceEntitySetHeading;
}

inline bool IsOverlayServiceMethod(uint32_t method_id) {
    return (method_id >= ServiceOverlayRegister &&
            method_id <= ServiceOverlaySubmitDrawList) ||
        (method_id >= ServiceOverlayCreateTexture &&
            method_id <= ServiceOverlayDestroyTexture);
}

inline bool IsEntityServiceMethod(uint32_t method_id) {
    return method_id == ServiceEntitySnapshot ||
        method_id == ServiceEntityGetBasicInfo ||
        method_id == ServiceEntityGetPosition ||
        method_id == ServiceEntityGetTransform ||
        method_id == ServiceEntitySetPosition ||
        method_id == ServiceEntitySetHeading;
}

enum HookMethod : uint32_t {
    MethodRegisterHook = 0x1100u,
    MethodUnregisterHook = 0x1101u
};

enum HookKind : uint16_t {
    HookKindIat = 1u,
    HookKindInline = 2u
};

enum HookPolicy : uint16_t {
    HookPolicyBefore = 1u,
    HookPolicyAfter = 2u,
    HookPolicyReplace = 3u
};

enum HookCallbackPhase : uint32_t {
    HookCallbackPhaseBefore = 1u,
    HookCallbackPhaseAfter = 2u
};

enum HookCallingConvention : uint16_t {
    HookCallingConventionWin64 = 1u
};

enum HookSignature : uint32_t {
    HookSignatureInvalid = 0u,
    // Win64 function with no arguments and a uint32_t return value (e.g. GetTickCount).
    HookSignatureWin64UInt32NoArgs = 1u,
    // Win64 function with one uint32_t argument and a uint32_t return value.
    HookSignatureWin64UInt32OneUInt32Arg = 2u,
    // Win64 function with a pointer-sized argument and a uint32_t argument.
    HookSignatureWin64PointerUInt32Args = 3u
};

static const uint16_t kHookSignatureVersion = 1u;

inline bool IsSupportedHookSignature(uint32_t signature_id,
                                     uint16_t signature_version) {
    return (signature_id == HookSignatureWin64UInt32NoArgs ||
        signature_id == HookSignatureWin64UInt32OneUInt32Arg ||
        signature_id == HookSignatureWin64PointerUInt32Args) &&
        signature_version == kHookSignatureVersion;
}

inline bool IsSupportedHookPolicy(uint32_t signature_id,
                                  uint16_t signature_version,
                                  uint16_t policy) {
    return IsSupportedHookSignature(signature_id, signature_version) &&
        (policy == HookPolicyBefore || policy == HookPolicyAfter);
}

inline uint32_t HookSignatureArgumentCount(uint32_t signature_id) {
    if (signature_id == HookSignatureWin64UInt32NoArgs) return 0u;
    if (signature_id == HookSignatureWin64UInt32OneUInt32Arg) return 1u;
    if (signature_id == HookSignatureWin64PointerUInt32Args) return 2u;
    return 0xFFFFFFFFu;
}

inline uint16_t HookSignatureArgumentType(uint32_t signature_id,
                                          uint32_t argument_index) {
    if (signature_id == HookSignatureWin64UInt32OneUInt32Arg &&
        argument_index == 0)
        return ValueUInt32;
    if (signature_id == HookSignatureWin64PointerUInt32Args) {
        if (argument_index == 0) return ValueUInt64;
        if (argument_index == 1) return ValueUInt32;
    }
    return ValueInvalid;
}

inline uint32_t HookSignatureArgumentSize(uint32_t signature_id,
                                          uint32_t argument_index) {
    const uint16_t type = HookSignatureArgumentType(
        signature_id, argument_index);
    if (type == ValueUInt32) return sizeof(uint32_t);
    if (type == ValueUInt64) return sizeof(uint64_t);
    return 0u;
}

static const uint16_t kHookDescriptorVersion = 1u;
static const uint32_t kMaxHookModuleName = 260u;
static const uint32_t kMaxHookSymbolName = 512u;
static const uint16_t kServiceDescriptorVersion = 1u;
static const uint32_t kMaxEntitySnapshotEntries = 128u;
static const uint32_t kEntitySnapshotWireEntrySize = 12u;
static const uint32_t kMaxEntitySnapshotBytes =
    kMaxEntitySnapshotEntries * kEntitySnapshotWireEntrySize;

enum CallbackFlags : uint16_t {
    CallbackFlagNone = 0,
    CallbackFlagThreadSafe = 1u << 0,
    // Subscribe to the host's ReadGameFile service-request event.
    CallbackFlagOnGameFileRead = 1u << 1,
    // Permit dropping fire-and-forget notifications when the worker queue is full.
    CallbackFlagDropIfBusy = 1u << 2
};
static const uint16_t kKnownCallbackFlags =
    CallbackFlagThreadSafe | CallbackFlagOnGameFileRead | CallbackFlagDropIfBusy;
static const uint32_t kMaxQueuedCallbackEvents = 256u;

inline bool ShouldDropCallbackNotification(
    uint64_t request_id, uint16_t callback_flags, uint32_t queued_events) {
    return request_id == 0 &&
        (callback_flags & CallbackFlagDropIfBusy) != 0 &&
        queued_events >= kMaxQueuedCallbackEvents;
}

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

// Hook registration is data-only. The trailing payload is the exact
// concatenation of target module name, optional imported module name (IAT),
// and symbol name; strings are bounded printable ASCII without terminators.
struct HookRegistrationRequest {
    uint32_t hook_id;
    uint16_t descriptor_version;
    uint16_t hook_kind;
    uint16_t policy;
    uint16_t calling_convention;
    uint32_t signature_id;
    uint16_t signature_version;
    uint32_t callback_id;
    uint16_t target_module_size;
    uint16_t import_module_size;
    uint16_t symbol_size;
    uint16_t flags;
    uint32_t max_argument_size;
    uint32_t max_result_size;
    uint64_t callback_registration_token;
    uint32_t reserved;
};

struct HookUnregistrationRequest {
    uint64_t hook_registration_token;
    uint32_t hook_id;
    uint32_t reserved;
};

struct HookRegistrationResult {
    uint64_t hook_registration_token;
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
static_assert(sizeof(HookRegistrationRequest) == 50,
    "RPC hook registration layout mismatch");
static_assert(sizeof(HookUnregistrationRequest) == 16,
    "RPC hook unregistration layout mismatch");
static_assert(sizeof(HookRegistrationResult) == 8,
    "RPC hook registration result layout mismatch");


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

    // CANCEL identifies its target solely through request_id. This revision
    // defines no cancellation payload, and the host dispatcher rejects one.
    if (header.message_kind == Cancel && header.payload_size != 0)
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

inline bool ValidateCallbackResponse(
    const ResponsePrefix& prefix, uint32_t body_size,
    uint32_t max_result_size) {
    return prefix.status <= StatusUnsupportedFeature &&
        prefix.flags == 0 &&
        prefix.diagnostic_size <= body_size &&
        body_size - prefix.diagnostic_size <= max_result_size;
}

inline bool IsHookNameByteValid(unsigned char value) {
    return value >= 0x21u && value <= 0x7eu;
}

inline bool ValidateHookName(
    const unsigned char* value, uint32_t length, uint32_t maximum,
    bool module_name) {
    if (!value || length == 0 || length > maximum) return false;
    for (uint32_t i = 0; i < length; ++i) {
        if (!IsHookNameByteValid(value[i])) return false;
        if (module_name && (value[i] == '/' || value[i] == 0x5cu ||
                value[i] == ':')) return false;
    }
    return true;
}

inline bool ValidateHookRegistration(
    const HookRegistrationRequest& request,
    const void* trailing_names, uint32_t trailing_size) {
    const uint32_t expected_size =
        static_cast<uint32_t>(request.target_module_size) +
        static_cast<uint32_t>(request.import_module_size) +
        static_cast<uint32_t>(request.symbol_size);
    const uint32_t hook_argument_count =
        HookSignatureArgumentCount(request.signature_id);
    if (hook_argument_count == 0xFFFFFFFFu) return false;
    uint32_t minimum_callback_size =
        static_cast<uint32_t>(sizeof(ValueHeader) + sizeof(uint32_t));
    for (uint32_t i = 0; i < hook_argument_count; ++i) {
        const uint32_t value_size =
            HookSignatureArgumentSize(request.signature_id, i);
        if (value_size == 0) return false;
        minimum_callback_size += static_cast<uint32_t>(sizeof(ValueHeader)) +
            value_size;
    }
    if (request.policy == HookPolicyAfter)
        minimum_callback_size += static_cast<uint32_t>(
            sizeof(ValueHeader) + sizeof(uint32_t));
    if (request.hook_id == 0 ||
        request.descriptor_version != kHookDescriptorVersion ||
        request.hook_kind != HookKindIat ||
        !IsSupportedHookPolicy(request.signature_id,
            request.signature_version, request.policy) ||
        request.calling_convention != HookCallingConventionWin64 ||
        request.callback_id == 0 ||
        request.callback_registration_token == 0 ||
        request.target_module_size == 0 ||
        request.target_module_size > kMaxHookModuleName ||
        request.import_module_size == 0 ||
        request.import_module_size > kMaxHookModuleName ||
        request.symbol_size == 0 ||
        request.symbol_size > kMaxHookSymbolName ||
        request.flags != 0 || request.reserved != 0 ||
        expected_size != trailing_size ||
        trailing_size > kDefaultMaxPayload -
            static_cast<uint32_t>(sizeof(HookRegistrationRequest)) ||
        request.max_argument_size > kDefaultMaxPayload -
            static_cast<uint32_t>(sizeof(CallbackEventPrefix)) ||
        request.max_argument_size < minimum_callback_size ||
        request.max_result_size != 0)
        return false;
    if (!trailing_names) return false;
    const unsigned char* names =
        static_cast<const unsigned char*>(trailing_names);
    const unsigned char* target_module = names;
    const unsigned char* import_module =
        target_module + request.target_module_size;
    const unsigned char* symbol =
        import_module + request.import_module_size;
    return ValidateHookName(target_module, request.target_module_size,
            kMaxHookModuleName, true) &&
        (request.import_module_size == 0 ||
            ValidateHookName(import_module, request.import_module_size,
                kMaxHookModuleName, true)) &&
        ValidateHookName(symbol, request.symbol_size,
            kMaxHookSymbolName, false);
}

inline bool ValidateHookUnregistration(
    const HookUnregistrationRequest& request) {
    return request.hook_registration_token != 0 &&
        request.hook_id != 0 && request.reserved == 0;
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


struct ValueFieldSchema {
    uint16_t value_type;
    uint32_t min_size;
    uint32_t max_size;
};

struct ServiceSchemaDescriptor {
    uint32_t service_id;
    uint16_t descriptor_version;
    uint16_t argument_count;
    uint16_t result_count;
    const ValueFieldSchema* argument_fields;
    const ValueFieldSchema* result_fields;
};

static const uint32_t kMaxServiceValueBytes =
    kDefaultMaxPayload - static_cast<uint32_t>(sizeof(ResponsePrefix)) -
        static_cast<uint32_t>(sizeof(ValueHeader));

static const ValueFieldSchema kServiceGetGameRootResults[] = {
    {ValueUtf8, 1, 4096}
};
static const ValueFieldSchema kServiceResolveGameFilePathArguments[] = {
    {ValueUtf8, 1, 2048}
};
static const ValueFieldSchema kServiceResolveGameFilePathResults[] = {
    {ValueUtf8, 1, 32768}
};
static const ValueFieldSchema kServiceReadGameFileArguments[] = {
    {ValueUtf8, 1, 2048}
};
static const ValueFieldSchema kServiceReadGameFileResults[] = {
    {ValueBytes, 0, kMaxServiceValueBytes}
};
static const ValueFieldSchema kServiceGetMainModuleInfoResults[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)}
};
static const ValueFieldSchema kServiceGetModulePathResults[] = {
    {ValueUtf8, 1, 4096}
};
static const ValueFieldSchema kServiceGetModuleInfoArguments[] = {
    {ValueUtf8, 1, 1024}
};
static const ValueFieldSchema kServiceGetModuleInfoResults[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)}
};
static const ValueFieldSchema kServiceReadModuleFileArguments[] = {
    {ValueUtf8, 1, 1024}
};
static const ValueFieldSchema kServiceReadModuleFileResults[] = {
    {ValueBytes, 0, kMaxServiceValueBytes}
};
static const ValueFieldSchema kServiceWriteModuleFileArguments[] = {
    {ValueUtf8, 1, 1024},
    {ValueBytes, 0, kDefaultMaxPayload}
};
static const ValueFieldSchema kServiceWriteModuleFileResults[] = {
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceQueryProcessMemoryArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)}
};
static const ValueFieldSchema kServiceQueryProcessMemoryResults[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceReadMemoryArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceReadMemoryResults[] = {
    {ValueBytes, 1, kMaxServiceValueBytes}
};
static const ValueFieldSchema kServiceWriteProcessMemoryArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueBytes, 1, 4096}
};
static const ValueFieldSchema kServiceWriteMemoryResults[] = {
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceWriteMainMemoryArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueBytes, 1, 4096}
};
static const ValueFieldSchema kServiceReadModuleMemoryArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceWriteModuleMemoryArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueBytes, 1, 4096}
};
static const ValueFieldSchema kServiceOverlayRegisterArguments[] = {
    {ValueInt32, sizeof(int32_t), sizeof(int32_t)}
};
static const ValueFieldSchema kServiceOverlayRegisterResults[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceOverlaySetVisibleArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueBool, sizeof(uint8_t), sizeof(uint8_t)}
};
static const ValueFieldSchema kServiceOverlaySetInputCaptureArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceOverlayUnregisterArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceOverlaySubmitDrawListArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueBytes, sizeof(vcsml_bridge::overlay::DrawListHeader),
        vcsml_bridge::overlay::kMaxDrawListBytes}
};
static const ValueFieldSchema kServiceOverlayCreateTextureArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceOverlayCreateTextureResults[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceOverlayWriteTextureArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueBytes, 1, vcsml_bridge::overlay::kMaxTextureChunkBytes}
};
static const ValueFieldSchema kServiceOverlayDestroyTextureArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceOverlayPollInputResults[] = {
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueInt32, sizeof(int32_t), sizeof(int32_t)},
    {ValueInt32, sizeof(int32_t), sizeof(int32_t)},
    {ValueInt32, sizeof(int32_t), sizeof(int32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)}
};

static const ValueFieldSchema kServiceEntitySnapshotArguments[] = {
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)}
};
static const ValueFieldSchema kServiceEntitySnapshotResults[] = {
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueBytes, 0, kMaxEntitySnapshotBytes}
};
static const ValueFieldSchema kServiceEntityGetBasicInfoArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)}
};
static const ValueFieldSchema kServiceEntityGetBasicInfoResults[] = {
    {ValueUInt32, sizeof(uint32_t), sizeof(uint32_t)},
    {ValueInt32, sizeof(int32_t), sizeof(int32_t)}
};
static const ValueFieldSchema kServiceEntityGetPositionArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)}
};
static const ValueFieldSchema kServiceEntityGetPositionResults[] = {
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)}
};
static const ValueFieldSchema kServiceEntitySetPositionArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)}
};
static const ValueFieldSchema kServiceEntitySetHeadingArguments[] = {
    {ValueUInt64, sizeof(uint64_t), sizeof(uint64_t)},
    {ValueFloat32, sizeof(float), sizeof(float)}
};
static const ValueFieldSchema kServiceEntityGetTransformResults[] = {
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)},
    {ValueFloat32, sizeof(float), sizeof(float)}
};

static const ServiceSchemaDescriptor kServiceSchemas[] = {
    {ServiceGetGameRoot, kServiceDescriptorVersion, 0, 1,
        nullptr, kServiceGetGameRootResults},
    {ServiceResolveGameFilePath, kServiceDescriptorVersion, 1, 1,
        kServiceResolveGameFilePathArguments, kServiceResolveGameFilePathResults},
    {ServiceReadGameFile, kServiceDescriptorVersion, 1, 1,
        kServiceReadGameFileArguments, kServiceReadGameFileResults},
    {ServiceGetMainModuleInfo, kServiceDescriptorVersion, 0, 2,
        nullptr, kServiceGetMainModuleInfoResults},
    {ServiceGetModulePath, kServiceDescriptorVersion, 0, 1,
        nullptr, kServiceGetModulePathResults},
    {ServiceGetModuleInfo, kServiceDescriptorVersion, 1, 2,
        kServiceGetModuleInfoArguments, kServiceGetModuleInfoResults},
    {ServiceReadModuleFile, kServiceDescriptorVersion, 1, 1,
        kServiceReadModuleFileArguments, kServiceReadModuleFileResults},
    {ServiceWriteModuleFile, kServiceDescriptorVersion, 2, 1,
        kServiceWriteModuleFileArguments, kServiceWriteModuleFileResults},
    {ServiceQueryProcessMemory, kServiceDescriptorVersion, 1, 5,
        kServiceQueryProcessMemoryArguments, kServiceQueryProcessMemoryResults},
    {ServiceReadProcessMemory, kServiceDescriptorVersion, 2, 1,
        kServiceReadMemoryArguments, kServiceReadMemoryResults},
    {ServiceWriteProcessMemory, kServiceDescriptorVersion, 2, 1,
        kServiceWriteProcessMemoryArguments, kServiceWriteMemoryResults},
    {ServiceReadMainMemory, kServiceDescriptorVersion, 2, 1,
        kServiceReadMemoryArguments, kServiceReadMemoryResults},
    {ServiceWriteMainMemory, kServiceDescriptorVersion, 2, 1,
        kServiceWriteMainMemoryArguments, kServiceWriteMemoryResults},
    {ServiceReadModuleMemory, kServiceDescriptorVersion, 3, 1,
        kServiceReadModuleMemoryArguments, kServiceReadMemoryResults},
    {ServiceWriteModuleMemory, kServiceDescriptorVersion, 3, 1,
        kServiceWriteModuleMemoryArguments, kServiceWriteMemoryResults},
    {ServiceOverlayRegister, kServiceDescriptorVersion, 1, 2,
        kServiceOverlayRegisterArguments, kServiceOverlayRegisterResults},
    {ServiceOverlaySetVisible, kServiceDescriptorVersion, 3, 0,
        kServiceOverlaySetVisibleArguments, nullptr},
    {ServiceOverlaySetInputCapture, kServiceDescriptorVersion, 3, 0,
        kServiceOverlaySetInputCaptureArguments, nullptr},
    {ServiceOverlayUnregister, kServiceDescriptorVersion, 2, 0,
        kServiceOverlayUnregisterArguments, nullptr},
    {ServiceOverlayPollInput, kServiceDescriptorVersion, 0, 7,
        nullptr, kServiceOverlayPollInputResults},
    {ServiceOverlaySubmitDrawList, kServiceDescriptorVersion, 3, 0,
        kServiceOverlaySubmitDrawListArguments, nullptr},
    {ServiceEntitySnapshot, kServiceDescriptorVersion, 2, 3,
        kServiceEntitySnapshotArguments, kServiceEntitySnapshotResults},
    {ServiceEntityGetBasicInfo, kServiceDescriptorVersion, 1, 2,
        kServiceEntityGetBasicInfoArguments, kServiceEntityGetBasicInfoResults},
    {ServiceEntityGetPosition, kServiceDescriptorVersion, 1, 3,
        kServiceEntityGetPositionArguments, kServiceEntityGetPositionResults},
    {ServiceEntityGetTransform, kServiceDescriptorVersion, 1, 12,
        kServiceEntityGetPositionArguments, kServiceEntityGetTransformResults},
    {ServiceEntitySetPosition, kServiceDescriptorVersion, 4, 0,
        kServiceEntitySetPositionArguments, nullptr},
    {ServiceEntitySetHeading, kServiceDescriptorVersion, 2, 0,
        kServiceEntitySetHeadingArguments, nullptr},
    {ServiceOverlayCreateTexture, kServiceDescriptorVersion, 4, 2,
        kServiceOverlayCreateTextureArguments, kServiceOverlayCreateTextureResults},
    {ServiceOverlayWriteTexture, kServiceDescriptorVersion, 6, 0,
        kServiceOverlayWriteTextureArguments, nullptr},
    {ServiceOverlayDestroyTexture, kServiceDescriptorVersion, 4, 0,
        kServiceOverlayDestroyTextureArguments, nullptr}
};

inline const ServiceSchemaDescriptor* FindServiceSchema(uint32_t service_id) {
    for (const ServiceSchemaDescriptor& schema : kServiceSchemas) {
        if (schema.service_id == service_id)
            return &schema;
    }
    return nullptr;
}

inline bool ValidateServiceValueSequence(
    const ValueFieldSchema* fields, uint16_t expected_count,
    const void* data, uint32_t data_size) {
    if (expected_count == 0)
        return data_size == 0;
    if (!fields || !ValidateValueSequence(data, data_size, expected_count))
        return false;
    const auto* bytes = static_cast<const unsigned char*>(data);
    uint32_t offset = 0;
    for (uint16_t i = 0; i < expected_count; ++i) {
        ValueHeader value{};
        std::memcpy(&value, bytes + offset, sizeof(value));
        offset += static_cast<uint32_t>(sizeof(value));
        const ValueFieldSchema& field = fields[i];
        if (value.field_id != static_cast<uint32_t>(i) + 1 ||
            value.value_type != field.value_type ||
            value.flags != ValueFlagNone ||
            value.value_size < field.min_size ||
            value.value_size > field.max_size)
            return false;
        if (value.value_type == ValueUtf8 &&
            std::memchr(bytes + offset, 0, value.value_size) != nullptr)
            return false;
        offset += value.value_size;
    }
    return offset == data_size;
}

inline bool ValidateServiceArguments(
    uint32_t service_id, const void* arguments, uint32_t argument_size) {
    const ServiceSchemaDescriptor* schema = FindServiceSchema(service_id);
    return schema && ValidateServiceValueSequence(
        schema->argument_fields, schema->argument_count,
        arguments, argument_size);
}

inline bool ValidateServiceResults(
    uint32_t service_id, const void* results, uint32_t result_size) {
    const ServiceSchemaDescriptor* schema = FindServiceSchema(service_id);
    return schema && ValidateServiceValueSequence(
        schema->result_fields, schema->result_count, results, result_size);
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

// Hook callbacks use typed values: field 1 is the phase, fields 2..N
// are signature-defined arguments, and the final field on After carries the
// original uint32 result. Replace remains unsupported.
inline bool ValidateHookCallbackArguments(
    uint32_t signature_id, uint16_t signature_version, uint16_t policy,
    const void* arguments, uint32_t argument_size) {
    if (!IsSupportedHookPolicy(signature_id, signature_version, policy) ||
        !arguments)
        return false;
    const uint32_t hook_argument_count =
        HookSignatureArgumentCount(signature_id);
    if (hook_argument_count == 0xFFFFFFFFu) return false;
    const uint16_t expected_count = static_cast<uint16_t>(
        1u + hook_argument_count + (policy == HookPolicyAfter ? 1u : 0u));
    if (!ValidateValueSequence(arguments, argument_size, expected_count))
        return false;

    const unsigned char* bytes = static_cast<const unsigned char*>(arguments);
    uint32_t offset = 0;
    ValueHeader phase_header{};
    std::memcpy(&phase_header, bytes + offset, sizeof(phase_header));
    offset += static_cast<uint32_t>(sizeof(phase_header));
    if (phase_header.field_id != 1 ||
        phase_header.value_type != ValueUInt32 ||
        phase_header.flags != ValueFlagNone ||
        phase_header.value_size != sizeof(uint32_t))
        return false;

    uint32_t phase = 0;
    std::memcpy(&phase, bytes + offset, sizeof(phase));
    offset += sizeof(phase);
    const uint32_t expected_phase = policy == HookPolicyBefore
        ? HookCallbackPhaseBefore : HookCallbackPhaseAfter;
    if (phase != expected_phase) return false;

    for (uint32_t i = 0; i < hook_argument_count; ++i) {
        const uint16_t expected_type =
            HookSignatureArgumentType(signature_id, i);
        const uint32_t expected_size =
            HookSignatureArgumentSize(signature_id, i);
        ValueHeader argument_header{};
        std::memcpy(&argument_header, bytes + offset, sizeof(argument_header));
        offset += static_cast<uint32_t>(sizeof(argument_header));
        if (expected_type == ValueInvalid || expected_size == 0 ||
            argument_header.field_id != i + 2u ||
            argument_header.value_type != expected_type ||
            argument_header.flags != ValueFlagNone ||
            argument_header.value_size != expected_size)
            return false;
        offset += expected_size;
    }

    if (policy == HookPolicyBefore)
        return offset == argument_size;

    ValueHeader result_header{};
    std::memcpy(&result_header, bytes + offset, sizeof(result_header));
    offset += static_cast<uint32_t>(sizeof(result_header));
    if (result_header.field_id != hook_argument_count + 2u ||
        result_header.value_type != ValueUInt32 ||
        result_header.flags != ValueFlagNone ||
        result_header.value_size != sizeof(uint32_t))
        return false;
    offset += sizeof(uint32_t);
    return offset == argument_size;
}

} // namespace rpc
} // namespace vcsml_bridge
