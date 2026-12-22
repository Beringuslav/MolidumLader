#pragma warning(disable: 4201 4706 4996)
#include <modloader/modloader.hpp>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>

#if defined(_WIN64)
static_assert(sizeof(void*) == 8, "x64 ABI test must use 64-bit pointers");
static_assert(offsetof(modloader_file_t, buffer) == 8, "x64 file buffer offset changed");
static_assert(offsetof(modloader_file_t, pos_eos) == 16, "x64 path byte offsets changed");
static_assert(offsetof(modloader_file_t, hash) == 20, "x64 hash offset changed");
static_assert(offsetof(modloader_file_t, parent) == 32, "x64 parent pointer offset changed");
static_assert(offsetof(modloader_file_t, size) == 40, "x64 size offset changed");
static_assert(offsetof(modloader_file_t, behaviour) == 56, "x64 behaviour offset changed");
static_assert(sizeof(modloader_file_t) == 64, "x64 modloader_file_t ABI size changed");
#else
static_assert(sizeof(void*) == 4, "x86 ABI test must use 32-bit pointers");
static_assert(offsetof(modloader_file_t, buffer) == 4, "x86 file buffer offset changed");
static_assert(offsetof(modloader_file_t, pos_eos) == 8, "x86 path byte offsets changed");
static_assert(offsetof(modloader_file_t, hash) == 12, "x86 hash offset changed");
static_assert(offsetof(modloader_file_t, parent) == 20, "x86 parent pointer offset changed");
static_assert(offsetof(modloader_file_t, size) == 24, "x86 size offset changed");
static_assert(offsetof(modloader_file_t, behaviour) == 40, "x86 behaviour offset changed");
static_assert(sizeof(modloader_file_t) == 48, "x86 modloader_file_t ABI size changed");
#endif
#include <cassert>
#include <cstdint>
#include <string>

int main() {
    const std::string mod_prefix = "modloader\\" + std::string(220, 'M') + "\\";
    const std::string relative = "models\\custom\\fronten1.txd";
    const std::string full_path = mod_prefix + relative;
    assert(full_path.size() > 255);

    modloader_file_t extended{};
    extended.buffer = full_path.c_str();
    extended.pos_eos = extended.pos_filedir = 0xFF;
    extended.pos_filename = extended.pos_filext = 0xFF;
    extended._rsv1 = MODLOADER_FILE_EXTENDED_PATH_FLAG |
        static_cast<uint32_t>(mod_prefix.size());
    assert(modloader_file_has_extended_path(&extended));
    assert(modloader_file_path_length(&extended) == full_path.size());
    assert(modloader_file_mod_relative_offset(&extended) == mod_prefix.size());
    assert(full_path.substr(modloader_file_filename_offset(&extended)) == "fronten1.txd");
    assert(full_path.substr(modloader_file_extension_offset(&extended)) == "txd");
    modloader::file extended_wrapper{};
    static_cast<modloader_file_t&>(extended_wrapper) = extended;
    assert(extended_wrapper.filebuffer_len() == full_path.size());
    assert(std::string(extended_wrapper.filedir()) == relative);
    assert(std::string(extended_wrapper.filename()) == "fronten1.txd");
    assert(std::string(extended_wrapper.filext()) == "txd");

    // A malformed extended offset must never expose a pointer past the path buffer.
    modloader_file_t malformed = extended;
    malformed._rsv1 = MODLOADER_FILE_EXTENDED_PATH_FLAG |
        static_cast<uint32_t>(full_path.size() + 100);
    assert(modloader_file_mod_relative_offset(&malformed) == full_path.size());
    assert(modloader_file_filename_offset(&malformed) == full_path.size());
    assert(modloader_file_extension_offset(&malformed) == full_path.size());
    modloader::file malformed_wrapper{};
    static_cast<modloader_file_t&>(malformed_wrapper) = malformed;
    assert(std::string(malformed_wrapper.filedir()).empty());

    const std::string legacy_path = "modloader\\short\\models\\car.dff";
    modloader_file_t legacy{};
    legacy.buffer = legacy_path.c_str();
    legacy.pos_eos = static_cast<uint8_t>(legacy_path.size());
    legacy.pos_filedir = 16;
    legacy.pos_filename = 23;
    legacy.pos_filext = 27;
    assert(!modloader_file_has_extended_path(&legacy));
    assert(modloader_file_path_length(&legacy) == legacy_path.size());
    assert(modloader_file_mod_relative_offset(&legacy) == 16);
    assert(modloader_file_filename_offset(&legacy) == 23);
    assert(modloader_file_extension_offset(&legacy) == 27);
    return 0;
}
