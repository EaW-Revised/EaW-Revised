#include "galactic_story_target.hpp"

#include "galactic_object_perception.hpp"

#include "../script/foc/ai_engine.hpp"
#include "../script/foc/galactic_ai_execution.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <array>
#include <mutex>
#include <set>

namespace eawr::campaign {

// Script instances may be serviced on several workers, so the table is locked; what it holds depends on the world and the
// player only, never on who asked first.
class StoryRouteCache {
public:
    struct Entry {
        std::optional<script::foc::galactic_ai::ExecutionRouteBuild> build;
        std::string why; // why there are no routes
    };
    template <class Build>
    [[nodiscard]] std::shared_ptr<const Entry> find(const std::shared_ptr<const sim::galactic::GalacticSnapshot>& world,
        sim::galactic::PlayerId player, const Build& build) {
        const std::lock_guard lock(mutex_);
        if (world_.lock() != world) { entries_.clear(); world_ = world; }
        auto& entry = entries_[player];
        if (!entry) {
            auto made = std::make_shared<Entry>();
            made->build = build(made->why);
            entry = std::move(made);
        }
        return entry;
    }

private:
    std::mutex mutex_;
    std::weak_ptr<const sim::galactic::GalacticSnapshot> world_; // weak: a world that is gone never compares equal to a new one
    std::map<sim::galactic::PlayerId, std::shared_ptr<const Entry>> entries_;
};
std::shared_ptr<StoryRouteCache> make_story_route_cache() { return std::make_shared<StoryRouteCache>(); }

namespace {

namespace auth = script::authoritative;
namespace ai = script::foc::ai;
namespace ga = script::foc::galactic_ai;
namespace gc = sim::galactic;
using Values = core::Result<auth::ValueList>;
using ai::Real;

enum class Reach { strict, prefix, low, medium, high, open };

// FT-07/08/13: every reach name is searched with the galactic manager, the current one of a galactic story script.
std::optional<Reach> reach_of(std::string_view text) {
    static const std::map<std::string, Reach, std::less<>> names{
        {"FRIENDLY_ONLY", Reach::strict}, {"ENEMY_DESTINATION", Reach::strict}, {"ENEMY_UNDEFENDED", Reach::strict},
        {"NO_THREAT", Reach::strict}, {"SINGLE_HOP_DISCONNECTED", Reach::prefix}, {"LOW_THREAT", Reach::low},
        {"MEDIUM_THREAT", Reach::medium}, {"HIGH_THREAT", Reach::high}, {"FRIENDLY_IGNORE_THREAT", Reach::open},
        {"ANY", Reach::open}, {"ANY_THREAT", Reach::open}};
    const auto found = names.find(ai::upper_case(ai::trimmed(text)));
    return found == names.end() ? std::nullopt : std::optional{found->second};
}

// The galactic goal applications plus those of the battle maps, which no planet matches.
bool application_known(const std::string& name) {
    static const std::set<std::string, std::less<>> names{"ENEMY", "FRIENDLY", "NEUTRAL", "GLOBAL", "TACTICAL_LOCATION",
        "ENEMY_UNIT", "FRIENDLY_UNIT", "ENEMY_STRUCTURE", "FRIENDLY_STRUCTURE", "ENEMY_BUILD_PAD", "FRIENDLY_BUILD_PAD",
        "ENEMY_REINFORCEMENT_POINT", "FRIENDLY_REINFORCEMENT_POINT"};
    return names.contains(name);
}

class Search {
public:
    Search(const StoryTargetFacts& facts, gc::PlayerId player, const std::shared_ptr<const gc::GalacticSnapshot>& snapshot)
        : facts_(facts), player_(player), snapshot_(snapshot) {}

    // WGA-127/256: what the AI may use: never a restricted planet; in single player only one the human has revealed, or one
    // that reveals itself.
    [[nodiscard]] std::optional<bool> usable(gc::PlanetId planet) const {
        if (snapshot_->victory() && snapshot_->victory()->context.multiplayer) return true;
        const auto* access = snapshot_->planet_access();
        const auto& observer = snapshot_->observer();
        if (!access || !observer) return std::nullopt;
        const auto row = std::find_if(access->planets.begin(), access->planets.end(), [&](const auto& at) { return at.planet == planet; });
        const auto seen = std::find_if(observer->planets.begin(), observer->planets.end(), [&](const auto& at) { return at.planet == planet; });
        if (row == access->planets.end() || seen == observer->planets.end()) return std::nullopt;
        if (row->restricted) return false;
        if (seen->automatic_reveal) return true;
        if (row->local_revealed) return *row->local_revealed;
        const auto record = std::find_if(observer->records.begin(), observer->records.end(),
            [&](const auto& at) { return at.player == observer->solo_reference_human && at.planet == planet; });
        return record == observer->records.end() ? std::nullopt : std::optional{record->discovered};
    }
    [[nodiscard]] bool allied(gc::PlayerId other) const {
        if (other == player_) return true;
        if (const auto& control = snapshot_->control())
            for (const auto& row : control->relations) if (row.player == player_ && row.other == other) return row.allied;
        return false;
    }
    [[nodiscard]] bool applies(const std::set<std::string>& flags, gc::PlayerId owner) const {
        const auto& players = facts_.players.players;
        const auto row = std::find_if(players.begin(), players.end(), [&](const auto& at) { return at.id == owner; });
        if (owner == player_) return flags.contains("FRIENDLY");
        if (row == players.end() || row->neutral) return flags.contains("NEUTRAL");
        return !allied(owner) && flags.contains("ENEMY");
    }
    // WGA-126..140: the AI's execution routes, built from the completed world instead of read from its periodic table.
    [[nodiscard]] std::shared_ptr<const StoryRouteCache::Entry> routes() const {
        return facts_.routes->find(snapshot_, player_, [this](std::string& why) { return build_routes(why); });
    }
    // FT-08/15: the route's threat is at most the policy's tolerance; no route reads as threat 6553500.
    [[nodiscard]] bool reachable(Reach reach, const std::vector<ai::GalacticExecutionRoute>& rows, gc::PlanetId source, gc::PlanetId candidate) const {
        if (source == candidate) return true;
        Real tolerance = ai::to_single(ai::real(1) / ai::real(10000));
        const auto& limits = facts_.players.threat_tolerances;
        if (reach == Reach::low) tolerance = ai::to_single(limits[0]);
        if (reach == Reach::medium) tolerance = ai::to_single(limits[1]);
        if (reach == Reach::high) tolerance = ai::to_single(limits[2]);
        const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& at) { return at.source == source && at.candidate == candidate; });
        const Real threat = row == rows.end() || row->empty ? ai::real(6553500)
            : ai::to_single(reach == Reach::prefix ? row->prefix_threat : row->threat);
        return threat <= tolerance;
    }

private:
    [[nodiscard]] std::optional<ga::ExecutionRouteBuild> build_routes(std::string& why) const {
        const auto& players = facts_.players;
        const auto& production = snapshot_->production();
        if (!production || !players.maximum_fleet_distance || !players.script_world) { why = "the route facts are not available"; return {}; }
        const auto power = ai::parse_equation("STORY_ROUTE_THREAT", "Variable_Target.EnemyForce.SpaceTotalUnnormalized", {});
        if (!power || power.value().lookups.size() != 1) { why = "the route threat equation does not parse"; return {}; }
        ga::ExecutionRouteInput input; input.player = player_; input.maximum_distance = *players.maximum_fleet_distance;
        input.trade_routes.assign(snapshot_->routes().begin(), snapshot_->routes().end());
        for (const auto& planet : snapshot_->planets()) {
            const auto use = usable(planet.id);
            const auto force = players.script_world->lookup(snapshot_, player_, planet.id, power.value().lookups.front(), {}, why);
            const auto station = std::find_if(production->planets.begin(), production->planets.end(), [&](const auto& row) { return row.planet == planet.id; });
            if (!use || !force || station == production->planets.end()) {
                if (why.empty()) why = "the route facts of a planet are not available";
                return {};
            }
            Real starbase{};
            if (station->starbase_type && !allied(planet.owner)) {
                const auto rating = players.type_combat_ratings.find(station->starbase_type);
                if (rating == players.type_combat_ratings.end()) { why = "a starbase has no combat power"; return {}; }
                starbase = rating->second;
            }
            const auto z = players.route_z_adjust.find(planet.id);
            input.planets.push_back({planet.id, planet.position, z == players.route_z_adjust.end() ? Real{} : z->second, *force, starbase, *use});
        }
        const sim::InlineExecutor executor; // a script call can already be inside a worker phase
        auto built = ga::build_execution_routes(input, executor);
        if (!built) { why = built.error().message; return {}; }
        return std::move(built.value());
    }
    const StoryTargetFacts& facts_;
    gc::PlayerId player_;
    const std::shared_ptr<const gc::GalacticSnapshot>& snapshot_;
};

Real square_distance(const sim::math::Vec3& a, const sim::math::Vec3& b) {
    const auto axis = [](auto left, auto right) {
        const Real d = ai::to_single(script::numeric::from_fixed(left) - script::numeric::from_fixed(right));
        return ai::to_single(d * d);
    };
    return ai::to_single(ai::to_single(axis(a.x, b.x) + axis(a.y, b.y)) + axis(a.z, b.z));
}
} // namespace

sim::math::Vec3 story_origin() { return {}; }

script::numeric::LuaNumber story_distance(const sim::math::Vec3& a, const sim::math::Vec3& b) {
    return ai::to_single(ai::square_root(square_distance(a, b)));
}

// GA-02 / WGA-465: the AI player's execution route between two planets, each hop a planet, built from the completed world
// like FindTarget's routes. The original reports a bad call and answers nothing; the script goes on.
core::Result<auth::ValueList> story_find_path(const StoryTargetFacts& facts, auth::BindingContext& context,
    const auth::ValueList& arguments, const std::shared_ptr<const gc::GalacticSnapshot>& snapshot) {
    const auto refuse = [&context](std::string text) {
        context.report(auth::codes::script_warning, "Find_Path -- " + std::move(text));
        return Values::success({});
    };
    if (arguments.size() != 3) return refuse("invalid number of parameters.  Expected 3, got " + std::to_string(arguments.size()) + ".");
    const auto& players = facts.players;
    const auto* owner = std::get_if<auth::Handle>(&arguments[0].data);
    const auto known = std::find_if(players.players.begin(), players.players.end(), [&](const auto& row) {
        return owner && owner->kind == script::foc::handle_player && row.id == owner->id; });
    if (known == players.players.end()) return refuse("invalid parameter type for parameter 1.  Expected player.");
    if (!snapshot) return refuse("the galaxy is not available");
    std::array<gc::PlanetId, 2> ends{};
    for (std::size_t i = 0; i < 2; ++i) {
        const auto* at = std::get_if<auth::Handle>(&arguments[i + 1].data);
        const auto planets = snapshot->planets();
        if (!at || (at->kind != script::foc::handle_game_object && at->kind != handle_story_ai_target)
            || std::none_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == at->id; }))
            return refuse("invalid parameter for parameter " + std::to_string(i + 2) + ".  This needs to be a valid planet (or wrapper round one)");
        ends[i] = at->id;
    }
    if (!known->ai && !known->ai_player) return refuse("can't do this from the point of view of non-ai players");
    const Search search(facts, known->id, snapshot);
    const auto found = search.routes();
    // A call reads one row of the table. The table itself is built at most once per player and completed world, however often
    // scripts ask, so it is the engine's work and not the script's.
    context.charge_host_work(snapshot->planets().size() * auth::host_record_visit_units);
    if (!found->build) {
        context.report(auth::codes::unsupported_api, "Find_Path returned nil: " + found->why);
        return Values::success({});
    }
    ga::ExecutionRoutes routes; routes.available = true; routes.paths = found->build->paths;
    auto path = ga::cached_execution_path(routes, known->id, ends[0], ends[1]);
    if (!path) return Values::failure(path.error());
    auth::ValueList hops;
    for (const auto planet : path.value().planets)
        hops.push_back(auth::Value{auth::Handle{script::foc::handle_game_object, planet}});
    return Values::success({auth::Value{std::move(hops)}});
}

core::Result<auth::ValueList> story_reachable_target(const StoryTargetFacts& facts, auth::BindingContext& context,
    const auth::ValueList& arguments, const std::shared_ptr<const gc::GalacticSnapshot>& snapshot,
    const std::function<core::Result<StoryObjectPlace>(std::uint64_t)>& place_of) {
    const auto refuse = [&context](std::string text) {
        context.report(auth::codes::script_warning, "FindTarget -- " + std::move(text));
        return Values::success({});
    };
    const auto& players = facts.players;
    if (!players.perception || !snapshot) {
        core::Diagnostic error;
        error.code = std::string(auth::codes::missing_api);
        error.message = "FindTarget is not available to story scripts: no perception equations are mounted";
        return Values::failure(std::move(error));
    }
    if (arguments.size() < 4 || arguments.size() > 7)
        return refuse("Invalid number of parameters: expected between 4 and 7, got " + std::to_string(arguments.size()) + ".");
    const auto* owner = std::get_if<auth::Handle>(&arguments[0].data);
    const auto known = std::find_if(players.players.begin(), players.players.end(), [&](const auto& row) {
        return owner && owner->kind == script::foc::handle_player && row.id == owner->id; });
    // The original asks for the player's AI player, which the campaign's AI_Player_Control also gives the human.
    if (known == players.players.end() || (!known->ai && !known->ai_player)) return refuse("Parameter 1 is not a valid AI player.");
    const auto player = known->id;
    const auto* function = std::get_if<std::string>(&arguments[1].data);
    if (!function) return refuse("Parameter 2 is not a valid string");
    if (!players.perception->has_equation(*function)) return refuse("unrecognized perception function " + *function + ".");
    const auto* flag_text = std::get_if<std::string>(&arguments[2].data);
    if (!flag_text) return refuse("Parameter 3 is not a valid string.");
    std::set<std::string> flags;
    for (const auto& name : ai::split_names(*flag_text, "|")) flags.insert(ai::upper_case(name));
    if (flags.empty() || !std::all_of(flags.begin(), flags.end(), application_known))
        return refuse("unrecognized goal application " + *flag_text + ".");
    if (flags.contains("GLOBAL")) return refuse("can't find a target for a global goal!");
    const auto* reach_text = std::get_if<std::string>(&arguments[3].data);
    if (!reach_text) return refuse("Parameter 4 is not a valid string.");
    const auto reach = reach_of(*reach_text);
    if (!reach) return refuse("unrecognized goal reachability " + *reach_text + ".");
    Real ratio{};
    if (arguments.size() > 4) {
        const auto* probability = std::get_if<script::numeric::LuaNumber>(&arguments[4].data);
        if (!probability) return refuse("fifth parameter is not a valid number.");
        if (!(Real{} < *probability && *probability <= ai::real(1)))
            return refuse("Probability of selecting best target is not in (0,1].");
        ratio = ai::to_single(ai::to_single(ai::real(1) / ai::to_single(*probability)) - ai::real(1));
    }
    const auto planets = snapshot->planets();
    const auto planet_row = [&](std::uint64_t id) { return std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == id; }); };
    // FT-05: an AI target, or an object standing for its planet; a live object at no planet leaves the search without a source.
    gc::PlanetId source{};
    if (arguments.size() > 5) {
        const auto* given = std::get_if<auth::Handle>(&arguments[5].data);
        bool live{};
        if (given && given->kind == handle_story_ai_target) {
            live = planet_row(given->id) != planets.end();
            source = given->id;
        } else if (given && given->kind == script::foc::handle_game_object) {
            auto place = place_of(given->id);
            if (!place) return Values::failure(place.error());
            live = place.value().live;
            source = place.value().planet;
        }
        if (!live) return refuse("Parameter 6 is not a valid AI target or game object.");
    }
    Real radius{};
    if (arguments.size() > 6) {
        const auto* distance = std::get_if<script::numeric::LuaNumber>(&arguments[6].data);
        if (!distance) return refuse("Seventh parameter is not a valid number.");
        const Real single = ai::to_single(*distance);
        radius = ai::to_single(single * single);
    }
    const auto origin = planet_row(source);
    if (radius != Real{} && origin == planets.end()) return refuse("a distance needs a source that is at a planet.");

    const Search search(facts, player, snapshot);
    std::vector<gc::PlanetId> candidates;
    for (const auto& planet : planets) {
        const auto use = search.usable(planet.id);
        if (!use) {
            context.report(auth::codes::unsupported_api, "FindTarget returned nil: the galaxy's AI access facts are not available");
            return Values::success({});
        }
        if (*use && search.applies(flags, planet.owner)) candidates.push_back(planet.id);
    }
    context.charge_host_work(planets.size() * auth::host_record_visit_units);
    if (source && *reach != Reach::open && !candidates.empty()) {
        const auto found = search.routes();
        context.charge_host_work(planets.size() * planets.size() * auth::host_record_visit_units);
        if (!found->build) {
            context.report(auth::codes::unsupported_api, "FindTarget returned nil: " + found->why);
            return Values::success({});
        }
        std::erase_if(candidates, [&](auto candidate) { return !search.reachable(*reach, found->build->rows, source, candidate); });
    }
    std::optional<GalacticScriptView> general;
    if (players.script_world) general.emplace(GalacticScriptView{*players.script_world, snapshot, nullptr});
    std::vector<gc::PlanetId> scored;
    std::vector<Real> scores;
    std::size_t unavailable{};
    std::string first_reason;
    std::uint64_t visited{};
    for (const auto candidate : candidates) {
        std::string why;
        const auto score = players.perception->evaluate(*function, player, candidate, *snapshot, players.seed, why, visited,
            &players.planet_base_income, &facts.type_ids, players.logical_fps, &facts.planet_types, general ? &*general : nullptr);
        if (!score) { if (unavailable++ == 0) first_reason = why; continue; }
        if (radius != Real{} && radius < square_distance(origin->position, planet_row(candidate)->position)) continue;
        scored.push_back(candidate);
        scores.push_back(*score);
    }
    context.charge_host_work(visited * auth::host_record_visit_units);
    if (unavailable)
        context.report(auth::codes::unsupported_api, "FindTarget(" + *function + ") skipped " + std::to_string(unavailable)
            + " candidates: " + first_reason);
    // RGC-198: the game stream's float draw, one 15-bit step divided by 32767.
    const auto chosen = ai::choose_target(scores, ratio, [&context] {
        return ai::to_single(ai::real(static_cast<std::int64_t>(context.random().next_word() >> 49U)) / ai::real(32767));
    });
    if (!chosen) return Values::success({});
    return Values::success({auth::Value{auth::Handle{handle_story_ai_target, scored[*chosen]}}});
}

} // namespace eawr::campaign
