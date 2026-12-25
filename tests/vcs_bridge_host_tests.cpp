#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <Windows.h>
#include <modloader/vcs_bridge/bridge_protocol.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>
#include <modloader/vcs_bridge/entity_api.hpp>
#include <modloader/vcs_bridge/overlay_draw_list.hpp>
#include <modloader/vcs_bridge/overlay_api.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace vcsml_bridge;

bool ReadExact(HANDLE pipe, void* data, DWORD size) {
    auto* cursor = static_cast<unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!ReadFile(pipe, cursor + total, size - total, &read, nullptr) || read == 0)
            return false;
        total += read;
    }
    return true;
}

bool WriteExact(HANDLE pipe, const void* data, DWORD size) {
    const auto* cursor = static_cast<const unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD written = 0;
        if (!WriteFile(pipe, cursor + total, size - total, &written, nullptr) || written == 0)
            return false;
        total += written;
    }
    return true;
}

bool Respond(HANDLE pipe, const MessageHeader& request,
             const void* payload, DWORD size) {
    MessageHeader response{};
    response.magic = kMagic;
    response.version = kVersion;
    response.type = request.type | kResponseBit;
    response.payload_size = size;
    response.request_id = request.request_id;
    return WriteExact(pipe, &response, sizeof(response)) &&
        (size == 0 || WriteExact(pipe, payload, size));
}

bool RespondRpc(HANDLE pipe, const vcsml_bridge::rpc::MessageHeader& request,
                const void* payload, DWORD size) {
    vcsml_bridge::rpc::ResponsePrefix prefix{};
    prefix.status = vcsml_bridge::rpc::StatusSuccess;
    // Semantic service responses must identify the result schema. The x86
    // worker validates this before completing the pending RPC request.
    if (vcsml_bridge::rpc::IsServiceMethod(request.method_id)) {
        prefix.result_schema_id = request.method_id;
        prefix.result_schema_version =
            vcsml_bridge::rpc::kServiceDescriptorVersion;
    }
    std::vector<unsigned char> encoded(sizeof(prefix) + size);
    std::memcpy(encoded.data(), &prefix, sizeof(prefix));
    if (size) std::memcpy(encoded.data() + sizeof(prefix), payload, size);

    vcsml_bridge::rpc::MessageHeader response{};
    response.magic = vcsml_bridge::rpc::kMagic;
    response.major = vcsml_bridge::rpc::kMajorVersion;
    response.minor = vcsml_bridge::rpc::kMinorVersion;
    response.header_size = static_cast<uint32_t>(sizeof(response));
    response.message_kind = vcsml_bridge::rpc::Response;
    response.payload_size = static_cast<uint32_t>(encoded.size());
    response.request_id = request.request_id;
    response.method_id = request.method_id;
    return WriteExact(pipe, &response, sizeof(response)) &&
        WriteExact(pipe, encoded.data(), static_cast<DWORD>(encoded.size()));
}

bool GetImageInfo(HMODULE module, MainModuleInfo& info) {
    if (!module) return false;
    const auto* base = reinterpret_cast<const unsigned char*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) ||
        static_cast<size_t>(dos->e_lfanew) > 0x100000)
        return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->OptionalHeader.SizeOfImage == 0)
        return false;
    info.base_address = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(base));
    info.image_size = nt->OptionalHeader.SizeOfImage;
    return true;
}

bool GetMainImageInfo(MainModuleInfo& info) {
    return GetImageInfo(GetModuleHandleA(nullptr), info);
}

bool GetLoadedModuleInfo(const char* name, MainModuleInfo& info) {
    return name && name[0] && GetImageInfo(GetModuleHandleA(name), info);
}

bool ValidateMainRange(const MainModuleInfo& info, uint64_t address, uint32_t size) {
    if (!size || address < info.base_address ||
        info.image_size > UINT64_MAX - info.base_address)
        return false;
    const uint64_t end = info.base_address + info.image_size;
    return address < end && size <= end - address;
}

bool ValidateLoadedModuleRange(uint64_t module_base, uint64_t address, uint32_t size) {
    if (!module_base || module_base > static_cast<uint64_t>(UINTPTR_MAX)) return false;
    HMODULE module = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(module_base));
    HMODULE verified = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(module), &verified) || verified != module)
        return false;
    MainModuleInfo info{};
    return GetImageInfo(module, info) && info.base_address == module_base &&
        ValidateMainRange(info, address, size);
}


bool ValidateUserProcessRange(uint64_t address, uint32_t size) {
    if (!size || address > static_cast<uint64_t>(UINTPTR_MAX) ||
        address > UINT64_MAX - (static_cast<uint64_t>(size) - 1))
        return false;
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const uint64_t minimum = static_cast<uint64_t>(
        reinterpret_cast<uintptr_t>(system_info.lpMinimumApplicationAddress));
    const uint64_t maximum = static_cast<uint64_t>(
        reinterpret_cast<uintptr_t>(system_info.lpMaximumApplicationAddress));
    return address >= minimum && address + size - 1 <= maximum;
}

bool ValidateCommittedRange(uint64_t address, uint32_t size, bool single_region) {
    if (!size || address > UINT64_MAX - size) return false;
    const uint64_t end = address + size;
    uint64_t cursor = address;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION memory{};
        if (VirtualQuery(reinterpret_cast<const void*>(static_cast<uintptr_t>(cursor)),
                         &memory, sizeof(memory)) != sizeof(memory) ||
            memory.State != MEM_COMMIT ||
            (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
            return false;
        const uint64_t region_start =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(memory.BaseAddress));
        if (memory.RegionSize > UINT64_MAX - region_start) return false;
        const uint64_t region_end = region_start + memory.RegionSize;
        if (cursor < region_start || cursor >= region_end ||
            (single_region && end > region_end))
            return false;
        cursor = (std::min)(end, region_end);
    }
    return true;
}

std::string FullPath(const char* path) {
    char buffer[MAX_PATH] = {};
    const DWORD length = GetFullPathNameA(path, MAX_PATH, buffer, nullptr);
    return length && length < MAX_PATH ? std::string(buffer, length) : std::string();
}

std::string Quote(const std::string& value) {
    return "\"" + value + "\"";
}

bool ReadTypedServiceField(
    const void* data, uint32_t data_size, uint16_t expected_count,
    uint32_t field_id, uint16_t value_type,
    const unsigned char*& value, uint32_t& value_size) {
    value = nullptr;
    value_size = 0;
    if (!vcsml_bridge::rpc::ValidateValueSequence(
            data, data_size, expected_count))
        return false;
    const auto* bytes = static_cast<const unsigned char*>(data);
    uint32_t offset = 0;
    uint32_t expected_field = 1;
    while (offset < data_size) {
        vcsml_bridge::rpc::ValueHeader header{};
        std::memcpy(&header, bytes + offset, sizeof(header));
        offset += static_cast<uint32_t>(sizeof(header));
        if (header.field_id != expected_field++ ||
            header.flags != vcsml_bridge::rpc::ValueFlagNone ||
            header.value_size > data_size - offset)
            return false;
        if (header.field_id == field_id) {
            if (header.value_type != value_type) return false;
            value = bytes + offset;
            value_size = header.value_size;
        }
        offset += header.value_size;
    }
    return value != nullptr;
}

bool ReadTypedServiceUInt64(
    const void* data, uint32_t data_size, uint16_t count,
    uint32_t field_id, uint64_t& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadTypedServiceField(data, data_size, count, field_id,
            vcsml_bridge::rpc::ValueUInt64, bytes, size) ||
        size != sizeof(value))
        return false;
    std::memcpy(&value, bytes, sizeof(value));
    return true;
}

bool ReadTypedServiceUInt32(
    const void* data, uint32_t data_size, uint16_t count,
    uint32_t field_id, uint32_t& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadTypedServiceField(data, data_size, count, field_id,
            vcsml_bridge::rpc::ValueUInt32, bytes, size) ||
        size != sizeof(value))
        return false;
    std::memcpy(&value, bytes, sizeof(value));
    return true;
}

bool ReadTypedServiceString(
    const void* data, uint32_t data_size, uint16_t count,
    uint32_t field_id, std::string& value) {
    const unsigned char* bytes = nullptr;
    uint32_t size = 0;
    if (!ReadTypedServiceField(data, data_size, count, field_id,
            vcsml_bridge::rpc::ValueUtf8, bytes, size) ||
        size == 0 || std::memchr(bytes, 0, size) != nullptr)
        return false;
    value.assign(reinterpret_cast<const char*>(bytes), size);
    return true;
}

bool ReadTypedServiceBytes(
    const void* data, uint32_t data_size, uint16_t count,
    uint32_t field_id, const unsigned char*& bytes, uint32_t& size) {
    return ReadTypedServiceField(data, data_size, count, field_id,
        vcsml_bridge::rpc::ValueBytes, bytes, size);
}

bool AppendTypedServiceValue(
    uint32_t field_id, uint16_t value_type, const void* value,
    uint32_t value_size, std::vector<unsigned char>& output) {
    if (value_size && !value) return false;
    vcsml_bridge::rpc::ValueHeader header{};
    header.field_id = field_id;
    header.value_type = value_type;
    header.value_size = value_size;
    const size_t offset = output.size();
    if (value_size > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix) -
            sizeof(header) - offset)
        return false;
    output.resize(offset + sizeof(header) + value_size);
    std::memcpy(output.data() + offset, &header, sizeof(header));
    if (value_size)
        std::memcpy(output.data() + offset + sizeof(header), value, value_size);
    return true;
}

bool GetTypedServiceArguments(
    uint32_t method_id, const std::vector<unsigned char>& payload,
    uint16_t expected_count, const unsigned char*& arguments,
    uint32_t& argument_size) {
    arguments = nullptr;
    argument_size = 0;
    if (payload.size() < sizeof(vcsml_bridge::rpc::CallPrefix))
        return false;
    vcsml_bridge::rpc::CallPrefix call{};
    std::memcpy(&call, payload.data(), sizeof(call));
    if (!vcsml_bridge::rpc::ValidateCallPrefix(call, expected_count))
        return false;
    argument_size = static_cast<uint32_t>(payload.size() - sizeof(call));
    arguments = argument_size ? payload.data() + sizeof(call) : nullptr;
    return vcsml_bridge::rpc::ValidateServiceArguments(
        method_id, arguments, argument_size);
}

bool ResolveModuleResourcePath(
    const std::string& module_path, const std::string& relative_path,
    std::string& resolved_path) {
    if (relative_path.empty() || relative_path[0] == '\\' ||
        relative_path[0] == '/' || relative_path.find(':') != std::string::npos)
        return false;
    const size_t separator = module_path.find_last_of("\\/");
    if (separator == std::string::npos) return false;
    const std::string module_directory =
        FullPath(module_path.substr(0, separator).c_str());
    if (module_directory.empty()) return false;
    std::string normalized = relative_path;
    for (char& character : normalized)
        if (character == '/') character = '\\';
    resolved_path = FullPath((module_directory + "\\" + normalized).c_str());
    if (resolved_path.empty()) return false;
    if (_stricmp(resolved_path.c_str(), module_directory.c_str()) == 0)
        return false;
    return resolved_path.size() > module_directory.size() &&
        _strnicmp(resolved_path.c_str(), module_directory.c_str(),
            module_directory.size()) == 0 &&
        resolved_path[module_directory.size()] == '\\';
}

bool HandleTypedServiceRequest(
    uint32_t method_id, const std::vector<unsigned char>& payload,
    const std::string& module_path, std::vector<unsigned char>& response) {
    const unsigned char* arguments = nullptr;
    uint32_t argument_size = 0;
    uint16_t argument_count = 0;
    switch (method_id) {
    case vcsml_bridge::rpc::ServiceGetMainModuleInfo:
    case vcsml_bridge::rpc::ServiceGetModulePath:
        argument_count = 0;
        break;
    case vcsml_bridge::rpc::ServiceGetModuleInfo:
    case vcsml_bridge::rpc::ServiceReadModuleFile:
    case vcsml_bridge::rpc::ServiceQueryProcessMemory:
        argument_count = 1;
        break;
    case vcsml_bridge::rpc::ServiceWriteModuleFile:
    case vcsml_bridge::rpc::ServiceReadProcessMemory:
    case vcsml_bridge::rpc::ServiceWriteProcessMemory:
    case vcsml_bridge::rpc::ServiceReadMainMemory:
    case vcsml_bridge::rpc::ServiceWriteMainMemory:
        argument_count = 2;
        break;
    case vcsml_bridge::rpc::ServiceReadModuleMemory:
    case vcsml_bridge::rpc::ServiceWriteModuleMemory:
        argument_count = 3;
        break;
    default:
        return false;
    }
    if (!GetTypedServiceArguments(method_id, payload, argument_count,
            arguments, argument_size))
        return false;

    switch (method_id) {
    case vcsml_bridge::rpc::ServiceGetMainModuleInfo: {
        MainModuleInfo info{};
        return GetMainImageInfo(info) &&
            AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueUInt64,
                &info.base_address, sizeof(info.base_address), response) &&
            AppendTypedServiceValue(2, vcsml_bridge::rpc::ValueUInt64,
                &info.image_size, sizeof(info.image_size), response);
    }
    case vcsml_bridge::rpc::ServiceGetModulePath:
        return AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueUtf8,
            module_path.data(), static_cast<uint32_t>(module_path.size()), response);
    case vcsml_bridge::rpc::ServiceGetModuleInfo: {
        std::string name;
        MainModuleInfo info{};
        return ReadTypedServiceString(arguments, argument_size, 1, 1, name) &&
            GetLoadedModuleInfo(name.c_str(), info) &&
            AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueUInt64,
                &info.base_address, sizeof(info.base_address), response) &&
            AppendTypedServiceValue(2, vcsml_bridge::rpc::ValueUInt64,
                &info.image_size, sizeof(info.image_size), response);
    }
    case vcsml_bridge::rpc::ServiceReadModuleFile: {
        std::string relative_path, full_path;
        if (!ReadTypedServiceString(arguments, argument_size, 1, 1, relative_path) ||
            !ResolveModuleResourcePath(module_path, relative_path, full_path))
            return false;
        HANDLE file = CreateFileA(full_path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 ||
            length.QuadPart > 4096) {
            CloseHandle(file);
            return false;
        }
        std::vector<unsigned char> bytes(static_cast<size_t>(length.QuadPart));
        DWORD read = 0;
        const bool okay = bytes.empty() ||
            (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                &read, nullptr) && read == bytes.size());
        CloseHandle(file);
        return okay && AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueBytes,
            bytes.empty() ? nullptr : bytes.data(),
            static_cast<uint32_t>(bytes.size()), response);
    }
    case vcsml_bridge::rpc::ServiceWriteModuleFile: {
        std::string relative_path, full_path;
        const unsigned char* bytes = nullptr;
        uint32_t size = 0;
        if (!ReadTypedServiceString(arguments, argument_size, 2, 1, relative_path) ||
            !ReadTypedServiceBytes(arguments, argument_size, 2, 2, bytes, size) ||
            !ResolveModuleResourcePath(module_path, relative_path, full_path))
            return false;
        HANDLE file = CreateFileA(full_path.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const bool okay = size == 0 ||
            (WriteFile(file, bytes, size, &written, nullptr) && written == size);
        CloseHandle(file);
        return okay && AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueUInt32,
            &size, sizeof(size), response);
    }
    case vcsml_bridge::rpc::ServiceQueryProcessMemory: {
        uint64_t address = 0;
        if (!ReadTypedServiceUInt64(arguments, argument_size, 1, 1, address) ||
            !ValidateUserProcessRange(address, 1))
            return false;
        MEMORY_BASIC_INFORMATION memory{};
        if (VirtualQuery(reinterpret_cast<const void*>(
                static_cast<uintptr_t>(address)), &memory, sizeof(memory)) != sizeof(memory))
            return false;
        const uint64_t base = static_cast<uint64_t>(
            reinterpret_cast<uintptr_t>(memory.BaseAddress));
        const uint64_t region_size = static_cast<uint64_t>(memory.RegionSize);
        const uint32_t state = memory.State;
        const uint32_t protect = memory.Protect;
        const uint32_t type = memory.Type;
        return AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueUInt64,
                &base, sizeof(base), response) &&
            AppendTypedServiceValue(2, vcsml_bridge::rpc::ValueUInt64,
                &region_size, sizeof(region_size), response) &&
            AppendTypedServiceValue(3, vcsml_bridge::rpc::ValueUInt32,
                &state, sizeof(state), response) &&
            AppendTypedServiceValue(4, vcsml_bridge::rpc::ValueUInt32,
                &protect, sizeof(protect), response) &&
            AppendTypedServiceValue(5, vcsml_bridge::rpc::ValueUInt32,
                &type, sizeof(type), response);
    }
    case vcsml_bridge::rpc::ServiceReadProcessMemory:
    case vcsml_bridge::rpc::ServiceReadMainMemory:
    case vcsml_bridge::rpc::ServiceReadModuleMemory: {
        uint64_t address = 0, module_base = 0;
        uint32_t size = 0;
        if (method_id == vcsml_bridge::rpc::ServiceReadModuleMemory) {
            if (!ReadTypedServiceUInt64(arguments, argument_size, 3, 1, module_base) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 3, 2, address) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 3, 3, size))
                return false;
        } else if (!ReadTypedServiceUInt64(arguments, argument_size, 2, 1, address) ||
                   !ReadTypedServiceUInt32(arguments, argument_size, 2, 2, size)) {
            return false;
        }
        if (size == 0 || size > 4096) return false;
        if (method_id == vcsml_bridge::rpc::ServiceReadProcessMemory) {
            if (!ValidateUserProcessRange(address, size) ||
                !ValidateCommittedRange(address, size, false))
                return false;
        } else if (method_id == vcsml_bridge::rpc::ServiceReadMainMemory) {
            MainModuleInfo info{};
            if (!GetMainImageInfo(info) ||
                !ValidateMainRange(info, address, size) ||
                !ValidateCommittedRange(address, size, false))
                return false;
        } else if (!ValidateLoadedModuleRange(module_base, address, size) ||
                   !ValidateCommittedRange(address, size, false)) {
            return false;
        }
        std::vector<unsigned char> bytes(size);
        SIZE_T read = 0;
        if (!::ReadProcessMemory(GetCurrentProcess(),
                reinterpret_cast<const void*>(static_cast<uintptr_t>(address)),
                bytes.data(), size, &read) || read != size)
            return false;
        return AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueBytes,
            bytes.data(), size, response);
    }
    case vcsml_bridge::rpc::ServiceWriteProcessMemory:
    case vcsml_bridge::rpc::ServiceWriteMainMemory:
    case vcsml_bridge::rpc::ServiceWriteModuleMemory: {
        uint64_t address = 0, module_base = 0;
        const unsigned char* bytes = nullptr;
        uint32_t size = 0;
        if (method_id == vcsml_bridge::rpc::ServiceWriteModuleMemory) {
            if (!ReadTypedServiceUInt64(arguments, argument_size, 3, 1, module_base) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 3, 2, address) ||
                !ReadTypedServiceBytes(arguments, argument_size, 3, 3, bytes, size))
                return false;
        } else if (!ReadTypedServiceUInt64(arguments, argument_size, 2, 1, address) ||
                   !ReadTypedServiceBytes(arguments, argument_size, 2, 2, bytes, size)) {
            return false;
        }
        if (size == 0 || size > 4096) return false;
        if (method_id == vcsml_bridge::rpc::ServiceWriteProcessMemory) {
            if (!ValidateUserProcessRange(address, size) ||
                !ValidateCommittedRange(address, size, true))
                return false;
        } else if (method_id == vcsml_bridge::rpc::ServiceWriteMainMemory) {
            MainModuleInfo info{};
            if (!GetMainImageInfo(info) ||
                !ValidateMainRange(info, address, size) ||
                !ValidateCommittedRange(address, size, true))
                return false;
        } else if (!ValidateLoadedModuleRange(module_base, address, size) ||
                   !ValidateCommittedRange(address, size, true)) {
            return false;
        }
        void* destination = reinterpret_cast<void*>(static_cast<uintptr_t>(address));
        DWORD old_protection = 0;
        if (!VirtualProtect(destination, size, PAGE_EXECUTE_READWRITE, &old_protection))
            return false;
        std::memcpy(destination, bytes, size);
        FlushInstructionCache(GetCurrentProcess(), destination, size);
        DWORD ignored = 0;
        const bool restored = VirtualProtect(destination, size, old_protection, &ignored) != FALSE;
        const uint32_t written = restored ? size : 0;
        return restored && AppendTypedServiceValue(1,
            vcsml_bridge::rpc::ValueUInt32, &written, sizeof(written), response);
    }
    default:
        return false;
    }
}

bool ServiceRequests(HANDLE pipe, const std::string& game_root,
                     const std::string& module_path, bool& rpc_v2_active,
                     bool expect_rpc_cancel, bool& rpc_cancel_observed,
                     bool expect_legacy_module) {
    bool got_ready = false;
    bool shutdown_injected = false;
    bool callback_registered = false;
    bool callback_invoked = false;
    uint64_t callback_token = 0;
    bool hook_callback_registered = false;
    uint64_t hook_callback_token = 0;
    uint32_t hook_callback_max_argument_size = 0;
    bool remote_hook_registered = false;
    uint64_t remote_hook_token = 0;
    bool remote_hook_callback_sent = false;
    bool overlay_registered = false;
    bool overlay_visible = false;
    bool overlay_texture_created = false;
    bool overlay_texture_written = false;
    bool overlay_draw_submitted = false;
    bool entity_snapshot_requested = false;
    uint32_t entity_basic_info_requests = 0;
    uint32_t entity_position_requests = 0;
    uint32_t entity_transform_requests = 0;
    const uint64_t overlay_test_token = 0x0A11CE5500000001ull;
    const uint32_t overlay_test_generation = 3;
    const uint64_t overlay_test_texture_token = 0x0A11CE5500000002ull;
    const uint32_t overlay_test_texture_generation = 4;
    const unsigned char expected_overlay_rgba[16] = {
        0xFF, 0x40, 0x20, 0xFF, 0x20, 0xE0, 0x40, 0xFF,
        0x20, 0x60, 0xFF, 0xFF, 0xF0, 0xD0, 0x20, 0xFF
    };

    while (!got_ready) {
        MessageHeader request{};
        vcsml_bridge::rpc::MessageHeader rpc_request{};
        const bool using_rpc_v2 = rpc_v2_active;
        std::fprintf(stderr, "[host] waiting for %s request\n",
            using_rpc_v2 ? "RPC v2" : "legacy");
        if (using_rpc_v2) {
            if (!ReadExact(pipe, &rpc_request, sizeof(rpc_request)) ||
                !vcsml_bridge::rpc::ValidateHeader(rpc_request,
                    vcsml_bridge::rpc::kDefaultMaxPayload) ||
                rpc_request.message_kind != vcsml_bridge::rpc::Request) {
                std::fprintf(stderr, "[host] invalid/closed RPC request header\n");
                return false;
            }
            std::fprintf(stderr,
                "[host] RPC request id=%llu method=%u payload=%u\n",
                static_cast<unsigned long long>(rpc_request.request_id),
                rpc_request.method_id, rpc_request.payload_size);
            request.magic = kMagic;
            request.version = kVersion;
            request.type = rpc_request.method_id;
            request.payload_size = rpc_request.payload_size;
            request.request_id = static_cast<uint32_t>(rpc_request.request_id);
        } else {
            if (!ReadExact(pipe, &request, sizeof(request)) ||
                request.magic != kMagic || request.version != kVersion ||
                request.payload_size > VCSML_BRIDGE_MAX_MESSAGE)
                return false;
        }

        std::vector<unsigned char> payload(request.payload_size);
        if (request.payload_size &&
            !ReadExact(pipe, payload.data(), request.payload_size))
            return false;

        const auto send_response = [&](const void* data, DWORD size) {
            return using_rpc_v2
                ? RespondRpc(pipe, rpc_request, data, size)
                : Respond(pipe, request, data, size);
        };

        if (!using_rpc_v2 && request.type == NegotiateRpcV2) {
            if (payload.size() != sizeof(vcsml_bridge::rpc::HelloPayload))
                return false;
            vcsml_bridge::rpc::HelloPayload remote_offer{};
            std::memcpy(&remote_offer, payload.data(), sizeof(remote_offer));
            vcsml_bridge::rpc::HelloPayload local_offer{};
            local_offer.min_major = vcsml_bridge::rpc::kMajorVersion;
            local_offer.max_major = vcsml_bridge::rpc::kMajorVersion;
            local_offer.min_minor = vcsml_bridge::rpc::kMinorVersion;
            local_offer.max_minor = vcsml_bridge::rpc::kMinorVersion;
            local_offer.supported_features =
                vcsml_bridge::rpc::FeatureRequestMultiplexing |
                vcsml_bridge::rpc::FeatureCallbacks |
                vcsml_bridge::rpc::FeatureRemoteHooks |
                vcsml_bridge::rpc::FeatureSemanticAdapters |
                vcsml_bridge::rpc::FeatureOverlayRuntime;
            local_offer.max_payload_size = vcsml_bridge::rpc::kDefaultMaxPayload;
            vcsml_bridge::rpc::NegotiatedProtocol negotiated{};
            if (vcsml_bridge::rpc::Negotiate(local_offer, remote_offer, negotiated) !=
                    vcsml_bridge::rpc::NegotiationSuccess ||
                !Respond(pipe, request, &negotiated, sizeof(negotiated)))
                return false;
            rpc_v2_active = true;
            continue;
        }

        std::vector<unsigned char> response;
        if (using_rpc_v2 &&
            request.type == vcsml_bridge::rpc::MethodRegisterCallback) {
            if (payload.size() != sizeof(vcsml_bridge::rpc::CallbackRegistrationRequest))
                return false;
            vcsml_bridge::rpc::CallbackRegistrationRequest registration{};
            std::memcpy(&registration, payload.data(), sizeof(registration));
            if (!vcsml_bridge::rpc::ValidateCallbackRegistration(registration))
                return false;
            vcsml_bridge::rpc::CallbackRegistrationResult result{};
            if (registration.callback_id == 0xB3B3u &&
                (registration.flags & vcsml_bridge::rpc::CallbackFlagOnGameFileRead) != 0) {
                result.registration_token = 0xB3B3000000000000ull |
                    static_cast<uint64_t>(registration.callback_id);
                callback_registered = true;
                callback_token = result.registration_token;
            } else if (registration.callback_id == 0xB4B4u &&
                registration.flags == vcsml_bridge::rpc::CallbackFlagDropIfBusy &&
                registration.max_argument_size ==
                    2u * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint32_t))) {
                result.registration_token = 0xB4B4000000000000ull |
                    static_cast<uint64_t>(registration.callback_id);
                hook_callback_registered = true;
                hook_callback_token = result.registration_token;
                hook_callback_max_argument_size = registration.max_argument_size;
            } else {
                return false;
            }
            if (!send_response(&result, sizeof(result))) return false;
            continue;
        }
        if (using_rpc_v2 &&
            request.type == vcsml_bridge::rpc::MethodUnregisterCallback) {
            if (payload.size() != sizeof(vcsml_bridge::rpc::CallbackUnregistrationRequest))
                return false;
            vcsml_bridge::rpc::CallbackUnregistrationRequest unregistration{};
            std::memcpy(&unregistration, payload.data(), sizeof(unregistration));
            if (!vcsml_bridge::rpc::ValidateCallbackUnregistration(unregistration))
                return false;
            if (unregistration.callback_id == 0xB3B3u) {
                if (unregistration.registration_token != callback_token ||
                    unregistration.registration_token !=
                        (0xB3B3000000000000ull |
                         static_cast<uint64_t>(unregistration.callback_id)) ||
                    !callback_invoked)
                    return false;
                callback_registered = false;
            } else if (unregistration.callback_id == 0xB4B4u) {
                if (!hook_callback_registered || remote_hook_registered ||
                    unregistration.registration_token != hook_callback_token ||
                    unregistration.registration_token !=
                        (0xB4B4000000000000ull |
                         static_cast<uint64_t>(unregistration.callback_id)) ||
                    !remote_hook_callback_sent)
                    return false;
                hook_callback_registered = false;
            } else {
                return false;
            }
            if (!send_response(nullptr, 0)) return false;
            continue;
        }
        if (using_rpc_v2 &&
            request.type == vcsml_bridge::rpc::MethodRegisterHook) {
            if (payload.size() < sizeof(vcsml_bridge::rpc::HookRegistrationRequest) ||
                !hook_callback_registered || remote_hook_registered)
                return false;
            vcsml_bridge::rpc::HookRegistrationRequest registration{};
            std::memcpy(&registration, payload.data(), sizeof(registration));
            const unsigned char* names = payload.data() + sizeof(registration);
            const uint32_t names_size = static_cast<uint32_t>(
                payload.size() - sizeof(registration));
            if (!vcsml_bridge::rpc::ValidateHookRegistration(
                    registration, names, names_size) ||
                registration.hook_id != 0xC4C4u ||
                registration.hook_kind != vcsml_bridge::rpc::HookKindIat ||
                registration.policy != vcsml_bridge::rpc::HookPolicyAfter ||
                registration.signature_id !=
                    vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs ||
                registration.signature_version !=
                    vcsml_bridge::rpc::kHookSignatureVersion ||
                registration.callback_id != 0xB4B4u ||
                registration.callback_registration_token != hook_callback_token ||
                registration.max_argument_size != hook_callback_max_argument_size)
                return false;

            const std::string expected_target = "@main";
            const std::string expected_import = "kernel32.dll";
            const std::string expected_symbol = "GetTickCount";
            const unsigned char* target = names;
            const unsigned char* import = target + registration.target_module_size;
            const unsigned char* symbol = import + registration.import_module_size;
            if (std::string(reinterpret_cast<const char*>(target),
                    registration.target_module_size) != expected_target ||
                std::string(reinterpret_cast<const char*>(import),
                    registration.import_module_size) != expected_import ||
                std::string(reinterpret_cast<const char*>(symbol),
                    registration.symbol_size) != expected_symbol)
                return false;

            vcsml_bridge::rpc::HookRegistrationResult result{};
            result.hook_registration_token = 0xC4C4000000000000ull |
                static_cast<uint64_t>(registration.hook_id);
            remote_hook_token = result.hook_registration_token;
            remote_hook_registered = true;
            if (!send_response(&result, sizeof(result))) return false;

            const uint32_t phase = vcsml_bridge::rpc::HookCallbackPhaseAfter;
            const uint32_t original_result = 0x12345678u;
            vcsml_bridge::rpc::ValueHeader phase_header{};
            phase_header.field_id = 1;
            phase_header.value_type = vcsml_bridge::rpc::ValueUInt32;
            phase_header.value_size = sizeof(phase);
            vcsml_bridge::rpc::ValueHeader result_header{};
            result_header.field_id = 2;
            result_header.value_type = vcsml_bridge::rpc::ValueUInt32;
            result_header.value_size = sizeof(original_result);
            unsigned char arguments[
                2 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(uint32_t))] = {};
            std::memcpy(arguments, &phase_header, sizeof(phase_header));
            std::memcpy(arguments + sizeof(phase_header), &phase, sizeof(phase));
            const std::size_t result_offset = sizeof(phase_header) + sizeof(phase);
            std::memcpy(arguments + result_offset, &result_header, sizeof(result_header));
            std::memcpy(arguments + result_offset + sizeof(result_header),
                &original_result, sizeof(original_result));

            vcsml_bridge::rpc::CallbackEventPrefix event{};
            event.registration_token = hook_callback_token;
            event.callback_id = registration.callback_id;
            event.argument_count = 2;
            event.arguments_size = static_cast<uint32_t>(sizeof(arguments));
            vcsml_bridge::rpc::MessageHeader event_header{};
            event_header.magic = vcsml_bridge::rpc::kMagic;
            event_header.major = vcsml_bridge::rpc::kMajorVersion;
            event_header.minor = vcsml_bridge::rpc::kMinorVersion;
            event_header.header_size = static_cast<uint32_t>(sizeof(event_header));
            event_header.message_kind = vcsml_bridge::rpc::Event;
            event_header.payload_size = static_cast<uint32_t>(
                sizeof(event) + sizeof(arguments));
            event_header.request_id = 0;
            event_header.method_id = registration.callback_id;
            std::vector<unsigned char> event_payload(
                sizeof(event) + sizeof(arguments));
            std::memcpy(event_payload.data(), &event, sizeof(event));
            std::memcpy(event_payload.data() + sizeof(event),
                arguments, sizeof(arguments));
            if (!vcsml_bridge::rpc::ValidateHookCallbackArguments(
                    registration.signature_id, registration.signature_version,
                    registration.policy, arguments,
                    static_cast<uint32_t>(sizeof(arguments))) ||
                !vcsml_bridge::rpc::ValidateCallbackEventFrame(
                    event_header, event, arguments,
                    static_cast<uint32_t>(sizeof(arguments))) ||
                !WriteExact(pipe, &event_header, sizeof(event_header)) ||
                !WriteExact(pipe, event_payload.data(),
                    static_cast<DWORD>(event_payload.size())))
                return false;
            remote_hook_callback_sent = true;
            continue;
        }
        if (using_rpc_v2 &&
            request.type == vcsml_bridge::rpc::MethodUnregisterHook) {
            if (payload.size() != sizeof(
                    vcsml_bridge::rpc::HookUnregistrationRequest) ||
                !remote_hook_registered)
                return false;
            vcsml_bridge::rpc::HookUnregistrationRequest unregistration{};
            std::memcpy(&unregistration, payload.data(), sizeof(unregistration));
            if (!vcsml_bridge::rpc::ValidateHookUnregistration(unregistration) ||
                unregistration.hook_id != 0xC4C4u ||
                unregistration.hook_registration_token != remote_hook_token)
                return false;
            if (!send_response(nullptr, 0)) return false;
            remote_hook_registered = false;
            continue;
        }

        if (using_rpc_v2 &&
            (request.type == ReadGameFile ||
             request.type == vcsml_bridge::rpc::ServiceReadGameFile) &&
            callback_registered && !callback_invoked) {
            // Exercise a fire-and-forget host-to-worker notification. The
            // callback performs nested GetGameRoot and unregister RPCs while
            // the original file-read request remains pending.
            const uint32_t marker = vcsml_bridge::rpc::CallbackEventReadGameFileRequest;
            vcsml_bridge::rpc::CallbackEventPrefix event{};
            event.registration_token = callback_token;
            event.callback_id = 0xB3B3u;
            event.argument_count = 1;
            vcsml_bridge::rpc::ValueHeader marker_value{};
            marker_value.field_id = 1;
            marker_value.value_type = vcsml_bridge::rpc::ValueUInt32;
            marker_value.value_size = sizeof(marker);
            event.arguments_size = static_cast<uint32_t>(
                sizeof(marker_value) + sizeof(marker));
            std::vector<unsigned char> event_payload(
                sizeof(event) + event.arguments_size);
            std::memcpy(event_payload.data(), &event, sizeof(event));
            std::memcpy(event_payload.data() + sizeof(event),
                &marker_value, sizeof(marker_value));
            std::memcpy(event_payload.data() + sizeof(event) + sizeof(marker_value),
                &marker, sizeof(marker));

            vcsml_bridge::rpc::MessageHeader event_header{};
            event_header.magic = vcsml_bridge::rpc::kMagic;
            event_header.major = vcsml_bridge::rpc::kMajorVersion;
            event_header.minor = vcsml_bridge::rpc::kMinorVersion;
            event_header.header_size = static_cast<uint32_t>(sizeof(event_header));
            event_header.message_kind = vcsml_bridge::rpc::Event;
            event_header.payload_size = static_cast<uint32_t>(event_payload.size());
            event_header.request_id = 0;
            event_header.method_id = event.callback_id;
            std::vector<unsigned char> typed_arguments(
                sizeof(marker_value) + sizeof(marker));
            std::memcpy(typed_arguments.data(), &marker_value, sizeof(marker_value));
            std::memcpy(typed_arguments.data() + sizeof(marker_value),
                &marker, sizeof(marker));
            if (!vcsml_bridge::rpc::ValidateCallbackEventFrame(event_header,
                    event, typed_arguments.data(),
                    static_cast<uint32_t>(typed_arguments.size())) ||
                !WriteExact(pipe, &event_header, sizeof(event_header)) ||
                !WriteExact(pipe, event_payload.data(),
                    static_cast<DWORD>(event_payload.size())))
                return false;

            bool saw_game_root = false;
            while (callback_registered || !saw_game_root) {
                vcsml_bridge::rpc::MessageHeader incoming{};
                if (!ReadExact(pipe, &incoming, sizeof(incoming)) ||
                    !vcsml_bridge::rpc::ValidateHeader(incoming,
                        vcsml_bridge::rpc::kDefaultMaxPayload))
                    return false;
                if (incoming.message_kind == vcsml_bridge::rpc::Request) {
                    std::vector<unsigned char> nested(incoming.payload_size);
                    if (incoming.payload_size &&
                        !ReadExact(pipe, nested.data(), incoming.payload_size))
                        return false;
                    if (incoming.method_id == GetGameRoot && nested.empty()) {
                        std::vector<unsigned char> root(game_root.begin(), game_root.end());
                        root.push_back(0);
                        if (!RespondRpc(pipe, incoming, root.data(),
                                static_cast<DWORD>(root.size())))
                            return false;
                        saw_game_root = true;
                        continue;
                    }
                    if (incoming.method_id ==
                            vcsml_bridge::rpc::MethodUnregisterCallback &&
                        nested.size() ==
                            sizeof(vcsml_bridge::rpc::CallbackUnregistrationRequest)) {
                        vcsml_bridge::rpc::CallbackUnregistrationRequest unregistration{};
                        std::memcpy(&unregistration, nested.data(), sizeof(unregistration));
                        if (!callback_registered ||
                            !vcsml_bridge::rpc::ValidateCallbackUnregistration(unregistration) ||
                            unregistration.callback_id != event.callback_id ||
                            unregistration.registration_token != callback_token ||
                            !RespondRpc(pipe, incoming, nullptr, 0))
                            return false;
                        callback_registered = false;
                        continue;
                    }
                    return false;
                }
                if (incoming.message_kind == vcsml_bridge::rpc::Cancel) {
                    if (incoming.payload_size != 0) return false;
                    continue;
                }
                // A notification has request_id zero and must not generate a
                // callback RESPONSE frame.
                return false;
            }
            callback_invoked = true;
        }

        switch (request.type) {
        case vcsml_bridge::rpc::ServiceEntitySnapshot: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            uint32_t cursor = 0;
            uint32_t max_entries = 0;
            if (!using_rpc_v2 ||
                !GetTypedServiceArguments(request.type, payload, 2,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 2, 1, cursor) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 2, 2, max_entries) ||
                cursor != 0 || max_entries < 2)
                return false;
            const uint32_t next_cursor = 0;
            const uint32_t count = 2;
            const VCSML_EntitySnapshotEntry entries[2] = {
                {0x1122334455667788ull, VCSML_ENTITY_KIND_ENTITY},
                {0x8877665544332211ull, VCSML_ENTITY_KIND_VEHICLE}
            };
            if (!AppendTypedServiceValue(1,
                    vcsml_bridge::rpc::ValueUInt32,
                    &next_cursor, sizeof(next_cursor), response) ||
                !AppendTypedServiceValue(2,
                    vcsml_bridge::rpc::ValueUInt32,
                    &count, sizeof(count), response) ||
                !AppendTypedServiceValue(3,
                    vcsml_bridge::rpc::ValueBytes,
                    entries, sizeof(entries), response))
                return false;
            entity_snapshot_requested = true;
            break;
        }

        case vcsml_bridge::rpc::ServiceEntityGetBasicInfo: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            uint64_t handle = 0;
            if (!using_rpc_v2 ||
                !GetTypedServiceArguments(request.type, payload, 1,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 1, 1, handle))
                return false;
            VCSML_EntityKind kind = VCSML_ENTITY_KIND_UNKNOWN;
            int32_t model_index = -1;
            if (handle == 0x1122334455667788ull) {
                kind = VCSML_ENTITY_KIND_ENTITY;
                model_index = 321;
            } else if (handle == 0x8877665544332211ull) {
                kind = VCSML_ENTITY_KIND_VEHICLE;
                model_index = 654;
            } else {
                return false;
            }
            if (!AppendTypedServiceValue(1,
                    vcsml_bridge::rpc::ValueUInt32,
                    &kind, sizeof(kind), response) ||
                !AppendTypedServiceValue(2,
                    vcsml_bridge::rpc::ValueInt32,
                    &model_index, sizeof(model_index), response))
                return false;
            ++entity_basic_info_requests;
            break;
        }

        case vcsml_bridge::rpc::ServiceEntityGetPosition: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            uint64_t handle = 0;
            if (!using_rpc_v2 ||
                !GetTypedServiceArguments(request.type, payload, 1,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 1, 1, handle) ||
                (handle != 0x1122334455667788ull &&
                    handle != 0x8877665544332211ull))
                return false;
            const float position[3] = {12.5f, -34.25f, 56.75f};
            for (uint32_t i = 0; i < 3; ++i) {
                if (!AppendTypedServiceValue(i + 1,
                        vcsml_bridge::rpc::ValueFloat32,
                        &position[i], sizeof(position[i]), response))
                    return false;
            }
            ++entity_position_requests;
            break;
        }

        case vcsml_bridge::rpc::ServiceEntityGetTransform: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            uint64_t handle = 0;
            if (!using_rpc_v2 ||
                !GetTypedServiceArguments(request.type, payload, 1,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 1, 1, handle) ||
                (handle != 0x1122334455667788ull &&
                    handle != 0x8877665544332211ull))
                return false;
            const float transform[12] = {
                1.0f, 0.0f, 0.0f,
                0.0f, 1.0f, 0.0f,
                0.0f, 0.0f, 1.0f,
                12.5f, -34.25f, 56.75f
            };
            for (uint32_t i = 0; i < 12; ++i) {
                if (!AppendTypedServiceValue(i + 1,
                        vcsml_bridge::rpc::ValueFloat32,
                        &transform[i], sizeof(transform[i]), response))
                    return false;
            }
            ++entity_transform_requests;
            break;
        }

        case vcsml_bridge::rpc::ServiceOverlayRegister: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            const unsigned char* z_order_bytes = nullptr;
            uint32_t z_order_size = 0;
            int32_t z_order = 0;
            if (!using_rpc_v2 || overlay_registered ||
                !GetTypedServiceArguments(request.type, payload, 1,
                    arguments, argument_size) ||
                !ReadTypedServiceField(arguments, argument_size, 1, 1,
                    vcsml_bridge::rpc::ValueInt32, z_order_bytes, z_order_size) ||
                z_order_size != sizeof(z_order))
                return false;
            std::memcpy(&z_order, z_order_bytes, sizeof(z_order));
            if (z_order != 17 ||
                !AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueUInt64,
                    &overlay_test_token, sizeof(overlay_test_token), response) ||
                !AppendTypedServiceValue(2, vcsml_bridge::rpc::ValueUInt32,
                    &overlay_test_generation, sizeof(overlay_test_generation), response))
                return false;
            overlay_registered = true;
            break;
        }

        case vcsml_bridge::rpc::ServiceOverlaySetVisible: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            const unsigned char* visible_bytes = nullptr;
            uint32_t visible_size = 0;
            uint64_t token = 0;
            uint32_t generation = 0;
            if (!using_rpc_v2 || !overlay_registered ||
                !GetTypedServiceArguments(request.type, payload, 3,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 3, 1, token) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 3, 2, generation) ||
                !ReadTypedServiceField(arguments, argument_size, 3, 3,
                    vcsml_bridge::rpc::ValueBool, visible_bytes, visible_size) ||
                visible_size != sizeof(uint8_t) || token != overlay_test_token ||
                generation != overlay_test_generation || visible_bytes[0] != 1)
                return false;
            overlay_visible = true;
            break;
        }

        case vcsml_bridge::rpc::ServiceOverlayCreateTexture: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            uint64_t token = 0;
            uint32_t generation = 0;
            uint32_t width = 0;
            uint32_t height = 0;
            if (!using_rpc_v2 || !overlay_registered || !overlay_visible ||
                overlay_texture_created ||
                !GetTypedServiceArguments(request.type, payload, 4,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 4, 1, token) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 4, 2, generation) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 4, 3, width) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 4, 4, height) ||
                token != overlay_test_token || generation != overlay_test_generation ||
                width != 2 || height != 2 ||
                !AppendTypedServiceValue(1, vcsml_bridge::rpc::ValueUInt64,
                    &overlay_test_texture_token, sizeof(overlay_test_texture_token), response) ||
                !AppendTypedServiceValue(2, vcsml_bridge::rpc::ValueUInt32,
                    &overlay_test_texture_generation,
                    sizeof(overlay_test_texture_generation), response))
                return false;
            overlay_texture_created = true;
            break;
        }

        case vcsml_bridge::rpc::ServiceOverlayWriteTexture: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            const unsigned char* rgba_bytes = nullptr;
            uint32_t rgba_size = 0;
            uint64_t token = 0;
            uint32_t generation = 0;
            uint64_t texture_token = 0;
            uint32_t texture_generation = 0;
            uint32_t offset = 0;
            if (!using_rpc_v2 || !overlay_registered ||
                !overlay_texture_created || overlay_texture_written ||
                !GetTypedServiceArguments(request.type, payload, 6,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 6, 1, token) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 6, 2, generation) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 6, 3, texture_token) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 6, 4, texture_generation) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 6, 5, offset) ||
                !ReadTypedServiceBytes(arguments, argument_size, 6, 6,
                    rgba_bytes, rgba_size) ||
                token != overlay_test_token || generation != overlay_test_generation ||
                texture_token != overlay_test_texture_token ||
                texture_generation != overlay_test_texture_generation ||
                offset != 0 || rgba_size != sizeof(expected_overlay_rgba) ||
                std::memcmp(rgba_bytes, expected_overlay_rgba,
                    sizeof(expected_overlay_rgba)) != 0)
                return false;
            overlay_texture_written = true;
            break;
        }

        case vcsml_bridge::rpc::ServiceOverlaySubmitDrawList: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            const unsigned char* draw_bytes = nullptr;
            uint32_t draw_size = 0;
            uint64_t token = 0;
            uint32_t generation = 0;
            if (!using_rpc_v2 || !overlay_registered || !overlay_visible ||
                !overlay_texture_created || !overlay_texture_written ||
                !GetTypedServiceArguments(request.type, payload, 3,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 3, 1, token) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 3, 2, generation) ||
                !ReadTypedServiceBytes(arguments, argument_size, 3, 3,
                    draw_bytes, draw_size) ||
                token != overlay_test_token || generation != overlay_test_generation ||
                !vcsml_bridge::overlay::ValidateDrawList(draw_bytes, draw_size))
                return false;
            vcsml_bridge::overlay::DrawListHeader draw_header{};
            std::memcpy(&draw_header, draw_bytes, sizeof(draw_header));
            if (draw_header.version != vcsml_bridge::overlay::kDrawListVersion ||
                draw_header.command_count != 3)
                return false;
            uint32_t draw_offset = static_cast<uint32_t>(sizeof(draw_header));
            bool textured_mesh_found = false;
            for (uint32_t command_index = 0;
                 command_index < draw_header.command_count; ++command_index) {
                vcsml_bridge::overlay::DrawCommandHeader command{};
                if (draw_offset > draw_size ||
                    sizeof(command) > draw_size - draw_offset)
                    return false;
                std::memcpy(&command, draw_bytes + draw_offset, sizeof(command));
                draw_offset += static_cast<uint32_t>(sizeof(command));
                if (command.type == vcsml_bridge::overlay::DrawMesh) {
                    if (command.payload_size <
                            sizeof(vcsml_bridge::overlay::DrawMeshPayload))
                        return false;
                    vcsml_bridge::overlay::DrawMeshPayload mesh{};
                    std::memcpy(&mesh, draw_bytes + draw_offset, sizeof(mesh));
                    if (mesh.texture.token != overlay_test_texture_token ||
                        mesh.texture.generation != overlay_test_texture_generation)
                        return false;
                    textured_mesh_found = true;
                }
                if (command.payload_size > draw_size - draw_offset)
                    return false;
                draw_offset += command.payload_size;
            }
            if (draw_offset != draw_size || !textured_mesh_found)
                return false;
            overlay_draw_submitted = true;
            break;
        }


        case vcsml_bridge::rpc::ServiceOverlayUnregister: {
            const unsigned char* arguments = nullptr;
            uint32_t argument_size = 0;
            uint64_t token = 0;
            uint32_t generation = 0;
            if (!using_rpc_v2 || !overlay_registered || !overlay_draw_submitted ||
                !GetTypedServiceArguments(request.type, payload, 2,
                    arguments, argument_size) ||
                !ReadTypedServiceUInt64(arguments, argument_size, 2, 1, token) ||
                !ReadTypedServiceUInt32(arguments, argument_size, 2, 2, generation) ||
                token != overlay_test_token || generation != overlay_test_generation)
                return false;
            overlay_registered = false;
            break;
        }

        case vcsml_bridge::rpc::ServiceGetGameRoot: {
            if (!using_rpc_v2 ||
                payload.size() != sizeof(vcsml_bridge::rpc::CallPrefix))
                return false;
            vcsml_bridge::rpc::CallPrefix call{};
            std::memcpy(&call, payload.data(), sizeof(call));
            if (!vcsml_bridge::rpc::ValidateCallPrefix(call, 0))
                return false;
            if (expect_rpc_cancel && !rpc_cancel_observed) {
                // Hold the service response beyond the test worker's short
                // RPC deadline, then require its matching CANCEL frame.
                Sleep(1500);
                vcsml_bridge::rpc::MessageHeader cancel{};
                if (!ReadExact(pipe, &cancel, sizeof(cancel)) ||
                    !vcsml_bridge::rpc::ValidateHeader(cancel,
                        vcsml_bridge::rpc::kDefaultMaxPayload) ||
                    cancel.message_kind != vcsml_bridge::rpc::Cancel ||
                    cancel.request_id != rpc_request.request_id ||
                    cancel.method_id != 0 || cancel.payload_size != 0)
                    return false;
                rpc_cancel_observed = true;
                std::fprintf(stderr,
                    "[host] verified RPC CANCEL for request=%llu\n",
                    static_cast<unsigned long long>(cancel.request_id));
                continue;
            }
            vcsml_bridge::rpc::ValueHeader root_value{};
            root_value.field_id = 1;
            root_value.value_type = vcsml_bridge::rpc::ValueUtf8;
            root_value.value_size = static_cast<uint32_t>(game_root.size());
            response.resize(sizeof(root_value) + game_root.size());
            std::memcpy(response.data(), &root_value, sizeof(root_value));
            if (!game_root.empty())
                std::memcpy(response.data() + sizeof(root_value),
                    game_root.data(), game_root.size());
            break;
        }

        case vcsml_bridge::rpc::ServiceResolveGameFilePath: {
            if (!using_rpc_v2 ||
                payload.size() < sizeof(vcsml_bridge::rpc::CallPrefix) +
                    sizeof(vcsml_bridge::rpc::ValueHeader))
                return false;
            vcsml_bridge::rpc::CallPrefix call{};
            std::memcpy(&call, payload.data(), sizeof(call));
            if (!vcsml_bridge::rpc::ValidateCallPrefix(call, 1))
                return false;
            const unsigned char* argument_bytes =
                payload.data() + sizeof(call);
            const uint32_t argument_size = static_cast<uint32_t>(
                payload.size() - sizeof(call));
            if (!vcsml_bridge::rpc::ValidateValueSequence(
                    argument_bytes, argument_size, 1))
                return false;
            vcsml_bridge::rpc::ValueHeader path_value{};
            std::memcpy(&path_value, argument_bytes, sizeof(path_value));
            if (path_value.field_id != 1 ||
                path_value.value_type != vcsml_bridge::rpc::ValueUtf8 ||
                path_value.flags != vcsml_bridge::rpc::ValueFlagNone ||
                path_value.value_size != argument_size - sizeof(path_value) ||
                path_value.value_size == 0 ||
                std::memchr(argument_bytes + sizeof(path_value), 0,
                    path_value.value_size) != nullptr)
                return false;
            std::string requested(reinterpret_cast<const char*>(
                argument_bytes + sizeof(path_value)), path_value.value_size);
            for (char& separator : requested) {
                if (separator == '/') separator = '\\';
            }
            for (std::size_t duplicate = requested.find("\\\\");
                 duplicate != std::string::npos;
                 duplicate = requested.find("\\\\")) {
                requested.replace(duplicate, 2, "\\");
            }
            if (requested.empty() || requested[0] == '\\' ||
                requested.find(':') != std::string::npos)
                return false;
            const std::string root_full = FullPath(game_root.c_str());
            const std::string resolved = FullPath(
                (root_full + "\\" + requested).c_str());
            if (root_full.empty() || resolved.empty())
                return false;
            if (_stricmp(resolved.c_str(), root_full.c_str()) != 0) {
                const size_t root_length = root_full.size();
                if (resolved.size() <= root_length ||
                    _strnicmp(resolved.c_str(), root_full.c_str(),
                        root_length) != 0 ||
                    resolved[root_length] != '\\')
                    return false;
            }
            vcsml_bridge::rpc::ValueHeader resolved_header{};
            resolved_header.field_id = 1;
            resolved_header.value_type = vcsml_bridge::rpc::ValueUtf8;
            resolved_header.value_size = static_cast<uint32_t>(resolved.size());
            response.resize(sizeof(resolved_header) + resolved.size());
            std::memcpy(response.data(), &resolved_header, sizeof(resolved_header));
            if (!resolved.empty())
                std::memcpy(response.data() + sizeof(resolved_header),
                    resolved.data(), resolved.size());
            break;
        }

        case vcsml_bridge::rpc::ServiceGetMainModuleInfo:
        case vcsml_bridge::rpc::ServiceGetModulePath:
        case vcsml_bridge::rpc::ServiceGetModuleInfo:
        case vcsml_bridge::rpc::ServiceReadModuleFile:
        case vcsml_bridge::rpc::ServiceWriteModuleFile:
        case vcsml_bridge::rpc::ServiceQueryProcessMemory:
        case vcsml_bridge::rpc::ServiceReadProcessMemory:
        case vcsml_bridge::rpc::ServiceWriteProcessMemory:
        case vcsml_bridge::rpc::ServiceReadMainMemory:
        case vcsml_bridge::rpc::ServiceWriteMainMemory:
        case vcsml_bridge::rpc::ServiceReadModuleMemory:
        case vcsml_bridge::rpc::ServiceWriteModuleMemory:
            if (!using_rpc_v2 || !HandleTypedServiceRequest(
                    request.type, payload, module_path, response))
                return false;
            break;

        case vcsml_bridge::rpc::ServiceReadGameFile: {
            if (!using_rpc_v2 ||
                payload.size() < sizeof(vcsml_bridge::rpc::CallPrefix) +
                    sizeof(vcsml_bridge::rpc::ValueHeader))
                return false;
            vcsml_bridge::rpc::CallPrefix call{};
            std::memcpy(&call, payload.data(), sizeof(call));
            if (!vcsml_bridge::rpc::ValidateCallPrefix(call, 1))
                return false;
            const unsigned char* argument_bytes =
                payload.data() + sizeof(call);
            const uint32_t argument_size = static_cast<uint32_t>(
                payload.size() - sizeof(call));
            if (!vcsml_bridge::rpc::ValidateValueSequence(
                    argument_bytes, argument_size, 1))
                return false;
            vcsml_bridge::rpc::ValueHeader path_value{};
            std::memcpy(&path_value, argument_bytes, sizeof(path_value));
            if (path_value.field_id != 1 ||
                path_value.value_type != vcsml_bridge::rpc::ValueUtf8 ||
                path_value.flags != vcsml_bridge::rpc::ValueFlagNone ||
                path_value.value_size != argument_size - sizeof(path_value) ||
                path_value.value_size == 0 ||
                std::memchr(argument_bytes + sizeof(path_value), 0,
                    path_value.value_size) != nullptr)
                return false;
            const std::string requested(reinterpret_cast<const char*>(
                argument_bytes + sizeof(path_value)), path_value.value_size);
            const std::string root_full = FullPath(game_root.c_str());
            const std::string full_path = FullPath(
                (root_full + "\\" + requested).c_str());
            if (root_full.empty() || full_path.empty() ||
                full_path.size() <= root_full.size() ||
                _strnicmp(full_path.c_str(), root_full.c_str(),
                    root_full.size()) != 0 ||
                full_path[root_full.size()] != '\\')
                return false;
            HANDLE file = CreateFileA(full_path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return false;
            LARGE_INTEGER file_size{};
            if (!GetFileSizeEx(file, &file_size) || file_size.QuadPart < 0 ||
                file_size.QuadPart > 4096) {
                CloseHandle(file);
                return false;
            }
            std::vector<unsigned char> bytes(static_cast<size_t>(file_size.QuadPart));
            DWORD read = 0;
            const bool okay = bytes.empty() ||
                (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                    &read, nullptr) && read == bytes.size());
            CloseHandle(file);
            if (!okay) return false;
            vcsml_bridge::rpc::ValueHeader result_value{};
            result_value.field_id = 1;
            result_value.value_type = vcsml_bridge::rpc::ValueBytes;
            result_value.value_size = static_cast<uint32_t>(bytes.size());
            response.resize(sizeof(result_value) + bytes.size());
            std::memcpy(response.data(), &result_value, sizeof(result_value));
            if (!bytes.empty())
                std::memcpy(response.data() + sizeof(result_value),
                    bytes.data(), bytes.size());
            break;
        }

        case Log:
            if (!payload.empty()) {
                payload.back() = 0;
                const char* message =
                    reinterpret_cast<const char*>(payload.data());
                std::printf("bridge log: %s\\n", message);
                if (!shutdown_injected &&
                    std::strcmp(message,
                        "bridge ABI sample read game files and accessed the x64 main image") == 0) {
                    // Queue shutdown while the plugin's final initialization
                    // RPC is awaiting its response; Ready must still complete.
                    if (using_rpc_v2) {
                        vcsml_bridge::rpc::MessageHeader shutdown{};
                        shutdown.magic = vcsml_bridge::rpc::kMagic;
                        shutdown.major = vcsml_bridge::rpc::kMajorVersion;
                        shutdown.minor = vcsml_bridge::rpc::kMinorVersion;
                        shutdown.header_size = static_cast<uint32_t>(sizeof(shutdown));
                        shutdown.message_kind = vcsml_bridge::rpc::Event;
                        shutdown.flags = vcsml_bridge::rpc::HeaderFlagControl;
                        if (!WriteExact(pipe, &shutdown, sizeof(shutdown))) return false;
                    } else {
                        MessageHeader shutdown{};
                        shutdown.magic = kMagic;
                        shutdown.version = kVersion;
                        shutdown.type = Shutdown;
                        if (!WriteExact(pipe, &shutdown, sizeof(shutdown))) return false;
                    }
                    shutdown_injected = true;
                }
            }
            break;

        case GetGameRoot:
            Sleep(5);
            response.assign(game_root.begin(), game_root.end());
            response.push_back(0);
            break;

        case GetModulePath:
            response.assign(module_path.begin(), module_path.end());
            response.push_back(0);
            break;

        case ReadModuleFile: {
            if (payload.empty()) return false;
            payload.back() = 0;
            const char* requested = reinterpret_cast<const char*>(payload.data());
            if (std::strcmp(requested, "../bridge_probe.txt") == 0)
                break;
            // The typed write-service fixture reads its result back through
            // the legacy ABI as well. Keep this explicit test-only filename
            // in the same module-local allowlist as the original probe.
            const bool known_module_file =
                std::strcmp(requested, "bridge_module_probe.txt") == 0 ||
                std::strcmp(requested, "bridge_typed_write_probe.txt") == 0;
            if (!known_module_file)
                return false;
            {
                const size_t slash = module_path.find_last_of("\\/");
                if (slash == std::string::npos) return false;
                const std::string module_file_path =
                    module_path.substr(0, slash + 1) + requested;
                HANDLE file = CreateFileA(module_file_path.c_str(), GENERIC_READ,
                    FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file == INVALID_HANDLE_VALUE) return false;
                char data[64] = {};
                DWORD read = 0;
                const BOOL okay = ReadFile(file, data, sizeof(data), &read, nullptr);
                CloseHandle(file);
                if (!okay) return false;
                response.assign(data, data + read);
            }
            break;
        }

        case WriteModuleFile: {
            if (payload.empty()) return false;
            const auto* terminator = static_cast<const unsigned char*>(
                std::memchr(payload.data(), 0, payload.size()));
            if (!terminator) return false;
            const size_t path_size = static_cast<size_t>(terminator - payload.data());
            if (path_size == 0) return false;
            const std::string requested_path(
                reinterpret_cast<const char*>(payload.data()), path_size);
            if (requested_path != "bridge_write_probe.txt" &&
                requested_path != "bridge_resolve_path_probe.txt") {
                const uint32_t rejected = 0;
                response.resize(sizeof(rejected));
                std::memcpy(response.data(), &rejected, sizeof(rejected));
                break;
            }
            const size_t slash = module_path.find_last_of("\\\\/");
            if (slash == std::string::npos) return false;
            const std::string output_path = module_path.substr(0, slash + 1) +
                requested_path;
            HANDLE output = CreateFileA(output_path.c_str(), GENERIC_WRITE, 0,
                nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (output == INVALID_HANDLE_VALUE) return false;
            const size_t data_size = payload.size() - path_size - 1;
            DWORD written = 0;
            const BOOL okay = data_size == 0 || WriteFile(output,
                payload.data() + path_size + 1, static_cast<DWORD>(data_size),
                &written, nullptr);
            CloseHandle(output);
            const uint32_t status = okay && written == data_size ? 1u : 0u;
            response.resize(sizeof(status));
            std::memcpy(response.data(), &status, sizeof(status));
            break;
        }

        case ReadGameFile:
            if (payload.empty()) return false;
            payload.back() = 0;
            if (std::strcmp(reinterpret_cast<const char*>(payload.data()),
                            "bridge_probe.txt") != 0)
                return false;
            {
                const std::string file_path = game_root + "\\bridge_probe.txt";
                HANDLE file = CreateFileA(file_path.c_str(), GENERIC_READ,
                    FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file == INVALID_HANDLE_VALUE) return false;
                char data[64] = {};
                DWORD read = 0;
                const BOOL okay = ReadFile(file, data, sizeof(data), &read, nullptr);
                CloseHandle(file);
                if (!okay) return false;
                response.assign(data, data + read);
            }
            break;

        case ResolveGameFilePath: {
            if (payload.empty()) return false;
            payload.back() = 0;
            const char* requested =
                reinterpret_cast<const char*>(payload.data());
            if (std::strcmp(requested, "bridge_dependency_probe.txt") == 0)
                break; // This must resolve beside the ASI, not through the host.

            std::string normalized_requested(requested);
            for (char& separator : normalized_requested) {
                if (separator == '/') separator = '\\';
            }
            for (std::size_t duplicate = normalized_requested.find("\\\\");
                 duplicate != std::string::npos;
                 duplicate = normalized_requested.find("\\\\")) {
                normalized_requested.replace(duplicate, 2, "\\");
            }
            // Model the production host resolver: plugins may resolve any
            // file or directory relative to the game root, not just test fixtures.
            if (normalized_requested.empty() ||
                normalized_requested[0] == '\\' ||
                normalized_requested.find(':') != std::string::npos)
                return false;

            const std::string game_root_full = FullPath(game_root.c_str());
            if (game_root_full.empty()) return false;
            const std::string requested_game_path =
                game_root_full + "\\" + normalized_requested;
            const std::string resolved_path = FullPath(requested_game_path.c_str());
            if (resolved_path.empty()) return false;

            // Canonicalize before checking containment, rejecting traversal and
            // sibling-prefix paths while allowing in-root directories such as
            // the plugin's own "bridge_test" working directory.
            if (_stricmp(resolved_path.c_str(), game_root_full.c_str()) != 0) {
                const size_t root_length = game_root_full.size();
                if (resolved_path.size() <= root_length ||
                    _strnicmp(resolved_path.c_str(), game_root_full.c_str(),
                        root_length) != 0 ||
                    resolved_path[root_length] != '\\')
                    return false;
            }
            response.assign(resolved_path.begin(), resolved_path.end());
            response.push_back(0);
            break;
        }

        case GetMainModuleInfo: {
            MainModuleInfo info{};
            if (GetMainImageInfo(info)) {
                response.resize(sizeof(info));
                std::memcpy(response.data(), &info, sizeof(info));
            }
            break;
        }

        case GetModuleInfo: {
            if (payload.empty()) return false;
            payload.back() = 0;
            MainModuleInfo info{};
            if (GetLoadedModuleInfo(
                    reinterpret_cast<const char*>(payload.data()), info)) {
                response.resize(sizeof(info));
                std::memcpy(response.data(), &info, sizeof(info));
            }
            break;
        }

        case ReadModuleMemory: {
            if (payload.size() != sizeof(ModuleMemoryRequest)) return false;
            ModuleMemoryRequest module_request{};
            std::memcpy(&module_request, payload.data(), sizeof(module_request));
            if (ValidateLoadedModuleRange(module_request.module_base, module_request.address, module_request.size) &&
                ValidateCommittedRange(module_request.address, module_request.size, false)) {
                response.resize(module_request.size);
                SIZE_T read = 0;
                if (!::ReadProcessMemory(GetCurrentProcess(),
                        reinterpret_cast<const void*>(static_cast<uintptr_t>(module_request.address)),
                        response.data(), module_request.size, &read) || read != module_request.size)
                    response.clear();
            }
            break;
        }

        case WriteModuleMemory: {
            if (payload.size() < sizeof(ModuleMemoryRequest)) return false;
            ModuleMemoryRequest module_request{};
            std::memcpy(&module_request, payload.data(), sizeof(module_request));
            const size_t data_size = payload.size() - sizeof(module_request);
            uint32_t status = 0;
            if (module_request.size && module_request.size <= 4096 && module_request.size == data_size &&
                ValidateLoadedModuleRange(module_request.module_base, module_request.address, module_request.size) &&
                ValidateCommittedRange(module_request.address, module_request.size, true)) {
                void* destination = reinterpret_cast<void*>(static_cast<uintptr_t>(module_request.address));
                DWORD old_protection = 0;
                if (VirtualProtect(destination, module_request.size, PAGE_EXECUTE_READWRITE, &old_protection)) {
                    std::memcpy(destination, payload.data() + sizeof(module_request), module_request.size);
                    FlushInstructionCache(GetCurrentProcess(), destination, module_request.size);
                    DWORD ignored = 0;
                    if (VirtualProtect(destination, module_request.size, old_protection, &ignored))
                        status = 1;
                }
            }
            response.resize(sizeof(status));
            std::memcpy(response.data(), &status, sizeof(status));
            break;
        }


        case vcsml_bridge::QueryProcessMemory: {
            if (payload.size() == sizeof(uint64_t)) {
                uint64_t address = 0;
                std::memcpy(&address, payload.data(), sizeof(address));
                if (ValidateUserProcessRange(address, 1)) {
                    MEMORY_BASIC_INFORMATION memory{};
                    if (VirtualQuery(reinterpret_cast<const void*>(
                            static_cast<uintptr_t>(address)), &memory, sizeof(memory)) == sizeof(memory)) {
                        VCSML_BridgeMemoryInfo info{};
                        info.base_address = static_cast<uint64_t>(
                            reinterpret_cast<uintptr_t>(memory.BaseAddress));
                        info.region_size = static_cast<uint64_t>(memory.RegionSize);
                        info.state = memory.State;
                        info.protect = memory.Protect;
                        info.type = memory.Type;
                        response.resize(sizeof(info));
                        std::memcpy(response.data(), &info, sizeof(info));
                    }
                }
            }
            break;
        }

        case vcsml_bridge::ReadProcessMemory: {
            if (payload.size() != sizeof(MemoryRequest)) return false;
            MemoryRequest memory_request{};
            std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
            if (memory_request.size <= VCSML_BRIDGE_MAX_MESSAGE &&
                ValidateUserProcessRange(memory_request.address, memory_request.size) &&
                ValidateCommittedRange(memory_request.address, memory_request.size, false)) {
                response.resize(memory_request.size);
                SIZE_T read = 0;
                if (!::ReadProcessMemory(GetCurrentProcess(),
                        reinterpret_cast<const void*>(
                            static_cast<uintptr_t>(memory_request.address)),
                        response.data(), memory_request.size, &read) ||
                    read != memory_request.size)
                    response.clear();
            }
            break;
        }

        case vcsml_bridge::WriteProcessMemory: {
            if (payload.size() < sizeof(MemoryRequest)) return false;
            MemoryRequest memory_request{};
            std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
            const size_t data_size = payload.size() - sizeof(memory_request);
            uint32_t status = 0;
            if (memory_request.size && memory_request.size <= 4096 &&
                memory_request.size == data_size &&
                ValidateUserProcessRange(memory_request.address, memory_request.size) &&
                ValidateCommittedRange(memory_request.address, memory_request.size, true)) {
                void* destination = reinterpret_cast<void*>(
                    static_cast<uintptr_t>(memory_request.address));
                DWORD old_protection = 0;
                if (VirtualProtect(destination, memory_request.size,
                        PAGE_EXECUTE_READWRITE, &old_protection)) {
                    std::memcpy(destination, payload.data() + sizeof(memory_request),
                        memory_request.size);
                    FlushInstructionCache(GetCurrentProcess(), destination, memory_request.size);
                    DWORD ignored = 0;
                    if (VirtualProtect(destination, memory_request.size,
                            old_protection, &ignored))
                        status = 1;
                }
            }
            response.resize(sizeof(status));
            std::memcpy(response.data(), &status, sizeof(status));
            break;
        }

        case ReadMainMemory: {
            if (payload.size() != sizeof(MemoryRequest)) return false;
            MemoryRequest memory_request{};
            std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
            MainModuleInfo info{};
            if (GetMainImageInfo(info) &&
                ValidateMainRange(info, memory_request.address, memory_request.size) &&
                ValidateCommittedRange(memory_request.address, memory_request.size, false)) {
                response.resize(memory_request.size);
                SIZE_T read = 0;
                if (!::ReadProcessMemory(GetCurrentProcess(),
                        reinterpret_cast<const void*>(static_cast<uintptr_t>(memory_request.address)),
                        response.data(), memory_request.size, &read) ||
                    read != memory_request.size)
                    response.clear();
            }
            break;
        }

        case WriteMainMemory: {
            if (payload.size() < sizeof(MemoryRequest)) return false;
            MemoryRequest memory_request{};
            std::memcpy(&memory_request, payload.data(), sizeof(memory_request));
            const size_t data_size = payload.size() - sizeof(memory_request);
            MainModuleInfo info{};
            uint32_t status = 0;
            if (memory_request.size <= 4096 &&
                memory_request.size == data_size &&
                GetMainImageInfo(info) &&
                ValidateMainRange(info, memory_request.address, memory_request.size) &&
                ValidateCommittedRange(memory_request.address, memory_request.size, true)) {
                void* destination = reinterpret_cast<void*>(
                    static_cast<uintptr_t>(memory_request.address));
                DWORD old_protection = 0;
                if (VirtualProtect(destination, memory_request.size,
                        PAGE_EXECUTE_READWRITE, &old_protection)) {
                    std::memcpy(destination, payload.data() + sizeof(memory_request),
                        memory_request.size);
                    FlushInstructionCache(GetCurrentProcess(), destination, memory_request.size);
                    DWORD ignored = 0;
                    if (VirtualProtect(destination, memory_request.size,
                            old_protection, &ignored))
                        status = 1;
                }
            }
            response.resize(sizeof(status));
            std::memcpy(response.data(), &status, sizeof(status));
            break;
        }

        case Ready:
            if (payload.size() != sizeof(uint32_t))
                return false;
            {
                uint32_t status = 1;
                std::memcpy(&status, payload.data(), sizeof(status));
                if (!send_response(nullptr, 0)) return false;
                if (status != 0) {
                    std::fprintf(stderr,
                        "Bridge sample initialization failed with status %u.\n",
                        status);
                    return false;
                }
                if (expect_legacy_module) {
                    const std::size_t slash = module_path.find_last_of("\\\\/");
                    if (slash == std::string::npos) return false;
                    const std::string marker_path =
                        module_path.substr(0, slash + 1) +
                        "legacy_dllmain_attach.marker";
                    if (GetFileAttributesA(marker_path.c_str()) ==
                            INVALID_FILE_ATTRIBUTES) {
                        std::fprintf(stderr,
                            "Generic x86 module reached Ready without running DllMain.\\n");
                        return false;
                    }
                    const std::string dependency_marker_path =
                        module_path.substr(0, slash + 1) +
                        "legacy_dependency_loaded.marker";
                    bool dependency_probe_ok = false;
                    for (unsigned int attempt = 0; attempt < 500; ++attempt) {
                        HANDLE marker = CreateFileA(dependency_marker_path.c_str(),
                            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (marker != INVALID_HANDLE_VALUE) {
                            unsigned char value = 0;
                            DWORD bytes_read = 0;
                            const BOOL read_ok = ReadFile(marker, &value,
                                sizeof(value), &bytes_read, nullptr);
                            CloseHandle(marker);
                            dependency_probe_ok = read_ok && bytes_read == 1 &&
                                value == static_cast<unsigned char>('m');
                            break;
                        }
                        Sleep(10);
                    }
                    if (!dependency_probe_ok) {
                        std::fprintf(stderr,
                            "Generic x86 module did not load its dependency with module-local path translation.\\n");
                        return false;
                    }
                    const std::string dynamic_marker_path =
                        module_path.substr(0, slash + 1) +
                        "legacy_dynamic_path_loaded.marker";
                    bool dynamic_probe_ok = false;
                    for (unsigned int attempt = 0; attempt < 500; ++attempt) {
                        HANDLE marker = CreateFileA(dynamic_marker_path.c_str(),
                            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (marker != INVALID_HANDLE_VALUE) {
                            unsigned char value = 0;
                            DWORD bytes_read = 0;
                            const BOOL read_ok = ReadFile(marker, &value,
                                sizeof(value), &bytes_read, nullptr);
                            CloseHandle(marker);
                            dynamic_probe_ok = read_ok && bytes_read == 1 &&
                                value == static_cast<unsigned char>('m');
                            break;
                        }
                        Sleep(10);
                    }
                    if (!dynamic_probe_ok) {
                        std::fprintf(stderr,
                            "Generic x86 module did not redirect dynamically resolved CreateFileA.\\n");
                        return false;
                    }
                    const std::string dynamic_w_marker_path =
                        module_path.substr(0, slash + 1) +
                        "legacy_dynamic_path_w_loaded.marker";
                    bool dynamic_w_probe_ok = false;
                    for (unsigned int attempt = 0; attempt < 500; ++attempt) {
                        HANDLE marker = CreateFileA(dynamic_w_marker_path.c_str(),
                            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (marker != INVALID_HANDLE_VALUE) {
                            unsigned char value = 0;
                            DWORD bytes_read = 0;
                            const BOOL read_ok = ReadFile(marker, &value,
                                sizeof(value), &bytes_read, nullptr);
                            CloseHandle(marker);
                            dynamic_w_probe_ok = read_ok && bytes_read == 1 &&
                                value == static_cast<unsigned char>('m');
                            break;
                        }
                        Sleep(10);
                    }
                    if (!dynamic_w_probe_ok) {
                        std::fprintf(stderr,
                            "Generic x86 module did not redirect dynamically resolved CreateFileW.\\n");
                        return false;
                    }
                    Sleep(50);
                    got_ready = true;
                    return true;
                }
                if (!shutdown_injected) {
                    std::fprintf(stderr,
                        "Bridge sample reached Ready without the expected shutdown injection.\n");
                    return false;
                }
                if (using_rpc_v2 && (!overlay_draw_submitted ||
                        !overlay_registered || !overlay_visible ||
                        !overlay_texture_created || !overlay_texture_written ||
                        !entity_snapshot_requested || entity_basic_info_requests != 2 ||
                        entity_position_requests != 2 || entity_transform_requests != 2)) {
                    std::fprintf(stderr,
                        "Bridge sample reached Ready with an incomplete overlay RPC lifecycle.\\n");
                    return false;
                }
                if (using_rpc_v2 &&
                    (!callback_invoked || callback_registered ||
                     !remote_hook_callback_sent || hook_callback_registered ||
                     remote_hook_registered)) {
                    std::fprintf(stderr,
                        "Bridge sample reached Ready with an incomplete callback/hook lifecycle.\n");
                    return false;
                }
                if (expect_rpc_cancel && !rpc_cancel_observed) {
                    std::fprintf(stderr,
                        "Bridge sample reached Ready without the expected RPC CANCEL frame.\\n");
                    return false;
                }
                got_ready = true;
                return true;
            }

        default:
            return false;
        }

        if (!send_response(response.empty() ? nullptr : response.data(),
            static_cast<DWORD>(response.size()))) {
            std::fprintf(stderr, "[host] failed response for method=%u\n", request.type);
            return false;
        }
        std::fprintf(stderr, "[host] response sent for method=%u\n", request.type);
    }

    return got_ready && (!expect_rpc_cancel || rpc_cancel_observed);
}

int Run(const char* worker_arg, const char* sample_arg, const char* path_stubs_arg,
        const char* dependency_arg, bool offer_rpc_v2,
        bool expect_rpc_cancel = false, bool expect_legacy_module = false) {
    const std::string worker = FullPath(worker_arg);
    const std::string sample_source = FullPath(sample_arg);
    const std::string path_stubs_source = FullPath(path_stubs_arg);
    const std::string dependency_source = FullPath(dependency_arg);
    if (worker.empty() || sample_source.empty() || path_stubs_source.empty() ||
        dependency_source.empty()) return 2;

    char temp_path[MAX_PATH] = {};
    if (!GetTempPathA(MAX_PATH, temp_path)) return 3;
    char game_root[MAX_PATH] = {};
    if (!GetTempFileNameA(temp_path, "vcs", 0, game_root)) return 4;
    DeleteFileA(game_root);
    if (!CreateDirectoryA(game_root, nullptr)) return 5;

    // Exercise a regular Mod Loader folder rather than one of the
    // special scripts/plugins/mss roots that translate to the game root.
    const std::string module_directory = std::string(game_root) + "\\bridge_test";
    if (!CreateDirectoryA(module_directory.c_str(), nullptr)) {
        RemoveDirectoryA(game_root);
        return 15;
    }
    const std::string module_path = module_directory + "\\bridge_sample_x86.dll";
    if (!CopyFileA(sample_source.c_str(), module_path.c_str(), FALSE)) {
        RemoveDirectoryA(module_directory.c_str());
        RemoveDirectoryA((std::string(game_root) + "\\mods").c_str());
        RemoveDirectoryA(game_root);
        return 16;
    }
    const std::string path_stubs_path =
        module_directory + "\\vcs-bridge-path-stubs-x86.dll";
    if (!CopyFileA(path_stubs_source.c_str(), path_stubs_path.c_str(), FALSE)) {
        DeleteFileA(module_path.c_str());
        RemoveDirectoryA(module_directory.c_str());
        RemoveDirectoryA(game_root);
        return 26;
    }
    const std::string module_probe_path = module_directory + "\\bridge_module_probe.txt";
    const std::string shutdown_probe_path =
        module_directory + "\\bridge_shutdown_probe.txt";
    HANDLE module_probe = CreateFileA(module_probe_path.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (module_probe == INVALID_HANDLE_VALUE) return 17;
    const char module_probe_data[] = "module-local-ok";
    DWORD module_probe_written = 0;
    const BOOL module_probe_ok = WriteFile(module_probe, module_probe_data,
        static_cast<DWORD>(sizeof(module_probe_data) - 1), &module_probe_written, nullptr);
    CloseHandle(module_probe);
    if (!module_probe_ok || module_probe_written != sizeof(module_probe_data) - 1)
        return 18;

    // Use a non-special mod directory so the sample's resources resolve beside
    // the ASI. A same-name game-root file verifies module-local precedence.
    const std::string root_module_probe_path =
        std::string(game_root) + "\\bridge_module_probe.txt";
    HANDLE root_module_probe = CreateFileA(root_module_probe_path.c_str(),
        GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (root_module_probe == INVALID_HANDLE_VALUE) return 25;
    const char root_module_probe_data[] = "root-translation-ok";
    DWORD root_module_probe_written = 0;
    const BOOL root_module_probe_ok = WriteFile(root_module_probe,
        root_module_probe_data,
        static_cast<DWORD>(sizeof(root_module_probe_data) - 1),
        &root_module_probe_written, nullptr);
    CloseHandle(root_module_probe);
    if (!root_module_probe_ok ||
        root_module_probe_written != sizeof(root_module_probe_data) - 1)
        return 25;

    const std::string dependency_probe_name = "bridge_dependency_probe.txt";
    const std::string module_dependency_probe_path =
        module_directory + "\\" + dependency_probe_name;
    const std::string root_dependency_probe_path =
        std::string(game_root) + "\\" + dependency_probe_name;
    const auto write_probe_byte = [](const std::string& path, char value) {
        HANDLE output = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const BOOL okay = WriteFile(output, &value, 1, &written, nullptr);
        CloseHandle(output);
        return okay != FALSE && written == 1;
    };
    if (!write_probe_byte(module_dependency_probe_path, 'm') ||
        !write_probe_byte(root_dependency_probe_path, 'r'))
        return 27;

    const std::string root_cwd_probe_directory =
        std::string(game_root) + "\\bridge_cwd_probe";
    const std::string module_cwd_probe_directory =
        module_directory + "\\bridge_cwd_probe";
    if (!CreateDirectoryA(root_cwd_probe_directory.c_str(), nullptr) ||
        !CreateDirectoryA(module_cwd_probe_directory.c_str(), nullptr))
        return 31;
    const std::string root_cwd_probe_path =
        root_cwd_probe_directory + "\\bridge_cwd_probe.txt";
    const std::string module_cwd_probe_path =
        module_cwd_probe_directory + "\\bridge_cwd_probe.txt";
    if (!write_probe_byte(root_cwd_probe_path, 'r') ||
        !write_probe_byte(module_cwd_probe_path, 'm'))
        return 32;

    const std::string root_only_cwd_directory =
        std::string(game_root) + "\\bridge_root_only_cwd";
    if (!CreateDirectoryA(root_only_cwd_directory.c_str(), nullptr)) return 33;
    const std::string root_only_cwd_probe_path =
        root_only_cwd_directory + "\\bridge_root_only_probe.txt";
    if (!write_probe_byte(root_only_cwd_probe_path, 'r')) return 34;

    char dependency_directory[MAX_PATH] = {};
    if (!GetTempFileNameA(temp_path, "vcd", 0, dependency_directory))
        return 28;
    DeleteFileA(dependency_directory);
    if (!CreateDirectoryA(dependency_directory, nullptr))
        return 29;
    const std::string dependency_path =
        std::string(dependency_directory) + "\\bridge_dependency_x86.dll";
    if (!CopyFileA(dependency_source.c_str(), dependency_path.c_str(), FALSE))
        return 30;
    const std::string module_dependency_path =
        module_directory + "\\bridge_dependency_x86.dll";
    if (!CopyFileA(dependency_source.c_str(), module_dependency_path.c_str(), FALSE))
        return 35;

    const std::string module_profile_path =
        module_directory + "\\bridge_profile.ini";
    const std::string root_profile_path =
        std::string(game_root) + "\\bridge_profile.ini";
    const char module_profile_data[] = "[bridge]\r\npath=module-profile\r\n";
    const char root_profile_data[] = "[bridge]\r\npath=root-profile\r\n";
    const auto write_profile = [](const std::string& path, const char* data, DWORD size) {
        HANDLE output = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const BOOL okay = WriteFile(output, data, size, &written, nullptr);
        CloseHandle(output);
        return okay != FALSE && written == size;
    };
    if (!write_profile(module_profile_path, module_profile_data,
            static_cast<DWORD>(sizeof(module_profile_data) - 1)) ||
        !write_profile(root_profile_path, root_profile_data,
            static_cast<DWORD>(sizeof(root_profile_data) - 1)))
        return 26;

    const std::string probe_path = std::string(game_root) + "\\bridge_probe.txt";
    HANDLE probe = CreateFileA(probe_path.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (probe == INVALID_HANDLE_VALUE) {
        RemoveDirectoryA(game_root);
        return 6;
    }
    const char probe_data[] = "bridge-test-ok";
    DWORD written = 0;
    const BOOL probe_written = WriteFile(probe, probe_data,
        static_cast<DWORD>(sizeof(probe_data) - 1), &written, nullptr);
    CloseHandle(probe);
    if (!probe_written || written != sizeof(probe_data) - 1) {
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 7;
    }

    const std::string resolve_probe_path =
        std::string(game_root) + "\\\\bridge_resolve_probe.txt";
    HANDLE resolve_probe = CreateFileA(resolve_probe_path.c_str(), GENERIC_WRITE, 0,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (resolve_probe == INVALID_HANDLE_VALUE) return 22;
    const char resolve_probe_data[] = "resolve-path-ok";
    DWORD resolve_probe_written = 0;
    const BOOL resolve_probe_ok = WriteFile(resolve_probe, resolve_probe_data,
        static_cast<DWORD>(sizeof(resolve_probe_data) - 1),
        &resolve_probe_written, nullptr);
    CloseHandle(resolve_probe);
    if (!resolve_probe_ok ||
        resolve_probe_written != sizeof(resolve_probe_data) - 1) {
        DeleteFileA(resolve_probe_path.c_str());
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 23;
    }

    const std::string pipe_name = std::string(VCSML_BRIDGE_PIPE_PREFIX) +
        "_test_" + std::to_string(GetCurrentProcessId());
    HANDLE pipe = CreateNamedPipeA(pipe_name.c_str(), PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
        VCSML_BRIDGE_MAX_MESSAGE, VCSML_BRIDGE_MAX_MESSAGE, 5000, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return 8;

    std::string command = Quote(worker) + " --pipe " + Quote(pipe_name) +
        " --module " + Quote(module_path);
    std::vector<char> command_line(command.begin(), command.end());
    command_line.push_back(0);

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    char previous_dependency_environment[MAX_PATH] = {};
    const DWORD previous_dependency_environment_length = GetEnvironmentVariableA(
        "VCSML_BRIDGE_TEST_DEPENDENCY", previous_dependency_environment,
        static_cast<DWORD>(sizeof(previous_dependency_environment)));
    if (previous_dependency_environment_length >= sizeof(previous_dependency_environment))
        return 31;
    char previous_module_dependency_environment[MAX_PATH] = {};
    const DWORD previous_module_dependency_environment_length = GetEnvironmentVariableA(
        "VCSML_BRIDGE_TEST_MODULE_DEPENDENCY",
        previous_module_dependency_environment,
        static_cast<DWORD>(sizeof(previous_module_dependency_environment)));
    char previous_rpc_cancel_environment[8] = {};
    const DWORD previous_rpc_cancel_environment_length = GetEnvironmentVariableA(
        "VCSML_BRIDGE_TEST_EXPECT_RPC_CANCEL", previous_rpc_cancel_environment,
        static_cast<DWORD>(sizeof(previous_rpc_cancel_environment)));
    if (previous_rpc_cancel_environment_length >=
        sizeof(previous_rpc_cancel_environment))
        return 38;
    if (previous_module_dependency_environment_length >=
        sizeof(previous_module_dependency_environment))
        return 36;
    if (!SetEnvironmentVariableA("VCSML_BRIDGE_TEST_DEPENDENCY",
            dependency_path.c_str()))
        return 32;
    if (!SetEnvironmentVariableA("VCSML_BRIDGE_TEST_MODULE_DEPENDENCY",
            module_dependency_path.c_str())) {
        SetEnvironmentVariableA("VCSML_BRIDGE_TEST_DEPENDENCY",
            previous_dependency_environment_length
                ? previous_dependency_environment : nullptr);
        return 37;
    }
    if (!SetEnvironmentVariableA("VCSML_BRIDGE_TEST_EXPECT_RPC_CANCEL",
            expect_rpc_cancel ? "1" : nullptr))
        return 39;
    std::fprintf(stderr, "[host] launching worker: %s\n", worker.c_str());
    const BOOL process_created = CreateProcessA(worker.c_str(), command_line.data(),
        nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, game_root, &startup, &process);
    SetEnvironmentVariableA("VCSML_BRIDGE_TEST_EXPECT_RPC_CANCEL",
        previous_rpc_cancel_environment_length
            ? previous_rpc_cancel_environment : nullptr);
    SetEnvironmentVariableA("VCSML_BRIDGE_TEST_DEPENDENCY",
        previous_dependency_environment_length
            ? previous_dependency_environment : nullptr);
    SetEnvironmentVariableA("VCSML_BRIDGE_TEST_MODULE_DEPENDENCY",
        previous_module_dependency_environment_length
            ? previous_module_dependency_environment : nullptr);
    if (!process_created) {
        CloseHandle(pipe);
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 9;
    }
    CloseHandle(process.hThread);

    std::fprintf(stderr, "[host] waiting for worker pipe connection; pid=%lu\n",
        static_cast<unsigned long>(process.dwProcessId));
    DWORD pipe_mode = PIPE_NOWAIT;
    if (!SetNamedPipeHandleState(pipe, &pipe_mode, nullptr, nullptr)) {
        std::fprintf(stderr, "[host] could not enable nonblocking pipe connect; error=%lu\\n",
            static_cast<unsigned long>(GetLastError()));
        TerminateProcess(process.hProcess, 10);
        WaitForSingleObject(process.hProcess, 1000);
        CloseHandle(process.hProcess);
        CloseHandle(pipe);
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 10;
    }
    std::fprintf(stderr, "[host] waiting for worker pipe connection; pid=%lu\\n",
        static_cast<unsigned long>(process.dwProcessId));
    bool connected = false;
    const ULONGLONG connect_deadline = GetTickCount64() + 15000;
    while (GetTickCount64() < connect_deadline) {
        if (ConnectNamedPipe(pipe, nullptr)) {
            connected = true;
            break;
        }
        const DWORD connect_error = GetLastError();
        if (connect_error == ERROR_PIPE_CONNECTED) {
            connected = true;
            break;
        }
        if (connect_error != ERROR_PIPE_LISTENING && connect_error != ERROR_NO_DATA) {
            std::fprintf(stderr, "[host] ConnectNamedPipe failed; error=%lu\\n",
                static_cast<unsigned long>(connect_error));
            break;
        }
        if (WaitForSingleObject(process.hProcess, 10) == WAIT_OBJECT_0) {
            DWORD worker_exit = 0;
            GetExitCodeProcess(process.hProcess, &worker_exit);
            std::fprintf(stderr, "[host] worker exited before pipe connection; exit=%lu\\n",
                static_cast<unsigned long>(worker_exit));
            break;
        }
        Sleep(10);
    }
    pipe_mode = PIPE_READMODE_BYTE | PIPE_WAIT;
    SetNamedPipeHandleState(pipe, &pipe_mode, nullptr, nullptr);
    if (!connected) {
        DWORD worker_exit = STILL_ACTIVE;
        GetExitCodeProcess(process.hProcess, &worker_exit);
        std::fprintf(stderr, "[host] worker pipe connection timed out; exit=%lu\\n",
            static_cast<unsigned long>(worker_exit));
        if (worker_exit == STILL_ACTIVE) TerminateProcess(process.hProcess, 10);
        WaitForSingleObject(process.hProcess, 1000);
        CloseHandle(process.hProcess);
        CloseHandle(pipe);
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 10;
    }
    std::fprintf(stderr, "[host] worker pipe connected\\n");

    std::fprintf(stderr, "[host] worker pipe connected\n");
    MessageHeader hello{};
    if (!ReadExact(pipe, &hello, sizeof(hello)) ||
        hello.magic != kMagic || hello.version != kVersion ||
        hello.type != Hello || hello.payload_size > 4096) {
        TerminateProcess(process.hProcess, 11);
        WaitForSingleObject(process.hProcess, 1000);
        CloseHandle(process.hProcess);
        CloseHandle(pipe);
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 11;
    }

    std::vector<char> hello_payload(hello.payload_size);
    if (hello.payload_size &&
        !ReadExact(pipe, hello_payload.data(), hello.payload_size)) {
        TerminateProcess(process.hProcess, 12);
        WaitForSingleObject(process.hProcess, 1000);
        CloseHandle(process.hProcess);
        CloseHandle(pipe);
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 12;
    }

    MessageHeader hello_response{};
    hello_response.magic = kMagic;
    hello_response.version = kVersion;
    hello_response.type = Hello | kResponseBit;
    hello_response.request_id = hello.request_id;
    vcsml_bridge::rpc::HelloPayload host_rpc_offer{};
    host_rpc_offer.min_major = vcsml_bridge::rpc::kMajorVersion;
    host_rpc_offer.max_major = vcsml_bridge::rpc::kMajorVersion;
    host_rpc_offer.min_minor = vcsml_bridge::rpc::kMinorVersion;
    host_rpc_offer.max_minor = vcsml_bridge::rpc::kMinorVersion;
    host_rpc_offer.supported_features =
        vcsml_bridge::rpc::FeatureRequestMultiplexing |
        vcsml_bridge::rpc::FeatureCallbacks |
        vcsml_bridge::rpc::FeatureRemoteHooks |
        vcsml_bridge::rpc::FeatureSemanticAdapters |
                vcsml_bridge::rpc::FeatureOverlayRuntime;
    host_rpc_offer.max_payload_size = vcsml_bridge::rpc::kDefaultMaxPayload;
    hello_response.payload_size = offer_rpc_v2
        ? static_cast<uint32_t>(sizeof(host_rpc_offer)) : 0;
    bool rpc_v2_active = false;
    bool rpc_cancel_observed = false;
    std::fprintf(stderr, "[host] HELLO received; sending %s response\n",
        offer_rpc_v2 ? "RPC v2 offer" : "legacy-only");
    if (!WriteExact(pipe, &hello_response, sizeof(hello_response)) ||
        (offer_rpc_v2 &&
            !WriteExact(pipe, &host_rpc_offer, sizeof(host_rpc_offer))) ||
        !ServiceRequests(pipe, game_root, module_path, rpc_v2_active,
            expect_rpc_cancel, rpc_cancel_observed, expect_legacy_module) ||
        rpc_v2_active != offer_rpc_v2) {
        std::fprintf(stderr, "Bridge IPC service phase failed.\n");
        TerminateProcess(process.hProcess, 13);
        WaitForSingleObject(process.hProcess, 1000);
        CloseHandle(process.hProcess);
        CloseHandle(pipe);
        DeleteFileA(probe_path.c_str());
        RemoveDirectoryA(game_root);
        return 13;
    }

    bool shutdown_sent = false;
    if (rpc_v2_active) {
        vcsml_bridge::rpc::MessageHeader shutdown{};
        shutdown.magic = vcsml_bridge::rpc::kMagic;
        shutdown.major = vcsml_bridge::rpc::kMajorVersion;
        shutdown.minor = vcsml_bridge::rpc::kMinorVersion;
        shutdown.header_size = static_cast<uint32_t>(sizeof(shutdown));
        shutdown.message_kind = vcsml_bridge::rpc::Event;
        shutdown.flags = vcsml_bridge::rpc::HeaderFlagControl;
        shutdown_sent = WriteExact(pipe, &shutdown, sizeof(shutdown));
    } else {
        MessageHeader shutdown{};
        shutdown.magic = kMagic;
        shutdown.version = kVersion;
        shutdown.type = Shutdown;
        shutdown_sent = WriteExact(pipe, &shutdown, sizeof(shutdown));
    }
    if (!shutdown_sent) {
        std::fprintf(stderr, "Could not send bridge worker shutdown request.\\n");
    }
    const DWORD wait = WaitForSingleObject(process.hProcess, 5000);
    const std::string legacy_attach_marker_path =
        module_directory + "\\\\legacy_dllmain_attach.marker";
    const std::string legacy_detach_marker_path =
        module_directory + "\\\\legacy_dllmain_detach.marker";
    const std::string legacy_dependency_marker_path =
        module_directory + "\\\\legacy_dependency_loaded.marker";
    const std::string legacy_dynamic_marker_path =
        module_directory + "\\\\legacy_dynamic_path_loaded.marker";
    const bool legacy_attach_marker_ok =
        GetFileAttributesA(legacy_attach_marker_path.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool legacy_detach_marker_ok =
        GetFileAttributesA(legacy_detach_marker_path.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool legacy_dependency_marker_ok =
        GetFileAttributesA(legacy_dependency_marker_path.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool legacy_dynamic_marker_ok =
        GetFileAttributesA(legacy_dynamic_marker_path.c_str()) != INVALID_FILE_ATTRIBUTES;
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    DWORD exit_code = STILL_ACTIVE;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exit_code);
    if (wait != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 14);

    CloseHandle(process.hProcess);
    DeleteFileA(probe_path.c_str());
    DeleteFileA(module_dependency_probe_path.c_str());
    DeleteFileA(root_dependency_probe_path.c_str());
    DeleteFileA(root_cwd_probe_path.c_str());
    DeleteFileA(module_cwd_probe_path.c_str());
    DeleteFileA(root_only_cwd_probe_path.c_str());
    RemoveDirectoryA(root_cwd_probe_directory.c_str());
    RemoveDirectoryA(module_cwd_probe_directory.c_str());
    RemoveDirectoryA(root_only_cwd_directory.c_str());
    HANDLE shutdown_probe = CreateFileA(shutdown_probe_path.c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool shutdown_marker_ok = false;
    char shutdown_marker_text[2048] = {};
    if (shutdown_probe != INVALID_HANDLE_VALUE) {
        DWORD marker_size = 0;
        const BOOL marker_read = ReadFile(shutdown_probe, shutdown_marker_text,
            static_cast<DWORD>(sizeof(shutdown_marker_text) - 1),
            &marker_size, nullptr);
        if (marker_read && marker_size < sizeof(shutdown_marker_text))
            shutdown_marker_text[marker_size] = '\0';
        const char expected_marker[] = "shutdown-ok";
        shutdown_marker_ok = marker_read != FALSE &&
            marker_size == sizeof(expected_marker) - 1 &&
            std::memcmp(shutdown_marker_text, expected_marker,
                sizeof(expected_marker) - 1) == 0;
        CloseHandle(shutdown_probe);
    }

    DeleteFileA(shutdown_probe_path.c_str());
    DeleteFileA(module_probe_path.c_str());
    DeleteFileA(root_module_probe_path.c_str());
    DeleteFileA(module_profile_path.c_str());
    DeleteFileA(root_profile_path.c_str());
    const std::string resolved_path_probe_path =
        module_directory + "\\\\bridge_resolve_path_probe.txt";
    HANDLE resolved_path_probe = CreateFileA(resolved_path_probe_path.c_str(),
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    bool resolved_path_ok = false;
    if (resolved_path_probe != INVALID_HANDLE_VALUE) {
        char resolved_data[MAX_PATH] = {};
        DWORD resolved_size = 0;
        const BOOL resolved_read = ReadFile(resolved_path_probe, resolved_data,
            static_cast<DWORD>(sizeof(resolved_data)), &resolved_size, nullptr);
        const std::string expected_resolved_path = FullPath(resolve_probe_path.c_str());
        resolved_path_ok = resolved_read && expected_resolved_path.size() == resolved_size &&
            std::memcmp(resolved_data, expected_resolved_path.data(), resolved_size) == 0;
        CloseHandle(resolved_path_probe);
    }
    DeleteFileA(resolved_path_probe_path.c_str());
    DeleteFileA(resolve_probe_path.c_str());
    const std::string write_probe_path = module_directory + "\\bridge_write_probe.txt";
    HANDLE write_probe = CreateFileA(write_probe_path.c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool write_probe_ok = false;
    if (write_probe != INVALID_HANDLE_VALUE) {
        char written_data[64] = {};
        DWORD written_size = 0;
        const BOOL read_ok = ReadFile(write_probe, written_data, sizeof(written_data),
            &written_size, nullptr);
        const char expected_write[] = "bridge-module-write-ok";
        write_probe_ok = read_ok && written_size == sizeof(expected_write) - 1 &&
            std::memcmp(written_data, expected_write, sizeof(expected_write) - 1) == 0;
        CloseHandle(write_probe);
    }
    DeleteFileA(write_probe_path.c_str());
    DeleteFileA((module_directory + "\\bridge_typed_write_probe.txt").c_str());
    DeleteFileA(legacy_attach_marker_path.c_str());
    DeleteFileA(legacy_detach_marker_path.c_str());
    DeleteFileA(legacy_dependency_marker_path.c_str());
    DeleteFileA(legacy_dynamic_marker_path.c_str());
    DeleteFileA(module_path.c_str());
    DeleteFileA(path_stubs_path.c_str());
    DeleteFileA(module_dependency_path.c_str());
    RemoveDirectoryA(module_directory.c_str());
    DeleteFileA(dependency_path.c_str());
    RemoveDirectoryA(dependency_directory);
    RemoveDirectoryA(game_root);

    if (expect_legacy_module) {
        if (wait != WAIT_OBJECT_0 || exit_code != 0 ||
            !legacy_attach_marker_ok || !legacy_detach_marker_ok ||
            !legacy_dependency_marker_ok || !legacy_dynamic_marker_ok) {
            std::fprintf(stderr,
                "Generic x86 ASI lifecycle failed: wait=0x%08lX exit=%lu attach=%u detach=%u\\n",
                static_cast<unsigned long>(wait),
                static_cast<unsigned long>(exit_code),
                legacy_attach_marker_ok ? 1u : 0u,
                legacy_detach_marker_ok ? 1u : 0u);
            return 40;
        }
        std::puts("VCS x86 generic legacy ASI DllMain/path lifecycle test passed.");
        return 0;
    }
    if (wait != WAIT_OBJECT_0 || exit_code != 0) {
        std::fprintf(stderr,
            "Bridge worker process did not exit cleanly: wait=0x%08lX exit=%lu shutdown_marker=%u\\n",
            static_cast<unsigned long>(wait),
            static_cast<unsigned long>(exit_code),
            shutdown_marker_ok ? 1u : 0u);
        return 14;
    }
    if (!write_probe_ok) {
        std::fprintf(stderr, "Bridge module write service did not persist module-local data.\\n");
        return 20;
    }
    if (!shutdown_marker_ok) {
        std::fprintf(stderr,
            "Bridge module shutdown callback did not use its translated module directory. Marker: %s\\n",
            shutdown_marker_text[0] ? shutdown_marker_text : "<missing>");
        return 19;
    }
    if (!resolved_path_ok) {
        std::fprintf(stderr, "Bridge module could not resolve the VCSFS-selected game path through RPC.\\n");
        return 24;
    }
    std::puts("VCS x86 bridge IPC smoke test passed.");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::fprintf(stderr, "[host] test process started; argc=%d\n", argc);
    if (argc != 6) return 1;
    const int smoke_result = Run(argv[1], argv[2], argv[4], argv[5], true);
    if (smoke_result != 0) return smoke_result;
    const int rpc_cancel_result =
        Run(argv[1], argv[2], argv[4], argv[5], true, true);
    if (rpc_cancel_result != 0) {
        std::fprintf(stderr,
            "The x86 bridge failed the RPC timeout/CANCEL round-trip test; result=%d\\n",
            rpc_cancel_result);
        return 23;
    }
    std::puts("VCS x86 bridge RPC timeout/CANCEL test passed.");
    const int legacy_fallback_result =
        Run(argv[1], argv[2], argv[4], argv[5], false);
    if (legacy_fallback_result != 0) {
        std::fprintf(stderr,
            "The x86 bridge worker failed to retain the v1 transport with a legacy host; result=%d\n",
            legacy_fallback_result);
        return 22;
    }
    std::puts("VCS x86 bridge legacy-host fallback test passed.");
    const int generic_legacy_result =
        Run(argv[1], argv[3], argv[4], argv[5], true, false, true);
    if (generic_legacy_result != 0) {
        std::fprintf(stderr,
            "A plain x86 ASI without VCSML exports failed its DllMain/path lifecycle test; result=%d\\n",
            generic_legacy_result);
        return 21;
    }
    return 0;
}
