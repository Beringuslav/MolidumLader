#include <cassert>
#include <cstdint>

#include <modloader/vcs_x64/game_lifecycle.hpp>

using modloader::vcs_x64::DeriveVcsGameLifecycleFlags;
using modloader::vcs_x64::VcsGameState;

int main() {
    const auto startup = DeriveVcsGameLifecycleFlags(
        static_cast<std::int32_t>(VcsGameState::Startup), true, false);
    assert(!startup.has_game_started && !startup.has_game_loaded);

    const auto init_frontend = DeriveVcsGameLifecycleFlags(
        static_cast<std::int32_t>(VcsGameState::InitFrontend), true, false);
    assert(!init_frontend.has_game_started && !init_frontend.has_game_loaded);

    const auto frontend = DeriveVcsGameLifecycleFlags(
        static_cast<std::int32_t>(VcsGameState::Frontend), true, false);
    assert(frontend.has_game_started && !frontend.has_game_loaded);

    const auto init_playing = DeriveVcsGameLifecycleFlags(
        static_cast<std::int32_t>(VcsGameState::InitPlayingGame), true, false);
    assert(init_playing.has_game_started && !init_playing.has_game_loaded);

    const auto still_loading = DeriveVcsGameLifecycleFlags(
        static_cast<std::int32_t>(VcsGameState::PlayingGame), true, true);
    assert(still_loading.has_game_started && !still_loading.has_game_loaded);

    const auto no_player = DeriveVcsGameLifecycleFlags(
        static_cast<std::int32_t>(VcsGameState::PlayingGame), false, false);
    assert(no_player.has_game_started && !no_player.has_game_loaded);

    const auto loaded = DeriveVcsGameLifecycleFlags(
        static_cast<std::int32_t>(VcsGameState::PlayingGame), false, true);
    assert(loaded.has_game_started && loaded.has_game_loaded);

    const auto invalid_low = DeriveVcsGameLifecycleFlags(-1, false, true);
    assert(!invalid_low.has_game_started && !invalid_low.has_game_loaded);

    const auto invalid_high = DeriveVcsGameLifecycleFlags(10, false, true);
    assert(!invalid_high.has_game_started && !invalid_high.has_game_loaded);

    return 0;
}
