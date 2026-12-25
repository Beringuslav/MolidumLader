#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include "legacy_plugin_worker.hpp"
#include <modloader/vcs_bridge/pe_image.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>
#include <modloader/vcs_x64/legacy_overlay_owner_registry.hpp>
#pragma warning(push)
#pragma warning(disable: 4201 4706 4996)
#include <modloader/modloader.hpp>
#pragma warning(pop)
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <string>
#include <vector>

using namespace modloader;
using namespace modloader::vcs_legacy_plugin;

namespace {
constexpr uint32_t kLegacyHostServiceId = 0x4D4C0001u;
constexpr uint32_t kLegacyHostAdapterServiceId = 0x4D4C0002u;
constexpr uint32_t kLegacyHostAdapterLifecycleServiceId = 0x4D4C0003u;
constexpr uint32_t kLegacyHostAdapterBackgroundServiceId = 0x4D4C0004u;
constexpr uint64_t kLegacyEntityProbeHandle = 0xE123456789ABCDEFull;
constexpr uint32_t kLegacyHostPluginUnloadedServiceId =
    VCSML_LEGACY_HOST_SERVICE_PLUGIN_UNLOADED;
constexpr uint32_t kAdapterPluginLoadEvent = 0xAABBCCDDu;
constexpr uint32_t kAdapterPluginUnloadEvent = 0xDDCCBBAAu;

struct LegacyAdapterLifecycleProbe {
    std::mutex mutex;
    std::vector<uint64_t> loaded_plugin_ids;
    std::vector<uint64_t> unloaded_plugin_ids;
    std::vector<uint64_t> cleaned_plugin_ids;
    std::vector<uint64_t> background_service_plugin_ids;
    std::vector<uint64_t> background_service_rejected_plugin_ids;
    std::vector<uint64_t> entity_position_attempt_plugin_ids;
    std::vector<uint32_t> entity_position_service_statuses;
    std::vector<uint64_t> entity_position_plugin_ids;
    std::vector<uint64_t> entity_position_handles;
    std::vector<uint64_t> entity_position_api_success_plugin_ids;
    std::vector<uint64_t> entity_position_api_failed_plugin_ids;
    std::vector<uint64_t> overlay_registered_plugin_ids;
    std::vector<uint64_t> overlay_unregistered_plugin_ids;
    std::vector<uint64_t> overlay_auto_cleaned_plugin_ids;
    std::vector<uint64_t> active_overlay_plugin_ids;
    std::vector<int32_t> overlay_z_orders;
    std::vector<std::string> loaded_module_paths;
};
LegacyAdapterLifecycleProbe g_adapter_lifecycle_probe;

uint32_t __cdecl LegacyHostServiceProbe(uint64_t plugin_id, uint32_t service_id,
    const void* input, uint32_t input_size, void* output,
    uint32_t* inout_output_size, void* context) {
    if (!inout_output_size)
        return HostServiceStatusInvalidArgument;

    if (service_id == kLegacyHostPluginUnloadedServiceId) {
        if (!plugin_id || input || input_size != 0)
            return HostServiceStatusInvalidArgument;
        auto* probe = static_cast<LegacyAdapterLifecycleProbe*>(context);
        if (!probe) return HostServiceStatusInvalidArgument;
        {
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->cleaned_plugin_ids.push_back(plugin_id);
            for (auto it = probe->active_overlay_plugin_ids.begin();
                    it != probe->active_overlay_plugin_ids.end();) {
                if (*it == plugin_id) {
                    probe->overlay_auto_cleaned_plugin_ids.push_back(plugin_id);
                    it = probe->active_overlay_plugin_ids.erase(it);
                } else {
                    ++it;
                }
            }
        }
        *inout_output_size = 0;
        return HostServiceStatusSuccess;
    }
    if (!input) return HostServiceStatusInvalidArgument;

    if (service_id == VCSML_LEGACY_HOST_SERVICE_ENTITY(
            vcsml_bridge::rpc::ServiceEntityGetPosition)) {
        auto* probe = static_cast<LegacyAdapterLifecycleProbe*>(context);
        if (!probe) return HostServiceStatusInvalidArgument;
        auto record_status = [&](uint32_t status) {
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->entity_position_attempt_plugin_ids.push_back(plugin_id);
            probe->entity_position_service_statuses.push_back(status);
            return status;
        };
        if (!plugin_id || !input ||
            !vcsml_bridge::rpc::ValidateServiceArguments(
                vcsml_bridge::rpc::ServiceEntityGetPosition, input, input_size))
            return record_status(HostServiceStatusInvalidArgument);
        vcsml_bridge::rpc::ValueHeader argument{};
        std::memcpy(&argument, input, sizeof(argument));
        if (argument.field_id != 1 ||
            argument.value_type != vcsml_bridge::rpc::ValueUInt64 ||
            argument.value_size != sizeof(uint64_t))
            return record_status(HostServiceStatusInvalidArgument);
        uint64_t handle = 0;
        std::memcpy(&handle,
            static_cast<const unsigned char*>(input) + sizeof(argument),
            sizeof(handle));
        if (handle != kLegacyEntityProbeHandle)
            return record_status(HostServiceStatusFailed);
        const float values[3] = {321.25f, -45.5f, 6.75f};
        unsigned char encoded[
            3 * (sizeof(vcsml_bridge::rpc::ValueHeader) + sizeof(float))] = {};
        uint32_t encoded_size = 0;
        auto append_value = [&](uint32_t field_id, const float& value) {
            vcsml_bridge::rpc::ValueHeader header{};
            header.field_id = field_id;
            header.value_type = vcsml_bridge::rpc::ValueFloat32;
            header.value_size = static_cast<uint32_t>(sizeof(value));
            std::memcpy(encoded + encoded_size, &header, sizeof(header));
            encoded_size += static_cast<uint32_t>(sizeof(header));
            std::memcpy(encoded + encoded_size, &value, sizeof(value));
            encoded_size += static_cast<uint32_t>(sizeof(value));
        };
        append_value(1, values[0]);
        append_value(2, values[1]);
        append_value(3, values[2]);
        if (*inout_output_size < encoded_size) {
            *inout_output_size = encoded_size;
            return record_status(HostServiceStatusBufferTooSmall);
        }
        if (!output) return record_status(HostServiceStatusInvalidArgument);
        std::memcpy(output, encoded, encoded_size);
        *inout_output_size = encoded_size;
        {
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->entity_position_attempt_plugin_ids.push_back(plugin_id);
            probe->entity_position_service_statuses.push_back(
                HostServiceStatusSuccess);
            probe->entity_position_plugin_ids.push_back(plugin_id);
            probe->entity_position_handles.push_back(handle);
        }
        return HostServiceStatusSuccess;
    }

    if (service_id == VCSML_LEGACY_HOST_SERVICE_OVERLAY(
            vcsml_bridge::rpc::ServiceOverlayRegister)) {
        if (!plugin_id || !input ||
            !vcsml_bridge::rpc::ValidateServiceArguments(
                vcsml_bridge::rpc::ServiceOverlayRegister, input, input_size))
            return HostServiceStatusInvalidArgument;
        vcsml_bridge::rpc::ValueHeader argument{};
        std::memcpy(&argument, input, sizeof(argument));
        if (argument.field_id != 1 ||
            argument.value_type != vcsml_bridge::rpc::ValueInt32 ||
            argument.value_size != sizeof(int32_t))
            return HostServiceStatusInvalidArgument;
        int32_t z_order = 0;
        std::memcpy(&z_order,
            static_cast<const unsigned char*>(input) + sizeof(argument),
            sizeof(z_order));
        const uint64_t token = plugin_id | 0x8000000000000000ull;
        const uint32_t generation = 1;
        unsigned char encoded[
            2 * sizeof(vcsml_bridge::rpc::ValueHeader) +
            sizeof(token) + sizeof(generation)] = {};
        uint32_t encoded_size = 0;
        auto append_value = [&](uint32_t field_id, uint16_t type,
                const void* value, uint32_t size) {
            vcsml_bridge::rpc::ValueHeader header{};
            header.field_id = field_id;
            header.value_type = type;
            header.value_size = size;
            std::memcpy(encoded + encoded_size, &header, sizeof(header));
            encoded_size += static_cast<uint32_t>(sizeof(header));
            std::memcpy(encoded + encoded_size, value, size);
            encoded_size += size;
        };
        append_value(1, vcsml_bridge::rpc::ValueUInt64, &token, sizeof(token));
        append_value(2, vcsml_bridge::rpc::ValueUInt32,
            &generation, sizeof(generation));
        if (*inout_output_size < encoded_size) {
            *inout_output_size = encoded_size;
            return HostServiceStatusBufferTooSmall;
        }
        if (!output) return HostServiceStatusInvalidArgument;
        std::memcpy(output, encoded, encoded_size);
        *inout_output_size = encoded_size;
        auto* probe = static_cast<LegacyAdapterLifecycleProbe*>(context);
        if (!probe) return HostServiceStatusInvalidArgument;
        {
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->overlay_registered_plugin_ids.push_back(plugin_id);
            probe->active_overlay_plugin_ids.push_back(plugin_id);
            probe->overlay_z_orders.push_back(z_order);
        }
        return HostServiceStatusSuccess;
    }
    if (service_id == VCSML_LEGACY_HOST_SERVICE_OVERLAY(
            vcsml_bridge::rpc::ServiceOverlayUnregister)) {
        if (!plugin_id || !input ||
            !vcsml_bridge::rpc::ValidateServiceArguments(
                vcsml_bridge::rpc::ServiceOverlayUnregister, input, input_size))
            return HostServiceStatusInvalidArgument;
        vcsml_bridge::rpc::ValueHeader token_header{};
        std::memcpy(&token_header, input, sizeof(token_header));
        if (token_header.field_id != 1 ||
            token_header.value_type != vcsml_bridge::rpc::ValueUInt64 ||
            token_header.value_size != sizeof(uint64_t))
            return HostServiceStatusInvalidArgument;
        uint64_t token = 0;
        std::memcpy(&token,
            static_cast<const unsigned char*>(input) + sizeof(token_header),
            sizeof(token));
        const uint32_t second_offset =
            static_cast<uint32_t>(sizeof(token_header) + sizeof(token));
        vcsml_bridge::rpc::ValueHeader generation_header{};
        std::memcpy(&generation_header,
            static_cast<const unsigned char*>(input) + second_offset,
            sizeof(generation_header));
        if (generation_header.field_id != 2 ||
            generation_header.value_type != vcsml_bridge::rpc::ValueUInt32 ||
            generation_header.value_size != sizeof(uint32_t))
            return HostServiceStatusInvalidArgument;
        uint32_t generation = 0;
        std::memcpy(&generation,
            static_cast<const unsigned char*>(input) + second_offset +
                sizeof(generation_header), sizeof(generation));
        if (token != (plugin_id | 0x8000000000000000ull) || generation != 1)
            return HostServiceStatusInvalidArgument;
        auto* probe = static_cast<LegacyAdapterLifecycleProbe*>(context);
        if (!probe) return HostServiceStatusInvalidArgument;
        {
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->overlay_unregistered_plugin_ids.push_back(plugin_id);
            for (auto it = probe->active_overlay_plugin_ids.begin();
                    it != probe->active_overlay_plugin_ids.end();) {
                if (*it == plugin_id)
                    it = probe->active_overlay_plugin_ids.erase(it);
                else
                    ++it;
            }
        }
        *inout_output_size = 0;
        return HostServiceStatusSuccess;
    }

    if (service_id == kLegacyHostAdapterLifecycleServiceId) {
        if (!plugin_id || input_size < sizeof(uint32_t))
            return HostServiceStatusInvalidArgument;
        uint32_t event = 0;
        std::memcpy(&event, input, sizeof(event));
        uint32_t result = 0;
        if (event == kAdapterPluginLoadEvent) {
            if (input_size <= sizeof(event) + sizeof(uint32_t) ||
                static_cast<const char*>(input)[input_size - 1] != '\0')
                return HostServiceStatusInvalidArgument;
            uint32_t entity_api_succeeded = 0;
            std::memcpy(&entity_api_succeeded,
                static_cast<const unsigned char*>(input) + sizeof(event),
                sizeof(entity_api_succeeded));
            if (entity_api_succeeded > 1)
                return HostServiceStatusInvalidArgument;
            const char* module_path = reinterpret_cast<const char*>(input) +
                sizeof(event) + sizeof(entity_api_succeeded);
            if (!module_path[0] ||
                std::memchr(module_path, '\0',
                    input_size - sizeof(event) - sizeof(entity_api_succeeded) - 1) != nullptr)
                return HostServiceStatusInvalidArgument;
            result = 0x0F0E0D0Cu;
            auto* probe = static_cast<LegacyAdapterLifecycleProbe*>(context);
            if (!probe) return HostServiceStatusInvalidArgument;
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->loaded_plugin_ids.push_back(plugin_id);
            probe->loaded_module_paths.emplace_back(module_path);
            if (entity_api_succeeded)
                probe->entity_position_api_success_plugin_ids.push_back(plugin_id);
            else
                probe->entity_position_api_failed_plugin_ids.push_back(plugin_id);
        } else if (event == kAdapterPluginUnloadEvent) {
            if (input_size != sizeof(event) + sizeof(uint32_t))
                return HostServiceStatusInvalidArgument;
            uint32_t background_rejected = 0;
            std::memcpy(&background_rejected,
                static_cast<const unsigned char*>(input) + sizeof(event),
                sizeof(background_rejected));
            if (background_rejected != 1)
                return HostServiceStatusFailed;
            result = 0x0C0D0E0Fu;
            auto* probe = static_cast<LegacyAdapterLifecycleProbe*>(context);
            if (!probe) return HostServiceStatusInvalidArgument;
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->unloaded_plugin_ids.push_back(plugin_id);
            probe->background_service_rejected_plugin_ids.push_back(plugin_id);
        } else {
            return HostServiceStatusInvalidArgument;
        }
        if (*inout_output_size < sizeof(result)) {
            *inout_output_size = sizeof(result);
            return HostServiceStatusBufferTooSmall;
        }
        if (!output) return HostServiceStatusInvalidArgument;
        std::memcpy(output, &result, sizeof(result));
        *inout_output_size = sizeof(result);
        return HostServiceStatusSuccess;
    }

    if (service_id == kLegacyHostAdapterBackgroundServiceId) {
        if (!plugin_id || input_size != sizeof(uint32_t) || !input)
            return HostServiceStatusInvalidArgument;
        uint32_t value = 0;
        std::memcpy(&value, input, sizeof(value));
        if (value != 0xA5A5A5A5u)
            return HostServiceStatusFailed;
        auto* probe = static_cast<LegacyAdapterLifecycleProbe*>(context);
        if (!probe) return HostServiceStatusInvalidArgument;
        {
            std::lock_guard<std::mutex> guard(probe->mutex);
            probe->background_service_plugin_ids.push_back(plugin_id);
        }
        const uint32_t result = 0x5A5A5A5Au;
        if (*inout_output_size < sizeof(result)) {
            *inout_output_size = sizeof(result);
            return HostServiceStatusBufferTooSmall;
        }
        if (!output) return HostServiceStatusInvalidArgument;
        std::memcpy(output, &result, sizeof(result));
        *inout_output_size = sizeof(result);
        return HostServiceStatusSuccess;
    }

    if (input_size != sizeof(uint32_t))
        return HostServiceStatusInvalidArgument;
    uint32_t value = 0;
    std::memcpy(&value, input, sizeof(value));
    uint32_t expected_input = 0;
    uint32_t result = 0;
    if (service_id == kLegacyHostServiceId) {
        expected_input = 0x13572468u;
        result = 0x24681357u;
    } else if (service_id == kLegacyHostAdapterServiceId) {
        expected_input = 0x11223344u;
        result = 0x55667788u;
    } else {
        return HostServiceStatusUnavailable;
    }
    if (value != expected_input) return HostServiceStatusFailed;
    if (*inout_output_size < sizeof(uint32_t)) {
        *inout_output_size = sizeof(uint32_t);
        return HostServiceStatusBufferTooSmall;
    }
    if (!output) return HostServiceStatusInvalidArgument;
    std::memcpy(output, &result, sizeof(result));
    *inout_output_size = sizeof(result);
    return HostServiceStatusSuccess;
}

bool Check(bool value, const char* message) {
    if (!value) std::fprintf(stderr, "legacy plugin worker test failed: %s\n", message);
    return value;
}

bool TestReaderShutdownOnDispatcherAbort(
    const char* worker_executable, const std::string& cwd) {
    if (!worker_executable || !*worker_executable) return false;

    const std::string pipe_name = std::string("\\\\.\\pipe\\MolidumLegacyShutdown_") +
        std::to_string(GetCurrentProcessId());
    const std::string log_path = cwd + "\\legacy-worker-shutdown-test.log";
    DeleteFileA(log_path.c_str());

    HANDLE pipe = CreateNamedPipeA(pipe_name.c_str(), PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT, 1,
        65536, 65536, 5000, nullptr);
    if (!Check(pipe != INVALID_HANDLE_VALUE,
            "could not create the shutdown regression named pipe"))
        return false;

    const std::string command = "\"" + std::string(worker_executable) +
        "\" --pipe \"" + pipe_name +
        "\" --game-root \"" + cwd +
        "\" --plugin-dir \"" + cwd +
        "\" --common-app-data \"\" --local-app-data \"\" --log-file \"" +
        log_path + "\" --log-enabled 1";
    std::vector<char> mutable_command(command.begin(), command.end());
    mutable_command.push_back('\0');

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessA(worker_executable, mutable_command.data(),
            nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
            cwd.c_str(), &startup, &process)) {
        const DWORD error = GetLastError();
        CloseHandle(pipe);
        std::fprintf(stderr,
            "legacy worker shutdown regression could not launch worker (error=%lu).\n",
            static_cast<unsigned long>(error));
        return false;
    }
    CloseHandle(process.hThread);

    bool connected = false;
    for (unsigned attempt = 0; attempt < 500; ++attempt) {
        if (ConnectNamedPipe(pipe, nullptr)) {
            connected = true;
            break;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) {
            connected = true;
            break;
        }
        if (error != ERROR_PIPE_LISTENING && error != ERROR_NO_DATA)
            break;
        DWORD exit_code = STILL_ACTIVE;
        if (GetExitCodeProcess(process.hProcess, &exit_code) &&
            exit_code != STILL_ACTIVE)
            break;
        Sleep(10);
    }

    bool sent = false;
    if (connected) {
        MessageHeader header{};
        header.magic = kMagic;
        header.major = kMajorVersion;
        header.minor = kMinorVersion;
        header.kind = MessageRequest;
        header.header_size = sizeof(header);
        header.payload_size = sizeof(RequestPayload);
        header.request_id = 1;

        // A valid envelope with an invalid operation makes the main dispatcher
        // exit while the independent reader is waiting for the next header.
        RequestPayload invalid_request{};
        invalid_request.operation = UINT32_MAX;
        DWORD written_header = 0;
        DWORD written_request = 0;
        sent = WriteFile(pipe, &header, sizeof(header), &written_header, nullptr) &&
            written_header == sizeof(header) &&
            WriteFile(pipe, &invalid_request, sizeof(invalid_request),
                &written_request, nullptr) &&
            written_request == sizeof(invalid_request);
    }

    const DWORD wait = WaitForSingleObject(process.hProcess, 5000);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 1000);
    }
    DWORD exit_code = STILL_ACTIVE;
    const bool exited = GetExitCodeProcess(process.hProcess, &exit_code) &&
        exit_code != STILL_ACTIVE;
    CloseHandle(process.hProcess);
    CloseHandle(pipe);

    std::ifstream log_file(log_path.c_str(), std::ios::binary);
    const std::string log_contents((std::istreambuf_iterator<char>(log_file)),
        std::istreambuf_iterator<char>());
    DeleteFileA(log_path.c_str());

    const bool reader_stopped =
        log_contents.find("IPC reader stopped") != std::string::npos;
    return Check(connected, "shutdown regression worker did not connect") &&
        Check(sent, "shutdown regression request could not be sent") &&
        Check(wait == WAIT_OBJECT_0 && exited,
            "worker did not exit promptly after the dispatcher rejected a request") &&
        Check(reader_stopped,
            "worker released its IPC state before the single-owner reader stopped");
}

}
bool TestLegacyOverlayOwnerRegistry() {
    using namespace modloader::vcs_x64;
    LegacyOverlayOwnerRegistry registry;
    LegacyOverlayOwnerState first{};
    if (!registry.WithActiveOwner(100, [&](const LegacyOverlayOwnerState& owner) {
            first = owner;
        }) || !first.owner_id || !first.generation)
        return false;

    LegacyOverlayOwnerState retired{};
    if (!registry.Retire(100, retired) ||
        retired.owner_id != first.owner_id ||
        retired.generation != first.generation)
        return false;
    bool late_dispatch_ran = false;
    if (registry.WithActiveOwner(100, [&](const LegacyOverlayOwnerState&) {
            late_dispatch_ran = true;
        }) || late_dispatch_ran)
        return false;

    // Unloading a plugin before it creates any overlay must still install a
    // tombstone, preventing a delayed first service call from creating one.
    LegacyOverlayOwnerState unused{};
    if (registry.Retire(101, unused))
        return false;
    if (registry.WithActiveOwner(101, [&](const LegacyOverlayOwnerState&) {
            late_dispatch_ran = true;
        }) || late_dispatch_ran)
        return false;

    LegacyOverlayOwnerRegistry concurrent_registry;
    std::mutex gate_mutex;
    std::condition_variable gate_changed;
    bool dispatch_entered = false;
    bool allow_dispatch_to_finish = false;
    std::atomic<bool> retire_started(false);
    std::atomic<bool> retire_completed(false);
    std::atomic<bool> service_succeeded(false);
    LegacyOverlayOwnerState concurrent_owner{};
    LegacyOverlayOwnerState concurrent_retired{};

    std::thread service_thread([&]() {
        const bool ok = concurrent_registry.WithActiveOwner(
            200, [&](const LegacyOverlayOwnerState& owner) {
                concurrent_owner = owner;
                std::unique_lock<std::mutex> lock(gate_mutex);
                dispatch_entered = true;
                gate_changed.notify_all();
                gate_changed.wait(lock, [&]() {
                    return allow_dispatch_to_finish;
                });
            });
        service_succeeded.store(ok, std::memory_order_release);
    });
    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        gate_changed.wait(lock, [&]() { return dispatch_entered; });
    }
    std::thread retire_thread([&]() {
        retire_started.store(true, std::memory_order_release);
        const bool retired_ok = concurrent_registry.Retire(
            200, concurrent_retired);
        retire_completed.store(retired_ok, std::memory_order_release);
    });
    while (!retire_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    // Give the unload thread time to reach Retire(); it must wait for the
    // active service callback to release the registry lock.
    Sleep(20);
    const bool cleanup_waited = !retire_completed.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(gate_mutex);
        allow_dispatch_to_finish = true;
    }
    gate_changed.notify_all();
    service_thread.join();
    retire_thread.join();

    if (!cleanup_waited || !service_succeeded.load(std::memory_order_acquire) ||
        !retire_completed.load(std::memory_order_acquire) ||
        !concurrent_owner.owner_id ||
        concurrent_retired.owner_id != concurrent_owner.owner_id)
        return false;
    if (concurrent_registry.WithActiveOwner(200,
            [&](const LegacyOverlayOwnerState&) { late_dispatch_ran = true; }) ||
        late_dispatch_ran)
        return false;
    return true;
}

int main(int argc, char** argv) {
    if (!Check(argc == 11, "expected worker executable, three x86 plugin fixtures, dependency DLL, adapter DLL, adapter dependency DLL, startup-failure fixture, priority fixture and no-GetPluginData fixture"))
        return 1;
    char cwd[MAX_PATH]{};
    if (!Check(GetCurrentDirectoryA(MAX_PATH, cwd) != 0, "could not get current directory"))
        return 1;

    // Exercise the same PE-machine detector used by the patched original loader:
    // the plugin fixture must be recognized as x86, while this host test is x64.
    if (!Check(modloader::vcs_bridge::ReadPeMachineType(argv[2]) == IMAGE_FILE_MACHINE_I386,
            "original x86 plugin DLL was not identified as IMAGE_FILE_MACHINE_I386") ||
        !Check(modloader::vcs_bridge::ReadPeMachineType(argv[5]) == IMAGE_FILE_MACHINE_I386,
            "x86 dependency DLL was not identified as IMAGE_FILE_MACHINE_I386") ||
        !Check(modloader::vcs_bridge::ReadPeMachineType(argv[6]) == IMAGE_FILE_MACHINE_I386,
            "x86 adapter DLL was not identified as IMAGE_FILE_MACHINE_I386") ||
        !Check(modloader::vcs_bridge::ReadPeMachineType(argv[7]) == IMAGE_FILE_MACHINE_I386,
            "x86 adapter dependency DLL was not identified as IMAGE_FILE_MACHINE_I386") ||
        !Check(modloader::vcs_bridge::ReadPeMachineType(argv[8]) == IMAGE_FILE_MACHINE_I386,
            "x86 startup-failure fixture was not identified as IMAGE_FILE_MACHINE_I386") ||
        !Check(modloader::vcs_bridge::ReadPeMachineType(argv[9]) == IMAGE_FILE_MACHINE_I386,
            "x86 priority fixture was not identified as IMAGE_FILE_MACHINE_I386") ||
        !Check(modloader::vcs_bridge::ReadPeMachineType(argv[10]) == IMAGE_FILE_MACHINE_I386,
            "x86 no-GetPluginData fixture was not identified as IMAGE_FILE_MACHINE_I386") ||
        !Check(modloader::vcs_bridge::ReadPeMachineType(argv[0]) == IMAGE_FILE_MACHINE_AMD64,
            "x64 host executable was not identified as IMAGE_FILE_MACHINE_AMD64"))
        return 1;

    char dependency_path[MAX_PATH]{};
    const DWORD dependency_length = GetFullPathNameA(
        argv[5], MAX_PATH, dependency_path, nullptr);
    if (!Check(dependency_length != 0 && dependency_length < MAX_PATH,
            "could not resolve dependency fixture path") ||
        !Check(SetEnvironmentVariableA(
            "VCSML_LEGACY_DEPENDENCY_PATH", dependency_path) != FALSE,
            "could not publish dependency fixture path to x86 worker"))
        return 1;

    if (!TestReaderShutdownOnDispatcherAbort(argv[1], cwd)) return 1;

    const std::string logPath = std::string(cwd) + "\\legacy-plugin-worker-test.log";
    DeleteFileA(logPath.c_str());
    const std::string adapter_root = std::string(cwd) + "\\vcs";
    const std::string adapter_directory = adapter_root + "\\legacy-adapters";
    CreateDirectoryA(adapter_root.c_str(), nullptr);
    CreateDirectoryA(adapter_directory.c_str(), nullptr);
    char adapter_source[MAX_PATH]{};
    const DWORD adapter_source_length = GetFullPathNameA(
        argv[6], MAX_PATH, adapter_source, nullptr);
    if (!Check(adapter_source_length != 0 && adapter_source_length < MAX_PATH,
            "could not resolve legacy adapter fixture path"))
        return 1;
    const std::string adapter_destination =
        adapter_directory + "\\vcs_legacy_plugin_adapter_fixture.asi";
    char adapter_dependency_source[MAX_PATH]{};
    const DWORD adapter_dependency_source_length = GetFullPathNameA(
        argv[7], MAX_PATH, adapter_dependency_source, nullptr);
    const std::string adapter_dependency_destination =
        adapter_directory + "\\vcs_legacy_plugin_adapter_dependency.dll";
    if (!Check(adapter_dependency_source_length != 0 &&
            adapter_dependency_source_length < MAX_PATH,
            "could not resolve legacy adapter dependency fixture path") ||
        !Check(CopyFileA(adapter_dependency_source,
            adapter_dependency_destination.c_str(), FALSE) != FALSE,
            "could not install x86 adapter dependency fixture") ||
        !Check(CopyFileA(adapter_source, adapter_destination.c_str(), FALSE) != FALSE,
            "could not install x86 adapter fixture into the worker adapter directory") ||
        !Check(SetEnvironmentVariableA("VCSML_LEGACY_ADAPTER_DIR", nullptr) != FALSE,
            "could not clear legacy adapter override for default-directory test"))
        return 1;
    const auto* registry_api = LegacyPluginWorker::GetHostRegistryAPI();
    if (!Check(registry_api &&
            registry_api->magic == VCSML_LEGACY_HOST_REGISTRY_MAGIC &&
            registry_api->struct_size >= sizeof(VCSML_LegacyHostRegistryAPI) &&
            registry_api->abi_version == VCSML_LEGACY_HOST_API_VERSION &&
            registry_api->register_service && registry_api->unregister_service,
            "legacy host-service registry API is invalid") ||
        !Check(registry_api->register_service(
            kLegacyHostServiceId, &LegacyHostServiceProbe, nullptr),
            "could not register legacy host-service test handler") ||
        !Check(registry_api->register_service(
            kLegacyHostAdapterServiceId, &LegacyHostServiceProbe, nullptr),
            "could not register legacy adapter host-service test handler") ||
        !Check(registry_api->register_service(
            kLegacyHostAdapterLifecycleServiceId, &LegacyHostServiceProbe,
            &g_adapter_lifecycle_probe),
            "could not register legacy adapter lifecycle host-service test handler") ||
        !Check(registry_api->register_service(
            kLegacyHostPluginUnloadedServiceId, &LegacyHostServiceProbe,
            &g_adapter_lifecycle_probe),
            "could not register legacy plugin-unloaded cleanup service") ||
        !Check(registry_api->register_service(
            kLegacyHostAdapterBackgroundServiceId, &LegacyHostServiceProbe,
            &g_adapter_lifecycle_probe),
            "could not register legacy background plugin-scoped host service") ||
        !Check(registry_api->register_service(
            VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntityGetPosition),
            &LegacyHostServiceProbe, &g_adapter_lifecycle_probe),
            "could not register legacy entity-position test service") ||
        !Check(registry_api->register_service(
            VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayRegister),
            &LegacyHostServiceProbe, &g_adapter_lifecycle_probe),
            "could not register legacy overlay registration test service") ||
        !Check(registry_api->register_service(
            VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayUnregister),
            &LegacyHostServiceProbe, &g_adapter_lifecycle_probe),
            "could not register legacy overlay unregistration test service"))
        return 1;
    std::string error;
    std::shared_ptr<LegacyPluginWorker> worker = LegacyPluginWorker::Start(
        argv[1], argv[2], cwd, cwd, "", "", logPath, true, error);
    if (!worker) {
        Check(false, error.empty() ? "worker failed to start" : error.c_str());
        std::ifstream worker_log(logPath.c_str(), std::ios::binary);
        if (worker_log) {
            std::fprintf(stderr, "----- legacy x86 worker diagnostic log -----\n");
            std::cerr << worker_log.rdbuf();
        } else {
            std::fprintf(stderr, "legacy x86 worker diagnostic log was not created.\n");
        }
        return 1;
    }

    const bool main_metadata_ready = worker->FinalizeMetadata();
    const LegacyPluginWorker::PluginInfo& info = worker->GetInfo();
    bool okay = Check(main_metadata_ready,
        "original plugin metadata callbacks did not complete after validation") &&
        Check(TestLegacyOverlayOwnerRegistry(),
        "legacy overlay owner registry did not serialize service calls and unload") &&
        Check(info.priority == 37, "plugin priority mismatch") &&
        Check(info.major == MODLOADER_VERSION_MAJOR && info.minor == MODLOADER_VERSION_MINOR,
            "plugin version mismatch") &&
        Check(info.version == "1.2.3",
            (std::string("plugin version string mismatch: '") + info.version + "'").c_str()) &&
        Check(info.author == "MolidumLader test fixture", "plugin author mismatch") &&
        Check((info.callback_flags & (CallbackStartup | CallbackShutdown |
            CallbackGetBehaviour | CallbackInstallFile | CallbackReinstallFile |
            CallbackUninstallFile | CallbackUpdate)) ==
            (CallbackStartup | CallbackShutdown | CallbackGetBehaviour |
            CallbackInstallFile | CallbackReinstallFile | CallbackUninstallFile |
            CallbackUpdate), "original callback table was not preserved") &&
        Check(worker->ExtensionCount() == 1 && worker->ExtensionTable() &&
            std::strcmp(worker->ExtensionTable()[0], "dat") == 0,
            "plugin extension table mismatch");

    modloader_plugin_t proxy{};
    proxy.pThis = &proxy;
    LegacyPluginWorker::Bind(&proxy, worker);
    okay = okay && Check(LegacyPluginWorker::BroadcastGameState(true, true),
        "game-state broadcast did not reach the x86 worker");
    proxy.GetAuthor = &LegacyPluginWorker::ProxyGetAuthor;
    proxy.GetVersion = &LegacyPluginWorker::ProxyGetVersion;
    proxy.OnStartup = &LegacyPluginWorker::ProxyStartup;
    proxy.OnShutdown = &LegacyPluginWorker::ProxyShutdown;
    proxy.GetBehaviour = &LegacyPluginWorker::ProxyGetBehaviour;
    proxy.InstallFile = &LegacyPluginWorker::ProxyInstallFile;
    proxy.ReinstallFile = &LegacyPluginWorker::ProxyReinstallFile;
    proxy.UninstallFile = &LegacyPluginWorker::ProxyUninstallFile;
    proxy.Update = &LegacyPluginWorker::ProxyUpdate;
    proxy.extable = worker->ExtensionTable();
    proxy.extable_len = worker->ExtensionCount();

    okay = okay && Check(std::strcmp(proxy.GetAuthor(&proxy), info.author.c_str()) == 0,
        "author proxy failed") &&
        Check(std::strcmp(proxy.GetVersion(&proxy), info.version.c_str()) == 0,
            "version proxy failed") &&
        Check(proxy.OnStartup(&proxy) == 0, "OnStartup proxy failed");


    std::shared_ptr<LegacyPluginWorker> peerWorker;
    modloader_plugin_t peerProxy{};
    if (okay) {
        peerWorker = LegacyPluginWorker::Start(
            argv[1], argv[3], cwd, cwd, "", "", logPath, true, error);
        okay = Check(static_cast<bool>(peerWorker),
            error.empty() ? "shared-data peer plugin failed to load" : error.c_str()) &&
            Check(peerWorker && peerWorker->FinalizeMetadata(),
                "shared-data peer metadata callbacks failed") && okay;
    }
    if (okay) {
        peerProxy.pThis = &peerProxy;
        LegacyPluginWorker::Bind(&peerProxy, peerWorker);
        peerProxy.OnStartup = &LegacyPluginWorker::ProxyStartup;
        peerProxy.OnShutdown = &LegacyPluginWorker::ProxyShutdown;
        okay = Check(peerProxy.OnStartup(&peerProxy) == 0,
            "second x86 plugin could not find shared data created by the first plugin") && okay;
        if (peerProxy.OnShutdown)
            okay = Check(peerProxy.OnShutdown(&peerProxy) == 0,
                "shared-data peer OnShutdown failed") && okay;
        LegacyPluginWorker::Unbind(&peerProxy);
        peerWorker.reset();
    }

    const std::string path = "modloader\\mods\\legacy-fixture\\handled.dat";
    modloader_mod_t parent{};
    parent.id = 1234;
    parent.priority = 50;
    modloader_file_t file{};
    file.buffer = path.c_str();
    // Exercise the real VCS x64 extended-path representation. The legacy
    // 8-bit fields are saturated, so the host must use the public path helpers.
    file.pos_eos = 0xFFu;
    file.pos_filedir = 0xFFu;
    file.pos_filename = 0xFFu;
    file.pos_filext = 0xFFu;
    file._rsv1 = MODLOADER_FILE_EXTENDED_PATH_FLAG | 16u;
    file.hash = 0x12345678u;
    file.parent = &parent;
    file.size = 512;
    file.time = 987654321;

    if (okay) {
        const int behaviour = proxy.GetBehaviour(&proxy, &file);
        okay = Check(behaviour == MODLOADER_BEHAVIOUR_YES &&
            file.behaviour == 0x1122334455667788ull,
            "GetBehaviour proxy did not preserve an extended-path result and behaviour id");
    }
    if (okay) {
        const std::string tooLongPath = "modloader\\mods\\legacy-fixture\\" +
            std::string(240, 'x') + ".dat";
        modloader_file_t tooLongFile = file;
        tooLongFile.buffer = tooLongPath.c_str();
        tooLongFile.behaviour = 0;
        okay = Check(proxy.GetBehaviour(&proxy, &tooLongFile) == MODLOADER_BEHAVIOUR_NO,
            "legacy x86 callback accepted a path that cannot fit its 8-bit path ABI");
    }
    if (okay) okay = Check(proxy.InstallFile(&proxy, &file) == 0,
        "InstallFile proxy failed");
    if (okay) okay = Check(proxy.ReinstallFile(&proxy, &file) == 0,
        "ReinstallFile proxy failed");
    if (okay) okay = Check(proxy.UninstallFile(&proxy, &file) == 0,
        "UninstallFile proxy failed");
    if (okay) {
        proxy.Update(&proxy);
        okay = Check(proxy.OnShutdown(&proxy) == 0, "OnShutdown proxy failed");
    }


    std::shared_ptr<LegacyPluginWorker> cppWorker;
    modloader::plugin cppProxy{};
    if (okay) {
        cppWorker = LegacyPluginWorker::Start(
            argv[1], argv[4], cwd, cwd, "", "", logPath, true, error);
        okay = Check(static_cast<bool>(cppWorker),
            error.empty() ? "original C++ basic_plugin fixture failed to load" : error.c_str()) &&
            Check(cppWorker && cppWorker->FinalizeMetadata(),
                "original C++ plugin metadata callbacks failed") && okay;
    }
    if (okay) {
        cppProxy.pThis = &cppProxy;
        LegacyPluginWorker::Bind(&cppProxy, cppWorker);
        cppProxy.GetAuthor = &LegacyPluginWorker::ProxyGetAuthor;
        cppProxy.GetVersion = &LegacyPluginWorker::ProxyGetVersion;
        cppProxy.OnStartup = &LegacyPluginWorker::ProxyStartup;
        cppProxy.OnShutdown = &LegacyPluginWorker::ProxyShutdown;
        cppProxy.GetBehaviour = &LegacyPluginWorker::ProxyGetBehaviour;
        cppProxy.InstallFile = &LegacyPluginWorker::ProxyInstallFile;
        cppProxy.ReinstallFile = &LegacyPluginWorker::ProxyReinstallFile;
        cppProxy.UninstallFile = &LegacyPluginWorker::ProxyUninstallFile;
        cppProxy.Update = &LegacyPluginWorker::ProxyUpdate;
        okay = Check(std::strcmp(cppProxy.GetAuthor(&cppProxy),
                "MolidumLader C++ fixture") == 0,
            "original C++ plugin GetAuthor wrapper lost its pThis object") && okay;
        okay = Check(std::strcmp(cppProxy.GetVersion(&cppProxy), "2.0") == 0,
            "original C++ plugin GetVersion wrapper lost its pThis object") && okay;
        okay = Check(cppProxy.OnStartup(&cppProxy) == 0,
            "original C++ basic_plugin OnStartup wrapper failed") && okay;

        const std::string cppPath = "modloader\\mods\\legacy-cpp-fixture\\handled.dat";
        modloader::mod cppParent{};
        cppParent.id = 5678;
        cppParent.priority = 50;
        modloader::file cppFile{};
        cppFile.buffer = cppPath.c_str();
        cppFile.pos_eos = static_cast<uint8_t>(cppPath.size());
        cppFile.pos_filedir = static_cast<uint8_t>(cppPath.find("legacy-cpp-fixture"));
        cppFile.pos_filename = static_cast<uint8_t>(cppPath.find_last_of("\\/") + 1);
        cppFile.pos_filext = static_cast<uint8_t>(cppPath.find_last_of('.') + 1);
        cppFile.parent = &cppParent;
        cppFile.size = 128;
        cppFile.time = 123456789;
        okay = Check(cppProxy.GetBehaviour(&cppProxy, &cppFile) == MODLOADER_BEHAVIOUR_YES &&
                cppFile.behaviour == 0x8877665544332211ull,
            "original C++ plugin did not receive a real modloader::file wrapper") && okay;
        okay = Check(cppProxy.InstallFile(&cppProxy, &cppFile) == 0,
            "original C++ plugin InstallFile wrapper failed") && okay;
        okay = Check(cppProxy.ReinstallFile(&cppProxy, &cppFile) == 0,
            "original C++ plugin ReinstallFile wrapper failed") && okay;
        okay = Check(cppProxy.UninstallFile(&cppProxy, &cppFile) == 0,
            "original C++ plugin UninstallFile wrapper failed") && okay;
        cppProxy.Update(&cppProxy);
        okay = Check(cppProxy.OnShutdown(&cppProxy) == 0,
            "original C++ plugin OnShutdown wrapper failed") && okay;
        LegacyPluginWorker::Unbind(&cppProxy);
        cppWorker.reset();
    }


    // A nonzero OnStartup result must follow the original Mod Loader lifecycle:
    // unload immediately, pair adapter load/unload, and never call OnShutdown.
    std::shared_ptr<LegacyPluginWorker> rejectedWorker;
    modloader_plugin_t rejectedProxy{};
    if (okay) {
        rejectedWorker = LegacyPluginWorker::Start(
            argv[1], argv[8], cwd, cwd, "", "", logPath, true, error);
        okay = Check(static_cast<bool>(rejectedWorker),
            error.empty() ? "startup-failure fixture failed to load" : error.c_str()) &&
            Check(rejectedWorker && rejectedWorker->FinalizeMetadata(),
                "startup-failure plugin metadata callbacks failed") && okay;
    }
    if (okay) {
        rejectedProxy.pThis = &rejectedProxy;
        LegacyPluginWorker::Bind(&rejectedProxy, rejectedWorker);
        rejectedProxy.OnStartup = &LegacyPluginWorker::ProxyStartup;
        rejectedProxy.OnShutdown = &LegacyPluginWorker::ProxyShutdown;
        okay = Check(rejectedProxy.OnStartup(&rejectedProxy) == 37,
            "nonzero OnStartup result was not preserved by the legacy worker") && okay;
        LegacyPluginWorker::Unbind(&rejectedProxy);
        rejectedWorker.reset();
    }


    // A priority of zero must be returned to the original x64 core intact.
    // The core's PluginInformation constructor applies plugins.ini and its
    // ValidatePlugin() owns the final accept/reject decision.
    const std::string priority_fixture_path =
        std::string(cwd) + "\\vcs_legacy_plugin_priority_fixture_x86.dll";
    DeleteFileA(priority_fixture_path.c_str());
    if (okay) {
        okay = Check(CopyFileA(argv[9], priority_fixture_path.c_str(), FALSE) != FALSE,
            "could not create original plugin priority fixture copy") && okay;
    }
    std::shared_ptr<LegacyPluginWorker> priorityFixtureWorker;
    if (okay) {
        priorityFixtureWorker = LegacyPluginWorker::Start(
            argv[1], priority_fixture_path, cwd, cwd, "", "", logPath, true, error);
        okay = Check(static_cast<bool>(priorityFixtureWorker),
            error.empty() ? "legacy worker rejected priority-zero metadata before the original core could validate it" : error.c_str()) &&
            Check(priorityFixtureWorker && priorityFixtureWorker->GetInfo().priority == 0,
                "legacy worker changed the priority supplied by GetPluginData before original core validation") && okay;
    }
    priorityFixtureWorker.reset();
    DeleteFileA(priority_fixture_path.c_str());

    LegacyPluginWorker::Unbind(&proxy);
    worker.reset();

    {
        std::lock_guard<std::mutex> guard(g_adapter_lifecycle_probe.mutex);
        bool lifecycle_ids_match = true;
        for (uint64_t loaded_id : g_adapter_lifecycle_probe.loaded_plugin_ids) {
            bool found_unload = false;
            for (uint64_t unloaded_id : g_adapter_lifecycle_probe.unloaded_plugin_ids)
                if (unloaded_id == loaded_id) found_unload = true;
            if (!found_unload) lifecycle_ids_match = false;
        }
        okay = Check(g_adapter_lifecycle_probe.loaded_plugin_ids.size() == 5 &&
                g_adapter_lifecycle_probe.unloaded_plugin_ids.size() == 5 &&
                lifecycle_ids_match,
            "legacy adapter plugin load/unload callbacks were not paired by plugin ID") && okay;
        okay = Check(g_adapter_lifecycle_probe.loaded_module_paths.size() == 5,
            "legacy adapter load callback did not receive every plugin module path") && okay;
        okay = Check(!g_adapter_lifecycle_probe.background_service_plugin_ids.empty() &&
                g_adapter_lifecycle_probe.background_service_rejected_plugin_ids.size() == 5,
            "plugin-scoped background host calls were not drained and rejected on unload") && okay;
        for (uint64_t loaded_id : g_adapter_lifecycle_probe.loaded_plugin_ids) {
            bool background_call_seen = false;
            bool background_call_rejected = false;
            for (uint64_t call_id : g_adapter_lifecycle_probe.background_service_plugin_ids)
                if (call_id == loaded_id) background_call_seen = true;
            for (uint64_t rejected_id :
                    g_adapter_lifecycle_probe.background_service_rejected_plugin_ids)
                if (rejected_id == loaded_id) background_call_rejected = true;
            if (!background_call_seen || !background_call_rejected)
                lifecycle_ids_match = false;
        }
        okay = Check(lifecycle_ids_match,
            "background plugin-scoped service calls were not isolated by plugin ID") && okay;
        okay = Check(g_adapter_lifecycle_probe.cleaned_plugin_ids.size() == 5,
            "legacy worker did not notify the host after each plugin unload") && okay;
        okay = Check(g_adapter_lifecycle_probe.entity_position_attempt_plugin_ids.size() == 5 &&
                g_adapter_lifecycle_probe.entity_position_service_statuses.size() == 5,
            "legacy x86 adapter entity-position calls did not reach the host service handler") && okay;
        okay = Check(g_adapter_lifecycle_probe.entity_position_plugin_ids.size() == 5 &&
                g_adapter_lifecycle_probe.entity_position_handles.size() == 5,
            "legacy x86 adapter host service did not accept all entity-position requests") && okay;
        okay = Check(g_adapter_lifecycle_probe.entity_position_api_success_plugin_ids.size() == 5 &&
                g_adapter_lifecycle_probe.entity_position_api_failed_plugin_ids.empty(),
            "legacy x86 entity API failed to decode the host's typed position response") && okay;
        for (uint32_t status : g_adapter_lifecycle_probe.entity_position_service_statuses)
            okay = Check(status == HostServiceStatusSuccess,
                "legacy entity-position host service returned a non-success status") && okay;
        for (uint64_t loaded_id : g_adapter_lifecycle_probe.loaded_plugin_ids) {
            bool found_entity_read = false;
            for (uint64_t entity_id :
                    g_adapter_lifecycle_probe.entity_position_plugin_ids)
                if (entity_id == loaded_id) found_entity_read = true;
            if (!found_entity_read) lifecycle_ids_match = false;
        }
        okay = Check(lifecycle_ids_match,
            "legacy entity reads were not isolated by plugin ID") && okay;
        for (uint64_t handle : g_adapter_lifecycle_probe.entity_position_handles)
            okay = Check(handle == kLegacyEntityProbeHandle,
                "legacy entity adapter changed the opaque entity handle") && okay;
        okay = Check(g_adapter_lifecycle_probe.overlay_registered_plugin_ids.size() == 5 &&
                g_adapter_lifecycle_probe.overlay_unregistered_plugin_ids.size() == 4 &&
                g_adapter_lifecycle_probe.overlay_auto_cleaned_plugin_ids.size() == 1 &&
                g_adapter_lifecycle_probe.active_overlay_plugin_ids.empty() &&
                g_adapter_lifecycle_probe.overlay_z_orders.size() == 5,
            "legacy overlay owner cleanup did not reclaim both explicit and abandoned registrations") && okay;
        for (uint64_t loaded_id : g_adapter_lifecycle_probe.loaded_plugin_ids) {
            bool found_register = false;
            bool found_release = false;
            for (uint64_t overlay_id :
                    g_adapter_lifecycle_probe.overlay_registered_plugin_ids)
                if (overlay_id == loaded_id) found_register = true;
            for (uint64_t overlay_id :
                    g_adapter_lifecycle_probe.overlay_unregistered_plugin_ids)
                if (overlay_id == loaded_id) found_release = true;
            for (uint64_t overlay_id :
                    g_adapter_lifecycle_probe.overlay_auto_cleaned_plugin_ids)
                if (overlay_id == loaded_id) found_release = true;
            if (!found_register || !found_release) lifecycle_ids_match = false;
        }
        okay = Check(lifecycle_ids_match,
            "legacy overlay operations were not paired by plugin ID") && okay;
        for (int32_t z_order : g_adapter_lifecycle_probe.overlay_z_orders)
            okay = Check(z_order == 17,
                "legacy overlay service did not preserve the requested z-order") && okay;
        for (uint64_t loaded_id : g_adapter_lifecycle_probe.loaded_plugin_ids) {
            bool found_cleanup = false;
            for (uint64_t cleaned_id : g_adapter_lifecycle_probe.cleaned_plugin_ids)
                if (cleaned_id == loaded_id) found_cleanup = true;
            if (!found_cleanup) lifecycle_ids_match = false;
        }
        okay = Check(lifecycle_ids_match,
            "legacy plugin cleanup notifications were not paired by plugin ID") && okay;
        for (const std::string& module_path :
                g_adapter_lifecycle_probe.loaded_module_paths)
            okay = Check(!module_path.empty(),
                "legacy adapter load callback received an empty module path") && okay;
    }

    // Mirror the original constructor's plugins.ini override, then run metadata
    // callbacks only after the priority-zero validation decision has been corrected.
    const std::string priority_override_fixture_path =
        std::string(cwd) + "\\vcs_legacy_plugin_priority_override_fixture_x86.dll";
    DeleteFileA(priority_override_fixture_path.c_str());
    if (okay) {
        okay = Check(CopyFileA(argv[9], priority_override_fixture_path.c_str(), FALSE) != FALSE,
            "could not create original plugin priority-override fixture copy") && okay;
    }
    std::shared_ptr<LegacyPluginWorker> priorityOverrideWorker;
    modloader_plugin_t priorityOverrideProxy{};
    if (okay) {
        priorityOverrideWorker = LegacyPluginWorker::Start(
            argv[1], priority_override_fixture_path, cwd, cwd, "", "", logPath, true, error);
        okay = Check(static_cast<bool>(priorityOverrideWorker),
            error.empty() ? "priority-override plugin fixture failed to load" : error.c_str()) &&
            Check(priorityOverrideWorker && priorityOverrideWorker->GetInfo().priority == 0,
                "worker did not preserve GetPluginData priority before core override") && okay;
    }
    if (okay) {
        priorityOverrideProxy.pThis = &priorityOverrideProxy;
        LegacyPluginWorker::Bind(&priorityOverrideProxy, priorityOverrideWorker);
        okay = Check(priorityOverrideWorker->SetPriority(50),
                "original core priority override could not be synchronized to x86 worker") &&
            Check(LegacyPluginWorker::FinalizeMetadataForPlugin(&priorityOverrideProxy),
                "deferred metadata callbacks failed after core validation") &&
            Check(priorityOverrideProxy.priority == 50 &&
                    priorityOverrideWorker->GetInfo().version == "1.0" &&
                    priorityOverrideWorker->GetInfo().author == "MolidumLader priority fixture",
                "priority override was not visible to original metadata callbacks") &&
            Check(priorityOverrideWorker->Startup() == 0,
                "priority-override plugin OnStartup failed") &&
            Check(priorityOverrideWorker->Shutdown() == 0,
                "priority-override plugin OnShutdown failed") && okay;
        LegacyPluginWorker::Unbind(&priorityOverrideProxy);
    }
    priorityOverrideWorker.reset();
    DeleteFileA(priority_override_fixture_path.c_str());

    // GetPluginData is optional in the original Mod Loader API. A DLL with
    // only GetLoaderVersion must load with default priority and no callbacks.
    const std::string no_data_fixture_path =
        std::string(cwd) + "\\vcs_legacy_plugin_no_data_fixture_x86.dll";
    DeleteFileA(no_data_fixture_path.c_str());
    if (okay) {
        okay = Check(CopyFileA(argv[10], no_data_fixture_path.c_str(), FALSE) != FALSE,
            "could not create no-GetPluginData fixture copy") && okay;
    }
    std::shared_ptr<LegacyPluginWorker> noDataWorker;
    if (okay) {
        noDataWorker = LegacyPluginWorker::Start(
            argv[1], no_data_fixture_path, cwd, cwd, "", "", logPath, true, error);
        okay = Check(static_cast<bool>(noDataWorker),
            error.empty() ? "worker rejected a plugin without optional GetPluginData" : error.c_str()) &&
            Check(noDataWorker && noDataWorker->GetInfo().priority == 50 &&
                    noDataWorker->GetInfo().callback_flags == 0,
                "plugin without GetPluginData did not retain original default plugin data") &&
            Check(noDataWorker && noDataWorker->FinalizeMetadata(),
                "plugin without metadata callbacks did not finalize empty metadata") &&
            Check(noDataWorker && noDataWorker->Startup() == 0,
                "plugin without OnStartup did not follow original no-callback startup semantics") && okay;
    }
    noDataWorker.reset();
    DeleteFileA(no_data_fixture_path.c_str());

    std::ifstream logFile(logPath.c_str(), std::ios::binary);
    const std::string logContents((std::istreambuf_iterator<char>(logFile)),
        std::istreambuf_iterator<char>());
    okay = Check(logContents.find("legacy x86 fixture startup log marker") != std::string::npos,
        "plugin Log callback was not forwarded to the Mod Loader log file") && okay;
    okay = Check(logContents.find("legacy startup-failure fixture OnStartup marker: returning 37") != std::string::npos,
        "startup-failure fixture OnStartup callback did not execute") && okay;
    okay = Check(logContents.find("Original Mod Loader OnStartup rejected plugin") != std::string::npos &&
        logContents.find("Unloading original Mod Loader plugin build.vcs_legacy_plugin_startup_failure_fixture_x86") != std::string::npos,
        "nonzero OnStartup did not return to the original loader's UnloadPlugin path") && okay;
    okay = Check(logContents.find("legacy startup-failure fixture OnShutdown SHOULD NOT RUN") == std::string::npos,
        "OnShutdown was incorrectly called after rejected startup") && okay;
    okay = Check(logContents.find("priority fixture GetVersion called for vcs_legacy_plugin_priority_fixture_x86") == std::string::npos &&
        logContents.find("priority fixture GetAuthor called for vcs_legacy_plugin_priority_fixture_x86") == std::string::npos,
        "priority-zero plugin metadata callbacks ran before original ValidatePlugin") && okay;
    const size_t priority_version_log = logContents.find(
        "priority fixture GetVersion called for vcs_legacy_plugin_priority_override_fixture_x86 with priority 50");
    const size_t priority_author_log = logContents.find(
        "priority fixture GetAuthor called for vcs_legacy_plugin_priority_override_fixture_x86 with priority 50");
    okay = Check(priority_version_log != std::string::npos &&
        priority_author_log != std::string::npos && priority_version_log < priority_author_log &&
        logContents.find("priority fixture OnStartup called for vcs_legacy_plugin_priority_override_fixture_x86 with priority 50") != std::string::npos &&
        logContents.find("priority fixture OnShutdown called for vcs_legacy_plugin_priority_override_fixture_x86") != std::string::npos,
        "plugins.ini priority was not applied before GetVersion/GetAuthor and startup callbacks") && okay;
    okay = Check(logContents.find("has no GetPluginData export; continuing with default plugin data") != std::string::npos,
        "optional original GetPluginData export was not handled") && okay;
    DeleteFileA(logPath.c_str());
    DeleteFileA(adapter_destination.c_str());
    DeleteFileA(adapter_dependency_destination.c_str());
    RemoveDirectoryA(adapter_directory.c_str());
    RemoveDirectoryA(adapter_root.c_str());

    registry_api->unregister_service(
        VCSML_LEGACY_HOST_SERVICE_ENTITY(vcsml_bridge::rpc::ServiceEntityGetPosition));
    registry_api->unregister_service(
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayUnregister));
    registry_api->unregister_service(
        VCSML_LEGACY_HOST_SERVICE_OVERLAY(vcsml_bridge::rpc::ServiceOverlayRegister));
    registry_api->unregister_service(kLegacyHostPluginUnloadedServiceId);
    registry_api->unregister_service(kLegacyHostAdapterLifecycleServiceId);
    registry_api->unregister_service(kLegacyHostAdapterServiceId);
    registry_api->unregister_service(kLegacyHostServiceId);
    if (!okay) {
        std::cerr << "----- legacy plugin worker log -----\n"
            << logContents << "\n----- end legacy plugin worker log -----\n";
    }
    if (okay) std::puts("original Mod Loader x86 plugin worker integration tests passed");
    return okay ? 0 : 1;
}
