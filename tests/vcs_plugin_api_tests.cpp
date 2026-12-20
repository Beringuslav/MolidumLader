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

void TestLoadedCountUpdates() {
    VCSPLUGIN_Context first{};
    VCSPLUGIN_Context second{};
    vcsml_vcs_plugin::UpdateLoadedCount(first, 1);
    vcsml_vcs_plugin::UpdateLoadedCount(second, 2);
    vcsml_vcs_plugin::UpdateLoadedCount(first, 5);
    vcsml_vcs_plugin::UpdateLoadedCount(second, 5);
    Require(first.mods_loaded == 5 && second.mods_loaded == 5,
        "Previously initialized plugin contexts must observe the live loaded-plugin count.");
}

void TestApiVersionSelection() {
    using vcsml_vcs_plugin::SelectApiVersion;
    using vcsml_vcs_plugin::ParseApiVersionValue;
    Require(ParseApiVersionValue("2") == VCSPLUGIN_API_V2,
        "The sidecar parser must accept API v2.");
    const char whitespace_version[] = { ' ', '\\t', '3', '\\r', '\\n', '\\0' };
    Require(ParseApiVersionValue(whitespace_version) == VCSPLUGIN_API_V3,
        "The sidecar parser must accept surrounding whitespace.");
    Require(ParseApiVersionValue("99") == 99,
        "Numeric but unsupported sidecar versions must remain distinguishable.");
    Require(ParseApiVersionValue("") == 0 &&
            ParseApiVersionValue(nullptr) == 0,
        "Missing sidecar values must not silently select API v3.");
    Require(ParseApiVersionValue("two") == 0 &&
            ParseApiVersionValue("2junk") == 0 &&
            ParseApiVersionValue("-2") == 0 &&
            ParseApiVersionValue("4294967296") == 0,
        "Malformed or overflowing sidecar values must be rejected.");
    Require(SelectApiVersion(false, 0, false, 0) == VCSPLUGIN_API_V3,
        "An unmarked plugin must select the documented default API v3.");
    Require(SelectApiVersion(false, 0, true, VCSPLUGIN_API_V2) == VCSPLUGIN_API_V2,
        "An explicit sidecar must select the legacy API v2 ABI.");
    Require(SelectApiVersion(true, VCSPLUGIN_API_V3, false, 0) == VCSPLUGIN_API_V3,
        "An explicit API version export must select API v3.");
    Require(SelectApiVersion(true, 99, true, VCSPLUGIN_API_V2) == 99,
        "An exported API version must take precedence over sidecar metadata.");
    Require(SelectApiVersion(false, 0, true, VCSPLUGIN_API_V3) == VCSPLUGIN_API_V3,
        "An explicit sidecar must allow legacy API v3 plugins without a query export.");
    Require(SelectApiVersion(false, 0, true, 99) == 99,
        "An unsupported sidecar version must remain unsupported.");
    Require(SelectApiVersion(false, 0, false, 0, VCSPLUGIN_API_V2) == VCSPLUGIN_API_V2,
        "A known legacy plugin profile must select API v2 when no explicit marker exists.");
    Require(SelectApiVersion(false, 0, true, VCSPLUGIN_API_V3, VCSPLUGIN_API_V2) == VCSPLUGIN_API_V3,
        "An explicit sidecar must override a built-in legacy plugin profile.");
}

void TestApiV2(const char* path) {
    HMODULE module = LoadLibraryA(path);
    Require(module != nullptr, "Could not load the API v2 fixture DLL.");
    auto version = GetProcAddress(module, "VCSPLUGIN_GetApiVersion");
    Require(version == nullptr, "The API v2 fixture must model a legacy plugin without a version export.");
    Require(vcsml_vcs_plugin::SelectApiVersion(
        version != nullptr, 0, true, VCSPLUGIN_API_V2) == VCSPLUGIN_API_V2,
        "The explicit API v2 sidecar selection did not select the legacy ABI.");
    auto init = reinterpret_cast<VCSPLUGIN_InitV2>(
        GetProcAddress(module, "VCSPLUGIN_Init"));
    auto get_state = reinterpret_cast<GetStateFn>(
        GetProcAddress(module, "VCSPLUGIN_TestGetState"));
    Require(init && get_state, "The API v2 fixture exports are incomplete.");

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
    Require(vcsml_vcs_plugin::SelectApiVersion(version != nullptr, version(), false, 0) ==
        VCSPLUGIN_API_V3, "The explicit API v3 export was not selected.");

    VCSPLUGIN_Context context{};
    context.api_version = VCSPLUGIN_API_V3;
    context.struct_size = static_cast<std::uint32_t>(sizeof(context));
    context.base = 0x0000000140000000ull;
    context.image_size = 0x2609000;
    context.module = reinterpret_cast<HMODULE>(context.base);
    context.binary_hash = 0x4c051b2262126954ull;
    Require(init(&context) != 0, "The API v3 initializer did not return a nonzero success result.");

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
        TestApiVersionSelection();
        TestLoadedCountUpdates();
        TestApiV2(argv[1]);
        TestApiV3(argv[2]);
        std::cout << "VCS plugin API v2/v3 ABI tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VCS plugin API ABI tests failed: " << error.what() << "\n";
        return 1;
    }
}
