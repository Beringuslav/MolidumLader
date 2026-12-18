#pragma warning(push)
#pragma warning(disable: 4201)
#include <modloader/modloader.hpp>
#pragma warning(pop)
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
