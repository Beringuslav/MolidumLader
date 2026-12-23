#include <modloader/vcs_x64/overlay_draw_list_store.hpp>
#include <cassert>
#include <cstdint>
#include <cstring>

using namespace modloader::vcs_x64::overlay;

namespace {
std::uint32_t BuildList(std::uint8_t* output, std::uint32_t capacity,
                        std::uint32_t color) {
    const std::uint32_t size = static_cast<std::uint32_t>(
        sizeof(vcsml_bridge::overlay::DrawListHeader) +
        sizeof(vcsml_bridge::overlay::DrawCommandHeader) +
        sizeof(vcsml_bridge::overlay::DrawRectPayload));
    if (!output || capacity < size) return 0;
    vcsml_bridge::overlay::DrawListHeader list{};
    list.magic = vcsml_bridge::overlay::kDrawListMagic;
    list.version = vcsml_bridge::overlay::kDrawListVersion;
    list.command_count = 1;
    list.total_size = size;
    vcsml_bridge::overlay::DrawCommandHeader command{};
    command.type = vcsml_bridge::overlay::DrawFillRect;
    command.payload_size = sizeof(vcsml_bridge::overlay::DrawRectPayload);
    vcsml_bridge::overlay::DrawRectPayload rect{};
    rect.x = 12.0f; rect.y = 24.0f;
    rect.width = 160.0f; rect.height = 48.0f;
    rect.color = color;
    std::memcpy(output, &list, sizeof(list));
    std::memcpy(output + sizeof(list), &command, sizeof(command));
    std::memcpy(output + sizeof(list) + sizeof(command), &rect, sizeof(rect));
    return size;
}
}

int main() {
    static DrawListStore store;
    OverlayHandle handle{};
    handle.token = 10; handle.generation = 2;
    std::uint8_t first[128]{}, second[128]{}, third[128]{};
    const std::uint32_t first_size = BuildList(first, sizeof(first), 0xFF112233u);
    const std::uint32_t second_size = BuildList(second, sizeof(second), 0xFF445566u);
    const std::uint32_t third_size = BuildList(third, sizeof(third), 0xFF778899u);
    assert(first_size && second_size && third_size);
    assert(store.Submit(handle, 100, 1, first, first_size));
    assert(store.Size() == 1);

    DrawListLease lease_a{};
    assert(store.Acquire(handle, lease_a));
    assert(lease_a.valid && lease_a.size == first_size);
    assert(vcsml_bridge::overlay::ValidateDrawList(lease_a.data, lease_a.size));

    // The writer may publish the alternate buffer while the renderer keeps
    // the previous frame leased.
    assert(store.Submit(handle, 100, 1, second, second_size));
    DrawListLease lease_b{};
    assert(store.Acquire(handle, lease_b));
    assert(lease_b.valid && lease_b.revision > lease_a.revision);
    assert(!store.Submit(handle, 100, 1, third, third_size));

    // Once the old buffer is released, it becomes writable again.
    assert(store.Release(lease_a));
    assert(store.Submit(handle, 100, 1, third, third_size));
    assert(store.Release(lease_b));

    DrawListLease lease_c{};
    assert(store.Acquire(handle, lease_c));
    assert(lease_c.revision > lease_b.revision);
    assert(store.Clear(handle));
    assert(!store.Acquire(handle, lease_a));
    assert(!store.Submit(handle, 100, 1, first, first_size));
    assert(store.Release(lease_c));
    assert(store.Size() == 0);

    // Ownership prevents another worker from replacing an existing list.
    assert(store.Submit(handle, 100, 1, first, first_size));
    assert(!store.Submit(handle, 200, 1, second, second_size));
    assert(store.ClearOwner(100, 1) == 1);
    assert(store.Size() == 0);

    // Invalid wire data is rejected before it can enter the render queue.
    first[0] ^= 0xFFu;
    assert(!store.Submit(handle, 100, 1, first, first_size));
    assert(store.DroppedCount() >= 3);

    // Every registered overlay can own a draw list up to the shared limit.
    static DrawListStore bounded_store;
    OverlayHandle bounded[kMaxStoredOverlayDrawLists]{};
    for (std::size_t i = 0; i < kMaxStoredOverlayDrawLists; ++i) {
        bounded[i].token = static_cast<std::uint64_t>(i + 1);
        bounded[i].generation = 1;
        assert(bounded_store.Submit(bounded[i], 500, 1, second, second_size));
    }
    assert(bounded_store.Size() == kMaxStoredOverlayDrawLists);
    OverlayHandle overflow{};
    overflow.token = kMaxStoredOverlayDrawLists + 1;
    overflow.generation = 1;
    assert(!bounded_store.Submit(overflow, 500, 1, second, second_size));
    assert(bounded_store.Size() == kMaxStoredOverlayDrawLists);
    assert(bounded_store.ClearOwner(500, 1) == kMaxStoredOverlayDrawLists);
    assert(bounded_store.Size() == 0);
    return 0;
}