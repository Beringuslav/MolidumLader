#include <Windows.h>
#include <modloader/vcs_x64/vcs_plugin_api.hpp>

#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

using GetApiVersionFn = std::uint32_t (__cdecl*)();
using GetStateFn = int (__cdecl*)(VCSPLUGIN_Context*);

void TestApiV2(const char* path) {
    HMODULE module = LoadLibraryA(path);
    Require(module != nullptr, "Could not load the API v2 fixture DLL.");
    auto version = reinterpret_cast<GetApiVersionFn>(
        GetProcAddress(module, "VCSPLUGIN_GetApiVersion"));
    auto init = reinterpret_cast<VCSPLUGIN_InitV2>(
        GetProcAddress(module, "VCSPLUGIN_Init"));
    auto get_state = reinterpret_cast<GetStateFn>(
        GetProcAddress(module, "VCSPLUGIN_TestGetState"));
    Require(version && init && get_state, "The API v2 fixture exports are incomplete.");
    Require(version() == VCSPLUGIN_API_V2, "The API v2 fixture reported the wrong version.");

    VCSPLUGIN_Context context{};
    context.api_version = VCSPLUGIN_API_V2;
    context.struct_size = static_cast<std::uint32_t>(sizeof(context));
    context.base = 0x0000000140000000ull;
    context.image_size = 0x2609000;
    context.module = reinterpret_cast<HMODULE>(context.base);
    context.binary_hash = 0xadb46b9476471303ull;
    init(&context);

    VCSPLUGIN_Context observed{};
    Require(get_state(&observed) != 0, "The API v2 void initializer was not called.");
    Require(observed.api_version == VCSPLUGIN_API_V2 &&
        observed.struct_size == sizeof(VCSPLUGIN_Context) &&
        observed.base == context.base &&
        observed.image_size == context.image_size &&
        observed.module == context.module &&
        observed.binary_hash == context.binary_hash,
        "The API v2 initializer did not receive the exact public context layout.");
    FreeLibrary(module);
}

void TestApiV3(const char* path) {
    HMODULE module = LoadLibraryA(path);
    Require(module != nullptr, "Could not load the API v3 fixture DLL.");
    auto version = reinterpret_cast<GetApiVersionFn>(
        GetProcAddress(module, "VCSPLUGIN_GetApiVersion"));
    auto init = reinterpret_cast<VCSPLUGIN_InitV3>(
        GetProcAddress(module, "VCSPLUGIN_Init"));
    auto get_state = reinterpret_cast<GetStateFn>(
        GetProcAddress(module, "VCSPLUGIN_TestGetState"));
    Require(version && init && get_state, "The API v3 fixture exports are incomplete.");
    Require(version() == VCSPLUGIN_API_V3, "The API v3 fixture reported the wrong version.");

    VCSPLUGIN_Context context{};
    context.api_version = VCSPLUGIN_API_V3;
    context.struct_size = static_cast<std::uint32_t>(sizeof(context));
    context.base = 0x0000000140000000ull;
    context.image_size = 0x2609000;
    context.module = reinterpret_cast<HMODULE>(context.base);
    context.binary_hash = 0x4c051b2262126954ull;
    Require(init(&context) == 1, "The API v3 initializer did not return success.");

    VCSPLUGIN_Context observed{};
    Require(get_state(&observed) != 0, "The API v3 initializer was not called.");
    Require(observed.api_version == VCSPLUGIN_API_V3 &&
        observed.struct_size == sizeof(VCSPLUGIN_Context) &&
        observed.base == context.base &&
        observed.image_size == context.image_size &&
        observed.module == context.module &&
        observed.binary_hash == context.binary_hash,
        "The API v3 initializer did not receive the exact public context layout.");
    FreeLibrary(module);
}
}

int main(int argc, char** argv) {
    try {
        Require(sizeof(void*) == 8, "VCS plugin API ABI tests must run as x64.");
        Require(argc == 3, "Expected API v2 and API v3 fixture DLL paths.");
        TestApiV2(argv[1]);
        TestApiV3(argv[2]);
        std::cout << "VCS plugin API v2/v3 ABI tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VCS plugin API ABI tests failed: " << error.what() << "\n";
        return 1;
    }
}
