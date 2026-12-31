#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>

namespace eawr::presentation::godot_backend {

// MAT-23, GM-03. For a synchronous launch, let the two stream workers start on
// the first two hull surfaces while the rest of the slot is being composed.
// Never walk the whole model looking for work, or predict a conditional piece.
template <class Unit, class Piece, class Request>
void prefetch_arrival_hull(const Unit& slot, std::span<const Piece> hull, Request request) {
    if (!slot.launch_slot || slot.death_clone || slot.projectile_slot || slot.placement_preview || slot.construction) return;
    for (const auto& piece : hull.first(std::min<std::size_t>(2, hull.size()))) {
        if (!piece.upload || piece.gate || piece.cloak_hidden || piece.cloak_shown || piece.alternate || piece.blast_charged) continue;
        request(piece.upload->renderer_asset);
    }
}

// Whether the initial compose of a live session decodes its textures ahead on reader threads (scene::TexturePrefetch, which
// also builds the mip chains of #5989), and with how many readers. Presentation only: it changes when a texture is decoded,
// never what the simulation sees. With the read-ahead on, a texture it fails to decode or has not started is decoded and
// chained by the loader instead, the same result built on the compose's own thread (a longer load, nothing else); a
// texture comes out plain only when there is no read-ahead (the off override, an arrival).
//
// On for every live session (a skirmish, a replay, the attract demo: the choice has no attract input, so it cannot go off
// for a real battle by being wired for the demo only) on the Separate render thread.
// The user arguments `--eawr-texture-prefetch off|on` and `--eawr-texture-readers <n>` override it (`on` never beats Safe).
struct TexturePrefetchChoice final {
    bool enabled{};
    unsigned readers{}; // nonzero fixes the reader count (A/B, tests); zero lets the disk kind decide
};

[[nodiscard]] inline TexturePrefetchChoice choose_texture_prefetch(const bool separate_render_thread,
                                                                   const std::span<const std::string> user_args) {
    TexturePrefetchChoice choice;
    choice.enabled = separate_render_thread;
    for (std::size_t i = 0; i + 1 < user_args.size(); ++i) {
        const std::string_view name = user_args[i];
        const std::string_view value = user_args[i + 1];
        if (name == "--eawr-texture-prefetch") choice.enabled = separate_render_thread && value != "off";
        if (name == "--eawr-texture-readers") {
            const long parsed = std::strtol(std::string(value).c_str(), nullptr, 10);
            choice.readers = static_cast<unsigned>(std::max(0L, parsed));
        }
    }
    return choice;
}

// Whether the initial compose of a live session reads its ship models and their attached models ahead on reader threads
// (scene::ModelPrefetch) while the ships before them are composed. On the Separate render thread; not for the menu's demo
// battle, which has a plan of its own. `--eawr-ship-models-ahead off|on` overrides it for an A/B run.
[[nodiscard]] inline bool choose_ship_models_ahead(const bool separate_render_thread, const bool attract,
                                                   const std::span<const std::string> user_args) {
    bool enabled = separate_render_thread;
    for (std::size_t i = 0; i + 1 < user_args.size(); ++i) {
        if (user_args[i] == "--eawr-ship-models-ahead") enabled = separate_render_thread && user_args[i + 1] != "off";
    }
    return enabled && !attract;
}

// Whether the initial compose builds a ship type once for every player (SpacePopulation::Options::share_ship_builds). The
// hidden `--eawr-ship-builds shared|per-pose` picks one for a comparison run, which then also prints the compose digest.
struct ShipBuildsChoice final { bool share{true}, digest{}; };
[[nodiscard]] inline ShipBuildsChoice choose_ship_builds(const std::span<const std::string> user_args) {
    ShipBuildsChoice choice;
    for (std::size_t i = 0; i + 1 < user_args.size(); ++i)
        if (user_args[i] == "--eawr-ship-builds") choice = {user_args[i + 1] != "per-pose", true};
    return choice;
}

// The space population runs the read-ahead for a live session only; a static --eawr-populate map keeps its plain textures.
[[nodiscard]] constexpr bool population_uses_texture_prefetch(const bool live_session, const bool enabled) noexcept {
    return live_session && enabled;
}

} // namespace eawr::presentation::godot_backend
