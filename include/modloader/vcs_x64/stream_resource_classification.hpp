#pragma once

#include <cstddef>
#include <string>

namespace modloader {
namespace vcs_x64 {

// Common resource classes follow upstream std.stream; standalone .anim is a
// VCS-specific extension confirmed by GAME.DTZ extraction. This deliberately
// does not enable unverified IPL/DAT/RRR/SCM streaming behaviours for VCS.
enum class StreamResourceType {
    None,
    ImgArchive,
    Model,
    TextureDictionary,
    Collision,
    Animation,
    PedAnimation
};

inline bool StreamAsciiEqualNoCase(const std::string& left, const char* right) {
    if (!right) return false;
    std::size_t i = 0;
    for (; i < left.size() && right[i]; ++i) {
        char a = left[i];
        char b = right[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
        if (a != b) return false;
    }
    return i == left.size() && right[i] == '\0';
}

// Mirrors the common upstream resource lookup and adds the verified VCS .anim type.
// The directory name is intentionally irrelevant: xyz\\car.dff is a loose
// stream resource just like car.dff at the mod root.
inline StreamResourceType ClassifyStreamResourcePath(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::string filename = slash == std::string::npos
        ? path : path.substr(slash + 1);
    const std::size_t dot = filename.find_last_of('.');
    if (dot == std::string::npos || dot + 1 >= filename.size())
        return StreamResourceType::None;

    const std::string extension = filename.substr(dot + 1);
    if (StreamAsciiEqualNoCase(extension, "img"))
        return StreamResourceType::ImgArchive;
    if (StreamAsciiEqualNoCase(extension, "dff"))
        return StreamResourceType::Model;
    if (StreamAsciiEqualNoCase(extension, "txd"))
        return StreamResourceType::TextureDictionary;
    if (StreamAsciiEqualNoCase(extension, "col"))
        return StreamResourceType::Collision;
    // VCS GAME.DTZ extraction confirms standalone .anim resources in addition
    // to the upstream .ifp animation extension.
    if (StreamAsciiEqualNoCase(extension, "anim"))
        return StreamResourceType::Animation;
    if (StreamAsciiEqualNoCase(extension, "ifp")) {
        return StreamAsciiEqualNoCase(filename, "ped.ifp")
            ? StreamResourceType::PedAnimation
            : StreamResourceType::Animation;
    }
    return StreamResourceType::None;
}

} // namespace vcs_x64
} // namespace modloader
