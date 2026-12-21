#include <modloader/vcs_bridge/rpc_protocol.hpp>

#include <cstdio>
#include <cstring>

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
    if (!Check(ValidateHookRegistration(inline_request, inline_names,
            static_cast<uint32_t>(sizeof(inline_names) - 1)),
            "valid inline hook descriptor should pass")) return false;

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

    HookRegistrationRequest invalid = request;
    invalid.hook_kind = HookKindInline;
    if (!Check(!ValidateHookRegistration(invalid, iat_names,
            static_cast<uint32_t>(sizeof(iat_names) - 1)),
            "inline hook must not carry an imported-module name")) return false;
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

    return true;
}

} // namespace

static_assert(sizeof(void*) == 4 || sizeof(void*) == 8,
    "RPC v2 tests require a supported pointer width");

int main() {
    if (!TestNegotiation() || !TestHeaderValidation() ||
        !TestTypedValues() || !TestServiceCallPrefix() ||
        !TestCallbackWireContract() || !TestHookWireContract())
        return 1;
    std::puts("VCS x86 bridge RPC v2 protocol tests passed.");
    return 0;
}
