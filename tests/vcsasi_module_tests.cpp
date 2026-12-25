#include "../plugins/vcs/std.vcsasi/vcsasi.cpp"

#include <cstring>
#include <cstdio>
#include <io.h>
#include <iostream>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void TestVLog(const char* format, va_list args) {
    std::fputs("[std.vcsasi] ", stderr);
    std::vfprintf(stderr, format ? format : "(null)", args);
    std::fputc('\n', stderr);
}

class ScopedBridgeDispatcherTestThread {
public:
    ~ScopedBridgeDispatcherTestThread() { Stop(); }

    bool Start() {
        ready_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ready_event_ || !stop_event_) return false;
        thread_ = CreateThread(nullptr, 0, &ThreadProc, this, 0, nullptr);
        if (!thread_) return false;
        if (WaitForSingleObject(ready_event_, 5000) != WAIT_OBJECT_0)
            return false;
        return InterlockedCompareExchange(&startup_status_, 0, 0) == 1;
    }

    void Stop() {
        if (thread_) {
            if (stop_event_) SetEvent(stop_event_);
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
            thread_ = nullptr;
        }
        if (ready_event_) {
            CloseHandle(ready_event_);
            ready_event_ = nullptr;
        }
        if (stop_event_) {
            CloseHandle(stop_event_);
            stop_event_ = nullptr;
        }
    }

private:
    static LRESULT CALLBACK WindowProc(
        HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        return DefWindowProcW(window, message, wparam, lparam);
    }

    static DWORD WINAPI ThreadProc(void* parameter) {
        auto* self = static_cast<ScopedBridgeDispatcherTestThread*>(parameter);
        if (!self) return ERROR_INVALID_PARAMETER;
        HINSTANCE instance = GetModuleHandleW(nullptr);
        const wchar_t class_name[] =
            L"MolidumLaderEntityDispatcherTestWindow";
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = &WindowProc;
        window_class.hInstance = instance;
        window_class.lpszClassName = class_name;
        const ATOM atom = RegisterClassExW(&window_class);
        const bool registered_here = atom != 0;
        if (!registered_here && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            InterlockedExchange(&self->startup_status_, -1);
            SetEvent(self->ready_event_);
            return ERROR_CLASS_ALREADY_EXISTS;
        }

        HWND window = CreateWindowExW(0, class_name, L"", 0,
            0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
        if (!window) {
            if (registered_here) UnregisterClassW(class_name, instance);
            InterlockedExchange(&self->startup_status_, -2);
            SetEvent(self->ready_event_);
            return GetLastError();
        }

        if (!g_engine_dispatcher.SetWindow(window) ||
            !g_engine_dispatcher.ConfirmRenderThread(GetCurrentThreadId())) {
            g_engine_dispatcher.ClearWindow(window);
            DestroyWindow(window);
            if (registered_here) UnregisterClassW(class_name, instance);
            InterlockedExchange(&self->startup_status_, -3);
            SetEvent(self->ready_event_);
            return ERROR_INVALID_STATE;
        }

        InterlockedExchange(&self->startup_status_, 1);
        SetEvent(self->ready_event_);
        while (WaitForSingleObject(self->stop_event_, 0) == WAIT_TIMEOUT) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            g_engine_dispatcher.Pump();
            Sleep(1);
        }
        g_engine_dispatcher.Pump();
        g_engine_dispatcher.ClearWindow(window);
        DestroyWindow(window);
        if (registered_here) UnregisterClassW(class_name, instance);
        return ERROR_SUCCESS;
    }

    HANDLE ready_event_ = nullptr;
    HANDLE stop_event_ = nullptr;
    HANDLE thread_ = nullptr;
    volatile LONG startup_status_ = 0;
};
 
alignas(16) std::uintptr_t g_bridge_test_entity_vtable[2]{};
alignas(16) std::uintptr_t g_bridge_test_vehicle_vtable[2]{};
alignas(16) std::uint8_t g_bridge_test_entity_object[0x70]{};
alignas(16) std::uint8_t g_bridge_test_vehicle_object[0x70]{};

void InitializeBridgeEntityTestFixtures() {
    using namespace modloader::vcs_x64;
    g_vcs_target_profile = TargetProfile{};
    g_vcs_target_profile.entity_vtable =
        reinterpret_cast<std::uintptr_t>(g_bridge_test_entity_vtable);
    g_vcs_target_profile.vehicle_vtable =
        reinterpret_cast<std::uintptr_t>(g_bridge_test_vehicle_vtable);

    const std::uintptr_t entity_vtable =
        reinterpret_cast<std::uintptr_t>(g_bridge_test_entity_vtable);
    const std::uintptr_t vehicle_vtable =
        reinterpret_cast<std::uintptr_t>(g_bridge_test_vehicle_vtable);
    std::memcpy(g_bridge_test_entity_object, &entity_vtable, sizeof(entity_vtable));
    std::memcpy(g_bridge_test_vehicle_object, &vehicle_vtable, sizeof(vehicle_vtable));
    const std::int16_t entity_model_index = 321;
    const std::int16_t vehicle_model_index = 654;
    std::memcpy(g_bridge_test_entity_object + kCEntityModelIndexOffset,
        &entity_model_index, sizeof(entity_model_index));
    std::memcpy(g_bridge_test_vehicle_object + kCEntityModelIndexOffset,
        &vehicle_model_index, sizeof(vehicle_model_index));

    const float basis_right[3] = {1.0f, 0.0f, 0.0f};
    const float basis_up[3] = {0.0f, 1.0f, 0.0f};
    const float basis_at[3] = {0.0f, 0.0f, 1.0f};
    const float position[3] = {12.5f, -34.25f, 56.75f};
    const auto initialize_matrix = [&](std::uint8_t* object) {
        std::uint8_t* placeable = object + kCEntityPlaceableOffset;
        std::memcpy(placeable + 0x00, basis_right, sizeof(basis_right));
        std::memcpy(placeable + 0x10, basis_up, sizeof(basis_up));
        std::memcpy(placeable + 0x20, basis_at, sizeof(basis_at));
        std::memcpy(placeable + kCMatrixPositionOffset,
            position, sizeof(position));
    };
    initialize_matrix(g_bridge_test_entity_object);
    initialize_matrix(g_bridge_test_vehicle_object);

    g_entity_registry.SetCaptureEnabled(true);
    Require(g_entity_registry.RegisterPending(
            g_bridge_test_entity_object, GetCurrentThreadId()),
        "Could not register the mock entity for bridge RPC tests.");
    Require(g_entity_registry.RegisterPending(
            g_bridge_test_vehicle_object, GetCurrentThreadId()),
        "Could not register the mock vehicle for bridge RPC tests.");
    Require(g_entity_registry.FinalizePending(
            g_vcs_target_profile, GetCurrentThreadId()) == 2,
        "Could not finalize both mock entities for bridge RPC tests.");
    InterlockedExchange(&g_vcs_target_profile_valid, 1);
}

void CleanupBridgeEntityTestFixtures() {
    using namespace modloader::vcs_x64;
    Require(g_entity_registry.Unregister(g_bridge_test_entity_object),
        "Could not unregister the mock entity after bridge RPC tests.");
    Require(g_entity_registry.Unregister(g_bridge_test_vehicle_object),
        "Could not unregister the mock vehicle after bridge RPC tests.");
    g_entity_registry.SetCaptureEnabled(false);
    g_entity_registry.ClearPending();
    InterlockedExchange(&g_vcs_target_profile_valid, 0);
    g_vcs_target_profile = TargetProfile{};
}

std::string CreatePeFixture(WORD machine, WORD optional_size, WORD optional_magic) {
    char temp_path[MAX_PATH] = {};
    char temp_file[MAX_PATH] = {};
    if (!GetTempPathA(MAX_PATH, temp_path) ||
        !GetTempFileNameA(temp_path, "vcs", 0, temp_file)) {
        throw std::runtime_error("Could not create a temporary PE fixture path.");
    }

    std::vector<unsigned char> bytes(512, 0);
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x80;
    std::memcpy(bytes.data(), &dos, sizeof(dos));

    const DWORD signature = IMAGE_NT_SIGNATURE;
    IMAGE_FILE_HEADER header{};
    header.Machine = machine;
    header.NumberOfSections = 1;
    header.SizeOfOptionalHeader = optional_size;
    header.Characteristics = IMAGE_FILE_DLL;

    std::memcpy(bytes.data() + dos.e_lfanew, &signature, sizeof(signature));
    std::memcpy(bytes.data() + dos.e_lfanew + sizeof(signature), &header, sizeof(header));
    std::memcpy(bytes.data() + dos.e_lfanew + sizeof(signature) + sizeof(header),
                &optional_magic, sizeof(optional_magic));

    HANDLE file = CreateFileA(temp_file, GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DeleteFileA(temp_file);
        throw std::runtime_error("Could not open a temporary PE fixture.");
    }

    DWORD written = 0;
    const BOOL okay = WriteFile(file, bytes.data(),
        static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
    if (!okay || written != bytes.size()) {
        DeleteFileA(temp_file);
        throw std::runtime_error("Could not write a temporary PE fixture.");
    }

    return temp_file;
}

void TestAmd64PeAccepted() {
    const std::string path = CreatePeFixture(
        IMAGE_FILE_MACHINE_AMD64,
        sizeof(IMAGE_OPTIONAL_HEADER64),
        IMAGE_NT_OPTIONAL_HDR64_MAGIC);

    WORD machine = 0;
    const bool accepted = IsAmd64PeImage(path, machine);
    DeleteFileA(path.c_str());

    Require(accepted, "A valid AMD64 PE32+ module was rejected.");
    Require(machine == IMAGE_FILE_MACHINE_AMD64,
        "The AMD64 machine type was not reported.");
}

void TestX86PeRejected() {
    const std::string path = CreatePeFixture(
        IMAGE_FILE_MACHINE_I386,
        sizeof(IMAGE_OPTIONAL_HEADER32),
        IMAGE_NT_OPTIONAL_HDR32_MAGIC);

    WORD machine = 0;
    const bool accepted = IsAmd64PeImage(path, machine);
    DeleteFileA(path.c_str());

    Require(!accepted, "A 32-bit x86 module was incorrectly accepted.");
    Require(machine == IMAGE_FILE_MACHINE_I386,
        "The rejected x86 machine type was not reported.");
}

void TestX86BridgeExportDetection(const char* bridge_sample_path) {
    Require(bridge_sample_path && bridge_sample_path[0],
        "The x86 bridge sample path was not supplied by the test runner.");
    const std::string plain_x86 = CreatePeFixture(
        IMAGE_FILE_MACHINE_I386,
        sizeof(IMAGE_OPTIONAL_HEADER32),
        IMAGE_NT_OPTIONAL_HDR32_MAGIC);
    Require(!HasX86BridgeExports(plain_x86),
        "A plain x86 PE fixture without bridge exports was incorrectly accepted.");
    DeleteFileA(plain_x86.c_str());

    Require(HasX86BridgeExports(bridge_sample_path),
        "The bridge-aware x86 sample DLL was not recognized by the PE export preflight.");
}

void TestGetBehaviourAcceptsLegacyX86WithoutBridge() {
    char temp_path[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0,
        "Could not obtain a temporary directory for the legacy x86 module test.");
    const std::string previous_root = g_game_root;
    g_game_root = temp_path;

    const std::string fixture_path = CreatePeFixture(
        IMAGE_FILE_MACHINE_I386,
        sizeof(IMAGE_OPTIONAL_HEADER32),
        IMAGE_NT_OPTIONAL_HDR32_MAGIC);
    const std::size_t extension = fixture_path.find_last_of('.');
    Require(extension != std::string::npos,
        "The temporary x86 PE fixture has no extension.");
    const std::string legacy_path = fixture_path.substr(0, extension) + ".asi";
    Require(MoveFileA(fixture_path.c_str(), legacy_path.c_str()) != FALSE,
        "Could not rename the x86 PE fixture to an ASI module path.");

    modloader_file_t file{};
    file.buffer = legacy_path.c_str();
    file.pos_eos = static_cast<std::uint8_t>(legacy_path.size());
    file.pos_filedir = static_cast<std::uint8_t>(
        legacy_path.find_last_of("\\/") + 1);
    file.hash = 0xA51A51A5u;
    file.size = 512;

    Require(GetBehaviour(nullptr, &file) == MODLOADER_BEHAVIOUR_YES,
        "A valid legacy x86 ASI without VCSML exports was not claimed by std.vcsasi.");
    Require(file.behaviour == (0xA51A51A5ull | kModuleBehaviourMask),
        "A legacy x86 ASI did not retain the original std.asi behaviour mask.");
    g_game_root = previous_root;
    DeleteFileA(legacy_path.c_str());
}

void TestX86PeAcceptedByBridgeClassifier() {
    const std::string path = CreatePeFixture(
        IMAGE_FILE_MACHINE_I386,
        sizeof(IMAGE_OPTIONAL_HEADER32),
        IMAGE_NT_OPTIONAL_HDR32_MAGIC);

    WORD machine = 0;
    const bool accepted = IsX86PeImage(path, machine);
    DeleteFileA(path.c_str());

    Require(accepted, "A valid x86 PE32 bridge module was rejected.");
    Require(machine == IMAGE_FILE_MACHINE_I386,
        "The x86 bridge classifier did not report IMAGE_FILE_MACHINE_I386.");
}

void TestMalformedOptionalHeaderRejected() {
    const std::string path = CreatePeFixture(
        IMAGE_FILE_MACHINE_AMD64, 0, IMAGE_NT_OPTIONAL_HDR64_MAGIC);

    WORD machine = 0;
    const bool accepted = IsAmd64PeImage(path, machine);
    DeleteFileA(path.c_str());

    Require(!accepted, "A PE with no optional header was incorrectly accepted.");
}

void TestCleoModuleBehaviour() {
    char temporary_root[MAX_PATH]{};
    Require(GetTempPathA(MAX_PATH, temporary_root) != 0,
        "Could not resolve a temporary game root for CLEO module tests.");
    const std::string previous_game_root = g_game_root;
    g_game_root = temporary_root;
    struct RestoreGameRoot {
        std::string previous;
        ~RestoreGameRoot() { g_game_root = previous; }
    } restore_game_root{previous_game_root};

    const auto make_module_file = [](const std::string& path, std::uint32_t hash) {
        modloader_file_t file{};
        file.buffer = path.c_str();
        file.pos_eos = static_cast<std::uint8_t>(path.size());
        file.pos_filedir = static_cast<std::uint8_t>(
            path.find_last_of("\\\\/") + 1);
        file.hash = hash;
        file.size = 512;
        return file;
    };

    // An x86 .cleo PE image remains unsupported until a compatible x86
    // CLEO runtime can execute it; the generic ASI worker is not a CLEO runtime.
    const std::string x86_fixture = CreatePeFixture(
        IMAGE_FILE_MACHINE_I386,
        sizeof(IMAGE_OPTIONAL_HEADER32),
        IMAGE_NT_OPTIONAL_HDR32_MAGIC);
    const std::size_t x86_extension = x86_fixture.find_last_of('.');
    Require(x86_extension != std::string::npos,
        "The x86 CLEO fixture has no extension.");
    const std::string x86_cleo = x86_fixture.substr(0, x86_extension) + ".cleo";
    Require(MoveFileA(x86_fixture.c_str(), x86_cleo.c_str()) != FALSE,
        "Could not rename the x86 PE fixture to a .cleo module.");
    modloader_file_t x86_file = make_module_file(x86_cleo, 0x87654321u);
    Require(GetBehaviour(nullptr, &x86_file) == MODLOADER_BEHAVIOUR_NO,
        "A conventional x86 .cleo module without bridge exports was incorrectly claimed.");
    DeleteFileA(x86_cleo.c_str());

    // Native x64 .cleo modules remain valid native module candidates.
    const std::string x64_fixture = CreatePeFixture(
        IMAGE_FILE_MACHINE_AMD64,
        sizeof(IMAGE_OPTIONAL_HEADER64),
        IMAGE_NT_OPTIONAL_HDR64_MAGIC);
    const std::size_t x64_extension = x64_fixture.find_last_of('.');
    Require(x64_extension != std::string::npos,
        "The x64 CLEO fixture has no extension.");
    const std::string x64_cleo = x64_fixture.substr(0, x64_extension) + ".cleo";
    Require(MoveFileA(x64_fixture.c_str(), x64_cleo.c_str()) != FALSE,
        "Could not rename the x64 PE fixture to a .cleo module.");
    modloader_file_t x64_file = make_module_file(x64_cleo, 0x87654321u);
    Require(GetBehaviour(nullptr, &x64_file) == MODLOADER_BEHAVIOUR_YES,
        "A valid native x64 .cleo module was not claimed by std.vcsasi.");
    Require(x64_file.behaviour == (0x87654321ull | kModuleBehaviourMask),
        "A native x64 .cleo module did not use the original std.asi module behaviour mask.");
    DeleteFileA(x64_cleo.c_str());

}



void TestCleoScriptRegistrationAndTranslation() {
    char temp_path[MAX_PATH]{};
    char unique_path[MAX_PATH]{};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "clo", 0, unique_path) != 0,
        "Could not allocate a unique CLEO script test directory.");
    DeleteFileA(unique_path);
    Require(CreateDirectoryA(unique_path, nullptr) != FALSE,
        "Could not create the CLEO script test directory.");

    const std::string previous_root = g_game_root;
    g_game_root = NormalizeRoot(unique_path);
    struct RestoreGameRoot {
        std::string previous;
        ~RestoreGameRoot() { g_game_root = previous; }
    } restore_game_root{previous_root};

    const std::string modloader_dir = g_game_root + "modloader";
    const std::string mods_dir = modloader_dir + "\\mods";
    const std::string pack_dir = mods_dir + "\\cleo-pack";
    const std::string scripts_dir = pack_dir + "\\scripts";
    const std::string cleo_dir = pack_dir + "\\CLEO";
    const std::string nested_cleo_dir = cleo_dir + "\\subfolder";
    Require(CreateDirectoryA(modloader_dir.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(mods_dir.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(pack_dir.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(scripts_dir.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(cleo_dir.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(nested_cleo_dir.c_str(), nullptr) != FALSE,
        "Could not create the CLEO script fixture directory hierarchy.");

    const std::string script_path = scripts_dir + "\\example.cs";
    const std::string resource_path = scripts_dir + "\\support.ini";
    const std::string mission_path = nested_cleo_dir + "\\mission.cs";
    const std::string custom_mission_path = pack_dir + "\\custom.cm";
    const auto write_fixture = [](const std::string& path) {
        HANDLE output = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output == INVALID_HANDLE_VALUE) return false;
        const char byte = 'x';
        DWORD written = 0;
        const BOOL okay = WriteFile(output, &byte, 1, &written, nullptr);
        CloseHandle(output);
        return okay != FALSE && written == 1;
    };
    Require(write_fixture(script_path) && write_fixture(resource_path) &&
        write_fixture(mission_path) && write_fixture(custom_mission_path),
        "Could not create the CLEO script/resource fixture files.");

    char version = 0;
    Require(GetCleoScriptVersionFromExtension("scripts\\example.cs", version) && version == 0,
        "The unversioned .cs script extension was not recognized.");
    for (char expected : {'3', '4', '5'}) {
        const std::string extension = std::string("cs") + expected;
        Require(GetCleoScriptVersionFromExtension("scripts\\example." + extension, version) &&
                version == expected,
            "A versioned CLEO script extension was not mapped to its original compatibility version.");
    }
    Require(IsCleoScriptExtension("missions\\custom.cm"),
        "The original .cm custom-mission extension was not recognized.");

    modloader_file_t script_file{};
    script_file.buffer = "modloader\\mods\\cleo-pack\\scripts\\example.cs";
    script_file.pos_eos = static_cast<std::uint8_t>(std::strlen(script_file.buffer));
    script_file.pos_filedir = static_cast<std::uint8_t>(
        std::strlen("modloader\\mods\\cleo-pack\\"));
    script_file.hash = 0x87654321u;
    script_file.size = 1;
    Require(GetBehaviour(nullptr, &script_file) == MODLOADER_BEHAVIOUR_YES &&
            script_file.behaviour == (0x87654321ull | kCleoScriptBehaviourMask),
        "A .cs script was not classified using the original std.asi script behaviour flag.");
    Require(InstallFile(nullptr, &script_file) == 0 && g_cleo_scripts.size() == 1,
        "The CLEO script was not retained in the separate script registry.");
    Require(g_cleo_scripts.front().version == 0 && !g_cleo_scripts.front().is_mission &&
            _stricmp(g_cleo_scripts.front().translation_directory.c_str(), scripts_dir.c_str()) == 0,
        "The ordinary CLEO script metadata or module-local translation directory is incorrect.");

    ModulePathContext cleo_context{};
    cleo_context.game_root = g_game_root;
    cleo_context.translation_directory = g_game_root;
    cleo_context.cleo_module = true;
    std::string translated_resource;
    Require(ResolveExistingPathA(&cleo_context, "support.ini", translated_resource) &&
            _stricmp(translated_resource.c_str(), resource_path.c_str()) == 0,
        "A CLEO caller did not search registered script directories before ASI directories.");

    modloader_file_t mission_file{};
    mission_file.buffer = "modloader\\mods\\cleo-pack\\CLEO\\subfolder\\mission.cs";
    mission_file.pos_eos = static_cast<std::uint8_t>(std::strlen(mission_file.buffer));
    mission_file.pos_filedir = static_cast<std::uint8_t>(
        std::strlen("modloader\\mods\\cleo-pack\\"));
    mission_file.hash = 0x87654322u;
    Require(GetBehaviour(nullptr, &mission_file) == MODLOADER_BEHAVIOUR_YES,
        "A nested CLEO mission script was not accepted as a script resource.");
    CleoScriptInfo mission_info;
    Require(BuildCleoScriptInfo(&mission_file,
                "CLEO\\subfolder\\mission.cs", mission_info) &&
            mission_info.is_mission &&
            _stricmp(mission_info.translation_directory.c_str(), pack_dir.c_str()) == 0,
        "A script nested below the CLEO folder was not classified as a mission/resource.");

    modloader_file_t custom_mission_file{};
    custom_mission_file.buffer = "modloader\\mods\\cleo-pack\\custom.cm";
    custom_mission_file.pos_eos = static_cast<std::uint8_t>(std::strlen(custom_mission_file.buffer));
    custom_mission_file.pos_filedir = static_cast<std::uint8_t>(
        std::strlen("modloader\\mods\\cleo-pack\\"));
    custom_mission_file.hash = 0x87654323u;
    Require(GetBehaviour(nullptr, &custom_mission_file) == MODLOADER_BEHAVIOUR_YES,
        "A .cm custom mission was not accepted as a script resource.");
    CleoScriptInfo custom_mission_info;
    Require(BuildCleoScriptInfo(&custom_mission_file,
                "custom.cm", custom_mission_info) && custom_mission_info.is_mission,
        "A .cm custom mission was not marked as a mission.");

    Require(UninstallFile(nullptr, &script_file) == 0 && g_cleo_scripts.empty(),
        "Uninstalling a CLEO script did not remove its path-translation entry.");

    DeleteFileA(script_path.c_str());
    DeleteFileA(resource_path.c_str());
    DeleteFileA(mission_path.c_str());
    DeleteFileA(custom_mission_path.c_str());
    RemoveDirectoryA(nested_cleo_dir.c_str());
    RemoveDirectoryA(cleo_dir.c_str());
    RemoveDirectoryA(scripts_dir.c_str());
    RemoveDirectoryA(pack_dir.c_str());
    RemoveDirectoryA(mods_dir.c_str());
    RemoveDirectoryA(modloader_dir.c_str());
    RemoveDirectoryA(unique_path);
}



void TestCleoRuntimeDiscovery(const char* parent_fixture) {
    Require(parent_fixture && parent_fixture[0],
        "The parent fixture path is required for CLEO runtime discovery tests.");
    char temp_path[MAX_PATH]{};
    char unique_path[MAX_PATH]{};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "clr", 0, unique_path) != 0,
        "Could not allocate a unique CLEO runtime test directory.");
    DeleteFileA(unique_path);
    Require(CreateDirectoryA(unique_path, nullptr) != FALSE,
        "Could not create the CLEO runtime test directory.");
    const std::string previous_root = g_game_root;
    g_game_root = NormalizeRoot(unique_path);
    struct RestoreGameRoot {
        std::string previous;
        ~RestoreGameRoot() { g_game_root = previous; }
    } restore_game_root{previous_root};

    const std::string runtime_path = g_game_root + "CLEO.asi";
    const std::string plugin_path = g_game_root + "sample.cleo";
    const std::string cleo_folder = g_game_root + "CLEO";
    Require(CreateDirectoryA(cleo_folder.c_str(), nullptr) != FALSE &&
        CopyFileA(parent_fixture, runtime_path.c_str(), FALSE) != FALSE &&
        CopyFileA(parent_fixture, plugin_path.c_str(), FALSE) != FALSE,
        "Could not create the CLEO runtime/module fixture files.");
    Require(RegisterCleoModuleNotifications(),
        "Could not register the persistent CLEO module-load notification.");
    InterlockedExchange(&g_cleo_scan_pending, 0);
    HMODULE runtime = LoadLibraryA(runtime_path.c_str());
    Require(runtime != nullptr,
        "Could not load the x64 fixture under the CLEO.asi runtime name.");
    HMODULE plugin = LoadLibraryA(plugin_path.c_str());
    Require(plugin != nullptr,
        "Could not load the x64 fixture under the .cleo plugin name.");
    Require(InterlockedCompareExchange(&g_cleo_scan_pending, 0, 0) != 0,
        "The DLL notification did not flag the newly loaded CLEO runtime/module.");

    Update(nullptr);
    Require(g_cleo_runtime_available != 0 && g_cleo_runtime_module == runtime &&
            g_cleo_runtime_context && g_cleo_runtime_context->cleo_module,
        "The original LocateCleo runtime discovery did not register the loaded CLEO.asi module.");
    Require(g_cleo_runtime_version == 0 && g_cleo_has_no_folder == 0,
        "CLEO runtime version fallback or CLEO folder detection is incorrect.");
    const auto plugin_context = std::find_if(
        g_external_cleo_contexts.begin(), g_external_cleo_contexts.end(),
        [plugin](const ModulePathContext* context) {
            return context && context->module == plugin && context->cleo_module;
        });
    Require(plugin_context != g_external_cleo_contexts.end(),
        "The original ModulesWalk equivalent did not register an already-loaded .cleo module.");

    Require(UnregisterCleoModuleNotifications(),
        "Could not unregister the persistent CLEO module-load notification.");
    CleanupExternalCleoContexts();
    Require(FreeLibrary(plugin) != FALSE && FreeLibrary(runtime) != FALSE,
        "Could not unload the CLEO runtime/module fixtures after restoring their imports.");
    DeleteFileA(runtime_path.c_str());
    DeleteFileA(plugin_path.c_str());
    RemoveDirectoryA(cleo_folder.c_str());
    RemoveDirectoryA(unique_path);
}

void TestLoadLibraryFallbackPathRules() {
    char temp_path[MAX_PATH] = {};
    char temp_name[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "vcs", 0, temp_name) != 0,
        "Could not allocate a LoadLibrary fallback test directory.");
    DeleteFileA(temp_name);
    Require(CreateDirectoryA(temp_name, nullptr) != FALSE,
        "Could not create the LoadLibrary fallback test directory.");

    std::string root = temp_name;
    root.push_back('\\');
    const std::string module_directory = root + "mods\\sample";
    Require(CreateDirectoryA((root + "mods").c_str(), nullptr) != FALSE &&
        CreateDirectoryA(module_directory.c_str(), nullptr) != FALSE,
        "Could not create the LoadLibrary module translation directory.");

    const std::string absolute_existing = root + "existing.dll";
    const std::string module_existing = module_directory + "\\existing.dll";
    {
        std::ofstream output(absolute_existing, std::ios::binary);
        output << "game-root";
        Require(output.good(), "Could not write the existing absolute DLL fixture.");
    }
    {
        std::ofstream output(module_existing, std::ios::binary);
        output << "module-copy";
        Require(output.good(), "Could not write the module absolute DLL fixture.");
    }

    char previous_directory[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(previous_directory)), previous_directory);
    Require(previous_length != 0 && previous_length < sizeof(previous_directory) &&
        SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not set the LoadLibrary fallback test game root.");

    ModulePathContext context{};
    context.game_root = root;
    context.translation_directory = module_directory;
    InterlockedExchange(&context.loading, 0);

    std::string resolved;
    Require(!ResolveLoadLibraryFallbackA(&context, absolute_existing.c_str(), resolved),
        "An existing absolute DLL path was incorrectly redirected to a mod copy.");
    Require(ResolveLoadLibraryFallbackA(&context, "relative-missing.dll", resolved) &&
        resolved == module_directory + "\\relative-missing.dll",
        "A relative LoadLibrary path was not translated after the original lookup failed.");

    const std::string absolute_missing = root + "missing.dll";
    Require(ResolveLoadLibraryFallbackA(&context, absolute_missing.c_str(), resolved) &&
        resolved == module_directory + "\\missing.dll",
        "A missing absolute game-root DLL path was not translated to the module directory.");

    std::wstring wide_existing;
    Require(vcsml_module_path::ToWide(absolute_existing, wide_existing),
        "Could not convert the existing absolute DLL path.");
    std::wstring wide_resolved;
    Require(!ResolveLoadLibraryFallbackW(&context, wide_existing.c_str(), wide_resolved),
        "Wide existing absolute DLL path was incorrectly redirected to a mod copy.");
    std::wstring wide_missing;
    Require(vcsml_module_path::ToWide(absolute_missing, wide_missing) &&
        ResolveLoadLibraryFallbackW(&context, wide_missing.c_str(), wide_resolved),
        "Wide missing absolute DLL path was not translated.");
    std::wstring expected_wide;
    Require(vcsml_module_path::ToWide(module_directory + "\\missing.dll", expected_wide) &&
        _wcsicmp(wide_resolved.c_str(), expected_wide.c_str()) == 0,
        "Wide absolute DLL fallback resolved to the wrong module path.");

    InterlockedExchange(&context.loading, 1);
    Require(!ResolveLoadLibraryFallbackA(&context, "relative-missing.dll", resolved),
        "Relative LoadLibrary paths were translated while the module was still loading.");
    Require(ResolveLoadLibraryFallbackA(&context, absolute_missing.c_str(), resolved),
        "An absolute missing path was incorrectly blocked during module loading.");

    SetCurrentDirectoryA(previous_directory);
    DeleteFileA(absolute_existing.c_str());
    DeleteFileA(module_existing.c_str());
    RemoveDirectoryA(module_directory.c_str());
    RemoveDirectoryA((root + "mods").c_str());
    RemoveDirectoryA(root.c_str());
}

void TestMainExecutableOrderedPathFallback() {
    char temp_path[MAX_PATH] = {};
    char temp_name[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "vcs", 0, temp_name) != 0,
        "Could not allocate the main-executable path fallback fixture.");
    DeleteFileA(temp_name);
    Require(CreateDirectoryA(temp_name, nullptr) != FALSE,
        "Could not create the main-executable path fallback fixture.");

    const std::string root = std::string(temp_name) + "\\";
    const std::string mods = root + "mods";
    const std::string first = mods + "\\first";
    const std::string second = mods + "\\second";
    Require(CreateDirectoryA(mods.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(first.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(second.c_str(), nullptr) != FALSE,
        "Could not create the main-executable mod search directories.");

    const auto write_file = [](const std::string& path, const char* contents) {
        std::ofstream output(path, std::ios::binary);
        output << contents;
        Require(output.good(), "Could not write a main-executable path fallback fixture.");
    };
    write_file(root + "root-first.txt", "game-root");
    write_file(first + "\\root-first.txt", "first-mod");
    write_file(second + "\\root-first.txt", "second-mod");
    write_file(first + "\\shared.ini", "first-priority");
    write_file(second + "\\shared.ini", "second-priority");

    char previous_directory[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(previous_directory)), previous_directory);
    Require(previous_length != 0 && previous_length < sizeof(previous_directory) &&
        SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not set the main-executable fallback fixture as the current directory.");

    ModulePathContext context{};
    context.main_executable = true;
    context.game_root = root;
    context.translation_directory = root;
    InterlockedExchange(&context.loading, 0);

    const std::string first_identity = "test-main-exe-first";
    const std::string second_identity = "test-main-exe-second";
    Require(RegisterAsiSearchDirectory(first_identity, first) &&
        RegisterAsiSearchDirectory(second_identity, second),
        "Could not register the ordered ASI resource-search directories.");

    std::string resolved;
    Require(ResolveExistingPathA(&context, "root-first.txt", resolved) &&
        resolved == root + "root-first.txt",
        "Main-executable fallback did not prefer a file in the game root.");
    Require(ResolveExistingPathA(&context, "shared.ini", resolved) &&
        resolved == first + "\\shared.ini",
        "Main-executable fallback did not prefer the first loaded ASI directory.");

    std::wstring wide_resolved;
    Require(ResolveExistingPathW(&context, L"shared.ini", wide_resolved),
        "Wide main-executable fallback did not find an ASI resource.");
    std::wstring expected_wide;
    Require(vcsml_module_path::ToWide(first + "\\shared.ini", expected_wide) &&
        _wcsicmp(wide_resolved.c_str(), expected_wide.c_str()) == 0,
        "Wide main-executable fallback did not preserve the ASI search order.");

    UnregisterAsiSearchDirectory(first_identity);
    Require(ResolveExistingPathA(&context, "shared.ini", resolved) &&
        resolved == second + "\\shared.ini",
        "Removing the first ASI directory did not expose the next loaded override.");
    UnregisterAsiSearchDirectory(second_identity);

    SetCurrentDirectoryA(previous_directory);
    DeleteFileA((root + "root-first.txt").c_str());
    DeleteFileA((first + "\\root-first.txt").c_str());
    DeleteFileA((second + "\\root-first.txt").c_str());
    DeleteFileA((first + "\\shared.ini").c_str());
    DeleteFileA((second + "\\shared.ini").c_str());
    RemoveDirectoryA(first.c_str());
    RemoveDirectoryA(second.c_str());
    RemoveDirectoryA(mods.c_str());
    RemoveDirectoryA(root.c_str());
}

void TestLoadLibraryOriginalPathPrecedesModFallback() {
    const char original_path[] = "plugins\\helper.dll";
    const char fallback_path[] = "mods\\sample\\helper.dll";
    HMODULE expected_module = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(1));

    int load_calls = 0;
    int resolve_calls = 0;
    HMODULE loaded = LoadLibraryWithPathFallback<LPCSTR>(original_path,
        [&](LPCSTR path) -> HMODULE {
            ++load_calls;
            Require(path == original_path,
                "The original LoadLibrary path was not attempted first.");
            return expected_module;
        },
        [&](LPCSTR& fallback) {
            ++resolve_calls;
            fallback = fallback_path;
            return true;
        });
    Require(loaded == expected_module && load_calls == 1 && resolve_calls == 0,
        "A successful original LoadLibrary lookup incorrectly preferred or attempted a mod fallback.");

    load_calls = 0;
    resolve_calls = 0;
    loaded = LoadLibraryWithPathFallback<LPCSTR>(original_path,
        [&](LPCSTR path) -> HMODULE {
            ++load_calls;
            if (load_calls == 1) {
                Require(path == original_path,
                    "The original LoadLibrary path was not attempted before fallback.");
                SetLastError(ERROR_MOD_NOT_FOUND);
                return nullptr;
            }
            Require(path == fallback_path,
                "The translated mod-folder path was not used after the original lookup failed.");
            return expected_module;
        },
        [&](LPCSTR& fallback) {
            ++resolve_calls;
            fallback = fallback_path;
            return true;
        });
    Require(loaded == expected_module && load_calls == 2 && resolve_calls == 1,
        "LoadLibrary did not retry the translated mod path after the original lookup failed.");

    load_calls = 0;
    loaded = LoadLibraryWithPathFallback<LPCSTR>(original_path,
        [&](LPCSTR path) -> HMODULE {
            ++load_calls;
            Require(path == original_path,
                "LoadLibrary changed the original path when no translation was available.");
            SetLastError(load_calls == 1 ? ERROR_MOD_NOT_FOUND : ERROR_FILE_NOT_FOUND);
            return nullptr;
        },
        [&](LPCSTR&) { return false; });
    Require(loaded == nullptr && load_calls == 2 &&
        GetLastError() == ERROR_FILE_NOT_FOUND,
        "LoadLibrary did not repeat the original call when path translation was unavailable.");

    load_calls = 0;
    resolve_calls = 0;
    loaded = LoadLibraryWithPathFallback<LPCSTR>(nullptr,
        [&](LPCSTR path) -> HMODULE {
            ++load_calls;
            Require(path == nullptr, "A null LoadLibrary path was changed.");
            return expected_module;
        },
        [&](LPCSTR&) {
            ++resolve_calls;
            return false;
        });
    Require(loaded == expected_module && load_calls == 1 && resolve_calls == 0,
        "LoadLibrary(NULL) was not passed through exactly once.");
}

void TestOriginalD3D9ProxyDuplicateSemantics() {
    Require(!ShouldRejectDuplicateModuleName("d3d9.dll") &&
        !ShouldRejectDuplicateModuleName("D3D9.DLL"),
        "The original std.asi Direct3D 9 proxy duplicate-load exception was lost.");
    Require(ShouldRejectDuplicateModuleName("visual.asi") &&
        ShouldRejectDuplicateModuleName("helper.dll"),
        "The Direct3D 9 exception incorrectly disabled ordinary duplicate-module checks.");
}

void TestVcsPluginDllRecognition(
    const char* api_v2_path, const char* api_v3_path,
    const char* ordinary_dependency_path) {
    Require(api_v2_path && api_v2_path[0] &&
        api_v3_path && api_v3_path[0] &&
        ordinary_dependency_path && ordinary_dependency_path[0],
        "The VCS plugin DLL fixture paths were not supplied.");

    Require(HasVcsPluginInitExport(api_v2_path),
        "The API v2 DLL export preflight did not find VCSPLUGIN_Init.");
    Require(HasVcsPluginInitExport(api_v3_path),
        "The API v3 DLL export preflight did not find VCSPLUGIN_Init.");
    Require(!HasVcsPluginInitExport(ordinary_dependency_path),
        "An ordinary dependency DLL was incorrectly classified as a VCS plugin.");

    const std::string previous_game_root = g_game_root;
    char current_directory[MAX_PATH] = {};
    const DWORD current_directory_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(current_directory)), current_directory);
    Require(current_directory_length != 0 &&
        current_directory_length < sizeof(current_directory),
        "Could not obtain the game root for VCS plugin behaviour tests.");
    g_game_root = NormalizeRoot(current_directory);

    const auto behaviour_for_path = [](const char* path) {
        char absolute_path[MAX_PATH] = {};
        const DWORD length = GetFullPathNameA(path, MAX_PATH, absolute_path, nullptr);
        Require(length != 0 && length < MAX_PATH,
            "Could not normalize a VCS plugin DLL fixture path.");
        modloader_file_t file{};
        file.buffer = absolute_path;
        file.pos_eos = static_cast<std::uint8_t>(length);
        const char* separator = std::strrchr(absolute_path, '\\');
        const char* alternate = std::strrchr(absolute_path, '/');
        if (!separator || (alternate && alternate > separator)) separator = alternate;
        Require(separator != nullptr, "The absolute DLL fixture path has no directory separator.");
        file.pos_filedir = static_cast<std::uint8_t>(separator + 1 - absolute_path);
        file.hash = 0xA51A51A5u;
        file.size = 1024;
        return GetBehaviour(nullptr, &file);
    };

    Require(behaviour_for_path(api_v2_path) == MODLOADER_BEHAVIOUR_YES,
        "A native x64 API v2 plugin DLL was not claimed by std.vcsasi.");
    Require(behaviour_for_path(api_v3_path) == MODLOADER_BEHAVIOUR_YES,
        "A native x64 API v3 plugin DLL was not claimed by std.vcsasi.");
    Require(behaviour_for_path(ordinary_dependency_path) == MODLOADER_BEHAVIOUR_NO,
        "An ordinary x64 dependency DLL was incorrectly claimed by std.vcsasi.");
    g_game_root = previous_game_root;
}

void TestVcsPluginApiVersionSelection(
    const char* api_v2_path, const char* api_v3_path,
    const char* sidecar_test_module_path) {
    HMODULE api_v2 = LoadLibraryA(api_v2_path);
    Require(api_v2 != nullptr, "Could not load the legacy API v2 fixture.");
    const std::string api_v2_sidecar =
        std::string(api_v2_path) + ".vcsplugin.ini";
    Require(WritePrivateProfileStringA("VCSPLUGIN", "ApiVersion", "2",
        api_v2_sidecar.c_str()) != FALSE,
        "Could not create the legacy API v2 sidecar.");
    Require(GetVcsPluginApiVersion(api_v2, api_v2_path) == VCSPLUGIN_API_V2,
        "The sidecar did not select API v2 for a legacy plugin without a query export.");
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, api_v2_sidecar.c_str());
    DeleteFileA(api_v2_sidecar.c_str());
    FreeLibrary(api_v2);

    HMODULE api_v3 = LoadLibraryA(api_v3_path);
    Require(api_v3 != nullptr, "Could not load API v3 version-query fixture.");
    Require(GetVcsPluginApiVersion(api_v3, api_v3_path) == VCSPLUGIN_API_V3,
        "The optional API version export did not select API v3.");
    FreeLibrary(api_v3);

    HMODULE legacy = LoadLibraryA(sidecar_test_module_path);
    Require(legacy != nullptr, "Could not load the API version default test module.");
    Require(GetVcsPluginApiVersion(legacy, sidecar_test_module_path) == VCSPLUGIN_API_V3,
        "The documented default API v3 selection was not applied when no query or sidecar exists.");
    FreeLibrary(legacy);
}

void TestVcsPluginCandidateCountUpdatesExistingContexts() {
    const std::size_t previous_module_count = g_loaded_modules.size();
    const std::uint32_t previous_candidate_count = GetVcsPluginCandidateCount();
    const std::uint32_t loaded_count = static_cast<std::uint32_t>(
        InterlockedCompareExchange(&g_vcs_plugin_loaded_count, 0, 0));

    ModulePathContext api_v2_context{};
    api_v2_context.vcs_plugin_context.struct_size = sizeof(VCSPLUGIN_Context);
    api_v2_context.vcs_plugin_context.api_version = VCSPLUGIN_API_V2;
    api_v2_context.vcs_plugin_context.mods_loaded = loaded_count;
    api_v2_context.vcs_plugin_context.mods_total =
        (std::max)(previous_candidate_count, loaded_count);

    ModulePathContext api_v3_context{};
    api_v3_context.vcs_plugin_context.struct_size = sizeof(VCSPLUGIN_Context);
    api_v3_context.vcs_plugin_context.api_version = VCSPLUGIN_API_V3;
    api_v3_context.vcs_plugin_context.mods_loaded = loaded_count;
    api_v3_context.vcs_plugin_context.mods_total =
        (std::max)(previous_candidate_count, loaded_count);

    g_loaded_modules.push_back(LoadedModule{
        "dynamic-total-test-api-v2", nullptr, &api_v2_context, true, true});
    g_loaded_modules.push_back(LoadedModule{
        "dynamic-total-test-api-v3", nullptr, &api_v3_context, true, true});

    const std::string candidate =
        "__vcsml_dynamic_candidate_count_test_" +
        std::to_string(GetCurrentProcessId()) + ".dll";
    RecordVcsPluginCandidate(candidate);

    const std::uint32_t new_candidate_count = GetVcsPluginCandidateCount();
    const std::uint32_t minimum_total =
        loaded_count == (std::numeric_limits<std::uint32_t>::max)()
            ? loaded_count : loaded_count + 1;
    const std::uint32_t expected_total =
        (std::max)(new_candidate_count, minimum_total);
    Require(api_v2_context.vcs_plugin_context.mods_total == expected_total,
        "A newly discovered VCSPLUGIN candidate did not update an existing API v2 context.");
    Require(api_v3_context.vcs_plugin_context.mods_total == expected_total,
        "A newly discovered VCSPLUGIN candidate did not update an existing API v3 context.");

    g_loaded_modules.resize(previous_module_count);
    AcquireSRWLockExclusive(&g_vcs_plugin_candidates_lock);
    if (g_vcs_plugin_candidates.size() > previous_candidate_count)
        g_vcs_plugin_candidates.resize(previous_candidate_count);
    ReleaseSRWLockExclusive(&g_vcs_plugin_candidates_lock);
}

void PrepareVcsPluginTestPathContext(
    ModulePathContext& context, const std::string& module_path) {
    char current_directory[MAX_PATH] = {};
    const DWORD length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(current_directory)), current_directory);
    Require(length != 0 && length < sizeof(current_directory),
        "Could not obtain the current directory for VCSPLUGIN worker tests.");

    g_game_root = NormalizeRoot(current_directory);
    context.game_root = g_game_root;
    context.module_name = LowerAscii(GetFileName(module_path));
    context.translation_directory = GetParentDirectory(module_path);
    std::wstring wide_root;
    std::wstring wide_module_path;
    Require(vcsml_module_path::ToWide(g_game_root, wide_root) &&
        vcsml_module_path::FullPathW(wide_root, context.game_root_wide),
        "Could not normalize the VCSPLUGIN test game root.");
    Require(vcsml_module_path::ToWide(module_path, wide_module_path) &&
        vcsml_module_path::FullPathW(wide_module_path, context.full_path_wide),
        "Could not normalize a VCSPLUGIN fixture path.");
    context.patches.reserve(4096);
    RegisterModulePathContext(&context);
}

void TestVcsPluginApiInitialization(
    const char* api_v2_path, const char* api_v3_path) {
    Require(PinStdVcsasiUntilProcessExit(),
        "The native VCS ASI host could not pin itself for API plugin lifetime.");

    const std::string previous_game_root = g_game_root;
    const std::string api_v2_sidecar =
        std::string(api_v2_path) + ".vcsplugin.ini";
    Require(WritePrivateProfileStringA("VCSPLUGIN", "ApiVersion", "2",
        api_v2_sidecar.c_str()) != FALSE,
        "Could not create the API v2 initialization sidecar.");

    ModulePathContext context_v2{};
    PrepareVcsPluginTestPathContext(context_v2, api_v2_path);
    HMODULE api_v2 = nullptr;
    bool initialized_v2 = false;
    DWORD v2_load_error = ERROR_SUCCESS;
    Require(LoadVcsPluginModuleOnWorker(&context_v2, api_v2_path,
            api_v2, initialized_v2, v2_load_error) && initialized_v2,
        "The API v2 void initializer did not complete on the VCSPLUGIN loader thread.");
    InterlockedExchange(&context_v2.loading, 0);
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, api_v2_sidecar.c_str());
    DeleteFileA(api_v2_sidecar.c_str());

    using GetStateFn = int (__cdecl*)(VCSPLUGIN_Context*);
    using GetThreadIdFn = DWORD (__cdecl*)();
    auto get_v2_state = reinterpret_cast<GetStateFn>(
        GetProcAddress(api_v2, "VCSPLUGIN_TestGetState"));
    auto get_v2_thread_id = reinterpret_cast<GetThreadIdFn>(
        GetProcAddress(api_v2, "VCSPLUGIN_TestGetThreadId"));
    Require(get_v2_state != nullptr && get_v2_thread_id != nullptr,
        "The API v2 fixture state or thread-id export is missing.");
    VCSPLUGIN_Context observed_v2{};
    Require(get_v2_state(&observed_v2) != 0,
        "The API v2 fixture did not record its initialization context.");
    const DWORD v2_thread_id = get_v2_thread_id();
    Require(v2_thread_id != 0 && v2_thread_id != GetCurrentThreadId(),
        "The API v2 initializer did not execute on the dedicated VCSPLUGIN loader thread.");
    Require(observed_v2.api_version == VCSPLUGIN_API_V2 &&
        observed_v2.struct_size == sizeof(VCSPLUGIN_Context) &&
        observed_v2.module == GetModuleHandleA(nullptr) &&
        observed_v2.base == reinterpret_cast<std::uintptr_t>(observed_v2.module) &&
        observed_v2.image_size != 0 && observed_v2.binary_hash != 0 &&
        observed_v2.mods_total >= 2,
        "The API v2 fixture received an incomplete or incorrect live game context.");
    RestoreModulePathImports(&context_v2);
    UnregisterModulePathContext(&context_v2);
    FreeLibrary(api_v2);

    // A failed module load must complete its request without terminating or
    // replacing the shared loader thread used by later API modules.
    const std::string missing_path = std::string(api_v2_path) + ".missing";
    ModulePathContext missing_context{};
    PrepareVcsPluginTestPathContext(missing_context, missing_path);
    HMODULE missing_module = nullptr;
    bool missing_initialized = false;
    DWORD missing_load_error = ERROR_SUCCESS;
    Require(!LoadVcsPluginModuleOnWorker(&missing_context, missing_path,
            missing_module, missing_initialized, missing_load_error) &&
        missing_module == nullptr && missing_load_error != ERROR_SUCCESS,
        "A missing VCSPLUGIN DLL did not return a load error through the shared loader thread.");
    UnregisterModulePathContext(&missing_context);

    ModulePathContext context_v3{};
    PrepareVcsPluginTestPathContext(context_v3, api_v3_path);
    HMODULE api_v3 = nullptr;
    bool initialized_v3 = false;
    DWORD v3_load_error = ERROR_SUCCESS;
    Require(LoadVcsPluginModuleOnWorker(&context_v3, api_v3_path,
            api_v3, initialized_v3, v3_load_error) && initialized_v3,
        "The API v3 initializer did not accept the upstream nonzero success result.");
    InterlockedExchange(&context_v3.loading, 0);

    auto get_v3_state = reinterpret_cast<GetStateFn>(
        GetProcAddress(api_v3, "VCSPLUGIN_TestGetState"));
    auto get_v3_thread_id = reinterpret_cast<GetThreadIdFn>(
        GetProcAddress(api_v3, "VCSPLUGIN_TestGetThreadId"));
    Require(get_v3_state != nullptr && get_v3_thread_id != nullptr,
        "The API v3 fixture state or thread-id export is missing.");
    VCSPLUGIN_Context observed_v3{};
    Require(get_v3_state(&observed_v3) != 0,
        "The API v3 fixture did not record its initialization context.");
    Require(get_v3_thread_id() == v2_thread_id,
        "API v2 and API v3 initializers did not share the upstream loader thread.");
    Require(observed_v3.api_version == VCSPLUGIN_API_V3 &&
        observed_v3.struct_size == sizeof(VCSPLUGIN_Context) &&
        observed_v3.module == GetModuleHandleA(nullptr) &&
        observed_v3.base == reinterpret_cast<std::uintptr_t>(observed_v3.module) &&
        observed_v3.image_size != 0 && observed_v3.binary_hash != 0 &&
        observed_v3.mods_loaded == 1 && observed_v3.mods_total >= 2,
        "The API v3 fixture received an incomplete or incorrect live game context.");
    RestoreModulePathImports(&context_v3);
    UnregisterModulePathContext(&context_v3);
    FreeLibrary(api_v3);
    g_game_root = previous_game_root;
}

void TestWorkerExecutablePathSupportsLongModulePaths() {
    std::string long_module_path = "C:\\";
    for (int i = 0; i < 4; ++i) {
        long_module_path += std::string(90, static_cast<char>('a' + i));
        long_module_path += "\\";
    }
    long_module_path += "std.vcsasi.dll";
    Require(long_module_path.size() > MAX_PATH,
        "The synthetic module path did not exceed MAX_PATH.");

    std::string worker_path;
    Require(BuildWorkerExecutablePath(long_module_path, worker_path),
        "The x86 worker path could not be derived from a long module path.");
    Require(worker_path.size() > MAX_PATH &&
        worker_path.substr(worker_path.find_last_of("\\/") + 1) ==
            "vcs-x86-worker.exe",
        "The x86 worker path was truncated or had an incorrect executable name.");

    const std::string extended_module_path =
        vcsml_module_path::ExtendedLengthPathA(long_module_path);
    const std::string extended_worker_path =
        vcsml_module_path::ExtendedLengthPathA(worker_path);
    Require(extended_module_path.compare(0, 4, "\\\\?\\") == 0 &&
        extended_module_path.substr(4) == long_module_path &&
        extended_worker_path.compare(0, 4, "\\\\?\\") == 0 &&
        extended_worker_path.substr(4) == worker_path,
        "Long x86 bridge paths were not converted to extended-length Win32 paths.");

    std::string current_module_path;
    Require(GetModuleFileNameDynamicA(GetModuleHandleA(nullptr), current_module_path) &&
        !current_module_path.empty(),
        "The dynamic module-path reader could not retrieve the test executable path.");
}

void TestOriginalModuleExtensionFiltering() {
    Require(IsModuleExtension("mods\\plugins\\visual.asi"),
        "An ASI plugin extension was rejected.");
    Require(IsModuleExtension("mods\\cleo\\plugin.cleo"),
        "A CLEO plugin extension was rejected.");
    Require(IsModuleExtension("mods\\d3d9.dll"),
        "The original Direct3D 9 proxy DLL was rejected.");
    Require(IsModuleExtension("mods\\helper.dll"),
        "A DLL candidate was not passed to the named-export eligibility check.");
    Require(!IsModuleExtension("mods\\scripts\\mission.cs"),
        "A CLEO script was incorrectly treated as a native module.");
    Require(!IsModuleExtension("mods\\scripts\\mission.cs3"),
        "A versioned CLEO script was incorrectly treated as a native module.");
    Require(!IsModuleExtension("mods\\scripts\\mission.cm"),
        "A custom mission was incorrectly treated as a native module.");
}

void TestOriginalIncompatibleAsiBinaryChecks() {
    Require(IsIncompatibleModule("mods\\ragdoll.asi", 198656),
        "The original std.asi ragdoll binary-size incompatibility was not preserved.");
    Require(IsIncompatibleModule("mods\\normalmap.asi", 83456) &&
        IsIncompatibleModule("mods\\outfit.asi", 88064) &&
        IsIncompatibleModule("mods\\colormod.asi", 111104) &&
        IsIncompatibleModule("mods\\dof.asi", 110592) &&
        IsIncompatibleModule("mods\\bullet.asi", 97280) &&
        IsIncompatibleModule("mods\\google.asi", 112128) &&
        IsIncompatibleModule("mods\\airlimit.asi", 79872) &&
        IsIncompatibleModule("mods\\killlog.asi", 98816) &&
        IsIncompatibleModule("mods\\weaponlimit.asi", 99840) &&
        IsIncompatibleModule("mods\\maplimit.asi", 50688) &&
        IsIncompatibleModule("mods\\gta_iv_hud.asi", 50688) &&
        IsIncompatibleModule("mods\\handlingadder.asi", 55296),
        "One or more original std.asi incompatible binary signatures were lost.");
    Require(!IsIncompatibleModule("mods\\ragdoll.asi", 198657) &&
        !IsIncompatibleModule("mods\\other.asi", 198656),
        "The original std.asi incompatibility rule became a broad filename or size ban.");

    const std::string path = "modloader\\mods\\ragdoll.asi";
    modloader_file_t file{};
    file.buffer = path.c_str();
    file.pos_eos = static_cast<std::uint8_t>(path.size());
    file.pos_filedir = static_cast<std::uint8_t>(path.find("ragdoll.asi"));
    file.hash = 0x12345678u;
    file.size = 198656;
    Require(GetBehaviour(nullptr, &file) == MODLOADER_BEHAVIOUR_NO,
        "An exact original std.asi incompatible module was not skipped by VCS std.vcsasi.");
    file.size = 198657;
    Require(GetBehaviour(nullptr, &file) == MODLOADER_BEHAVIOUR_YES,
        "A different binary revision was incorrectly blocked by the original std.asi exception.");
}

void TestOriginalBehaviourOverrideSemantics() {
    modloader_mod_t first_mod{};
    modloader_mod_t second_mod{};
    first_mod.id = 1;
    second_mod.id = 2;

    const std::string first_path = "modloader\\mods\\first\\scripts\\shared.asi";
    const std::string second_path = "modloader\\mods\\second\\scripts\\shared.asi";

    modloader_file_t first_file{};
    first_file.buffer = first_path.c_str();
    first_file.pos_eos = static_cast<std::uint8_t>(first_path.size());
    first_file.pos_filedir = static_cast<std::uint8_t>(first_path.find("scripts"));
    first_file.hash = 0x12345678u;
    first_file.parent = &first_mod;

    modloader_file_t second_file{};
    second_file.buffer = second_path.c_str();
    second_file.pos_eos = static_cast<std::uint8_t>(second_path.size());
    second_file.pos_filedir = static_cast<std::uint8_t>(second_path.find("scripts"));
    second_file.hash = 0x12345678u;
    second_file.parent = &second_mod;

    Require(GetBehaviour(nullptr, &first_file) == MODLOADER_BEHAVIOUR_YES,
        "A native ASI file was not claimed by std.vcsasi.");
    Require(GetBehaviour(nullptr, &second_file) == MODLOADER_BEHAVIOUR_YES,
        "A second native ASI file was not claimed by std.vcsasi.");
    Require(first_file.behaviour == second_file.behaviour,
        "Same-filename modules do not share the original Mod Loader override behaviour.");
    Require(first_file.behaviour == (0x12345678ull | kModuleBehaviourMask),
        "The module behaviour does not preserve the original std.asi filename-hash mask.");
}

void TestGetModuleFileNameCompatibility() {
    ModulePathContext shell{};
    shell.module = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x1234));
    shell.module_name = "shell.asi";
    Require(ShouldUseCallerModuleForGetModuleFileName(&shell, nullptr, shell.module),
        "The original shell.asi NULL-module compatibility rule was not preserved.");

    ModulePathContext render{};
    render.module = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x5678));
    render.module_name = "render.asi";
    Require(ShouldUseCallerModuleForGetModuleFileName(&render, nullptr, render.module),
        "The original Render.asi NULL-module compatibility rule was not preserved.");

    ModulePathContext ordinary{};
    ordinary.module = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x9ABC));
    ordinary.module_name = "ordinary.asi";
    Require(!ShouldUseCallerModuleForGetModuleFileName(&ordinary, nullptr, ordinary.module),
        "Ordinary modules must retain GetModuleFileName(NULL) executable semantics.");
    Require(!ShouldUseCallerModuleForGetModuleFileName(&shell, ordinary.module, shell.module),
        "An explicit GetModuleFileName module handle must never be overridden.");
    Require(!ShouldUseCallerModuleForGetModuleFileName(nullptr, nullptr, nullptr),
        "A missing module context must not trigger the compatibility workaround.");
    HMODULE dependency = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0xABCD));
    RecordDependentModule(&shell, dependency);
    Require(!ShouldUseCallerModuleForGetModuleFileName(&shell, nullptr, dependency),
        "A dependency must not inherit the shell.asi GetModuleFileName(NULL) workaround.");
    shell.module = nullptr;
    Require(!ShouldUseCallerModuleForGetModuleFileName(&shell, nullptr, nullptr),
        "The workaround must not substitute a module before its handle is known.");
}


void TestDependencyModuleTrackingAndImportOwnership() {
    ModulePathContext context{};
    HMODULE primary = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x1000));
    HMODULE dependency = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x2000));
    context.module = primary;
    Require(RecordDependentModule(&context, dependency),
        "A loaded dependency could not be registered with its path context.");
    Require(RecordDependentModule(&context, dependency),
        "Registering the same dependency twice was not idempotent.");
    Require(ContextOwnsModule(&context, primary) &&
        ContextOwnsModule(&context, dependency),
        "The module context did not recognize both its primary module and dependency.");

    // A module may load a dependency tree larger than the old fixed 32-slot
    // table. Every in-root dependency must retain the parent's path context.
    for (std::uintptr_t index = 0; index < 96; ++index) {
        HMODULE extra = reinterpret_cast<HMODULE>(
            static_cast<std::uintptr_t>(0x10000) + index * 0x100);
        Require(RecordDependentModule(&context, extra),
            "A dependency beyond the former 32-module limit was not registered.");
        Require(ContextOwnsModule(&context, extra),
            "A dependency beyond the former 32-module limit lost its path context.");
    }
    Require(context.dependent_modules.size() == 97,
        "Dependency registration did not remain unique and dynamically sized.");

    const char* symbol = "D3DXCreateTextureFromFileA";
    context.patches.push_back(vcsml_iat::Patch{
        primary, nullptr, 0x1111, 0x2222, symbol});
    context.patches.push_back(vcsml_iat::Patch{
        dependency, nullptr, 0x3333, 0x4444, symbol});
    Require(FindOriginalImport(&context, primary, symbol) == 0x1111,
        "The primary module did not retain its own original import target.");
    Require(FindOriginalImport(&context, dependency, symbol) == 0x3333,
        "A dependency resolved another module's original import target.");

    // A dynamic GetProcAddress result must take precedence over a static IAT
    // entry for the same symbol: API-set forwarding can resolve a different
    // implementation module at runtime.
    context.dynamic_imports.push_back(DynamicImport{
        primary, symbol, static_cast<ULONG_PTR>(0x5555)});
    Require(FindOriginalImport(&context, primary, symbol) == 0x5555,
        "A dynamic API resolution did not preserve its exact original target.");
    Require(FindOriginalImport(&context, dependency, symbol) == 0x3333,
        "A dynamic API resolution leaked into another dependent module.");
}

modloader_shdata_t g_test_vcsfs_shared_data{};

uint32_t __cdecl MockVcsfsResolveGamePath(
    const char* relative_path, char* output_path, uint32_t output_capacity) {
    static const char expected[] = "C:\\VCSMods\\selected\\probe.txd";
    if (!relative_path || std::strcmp(relative_path, "models\\bridge_probe.txd") != 0 ||
        !output_path || sizeof(expected) > output_capacity)
        return 0;
    std::memcpy(output_path, expected, sizeof(expected));
    return 1;
}

modloader_shdata_t* MockFindVcsfsSharedData(const char* name) {
    if (!name || std::strcmp(
            name, VCSML_VCSFS_RESOLVE_GAME_PATH_SHARED_DATA) != 0)
        return nullptr;
    return &g_test_vcsfs_shared_data;
}


void TestDynamicDependencyDllPathContext(
    const char* parent_fixture_source, const char* dependency_fixture_source) {
    Require(parent_fixture_source && dependency_fixture_source,
        "The dynamic dependency fixture paths were not supplied by the test runner.");

    char temp_path[MAX_PATH] = {};
    char temp_name[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "vcs", 0, temp_name) != 0,
        "Could not allocate a dynamic dependency test directory.");
    DeleteFileA(temp_name);
    Require(CreateDirectoryA(temp_name, nullptr) != FALSE,
        "Could not create the dynamic dependency test directory.");

    std::string root = temp_name;
    root.push_back('\\');
    const std::string mods_directory = root + "mods";
    const std::string module_directory = mods_directory + "\\sample";
    Require(CreateDirectoryA(mods_directory.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(module_directory.c_str(), nullptr) != FALSE,
        "Could not create the dynamic dependency module directory.");

    const std::string parent_path =
        module_directory + "\\vcsasi_parent_fixture.dll";
    const std::string dependency_path =
        module_directory + "\\vcsasi_dependency_fixture.dll";
    Require(CopyFileA(parent_fixture_source, parent_path.c_str(), FALSE) != FALSE,
        "Could not copy the parent dependency fixture.");
    Require(CopyFileA(dependency_fixture_source, dependency_path.c_str(), FALSE) != FALSE,
        "Could not copy the dependency fixture beside its parent DLL.");

    char previous_directory[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(previous_directory)), previous_directory);
    Require(previous_length != 0 && previous_length < sizeof(previous_directory),
        "Could not save the current directory for dependency loading test.");

    ModulePathContext context{};
    context.game_root = root;
    context.translation_directory = module_directory;
    context.module_name = "vcsasi_parent_fixture.dll";
    context.patches.reserve(4096);

    std::wstring root_wide;
    std::wstring parent_wide;
    Require(vcsml_module_path::ToWide(root, root_wide) &&
        vcsml_module_path::FullPathW(root_wide, context.game_root_wide) &&
        vcsml_module_path::ToWide(parent_path, parent_wide) &&
        vcsml_module_path::FullPathW(parent_wide, context.full_path_wide),
        "Could not normalize dependency fixture paths for loader notifications.");

    RegisterModulePathContext(&context);
    Require(SetCurrentDirectoryA(module_directory.c_str()) != FALSE,
        "Could not set the module directory before DllMain.");

    const std::string dllmain_dynamic_root_path = root + "dllmain-dynamic.marker";
    const std::string dllmain_dynamic_module_path =
        module_directory + "\\dllmain-dynamic.marker";
    DeleteFileA(dllmain_dynamic_root_path.c_str());
    DeleteFileA(dllmain_dynamic_module_path.c_str());
    Require(SetEnvironmentVariableA(
        "VCSASI_DLLMAIN_DYNAMIC_PATH", dllmain_dynamic_root_path.c_str()) != FALSE,
        "Could not configure the DllMain dynamic GetProcAddress probe.");

    HMODULE parent = nullptr;
    {
        ScopedDllNotification notification(&context);
        Require(notification.IsActive(),
            "Windows DLL-load notifications are unavailable for dependency tracking.");
        SetLastError(ERROR_SUCCESS);
        parent = ::LoadLibraryExA(
            vcsml_module_path::ExtendedLengthPathA(parent_path).c_str(),
            nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    SetEnvironmentVariableA("VCSASI_DLLMAIN_DYNAMIC_PATH", nullptr);
    if (!parent) {
        const DWORD error = GetLastError();
        UnregisterModulePathContext(&context);
        SetCurrentDirectoryA(previous_directory);
        throw std::runtime_error(
            "The parent DLL or its adjacent dependency failed to load (Win32 error " +
            std::to_string(error) + ").");
    }

    InterlockedExchange(&context.loading, 0);
    if (!context.module) SetModulePathContextModule(&context, parent);
    PatchCapturedDependencyImports(&context);
    context.imports_patched = PatchModulePathImports(&context, parent, true);
    Require(context.imports_patched,
        "The parent DLL imports were not patched after dependency loading.");

    HMODULE dependency = GetModuleHandleA("vcsasi_dependency_fixture.dll");
    Require(dependency && ContextOwnsModule(&context, dependency),
        "The dynamically loaded dependency was not attached to its parent's path context.");
    Require(FindOriginalImport(&context, dependency, "CreateFileA") != 0,
        "The dependency's original CreateFileA import was not retained.");

    Require(GetFileAttributesA(
            (module_directory + "\\dllmain.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "The dependency DllMain could not use the module directory during initialization.");
    Require(GetFileAttributesA(dllmain_dynamic_module_path.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(dllmain_dynamic_root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
        "GetProcAddress called from dependency DllMain did not receive the module-local CreateFileA redirect.");
    Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not change to the game root before the dependency runtime probe.");

    using ParentProbeFn = BOOL (WINAPI *)(void);
    const auto parent_probe = reinterpret_cast<ParentProbeFn>(
        GetProcAddress(parent, "VcsasiParentProbe"));
    Require(parent_probe && parent_probe() != FALSE,
        "The parent DLL could not call its dynamically loaded dependency.");

    Require(GetFileAttributesA(
            (module_directory + "\\runtime.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "A dependency WinAPI call was not redirected to the module translation directory.");

    const std::string d3dx_module_path = module_directory + "\\d3dx9_43.dll";
    const std::string bass_module_path = module_directory + "\\bass.dll";
    const std::string graphics_input_name = "dynamic-owner-input.marker";
    const std::string graphics_module_input = module_directory + "\\" + graphics_input_name;
    const std::string graphics_root_input = root + graphics_input_name;
    const BOOL copied_d3dx_fixture =
        CopyFileA(parent_path.c_str(), d3dx_module_path.c_str(), FALSE);
    const DWORD d3dx_copy_error = copied_d3dx_fixture ? ERROR_SUCCESS : GetLastError();
    const BOOL copied_bass_fixture =
        CopyFileA(parent_path.c_str(), bass_module_path.c_str(), FALSE);
    const DWORD bass_copy_error = copied_bass_fixture ? ERROR_SUCCESS : GetLastError();
    Require(copied_d3dx_fixture != FALSE && copied_bass_fixture != FALSE,
        ("Could not create synthetic D3DX/BASS owner modules (D3DX error " +
            std::to_string(d3dx_copy_error) + ", BASS error " +
            std::to_string(bass_copy_error) + ").").c_str());
    HANDLE module_input = CreateFileA(graphics_module_input.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE root_input = CreateFileA(graphics_root_input.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(module_input != INVALID_HANDLE_VALUE && root_input != INVALID_HANDLE_VALUE,
        "Could not create competing module-local and game-root graphics input files.");
    CloseHandle(module_input);
    CloseHandle(root_input);

    using DynamicGraphicsAudioProbeFn = DWORD (WINAPI *)(
        LPCSTR, LPCSTR, LPCSTR,
        LPSTR, DWORD, LPSTR, DWORD, LPSTR, DWORD, LPSTR, DWORD);
    const auto graphics_audio_probe = reinterpret_cast<DynamicGraphicsAudioProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicGraphicsAudioProbe"));
    char d3dx_observed[MAX_PATH] = {};
    char bass_stream_observed[MAX_PATH] = {};
    char bass_music_observed[MAX_PATH] = {};
    char bass_sample_observed[MAX_PATH] = {};
    const DWORD graphics_audio_status = graphics_audio_probe
        ? graphics_audio_probe(d3dx_module_path.c_str(), bass_module_path.c_str(),
            graphics_input_name.c_str(), d3dx_observed,
            static_cast<DWORD>(sizeof(d3dx_observed)),
            bass_stream_observed, static_cast<DWORD>(sizeof(bass_stream_observed)),
            bass_music_observed, static_cast<DWORD>(sizeof(bass_music_observed)),
            bass_sample_observed, static_cast<DWORD>(sizeof(bass_sample_observed)))
        : MAXDWORD;
    std::cout << "[native module tests] dynamic D3DX/BASS GetProcAddress status="
        << graphics_audio_status << std::endl;

    using DynamicGetModuleFileNameProbeFn = DWORD (WINAPI *)(
        LPSTR, DWORD, LPWSTR, DWORD);
    const auto get_module_filename_probe =
        reinterpret_cast<DynamicGetModuleFileNameProbeFn>(
            GetProcAddress(parent, "VcsasiParentDynamicGetModuleFileNameProbe"));
    char dynamic_executable_path[MAX_PATH] = {};
    wchar_t dynamic_executable_path_wide[MAX_PATH] = {};
    const DWORD module_filename_status = get_module_filename_probe
        ? get_module_filename_probe(dynamic_executable_path,
            static_cast<DWORD>(sizeof(dynamic_executable_path)),
            dynamic_executable_path_wide,
            static_cast<DWORD>(sizeof(dynamic_executable_path_wide) / sizeof(wchar_t)))
        : MAXDWORD;
    std::cout << "[native module tests] dynamic GetModuleFileName A/W status="
        << module_filename_status << std::endl;
    Require(module_filename_status == 0,
        "Dynamically resolved GetModuleFileNameA/W compatibility probe failed.");

    const std::string dynamic_profile_name = "dynamic-profile-read.ini";
    const std::string dynamic_profile_module_path = module_directory + "\\" + dynamic_profile_name;
    const std::string dynamic_profile_root_path = root + dynamic_profile_name;
    const char module_profile_contents[] =
        "[Config]\r\nValue=42\r\nOther=module\r\n";
    const char root_profile_contents[] =
        "[Config]\r\nValue=7\r\nOther=root\r\n";
    auto write_profile_fixture = [](const std::string& path,
        const char* contents, DWORD size) {
        HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const BOOL okay = WriteFile(file, contents, size, &written, nullptr);
        CloseHandle(file);
        return okay != FALSE && written == size;
    };
    Require(write_profile_fixture(dynamic_profile_module_path,
                module_profile_contents,
                static_cast<DWORD>(sizeof(module_profile_contents) - 1)) &&
            write_profile_fixture(dynamic_profile_root_path,
                root_profile_contents,
                static_cast<DWORD>(sizeof(root_profile_contents) - 1)),
        "Could not create conflicting module-local and game-root INI fixtures.");
    std::wstring dynamic_profile_module_path_wide;
    Require(vcsml_module_path::ToWide(
                dynamic_profile_name, dynamic_profile_module_path_wide),
        "Could not convert the dynamic profile path for wide API tests.");
    using DynamicPrivateProfileReadProbeFn = DWORD (WINAPI *)(
        LPCSTR, LPCWSTR, LPCSTR, LPCWSTR);
    const auto private_profile_read_probe =
        reinterpret_cast<DynamicPrivateProfileReadProbeFn>(
            GetProcAddress(parent, "VcsasiParentDynamicPrivateProfileReadProbe"));
    const DWORD private_profile_read_status = private_profile_read_probe
        ? private_profile_read_probe(dynamic_profile_name.c_str(),
            dynamic_profile_module_path_wide.c_str(),
            dynamic_profile_module_path.c_str(),
            dynamic_profile_module_path_wide.c_str())
        : MAXDWORD;
    std::cout << "[native module tests] dynamic private-profile Int/Section/Names A/W status="
        << private_profile_read_status << std::endl;
    Require(private_profile_read_status == 0,
        "Dynamic GetPrivateProfileInt/Section/SectionNames A/W did not read the mod-local INI.");
    DeleteFileA(dynamic_profile_module_path.c_str());
    DeleteFileA(dynamic_profile_root_path.c_str());
    char expected_executable_path[MAX_PATH] = {};
    wchar_t expected_executable_path_wide[MAX_PATH] = {};
    Require(GetModuleFileNameA(nullptr, expected_executable_path,
                MAX_PATH) != 0 &&
            GetModuleFileNameW(nullptr, expected_executable_path_wide,
                MAX_PATH) != 0,
        "Could not obtain the expected executable paths for dynamic GetModuleFileName tests.");
    Require(vcsml_module_path::NormalizeSeparators(dynamic_executable_path) ==
                vcsml_module_path::NormalizeSeparators(expected_executable_path) &&
            CompareStringOrdinal(dynamic_executable_path_wide, -1,
                expected_executable_path_wide, -1, TRUE) == CSTR_EQUAL,
        "Dynamic GetModuleFileNameA/W changed the normal NULL-module executable semantics.");
    Require(graphics_audio_status == 0,
        "Dynamic D3DX/BASS GetProcAddress invocation failed; see stage code.");
    const std::string expected_graphics_path = vcsml_module_path::NormalizeSeparators(
        vcsml_module_path::ExtendedLengthPathA(graphics_module_input));
    Require(vcsml_module_path::NormalizeSeparators(d3dx_observed) == expected_graphics_path &&
            vcsml_module_path::NormalizeSeparators(bass_stream_observed) == expected_graphics_path &&
            vcsml_module_path::NormalizeSeparators(bass_music_observed) == expected_graphics_path &&
            vcsml_module_path::NormalizeSeparators(bass_sample_observed) == expected_graphics_path,
        "Dynamic D3DX/BASS function pointers did not translate their input paths to the owning mod directory.");
    Require(GetFileAttributesA(graphics_module_input.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(graphics_root_input.c_str()) != INVALID_FILE_ATTRIBUTES,
        "The dynamic graphics/audio path probes modified or removed their input fixtures.");

    std::wstring graphics_module_input_wide, graphics_output_path_wide;
    const std::string graphics_output_path = module_directory + "\\dynamic-owner-output.dds";
    Require(vcsml_module_path::ToWide(graphics_module_input, graphics_module_input_wide) &&
            vcsml_module_path::ToWide(graphics_output_path, graphics_output_path_wide),
        "Could not convert D3DX wide-path fixture names.");
    char d3dx_ansi_observed[8][MAX_PATH] = {};
    wchar_t d3dx_wide_observed[8][MAX_PATH] = {};
    using DynamicD3DXProbeAllFn = DWORD (WINAPI *)(
        LPCSTR, LPCSTR, LPCWSTR, LPCSTR, LPCWSTR,
        LPSTR, DWORD, LPWSTR, DWORD);
    const auto d3dx_probe_all = reinterpret_cast<DynamicD3DXProbeAllFn>(
        GetProcAddress(parent, "VcsasiParentDynamicD3DXProbeAll"));
    const DWORD d3dx_all_status = d3dx_probe_all
        ? d3dx_probe_all(d3dx_module_path.c_str(), graphics_input_name.c_str(),
            graphics_module_input_wide.c_str(), "dynamic-owner-output.dds",
            graphics_output_path_wide.c_str(), &d3dx_ansi_observed[0][0],
            static_cast<DWORD>(sizeof(d3dx_ansi_observed)),
            &d3dx_wide_observed[0][0],
            static_cast<DWORD>(sizeof(d3dx_wide_observed) / sizeof(wchar_t)))
        : MAXDWORD;
    std::cout << "[native module tests] dynamic D3DX A/W family status="
        << d3dx_all_status << std::endl;
    Require(d3dx_all_status == 0,
        "One or more dynamically resolved D3DX A/W path functions failed; see stage code.");
    const std::string expected_d3dx_ansi_input =
        vcsml_module_path::NormalizeSeparators(
            vcsml_module_path::ExtendedLengthPathA(graphics_module_input));
    const std::string expected_d3dx_ansi_output =
        vcsml_module_path::NormalizeSeparators(
            vcsml_module_path::ExtendedLengthPathA(graphics_output_path));
    const std::wstring expected_d3dx_wide_input =
        vcsml_module_path::ExtendedLengthPathW(graphics_module_input_wide);
    const std::wstring expected_d3dx_wide_output =
        vcsml_module_path::ExtendedLengthPathW(graphics_output_path_wide);
    for (DWORD i = 0; i < 8; ++i) {
        const std::string expected_a = i == 7
            ? expected_d3dx_ansi_output : expected_d3dx_ansi_input;
        const std::wstring expected_w = i == 7
            ? expected_d3dx_wide_output : expected_d3dx_wide_input;
        Require(vcsml_module_path::NormalizeSeparators(d3dx_ansi_observed[i]) == expected_a,
            "A dynamically resolved D3DX ANSI path function did not use the correct mod path.");
        Require(std::wstring(d3dx_wide_observed[i]) == expected_w,
            "A dynamically resolved D3DX wide path function did not use the correct mod path.");
    }

    Require(GetFileAttributesA((root + "runtime.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "The dependency runtime file was incorrectly created in the game root.");

    Require(FreeLibrary(parent) != FALSE,
        "The parent DLL could not be unloaded after the dependency test.");
    RestoreModulePathImports(&context);
    UnregisterModulePathContext(&context);
    HMODULE loaded_d3dx_fixture = GetModuleHandleA("d3dx9_43.dll");
    HMODULE loaded_bass_fixture = GetModuleHandleA("bass.dll");
    if (loaded_d3dx_fixture) FreeLibrary(loaded_d3dx_fixture);
    if (loaded_bass_fixture) FreeLibrary(loaded_bass_fixture);
    SetCurrentDirectoryA(previous_directory);

    DeleteFileA((module_directory + "\\dllmain.marker").c_str());
    DeleteFileA(dllmain_dynamic_module_path.c_str());
    DeleteFileA(dllmain_dynamic_root_path.c_str());
    DeleteFileA((module_directory + "\\runtime.marker").c_str());
    DeleteFileA(graphics_module_input.c_str());
    DeleteFileA(graphics_root_input.c_str());
    DeleteFileA(d3dx_module_path.c_str());
    DeleteFileA(bass_module_path.c_str());
    DeleteFileA(parent_path.c_str());
    DeleteFileA(dependency_path.c_str());
    RemoveDirectoryA(module_directory.c_str());
    RemoveDirectoryA(mods_directory.c_str());
    RemoveDirectoryA(root.c_str());
}

void TestFailedModuleReleaseRetainsLivePathContext(
    const char* dependency_fixture_source) {
    Require(dependency_fixture_source && dependency_fixture_source[0],
        "The failed-release dependency fixture path was not supplied.");
    Require(PinStdVcsasiUntilProcessExit(),
        "The VCS ASI host could not be pinned for the failed-release retention test.");

    char absolute_path[MAX_PATH] = {};
    Require(GetFullPathNameA(dependency_fixture_source, MAX_PATH,
                absolute_path, nullptr) != 0,
        "Could not resolve the failed-release dependency fixture path.");

    char temp_path[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0,
        "Could not obtain a temporary directory for the failed-release fixture.");
    std::string marker_path = std::string(temp_path) +
        "vcsasi-failed-release-" + std::to_string(GetCurrentProcessId()) +
        ".marker";
    DeleteFileA(marker_path.c_str());
    Require(SetEnvironmentVariableA("VCSASI_DLLMAIN_MARKER_PATH",
                marker_path.c_str()) != FALSE,
        "Could not configure the failed-release DllMain marker.");
    HMODULE module = LoadLibraryA(absolute_path);
    SetEnvironmentVariableA("VCSASI_DLLMAIN_MARKER_PATH", nullptr);
    Require(module != nullptr &&
        GetFileAttributesA(marker_path.c_str()) != INVALID_FILE_ATTRIBUTES,
        "The failed-release dependency fixture did not load and execute DllMain.");

    auto* context = new ModulePathContext();
    context->module = module;
    context->module_name = LowerAscii(GetFileName(absolute_path));
    context->game_root = GetParentDirectory(absolute_path);
    context->translation_directory = context->game_root;
    std::wstring root_wide;
    std::wstring module_wide;
    Require(vcsml_module_path::ToWide(context->game_root, root_wide) &&
        vcsml_module_path::FullPathW(root_wide, context->game_root_wide) &&
        vcsml_module_path::ToWide(absolute_path, module_wide) &&
        vcsml_module_path::FullPathW(module_wide, context->full_path_wide),
        "Could not normalize the failed-release path context.");
    RegisterModulePathContext(context);

    FARPROC probe = GetProcAddress(module, "VcsasiWriteRuntimeMarker");
    Require(probe != nullptr &&
        FindModulePathContext(reinterpret_cast<const void*>(probe)) == context,
        "The loaded dependency was not associated with its registered path context.");

    const std::size_t previous_orphan_count =
        g_orphaned_module_path_contexts.size();
    LoadedModule failed_release{
        "failed-release-retention-test", module, context, false, false};
    bool keep_process_resident = false;
    HandleFailedLoadedModuleRelease(failed_release, keep_process_resident);
    Require(keep_process_resident && failed_release.path_context == nullptr &&
        failed_release.handle == nullptr,
        "A failed release did not transfer ownership to the retained path-context registry.");
    Require(g_orphaned_module_path_contexts.size() == previous_orphan_count + 1,
        "The live path context was not retained as an orphan after failed release.");
    Require(FindModulePathContext(reinterpret_cast<const void*>(probe)) == context,
        "The retained path context was unregistered while its module remained loaded.");

    Require(FreeLibrary(module) != FALSE,
        "Could not release the failed-release fixture after verifying retention.");
    PruneOrphanedModulePathContexts();
    Require(g_orphaned_module_path_contexts.size() == previous_orphan_count,
        "The retained path context was not pruned after its module unloaded.");
    AcquireSRWLockShared(&g_module_path_context_lock);
    const bool context_still_registered = std::find(
        g_module_path_contexts.begin(), g_module_path_contexts.end(), context) !=
        g_module_path_contexts.end();
    ReleaseSRWLockShared(&g_module_path_context_lock);
    Require(!context_still_registered,
        "The failed-release path context remained registered after its module unloaded.");
    DeleteFileA(marker_path.c_str());
}

void TestSharedDependencyPathContextSurvivesFirstOwnerUnload(
    const char* parent_fixture_source, const char* dependency_fixture_source) {
    Require(parent_fixture_source && dependency_fixture_source,
        "The shared dependency fixture paths were not supplied by the test runner.");
    Require(PinStdVcsasiUntilProcessExit(),
        "The VCS ASI host could not be pinned for the shared dependency lifetime test.");

    char temp_path[MAX_PATH] = {};
    char temp_name[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "vcs", 0, temp_name) != 0,
        "Could not allocate a shared dependency test directory.");
    DeleteFileA(temp_name);
    Require(CreateDirectoryA(temp_name, nullptr) != FALSE,
        "Could not create the shared dependency test directory.");

    const std::string root = std::string(temp_name) + "\\";
    const std::string mods = root + "mods";
    const std::string dir_a = mods + "\\owner_a";
    const std::string dir_b = mods + "\\owner_b";
    Require(CreateDirectoryA(mods.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(dir_a.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(dir_b.c_str(), nullptr) != FALSE,
        "Could not create shared dependency module directories.");

    const std::string parent_a_path = dir_a + "\\vcsasi_parent_a.dll";
    const std::string parent_b_path = dir_b + "\\vcsasi_parent_b.dll";
    const std::string dependency_path = dir_a + "\\vcsasi_dependency_fixture.dll";
    Require(CopyFileA(parent_fixture_source, parent_a_path.c_str(), FALSE) != FALSE &&
        CopyFileA(parent_fixture_source, parent_b_path.c_str(), FALSE) != FALSE &&
        CopyFileA(dependency_fixture_source, dependency_path.c_str(), FALSE) != FALSE,
        "Could not create both parents and their shared dependency.");

    char previous_directory[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(previous_directory)), previous_directory);
    Require(previous_length != 0 && previous_length < sizeof(previous_directory),
        "Could not save the current directory for shared dependency testing.");

    auto prepare_context = [&](ModulePathContext& context,
        const std::string& module_path, const std::string& module_directory) {
        context.game_root = root;
        context.translation_directory = module_directory;
        context.module_name = GetFileName(module_path);
        context.patches.reserve(4096);
        std::wstring root_wide;
        std::wstring module_wide;
        Require(vcsml_module_path::ToWide(root, root_wide) &&
            vcsml_module_path::FullPathW(root_wide, context.game_root_wide) &&
            vcsml_module_path::ToWide(module_path, module_wide) &&
            vcsml_module_path::FullPathW(module_wide, context.full_path_wide),
            "Could not normalize a shared dependency module path.");
        RegisterModulePathContext(&context);
    };

    auto load_parent = [&](ModulePathContext& context,
        const std::string& module_path, const std::string& module_directory) {
        prepare_context(context, module_path, module_directory);
        Require(SetCurrentDirectoryA(module_directory.c_str()) != FALSE,
            "Could not set a parent module directory before loading.");
        HMODULE module = nullptr;
        {
            ScopedDllNotification notification(&context);
            Require(notification.IsActive(),
                "Windows DLL-load notifications are unavailable for shared dependency testing.");
            module = LoadLibraryExA(
                vcsml_module_path::ExtendedLengthPathA(module_path).c_str(),
                nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
        Require(module != nullptr,
            "A parent DLL could not load while another parent shared its dependency.");
        InterlockedExchange(&context.loading, 0);
        if (!context.module) SetModulePathContextModule(&context, module);
        PatchCapturedDependencyImports(&context);
        context.imports_patched = PatchModulePathImports(&context, module, true);
        Require(context.imports_patched,
            "A shared dependency parent did not receive its import redirects.");
        return module;
    };

    ModulePathContext* context_a = new ModulePathContext();
    ModulePathContext* context_b = new ModulePathContext();
    HMODULE parent_a = load_parent(*context_a, parent_a_path, dir_a);
    HMODULE dependency = GetModuleHandleA("vcsasi_dependency_fixture.dll");
    Require(dependency && ContextOwnsModule(context_a, dependency),
        "The first parent did not own its loaded dependency path context.");

    HMODULE parent_b = load_parent(*context_b, parent_b_path, dir_b);
    Require(GetModuleHandleA("vcsasi_dependency_fixture.dll") == dependency,
        "The second parent did not reuse the already loaded dependency module.");

    using ParentProbeFn = BOOL (WINAPI *)(void);
    const auto parent_b_probe = reinterpret_cast<ParentProbeFn>(
        GetProcAddress(parent_b, "VcsasiParentProbe"));
    Require(parent_b_probe != nullptr,
        "The second parent fixture did not export its dependency probe.");

    DeleteFileA((dir_a + "\\runtime.marker").c_str());
    DeleteFileA((root + "runtime.marker").c_str());

    LoadedModule owner_a{
        "shared-dependency-owner-a", parent_a, context_a, false, false};
    Require(ReleaseLoadedModule(owner_a),
        "The first parent could not be unloaded while the second still referenced its dependency.");
    Require(owner_a.path_context == nullptr &&
        ContextOwnsModule(context_a, dependency),
        "The first owner's path context was not retained for its still-loaded dependency.");

    Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not switch to the game root for the shared dependency runtime probe.");
    Require(parent_b_probe() != FALSE,
        "The second parent could not call the shared dependency after the first parent unloaded.");
    Require(GetFileAttributesA((dir_a + "\\runtime.marker").c_str()) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesA((root + "runtime.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "The shared dependency lost its original owner's path translation after that owner unloaded.");

    LoadedModule owner_b{
        "shared-dependency-owner-b", parent_b, context_b, false, false};
    Require(ReleaseLoadedModule(owner_b),
        "The second parent could not be unloaded after using the shared dependency.");
    Require(!IsModuleStillLoaded(dependency),
        "The shared dependency remained loaded after both parent modules were released.");
    Require(g_orphaned_module_path_contexts.empty(),
        "The orphaned path context was not pruned after its last dependency unloaded.");

    Require(SetCurrentDirectoryA(previous_directory) != FALSE,
        "Could not restore the current directory after shared dependency testing.");
    DeleteFileA((dir_a + "\\dllmain.marker").c_str());
    DeleteFileA((dir_a + "\\runtime.marker").c_str());
    DeleteFileA(parent_a_path.c_str());
    DeleteFileA(parent_b_path.c_str());
    DeleteFileA(dependency_path.c_str());
    RemoveDirectoryA(dir_a.c_str());
    RemoveDirectoryA(dir_b.c_str());
    RemoveDirectoryA(mods.c_str());
    RemoveDirectoryA(root.c_str());
}





void TestDynamicCrtFindFirstVariantRedirects(HMODULE parent) {
    using ParentStatusProbeFn = DWORD (WINAPI *)(void);
    const auto probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtFindFirstVariantsProbe"));
    const DWORD status = probe ? probe() : 0xFFFFFFFFu;
    std::cout << "[native module tests] dynamic CRT findfirst variants="
        << status << std::endl;
    Require((status & 0x80000000u) == 0 && status >= 8,
        "Dynamic CRT ANSI/wide _findfirst variants did not resolve module-local files.");
}

void TestDynamicCrtRenameRemoveRedirects(
    HMODULE parent, const std::string& root, const std::string& module_directory) {
    const std::string module_ansi_source =
        module_directory + "\\dynamic-crt-rename-source.marker";
    const std::string root_ansi_source =
        root + "dynamic-crt-rename-source.marker";
    const std::string module_ansi_destination =
        module_directory + "\\dynamic-crt-rename-dest.marker";
    const std::string root_ansi_destination =
        root + "dynamic-crt-rename-dest.marker";

    std::wstring module_wide_source, root_wide_source;
    std::wstring module_wide_destination, root_wide_destination;
    Require(vcsml_module_path::ToWide(
                module_directory + "\\dynamic-crt-wide-rename-source.marker",
                module_wide_source) &&
            vcsml_module_path::ToWide(
                root + "dynamic-crt-wide-rename-source.marker",
                root_wide_source) &&
            vcsml_module_path::ToWide(
                module_directory + "\\dynamic-crt-wide-rename-dest.marker",
                module_wide_destination) &&
            vcsml_module_path::ToWide(
                root + "dynamic-crt-wide-rename-dest.marker",
                root_wide_destination),
        "Could not convert CRT rename/remove fixture paths.");

    const auto create_file = [](const std::string& path) {
        HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        CloseHandle(file);
        return true;
    };
    const auto create_wide_file = [](const std::wstring& path) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        CloseHandle(file);
        return true;
    };
    Require(create_file(module_ansi_source) && create_file(root_ansi_source) &&
            create_wide_file(module_wide_source) && create_wide_file(root_wide_source),
        "Could not prepare ANSI and wide CRT rename/remove fixtures.");

    using ParentStatusProbeFn = DWORD (WINAPI *)(void);
    const auto probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtRenameRemoveProbe"));
    const DWORD status = probe ? probe() : MAXDWORD;
    std::cout << "[native module tests] dynamic CRT rename/remove status="
        << status << std::endl;
    Require(status == 0,
        "Dynamically resolved CRT rename/remove or wide variants failed.");

    Require(GetFileAttributesA(module_ansi_source.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(module_ansi_destination.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(root_ansi_source.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(root_ansi_destination.c_str()) == INVALID_FILE_ATTRIBUTES,
        "ANSI CRT rename/remove did not operate on the module-local source and destination.");
    Require(GetFileAttributesW(module_wide_source.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(module_wide_destination.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(root_wide_source.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(root_wide_destination.c_str()) == INVALID_FILE_ATTRIBUTES,
        "Wide CRT rename/remove did not operate on the module-local source and destination.");

    DeleteFileA(root_ansi_source.c_str());
    DeleteFileW(root_wide_source.c_str());
}

void TestDynamicCrtAccessStatAndWideDirectoryRedirects(
    HMODULE parent, const std::string& root, const std::string& module_directory) {
    using ParentStatusProbeFn = DWORD (WINAPI *)(void);
    const auto access_stat_probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtAccessStatProbe"));
    const DWORD access_stat_status = access_stat_probe
        ? access_stat_probe() : 0xFFFFFFFFu;
    std::cout << "[native module tests] dynamic CRT access/stat operations="
        << access_stat_status << std::endl;
    Require((access_stat_status & 0x80000000u) == 0 && access_stat_status >= 8,
        "Dynamic CRT _access/_waccess or stat-family path operations failed.");

    const auto mkdir_probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtWideMkdirProbe"));
    const DWORD mkdir_status = mkdir_probe ? mkdir_probe() : MAXDWORD;
    Require(mkdir_status == 0,
        "Dynamically resolved CRT _wmkdir did not create its module-local directory.");
    const std::string module_directory_path =
        module_directory + "\\dynamic-crt-wide-dir";
    const std::string root_directory_path = root + "dynamic-crt-wide-dir";
    Require(GetFileAttributesA(module_directory_path.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(root_directory_path.c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _wmkdir created its directory outside the module folder.");

    const std::string module_file_path =
        module_directory_path + "\\wide.marker";
    HANDLE file = CreateFileA(module_file_path.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(file != INVALID_HANDLE_VALUE,
        "Could not create the wide CRT unlink fixture inside the module directory.");
    CloseHandle(file);

    const auto unlink_rmdir_probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtWideUnlinkRmdirProbe"));
    const DWORD unlink_rmdir_status = unlink_rmdir_probe
        ? unlink_rmdir_probe() : MAXDWORD;
    Require(unlink_rmdir_status == 0,
        "Dynamically resolved CRT _wunlink/_wrmdir did not remove the module-local file and directory.");
    Require(GetFileAttributesA(module_file_path.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(module_directory_path.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(root_directory_path.c_str()) == INVALID_FILE_ATTRIBUTES,
        "Wide CRT unlink/rmdir left files behind or touched the game-root directory.");
}

void TestDynamicCrtStreamCreateRedirects(HMODULE parent,
    const std::string& root, const std::string& module_directory) {
    using ParentStatusProbeFn = DWORD (WINAPI *)(void);
    const auto probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtStreamCreateProbe"));
    const DWORD status = probe ? probe() : MAXDWORD;
    std::cout << "[native module tests] dynamic CRT secure/reopen stream status="
        << status << std::endl;
    Require(status == 0,
        "A dynamically resolved CRT fopen_s/freopen/freopen_s wide or ANSI create path failed.");

    const char* names[] = {
        "dynamic-crt-fopen-s.marker",
        "dynamic-crt-freopen.marker",
        "dynamic-crt-freopen-s.marker",
        "dynamic-crt-wfopen-s.marker",
        "dynamic-crt-wfreopen.marker",
        "dynamic-crt-wfreopen-s.marker"
    };
    for (const char* name : names) {
        const std::string module_path = module_directory + "\\" + name;
        const std::string root_path = root + name;
        Require(GetFileAttributesA(module_path.c_str()) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesA(root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
            (std::string("CRT stream creation was not redirected into the module directory: ") +
                name).c_str());
        DeleteFileA(module_path.c_str());
    }

    const char* initial_names[] = {
        "dynamic-crt-freopen-initial.marker",
        "dynamic-crt-freopen-s-initial.marker",
        "dynamic-crt-wfreopen-initial.marker",
        "dynamic-crt-wfreopen-s-initial.marker"
    };
    for (const char* name : initial_names) {
        const std::string module_path = module_directory + "\\" + name;
        const std::string root_path = root + name;
        Require(GetFileAttributesA(module_path.c_str()) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesA(root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
            (std::string("CRT reopen setup file was not redirected into the module directory: ") +
                name).c_str());
        DeleteFileA(module_path.c_str());
    }
}

void TestDynamicGetProcAddressRedirectSymbolCoverage(HMODULE parent) {
    using DynamicResolveFn = FARPROC (WINAPI *)(HMODULE, LPCSTR);
    const auto resolve = reinterpret_cast<DynamicResolveFn>(
        GetProcAddress(parent, "VcsasiParentDynamicResolve"));
    Require(resolve != nullptr,
        "The parent fixture did not expose its dynamic GetProcAddress resolver.");

    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    Require(kernel32 != nullptr,
        "Could not locate kernel32 for dynamic Win32 redirect coverage.");

    const char* win32_symbols[] = {
        "GetProcAddress",
        "GetModuleFileNameA", "GetModuleFileNameW",
        "SetCurrentDirectoryA", "SetCurrentDirectoryW",
        "CreateFileA", "CreateFileW",
        "DeleteFileA", "DeleteFileW",
        "CopyFileA", "CopyFileW",
        "MoveFileA", "MoveFileW",
        "MoveFileExA", "MoveFileExW",
        "FindFirstFileA", "FindFirstFileW",
        "FindFirstFileExA", "FindFirstFileExW",
        "CreateDirectoryA", "CreateDirectoryW",
        "CreateDirectoryExA", "CreateDirectoryExW",
        "GetFileAttributesA", "GetFileAttributesW",
        "GetFileAttributesExA", "GetFileAttributesExW",
        "LoadLibraryA", "LoadLibraryW",
        "LoadLibraryExA", "LoadLibraryExW",
        "GetPrivateProfileIntA", "GetPrivateProfileIntW",
        "GetPrivateProfileSectionA", "GetPrivateProfileSectionW",
        "GetPrivateProfileSectionNamesA", "GetPrivateProfileSectionNamesW",
        "GetPrivateProfileStringA", "GetPrivateProfileStringW",
        "GetPrivateProfileStructA", "GetPrivateProfileStructW",
        "WritePrivateProfileSectionA", "WritePrivateProfileSectionW",
        "WritePrivateProfileStringA", "WritePrivateProfileStringW",
        "WritePrivateProfileStructA", "WritePrivateProfileStructW"
    };
    for (const char* symbol : win32_symbols) {
        const FARPROC original = ::GetProcAddress(kernel32, symbol);
        const std::string error =
            std::string("kernel32 did not export dynamic path API ") + symbol;
        Require(original != nullptr, error.c_str());
        const FARPROC redirected = resolve(kernel32, symbol);
        const std::string redirect_error =
            std::string("GetProcAddress did not redirect kernel32 path API ") + symbol;
        Require(redirected != nullptr && redirected != original,
            redirect_error.c_str());
    }

    const char* crt_symbols[] = {
        "_access", "_waccess", "_open", "_wopen", "_sopen", "_wsopen",
        "_stat", "_wstat", "_stat64", "_wstat64",
        "_stat32", "_wstat32", "_stat32i64", "_wstat32i64",
        "_stat64i32", "_wstat64i32", "_stati64", "_wstati64",
        "_findfirst", "_wfindfirst", "_findfirst64", "_wfindfirst64",
        "_findfirsti64", "_wfindfirsti64", "_findfirst32", "_wfindfirst32",
        "_findfirst32i64", "_wfindfirst32i64",
        "_findfirst64i32", "_wfindfirst64i32",
        "_unlink", "_wunlink", "_mkdir", "_wmkdir", "_rmdir", "_wrmdir",
        "fopen", "freopen", "fopen_s", "freopen_s",
        "rename", "remove", "_wfopen", "_wfreopen",
        "_wfopen_s", "_wfreopen_s", "_wrename", "_wremove"
    };

    HMODULE crt_modules[] = {
        LoadLibraryA("ucrtbase.dll"),
        LoadLibraryA("msvcrt.dll")
    };
    std::size_t checked_crt_exports = 0;
    for (HMODULE crt : crt_modules) {
        if (!crt) continue;
        for (const char* symbol : crt_symbols) {
            const FARPROC original = ::GetProcAddress(crt, symbol);
            if (!original) continue;
            ++checked_crt_exports;
            const FARPROC redirected = resolve(crt, symbol);
            const std::string error =
                std::string("GetProcAddress did not redirect CRT path API ") + symbol;
            Require(redirected != nullptr && redirected != original,
                error.c_str());
        }
    }
    for (HMODULE crt : crt_modules)
        if (crt) FreeLibrary(crt);

    std::cout << "[native module tests] dynamic GetProcAddress redirected "
        << (sizeof(win32_symbols) / sizeof(win32_symbols[0]))
        << " Win32 path exports and " << checked_crt_exports
        << " available CRT path exports." << std::endl;
    Require(checked_crt_exports >= 20,
        "The runtime exposed too few CRT path exports to verify dynamic redirection.");
}

void TestInstallAndUninstallNativeModule(
    const char* parent_fixture_source, const char* dependency_fixture_source) {
    Require(parent_fixture_source && dependency_fixture_source,
        "The native module install fixture paths were not supplied by the test runner.");

    char absolute_parent_fixture[MAX_PATH] = {};
    char absolute_dependency_fixture[MAX_PATH] = {};
    Require(GetFullPathNameA(parent_fixture_source, MAX_PATH,
                absolute_parent_fixture, nullptr) != 0 &&
            GetFullPathNameA(dependency_fixture_source, MAX_PATH,
                absolute_dependency_fixture, nullptr) != 0,
        "Could not resolve absolute native module fixture paths.");

    char temp_path[MAX_PATH] = {};
    char temp_name[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "vcs", 0, temp_name) != 0,
        "Could not allocate a native module install test directory.");
    DeleteFileA(temp_name);
    Require(CreateDirectoryA(temp_name, nullptr) != FALSE,
        "Could not create the native module install test directory.");

    const std::string root = std::string(temp_name) + "\\";
    const std::string modloader_directory = root + "modloader";
    const std::string mods_directory = modloader_directory + "\\mods";
    const std::string module_directory = mods_directory + "\\sample";
    Require(CreateDirectoryA(modloader_directory.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(mods_directory.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(module_directory.c_str(), nullptr) != FALSE,
        "Could not create the native module install directory hierarchy.");

    const std::string parent_path =
        module_directory + "\\vcsasi_parent_fixture.asi";
    const std::string dependency_path =
        module_directory + "\\vcsasi_dependency_fixture.dll";
    const std::string dllmain_dependency_path =
        module_directory + "\\vcsasi_dllmain_dependency.dll";
    Require(CopyFileA(parent_fixture_source, parent_path.c_str(), FALSE) != FALSE &&
        CopyFileA(dependency_fixture_source, dependency_path.c_str(), FALSE) != FALSE &&
        CopyFileA(dependency_fixture_source, dllmain_dependency_path.c_str(), FALSE) != FALSE,
        "Could not copy native module install fixtures.");

    char previous_directory[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(previous_directory)), previous_directory);
    Require(previous_length != 0 && previous_length < sizeof(previous_directory),
        "Could not save the current directory for native module installation.");
    const std::string previous_game_root = g_game_root;
    const std::size_t previous_loaded_count = g_loaded_modules.size();
    g_game_root = root;

    modloader_mod_t mod{};
    mod.id = 0x5643534D4Cull;
    modloader_file_t file{};
    file.buffer = parent_path.c_str();
    file.pos_eos = static_cast<std::uint8_t>(parent_path.size());
    file.pos_filedir = static_cast<std::uint8_t>(
        parent_path.find_last_of("\\/") + 1);
    file.hash = 0xA51A51A5u;
    file.parent = &mod;
    LARGE_INTEGER file_size{};
    HANDLE parent_file = CreateFileA(parent_path.c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(parent_file != INVALID_HANDLE_VALUE &&
        GetFileSizeEx(parent_file, &file_size) != FALSE,
        "Could not read the native module fixture size.");
    CloseHandle(parent_file);
    file.size = static_cast<std::uint64_t>(file_size.QuadPart);

    const std::string dllmain_marker_root =
        root + "dllmain-load.marker";
    const std::string dllmain_marker_module =
        module_directory + "\\dllmain-load.marker";
    const std::string dllmain_dynamic_marker_root =
        root + "dllmain-load-dynamic.marker";
    const std::string dllmain_dynamic_marker_module =
        module_directory + "\\dllmain-load-dynamic.marker";
    DeleteFileA(dllmain_marker_root.c_str());
    DeleteFileA(dllmain_marker_module.c_str());
    DeleteFileA(dllmain_dynamic_marker_root.c_str());
    DeleteFileA(dllmain_dynamic_marker_module.c_str());
    Require(SetEnvironmentVariableA("VCSASI_PARENT_DLLMAIN_LOAD_PATH",
                dllmain_dependency_path.c_str()) != FALSE &&
            SetEnvironmentVariableA("VCSASI_PARENT_DLLMAIN_MARKER_PATH",
                dllmain_marker_root.c_str()) != FALSE &&
            SetEnvironmentVariableA("VCSASI_PARENT_DLLMAIN_DYNAMIC_PATH",
                dllmain_dynamic_marker_root.c_str()) != FALSE,
        "Could not configure the dependency loaded from parent DllMain.");

    Require(GetBehaviour(nullptr, &file) == MODLOADER_BEHAVIOUR_YES,
        "The native ASI fixture was not claimed by std.vcsasi.");
    Require(InstallFile(nullptr, &file) == 0,
        "std.vcsasi failed to install a valid native x64 ASI module.");
    SetEnvironmentVariableA("VCSASI_PARENT_DLLMAIN_LOAD_PATH", nullptr);
    SetEnvironmentVariableA("VCSASI_PARENT_DLLMAIN_MARKER_PATH", nullptr);
    SetEnvironmentVariableA("VCSASI_PARENT_DLLMAIN_DYNAMIC_PATH", nullptr);
    Require(g_loaded_modules.size() == previous_loaded_count + 1,
        "The native ASI module was not retained in the loader's installed-module list.");

    HMODULE parent = GetModuleHandleA("vcsasi_parent_fixture.asi");
    HMODULE dependency = GetModuleHandleA("vcsasi_dependency_fixture.dll");
    Require(parent != nullptr && dependency != nullptr,
        "The native ASI module or its imported dependency was not loaded.");

    using GetDllMainDependencyFn = HMODULE (WINAPI *)(void);
    using ReleaseDllMainDependencyFn = BOOL (WINAPI *)(void);
    const auto get_dllmain_dependency =
        reinterpret_cast<GetDllMainDependencyFn>(
            GetProcAddress(parent, "VcsasiParentGetDllMainDependency"));
    const auto release_dllmain_dependency =
        reinterpret_cast<ReleaseDllMainDependencyFn>(
            GetProcAddress(parent, "VcsasiParentReleaseDllMainDependency"));
    HMODULE dllmain_dependency =
        get_dllmain_dependency ? get_dllmain_dependency() : nullptr;
    Require(dllmain_dependency != nullptr && release_dllmain_dependency != nullptr &&
            ContextOwnsModule(g_loaded_modules.back().path_context, dllmain_dependency),
        "A dependency loaded from the parent DllMain was not captured by its module path context.");
    Require(GetFileAttributesA(dllmain_marker_module.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(dllmain_marker_root.c_str()) == INVALID_FILE_ATTRIBUTES,
        "A dependency loaded from DllMain did not receive module-local file redirection.");
    Require(GetFileAttributesA(dllmain_dynamic_marker_module.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(dllmain_dynamic_marker_root.c_str()) == INVALID_FILE_ATTRIBUTES,
        "GetProcAddress from a dependency loaded inside DllMain was not redirected.");
    Require(release_dllmain_dependency() != FALSE &&
            GetModuleHandleA("vcsasi_dllmain_dependency.dll") == nullptr,
        "The dependency loaded from DllMain could not be released independently.");
    TestDynamicGetProcAddressRedirectSymbolCoverage(parent);
    TestDynamicCrtStreamCreateRedirects(parent, root, module_directory);
    Require(GetFileAttributesA(
        (module_directory + "\\dllmain.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "The imported dependency's DllMain did not run from the mod directory.");

    Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not switch to the game root before the native module runtime probe.");

    // A dependency loaded after the parent has completed initialization must
    // receive its path context before its DllMain performs file operations.
    const std::string late_dependency_path =
        module_directory + "\\vcsasi_late_dependency_fixture.dll";
    Require(CopyFileA(absolute_dependency_fixture, late_dependency_path.c_str(), FALSE) != FALSE,
        "Could not copy the late-load dependency fixture.");
    const std::string late_marker_root_path =
        root + "dllmain-late.marker";
    const std::string late_marker_module_path =
        module_directory + "\\dllmain-late.marker";
    DeleteFileA(late_marker_root_path.c_str());
    DeleteFileA(late_marker_module_path.c_str());
    const std::string late_dynamic_root_marker =
        root + "dllmain-late-dynamic.marker";
    const std::string late_dynamic_module_marker =
        module_directory + "\\dllmain-late-dynamic.marker";
    DeleteFileA(late_dynamic_root_marker.c_str());
    DeleteFileA(late_dynamic_module_marker.c_str());
    Require(SetEnvironmentVariableA("VCSASI_DLLMAIN_MARKER_PATH",
        late_marker_root_path.c_str()) != FALSE &&
        SetEnvironmentVariableA("VCSASI_DLLMAIN_DYNAMIC_PATH",
            late_dynamic_root_marker.c_str()) != FALSE,
        "Could not configure the late dependency DllMain path probes.");
    using LoadDependencyDuringRuntimeFn = HMODULE (WINAPI *)(LPCSTR);
    const auto load_dependency_during_runtime =
        reinterpret_cast<LoadDependencyDuringRuntimeFn>(
            GetProcAddress(parent, "VcsasiParentLoadDependencyDuringRuntime"));
    Require(load_dependency_during_runtime != nullptr,
        "The parent fixture did not export its late dependency loader.");
    HMODULE late_dependency =
        load_dependency_during_runtime(late_dependency_path.c_str());
    SetEnvironmentVariableA("VCSASI_DLLMAIN_MARKER_PATH", nullptr);
    SetEnvironmentVariableA("VCSASI_DLLMAIN_DYNAMIC_PATH", nullptr);
    Require(late_dependency != nullptr,
        "The parent plugin could not dynamically load a dependency after initialization.");
    Require(GetFileAttributesA(late_marker_module_path.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(late_marker_root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
        "A late-loaded dependency DllMain did not receive module-local file redirection.");
    Require(GetFileAttributesA(late_dynamic_module_marker.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(late_dynamic_root_marker.c_str()) == INVALID_FILE_ATTRIBUTES,
        "GetProcAddress from a late-loaded dependency DllMain did not receive the module-local redirect.");
    Require(FreeLibrary(late_dependency) != FALSE &&
            GetModuleHandleA("vcsasi_late_dependency_fixture.dll") == nullptr,
        "The late-loaded dependency could not be released independently.");
    DeleteFileA(late_marker_module_path.c_str());
    DeleteFileA(late_dynamic_module_marker.c_str());

    TestDynamicCrtRenameRemoveRedirects(parent, root, module_directory);
    using ParentProbeFn = BOOL (WINAPI *)(void);
    const auto parent_probe = reinterpret_cast<ParentProbeFn>(
        GetProcAddress(parent, "VcsasiParentProbe"));
    Require(parent_probe && parent_probe() != FALSE,
        "The installed native ASI could not call its imported dependency.");
    Require(GetFileAttributesA(
        (module_directory + "\\runtime.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "The installed dependency's runtime file operation was not redirected to the mod directory.");
    Require(GetFileAttributesA((root + "runtime.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "The installed dependency wrote its runtime file into the game root instead of the mod directory.");

    using ParentDynamicProbeFn = BOOL (WINAPI *)(void);
    std::cout << "[native module tests] dynamic WinAPI probe start" << std::endl;
    const auto dynamic_winapi_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicWinApiProbe"));
    Require(dynamic_winapi_probe && dynamic_winapi_probe() != FALSE,
        "The native ASI could not resolve and call CreateFileA dynamically.");
    std::cout << "[native module tests] dynamic WinAPI probe complete" << std::endl;
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-runtime.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CreateFileA was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-runtime.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CreateFileA wrote into the game root.");

    const auto dynamic_wide_winapi_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicWinApiWideProbe"));
    Require(dynamic_wide_winapi_probe && dynamic_wide_winapi_probe() != FALSE,
        "The native ASI could not resolve and call CreateFileW dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-runtime-wide.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CreateFileW was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-runtime-wide.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CreateFileW wrote into the game root.");

    using ParentStatusProbeFn = DWORD (WINAPI *)(void);
    const auto dynamic_winapi_extended_probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicWinApiExtendedProbe"));
    const DWORD dynamic_winapi_status = dynamic_winapi_extended_probe
        ? dynamic_winapi_extended_probe() : MAXDWORD;
    std::cout << "[native module tests] dynamic WinAPI extended status="
        << dynamic_winapi_status << std::endl;
    Require(dynamic_winapi_status == 0,
        "Dynamically resolved ANSI WinAPI extended probe failed; see logged stage code.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-winapi.ini").c_str()) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesA((root + "dynamic-winapi.ini").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved WritePrivateProfileStringA did not create its new INI in the module directory.");
    DeleteFileA((module_directory + "\\dynamic-winapi.ini").c_str());
    const char* profile_files[] = {
        "dynamic-winapi-section.ini", "dynamic-winapi-struct.ini"
    };
    for (const char* name : profile_files) {
        Require(GetFileAttributesA((module_directory + "\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesA((root + name).c_str()) == INVALID_FILE_ATTRIBUTES,
            "Dynamically resolved WritePrivateProfileSection/StructA did not use the module directory.");
        DeleteFileA((module_directory + "\\" + name).c_str());
    }
    const char* dynamic_winapi_files[] = {
        "dynamic-winapi-source.marker", "dynamic-winapi-copy.marker",
        "dynamic-winapi-moved.marker"
    };
    for (const char* name : dynamic_winapi_files) {
        const std::string module_path = module_directory + "\\" + name;
        const std::string root_path = root + name;
        if (std::strcmp(name, "dynamic-winapi-source.marker") == 0) {
            Require(GetFileAttributesA(module_path.c_str()) != INVALID_FILE_ATTRIBUTES &&
                    GetFileAttributesA(root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
                "Dynamically resolved ANSI WinAPI file creation escaped the module directory.");
        } else {
            Require(GetFileAttributesA(module_path.c_str()) == INVALID_FILE_ATTRIBUTES &&
                    GetFileAttributesA(root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
                "Dynamically resolved ANSI WinAPI cleanup left a file behind or wrote to the game root.");
        }
    }


    const std::string existing_directory = root + "absolute-existing-dir";
    const std::string template_directory = root + "absolute-template-dir";
    const std::string new_directory = root + "absolute-new-dir";
    const std::string new_ex_directory = root + "absolute-new-ex-dir";
    Require(CreateDirectoryA(existing_directory.c_str(), nullptr) != FALSE &&
            CreateDirectoryA(template_directory.c_str(), nullptr) != FALSE,
        "Could not prepare absolute directory fixtures for dynamic WinAPI tests.");
    const auto dynamic_directory_probe = reinterpret_cast<DWORD (WINAPI *)(
        LPCSTR, LPCSTR, LPCSTR, LPCSTR)>(
            GetProcAddress(parent, "VcsasiParentDynamicWinApiDirectoryProbe"));
    const DWORD directory_status = dynamic_directory_probe
        ? dynamic_directory_probe(existing_directory.c_str(), new_directory.c_str(),
            template_directory.c_str(), new_ex_directory.c_str()) : MAXDWORD;
    std::cout << "[native module tests] dynamic absolute directory status="
        << directory_status << std::endl;
    Require(directory_status == 0,
        "Dynamically resolved ANSI CreateDirectory/CreateDirectoryEx failed; see stage code.");
    Require(GetFileAttributesA((module_directory + "\\absolute-new-dir").c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA((module_directory + "\\absolute-new-ex-dir").c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(new_directory.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(new_ex_directory.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA((module_directory + "\\absolute-existing-dir").c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(existing_directory.c_str()) != INVALID_FILE_ATTRIBUTES,
        "Absolute ANSI directory paths were not redirected with correct existing/new path semantics.");
    RemoveDirectoryA(new_directory.c_str());
    RemoveDirectoryA(new_ex_directory.c_str());
    RemoveDirectoryA(existing_directory.c_str());
    RemoveDirectoryA(template_directory.c_str());

    const auto dynamic_winapi_wide_extended_probe = reinterpret_cast<ParentStatusProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicWinApiWideExtendedProbe"));
    const DWORD dynamic_winapi_wide_status = dynamic_winapi_wide_extended_probe
        ? dynamic_winapi_wide_extended_probe() : MAXDWORD;
    std::cout << "[native module tests] dynamic WinAPI wide extended status="
        << dynamic_winapi_wide_status << std::endl;
    Require(dynamic_winapi_wide_status == 0,
        "Dynamically resolved wide WinAPI extended probe failed; see logged stage code.");
    std::wstring existing_wide_directory, template_wide_directory;
    std::wstring new_wide_directory, new_wide_ex_directory;
    Require(vcsml_module_path::ToWide(root + "absolute-wide-existing-dir", existing_wide_directory) &&
            vcsml_module_path::ToWide(root + "absolute-wide-template-dir", template_wide_directory) &&
            vcsml_module_path::ToWide(root + "absolute-wide-new-dir", new_wide_directory) &&
            vcsml_module_path::ToWide(root + "absolute-wide-new-ex-dir", new_wide_ex_directory),
        "Could not convert absolute wide directory test paths.");
    Require(CreateDirectoryW(existing_wide_directory.c_str(), nullptr) != FALSE &&
            CreateDirectoryW(template_wide_directory.c_str(), nullptr) != FALSE,
        "Could not prepare absolute wide directory fixtures for dynamic WinAPI tests.");
    const auto dynamic_wide_directory_probe = reinterpret_cast<DWORD (WINAPI *)(
        LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR)>(
            GetProcAddress(parent, "VcsasiParentDynamicWinApiWideDirectoryProbe"));
    const DWORD wide_directory_status = dynamic_wide_directory_probe
        ? dynamic_wide_directory_probe(existing_wide_directory.c_str(), new_wide_directory.c_str(),
            template_wide_directory.c_str(), new_wide_ex_directory.c_str()) : MAXDWORD;
    std::cout << "[native module tests] dynamic absolute wide directory status="
        << wide_directory_status << std::endl;
    Require(wide_directory_status == 0,
        "Dynamically resolved wide CreateDirectory/CreateDirectoryEx failed; see stage code.");
    std::wstring module_wide_new_directory, module_wide_new_ex_directory;
    std::wstring module_wide_existing_directory;
    Require(vcsml_module_path::ToWide(module_directory + "\\absolute-wide-new-dir", module_wide_new_directory) &&
            vcsml_module_path::ToWide(module_directory + "\\absolute-wide-new-ex-dir", module_wide_new_ex_directory) &&
            vcsml_module_path::ToWide(module_directory + "\\absolute-wide-existing-dir", module_wide_existing_directory),
        "Could not convert module directory paths for wide output-path assertions.");
    Require(GetFileAttributesW(module_wide_new_directory.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(module_wide_new_ex_directory.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(new_wide_directory.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(new_wide_ex_directory.c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(module_wide_existing_directory.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(existing_wide_directory.c_str()) != INVALID_FILE_ATTRIBUTES,
        "Absolute wide directory paths were not redirected with correct existing/new path semantics.");
    RemoveDirectoryW(new_wide_directory.c_str());
    RemoveDirectoryW(new_wide_ex_directory.c_str());
    RemoveDirectoryW(existing_wide_directory.c_str());
    RemoveDirectoryW(template_wide_directory.c_str());

    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-winapi-wide.ini").c_str()) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesA((root + "dynamic-winapi-wide.ini").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved WritePrivateProfileStringW did not create its new INI in the module directory.");
    DeleteFileA((module_directory + "\\dynamic-winapi-wide.ini").c_str());
    const char* wide_profile_files[] = {
        "dynamic-winapi-wide-section.ini", "dynamic-winapi-wide-struct.ini"
    };
    for (const char* name : wide_profile_files) {
        Require(GetFileAttributesA((module_directory + "\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesA((root + name).c_str()) == INVALID_FILE_ATTRIBUTES,
            "Dynamically resolved WritePrivateProfileSection/StructW did not use the module directory.");
        DeleteFileA((module_directory + "\\" + name).c_str());
    }
    const char* dynamic_winapi_wide_files[] = {
        "dynamic-winapi-wide-source.marker", "dynamic-winapi-wide-copy.marker",
        "dynamic-winapi-wide-moved.marker"
    };
    for (const char* name : dynamic_winapi_wide_files) {
        const std::string module_path = module_directory + "\\" + name;
        const std::string root_path = root + name;
        if (std::strcmp(name, "dynamic-winapi-wide-source.marker") == 0) {
            Require(GetFileAttributesA(module_path.c_str()) != INVALID_FILE_ATTRIBUTES &&
                    GetFileAttributesA(root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
                "Dynamically resolved wide WinAPI file creation escaped the module directory.");
        } else {
            Require(GetFileAttributesA(module_path.c_str()) == INVALID_FILE_ATTRIBUTES &&
                    GetFileAttributesA(root_path.c_str()) == INVALID_FILE_ATTRIBUTES,
                "Dynamically resolved wide WinAPI cleanup left a file behind or wrote to the game root.");
        }
    }

    std::cout << "[native module tests] dynamic CRT probe start" << std::endl;
    const auto dynamic_crt_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtProbe"));
    Require(dynamic_crt_probe && dynamic_crt_probe() != FALSE,
        "The native ASI could not resolve and call CRT fopen dynamically.");
    std::cout << "[native module tests] dynamic CRT probe complete" << std::endl;
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT fopen was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-crt.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT fopen wrote into the game root.");

    const auto dynamic_wide_crt_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtWideProbe"));
    Require(dynamic_wide_crt_probe && dynamic_wide_crt_probe() != FALSE,
        "The native ASI could not resolve and call _wfopen dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt-wide.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved _wfopen was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-crt-wide.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved _wfopen wrote into the game root.");

    const auto dynamic_crt_open_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtOpenProbe"));
    Require(dynamic_crt_open_probe && dynamic_crt_open_probe() != FALSE,
        "The native ASI could not resolve and call CRT _open dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt-open.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _open was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-crt-open.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _open wrote into the game root.");

    const auto dynamic_crt_unlink_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtUnlinkProbe"));
    Require(dynamic_crt_unlink_probe && dynamic_crt_unlink_probe() != FALSE,
        "The native ASI could not resolve and call CRT _unlink dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt-open.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _unlink did not remove the mod-local file.");

    const auto dynamic_crt_wopen_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtWideOpenProbe"));
    Require(dynamic_crt_wopen_probe && dynamic_crt_wopen_probe() != FALSE,
        "The native ASI could not resolve and call CRT _wopen dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt-wide-open.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _wopen was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-crt-wide-open.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _wopen wrote into the game root.");

    const auto create_enumeration_fixture = [](const std::string& path) {
        HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        static const char contents[] = "module-crt-enumeration-fixture";
        DWORD written = 0;
        const BOOL okay = WriteFile(file, contents,
            static_cast<DWORD>(sizeof(contents) - 1), &written, nullptr);
        CloseHandle(file);
        return okay != FALSE && written == sizeof(contents) - 1;
    };
    Require(create_enumeration_fixture(
        module_directory + "\\dynamic-crt-enum-module.marker") &&
        create_enumeration_fixture(root + "dynamic-crt-enum-root.marker") &&
        create_enumeration_fixture(
            module_directory + "\\dynamic-crt-wide-enum-module.marker") &&
        create_enumeration_fixture(root + "dynamic-crt-wide-enum-root.marker"),
        "Could not create CRT enumeration path fixtures.");

    TestDynamicCrtAccessStatAndWideDirectoryRedirects(parent, root, module_directory);
    TestDynamicCrtFindFirstVariantRedirects(parent);

    using ParentDiagnosticFn = DWORD (WINAPI *)(void);
    const auto dynamic_crt_findfirst_result = reinterpret_cast<ParentDiagnosticFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtFindFirstResult"));
    const DWORD dynamic_crt_findfirst_code = dynamic_crt_findfirst_result
        ? dynamic_crt_findfirst_result() : 0xFFFFFFFFu;
    const auto dynamic_crt_findfirst_name = reinterpret_cast<LPCSTR (WINAPI *)(void)>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtFindFirstName"));
    std::cout << "[native module tests] dynamic CRT _findfirst result="
        << dynamic_crt_findfirst_code << " name="
        << (dynamic_crt_findfirst_name ? dynamic_crt_findfirst_name() : "<unavailable>")
        << std::endl;
    const auto dynamic_crt_findfirst_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtFindFirstProbe"));
    Require(dynamic_crt_findfirst_probe && dynamic_crt_findfirst_probe() != FALSE,
        "Dynamically resolved CRT _findfirst did not enumerate the module-local match.");

    const auto dynamic_crt_findfirst64i32_probe =
        reinterpret_cast<ParentDynamicProbeFn>(
            GetProcAddress(parent, "VcsasiParentDynamicCrtFindFirst64I32Probe"));
    Require(dynamic_crt_findfirst64i32_probe &&
            dynamic_crt_findfirst64i32_probe() != FALSE,
        "Dynamically resolved CRT _findfirst64i32 did not enumerate the module-local match.");
    const auto static_crt_findfirst64i32_probe =
        reinterpret_cast<ParentDynamicProbeFn>(
            GetProcAddress(parent, "VcsasiParentStaticCrtFindFirst64I32Probe"));
    Require(static_crt_findfirst64i32_probe &&
            static_crt_findfirst64i32_probe() != FALSE,
        "Statically imported CRT _findfirst64i32 did not enumerate the module-local match.");

    HMODULE test_ucrt = GetModuleHandleA("ucrtbase.dll");
    const FARPROC host_stat64i32 =
        test_ucrt ? GetProcAddress(test_ucrt, "_stat64i32") : nullptr;
    std::cout << "[native module tests] host UCRT _stat64i32 export="
        << (host_stat64i32 ? "present" : "missing") << std::endl;
    using ParentDwordProbeFn = DWORD (WINAPI*)();
    const auto dynamic_crt_stat64i32_result =
        reinterpret_cast<ParentDwordProbeFn>(
            GetProcAddress(parent, "VcsasiParentDynamicCrtStat64I32Result"));
    const DWORD dynamic_crt_stat64i32_code =
        dynamic_crt_stat64i32_result ? dynamic_crt_stat64i32_result() : MAXDWORD;
    std::cout << "[native module tests] dynamic CRT _stat64i32 result="
        << dynamic_crt_stat64i32_code << std::endl;
    Require(dynamic_crt_stat64i32_code == 0,
        "Dynamically resolved CRT _stat64i32 did not read the module-local file.");
    const auto static_crt_stat_alias_probe =
        reinterpret_cast<ParentDynamicProbeFn>(
            GetProcAddress(parent, "VcsasiParentStaticCrtStatAliasProbe"));
    Require(static_crt_stat_alias_probe &&
            static_crt_stat_alias_probe() != FALSE,
        "Statically imported CRT _stat alias did not read the module-local file.");
    const auto dynamic_crt_wfindfirst_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtWFindFirstProbe"));
    Require(dynamic_crt_wfindfirst_probe && dynamic_crt_wfindfirst_probe() != FALSE,
        "Dynamically resolved CRT _wfindfirst64 did not enumerate the module-local match.");

    const auto dynamic_crt_wfindfirst64i32_probe =
        reinterpret_cast<ParentDynamicProbeFn>(
            GetProcAddress(parent, "VcsasiParentDynamicCrtWFindFirst64I32Probe"));
    Require(dynamic_crt_wfindfirst64i32_probe &&
            dynamic_crt_wfindfirst64i32_probe() != FALSE,
        "Dynamically resolved CRT _wfindfirst64i32 did not enumerate the module-local match.");
    const auto static_crt_wfindfirst64i32_probe =
        reinterpret_cast<ParentDynamicProbeFn>(
            GetProcAddress(parent, "VcsasiParentStaticCrtWFindFirst64I32Probe"));
    Require(static_crt_wfindfirst64i32_probe &&
            static_crt_wfindfirst64i32_probe() != FALSE,
        "Statically imported CRT _wfindfirst64i32 did not enumerate the module-local match.");

    const auto dynamic_crt_stat_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtStatProbe"));
    Require(dynamic_crt_stat_probe && dynamic_crt_stat_probe() != FALSE,
        "The native ASI could not resolve and call CRT _stat64 dynamically.");
    const auto dynamic_crt_wstat_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtWstatProbe"));
    Require(dynamic_crt_wstat_probe && dynamic_crt_wstat_probe() != FALSE,
        "The native ASI could not resolve and call CRT _wstat64 dynamically.");

    const auto dynamic_crt_sopen_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtSopenProbe"));
    Require(dynamic_crt_sopen_probe && dynamic_crt_sopen_probe() != FALSE,
        "The native ASI could not resolve and call CRT _sopen dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt-sopen.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _sopen was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-crt-sopen.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _sopen wrote into the game root.");

    const auto dynamic_crt_wsopen_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtWsopenProbe"));
    Require(dynamic_crt_wsopen_probe && dynamic_crt_wsopen_probe() != FALSE,
        "The native ASI could not resolve and call CRT _wsopen dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt-wsopen.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _wsopen was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-crt-wsopen.marker").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _wsopen wrote into the game root.");

    const auto dynamic_crt_mkdir_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtMkdirProbe"));
    Require(dynamic_crt_mkdir_probe && dynamic_crt_mkdir_probe() != FALSE,
        "The native ASI could not resolve and call CRT _mkdir dynamically.");
    Require((GetFileAttributesA(
        (module_directory + "\\dynamic-crt-dir").c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0,
        "Dynamically resolved CRT _mkdir was not redirected to the mod directory.");
    Require(GetFileAttributesA(
        (root + "dynamic-crt-dir").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _mkdir created a directory in the game root.");

    const auto dynamic_crt_rmdir_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicCrtRmdirProbe"));
    Require(dynamic_crt_rmdir_probe && dynamic_crt_rmdir_probe() != FALSE,
        "The native ASI could not resolve and call CRT _rmdir dynamically.");
    Require(GetFileAttributesA(
        (module_directory + "\\dynamic-crt-dir").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Dynamically resolved CRT _rmdir did not remove the mod-local directory.");

    const std::string shader_path = module_directory + "\\dynamic-shader.hlsl";
    HANDLE shader_file = CreateFileA(shader_path.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(shader_file != INVALID_HANDLE_VALUE,
        "Could not create the dynamic D3DCompiler shader fixture.");
    static const char shader_source[] =
        "float4 main() : SV_Target { return float4(1, 0, 0, 1); }\n";
    DWORD shader_written = 0;
    const BOOL shader_write_ok = WriteFile(shader_file, shader_source,
        static_cast<DWORD>(sizeof(shader_source) - 1), &shader_written, nullptr);
    CloseHandle(shader_file);
    Require(shader_write_ok != FALSE && shader_written == sizeof(shader_source) - 1,
        "Could not write the dynamic D3DCompiler shader fixture.");
    const auto dynamic_d3dcompiler_probe = reinterpret_cast<ParentDynamicProbeFn>(
        GetProcAddress(parent, "VcsasiParentDynamicD3DCompilerProbe"));
    Require(dynamic_d3dcompiler_probe && dynamic_d3dcompiler_probe() != FALSE,
        "Dynamically resolved D3DCompileFromFile could not compile the mod-local shader.");

    // Distinct native plugin filenames must coexist, even when both import
    // the same already-loaded dependency DLL.
    const std::string second_directory = mods_directory + "\\second";
    Require(CreateDirectoryA(second_directory.c_str(), nullptr) != FALSE,
        "Could not create the second native plugin directory.");
    const std::string second_parent_path =
        second_directory + "\\vcsasi_parent_second.asi";
    const std::string second_dependency_path =
        second_directory + "\\vcsasi_dependency_fixture.dll";
    Require(CopyFileA(absolute_parent_fixture, second_parent_path.c_str(), FALSE) != FALSE &&
            CopyFileA(absolute_dependency_fixture, second_dependency_path.c_str(), FALSE) != FALSE,
        "Could not copy the second native plugin fixtures.");
    modloader_mod_t second_mod{};
    second_mod.id = mod.id + 1;
    modloader_file_t second_file{};
    second_file.buffer = second_parent_path.c_str();
    second_file.pos_eos = static_cast<std::uint8_t>(second_parent_path.size());
    second_file.pos_filedir = static_cast<std::uint8_t>(
        second_parent_path.find_last_of("\\/") + 1);
    second_file.hash = file.hash + 1;
    second_file.parent = &second_mod;
    second_file.size = file.size;
    Require(InstallFile(nullptr, &second_file) == 0,
        "A second native x64 plugin with a distinct filename could not coexist.");
    Require(g_loaded_modules.size() == previous_loaded_count + 2 &&
            GetModuleHandleA("vcsasi_parent_second.asi") != nullptr,
        "The second native plugin was not independently retained.");
    Require(UninstallFile(nullptr, &second_file) == 0,
        "The second native x64 plugin could not be uninstalled independently.");
    Require(g_loaded_modules.size() == previous_loaded_count + 1 &&
            GetModuleHandleA("vcsasi_parent_second.asi") == nullptr &&
            GetModuleHandleA("vcsasi_parent_fixture.asi") != nullptr,
        "Uninstalling the second plugin affected the first native plugin.");

    // A different Mod Loader identity must not permit a second image with
    // the same basename to bypass the process-wide module-name conflict guard.
    const std::string conflict_directory = mods_directory + "\\conflict";
    Require(CreateDirectoryA(conflict_directory.c_str(), nullptr) != FALSE,
        "Could not create the duplicate-name conflict directory.");
    const std::string conflict_path =
        conflict_directory + "\\vcsasi_parent_fixture.asi";
    Require(CopyFileA(absolute_parent_fixture, conflict_path.c_str(), FALSE) != FALSE,
        "Could not copy the duplicate-name native plugin fixture.");
    modloader_mod_t conflict_mod{};
    conflict_mod.id = mod.id + 2;
    modloader_file_t conflict_file{};
    conflict_file.buffer = conflict_path.c_str();
    conflict_file.pos_eos = static_cast<std::uint8_t>(conflict_path.size());
    conflict_file.pos_filedir = static_cast<std::uint8_t>(
        conflict_path.find_last_of("\\/") + 1);
    conflict_file.hash = file.hash + 2;
    conflict_file.parent = &conflict_mod;
    conflict_file.size = file.size;
    Require(InstallFile(nullptr, &conflict_file) != 0,
        "A second native plugin with a conflicting basename was unexpectedly loaded.");
    Require(g_loaded_modules.size() == previous_loaded_count + 1 &&
            GetModuleHandleA("vcsasi_parent_fixture.asi") != nullptr,
        "A rejected duplicate-name plugin changed the active native module set.");

    // Repeated install of the same identity is idempotent; ReinstallFile must
    // perform a real unload/reload and leave exactly one retained instance.
    Require(InstallFile(nullptr, &file) == 0 &&
            g_loaded_modules.size() == previous_loaded_count + 1,
        "Repeated installation duplicated the same native module identity.");
    // Remove the first load's marker so the reinstall assertion proves that
    // the dependency was actually unloaded and its DllMain ran again.
    Require(DeleteFileA((module_directory + "\\dllmain.marker").c_str()) != FALSE,
        "Could not remove the first-load DllMain marker before reinstall.");
    Require(ReinstallFile(nullptr, &file) == 0 &&
            g_loaded_modules.size() == previous_loaded_count + 1,
        "Native x64 module reinstall did not unload and reload exactly once.");
    parent = GetModuleHandleA("vcsasi_parent_fixture.asi");
    dependency = GetModuleHandleA("vcsasi_dependency_fixture.dll");
    Require(parent != nullptr && dependency != nullptr &&
            GetFileAttributesA(
                (module_directory + "\\dllmain.marker").c_str()) != INVALID_FILE_ATTRIBUTES,
        "Native x64 reinstall did not reload the module and its DllMain dependency.");

    Require(UninstallFile(nullptr, &file) == 0,
        "std.vcsasi failed to uninstall the native x64 ASI module.");
    Require(g_loaded_modules.size() == previous_loaded_count,
        "The native ASI module remained in the loader's installed-module list after uninstall.");
    Require(GetModuleHandleA("vcsasi_parent_fixture.asi") == nullptr &&
        GetModuleHandleA("vcsasi_dependency_fixture.dll") == nullptr,
        "The native ASI module or its dependency remained loaded after uninstall.");

    g_game_root = previous_game_root;
    Require(SetCurrentDirectoryA(previous_directory) != FALSE,
        "Could not restore the current directory after native module installation.");

    DeleteFileA((module_directory + "\\dllmain.marker").c_str());
    DeleteFileA((module_directory + "\\runtime.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-runtime.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-runtime-wide.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt-wide.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt-open.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt-wide-open.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt-sopen.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt-wsopen.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt-enum-module.marker").c_str());
    DeleteFileA((root + "dynamic-crt-enum-root.marker").c_str());
    DeleteFileA((module_directory + "\\dynamic-crt-wide-enum-module.marker").c_str());
    DeleteFileA((root + "dynamic-crt-wide-enum-root.marker").c_str());
    RemoveDirectoryA((module_directory + "\\dynamic-crt-dir").c_str());
    DeleteFileA(shader_path.c_str());
    DeleteFileA((second_directory + "\\dllmain.marker").c_str());
    DeleteFileA((second_directory + "\\runtime.marker").c_str());
    DeleteFileA(second_parent_path.c_str());
    DeleteFileA(second_dependency_path.c_str());
    DeleteFileA(conflict_path.c_str());
    RemoveDirectoryA(second_directory.c_str());
    RemoveDirectoryA(conflict_directory.c_str());
    DeleteFileA(parent_path.c_str());
    DeleteFileA(dependency_path.c_str());
    DeleteFileA(dllmain_dependency_path.c_str());
    DeleteFileA((module_directory + "\\vcsasi_late_dependency_fixture.dll").c_str());
    DeleteFileA(dllmain_marker_root.c_str());
    DeleteFileA(dllmain_marker_module.c_str());
    DeleteFileA(dllmain_dynamic_marker_root.c_str());
    DeleteFileA(dllmain_dynamic_marker_module.c_str());
    RemoveDirectoryA(module_directory.c_str());
    RemoveDirectoryA(mods_directory.c_str());
    RemoveDirectoryA(modloader_directory.c_str());
    RemoveDirectoryA(temp_name);
}

void TestInstallAndUninstallX86BridgeModule(
    const char* bridge_sample_path, const char* path_stubs_path,
    const char* dependency_path, const char* legacy_fixture_path) {
    Require(bridge_sample_path && bridge_sample_path[0] &&
        path_stubs_path && path_stubs_path[0] &&
        dependency_path && dependency_path[0] &&
        legacy_fixture_path && legacy_fixture_path[0],
        "The x86 bridge sample, path-stub DLL, dependency DLL, and generic legacy ASI paths were not supplied by the test runner.");

    char temp_path[MAX_PATH] = {};
    char temp_name[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "vcs", 0, temp_name) != 0,
        "Could not allocate an x86 bridge install test directory.");
    DeleteFileA(temp_name);
    Require(CreateDirectoryA(temp_name, nullptr) != FALSE,
        "Could not create the x86 bridge install test directory.");

    const std::string root = std::string(temp_name) + "\\";
    const std::string modloader_directory = root + "modloader";
    const std::string mods_directory = modloader_directory + "\\mods";
    const std::string module_directory = mods_directory + "\\bridge-sample";
    Require(CreateDirectoryA(modloader_directory.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(mods_directory.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(module_directory.c_str(), nullptr) != FALSE,
        "Could not create the x86 bridge module directory hierarchy.");

    const std::string module_path =
        module_directory + "\\bridge_sample_x86.asi";
    Require(CopyFileA(bridge_sample_path, module_path.c_str(), FALSE) != FALSE,
        "Could not copy the x86 bridge sample into the Mod Loader directory.");
    const std::string path_stubs_destination =
        module_directory + "\\vcs-bridge-path-stubs-x86.dll";
    Require(CopyFileA(path_stubs_path, path_stubs_destination.c_str(), FALSE) != FALSE,
        "Could not copy the x86 bridge path-stub dependency beside the sample ASI.");
    const std::string dependency_destination =
        module_directory + "\\bridge_dependency_x86.dll";
    Require(CopyFileA(dependency_path, dependency_destination.c_str(), FALSE) != FALSE,
        "Could not copy the x86 bridge runtime dependency beside the sample ASI.");

    const auto write_text = [](const std::string& path, const char* contents) {
        HANDLE output = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        Require(output != INVALID_HANDLE_VALUE,
            "Could not create an x86 bridge path test fixture.");
        const DWORD length = static_cast<DWORD>(std::strlen(contents));
        DWORD written = 0;
        const BOOL okay = WriteFile(output, contents, length, &written, nullptr);
        CloseHandle(output);
        Require(okay != FALSE && written == length,
            "Could not write an x86 bridge path test fixture.");
    };
    write_text(root + "bridge_probe.txt", "bridge-test-ok");
    write_text(root + "bridge_resolve_probe.txt", "resolve-path-ok");
    write_text(root + "bridge_module_probe.txt", "root-translation-ok");
    write_text(module_directory + "\\bridge_module_probe.txt", "module-local-ok");
    write_text(root + "bridge_dependency_probe.txt", "r");
    write_text(module_directory + "\\bridge_dependency_probe.txt", "m");
    write_text(root + "bridge_profile.ini", "[bridge]\r\npath=root-profile\r\n");
    write_text(module_directory + "\\bridge_profile.ini",
        "[bridge]\r\npath=module-profile\r\n");

    const std::string root_cwd_probe_directory = root + "bridge_cwd_probe";
    const std::string module_cwd_probe_directory =
        module_directory + "\\bridge_cwd_probe";
    Require(CreateDirectoryA(root_cwd_probe_directory.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(module_cwd_probe_directory.c_str(), nullptr) != FALSE,
        "Could not create game-root-relative bridge path fixtures.");
    write_text(root_cwd_probe_directory + "\\bridge_cwd_probe.txt", "r");
    write_text(module_cwd_probe_directory + "\\bridge_cwd_probe.txt", "m");

    const std::string root_only_cwd_directory = root + "bridge_root_only_cwd";
    Require(CreateDirectoryA(root_only_cwd_directory.c_str(), nullptr) != FALSE,
        "Could not create root-only bridge CWD fixture.");
    write_text(root_only_cwd_directory + "\\bridge_root_only_probe.txt", "r");

    char previous_directory[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(previous_directory)), previous_directory);
    Require(previous_length != 0 && previous_length < sizeof(previous_directory),
        "Could not save the current directory for x86 bridge installation.");

    const std::string previous_game_root = g_game_root;
    modloader_t loader{};
    loader.gamepath = root.c_str();
    loader.vLog = &TestVLog;
    modloader_plugin_t plugin{};
    plugin.loader = &loader;

    std::cout << "[x86 bridge integration] startup" << std::endl;
    const int startup_result = OnStartup(&plugin);
    ScopedBridgeDispatcherTestThread entity_dispatcher;
    if (startup_result == 0) {
        InitializeBridgeEntityTestFixtures();
        Require(g_engine_dispatcher.WindowThreadId() == 0 &&
                g_engine_dispatcher.OwnerThreadId() == 0,
            "The native module test unexpectedly started with an engine owner thread.");
        std::vector<unsigned char> snapshot_arguments;
        const uint32_t first_cursor = 0;
        const uint32_t page_capacity = 4;
        Require(AppendBridgeTypedValue(1, vcsml_bridge::rpc::ValueUInt32,
                    &first_cursor, sizeof(first_cursor), snapshot_arguments) &&
                AppendBridgeTypedValue(2, vcsml_bridge::rpc::ValueUInt32,
                    &page_capacity, sizeof(page_capacity), snapshot_arguments),
            "Could not construct the no-owner entity snapshot RPC probe.");
        std::vector<unsigned char> snapshot_response;
        uint32_t snapshot_status = vcsml_bridge::rpc::StatusSuccess;
        BridgeRpcServiceEntitySnapshot(nullptr, snapshot_arguments.data(),
            static_cast<uint32_t>(snapshot_arguments.size()),
            snapshot_response, snapshot_status);
        Require(snapshot_status == vcsml_bridge::rpc::StatusUnsupportedFeature,
            "Entity snapshot RPC ran before a game/render owner thread was confirmed.");
        Require(entity_dispatcher.Start(),
            "Could not create and confirm the synthetic game/render owner thread.");
    }
    bool install_ok = false;
    bool worker_created = true;
    bool write_probe_exists = true;
    bool resolved_path_matches = true;
    int uninstall_result = 0;
    bool worker_stopped = true;
    bool shutdown_marker_exists = true;
    bool crash_cleanup_ok = true;
    bool dll_install_ok = false;
    bool dll_worker_created = false;
    bool dll_worker_stopped = false;
    bool dll_write_probe_exists = false;
    bool dll_resolved_path_matches = false;
    int dll_uninstall_result = 1;
    bool dll_shutdown_marker_exists = false;
    std::string dll_shutdown_text;
    std::string shutdown_text;
    bool legacy_asi_behaviour = false;
    bool legacy_asi_install_ok = false;
    bool legacy_asi_worker_created = false;
    bool legacy_asi_worker_stopped = false;
    bool legacy_asi_attach_marker_exists = false;
    bool legacy_asi_detach_marker_exists = false;
    bool legacy_asi_dependency_marker_exists = false;
    bool legacy_asi_dynamic_marker_exists = false;
    bool legacy_asi_dynamic_w_marker_exists = false;
    int legacy_asi_uninstall_result = 1;
    int shutdown_result = 1;

    modloader_mod_t mod{};
    mod.id = 0x5643534D4C584836ull;
    modloader_file_t file{};
    file.buffer = module_path.c_str();
    file.pos_eos = static_cast<std::uint8_t>(module_path.size());
    file.pos_filedir = static_cast<std::uint8_t>(
        module_path.find_last_of("\\/") + 1);
    file.hash = 0xB12D63A5u;
    file.parent = &mod;
    LARGE_INTEGER file_size{};
    HANDLE module_file = CreateFileA(module_path.c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(module_file != INVALID_HANDLE_VALUE &&
        GetFileSizeEx(module_file, &file_size) != FALSE,
        "Could not read the x86 bridge sample size.");
    CloseHandle(module_file);
    file.size = static_cast<std::uint64_t>(file_size.QuadPart);

    if (startup_result == 0) {
        std::cout << "[x86 bridge integration] behavior preflight" << std::endl;
        const int behaviour = GetBehaviour(nullptr, &file);
        if (behaviour == MODLOADER_BEHAVIOUR_YES) {
            install_ok = true;
            // Repeatedly create and retire the isolated worker in one host
            // process. This exercises hook retirement, callback cleanup,
            // pipe shutdown, and worker registry reuse across cycles.
            const unsigned int lifecycle_cycles = 4;
            for (unsigned int cycle = 0; cycle < lifecycle_cycles; ++cycle) {
                // Remove prior-cycle evidence so each pass must recreate its
                // own module-write, resolved-path, and shutdown markers.
                DeleteFileA((module_directory + "\\bridge_write_probe.txt").c_str());
                DeleteFileA((module_directory + "\\bridge_resolve_path_probe.txt").c_str());
                DeleteFileA((module_directory + "\\bridge_shutdown_probe.txt").c_str());
                std::cout << "[x86 bridge integration] install cycle "
                    << (cycle + 1) << "/" << lifecycle_cycles << std::endl;
                HANDLE hook_activity_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                Require(hook_activity_stop != nullptr,
                    "Could not create the host activity event for the x86 hook probe.");
                HANDLE hook_activity_thread = CreateThread(nullptr, 0,
                    [](void* parameter) -> DWORD {
                        HANDLE stop = static_cast<HANDLE>(parameter);
                        while (WaitForSingleObject(stop, 1) == WAIT_TIMEOUT)
                            (void)GetTickCount();
                        return 0;
                    }, hook_activity_stop, 0, nullptr);
                Require(hook_activity_thread != nullptr,
                    "Could not start host activity for the x86 remote-hook probe.");
                const bool cycle_install_ok = InstallFile(nullptr, &file) == 0;
                SetEvent(hook_activity_stop);
                const DWORD hook_activity_wait =
                    WaitForSingleObject(hook_activity_thread, 5000);
                CloseHandle(hook_activity_thread);
                CloseHandle(hook_activity_stop);
                Require(hook_activity_wait == WAIT_OBJECT_0,
                    "The host activity thread did not stop after x86 bridge installation.");
                install_ok = install_ok && cycle_install_ok;
                worker_created = worker_created && g_bridge_workers.size() == 1;
                write_probe_exists = write_probe_exists &&
                    GetFileAttributesA((module_directory +
                        "\\bridge_write_probe.txt").c_str()) != INVALID_FILE_ATTRIBUTES;
                const std::string resolved_marker =
                    module_directory + "\\bridge_resolve_path_probe.txt";
                bool cycle_resolved_path_matches = false;
                if (GetFileAttributesA(resolved_marker.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    std::ifstream resolved_file(resolved_marker, std::ios::binary);
                    const std::string resolved_text{
                        std::istreambuf_iterator<char>(resolved_file),
                        std::istreambuf_iterator<char>()};
                    cycle_resolved_path_matches = _stricmp(
                        resolved_text.c_str(),
                        (root + "bridge_resolve_probe.txt").c_str()) == 0;
                }
                resolved_path_matches = resolved_path_matches &&
                    cycle_resolved_path_matches;

                const bool crash_cycle = cycle + 1 == lifecycle_cycles;
                if (crash_cycle && cycle_install_ok) {
                    // Simulate an abrupt worker process crash after the module
                    // has initialized. Duplicate the handle so host-thread
                    // cleanup cannot invalidate the test's wait handle.
                    HANDLE worker_process = nullptr;
                    if (g_bridge_workers.size() != 1 ||
                        !g_bridge_workers.front()->process ||
                        !DuplicateHandle(GetCurrentProcess(),
                            g_bridge_workers.front()->process,
                            GetCurrentProcess(), &worker_process,
                            0, FALSE, DUPLICATE_SAME_ACCESS)) {
                        crash_cleanup_ok = false;
                    } else {
                        const BOOL terminated = TerminateProcess(worker_process, 77);
                        const DWORD crash_wait = WaitForSingleObject(worker_process, 5000);
                        DWORD crash_exit_code = STILL_ACTIVE;
                        if (crash_wait == WAIT_OBJECT_0)
                            GetExitCodeProcess(worker_process, &crash_exit_code);
                        crash_cleanup_ok = terminated != FALSE &&
                            crash_wait == WAIT_OBJECT_0 && crash_exit_code == 77;
                        CloseHandle(worker_process);
                    }
                }

                std::cout << "[x86 bridge integration] uninstall cycle "
                    << (cycle + 1) << "/" << lifecycle_cycles << std::endl;
                const int cycle_uninstall_result = UninstallFile(nullptr, &file);
                if (cycle_uninstall_result != 0)
                    uninstall_result = cycle_uninstall_result;
                worker_stopped = worker_stopped && g_bridge_workers.empty();
                const bool cycle_shutdown_marker_exists = GetFileAttributesA(
                    (module_directory + "\\bridge_shutdown_probe.txt").c_str()) !=
                    INVALID_FILE_ATTRIBUTES;
                if (crash_cycle) {
                    // A force-terminated worker must not run its shutdown export.
                    crash_cleanup_ok = crash_cleanup_ok && !cycle_shutdown_marker_exists;
                } else {
                    shutdown_marker_exists = shutdown_marker_exists &&
                        cycle_shutdown_marker_exists;
                    if (cycle_shutdown_marker_exists) {
                        std::ifstream shutdown_file(
                            module_directory + "\\bridge_shutdown_probe.txt", std::ios::binary);
                        shutdown_text.assign(
                            std::istreambuf_iterator<char>(shutdown_file),
                            std::istreambuf_iterator<char>());
                    }
                }
                if (!cycle_install_ok || cycle_uninstall_result != 0)
                    break;
            }

            // The same bridge ABI must work when the x86 module is presented
            // as a standalone DLL, not only as an ASI entry point.
            const std::string dll_module_path =
                module_directory + "\\bridge_sample_x86.dll";
            Require(CopyFileA(bridge_sample_path, dll_module_path.c_str(), FALSE) != FALSE,
                "Could not copy the x86 bridge sample as a standalone DLL.");
            file.buffer = dll_module_path.c_str();
            file.pos_eos = static_cast<std::uint8_t>(dll_module_path.size());
            file.pos_filedir = static_cast<std::uint8_t>(
                dll_module_path.find_last_of("\\\\/") + 1);
            const int dll_behaviour = GetBehaviour(nullptr, &file);
            if (dll_behaviour == MODLOADER_BEHAVIOUR_YES) {
                DeleteFileA((module_directory + "\\bridge_write_probe.txt").c_str());
                DeleteFileA((module_directory + "\\bridge_resolve_path_probe.txt").c_str());
                DeleteFileA((module_directory + "\\bridge_shutdown_probe.txt").c_str());
                HANDLE hook_activity_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                Require(hook_activity_stop != nullptr,
                    "Could not create host activity for the x86 DLL hook probe.");
                HANDLE hook_activity_thread = CreateThread(nullptr, 0,
                    [](void* parameter) -> DWORD {
                        HANDLE stop = static_cast<HANDLE>(parameter);
                        while (WaitForSingleObject(stop, 1) == WAIT_TIMEOUT)
                            (void)GetTickCount();
                        return 0;
                    }, hook_activity_stop, 0, nullptr);
                Require(hook_activity_thread != nullptr,
                    "Could not start host activity for the x86 DLL remote-hook probe.");
                dll_install_ok = InstallFile(nullptr, &file) == 0;
                SetEvent(hook_activity_stop);
                const DWORD hook_activity_wait =
                    WaitForSingleObject(hook_activity_thread, 5000);
                CloseHandle(hook_activity_thread);
                CloseHandle(hook_activity_stop);
                Require(hook_activity_wait == WAIT_OBJECT_0,
                    "The host activity thread did not stop after x86 DLL installation.");
                dll_worker_created = g_bridge_workers.size() == 1;
                dll_write_probe_exists = GetFileAttributesA(
                    (module_directory + "\\bridge_write_probe.txt").c_str()) !=
                    INVALID_FILE_ATTRIBUTES;
                const std::string dll_resolved_marker =
                    module_directory + "\\bridge_resolve_path_probe.txt";
                if (GetFileAttributesA(dll_resolved_marker.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    std::ifstream resolved_file(dll_resolved_marker, std::ios::binary);
                    const std::string resolved_text{
                        std::istreambuf_iterator<char>(resolved_file),
                        std::istreambuf_iterator<char>()};
                    dll_resolved_path_matches = _stricmp(
                        resolved_text.c_str(),
                        (root + "bridge_resolve_probe.txt").c_str()) == 0;
                }
                dll_uninstall_result = UninstallFile(nullptr, &file);
                dll_worker_stopped = g_bridge_workers.empty();
                dll_shutdown_marker_exists = GetFileAttributesA(
                    (module_directory + "\\bridge_shutdown_probe.txt").c_str()) !=
                    INVALID_FILE_ATTRIBUTES;
                if (dll_shutdown_marker_exists) {
                    std::ifstream shutdown_file(
                        module_directory + "\\bridge_shutdown_probe.txt", std::ios::binary);
                    dll_shutdown_text.assign(
                        std::istreambuf_iterator<char>(shutdown_file),
                        std::istreambuf_iterator<char>());
                }
            }

            // A plain legacy x86 ASI with no VCSML exports must still enter
            // the original std.asi-style DllMain/path lifecycle. Engine calls
            // remain unavailable until a semantic x64 adapter is supplied.
            const std::string legacy_module_path =
                module_directory + "\\legacy_x86_generic.asi";
            Require(CopyFileA(legacy_fixture_path, legacy_module_path.c_str(), FALSE) != FALSE,
                "Could not copy the generic x86 legacy ASI fixture.");
            file.buffer = legacy_module_path.c_str();
            file.pos_eos = static_cast<std::uint8_t>(legacy_module_path.size());
            file.pos_filedir = static_cast<std::uint8_t>(
                legacy_module_path.find_last_of("\\/") + 1);
            file.hash = 0xA51A51A5u;
            LARGE_INTEGER legacy_file_size{};
            HANDLE legacy_file = CreateFileA(legacy_module_path.c_str(), GENERIC_READ,
                FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            Require(legacy_file != INVALID_HANDLE_VALUE &&
                GetFileSizeEx(legacy_file, &legacy_file_size) != FALSE,
                "Could not read the generic x86 legacy ASI fixture size.");
            CloseHandle(legacy_file);
            file.size = static_cast<std::uint64_t>(legacy_file_size.QuadPart);

            legacy_asi_behaviour =
                GetBehaviour(nullptr, &file) == MODLOADER_BEHAVIOUR_YES;
            if (legacy_asi_behaviour) {
                legacy_asi_install_ok = InstallFile(nullptr, &file) == 0;
                legacy_asi_worker_created = g_bridge_workers.size() == 1;
                legacy_asi_attach_marker_exists = GetFileAttributesA(
                    (module_directory + "\\legacy_dllmain_attach.marker").c_str()) !=
                    INVALID_FILE_ATTRIBUTES;
                const std::string legacy_dependency_marker_path =
                    module_directory + "\\legacy_dependency_loaded.marker";
                for (unsigned int attempt = 0; attempt < 500; ++attempt) {
                    HANDLE marker = CreateFileA(legacy_dependency_marker_path.c_str(),
                        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (marker != INVALID_HANDLE_VALUE) {
                        unsigned char value = 0;
                        DWORD bytes_read = 0;
                        const BOOL read_ok = ReadFile(marker, &value,
                            sizeof(value), &bytes_read, nullptr);
                        CloseHandle(marker);
                        legacy_asi_dependency_marker_exists = read_ok &&
                            bytes_read == 1 && value == static_cast<unsigned char>('m');
                        break;
                    }
                    Sleep(10);
                }
                const std::string legacy_dynamic_marker_path =
                    module_directory + "\\legacy_dynamic_path_loaded.marker";
                for (unsigned int attempt = 0; attempt < 500; ++attempt) {
                    HANDLE marker = CreateFileA(legacy_dynamic_marker_path.c_str(),
                        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (marker != INVALID_HANDLE_VALUE) {
                        unsigned char value = 0;
                        DWORD bytes_read = 0;
                        const BOOL read_ok = ReadFile(marker, &value,
                            sizeof(value), &bytes_read, nullptr);
                        CloseHandle(marker);
                        legacy_asi_dynamic_marker_exists = read_ok &&
                            bytes_read == 1 && value == static_cast<unsigned char>('m');
                        break;
                    }
                    Sleep(10);
                }
                const std::string legacy_dynamic_w_marker_path =
                    module_directory + "\\legacy_dynamic_path_w_loaded.marker";
                for (unsigned int attempt = 0; attempt < 500; ++attempt) {
                    HANDLE marker = CreateFileA(legacy_dynamic_w_marker_path.c_str(),
                        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (marker != INVALID_HANDLE_VALUE) {
                        unsigned char value = 0;
                        DWORD bytes_read = 0;
                        const BOOL read_ok = ReadFile(marker, &value,
                            sizeof(value), &bytes_read, nullptr);
                        CloseHandle(marker);
                        legacy_asi_dynamic_w_marker_exists = read_ok &&
                            bytes_read == 1 && value == static_cast<unsigned char>('m');
                        break;
                    }
                    Sleep(10);
                }
                Sleep(50);
                legacy_asi_uninstall_result = UninstallFile(nullptr, &file);
                legacy_asi_worker_stopped = g_bridge_workers.empty();
                legacy_asi_detach_marker_exists = GetFileAttributesA(
                    (module_directory + "\\legacy_dllmain_detach.marker").c_str()) !=
                    INVALID_FILE_ATTRIBUTES;
            }
            DeleteFileA((module_directory + "\\legacy_dllmain_attach.marker").c_str());
            DeleteFileA((module_directory + "\\legacy_dllmain_detach.marker").c_str());
            DeleteFileA((module_directory + "\\legacy_dependency_loaded.marker").c_str());
            DeleteFileA((module_directory + "\\legacy_dynamic_path_loaded.marker").c_str());
            DeleteFileA((module_directory + "\\legacy_dynamic_path_w_loaded.marker").c_str());
            DeleteFileA(legacy_module_path.c_str());
        }
        shutdown_result = OnShutdown(&plugin);
    }

    g_game_root = previous_game_root;
    Require(SetCurrentDirectoryA(previous_directory) != FALSE,
        "Could not restore the current directory after x86 bridge installation.");

    DeleteFileA((module_directory + "\\bridge_write_probe.txt").c_str());
    DeleteFileA((module_directory + "\\bridge_shutdown_probe.txt").c_str());
    DeleteFileA((module_directory + "\\bridge_resolve_path_probe.txt").c_str());
    DeleteFileA((module_directory + "\\bridge_module_probe.txt").c_str());
    DeleteFileA((module_directory + "\\legacy_dllmain_attach.marker").c_str());
    DeleteFileA((module_directory + "\\legacy_dllmain_detach.marker").c_str());
    DeleteFileA((module_directory + "\\legacy_dependency_loaded.marker").c_str());
    DeleteFileA((root + "bridge_probe.txt").c_str());
    DeleteFileA((root + "bridge_resolve_probe.txt").c_str());
    DeleteFileA((root + "bridge_module_probe.txt").c_str());
    DeleteFileA((root + "bridge_profile.ini").c_str());
    DeleteFileA((module_directory + "\\bridge_profile.ini").c_str());
    DeleteFileA((root_cwd_probe_directory + "\\bridge_cwd_probe.txt").c_str());
    DeleteFileA((module_cwd_probe_directory + "\\bridge_cwd_probe.txt").c_str());
    DeleteFileA((root_only_cwd_directory + "\\bridge_root_only_probe.txt").c_str());
    RemoveDirectoryA(root_cwd_probe_directory.c_str());
    RemoveDirectoryA(module_cwd_probe_directory.c_str());
    RemoveDirectoryA(root_only_cwd_directory.c_str());
    DeleteFileA(module_path.c_str());
    DeleteFileA(path_stubs_destination.c_str());
    DeleteFileA(dependency_destination.c_str());
    RemoveDirectoryA(module_directory.c_str());
    RemoveDirectoryA(mods_directory.c_str());
    RemoveDirectoryA(modloader_directory.c_str());
    RemoveDirectoryA(temp_name);

    Require(startup_result == 0,
        "std.vcsasi failed to initialize the x86 bridge worker path.");
    Require(install_ok,
        "std.vcsasi failed during a repeated bridge-aware x86 ASI installation cycle.");
    Require(worker_created,
        "A bridge-aware x86 ASI lifecycle cycle did not create exactly one worker process.");
    Require(write_probe_exists,
        "The x86 bridge module could not write a file in every lifecycle cycle.");
    Require(resolved_path_matches,
        "The x86 bridge module could not resolve a VCSFS-selected game file path through host RPC.");
    Require(uninstall_result == 0,
        "std.vcsasi failed to uninstall the bridge-aware x86 ASI in every lifecycle cycle.");
    Require(worker_stopped,
        "An x86 bridge worker remained active after a lifecycle cycle.");
    Require(crash_cleanup_ok,
        "The x86 bridge host did not safely retire a worker that crashed after initialization.");
    Require(shutdown_marker_exists && shutdown_text == "shutdown-ok",
        "The x86 bridge shutdown callback did not retain the module translation directory.");
    Require(dll_install_ok && dll_worker_created && dll_worker_stopped,
        "A standalone x86 bridge DLL did not complete its worker lifecycle.");
    Require(dll_uninstall_result == 0,
        "std.vcsasi failed to uninstall the standalone x86 bridge DLL.");
    Require(dll_write_probe_exists && dll_resolved_path_matches,
        "The standalone x86 bridge DLL did not retain module-local and VCSFS path behavior.");
    Require(dll_shutdown_marker_exists && dll_shutdown_text == "shutdown-ok",
        "The standalone x86 bridge DLL did not receive its shutdown callback.");
    Require(legacy_asi_behaviour && legacy_asi_install_ok && legacy_asi_worker_created,
        "std.vcsasi did not install a plain x86 ASI without VCSML exports.");
    Require(legacy_asi_attach_marker_exists,
        "The generic x86 ASI DllMain attach routine did not execute through std.vcsasi.");
    Require(legacy_asi_dependency_marker_exists,
        "The generic x86 ASI did not load its dependency using module-local path translation.");
    Require(legacy_asi_dynamic_marker_exists,
        "The generic x86 ASI did not redirect dynamically resolved CreateFileA through GetProcAddress.");
    Require(legacy_asi_dynamic_w_marker_exists,
        "The generic x86 ASI did not redirect dynamically resolved CreateFileW through GetProcAddress.");
    Require(legacy_asi_uninstall_result == 0 && legacy_asi_worker_stopped,
        "std.vcsasi did not cleanly uninstall the generic x86 ASI worker.");
    Require(legacy_asi_detach_marker_exists,
        "The generic x86 ASI DllMain detach routine did not execute during uninstall.");
    Require(shutdown_result == 0,
        "std.vcsasi failed to shut down after the x86 bridge integration test.");
    if (startup_result == 0) {
        entity_dispatcher.Stop();
        CleanupBridgeEntityTestFixtures();
    }
}

bool ReadBridgeBackpressureExact(HANDLE pipe, void* data, DWORD size) {
    auto* cursor = static_cast<unsigned char*>(data);
    DWORD total = 0;
    while (total < size) {
        DWORD read = 0;
        if (!ReadFile(pipe, cursor + total, size - total, &read, nullptr) ||
            read == 0)
            return false;
        total += read;
    }
    return true;
}

struct BridgeBackpressureReadRequest {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    const std::vector<unsigned char>* payload_a = nullptr;
    const std::vector<unsigned char>* payload_b = nullptr;
    std::uint32_t request_id_a = 0;
    std::uint32_t request_id_b = 0;
    bool success = false;
};

struct BridgeBackpressureWriteRequest {
    BridgeWorker* worker = nullptr;
    HANDLE start_event = nullptr;
    MessageHeader request{};
    const std::vector<unsigned char>* payload = nullptr;
    bool success = false;
    DWORD error = ERROR_SUCCESS;
};

DWORD WINAPI ReadBridgeBackpressureResponses(void* parameter) {
    auto* request = static_cast<BridgeBackpressureReadRequest*>(parameter);
    if (!request || request->pipe == INVALID_HANDLE_VALUE) return 1;

    // Force both writers to encounter backpressure before the client drains.
    Sleep(50);
    for (unsigned int frame = 0; frame < 2; ++frame) {
        MessageHeader response{};
        if (!ReadBridgeBackpressureExact(
                request->pipe, &response, sizeof(response)) ||
            response.magic != kMagic || response.version != kVersion ||
            response.type != (vcsml_bridge::ReadModuleFile | kResponseBit) ||
            response.payload_size > VCSML_BRIDGE_MAX_MESSAGE)
            return 1;

        const std::vector<unsigned char>* expected = nullptr;
        if (response.request_id == request->request_id_a)
            expected = request->payload_a;
        else if (response.request_id == request->request_id_b)
            expected = request->payload_b;
        if (!expected || response.payload_size != static_cast<DWORD>(expected->size()))
            return 1;

        std::vector<unsigned char> actual(response.payload_size);
        if (!actual.empty() &&
            !ReadBridgeBackpressureExact(request->pipe, actual.data(),
                static_cast<DWORD>(actual.size())))
            return 1;
        if (actual != *expected) return 1;
    }

    request->success = true;
    return 0;
}

DWORD WINAPI WriteBridgeBackpressureResponse(void* parameter) {
    auto* request = static_cast<BridgeBackpressureWriteRequest*>(parameter);
    if (!request || !request->worker || !request->payload ||
        WaitForSingleObject(request->start_event, 5000) != WAIT_OBJECT_0)
        return 1;

    request->success = SendBridgeResponse(request->worker, request->request,
        request->payload->data(), static_cast<DWORD>(request->payload->size()));
    request->error = request->success ? ERROR_SUCCESS : GetLastError();
    return request->success ? 0 : 1;
}

void TestBridgeResponseWritesSerializeAndRetryBackpressure() {
    const std::string pipe_name =
        std::string(VCSML_BRIDGE_PIPE_PREFIX) + "_backpressure_" +
        std::to_string(GetCurrentProcessId()) + "_" +
        std::to_string(GetTickCount());
    HANDLE server = CreateNamedPipeA(pipe_name.c_str(),
        PIPE_ACCESS_OUTBOUND,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, nullptr);
    Require(server != INVALID_HANDLE_VALUE,
        "Could not create the nonblocking bridge backpressure test pipe.");

    const BOOL initial_connect = ConnectNamedPipe(server, nullptr);
    const DWORD initial_error = initial_connect ? ERROR_SUCCESS : GetLastError();
    Require(initial_connect || initial_error == ERROR_PIPE_LISTENING,
        "The bridge backpressure test pipe did not enter listening state.");

    HANDLE client = CreateFileA(pipe_name.c_str(), GENERIC_READ, 0, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(client != INVALID_HANDLE_VALUE,
        "Could not connect the bridge backpressure test client.");
    const BOOL connected = ConnectNamedPipe(server, nullptr);
    const DWORD connect_error = connected ? ERROR_SUCCESS : GetLastError();
    Require(connected || connect_error == ERROR_PIPE_CONNECTED,
        "The bridge backpressure test pipe did not accept its client.");

    std::vector<unsigned char> payload_a(VCSML_BRIDGE_MAX_MESSAGE);
    std::vector<unsigned char> payload_b(VCSML_BRIDGE_MAX_MESSAGE / 2);
    for (std::size_t i = 0; i < payload_a.size(); ++i)
        payload_a[i] = static_cast<unsigned char>((i * 37u + 11u) & 0xFFu);
    for (std::size_t i = 0; i < payload_b.size(); ++i)
        payload_b[i] = static_cast<unsigned char>((i * 19u + 73u) & 0xFFu);

    MessageHeader request_a{};
    request_a.magic = kMagic;
    request_a.version = kVersion;
    request_a.type = vcsml_bridge::ReadModuleFile;
    request_a.request_id = 0xBACC1234u;
    MessageHeader request_b{};
    request_b.magic = kMagic;
    request_b.version = kVersion;
    request_b.type = vcsml_bridge::ReadModuleFile;
    request_b.request_id = 0xBACC5678u;

    HANDLE start_event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    Require(start_event != nullptr,
        "Could not create the bridge response writer start event.");

    BridgeWorker worker{};
    worker.pipe = server;
    BridgeBackpressureReadRequest read_request{};
    read_request.pipe = client;
    read_request.payload_a = &payload_a;
    read_request.payload_b = &payload_b;
    read_request.request_id_a = request_a.request_id;
    read_request.request_id_b = request_b.request_id;

    BridgeBackpressureWriteRequest write_a{};
    write_a.worker = &worker;
    write_a.start_event = start_event;
    write_a.request = request_a;
    write_a.payload = &payload_a;
    BridgeBackpressureWriteRequest write_b{};
    write_b.worker = &worker;
    write_b.start_event = start_event;
    write_b.request = request_b;
    write_b.payload = &payload_b;

    HANDLE reader = CreateThread(nullptr, 0,
        &ReadBridgeBackpressureResponses, &read_request, 0, nullptr);
    HANDLE writer_a = CreateThread(nullptr, 0,
        &WriteBridgeBackpressureResponse, &write_a, 0, nullptr);
    HANDLE writer_b = CreateThread(nullptr, 0,
        &WriteBridgeBackpressureResponse, &write_b, 0, nullptr);
    Require(reader != nullptr && writer_a != nullptr && writer_b != nullptr,
        "Could not start the concurrent bridge backpressure test threads.");
    SetEvent(start_event);

    HANDLE writers[] = { writer_a, writer_b };
    DWORD writers_wait = WaitForMultipleObjects(2, writers, TRUE, 12000);
    if (writers_wait != WAIT_OBJECT_0) {
        DisconnectNamedPipe(server);
        CloseHandle(client);
        client = INVALID_HANDLE_VALUE;
        WaitForMultipleObjects(2, writers, TRUE, 1000);
    }
    DWORD reader_wait = WaitForSingleObject(reader, 5000);
    if (reader_wait != WAIT_OBJECT_0) {
        DisconnectNamedPipe(server);
        if (client != INVALID_HANDLE_VALUE) {
            CloseHandle(client);
            client = INVALID_HANDLE_VALUE;
        }
        CancelSynchronousIo(reader);
        reader_wait = WaitForSingleObject(reader, 1000);
    }

    CloseHandle(reader);
    CloseHandle(writer_a);
    CloseHandle(writer_b);
    CloseHandle(start_event);
    DisconnectNamedPipe(server);
    CloseHandle(server);
    if (client != INVALID_HANDLE_VALUE) CloseHandle(client);

    if (!write_a.success || !write_b.success) {
        std::cout << "[bridge backpressure] writer errors: 0x"
            << std::hex << write_a.error << ", 0x" << write_b.error
            << std::dec << std::endl;
    }
    Require(writers_wait == WAIT_OBJECT_0 && write_a.success && write_b.success,
        "Concurrent bridge responses failed under nonblocking pipe backpressure.");
    Require(reader_wait == WAIT_OBJECT_0 && read_request.success,
        "Concurrent bridge response frames were interleaved, truncated or corrupted.");
}

void TestBridgeWorkerStopRetainsTimedOutState() {
    HANDLE process_signal = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    Require(process_signal != nullptr,
        "Could not create the synthetic bridge-process wait handle.");

    modloader_mod_t mod{};
    mod.id = 0xB71D63A9ull;
    const std::string stored_path =
        "modloader\\bridge timeout regression\\bridge_timeout.asi";
    modloader_file_t file{};
    file.buffer = stored_path.c_str();
    file.pos_eos = static_cast<std::uint8_t>(stored_path.size());
    file.pos_filedir = static_cast<std::uint8_t>(
        stored_path.find_last_of("\\\\/") + 1);
    file.parent = &mod;
    std::string key;
    Require(GetRelativeKey(&file, key),
        "Could not build the synthetic bridge module identity.");

    auto* worker = new BridgeWorker();
    worker->identity = MakeIdentity(&file, key);
    worker->process = process_signal;
    worker->pipe = INVALID_HANDLE_VALUE;
    g_bridge_workers.push_back(worker);

    Require(UninstallFile(nullptr, &file) != 0,
        "UninstallFile reported success while the bridge worker was still active.");
    Require(g_bridge_workers.size() == 1 && g_bridge_workers.front() == worker,
        "A worker with an incomplete shutdown was removed from the tracked worker list.");

    Require(SetEvent(process_signal) != FALSE,
        "Could not signal the synthetic bridge process handle.");
    Require(UninstallFile(nullptr, &file) == 0,
        "UninstallFile could not complete after the retained worker stopped.");
    Require(g_bridge_workers.empty(),
        "A fully stopped bridge worker remained in the tracked worker list.");
}

void TestShutdownRetainsUnstoppedBridgeWorker() {
    const std::string previous_game_root = g_game_root;
    const std::string retained_game_root = "C:\\VCS\\Retained\\";
    g_game_root = retained_game_root;

    HANDLE completed_process_signal = CreateEventA(nullptr, TRUE, TRUE, nullptr);
    HANDLE pending_process_signal = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    Require(completed_process_signal != nullptr && pending_process_signal != nullptr,
        "Could not create the synthetic bridge-process wait handles.");

    auto* completed_worker = new BridgeWorker();
    completed_worker->identity = "bridge-shutdown-completed-worker";
    completed_worker->process = completed_process_signal;
    completed_worker->pipe = INVALID_HANDLE_VALUE;
    g_bridge_workers.push_back(completed_worker);

    auto* pending_worker = new BridgeWorker();
    pending_worker->identity = "bridge-shutdown-timeout-regression";
    pending_worker->process = pending_process_signal;
    pending_worker->pipe = INVALID_HANDLE_VALUE;
    g_bridge_workers.push_back(pending_worker);

    OnShutdown(nullptr);
    Require(g_bridge_workers.size() == 1 &&
        g_bridge_workers.front() == pending_worker,
        "OnShutdown stopped processing workers after one bridge worker timed out.");
    Require(g_game_root == retained_game_root,
        "OnShutdown cleared the game-root path while an x86 bridge worker remained resident.");

    Require(SetEvent(pending_process_signal) != FALSE,
        "Could not signal the synthetic pending bridge process handle.");
    OnShutdown(nullptr);
    Require(g_bridge_workers.empty(),
        "OnShutdown did not clean up the retained worker after it stopped.");
    Require(g_game_root == retained_game_root,
        "OnShutdown cleared the game-root path while pinned module state remained resident.");

    g_game_root = previous_game_root;
}

void TestBridgeGameFilePathUsesVcsfsResolver() {
    modloader_plugin_t* previous_plugin = g_plugin;
    const std::string previous_game_root = g_game_root;
    char current_directory[MAX_PATH] = {};
    const DWORD current_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(current_directory)), current_directory);
    Require(current_length != 0 && current_length < sizeof(current_directory),
        "Could not obtain current directory for bridge resolver test.");

    g_game_root = current_directory;
    if (g_game_root.back() != '\\' && g_game_root.back() != '/')
        g_game_root.push_back('\\');

    modloader_t loader{};
    loader.FindSharedData = &MockFindVcsfsSharedData;
    modloader_plugin_t plugin{};
    plugin.loader = &loader;
    g_plugin = &plugin;
    g_test_vcsfs_shared_data = {};
    g_test_vcsfs_shared_data.type = MODLOADER_SHDATA_FUNCTION;
    g_test_vcsfs_shared_data.f =
        reinterpret_cast<void*>(&MockVcsfsResolveGamePath);

    std::string resolved;
    Require(ResolveBridgeGameFilePath("models\\bridge_probe.txd", resolved) &&
        resolved == "C:\\VCSMods\\selected\\probe.txd",
        "The bridge did not prefer the file selected by std.vcsfs.");

    loader.FindSharedData = nullptr;
    Require(ResolveBridgeGameFilePath("models\\bridge_probe.txd", resolved) &&
        resolved == g_game_root + "models\\bridge_probe.txd",
        "The bridge did not preserve the game-root fallback when VCSFS is unavailable.");

    Require(!ResolveBridgeGameFilePath("..\\outside.txt", resolved),
        "The bridge accepted a path traversal outside the game root.");

    g_plugin = previous_plugin;
    g_game_root = previous_game_root;
}


void TestCrtPathRedirectsUseModuleTranslationDirectory() {
    char temp_path[MAX_PATH] = {};
    char temp_name[MAX_PATH] = {};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "vcs", 0, temp_name) != 0,
        "Could not allocate a CRT path-translation test directory.");
    DeleteFileA(temp_name);
    Require(CreateDirectoryA(temp_name, nullptr) != FALSE,
        "Could not create the CRT path-translation test directory.");

    std::string root = temp_name;
    root.push_back('\\');
    const std::string module_directory = root + "mods\\sample";
    Require(CreateDirectoryA((root + "mods").c_str(), nullptr) != FALSE &&
        CreateDirectoryA(module_directory.c_str(), nullptr) != FALSE,
        "Could not create the CRT module translation directory.");

    const std::string ansi_path = module_directory + "\\probe.txt";
    const std::string wide_path = module_directory + "\\wide.txt";
    const std::string fallback_path = root + "fallback.txt";
    {
        std::ofstream output(ansi_path, std::ios::binary);
        output << "module-crt";
        Require(output.good(), "Could not write the ANSI CRT fixture.");
    }
    {
        std::ofstream output(wide_path, std::ios::binary);
        output << "wide-crt";
        Require(output.good(), "Could not write the wide CRT fixture.");
    }
    {
        std::ofstream output(fallback_path, std::ios::binary);
        output << "game-root";
        Require(output.good(), "Could not write the CRT fallback fixture.");
    }

    char previous_directory[MAX_PATH] = {};
    const DWORD previous_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(previous_directory)), previous_directory);
    Require(previous_length != 0 && previous_length < sizeof(previous_directory),
        "Could not save the current directory for CRT path-translation test.");
    Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not set the CRT path-translation test game root.");

    const std::string previous_game_root = g_game_root;
    g_game_root = root;
    ModulePathContext context{};
    context.module = GetModuleHandleA(nullptr);
    context.game_root = root;
    context.translation_directory = module_directory;
    InterlockedExchange(&context.loading, 0);
#pragma warning(push)
#pragma warning(disable: 4996)
    const ULONG_PTR fopen_address = reinterpret_cast<ULONG_PTR>(&::fopen);
    const ULONG_PTR wfopen_address = reinterpret_cast<ULONG_PTR>(&::_wfopen);
#pragma warning(pop)
    context.patches.push_back(vcsml_iat::Patch{
        context.module, nullptr, fopen_address,
        reinterpret_cast<ULONG_PTR>(&RedirectFopen), "fopen"});
    context.patches.push_back(vcsml_iat::Patch{
        context.module, nullptr, wfopen_address,
        reinterpret_cast<ULONG_PTR>(&RedirectWfopen), "_wfopen"});
    context.patches.push_back(vcsml_iat::Patch{
        context.module, nullptr,
        reinterpret_cast<ULONG_PTR>(&::_access),
        reinterpret_cast<ULONG_PTR>(&RedirectAccess), "_access"});
    RegisterModulePathContext(&context);

    bool okay = false;
    FILE* ansi = static_cast<FILE*>(RedirectFopen("probe.txt", "rb"));
    if (ansi) {
        char bytes[32] = {};
        const size_t count = std::fread(bytes, 1, sizeof(bytes), ansi);
        std::fclose(ansi);
        okay = std::string(bytes, count) == "module-crt";
    }
    Require(okay,
        "fopen did not resolve a relative path against the module translation directory.");

    FILE* wide = static_cast<FILE*>(RedirectWfopen(L"wide.txt", L"rb"));
    okay = false;
    if (wide) {
        char bytes[32] = {};
        const size_t count = std::fread(bytes, 1, sizeof(bytes), wide);
        std::fclose(wide);
        okay = std::string(bytes, count) == "wide-crt";
    }
    Require(okay,
        "_wfopen did not resolve a relative path against the module translation directory.");

    Require(RedirectAccess("probe.txt", 0) == 0,
        "_access did not resolve an existing module-relative file.");
    Require(RedirectAccess("fallback.txt", 0) == 0,
        "_access did not preserve the game-root fallback when no module-local file exists.");

    const std::string game_subdirectory = root + "subdir";
    const std::string module_subdirectory = module_directory + "\\subdir";
    Require(CreateDirectoryA(game_subdirectory.c_str(), nullptr) != FALSE &&
        CreateDirectoryA(module_subdirectory.c_str(), nullptr) != FALSE,
        "Could not create the game and module current-directory fixtures.");
    const std::string ansi_cwd_path = module_subdirectory + "\\after_chdir.txt";
    const std::string wide_cwd_path = module_subdirectory + "\\wide_after_chdir.txt";
    {
        std::ofstream output(ansi_cwd_path, std::ios::binary);
        output << "ansi-cwd";
        Require(output.good(), "Could not write the ANSI current-directory fixture.");
    }
    {
        std::ofstream output(wide_cwd_path, std::ios::binary);
        output << "wide-cwd";
        Require(output.good(), "Could not write the wide current-directory fixture.");
    }

    Require(RedirectSetCurrentDirectoryA("subdir") != FALSE,
        "SetCurrentDirectoryA did not preserve the original process-relative behavior.");
    char current_ansi[MAX_PATH] = {};
    DWORD current_ansi_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(current_ansi)), current_ansi);
    Require(current_ansi_length != 0 && current_ansi_length < sizeof(current_ansi) &&
        _stricmp(current_ansi, game_subdirectory.c_str()) == 0,
        "SetCurrentDirectoryA was incorrectly redirected into the module directory.");

    FILE* ansi_cwd = static_cast<FILE*>(RedirectFopen("after_chdir.txt", "rb"));
    okay = false;
    if (ansi_cwd) {
        char bytes[32] = {};
        const size_t count = std::fread(bytes, 1, sizeof(bytes), ansi_cwd);
        std::fclose(ansi_cwd);
        okay = std::string(bytes, count) == "ansi-cwd";
    }
    Require(okay,
        "ANSI CRT path translation did not combine the module directory with the process CWD.");

    Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not restore the game root before the wide current-directory test.");
    Require(RedirectSetCurrentDirectoryW(L"subdir") != FALSE,
        "SetCurrentDirectoryW did not preserve the original process-relative behavior.");
    wchar_t current_wide[MAX_PATH] = {};
    DWORD current_wide_length = GetCurrentDirectoryW(
        static_cast<DWORD>(_countof(current_wide)), current_wide);
    std::wstring expected_wide;
    Require(current_wide_length != 0 && current_wide_length < _countof(current_wide) &&
        vcsml_module_path::ToWide(game_subdirectory, expected_wide) &&
        _wcsicmp(current_wide, expected_wide.c_str()) == 0,
        "SetCurrentDirectoryW was incorrectly redirected into the module directory.");

    FILE* wide_cwd = static_cast<FILE*>(RedirectWfopen(L"wide_after_chdir.txt", L"rb"));
    okay = false;
    if (wide_cwd) {
        char bytes[32] = {};
        const size_t count = std::fread(bytes, 1, sizeof(bytes), wide_cwd);
        std::fclose(wide_cwd);
        okay = std::string(bytes, count) == "wide-cwd";
    }
    Require(okay,
        "Wide CRT path translation did not combine the module directory with the process CWD.");

    Require(SetCurrentDirectoryA(root.c_str()) != FALSE,
        "Could not restore the game root after current-directory tests.");

    UnregisterModulePathContext(&context);
    context.patches.clear();
    g_game_root = previous_game_root;
    SetCurrentDirectoryA(previous_directory);
    DeleteFileA(ansi_path.c_str());
    DeleteFileA(wide_path.c_str());
    DeleteFileA(fallback_path.c_str());
    DeleteFileA(ansi_cwd_path.c_str());
    DeleteFileA(wide_cwd_path.c_str());
    RemoveDirectoryA(module_subdirectory.c_str());
    RemoveDirectoryA(game_subdirectory.c_str());
    RemoveDirectoryA(module_directory.c_str());
    RemoveDirectoryA((root + "mods").c_str());
    RemoveDirectoryA(root.c_str());
}

void TestPathRedirectOutputSemanticsMatchOriginal() {
    std::ifstream source("plugins/vcs/std.vcsasi/vcsasi.cpp");
    Require(source.good(),
        "Could not open std.vcsasi source for path-output semantics checks.");
    const std::string contents(
        (std::istreambuf_iterator<char>(source)),
        std::istreambuf_iterator<char>());
    const char* relative_only_functions[] = {
        "RedirectCreateDirectoryA(", "RedirectCreateDirectoryW(",
        "RedirectCreateDirectoryExA(", "RedirectCreateDirectoryExW(",
        "RedirectD3DXSaveSurfaceToFileA(", "RedirectD3DXSaveSurfaceToFileW(",
        "RedirectD3DWriteBlobToFile("
    };
    for (const char* function : relative_only_functions) {
        const std::size_t begin = contents.find(function);
        const std::size_t end = contents.find("\n}", begin);
        const std::string location_error =
            std::string("Could not locate path redirect: ") + function;
        Require(begin != std::string::npos && end != std::string::npos,
            location_error.c_str());
        const std::string body = contents.substr(begin, end - begin);
        const std::string helper_error =
            std::string("Original Mod Loader absolute-path semantics changed for: ") + function;
        Require(body.find("BuildCandidate") != std::string::npos &&
                body.find("BuildOutputCandidate") == std::string::npos,
            helper_error.c_str());
    }

    const char* new_file_functions[] = {
        "RedirectWritePrivateProfileSectionA(", "RedirectWritePrivateProfileSectionW(",
        "RedirectWritePrivateProfileStringA(", "RedirectWritePrivateProfileStringW(",
        "RedirectWritePrivateProfileStructA(", "RedirectWritePrivateProfileStructW("
    };
    for (const char* function : new_file_functions) {
        const std::size_t begin = contents.find(function);
        const std::size_t end = contents.find("\n}", begin);
        const std::string location_error =
            std::string("Could not locate new-file redirect: ") + function;
        Require(begin != std::string::npos && end != std::string::npos,
            location_error.c_str());
        const std::string body = contents.substr(begin, end - begin);
        const std::string helper_error =
            std::string("New private-profile files must use output-path translation: ") + function;
        Require(body.find("BuildOutputCandidate") != std::string::npos,
            helper_error.c_str());
    }
}


void TestPathRedirectAssignmentsRemainConditional() {
    std::ifstream source("plugins/vcs/std.vcsasi/vcsasi.cpp");
    Require(source.good(),
        "Could not open std.vcsasi source for path-redirect guard regression checks.");

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(source, line)) lines.push_back(line);

    std::size_t guarded_redirects = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].find("resolved = vcsml_module_path::ExtendedLengthPath") ==
            std::string::npos) continue;

        Require(i > 0 && lines[i - 1].find("{") != std::string::npos,
            "A resolved module path assignment is not guarded by its lookup condition.");
        Require(i + 2 < lines.size() &&
                (lines[i + 1].find("path = resolved.c_str();") != std::string::npos ||
                 lines[i + 1].find("file = resolved.c_str();") != std::string::npos) &&
                lines[i + 2].find("}") != std::string::npos,
            "A translated path pointer escaped the successful lookup condition.");
        ++guarded_redirects;
    }

    Require(guarded_redirects >= 30,
        "The expected Win32, CRT, D3DX and BASS path redirect coverage was not found.");
}




void TestDynamicPathRedirectLibraryOwnerCoverage() {
    struct ExpectedRedirect {
        const char* owner;
        const char* symbol;
        ULONG_PTR replacement;
    };
    const ExpectedRedirect expected[] = {
        {"d3dx9_43.dll", "D3DXCreateTextureFromFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileA)},
        {"d3dx9_43.dll", "D3DXCreateTextureFromFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateTextureFromFileW)},
        {"d3dx9_43.dll", "D3DXCompileShaderFromFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileA)},
        {"d3dx9_43.dll", "D3DXCompileShaderFromFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCompileShaderFromFileW)},
        {"d3dx9_43.dll", "D3DXAssembleShaderFromFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileA)},
        {"d3dx9_43.dll", "D3DXAssembleShaderFromFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXAssembleShaderFromFileW)},
        {"d3dx9_43.dll", "D3DXCreateVolumeTextureFromFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileA)},
        {"d3dx9_43.dll", "D3DXCreateVolumeTextureFromFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateVolumeTextureFromFileW)},
        {"d3dx9_43.dll", "D3DXCreateCubeTextureFromFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileA)},
        {"d3dx9_43.dll", "D3DXCreateCubeTextureFromFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateCubeTextureFromFileW)},
        {"d3dx9_43.dll", "D3DXLoadMeshFromXA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXA)},
        {"d3dx9_43.dll", "D3DXLoadMeshFromXW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXLoadMeshFromXW)},
        {"d3dx9_43.dll", "D3DXCreateEffectFromFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileA)},
        {"d3dx9_43.dll", "D3DXCreateEffectFromFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXCreateEffectFromFileW)},
        {"d3dx9_43.dll", "D3DXSaveSurfaceToFileA",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileA)},
        {"d3dx9_43.dll", "D3DXSaveSurfaceToFileW",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DXSaveSurfaceToFileW)},
        {"d3dcompiler_47.dll", "D3DCompileFromFile",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DCompileFromFile)},
        {"d3dcompiler_47.dll", "D3DReadFileToBlob",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DReadFileToBlob)},
        {"d3dcompiler_47.dll", "D3DWriteBlobToFile",
            reinterpret_cast<ULONG_PTR>(&RedirectD3DWriteBlobToFile)},
        {"bass.dll", "BASS_StreamCreateFile",
            reinterpret_cast<ULONG_PTR>(&RedirectBassStreamCreateFile)},
        {"bass.dll", "BASS_MusicLoad",
            reinterpret_cast<ULONG_PTR>(&RedirectBassMusicLoad)},
        {"bass.dll", "BASS_SampleLoad",
            reinterpret_cast<ULONG_PTR>(&RedirectBassSampleLoad)}
    };

    for (const ExpectedRedirect& entry : expected) {
        const ULONG_PTR actual =
            FindDynamicPathRedirect(entry.symbol, entry.owner);
        const std::string error =
            std::string("Dynamic path redirect owner mapping is incorrect for ") +
            entry.owner + "!" + entry.symbol;
        Require(actual == entry.replacement, error.c_str());
    }

    Require(FindDynamicPathRedirect(
                "D3DXCreateTextureFromFileA", "kernelbase.dll") == 0,
        "A D3DX path redirect was incorrectly selected for KernelBase.");
    Require(FindDynamicPathRedirect(
                "BASS_StreamCreateFile", "d3dx9_43.dll") == 0,
        "A BASS path redirect was incorrectly selected for D3DX.");
    Require(FindDynamicPathRedirect(
                "D3DXCreateTextureFromFileA", "d3dx9_43.dll") != 0,
        "The D3DX owner prefix did not select the D3DX path redirect table.");
    Require(FindDynamicPathRedirect(
                "_open", "api-ms-win-crt-filesystem-l1-1-0.dll") ==
            reinterpret_cast<ULONG_PTR>(&RedirectOpen),
        "The API-set CRT owner did not select the CRT path redirect table.");
}

void TestOriginalPathRedirectSymbolCoverage() {
    std::ifstream source("plugins/vcs/std.vcsasi/vcsasi.cpp");
    Require(source.good(),
        "Could not open std.vcsasi source for original path API coverage checks.");
    const std::string contents(
        (std::istreambuf_iterator<char>(source)),
        std::istreambuf_iterator<char>());

    const std::size_t begin = contents.find("bool PatchModulePathImports");
    const std::size_t end = contents.find("void RestoreModulePathImports", begin);
    Require(begin != std::string::npos && end != std::string::npos && end > begin,
        "Could not locate the native module import redirect table.");
    const std::string redirects = contents.substr(begin, end - begin);

    const char* required_symbols[] = {
        "GetModuleFileNameA", "GetModuleFileNameW",
        "SetCurrentDirectoryA", "SetCurrentDirectoryW",
        "CreateDirectoryA", "CreateDirectoryW",
        "CreateDirectoryExA", "CreateDirectoryExW",
        "CreateFileA", "CreateFileW",
        "FindFirstFileA", "FindFirstFileW",
        "FindFirstFileExA", "FindFirstFileExW",
        "GetFileAttributesA", "GetFileAttributesW",
        "GetFileAttributesExA", "GetFileAttributesExW",
        "LoadLibraryA", "LoadLibraryW",
        "LoadLibraryExA", "LoadLibraryExW",
        "GetPrivateProfileIntA", "GetPrivateProfileIntW",
        "GetPrivateProfileSectionA", "GetPrivateProfileSectionW",
        "GetPrivateProfileSectionNamesA", "GetPrivateProfileSectionNamesW",
        "GetPrivateProfileStringA", "GetPrivateProfileStringW",
        "GetPrivateProfileStructA", "GetPrivateProfileStructW",
        "WritePrivateProfileSectionA", "WritePrivateProfileSectionW",
        "WritePrivateProfileStringA", "WritePrivateProfileStringW",
        "WritePrivateProfileStructA", "WritePrivateProfileStructW",
        "fopen", "freopen", "fopen_s", "freopen_s",
        "_wfopen", "_wfreopen", "_wfopen_s", "_wfreopen_s",
        "rename", "remove", "_wrename", "_wremove", "_access", "_waccess",
        "_open", "_wopen", "_sopen", "_wsopen",
        "_stat", "_wstat", "_stat64", "_wstat64",
        "_stat32", "_wstat32", "_stat32i64", "_wstat32i64",
        "_stat64i32", "_wstat64i32", "_stati64", "_wstati64",
        "_findfirst", "_wfindfirst", "_findfirst64", "_wfindfirst64",
        "_findfirsti64", "_wfindfirsti64",
        "_findfirst32", "_wfindfirst32", "_findfirst32i64", "_wfindfirst32i64",
        "_findfirst64i32", "_wfindfirst64i32",
        "_unlink", "_wunlink", "_mkdir", "_wmkdir", "_rmdir", "_wrmdir",
        "D3DXCreateTextureFromFileA", "D3DXCreateTextureFromFileW",
        "D3DXCompileShaderFromFileA", "D3DXCompileShaderFromFileW",
        "D3DXAssembleShaderFromFileA", "D3DXAssembleShaderFromFileW",
        "D3DXCreateVolumeTextureFromFileA", "D3DXCreateVolumeTextureFromFileW",
        "D3DXCreateCubeTextureFromFileA", "D3DXCreateCubeTextureFromFileW",
        "D3DXLoadMeshFromXA", "D3DXLoadMeshFromXW",
        "D3DXCreateEffectFromFileA", "D3DXCreateEffectFromFileW",
        "D3DXSaveSurfaceToFileA", "D3DXSaveSurfaceToFileW",
        "D3DCompileFromFile", "D3DReadFileToBlob", "D3DWriteBlobToFile",
        "BASS_StreamCreateFile", "BASS_MusicLoad", "BASS_SampleLoad"
    };

    for (const char* symbol : required_symbols) {
        const std::string quoted = std::string("\"") + symbol + "\"";
        const std::string error =
            std::string("The original path redirect symbol is missing: ") + symbol;
        Require(redirects.find(quoted) != std::string::npos, error.c_str());
    }

    const std::size_t dynamic_begin =
        contents.find("ULONG_PTR FindDynamicPathRedirect(");
    const std::size_t dynamic_end = contents.find(
        "__declspec(noinline) FARPROC WINAPI RedirectGetProcAddress",
        dynamic_begin);
    Require(dynamic_begin != std::string::npos &&
            dynamic_end != std::string::npos && dynamic_end > dynamic_begin,
        "Could not locate the dynamic GetProcAddress redirect tables.");
    const std::string dynamic_redirects =
        contents.substr(dynamic_begin, dynamic_end - dynamic_begin);
    for (const char* symbol : required_symbols) {
        const std::string quoted = std::string("\"") + symbol + "\"";
        const std::string error =
            std::string("The dynamic GetProcAddress path redirect symbol is missing: ") + symbol;
        Require(dynamic_redirects.find(quoted) != std::string::npos, error.c_str());
    }
    std::ifstream worker_source("bridge/vcs-x86-worker.cpp");
    Require(worker_source.good(),
        "Could not open x86 worker source for CRT path API coverage checks.");
    const std::string worker_contents(
        (std::istreambuf_iterator<char>(worker_source)),
        std::istreambuf_iterator<char>());
    const std::size_t worker_begin =
        worker_contents.find("bool PatchModulePathImports(HMODULE module) {");
    const std::size_t worker_end =
        worker_contents.find("bool PatchLoadedGameModules() {", worker_begin);
    Require(worker_begin != std::string::npos &&
            worker_end != std::string::npos && worker_end > worker_begin,
        "Could not locate the x86 worker import redirect table.");
    const std::string worker_redirects =
        worker_contents.substr(worker_begin, worker_end - worker_begin);
    Require(worker_redirects.find("\"GetProcAddress\"") != std::string::npos &&
            worker_contents.find("RedirectGetProcAddress") != std::string::npos &&
            worker_contents.find("RecordDynamicImport") != std::string::npos,
        "The x86 worker dynamic GetProcAddress path hook is missing.");
    const char* kernel32_symbols[] = {
        "CreateFileA", "CreateFileW", "GetFileAttributesA",
        "GetFileAttributesW", "FindFirstFileA", "LoadLibraryExW"
    };
    for (const char* symbol : kernel32_symbols) {
        const std::string import_call =
            std::string("vcsml_iat::Apply(module, \"KERNEL32.dll\", \"") +
            symbol + "\"";
        Require(worker_redirects.find(import_call) != std::string::npos,
            "The x86 Win32 path import is not restricted to KERNEL32.dll.");
    }
    Require(worker_redirects.find(
        "vcsml_iat::ApplyAnyLibrary(module, \"fopen\"") != std::string::npos,
        "The x86 CRT path imports must remain library-agnostic.");
    const char* x86_crt_symbols[] = {
        "_open", "_wopen", "_sopen", "_wsopen", "_stat", "_wstat",
        "_stat64", "_wstat64", "_stat32", "_wstat32",
        "_stat32i64", "_wstat32i64", "_stat64i32", "_wstat64i32",
        "_stati64", "_wstati64", "_findfirst", "_wfindfirst",
        "_findfirst64", "_wfindfirst64", "_findfirsti64", "_wfindfirsti64",
        "_findfirst32", "_wfindfirst32", "_findfirst32i64", "_wfindfirst32i64",
        "_findfirst64i32", "_wfindfirst64i32",
        "_unlink", "_wunlink", "_mkdir", "_wmkdir", "_rmdir", "_wrmdir"
    };
    for (const char* symbol : x86_crt_symbols) {
        const std::string quoted = std::string("\"") + symbol + "\"";
        const std::string error =
            std::string("The x86 worker CRT path redirect is missing: ") + symbol;
        Require(worker_redirects.find(quoted) != std::string::npos, error.c_str());
    }

}

struct RemoteHookManagerProbe {
    volatile LONG calls = 0;
    volatile LONG last_phase = 0;
    volatile LONG last_result = 0;
    volatile LONG last_signature_id = 0;
    volatile LONG last_argument_count = 0;
};

void __cdecl TestRemoteHookManagerCallback(
    void* context, uint32_t callback_id, uint64_t callback_token,
    uint16_t policy,
    const modloader::vcs_x64::HookCallbackEvent* event) {
    auto* probe = static_cast<RemoteHookManagerProbe*>(context);
    if (!probe || !event ||
        callback_id != 0xD4D4u || callback_token != 0xD4D4000000000001ull ||
        policy != vcsml_bridge::rpc::HookPolicyAfter ||
        event->phase != vcsml_bridge::rpc::HookCallbackPhaseAfter)
        return;
    InterlockedExchange(&probe->last_phase, static_cast<LONG>(event->phase));
    InterlockedExchange(&probe->last_result, static_cast<LONG>(event->original_result));
    InterlockedExchange(&probe->last_signature_id,
        static_cast<LONG>(event->signature_id));
    InterlockedExchange(&probe->last_argument_count,
        static_cast<LONG>(event->argument_count));
    InterlockedIncrement(&probe->calls);
}

void TestProductionRemoteHookManagerIatLifecycle() {
    modloader::vcs_x64::RemoteHookManager manager;
    RemoteHookManagerProbe probe{};
    constexpr uint32_t hook_id = 0xD4D4u;
    constexpr uint64_t hook_token = 0xD4D4000000000001ull;
    constexpr uint32_t callback_id = 0xD4D4u;
    constexpr uint64_t callback_token = 0xD4D4000000000001ull;

    Require(manager.Install(GetModuleHandleA(nullptr), "kernel32.dll",
            "GetTickCount", hook_id, hook_token, callback_id,
            callback_token, vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs,
            vcsml_bridge::rpc::HookPolicyAfter,
            &probe, &TestRemoteHookManagerCallback),
        "The production remote-hook manager could not install an IAT hook in the test executable.");
    Require(manager.ActiveCount() == 1 &&
            manager.HasCallback(&probe, callback_id, callback_token),
        "The production remote-hook manager did not retain the active hook registration.");

    const DWORD original_result = GetTickCount();
    Require(InterlockedCompareExchange(&probe.calls, 0, 0) == 1,
        "The production IAT thunk did not dispatch exactly one callback.");
    Require(static_cast<DWORD>(InterlockedCompareExchange(
                &probe.last_result, 0, 0)) == original_result &&
            InterlockedCompareExchange(&probe.last_phase, 0, 0) ==
                vcsml_bridge::rpc::HookCallbackPhaseAfter,
        "The production IAT thunk did not preserve the original result and after-phase metadata.");
    Require(InterlockedCompareExchange(&probe.last_signature_id, 0, 0) ==
            vcsml_bridge::rpc::HookSignatureWin64UInt32NoArgs &&
            InterlockedCompareExchange(&probe.last_argument_count, 0, 0) == 0,
        "The production IAT thunk reported incorrect no-argument signature metadata.");

    Require(manager.Remove(hook_id, hook_token, &probe),
        "The production remote-hook manager could not restore the original IAT slot.");
    Require(manager.ActiveCount() == 0 &&
            !manager.HasCallback(&probe, callback_id, callback_token),
        "The production remote-hook manager retained an active registration after removal.");
    const LONG calls_after_remove = InterlockedCompareExchange(&probe.calls, 0, 0);
    (void)GetTickCount();
    Require(InterlockedCompareExchange(&probe.calls, 0, 0) == calls_after_remove,
        "The removed remote hook continued dispatching callbacks.");
    Require(manager.HasRetainedStates(),
        "The production remote-hook manager released retired thunk state before process exit.");
}

void TestUserProcessMemoryRangeValidation() {
    auto* memory = static_cast<unsigned char*>(VirtualAlloc(
        nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Require(memory != nullptr, "Could not allocate process-memory range test buffer.");
    const std::uint64_t address = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(memory));
    Require(IsUserProcessAddressRange(address, 4096),
        "A committed user-mode memory range was rejected.");
    Require(!IsUserProcessAddressRange(0, 1),
        "A null process-memory address was accepted.");
    Require(!IsUserProcessAddressRange(UINT64_MAX, 2),
        "An overflowing process-memory range was accepted.");
    Require(IsCommittedMemoryRange(address, 4096, true),
        "A committed single-region process-memory range was rejected.");
    VirtualFree(memory, 0, MEM_RELEASE);
}

void TestRelativePathValidation() {
    std::string normalized;
    Require(NormalizeRelative("mods\\Visuals\\Sky.asi", sizeof("mods\\Visuals\\Sky.asi") - 1, normalized),
        "A valid nested mod path was rejected.");
    Require(normalized == "mods\\visuals\\sky.asi",
        "A valid mod path was not normalized consistently.");

    Require(!NormalizeRelative("mods\\..\\outside.asi", sizeof("mods\\..\\outside.asi") - 1, normalized),
        "A path traversal component was incorrectly accepted.");
}

} // namespace

int main(int argc, char** argv) {
    try {
        Require(argc == 9, "Expected parent, dependency, x86 bridge sample, path-stub, x86 bridge dependency, generic legacy ASI, and VCS plugin API DLL fixture paths.");
        std::cout << "[native module tests] TestAmd64PeAccepted();" << std::endl;
        TestAmd64PeAccepted();
        std::cout << "[native module tests] TestX86PeRejected();" << std::endl;
        TestX86PeRejected();
        std::cout << "[native module tests] TestX86PeAcceptedByBridgeClassifier();" << std::endl;
        TestX86PeAcceptedByBridgeClassifier();
        std::cout << "[native module tests] TestX86BridgeExportDetection(argv[3]);" << std::endl;
        TestX86BridgeExportDetection(argv[3]);
        std::cout << "[native module tests] TestGetBehaviourAcceptsLegacyX86WithoutBridge();" << std::endl;
        TestGetBehaviourAcceptsLegacyX86WithoutBridge();
        std::cout << "[native module tests] TestInstallAndUninstallX86BridgeModule(argv[3], argv[4], argv[5], argv[6]);" << std::endl;
        TestInstallAndUninstallX86BridgeModule(argv[3], argv[4], argv[5], argv[6]);
        std::cout << "[native module tests] TestMalformedOptionalHeaderRejected();" << std::endl;
        TestMalformedOptionalHeaderRejected();
        std::cout << "[native module tests] TestOriginalBehaviourOverrideSemantics();" << std::endl;
        TestOriginalBehaviourOverrideSemantics();
        std::cout << "[native module tests] TestCleoModuleBehaviour();" << std::endl;
        TestCleoModuleBehaviour();
        std::cout << "[native module tests] TestCleoScriptRegistrationAndTranslation();" << std::endl;
        TestCleoScriptRegistrationAndTranslation();
        std::cout << "[native module tests] TestCleoRuntimeDiscovery(argv[1]);" << std::endl;
        TestCleoRuntimeDiscovery(argv[1]);
        std::cout << "[native module tests] TestLoadLibraryFallbackPathRules();" << std::endl;
        TestLoadLibraryFallbackPathRules();
        std::cout << "[native module tests] TestMainExecutableOrderedPathFallback();" << std::endl;
        TestMainExecutableOrderedPathFallback();
        std::cout << "[native module tests] TestLoadLibraryOriginalPathPrecedesModFallback();" << std::endl;
        TestLoadLibraryOriginalPathPrecedesModFallback();
        std::cout << "[native module tests] TestOriginalD3D9ProxyDuplicateSemantics();" << std::endl;
        TestOriginalD3D9ProxyDuplicateSemantics();
        std::cout << "[native module tests] TestOriginalModuleExtensionFiltering();" << std::endl;
        TestWorkerExecutablePathSupportsLongModulePaths();
        TestOriginalModuleExtensionFiltering();
        std::cout << "[native module tests] TestVcsPluginDllRecognition(argv[7], argv[8], argv[2]);" << std::endl;
        TestVcsPluginDllRecognition(argv[7], argv[8], argv[2]);
        std::cout << "[native module tests] TestVcsPluginApiVersionSelection(argv[7], argv[8], argv[2]);" << std::endl;
        TestVcsPluginApiVersionSelection(argv[7], argv[8], argv[2]);
        std::cout << "[native module tests] TestVcsPluginApiInitialization(argv[7], argv[8]);" << std::endl;
        TestVcsPluginApiInitialization(argv[7], argv[8]);
        std::cout << "[native module tests] TestVcsPluginCandidateCountUpdatesExistingContexts();" << std::endl;
        TestVcsPluginCandidateCountUpdatesExistingContexts();
        std::cout << "[native module tests] TestOriginalIncompatibleAsiBinaryChecks();" << std::endl;
        TestOriginalIncompatibleAsiBinaryChecks();
        std::cout << "[native module tests] TestGetModuleFileNameCompatibility();" << std::endl;
        TestGetModuleFileNameCompatibility();
        std::cout << "[native module tests] TestDependencyModuleTrackingAndImportOwnership();" << std::endl;
        TestDependencyModuleTrackingAndImportOwnership();
        std::cout << "[native module tests] TestDynamicDependencyDllPathContext(argv[1], argv[2]);" << std::endl;
        TestDynamicDependencyDllPathContext(argv[1], argv[2]);
        std::cout << "[native module tests] TestSharedDependencyPathContextSurvivesFirstOwnerUnload(argv[1], argv[2]);" << std::endl;
        TestSharedDependencyPathContextSurvivesFirstOwnerUnload(argv[1], argv[2]);
        std::cout << "[native module tests] TestFailedModuleReleaseRetainsLivePathContext(argv[2]);" << std::endl;
        TestFailedModuleReleaseRetainsLivePathContext(argv[2]);
        std::cout << "[native module tests] TestInstallAndUninstallNativeModule(argv[1], argv[2]);" << std::endl;
        TestInstallAndUninstallNativeModule(argv[1], argv[2]);
        std::cout << "[native module tests] TestBridgeResponseWritesSerializeAndRetryBackpressure();" << std::endl;
        TestBridgeResponseWritesSerializeAndRetryBackpressure();
        std::cout << "[native module tests] TestBridgeWorkerStopRetainsTimedOutState();" << std::endl;
        TestBridgeWorkerStopRetainsTimedOutState();
        std::cout << "[native module tests] TestBridgeGameFilePathUsesVcsfsResolver();" << std::endl;
        TestBridgeGameFilePathUsesVcsfsResolver();
        std::cout << "[native module tests] TestCrtPathRedirectsUseModuleTranslationDirectory();" << std::endl;
        TestCrtPathRedirectsUseModuleTranslationDirectory();
        std::cout << "[native module tests] TestPathRedirectAssignmentsRemainConditional();" << std::endl;
        TestPathRedirectOutputSemanticsMatchOriginal();
    TestPathRedirectAssignmentsRemainConditional();
        std::cout << "[native module tests] TestOriginalPathRedirectSymbolCoverage();" << std::endl;
        TestOriginalPathRedirectSymbolCoverage();
        std::cout << "[native module tests] TestDynamicPathRedirectLibraryOwnerCoverage();" << std::endl;
        TestDynamicPathRedirectLibraryOwnerCoverage();
        std::cout << "[native module tests] TestProductionRemoteHookManagerIatLifecycle();" << std::endl;
        TestProductionRemoteHookManagerIatLifecycle();
        std::cout << "[native module tests] TestUserProcessMemoryRangeValidation();" << std::endl;
        TestUserProcessMemoryRangeValidation();
        std::cout << "[native module tests] TestRelativePathValidation();" << std::endl;
        TestRelativePathValidation();
        std::cout << "[native module tests] TestShutdownRetainsUnstoppedBridgeWorker();" << std::endl;
        TestShutdownRetainsUnstoppedBridgeWorker();
        std::cout << "VCS native module tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VCS native module tests failed: " << error.what() << "\n";
        return 1;
    }
}
