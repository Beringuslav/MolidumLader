#include <imgui.h>
#include <modloader/vcs_bridge/imgui_draw_data_adapter.hpp>
#include <modloader/vcs_x64/overlay_texture_store.hpp>

#include <algorithm>
#include <cassert>
#include <cstdint>

int main() {
    ImGuiContext* context = ImGui::CreateContext();
    assert(context != nullptr);

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(320.0f, 200.0f);
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char* atlas_pixels = nullptr;
    int atlas_width = 0;
    int atlas_height = 0;
    int atlas_bytes_per_pixel = 0;
    io.Fonts->GetTexDataAsRGBA32(
        &atlas_pixels, &atlas_width, &atlas_height, &atlas_bytes_per_pixel);
    assert(atlas_pixels != nullptr);
    assert(atlas_width > 0 && atlas_height > 0);
    assert(atlas_bytes_per_pixel == 4);

    // Upload the real RGBA font atlas through the same bounded,
    // ordered texture-store path used by native and bridged overlays.
    modloader::vcs_x64::overlay::OverlayTextureStore texture_store;
    modloader::vcs_x64::overlay::OverlayHandle overlay{};
    overlay.token = 0x123;
    overlay.generation = 5;
    vcsml_bridge::overlay::DrawTextureHandle texture_handle{};
    assert(texture_store.Create(overlay, 0x456, 2,
        static_cast<std::uint32_t>(atlas_width),
        static_cast<std::uint32_t>(atlas_height), texture_handle));
    const std::uint64_t atlas_size_wide =
        static_cast<std::uint64_t>(atlas_width) *
        static_cast<std::uint64_t>(atlas_height) * 4u;
    assert(atlas_size_wide <=
        modloader::vcs_x64::overlay::kMaxOverlayTextureBytes);
    const std::uint32_t atlas_size =
        static_cast<std::uint32_t>(atlas_size_wide);
    for (std::uint32_t offset = 0; offset < atlas_size;) {
        const std::uint32_t chunk = (std::min)(
            vcsml_bridge::overlay::kMaxTextureChunkBytes,
            atlas_size - offset);
        assert(texture_store.Write(overlay, texture_handle, offset,
            atlas_pixels + offset, chunk));
        offset += chunk;
    }
    assert(texture_store.Size() == 1);
    assert(texture_store.AllocatedBytes() == atlas_size);

    const ImTextureID font_texture_id =
        (ImTextureID)(std::intptr_t)texture_handle.token;
    io.Fonts->SetTexID(font_texture_id);

    ImGui::NewFrame();
    ImDrawList* draw_list = ImGui::GetBackgroundDrawList();
    assert(draw_list != nullptr);
    draw_list->PushClipRect(ImVec2(5.0f, 6.0f),
        ImVec2(250.0f, 190.0f), true);
    draw_list->AddTriangleFilled(
        ImVec2(20.0f, 25.0f), ImVec2(120.0f, 25.0f),
        ImVec2(20.0f, 125.0f), IM_COL32(255, 64, 32, 255));
    draw_list->AddText(
        ImVec2(30.0f, 140.0f), IM_COL32(240, 240, 240, 255),
        "MolidumLader ImGui bridge");
    draw_list->PopClipRect();
    ImGui::Render();

    const ImDrawData* draw_data = ImGui::GetDrawData();
    assert(draw_data != nullptr && draw_data->Valid);
    assert(draw_data->CmdListsCount == draw_data->CmdLists.Size);
    assert(draw_data->CmdListsCount > 0);

    vcsml_bridge::overlay::DrawListBuilder builder;
    const auto resolve_texture = [font_texture_id, texture_handle](
        const ImDrawCmd& command,
        vcsml_bridge::overlay::DrawTextureHandle& output) {
        if (command.GetTexID() != font_texture_id) return false;
        output = texture_handle;
        return true;
    };

    const bool converted =
        vcsml_bridge::overlay::BuildDrawListFromImGui(
            *draw_data, builder, resolve_texture,
            ImDrawCallback_ResetRenderState);
    assert(converted);
    assert(builder.CommandCount() > 0);
    assert(vcsml_bridge::overlay::ValidateDrawList(
        builder.Data(), builder.Size()));
    assert(texture_store.Destroy(overlay, texture_handle));
    assert(texture_store.Size() == 0);

    ImGui::DestroyContext(context);
    return 0;
}
