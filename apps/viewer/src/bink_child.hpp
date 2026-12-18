#pragma once
#include "ui/bink_movie.hpp"
#include <filesystem>
namespace eawr::presentation::godot_backend {
[[nodiscard]] std::unique_ptr<BinkDecoder> open_bink_child(const std::filesystem::path& helper,
    const std::filesystem::path& game_root, std::vector<std::byte> source,
    std::shared_ptr<std::atomic_bool> cancelled);
// G12: the decoder of every movie the viewer plays itself (HMV-03: the movie decoder library, else the player's own Bink DLL in
// the bounded helper process; empty when neither is there), and the HUD's failure note (EAWR-LOAD-1237).
[[nodiscard]] BinkSourceFactory hud_bink_factory(const std::filesystem::path& game_root);
void hud_bink_note(std::string file, std::string layer, std::string movie);
}
