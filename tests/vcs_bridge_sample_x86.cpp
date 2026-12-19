#include <Windows.h>
#include <modloader/vcs_bridge/bridge_protocol.hpp>
#include <cstddef>
#include <cstring>

static const VCSML_BridgeHostAPI* g_host = nullptr;
static unsigned g_ticks = 0;
static char g_game_root[MAX_PATH] = {};
static bool g_translation_directory_checked = false;
static bool g_translation_directory_active = false;

extern "C" __declspec(dllexport)
int __cdecl VCSML_BridgeInitialize(const VCSML_BridgeHostAPI* host) {
    if (!host || host->size < offsetof(VCSML_BridgeHostAPI, write_module_memory) +
            sizeof(host->write_module_memory) ||
        host->abi_version != VCSML_BRIDGE_ABI_VERSION ||
        !host->log || !host->get_game_root || !host->read_game_file ||
        !host->get_main_module_info || !host->read_main_memory ||
        !host->write_main_memory || !host->get_module_path ||
        !host->read_module_file || !host->write_module_file ||
        !host->get_module_info || !host->read_module_memory ||
        !host->write_module_memory)
        return 1;

    g_host = host;
    char root[MAX_PATH] = {};
    if (!g_host->get_game_root(root, sizeof(root))) return 2;
    std::strncpy(g_game_root, root, sizeof(g_game_root) - 1);

    char file_data[64] = {};
    const uint32_t file_size = g_host->read_game_file(
        "bridge_probe.txt", file_data, sizeof(file_data));
    const char expected[] = "bridge-test-ok";
    if (file_size != sizeof(expected) - 1 ||
        std::memcmp(file_data, expected, sizeof(expected) - 1) != 0)
        return 3;

    char module_path[MAX_PATH] = {};
    if (!g_host->get_module_path(module_path, sizeof(module_path)) ||
        !std::strstr(module_path, "bridge_sample_x86.dll"))
        return 8;

    char expected_directory[MAX_PATH] = {};
    const char* separator = std::strrchr(module_path, '\\');
    if (!separator) separator = std::strrchr(module_path, '/');
    if (!separator) return 11;
    const size_t directory_length = static_cast<size_t>(separator - module_path);
    if (directory_length == 0 || directory_length >= sizeof(expected_directory))
        return 11;
    std::memcpy(expected_directory, module_path, directory_length);
    expected_directory[directory_length] = '\0';
    char current_directory[MAX_PATH] = {};
    const DWORD current_length = GetCurrentDirectoryA(
        static_cast<DWORD>(sizeof(current_directory)), current_directory);
    if (!current_length || current_length >= sizeof(current_directory) ||
        _stricmp(current_directory, expected_directory) != 0)
        return 12;

    char module_data[64] = {};
    const uint32_t module_size = g_host->read_module_file(
        "bridge_module_probe.txt", module_data, sizeof(module_data));
    const char module_expected[] = "module-local-ok";
    if (module_size != sizeof(module_expected) - 1 ||
        std::memcmp(module_data, module_expected, sizeof(module_expected) - 1) != 0)
        return 9;

    if (g_host->read_module_file("../bridge_probe.txt", module_data,
                                 sizeof(module_data)) != 0)
        return 10;

    const char write_probe[] = "bridge-module-write-ok";
    if (g_host->write_module_file("bridge_write_probe.txt", write_probe,
            static_cast<uint32_t>(sizeof(write_probe) - 1)) != sizeof(write_probe) - 1)
        return 13;
    if (g_host->write_module_file("../bridge_probe.txt", write_probe,
            static_cast<uint32_t>(sizeof(write_probe) - 1)) != 0)
        return 14;

    uint64_t image_base = 0;
    uint64_t image_size = 0;
    if (!g_host->get_main_module_info(&image_base, &image_size) ||
        image_base == 0 || image_size == 0)
        return 4;

    unsigned char signature[2] = {};
    if (g_host->read_main_memory(image_base, signature, sizeof(signature)) != sizeof(signature) ||
        signature[0] != 'M' || signature[1] != 'Z')
        return 5;

    if (g_host->write_main_memory(image_base, signature, sizeof(signature)) != sizeof(signature))
        return 6;

    uint64_t kernel_base = 0;
    uint64_t kernel_size = 0;
    if (!g_host->get_module_info("kernel32.dll", &kernel_base, &kernel_size) ||
        kernel_base == 0 || kernel_size == 0)
        return 15;
    unsigned char kernel_signature[2] = {};
    if (g_host->read_module_memory(kernel_base, kernel_base, kernel_signature,
            sizeof(kernel_signature)) != sizeof(kernel_signature) ||
        kernel_signature[0] != 'M' || kernel_signature[1] != 'Z')
        return 16;
    if (g_host->write_module_memory(kernel_base, kernel_base, kernel_signature,
            sizeof(kernel_signature)) != sizeof(kernel_signature))
        return 17;
    if (g_host->read_module_memory(kernel_base, kernel_base + kernel_size,
            kernel_signature, sizeof(kernel_signature)) != 0 ||
        g_host->write_module_memory(kernel_base, kernel_base + kernel_size,
            kernel_signature, sizeof(kernel_signature)) != 0)
        return 18;

    unsigned char outside[2] = {};
    if (g_host->read_main_memory(image_base - 1, outside, sizeof(outside)) != 0 ||
        g_host->write_main_memory(image_base + image_size, signature, sizeof(signature)) != 0)
        return 7;

    g_host->log("bridge ABI sample read game files and accessed the x64 main image");
    return 0;
}

extern "C" __declspec(dllexport)
void __cdecl VCSML_BridgeTick(void) {
    ++g_ticks;
    if (!g_translation_directory_checked) {
        char current_directory[MAX_PATH] = {};
        const DWORD current_length = GetCurrentDirectoryA(
            static_cast<DWORD>(sizeof(current_directory)), current_directory);
        size_t root_length = std::strlen(g_game_root);
        while (root_length > 3 &&
            (g_game_root[root_length - 1] == '\\' || g_game_root[root_length - 1] == '/'))
            g_game_root[--root_length] = '\0';
        g_translation_directory_active = current_length != 0 &&
            current_length < sizeof(current_directory) &&
            _stricmp(current_directory, g_game_root) == 0;
        g_translation_directory_checked = true;
    }
}

extern "C" __declspec(dllexport)
void __cdecl VCSML_BridgeShutdown(void) {
    HANDLE marker = CreateFileA("bridge_shutdown_probe.txt", GENERIC_WRITE,
        0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker != INVALID_HANDLE_VALUE) {
        const char message[] = "shutdown-ok";
        const char failure[] = "shutdown-cwd-failed";
        const char* data = g_translation_directory_active ? message : failure;
        const DWORD size = static_cast<DWORD>(g_translation_directory_active
            ? sizeof(message) - 1 : sizeof(failure) - 1);
        DWORD written = 0;
        WriteFile(marker, data, size, &written, nullptr);
        CloseHandle(marker);
    }
    g_host = nullptr;
}
