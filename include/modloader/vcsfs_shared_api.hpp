#pragma once

#include <cstdint>

#define VCSML_VCSFS_RESOLVE_GAME_PATH_SHARED_DATA "vcsml.vcsfs.resolve_game_path"

typedef uint32_t (__cdecl *VCSML_VcsfsResolveGamePathFn)(
    const char* relative_path, char* output_path, uint32_t output_capacity);
