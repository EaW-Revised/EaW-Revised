#pragma once

// FindTarget.Reachable_Target for the galactic story scripts (WST-133): the AI's target search (FT-02..15), answered from the
// completed world and the campaign's facts. It reads no AI lane and stages nothing. Between calls it keeps only the routes of
// the world it last read (StoryRouteCache), which that world alone decides.

#include "eawr/campaign/galactic_story_scripts.hpp"

#include <memory>

namespace eawr::campaign {

// Where a script's game object is: `planet` is 0 for a live object at no planet (a fleet in transit).
struct StoryObjectPlace {
    bool live{};
    sim::galactic::PlanetId planet{};
};

// The execution routes of one completed world, built once per player on the first call that asks. A script may ask for the
// path between every two planets in one step; the original reads its finder's retained table each time (WGA-465).
class StoryRouteCache;
[[nodiscard]] std::shared_ptr<StoryRouteCache> make_story_route_cache();

// The facts one story scheduler searches with, taken from the campaign's GalacticStoryPlayers.
struct StoryTargetFacts {
    std::shared_ptr<StoryRouteCache> routes; // never null
    GalacticStoryPlayers players;
    std::map<std::string, sim::galactic::TypeId, std::less<>> type_ids;
    std::map<sim::galactic::PlanetId, std::string> planet_types;
};

// A bad argument warns with the debug build's text and answers nothing. `place_of` finds an object of the world, one spawned
// earlier in the same step included.
[[nodiscard]] core::Result<script::authoritative::ValueList> story_reachable_target(const StoryTargetFacts&,
    script::authoritative::BindingContext&, const script::authoritative::ValueList& arguments,
    const std::shared_ptr<const sim::galactic::GalacticSnapshot>&,
    const std::function<core::Result<StoryObjectPlace>(std::uint64_t object)>& place_of);

// The single-precision length between two galactic positions, and the origin.
[[nodiscard]] sim::math::Vec3 story_origin();
[[nodiscard]] script::numeric::LuaNumber story_distance(const sim::math::Vec3&, const sim::math::Vec3&);
[[nodiscard]] core::Result<script::authoritative::ValueList> story_find_path(const StoryTargetFacts&,
    script::authoritative::BindingContext&, const script::authoritative::ValueList&,
    const std::shared_ptr<const sim::galactic::GalacticSnapshot>&);

} // namespace eawr::campaign
