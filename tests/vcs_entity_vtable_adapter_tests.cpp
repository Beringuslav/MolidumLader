#include <modloader/vcs_x64/entity_vtables.hpp>
#include <cassert>
#include <cstdint>
#include <cstring>

using namespace modloader::vcs_x64;

int main() {
    TargetProfile profile{};
    alignas(std::uintptr_t) std::uint8_t object[0x80]{};
    const std::uintptr_t fake_vtable = 0x12345678u;
    std::memcpy(object, &fake_vtable, sizeof(fake_vtable));
    profile.entity_vtable = fake_vtable;
    const std::int16_t expected = 321;
    std::memcpy(object + kCEntityModelIndexOffset, &expected, sizeof(expected));

    assert(IsReadableRange(object, sizeof(object)));
    assert(IsProfiledEntityObject(profile, object));
    std::int16_t actual = -1;
    assert(TryGetProfiledEntityModelIndex(profile, object, actual));
    assert(actual == expected);
    assert(!IsProfiledEntityObject(profile, nullptr));
    assert(!TryGetProfiledEntityModelIndex(profile, nullptr, actual));

    const std::uintptr_t unknown_vtable = 0x87654321u;
    std::memcpy(object, &unknown_vtable, sizeof(unknown_vtable));
    assert(!IsProfiledEntityObject(profile, object));
    assert(!TryGetProfiledEntityModelIndex(profile, object, actual));
    return 0;
}
