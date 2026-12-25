#include <modloader/vcs_bridge/rpc_protocol.hpp>
#include <modloader/vcs_bridge/entity_api.hpp>
#include <modloader/vcs_bridge/legacy_overlay_api.hpp>
#include <modloader/vcs_bridge/legacy_entity_api.hpp>

#include <cstdio>
#include <cstring>
#include <vector>

using namespace vcsml_bridge::rpc;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "RPC v2 protocol test failed: %s\n", message);
        return false;
    }
    return true;
}

HelloPayload MakeOffer(uint16_t min_major, uint16_t max_major,
                       uint16_t min_minor, uint16_t max_minor,
                       uint64_t features, uint64_t required,
                       uint32_t max_payload) {
    HelloPayload offer{};
    offer.min_major = min_major;
    offer.max_major = max_major;
    offer.min_minor = min_minor;
    offer.max_minor = max_minor;
    offer.supported_features = features;
    offer.required_features = required;
    offer.max_payload_size = max_payload;
    return offer;
}

bool TestNegotiation() {
    const uint64_t all = FeatureTypedValues | FeatureRequestMultiplexing |
        FeatureCallbacks | FeatureRemoteHooks | FeatureSemanticAdapters;
    const HelloPayload local = MakeOffer(2, 2, 0, 3, all,
        FeatureTypedValues, kDefaultMaxPayload);
    const HelloPayload remote = MakeOffer(2, 2, 1, 2,
        FeatureTypedValues | FeatureRequestMultiplexing |
            FeatureSemanticAdapters,
        FeatureTypedValues, 32768);

    NegotiatedProtocol result{};
    if (!Check(Negotiate(local, remote, result) == NegotiationSuccess,
            "compatible peers should negotiate")) return false;
    if (!Check(result.major == 2 && result.minor == 2,
            "negotiation should choose the highest common version")) return false;
    if (!Check(result.max_payload_size == 32768,
            "negotiation should choose the smaller payload limit")) return false;
    if (!Check(result.features ==
            (FeatureTypedValues | FeatureRequestMultiplexing |
             FeatureSemanticAdapters),
            "negotiation should intersect feature sets")) return false;

    const HelloPayload wrong_major = MakeOffer(3, 3, 0, 0,
        all, 0, kDefaultMaxPayload);
    if (!Check(Negotiate(local, wrong_major, result) ==
            NegotiationUnsupportedVersion,
            "non-overlapping major versions must be rejected")) return false;

    const HelloPayload invalid_required = MakeOffer(2, 2, 0, 0,
        FeatureTypedValues, FeatureCallbacks, kDefaultMaxPayload);
    if (!Check(Negotiate(local, invalid_required, result) ==
            NegotiationInvalidOffer,
            "an offer cannot require a feature it does not support")) return false;

    const HelloPayload local_requires_callback = MakeOffer(2, 2, 0, 1,
        all, FeatureCallbacks, kDefaultMaxPayload);
    const HelloPayload peer_without_callback = MakeOffer(2, 2, 0, 1,
        FeatureTypedValues, FeatureTypedValues, kDefaultMaxPayload);
    if (!Check(Negotiate(local_requires_callback, peer_without_callback, result) ==
            NegotiationMissingRequiredFeature,
            "a required feature missing from the intersection must fail")) return false;

    return true;
}

bool TestHeaderValidation() {
    MessageHeader header{};
    header.magic = kMagic;
    header.major = kMajorVersion;
    header.minor = kMinorVersion;
    header.header_size = static_cast<uint32_t>(sizeof(MessageHeader));
    header.message_kind = Request;
    header.payload_size = 64;
    header.request_id = 1;
    header.method_id = 100;

    if (!Check(ValidateHeader(header, kDefaultMaxPayload),
            "valid request header should pass")) return false;

    MessageHeader invalid = header;
    invalid.request_id = 0;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "request ID zero must be rejected")) return false;

    invalid = header;
    invalid.payload_size = kDefaultMaxPayload + 1;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "oversized payload must be rejected")) return false;

    invalid = header;
    invalid.header_size += 8;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "unsupported header extensions must be rejected")) return false;

    invalid = header;
    invalid.flags = 0x80000000u;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "unknown header flags must be rejected")) return false;

    invalid = header;
    invalid.message_kind = 0x7fffffffu;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "unknown message kinds must be rejected")) return false;

    invalid = header;
    invalid.method_id = 0;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "method requests require a nonzero method ID")) return false;

    invalid = header;
    invalid.magic ^= 0x1u;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "incorrect protocol magic must be rejected")) return false;

    invalid = header;
    ++invalid.major;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "unsupported protocol major must be rejected")) return false;

    invalid = header;
    invalid.reserved = 1;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "nonzero reserved header fields must be rejected")) return false;

    invalid = header;
    if (!Check(!ValidateHeader(invalid, 32),
            "payloads above the negotiated limit must be rejected")) return false;

    invalid = header;
    invalid.message_kind = Response;
    invalid.method_id = 0;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "responses require a nonzero method ID")) return false;

    MessageHeader cancel{};
    cancel.magic = kMagic;
    cancel.major = kMajorVersion;
    cancel.minor = kMinorVersion;
    cancel.header_size = static_cast<uint32_t>(sizeof(MessageHeader));
    cancel.message_kind = Cancel;
    cancel.request_id = 42;
    if (!Check(ValidateHeader(cancel, kDefaultMaxPayload),
            "valid cancellation frame should pass")) return false;

    invalid = cancel;
    invalid.request_id = 0;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "cancellation frames require a nonzero request ID")) return false;

    invalid = cancel;
    invalid.payload_size = 1;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "cancellation frames must not carry a payload")) return false;

    invalid = header;
    invalid.message_kind = Cancel;
    invalid.method_id = 1;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "cancel frames must not carry a method ID")) return false;

    MessageHeader valid_response = header;
    valid_response.message_kind = Response;
    if (!Check(ValidateHeader(valid_response, kDefaultMaxPayload),
            "valid response frame should pass")) return false;

    invalid = valid_response;
    invalid.request_id = 0;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "responses require a nonzero request ID")) return false;

    invalid = header;
    invalid.message_kind = Hello;
    invalid.method_id = 1;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "hello frames must not carry a method ID")) return false;

    invalid = header;
    invalid.message_kind = ProtocolError;
    invalid.method_id = 1;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "protocol-error frames must not carry a method ID")) return false;

    MessageHeader shutdown{};
    shutdown.magic = kMagic;
    shutdown.major = kMajorVersion;
    shutdown.minor = kMinorVersion;
    shutdown.header_size = static_cast<uint32_t>(sizeof(MessageHeader));
    shutdown.message_kind = Event;
    shutdown.flags = HeaderFlagControl;
    if (!Check(ValidateHeader(shutdown, kDefaultMaxPayload),
            "empty control event should pass")) return false;

    invalid = shutdown;
    invalid.payload_size = 1;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "control events must not carry a payload")) return false;

    MessageHeader callback_event = header;
    callback_event.message_kind = Event;
    callback_event.flags = HeaderFlagNone;
    callback_event.request_id = 0;
    callback_event.method_id = 77;
    callback_event.payload_size = sizeof(CallbackEventPrefix);
    if (!Check(ValidateHeader(callback_event, kDefaultMaxPayload),
            "callback event header should pass")) return false;

    invalid = callback_event;
    invalid.method_id = 0;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "callback events require a callback method ID")) return false;

    invalid = callback_event;
    invalid.flags = HeaderFlagControl;
    if (!Check(!ValidateHeader(invalid, kDefaultMaxPayload),
            "callback events must not use control flags")) return false;

    return true;
}

bool TestServiceCallPrefix() {
    CallPrefix call{};
    call.descriptor_version = kServiceDescriptorVersion;
    call.argument_count = 1;
    if (!Check(ValidateCallPrefix(call, 1),
            "valid service call prefix should pass")) return false;
    if (!Check(!ValidateCallPrefix(call, 0),
            "service call argument count mismatch must be rejected")) return false;
    call.call_flags = 1;
    if (!Check(!ValidateCallPrefix(call, 1),
            "unknown service call flags must be rejected")) return false;
    return true;
}

bool TestCallbackWireContract() {
    CallbackRegistrationRequest registration{};
    registration.callback_id = 7;
    registration.descriptor_version = kCallbackDescriptorVersion;
    registration.flags = CallbackFlagThreadSafe | CallbackFlagOnGameFileRead;
    registration.max_argument_size = 1024;
    if (!Check(ValidateCallbackRegistration(registration),
            "valid callback registration should pass")) return false;

    CallbackRegistrationRequest invalid_registration = registration;
    invalid_registration.callback_id = 0;
    if (!Check(!ValidateCallbackRegistration(invalid_registration),
            "callback ID zero must be rejected")) return false;
    invalid_registration = registration;
    invalid_registration.flags = 0x8000u;
    if (!Check(!ValidateCallbackRegistration(invalid_registration),
            "unknown callback flags must be rejected")) return false;
    CallbackRegistrationRequest drop_registration = registration;
    drop_registration.callback_id = 9;
    drop_registration.flags = CallbackFlagDropIfBusy;
    if (!Check(ValidateCallbackRegistration(drop_registration),
            "drop-if-busy callback notification flag should be valid")) return false;
    if (!Check(ShouldDropCallbackNotification(
            0, CallbackFlagDropIfBusy, kMaxQueuedCallbackEvents),
            "fire-and-forget notification may be dropped at queue capacity")) return false;
    if (!Check(!ShouldDropCallbackNotification(
            17, CallbackFlagDropIfBusy, kMaxQueuedCallbackEvents),
            "correlated callback requests must never be dropped")) return false;
    if (!Check(!ShouldDropCallbackNotification(
            0, CallbackFlagNone, kMaxQueuedCallbackEvents),
            "callbacks without drop permission must retain failure semantics")) return false;
    if (!Check(!ShouldDropCallbackNotification(
            0, CallbackFlagDropIfBusy, kMaxQueuedCallbackEvents - 1),
            "notification below queue capacity must not be dropped")) return false;
    invalid_registration = registration;
    invalid_registration.reserved = 1;
    if (!Check(!ValidateCallbackRegistration(invalid_registration),
            "nonzero callback reserved field must be rejected")) return false;

    CallbackUnregistrationRequest unregistration{};
    unregistration.registration_token = 0x12345678u;
    unregistration.callback_id = registration.callback_id;
    if (!Check(ValidateCallbackUnregistration(unregistration),
            "valid callback unregistration should pass")) return false;
    unregistration.registration_token = 0;
    if (!Check(!ValidateCallbackUnregistration(unregistration),
            "zero registration token must be rejected")) return false;

    unsigned char arguments[sizeof(ValueHeader) + sizeof(uint32_t)] = {};
    ValueHeader value{};
    value.field_id = 1;
    value.value_type = ValueUInt32;
    value.value_size = sizeof(uint32_t);
    std::memcpy(arguments, &value, sizeof(value));
    const uint32_t argument = 42;
    std::memcpy(arguments + sizeof(value), &argument, sizeof(argument));

    CallbackEventPrefix event{};
    event.registration_token = 0x12345678u;
    event.callback_id = registration.callback_id;
    event.argument_count = 1;
    event.arguments_size = sizeof(arguments);
    if (!Check(ValidateCallbackEvent(event, arguments, sizeof(arguments)),
            "valid callback event should pass")) return false;
    if (!Check(!ValidateCallbackEvent(event, arguments, sizeof(arguments) - 1),
            "truncated callback arguments must be rejected")) return false;
    event.registration_token = 0;
    if (!Check(!ValidateCallbackEvent(event, arguments, sizeof(arguments)),
            "callback event with zero token must be rejected")) return false;

    event.registration_token = 0x12345678u;
    MessageHeader event_header{};
    event_header.magic = kMagic;
    event_header.major = kMajorVersion;
    event_header.minor = kMinorVersion;
    event_header.header_size = static_cast<uint32_t>(sizeof(event_header));
    event_header.message_kind = Event;
    event_header.payload_size = static_cast<uint32_t>(
        sizeof(event) + sizeof(arguments));
    event_header.request_id = 99;
    event_header.method_id = event.callback_id;
    if (!Check(ValidateHeader(event_header, kDefaultMaxPayload) &&
            ValidateCallbackEventFrame(event_header, event,
                arguments, sizeof(arguments)),
            "callback event frame should correlate through its request ID")) return false;

    event_header.request_id = 0;
    if (!Check(ValidateHeader(event_header, kDefaultMaxPayload) &&
            ValidateCallbackEventFrame(event_header, event,
                arguments, sizeof(arguments)),
            "callback notification may use request ID zero")) return false;

    event_header.flags = HeaderFlagControl;
    if (!Check(!ValidateHeader(event_header, kDefaultMaxPayload),
            "callback event cannot use shutdown control flags")) return false;

    event_header.flags = HeaderFlagNone;
    event_header.method_id = 0;
    if (!Check(!ValidateHeader(event_header, kDefaultMaxPayload),
            "callback event requires its callback ID as method ID")) return false;

    MessageHeader shutdown{};
    shutdown.magic = kMagic;
    shutdown.major = kMajorVersion;
    shutdown.minor = kMinorVersion;
    shutdown.header_size = static_cast<uint32_t>(sizeof(shutdown));
    shutdown.message_kind = Event;
    shutdown.flags = HeaderFlagControl;
    if (!Check(ValidateHeader(shutdown, kDefaultMaxPayload),
            "empty shutdown control event must remain valid")) return false;

    ResponsePrefix callback_response{};
    callback_response.status = StatusSuccess;
    if (!Check(ValidateCallbackResponse(callback_response, 4, 4),
            "successful callback response with a four-byte result should pass"))
        return false;
    callback_response.diagnostic_size = 5;
    if (!Check(!ValidateCallbackResponse(callback_response, 4, 4),
            "callback diagnostic length beyond the response body must fail"))
        return false;
    callback_response.diagnostic_size = 0;
    callback_response.flags = 1;
    if (!Check(!ValidateCallbackResponse(callback_response, 4, 4),
            "unknown callback response flags must fail"))
        return false;
    callback_response.flags = 0;
    callback_response.status = StatusUnsupportedFeature + 1;
    if (!Check(!ValidateCallbackResponse(callback_response, 4, 4),
            "unknown callback response status must fail"))
        return false;
    callback_response.status = StatusSuccess;
    if (!Check(!ValidateCallbackResponse(callback_response, 5, 4),
            "callback result larger than its declared maximum must fail"))
        return false;
    return true;
}

bool TestHookWireContract() {
    HookRegistrationRequest request{};
    request.hook_id = 11;
    request.descriptor_version = kHookDescriptorVersion;
    request.hook_kind = HookKindIat;
    request.policy = HookPolicyBefore;
    request.calling_convention = HookCallingConventionWin64;
    request.signature_id = HookSignatureWin64UInt32NoArgs;
    request.signature_version = 1;
    request.callback_id = 7;
    request.target_module_size = 7;
    request.import_module_size = 12;
    request.symbol_size = 12;
    request.max_argument_size = 256;
    request.max_result_size = 0;
    request.callback_registration_token = 0x12345678u;
    const char iat_names[] = "vcs.exe" "kernel32.dll" "GetTickCount";
    if (!Check(ValidateHookRegistration(request, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "valid IAT hook descriptor should pass")) return false;

    HookRegistrationRequest inline_request = request;
    inline_request.hook_kind = HookKindInline;
    inline_request.import_module_size = 0;
    inline_request.target_module_size = 7;
    inline_request.symbol_size = 12;
    const char inline_names[] = "vcs.exe" "GetTickCount";
    if (!Check(!ValidateHookRegistration(inline_request, inline_names,
            static_cast<uint32_t>(sizeof(inline_names) - 1)),
            "inline hooks must be rejected until a safe instruction relocator exists"))
        return false;

    HookRegistrationRequest one_argument_request = request;
    one_argument_request.signature_id = HookSignatureWin64UInt32OneUInt32Arg;
    if (!Check(ValidateHookRegistration(one_argument_request, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "valid one-argument Win64 hook descriptor should pass")) return false;

    HookRegistrationRequest replace_request = request;
    replace_request.policy = HookPolicyReplace;
    if (!Check(!ValidateHookRegistration(replace_request, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "replace policy must be rejected until a synchronous ABI adapter exists"))
        return false;

    unsigned char before_arguments[sizeof(ValueHeader) + sizeof(uint32_t)] = {};
    ValueHeader before_phase{};
    before_phase.field_id = 1;
    before_phase.value_type = ValueUInt32;
    before_phase.value_size = sizeof(uint32_t);
    std::memcpy(before_arguments, &before_phase, sizeof(before_phase));
    const uint32_t before_value = HookCallbackPhaseBefore;
    std::memcpy(before_arguments + sizeof(before_phase),
        &before_value, sizeof(before_value));
    if (!Check(ValidateHookCallbackArguments(
            HookSignatureWin64UInt32NoArgs, 1, HookPolicyBefore,
            before_arguments, sizeof(before_arguments)),
            "before hook callback must use the one-field phase schema"))
        return false;
    if (!Check(!ValidateHookCallbackArguments(
            HookSignatureWin64UInt32NoArgs, 1, HookPolicyAfter,
            before_arguments, sizeof(before_arguments)),
            "after hook callback must include the original return value"))
        return false;

    unsigned char after_arguments[2u * (sizeof(ValueHeader) + sizeof(uint32_t))] = {};
    ValueHeader after_phase = before_phase;
    ValueHeader return_value{};
    return_value.field_id = 2;
    return_value.value_type = ValueUInt32;
    return_value.value_size = sizeof(uint32_t);
    std::memcpy(after_arguments, &after_phase, sizeof(after_phase));
    const uint32_t after_value = HookCallbackPhaseAfter;
    std::memcpy(after_arguments + sizeof(after_phase),
        &after_value, sizeof(after_value));
    std::memcpy(after_arguments + sizeof(after_phase) + sizeof(after_value),
        &return_value, sizeof(return_value));
    const uint32_t original_result = 1234;
    std::memcpy(after_arguments + 2u * sizeof(ValueHeader) + sizeof(after_value),
        &original_result, sizeof(original_result));
    if (!Check(ValidateHookCallbackArguments(
            HookSignatureWin64UInt32NoArgs, 1, HookPolicyAfter,
            after_arguments, sizeof(after_arguments)),
            "after hook callback must carry phase and original uint32 result"))
        return false;

    unsigned char one_argument_before[
        2u * (sizeof(ValueHeader) + sizeof(uint32_t))] = {};
    ValueHeader one_argument_phase = before_phase;
    ValueHeader one_argument_value{};
    one_argument_value.field_id = 2;
    one_argument_value.value_type = ValueUInt32;
    one_argument_value.value_size = sizeof(uint32_t);
    std::memcpy(one_argument_before, &one_argument_phase,
        sizeof(one_argument_phase));
    const uint32_t one_argument_before_phase = HookCallbackPhaseBefore;
    std::memcpy(one_argument_before + sizeof(one_argument_phase),
        &one_argument_before_phase, sizeof(one_argument_before_phase));
    std::memcpy(one_argument_before + sizeof(one_argument_phase) +
        sizeof(one_argument_before_phase), &one_argument_value,
        sizeof(one_argument_value));
    const uint32_t captured_argument = 42;
    std::memcpy(one_argument_before + 2u * sizeof(ValueHeader) +
        sizeof(one_argument_before_phase), &captured_argument,
        sizeof(captured_argument));
    if (!Check(ValidateHookCallbackArguments(
            HookSignatureWin64UInt32OneUInt32Arg, 1, HookPolicyBefore,
            one_argument_before, sizeof(one_argument_before)),
            "one-argument before callback must carry its uint32 argument"))
        return false;
    if (!Check(!ValidateHookCallbackArguments(
            HookSignatureWin64UInt32OneUInt32Arg, 1, HookPolicyBefore,
            before_arguments, sizeof(before_arguments)),
            "one-argument before callback must reject a missing argument"))
        return false;

    unsigned char one_argument_after[
        3u * (sizeof(ValueHeader) + sizeof(uint32_t))] = {};
    ValueHeader one_argument_after_phase = before_phase;
    ValueHeader one_argument_result{};
    one_argument_result.field_id = 3;
    one_argument_result.value_type = ValueUInt32;
    one_argument_result.value_size = sizeof(uint32_t);
    std::memcpy(one_argument_after, &one_argument_after_phase,
        sizeof(one_argument_after_phase));
    const uint32_t one_argument_after_phase_value = HookCallbackPhaseAfter;
    std::memcpy(one_argument_after + sizeof(one_argument_after_phase),
        &one_argument_after_phase_value, sizeof(one_argument_after_phase_value));
    std::memcpy(one_argument_after + sizeof(one_argument_after_phase) +
        sizeof(one_argument_after_phase_value), &one_argument_value,
        sizeof(one_argument_value));
    std::memcpy(one_argument_after + 2u * sizeof(ValueHeader) +
        sizeof(one_argument_after_phase_value), &captured_argument,
        sizeof(captured_argument));
    std::memcpy(one_argument_after + 2u * (sizeof(ValueHeader) + sizeof(uint32_t)),
        &one_argument_result, sizeof(one_argument_result));
    const uint32_t one_argument_original_result = 9876;
    std::memcpy(one_argument_after + 3u * sizeof(ValueHeader) +
        2u * sizeof(uint32_t), &one_argument_original_result,
        sizeof(one_argument_original_result));
    if (!Check(ValidateHookCallbackArguments(
            HookSignatureWin64UInt32OneUInt32Arg, 1, HookPolicyAfter,
            one_argument_after, sizeof(one_argument_after)),
            "one-argument after callback must carry argument and result"))
        return false;

    HookRegistrationRequest pointer_argument_request = request;
    pointer_argument_request.signature_id = HookSignatureWin64PointerUInt32Args;
    if (!Check(ValidateHookRegistration(pointer_argument_request, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "valid pointer-plus-uint32 hook descriptor should pass")) return false;

    unsigned char pointer_argument_before[
        sizeof(ValueHeader) + sizeof(uint32_t) +
        sizeof(ValueHeader) + sizeof(uint64_t) +
        sizeof(ValueHeader) + sizeof(uint32_t)] = {};
    uint32_t pointer_offset = 0;
    const auto append_test_value = [&](unsigned char* target, uint32_t& offset,
                                       uint32_t field_id, uint16_t type,
                                       const void* value, uint32_t value_size) {
        ValueHeader header{};
        header.field_id = field_id;
        header.value_type = type;
        header.value_size = value_size;
        std::memcpy(target + offset, &header, sizeof(header));
        offset += static_cast<uint32_t>(sizeof(header));
        std::memcpy(target + offset, value, value_size);
        offset += value_size;
    };
    const uint32_t pointer_before_phase = HookCallbackPhaseBefore;
    const uint64_t pointer_value = 0x1122334455667788ull;
    const uint32_t pointer_size_value = 128u;
    append_test_value(pointer_argument_before, pointer_offset, 1, ValueUInt32,
        &pointer_before_phase, sizeof(pointer_before_phase));
    append_test_value(pointer_argument_before, pointer_offset, 2, ValueUInt64,
        &pointer_value, sizeof(pointer_value));
    append_test_value(pointer_argument_before, pointer_offset, 3, ValueUInt32,
        &pointer_size_value, sizeof(pointer_size_value));
    if (!Check(ValidateHookCallbackArguments(
            HookSignatureWin64PointerUInt32Args, 1, HookPolicyBefore,
            pointer_argument_before, sizeof(pointer_argument_before)),
            "pointer-plus-uint32 before callback must carry both typed arguments"))
        return false;

    unsigned char pointer_argument_after[
        sizeof(pointer_argument_before) +
        sizeof(ValueHeader) + sizeof(uint32_t)] = {};
    pointer_offset = 0;
    const uint32_t pointer_after_phase = HookCallbackPhaseAfter;
    const uint32_t pointer_original_result = 1u;
    append_test_value(pointer_argument_after, pointer_offset, 1, ValueUInt32,
        &pointer_after_phase, sizeof(pointer_after_phase));
    append_test_value(pointer_argument_after, pointer_offset, 2, ValueUInt64,
        &pointer_value, sizeof(pointer_value));
    append_test_value(pointer_argument_after, pointer_offset, 3, ValueUInt32,
        &pointer_size_value, sizeof(pointer_size_value));
    append_test_value(pointer_argument_after, pointer_offset, 4, ValueUInt32,
        &pointer_original_result, sizeof(pointer_original_result));
    if (!Check(ValidateHookCallbackArguments(
            HookSignatureWin64PointerUInt32Args, 1, HookPolicyAfter,
            pointer_argument_after, sizeof(pointer_argument_after)),
            "pointer-plus-uint32 after callback must carry typed arguments and result"))
        return false;

    HookRegistrationRequest invalid = request;
    invalid.hook_kind = HookKindInline;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "inline hooks must remain unsupported")) return false;
    invalid = request;
    invalid.calling_convention = 2;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "unknown x64 calling convention must be rejected")) return false;
    invalid = request;
    invalid.signature_id = HookSignatureInvalid;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "hook registration requires a supported signature ID")) return false;
    invalid = request;
    invalid.signature_id = 0xFFFFFFFFu;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "unknown hook signature IDs must be rejected")) return false;
    invalid = request;
    invalid.signature_version = 2;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "unsupported hook signature versions must be rejected")) return false;
    invalid = request;
    invalid.callback_registration_token = 0;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "hook registration requires a live callback token")) return false;
    invalid = request;
    invalid.max_argument_size = static_cast<uint32_t>(
        sizeof(ValueHeader) + sizeof(uint32_t) - 1);
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "hook argument limit must fit the declared before-event schema"))
        return false;
    invalid = request;
    invalid.policy = HookPolicyAfter;
    invalid.max_argument_size = static_cast<uint32_t>(
        sizeof(ValueHeader) + sizeof(uint32_t));
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "after-event argument limit must include the original return value"))
        return false;
    invalid = request;
    invalid.flags = 1;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "unknown hook flags must be rejected")) return false;
    invalid = request;
    invalid.target_module_size = 0;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "empty target module must be rejected")) return false;
    invalid = request;
    invalid.import_module_size = 0;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "IAT hook requires an imported module identity")) return false;
    invalid = request;
    const char path_name[] = "vcs\\exe" "kernel32.dll" "GetTickCount";
    if (!Check(!ValidateHookRegistration(invalid, path_name,
            static_cast<uint32_t>(sizeof(path_name) - 1)),
            "module names with path separators must be rejected")) return false;

    HookUnregistrationRequest unregister_request{};
    unregister_request.hook_registration_token = 0x987654321ull;
    unregister_request.hook_id = request.hook_id;
    if (!Check(ValidateHookUnregistration(unregister_request),
            "valid hook unregistration should pass")) return false;
    unregister_request.hook_registration_token = 0;
    if (!Check(!ValidateHookUnregistration(unregister_request),
            "zero hook token must be rejected")) return false;
    return true;
}


void AppendSchemaTestValue(
    unsigned char* output, uint32_t& offset, uint32_t field_id,
    uint16_t type, const void* value, uint32_t size) {
    ValueHeader header{};
    header.field_id = field_id;
    header.value_type = type;
    header.value_size = size;
    std::memcpy(output + offset, &header, sizeof(header));
    offset += static_cast<uint32_t>(sizeof(header));
    if (size) {
        std::memcpy(output + offset, value, size);
        offset += size;
    }
}

struct LegacyOverlayInvokeProbe {
    uint32_t calls = 0;
    int32_t z_order = 0;
    bool unavailable = false;
};
LegacyOverlayInvokeProbe g_legacy_overlay_probe{};

uint32_t __cdecl FakeLegacyOverlayInvokeService(
    uint32_t service_id, const void* input, uint32_t input_size,
    void* output, uint32_t* inout_output_size) {
    if (!inout_output_size) return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    const uint32_t output_capacity = *inout_output_size;
    *inout_output_size = 0;
    if (service_id != VCSML_LEGACY_HOST_SERVICE_OVERLAY(
            ServiceOverlayRegister) ||
        !input || !ValidateServiceArguments(ServiceOverlayRegister,
            input, input_size))
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    ValueHeader argument{};
    std::memcpy(&argument, input, sizeof(argument));
    if (argument.field_id != 1 || argument.value_type != ValueInt32 ||
        argument.value_size != sizeof(int32_t))
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    std::memcpy(&g_legacy_overlay_probe.z_order,
        static_cast<const unsigned char*>(input) + sizeof(argument),
        sizeof(g_legacy_overlay_probe.z_order));
    ++g_legacy_overlay_probe.calls;
    if (g_legacy_overlay_probe.unavailable)
        return VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE;

    const uint64_t token = 0xABCDEF1234567890ull;
    const uint32_t generation = 7;
    unsigned char encoded[
        2 * sizeof(ValueHeader) + sizeof(token) + sizeof(generation)] = {};
    uint32_t encoded_size = 0;
    AppendSchemaTestValue(encoded, encoded_size, 1, ValueUInt64,
        &token, sizeof(token));
    AppendSchemaTestValue(encoded, encoded_size, 2, ValueUInt32,
        &generation, sizeof(generation));
    if (encoded_size > output_capacity) {
        *inout_output_size = encoded_size;
        return VCSML_LEGACY_HOST_SERVICE_BUFFER_TOO_SMALL;
    }
    if (!output) return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    std::memcpy(output, encoded, encoded_size);
    *inout_output_size = encoded_size;
    return VCSML_LEGACY_HOST_SERVICE_SUCCESS;
}


struct EntitySnapshotInvokeProbe {
    uint32_t calls = 0;
    bool malformed = false;
};
EntitySnapshotInvokeProbe g_entity_snapshot_probe{};

uint32_t __cdecl FakeEntitySnapshotInvokeService(
    uint32_t service_id, uint16_t descriptor_version,
    uint16_t argument_count, const void* arguments, uint32_t arguments_size,
    uint16_t result_count, void* result, uint32_t result_capacity,
    uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (service_id != ServiceEntitySnapshot ||
        descriptor_version != kServiceDescriptorVersion ||
        argument_count != 2 || result_count != 3 ||
        !arguments || !result || !result_size ||
        !ValidateServiceArguments(ServiceEntitySnapshot, arguments, arguments_size))
        return 0;
    const uint32_t next_cursor = 0;
    const uint32_t count = g_entity_snapshot_probe.malformed ? 2u : 1u;
    const VCSML_EntitySnapshotEntry entry = {
        0x123456789ABCDEFull, VCSML_ENTITY_KIND_VEHICLE
    };
    unsigned char encoded[
        3 * sizeof(ValueHeader) + 2 * sizeof(uint32_t) +
        sizeof(VCSML_EntitySnapshotEntry)] = {};
    uint32_t encoded_size = 0;
    AppendSchemaTestValue(encoded, encoded_size, 1, ValueUInt32,
        &next_cursor, sizeof(next_cursor));
    AppendSchemaTestValue(encoded, encoded_size, 2, ValueUInt32,
        &count, sizeof(count));
    AppendSchemaTestValue(encoded, encoded_size, 3, ValueBytes,
        &entry, sizeof(entry));
    if (encoded_size > result_capacity) return 0;
    std::memcpy(result, encoded, encoded_size);
    *result_size = encoded_size;
    ++g_entity_snapshot_probe.calls;
    return 1;
}

bool TestEntityEnumerateApi() {
    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.invoke_service = &FakeEntitySnapshotInvokeService;
    g_entity_snapshot_probe = {};
    VCSML_EntitySnapshotEntry entries[2] = {
        {1, VCSML_ENTITY_KIND_VEHICLE},
        {2, VCSML_ENTITY_KIND_PED}
    };
    uint32_t entries_written = 99, next_cursor = 99;
    if (!Check(VCSML_EntityEnumerate(&host, 0, 2, entries, 2,
            &entries_written, &next_cursor) != 0,
            "native entity API should enumerate a valid snapshot page") ||
        !Check(entries_written == 1 && next_cursor == 0 &&
            entries[0].handle == 0x123456789ABCDEFull &&
            entries[0].kind == VCSML_ENTITY_KIND_VEHICLE &&
            entries[1].handle == 0 && entries[1].kind == VCSML_ENTITY_KIND_UNKNOWN,
            "native entity API should return only validated entries and clear unused slots"))
        return false;

    g_entity_snapshot_probe.malformed = true;
    entries[0] = VCSML_EntitySnapshotEntry{11, VCSML_ENTITY_KIND_VEHICLE};
    entries[1] = VCSML_EntitySnapshotEntry{22, VCSML_ENTITY_KIND_PED};
    entries_written = 99;
    next_cursor = 99;
    if (!Check(!VCSML_EntityEnumerate(&host, 0, 2, entries, 2,
            &entries_written, &next_cursor),
            "native entity API should reject a truncated snapshot payload") ||
        !Check(entries_written == 0 && next_cursor == 0 &&
            entries[0].handle == 0 && entries[0].kind == VCSML_ENTITY_KIND_UNKNOWN &&
            entries[1].handle == 0 && entries[1].kind == VCSML_ENTITY_KIND_UNKNOWN,
            "native entity API should clear all snapshot outputs on malformed responses"))
        return false;
    return true;
}

struct LegacyEntityInvokeProbe {
    uint32_t calls = 0;
    uint64_t plugin_id = 0;
    uint32_t service_id = 0;
    uint64_t entity_handle = 0;
    VCSML_EntityVector3 position{};
    float heading = 0.0f;
    bool malformed_snapshot = false;
};
LegacyEntityInvokeProbe g_legacy_entity_probe{};

uint32_t __cdecl FakeLegacyEntityInvokeService(
    uint64_t plugin_id, uint32_t service_id, const void* input,
    uint32_t input_size, void* output, uint32_t* inout_output_size) {
    if (!inout_output_size) return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    const uint32_t output_capacity = *inout_output_size;
    *inout_output_size = 0;
    if (!plugin_id ||
        (service_id & 0xFFFF0000u) != VCSML_LEGACY_HOST_SERVICE_ENTITY_BASE)
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;

    const uint32_t method = service_id & 0xFFFFu;
    if (!IsEntityServiceMethod(method) ||
        !ValidateServiceArguments(method, input, input_size))
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;

    g_legacy_entity_probe.plugin_id = plugin_id;
    g_legacy_entity_probe.service_id = service_id;
    ++g_legacy_entity_probe.calls;

    unsigned char encoded[3 * sizeof(ValueHeader) +
        kMaxEntitySnapshotBytes + 2 * sizeof(uint32_t)] = {};
    uint32_t encoded_size = 0;
    if (method == ServiceEntitySnapshot) {
        const uint32_t next_cursor = 0;
        const uint32_t count = g_legacy_entity_probe.malformed_snapshot ? 2u : 1u;
        const VCSML_EntitySnapshotEntry entry = {
            0x123456789ABCDEFull, VCSML_ENTITY_KIND_VEHICLE
        };
        AppendSchemaTestValue(encoded, encoded_size, 1, ValueUInt32,
            &next_cursor, sizeof(next_cursor));
        AppendSchemaTestValue(encoded, encoded_size, 2, ValueUInt32,
            &count, sizeof(count));
        AppendSchemaTestValue(encoded, encoded_size, 3, ValueBytes,
            &entry, sizeof(entry));
    } else {
        ValueHeader argument{};
        std::memcpy(&argument, input, sizeof(argument));
        if (argument.field_id != 1 || argument.value_type != ValueUInt64 ||
            argument.value_size != sizeof(uint64_t))
            return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
        std::memcpy(&g_legacy_entity_probe.entity_handle,
            static_cast<const unsigned char*>(input) + sizeof(argument),
            sizeof(g_legacy_entity_probe.entity_handle));

        if (method == ServiceEntityGetBasicInfo) {
            const uint32_t kind = VCSML_ENTITY_KIND_VEHICLE;
            const int32_t model_index = 417;
            AppendSchemaTestValue(encoded, encoded_size, 1, ValueUInt32,
                &kind, sizeof(kind));
            AppendSchemaTestValue(encoded, encoded_size, 2, ValueInt32,
                &model_index, sizeof(model_index));
        } else if (method == ServiceEntityGetPosition) {
            const float values[3] = {12.5f, -3.25f, 99.0f};
            for (uint32_t i = 0; i < 3; ++i)
                AppendSchemaTestValue(encoded, encoded_size, i + 1,
                    ValueFloat32, &values[i], sizeof(values[i]));
        } else if (method == ServiceEntityGetTransform) {
            const float values[12] = {
                1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f,
                0.0f, 0.0f, 1.0f, 12.5f, -3.25f, 99.0f
            };
            for (uint32_t i = 0; i < 12; ++i)
                AppendSchemaTestValue(encoded, encoded_size, i + 1,
                    ValueFloat32, &values[i], sizeof(values[i]));
        } else if (method == ServiceEntitySetPosition) {
            const unsigned char* bytes =
                static_cast<const unsigned char*>(input);
            uint32_t offset = sizeof(ValueHeader) + sizeof(uint64_t);
            float* values[3] = {
                &g_legacy_entity_probe.position.x,
                &g_legacy_entity_probe.position.y,
                &g_legacy_entity_probe.position.z
            };
            for (uint32_t i = 0; i < 3; ++i) {
                ValueHeader header{};
                std::memcpy(&header, bytes + offset, sizeof(header));
                offset += sizeof(header);
                if (header.field_id != i + 2 ||
                    header.value_type != ValueFloat32 ||
                    header.value_size != sizeof(float))
                    return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
                std::memcpy(values[i], bytes + offset, sizeof(float));
                offset += sizeof(float);
            }
            if (offset != input_size)
                return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
        } else if (method == ServiceEntitySetHeading) {
            const unsigned char* bytes =
                static_cast<const unsigned char*>(input);
            uint32_t offset = sizeof(ValueHeader) + sizeof(uint64_t);
            ValueHeader header{};
            std::memcpy(&header, bytes + offset, sizeof(header));
            offset += sizeof(header);
            if (header.field_id != 2 ||
                header.value_type != ValueFloat32 ||
                header.value_size != sizeof(float))
                return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
            std::memcpy(&g_legacy_entity_probe.heading,
                bytes + offset, sizeof(float));
            offset += sizeof(float);
            if (offset != input_size)
                return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
        } else {
            return VCSML_LEGACY_HOST_SERVICE_UNAVAILABLE;
        }
    }

    if (encoded_size > output_capacity) {
        *inout_output_size = encoded_size;
        return VCSML_LEGACY_HOST_SERVICE_BUFFER_TOO_SMALL;
    }
    if (encoded_size && !output)
        return VCSML_LEGACY_HOST_SERVICE_INVALID_ARGUMENT;
    if (encoded_size) std::memcpy(output, encoded, encoded_size);
    *inout_output_size = encoded_size;
    return VCSML_LEGACY_HOST_SERVICE_SUCCESS;
}

bool TestLegacyEntityHostAdapter() {
    VCSML_LegacyHostAPI legacy{};
    legacy.magic = VCSML_LEGACY_HOST_API_MAGIC;
    legacy.struct_size = static_cast<uint32_t>(sizeof(legacy));
    legacy.abi_version = VCSML_LEGACY_HOST_API_VERSION;
    legacy.invoke_service_for_plugin = &FakeLegacyEntityInvokeService;
    const uint64_t plugin_id = 0x123456789ABCull;
    const uint64_t entity_handle = 0xFEDCBA987654ull;
    g_legacy_entity_probe = {};

    VCSML_EntityVector3 position{};
    if (!Check(VCSML_LegacyEntityGetPosition(
            &legacy, plugin_id, entity_handle, &position) != 0,
            "legacy x86 adapter should read entity position through plugin-scoped host service") ||
        !Check(position.x == 12.5f && position.y == -3.25f &&
            position.z == 99.0f,
            "legacy entity position should decode typed values") ||
        !Check(g_legacy_entity_probe.plugin_id == plugin_id &&
            g_legacy_entity_probe.service_id ==
                VCSML_LEGACY_HOST_SERVICE_ENTITY(ServiceEntityGetPosition) &&
            g_legacy_entity_probe.entity_handle == entity_handle,
            "legacy entity position call must preserve plugin identity and opaque handle"))
        return false;

    VCSML_EntityVector3 requested_position{44.5f, -55.25f, 66.75f};
    if (!Check(VCSML_LegacyEntitySetPosition(
            &legacy, plugin_id, entity_handle, &requested_position) != 0,
            "legacy x86 adapter should set entity position through plugin-scoped host service") ||
        !Check(g_legacy_entity_probe.plugin_id == plugin_id &&
            g_legacy_entity_probe.service_id ==
                VCSML_LEGACY_HOST_SERVICE_ENTITY(ServiceEntitySetPosition) &&
            g_legacy_entity_probe.entity_handle == entity_handle &&
            g_legacy_entity_probe.position.x == requested_position.x &&
            g_legacy_entity_probe.position.y == requested_position.y &&
            g_legacy_entity_probe.position.z == requested_position.z,
            "legacy entity setter must preserve plugin identity, handle and typed coordinates"))
        return false;

    const float requested_heading = 1.25f;
    if (!Check(VCSML_LegacyEntitySetHeading(
            &legacy, plugin_id, entity_handle, requested_heading) != 0,
            "legacy x86 adapter should set entity heading through plugin-scoped host service") ||
        !Check(g_legacy_entity_probe.plugin_id == plugin_id &&
            g_legacy_entity_probe.service_id ==
                VCSML_LEGACY_HOST_SERVICE_ENTITY(ServiceEntitySetHeading) &&
            g_legacy_entity_probe.entity_handle == entity_handle &&
            g_legacy_entity_probe.heading == requested_heading,
            "legacy entity heading setter must preserve plugin identity, handle and angle"))
        return false;

    VCSML_EntityTransform transform{};
    if (!Check(VCSML_LegacyEntityGetTransform(
            &legacy, plugin_id, entity_handle, &transform) != 0,
            "legacy x86 adapter should read entity transform") ||
        !Check(transform.basis_right.x == 1.0f &&
            transform.basis_up.y == 1.0f && transform.basis_at.z == 1.0f &&
            transform.position.x == 12.5f &&
            transform.position.y == -3.25f && transform.position.z == 99.0f,
            "legacy entity transform should decode all twelve components"))
        return false;

    VCSML_EntityKind kind = VCSML_ENTITY_KIND_UNKNOWN;
    int32_t model_index = -1;
    if (!Check(VCSML_LegacyEntityGetBasicInfo(
            &legacy, plugin_id, entity_handle, &kind, &model_index) != 0,
            "legacy x86 adapter should read entity kind and model index") ||
        !Check(kind == VCSML_ENTITY_KIND_VEHICLE && model_index == 417,
            "legacy entity basic-info should preserve kind and model index"))
        return false;

    VCSML_EntitySnapshotEntry entries[2]{};
    uint32_t entries_written = 0, next_cursor = 99;
    if (!Check(VCSML_LegacyEntityEnumerate(
            &legacy, plugin_id, 0, 2, entries, 2,
            &entries_written, &next_cursor) != 0,
            "legacy x86 adapter should enumerate a page of entities") ||
        !Check(entries_written == 1 && next_cursor == 0 &&
            entries[0].handle == 0x123456789ABCDEFull &&
            entries[0].kind == VCSML_ENTITY_KIND_VEHICLE,
            "legacy entity enumeration should decode opaque handles and kinds"))
        return false;

    g_legacy_entity_probe.malformed_snapshot = true;
    entries[0] = VCSML_EntitySnapshotEntry{11, VCSML_ENTITY_KIND_VEHICLE};
    entries[1] = VCSML_EntitySnapshotEntry{22, VCSML_ENTITY_KIND_PED};
    entries_written = 99;
    next_cursor = 99;
    if (!Check(!VCSML_LegacyEntityEnumerate(
            &legacy, plugin_id, 0, 2, entries, 2,
            &entries_written, &next_cursor),
            "legacy entity API should reject a truncated snapshot payload") ||
        !Check(entries_written == 0 && next_cursor == 0 &&
            entries[0].handle == 0 && entries[0].kind == VCSML_ENTITY_KIND_UNKNOWN &&
            entries[1].handle == 0 && entries[1].kind == VCSML_ENTITY_KIND_UNKNOWN,
            "legacy entity API should clear all snapshot outputs on malformed responses"))
        return false;
    g_legacy_entity_probe.malformed_snapshot = false;

    const uint32_t calls_before_invalid = g_legacy_entity_probe.calls;
    position = VCSML_EntityVector3{1.0f, 2.0f, 3.0f};
    if (!Check(!VCSML_LegacyEntityGetPosition(
            &legacy, 0, entity_handle, &position) &&
            position.x == 0.0f && position.y == 0.0f && position.z == 0.0f &&
            g_legacy_entity_probe.calls == calls_before_invalid,
            "legacy entity API must reject missing plugin identity and clear output"))
        return false;

    VCSML_LegacyHostAPI old_host{};
    old_host.magic = VCSML_LEGACY_HOST_API_MAGIC;
    old_host.struct_size = static_cast<uint32_t>(
        offsetof(VCSML_LegacyHostAPI, invoke_service_for_plugin));
    old_host.abi_version = VCSML_LEGACY_HOST_API_VERSION;
    position = VCSML_EntityVector3{1.0f, 2.0f, 3.0f};
    if (!Check(!VCSML_LegacyEntityGetPosition(
            &old_host, plugin_id, entity_handle, &position) &&
            position.x == 0.0f && position.y == 0.0f && position.z == 0.0f,
            "legacy entity API must reject host APIs without plugin-scoped calls"))
        return false;
    return true;
}

bool TestLegacyOverlayHostAdapter() {
    VCSML_LegacyHostAPI legacy{};
    legacy.magic = VCSML_LEGACY_HOST_API_MAGIC;
    legacy.struct_size = static_cast<uint32_t>(sizeof(legacy));
    legacy.abi_version = VCSML_LEGACY_HOST_API_VERSION;
    legacy.invoke_service = &FakeLegacyOverlayInvokeService;
    const VCSML_BridgeHostAPI* bridge =
        VCSML_LegacyOverlayBindHostAPI(&legacy);
    if (!Check(bridge && bridge->abi_version == VCSML_BRIDGE_ABI_VERSION &&
            bridge->size >= offsetof(VCSML_BridgeHostAPI, invoke_service) +
                sizeof(bridge->invoke_service),
            "legacy adapter should receive a valid overlay bridge API"))
        return false;

    VCSML_OverlayHandle handle{};
    if (!Check(VCSML_OverlayRegister(bridge, 42, &handle) != 0,
            "legacy adapter should register an overlay through the host service") ||
        !Check(handle.token == 0xABCDEF1234567890ull &&
            handle.generation == 7 && g_legacy_overlay_probe.calls == 1 &&
            g_legacy_overlay_probe.z_order == 42,
            "legacy overlay wrapper should preserve handle and z-order values"))
        return false;

    g_legacy_overlay_probe.unavailable = true;
    handle = VCSML_OverlayHandle{1, 1, 0};
    if (!Check(VCSML_OverlayRegister(bridge, 5, &handle) == 0,
            "legacy overlay wrapper should propagate an unavailable host service") ||
        !Check(handle.token == 0 && handle.generation == 0,
            "failed legacy overlay registration should clear its output handle"))
        return false;

    VCSML_LegacyHostAPI invalid = legacy;
    invalid.magic = 0;
    if (!Check(VCSML_LegacyOverlayBindHostAPI(&invalid) == nullptr,
            "legacy overlay binding must reject an invalid host API"))
        return false;
    return true;
}

struct EntityTransformInvokeProbe {
    uint32_t calls = 0;
    uint64_t handle = 0;
};
EntityTransformInvokeProbe g_entity_transform_probe{};

uint32_t __cdecl FakeEntityTransformInvokeService(
    uint32_t service_id, uint16_t descriptor_version,
    uint16_t argument_count, const void* arguments, uint32_t arguments_size,
    uint16_t result_count, void* result, uint32_t result_capacity,
    uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (service_id != ServiceEntityGetTransform ||
        descriptor_version != kServiceDescriptorVersion ||
        argument_count != 1 || result_count != 12 ||
        !arguments || !result || !result_size ||
        !ValidateValueSequence(arguments, arguments_size, 1))
        return 0;
    ValueHeader header{};
    std::memcpy(&header, arguments, sizeof(header));
    if (header.field_id != 1 || header.value_type != ValueUInt64 ||
        header.value_size != sizeof(uint64_t) ||
        arguments_size != sizeof(ValueHeader) + sizeof(uint64_t))
        return 0;
    std::memcpy(&g_entity_transform_probe.handle,
        static_cast<const unsigned char*>(arguments) + sizeof(ValueHeader),
        sizeof(uint64_t));
    if (!g_entity_transform_probe.handle) return 0;
    const float values[12] = {
        1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 12.5f, -34.25f, 56.75f
    };
    unsigned char encoded[12 * (sizeof(ValueHeader) + sizeof(float))] = {};
    uint32_t encoded_size = 0;
    for (uint32_t i = 0; i < 12; ++i)
        AppendSchemaTestValue(encoded, encoded_size, i + 1,
            ValueFloat32, &values[i], sizeof(values[i]));
    if (encoded_size > result_capacity) return 0;
    std::memcpy(result, encoded, encoded_size);
    *result_size = encoded_size;
    ++g_entity_transform_probe.calls;
    return 1;
}

bool TestEntityGetTransformApi() {
    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.invoke_service = &FakeEntityTransformInvokeService;
    const uint64_t handle = 0x1234567800000042ull;
    VCSML_EntityTransform transform{};
    g_entity_transform_probe = EntityTransformInvokeProbe{};
    if (!Check(VCSML_EntityGetTransform(&host, handle, &transform) != 0,
            "entity transform API should decode a valid host result") ||
        !Check(g_entity_transform_probe.calls == 1 &&
            g_entity_transform_probe.handle == handle,
            "entity transform API should invoke the expected service and handle") ||
        !Check(transform.basis_right.x == 1.0f &&
            transform.basis_up.y == 1.0f && transform.basis_at.z == 1.0f &&
            transform.position.x == 12.5f &&
            transform.position.y == -34.25f &&
            transform.position.z == 56.75f,
            "entity transform API should decode all twelve matrix values"))
        return false;
    transform.position.x = 5.0f;
    if (!Check(!VCSML_EntityGetTransform(&host, 0, &transform) &&
            transform.position.x == 0.0f && transform.basis_right.x == 0.0f,
            "failed entity transform reads must clear output"))
        return false;
    return true;
}

struct EntityPositionInvokeProbe {
    uint32_t calls = 0;
    uint64_t handle = 0;
};

EntityPositionInvokeProbe g_entity_position_probe{};

uint32_t __cdecl FakeEntityPositionInvokeService(
    uint32_t service_id, uint16_t descriptor_version,
    uint16_t argument_count, const void* arguments, uint32_t arguments_size,
    uint16_t result_count, void* result, uint32_t result_capacity,
    uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (service_id != ServiceEntityGetPosition ||
        descriptor_version != kServiceDescriptorVersion ||
        argument_count != 1 || result_count != 3 ||
        !arguments || !result || !result_size ||
        !ValidateValueSequence(arguments, arguments_size, 1))
        return 0;
    ValueHeader header{};
    std::memcpy(&header, arguments, sizeof(header));
    if (header.field_id != 1 || header.value_type != ValueUInt64 ||
        header.value_size != sizeof(uint64_t) ||
        arguments_size != sizeof(ValueHeader) + sizeof(uint64_t))
        return 0;
    std::memcpy(&g_entity_position_probe.handle,
        static_cast<const unsigned char*>(arguments) + sizeof(ValueHeader),
        sizeof(uint64_t));
    if (!g_entity_position_probe.handle) return 0;

    const float x = 12.5f;
    const float y = -34.25f;
    const float z = 56.75f;
    unsigned char encoded[3 * (sizeof(ValueHeader) + sizeof(float))] = {};
    uint32_t encoded_size = 0;
    AppendSchemaTestValue(encoded, encoded_size, 1, ValueFloat32, &x, sizeof(x));
    AppendSchemaTestValue(encoded, encoded_size, 2, ValueFloat32, &y, sizeof(y));
    AppendSchemaTestValue(encoded, encoded_size, 3, ValueFloat32, &z, sizeof(z));
    if (encoded_size > result_capacity) return 0;
    std::memcpy(result, encoded, encoded_size);
    *result_size = encoded_size;
    ++g_entity_position_probe.calls;
    return 1;
}

bool TestEntityGetPositionApi() {
    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.invoke_service = &FakeEntityPositionInvokeService;

    const uint64_t handle = 0x1234567800000042ull;
    VCSML_EntityVector3 position{};
    g_entity_position_probe = EntityPositionInvokeProbe{};
    if (!Check(VCSML_EntityGetPosition(&host, handle, &position) != 0,
            "entity position API should decode a valid host result") ||
        !Check(g_entity_position_probe.calls == 1 &&
            g_entity_position_probe.handle == handle,
            "entity position API should invoke the expected service and handle") ||
        !Check(position.x == 12.5f && position.y == -34.25f &&
            position.z == 56.75f,
            "entity position API should decode all three float components"))
        return false;

    position = VCSML_EntityVector3{1.0f, 2.0f, 3.0f};
    if (!Check(!VCSML_EntityGetPosition(&host, 0, &position),
            "entity position API must reject a zero handle") ||
        !Check(position.x == 0.0f && position.y == 0.0f &&
            position.z == 0.0f,
            "failed entity position reads must clear output"))
        return false;
    return true;
}

struct EntitySetPositionInvokeProbe {
    uint32_t calls = 0;
    uint64_t handle = 0;
    VCSML_EntityVector3 position{};
};

EntitySetPositionInvokeProbe g_entity_set_position_probe{};

uint32_t __cdecl FakeEntitySetPositionInvokeService(
    uint32_t service_id, uint16_t descriptor_version,
    uint16_t argument_count, const void* arguments, uint32_t arguments_size,
    uint16_t result_count, void* result, uint32_t result_capacity,
    uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (service_id != ServiceEntitySetPosition ||
        descriptor_version != kServiceDescriptorVersion ||
        argument_count != 4 || result_count != 0 ||
        !arguments || result || result_capacity != 0 || !result_size ||
        !ValidateServiceArguments(service_id, arguments, arguments_size))
        return 0;

    const unsigned char* bytes = static_cast<const unsigned char*>(arguments);
    uint32_t offset = 0;
    ValueHeader header{};
    std::memcpy(&header, bytes + offset, sizeof(header));
    offset += sizeof(header);
    if (header.field_id != 1 || header.value_type != ValueUInt64 ||
        header.value_size != sizeof(uint64_t))
        return 0;
    std::memcpy(&g_entity_set_position_probe.handle,
        bytes + offset, sizeof(g_entity_set_position_probe.handle));
    offset += sizeof(g_entity_set_position_probe.handle);
    float* values[3] = {
        &g_entity_set_position_probe.position.x,
        &g_entity_set_position_probe.position.y,
        &g_entity_set_position_probe.position.z
    };
    for (uint32_t i = 0; i < 3; ++i) {
        std::memcpy(&header, bytes + offset, sizeof(header));
        offset += sizeof(header);
        if (header.field_id != i + 2 ||
            header.value_type != ValueFloat32 ||
            header.value_size != sizeof(float))
            return 0;
        std::memcpy(values[i], bytes + offset, sizeof(float));
        offset += sizeof(float);
    }
    if (offset != arguments_size || !g_entity_set_position_probe.handle)
        return 0;
    ++g_entity_set_position_probe.calls;
    return 1;
}

bool TestEntitySetPositionApi() {
    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.invoke_service = &FakeEntitySetPositionInvokeService;
    const uint64_t handle = 0x1234567800000042ull;
    const VCSML_EntityVector3 requested{123.5f, -456.25f, 789.75f};
    g_entity_set_position_probe = {};
    if (!Check(VCSML_EntitySetPosition(&host, handle, &requested) != 0,
            "entity setter should send typed coordinates to the host") ||
        !Check(g_entity_set_position_probe.calls == 1 &&
            g_entity_set_position_probe.handle == handle &&
            g_entity_set_position_probe.position.x == requested.x &&
            g_entity_set_position_probe.position.y == requested.y &&
            g_entity_set_position_probe.position.z == requested.z,
            "entity setter should preserve the opaque handle and all coordinates"))
        return false;
    if (!Check(!VCSML_EntitySetPosition(&host, 0, &requested),
            "entity setter must reject a zero handle"))
        return false;
    return true;
}

struct EntitySetHeadingInvokeProbe {
    uint32_t calls = 0;
    uint64_t handle = 0;
    float heading = 0.0f;
};

EntitySetHeadingInvokeProbe g_entity_set_heading_probe{};

uint32_t __cdecl FakeEntitySetHeadingInvokeService(
    uint32_t service_id, uint16_t descriptor_version,
    uint16_t argument_count, const void* arguments, uint32_t arguments_size,
    uint16_t result_count, void* result, uint32_t result_capacity,
    uint32_t* result_size) {
    if (result_size) *result_size = 0;
    if (service_id != ServiceEntitySetHeading ||
        descriptor_version != kServiceDescriptorVersion ||
        argument_count != 2 || result_count != 0 ||
        !arguments || result || result_capacity != 0 || !result_size ||
        !ValidateServiceArguments(service_id, arguments, arguments_size))
        return 0;

    const unsigned char* bytes = static_cast<const unsigned char*>(arguments);
    uint32_t offset = 0;
    ValueHeader header{};
    std::memcpy(&header, bytes + offset, sizeof(header));
    offset += sizeof(header);
    if (header.field_id != 1 || header.value_type != ValueUInt64 ||
        header.value_size != sizeof(uint64_t))
        return 0;
    std::memcpy(&g_entity_set_heading_probe.handle,
        bytes + offset, sizeof(g_entity_set_heading_probe.handle));
    offset += sizeof(g_entity_set_heading_probe.handle);
    std::memcpy(&header, bytes + offset, sizeof(header));
    offset += sizeof(header);
    if (header.field_id != 2 || header.value_type != ValueFloat32 ||
        header.value_size != sizeof(float))
        return 0;
    std::memcpy(&g_entity_set_heading_probe.heading,
        bytes + offset, sizeof(g_entity_set_heading_probe.heading));
    offset += sizeof(g_entity_set_heading_probe.heading);
    if (offset != arguments_size || !g_entity_set_heading_probe.handle)
        return 0;
    ++g_entity_set_heading_probe.calls;
    return 1;
}

bool TestEntitySetHeadingApi() {
    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.invoke_service = &FakeEntitySetHeadingInvokeService;
    const uint64_t handle = 0x1234567800000043ull;
    const float requested_heading = 2.125f;
    g_entity_set_heading_probe = {};
    if (!Check(VCSML_EntitySetHeading(&host, handle, requested_heading) != 0,
            "entity heading setter should send a typed angle to the host") ||
        !Check(g_entity_set_heading_probe.calls == 1 &&
            g_entity_set_heading_probe.handle == handle &&
            g_entity_set_heading_probe.heading == requested_heading,
            "entity heading setter should preserve the opaque handle and angle"))
        return false;
    if (!Check(!VCSML_EntitySetHeading(&host, 0, requested_heading),
            "entity heading setter must reject a zero handle"))
        return false;
    return true;
}

bool TestServiceSchemas() {
    if (!Check(IsServiceMethod(ServiceWriteModuleMemory) &&
            IsServiceMethod(ServiceOverlayRegister) &&
            IsServiceMethod(ServiceOverlayPollInput) &&
            IsServiceMethod(ServiceOverlaySubmitDrawList) &&
            IsServiceMethod(ServiceEntitySnapshot) &&
            IsServiceMethod(ServiceEntityGetBasicInfo) &&
            IsServiceMethod(ServiceOverlayCreateTexture) &&
            IsServiceMethod(ServiceOverlayWriteTexture) &&
            IsServiceMethod(ServiceOverlayDestroyTexture) &&
            IsServiceMethod(ServiceEntityGetPosition) &&
            IsServiceMethod(ServiceEntityGetTransform) &&
            IsServiceMethod(ServiceEntitySetPosition) &&
            IsServiceMethod(ServiceEntitySetHeading) &&
            !IsServiceMethod(ServiceEntitySetHeading + 1) &&
            IsOverlayServiceMethod(ServiceOverlaySubmitDrawList) &&
            IsOverlayServiceMethod(ServiceOverlayCreateTexture) &&
            IsOverlayServiceMethod(ServiceOverlayWriteTexture) &&
            IsOverlayServiceMethod(ServiceOverlayDestroyTexture) &&
            !IsOverlayServiceMethod(ServiceEntitySnapshot) &&
            IsEntityServiceMethod(ServiceEntitySnapshot) &&
            IsEntityServiceMethod(ServiceEntityGetBasicInfo) &&
            IsEntityServiceMethod(ServiceEntityGetPosition) &&
            IsEntityServiceMethod(ServiceEntityGetTransform) &&
            IsEntityServiceMethod(ServiceEntitySetPosition) &&
            IsEntityServiceMethod(ServiceEntitySetHeading) &&
            !IsEntityServiceMethod(ServiceOverlayRegister) &&
            VCSML_LEGACY_HOST_SERVICE_ENTITY(ServiceEntitySnapshot) ==
                (VCSML_LEGACY_HOST_SERVICE_ENTITY_BASE | ServiceEntitySnapshot),
            "service method range must match the declared service registry"))
        return false;
    if (!Check(FindServiceSchema(ServiceOverlayRegister) != nullptr &&
            FindServiceSchema(ServiceOverlaySetVisible) != nullptr &&
            FindServiceSchema(ServiceOverlaySetInputCapture) != nullptr &&
            FindServiceSchema(ServiceOverlayUnregister) != nullptr &&
            FindServiceSchema(ServiceOverlayPollInput) != nullptr &&
            FindServiceSchema(ServiceOverlaySubmitDrawList) != nullptr &&
            FindServiceSchema(ServiceOverlayCreateTexture) != nullptr &&
            FindServiceSchema(ServiceOverlayWriteTexture) != nullptr &&
            FindServiceSchema(ServiceOverlayDestroyTexture) != nullptr &&
            FindServiceSchema(ServiceEntitySnapshot) != nullptr &&
            FindServiceSchema(ServiceEntityGetBasicInfo) != nullptr &&
            FindServiceSchema(ServiceEntityGetPosition) != nullptr &&
            FindServiceSchema(ServiceEntityGetTransform) != nullptr &&
            FindServiceSchema(ServiceEntitySetPosition) != nullptr &&
            FindServiceSchema(ServiceEntitySetHeading) != nullptr,
            "overlay and entity services must expose typed schemas"))
        return false;

    unsigned char entity_arguments[128] = {};
    uint32_t entity_argument_size = 0;
    const uint32_t entity_cursor = 0;
    const uint32_t entity_page_size = 32;
    AppendSchemaTestValue(entity_arguments, entity_argument_size, 1,
        ValueUInt32, &entity_cursor, sizeof(entity_cursor));
    AppendSchemaTestValue(entity_arguments, entity_argument_size, 2,
        ValueUInt32, &entity_page_size, sizeof(entity_page_size));
    if (!Check(ValidateServiceArguments(ServiceEntitySnapshot,
            entity_arguments, entity_argument_size),
            "entity snapshot schema should accept cursor and page size"))
        return false;

    unsigned char entity_results[128] = {};
    uint32_t entity_result_size = 0;
    const uint32_t entity_next_cursor = 0;
    const uint32_t entity_count = 1;
    unsigned char entity_entry[kEntitySnapshotWireEntrySize] = {};
    AppendSchemaTestValue(entity_results, entity_result_size, 1,
        ValueUInt32, &entity_next_cursor, sizeof(entity_next_cursor));
    AppendSchemaTestValue(entity_results, entity_result_size, 2,
        ValueUInt32, &entity_count, sizeof(entity_count));
    AppendSchemaTestValue(entity_results, entity_result_size, 3,
        ValueBytes, entity_entry, sizeof(entity_entry));
    if (!Check(ValidateServiceResults(ServiceEntitySnapshot,
            entity_results, entity_result_size),
            "entity snapshot result schema should accept a packed handle page"))
        return false;

    const uint64_t entity_handle = 0x1122334455667788ull;
    unsigned char entity_info_arguments[64] = {};
    uint32_t entity_info_argument_size = 0;
    AppendSchemaTestValue(entity_info_arguments, entity_info_argument_size, 1,
        ValueUInt64, &entity_handle, sizeof(entity_handle));
    if (!Check(ValidateServiceArguments(ServiceEntityGetBasicInfo,
            entity_info_arguments, entity_info_argument_size),
            "entity basic-info schema should accept an opaque 64-bit handle"))
        return false;
    unsigned char entity_info_results[64] = {};
    uint32_t entity_info_result_size = 0;
    const uint32_t entity_kind = VCSML_ENTITY_KIND_ENTITY;
    const int32_t entity_model = 321;
    AppendSchemaTestValue(entity_info_results, entity_info_result_size, 1,
        ValueUInt32, &entity_kind, sizeof(entity_kind));
    AppendSchemaTestValue(entity_info_results, entity_info_result_size, 2,
        ValueInt32, &entity_model, sizeof(entity_model));
    if (!Check(ValidateServiceResults(ServiceEntityGetBasicInfo,
            entity_info_results, entity_info_result_size),
            "entity basic-info schema should accept kind and model index"))
        return false;

    unsigned char set_position_arguments[
        4 * sizeof(ValueHeader) + sizeof(uint64_t) + 3 * sizeof(float)] = {};
    uint32_t set_position_argument_size = 0;
    const uint64_t set_position_handle = 0x1122334455667788ull;
    const float set_position_values[3] = {1.5f, -2.5f, 3.5f};
    AppendSchemaTestValue(set_position_arguments, set_position_argument_size, 1,
        ValueUInt64, &set_position_handle, sizeof(set_position_handle));
    for (uint32_t i = 0; i < 3; ++i)
        AppendSchemaTestValue(set_position_arguments, set_position_argument_size,
            i + 2, ValueFloat32, &set_position_values[i],
            sizeof(set_position_values[i]));
    if (!Check(ValidateServiceArguments(ServiceEntitySetPosition,
            set_position_arguments, set_position_argument_size) &&
            ValidateServiceResults(ServiceEntitySetPosition, nullptr, 0),
            "entity set-position schema should accept a handle and three float coordinates with no result payload"))
        return false;

    unsigned char set_heading_arguments[
        2 * sizeof(ValueHeader) + sizeof(uint64_t) + sizeof(float)] = {};
    uint32_t set_heading_argument_size = 0;
    const uint64_t set_heading_handle = 0x8877665544332211ull;
    const float set_heading_value = -0.75f;
    AppendSchemaTestValue(set_heading_arguments, set_heading_argument_size, 1,
        ValueUInt64, &set_heading_handle, sizeof(set_heading_handle));
    AppendSchemaTestValue(set_heading_arguments, set_heading_argument_size, 2,
        ValueFloat32, &set_heading_value, sizeof(set_heading_value));
    if (!Check(ValidateServiceArguments(ServiceEntitySetHeading,
            set_heading_arguments, set_heading_argument_size) &&
            ValidateServiceResults(ServiceEntitySetHeading, nullptr, 0),
            "entity set-heading schema should accept a handle and one float angle with no result payload"))
        return false;

    const uint64_t address = 0x123456789ABCDEF0ull;
    const uint32_t size = 8;
    unsigned char arguments[128] = {};
    uint32_t argument_size = 0;
    AppendSchemaTestValue(arguments, argument_size, 1, ValueUInt64,
        &address, sizeof(address));
    AppendSchemaTestValue(arguments, argument_size, 2, ValueUInt32,
        &size, sizeof(size));
    if (!Check(ValidateServiceArguments(ServiceReadProcessMemory,
            arguments, argument_size),
            "read-process-memory schema should accept UInt64 address and UInt32 size"))
        return false;

    ValueHeader invalid_header{};
    std::memcpy(&invalid_header, arguments + sizeof(ValueHeader) + sizeof(address),
        sizeof(invalid_header));
    invalid_header.value_type = ValueUInt64;
    std::memcpy(arguments + sizeof(ValueHeader) + sizeof(address),
        &invalid_header, sizeof(invalid_header));
    if (!Check(!ValidateServiceArguments(ServiceReadProcessMemory,
            arguments, argument_size),
            "read-process-memory schema must reject mismatched field types"))
        return false;

    unsigned char write_arguments[128] = {};
    uint32_t write_argument_size = 0;
    const char path[] = "mod.ini";
    const unsigned char bytes[] = {1, 2, 3};
    AppendSchemaTestValue(write_arguments, write_argument_size, 1, ValueUtf8,
        path, static_cast<uint32_t>(sizeof(path) - 1));
    AppendSchemaTestValue(write_arguments, write_argument_size, 2, ValueBytes,
        bytes, static_cast<uint32_t>(sizeof(bytes)));
    if (!Check(ValidateServiceArguments(ServiceWriteModuleFile,
            write_arguments, write_argument_size),
            "module-file write schema should accept UTF-8 path and byte payload"))
        return false;

    std::memcpy(&invalid_header,
        write_arguments + sizeof(ValueHeader) + sizeof(path) - 1,
        sizeof(invalid_header));
    invalid_header.field_id = 1;
    std::memcpy(write_arguments + sizeof(ValueHeader) + sizeof(path) - 1,
        &invalid_header, sizeof(invalid_header));
    if (!Check(!ValidateServiceArguments(ServiceWriteModuleFile,
            write_arguments, write_argument_size),
            "service schema must reject duplicate or out-of-order field IDs"))
        return false;

    unsigned char module_info_result[
        2u * (sizeof(ValueHeader) + sizeof(uint64_t))] = {};
    uint32_t result_size = 0;
    const uint64_t image_base = 0x140000000ull;
    const uint64_t image_size = 0x200000ull;
    AppendSchemaTestValue(module_info_result, result_size, 1, ValueUInt64,
        &image_base, sizeof(image_base));
    AppendSchemaTestValue(module_info_result, result_size, 2, ValueUInt64,
        &image_size, sizeof(image_size));
    if (!Check(ValidateServiceResults(ServiceGetMainModuleInfo,
            module_info_result, result_size),
            "main-module result schema should accept two UInt64 fields"))
        return false;

    invalid_header = {};
    std::memcpy(&invalid_header, module_info_result, sizeof(invalid_header));
    invalid_header.value_type = ValueUInt32;
    std::memcpy(module_info_result, &invalid_header, sizeof(invalid_header));
    if (!Check(!ValidateServiceResults(ServiceGetMainModuleInfo,
            module_info_result, result_size),
            "main-module result schema must reject architecture-dependent field types"))
        return false;

    uint32_t written = 3;
    unsigned char write_result[sizeof(ValueHeader) + sizeof(uint32_t)] = {};
    uint32_t write_result_size = 0;
    AppendSchemaTestValue(write_result, write_result_size, 1, ValueUInt32,
        &written, sizeof(written));
    if (!Check(ValidateServiceResults(ServiceWriteModuleFile,
            write_result, write_result_size),
            "module-file write result schema should accept UInt32 byte count"))
        return false;

    if (!Check(!ValidateServiceArguments(ServiceGetMainModuleInfo,
            arguments, argument_size),
            "zero-argument service schema must reject unexpected arguments"))
        return false;
    return true;
}


bool BuildSchemaTestSequence(
    const ValueFieldSchema* fields, uint16_t count,
    std::vector<unsigned char>& output) {
    output.clear();
    if (count != 0 && !fields) return false;
    for (uint16_t i = 0; i < count; ++i) {
        const ValueFieldSchema& field = fields[i];
        const uint32_t value_size = field.min_size;
        std::vector<unsigned char> value(value_size, 0);
        if (field.value_type == ValueUtf8)
            std::fill(value.begin(), value.end(), static_cast<unsigned char>('x'));

        ValueHeader header{};
        header.field_id = static_cast<uint32_t>(i) + 1;
        header.value_type = field.value_type;
        header.flags = ValueFlagNone;
        header.value_size = value_size;
        const unsigned char* header_bytes =
            reinterpret_cast<const unsigned char*>(&header);
        output.insert(output.end(), header_bytes,
            header_bytes + sizeof(header));
        output.insert(output.end(), value.begin(), value.end());
    }
    return true;
}

bool TestEveryRegisteredServiceSchema() {
    for (const ServiceSchemaDescriptor& schema : kServiceSchemas) {
        std::vector<unsigned char> arguments;
        if (!BuildSchemaTestSequence(schema.argument_fields,
                schema.argument_count, arguments) ||
            !Check(ValidateServiceArguments(schema.service_id,
                    arguments.empty() ? nullptr : arguments.data(),
                    static_cast<uint32_t>(arguments.size())),
                "registered service must accept a sequence matching its argument descriptor"))
            return false;

        std::vector<unsigned char> results;
        if (!BuildSchemaTestSequence(schema.result_fields,
                schema.result_count, results) ||
            !Check(ValidateServiceResults(schema.service_id,
                    results.empty() ? nullptr : results.data(),
                    static_cast<uint32_t>(results.size())),
                "registered service must accept a sequence matching its result descriptor"))
            return false;

        if (schema.argument_count != 0) {
            std::vector<unsigned char> invalid = arguments;
            ValueHeader first{};
            std::memcpy(&first, invalid.data(), sizeof(first));
            first.flags = ValueFlagOptional;
            std::memcpy(invalid.data(), &first, sizeof(first));
            if (!Check(!ValidateServiceArguments(schema.service_id,
                    invalid.data(), static_cast<uint32_t>(invalid.size())),
                    "registered service must reject unsupported argument flags"))
                return false;
            invalid = arguments;
            invalid.pop_back();
            if (!Check(!ValidateServiceArguments(schema.service_id,
                    invalid.data(), static_cast<uint32_t>(invalid.size())),
                    "registered service must reject truncated argument values"))
                return false;
        }

        if (schema.result_count != 0) {
            std::vector<unsigned char> invalid = results;
            ValueHeader first{};
            std::memcpy(&first, invalid.data(), sizeof(first));
            first.value_type = first.value_type == ValueUInt32
                ? ValueUInt64 : ValueUInt32;
            std::memcpy(invalid.data(), &first, sizeof(first));
            if (!Check(!ValidateServiceResults(schema.service_id,
                    invalid.data(), static_cast<uint32_t>(invalid.size())),
                    "registered service must reject result type mismatches"))
                return false;
            invalid = results;
            invalid.pop_back();
            if (!Check(!ValidateServiceResults(schema.service_id,
                    invalid.data(), static_cast<uint32_t>(invalid.size())),
                    "registered service must reject truncated result values"))
                return false;
        }
    }
    return true;
}

bool TestTypedValues() {
    unsigned char buffer[sizeof(ValueHeader) + 4 +
                         sizeof(ValueHeader) + 3] = {};
    ValueHeader first{};
    first.field_id = 1;
    first.value_type = ValueUInt32;
    first.value_size = 4;
    ValueHeader second{};
    second.field_id = 2;
    second.value_type = ValueUtf8;
    second.flags = ValueFlagOptional;
    second.value_size = 3;

    std::memcpy(buffer, &first, sizeof(first));
    const uint32_t number = 42;
    std::memcpy(buffer + sizeof(first), &number, sizeof(number));
    std::memcpy(buffer + sizeof(first) + 4, &second, sizeof(second));
    std::memcpy(buffer + sizeof(first) + 4 + sizeof(second), "vcs", 3);

    if (!Check(ValidateValueSequence(buffer, sizeof(buffer), 2),
            "well-formed typed values should pass")) return false;
    if (!Check(!ValidateValueSequence(buffer, sizeof(buffer) - 1, 2),
            "truncated typed value must be rejected")) return false;
    if (!Check(!ValidateValueSequence(buffer, sizeof(buffer), 1),
            "unexpected value count must be rejected")) return false;

    second.field_id = 0;
    std::memcpy(buffer + sizeof(first) + 4, &second, sizeof(second));
    if (!Check(!ValidateValueSequence(buffer, sizeof(buffer), 2),
            "field ID zero must be rejected")) return false;

    second.field_id = 2;
    second.value_type = ValueInvalid;
    std::memcpy(buffer + sizeof(first) + 4, &second, sizeof(second));
    if (!Check(!ValidateValueSequence(buffer, sizeof(buffer), 2),
            "invalid typed-value kinds must be rejected")) return false;

    second.value_type = static_cast<uint16_t>(ValueOpaqueToken + 1);
    std::memcpy(buffer + sizeof(first) + 4, &second, sizeof(second));
    if (!Check(!ValidateValueSequence(buffer, sizeof(buffer), 2),
            "unknown typed-value kinds must be rejected")) return false;

    second.value_type = ValueUtf8;
    second.flags = 0x8000u;
    std::memcpy(buffer + sizeof(first) + 4, &second, sizeof(second));
    if (!Check(!ValidateValueSequence(buffer, sizeof(buffer), 2),
            "unknown typed-value flags must be rejected")) return false;

    second.flags = ValueFlagOptional;
    second.value_size = 4;
    std::memcpy(buffer + sizeof(first) + 4, &second, sizeof(second));
    if (!Check(!ValidateValueSequence(buffer, sizeof(buffer), 2),
            "typed-value lengths beyond the remaining payload must be rejected"))
        return false;

    if (!Check(!ValidateValueSequence(buffer, sizeof(ValueHeader) - 1, 1),
            "truncated typed-value headers must be rejected")) return false;
    if (!Check(!ValidateValueSequence(nullptr, 1, 1),
            "non-empty typed-value sequences require a data buffer")) return false;

    return true;
}

} // namespace

static_assert(sizeof(void*) == 4 || sizeof(void*) == 8,
    "RPC v2 tests require a supported pointer width");

int main() {
    if (!TestNegotiation() || !TestHeaderValidation() ||
        !TestTypedValues() || !TestEntityGetPositionApi() ||
        !TestEntitySetPositionApi() || !TestEntitySetHeadingApi() ||
        !TestEntityGetTransformApi() ||
        !TestEntityEnumerateApi() || !TestLegacyOverlayHostAdapter() ||
        !TestLegacyEntityHostAdapter() || !TestServiceSchemas() ||
        !TestEveryRegisteredServiceSchema() || !TestServiceCallPrefix() ||
        !TestCallbackWireContract() || !TestHookWireContract())
        return 1;
    std::puts("VCS x86 bridge RPC v2 protocol tests passed.");
    return 0;
}
