#include <modloader/vcs_bridge/imgui_draw_data_adapter.hpp>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace vcsml_bridge::overlay;

struct MockVec2 { float x = 0; float y = 0; };
struct MockVec4 { float x = 0; float y = 0; float z = 0; float w = 0; };

template <typename T>
struct MockImVector {
    int Size = 0;
    T* Data = nullptr;
};

struct MockDrawVert {
    MockVec2 pos;
    MockVec2 uv;
    std::uint32_t col = 0xFFFFFFFFu;
};

struct MockDrawCmd;
struct MockDrawList;
using MockDrawCallback = void(*)(const MockDrawList*, const MockDrawCmd*);

struct MockDrawCmd {
    std::uint32_t ElemCount = 0;
    MockVec4 ClipRect;
    std::uintptr_t TextureId = 0;
    MockDrawCallback UserCallback = nullptr;
    void* UserCallbackData = nullptr;
    std::uint32_t IdxOffset = 0;
    std::uint32_t VtxOffset = 0;
};

struct MockDrawList {
    MockImVector<MockDrawVert> VtxBuffer;
    MockImVector<std::uint16_t> IdxBuffer;
    MockImVector<MockDrawCmd> CmdBuffer;
};

struct MockDrawData {
    int CmdListsCount = 0;
    MockImVector<MockDrawList*> CmdLists;
    MockVec2 DisplayPos;
    MockVec2 DisplaySize;
    MockVec2 FramebufferScale;
};

void ResetRenderStateCallback(const MockDrawList*, const MockDrawCmd*) {}
void CustomDrawCallback(const MockDrawList*, const MockDrawCmd*) {}

struct MockTextureResolver {
    std::uintptr_t expected_id = 0;
    DrawTextureHandle handle{};

    bool operator()(const MockDrawCmd& command,
                    DrawTextureHandle& output) const {
        if (command.TextureId == 0) {
            output = {};
            return true;
        }
        if (command.TextureId != expected_id) return false;
        output = handle;
        return true;
    }
};

int main() {
    DrawListBuilder builder;
    MockDrawVert vertices[] = {
        {{15, 20}, {0, 0}, 0xFF332211u},
        {{35, 20}, {1, 0}, 0xFF665544u},
        {{15, 40}, {0, 1}, 0xFF998877u},
        {{50, 50}, {0, 0}, 0xFFFFFFFFu}
    };
    std::uint16_t indices[] = {3, 0, 1, 0, 1, 2};
    MockDrawCmd command{};
    command.ElemCount = 3;
    command.ClipRect = {10, 20, 80, 70};
    command.TextureId = 0x1234;
    command.IdxOffset = 0;
    command.VtxOffset = 0;

    MockDrawList list{};
    list.VtxBuffer = {4, vertices};
    list.IdxBuffer = {6, indices};
    list.CmdBuffer = {1, &command};
    MockDrawList* lists[] = {&list};
    MockDrawData data{};
    data.CmdListsCount = 1;
    data.CmdLists = {1, lists};
    data.DisplayPos = {5, 10};
    data.DisplaySize = {100, 100};
    data.FramebufferScale = {2, 2};

    MockTextureResolver resolver{};
    resolver.expected_id = 0x1234;
    resolver.handle.token = 0x55;
    resolver.handle.generation = 3;
    assert(BuildDrawListFromImGui(data, builder, resolver,
        &ResetRenderStateCallback));
    assert(builder.CommandCount() == 1);
    assert(ValidateDrawList(builder.Data(), builder.Size()));

    const auto* bytes =
        static_cast<const std::uint8_t*>(builder.Data());
    DrawListHeader header{};
    std::memcpy(&header, bytes, sizeof(header));
    assert(header.command_count == 1);
    DrawCommandHeader draw_command{};
    std::memcpy(&draw_command, bytes + sizeof(header), sizeof(draw_command));
    DrawMeshPayload mesh{};
    std::memcpy(&mesh, bytes + sizeof(header) + sizeof(draw_command),
        sizeof(mesh));
    assert(mesh.clip_left == 10.0f && mesh.clip_top == 20.0f);
    assert(mesh.clip_right == 150.0f && mesh.clip_bottom == 120.0f);
    assert(mesh.texture.token == resolver.handle.token);
    assert(mesh.texture.generation == resolver.handle.generation);
    DrawVertex output_vertices[3]{};
    std::memcpy(output_vertices,
        bytes + sizeof(header) + sizeof(draw_command) + sizeof(mesh),
        sizeof(output_vertices));
    assert(output_vertices[0].x == 90.0f);
    assert(output_vertices[0].y == 80.0f);
    assert(output_vertices[0].color == 0xFFFFFFFFu);
#if defined(IMGUI_USE_BGRA_PACKED_COLOR)
    assert(output_vertices[1].color == 0xFF332211u);
#else
    assert(output_vertices[1].color == 0xFF112233u);
#endif

    // Non-zero IdxOffset and VtxOffset are applied before rebasing.
    std::uint16_t offset_indices[] = {2, 2, 2, 0, 1, 2};
    MockDrawCmd offset_command = command;
    offset_command.ElemCount = 3;
    offset_command.IdxOffset = 3;
    offset_command.VtxOffset = 1;
    list.VtxBuffer = {4, vertices};
    list.IdxBuffer = {6, offset_indices};
    list.CmdBuffer = {1, &offset_command};
    assert(BuildDrawListFromImGui(data, builder, resolver,
        &ResetRenderStateCallback));
    assert(ValidateDrawList(builder.Data(), builder.Size()));

    // 32-bit index streams are split into bounded 16-bit meshes.
    std::vector<MockDrawVert> large_vertices(2199);
    std::vector<std::uint32_t> large_indices(2199);
    for (std::uint32_t i = 0; i < 2199; ++i) {
        large_vertices[i].pos = {static_cast<float>(i % 200),
            static_cast<float>(i / 200)};
        large_vertices[i].uv = {0, 0};
        large_vertices[i].col = 0xFFFFFFFFu;
        large_indices[i] = i;
    }
    MockDrawCmd large_command{};
    large_command.ElemCount = static_cast<std::uint32_t>(large_indices.size());
    large_command.ClipRect = {0, 0, 200, 200};
    // Use a separate list type with 32-bit indices below.
    struct MockDrawList32 {
        MockImVector<MockDrawVert> VtxBuffer;
        MockImVector<std::uint32_t> IdxBuffer;
        MockImVector<MockDrawCmd> CmdBuffer;
    };
    MockDrawList32 large_list32{};
    large_list32.VtxBuffer = {static_cast<int>(large_vertices.size()),
        large_vertices.data()};
    large_list32.IdxBuffer = {static_cast<int>(large_indices.size()),
        large_indices.data()};
    large_list32.CmdBuffer = {1, &large_command};
    MockDrawList32* large_lists32[] = {&large_list32};
    struct MockDrawData32 {
        int CmdListsCount;
        MockImVector<MockDrawList32*> CmdLists;
        MockVec2 DisplayPos;
        MockVec2 DisplaySize;
        MockVec2 FramebufferScale;
    } large_data32{};
    large_data32.CmdListsCount = 1;
    large_data32.CmdLists = {1, large_lists32};
    large_data32.DisplaySize = {200, 200};
    large_data32.FramebufferScale = {1, 1};
    assert(BuildDrawListFromImGui(large_data32, builder, resolver,
        &ResetRenderStateCallback));
    assert(builder.CommandCount() == 2);
    assert(ValidateDrawList(builder.Data(), builder.Size()));

    // The ImGui reset-render-state callback is harmless; custom callbacks
    // are not executed in the host and therefore must be rejected.
    MockDrawCmd callback_command{};
    callback_command.UserCallback = &ResetRenderStateCallback;
    list.CmdBuffer = {1, &callback_command};
    assert(BuildDrawListFromImGui(data, builder, resolver,
        &ResetRenderStateCallback));
    assert(builder.CommandCount() == 0);
    callback_command.UserCallback = &CustomDrawCallback;
    assert(!BuildDrawListFromImGui(data, builder, resolver,
        &ResetRenderStateCallback));

    // Invalid index ranges, non-triangle element counts and invalid scale fail.
    MockDrawCmd invalid_command = command;
    invalid_command.ElemCount = 4;
    list.CmdBuffer = {1, &invalid_command};
    assert(!BuildDrawListFromImGui(data, builder, resolver,
        &ResetRenderStateCallback));
    invalid_command = command;
    invalid_command.ElemCount = 3;
    invalid_command.IdxOffset = 99;
    list.CmdBuffer = {1, &invalid_command};
    assert(!BuildDrawListFromImGui(data, builder, resolver,
        &ResetRenderStateCallback));
    std::uint16_t invalid_vertex_indices[] = {0, 1, 4};
    list.IdxBuffer = {3, invalid_vertex_indices};
    invalid_command = command;
    invalid_command.ElemCount = 3;
    invalid_command.IdxOffset = 0;
    list.CmdBuffer = {1, &invalid_command};
    assert(!BuildDrawListFromImGui(data, builder, resolver,
        &ResetRenderStateCallback));
    MockDrawData invalid_data = data;
    invalid_data.FramebufferScale = {0, 1};
    assert(!BuildDrawListFromImGui(invalid_data, builder, resolver,
        &ResetRenderStateCallback));
    return 0;
}
