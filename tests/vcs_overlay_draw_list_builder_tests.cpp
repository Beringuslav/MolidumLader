#include <modloader/vcs_bridge/overlay_draw_list_builder.hpp>

#include <cassert>
#include <cstdint>

using namespace vcsml_bridge::overlay;

int main() {
    DrawListBuilder builder;
    assert(builder.CommandCount() == 0);
    assert(builder.Finalize());
    assert(ValidateDrawList(builder.Data(), builder.Size()));

    const DrawVertex triangle[] = {
        {10.0f, 10.0f, 0.0f, 0.0f, 0xFFFFFFFFu},
        {100.0f, 10.0f, 1.0f, 0.0f, 0xFFFFFFFFu},
        {10.0f, 100.0f, 0.0f, 1.0f, 0xFFFFFFFFu}
    };
    const std::uint16_t triangle_indices[] = {0, 1, 2};
    DrawTextureHandle no_texture{};
    assert(builder.AddMesh(0, 0, 640, 480, no_texture,
        triangle, 3, triangle_indices, 3));
    assert(builder.CommandCount() == 1);
    assert(builder.Data() == nullptr); // Finalize is required after mutation.
    assert(builder.Finalize());
    assert(ValidateDrawList(builder.Data(), builder.Size()));

    DrawListHeader header{};
    std::memcpy(&header, builder.Data(), sizeof(header));
    assert(header.version == kDrawListVersion);
    assert(header.command_count == 1);
    assert(header.total_size == builder.Size());

    DrawCommandHeader command{};
    std::memcpy(&command,
        static_cast<const std::uint8_t*>(builder.Data()) + sizeof(header),
        sizeof(command));
    assert(command.type == DrawMesh);

    DrawTextureHandle font_atlas{};
    font_atlas.token = 0x1234;
    font_atlas.generation = 7;
    assert(builder.AddMesh(4, 5, 120, 80, font_atlas,
        triangle, 3, triangle_indices, 3));
    assert(builder.Finalize());
    assert(ValidateDrawList(builder.Data(), builder.Size()));

    const std::uint32_t previous_size = builder.Size();
    const std::uint16_t previous_count = builder.CommandCount();
    const std::uint16_t bad_indices[] = {0, 1, 3};
    assert(!builder.AddMesh(0, 0, 10, 10, no_texture,
        triangle, 3, bad_indices, 3));
    assert(!builder.AddMesh(0, 0, 10, 10, no_texture,
        triangle, 3, triangle_indices, 2));
    assert(!builder.AddMesh(5, 5, 4, 8, no_texture,
        triangle, 3, triangle_indices, 3));
    DrawTextureHandle malformed_texture{};
    malformed_texture.token = 1;
    assert(!builder.AddMesh(0, 0, 10, 10, malformed_texture,
        triangle, 3, triangle_indices, 3));
    assert(builder.Size() == previous_size);
    assert(builder.CommandCount() == previous_count);
    assert(builder.Finalize());

    DrawVertex invalid_vertices[3] = {
        triangle[0], triangle[1], triangle[2]
    };
    invalid_vertices[1].u = 100.0f;
    assert(!builder.AddMesh(0, 0, 10, 10, no_texture,
        invalid_vertices, 3, triangle_indices, 3));

    // The builder stops at the byte budget before the protocol's command
    // count limit; failed appends must leave the last valid list untouched.
    builder.Reset();
    std::uint32_t accepted_meshes = 0;
    while (builder.AddMesh(0, 0, 640, 480, no_texture,
            triangle, 3, triangle_indices, 3)) {
        ++accepted_meshes;
    }
    assert(accepted_meshes > 0 && accepted_meshes < kMaxDrawCommands);
    assert(builder.CommandCount() == accepted_meshes);
    assert(builder.Size() <= kMaxDrawListBytes);
    assert(builder.Size() > kMaxDrawListBytes - 512u);
    assert(builder.Finalize());
    assert(ValidateDrawList(builder.Data(), builder.Size()));

    builder.Reset();
    assert(builder.CommandCount() == 0);
    assert(builder.Finalize());
    assert(ValidateDrawList(builder.Data(), builder.Size()));
    return 0;
}
