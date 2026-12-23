#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include <modloader/vcs_bridge/overlay_draw_list.hpp>

namespace vcsml_bridge {
namespace overlay {

// Reusable, bounded builder for the portable v2 mesh transport. UI adapters
// can translate their own draw commands into triangle meshes without copying
// native renderer structures or COM pointers into the bridge payload.
class DrawListBuilder {
public:
    DrawListBuilder() { Reset(); }

    void Reset() {
        bytes_.clear();
        command_count_ = 0;
        finalized_ = false;
        DrawListHeader header{};
        header.magic = kDrawListMagic;
        header.version = kDrawListVersion;
        header.total_size = static_cast<std::uint32_t>(sizeof(header));
        try {
            bytes_.reserve(kMaxDrawListBytes);
            bytes_.resize(sizeof(header));
        } catch (...) {
            bytes_.clear();
            return;
        }
        std::memcpy(bytes_.data(), &header, sizeof(header));
    }

    bool AddMesh(float clip_left, float clip_top,
                 float clip_right, float clip_bottom,
                 const DrawTextureHandle& texture,
                 const DrawVertex* vertices, std::uint32_t vertex_count,
                 const std::uint16_t* indices, std::uint32_t index_count) {
        if (bytes_.size() < sizeof(DrawListHeader) ||
            command_count_ >= kMaxDrawCommands ||
            !vertices || !indices ||
            vertex_count < 3u || vertex_count > kMaxMeshVertices ||
            index_count < 3u || index_count > kMaxMeshIndices ||
            (index_count % 3u) != 0 ||
            !IsFiniteBounded(clip_left, -16384.0f, 16384.0f) ||
            !IsFiniteBounded(clip_top, -16384.0f, 16384.0f) ||
            !IsFiniteBounded(clip_right, -16384.0f, 16384.0f) ||
            !IsFiniteBounded(clip_bottom, -16384.0f, 16384.0f) ||
            clip_right <= clip_left || clip_bottom <= clip_top ||
            texture.reserved != 0 ||
            ((texture.token == 0) != (texture.generation == 0)))
            return false;

        for (std::uint32_t i = 0; i < vertex_count; ++i) {
            if (!IsFiniteBounded(vertices[i].x, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(vertices[i].y, -16384.0f, 16384.0f) ||
                !IsFiniteBounded(vertices[i].u, -16.0f, 16.0f) ||
                !IsFiniteBounded(vertices[i].v, -16.0f, 16.0f))
                return false;
        }
        for (std::uint32_t i = 0; i < index_count; ++i) {
            if (indices[i] >= vertex_count) return false;
        }

        const std::uint64_t payload_size =
            static_cast<std::uint64_t>(sizeof(DrawMeshPayload)) +
            static_cast<std::uint64_t>(vertex_count) * sizeof(DrawVertex) +
            static_cast<std::uint64_t>(index_count) * sizeof(std::uint16_t);
        const std::uint64_t command_size =
            sizeof(DrawCommandHeader) + payload_size;
        if (payload_size > (std::numeric_limits<std::uint32_t>::max)() ||
            command_size > kMaxDrawListBytes - bytes_.size())
            return false;

        const std::size_t old_size = bytes_.size();
        const std::size_t new_size = old_size +
            static_cast<std::size_t>(command_size);
        try {
            bytes_.resize(new_size);
        } catch (...) {
            return false;
        }

        DrawCommandHeader command{};
        command.type = DrawMesh;
        command.payload_size = static_cast<std::uint32_t>(payload_size);
        DrawMeshPayload mesh{};
        mesh.clip_left = clip_left;
        mesh.clip_top = clip_top;
        mesh.clip_right = clip_right;
        mesh.clip_bottom = clip_bottom;
        mesh.texture = texture;
        mesh.vertex_count = vertex_count;
        mesh.index_count = index_count;

        std::uint8_t* destination = bytes_.data() + old_size;
        std::memcpy(destination, &command, sizeof(command));
        destination += sizeof(command);
        std::memcpy(destination, &mesh, sizeof(mesh));
        destination += sizeof(mesh);
        const std::size_t vertex_bytes =
            static_cast<std::size_t>(vertex_count) * sizeof(DrawVertex);
        std::memcpy(destination, vertices, vertex_bytes);
        destination += vertex_bytes;
        std::memcpy(destination, indices,
            static_cast<std::size_t>(index_count) * sizeof(std::uint16_t));

        ++command_count_;
        finalized_ = false;
        return true;
    }

    bool Finalize() {
        if (bytes_.size() < sizeof(DrawListHeader) ||
            bytes_.size() > kMaxDrawListBytes)
            return false;
        DrawListHeader header{};
        header.magic = kDrawListMagic;
        header.version = kDrawListVersion;
        header.command_count = command_count_;
        header.total_size = static_cast<std::uint32_t>(bytes_.size());
        std::memcpy(bytes_.data(), &header, sizeof(header));
        finalized_ = ValidateDrawList(bytes_.data(), header.total_size) != 0;
        return finalized_;
    }

    const void* Data() const {
        return finalized_ ? bytes_.data() : nullptr;
    }

    std::uint32_t Size() const {
        return finalized_ ? static_cast<std::uint32_t>(bytes_.size()) : 0u;
    }

    std::uint16_t CommandCount() const { return command_count_; }

private:
    std::vector<std::uint8_t> bytes_;
    std::uint16_t command_count_ = 0;
    bool finalized_ = false;
};

} // namespace overlay
} // namespace vcsml_bridge
