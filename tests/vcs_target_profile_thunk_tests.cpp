#include <modloader/vcs_x64/target_profile.hpp>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

struct SyntheticHeaders {
    IMAGE_NT_HEADERS64 nt{};
    IMAGE_SECTION_HEADER sections[2]{};
};

constexpr std::uint32_t kImageSize = 0x4000;
constexpr std::uint32_t kTextRva = 0x1000;
constexpr std::uint32_t kThunkRva = 0x1000;
constexpr std::uint32_t kTargetRva = 0x1100;
constexpr std::uint32_t kExceptionRva = 0x2000;
constexpr std::uint32_t kUnwindRva = 0x2100;

const std::uint8_t kDeletingDestructorPrologue[23] = {
    0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24,
    0x08, 0x55, 0x57, 0x48, 0x81, 0xEC, 0xE8, 0x00,
    0x00, 0x00, 0x48, 0x8D, 0x6C, 0x24, 0x20
};

struct Fixture {
    std::vector<std::uint8_t> image;
    SyntheticHeaders headers;

    Fixture() : image(kImageSize, 0) {
        headers.nt.FileHeader.NumberOfSections = 2;
        headers.nt.FileHeader.SizeOfOptionalHeader =
            sizeof(IMAGE_OPTIONAL_HEADER64);
        headers.nt.OptionalHeader.SizeOfImage = kImageSize;
        headers.nt.OptionalHeader.DataDirectory[
            IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress = kExceptionRva;
        headers.nt.OptionalHeader.DataDirectory[
            IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size = sizeof(RUNTIME_FUNCTION);

        std::memcpy(headers.sections[0].Name, ".text", 6);
        headers.sections[0].Misc.VirtualSize = 0x1000;
        headers.sections[0].VirtualAddress = kTextRva;
        headers.sections[0].Characteristics =
            IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;

        std::memcpy(headers.sections[1].Name, ".pdata", 7);
        headers.sections[1].Misc.VirtualSize = 0x1000;
        headers.sections[1].VirtualAddress = kExceptionRva;
        headers.sections[1].Characteristics = IMAGE_SCN_MEM_READ;

        RUNTIME_FUNCTION function{};
        function.BeginAddress = kTargetRva;
        function.EndAddress = 0x1200;
        function.UnwindData = kUnwindRva;
        std::memcpy(image.data() + kExceptionRva,
            &function, sizeof(function));

        // UNWIND_INFO: version 1, no flags, 23-byte prologue, 5 unwind codes.
        image[kUnwindRva + 0] = 0x01;
        image[kUnwindRva + 1] = 23;
        image[kUnwindRva + 2] = 5;
        image[kUnwindRva + 3] = 0x25;
        std::memcpy(image.data() + kTargetRva,
            kDeletingDestructorPrologue, sizeof(kDeletingDestructorPrologue));

        image[kThunkRva] = 0xE9;
        const std::int32_t displacement =
            static_cast<std::int32_t>(kTargetRva) -
            static_cast<std::int32_t>(kThunkRva + 5);
        std::memcpy(image.data() + kThunkRva + 1,
            &displacement, sizeof(displacement));
    }

    bool Valid() const {
        return modloader::vcs_x64::detail::HasScalarDeletingDestructorThunk(
            image.data(), &headers.nt, kThunkRva, kImageSize);
    }
};

} // namespace

int main() {
    Fixture fixture;
    assert(fixture.Valid());

    // A changed target prologue must not be accepted.
    fixture.image[kTargetRva + 14] ^= 0x01;
    assert(!fixture.Valid());
    fixture.image[kTargetRva + 14] ^= 0x01;
    assert(fixture.Valid());

    // The target's unwind metadata is part of the ABI validation.
    fixture.image[kUnwindRva + 1] = 44;
    assert(!fixture.Valid());
    fixture.image[kUnwindRva + 1] = 23;
    assert(fixture.Valid());

    // Only an executable E9 thunk inside the target image is accepted.
    fixture.image[kThunkRva] = 0x90;
    assert(!fixture.Valid());
    fixture.image[kThunkRva] = 0xE9;
    assert(fixture.Valid());

    const std::int32_t out_of_image =
        static_cast<std::int32_t>(kImageSize + 0x100) -
        static_cast<std::int32_t>(kThunkRva + 5);
    std::memcpy(fixture.image.data() + kThunkRva + 1,
        &out_of_image, sizeof(out_of_image));
    assert(!fixture.Valid());
    return 0;
}
