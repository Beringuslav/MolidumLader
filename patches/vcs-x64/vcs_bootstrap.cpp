#if !defined(MODLOADER_VCS_X64)
#error vcs_bootstrap.cpp must only be compiled for the VCS x64 target.
#endif

#include <stdinc.hpp>
#include "loader.hpp"
#include <d3d9.h>
#include <intrin.h>
#include <cstring>
#include <cstdio>

#include <modloader/vcs_x64/target_profile.hpp>
#include <modloader/vcs_x64/game_lifecycle.hpp>
#include <modloader/vcs_x64/iat_hook.hpp>
#include <modloader/vcs_x64/inline_hook.hpp>
#include <modloader/vcs_x64/menu_table_runtime.hpp>
#include <modloader/vcs_x64/menu_extender_backend.hpp>
#include <modloader/vcs_x64/menu_hook_profile.hpp>
#include <modloader/vcs_x64/d3d9_device_registry.hpp>

extern Loader loader;

modloader::vcs_x64::menu::MenuExtenderBackend* GetVcsMenuExtenderBackend();

namespace {

using namespace modloader::vcs_x64;

BootstrapProfile g_profile;
IatHook g_bootstrap_hooks[4];
IatHook g_direct3d_create9_hook;
IatHook g_create_device_hook;
struct D3D9VtableHooks {
    PVOID* vtable = nullptr;
    IatHook release;
    IatHook reset;
    IatHook present;
    bool occupied = false;
    bool poisoned = false;
};
D3D9VtableHooks g_d3d9_vtable_hooks[8]{};
SRWLOCK g_d3d9_vtable_hooks_lock = SRWLOCK_INIT;
modloader::vcs_x64::d3d9::DeviceRegistry g_d3d9_device_registry;
struct D3D9DeviceBinding { IDirect3DDevice9* device = nullptr; modloader::vcs_x64::d3d9::DeviceHandle handle{}; };
SRWLOCK g_d3d9_device_bindings_lock = SRWLOCK_INIT;
D3D9DeviceBinding g_d3d9_device_bindings[8]{};
SRWLOCK g_overlay_host_module_lock = SRWLOCK_INIT;
HMODULE g_pinned_overlay_host_module = nullptr;
InlineHook g_menu_input_hook;
InlineHook g_menu_action_wheel_hook;
InlineHook g_menu_action_enter_hook;
InlineHook g_menu_draw_hook;
InlineHook g_menu_state_text_hook;
struct MenuInputScope {
    modloader::vcs_x64::menu::UserInputInfo info{};
    bool action_dispatched = false;
    bool action_cancelled = false;
    bool enter_was_requested = false;
};
thread_local MenuInputScope* g_current_menu_input = nullptr;
modloader::vcs_x64::menu::ExtendedMenuTableState g_menu_table;
modloader::vcs_x64::menu::MenuExtenderBackend g_menu_backend;
volatile LONG g_startup_state = 0;
volatile LONG g_menu_diagnostic_written = 0;
volatile LONG g_menu_state_text_calls = 0;
volatile LONG g_menu_input_diagnostic_count = 0;
modloader::vcs_x64::VcsGameLifecycleProfile g_game_lifecycle{};
volatile LONG g_game_lifecycle_resolution_state = 0;
volatile LONG g_last_logged_game_started = -1;
volatile LONG g_last_logged_game_loaded = -1;

void WriteVcsMenuDiagnostic(const char* message) {
    FILE* file = nullptr;
    if (fopen_s(&file, "modloader-vcs-menu.log", "a") != 0 || !file) return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::fprintf(file, "[%04u-%02u-%02u %02u:%02u:%02u] %s\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
        message ? message : "(no details)");
    std::fclose(file);
}

void FormatReadableBytes(const void* address, char* output, std::size_t output_size) {
    if (!output || output_size == 0) return;
    output[0] = '\0';
    if (!address) {
        strcpy_s(output, output_size, "(null)");
        return;
    }

    unsigned char bytes[16]{};
    SIZE_T bytes_read = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), address, bytes, sizeof(bytes), &bytes_read) ||
        bytes_read == 0) {
        strcpy_s(output, output_size, "(unreadable)");
        return;
    }

    std::size_t used = 0;
    for (SIZE_T i = 0; i < bytes_read && used + 4 < output_size; ++i) {
        const int written = sprintf_s(output + used, output_size - used,
            i == 0 ? "%02X" : " %02X", bytes[i]);
        if (written <= 0) break;
        used += static_cast<std::size_t>(written);
    }
}

void WriteVcsMenuImageDiagnostics(HMODULE module) {
    if (!module) { WriteVcsMenuDiagnostic("PE diagnostics: null game module"); return; }
    const auto* base = reinterpret_cast<const std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000) {
        WriteVcsMenuDiagnostic("PE diagnostics: invalid DOS header"); return;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) { WriteVcsMenuDiagnostic("PE diagnostics: invalid NT signature"); return; }
    char line[512]{};
    sprintf_s(line, "PE identity: machine=0x%04X magic=0x%04X timestamp=0x%08X expected=0x%08X image_size=0x%08X expected_size=0x02609000 preferred_image_base=0x%llX runtime_module_base=0x%llX entry_rva=0x%08X",
        nt->FileHeader.Machine, nt->OptionalHeader.Magic, nt->FileHeader.TimeDateStamp,
        menu::kExpectedImageTimestamp, nt->OptionalHeader.SizeOfImage,
        static_cast<unsigned long long>(nt->OptionalHeader.ImageBase),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(module)),
        nt->OptionalHeader.AddressOfEntryPoint);
    WriteVcsMenuDiagnostic(line);

    // The target's menu code may be split across multiple executable PE
    // sections. Record every executable section and its table-reference
    // signature so runtime findings can be compared with the offline audit.
    const std::uintptr_t table_address =
        reinterpret_cast<std::uintptr_t>(module) + menu::kScreenTableRva;
    auto* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
        const std::size_t section_size = (std::max)(
            static_cast<std::size_t>(section->Misc.VirtualSize),
            static_cast<std::size_t>(section->SizeOfRawData));
        if (section->VirtualAddress >= nt->OptionalHeader.SizeOfImage ||
            section_size == 0 ||
            section_size > nt->OptionalHeader.SizeOfImage - section->VirtualAddress)
            continue;

        const auto* code = base + section->VirtualAddress;
        const auto code_address = reinterpret_cast<std::uintptr_t>(code);
        menu::TableReferenceCounts resolved{};
        menu::CountTableReferences(code, section_size, code_address,
                                   table_address, resolved);
        menu::TableReferenceCounts raw{};
        for (std::size_t offset = 0; offset + 7 <= section_size; ++offset) {
            const auto* instruction = code + offset;
            if (instruction[0] == 0x48 && instruction[1] == 0x8D &&
                (instruction[2] == 0x0D || instruction[2] == 0x15)) {
                if (instruction[2] == 0x0D) ++raw.rcx;
                else ++raw.rdx;
            } else if (instruction[0] == 0x4C && instruction[1] == 0x8D &&
                       instruction[2] == 0x05) {
                ++raw.r8;
            }
        }

        char section_line[384]{};
        char section_name[9]{};
        std::memcpy(section_name, section->Name, 8);
        sprintf_s(section_line,
            "PE executable section '%s': rva=0x%08X size=0x%zX raw=0x%08X flags=0x%08X; target LEA=%zu/%zu/%zu; raw LEA=%zu/%zu/%zu",
            section_name, section->VirtualAddress, section_size,
            section->SizeOfRawData, section->Characteristics,
            resolved.rcx, resolved.rdx, resolved.r8,
            raw.rcx, raw.rdx, raw.r8);
        WriteVcsMenuDiagnostic(section_line);
    }

    if (nt->OptionalHeader.SizeOfImage < menu::kScreenTableRva + menu::kScreenCount * menu::kScreenSize) return;
    auto* screens = reinterpret_cast<menu::MenuScreen*>(const_cast<std::uint8_t*>(base) + menu::kScreenTableRva);
    const bool valid = menu::ValidateMenuTable(base, nt->OptionalHeader.SizeOfImage, screens);
    sprintf_s(line, "Menu table signatures: valid=%u start='%.*s' pause='%.*s' graphics='%.*s' joystick='%.*s' start_exit=%u pause_exit=%u outro_empty=%u",
        valid ? 1u : 0u, 7, screens[menu::kStartMenuPage].name, 7, screens[menu::kPauseMenuPage].name,
        7, screens[menu::kGraphicsSettingsPage].name, 7, screens[menu::kDetectJoystickPage].name,
        menu::ValidateExitEntry(screens[menu::kStartMenuPage], 2) ? 1u : 0u,
        menu::ValidateExitEntry(screens[menu::kPauseMenuPage], 6) ? 1u : 0u,
        menu::IsEmptyScreen(screens[menu::kOutroPage]) ? 1u : 0u);
    WriteVcsMenuDiagnostic(line);
}

using Direct3DCreate9Fn = IDirect3D9* (WINAPI*)(UINT);
using CreateDeviceFn = HRESULT (WINAPI*)(
    IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
using PresentFn = HRESULT (WINAPI*)(
    IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using ResetFn = HRESULT (WINAPI*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using DeviceReleaseFn = ULONG (WINAPI*)(IDirect3DDevice9*);
using MenuInputFn = void(__fastcall*)(
    void*, std::uint8_t, std::uint8_t, std::uint8_t, std::uint8_t, std::int8_t);
using MenuActionWheelFn = void(__fastcall*)(void*, int);
using MenuActionEnterFn = void(__fastcall*)(void*);
using MenuDrawFn = void(__fastcall*)(void*, std::uint8_t);
using MenuStateTextFn = const wchar_t*(__fastcall*)(void*, const char*);

constexpr std::uint32_t kMenuDrawRoutineRva = 0x0060D860u;
constexpr std::uint32_t kMenuStateTextRoutineRva = 0x00895E00u;
constexpr std::uint32_t kMenuInputRoutineRva = 0x00626530u;
constexpr std::uint32_t kMenuActionWheelRoutineRva = 0x00600AC0u;
constexpr std::uint32_t kMenuActionEnterRoutineRva = 0x00625E80u;
constexpr std::uint8_t kMenuInputRoutinePrologue[modloader::vcs_x64::kAbsoluteJumpSize] = {
    0x44, 0x88, 0x4C, 0x24, 0x20,
    0x44, 0x88, 0x44, 0x24, 0x18,
    0x88, 0x54, 0x24, 0x10
};
constexpr std::uint8_t kMenuActionWheelRoutinePrologue[18] = {
    0x89, 0x54, 0x24, 0x10,
    0x48, 0x89, 0x4C, 0x24, 0x08,
    0x55, 0x57,
    0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00
};
constexpr std::uint8_t kMenuActionEnterRoutinePrologue[14] = {
    0x48, 0x89, 0x4C, 0x24, 0x08,
    0x55, 0x57,
    0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00
};
constexpr std::uint8_t kMenuDrawRoutinePrologue[16] = {
    0x88, 0x54, 0x24, 0x10,
    0x48, 0x89, 0x4C, 0x24, 0x08,
    0x55, 0x57,
    0xB8, 0x38, 0x10, 0x00, 0x00
};
constexpr std::uint8_t kMenuStateTextRoutinePrologue[19] = {
    0x48, 0x89, 0x54, 0x24, 0x10,
    0x48, 0x89, 0x4C, 0x24, 0x08,
    0x55, 0x57,
    0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00
};

using CreateFileAFn = HANDLE(WINAPI*)(
    LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileWFn = HANDLE(WINAPI*)(
    LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using FindFirstFileAFn = HANDLE(WINAPI*)(LPCSTR, LPWIN32_FIND_DATAA);
using FindFirstFileExWFn = HANDLE(WINAPI*)(
    LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);

void RemoveBootstrapHooks() {
    for (int i = 3; i >= 0; --i) {
        if (g_bootstrap_hooks[i].installed)
            RemoveIatHook(g_bootstrap_hooks[i]);
    }
}

void EnsureLoaderStarted() {
    const LONG previous = InterlockedCompareExchange(&g_startup_state, 1, 0);
    if (previous == 0) {
        // Restore the original imports before Loader::Startup loads plugins.
        // std.vcsfs will then install the fully validated overlay hooks.
        RemoveBootstrapHooks();
        loader.Startup();
        InterlockedExchange(&g_startup_state, 2);
    } else {
        // Another thread entered a bootstrap hook at the same time.
        while (InterlockedCompareExchange(&g_startup_state, 0, 0) == 1)
            Sleep(0);
    }
}

void PublishVcsGameLifecycleFlags(bool has_game_started, bool has_game_loaded) {
    loader.has_game_started = has_game_started ? 1 : 0;
    loader.has_game_loaded = has_game_loaded ? 1 : 0;

    const LONG started = has_game_started ? 1 : 0;
    const LONG loaded = has_game_loaded ? 1 : 0;
    const LONG previous_started = InterlockedExchange(
        &g_last_logged_game_started, started);
    const LONG previous_loaded = InterlockedExchange(
        &g_last_logged_game_loaded, loaded);
    if (previous_started != started || previous_loaded != loaded) {
        if (loader.Log) {
            loader.Log("VCS game lifecycle: has_game_started=%ld, has_game_loaded=%ld",
                started, loaded);
        }

        // The original x86 Mod Loader plugin API exposes these flags through
        // modloader_t. Keep the worker's copy synchronized with the x64 game.
        // BroadcastGameState coalesces all plugins sharing the same worker
        // session, and the session suppresses unchanged state records.
        modloader::vcs_legacy_plugin::LegacyPluginWorker::BroadcastGameState(
            has_game_started, has_game_loaded);
    }
}

void UpdateVcsGameLifecycle() {
    LONG resolution = InterlockedCompareExchange(
        &g_game_lifecycle_resolution_state, 0, 0);
    if (resolution == 0 && InterlockedCompareExchange(
            &g_game_lifecycle_resolution_state, 1, 0) == 0) {
        const bool resolved = modloader::vcs_x64::ResolveVcsGameLifecycleProfile(
            GetModuleHandleW(nullptr), g_game_lifecycle);
        InterlockedExchange(&g_game_lifecycle_resolution_state, resolved ? 2 : -1);
        if (resolved) {
            const char* message = g_game_lifecycle.get_player_ped
                ? "VCS game lifecycle adapter resolved; player readiness is available."
                : "VCS game lifecycle adapter resolved; player readiness is unavailable.";
            OutputDebugStringA(message);
            OutputDebugStringA("\n");
            if (loader.Log) loader.Log("%s", message);
        } else {
            const char* message = "VCS game lifecycle signatures did not resolve; original plugin state flags remain false.";
            OutputDebugStringA(message);
            OutputDebugStringA("\n");
            if (loader.Log) loader.Log("Warning: %s", message);
        }
        resolution = resolved ? 2 : -1;
    }

    if (resolution != 2) {
        PublishVcsGameLifecycleFlags(false, false);
        return;
    }

    modloader::vcs_x64::VcsGameLifecycleFlags flags{};
    if (!modloader::vcs_x64::ReadVcsGameLifecycleFlags(g_game_lifecycle, flags)) {
        PublishVcsGameLifecycleFlags(false, false);
        return;
    }

    PublishVcsGameLifecycleFlags(
        flags.has_game_started, flags.has_game_loaded);
}

template <typename Fn>
Fn GetCurrentImport(PVOID* slot, const IatHook& bootstrap, PVOID bootstrap_function) {
    PVOID current = slot ? *slot : nullptr;
    if (!current || current == bootstrap_function)
        current = bootstrap.original;
    return reinterpret_cast<Fn>(current);
}

void __fastcall VcsMenuInputDetour(
    void* menu_manager, std::uint8_t down, std::uint8_t up,
    std::uint8_t enter, std::uint8_t exit, std::int8_t wheel) {
    auto* backend = GetVcsMenuExtenderBackend();
    MenuInputScope scope{};
    scope.info.menumgr = menu_manager;
    scope.info.down = down;
    scope.info.up = up;
    scope.info.enter = enter;
    scope.info.exit = exit;
    scope.info.wheel = wheel;
    scope.enter_was_requested = enter != 0;
    if (backend && !backend->DispatchUserInput(scope.info)) return;

    // Capture the raw directional flags and the highlighted native entry.
    // VCS has separate up/down bytes; logging them before the original handler
    // lets us distinguish a bad hook ABI from a frontend navigation issue.
    if (backend && (scope.info.down != 0 || scope.info.up != 0)) {
        const LONG diagnostic_number =
            InterlockedIncrement(&g_menu_input_diagnostic_count);
        if (diagnostic_number <= 96) {
            char line[384]{};
            const int entry_index = scope.info.page && scope.info.entry
                ? static_cast<int>(scope.info.entry - scope.info.page->entries)
                : -1;
            sprintf_s(line,
                "MenuInput #%ld: down=%u up=%u enter=%u exit=%u wheel=%d page='%.*s' entry='%.*s' row=%d",
                diagnostic_number,
                static_cast<unsigned>(scope.info.down),
                static_cast<unsigned>(scope.info.up),
                static_cast<unsigned>(scope.info.enter),
                static_cast<unsigned>(scope.info.exit),
                static_cast<int>(scope.info.wheel),
                scope.info.page ? 8 : 0,
                scope.info.page ? scope.info.page->name : "",
                scope.info.entry ? 8 : 0,
                scope.info.entry ? scope.info.entry->name : "",
                entry_index);
            WriteVcsMenuDiagnostic(line);
        }
    }

    auto original = reinterpret_cast<MenuInputFn>(g_menu_input_hook.trampoline);
    if (!original) return;
    auto* previous_input = g_current_menu_input;
    g_current_menu_input = backend ? &scope : nullptr;
    original(menu_manager, scope.info.down, scope.info.up, scope.info.enter,
             scope.info.exit, scope.info.wheel);
    g_current_menu_input = previous_input;
}

void __fastcall VcsMenuActionWheelDetour(void* menu_manager, int wheel) {
    auto* backend = GetVcsMenuExtenderBackend();
    auto* input = g_current_menu_input;
    const auto return_address =
        reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const auto game_base =
        reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const bool is_action_dispatch =
        modloader::vcs_x64::menu::IsMenuActionDispatchCallsite(game_base, return_address);

    // The same native routine is also called by ordinary wheel navigation.
    // Dispatch ActionInfo only at the separately verified common action call site.
    if (backend && input && input->info.menumgr == menu_manager &&
        is_action_dispatch && !input->action_dispatched &&
        (wheel != 0 || input->info.enter != 0)) {
        input->action_dispatched = true;
        modloader::vcs_x64::menu::ActionInfo info{};
        info.menumgr = menu_manager;
        info.wheel = static_cast<std::int8_t>(wheel);
        info.enter = input->info.enter;
        if (!backend->DispatchAction(info)) {
            input->action_cancelled = true;
            return;
        }
        wheel = info.wheel;
        input->info.wheel = info.wheel;
        input->info.enter = info.enter;
    }

    auto original = reinterpret_cast<MenuActionWheelFn>(g_menu_action_wheel_hook.trampoline);
    if (original) original(menu_manager, wheel);
}

void __fastcall VcsMenuActionEnterDetour(void* menu_manager) {
    auto* backend = GetVcsMenuExtenderBackend();
    auto* input = g_current_menu_input;
    if (input && input->info.menumgr == menu_manager) {
        if (input->action_cancelled) return;

        // Some VCS entries use the native "nothing" action and therefore do
        // not pass through the common wheel/action dispatch call site. The
        // original Mod Loader relies on Enter callbacks for boolean settings,
        // rescanning and stateful entries, so dispatch Enter here when the
        // wheel detour has not already delivered this input.
        if (backend && input->enter_was_requested && !input->action_dispatched) {
            input->action_dispatched = true;
            modloader::vcs_x64::menu::ActionInfo info{};
            info.menumgr = menu_manager;
            info.enter = 1;
            if (!backend->DispatchAction(info)) {
                input->action_cancelled = true;
                return;
            }
        }

        if (input->action_dispatched && input->enter_was_requested &&
            !input->info.enter) return;
    }

    auto original = reinterpret_cast<MenuActionEnterFn>(g_menu_action_enter_hook.trampoline);
    if (original) original(menu_manager);
}

bool InstallMenuInputHook(HMODULE game_module) {
    if (!game_module || g_menu_input_hook.installed) return g_menu_input_hook.installed;
    auto* target = reinterpret_cast<std::uint8_t*>(game_module) + kMenuInputRoutineRva;
    return InstallInlineHook(target, reinterpret_cast<PVOID>(&VcsMenuInputDetour),
        kMenuInputRoutinePrologue, sizeof(kMenuInputRoutinePrologue), g_menu_input_hook);
}

void __fastcall VcsMenuDrawDetour(void* menu_manager, std::uint8_t drawtitle) {
    auto* backend = GetVcsMenuExtenderBackend();
    if (backend) {
        modloader::vcs_x64::menu::DrawInfo info{};
        info.menumgr = menu_manager;
        info.drawtitle = drawtitle;
        if (!backend->DispatchDraw(info)) return;
        drawtitle = info.drawtitle;
    }

    auto original = reinterpret_cast<MenuDrawFn>(g_menu_draw_hook.trampoline);
    if (original) original(menu_manager, drawtitle);
}

bool InstallMenuDrawHook(HMODULE game_module) {
    if (!game_module || g_menu_draw_hook.installed) return g_menu_draw_hook.installed;
    auto* target = reinterpret_cast<std::uint8_t*>(game_module) + kMenuDrawRoutineRva;
    return InstallInlineHook(target, reinterpret_cast<PVOID>(&VcsMenuDrawDetour),
        kMenuDrawRoutinePrologue, sizeof(kMenuDrawRoutinePrologue),
        g_menu_draw_hook, sizeof(kMenuDrawRoutinePrologue));
}

const wchar_t* __fastcall VcsMenuStateTextDetour(void* ctext, const char* gxtentry) {
    auto original = reinterpret_cast<MenuStateTextFn>(g_menu_state_text_hook.trampoline);
    if (!original) return nullptr;

    // The VCS frontend returns UTF-16 strings. Custom Mod Loader labels must
    // use the same representation or the renderer interprets byte pairs as
    // wide characters, producing blank rows and isolated glyphs.
    const LONG call_number = InterlockedIncrement(&g_menu_state_text_calls);
    const bool log_call = call_number <= 48;
    if (!gxtentry) {
        const wchar_t* result = original(ctext, gxtentry);
        if (log_call) {
            char line[256]{};
            sprintf_s(line, "StateText #%ld: null key; ctext=%p result=%p",
                call_number, ctext, static_cast<const void*>(result));
            WriteVcsMenuDiagnostic(line);
        }
        return result;
    }

    // Entry keys occupy a fixed eight-byte VCS field and may have no trailing
    // NUL byte. Resolve that exact field before treating the key as a C string.
    auto* backend = GetVcsMenuExtenderBackend();
    if (backend) {
        modloader::vcs_x64::menu::MenuScreen* page = nullptr;
        modloader::vcs_x64::menu::MenuEntry* entry = nullptr;
        if (backend->ResolveEntryFromGxt(gxtentry, page, entry)) {
            modloader::vcs_x64::menu::StateTextInfo info{};
            info.ctext = ctext;
            info.page = page;
            info.entry = entry;
            info.parsing_entry = entry;
            info.gxtentry = gxtentry;

            const bool continue_lookup = backend->DispatchStateText(info);
            if (log_call) {
                char line[640]{};
                sprintf_s(line,
                    "StateText #%ld: custom entry; key='%.*s' page=%p entry=%p continue=%u wide_text='%ls'",
                    call_number, 8, entry->name, static_cast<void*>(page),
                    static_cast<void*>(entry), continue_lookup ? 1u : 0u,
                    info.text ? info.text : L"(null)");
                WriteVcsMenuDiagnostic(line);
            }
            if (!continue_lookup || info.text) return info.text;

            const char* replacement_key = info.gxtentry ? info.gxtentry : "";
            const wchar_t* result = original(ctext, replacement_key);
            if (!replacement_key[0] && result && !result[0]) return nullptr;
            return result;
        }
    }

    // These are custom page-name keys. The state-text ABI is UTF-16.
    if (std::strcmp(gxtentry, "ML_VCS") == 0) return L"Modloader";
    if (std::strcmp(gxtentry, "VCSMODS") == 0) return L"Modifications";
    if (std::strcmp(gxtentry, "VCSDETL") == 0) return L"Modification";

    const wchar_t* result = original(ctext, gxtentry);
    if (log_call) {
        char key_bytes[64]{};
        char result_bytes[64]{};
        FormatReadableBytes(gxtentry, key_bytes, sizeof(key_bytes));
        FormatReadableBytes(result, result_bytes, sizeof(result_bytes));
        char line[640]{};
        sprintf_s(line,
            "StateText #%ld: native lookup; ctext=%p key_ptr=%p key_bytes=[%s] result=%p result_bytes=[%s] wide_text='%ls'",
            call_number, ctext, static_cast<const void*>(gxtentry), key_bytes,
            static_cast<const void*>(result), result_bytes,
            result ? result : L"(null)");
        WriteVcsMenuDiagnostic(line);
    }
    return result;
}

bool InstallMenuStateTextHook(HMODULE game_module) {
    if (!game_module || g_menu_state_text_hook.installed)
        return g_menu_state_text_hook.installed;
    auto* target = reinterpret_cast<std::uint8_t*>(game_module) +
        kMenuStateTextRoutineRva;
    return InstallInlineHook(target,
        reinterpret_cast<PVOID>(&VcsMenuStateTextDetour),
        kMenuStateTextRoutinePrologue, sizeof(kMenuStateTextRoutinePrologue),
        g_menu_state_text_hook, sizeof(kMenuStateTextRoutinePrologue));
}

bool InstallMenuActionHooks(HMODULE game_module) {
    if (!game_module) return false;
    if (g_menu_action_wheel_hook.installed && g_menu_action_enter_hook.installed)
        return true;

    auto* wheel_target = reinterpret_cast<std::uint8_t*>(game_module) +
        kMenuActionWheelRoutineRva;
    if (!g_menu_action_wheel_hook.installed &&
        !InstallInlineHook(wheel_target, reinterpret_cast<PVOID>(&VcsMenuActionWheelDetour),
            kMenuActionWheelRoutinePrologue, sizeof(kMenuActionWheelRoutinePrologue),
            g_menu_action_wheel_hook, sizeof(kMenuActionWheelRoutinePrologue)))
        return false;

    auto* enter_target = reinterpret_cast<std::uint8_t*>(game_module) +
        kMenuActionEnterRoutineRva;
    if (!g_menu_action_enter_hook.installed &&
        !InstallInlineHook(enter_target, reinterpret_cast<PVOID>(&VcsMenuActionEnterDetour),
            kMenuActionEnterRoutinePrologue, sizeof(kMenuActionEnterRoutinePrologue),
            g_menu_action_enter_hook)) {
        if (g_menu_action_wheel_hook.installed)
            RemoveInlineHook(g_menu_action_wheel_hook);
        return false;
    }
    return true;
}

HRESULT WINAPI BootstrapPresent(
    IDirect3DDevice9* device, const RECT* source_rect, const RECT* destination_rect,
    HWND destination_window, const RGNDATA* dirty_region);

HMODULE GetPinnedOverlayHostModule() {
    AcquireSRWLockExclusive(&g_overlay_host_module_lock);
    if (!g_pinned_overlay_host_module) {
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN,
            L"std.vcsasi.dll", &g_pinned_overlay_host_module);
    }
    HMODULE module = g_pinned_overlay_host_module;
    ReleaseSRWLockExclusive(&g_overlay_host_module_lock);
    return module;
}

void RenderOverlayOnDevice(IDirect3DDevice9* device) {
    if (!device) return;
    HMODULE overlay_host = GetPinnedOverlayHostModule();
    if (!overlay_host) return;
    using RenderOverlayFn = void (WINAPI*)(IDirect3DDevice9*);
    auto render = reinterpret_cast<RenderOverlayFn>(
        GetProcAddress(overlay_host, "VCSML_OverlayRender"));
    if (render) render(device);
}

bool NotifyOverlayWindow(HWND window) {
    if (!window) return false;
    HMODULE overlay_host = GetPinnedOverlayHostModule();
    if (!overlay_host) return false;
    using AttachWindowFn = BOOL (WINAPI*)(HWND);
    auto attach = reinterpret_cast<AttachWindowFn>(
        GetProcAddress(overlay_host, "VCSML_OverlayAttachWindow"));
    return attach && attach(window) != FALSE;
}

bool FindD3D9DeviceBinding(IDirect3DDevice9* device, modloader::vcs_x64::d3d9::DeviceHandle& handle) {
    handle = {}; if (!device) return false;
    AcquireSRWLockShared(&g_d3d9_device_bindings_lock);
    for (const auto& binding : g_d3d9_device_bindings) if (binding.device == device && binding.handle.IsValid()) {
        handle = binding.handle; ReleaseSRWLockShared(&g_d3d9_device_bindings_lock); return true;
    }
    ReleaseSRWLockShared(&g_d3d9_device_bindings_lock); return false;
}

bool RegisterD3D9Device(IDirect3DDevice9* device) {
    if (!device) return false; PVOID* vtable = *reinterpret_cast<PVOID**>(device); if (!vtable) return false;
    AcquireSRWLockExclusive(&g_d3d9_device_bindings_lock);
    D3D9DeviceBinding* free_slot = nullptr;
    for (auto& binding : g_d3d9_device_bindings) {
        if (binding.device == device) { ReleaseSRWLockExclusive(&g_d3d9_device_bindings_lock); return true; }
        if (!binding.device && !free_slot) free_slot = &binding;
    }
    if (!free_slot) { ReleaseSRWLockExclusive(&g_d3d9_device_bindings_lock); return false; }
    modloader::vcs_x64::d3d9::DeviceHandle handle{};
    const bool attached = g_d3d9_device_registry.Attach(reinterpret_cast<std::uintptr_t>(device), reinterpret_cast<std::uintptr_t>(vtable), handle);
    if (attached) { free_slot->device = device; free_slot->handle = handle; }
    ReleaseSRWLockExclusive(&g_d3d9_device_bindings_lock); return attached;
}

void FinalizeRetiredD3D9Device(const modloader::vcs_x64::d3d9::DeviceHandle& handle) {
    modloader::vcs_x64::d3d9::DeviceSnapshot snapshot{};
    if (g_d3d9_device_registry.GetSnapshot(handle, snapshot) && snapshot.state == modloader::vcs_x64::d3d9::DeviceState::Retiring && snapshot.active_dispatches == 0)
        g_d3d9_device_registry.FinalizeRetire(handle);
}

void UnregisterD3D9Device(IDirect3DDevice9* device) {
    modloader::vcs_x64::d3d9::DeviceHandle handle{};
    AcquireSRWLockExclusive(&g_d3d9_device_bindings_lock);
    for (auto& binding : g_d3d9_device_bindings) if (binding.device == device) { handle = binding.handle; binding = {}; break; }
    ReleaseSRWLockExclusive(&g_d3d9_device_bindings_lock);
    if (!handle.IsValid()) return; bool quiescent = false;
    if (g_d3d9_device_registry.BeginRetire(handle, quiescent) && quiescent) g_d3d9_device_registry.FinalizeRetire(handle);
}

PVOID GetD3D9Original(IDirect3DDevice9* device, std::size_t slot) {
    if (!device || slot >= 3) return nullptr;
    PVOID* vtable = *reinterpret_cast<PVOID**>(device);
    if (!vtable) return nullptr;
    AcquireSRWLockShared(&g_d3d9_vtable_hooks_lock);
    for (const auto& hooks : g_d3d9_vtable_hooks) {
        if (!hooks.occupied || hooks.vtable != vtable) continue;
        PVOID original = slot == 0 ? hooks.release.original :
                         slot == 1 ? hooks.reset.original : hooks.present.original;
        ReleaseSRWLockShared(&g_d3d9_vtable_hooks_lock);
        return original;
    }
    ReleaseSRWLockShared(&g_d3d9_vtable_hooks_lock);
    return nullptr;
}

HRESULT WINAPI BootstrapReset(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters) {
    auto original = reinterpret_cast<ResetFn>(GetD3D9Original(device, 1));
    if (!original) return D3DERR_INVALIDCALL;
    modloader::vcs_x64::d3d9::DeviceHandle handle{};
    if (!FindD3D9DeviceBinding(device, handle)) return original(device, parameters);
    bool quiescent = false;
    if (!g_d3d9_device_registry.BeginReset(handle, quiescent)) return D3DERR_DEVICELOST;
    if (!quiescent) {
        g_d3d9_device_registry.AbortReset(handle);
        return D3DERR_DEVICELOST;
    }
    const HRESULT result = original(device, parameters);
    g_d3d9_device_registry.CompleteReset(handle, SUCCEEDED(result));
    return result;
}

ULONG WINAPI BootstrapDeviceRelease(IDirect3DDevice9* device) {
    auto original = reinterpret_cast<DeviceReleaseFn>(GetD3D9Original(device, 0));
    if (!original) return 0;
    const ULONG references = original(device);
    if (references == 0) UnregisterD3D9Device(device);
    return references;
}

bool InstallDeviceHooks(IDirect3DDevice9* device) {
    if (!device) return false;
    PVOID* vtable = *reinterpret_cast<PVOID**>(device);
    if (!vtable) return false;
    AcquireSRWLockExclusive(&g_d3d9_vtable_hooks_lock);
    D3D9VtableHooks* selected = nullptr;
    for (auto& hooks : g_d3d9_vtable_hooks) {
        if (hooks.occupied && hooks.vtable == vtable) { selected = &hooks; break; }
        if (!hooks.occupied && !selected) selected = &hooks;
    }
    if (!selected) {
        ReleaseSRWLockExclusive(&g_d3d9_vtable_hooks_lock);
        OutputDebugStringA("VCS-ModLoader: D3D9 vtable hook capacity exhausted.\n");
        return false;
    }
    if (selected->occupied && selected->poisoned) {
        ReleaseSRWLockExclusive(&g_d3d9_vtable_hooks_lock);
        OutputDebugStringA("VCS-ModLoader: refusing to reuse a D3D9 vtable after an incomplete hook rollback.\n");
        return false;
    }
    if (!selected->occupied) {
        selected->vtable = vtable;
        selected->occupied = true;
    }
    const bool release_ok = selected->release.installed ||
        InstallIatHook(&vtable[2], reinterpret_cast<PVOID>(&BootstrapDeviceRelease), selected->release);
    const bool reset_ok = release_ok && (selected->reset.installed ||
        InstallIatHook(&vtable[16], reinterpret_cast<PVOID>(&BootstrapReset), selected->reset));
    const bool present_ok = reset_ok && (selected->present.installed ||
        InstallIatHook(&vtable[17], reinterpret_cast<PVOID>(&BootstrapPresent), selected->present));
    if (!present_ok) {
        bool rollback_ok = true;
        if (selected->present.installed) rollback_ok = RemoveIatHook(selected->present) && rollback_ok;
        if (selected->reset.installed) rollback_ok = RemoveIatHook(selected->reset) && rollback_ok;
        if (selected->release.installed) rollback_ok = RemoveIatHook(selected->release) && rollback_ok;
        selected->poisoned = !rollback_ok;
    }
    ReleaseSRWLockExclusive(&g_d3d9_vtable_hooks_lock);
    return present_ok;
}

void RemoveD3D9DeviceHooks() {
    AcquireSRWLockExclusive(&g_d3d9_vtable_hooks_lock);
    for (auto& hooks : g_d3d9_vtable_hooks) {
        if (!hooks.occupied) continue;
        if (hooks.present.installed && !RemoveIatHook(hooks.present)) {
            hooks.poisoned = true;
            OutputDebugStringA("VCS-ModLoader: failed to remove one D3D9 Present vtable hook.\n");
        }
        if (hooks.reset.installed && !RemoveIatHook(hooks.reset)) {
            hooks.poisoned = true;
            OutputDebugStringA("VCS-ModLoader: failed to remove one D3D9 Reset vtable hook.\n");
        }
        if (hooks.release.installed && !RemoveIatHook(hooks.release)) {
            hooks.poisoned = true;
            OutputDebugStringA("VCS-ModLoader: failed to remove one D3D9 Release vtable hook.\n");
        }
    }
    ReleaseSRWLockExclusive(&g_d3d9_vtable_hooks_lock);
}
HRESULT WINAPI BootstrapCreateDevice(
    IDirect3D9* d3d, UINT adapter, D3DDEVTYPE device_type, HWND focus_window,
    DWORD behavior_flags, D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device) {
    auto fn = reinterpret_cast<CreateDeviceFn>(g_create_device_hook.original);
    if (!fn) return D3DERR_INVALIDCALL;
    const HRESULT result = fn(d3d, adapter, device_type, focus_window,
                              behavior_flags, parameters, device);
    if (SUCCEEDED(result) && device && *device) {
        if (!InstallDeviceHooks(*device)) {
            OutputDebugStringA("VCS-ModLoader: failed to install D3D9 Release/Reset/Present hooks.\n");
        } else if (!RegisterD3D9Device(*device)) {
            OutputDebugStringA("VCS-ModLoader: failed to register created D3D9 device.\n");
        }
        HWND overlay_window = focus_window;
        if (!overlay_window && parameters)
            overlay_window = parameters->hDeviceWindow;
        if (overlay_window && !NotifyOverlayWindow(overlay_window))
            OutputDebugStringA("VCS-ModLoader: shared overlay window input hook is not attached yet.\n");
    }
    return result;
}

bool InstallCreateDeviceHook(IDirect3D9* d3d) {
    if (!d3d) return false;
    if (g_create_device_hook.installed) return true;
    PVOID* vtable = *reinterpret_cast<PVOID**>(d3d);
    return modloader::vcs_x64::InstallIatHook(
        &vtable[16], reinterpret_cast<PVOID>(&BootstrapCreateDevice), g_create_device_hook);
}

HRESULT WINAPI BootstrapPresent(
    IDirect3DDevice9* device, const RECT* source_rect, const RECT* destination_rect,
    HWND destination_window, const RGNDATA* dirty_region) {
    // Wait until the game has populated the live frontend table. Some builds
    // show an intro frame before the frontend pages are ready.
    static volatile LONG menu_table_state = 0; // 0=waiting, 1=installing, 2=ready, 3=failed
    if (InterlockedCompareExchange(&menu_table_state, 0, 0) == 0) {
        HMODULE game_module = GetModuleHandleW(nullptr);
        const bool menu_table_ready = modloader::vcs_x64::menu::IsVcsMenuTableReady(game_module);
        if (!menu_table_ready && InterlockedCompareExchange(&g_menu_diagnostic_written, 1, 0) == 0) {
            WriteVcsMenuDiagnostic("Present hook is active, but the native frontend table did not validate.");
            WriteVcsMenuImageDiagnostics(game_module);
        }
        if (menu_table_ready) {
            // The target's native page initializer deliberately leaves the
            // optional layout pointer null for the main/pause pages. The VCS
            // draw routine has an explicit null-layout fallback, so do not
            // defer backend setup waiting for a pointer the native pages do
            // not provide. Use the validated main-menu page as the ABI template.
            if (InterlockedCompareExchange(&menu_table_state, 1, 0) == 0) {
                WriteVcsMenuDiagnostic("Native frontend table validated; installing extended menu table with the native null-layout fallback.");
                    const char* table_install_failure = nullptr;
                if (modloader::vcs_x64::menu::InstallExtendedMenuTable(
                        game_module, g_menu_table, &table_install_failure)) {
                    const auto* page_template =
                        &g_menu_table.screens[modloader::vcs_x64::menu::kStartMenuPage];

                    const char* backend_failure = nullptr;
                    if (!g_menu_backend.Initialize(
                            g_menu_table.screens, page_template, &backend_failure)) {
                        modloader::vcs_x64::menu::RestoreExtendedMenuTable(g_menu_table);
                        InterlockedExchange(&menu_table_state, 3);
                        char backend_failure_line[384]{};
                        sprintf_s(backend_failure_line,
                            "FAIL: native MenuExtender backend initialization failed: %s; template=%p layout=%p.",
                            backend_failure ? backend_failure : "unspecified validation failure",
                            static_cast<const void*>(page_template),
                            page_template ? page_template->layout : nullptr);
                        WriteVcsMenuDiagnostic(backend_failure_line);
                        OutputDebugStringA("VCS-ModLoader: native MenuExtender page backend initialization failed.\n");
                    } else {
                        InterlockedExchange(&menu_table_state, 2);
                        OutputDebugStringA("VCS-ModLoader: extended initialized native menu table and VCS MenuExtender page backend.\n");
                        WriteVcsMenuDiagnostic("Extended menu table/backend ready; calling Loader::StartupMenuVcs.");
                        loader.StartupMenuVcs();
                        WriteVcsMenuDiagnostic("Loader::StartupMenuVcs returned.");
                        if ((g_menu_backend.HasUserInputListeners() ||
                             g_menu_backend.HasActionListeners()) &&
                            !InstallMenuInputHook(game_module)) {
                            OutputDebugStringA("VCS-ModLoader: failed to install the profile-checked native menu input hook.\n");
                        }
                        if (g_menu_backend.HasActionListeners() &&
                            !InstallMenuActionHooks(game_module)) {
                            OutputDebugStringA("VCS-ModLoader: failed to install profile-checked native menu action hooks.\n");
                        }
                        if (g_menu_backend.HasDrawListeners() &&
                            !InstallMenuDrawHook(game_module)) {
                            OutputDebugStringA("VCS-ModLoader: failed to install the profile-checked native menu draw hook.\n");
                        }
                        if (g_menu_backend.HasStateTextListeners()) {
                            if (InstallMenuStateTextHook(game_module)) {
                                WriteVcsMenuDiagnostic("Native menu state-text lookup hook installed.");
                            } else {
                                WriteVcsMenuDiagnostic("FAIL: native menu state-text lookup hook installation failed (target prologue/profile mismatch or hook setup error).");
                                OutputDebugStringA("VCS-ModLoader: failed to install the profile-checked native menu state-text hook.\n");
                            }
                        }
                    }
                } else {
                    InterlockedExchange(&menu_table_state, 3);
                    char failure_line[384]{};
                    sprintf_s(failure_line, "FAIL: runtime menu-table extension failed: %s",
                        table_install_failure ? table_install_failure : "unspecified failure");
                    WriteVcsMenuDiagnostic(failure_line);
                    WriteVcsMenuImageDiagnostics(game_module);
                    OutputDebugStringA("VCS-ModLoader: validated frontend table, but runtime extension failed.\n");
                }
            }
        }
    }
    modloader::vcs_x64::d3d9::DeviceHandle device_handle{};
    modloader::vcs_x64::d3d9::DeviceSnapshot device_snapshot{};
    const bool dispatch_started = FindD3D9DeviceBinding(device, device_handle) &&
        g_d3d9_device_registry.BeginDispatch(device_handle, &device_snapshot);
    UpdateVcsGameLifecycle();
    loader.TickVcs();
    if (dispatch_started) RenderOverlayOnDevice(device);
    auto fn = reinterpret_cast<PresentFn>(GetD3D9Original(device, 2));
    const HRESULT result = fn ? fn(device, source_rect, destination_rect, destination_window, dirty_region) : D3DERR_INVALIDCALL;
    if (dispatch_started) {
        g_d3d9_device_registry.EndDispatch(device_handle);
        if (result == D3DERR_DEVICELOST)
            g_d3d9_device_registry.MarkLost(device_handle, device_snapshot.device_generation);
        FinalizeRetiredD3D9Device(device_handle);
    }
    return result;
}

IDirect3D9* WINAPI BootstrapDirect3DCreate9(UINT sdk_version) {
    EnsureLoaderStarted();
    auto fn = GetCurrentImport<Direct3DCreate9Fn>(
        g_profile.direct3d_create9_iat, g_direct3d_create9_hook,
        reinterpret_cast<PVOID>(&BootstrapDirect3DCreate9));
    if (!fn) return nullptr;
    IDirect3D9* d3d = fn(sdk_version);
    if (d3d && !InstallCreateDeviceHook(d3d))
        OutputDebugStringA("VCS-ModLoader: failed to hook IDirect3D9::CreateDevice.\n");
    return d3d;
}

HANDLE WINAPI BootstrapCreateFileA(
    LPCSTR file_name, DWORD desired_access, DWORD share_mode,
    LPSECURITY_ATTRIBUTES security_attributes, DWORD creation_disposition,
    DWORD flags_and_attributes, HANDLE template_file) {
    EnsureLoaderStarted();
    auto fn = GetCurrentImport<CreateFileAFn>(
        g_profile.create_file_a_iat, g_bootstrap_hooks[0],
        reinterpret_cast<PVOID>(&BootstrapCreateFileA));
    return fn ? fn(file_name, desired_access, share_mode, security_attributes,
                   creation_disposition, flags_and_attributes, template_file)
              : INVALID_HANDLE_VALUE;
}

HANDLE WINAPI BootstrapCreateFileW(
    LPCWSTR file_name, DWORD desired_access, DWORD share_mode,
    LPSECURITY_ATTRIBUTES security_attributes, DWORD creation_disposition,
    DWORD flags_and_attributes, HANDLE template_file) {
    EnsureLoaderStarted();
    auto fn = GetCurrentImport<CreateFileWFn>(
        g_profile.create_file_w_iat, g_bootstrap_hooks[1],
        reinterpret_cast<PVOID>(&BootstrapCreateFileW));
    return fn ? fn(file_name, desired_access, share_mode, security_attributes,
                   creation_disposition, flags_and_attributes, template_file)
              : INVALID_HANDLE_VALUE;
}

HANDLE WINAPI BootstrapFindFirstFileA(LPCSTR file_name, LPWIN32_FIND_DATAA find_data) {
    EnsureLoaderStarted();
    auto fn = GetCurrentImport<FindFirstFileAFn>(
        g_profile.find_first_file_a_iat, g_bootstrap_hooks[2],
        reinterpret_cast<PVOID>(&BootstrapFindFirstFileA));
    return fn ? fn(file_name, find_data) : INVALID_HANDLE_VALUE;
}

HANDLE WINAPI BootstrapFindFirstFileExW(
    LPCWSTR file_name, FINDEX_INFO_LEVELS info_level, LPVOID find_data,
    FINDEX_SEARCH_OPS search_op, LPVOID search_filter, DWORD additional_flags) {
    EnsureLoaderStarted();
    auto fn = GetCurrentImport<FindFirstFileExWFn>(
        g_profile.find_first_file_ex_w_iat, g_bootstrap_hooks[3],
        reinterpret_cast<PVOID>(&BootstrapFindFirstFileExW));
    return fn ? fn(file_name, info_level, find_data, search_op, search_filter, additional_flags)
              : INVALID_HANDLE_VALUE;
}

} // namespace

bool InstallVcsBootstrapHooks() {
    HMODULE game_module = GetModuleHandleW(nullptr);
    const char* validation_failure = nullptr;
    if (!modloader::vcs_x64::ValidateBootstrapTarget(
            game_module, g_profile, &validation_failure)) {
        char line[256]{};
        sprintf_s(line, "FAIL: bootstrap target validation: %s",
            validation_failure ? validation_failure : "unspecified validation failure");
        WriteVcsMenuDiagnostic(line);
        WriteVcsMenuImageDiagnostics(game_module);
        return false;
    }
    WriteVcsMenuDiagnostic("Bootstrap target validated; installing bootstrap IAT hooks.");

    if (!modloader::vcs_x64::InstallIatHook(
            g_profile.create_file_a_iat, reinterpret_cast<PVOID>(&BootstrapCreateFileA),
            g_bootstrap_hooks[0])) {
        return false;
    }

    if (!modloader::vcs_x64::InstallIatHook(
            g_profile.create_file_w_iat, reinterpret_cast<PVOID>(&BootstrapCreateFileW),
            g_bootstrap_hooks[1])) {
        RemoveBootstrapHooks();
        return false;
    }

    if (!modloader::vcs_x64::InstallIatHook(
            g_profile.find_first_file_a_iat, reinterpret_cast<PVOID>(&BootstrapFindFirstFileA),
            g_bootstrap_hooks[2])) {
        RemoveBootstrapHooks();
        return false;
    }

    if (!modloader::vcs_x64::InstallIatHook(
            g_profile.find_first_file_ex_w_iat, reinterpret_cast<PVOID>(&BootstrapFindFirstFileExW),
            g_bootstrap_hooks[3])) {
        RemoveBootstrapHooks();
        return false;
    }

    if (!modloader::vcs_x64::InstallIatHook(
            g_profile.direct3d_create9_iat, reinterpret_cast<PVOID>(&BootstrapDirect3DCreate9),
            g_direct3d_create9_hook)) {
        RemoveBootstrapHooks();
        return false;
    }

    WriteVcsMenuDiagnostic("All bootstrap IAT hooks installed; waiting for frontend Present.");
    return true;
}

modloader::vcs_x64::menu::MenuExtenderBackend* GetVcsMenuExtenderBackend() {
    return g_menu_backend.IsInitialized() ? &g_menu_backend : nullptr;
}

void ShutdownVcsBootstrapHooks() {
    RemoveD3D9DeviceHooks();
    if (g_menu_state_text_hook.installed &&
        !RemoveInlineHook(g_menu_state_text_hook)) {
        OutputDebugStringA("VCS-ModLoader: failed to remove the native menu state-text hook.\n");
    }
    if (g_menu_draw_hook.installed && !RemoveInlineHook(g_menu_draw_hook)) {
        OutputDebugStringA("VCS-ModLoader: failed to remove the native menu draw hook.\n");
    }
    if (g_menu_action_enter_hook.installed &&
        !RemoveInlineHook(g_menu_action_enter_hook)) {
        OutputDebugStringA("VCS-ModLoader: failed to remove the native menu enter-action hook.\n");
    }
    if (g_menu_action_wheel_hook.installed &&
        !RemoveInlineHook(g_menu_action_wheel_hook)) {
        OutputDebugStringA("VCS-ModLoader: failed to remove the native menu wheel-action hook.\n");
    }
    if (g_menu_input_hook.installed && !RemoveInlineHook(g_menu_input_hook)) {
        OutputDebugStringA("VCS-ModLoader: failed to remove the native menu input hook.\\n");
    }
    g_menu_backend.Reset();
    if (g_menu_table.installed &&
        !modloader::vcs_x64::menu::RestoreExtendedMenuTable(g_menu_table)) {
        OutputDebugStringA("VCS-ModLoader: failed to restore the original menu page table.\n");
    }
}
