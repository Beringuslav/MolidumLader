#pragma once

#include <cstdint>

namespace modloader {
namespace vcs_x64 {
namespace menu {

// Return address immediately after the common VCS menu action-processing call.
// This is distinct from the same routine's ordinary wheel-navigation call sites.
constexpr std::uintptr_t kMenuActionDispatchReturnRva = 0x00628828u;

inline bool IsMenuActionDispatchCallsite(
    std::uintptr_t module_base, std::uintptr_t return_address) {
    return module_base != 0 &&
        return_address == module_base + kMenuActionDispatchReturnRva;
}

} // namespace menu
} // namespace vcs_x64
} // namespace modloader
