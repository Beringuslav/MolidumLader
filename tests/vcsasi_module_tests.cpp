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

void TestGetBehaviourRejectsLegacyX86WithoutBridge() {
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

    Require(GetBehaviour(nullptr, &file) == MODLOADER_BEHAVIOUR_NO,
        "A legacy x86 ASI without VCS bridge exports was incorrectly claimed by std.vcsasi.");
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

    // A real x86 .cleo image without the VCS bridge ABI must not be reported
    // as supported merely because its extension is recognized.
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

    // LINK/2012 std.asi registers CLEO scripts separately from PE modules.
    // They remain available to path translation even before a compatible CLEO
    // runtime is present; only runtime execution is conditional on CLEO itself.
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

    char unique_path[MAX_PATH]{};
    char temp_path[MAX_PATH]{};
    Require(GetTempPathA(MAX_PATH, temp_path) != 0 &&
        GetTempFileNameA(temp_path, "clo", 0, unique_path) != 0,
        "Could not allocate a unique CLEO script test directory.");
    DeleteFileA(unique_path);
    Require(CreateDirectoryA(unique_path, nullptr) != FALSE,
        "Could not create the CLEO script test directory.");
    const std::string previous_root = g_game_root;
    g_game_root = NormalizeRoot(std::string(unique_path) + "\\");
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
    auto write_fixture = [](const std::string& path) {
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
            g_cleo_scripts.front().translation_directory == scripts_dir,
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
            mission_info.is_mission && mission_info.translation_directory == pack_dir,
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
    g_game_root = previous_root;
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

void TestInstallAndUninstallX86BridgeModule(
    const char* bridge_sample_path, const char* path_stubs_path,
    const char* dependency_path) {
    Require(bridge_sample_path && bridge_sample_path[0] &&
        path_stubs_path && path_stubs_path[0] &&
        dependency_path && dependency_path[0],
        "The x86 bridge sample, path-stub DLL, and dependency DLL paths were not supplied by the test runner.");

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
};

void __cdecl TestRemoteHookManagerCallback(
    void* context, uint32_t callback_id, uint64_t callback_token,
    uint16_t policy, uint32_t phase, uint32_t original_result) {
    auto* probe = static_cast<RemoteHookManagerProbe*>(context);
    if (!probe || callback_id != 0xD4D4u || callback_token != 0xD4D4000000000001ull ||
        policy != vcsml_bridge::rpc::HookPolicyAfter ||
        phase != vcsml_bridge::rpc::HookCallbackPhaseAfter)
        return;
    InterlockedExchange(&probe->last_phase, static_cast<LONG>(phase));
    InterlockedExchange(&probe->last_result, static_cast<LONG>(original_result));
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
            callback_token, vcsml_bridge::rpc::HookPolicyAfter,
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
        Require(argc == 8, "Expected parent, dependency, x86 bridge sample, path-stub, x86 bridge dependency, and VCS plugin API DLL fixture paths.");
        std::cout << "[native module tests] TestAmd64PeAccepted();" << std::endl;
        TestAmd64PeAccepted();
        std::cout << "[native module tests] TestX86PeRejected();" << std::endl;
        TestX86PeRejected();
        std::cout << "[native module tests] TestX86PeAcceptedByBridgeClassifier();" << std::endl;
        TestX86PeAcceptedByBridgeClassifier();
        std::cout << "[native module tests] TestX86BridgeExportDetection(argv[3]);" << std::endl;
        TestX86BridgeExportDetection(argv[3]);
        std::cout << "[native module tests] TestGetBehaviourRejectsLegacyX86WithoutBridge();" << std::endl;
        TestGetBehaviourRejectsLegacyX86WithoutBridge();
        std::cout << "[native module tests] TestInstallAndUninstallX86BridgeModule(argv[3], argv[4], argv[5]);" << std::endl;
        TestInstallAndUninstallX86BridgeModule(argv[3], argv[4], argv[5]);
        std::cout << "[native module tests] TestMalformedOptionalHeaderRejected();" << std::endl;
        TestMalformedOptionalHeaderRejected();
        std::cout << "[native module tests] TestOriginalBehaviourOverrideSemantics();" << std::endl;
        TestOriginalBehaviourOverrideSemantics();
        std::cout << "[native module tests] TestCleoModuleBehaviour();" << std::endl;
        TestCleoModuleBehaviour();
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
        std::cout << "[native module tests] TestVcsPluginDllRecognition(argv[6], argv[7], argv[2]);" << std::endl;
        TestVcsPluginDllRecognition(argv[6], argv[7], argv[2]);
        std::cout << "[native module tests] TestVcsPluginApiVersionSelection(argv[6], argv[7], argv[2]);" << std::endl;
        TestVcsPluginApiVersionSelection(argv[6], argv[7], argv[2]);
        std::cout << "[native module tests] TestVcsPluginApiInitialization(argv[6], argv[7]);" << std::endl;
        TestVcsPluginApiInitialization(argv[6], argv[7]);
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
