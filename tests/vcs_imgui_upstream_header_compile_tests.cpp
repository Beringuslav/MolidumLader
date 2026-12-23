#include <imgui.h>
#include <modloader/vcs_bridge/imgui_draw_data_adapter.hpp>

struct UpstreamImGuiTextureResolver {
    bool operator()(const ImDrawCmd& command,
                    vcsml_bridge::overlay::DrawTextureHandle& output) const {
        (void)command.GetTexID();
        output = {};
        return true;
    }
};

using UpstreamAdapter = bool(*)(
    const ImDrawData&,
    vcsml_bridge::overlay::DrawListBuilder&,
    UpstreamImGuiTextureResolver,
    ImDrawCallback);

UpstreamAdapter g_upstream_adapter =
    &vcsml_bridge::overlay::BuildDrawListFromImGui<
        ImDrawData, UpstreamImGuiTextureResolver, ImDrawCallback>;

int main() {
    ImDrawCallback reset_callback = ImDrawCallback_ResetRenderState;
    (void)reset_callback;
    return g_upstream_adapter ? 0 : 1;
}
