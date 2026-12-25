#pragma once
#include <stdint.h>
#include <stddef.h>

namespace modloader {
namespace vcs_legacy_plugin {

static const uint32_t kMagic = 0x31504C4Du;
static const uint16_t kMajorVersion = 1u;
static const uint16_t kMinorVersion = 1u;
static const uint32_t kMaxPayloadBytes = 1024u * 1024u;
static const uint32_t kMaxPathBytes = 32768u;
static const uint32_t kMaxTextBytes = 4096u;
static const uint32_t kMaxExtensionCount = 256u;
static const uint32_t kMaxExtensionBytes = 64u * 1024u;

enum MessageKind : uint16_t {
    MessageHello = 1, MessageRequest = 2, MessageResponse = 3,
    MessageEvent = 4, MessageError = 5
};

enum Operation : uint32_t {
    OperationLoadPlugin = 1,
    OperationUnloadPlugin = 2,
    OperationStartup = 3,
    OperationShutdown = 4,
    OperationGetBehaviour = 5,
    OperationInstallFile = 6,
    OperationReinstallFile = 7,
    OperationUninstallFile = 8,
    OperationUpdate = 9,
    OperationSetGameState = 10,
    // Worker-to-host call used by explicit x86 compatibility adapters.
    OperationInvokeHostService = 11,
    OperationSetPriority = 12,
    OperationGetMetadata = 13
};

enum HostServiceStatus : uint32_t {
    HostServiceStatusSuccess = 0,
    HostServiceStatusUnavailable = 1,
    HostServiceStatusFailed = 2,
    HostServiceStatusBufferTooSmall = 3,
    HostServiceStatusInvalidArgument = 4,
    HostServiceStatusTransportFailure = 5
};

enum Status : uint32_t {
    StatusSuccess = 0,
    StatusInvalidMessage = 1,
    StatusUnsupportedVersion = 2,
    StatusPluginLoadFailed = 3,
    StatusMissingExport = 4,
    StatusPluginRejected = 5,
    StatusCallbackFailed = 6,
    StatusOutOfMemory = 7
};

enum FileFlags : uint32_t { FileFlagDirectory = 1u << 0 };
enum PluginCallbackFlags : uint32_t {
    CallbackGetAuthor = 1u << 0, CallbackGetVersion = 1u << 1,
    CallbackStartup = 1u << 2, CallbackShutdown = 1u << 3,
    CallbackGetBehaviour = 1u << 4, CallbackInstallFile = 1u << 5,
    CallbackReinstallFile = 1u << 6, CallbackUninstallFile = 1u << 7,
    CallbackUpdate = 1u << 8
};
enum PluginMetadataFlags : uint32_t {
    PluginMetadataFlagVersionIsNull = 1u << 0,
    PluginMetadataFlagAuthorIsNull = 1u << 1
};
static const uint32_t kKnownFileFlags = FileFlagDirectory;
static const uint32_t kKnownPluginMetadataFlags =
    PluginMetadataFlagVersionIsNull | PluginMetadataFlagAuthorIsNull;

#pragma pack(push, 1)
struct MessageHeader {
    uint32_t magic;
    uint16_t major;
    uint16_t minor;
    uint16_t kind;
    uint16_t header_size;
    uint32_t payload_size;
    uint64_t request_id;
};

struct HelloPayload {
    uint8_t loader_major;
    uint8_t loader_minor;
    uint8_t loader_revision;
    uint8_t process_architecture;
    uint32_t capabilities;
};

struct RequestPayload {
    uint32_t operation;
    uint32_t flags;
    uint64_t plugin_id;
    uint32_t file_record_size;
    uint32_t trailing_data_size;
};

struct FileRecord {
    uint32_t flags;
    uint32_t path_size;
    uint32_t mod_relative_offset;
    uint32_t filename_offset;
    uint32_t extension_offset;
    uint32_t hash;
    uint64_t mod_id;
    uint32_t mod_priority;
    uint32_t reserved2;
    uint64_t file_size;
    uint64_t file_time;
    uint64_t behaviour;
};

struct CallbackResult {
    uint32_t status;
    int32_t callback_result;
    uint64_t behaviour;
};

struct GameStateRecord {
    uint8_t has_game_started;
    uint8_t has_game_loaded;
};

struct HostServiceRequest {
    uint32_t service_id;
    uint32_t input_size;
    uint32_t output_capacity;
    uint32_t reserved;
};

struct HostServiceResponse {
    uint32_t status;
    uint32_t output_size;
};

struct PluginInfoPrefix {
    uint8_t major;
    uint8_t minor;
    uint8_t revision;
    uint8_t reserved;
    int32_t priority;
    uint32_t callback_flags;
    uint32_t name_size;
    uint32_t author_size;
    uint32_t version_size;
    uint32_t extension_count;
    uint32_t extension_bytes;
};

struct PluginMetadataPrefix {
    int32_t priority;
    uint32_t version_size;
    uint32_t author_size;
    uint32_t flags;
    uint32_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(MessageHeader) == 24, "legacy plugin message header ABI mismatch");
static_assert(sizeof(HelloPayload) == 8, "legacy plugin hello ABI mismatch");
static_assert(sizeof(RequestPayload) == 24, "legacy plugin request ABI mismatch");
static_assert(sizeof(FileRecord) == 64, "legacy plugin file record ABI mismatch");
static_assert(sizeof(CallbackResult) == 16, "legacy plugin callback result ABI mismatch");
static_assert(sizeof(GameStateRecord) == 2, "legacy plugin game-state ABI mismatch");
static_assert(sizeof(HostServiceRequest) == 16, "legacy host-service request ABI mismatch");
static_assert(sizeof(HostServiceResponse) == 8, "legacy host-service response ABI mismatch");
static_assert(sizeof(PluginInfoPrefix) == 32, "legacy plugin info prefix ABI mismatch");
static_assert(sizeof(PluginMetadataPrefix) == 20, "legacy plugin metadata prefix ABI mismatch");

inline bool IsKnownKind(uint16_t kind) {
    return kind >= MessageHello && kind <= MessageError;
}
inline bool ValidateHeader(const MessageHeader& header) {
    if (header.magic != kMagic || header.major != kMajorVersion ||
        header.minor > kMinorVersion || header.header_size != sizeof(MessageHeader) ||
        header.payload_size > kMaxPayloadBytes || !IsKnownKind(header.kind))
        return false;
    if ((header.kind == MessageRequest || header.kind == MessageResponse) &&
        header.request_id == 0) return false;
    if ((header.kind == MessageHello || header.kind == MessageEvent ||
         header.kind == MessageError) && header.request_id != 0) return false;
    return true;
}
inline bool ValidateFileRecord(const FileRecord& file, uint32_t trailing_bytes) {
    if ((file.flags & ~kKnownFileFlags) != 0 || file.reserved2 != 0 ||
        file.path_size == 0 || file.path_size > kMaxPathBytes ||
        file.path_size != trailing_bytes) return false;
    if (file.mod_relative_offset > file.path_size ||
        file.filename_offset > file.path_size ||
        file.extension_offset > file.path_size) return false;
    if (file.filename_offset < file.mod_relative_offset ||
        file.extension_offset < file.filename_offset) return false;
    return true;
}
inline bool ValidateRequest(const RequestPayload& request, uint32_t payload_size) {
    if (request.operation < OperationLoadPlugin ||
        request.operation > OperationGetMetadata) return false;
    if (request.operation == OperationLoadPlugin) {
        return request.flags == 0 && request.plugin_id == 0 &&
            request.file_record_size == 0 && request.trailing_data_size > 0 &&
            request.trailing_data_size <= kMaxPathBytes &&
            sizeof(RequestPayload) + request.trailing_data_size == payload_size;
    }
    if (request.plugin_id == 0) return false;
    if (request.operation == OperationSetPriority) {
        return request.flags == 0 && request.file_record_size == 0 &&
            request.trailing_data_size == sizeof(int32_t) &&
            sizeof(RequestPayload) + request.trailing_data_size == payload_size;
    }
    if (request.operation == OperationGetMetadata) {
        return request.flags == 0 && request.file_record_size == 0 &&
            request.trailing_data_size == 0 && sizeof(RequestPayload) == payload_size;
    }
    if (request.flags != 0) return false;
    if (request.operation == OperationSetGameState) {
        return request.file_record_size == 0 &&
            request.trailing_data_size == sizeof(GameStateRecord) &&
            sizeof(RequestPayload) + request.trailing_data_size == payload_size;
    }
    if (request.operation == OperationInvokeHostService) {
        return request.file_record_size == 0 &&
            request.trailing_data_size >= sizeof(HostServiceRequest) &&
            request.trailing_data_size <= kMaxPayloadBytes - sizeof(RequestPayload) &&
            sizeof(RequestPayload) + request.trailing_data_size == payload_size;
    }
    if (request.operation >= OperationGetBehaviour &&
        request.operation <= OperationUninstallFile) {
        return request.file_record_size == sizeof(FileRecord) &&
            request.trailing_data_size > 0 && request.trailing_data_size <= kMaxPathBytes &&
            sizeof(RequestPayload) + request.file_record_size +
                request.trailing_data_size == payload_size;
    }
    return request.file_record_size == 0 && request.trailing_data_size == 0 &&
        sizeof(RequestPayload) == payload_size;
}
inline bool ValidatePluginInfo(const PluginInfoPrefix& info) {
    if (info.reserved != 0 || info.name_size > kMaxTextBytes ||
        info.author_size > kMaxTextBytes || info.version_size > kMaxTextBytes ||
        info.extension_count > kMaxExtensionCount ||
        info.extension_bytes > kMaxExtensionBytes) return false;
    return true;
}
inline bool ValidatePluginMetadata(const PluginMetadataPrefix& metadata) {
    if (metadata.reserved != 0 ||
        (metadata.flags & ~kKnownPluginMetadataFlags) != 0 ||
        metadata.version_size > kMaxTextBytes ||
        metadata.author_size > kMaxTextBytes) return false;
    return true;
}

} // namespace vcs_legacy_plugin
} // namespace modloader
