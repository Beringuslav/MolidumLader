#include <modloader/vcs_x64/overlay_draw_list_store.hpp>
#include <cassert>
#include <cstddef>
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

std::uint32_t BuildMeshList(std::uint8_t* output, std::uint32_t capacity) {
    namespace draw = vcsml_bridge::overlay;
    const std::uint32_t payload_size = static_cast<std::uint32_t>(
        sizeof(draw::DrawMeshPayload) + 3 * sizeof(draw::DrawVertex) +
        3 * sizeof(std::uint16_t));
    const std::uint32_t size = static_cast<std::uint32_t>(
        sizeof(draw::DrawListHeader) + sizeof(draw::DrawCommandHeader) +
        payload_size);
    if (!output || capacity < size) return 0;
    draw::DrawListHeader list{};
    list.magic = draw::kDrawListMagic;
    list.version = draw::kDrawListVersion;
    list.command_count = 1;
    list.total_size = size;
    draw::DrawCommandHeader command{};
    command.type = draw::DrawMesh;
    command.payload_size = payload_size;
    draw::DrawMeshPayload mesh{};
    mesh.clip_left = 0.0f; mesh.clip_top = 0.0f;
    mesh.clip_right = 320.0f; mesh.clip_bottom = 200.0f;
    mesh.texture.token = 0x1234;
    mesh.texture.generation = 1;
    mesh.vertex_count = 3;
    mesh.index_count = 3;
    const draw::DrawVertex vertices[3] = {
        {10.0f, 10.0f, 0.0f, 0.0f, 0xFFFFFFFFu},
        {100.0f, 10.0f, 1.0f, 0.0f, 0xFFFFFFFFu},
        {10.0f, 100.0f, 0.0f, 1.0f, 0xFFFFFFFFu}
    };
    const std::uint16_t indices[3] = {0, 1, 2};
    std::uint32_t offset = 0;
    std::memcpy(output + offset, &list, sizeof(list)); offset += sizeof(list);
    std::memcpy(output + offset, &command, sizeof(command)); offset += sizeof(command);
    std::memcpy(output + offset, &mesh, sizeof(mesh)); offset += sizeof(mesh);
    std::memcpy(output + offset, vertices, sizeof(vertices)); offset += sizeof(vertices);
    std::memcpy(output + offset, indices, sizeof(indices));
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

    // Version 2 indexed geometry validates clipping, UVs and texture handles.
    std::uint8_t mesh_list[vcsml_bridge::overlay::kMaxDrawListBytes]{};
    const std::uint32_t mesh_size =
        BuildMeshList(mesh_list, sizeof(mesh_list));
    assert(mesh_size != 0);
    assert(vcsml_bridge::overlay::ValidateDrawList(mesh_list, mesh_size));
    assert(store.Submit(handle, 100, 1, mesh_list, mesh_size));
    DrawListLease mesh_lease{};
    assert(store.Acquire(handle, mesh_lease));
    assert(vcsml_bridge::overlay::ValidateDrawList(
        mesh_lease.data, mesh_lease.size));
    assert(store.Release(mesh_lease));
    assert(store.Clear(handle));

    std::uint16_t invalid_index = 3;
    std::memcpy(mesh_list + mesh_size - sizeof(invalid_index),
        &invalid_index, sizeof(invalid_index));
    assert(!vcsml_bridge::overlay::ValidateDrawList(mesh_list, mesh_size));
    const std::uint16_t valid_index = 2;
    std::memcpy(mesh_list + mesh_size - sizeof(valid_index),
        &valid_index, sizeof(valid_index));
    vcsml_bridge::overlay::DrawTextureHandle invalid_texture{};
    invalid_texture.token = 0x1234;
    invalid_texture.generation = 1;
    invalid_texture.reserved = 1;
    const std::uint32_t mesh_payload_offset =
        sizeof(vcsml_bridge::overlay::DrawListHeader) +
        sizeof(vcsml_bridge::overlay::DrawCommandHeader);
    std::memcpy(mesh_list + mesh_payload_offset +
        offsetof(vcsml_bridge::overlay::DrawMeshPayload, texture),
        &invalid_texture, sizeof(invalid_texture));
    assert(!vcsml_bridge::overlay::ValidateDrawList(mesh_list, mesh_size));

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