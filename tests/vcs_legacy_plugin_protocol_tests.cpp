#include <modloader/vcs_bridge/legacy_plugin_protocol.hpp>
#include <cstdio>

using namespace modloader::vcs_legacy_plugin;

static int Fail(const char* message) {
    std::fprintf(stderr, "legacy plugin protocol test failed: %s\n", message);
    return 1;
}
int main() {
    MessageHeader header{};
    header.magic = kMagic;
    header.major = kMajorVersion;
    header.minor = kMinorVersion;
    header.kind = MessageRequest;
    header.header_size = sizeof(MessageHeader);
    header.payload_size = sizeof(RequestPayload);
    header.request_id = 1;
    if (!ValidateHeader(header)) return Fail("valid request header rejected");
    header.request_id = 0;
    if (ValidateHeader(header)) return Fail("zero request ID accepted");
    header.request_id = 1;
    header.payload_size = kMaxPayloadBytes + 1;
    if (ValidateHeader(header)) return Fail("oversized payload accepted");

    RequestPayload load{};
    load.operation = OperationLoadPlugin;
    load.trailing_data_size = 12;
    if (!ValidateRequest(load, sizeof(RequestPayload) + 12))
        return Fail("valid plugin-load request rejected");
    load.plugin_id = 1;
    if (ValidateRequest(load, sizeof(RequestPayload) + 12))
        return Fail("plugin-load request with a nonzero plugin ID accepted");

    RequestPayload request{};
    request.operation = OperationGetBehaviour;
    request.plugin_id = 1;
    request.file_record_size = sizeof(FileRecord);
    request.trailing_data_size = 12;
    if (!ValidateRequest(request,
            sizeof(RequestPayload) + sizeof(FileRecord) + 12))
        return Fail("valid file callback request rejected");
    request.plugin_id = 0;
    if (ValidateRequest(request,
            sizeof(RequestPayload) + sizeof(FileRecord) + 12))
        return Fail("file callback without a plugin ID accepted");
    request.operation = 0xFFFFFFFFu;
    request.plugin_id = 1;
    if (ValidateRequest(request,
            sizeof(RequestPayload) + sizeof(FileRecord) + 12))
        return Fail("unknown operation accepted");

    RequestPayload setPriority{};
    setPriority.operation = OperationSetPriority;
    setPriority.plugin_id = 1;
    setPriority.trailing_data_size = sizeof(int32_t);
    if (!ValidateRequest(setPriority, sizeof(RequestPayload) + sizeof(int32_t)))
        return Fail("valid original-core priority synchronization request rejected");
    setPriority.trailing_data_size = sizeof(int32_t) - 1;
    if (ValidateRequest(setPriority, sizeof(RequestPayload) + sizeof(int32_t) - 1))
        return Fail("truncated original-core priority synchronization request accepted");

    RequestPayload getMetadata{};
    getMetadata.operation = OperationGetMetadata;
    getMetadata.plugin_id = 1;
    if (!ValidateRequest(getMetadata, sizeof(RequestPayload)))
        return Fail("valid deferred plugin metadata request rejected");
    getMetadata.trailing_data_size = 1;
    if (ValidateRequest(getMetadata, sizeof(RequestPayload) + 1))
        return Fail("deferred plugin metadata request with unexpected payload accepted");

    FileRecord file{};
    file.path_size = 12;
    file.hash = 0x12345678u;
    file.mod_relative_offset = 4;
    file.filename_offset = 8;
    file.extension_offset = 11;
    if (!ValidateFileRecord(file, 12))
        return Fail("valid file record rejected");
    file.filename_offset = 3;
    if (ValidateFileRecord(file, 12))
        return Fail("filename before mod-relative path accepted");

    PluginInfoPrefix info{};
    info.name_size = 10;
    info.author_size = 20;
    info.version_size = 4;
    info.extension_count = 2;
    info.extension_bytes = 16;
    info.callback_flags = CallbackStartup | CallbackShutdown |
        CallbackGetBehaviour | CallbackInstallFile | CallbackUpdate;
    if (!ValidatePluginInfo(info))
        return Fail("valid plugin metadata rejected");
    if ((info.callback_flags & CallbackGetBehaviour) == 0)
        return Fail("plugin callback flags were not retained");
    info.extension_count = kMaxExtensionCount + 1;
    if (ValidatePluginInfo(info))
        return Fail("excessive extension count accepted");

    PluginMetadataPrefix pluginMetadata{};
    pluginMetadata.priority = 50;
    pluginMetadata.version_size = 3;
    pluginMetadata.author_size = 4;
    if (!ValidatePluginMetadata(pluginMetadata))
        return Fail("valid deferred plugin metadata response rejected");
    pluginMetadata.flags = 0x80000000u;
    if (ValidatePluginMetadata(pluginMetadata))
        return Fail("unknown deferred plugin metadata flags accepted");


    std::puts("legacy original Mod Loader plugin wire ABI tests passed");
    return 0;
}
