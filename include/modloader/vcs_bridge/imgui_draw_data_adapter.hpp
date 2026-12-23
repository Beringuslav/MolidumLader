#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include <modloader/vcs_bridge/overlay_draw_list_builder.hpp>

namespace vcsml_bridge {
namespace overlay {

// Adapter for Dear ImGui-compatible draw-data layouts (ImGui 1.71+ fields).
// It intentionally has no imgui.h dependency: the concrete ImDrawData,
// ImDrawList and ImDrawCmd types are supplied by the caller's build.
//
// The texture resolver must map a command's texture identifier to a
// generation-scoped host texture handle. Custom ImGui callbacks are rejected;
// ImDrawCallback_ResetRenderState is ignored because every host mesh command
// establishes the renderer state it needs. 16- and 32-bit ImDrawIdx streams
// are accepted and split/rebased into the bridge's bounded 16-bit meshes.
template <typename DrawData, typename TextureResolver, typename ResetCallback>
bool BuildDrawListFromImGui(
    const DrawData& draw_data, DrawListBuilder& builder,
    TextureResolver resolve_texture,
    ResetCallback reset_render_state_callback) {
    builder.Reset();

    if (draw_data.CmdListsCount < 0 ||
        draw_data.CmdListsCount > kMaxDrawCommands ||
        draw_data.CmdListsCount != draw_data.CmdLists.Size ||
        (draw_data.CmdListsCount != 0 && !draw_data.CmdLists.Data))
        return false;

    const float scale_x = draw_data.FramebufferScale.x;
    const float scale_y = draw_data.FramebufferScale.y;
    const float display_width = draw_data.DisplaySize.x;
    const float display_height = draw_data.DisplaySize.y;
    const float display_x = draw_data.DisplayPos.x;
    const float display_y = draw_data.DisplayPos.y;
    if (!std::isfinite(scale_x) || !std::isfinite(scale_y) ||
        !std::isfinite(display_width) || !std::isfinite(display_height) ||
        !std::isfinite(display_x) || !std::isfinite(display_y) ||
        scale_x <= 0.0f || scale_y <= 0.0f ||
        display_width <= 0.0f || display_height <= 0.0f)
        return false;

    const float framebuffer_width = display_width * scale_x;
    const float framebuffer_height = display_height * scale_y;
    if (!std::isfinite(framebuffer_width) ||
        !std::isfinite(framebuffer_height) ||
        framebuffer_width > 16384.0f || framebuffer_height > 16384.0f)
        return false;

    std::uint32_t processed_commands = 0;
    for (int list_index = 0; list_index < draw_data.CmdListsCount;
         ++list_index) {
        const auto* list = draw_data.CmdLists.Data[list_index];
        if (!list || list->VtxBuffer.Size < 0 ||
            list->IdxBuffer.Size < 0 || list->CmdBuffer.Size < 0 ||
            (list->VtxBuffer.Size != 0 && !list->VtxBuffer.Data) ||
            (list->IdxBuffer.Size != 0 && !list->IdxBuffer.Data) ||
            (list->CmdBuffer.Size != 0 && !list->CmdBuffer.Data))
            return false;

        for (int command_index = 0;
             command_index < list->CmdBuffer.Size; ++command_index) {
            if (++processed_commands > kMaxDrawCommands) return false;
            const auto& command = list->CmdBuffer.Data[command_index];
            if (command.UserCallback) {
                if (command.UserCallback == reset_render_state_callback)
                    continue;
                return false;
            }

            const std::uint64_t element_count =
                static_cast<std::uint64_t>(command.ElemCount);
            if (element_count == 0) continue;
            const std::uint64_t index_end =
                static_cast<std::uint64_t>(command.IdxOffset) + element_count;
            if ((element_count % 3u) != 0 ||
                index_end > static_cast<std::uint64_t>(list->IdxBuffer.Size))
                return false;

            float clip_left =
                (command.ClipRect.x - display_x) * scale_x;
            float clip_top =
                (command.ClipRect.y - display_y) * scale_y;
            float clip_right =
                (command.ClipRect.z - display_x) * scale_x;
            float clip_bottom =
                (command.ClipRect.w - display_y) * scale_y;
            if (!std::isfinite(clip_left) || !std::isfinite(clip_top) ||
                !std::isfinite(clip_right) || !std::isfinite(clip_bottom))
                return false;
            clip_left = (std::max)(0.0f, clip_left);
            clip_top = (std::max)(0.0f, clip_top);
            clip_right = (std::min)(framebuffer_width, clip_right);
            clip_bottom = (std::min)(framebuffer_height, clip_bottom);
            if (clip_right <= clip_left || clip_bottom <= clip_top)
                continue;

            DrawTextureHandle texture{};
            try {
                if (!resolve_texture(command, texture)) return false;
            } catch (...) {
                return false;
            }
            if (texture.reserved != 0 ||
                ((texture.token == 0) != (texture.generation == 0)))
                return false;

            std::array<DrawVertex, kMaxMeshVertices> vertices{};
            std::array<std::uint16_t, kMaxMeshIndices> indices{};
            // Open-addressed map from source vertex index to the local 16-bit
            // index. Capacity is twice the maximum vertices in one mesh.
            std::array<std::uint32_t, 4096> source_keys{};
            std::array<std::uint16_t, 4096> local_values{};
            std::uint32_t vertex_count = 0;
            std::uint32_t index_count = 0;

            const auto find_local = [&](std::uint32_t source_index,
                                        std::uint16_t& local_index) {
                const std::uint32_t key = source_index + 1u;
                std::size_t slot =
                    (static_cast<std::uint64_t>(source_index) *
                     2654435761ull) & (source_keys.size() - 1u);
                for (std::size_t probe = 0; probe < source_keys.size(); ++probe) {
                    if (source_keys[slot] == 0) return false;
                    if (source_keys[slot] == key) {
                        local_index = local_values[slot];
                        return true;
                    }
                    slot = (slot + 1u) & (source_keys.size() - 1u);
                }
                return false;
            };

            const auto add_local = [&](std::uint32_t source_index,
                                       std::uint16_t& local_index) {
                const std::uint32_t key = source_index + 1u;
                std::size_t slot =
                    (static_cast<std::uint64_t>(source_index) *
                     2654435761ull) & (source_keys.size() - 1u);
                for (std::size_t probe = 0; probe < source_keys.size(); ++probe) {
                    if (source_keys[slot] == 0) {
                        if (vertex_count >= kMaxMeshVertices) return false;
                        const auto& source =
                            list->VtxBuffer.Data[source_index];
                        DrawVertex vertex{};
                        vertex.x = (source.pos.x - display_x) * scale_x;
                        vertex.y = (source.pos.y - display_y) * scale_y;
                        vertex.u = source.uv.x;
                        vertex.v = source.uv.y;
                        const std::uint32_t color =
                            static_cast<std::uint32_t>(source.col);
                        // ImGui's packed IM_COL32 is AABBGGRR on little-endian
                        // targets; the bridge contract is 0xAARRGGBB.
#if defined(IMGUI_USE_BGRA_PACKED_COLOR)
                        vertex.color = color;
#else
                        vertex.color = (color & 0xFF00FF00u) |
                            ((color & 0x00FF0000u) >> 16) |
                            ((color & 0x000000FFu) << 16);
#endif
                        if (!std::isfinite(vertex.x) ||
                            !std::isfinite(vertex.y) ||
                            !std::isfinite(vertex.u) ||
                            !std::isfinite(vertex.v))
                            return false;
                        local_index = static_cast<std::uint16_t>(vertex_count);
                        vertices[vertex_count] = vertex;
                        source_keys[slot] = key;
                        local_values[slot] = local_index;
                        ++vertex_count;
                        return true;
                    }
                    if (source_keys[slot] == key) {
                        local_index = local_values[slot];
                        return true;
                    }
                    slot = (slot + 1u) & (source_keys.size() - 1u);
                }
                return false;
            };

            const auto flush = [&]() {
                if (index_count == 0) return true;
                if (!builder.AddMesh(clip_left, clip_top,
                        clip_right, clip_bottom, texture,
                        vertices.data(), vertex_count,
                        indices.data(), index_count))
                    return false;
                vertex_count = 0;
                index_count = 0;
                source_keys.fill(0);
                local_values.fill(0);
                return true;
            };

            for (std::uint64_t element = 0;
                 element < element_count; element += 3u) {
                std::uint32_t triangle_sources[3]{};
                std::uint32_t additional_vertices = 0;
                for (std::uint32_t corner = 0; corner < 3; ++corner) {
                    const std::uint64_t source_index =
                        static_cast<std::uint64_t>(
                            list->IdxBuffer.Data[
                                static_cast<std::size_t>(command.IdxOffset) +
                                static_cast<std::size_t>(element + corner)]) +
                        static_cast<std::uint64_t>(command.VtxOffset);
                    if (source_index >=
                        static_cast<std::uint64_t>(list->VtxBuffer.Size) ||
                        source_index >= 0xFFFFFFFFull)
                        return false;
                    triangle_sources[corner] =
                        static_cast<std::uint32_t>(source_index);
                    bool duplicate_in_triangle = false;
                    for (std::uint32_t previous = 0;
                         previous < corner; ++previous) {
                        if (triangle_sources[previous] ==
                            triangle_sources[corner]) {
                            duplicate_in_triangle = true;
                            break;
                        }
                    }
                    std::uint16_t ignored = 0;
                    if (!duplicate_in_triangle &&
                        !find_local(triangle_sources[corner], ignored))
                        ++additional_vertices;
                }

                if (vertex_count + additional_vertices > kMaxMeshVertices ||
                    index_count + 3u > kMaxMeshIndices) {
                    if (!flush()) return false;
                }

                for (std::uint32_t corner = 0; corner < 3; ++corner) {
                    std::uint16_t local_index = 0;
                    if (!add_local(triangle_sources[corner], local_index))
                        return false;
                    indices[index_count++] = local_index;
                }
            }

            if (!flush()) return false;
        }
    }

    return builder.Finalize();
}

} // namespace overlay
} // namespace vcsml_bridge
