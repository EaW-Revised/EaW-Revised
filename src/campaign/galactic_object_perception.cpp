#include "galactic_object_perception.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/vfs/vfs.hpp"

#include "../script/foc/galactic_ai.hpp"
#include "../script/foc/galactic_ai_world.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>

namespace eawr::campaign {
namespace {
namespace ai = script::foc::ai;
namespace gc = sim::galactic;

std::string join(const std::vector<std::string>& tokens) {
    std::string text;
    for (const auto& token : tokens) text += (text.empty() ? "" : ".") + token;
    return text;
}

// The lookups an object script's equations may ask (GOL-17), read from the completed world with no fog of war: an
// object script runs for the owner of the object it is attached to.
struct WorldResolver final : ai::LookupResolver {
    const ai::EquationSet& equations;
    const gc::GalacticSnapshot& snapshot;
    gc::PlayerId player;
    std::optional<gc::PlanetId> target;
    std::uint64_t seed;
    std::string& why;
    std::uint64_t& visited;
    const std::map<gc::PlanetId, ai::Real>* base_income;
    const std::map<std::string, gc::TypeId, std::less<>>* type_ids;
    std::uint32_t logical_fps;
    const std::map<gc::PlanetId, std::string>* planet_types;
    const GalacticScriptView* script;
    unsigned depth;
    WorldResolver(const ai::EquationSet& set, const gc::GalacticSnapshot& world, gc::PlayerId who, std::optional<gc::PlanetId> at,
        std::uint64_t world_seed, std::string& reason, std::uint64_t& work, const std::map<gc::PlanetId, ai::Real>* incomes,
        const std::map<std::string, gc::TypeId, std::less<>>* types, std::uint32_t fps,
        const std::map<gc::PlanetId, std::string>* names, const GalacticScriptView* general, unsigned nesting = 0)
        : equations(set), snapshot(world), player(who), target(at), seed(world_seed), why(reason), visited(work),
          base_income(incomes), type_ids(types), logical_fps(fps), planet_types(names), script(general), depth(nesting) {}

    // WGA-288: Variable_Self.HasUnit counts the player's original owned object identities throughout the galaxy; a positive
    // complete-only parameter excludes production, otherwise matching queued production adds to the count. The requested count
    // defaults to 1 and truncates to an integer; a nonpositive request is met. A type name nothing carries matches nothing.
    std::optional<ai::Real> has_unit(const std::vector<ai::Binding>& bindings) {
        std::vector<gc::TypeId> wanted;
        std::optional<ai::Real> count, complete;
        for (const auto& binding : bindings) {
            if (binding.parameter == "PARAMETER_TYPE") {
                const auto* text = std::get_if<std::string>(&binding.value);
                if (!text) { why = "lookup VARIABLE_SELF.HASUNIT takes type names"; return {}; }
                const auto found = type_ids ? type_ids->find(*text) : std::map<std::string, gc::TypeId, std::less<>>::const_iterator{};
                wanted.push_back(type_ids && found != type_ids->end() ? found->second : gc::TypeId{});
            } else if (binding.parameter == "PARAMETER_COUNT" || binding.parameter == "PARAMETER_ONLY_CONSIDER_COMPLETE") {
                const auto* number = std::get_if<ai::Real>(&binding.value);
                if (!number) { why = "lookup VARIABLE_SELF.HASUNIT takes numbers for its count and complete-only parameters"; return {}; }
                (binding.parameter == "PARAMETER_COUNT" ? count : complete) = *number;
            }
        }
        if (wanted.empty()) { why = "lookup VARIABLE_SELF.HASUNIT needs a Parameter_Type"; return {}; }
        if (!type_ids) { why = "lookup VARIABLE_SELF.HASUNIT has no type names to resolve"; return {}; }
        const auto requested = count.value_or(ai::real(1));
        const bool finite = (requested.repr & 0x7ff0000000000000ULL) != 0x7ff0000000000000ULL;
        if (!finite || requested < ai::real(std::numeric_limits<std::int32_t>::min()) || ai::real(std::numeric_limits<std::int32_t>::max()) < requested) {
            why = "lookup VARIABLE_SELF.HASUNIT: the requested count is not a 32-bit number";
            return {};
        }
        auto remaining = ai::truncate(requested);
        const auto matches = [&](gc::TypeId type) { return type && std::find(wanted.begin(), wanted.end(), type) != wanted.end(); };
        for (const auto& actor : snapshot.actor_records()) {
            ++visited;
            if (actor.dead || actor.delete_pending || actor.owner != player || !matches(actor.original_type)) continue;
            --remaining;
        }
        const bool only_complete = complete && ai::real(0) < *complete;
        if (const auto& production = snapshot.production()) {
            for (const auto& row : production->planets) {
                ++visited;
                if (row.starbase_type && row.starbase_owner == player && matches(row.starbase_type)) --remaining;
                if (only_complete) continue;
                for (const auto& queue : row.queues)
                    for (const auto& entry : queue)
                        if (entry.builder == player)
                            for (const auto type : wanted) if (type && type == entry.type) --remaining;
            }
        }
        return ai::real(remaining <= 0 ? 1 : 0);
    }

    [[nodiscard]] bool allied(gc::PlayerId other) const {
        if (other == player) return true;
        const auto& control = snapshot.control();
        if (!control) return false;
        for (const auto& relation : control->relations)
            if (relation.player == player && relation.other == other) return relation.allied;
        return false;
    }
    [[nodiscard]] bool in_roster(gc::PlayerId id) const {
        const auto players = snapshot.players();
        return std::any_of(players.begin(), players.end(), [&](const auto& row) { return row.player_id == id; });
    }
    // WGA-185: a fleet that skips combat (stealth) is not a presence; presence is independent of strength and category.
    std::optional<ai::Real> has_space_force(bool friendly) {
        for (const auto& fleet : snapshot.fleets()) {
            ++visited;
            if (fleet.orbit != *target || fleet.members.empty() || !in_roster(fleet.owner)) continue;
            if (friendly != allied(fleet.owner)) continue;
            const auto skip = snapshot.fleet_combat_skip(fleet.id);
            if (!skip) { why = "fleet presence is unavailable: " + skip.error().message; return {}; }
            if (!skip.value()) return ai::real(1);
        }
        return ai::real(0);
    }
    std::optional<ai::Real> resolve(const ai::Lookup& lookup, const std::vector<ai::Binding>& bindings) override {
        const auto& tokens = lookup.tokens;
        if (tokens.size() == 2 && tokens[0].starts_with("FUNCTION_") && tokens[1] == "EVALUATE") {
            const auto* nested = depth >= 64 ? nullptr : equations.find(tokens[0].substr(9));
            if (!nested) { why = "function " + tokens[0] + " is not an equation"; return {}; }
            ai::AiRandom random;
            random.set_seed(static_cast<std::uint32_t>(seed) + (player + 1U) * 0x83U + 0x12345678U + ai::crc32(nested->name));
            WorldResolver inner(equations, snapshot, player, target, seed, why, visited, base_income, type_ids, logical_fps,
                planet_types, script, depth + 1);
            return ai::run(*nested, inner, random);
        }
        if (tokens.size() == 2 && tokens[0] == "VARIABLE_SELF" && tokens[1] == "HASUNIT") return has_unit(bindings);
        if (tokens.size() == 2 && tokens[0] == "GAME" && tokens[1] == "AGE") {
            if (!logical_fps) { why = "game age has no logical frame rate"; return {}; }
            return ai::game_age(snapshot.clock().galactic_frame, logical_fps);
        }
        const bool targeted = !tokens.empty() && tokens.front() == "VARIABLE_TARGET";
        if (targeted && !target) { why = "lookup " + join(tokens) + " needs a target planet"; return {}; }
        if (targeted && tokens.size() == 3 && tokens[1] == "TYPE" && tokens[2] == "ISTYPE") {
            const auto found = planet_types ? planet_types->find(*target) : std::map<gc::PlanetId, std::string>::const_iterator{};
            if (!planet_types || found == planet_types->end()) { why = "target planet type is unavailable"; return {}; }
            const auto match = ai::type_is_one_of(found->second, bindings);
            if (!match) { why = "Type.IsType needs a type parameter"; return {}; }
            return ai::real(*match ? 1 : 0);
        }
        if (targeted && tokens.size() == 3 && (tokens[1] == "FRIENDLYFORCE" || tokens[1] == "ENEMYFORCE") && tokens[2] == "HASSPACEFORCE") {
            if (!bindings.empty()) { why = "lookup " + join(tokens) + " takes no parameters here"; return {}; }
            return has_space_force(tokens[1] == "FRIENDLYFORCE");
        }
        if (targeted && tokens.size() == 2
            && (tokens[1] == "STARBASELEVELUNNORMALIZED" || tokens[1] == "MAXSTARBASELEVELUNNORMALIZED")) {
            const auto& production = snapshot.production();
            if (!production) { why = "lookup " + join(tokens) + " has no production data"; return {}; }
            for (const auto& row : production->planets)
                if (row.planet == *target) return ai::real(tokens[1] == "STARBASELEVELUNNORMALIZED"
                    ? row.space_level : row.maximum_space_level);
            why = "lookup " + join(tokens) + " has no production row for the target planet";
            return {};
        }
        // GA-13: the planet's surface access (the value the AI's IsSurfaceAccessible reads) and its normalized authored
        // base income (the AI's BaseIncome), for the story scripts' scripted starting forces.
        if (targeted && tokens.size() == 2 && tokens[1] == "ISSURFACEACCESSIBLE") {
            if (!bindings.empty()) { why = "lookup " + join(tokens) + " takes no parameters here"; return {}; }
            const auto& production = snapshot.production();
            if (!production) { why = "lookup " + join(tokens) + " has no production data"; return {}; }
            for (const auto& row : production->planets)
                if (row.planet == *target) return ai::real(row.surface_accessible ? 1 : 0);
            why = "lookup " + join(tokens) + " has no production row for the target planet";
            return {};
        }
        // A caller with no income table (object scripts) leaves BaseIncome to the general read below.
        if (targeted && tokens.size() == 2 && tokens[1] == "BASEINCOME" && (base_income || !script)) {
            if (!bindings.empty()) { why = "lookup " + join(tokens) + " takes no parameters here"; return {}; }
            const auto found = base_income ? base_income->find(*target) : std::map<gc::PlanetId, ai::Real>::const_iterator{};
            if (!base_income || found == base_income->end()) {
                why = "lookup " + join(tokens) + " has no authored income for the target planet";
                return {};
            }
            return found->second;
        }
        // Every other lookup is the AI's own (GOL-17). It reads the whole completed world, counted as one visit per planet.
        if (script) {
            std::string refused;
            visited += snapshot.planets().size();
            if (auto value = script->world.lookup(script->snapshot, player, target, lookup, bindings, refused)) return value;
            if (!refused.empty()) { why = "lookup " + join(tokens) + ": " + refused; return {}; }
        }
        why = "lookup " + join(tokens) + " is not available to scripts";
        return {};
    }
};
} // namespace

GalacticScriptWorld::GalacticScriptWorld(const ai::GalacticPerceptionSetup& setup) {
    auto general = setup;
    general.uses_fog = false;                    // GOL-17: scripts see the completed world
    general.path_coefficients_requested = false; // published by the AI's own execution service, never by a script read
    world_ = std::make_unique<ai::GalacticWorld>(std::move(general));
    world_->prepare_lookups_only();
}

GalacticScriptWorld::~GalacticScriptWorld() = default;

std::optional<ai::Real> GalacticScriptWorld::lookup(const std::shared_ptr<const gc::GalacticSnapshot>& snapshot,
    gc::PlayerId player, std::optional<gc::PlanetId> target, const ai::Lookup& wanted, const std::vector<ai::Binding>& bindings,
    std::string& why) const {
    if (!snapshot) return {};
    const std::lock_guard lock(mutex_);
    if (snapshot != bound_) {
        sim::EntityId next{1};
        for (const auto& actor : snapshot->actor_records()) next = std::max(next, actor.id + 1);
        for (const auto& fleet : snapshot->fleets()) next = std::max(next, fleet.id + 1);
        const sim::InlineExecutor executor; // a script call can already be inside a worker phase
        if (auto done = world_->bind(snapshot, {}, executor, snapshot->completed_tick(), next); !done) {
            bound_.reset();
            why = done.error().message;
            return {};
        }
        bound_ = snapshot;
    }
    return world_->script_lookup(player, target, wanted, bindings);
}

core::Result<std::shared_ptr<const GalacticObjectPerception>> GalacticObjectPerception::load(const vfs::Vfs& files) {
    using Result = core::Result<std::shared_ptr<const GalacticObjectPerception>>;
    auto out = std::make_shared<GalacticObjectPerception>();
    std::map<std::string, std::string, std::less<>> xml;
    const auto read = [&](const std::string& path) -> std::optional<std::string> {
        auto bytes = files.open(path);
        if (!bytes) return std::nullopt;
        std::string text(bytes.value().size(), '\0');
        if (!text.empty()) std::memcpy(text.data(), bytes.value().data(), bytes.value().size());
        return text;
    };
    for (const auto* path : {"data/xml/enum/gameobjectcategorytype.xml", "data/xml/enum/gameobjectpropertiestype.xml",
                             "data/xml/enum/aigoalcategorytype.xml"})
        if (auto text = read(path)) xml.emplace(path, std::move(*text));
    std::string identity = "eawr-object-perception-v1";
    const auto assets = files.enumerate("data/xml/ai/perceptualequations", ".xml");
    if (!assets) return Result::failure(assets.error());
    for (const auto& asset : assets.value())
        if (auto text = read(asset.canonical_path)) {
            identity += std::to_string(asset.canonical_path.size()) + ":" + asset.canonical_path + std::to_string(text->size()) + ":" + *text;
            xml.emplace(asset.canonical_path, std::move(*text));
        }
    auto equations = script::foc::galactic_ai::load_perception_equations(xml, out->notes_);
    if (!equations) return Result::failure(equations.error());
    out->equations_ = std::move(equations).value();
    out->digest_ = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(identity.data()), identity.size()));
    return Result::success(std::move(out));
}

std::optional<ai::Real> GalacticObjectPerception::evaluate(std::string_view name, gc::PlayerId player,
    std::optional<gc::PlanetId> target, const gc::GalacticSnapshot& snapshot, std::uint64_t seed, std::string& why,
    std::uint64_t& visited, const std::map<gc::PlanetId, ai::Real>* base_income,
    const std::map<std::string, gc::TypeId, std::less<>>* type_ids, std::uint32_t logical_fps,
    const std::map<gc::PlanetId, std::string>* planet_types, const GalacticScriptView* script) const {
    const auto* equation = equations_.find(name);
    if (!equation) { why = "no perception equation is named " + std::string(name); return {}; }
    if (target) {
        const auto planets = snapshot.planets();
        if (std::none_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == *target; })) {
            why = "the target is not a planet";
            return {};
        }
    }
    ai::AiRandom random;
    random.set_seed(static_cast<std::uint32_t>(seed) + (player + 1U) * 0x83U + 0x12345678U + ai::crc32(equation->name)
        + (target ? static_cast<std::uint32_t>(*target) : 0U));
    WorldResolver resolver(equations_, snapshot, player, target, seed, why, visited, base_income, type_ids, logical_fps,
        planet_types, script);
    auto value = ai::run(*equation, resolver, random);
    if (!value && why.empty()) why = "equation " + equation->name + " did not evaluate";
    return value;
}

} // namespace eawr::campaign
