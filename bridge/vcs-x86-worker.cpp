#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <Windows.h>
#include <shellapi.h>
#include <Psapi.h>
#include <intrin.h>
#include <modloader/vcs_x64/module_path.hpp>
#include <modloader/vcs_bridge/iat_patch.hpp>
#include <modloader/vcs_bridge/rpc_protocol.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <deque>
#include <cstdio>
#include <cstdarg>
#include <fcntl.h>
#include <cstring>
#include <string>
#include <vector>

#include "bridge_protocol.hpp"

#ifndef VCSML_BRIDGE_RPC_TIMEOUT_MS
#define VCSML_BRIDGE_RPC_TIMEOUT_MS 30000
#endif
static_assert(VCSML_BRIDGE_RPC_TIMEOUT_MS > 0,
    "RPC timeout must be positive");

namespace {

using namespace vcsml_bridge;

bool IsCleoModulePath(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    return dot != std::string::npos && _stricmp(path.c_str() + dot, ".cleo") == 0;
}

HANDLE g_pipe = INVALID_HANDLE_VALUE;
SRWLOCK g_pipe_lock = SRWLOCK_INIT;
uint32_t g_request_id = 1;
volatile LONG64 g_rpc_request_id = 0;
bool g_rpc_v2_active = false;
uint64_t g_rpc_features = 0;
struct BridgeCallbackHandler {
    uint64_t registration_token = 0;
    uint32_t max_argument_size = 0;
    uint16_t flags = 0;
    VCSML_BridgeCallbackFn callback = nullptr;
    uint32_t active_calls = 0;
    bool unregister_in_progress = false;
    bool host_unregistered = false;
    HANDLE idle_event = nullptr;
};
struct CallbackInvocation {
    vcsml_bridge::rpc::MessageHeader header{};
    vcsml_bridge::rpc::CallbackEventPrefix prefix{};
    std::vector<unsigned char> arguments;
};
std::map<uint32_t, BridgeCallbackHandler> g_callback_handlers;
SRWLOCK g_callback_handlers_lock = SRWLOCK_INIT;
std::deque<CallbackInvocation> g_callback_queue;
SRWLOCK g_callback_queue_lock = SRWLOCK_INIT;
HANDLE g_callback_queue_event = nullptr;
HANDLE g_callback_dispatcher_thread = nullptr;
volatile LONG g_callback_dispatcher_stop = 0;
thread_local uint32_t g_active_callback_id = 0;
volatile LONG g_rpc_reader_stop = 0;
volatile LONG g_rpc_connection_failed = 0;
volatile LONG g_rpc_closing = 0;
HANDLE g_rpc_reader_thread = nullptr;
HANDLE g_rpc_pending_empty_event = nullptr;
SRWLOCK g_rpc_pending_lock = SRWLOCK_INIT;
SRWLOCK g_rpc_write_lock = SRWLOCK_INIT;
struct RpcPending {
    HANDLE completed_event = nullptr;
    uint32_t method_id = 0;
    uint32_t status = vcsml_bridge::rpc::StatusHostFailure;
    bool completed = false;
    std::vector<unsigned char> response;
};
std::map<uint64_t, RpcPending*> g_rpc_pending;
volatile LONG g_shutdown_requested = 0;
thread_local bool g_in_shutdown_callback = false;
HMODULE g_module = nullptr;
std::string g_module_path;
VCSML_BridgeTickFn g_tick = nullptr;
VCSML_BridgeShutdownFn g_shutdown = nullptr;

std::string g_game_root;
std::string g_translation_directory;
std::string g_windows_directory;
std::vector<vcsml_iat::Patch> g_import_patches;
SRWLOCK g_import_patches_lock = SRWLOCK_INIT;
struct DynamicImport { HMODULE module = nullptr; std::string symbol; ULONG_PTR original = 0; };
std::vector<DynamicImport> g_dynamic_imports;
SRWLOCK g_dynamic_imports_lock = SRWLOCK_INIT;

struct ModulePathContext { HMODULE module = nullptr; std::string translation_directory; };
std::vector<ModulePathContext> g_module_path_contexts;
SRWLOCK g_module_path_contexts_lock = SRWLOCK_INIT;
thread_local const std::string* g_pending_translation_directory = nullptr;

struct VCSML_UNICODE_STRING { USHORT Length; USHORT MaximumLength; PWSTR Buffer; };
struct VCSML_LDR_DLL_LOADED_NOTIFICATION_DATA {
    ULONG Flags;
    const VCSML_UNICODE_STRING* FullDllName;
    const VCSML_UNICODE_STRING* BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
};
union VCSML_LDR_DLL_NOTIFICATION_DATA {
    VCSML_LDR_DLL_LOADED_NOTIFICATION_DATA Loaded;
    VCSML_LDR_DLL_LOADED_NOTIFICATION_DATA Unloaded;
};
using VCSML_LDR_DLL_NOTIFICATION_CALLBACK = VOID (CALLBACK *)(
    ULONG, const VCSML_LDR_DLL_NOTIFICATION_DATA*, PVOID);
using LdrRegisterDllNotificationFn = LONG (NTAPI *)(
    ULONG, VCSML_LDR_DLL_NOTIFICATION_CALLBACK, PVOID, PVOID*);
using LdrUnregisterDllNotificationFn = LONG (NTAPI *)(PVOID);
LdrRegisterDllNotificationFn g_ldr_register_dll_notification = nullptr;
LdrUnregisterDllNotificationFn g_ldr_unregister_dll_notification = nullptr;
PVOID g_dll_notification_cookie = nullptr;
volatile LONG g_dll_notification_failures = 0;

using GetFileAttributesAFn = DWORD (WINAPI*)(LPCSTR);
using GetFileAttributesWFn = DWORD (WINAPI*)(LPCWSTR);
using GetFileAttributesExAFn = BOOL (WINAPI*)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using GetFileAttributesExWFn = BOOL (WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using CreateFileAFn = HANDLE (WINAPI*)(LPCSTR, DWORD, DWORD,
    LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileWFn = HANDLE (WINAPI*)(LPCWSTR, DWORD, DWORD,
    LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateDirectoryAFn = BOOL (WINAPI*)(LPCSTR, LPSECURITY_ATTRIBUTES);
using CreateDirectoryWFn = BOOL (WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
using CreateDirectoryExAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPSECURITY_ATTRIBUTES);
using CreateDirectoryExWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPSECURITY_ATTRIBUTES);
using FindFirstFileAFn = HANDLE (WINAPI*)(LPCSTR, LPWIN32_FIND_DATAA);
using FindFirstFileWFn = HANDLE (WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using FindFirstFileExAFn = HANDLE (WINAPI*)(LPCSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
using FindFirstFileExWFn = HANDLE (WINAPI*)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
using DeleteFileAFn = BOOL (WINAPI*)(LPCSTR);
using DeleteFileWFn = BOOL (WINAPI*)(LPCWSTR);
using CopyFileAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, BOOL);
using CopyFileWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, BOOL);
using MoveFileAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR);
using MoveFileWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR);
using MoveFileExAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, DWORD);
using MoveFileExWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
using FindNextFileAFn = BOOL (WINAPI*)(HANDLE, LPWIN32_FIND_DATAA);
using FindNextFileWFn = BOOL (WINAPI*)(HANDLE, LPWIN32_FIND_DATAW);
using FindCloseFn = BOOL (WINAPI*)(HANDLE);
using GetModuleFileNameAFn = DWORD (WINAPI*)(HMODULE, LPSTR, DWORD);
using GetModuleFileNameWFn = DWORD (WINAPI*)(HMODULE, LPWSTR, DWORD);
using SetCurrentDirectoryAFn = BOOL (WINAPI*)(LPCSTR);
using SetCurrentDirectoryWFn = BOOL (WINAPI*)(LPCWSTR);
using GetPrivateProfileIntAFn = UINT (WINAPI*)(LPCSTR, LPCSTR, INT, LPCSTR);
using GetPrivateProfileIntWFn = UINT (WINAPI*)(LPCWSTR, LPCWSTR, INT, LPCWSTR);
using GetPrivateProfileSectionAFn = DWORD (WINAPI*)(LPCSTR, LPSTR, DWORD, LPCSTR);
using GetPrivateProfileSectionWFn = DWORD (WINAPI*)(LPCWSTR, LPWSTR, DWORD, LPCWSTR);
using GetPrivateProfileSectionNamesAFn = DWORD (WINAPI*)(LPSTR, DWORD, LPCSTR);
using GetPrivateProfileSectionNamesWFn = DWORD (WINAPI*)(LPWSTR, DWORD, LPCWSTR);
using GetPrivateProfileStringAFn = DWORD (WINAPI*)(LPCSTR, LPCSTR, LPCSTR, LPSTR, DWORD, LPCSTR);
using GetPrivateProfileStringWFn = DWORD (WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, DWORD, LPCWSTR);
using GetPrivateProfileStructAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPVOID, UINT, LPCSTR);
using GetPrivateProfileStructWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPVOID, UINT, LPCWSTR);
using WritePrivateProfileSectionAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPCSTR);
using WritePrivateProfileSectionWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR);
using WritePrivateProfileStringAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPCSTR, LPCSTR);
using WritePrivateProfileStringWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR);
using WritePrivateProfileStructAFn = BOOL (WINAPI*)(LPCSTR, LPCSTR, LPVOID, UINT, LPCSTR);
using WritePrivateProfileStructWFn = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPVOID, UINT, LPCWSTR);
using LoadLibraryAFn = HMODULE (WINAPI*)(LPCSTR);
using LoadLibraryWFn = HMODULE (WINAPI*)(LPCWSTR);
using LoadLibraryExAFn = HMODULE (WINAPI*)(LPCSTR, HANDLE, DWORD);
using LoadLibraryExWFn = HMODULE (WINAPI*)(LPCWSTR, HANDLE, DWORD);
using FreeLibraryFn = BOOL (WINAPI*)(HMODULE);
using GetProcAddressFn = FARPROC (WINAPI*)(HMODULE, LPCSTR);
using D3DCompileFromFileFn = HRESULT (WINAPI*)(
    LPCWSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, void*, void*);
using D3DReadFileToBlobFn = HRESULT (WINAPI*)(LPCWSTR, void*);
using D3DWriteBlobToFileFn = HRESULT (WINAPI*)(void*, LPCWSTR, BOOL);


GetFileAttributesAFn g_original_get_file_attributes_a = nullptr;
GetFileAttributesWFn g_original_get_file_attributes_w = nullptr;
GetFileAttributesExAFn g_original_get_file_attributes_ex_a = nullptr;
GetFileAttributesExWFn g_original_get_file_attributes_ex_w = nullptr;
CreateFileAFn g_original_create_file_a = nullptr;
CreateFileWFn g_original_create_file_w = nullptr;
CreateDirectoryAFn g_original_create_directory_a = nullptr;
CreateDirectoryWFn g_original_create_directory_w = nullptr;
CreateDirectoryExAFn g_original_create_directory_ex_a = nullptr;
CreateDirectoryExWFn g_original_create_directory_ex_w = nullptr;
FindFirstFileAFn g_original_find_first_file_a = nullptr;
FindFirstFileWFn g_original_find_first_file_w = nullptr;
FindFirstFileExAFn g_original_find_first_file_ex_a = nullptr;
FindFirstFileExWFn g_original_find_first_file_ex_w = nullptr;
DeleteFileAFn g_original_delete_file_a = nullptr;
DeleteFileWFn g_original_delete_file_w = nullptr;
CopyFileAFn g_original_copy_file_a = nullptr;
CopyFileWFn g_original_copy_file_w = nullptr;
MoveFileAFn g_original_move_file_a = nullptr;
MoveFileWFn g_original_move_file_w = nullptr;
MoveFileExAFn g_original_move_file_ex_a = nullptr;
MoveFileExWFn g_original_move_file_ex_w = nullptr;
FindNextFileAFn g_original_find_next_file_a = nullptr;
FindNextFileWFn g_original_find_next_file_w = nullptr;
FindCloseFn g_original_find_close = nullptr;
GetModuleFileNameAFn g_original_get_module_file_name_a = nullptr;
GetModuleFileNameWFn g_original_get_module_file_name_w = nullptr;
SetCurrentDirectoryAFn g_original_set_current_directory_a = nullptr;
SetCurrentDirectoryWFn g_original_set_current_directory_w = nullptr;
GetPrivateProfileIntAFn g_original_get_private_profile_int_a = nullptr;
GetPrivateProfileIntWFn g_original_get_private_profile_int_w = nullptr;
GetPrivateProfileSectionAFn g_original_get_private_profile_section_a = nullptr;
GetPrivateProfileSectionWFn g_original_get_private_profile_section_w = nullptr;
GetPrivateProfileSectionNamesAFn g_original_get_private_profile_section_names_a = nullptr;
GetPrivateProfileSectionNamesWFn g_original_get_private_profile_section_names_w = nullptr;
GetPrivateProfileStringAFn g_original_get_private_profile_string_a = nullptr;
GetPrivateProfileStringWFn g_original_get_private_profile_string_w = nullptr;
GetPrivateProfileStructAFn g_original_get_private_profile_struct_a = nullptr;
GetPrivateProfileStructWFn g_original_get_private_profile_struct_w = nullptr;
WritePrivateProfileSectionAFn g_original_write_private_profile_section_a = nullptr;
WritePrivateProfileSectionWFn g_original_write_private_profile_section_w = nullptr;
WritePrivateProfileStringAFn g_original_write_private_profile_string_a = nullptr;
WritePrivateProfileStringWFn g_original_write_private_profile_string_w = nullptr;
WritePrivateProfileStructAFn g_original_write_private_profile_struct_a = nullptr;
WritePrivateProfileStructWFn g_original_write_private_profile_struct_w = nullptr;
LoadLibraryAFn g_original_load_library_a = nullptr;
LoadLibraryWFn g_original_load_library_w = nullptr;
LoadLibraryExAFn g_original_load_library_ex_a = nullptr;
LoadLibraryExWFn g_original_load_library_ex_w = nullptr;
FreeLibraryFn g_original_free_library = nullptr;
GetProcAddressFn g_original_get_proc_address = nullptr;

bool PatchLoadedGameModules();
bool PatchModulePathImports(HMODULE module);
void RestoreModuleImportPatches(HMODULE module);
FARPROC WINAPI RedirectGetProcAddress(HMODULE module, LPCSTR symbol);

// RPC v2 uses a dedicated reader thread while request threads write to the
// same duplex pipe. Use true overlapped I/O so those operations can coexist.
bool PipeTransfer(HANDLE handle, void* buffer, DWORD size,
                  bool write, DWORD& transferred) {
    transferred = 0;
    if (handle == INVALID_HANDLE_VALUE || (!buffer && size != 0))
        return false;
    if (size == 0)
        return true;

    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent)
        return false;

    DWORD completed_bytes = 0;
    BOOL completed = write
        ? WriteFile(handle, buffer, size, &completed_bytes, &overlapped)
        : ReadFile(handle, buffer, size, &completed_bytes, &overlapped);
    if (!completed) {
        const DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING) {
            CloseHandle(overlapped.hEvent);
            return false;
        }
        if (WaitForSingleObject(overlapped.hEvent, INFINITE) != WAIT_OBJECT_0 ||
            !GetOverlappedResult(handle, &overlapped, &completed_bytes, FALSE)) {
            CloseHandle(overlapped.hEvent);
            return false;
        }
    }

    CloseHandle(overlapped.hEvent);
    transferred = completed_bytes;
    return true;
}

bool ReadExact(HANDLE handle, void* data, DWORD size) {
    auto* cursor = static_cast<unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!PipeTransfer(handle, cursor + total, size - total, false, read) ||
            read == 0)
            return false;
        total += read;
    }
    return true;
}

bool WriteExact(HANDLE handle, const void* data, DWORD size) {
    const auto* cursor = static_cast<const unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD written = 0;
        if (!PipeTransfer(handle,
                const_cast<unsigned char*>(cursor + total),
                size - total, true, written) || written == 0)
            return false;
        total += written;
    }
    return true;
}

void SignalRpcPendingEmptyLocked() {
    if (g_rpc_pending.empty() && g_rpc_pending_empty_event)
        SetEvent(g_rpc_pending_empty_event);
}

void FailAllRpcRequests(uint32_t status) {
    InterlockedExchange(&g_shutdown_requested, 1);
    AcquireSRWLockExclusive(&g_rpc_pending_lock);
    InterlockedExchange(&g_rpc_closing, 1);
    for (auto& entry : g_rpc_pending) {
        RpcPending* pending = entry.second;
        if (!pending || pending->completed) continue;
        pending->status = status;
        pending->completed = true;
        SetEvent(pending->completed_event);
    }
    ReleaseSRWLockExclusive(&g_rpc_pending_lock);
}

DWORD WINAPI RpcReaderThread(void*) {
    for (;;) {
        if (InterlockedCompareExchange(&g_rpc_reader_stop, 0, 0) != 0)
            return 0;

        vcsml_bridge::rpc::MessageHeader header{};
        if (!ReadExact(g_pipe, &header, sizeof(header))) {
            if (InterlockedCompareExchange(&g_rpc_reader_stop, 0, 0) != 0)
                return 0;
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusHostFailure);
            return 1;
        }
        if (!vcsml_bridge::rpc::ValidateHeader(header,
                vcsml_bridge::rpc::kDefaultMaxPayload)) {
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
            return 1;
        }

        std::vector<unsigned char> payload(header.payload_size);
        if (header.payload_size &&
            !ReadExact(g_pipe, payload.data(), header.payload_size)) {
            if (InterlockedCompareExchange(&g_rpc_reader_stop, 0, 0) != 0)
                return 0;
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusHostFailure);
            return 1;
        }

        if (header.message_kind == vcsml_bridge::rpc::Event) {
            if (header.flags == vcsml_bridge::rpc::HeaderFlagControl &&
                header.request_id == 0 && header.method_id == 0 &&
                payload.empty()) {
                InterlockedExchange(&g_shutdown_requested, 1);
                continue;
            }

            if (payload.size() < sizeof(vcsml_bridge::rpc::CallbackEventPrefix)) {
                InterlockedExchange(&g_rpc_connection_failed, 1);
                FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
                return 1;
            }
            vcsml_bridge::rpc::CallbackEventPrefix event{};
            std::memcpy(&event, payload.data(), sizeof(event));
            const void* arguments = payload.size() > sizeof(event)
                ? payload.data() + sizeof(event) : nullptr;
            const uint32_t argument_size = static_cast<uint32_t>(
                payload.size() - sizeof(event));
            if (!vcsml_bridge::rpc::ValidateCallbackEventFrame(
                    header, event, arguments, argument_size)) {
                InterlockedExchange(&g_rpc_connection_failed, 1);
                FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
                return 1;
            }

            bool registered = false;
            bool drop_if_busy = false;
            AcquireSRWLockShared(&g_callback_handlers_lock);
            const auto handler = g_callback_handlers.find(event.callback_id);
            registered = handler != g_callback_handlers.end() &&
                handler->second.registration_token == event.registration_token &&
                argument_size <= handler->second.max_argument_size;
            if (registered)
                drop_if_busy =
                    (handler->second.flags & vcsml_bridge::rpc::CallbackFlagDropIfBusy) != 0;
            ReleaseSRWLockShared(&g_callback_handlers_lock);
            if (!registered) {
                InterlockedExchange(&g_rpc_connection_failed, 1);
                FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
                return 1;
            }

            CallbackInvocation invocation{};
            invocation.header = header;
            invocation.prefix = event;
            if (argument_size)
                invocation.arguments.assign(
                    static_cast<const unsigned char*>(arguments),
                    static_cast<const unsigned char*>(arguments) + argument_size);
            bool queued = false;
            bool queue_full = false;
            uint32_t queued_events = 0;
            AcquireSRWLockExclusive(&g_callback_queue_lock);
            if (InterlockedCompareExchange(&g_callback_dispatcher_stop, 0, 0) == 0) {
                queued_events = static_cast<uint32_t>(g_callback_queue.size());
                if (queued_events >= vcsml_bridge::rpc::kMaxQueuedCallbackEvents) {
                    queue_full = true;
                } else {
                    try {
                        g_callback_queue.push_back(std::move(invocation));
                        queued = true;
                    } catch (...) { queued = false; }
                }
            }
            ReleaseSRWLockExclusive(&g_callback_queue_lock);
            if (!queued) {
                if (queue_full && drop_if_busy &&
                    vcsml_bridge::rpc::ShouldDropCallbackNotification(
                        header.request_id,
                        vcsml_bridge::rpc::CallbackFlagDropIfBusy,
                        queued_events))
                    continue;
                InterlockedExchange(&g_rpc_connection_failed, 1);
                FailAllRpcRequests(vcsml_bridge::rpc::StatusHostFailure);
                return 1;
            }
            if (g_callback_queue_event) SetEvent(g_callback_queue_event);
            continue;
        }

        if (header.message_kind == vcsml_bridge::rpc::ProtocolError) {
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
            return 1;
        }

        if (header.message_kind != vcsml_bridge::rpc::Response ||
            header.flags != vcsml_bridge::rpc::HeaderFlagNone ||
            payload.size() < sizeof(vcsml_bridge::rpc::ResponsePrefix)) {
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
            return 1;
        }

        vcsml_bridge::rpc::ResponsePrefix prefix{};
        std::memcpy(&prefix, payload.data(), sizeof(prefix));
        const bool service_response =
            vcsml_bridge::rpc::IsServiceMethod(header.method_id);
        const bool service_schema_required = service_response &&
            (g_rpc_features & vcsml_bridge::rpc::FeatureSemanticAdapters) != 0;
        if (prefix.diagnostic_size > payload.size() - sizeof(prefix) ||
            prefix.status > vcsml_bridge::rpc::StatusUnsupportedFeature ||
            prefix.flags != 0 ||
            (service_schema_required &&
                (prefix.result_schema_id != header.method_id ||
                 prefix.result_schema_version !=
                    vcsml_bridge::rpc::kServiceDescriptorVersion)) ||
            (!service_response &&
                (prefix.result_schema_id != 0 ||
                 prefix.result_schema_version != 0))) {
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
            return 1;
        }

        bool method_mismatch = false;
        AcquireSRWLockExclusive(&g_rpc_pending_lock);
        const auto found = g_rpc_pending.find(header.request_id);
        if (found != g_rpc_pending.end()) {
            RpcPending* pending = found->second;
            if (pending && !pending->completed) {
                if (pending->method_id != header.method_id) {
                    pending->status = vcsml_bridge::rpc::StatusProtocolFailure;
                    method_mismatch = true;
                } else {
                    pending->status = prefix.status;
                    const size_t result_offset =
                        sizeof(prefix) + prefix.diagnostic_size;
                    pending->response.assign(
                        payload.begin() + result_offset, payload.end());
                }
                pending->completed = true;
                SetEvent(pending->completed_event);
            }
        }
        // Unknown IDs are late responses to calls that already timed out and
        // were cancelled. They are discarded without corrupting other calls.
        ReleaseSRWLockExclusive(&g_rpc_pending_lock);

        if (method_mismatch) {
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusProtocolFailure);
            return 1;
        }
    }
}

void SendCallbackResponse(uint64_t request_id, uint32_t callback_id,
                           uint32_t status, const void* result,
                           uint32_t result_size) {
    if (request_id == 0) return;
    if (result_size > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::ResponsePrefix))
        status = vcsml_bridge::rpc::StatusOutOfRange, result_size = 0;
    vcsml_bridge::rpc::ResponsePrefix prefix{};
    prefix.status = status;
    const uint32_t payload_size = static_cast<uint32_t>(sizeof(prefix)) + result_size;
    std::vector<unsigned char> payload(payload_size);
    std::memcpy(payload.data(), &prefix, sizeof(prefix));
    if (result_size && result)
        std::memcpy(payload.data() + sizeof(prefix), result, result_size);
    vcsml_bridge::rpc::MessageHeader response{};
    response.magic = vcsml_bridge::rpc::kMagic;
    response.major = vcsml_bridge::rpc::kMajorVersion;
    response.minor = vcsml_bridge::rpc::kMinorVersion;
    response.header_size = static_cast<uint32_t>(sizeof(response));
    response.message_kind = vcsml_bridge::rpc::Response;
    response.payload_size = payload_size;
    response.request_id = request_id;
    response.method_id = callback_id;
    AcquireSRWLockExclusive(&g_rpc_write_lock);
    const bool sent = WriteExact(g_pipe, &response, sizeof(response)) &&
        WriteExact(g_pipe, payload.data(), payload_size);
    ReleaseSRWLockExclusive(&g_rpc_write_lock);
    if (!sent) {
        InterlockedExchange(&g_rpc_connection_failed, 1);
        FailAllRpcRequests(vcsml_bridge::rpc::StatusHostFailure);
    }
}

DWORD WINAPI CallbackDispatcherThread(void*) {
    for (;;) {
        WaitForSingleObject(g_callback_queue_event, INFINITE);
        for (;;) {
            CallbackInvocation invocation{};
            bool have_item = false;
            AcquireSRWLockExclusive(&g_callback_queue_lock);
            if (!g_callback_queue.empty()) {
                invocation = std::move(g_callback_queue.front());
                g_callback_queue.pop_front();
                have_item = true;
            }
            const bool stopping =
                InterlockedCompareExchange(&g_callback_dispatcher_stop, 0, 0) != 0;
            ReleaseSRWLockExclusive(&g_callback_queue_lock);
            if (!have_item) {
                if (stopping) return 0;
                break;
            }

            VCSML_BridgeCallbackFn callback = nullptr;
            HANDLE idle_event = nullptr;
            AcquireSRWLockExclusive(&g_callback_handlers_lock);
            const auto found = g_callback_handlers.find(invocation.prefix.callback_id);
            if (found != g_callback_handlers.end() &&
                found->second.registration_token == invocation.prefix.registration_token &&
                invocation.arguments.size() <= found->second.max_argument_size) {
                if (found->second.active_calls++ == 0 && found->second.idle_event)
                    ResetEvent(found->second.idle_event);
                callback = found->second.callback;
                idle_event = found->second.idle_event;
            }
            ReleaseSRWLockExclusive(&g_callback_handlers_lock);

            uint32_t status = vcsml_bridge::rpc::StatusCancelled;
            std::vector<unsigned char> result;
            if (callback && !stopping) {
                const uint32_t capacity = vcsml_bridge::rpc::kDefaultMaxPayload -
                    static_cast<uint32_t>(sizeof(vcsml_bridge::rpc::ResponsePrefix));
                try {
                    result.resize(capacity);
                    uint32_t result_size = 0;
                    g_active_callback_id = invocation.prefix.callback_id;
                    const int callback_ok = callback(
                        invocation.prefix.callback_id,
                        invocation.arguments.empty() ? nullptr : invocation.arguments.data(),
                        static_cast<uint32_t>(invocation.arguments.size()),
                        result.data(), capacity, &result_size);
                    g_active_callback_id = 0;
                    if (callback_ok && result_size <= capacity) {
                        result.resize(result_size);
                        status = vcsml_bridge::rpc::StatusSuccess;
                    } else {
                        result.clear();
                        status = callback_ok
                            ? vcsml_bridge::rpc::StatusOutOfRange
                            : vcsml_bridge::rpc::StatusHostFailure;
                    }
                } catch (...) {
                    g_active_callback_id = 0;
                    result.clear();
                    status = vcsml_bridge::rpc::StatusHostFailure;
                }
            }
            if (invocation.header.request_id != 0)
                SendCallbackResponse(invocation.header.request_id,
                    invocation.prefix.callback_id, status,
                    result.empty() ? nullptr : result.data(),
                    static_cast<uint32_t>(result.size()));

            if (callback) {
                AcquireSRWLockExclusive(&g_callback_handlers_lock);
                const auto current = g_callback_handlers.find(invocation.prefix.callback_id);
                if (current != g_callback_handlers.end() &&
                    current->second.registration_token == invocation.prefix.registration_token) {
                    if (current->second.active_calls) --current->second.active_calls;
                    if (current->second.active_calls == 0 && current->second.idle_event)
                        SetEvent(current->second.idle_event);
                } else if (idle_event) {
                    // The registration may have been removed after dispatch began.
                    SetEvent(idle_event);
                }
                ReleaseSRWLockExclusive(&g_callback_handlers_lock);
            }
        }
        if (InterlockedCompareExchange(&g_callback_dispatcher_stop, 0, 0) != 0)
            return 0;
    }
}

bool StartCallbackDispatcher() {
    InterlockedExchange(&g_callback_dispatcher_stop, 0);
    g_callback_queue_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_callback_queue_event) return false;
    g_callback_dispatcher_thread = CreateThread(nullptr, 0,
        CallbackDispatcherThread, nullptr, 0, nullptr);
    if (!g_callback_dispatcher_thread) {
        CloseHandle(g_callback_queue_event);
        g_callback_queue_event = nullptr;
        return false;
    }
    return true;
}

bool StopCallbackDispatcher() {
    if (!g_callback_dispatcher_thread) return true;
    InterlockedExchange(&g_callback_dispatcher_stop, 1);
    if (g_callback_queue_event) SetEvent(g_callback_queue_event);
    const DWORD wait = WaitForSingleObject(g_callback_dispatcher_thread, 30000);
    if (wait != WAIT_OBJECT_0) return false;
    CloseHandle(g_callback_dispatcher_thread);
    g_callback_dispatcher_thread = nullptr;
    if (g_callback_queue_event) CloseHandle(g_callback_queue_event);
    g_callback_queue_event = nullptr;
    return true;
}

bool StartRpcReader() {
    InterlockedExchange(&g_rpc_reader_stop, 0);
    InterlockedExchange(&g_rpc_connection_failed, 0);
    InterlockedExchange(&g_rpc_closing, 0);
    g_rpc_pending_empty_event = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    if (!g_rpc_pending_empty_event) return false;
    g_rpc_reader_thread = CreateThread(nullptr, 0, RpcReaderThread,
        nullptr, 0, nullptr);
    if (!g_rpc_reader_thread) {
        CloseHandle(g_rpc_pending_empty_event);
        g_rpc_pending_empty_event = nullptr;
        return false;
    }
    if (!StartCallbackDispatcher()) {
        InterlockedExchange(&g_rpc_reader_stop, 1);
        CancelIoEx(g_pipe, nullptr);
        WaitForSingleObject(g_rpc_reader_thread, INFINITE);
        CloseHandle(g_rpc_reader_thread);
        g_rpc_reader_thread = nullptr;
        CloseHandle(g_rpc_pending_empty_event);
        g_rpc_pending_empty_event = nullptr;
        return false;
    }
    return true;
}

bool StopRpcReader() {
    if (!StopCallbackDispatcher()) return false;
    AcquireSRWLockExclusive(&g_rpc_pending_lock);
    InterlockedExchange(&g_rpc_closing, 1);
    ReleaseSRWLockExclusive(&g_rpc_pending_lock);
    if (g_rpc_reader_thread) {
        InterlockedExchange(&g_rpc_reader_stop, 1);
        CancelSynchronousIo(g_rpc_reader_thread);
        if (g_pipe != INVALID_HANDLE_VALUE)
            CancelIoEx(g_pipe, nullptr);
        WaitForSingleObject(g_rpc_reader_thread, INFINITE);
        CloseHandle(g_rpc_reader_thread);
        g_rpc_reader_thread = nullptr;
    }
    FailAllRpcRequests(vcsml_bridge::rpc::StatusCancelled);

    bool drained = false;
    if (g_rpc_pending_empty_event) {
        drained = WaitForSingleObject(g_rpc_pending_empty_event, 5000) ==
            WAIT_OBJECT_0;
        if (drained) {
            CloseHandle(g_rpc_pending_empty_event);
            g_rpc_pending_empty_event = nullptr;
        }
    } else {
        AcquireSRWLockExclusive(&g_rpc_pending_lock);
        drained = g_rpc_pending.empty();
        ReleaseSRWLockExclusive(&g_rpc_pending_lock);
    }
    return drained;
}

bool SendRpcCancel(uint64_t request_id) {
    vcsml_bridge::rpc::MessageHeader cancel{};
    cancel.magic = vcsml_bridge::rpc::kMagic;
    cancel.major = vcsml_bridge::rpc::kMajorVersion;
    cancel.minor = vcsml_bridge::rpc::kMinorVersion;
    cancel.header_size = static_cast<uint32_t>(sizeof(cancel));
    cancel.message_kind = vcsml_bridge::rpc::Cancel;
    cancel.request_id = request_id;
    AcquireSRWLockExclusive(&g_rpc_write_lock);
    AcquireSRWLockExclusive(&g_rpc_pending_lock);
    const bool closing =
        InterlockedCompareExchange(&g_rpc_closing, 0, 0) != 0;
    ReleaseSRWLockExclusive(&g_rpc_pending_lock);
    const bool sent = !closing && WriteExact(g_pipe, &cancel, sizeof(cancel));
    ReleaseSRWLockExclusive(&g_rpc_write_lock);
    return sent;
}

bool SendRpcMessage(uint32_t type, const void* payload,
                    uint32_t payload_size,
                    std::vector<unsigned char>& response) {
    if (g_pipe == INVALID_HANDLE_VALUE ||
        payload_size > vcsml_bridge::rpc::kDefaultMaxPayload ||
        InterlockedCompareExchange(&g_rpc_connection_failed, 0, 0) != 0 ||
        InterlockedCompareExchange(&g_rpc_closing, 0, 0) != 0)
        return false;
    if (InterlockedCompareExchange(&g_shutdown_requested, 0, 0) != 0 &&
        type != Ready && !g_in_shutdown_callback)
        return false;

    RpcPending pending{};
    pending.completed_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    pending.method_id = type;
    if (!pending.completed_event) return false;

    uint64_t request_id = static_cast<uint64_t>(
        InterlockedIncrement64(&g_rpc_request_id));
    if (request_id == 0)
        request_id = static_cast<uint64_t>(InterlockedIncrement64(&g_rpc_request_id));

    AcquireSRWLockExclusive(&g_rpc_pending_lock);
    if (InterlockedCompareExchange(&g_rpc_closing, 0, 0) != 0) {
        ReleaseSRWLockExclusive(&g_rpc_pending_lock);
        CloseHandle(pending.completed_event);
        return false;
    }
    if (g_rpc_pending_empty_event) ResetEvent(g_rpc_pending_empty_event);
    g_rpc_pending[request_id] = &pending;
    ReleaseSRWLockExclusive(&g_rpc_pending_lock);

    vcsml_bridge::rpc::MessageHeader header{};
    header.magic = vcsml_bridge::rpc::kMagic;
    header.major = vcsml_bridge::rpc::kMajorVersion;
    header.minor = vcsml_bridge::rpc::kMinorVersion;
    header.header_size = static_cast<uint32_t>(sizeof(header));
    header.message_kind = vcsml_bridge::rpc::Request;
    header.payload_size = payload_size;
    header.request_id = request_id;
    header.method_id = type;

    AcquireSRWLockExclusive(&g_rpc_write_lock);
    AcquireSRWLockExclusive(&g_rpc_pending_lock);
    const bool closing =
        InterlockedCompareExchange(&g_rpc_closing, 0, 0) != 0;
    ReleaseSRWLockExclusive(&g_rpc_pending_lock);
    const bool sent = !closing &&
        WriteExact(g_pipe, &header, sizeof(header)) &&
        (!payload_size || WriteExact(g_pipe, payload, payload_size));
    ReleaseSRWLockExclusive(&g_rpc_write_lock);
    if (!sent) {
        AcquireSRWLockExclusive(&g_rpc_pending_lock);
        g_rpc_pending.erase(request_id);
        SignalRpcPendingEmptyLocked();
        ReleaseSRWLockExclusive(&g_rpc_pending_lock);
        CloseHandle(pending.completed_event);
        if (!closing) {
            InterlockedExchange(&g_rpc_connection_failed, 1);
            FailAllRpcRequests(vcsml_bridge::rpc::StatusHostFailure);
        }
        return false;
    }

    const DWORD wait = WaitForSingleObject(pending.completed_event, VCSML_BRIDGE_RPC_TIMEOUT_MS);
    AcquireSRWLockExclusive(&g_rpc_pending_lock);
    const auto found = g_rpc_pending.find(request_id);
    const bool completed = found != g_rpc_pending.end() && pending.completed;
    const uint32_t status = pending.status;
    if (found != g_rpc_pending.end())
        g_rpc_pending.erase(found);
    SignalRpcPendingEmptyLocked();
    if (completed && status == vcsml_bridge::rpc::StatusSuccess)
        response.swap(pending.response);
    ReleaseSRWLockExclusive(&g_rpc_pending_lock);

    if (wait != WAIT_OBJECT_0 && !completed)
        SendRpcCancel(request_id);
    CloseHandle(pending.completed_event);
    return completed && status == vcsml_bridge::rpc::StatusSuccess;
}



bool SendMessage(uint32_t type, const void* payload, uint32_t payload_size,
                 std::vector<unsigned char>& response) {
    if (g_rpc_v2_active)
        return SendRpcMessage(type, payload, payload_size, response);

    AcquireSRWLockExclusive(&g_pipe_lock);
    struct PipeLockGuard {
        ~PipeLockGuard() { ReleaseSRWLockExclusive(&g_pipe_lock); }
    } guard;

    if (g_pipe == INVALID_HANDLE_VALUE || payload_size > VCSML_BRIDGE_MAX_MESSAGE)
        return false;
    if (InterlockedCompareExchange(&g_shutdown_requested, 0, 0) != 0 &&
        type != Ready && !g_in_shutdown_callback)
        return false;

    MessageHeader header{};
    header.magic = kMagic;
    header.version = kVersion;
    header.type = type;
    header.payload_size = payload_size;
    header.request_id = g_request_id++;

    if (!WriteExact(g_pipe, &header, sizeof(header)) ||
        (payload_size && !WriteExact(g_pipe, payload, payload_size)))
        return false;

    MessageHeader reply{};
    for (;;) {
        if (!ReadExact(g_pipe, &reply, sizeof(reply)) ||
            reply.magic != kMagic || reply.version != kVersion ||
            reply.payload_size > VCSML_BRIDGE_MAX_MESSAGE)
            return false;

        // Shutdown shares the server-to-client byte stream with RPC replies.
        // If it arrives while this call is waiting for its response, defer
        // shutdown until the in-flight response has been consumed.
        if (reply.type == Shutdown) {
            if (reply.payload_size != 0 || reply.request_id != 0)
                return false;
            InterlockedExchange(&g_shutdown_requested, 1);
            continue;
        }

        if (reply.type != (type | kResponseBit) ||
            reply.request_id != header.request_id)
            return false;
        break;
    }

    response.resize(reply.payload_size);
    return reply.payload_size == 0 ||
        ReadExact(g_pipe, response.data(), reply.payload_size);
}

void __cdecl HostLog(const char* message) {
    if (!message) return;
    const size_t length = std::min<std::size_t>(std::strlen(message), 4096);
    std::vector<unsigned char> ignored;
    SendMessage(Log, message, static_cast<uint32_t>(length + 1), ignored);
}

void HostLogFormat(const char* format, ...) {
    char message[4096]{};
    va_list args;
    va_start(args, format);
    _vsnprintf_s(message, sizeof(message), _TRUNCATE,
        format ? format : "(null)", args);
    va_end(args);
    HostLog(message);
}

uint32_t __cdecl HostGetGameRoot(char* buffer, uint32_t buffer_size) {
    if (!buffer || buffer_size == 0) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetGameRoot, nullptr, 0, response) || response.empty())
        return 0;

    const size_t count = std::min<std::size_t>(buffer_size - 1, response.size() - 1);
    std::memcpy(buffer, response.data(), count);
    buffer[count] = '\0';
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostReadGameFile(const char* relative_path, void* buffer,
                                  uint32_t buffer_size) {
    if (!relative_path || !buffer || buffer_size == 0) return 0;
    const size_t length = std::strlen(relative_path);
    if (length == 0 || length >= 1024) return 0;

    std::vector<unsigned char> response;
    if (!SendMessage(ReadGameFile, relative_path,
                     static_cast<uint32_t>(length + 1), response))
        return 0;

    const size_t count = std::min<std::size_t>(buffer_size, response.size());
    if (count) std::memcpy(buffer, response.data(), count);
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostResolveGameFilePath(const char* relative_path,
                                         char* output_path,
                                         uint32_t output_capacity) {
    if (!relative_path || !output_path || output_capacity == 0) return 0;
    const size_t length = std::strlen(relative_path);
    if (length == 0 || length >= 1024) return 0;

    std::vector<unsigned char> response;
    if (!SendMessage(ResolveGameFilePath, relative_path,
            static_cast<uint32_t>(length + 1), response) ||
        response.empty() || response.back() != 0 ||
        response.size() > output_capacity)
        return 0;

    std::memcpy(output_path, response.data(), response.size());
    return static_cast<uint32_t>(response.size() - 1);
}


uint32_t __cdecl HostRegisterCallback(
    uint32_t callback_id, uint16_t flags, uint32_t max_argument_size,
    VCSML_BridgeCallbackFn callback, uint64_t* registration_token) {
    if (registration_token) *registration_token = 0;
    if (!g_rpc_v2_active ||
        (g_rpc_features & vcsml_bridge::rpc::FeatureCallbacks) == 0 ||
        !callback || !registration_token) return 0;
    vcsml_bridge::rpc::CallbackRegistrationRequest request{};
    request.callback_id = callback_id;
    request.descriptor_version = vcsml_bridge::rpc::kCallbackDescriptorVersion;
    request.flags = flags;
    request.max_argument_size = max_argument_size;
    if (!vcsml_bridge::rpc::ValidateCallbackRegistration(request)) return 0;
    AcquireSRWLockExclusive(&g_callback_handlers_lock);
    const bool duplicate = g_callback_handlers.find(callback_id) != g_callback_handlers.end();
    ReleaseSRWLockExclusive(&g_callback_handlers_lock);
    if (duplicate) return 0;
    // Allocate all worker-local lifetime state before the host accepts the
    // registration. Otherwise an event-allocation failure after the RPC
    // succeeds would leave an unreachable registration on the host.
    HANDLE idle_event = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    if (!idle_event) return 0;
    std::vector<unsigned char> response;
    if (!SendRpcMessage(vcsml_bridge::rpc::MethodRegisterCallback,
            &request, sizeof(request), response) ||
        response.size() != sizeof(vcsml_bridge::rpc::CallbackRegistrationResult)) {
        CloseHandle(idle_event);
        return 0;
    }
    vcsml_bridge::rpc::CallbackRegistrationResult result{};
    std::memcpy(&result, response.data(), sizeof(result));
    if (result.registration_token == 0) {
        CloseHandle(idle_event);
        return 0;
    }
    bool stored = false;
    AcquireSRWLockExclusive(&g_callback_handlers_lock);
    try {
        BridgeCallbackHandler handler{};
        handler.registration_token = result.registration_token;
        handler.max_argument_size = max_argument_size;
        handler.flags = flags;
        handler.callback = callback;
        handler.idle_event = idle_event;
        stored = g_callback_handlers.emplace(callback_id, handler).second;
    } catch (...) { stored = false; }
    ReleaseSRWLockExclusive(&g_callback_handlers_lock);
    if (!stored) {
        vcsml_bridge::rpc::CallbackUnregistrationRequest rollback{};
        rollback.registration_token = result.registration_token;
        rollback.callback_id = callback_id;
        std::vector<unsigned char> ignored;
        SendRpcMessage(vcsml_bridge::rpc::MethodUnregisterCallback,
            &rollback, sizeof(rollback), ignored);
        CloseHandle(idle_event);
        return 0;
    }
    *registration_token = result.registration_token;
    return 1;
}

uint32_t __cdecl HostUnregisterCallback(
    uint32_t callback_id, uint64_t registration_token) {
    if (!g_rpc_v2_active || callback_id == 0 || registration_token == 0 ||
        g_active_callback_id == callback_id)
        return 0;

    bool host_unregistered = false;
    AcquireSRWLockExclusive(&g_callback_handlers_lock);
    auto found = g_callback_handlers.find(callback_id);
    if (found == g_callback_handlers.end() ||
        found->second.registration_token != registration_token ||
        found->second.unregister_in_progress) {
        ReleaseSRWLockExclusive(&g_callback_handlers_lock);
        return 0;
    }
    host_unregistered = found->second.host_unregistered;
    if (!host_unregistered)
        found->second.unregister_in_progress = true;
    ReleaseSRWLockExclusive(&g_callback_handlers_lock);

    if (!host_unregistered) {
        vcsml_bridge::rpc::CallbackUnregistrationRequest request{};
        request.registration_token = registration_token;
        request.callback_id = callback_id;
        std::vector<unsigned char> response;
        const bool rpc_ok = SendRpcMessage(
            vcsml_bridge::rpc::MethodUnregisterCallback,
            &request, sizeof(request), response) && response.empty();

        AcquireSRWLockExclusive(&g_callback_handlers_lock);
        found = g_callback_handlers.find(callback_id);
        if (found == g_callback_handlers.end() ||
            found->second.registration_token != registration_token) {
            ReleaseSRWLockExclusive(&g_callback_handlers_lock);
            return 0;
        }
        found->second.unregister_in_progress = false;
        if (rpc_ok)
            found->second.host_unregistered = true;
        ReleaseSRWLockExclusive(&g_callback_handlers_lock);
        if (!rpc_ok) return 0;
    }

    // The host no longer emits new events for this token. Keep the local
    // callback entry until all invocations already dispatched by the worker
    // have drained. The active_calls check and erase happen under one lock so
    // a dispatcher cannot start between a signaled event and map removal.
    for (;;) {
        HANDLE idle_event = nullptr;
        AcquireSRWLockExclusive(&g_callback_handlers_lock);
        found = g_callback_handlers.find(callback_id);
        if (found == g_callback_handlers.end() ||
            found->second.registration_token != registration_token) {
            ReleaseSRWLockExclusive(&g_callback_handlers_lock);
            return 0;
        }
        if (found->second.active_calls == 0) {
            idle_event = found->second.idle_event;
            g_callback_handlers.erase(found);
            ReleaseSRWLockExclusive(&g_callback_handlers_lock);
            if (idle_event) CloseHandle(idle_event);
            return 1;
        }
        idle_event = found->second.idle_event;
        ReleaseSRWLockExclusive(&g_callback_handlers_lock);

        if (!idle_event || WaitForSingleObject(idle_event, 30000) != WAIT_OBJECT_0)
            return 0; // Keep the handler and callback code mapped for a retry.
    }
}

bool GetBoundedHookStringLength(
    const char* value, uint32_t maximum, uint16_t& length) {
    length = 0;
    if (!value) return false;
    while (length <= maximum && value[length] != 0) ++length;
    return length != 0 && length <= maximum;
}

uint32_t __cdecl HostRegisterHook(
    uint32_t hook_id, uint16_t hook_kind, uint16_t policy,
    uint32_t signature_id, uint16_t signature_version,
    const char* target_module, const char* import_module, const char* symbol,
    uint32_t callback_id, uint64_t callback_registration_token,
    uint32_t max_argument_size, uint64_t* hook_registration_token) {
    if (hook_registration_token) *hook_registration_token = 0;
    if (!g_rpc_v2_active ||
        (g_rpc_features & vcsml_bridge::rpc::FeatureRemoteHooks) == 0 ||
        !hook_registration_token || callback_id == 0 ||
        callback_registration_token == 0)
        return 0;

    vcsml_bridge::rpc::HookRegistrationRequest request{};
    request.hook_id = hook_id;
    request.descriptor_version = vcsml_bridge::rpc::kHookDescriptorVersion;
    request.hook_kind = hook_kind;
    request.policy = policy;
    request.calling_convention = vcsml_bridge::rpc::HookCallingConventionWin64;
    request.signature_id = signature_id;
    request.signature_version = signature_version;
    request.callback_id = callback_id;
    request.max_argument_size = max_argument_size;
    request.max_result_size = 0;
    request.callback_registration_token = callback_registration_token;

    uint16_t target_size = 0;
    uint16_t import_size = 0;
    uint16_t symbol_size = 0;
    if (!GetBoundedHookStringLength(target_module,
            vcsml_bridge::rpc::kMaxHookModuleName, target_size) ||
        !GetBoundedHookStringLength(symbol,
            vcsml_bridge::rpc::kMaxHookSymbolName, symbol_size))
        return 0;
    if (import_module &&
        !GetBoundedHookStringLength(import_module,
            vcsml_bridge::rpc::kMaxHookModuleName, import_size))
        return 0;
    request.target_module_size = target_size;
    request.import_module_size = import_size;
    request.symbol_size = symbol_size;

    AcquireSRWLockShared(&g_callback_handlers_lock);
    const auto callback = g_callback_handlers.find(callback_id);
    const bool callback_matches = callback != g_callback_handlers.end() &&
        callback->second.registration_token == callback_registration_token;
    ReleaseSRWLockShared(&g_callback_handlers_lock);
    if (!callback_matches) return 0;

    const uint32_t names_size = static_cast<uint32_t>(target_size) +
        static_cast<uint32_t>(import_size) + static_cast<uint32_t>(symbol_size);
    std::vector<unsigned char> payload;
    try {
        payload.resize(sizeof(request) + names_size);
    } catch (...) {
        return 0;
    }
    std::memcpy(payload.data(), &request, sizeof(request));
    unsigned char* names = payload.data() + sizeof(request);
    std::memcpy(names, target_module, target_size);
    if (import_size)
        std::memcpy(names + target_size, import_module, import_size);
    std::memcpy(names + target_size + import_size, symbol, symbol_size);
    if (!vcsml_bridge::rpc::ValidateHookRegistration(
            request, names, names_size)) {
        HostLog("x86 bridge register_hook rejected its locally encoded request.");
        return 0;
    }

    std::vector<unsigned char> response;
    if (!SendRpcMessage(vcsml_bridge::rpc::MethodRegisterHook,
            payload.data(), static_cast<uint32_t>(payload.size()), response)) {
        HostLog("x86 bridge register_hook RPC was rejected or failed in the host.");
        return 0;
    }
    if (response.size() != sizeof(vcsml_bridge::rpc::HookRegistrationResult)) {
        HostLog("x86 bridge register_hook received an invalid response size.");
        return 0;
    }
    vcsml_bridge::rpc::HookRegistrationResult result{};
    std::memcpy(&result, response.data(), sizeof(result));
    if (result.hook_registration_token == 0) return 0;
    *hook_registration_token = result.hook_registration_token;
    return 1;
}

uint32_t __cdecl HostUnregisterHook(
    uint32_t hook_id, uint64_t hook_registration_token) {
    if (!g_rpc_v2_active ||
        (g_rpc_features & vcsml_bridge::rpc::FeatureRemoteHooks) == 0 ||
        hook_id == 0 || hook_registration_token == 0)
        return 0;
    vcsml_bridge::rpc::HookUnregistrationRequest request{};
    request.hook_registration_token = hook_registration_token;
    request.hook_id = hook_id;
    std::vector<unsigned char> response;
    return SendRpcMessage(vcsml_bridge::rpc::MethodUnregisterHook,
        &request, sizeof(request), response) && response.empty() ? 1u : 0u;
}

uint32_t __cdecl HostInvokeService(
    uint32_t service_id, uint16_t descriptor_version, uint16_t argument_count,
    const void* arguments, uint32_t arguments_size, uint16_t result_count,
    void* result, uint32_t result_capacity, uint32_t* result_size) {
    if (result_size) *result_size = 0;
    const vcsml_bridge::rpc::ServiceSchemaDescriptor* schema =
        vcsml_bridge::rpc::FindServiceSchema(service_id);
    if (!g_rpc_v2_active ||
        (g_rpc_features & vcsml_bridge::rpc::FeatureSemanticAdapters) == 0 ||
        !schema || descriptor_version != schema->descriptor_version ||
        argument_count != schema->argument_count ||
        result_count != schema->result_count ||
        !result_size || (arguments_size != 0 && !arguments) ||
        (result_capacity != 0 && !result) ||
        arguments_size > vcsml_bridge::rpc::kDefaultMaxPayload -
            sizeof(vcsml_bridge::rpc::CallPrefix) ||
        !vcsml_bridge::rpc::ValidateServiceArguments(
            service_id, arguments, arguments_size))
        return 0;

    vcsml_bridge::rpc::CallPrefix prefix{};
    prefix.descriptor_version = descriptor_version;
    prefix.argument_count = argument_count;
    prefix.call_flags = 0;
    std::vector<unsigned char> payload;
    try {
        payload.resize(sizeof(prefix) + arguments_size);
    } catch (...) {
        return 0;
    }
    std::memcpy(payload.data(), &prefix, sizeof(prefix));
    if (arguments_size)
        std::memcpy(payload.data() + sizeof(prefix), arguments, arguments_size);

    std::vector<unsigned char> response;
    if (!SendRpcMessage(service_id, payload.data(),
            static_cast<uint32_t>(payload.size()), response) ||
        response.size() > result_capacity ||
        !vcsml_bridge::rpc::ValidateServiceResults(
            service_id, response.empty() ? nullptr : response.data(),
            static_cast<uint32_t>(response.size())))
        return 0;
    if (!response.empty())
        std::memcpy(result, response.data(), response.size());
    *result_size = static_cast<uint32_t>(response.size());
    return 1;
}

bool WideToAnsi(const wchar_t* input, std::string& output) {
    output.clear();
    if (!input || !input[0]) return false;
    const int required = WideCharToMultiByte(
        CP_ACP, 0, input, -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1) return false;
    std::vector<char> buffer(static_cast<std::size_t>(required));
    if (!WideCharToMultiByte(CP_ACP, 0, input, -1,
            buffer.data(), required, nullptr, nullptr))
        return false;
    output.assign(buffer.data());
    return true;
}

bool FindModulePathContext(HMODULE module, std::string& translation_directory) {
    translation_directory.clear();
    if (!module) return false;
    AcquireSRWLockShared(&g_module_path_contexts_lock);
    for (const ModulePathContext& context : g_module_path_contexts) {
        if (context.module == module) {
            translation_directory = context.translation_directory;
            break;
        }
    }
    ReleaseSRWLockShared(&g_module_path_contexts_lock);
    return !translation_directory.empty();
}

void RegisterModulePathContext(HMODULE module, const std::string& translation_directory) {
    if (!module || translation_directory.empty()) return;
    AcquireSRWLockExclusive(&g_module_path_contexts_lock);
    try {
        auto found = std::find_if(g_module_path_contexts.begin(), g_module_path_contexts.end(),
            [module](const ModulePathContext& context) { return context.module == module; });
        if (found != g_module_path_contexts.end())
            found->translation_directory = translation_directory;
        else
            g_module_path_contexts.push_back({module, translation_directory});
    } catch (...) {
        InterlockedIncrement(&g_dll_notification_failures);
    }
    ReleaseSRWLockExclusive(&g_module_path_contexts_lock);
}

void UnregisterModulePathContext(HMODULE module) {
    if (!module) return;
    AcquireSRWLockExclusive(&g_module_path_contexts_lock);
    g_module_path_contexts.erase(
        std::remove_if(g_module_path_contexts.begin(), g_module_path_contexts.end(),
            [module](const ModulePathContext& context) { return context.module == module; }),
        g_module_path_contexts.end());
    ReleaseSRWLockExclusive(&g_module_path_contexts_lock);
}

class ScopedPendingTranslationDirectory {
public:
    explicit ScopedPendingTranslationDirectory(const std::string* directory)
        : previous_(g_pending_translation_directory) {
        g_pending_translation_directory = directory;
    }
    ~ScopedPendingTranslationDirectory() { g_pending_translation_directory = previous_; }
private:
    const std::string* previous_;
};

bool IsWindowsSystemDll(const VCSML_UNICODE_STRING* full_name) {
    if (g_windows_directory.empty() || !full_name || !full_name->Buffer ||
        full_name->Length == 0)
        return false;
    const int wide_length = static_cast<int>(
        full_name->Length / sizeof(wchar_t));
    const int ansi_length = WideCharToMultiByte(CP_ACP, 0,
        full_name->Buffer, wide_length, nullptr, 0, nullptr, nullptr);
    if (ansi_length <= 0) return false;
    std::string path(static_cast<std::size_t>(ansi_length), '\0');
    if (!WideCharToMultiByte(CP_ACP, 0, full_name->Buffer, wide_length,
            &path[0], ansi_length, nullptr, nullptr))
        return false;
    return vcsml_module_path::IsWithinRoot(path, g_windows_directory);
}

VOID CALLBACK OnDllNotification(
    ULONG reason, const VCSML_LDR_DLL_NOTIFICATION_DATA* notification, PVOID) {
    if (!notification || (reason != 1 && reason != 2)) return;
    HMODULE module = reinterpret_cast<HMODULE>(
        reason == 1 ? notification->Loaded.DllBase : notification->Unloaded.DllBase);
    if (!module) return;
    if (reason == 1) {
        if (g_pending_translation_directory && !g_pending_translation_directory->empty() &&
            !IsWindowsSystemDll(notification->Loaded.FullDllName)) {
            RegisterModulePathContext(module, *g_pending_translation_directory);
            if (!PatchModulePathImports(module))
                InterlockedIncrement(&g_dll_notification_failures);
        }
    } else if (reason == 2) {
        RestoreModuleImportPatches(module);
        UnregisterModulePathContext(module);
    }
}

bool RegisterDllNotifications() {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return false;
    g_ldr_register_dll_notification =
        reinterpret_cast<LdrRegisterDllNotificationFn>(
            GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    g_ldr_unregister_dll_notification =
        reinterpret_cast<LdrUnregisterDllNotificationFn>(
            GetProcAddress(ntdll, "LdrUnregisterDllNotification"));
    if (!g_ldr_register_dll_notification || !g_ldr_unregister_dll_notification)
        return false;
    const LONG status = g_ldr_register_dll_notification(
        0, &OnDllNotification, nullptr, &g_dll_notification_cookie);
    return status >= 0 && g_dll_notification_cookie != nullptr;
}

void UnregisterDllNotifications() {
    if (g_dll_notification_cookie && g_ldr_unregister_dll_notification)
        g_ldr_unregister_dll_notification(g_dll_notification_cookie);
    g_dll_notification_cookie = nullptr;
    g_ldr_register_dll_notification = nullptr;
    g_ldr_unregister_dll_notification = nullptr;
}

bool GetCallerModule(
    const void* return_address, HMODULE& caller_module,
    std::string& translation_directory) {
    caller_module = nullptr;
    translation_directory.clear();
    if (!return_address ||
        !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(return_address), &caller_module))
        return false;

    if (FindModulePathContext(caller_module, translation_directory))
        return true;

    char module_path[32768] = {};
    const DWORD length = GetModuleFileNameExA(
        GetCurrentProcess(), caller_module, module_path,
        static_cast<DWORD>(sizeof(module_path)));
    if (!length || length >= sizeof(module_path) ||
        !vcsml_module_path::IsWithinRoot(module_path, g_game_root))
        return false;

    translation_directory = vcsml_module_path::TranslationDirectory(
        module_path, !IsCleoModulePath(module_path));
    if (translation_directory.empty()) return false;
    RegisterModulePathContext(caller_module, translation_directory);
    return true;
}

bool DynamicSymbolMatches(const std::string& imported, const char* requested) {
    if (!requested) return false;
    if (imported == requested) return true;
    const char* name = imported.c_str();
    if (name[0] == '_') ++name;
    const std::size_t length = std::strlen(requested);
    return std::strncmp(name, requested, length) == 0 && name[length] == '@';
}

bool RecordDynamicImport(HMODULE module, const char* symbol, ULONG_PTR original) {
    if (!module || !symbol || !original) return false;
    AcquireSRWLockExclusive(&g_dynamic_imports_lock);
    for (auto it = g_dynamic_imports.rbegin(); it != g_dynamic_imports.rend(); ++it) {
        if (it->module == module && it->symbol == symbol) {
            it->original = original;
            ReleaseSRWLockExclusive(&g_dynamic_imports_lock);
            return true;
        }
    }
    bool stored = false;
    try {
        g_dynamic_imports.push_back({module, symbol, original});
        stored = true;
    } catch (...) {
        // Never return a path wrapper unless its original function is retained.
    }
    ReleaseSRWLockExclusive(&g_dynamic_imports_lock);
    return stored;
}

void RemoveDynamicImportsForModule(HMODULE module) {
    if (!module) return;
    AcquireSRWLockExclusive(&g_dynamic_imports_lock);
    g_dynamic_imports.erase(
        std::remove_if(g_dynamic_imports.begin(), g_dynamic_imports.end(),
            [module](const DynamicImport& item) { return item.module == module; }),
        g_dynamic_imports.end());
    ReleaseSRWLockExclusive(&g_dynamic_imports_lock);
}

ULONG_PTR FindOriginalImport(HMODULE module, const char* symbol) {
    if (!module || !symbol) return 0;
    ULONG_PTR original = 0;
    AcquireSRWLockShared(&g_dynamic_imports_lock);
    for (auto it = g_dynamic_imports.rbegin(); it != g_dynamic_imports.rend(); ++it) {
        if (it->module == module && DynamicSymbolMatches(it->symbol, symbol)) {
            original = it->original;
            break;
        }
    }
    ReleaseSRWLockShared(&g_dynamic_imports_lock);
    if (original) return original;

    const std::size_t symbol_length = std::strlen(symbol);
    AcquireSRWLockShared(&g_import_patches_lock);
    for (auto it = g_import_patches.rbegin(); it != g_import_patches.rend(); ++it) {
        if (it->module != module || !it->symbol) continue;
        const char* imported_symbol = it->symbol;
        if (std::strcmp(imported_symbol, symbol) == 0) {
            original = it->original;
            break;
        }
        if (imported_symbol[0] == '_') ++imported_symbol;
        if (std::strncmp(imported_symbol, symbol, symbol_length) == 0 &&
            imported_symbol[symbol_length] == '@') {
            original = it->original;
            break;
        }
    }
    ReleaseSRWLockShared(&g_import_patches_lock);
    return original;
}

void RestoreModuleImportPatches(HMODULE module) {
    if (!module) return;
    AcquireSRWLockExclusive(&g_import_patches_lock);
    vcsml_iat::RestoreModule(module, g_import_patches);
    ReleaseSRWLockExclusive(&g_import_patches_lock);
    RemoveDynamicImportsForModule(module);
}

void RestoreAllImportPatches() {
    AcquireSRWLockExclusive(&g_import_patches_lock);
    vcsml_iat::Restore(g_import_patches);
    ReleaseSRWLockExclusive(&g_import_patches_lock);
    AcquireSRWLockExclusive(&g_dynamic_imports_lock);
    g_dynamic_imports.clear();
    ReleaseSRWLockExclusive(&g_dynamic_imports_lock);
}

bool GetGameRelativePathA(const char* requested, std::string& relative) {
    relative.clear();
    if (!requested || !requested[0]) return false;
    const std::string normalized =
        vcsml_module_path::NormalizeSeparators(requested);
    if (!vcsml_module_path::IsAbsolute(normalized)) {
        relative = normalized;
        return true;
    }

    std::string full_path;
    std::string root;
    if (!vcsml_module_path::FullPathA(normalized, full_path) ||
        !vcsml_module_path::FullPathA(g_game_root, root) ||
        !vcsml_module_path::IsWithinRoot(full_path, root))
        return false;

    while (!root.empty() && root.back() == '\\') root.pop_back();
    if (full_path.size() <= root.size() ||
        full_path[root.size()] != '\\')
        return false;
    relative = full_path.substr(root.size() + 1);
    return !relative.empty();
}

bool WorkerCurrentDirectoryRelativeA(
    const std::string& translation_directory, std::string& relative) {
    relative.clear();
    if (!vcsml_module_path::CurrentDirectoryRelativeA(g_game_root, relative))
        return false;

    std::string translation_full, root_full;
    if (!vcsml_module_path::FullPathA(translation_directory, translation_full) ||
        !vcsml_module_path::FullPathA(g_game_root, root_full))
        return false;
    while (translation_full.size() > 3 && translation_full.back() == '\\')
        translation_full.pop_back();
    while (root_full.size() > 3 && root_full.back() == '\\')
        root_full.pop_back();
    if (_stricmp(translation_full.c_str(), root_full.c_str()) == 0)
        return true;

    std::string translation_relative;
    if (!GetGameRelativePathA(translation_full.c_str(), translation_relative))
        return false;
    if (translation_relative.empty() || relative.empty()) return true;
    if (_stricmp(relative.c_str(), translation_relative.c_str()) == 0) {
        relative.clear();
        return true;
    }
    const std::string prefix = translation_relative + "\\";
    if (relative.size() > prefix.size() &&
        _strnicmp(relative.c_str(), prefix.c_str(), prefix.size()) == 0)
        relative.erase(0, prefix.size());
    return true;
}

bool WorkerCurrentDirectoryRelativeW(
    const std::string& translation_directory, std::wstring& relative) {
    relative.clear();
    if (!vcsml_module_path::CurrentDirectoryRelativeW(g_game_root, relative))
        return false;

    std::string translation_full, root_full;
    if (!vcsml_module_path::FullPathA(translation_directory, translation_full) ||
        !vcsml_module_path::FullPathA(g_game_root, root_full))
        return false;
    while (translation_full.size() > 3 && translation_full.back() == '\\')
        translation_full.pop_back();
    while (root_full.size() > 3 && root_full.back() == '\\')
        root_full.pop_back();
    if (_stricmp(translation_full.c_str(), root_full.c_str()) == 0)
        return true;

    std::string translation_relative_ansi;
    if (!GetGameRelativePathA(translation_full.c_str(),
            translation_relative_ansi))
        return false;
    std::wstring translation_relative;
    if (!vcsml_module_path::ToWide(
            translation_relative_ansi, translation_relative))
        return false;
    if (translation_relative.empty() || relative.empty()) return true;
    if (_wcsicmp(relative.c_str(), translation_relative.c_str()) == 0) {
        relative.clear();
        return true;
    }
    const std::wstring prefix = translation_relative + L"\\";
    if (relative.size() > prefix.size() &&
        _wcsnicmp(relative.c_str(), prefix.c_str(), prefix.size()) == 0)
        relative.erase(0, prefix.size());
    return true;
}

bool BuildWorkerGameRelativePathA(
    const std::string& translation_directory,
    const char* requested, std::string& relative) {
    relative.clear();
    if (!requested || !requested[0]) return false;
    const std::string normalized =
        vcsml_module_path::NormalizeSeparators(requested);
    if (vcsml_module_path::IsAbsolute(normalized))
        return GetGameRelativePathA(requested, relative);
    if (normalized.find(':') != std::string::npos) return false;

    std::string current_relative;
    if (!WorkerCurrentDirectoryRelativeA(
            translation_directory, current_relative))
        return false;
    std::string joined = g_game_root + "\\";
    if (!current_relative.empty())
        joined += current_relative + "\\";
    joined += normalized;
    std::string full_path;
    if (!vcsml_module_path::FullPathA(joined, full_path))
        return false;
    return GetGameRelativePathA(full_path.c_str(), relative);
}

bool BuildWorkerModuleCandidateA(
    const std::string& translation_directory,
    const char* requested, std::string& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    const std::string normalized =
        vcsml_module_path::NormalizeSeparators(requested);
    if (vcsml_module_path::IsAbsolute(normalized)) {
        if (vcsml_module_path::ResolveAlreadyTranslatedPathA(
                translation_directory, requested, candidate))
            return true;
        return vcsml_module_path::BuildAbsoluteCandidateA(
            g_game_root, translation_directory, requested, candidate);
    }

    std::string current_relative;
    if (!WorkerCurrentDirectoryRelativeA(
            translation_directory, current_relative))
        return false;

    std::string joined = translation_directory;
    if (!joined.empty() && joined.back() != '\\') joined.push_back('\\');
    if (!current_relative.empty()) {
        joined += current_relative;
        joined.push_back('\\');
    }
    joined += normalized;

    std::string root;
    std::string full;
    if (!vcsml_module_path::FullPathA(joined, full) ||
        !vcsml_module_path::FullPathA(g_game_root, root) ||
        !vcsml_module_path::IsWithinRoot(full, root))
        return false;
    candidate = std::move(full);
    return true;
}

bool IsAbsoluteWidePath(const std::wstring& path) {
    return (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') ||
        (path.size() >= 3 &&
            ((path[0] >= L'A' && path[0] <= L'Z') ||
             (path[0] >= L'a' && path[0] <= L'z')) &&
            path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) ||
        (!path.empty() && (path[0] == L'\\' || path[0] == L'/'));
}

bool BuildWorkerModuleCandidateW(
    const std::string& translation_directory,
    const wchar_t* requested, std::wstring& candidate) {
    candidate.clear();
    if (!requested || !requested[0]) return false;
    std::wstring normalized(requested);
    std::replace(normalized.begin(), normalized.end(), L'/', L'\\');
    if (IsAbsoluteWidePath(normalized)) {
        if (vcsml_module_path::ResolveAlreadyTranslatedPathW(
                translation_directory, requested, candidate))
            return true;
        return vcsml_module_path::BuildAbsoluteCandidateW(
            g_game_root, translation_directory, requested, candidate);
    }

    std::wstring current_relative;
    if (!WorkerCurrentDirectoryRelativeW(
            translation_directory, current_relative))
        return false;
    std::wstring translation_wide, root_wide, full;
    if (!vcsml_module_path::ToWide(translation_directory, translation_wide) ||
        !vcsml_module_path::ToWide(g_game_root, root_wide))
        return false;
    std::wstring joined = translation_wide;
    if (!joined.empty() && joined.back() != L'\\') joined.push_back(L'\\');
    if (!current_relative.empty()) {
        joined += current_relative;
        joined.push_back(L'\\');
    }
    joined += normalized;
    if (!vcsml_module_path::FullPathW(joined, full) ||
        !vcsml_module_path::IsWithinRoot(full, root_wide))
        return false;
    candidate = std::move(full);
    return true;
}

bool ResolveWorkerGamePathA(
    const std::string& translation_directory,
    const char* requested, std::string& resolved) {
    resolved.clear();
    if (vcsml_module_path::ResolveAlreadyTranslatedPathA(
            translation_directory, requested, resolved))
        return true;
    std::string module_candidate;
    if (BuildWorkerModuleCandidateA(
            translation_directory, requested, module_candidate) &&
        vcsml_module_path::GetPathAttributesA(module_candidate) !=
            INVALID_FILE_ATTRIBUTES) {
        resolved = std::move(module_candidate);
        return true;
    }

    std::string relative;
    if (!BuildWorkerGameRelativePathA(
            translation_directory, requested, relative)) return false;
    char host_path[32768] = {};
    if (!HostResolveGameFilePath(relative.c_str(), host_path,
            static_cast<uint32_t>(sizeof(host_path))))
        return false;
    resolved.assign(host_path);
    return !resolved.empty();
}

bool ResolveWorkerGamePathW(
    const std::string& translation_directory,
    const wchar_t* requested, std::wstring& resolved) {
    resolved.clear();
    if (vcsml_module_path::ResolveAlreadyTranslatedPathW(
            translation_directory, requested, resolved))
        return true;
    std::wstring candidate;
    if (BuildWorkerModuleCandidateW(
            translation_directory, requested, candidate) &&
        vcsml_module_path::GetPathAttributesW(candidate) !=
            INVALID_FILE_ATTRIBUTES) {
        resolved = std::move(candidate);
        return true;
    }

    std::string ansi_requested;
    if (!WideToAnsi(requested, ansi_requested)) return false;
    std::string relative;
    if (!BuildWorkerGameRelativePathA(
            translation_directory, ansi_requested.c_str(), relative)) return false;
    char host_path[32768] = {};
    if (!HostResolveGameFilePath(relative.c_str(), host_path,
            static_cast<uint32_t>(sizeof(host_path))))
        return false;
    return vcsml_module_path::ToWide(host_path, resolved);
}

bool ResolveWorkerLoadLibraryFallbackA(
    const std::string& translation_directory,
    const char* requested, std::string& resolved) {
    if (!requested || !requested[0]) return false;
    const std::string normalized =
        vcsml_module_path::NormalizeSeparators(requested);
    if (vcsml_module_path::IsAbsolute(normalized) &&
        vcsml_module_path::GetPathAttributesA(requested) !=
            INVALID_FILE_ATTRIBUTES)
        return false;
    return ResolveWorkerGamePathA(translation_directory, requested, resolved);
}

bool ResolveWorkerLoadLibraryFallbackW(
    const std::string& translation_directory,
    const wchar_t* requested, std::wstring& resolved) {
    if (!requested || !requested[0]) return false;
    const std::wstring value(requested);
    const bool absolute =
        (value.size() >= 2 && value[0] == L'\\' && value[1] == L'\\') ||
        (value.size() >= 3 && value[1] == L':' &&
            (value[2] == L'\\' || value[2] == L'/')) ||
        value[0] == L'\\' || value[0] == L'/';
    if (absolute && vcsml_module_path::GetPathAttributesW(value) !=
            INVALID_FILE_ATTRIBUTES)
        return false;
    return ResolveWorkerGamePathW(
        translation_directory, requested, resolved);
}

bool ResolveWorkerCreatePathA(
    const std::string& translation_directory,
    const char* requested, DWORD disposition, std::string& resolved) {
    resolved.clear();
    if (!requested || !requested[0]) return false;
    if (disposition == OPEN_EXISTING || disposition == TRUNCATE_EXISTING)
        return ResolveWorkerGamePathA(translation_directory, requested, resolved);

    if (!BuildWorkerModuleCandidateA(
            translation_directory, requested, resolved))
        return false;
    const std::string normalized =
        vcsml_module_path::NormalizeSeparators(requested);
    if (vcsml_module_path::IsAbsolute(normalized)) {
        if (vcsml_module_path::GetPathAttributesA(resolved) != INVALID_FILE_ATTRIBUTES)
            return true;
        if (vcsml_module_path::GetPathAttributesA(requested) != INVALID_FILE_ATTRIBUTES)
            return false;
    }
    if (disposition == CREATE_NEW || disposition == CREATE_ALWAYS ||
        disposition == OPEN_ALWAYS)
        return true;
    return vcsml_module_path::GetPathAttributesA(resolved) !=
        INVALID_FILE_ATTRIBUTES;
}

bool ResolveWorkerCreatePathW(
    const std::string& translation_directory,
    const wchar_t* requested, DWORD disposition, std::wstring& resolved) {
    resolved.clear();
    if (!requested || !requested[0]) return false;
    if (disposition == OPEN_EXISTING || disposition == TRUNCATE_EXISTING)
        return ResolveWorkerGamePathW(translation_directory, requested, resolved);

    if (!BuildWorkerModuleCandidateW(
            translation_directory, requested, resolved))
        return false;
    if (IsAbsoluteWidePath(std::wstring(requested))) {
        if (vcsml_module_path::GetPathAttributesW(resolved) != INVALID_FILE_ATTRIBUTES)
            return true;
        if (vcsml_module_path::GetPathAttributesW(std::wstring(requested)) !=
            INVALID_FILE_ATTRIBUTES)
            return false;
    }
    if (disposition == CREATE_NEW || disposition == CREATE_ALWAYS ||
        disposition == OPEN_ALWAYS)
        return true;
    return vcsml_module_path::GetPathAttributesW(resolved) !=
        INVALID_FILE_ATTRIBUTES;
}

__declspec(noinline) DWORD WINAPI RedirectGetFileAttributesA(LPCSTR path) {
    if (!g_original_get_file_attributes_a) return INVALID_FILE_ATTRIBUTES;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_get_file_attributes_a(extended.c_str());
    }
    return g_original_get_file_attributes_a(path);
}

__declspec(noinline) DWORD WINAPI RedirectGetFileAttributesW(LPCWSTR path) {
    if (!g_original_get_file_attributes_w) return INVALID_FILE_ATTRIBUTES;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_get_file_attributes_w(extended.c_str());
    }
    return g_original_get_file_attributes_w(path);
}

__declspec(noinline) BOOL WINAPI RedirectGetFileAttributesExA(
    LPCSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID information) {
    if (!g_original_get_file_attributes_ex_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_get_file_attributes_ex_a(
            extended.c_str(), level, information);
    }
    return g_original_get_file_attributes_ex_a(path, level, information);
}

__declspec(noinline) BOOL WINAPI RedirectGetFileAttributesExW(
    LPCWSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID information) {
    if (!g_original_get_file_attributes_ex_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_get_file_attributes_ex_w(
            extended.c_str(), level, information);
    }
    return g_original_get_file_attributes_ex_w(path, level, information);
}

__declspec(noinline) HANDLE WINAPI RedirectCreateFileA(
    LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
    DWORD disposition, DWORD flags, HANDLE template_file) {
    if (!g_original_create_file_a) return INVALID_HANDLE_VALUE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerCreatePathA(
            translation_directory, path, disposition, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_create_file_a(extended.c_str(), access, share,
            security, disposition, flags, template_file);
    }
    return g_original_create_file_a(
        path, access, share, security, disposition, flags, template_file);
}

__declspec(noinline) HANDLE WINAPI RedirectCreateFileW(
    LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
    DWORD disposition, DWORD flags, HANDLE template_file) {
    if (!g_original_create_file_w) return INVALID_HANDLE_VALUE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerCreatePathW(
            translation_directory, path, disposition, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_create_file_w(extended.c_str(), access, share,
            security, disposition, flags, template_file);
    }
    return g_original_create_file_w(
        path, access, share, security, disposition, flags, template_file);
}

__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryA(
    LPCSTR path, LPSECURITY_ATTRIBUTES security) {
    if (!g_original_create_directory_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, candidate;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        BuildWorkerModuleCandidateA(translation_directory, path, candidate)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(candidate);
        return g_original_create_directory_a(extended.c_str(), security);
    }
    return g_original_create_directory_a(path, security);
}

__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryW(
    LPCWSTR path, LPSECURITY_ATTRIBUTES security) {
    if (!g_original_create_directory_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring candidate;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        BuildWorkerModuleCandidateW(translation_directory, path, candidate)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(candidate);
        return g_original_create_directory_w(extended.c_str(), security);
    }
    return g_original_create_directory_w(path, security);
}

__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryExA(
    LPCSTR template_path, LPCSTR new_path, LPSECURITY_ATTRIBUTES security) {
    if (!g_original_create_directory_ex_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved_template, resolved_new;
    LPCSTR actual_template = template_path;
    LPCSTR actual_new = new_path;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathA(
                translation_directory, template_path, resolved_template))
            actual_template = resolved_template.c_str();
        if (BuildWorkerModuleCandidateA(translation_directory, new_path, resolved_new))
            actual_new = resolved_new.c_str();
    }
    const std::string extended_template = actual_template
        ? vcsml_module_path::ExtendedLengthPathA(actual_template) : std::string();
    const std::string extended_new = actual_new
        ? vcsml_module_path::ExtendedLengthPathA(actual_new) : std::string();
    return g_original_create_directory_ex_a(
        actual_template ? extended_template.c_str() : nullptr,
        actual_new ? extended_new.c_str() : nullptr, security);
}

__declspec(noinline) BOOL WINAPI RedirectCreateDirectoryExW(
    LPCWSTR template_path, LPCWSTR new_path, LPSECURITY_ATTRIBUTES security) {
    if (!g_original_create_directory_ex_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved_template, resolved_new;
    LPCWSTR actual_template = template_path;
    LPCWSTR actual_new = new_path;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathW(
                translation_directory, template_path, resolved_template))
            actual_template = resolved_template.c_str();
        if (BuildWorkerModuleCandidateW(translation_directory, new_path, resolved_new))
            actual_new = resolved_new.c_str();
    }
    const std::wstring extended_template = actual_template
        ? vcsml_module_path::ExtendedLengthPathW(actual_template) : std::wstring();
    const std::wstring extended_new = actual_new
        ? vcsml_module_path::ExtendedLengthPathW(actual_new) : std::wstring();
    return g_original_create_directory_ex_w(
        actual_template ? extended_template.c_str() : nullptr,
        actual_new ? extended_new.c_str() : nullptr, security);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileA(
    LPCSTR path, LPWIN32_FIND_DATAA find_data) {
    if (!g_original_find_first_file_a) return INVALID_HANDLE_VALUE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, candidate;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        BuildWorkerModuleCandidateA(translation_directory, path, candidate)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(candidate);
        HANDLE redirected = g_original_find_first_file_a(extended.c_str(), find_data);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return g_original_find_first_file_a(path, find_data);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileW(
    LPCWSTR path, LPWIN32_FIND_DATAW find_data) {
    if (!g_original_find_first_file_w) return INVALID_HANDLE_VALUE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring candidate;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        BuildWorkerModuleCandidateW(translation_directory, path, candidate)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(candidate);
        HANDLE redirected = g_original_find_first_file_w(extended.c_str(), find_data);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return g_original_find_first_file_w(path, find_data);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileExA(
    LPCSTR path, FINDEX_INFO_LEVELS info_level, LPVOID find_data,
    FINDEX_SEARCH_OPS search_op, LPVOID search_filter, DWORD flags) {
    if (!g_original_find_first_file_ex_a) return INVALID_HANDLE_VALUE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::string candidate;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        BuildWorkerModuleCandidateA(translation_directory, path, candidate)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(candidate);
        HANDLE redirected = g_original_find_first_file_ex_a(
            extended.c_str(), info_level, find_data, search_op, search_filter, flags);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return g_original_find_first_file_ex_a(
        path, info_level, find_data, search_op, search_filter, flags);
}

__declspec(noinline) HANDLE WINAPI RedirectFindFirstFileExW(
    LPCWSTR path, FINDEX_INFO_LEVELS info_level, LPVOID find_data,
    FINDEX_SEARCH_OPS search_op, LPVOID search_filter, DWORD flags) {
    if (!g_original_find_first_file_ex_w) return INVALID_HANDLE_VALUE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring candidate;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        BuildWorkerModuleCandidateW(translation_directory, path, candidate)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(candidate);
        HANDLE redirected = g_original_find_first_file_ex_w(
            extended.c_str(), info_level, find_data, search_op, search_filter, flags);
        if (redirected != INVALID_HANDLE_VALUE) return redirected;
    }
    return g_original_find_first_file_ex_w(
        path, info_level, find_data, search_op, search_filter, flags);
}

__declspec(noinline) BOOL WINAPI RedirectDeleteFileA(LPCSTR path) {
    if (!g_original_delete_file_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_delete_file_a(extended.c_str());
    }
    return g_original_delete_file_a(path);
}

__declspec(noinline) BOOL WINAPI RedirectDeleteFileW(LPCWSTR path) {
    if (!g_original_delete_file_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_delete_file_w(extended.c_str());
    }
    return g_original_delete_file_w(path);
}

__declspec(noinline) BOOL WINAPI RedirectCopyFileA(
    LPCSTR existing, LPCSTR target, BOOL fail_if_exists) {
    if (!g_original_copy_file_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, source, destination;
    LPCSTR actual_source = existing;
    LPCSTR actual_destination = target;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathA(translation_directory, existing, source))
            actual_source = source.c_str();
        if (BuildWorkerModuleCandidateA(translation_directory, target, destination))
            actual_destination = destination.c_str();
    }
    const std::string extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathA(actual_source) : std::string();
    const std::string extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathA(actual_destination) : std::string();
    return g_original_copy_file_a(
        actual_source ? extended_source.c_str() : nullptr,
        actual_destination ? extended_destination.c_str() : nullptr,
        fail_if_exists);
}

__declspec(noinline) BOOL WINAPI RedirectCopyFileW(
    LPCWSTR existing, LPCWSTR target, BOOL fail_if_exists) {
    if (!g_original_copy_file_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring source, destination;
    LPCWSTR actual_source = existing;
    LPCWSTR actual_destination = target;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathW(translation_directory, existing, source))
            actual_source = source.c_str();
        if (BuildWorkerModuleCandidateW(translation_directory, target, destination))
            actual_destination = destination.c_str();
    }
    const std::wstring extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathW(actual_source) : std::wstring();
    const std::wstring extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathW(actual_destination) : std::wstring();
    return g_original_copy_file_w(
        actual_source ? extended_source.c_str() : nullptr,
        actual_destination ? extended_destination.c_str() : nullptr,
        fail_if_exists);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileA(
    LPCSTR existing, LPCSTR target) {
    if (!g_original_move_file_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, source, destination;
    LPCSTR actual_source = existing;
    LPCSTR actual_destination = target;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathA(translation_directory, existing, source))
            actual_source = source.c_str();
        if (BuildWorkerModuleCandidateA(translation_directory, target, destination))
            actual_destination = destination.c_str();
    }
    const std::string extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathA(actual_source) : std::string();
    const std::string extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathA(actual_destination) : std::string();
    return g_original_move_file_a(
        actual_source ? extended_source.c_str() : nullptr,
        actual_destination ? extended_destination.c_str() : nullptr);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileW(
    LPCWSTR existing, LPCWSTR target) {
    if (!g_original_move_file_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring source, destination;
    LPCWSTR actual_source = existing;
    LPCWSTR actual_destination = target;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathW(translation_directory, existing, source))
            actual_source = source.c_str();
        if (BuildWorkerModuleCandidateW(translation_directory, target, destination))
            actual_destination = destination.c_str();
    }
    const std::wstring extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathW(actual_source) : std::wstring();
    const std::wstring extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathW(actual_destination) : std::wstring();
    return g_original_move_file_w(
        actual_source ? extended_source.c_str() : nullptr,
        actual_destination ? extended_destination.c_str() : nullptr);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileExA(
    LPCSTR existing, LPCSTR target, DWORD flags) {
    if (!g_original_move_file_ex_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, source, destination;
    LPCSTR actual_source = existing;
    LPCSTR actual_destination = target;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathA(translation_directory, existing, source))
            actual_source = source.c_str();
        if (BuildWorkerModuleCandidateA(translation_directory, target, destination))
            actual_destination = destination.c_str();
    }
    const std::string extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathA(actual_source) : std::string();
    const std::string extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathA(actual_destination) : std::string();
    return g_original_move_file_ex_a(
        actual_source ? extended_source.c_str() : nullptr,
        actual_destination ? extended_destination.c_str() : nullptr, flags);
}

__declspec(noinline) BOOL WINAPI RedirectMoveFileExW(
    LPCWSTR existing, LPCWSTR target, DWORD flags) {
    if (!g_original_move_file_ex_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring source, destination;
    LPCWSTR actual_source = existing;
    LPCWSTR actual_destination = target;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory)) {
        if (ResolveWorkerGamePathW(translation_directory, existing, source))
            actual_source = source.c_str();
        if (BuildWorkerModuleCandidateW(translation_directory, target, destination))
            actual_destination = destination.c_str();
    }
    const std::wstring extended_source = actual_source
        ? vcsml_module_path::ExtendedLengthPathW(actual_source) : std::wstring();
    const std::wstring extended_destination = actual_destination
        ? vcsml_module_path::ExtendedLengthPathW(actual_destination) : std::wstring();
    return g_original_move_file_ex_w(
        actual_source ? extended_source.c_str() : nullptr,
        actual_destination ? extended_destination.c_str() : nullptr, flags);
}

__declspec(noinline) BOOL WINAPI RedirectFindNextFileA(HANDLE search, LPWIN32_FIND_DATAA data) {
    return g_original_find_next_file_a
        ? g_original_find_next_file_a(search, data) : FALSE;
}

__declspec(noinline) BOOL WINAPI RedirectFindNextFileW(HANDLE search, LPWIN32_FIND_DATAW data) {
    return g_original_find_next_file_w
        ? g_original_find_next_file_w(search, data) : FALSE;
}

__declspec(noinline) BOOL WINAPI RedirectFindClose(HANDLE search) {
    return g_original_find_close ? g_original_find_close(search) : FALSE;
}

__declspec(noinline) DWORD WINAPI RedirectGetModuleFileNameA(
    HMODULE module, LPSTR filename, DWORD size) {
    if (!g_original_get_module_file_name_a) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!module && GetCallerModule(
            _ReturnAddress(), caller_module, translation_directory)) {
        char caller_path[32768] = {};
        const DWORD length = GetModuleFileNameExA(
            GetCurrentProcess(), caller_module, caller_path,
            static_cast<DWORD>(sizeof(caller_path)));
        if (length && length < sizeof(caller_path)) {
            const char* leaf = std::strrchr(caller_path, '\\');
            if (!leaf) leaf = std::strrchr(caller_path, '/');
            leaf = leaf ? leaf + 1 : caller_path;
            if (_stricmp(leaf, "shell.asi") == 0 ||
                _stricmp(leaf, "render.asi") == 0)
                module = caller_module;
        }
    }
    return g_original_get_module_file_name_a(module, filename, size);
}

__declspec(noinline) DWORD WINAPI RedirectGetModuleFileNameW(
    HMODULE module, LPWSTR filename, DWORD size) {
    if (!g_original_get_module_file_name_w) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!module && GetCallerModule(
            _ReturnAddress(), caller_module, translation_directory)) {
        char caller_path[32768] = {};
        const DWORD length = GetModuleFileNameExA(
            GetCurrentProcess(), caller_module, caller_path,
            static_cast<DWORD>(sizeof(caller_path)));
        if (length && length < sizeof(caller_path)) {
            const char* leaf = std::strrchr(caller_path, '\\');
            if (!leaf) leaf = std::strrchr(caller_path, '/');
            leaf = leaf ? leaf + 1 : caller_path;
            if (_stricmp(leaf, "shell.asi") == 0 ||
                _stricmp(leaf, "render.asi") == 0)
                module = caller_module;
        }
    }
    return g_original_get_module_file_name_w(module, filename, size);
}

__declspec(noinline) BOOL WINAPI RedirectSetCurrentDirectoryA(LPCSTR path) {
    if (!g_original_set_current_directory_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        const std::string extended = vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_set_current_directory_a(extended.c_str());
    }
    return g_original_set_current_directory_a(path);
}

__declspec(noinline) BOOL WINAPI RedirectSetCurrentDirectoryW(LPCWSTR path) {
    if (!g_original_set_current_directory_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        const std::wstring extended = vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_set_current_directory_w(extended.c_str());
    }
    return g_original_set_current_directory_w(path);
}

__declspec(noinline) UINT WINAPI RedirectGetPrivateProfileIntA(
    LPCSTR app, LPCSTR key, INT default_value, LPCSTR file_path) {
    if (!g_original_get_private_profile_int_a) return static_cast<UINT>(default_value);
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_get_private_profile_int_a(
            app, key, default_value, extended.c_str());
    }
    return g_original_get_private_profile_int_a(app, key, default_value, file_path);
}

__declspec(noinline) UINT WINAPI RedirectGetPrivateProfileIntW(
    LPCWSTR app, LPCWSTR key, INT default_value, LPCWSTR file_path) {
    if (!g_original_get_private_profile_int_w) return static_cast<UINT>(default_value);
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_get_private_profile_int_w(
            app, key, default_value, extended.c_str());
    }
    return g_original_get_private_profile_int_w(app, key, default_value, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionA(
    LPCSTR app, LPSTR returned, DWORD size, LPCSTR file_path) {
    if (!g_original_get_private_profile_section_a) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_get_private_profile_section_a(
            app, returned, size, extended.c_str());
    }
    return g_original_get_private_profile_section_a(app, returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionW(
    LPCWSTR app, LPWSTR returned, DWORD size, LPCWSTR file_path) {
    if (!g_original_get_private_profile_section_w) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_get_private_profile_section_w(
            app, returned, size, extended.c_str());
    }
    return g_original_get_private_profile_section_w(app, returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionNamesA(
    LPSTR returned, DWORD size, LPCSTR file_path) {
    if (!g_original_get_private_profile_section_names_a) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_get_private_profile_section_names_a(
            returned, size, extended.c_str());
    }
    return g_original_get_private_profile_section_names_a(returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileSectionNamesW(
    LPWSTR returned, DWORD size, LPCWSTR file_path) {
    if (!g_original_get_private_profile_section_names_w) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_get_private_profile_section_names_w(
            returned, size, extended.c_str());
    }
    return g_original_get_private_profile_section_names_w(returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileStringA(
    LPCSTR app, LPCSTR key, LPCSTR default_value, LPSTR returned,
    DWORD size, LPCSTR file_path) {
    if (!g_original_get_private_profile_string_a) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_get_private_profile_string_a(
            app, key, default_value, returned, size, extended.c_str());
    }
    return g_original_get_private_profile_string_a(
        app, key, default_value, returned, size, file_path);
}

__declspec(noinline) DWORD WINAPI RedirectGetPrivateProfileStringW(
    LPCWSTR app, LPCWSTR key, LPCWSTR default_value, LPWSTR returned,
    DWORD size, LPCWSTR file_path) {
    if (!g_original_get_private_profile_string_w) return 0;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_get_private_profile_string_w(
            app, key, default_value, returned, size, extended.c_str());
    }
    return g_original_get_private_profile_string_w(
        app, key, default_value, returned, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectGetPrivateProfileStructA(
    LPCSTR app, LPCSTR key, LPVOID buffer, UINT size, LPCSTR file_path) {
    if (!g_original_get_private_profile_struct_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_get_private_profile_struct_a(
            app, key, buffer, size, extended.c_str());
    }
    return g_original_get_private_profile_struct_a(app, key, buffer, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectGetPrivateProfileStructW(
    LPCWSTR app, LPCWSTR key, LPVOID buffer, UINT size, LPCWSTR file_path) {
    if (!g_original_get_private_profile_struct_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_get_private_profile_struct_w(
            app, key, buffer, size, extended.c_str());
    }
    return g_original_get_private_profile_struct_w(app, key, buffer, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileSectionA(
    LPCSTR app, LPCSTR value, LPCSTR file_path) {
    if (!g_original_write_private_profile_section_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_write_private_profile_section_a(
            app, value, extended.c_str());
    }
    return g_original_write_private_profile_section_a(app, value, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileSectionW(
    LPCWSTR app, LPCWSTR value, LPCWSTR file_path) {
    if (!g_original_write_private_profile_section_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_write_private_profile_section_w(
            app, value, extended.c_str());
    }
    return g_original_write_private_profile_section_w(app, value, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStringA(
    LPCSTR app, LPCSTR key, LPCSTR value, LPCSTR file_path) {
    if (!g_original_write_private_profile_string_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_write_private_profile_string_a(
            app, key, value, extended.c_str());
    }
    return g_original_write_private_profile_string_a(app, key, value, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStringW(
    LPCWSTR app, LPCWSTR key, LPCWSTR value, LPCWSTR file_path) {
    if (!g_original_write_private_profile_string_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_write_private_profile_string_w(
            app, key, value, extended.c_str());
    }
    return g_original_write_private_profile_string_w(app, key, value, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStructA(
    LPCSTR app, LPCSTR key, LPVOID buffer, UINT size, LPCSTR file_path) {
    if (!g_original_write_private_profile_struct_a) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathA(translation_directory, file_path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        return g_original_write_private_profile_struct_a(
            app, key, buffer, size, extended.c_str());
    }
    return g_original_write_private_profile_struct_a(app, key, buffer, size, file_path);
}

__declspec(noinline) BOOL WINAPI RedirectWritePrivateProfileStructW(
    LPCWSTR app, LPCWSTR key, LPVOID buffer, UINT size, LPCWSTR file_path) {
    if (!g_original_write_private_profile_struct_w) return FALSE;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    if (GetCallerModule(_ReturnAddress(), caller_module, translation_directory) &&
        ResolveWorkerGamePathW(translation_directory, file_path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        return g_original_write_private_profile_struct_w(
            app, key, buffer, size, extended.c_str());
    }
    return g_original_write_private_profile_struct_w(app, key, buffer, size, file_path);
}

__declspec(noinline) int __cdecl RedirectAccess(LPCSTR path, int mode) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return -1;
    using Function = int (__cdecl *)(LPCSTR, int);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_access"));
    if (!original) return -1;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, mode);
}

__declspec(noinline) int __cdecl RedirectWaccess(LPCWSTR path, int mode) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return -1;
    using Function = int (__cdecl *)(LPCWSTR, int);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_waccess"));
    if (!original) return -1;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, mode);
}

__declspec(noinline) FILE* __cdecl RedirectFopen(
    LPCSTR path, LPCSTR mode) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return nullptr;
    using Function = FILE* (__cdecl *)(LPCSTR, LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "fopen"));
    if (!original) return nullptr;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        return original(path, mode);
    }
    return original(path, mode);
}

__declspec(noinline) FILE* __cdecl RedirectFreopen(
    LPCSTR path, LPCSTR mode, FILE* stream) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return nullptr;
    using Function = FILE* (__cdecl *)(LPCSTR, LPCSTR, FILE*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "freopen"));
    if (!original) return nullptr;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, mode, stream);
}

__declspec(noinline) int __cdecl RedirectFopenS(
    FILE** stream, LPCSTR path, LPCSTR mode) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(FILE**, LPCSTR, LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "fopen_s"));
    if (!original) return EINVAL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode);
}

__declspec(noinline) int __cdecl RedirectFreopenS(
    FILE** stream, LPCSTR path, LPCSTR mode, FILE* old_stream) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(FILE**, LPCSTR, LPCSTR, FILE*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "freopen_s"));
    if (!original) return EINVAL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode, old_stream);
}

__declspec(noinline) int __cdecl RedirectRename(
    LPCSTR old_path, LPCSTR new_path) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(LPCSTR, LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "rename"));
    if (!original) return EINVAL;
    std::string resolved_old, resolved_new;
    if (ResolveWorkerGamePathA(translation_directory, old_path, resolved_old)) {
        resolved_old = vcsml_module_path::ExtendedLengthPathA(resolved_old);
        old_path = resolved_old.c_str();
    }
    if (BuildWorkerModuleCandidateA(
            translation_directory, new_path, resolved_new)) {
        resolved_new = vcsml_module_path::ExtendedLengthPathA(resolved_new);
        new_path = resolved_new.c_str();
    }
    return original(old_path, new_path);
}

__declspec(noinline) int __cdecl RedirectRemove(LPCSTR path) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(LPCSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "remove"));
    if (!original) return EINVAL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path);
}

__declspec(noinline) FILE* __cdecl RedirectWfopen(
    LPCWSTR path, LPCWSTR mode) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return nullptr;
    using Function = FILE* (__cdecl *)(LPCWSTR, LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_wfopen"));
    if (!original) return nullptr;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, mode);
}

__declspec(noinline) FILE* __cdecl RedirectWfreopen(
    LPCWSTR path, LPCWSTR mode, FILE* stream) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return nullptr;
    using Function = FILE* (__cdecl *)(LPCWSTR, LPCWSTR, FILE*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_wfreopen"));
    if (!original) return nullptr;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, mode, stream);
}

__declspec(noinline) int __cdecl RedirectWfopenS(
    FILE** stream, LPCWSTR path, LPCWSTR mode) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(FILE**, LPCWSTR, LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_wfopen_s"));
    if (!original) return EINVAL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode);
}

__declspec(noinline) int __cdecl RedirectWfreopenS(
    FILE** stream, LPCWSTR path, LPCWSTR mode, FILE* old_stream) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(FILE**, LPCWSTR, LPCWSTR, FILE*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_wfreopen_s"));
    if (!original) return EINVAL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(stream, path, mode, old_stream);
}

__declspec(noinline) int __cdecl RedirectWrename(
    LPCWSTR old_path, LPCWSTR new_path) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(LPCWSTR, LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_wrename"));
    if (!original) return EINVAL;
    std::wstring resolved_old, resolved_new;
    if (ResolveWorkerGamePathW(translation_directory, old_path, resolved_old)) {
        resolved_old = vcsml_module_path::ExtendedLengthPathW(resolved_old);
        old_path = resolved_old.c_str();
    }
    if (BuildWorkerModuleCandidateW(
            translation_directory, new_path, resolved_new)) {
        resolved_new = vcsml_module_path::ExtendedLengthPathW(resolved_new);
        new_path = resolved_new.c_str();
    }
    return original(old_path, new_path);
}

__declspec(noinline) int __cdecl RedirectWremove(LPCWSTR path) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return EINVAL;
    using Function = int (__cdecl *)(LPCWSTR);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "_wremove"));
    if (!original) return EINVAL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path);
}


DWORD GetWorkerCrtOpenDisposition(int flags) {
    if (flags & _O_CREAT) {
        if (flags & _O_EXCL) return CREATE_NEW;
        return (flags & _O_TRUNC) ? CREATE_ALWAYS : OPEN_ALWAYS;
    }
    return (flags & _O_TRUNC) ? TRUNCATE_EXISTING : OPEN_EXISTING;
}

__declspec(noinline) int __cdecl RedirectOpen(LPCSTR path, int flags, ...) {
    HMODULE caller_module = nullptr; std::string directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, directory)) return -1;
    using Fn = int (__cdecl *)(LPCSTR, int, ...);
    Fn original = reinterpret_cast<Fn>(FindOriginalImport(caller_module, "_open"));
    if (!original) return -1;
    std::string resolved;
    const bool create = (flags & _O_CREAT) != 0;
    const bool map = (flags & (_O_CREAT | _O_TRUNC)) ?
        ResolveWorkerCreatePathA(directory, path, GetWorkerCrtOpenDisposition(flags), resolved) :
        ResolveWorkerGamePathA(directory, path, resolved);
    if (map) { resolved = vcsml_module_path::ExtendedLengthPathA(resolved); path = resolved.c_str(); }
    if (create) { va_list args; va_start(args, flags); int mode = va_arg(args, int); va_end(args); return original(path, flags, mode); }
    return original(path, flags);
}
__declspec(noinline) int __cdecl RedirectWopen(LPCWSTR path, int flags, ...) {
    HMODULE caller_module = nullptr; std::string directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, directory)) return -1;
    using Fn = int (__cdecl *)(LPCWSTR, int, ...);
    Fn original = reinterpret_cast<Fn>(FindOriginalImport(caller_module, "_wopen"));
    if (!original) return -1;
    std::wstring resolved;
    const bool create = (flags & _O_CREAT) != 0;
    const bool map = (flags & (_O_CREAT | _O_TRUNC)) ?
        ResolveWorkerCreatePathW(directory, path, GetWorkerCrtOpenDisposition(flags), resolved) :
        ResolveWorkerGamePathW(directory, path, resolved);
    if (map) { resolved = vcsml_module_path::ExtendedLengthPathW(resolved); path = resolved.c_str(); }
    if (create) { va_list args; va_start(args, flags); int mode = va_arg(args, int); va_end(args); return original(path, flags, mode); }
    return original(path, flags);
}
__declspec(noinline) int __cdecl RedirectSopen(LPCSTR path, int flags, int share, ...) {
    HMODULE caller_module = nullptr; std::string directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, directory)) return -1;
    using Fn = int (__cdecl *)(LPCSTR, int, int, ...);
    Fn original = reinterpret_cast<Fn>(FindOriginalImport(caller_module, "_sopen"));
    if (!original) return -1;
    std::string resolved; const bool create = (flags & _O_CREAT) != 0;
    const bool map = (flags & (_O_CREAT | _O_TRUNC)) ?
        ResolveWorkerCreatePathA(directory, path, GetWorkerCrtOpenDisposition(flags), resolved) :
        ResolveWorkerGamePathA(directory, path, resolved);
    if (map) { resolved = vcsml_module_path::ExtendedLengthPathA(resolved); path = resolved.c_str(); }
    if (create) { va_list args; va_start(args, share); int mode = va_arg(args, int); va_end(args); return original(path, flags, share, mode); }
    return original(path, flags, share);
}
__declspec(noinline) int __cdecl RedirectWsopen(LPCWSTR path, int flags, int share, ...) {
    HMODULE caller_module = nullptr; std::string directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, directory)) return -1;
    using Fn = int (__cdecl *)(LPCWSTR, int, int, ...);
    Fn original = reinterpret_cast<Fn>(FindOriginalImport(caller_module, "_wsopen"));
    if (!original) return -1;
    std::wstring resolved; const bool create = (flags & _O_CREAT) != 0;
    const bool map = (flags & (_O_CREAT | _O_TRUNC)) ?
        ResolveWorkerCreatePathW(directory, path, GetWorkerCrtOpenDisposition(flags), resolved) :
        ResolveWorkerGamePathW(directory, path, resolved);
    if (map) { resolved = vcsml_module_path::ExtendedLengthPathW(resolved); path = resolved.c_str(); }
    if (create) { va_list args; va_start(args, share); int mode = va_arg(args, int); va_end(args); return original(path, flags, share, mode); }
    return original(path, flags, share);
}

#define VCSML_CRT_STAT_REDIRECT(name, symbol, path_type, string_type, resolve_fn, extend_fn) \
__declspec(noinline) int __cdecl name(path_type path, void* buffer) { \
    HMODULE caller_module = nullptr; std::string directory; \
    if (!GetCallerModule(_ReturnAddress(), caller_module, directory)) return -1; \
    using Fn = int (__cdecl *)(path_type, void*); \
    Fn original = reinterpret_cast<Fn>(FindOriginalImport(caller_module, symbol)); \
    if (!original) return -1; string_type resolved; \
    if (resolve_fn(directory, path, resolved)) { resolved = extend_fn(resolved); path = resolved.c_str(); } \
    return original(path, buffer); \
}
VCSML_CRT_STAT_REDIRECT(RedirectStat, "_stat", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_REDIRECT(RedirectWstat, "_wstat", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_REDIRECT(RedirectStat64, "_stat64", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_REDIRECT(RedirectWstat64, "_wstat64", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_REDIRECT(RedirectStat32, "_stat32", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_REDIRECT(RedirectWstat32, "_wstat32", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_REDIRECT(RedirectStat32I64, "_stat32i64", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_REDIRECT(RedirectWstat32I64, "_wstat32i64", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_REDIRECT(RedirectStat64I32, "_stat64i32", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_REDIRECT(RedirectWstat64I32, "_wstat64i32", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_STAT_REDIRECT(RedirectStati64, "_stati64", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_STAT_REDIRECT(RedirectWstati64, "_wstati64", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
#undef VCSML_CRT_STAT_REDIRECT

#define VCSML_CRT_FIND_REDIRECT(name, symbol, path_type, string_type, candidate_fn, extend_fn) \
__declspec(noinline) intptr_t __cdecl name(path_type path, void* data) { \
    HMODULE caller_module = nullptr; std::string directory; \
    if (!GetCallerModule(_ReturnAddress(), caller_module, directory)) return static_cast<intptr_t>(-1); \
    using Fn = intptr_t (__cdecl *)(path_type, void*); \
    Fn original = reinterpret_cast<Fn>(FindOriginalImport(caller_module, symbol)); \
    if (!original) return static_cast<intptr_t>(-1); string_type candidate; \
    if (candidate_fn(directory, path, candidate)) { \
        candidate = extend_fn(candidate); intptr_t result = original(candidate.c_str(), data); \
        if (result != static_cast<intptr_t>(-1)) return result; \
    } \
    return original(path, data); \
}
VCSML_CRT_FIND_REDIRECT(RedirectFindFirst, "_findfirst", LPCSTR, std::string, BuildWorkerModuleCandidateA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_FIND_REDIRECT(RedirectWfindFirst, "_wfindfirst", LPCWSTR, std::wstring, BuildWorkerModuleCandidateW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_FIND_REDIRECT(RedirectFindFirst64, "_findfirst64", LPCSTR, std::string, BuildWorkerModuleCandidateA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_FIND_REDIRECT(RedirectWfindFirst64, "_wfindfirst64", LPCWSTR, std::wstring, BuildWorkerModuleCandidateW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_FIND_REDIRECT(RedirectFindFirstI64, "_findfirsti64", LPCSTR, std::string, BuildWorkerModuleCandidateA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_FIND_REDIRECT(RedirectWfindFirstI64, "_wfindfirsti64", LPCWSTR, std::wstring, BuildWorkerModuleCandidateW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_FIND_REDIRECT(RedirectFindFirst32, "_findfirst32", LPCSTR, std::string, BuildWorkerModuleCandidateA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_FIND_REDIRECT(RedirectWfindFirst32, "_wfindfirst32", LPCWSTR, std::wstring, BuildWorkerModuleCandidateW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_FIND_REDIRECT(RedirectFindFirst32I64, "_findfirst32i64", LPCSTR, std::string, BuildWorkerModuleCandidateA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_FIND_REDIRECT(RedirectWfindFirst32I64, "_wfindfirst32i64", LPCWSTR, std::wstring, BuildWorkerModuleCandidateW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_FIND_REDIRECT(RedirectFindFirst64I32, "_findfirst64i32", LPCSTR, std::string, BuildWorkerModuleCandidateA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_FIND_REDIRECT(RedirectWfindFirst64I32, "_wfindfirst64i32", LPCWSTR, std::wstring, BuildWorkerModuleCandidateW, vcsml_module_path::ExtendedLengthPathW)
#undef VCSML_CRT_FIND_REDIRECT

#define VCSML_CRT_UNARY_REDIRECT(name, symbol, path_type, string_type, resolve_fn, extend_fn) \
__declspec(noinline) int __cdecl name(path_type path) { \
    HMODULE caller_module = nullptr; std::string directory; \
    if (!GetCallerModule(_ReturnAddress(), caller_module, directory)) return -1; \
    using Fn = int (__cdecl *)(path_type); \
    Fn original = reinterpret_cast<Fn>(FindOriginalImport(caller_module, symbol)); \
    if (!original) return -1; string_type resolved; \
    if (resolve_fn(directory, path, resolved)) { resolved = extend_fn(resolved); path = resolved.c_str(); } \
    return original(path); \
}
VCSML_CRT_UNARY_REDIRECT(RedirectUnlink, "_unlink", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_UNARY_REDIRECT(RedirectWunlink, "_wunlink", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_UNARY_REDIRECT(RedirectMkdir, "_mkdir", LPCSTR, std::string, BuildWorkerModuleCandidateA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_UNARY_REDIRECT(RedirectWmkdir, "_wmkdir", LPCWSTR, std::wstring, BuildWorkerModuleCandidateW, vcsml_module_path::ExtendedLengthPathW)
VCSML_CRT_UNARY_REDIRECT(RedirectRmdir, "_rmdir", LPCSTR, std::string, ResolveWorkerGamePathA, vcsml_module_path::ExtendedLengthPathA)
VCSML_CRT_UNARY_REDIRECT(RedirectWrmdir, "_wrmdir", LPCWSTR, std::wstring, ResolveWorkerGamePathW, vcsml_module_path::ExtendedLengthPathW)
#undef VCSML_CRT_UNARY_REDIRECT

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateTextureFromFileA(
    void* device, LPCSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(void*, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateTextureFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
        return original(device, path, texture);
    }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCompileShaderFromFileA(
    LPCSTR path, const void* defines, void* include, LPCSTR entry,
    LPCSTR target, DWORD flags, void* shader, void* errors, void* constants) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        LPCSTR, const void*, void*, LPCSTR, LPCSTR, DWORD,
        void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCompileShaderFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, defines, include, entry, target, flags,
        shader, errors, constants);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXAssembleShaderFromFileA(
    LPCSTR path, const void* defines, void* include, DWORD flags,
    void* shader, void* errors) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        LPCSTR, const void*, void*, DWORD, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXAssembleShaderFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, defines, include, flags, shader, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateVolumeTextureFromFileA(
    void* device, LPCSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(void*, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateVolumeTextureFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateCubeTextureFromFileA(
    void* device, LPCSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(void*, LPCSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateCubeTextureFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXLoadMeshFromXA(
    LPCSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        LPCSTR, DWORD, void*, void*, void*, void*, DWORD*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXLoadMeshFromXA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, options, device, adjacency,
        materials, effect_instances, material_count, mesh);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateEffectFromFileA(
    void* device, LPCSTR path, const void* defines, void* include,
    DWORD flags, void* pool, void* effect, void* errors) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        void*, LPCSTR, const void*, void*, DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateEffectFromFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (ResolveWorkerGamePathA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(device, path, defines, include, flags, pool, effect, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXSaveSurfaceToFileA(
    LPCSTR path, DWORD format, void* surface, void* palette, void* rect) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(LPCSTR, DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXSaveSurfaceToFileA"));
    if (!original) return E_FAIL;
    std::string resolved;
    if (BuildWorkerModuleCandidateA(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        path = resolved.c_str();
    }
    return original(path, format, surface, palette, rect);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateTextureFromFileW(
    void* device, LPCWSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateTextureFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCompileShaderFromFileW(
    LPCWSTR path, const void* defines, void* include, LPCWSTR entry,
    LPCWSTR target, DWORD flags, void* shader, void* errors, void* constants) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        LPCWSTR, const void*, void*, LPCWSTR, LPCWSTR, DWORD,
        void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCompileShaderFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, defines, include, entry, target, flags,
        shader, errors, constants);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXAssembleShaderFromFileW(
    LPCWSTR path, const void* defines, void* include, DWORD flags,
    void* shader, void* errors) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        LPCWSTR, const void*, void*, DWORD, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXAssembleShaderFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, defines, include, flags, shader, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateVolumeTextureFromFileW(
    void* device, LPCWSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateVolumeTextureFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateCubeTextureFromFileW(
    void* device, LPCWSTR path, void* texture) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateCubeTextureFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(device, path, texture);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXLoadMeshFromXW(
    LPCWSTR path, DWORD options, void* device, void* adjacency,
    void* materials, void* effect_instances, DWORD* material_count, void* mesh) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        LPCWSTR, DWORD, void*, void*, void*, void*, DWORD*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXLoadMeshFromXW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, options, device, adjacency,
        materials, effect_instances, material_count, mesh);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXCreateEffectFromFileW(
    void* device, LPCWSTR path, const void* defines, void* include,
    DWORD flags, void* pool, void* effect, void* errors) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(
        void*, LPCWSTR, const void*, void*, DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXCreateEffectFromFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(device, path, defines, include, flags, pool, effect, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DXSaveSurfaceToFileW(
    LPCWSTR path, DWORD format, void* surface, void* palette, void* rect) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(LPCWSTR, DWORD, void*, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DXSaveSurfaceToFileW"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (BuildWorkerModuleCandidateW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, format, surface, palette, rect);
}

__declspec(noinline) DWORD WINAPI RedirectBassMusicLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD flags, DWORD frequency) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return 0;
    using Function = DWORD (WINAPI *)(
        BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "BASS_MusicLoad"));
    if (!original) return 0;
    std::string resolved;
    if (!memory && file &&
        ResolveWorkerGamePathA(translation_directory,
            static_cast<LPCSTR>(file), resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        file = resolved.c_str();
    }
    return original(memory, file, offset, length, flags, frequency);
}

__declspec(noinline) DWORD WINAPI RedirectBassSampleLoad(
    BOOL memory, const void* file, ULONGLONG offset, DWORD length,
    DWORD max, DWORD flags) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return 0;
    using Function = DWORD (WINAPI *)(
        BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "BASS_SampleLoad"));
    if (!original) return 0;
    std::string resolved;
    if (!memory && file &&
        ResolveWorkerGamePathA(translation_directory,
            static_cast<LPCSTR>(file), resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        file = resolved.c_str();
    }
    return original(memory, file, offset, length, max, flags);
}

__declspec(noinline) DWORD WINAPI RedirectBassStreamCreateFile(
    BOOL memory, const void* file, ULONGLONG offset,
    ULONGLONG length, DWORD flags) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return 0;
    using Function = DWORD (WINAPI *)(
        BOOL, const void*, ULONGLONG, ULONGLONG, DWORD);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "BASS_StreamCreateFile"));
    if (!original) return 0;
    std::string resolved;
    if (!memory && file &&
        ResolveWorkerGamePathA(translation_directory,
            static_cast<LPCSTR>(file), resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathA(resolved);
        file = resolved.c_str();
    }
    return original(memory, file, offset, length, flags);
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryA(LPCSTR path) {

    if (!g_original_load_library_a) return nullptr;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    const bool have_context = GetCallerModule(
        _ReturnAddress(), caller_module, translation_directory);
    ScopedPendingTranslationDirectory pending(
        have_context ? &translation_directory : nullptr);
    HMODULE loaded = g_original_load_library_a(path);
    if (!loaded && have_context &&
        ResolveWorkerLoadLibraryFallbackA(translation_directory, path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        loaded = g_original_load_library_a(extended.c_str());
    }
    if (loaded) PatchLoadedGameModules();
    return loaded;
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryW(LPCWSTR path) {

    if (!g_original_load_library_w) return nullptr;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    const bool have_context = GetCallerModule(
        _ReturnAddress(), caller_module, translation_directory);
    ScopedPendingTranslationDirectory pending(
        have_context ? &translation_directory : nullptr);
    HMODULE loaded = g_original_load_library_w(path);
    if (!loaded && have_context &&
        ResolveWorkerLoadLibraryFallbackW(translation_directory, path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        loaded = g_original_load_library_w(extended.c_str());
    }
    if (loaded) PatchLoadedGameModules();
    return loaded;
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryExA(
    LPCSTR path, HANDLE file, DWORD flags) {

    if (!g_original_load_library_ex_a) return nullptr;
    HMODULE caller_module = nullptr;
    std::string translation_directory, resolved;
    const bool have_context = GetCallerModule(
        _ReturnAddress(), caller_module, translation_directory);
    ScopedPendingTranslationDirectory pending(
        have_context ? &translation_directory : nullptr);
    HMODULE loaded = g_original_load_library_ex_a(path, file, flags);
    if (!loaded && have_context &&
        ResolveWorkerLoadLibraryFallbackA(translation_directory, path, resolved)) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(resolved);
        loaded = g_original_load_library_ex_a(extended.c_str(), file, flags);
    }
    if (loaded) PatchLoadedGameModules();
    return loaded;
}

__declspec(noinline) HMODULE WINAPI RedirectLoadLibraryExW(
    LPCWSTR path, HANDLE file, DWORD flags) {

    if (!g_original_load_library_ex_w) return nullptr;
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    std::wstring resolved;
    const bool have_context = GetCallerModule(
        _ReturnAddress(), caller_module, translation_directory);
    ScopedPendingTranslationDirectory pending(
        have_context ? &translation_directory : nullptr);
    HMODULE loaded = g_original_load_library_ex_w(path, file, flags);
    if (!loaded && have_context &&
        ResolveWorkerLoadLibraryFallbackW(translation_directory, path, resolved)) {
        const std::wstring extended =
            vcsml_module_path::ExtendedLengthPathW(resolved);
        loaded = g_original_load_library_ex_w(extended.c_str(), file, flags);
    }
    if (loaded) PatchLoadedGameModules();
    return loaded;
}

__declspec(noinline) BOOL WINAPI RedirectFreeLibrary(HMODULE module) {
    if (!g_original_free_library) return FALSE;
    const BOOL result = g_original_free_library(module);
    if (module && module != g_module) PatchLoadedGameModules();
    return result;
}

void InitializeOriginalPathFunctions() {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    if (!kernel32) return;
    g_original_get_proc_address = reinterpret_cast<GetProcAddressFn>(
        GetProcAddress(kernel32, "GetProcAddress"));
    g_original_get_file_attributes_a = reinterpret_cast<GetFileAttributesAFn>(
        GetProcAddress(kernel32, "GetFileAttributesA"));
    g_original_get_file_attributes_w = reinterpret_cast<GetFileAttributesWFn>(
        GetProcAddress(kernel32, "GetFileAttributesW"));
    g_original_get_file_attributes_ex_a = reinterpret_cast<GetFileAttributesExAFn>(
        GetProcAddress(kernel32, "GetFileAttributesExA"));
    g_original_get_file_attributes_ex_w = reinterpret_cast<GetFileAttributesExWFn>(
        GetProcAddress(kernel32, "GetFileAttributesExW"));
    g_original_create_file_a = reinterpret_cast<CreateFileAFn>(
        GetProcAddress(kernel32, "CreateFileA"));
    g_original_create_file_w = reinterpret_cast<CreateFileWFn>(
        GetProcAddress(kernel32, "CreateFileW"));
    g_original_create_directory_a = reinterpret_cast<CreateDirectoryAFn>(
        GetProcAddress(kernel32, "CreateDirectoryA"));
    g_original_create_directory_w = reinterpret_cast<CreateDirectoryWFn>(
        GetProcAddress(kernel32, "CreateDirectoryW"));
    g_original_create_directory_ex_a = reinterpret_cast<CreateDirectoryExAFn>(
        GetProcAddress(kernel32, "CreateDirectoryExA"));
    g_original_create_directory_ex_w = reinterpret_cast<CreateDirectoryExWFn>(
        GetProcAddress(kernel32, "CreateDirectoryExW"));
    g_original_find_first_file_a = reinterpret_cast<FindFirstFileAFn>(
        GetProcAddress(kernel32, "FindFirstFileA"));
    g_original_find_first_file_w = reinterpret_cast<FindFirstFileWFn>(
        GetProcAddress(kernel32, "FindFirstFileW"));
    g_original_find_first_file_ex_a = reinterpret_cast<FindFirstFileExAFn>(
        GetProcAddress(kernel32, "FindFirstFileExA"));
    g_original_find_first_file_ex_w = reinterpret_cast<FindFirstFileExWFn>(
        GetProcAddress(kernel32, "FindFirstFileExW"));
    g_original_delete_file_a = reinterpret_cast<DeleteFileAFn>(
        GetProcAddress(kernel32, "DeleteFileA"));
    g_original_delete_file_w = reinterpret_cast<DeleteFileWFn>(
        GetProcAddress(kernel32, "DeleteFileW"));
    g_original_copy_file_a = reinterpret_cast<CopyFileAFn>(
        GetProcAddress(kernel32, "CopyFileA"));
    g_original_copy_file_w = reinterpret_cast<CopyFileWFn>(
        GetProcAddress(kernel32, "CopyFileW"));
    g_original_move_file_a = reinterpret_cast<MoveFileAFn>(
        GetProcAddress(kernel32, "MoveFileA"));
    g_original_move_file_w = reinterpret_cast<MoveFileWFn>(
        GetProcAddress(kernel32, "MoveFileW"));
    g_original_move_file_ex_a = reinterpret_cast<MoveFileExAFn>(
        GetProcAddress(kernel32, "MoveFileExA"));
    g_original_move_file_ex_w = reinterpret_cast<MoveFileExWFn>(
        GetProcAddress(kernel32, "MoveFileExW"));
    g_original_find_next_file_a = reinterpret_cast<FindNextFileAFn>(
        GetProcAddress(kernel32, "FindNextFileA"));
    g_original_find_next_file_w = reinterpret_cast<FindNextFileWFn>(
        GetProcAddress(kernel32, "FindNextFileW"));
    g_original_find_close = reinterpret_cast<FindCloseFn>(
        GetProcAddress(kernel32, "FindClose"));
    g_original_get_module_file_name_a = reinterpret_cast<GetModuleFileNameAFn>(
        GetProcAddress(kernel32, "GetModuleFileNameA"));
    g_original_get_module_file_name_w = reinterpret_cast<GetModuleFileNameWFn>(
        GetProcAddress(kernel32, "GetModuleFileNameW"));
    g_original_set_current_directory_a = reinterpret_cast<SetCurrentDirectoryAFn>(
        GetProcAddress(kernel32, "SetCurrentDirectoryA"));
    g_original_set_current_directory_w = reinterpret_cast<SetCurrentDirectoryWFn>(
        GetProcAddress(kernel32, "SetCurrentDirectoryW"));
    g_original_get_private_profile_int_a = reinterpret_cast<GetPrivateProfileIntAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileIntA"));
    g_original_get_private_profile_int_w = reinterpret_cast<GetPrivateProfileIntWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileIntW"));
    g_original_get_private_profile_section_a = reinterpret_cast<GetPrivateProfileSectionAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionA"));
    g_original_get_private_profile_section_w = reinterpret_cast<GetPrivateProfileSectionWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionW"));
    g_original_get_private_profile_section_names_a = reinterpret_cast<GetPrivateProfileSectionNamesAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionNamesA"));
    g_original_get_private_profile_section_names_w = reinterpret_cast<GetPrivateProfileSectionNamesWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileSectionNamesW"));
    g_original_get_private_profile_string_a = reinterpret_cast<GetPrivateProfileStringAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStringA"));
    g_original_get_private_profile_string_w = reinterpret_cast<GetPrivateProfileStringWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStringW"));
    g_original_get_private_profile_struct_a = reinterpret_cast<GetPrivateProfileStructAFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStructA"));
    g_original_get_private_profile_struct_w = reinterpret_cast<GetPrivateProfileStructWFn>(
        GetProcAddress(kernel32, "GetPrivateProfileStructW"));
    g_original_write_private_profile_section_a = reinterpret_cast<WritePrivateProfileSectionAFn>(
        GetProcAddress(kernel32, "WritePrivateProfileSectionA"));
    g_original_write_private_profile_section_w = reinterpret_cast<WritePrivateProfileSectionWFn>(
        GetProcAddress(kernel32, "WritePrivateProfileSectionW"));
    g_original_write_private_profile_string_a = reinterpret_cast<WritePrivateProfileStringAFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStringA"));
    g_original_write_private_profile_string_w = reinterpret_cast<WritePrivateProfileStringWFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStringW"));
    g_original_write_private_profile_struct_a = reinterpret_cast<WritePrivateProfileStructAFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStructA"));
    g_original_write_private_profile_struct_w = reinterpret_cast<WritePrivateProfileStructWFn>(
        GetProcAddress(kernel32, "WritePrivateProfileStructW"));
    g_original_load_library_a = reinterpret_cast<LoadLibraryAFn>(
        GetProcAddress(kernel32, "LoadLibraryA"));
    g_original_load_library_w = reinterpret_cast<LoadLibraryWFn>(
        GetProcAddress(kernel32, "LoadLibraryW"));
    g_original_load_library_ex_a = reinterpret_cast<LoadLibraryExAFn>(
        GetProcAddress(kernel32, "LoadLibraryExA"));
    g_original_load_library_ex_w = reinterpret_cast<LoadLibraryExWFn>(
        GetProcAddress(kernel32, "LoadLibraryExW"));
    g_original_free_library = reinterpret_cast<FreeLibraryFn>(
        GetProcAddress(kernel32, "FreeLibrary"));
}

__declspec(noinline) HRESULT WINAPI RedirectD3DCompileFromFile(
    LPCWSTR path, const void* defines, void* include, LPCSTR entry_point,
    LPCSTR target, UINT flags1, UINT flags2, void* code, void* errors) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(LPCWSTR, const void*, void*, LPCSTR,
        LPCSTR, UINT, UINT, void*, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DCompileFromFile"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, defines, include, entry_point, target,
        flags1, flags2, code, errors);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DReadFileToBlob(
    LPCWSTR path, void* blob) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(LPCWSTR, void*);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DReadFileToBlob"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (ResolveWorkerGamePathW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(path, blob);
}

__declspec(noinline) HRESULT WINAPI RedirectD3DWriteBlobToFile(
    void* blob, LPCWSTR path, BOOL overwrite) {
    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return E_FAIL;
    using Function = HRESULT (WINAPI *)(void*, LPCWSTR, BOOL);
    Function original = reinterpret_cast<Function>(
        FindOriginalImport(caller_module, "D3DWriteBlobToFile"));
    if (!original) return E_FAIL;
    std::wstring resolved;
    if (BuildWorkerModuleCandidateW(translation_directory, path, resolved)) {
        resolved = vcsml_module_path::ExtendedLengthPathW(resolved);
        path = resolved.c_str();
    }
    return original(blob, path, overwrite);
}


std::string GetModuleLeafNameA(HMODULE module) {
    if (!module) return {};
    char path[32768] = {};
    const DWORD length = GetModuleFileNameExA(
        GetCurrentProcess(), module, path, static_cast<DWORD>(sizeof(path)));
    if (!length || length >= sizeof(path)) return {};
    const char* leaf = std::strrchr(path, '\\');
    const char* alternate = std::strrchr(path, '/');
    if (!leaf || (alternate && alternate > leaf)) leaf = alternate;
    return leaf ? std::string(leaf + 1) : std::string(path);
}

ULONG_PTR FindDynamicPathRedirect(const char* symbol, const std::string& owner_name) {
    if (!symbol || owner_name.empty()) return 0;
    struct ImportRedirect { const char* symbol; ULONG_PTR replacement; };
    const bool win32_owner = _stricmp(owner_name.c_str(), "kernel32.dll") == 0 ||
        _stricmp(owner_name.c_str(), "kernelbase.dll") == 0;
    const bool crt_owner = _stricmp(owner_name.c_str(), "ucrtbase.dll") == 0 ||
        _stricmp(owner_name.c_str(), "msvcrt.dll") == 0 ||
        _strnicmp(owner_name.c_str(), "api-ms-win-crt-", 15) == 0;
    const bool d3dx_owner = _strnicmp(owner_name.c_str(), "d3dx9_", 6) == 0;
    const bool d3dcompiler_owner = _strnicmp(owner_name.c_str(), "d3dcompiler_", 12) == 0;
    const bool bass_owner = _stricmp(owner_name.c_str(), "bass.dll") == 0;

    if (win32_owner) {
        const ImportRedirect redirects[] = {
            {"GetProcAddress", reinterpret_cast<ULONG_PTR>(&RedirectGetProcAddress)},
            {"GetModuleFileNameA", reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameA)},
            {"GetModuleFileNameW", reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameW)},
            {"SetCurrentDirectoryA", reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryA)},
            {"SetCurrentDirectoryW", reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryW)},
            {"CreateFileA", reinterpret_cast<ULONG_PTR>(&RedirectCreateFileA)},
            {"CreateFileW", reinterpret_cast<ULONG_PTR>(&RedirectCreateFileW)},
            {"DeleteFileA", reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileA)},
            {"DeleteFileW", reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileW)},
            {"CopyFileA", reinterpret_cast<ULONG_PTR>(&RedirectCopyFileA)},
            {"CopyFileW", reinterpret_cast<ULONG_PTR>(&RedirectCopyFileW)},
            {"MoveFileA", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileA)},
            {"MoveFileW", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileW)},
            {"MoveFileExA", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExA)},
            {"MoveFileExW", reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExW)},
            {"FindFirstFileA", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileA)},
            {"FindFirstFileW", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileW)},
            {"FindFirstFileExA", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExA)},
            {"FindFirstFileExW", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExW)},
            {"CreateDirectoryA", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryA)},
            {"CreateDirectoryW", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryW)},
            {"CreateDirectoryExA", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExA)},
            {"CreateDirectoryExW", reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExW)},
            {"GetFileAttributesA", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesA)},
            {"GetFileAttributesW", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesW)},
            {"GetFileAttributesExA", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExA)},
            {"GetFileAttributesExW", reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExW)},
            {"LoadLibraryA", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryA)},
            {"LoadLibraryW", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryW)},
            {"LoadLibraryExA", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExA)},
            {"LoadLibraryExW", reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExW)},
            {"GetPrivateProfileIntA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntA)},
            {"GetPrivateProfileIntW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntW)},
            {"GetPrivateProfileSectionA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionA)},
            {"GetPrivateProfileSectionW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionW)},
            {"GetPrivateProfileSectionNamesA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesA)},
            {"GetPrivateProfileSectionNamesW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesW)},
            {"GetPrivateProfileStringA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringA)},
            {"GetPrivateProfileStringW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringW)},
            {"GetPrivateProfileStructA", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructA)},
            {"GetPrivateProfileStructW", reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructW)},
            {"WritePrivateProfileSectionA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionA)},
            {"WritePrivateProfileSectionW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionW)},
            {"WritePrivateProfileStringA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringA)},
            {"WritePrivateProfileStringW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringW)},
            {"WritePrivateProfileStructA", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructA)},
            {"WritePrivateProfileStructW", reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructW)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0) return redirect.replacement;
    }
    if (crt_owner) {
        const ImportRedirect redirects[] = {
            {"_access", reinterpret_cast<ULONG_PTR>(&RedirectAccess)},
            {"_waccess", reinterpret_cast<ULONG_PTR>(&RedirectWaccess)},
            {"_open", reinterpret_cast<ULONG_PTR>(&RedirectOpen)},
            {"_wopen", reinterpret_cast<ULONG_PTR>(&RedirectWopen)},
            {"_sopen", reinterpret_cast<ULONG_PTR>(&RedirectSopen)},
            {"_wsopen", reinterpret_cast<ULONG_PTR>(&RedirectWsopen)},
            {"_stat", reinterpret_cast<ULONG_PTR>(&RedirectStat)},
            {"_wstat", reinterpret_cast<ULONG_PTR>(&RedirectWstat)},
            {"_stat64", reinterpret_cast<ULONG_PTR>(&RedirectStat64)},
            {"_wstat64", reinterpret_cast<ULONG_PTR>(&RedirectWstat64)},
            {"_stat32", reinterpret_cast<ULONG_PTR>(&RedirectStat32)},
            {"_wstat32", reinterpret_cast<ULONG_PTR>(&RedirectWstat32)},
            {"_stat32i64", reinterpret_cast<ULONG_PTR>(&RedirectStat32I64)},
            {"_wstat32i64", reinterpret_cast<ULONG_PTR>(&RedirectWstat32I64)},
            {"_stat64i32", reinterpret_cast<ULONG_PTR>(&RedirectStat64I32)},
            {"_wstat64i32", reinterpret_cast<ULONG_PTR>(&RedirectWstat64I32)},
            {"_stati64", reinterpret_cast<ULONG_PTR>(&RedirectStati64)},
            {"_wstati64", reinterpret_cast<ULONG_PTR>(&RedirectWstati64)},
            {"_findfirst", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst)},
            {"_wfindfirst", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst)},
            {"_findfirst64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64)},
            {"_wfindfirst64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64)},
            {"_findfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstI64)},
            {"_wfindfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirstI64)},
            {"_findfirst32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32)},
            {"_wfindfirst32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32)},
            {"_findfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32I64)},
            {"_wfindfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32I64)},
            {"_findfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64I32)},
            {"_wfindfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64I32)},
            {"_unlink", reinterpret_cast<ULONG_PTR>(&RedirectUnlink)},
            {"_wunlink", reinterpret_cast<ULONG_PTR>(&RedirectWunlink)},
            {"_mkdir", reinterpret_cast<ULONG_PTR>(&RedirectMkdir)},
            {"_wmkdir", reinterpret_cast<ULONG_PTR>(&RedirectWmkdir)},
            {"_rmdir", reinterpret_cast<ULONG_PTR>(&RedirectRmdir)},
            {"_wrmdir", reinterpret_cast<ULONG_PTR>(&RedirectWrmdir)},
            {"fopen", reinterpret_cast<ULONG_PTR>(&RedirectFopen)},
            {"freopen", reinterpret_cast<ULONG_PTR>(&RedirectFreopen)},
            {"fopen_s", reinterpret_cast<ULONG_PTR>(&RedirectFopenS)},
            {"freopen_s", reinterpret_cast<ULONG_PTR>(&RedirectFreopenS)},
            {"rename", reinterpret_cast<ULONG_PTR>(&RedirectRename)},
            {"remove", reinterpret_cast<ULONG_PTR>(&RedirectRemove)},
            {"_wfopen", reinterpret_cast<ULONG_PTR>(&RedirectWfopen)},
            {"_wfreopen", reinterpret_cast<ULONG_PTR>(&RedirectWfreopen)},
            {"_wfopen_s", reinterpret_cast<ULONG_PTR>(&RedirectWfopenS)},
            {"_wfreopen_s", reinterpret_cast<ULONG_PTR>(&RedirectWfreopenS)},
            {"_wrename", reinterpret_cast<ULONG_PTR>(&RedirectWrename)},
            {"_wremove", reinterpret_cast<ULONG_PTR>(&RedirectWremove)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0) return redirect.replacement;
    }
    if (d3dx_owner) {
        const ImportRedirect redirects[] = {
            {"D3DXCreateTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileA)},
            {"D3DXCreateTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileW)},
            {"D3DXCompileShaderFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileA)},
            {"D3DXCompileShaderFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileW)},
            {"D3DXAssembleShaderFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileA)},
            {"D3DXAssembleShaderFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileW)},
            {"D3DXCreateVolumeTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileA)},
            {"D3DXCreateVolumeTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileW)},
            {"D3DXCreateCubeTextureFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileA)},
            {"D3DXCreateCubeTextureFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileW)},
            {"D3DXLoadMeshFromXA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXA)},
            {"D3DXLoadMeshFromXW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXW)},
            {"D3DXCreateEffectFromFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileA)},
            {"D3DXCreateEffectFromFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileW)},
            {"D3DXSaveSurfaceToFileA", reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileA)},
            {"D3DXSaveSurfaceToFileW", reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileW)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0) return redirect.replacement;
    }
    if (d3dcompiler_owner) {
        const ImportRedirect redirects[] = {
            {"D3DCompileFromFile", reinterpret_cast<ULONG_PTR>(&RedirectD3DCompileFromFile)},
            {"D3DReadFileToBlob", reinterpret_cast<ULONG_PTR>(&RedirectD3DReadFileToBlob)},
            {"D3DWriteBlobToFile", reinterpret_cast<ULONG_PTR>(&RedirectD3DWriteBlobToFile)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0) return redirect.replacement;
    }
    if (bass_owner) {
        const ImportRedirect redirects[] = {
            {"BASS_StreamCreateFile", reinterpret_cast<ULONG_PTR>(&RedirectBassStreamCreateFile)},
            {"BASS_MusicLoad", reinterpret_cast<ULONG_PTR>(&RedirectBassMusicLoad)},
            {"BASS_SampleLoad", reinterpret_cast<ULONG_PTR>(&RedirectBassSampleLoad)}
        };
        for (const ImportRedirect& redirect : redirects)
            if (std::strcmp(symbol, redirect.symbol) == 0) return redirect.replacement;
    }
    return 0;
}

__declspec(noinline) FARPROC WINAPI RedirectGetProcAddress(HMODULE module, LPCSTR symbol) {
    if (!g_original_get_proc_address) return nullptr;
    FARPROC original = g_original_get_proc_address(module, symbol);
    if (!original || !symbol ||
        reinterpret_cast<ULONG_PTR>(symbol) <= 0xFFFFu)
        return original;

    HMODULE caller_module = nullptr;
    std::string translation_directory;
    if (!GetCallerModule(_ReturnAddress(), caller_module, translation_directory))
        return original;

    HMODULE owner_module = nullptr;
    const DWORD owner_flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExA(owner_flags,
            reinterpret_cast<LPCSTR>(original), &owner_module))
        return original;

    const std::string owner_name = GetModuleLeafNameA(owner_module);
    const std::string requested_module_name = GetModuleLeafNameA(module);
    ULONG_PTR replacement = FindDynamicPathRedirect(symbol, owner_name);
    if (!replacement)
        replacement = FindDynamicPathRedirect(symbol, requested_module_name);
    if (!replacement) return original;

    if (!RecordDynamicImport(caller_module, symbol,
            reinterpret_cast<ULONG_PTR>(original)))
        return original;
    return reinterpret_cast<FARPROC>(replacement);
}

bool PatchModulePathImports(HMODULE module) {
    if (!module) return false;
    AcquireSRWLockExclusive(&g_import_patches_lock);
    bool ok = true;
    if (g_original_get_proc_address)
        ok = vcsml_iat::ApplyAnyLibrary(module, "GetProcAddress",
            reinterpret_cast<ULONG_PTR>(&RedirectGetProcAddress),
            g_import_patches) && ok;
    if (g_original_get_file_attributes_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetFileAttributesA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesA),
            g_import_patches) && ok;
    if (g_original_get_file_attributes_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetFileAttributesW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesW),
            g_import_patches) && ok;
    if (g_original_get_file_attributes_ex_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetFileAttributesExA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExA),
            g_import_patches) && ok;
    if (g_original_get_file_attributes_ex_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetFileAttributesExW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetFileAttributesExW),
            g_import_patches) && ok;
    if (g_original_create_file_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CreateFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectCreateFileA),
            g_import_patches) && ok;
    if (g_original_create_file_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CreateFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectCreateFileW),
            g_import_patches) && ok;
    if (g_original_create_directory_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CreateDirectoryA",
            reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryA),
            g_import_patches) && ok;
    if (g_original_create_directory_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CreateDirectoryW",
            reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryW),
            g_import_patches) && ok;
    if (g_original_create_directory_ex_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CreateDirectoryExA",
            reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExA),
            g_import_patches) && ok;
    if (g_original_create_directory_ex_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CreateDirectoryExW",
            reinterpret_cast<ULONG_PTR>(&RedirectCreateDirectoryExW),
            g_import_patches) && ok;
    if (g_original_find_first_file_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FindFirstFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileA),
            g_import_patches) && ok;
    if (g_original_find_first_file_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FindFirstFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileW),
            g_import_patches) && ok;
    if (g_original_find_first_file_ex_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FindFirstFileExA",
            reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExA),
            g_import_patches) && ok;
    if (g_original_find_first_file_ex_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FindFirstFileExW",
            reinterpret_cast<ULONG_PTR>(&RedirectFindFirstFileExW),
            g_import_patches) && ok;
    if (g_original_delete_file_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "DeleteFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileA),
            g_import_patches) && ok;
    if (g_original_delete_file_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "DeleteFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectDeleteFileW),
            g_import_patches) && ok;
    if (g_original_copy_file_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CopyFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectCopyFileA),
            g_import_patches) && ok;
    if (g_original_copy_file_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "CopyFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectCopyFileW),
            g_import_patches) && ok;
    if (g_original_move_file_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "MoveFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectMoveFileA),
            g_import_patches) && ok;
    if (g_original_move_file_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "MoveFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectMoveFileW),
            g_import_patches) && ok;
    if (g_original_move_file_ex_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "MoveFileExA",
            reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExA),
            g_import_patches) && ok;
    if (g_original_move_file_ex_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "MoveFileExW",
            reinterpret_cast<ULONG_PTR>(&RedirectMoveFileExW),
            g_import_patches) && ok;
    if (g_original_find_next_file_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FindNextFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectFindNextFileA),
            g_import_patches) && ok;
    if (g_original_find_next_file_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FindNextFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectFindNextFileW),
            g_import_patches) && ok;
    if (g_original_find_close)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FindClose",
            reinterpret_cast<ULONG_PTR>(&RedirectFindClose),
            g_import_patches) && ok;
    if (g_original_get_module_file_name_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetModuleFileNameA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameA),
            g_import_patches) && ok;
    if (g_original_get_module_file_name_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetModuleFileNameW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetModuleFileNameW),
            g_import_patches) && ok;
    if (g_original_set_current_directory_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "SetCurrentDirectoryA",
            reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryA),
            g_import_patches) && ok;
    if (g_original_set_current_directory_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "SetCurrentDirectoryW",
            reinterpret_cast<ULONG_PTR>(&RedirectSetCurrentDirectoryW),
            g_import_patches) && ok;
    if (g_original_get_private_profile_int_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileIntA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntA),
            g_import_patches) && ok;
    if (g_original_get_private_profile_int_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileIntW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileIntW),
            g_import_patches) && ok;
    if (g_original_get_private_profile_section_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileSectionA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionA),
            g_import_patches) && ok;
    if (g_original_get_private_profile_section_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileSectionW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionW),
            g_import_patches) && ok;
    if (g_original_get_private_profile_section_names_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileSectionNamesA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesA),
            g_import_patches) && ok;
    if (g_original_get_private_profile_section_names_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileSectionNamesW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileSectionNamesW),
            g_import_patches) && ok;
    if (g_original_get_private_profile_string_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileStringA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringA),
            g_import_patches) && ok;
    if (g_original_get_private_profile_string_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileStringW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStringW),
            g_import_patches) && ok;
    if (g_original_get_private_profile_struct_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileStructA",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructA),
            g_import_patches) && ok;
    if (g_original_get_private_profile_struct_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "GetPrivateProfileStructW",
            reinterpret_cast<ULONG_PTR>(&RedirectGetPrivateProfileStructW),
            g_import_patches) && ok;
    if (g_original_write_private_profile_section_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "WritePrivateProfileSectionA",
            reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionA),
            g_import_patches) && ok;
    if (g_original_write_private_profile_section_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "WritePrivateProfileSectionW",
            reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileSectionW),
            g_import_patches) && ok;
    if (g_original_write_private_profile_string_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "WritePrivateProfileStringA",
            reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringA),
            g_import_patches) && ok;
    if (g_original_write_private_profile_string_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "WritePrivateProfileStringW",
            reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStringW),
            g_import_patches) && ok;
    if (g_original_write_private_profile_struct_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "WritePrivateProfileStructA",
            reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructA),
            g_import_patches) && ok;
    if (g_original_write_private_profile_struct_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "WritePrivateProfileStructW",
            reinterpret_cast<ULONG_PTR>(&RedirectWritePrivateProfileStructW),
            g_import_patches) && ok;
    if (g_original_load_library_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "LoadLibraryA",
            reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryA),
            g_import_patches) && ok;
    if (g_original_load_library_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "LoadLibraryW",
            reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryW),
            g_import_patches) && ok;
    if (g_original_load_library_ex_a)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "LoadLibraryExA",
            reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExA),
            g_import_patches) && ok;
    if (g_original_load_library_ex_w)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "LoadLibraryExW",
            reinterpret_cast<ULONG_PTR>(&RedirectLoadLibraryExW),
            g_import_patches) && ok;
    if (g_original_free_library)
        ok = vcsml_iat::Apply(module, "KERNEL32.dll", "FreeLibrary",
            reinterpret_cast<ULONG_PTR>(&RedirectFreeLibrary),
            g_import_patches) && ok;

    ok = vcsml_iat::ApplyAnyLibrary(module, "_access",
        reinterpret_cast<ULONG_PTR>(&RedirectAccess), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_waccess",
        reinterpret_cast<ULONG_PTR>(&RedirectWaccess), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "fopen",
        reinterpret_cast<ULONG_PTR>(&RedirectFopen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "freopen",
        reinterpret_cast<ULONG_PTR>(&RedirectFreopen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "fopen_s",
        reinterpret_cast<ULONG_PTR>(&RedirectFopenS), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "freopen_s",
        reinterpret_cast<ULONG_PTR>(&RedirectFreopenS), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "rename",
        reinterpret_cast<ULONG_PTR>(&RedirectRename), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "remove",
        reinterpret_cast<ULONG_PTR>(&RedirectRemove), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfopen",
        reinterpret_cast<ULONG_PTR>(&RedirectWfopen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfreopen",
        reinterpret_cast<ULONG_PTR>(&RedirectWfreopen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfopen_s",
        reinterpret_cast<ULONG_PTR>(&RedirectWfopenS), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfreopen_s",
        reinterpret_cast<ULONG_PTR>(&RedirectWfreopenS), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wrename",
        reinterpret_cast<ULONG_PTR>(&RedirectWrename), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wremove",
        reinterpret_cast<ULONG_PTR>(&RedirectWremove), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_open", reinterpret_cast<ULONG_PTR>(&RedirectOpen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wopen", reinterpret_cast<ULONG_PTR>(&RedirectWopen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_sopen", reinterpret_cast<ULONG_PTR>(&RedirectSopen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wsopen", reinterpret_cast<ULONG_PTR>(&RedirectWsopen), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_stat", reinterpret_cast<ULONG_PTR>(&RedirectStat), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wstat", reinterpret_cast<ULONG_PTR>(&RedirectWstat), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_stat64", reinterpret_cast<ULONG_PTR>(&RedirectStat64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wstat64", reinterpret_cast<ULONG_PTR>(&RedirectWstat64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_stat32", reinterpret_cast<ULONG_PTR>(&RedirectStat32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wstat32", reinterpret_cast<ULONG_PTR>(&RedirectWstat32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_stat32i64", reinterpret_cast<ULONG_PTR>(&RedirectStat32I64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wstat32i64", reinterpret_cast<ULONG_PTR>(&RedirectWstat32I64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_stat64i32", reinterpret_cast<ULONG_PTR>(&RedirectStat64I32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wstat64i32", reinterpret_cast<ULONG_PTR>(&RedirectWstat64I32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_stati64", reinterpret_cast<ULONG_PTR>(&RedirectStati64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wstati64", reinterpret_cast<ULONG_PTR>(&RedirectWstati64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_findfirst", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfindfirst", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_findfirst64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfindfirst64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_findfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirstI64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfindfirsti64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirstI64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_findfirst32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfindfirst32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_findfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst32I64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfindfirst32i64", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst32I64), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_findfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectFindFirst64I32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wfindfirst64i32", reinterpret_cast<ULONG_PTR>(&RedirectWfindFirst64I32), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_unlink", reinterpret_cast<ULONG_PTR>(&RedirectUnlink), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wunlink", reinterpret_cast<ULONG_PTR>(&RedirectWunlink), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_mkdir", reinterpret_cast<ULONG_PTR>(&RedirectMkdir), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wmkdir", reinterpret_cast<ULONG_PTR>(&RedirectWmkdir), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_rmdir", reinterpret_cast<ULONG_PTR>(&RedirectRmdir), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_wrmdir", reinterpret_cast<ULONG_PTR>(&RedirectWrmdir), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DCompileFromFile",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DCompileFromFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DCompileFromFile@36",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DCompileFromFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DCompileFromFile@36",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DCompileFromFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DReadFileToBlob",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DReadFileToBlob), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DReadFileToBlob@8",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DReadFileToBlob), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DReadFileToBlob@8",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DReadFileToBlob), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DWriteBlobToFile",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DWriteBlobToFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DWriteBlobToFile@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DWriteBlobToFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DWriteBlobToFile@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DWriteBlobToFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateTextureFromFileA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateTextureFromFileA@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateTextureFromFileA@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCompileShaderFromFileA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCompileShaderFromFileA@36",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCompileShaderFromFileA@36",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXAssembleShaderFromFileA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXAssembleShaderFromFileA@24",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXAssembleShaderFromFileA@24",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateVolumeTextureFromFileA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateVolumeTextureFromFileA@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateVolumeTextureFromFileA@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateCubeTextureFromFileA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateCubeTextureFromFileA@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateCubeTextureFromFileA@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXLoadMeshFromXA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXLoadMeshFromXA@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXLoadMeshFromXA@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateEffectFromFileA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateEffectFromFileA@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateEffectFromFileA@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXSaveSurfaceToFileA",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXSaveSurfaceToFileA@20",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXSaveSurfaceToFileA@20",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileA), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateTextureFromFileW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateTextureFromFileW@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateTextureFromFileW@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCompileShaderFromFileW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCompileShaderFromFileW@36",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCompileShaderFromFileW@36",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXAssembleShaderFromFileW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXAssembleShaderFromFileW@24",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXAssembleShaderFromFileW@24",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateVolumeTextureFromFileW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateVolumeTextureFromFileW@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateVolumeTextureFromFileW@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateCubeTextureFromFileW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateCubeTextureFromFileW@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateCubeTextureFromFileW@12",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXLoadMeshFromXW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXLoadMeshFromXW@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXLoadMeshFromXW@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateEffectFromFileW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXCreateEffectFromFileW@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXCreateEffectFromFileW@32",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXSaveSurfaceToFileW",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "D3DXSaveSurfaceToFileW@20",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_D3DXSaveSurfaceToFileW@20",
        reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileW), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "BASS_MusicLoad",
        reinterpret_cast<ULONG_PTR>(&RedirectBassMusicLoad), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "BASS_MusicLoad@28",
        reinterpret_cast<ULONG_PTR>(&RedirectBassMusicLoad), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_BASS_MusicLoad@28",
        reinterpret_cast<ULONG_PTR>(&RedirectBassMusicLoad), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "BASS_SampleLoad",
        reinterpret_cast<ULONG_PTR>(&RedirectBassSampleLoad), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "BASS_SampleLoad@28",
        reinterpret_cast<ULONG_PTR>(&RedirectBassSampleLoad), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_BASS_SampleLoad@28",
        reinterpret_cast<ULONG_PTR>(&RedirectBassSampleLoad), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "BASS_StreamCreateFile",
        reinterpret_cast<ULONG_PTR>(&RedirectBassStreamCreateFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "BASS_StreamCreateFile@28",
        reinterpret_cast<ULONG_PTR>(&RedirectBassStreamCreateFile), g_import_patches) && ok;
    ok = vcsml_iat::ApplyAnyLibrary(module, "_BASS_StreamCreateFile@28",
        reinterpret_cast<ULONG_PTR>(&RedirectBassStreamCreateFile), g_import_patches) && ok;
    ReleaseSRWLockExclusive(&g_import_patches_lock);
    return ok;
}

bool PatchLoadedGameModules() {

    DWORD required_bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), nullptr, 0, &required_bytes) ||
        required_bytes < sizeof(HMODULE))
        return false;

    std::vector<HMODULE> modules(
        (static_cast<std::size_t>(required_bytes) + sizeof(HMODULE) - 1) /
        sizeof(HMODULE));
    DWORD returned_bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules.data(),
            static_cast<DWORD>(modules.size() * sizeof(HMODULE)),
            &returned_bytes))
        return false;

    const std::size_t count = std::min<std::size_t>(
        modules.size(), returned_bytes / sizeof(HMODULE));
    char module_path[MAX_PATH * 4] = {};
    HMODULE main_module = GetModuleHandleA(nullptr);
    for (std::size_t i = 0; i < count; ++i) {
        HMODULE module = modules[i];
        if (!module || module == main_module) continue;

        std::string translation_directory;
        if (!FindModulePathContext(module, translation_directory)) {
            module_path[0] = '\0';
            const DWORD length = GetModuleFileNameExA(
                GetCurrentProcess(), module, module_path,
                static_cast<DWORD>(sizeof(module_path)));
            if (!length || length >= sizeof(module_path) ||
                !vcsml_module_path::IsWithinRoot(module_path, g_game_root))
                continue;
            translation_directory = vcsml_module_path::TranslationDirectory(
                module_path, !IsCleoModulePath(module_path));
            if (translation_directory.empty()) continue;
            RegisterModulePathContext(module, translation_directory);
        }

        if (!PatchModulePathImports(module))
            HostLog("x86 bridge: one game or dependent module had an invalid or unpatchable import table.");
    }
    const LONG notification_failures =
        InterlockedExchange(&g_dll_notification_failures, 0);
    if (notification_failures > 0) {
        char diagnostic[160] = {};
        sprintf_s(diagnostic, sizeof(diagnostic),
            "x86 bridge: %ld DLL notification path-context or import-patch operations failed.",
            notification_failures);
        HostLog(diagnostic);
    }
    return true;
}

FARPROC FindBridgeExport(HMODULE module, const char* name) {
    FARPROC result = GetProcAddress(module, name);
    if (result) return result;

    // MSVC x86 decorates __cdecl C exports with a leading underscore.
    std::string decorated("_");
    decorated += name;
    return GetProcAddress(module, decorated.c_str());
}

uint32_t __cdecl HostGetModulePath(char* buffer, uint32_t buffer_size) {
    if (!buffer || buffer_size == 0) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetModulePath, nullptr, 0, response) || response.empty())
        return 0;
    const size_t count = std::min<std::size_t>(buffer_size - 1, response.size() - 1);
    std::memcpy(buffer, response.data(), count);
    buffer[count] = '\0';
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostReadModuleFile(const char* relative_path, void* buffer,
                                    uint32_t buffer_size) {
    if (!relative_path || !buffer || buffer_size == 0) return 0;
    const size_t length = std::strlen(relative_path);
    if (length == 0 || length >= 1024) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(ReadModuleFile, relative_path,
                     static_cast<uint32_t>(length + 1), response))
        return 0;
    const size_t count = std::min<std::size_t>(buffer_size, response.size());
    if (count) std::memcpy(buffer, response.data(), count);
    return static_cast<uint32_t>(count);
}

uint32_t __cdecl HostWriteModuleFile(const char* relative_path,
                                     const void* buffer, uint32_t data_size) {
    if (!relative_path || (data_size && !buffer)) return 0;
    const size_t path_size = std::strlen(relative_path);
    if (path_size == 0 || path_size >= 1024 ||
        data_size > VCSML_BRIDGE_MAX_MESSAGE - path_size - 1)
        return 0;
    std::vector<unsigned char> payload(path_size + 1 + data_size);
    std::memcpy(payload.data(), relative_path, path_size + 1);
    if (data_size) std::memcpy(payload.data() + path_size + 1, buffer, data_size);
    std::vector<unsigned char> response;
    if (!SendMessage(WriteModuleFile, payload.data(),
            static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;
    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? data_size : 0;
}

uint32_t __cdecl HostGetModuleInfo(const char* module_name,
                                     uint64_t* base_address, uint64_t* image_size) {
    if (!module_name || !module_name[0] || !base_address || !image_size ||
        std::strlen(module_name) >= 1024)
        return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetModuleInfo, module_name,
            static_cast<uint32_t>(std::strlen(module_name) + 1), response) ||
        response.size() != sizeof(MainModuleInfo))
        return 0;
    MainModuleInfo info{};
    std::memcpy(&info, response.data(), sizeof(info));
    *base_address = info.base_address;
    *image_size = info.image_size;
    return 1;
}

uint32_t __cdecl HostReadModuleMemory(uint64_t module_base, uint64_t address,
                                      void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > VCSML_BRIDGE_MAX_MESSAGE) return 0;
    ModuleMemoryRequest request{module_base, address, size};
    std::vector<unsigned char> response;
    if (!SendMessage(ReadModuleMemory, &request, sizeof(request), response) ||
        response.size() != size)
        return 0;
    std::memcpy(buffer, response.data(), size);
    return size;
}


uint32_t __cdecl HostQueryProcessMemory(
    uint64_t address, VCSML_BridgeMemoryInfo* info) {
    if (!info) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(vcsml_bridge::QueryProcessMemory, &address, sizeof(address), response) ||
        response.size() != sizeof(*info))
        return 0;
    std::memcpy(info, response.data(), sizeof(*info));
    return 1;
}

uint32_t __cdecl HostReadProcessMemory(
    uint64_t address, void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > VCSML_BRIDGE_MAX_MESSAGE) return 0;
    MemoryRequest request{address, size};
    std::vector<unsigned char> response;
    if (!SendMessage(vcsml_bridge::ReadProcessMemory, &request, sizeof(request), response) ||
        response.size() != size)
        return 0;
    std::memcpy(buffer, response.data(), size);
    return size;
}

uint32_t __cdecl HostWriteProcessMemory(
    uint64_t address, const void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > 4096 ||
        size > VCSML_BRIDGE_MAX_MESSAGE - sizeof(MemoryRequest))
        return 0;
    MemoryRequest request{address, size};
    std::vector<unsigned char> payload(sizeof(request) + size);
    std::memcpy(payload.data(), &request, sizeof(request));
    std::memcpy(payload.data() + sizeof(request), buffer, size);
    std::vector<unsigned char> response;
    if (!SendMessage(vcsml_bridge::WriteProcessMemory, payload.data(),
            static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;
    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? size : 0;
}

uint32_t __cdecl HostWriteModuleMemory(uint64_t module_base, uint64_t address,
                                       const void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > 4096 ||
        size > VCSML_BRIDGE_MAX_MESSAGE - sizeof(ModuleMemoryRequest))
        return 0;
    ModuleMemoryRequest request{module_base, address, size};
    std::vector<unsigned char> payload(sizeof(request) + size);
    std::memcpy(payload.data(), &request, sizeof(request));
    std::memcpy(payload.data() + sizeof(request), buffer, size);
    std::vector<unsigned char> response;
    if (!SendMessage(WriteModuleMemory, payload.data(),
            static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;
    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? size : 0;
}

uint32_t __cdecl HostGetMainModuleInfo(uint64_t* base_address, uint64_t* image_size) {
    if (!base_address || !image_size) return 0;
    std::vector<unsigned char> response;
    if (!SendMessage(GetMainModuleInfo, nullptr, 0, response) ||
        response.size() != sizeof(MainModuleInfo))
        return 0;

    MainModuleInfo info{};
    std::memcpy(&info, response.data(), sizeof(info));
    *base_address = info.base_address;
    *image_size = info.image_size;
    return 1;
}

uint32_t __cdecl HostReadMainMemory(uint64_t address, void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > VCSML_BRIDGE_MAX_MESSAGE) return 0;
    MemoryRequest request{address, size};
    std::vector<unsigned char> response;
    if (!SendMessage(ReadMainMemory, &request, sizeof(request), response) ||
        response.size() != size)
        return 0;
    std::memcpy(buffer, response.data(), size);
    return size;
}

uint32_t __cdecl HostWriteMainMemory(uint64_t address, const void* buffer, uint32_t size) {
    if (!buffer || size == 0 || size > 4096 ||
        size > VCSML_BRIDGE_MAX_MESSAGE - sizeof(MemoryRequest))
        return 0;

    MemoryRequest request{address, size};
    std::vector<unsigned char> payload(sizeof(request) + size);
    std::memcpy(payload.data(), &request, sizeof(request));
    std::memcpy(payload.data() + sizeof(request), buffer, size);

    std::vector<unsigned char> response;
    if (!SendMessage(WriteMainMemory, payload.data(),
        static_cast<uint32_t>(payload.size()), response) ||
        response.size() != sizeof(uint32_t))
        return 0;

    uint32_t status = 0;
    std::memcpy(&status, response.data(), sizeof(status));
    return status ? size : 0;
}

bool RestoreModuleTranslationDirectoryForShutdown() {
    if (g_translation_directory.empty() || !g_original_set_current_directory_a) {
        HostLog("x86 bridge: cannot restore the module translation directory before shutdown (path or SetCurrentDirectoryA unavailable).");
        return false;
    }

    // Prefer the ordinary DOS path. The extended-length prefix is only needed
    // for paths that exceed MAX_PATH and is not accepted consistently by every
    // current-directory API implementation.
    SetLastError(ERROR_SUCCESS);
    BOOL restored = g_original_set_current_directory_a(
        g_translation_directory.c_str());
    DWORD error = restored ? ERROR_SUCCESS : GetLastError();
    if (!restored) {
        const std::string extended =
            vcsml_module_path::ExtendedLengthPathA(g_translation_directory);
        if (extended != g_translation_directory) {
            restored = g_original_set_current_directory_a(extended.c_str());
            error = restored ? ERROR_SUCCESS : GetLastError();
        }
    }
    if (!restored) {
        char message[512] = {};
        std::snprintf(message, sizeof(message),
            "x86 bridge: failed to restore module translation directory before shutdown (error=%lu, path='%s').",
            static_cast<unsigned long>(error), g_translation_directory.c_str());
        HostLog(message);
        return false;
    }

    const DWORD required = GetCurrentDirectoryA(0, nullptr);
    if (!required) {
        HostLog("x86 bridge: restored the module directory but could not verify the current directory.");
        return false;
    }
    std::vector<char> current_buffer(required);
    const DWORD length = GetCurrentDirectoryA(required, current_buffer.data());
    if (!length || length >= required) {
        HostLog("x86 bridge: restored the module directory but current-directory verification failed.");
        return false;
    }

    std::string expected_full, actual_full;
    if (!vcsml_module_path::FullPathA(
            g_translation_directory, expected_full) ||
        !vcsml_module_path::FullPathA(
            std::string(current_buffer.data(), length), actual_full)) {
        HostLog("x86 bridge: could not normalize the current directory after shutdown restoration.");
        return false;
    }
    expected_full = vcsml_module_path::NormalizeSeparators(
        std::move(expected_full));
    actual_full = vcsml_module_path::NormalizeSeparators(
        std::move(actual_full));
    while (expected_full.size() > 3 && expected_full.back() == '\\\\')
        expected_full.pop_back();
    while (actual_full.size() > 3 && actual_full.back() == '\\\\')
        actual_full.pop_back();
    if (_stricmp(expected_full.c_str(), actual_full.c_str()) != 0) {
        char message[2048] = {};
        std::snprintf(message, sizeof(message),
            "x86 bridge: shutdown directory verification mismatch (expected='%s', actual='%s').",
            expected_full.c_str(), actual_full.c_str());
        HostLog(message);
        return false;
    }
    return true;
}

void InvokeBridgeShutdown() {
    if (!g_shutdown) return;

    // The worker process has one process-wide current directory. A bridged
    // module may change it while running, so restore its own translated
    // directory immediately before its shutdown callback.
    RestoreModuleTranslationDirectoryForShutdown();
    g_in_shutdown_callback = true;
    g_shutdown();
    g_in_shutdown_callback = false;
}

bool ProbeBridgeExports(const char* path, bool& has_bridge_exports) {
    has_bridge_exports = false;
    const std::string extended_path =
        vcsml_module_path::ExtendedLengthPathA(path ? path : "");
    HMODULE probe = LoadLibraryExA(
        extended_path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!probe) return false;

    const bool has_initialize =
        FindBridgeExport(probe, VCSML_BRIDGE_EXPORT_INITIALIZE) != nullptr;
    const bool has_tick =
        FindBridgeExport(probe, VCSML_BRIDGE_EXPORT_TICK) != nullptr;
    const bool has_shutdown =
        FindBridgeExport(probe, VCSML_BRIDGE_EXPORT_SHUTDOWN) != nullptr;
    const bool any_bridge_export =
        has_initialize || has_tick || has_shutdown;
    has_bridge_exports =
        has_initialize && has_tick && has_shutdown;
    const bool valid = !any_bridge_export || has_bridge_exports;

    FreeLibrary(probe);
    return valid;
}

int Run(const char* pipe_name, const char* module_path) {
    if (!pipe_name || !module_path) return 10;
    InterlockedExchange(&g_shutdown_requested, 0);
    g_module_path = module_path;
    const size_t module_separator = g_module_path.find_last_of("\\/");
    if (module_separator == std::string::npos) return 16;
    const std::string module_directory = g_module_path.substr(0, module_separator);
    const std::string translation_directory =
        vcsml_module_path::TranslationDirectory(
            g_module_path, !IsCleoModulePath(g_module_path));
    const std::string module_directory_path =
        vcsml_module_path::ExtendedLengthPathA(module_directory);
    const std::string translation_directory_path =
        vcsml_module_path::ExtendedLengthPathA(translation_directory);
    if (module_directory.empty() || translation_directory.empty() ||
        !SetCurrentDirectoryA(module_directory_path.c_str()))
        return 16;

    g_pipe = CreateFileA(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                         OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    if (g_pipe == INVALID_HANDLE_VALUE) return 11;

    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(g_pipe, &mode, nullptr, nullptr);

    std::vector<unsigned char> hello_response;
    if (!SendMessage(Hello, module_path,
                     static_cast<uint32_t>(std::strlen(module_path) + 1), hello_response)) {
        StopRpcReader();
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 12;
    }

    if (hello_response.size() == sizeof(vcsml_bridge::rpc::HelloPayload)) {
        vcsml_bridge::rpc::HelloPayload host_offer{};
        std::memcpy(&host_offer, hello_response.data(), sizeof(host_offer));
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
        local_offer.required_features = vcsml_bridge::rpc::FeatureRequestMultiplexing;
        local_offer.max_payload_size = vcsml_bridge::rpc::kDefaultMaxPayload;
        vcsml_bridge::rpc::NegotiatedProtocol expected{};
        if (vcsml_bridge::rpc::Negotiate(local_offer, host_offer, expected) ==
                vcsml_bridge::rpc::NegotiationSuccess) {
            std::vector<unsigned char> upgrade_response;
            if (!SendMessage(NegotiateRpcV2, &local_offer, sizeof(local_offer),
                    upgrade_response)) {
                StopRpcReader();
                CloseHandle(g_pipe);
                g_pipe = INVALID_HANDLE_VALUE;
                return 12;
            }
            if (upgrade_response.size() == sizeof(expected)) {
                vcsml_bridge::rpc::NegotiatedProtocol actual{};
                std::memcpy(&actual, upgrade_response.data(), sizeof(actual));
                if (std::memcmp(&actual, &expected, sizeof(actual)) != 0) {
                    StopRpcReader();
                    CloseHandle(g_pipe);
                    g_pipe = INVALID_HANDLE_VALUE;
                    return 12;
                }
                if (!StartRpcReader()) {
                    StopRpcReader();
                    CloseHandle(g_pipe);
                    g_pipe = INVALID_HANDLE_VALUE;
                    return 12;
                }
                g_rpc_features = actual.features;
                g_rpc_v2_active = true;
            } else if (upgrade_response.size() != sizeof(uint32_t)) {
                StopRpcReader();
                CloseHandle(g_pipe);
                g_pipe = INVALID_HANDLE_VALUE;
                return 12;
            }
        }
    }

    std::vector<unsigned char> ignored;
    const auto send_ready_error = [&ignored](uint32_t error) {
        return SendMessage(Ready, &error, sizeof(error), ignored);
    };

    bool has_bridge_exports = false;
    if (!ProbeBridgeExports(module_path, has_bridge_exports)) {
        send_ready_error(ERROR_PROC_NOT_FOUND);
        StopRpcReader();
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 13;
    }

    char game_root_buffer[32768] = {};
    if (!HostGetGameRoot(game_root_buffer,
            static_cast<uint32_t>(sizeof(game_root_buffer)))) {
        send_ready_error(ERROR_PATH_NOT_FOUND);
        StopRpcReader();
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 17;
    }
    g_game_root.assign(game_root_buffer);
    g_translation_directory = translation_directory;
    char windows_directory[MAX_PATH] = {};
    const UINT windows_directory_length =
        GetWindowsDirectoryA(windows_directory, MAX_PATH);
    if (windows_directory_length && windows_directory_length < MAX_PATH)
        g_windows_directory.assign(windows_directory, windows_directory_length);
    InitializeOriginalPathFunctions();

    if (!RegisterDllNotifications()) {
        send_ready_error(ERROR_PROC_NOT_FOUND);
        StopRpcReader();
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 18;
    }
    {
        const std::string module_load_path =
            vcsml_module_path::ExtendedLengthPathA(g_module_path);
        HostLogFormat("x86 bridge load stage: calling LoadLibraryExA for '%s'.",
            g_module_path.c_str());
        ScopedPendingTranslationDirectory pending(&g_translation_directory);
        SetLastError(ERROR_SUCCESS);
        g_module = LoadLibraryExA(
            module_load_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    if (!g_module) {
        const DWORD load_error = GetLastError();
        HostLogFormat("x86 bridge load stage failed: LoadLibraryExA returned NULL "
            "for '%s' (Win32 error %lu / 0x%08lX).",
            g_module_path.c_str(), static_cast<unsigned long>(load_error),
            static_cast<unsigned long>(load_error));
        UnregisterDllNotifications();
        send_ready_error(load_error);
        StopRpcReader();
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 14;
    }

    HostLogFormat("x86 bridge load stage succeeded: module '%s' mapped at %p; "
        "DllMain completed successfully.", g_module_path.c_str(),
        static_cast<void*>(g_module));

    // Patch the plugin and its game-root dependencies before bridge
    // initialization starts issuing Win32/CRT file operations.
    if (!PatchLoadedGameModules())
        HostLog("x86 bridge: could not enumerate game-root modules for path import patching.");

    auto initialize = reinterpret_cast<VCSML_BridgeInitializeFn>(
        FindBridgeExport(g_module, VCSML_BRIDGE_EXPORT_INITIALIZE));
    g_tick = reinterpret_cast<VCSML_BridgeTickFn>(
        FindBridgeExport(g_module, VCSML_BRIDGE_EXPORT_TICK));
    g_shutdown = reinterpret_cast<VCSML_BridgeShutdownFn>(
        FindBridgeExport(g_module, VCSML_BRIDGE_EXPORT_SHUTDOWN));

    VCSML_BridgeHostAPI host{};
    host.size = sizeof(host);
    host.abi_version = VCSML_BRIDGE_ABI_VERSION;
    host.log = &HostLog;
    host.read_game_file = &HostReadGameFile;
    host.get_game_root = &HostGetGameRoot;
    host.get_main_module_info = &HostGetMainModuleInfo;
    host.read_main_memory = &HostReadMainMemory;
    host.write_main_memory = &HostWriteMainMemory;
    host.get_module_path = &HostGetModulePath;
    host.read_module_file = &HostReadModuleFile;
    host.write_module_file = &HostWriteModuleFile;
    host.get_module_info = &HostGetModuleInfo;
    host.read_module_memory = &HostReadModuleMemory;
    host.write_module_memory = &HostWriteModuleMemory;
    host.query_process_memory = &HostQueryProcessMemory;
    host.read_process_memory = &HostReadProcessMemory;
    host.write_process_memory = &HostWriteProcessMemory;
    host.resolve_game_file_path = &HostResolveGameFilePath;
    if ((g_rpc_features & vcsml_bridge::rpc::FeatureCallbacks) != 0) {
        host.register_callback = &HostRegisterCallback;
        host.unregister_callback = &HostUnregisterCallback;
    }
    if ((g_rpc_features &
            vcsml_bridge::rpc::FeatureSemanticAdapters) != 0)
        host.invoke_service = &HostInvokeService;
    if ((g_rpc_features & vcsml_bridge::rpc::FeatureRemoteHooks) != 0) {
        host.register_hook = &HostRegisterHook;
        host.unregister_hook = &HostUnregisterHook;
    }

    const bool initialize_export_present = initialize != nullptr;
    const bool tick_export_present = g_tick != nullptr;
    const bool shutdown_export_present = g_shutdown != nullptr;
    HostLogFormat("x86 bridge ABI probe: initialize=%u tick=%u shutdown=%u; "
        "complete_abi=%u.", initialize_export_present ? 1u : 0u,
        tick_export_present ? 1u : 0u,
        shutdown_export_present ? 1u : 0u,
        has_bridge_exports ? 1u : 0u);

    bool initialize_called = false;
    int init_result = 0;
    if (!SetCurrentDirectoryA(translation_directory_path.c_str())) {
        const DWORD error = GetLastError();
        init_result = static_cast<int>(error ? error : ERROR_PATH_NOT_FOUND);
    } else {
        PatchLoadedGameModules();
        if (has_bridge_exports && initialize) {
            initialize_called = true;
            HostLogFormat("x86 bridge initialization stage: calling VCSML_BridgeInitialize "
                "for '%s'.", g_module_path.c_str());
            init_result = initialize(&host);
            HostLogFormat("x86 bridge initialization stage returned %d (0x%08lX) "
                "for '%s'.", init_result,
                static_cast<unsigned long>(static_cast<uint32_t>(init_result)),
                g_module_path.c_str());
        } else {
            // Ordinary legacy ASI/DLL modules keep their native x86 DllMain
            // lifecycle and Mod Loader path translation. They do not receive
            // engine callbacks unless a semantic VCSML adapter is present.
            HostLog("legacy x86 module loaded without VCSML exports; DllMain and path translation are active, but direct VCS engine access is unavailable.");
        }
    }
    const uint32_t ready_payload = static_cast<uint32_t>(init_result);
    if (!SendMessage(Ready, &ready_payload, sizeof(ready_payload), ignored) ||
        init_result != 0) {
        if (initialize_called)
            InvokeBridgeShutdown();
        UnregisterDllNotifications();
        RestoreAllImportPatches();
        if (!StopRpcReader()) {
            CloseHandle(g_pipe);
            g_pipe = INVALID_HANDLE_VALUE;
            return 19;
        }
        FreeLibrary(g_module);
        g_module = nullptr;
        g_rpc_v2_active = false;
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 15;
    }

    bool running = true;
    while (running) {
        if (InterlockedCompareExchange(&g_shutdown_requested, 0, 0) != 0)
            break;

        bool pipe_ok = true;
        bool shutdown_command = false;
        if (!g_rpc_v2_active) {
            AcquireSRWLockExclusive(&g_pipe_lock);
            if (InterlockedCompareExchange(&g_shutdown_requested, 0, 0) == 0) {
                DWORD available = 0;
                if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &available, nullptr)) {
                    pipe_ok = false;
                } else if (available >= sizeof(MessageHeader)) {
                    MessageHeader command{};
                    if (!ReadExact(g_pipe, &command, sizeof(command)) ||
                        command.magic != kMagic || command.version != kVersion ||
                        command.type != Shutdown || command.payload_size != 0) {
                        pipe_ok = false;
                    } else {
                        shutdown_command = true;
                    }
                }
            }
            ReleaseSRWLockExclusive(&g_pipe_lock);
        }

        if (!pipe_ok) break;
        if (shutdown_command) {
            InterlockedExchange(&g_shutdown_requested, 1);
            break;
        }
        if (InterlockedCompareExchange(&g_shutdown_requested, 0, 0) != 0)
            break;

        if (g_tick) g_tick();
        if (InterlockedCompareExchange(&g_shutdown_requested, 0, 0) != 0)
            break;
        Sleep(16);
    }

    InvokeBridgeShutdown();
    UnregisterDllNotifications();
    RestoreAllImportPatches();
    if (!StopRpcReader()) {
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        return 19;
    }
    if (g_module) FreeLibrary(g_module);
    g_module = nullptr;
    g_rpc_v2_active = false;
    CloseHandle(g_pipe);
    g_pipe = INVALID_HANDLE_VALUE;
    return 0;
}

} // namespace

int main() {
    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv_w) return 2;

    std::string pipe_name;
    std::string module_path;
    auto to_ansi = [](const wchar_t* value) {
        if (!value) return std::string();
        const int required = WideCharToMultiByte(CP_ACP, 0, value, -1, nullptr, 0, nullptr, nullptr);
        if (required <= 1) return std::string();
        std::string result(static_cast<size_t>(required), '\0');
        WideCharToMultiByte(CP_ACP, 0, value, -1, &result[0], required, nullptr, nullptr);
        result.resize(static_cast<size_t>(required - 1));
        return result;
    };

    for (int i = 1; i + 1 < argc; ++i) {
        const std::wstring arg = argv_w[i];
        if (arg == L"--pipe") pipe_name = to_ansi(argv_w[++i]);
        else if (arg == L"--module") module_path = to_ansi(argv_w[++i]);
    }
    LocalFree(argv_w);

    return Run(pipe_name.c_str(), module_path.c_str());
}
