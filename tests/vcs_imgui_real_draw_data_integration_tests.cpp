#include <imgui.h>
#include <modloader/vcs_bridge/imgui_draw_data_adapter.hpp>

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

    const ImTextureID font_texture_id =
        (ImTextureID)(std::intptr_t)0x1234;
    io.Fonts->SetTexID(font_texture_id);

    ImGui::NewFrame();
    ImDrawList* draw_list = ImGui::GetBackgroundDrawList();
    assert(draw_list != nullptr);
    draw_list->PushClipRect(ImVec2(5.0f, 6.0f),
        ImVec2(250.0f, 190.0f), true);
    draw_list->AddTriangleFilled(
        ImVec2(20.0f, 25.0f), ImVec2(120.0f, 25.0f),
        ImVec2(20.0f, 125.0f), IM_COL32(255, 64, 32, 255));
    draw_list->PopClipRect();
    ImGui::Render();

    const ImDrawData* draw_data = ImGui::GetDrawData();
    assert(draw_data != nullptr && draw_data->Valid);
    assert(draw_data->CmdListsCount == draw_data->CmdLists.Size);
    assert(draw_data->CmdListsCount > 0);

    vcsml_bridge::overlay::DrawListBuilder builder;
    const auto resolve_texture = [font_texture_id](
        const ImDrawCmd& command,
        vcsml_bridge::overlay::DrawTextureHandle& output) {
        if (command.GetTexID() != font_texture_id) return false;
        output.token = 0x9876;
        output.generation = 4;
        output.reserved = 0;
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

    ImGui::DestroyContext(context);
    return 0;
}
