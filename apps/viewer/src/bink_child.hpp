#pragma once
#include "ui/bink_movie.hpp"
#include <filesystem>
#include <string>
namespace eawr::presentation::godot_backend {
// Starts `program` as the film player's own process (docs/behaviour/shader-helper.md, SHP-15). `role_build`: not empty when it is
// EAWR.exe, of the build with this label.
[[nodiscard]] std::unique_ptr<BinkDecoder> open_bink_child(const std::filesystem::path& program, const std::string& role_build,
    const std::filesystem::path& game_root, std::vector<std::byte> source,
    std::shared_ptr<std::atomic_bool> cancelled);
// Why the last open_bink_child() of the calling thread gave no film, in a few words for the log; empty when it gave one or there is
// no reason to tell. Taking it clears it.
[[nodiscard]] std::string take_bink_child_problem();
// G12: the decoder of every movie the viewer plays itself (HMV-03: the movie decoder library, else the player's own Bink DLL in
// the bounded helper process; empty when neither is there), and the HUD's failure note (EAWR-LOAD-1237).
[[nodiscard]] BinkSourceFactory hud_bink_factory(const std::filesystem::path& game_root);
void hud_bink_note(std::string file, std::string layer, std::string movie);
}
