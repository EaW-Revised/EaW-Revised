#include "galactic_object_perception.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/vfs/vfs.hpp"

#include "../script/foc/ai_script_evaluators.hpp"
#include "../script/foc/galactic_ai.hpp"
#include "../script/foc/galactic_ai_world.hpp"
#include "../script/foc/host.hpp"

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

// What the AI's own code answered in this evaluation, by lookup and bindings.
using LookupAnswers = std::map<std::string, ai::Real>;

// The lookup's tokens and every binding, each closed by a separator no name or number holds.
std::string answer_key(const ai::Lookup& lookup, const std::vector<ai::Binding>& bindings) {
    std::string key = join(lookup.tokens);
    for (const auto& binding : bindings) {
        key += '\n' + binding.parameter + '\n';
        if (const auto* text = std::get_if<std::string>(&binding.value)) key += "s" + *text;
        else key += "n" + std::to_string(std::get<ai::Real>(binding.value).repr);
    }
    return key;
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
    const GalacticScriptStaged* staged;
    unsigned depth;
    // One evaluation reads one completed world for one player and planet, so a function shares what its caller already asked.
    LookupAnswers own_answers;
    LookupAnswers& answers;
    WorldResolver(const ai::EquationSet& set, const gc::GalacticSnapshot& world, gc::PlayerId who, std::optional<gc::PlanetId> at,
        std::uint64_t world_seed, std::string& reason, std::uint64_t& work, const std::map<gc::PlanetId, ai::Real>* incomes,
        const std::map<std::string, gc::TypeId, std::less<>>* types, std::uint32_t fps,
        const std::map<gc::PlanetId, std::string>* names, const GalacticScriptView* general, const GalacticScriptStaged* own,
        unsigned nesting = 0, LookupAnswers* shared = nullptr)
        : equations(set), snapshot(world), player(who), target(at), seed(world_seed), why(reason), visited(work),
          base_income(incomes), type_ids(types), logical_fps(fps), planet_types(names), script(general), staged(own), depth(nesting),
          answers(shared ? *shared : own_answers) {}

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
    // GOL-22: what an evaluator script of this evaluation asks back: the campaign's GlobalValue registry and perceptions
    // of the same world, including the story's staged changes.
    struct ScriptReads final : script::foc::detail::WorldScriptReads {
        const WorldResolver& caller;
        explicit ScriptReads(const WorldResolver& from) : caller(from) {}
        std::optional<script::authoritative::Value> global_value(const std::string& name) const override {
            if (caller.staged) if (auto own = caller.staged->global_value(name)) return *own;
            return caller.script->world.global_value(name);
        }
        std::optional<ai::Real> perception(const std::string& equation, gc::PlayerId who, std::uint64_t object) const override {
            const auto* found = caller.depth >= 64 ? nullptr : caller.equations.find(equation);
            if (!found) return {};
            std::optional<gc::PlanetId> at;
            if (object) {
                for (const auto& planet : caller.snapshot.planets()) if (planet.id == object) at = object;
                if (!at) for (const auto& actor : caller.snapshot.actor_records()) if (actor.id == object) { at = actor.planet; break; }
                if (!at) return {};
            }
            ai::AiRandom random;
            random.set_seed(static_cast<std::uint32_t>(caller.seed) + (who + 1U) * 0x83U + 0x12345678U + ai::crc32(found->name)
                + (at ? static_cast<std::uint32_t>(*at) : 0U));
            std::string reason;
            WorldResolver inner(caller.equations, caller.snapshot, who, at, caller.seed, reason, caller.visited, caller.base_income,
                caller.type_ids, caller.logical_fps, caller.planet_types, caller.script, caller.staged, caller.depth + 1);
            return ai::run(*found, inner, random);
        }
    };
    std::optional<ai::Real> resolve(const ai::Lookup& lookup, const std::vector<ai::Binding>& bindings) override {
        const auto& tokens = lookup.tokens;
        if (tokens.size() == 2 && tokens[0].starts_with("FUNCTION_") && tokens[1] == "EVALUATE") {
            const auto* nested = depth >= 64 ? nullptr : equations.find(tokens[0].substr(9));
            if (!nested) { why = "function " + tokens[0] + " is not an equation"; return {}; }
            ai::AiRandom random;
            random.set_seed(static_cast<std::uint32_t>(seed) + (player + 1U) * 0x83U + 0x12345678U + ai::crc32(nested->name));
            WorldResolver inner(equations, snapshot, player, target, seed, why, visited, base_income, type_ids, logical_fps,
                planet_types, script, staged, depth + 1, &answers);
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
            // GOL-23: the current level can change during a story call. The authored maximum cannot.
            if (tokens[1] == "STARBASELEVELUNNORMALIZED" && staged) {
                const auto level = staged->starbase_level(*target);
                if (!level) { why = level.error().message; return {}; }
                if (level.value()) return *level.value();
            }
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
        // An equation that asks the same one again takes the answer it got, and pays for it once; an evaluator script is run
        // each time it is asked.
        if (script) {
            std::string refused;
            const bool repeatable = !tokens.empty() && !tokens.front().starts_with("SCRIPT_");
            const auto key = repeatable ? answer_key(lookup, bindings) : std::string{};
            if (repeatable)
                if (const auto found = answers.find(key); found != answers.end()) return found->second;
            visited += snapshot.planets().size();
            const ScriptReads reads(*this);
            if (auto value = script->world.lookup(script->snapshot, player, target, lookup, bindings, refused, &reads)) {
                if (repeatable) answers.emplace(key, *value);
                return value;
            }
            if (!refused.empty()) { why = "lookup " + join(tokens) + ": " + refused; return {}; }
        }
        why = "lookup " + join(tokens) + " is not available to scripts";
        return {};
    }
};
} // namespace

GalacticScriptWorld::GalacticScriptWorld(const ai::GalacticPerceptionSetup& setup)
    : setup_(std::make_unique<const ai::GalacticPerceptionSetup>(setup)) {
    auto general = setup;
    general.uses_fog = false;                    // GOL-17: scripts see the completed world
    general.path_coefficients_requested = false; // published by the AI's own execution service, never by a script read
    world_ = std::make_shared<ai::GalacticWorld>(std::move(general));
    world_->prepare_lookups_only();
}

GalacticScriptWorld::~GalacticScriptWorld() = default;

void GalacticScriptWorld::use_budgets(std::shared_ptr<const BudgetReader> budgets, std::vector<gc::PlayerId> players) const {
    const std::lock_guard lock(mutex_);
    budgets_ = std::move(budgets);
    budget_players_ = std::move(players);
}

void GalacticScriptWorld::use_globals(std::shared_ptr<const GlobalReader> globals) const {
    const std::lock_guard lock(mutex_);
    globals_ = std::move(globals);
}

std::optional<script::authoritative::Value> GalacticScriptWorld::global_value(const std::string& name) const {
    const std::lock_guard lock(mutex_);
    return globals_ ? globals_->read(name) : std::nullopt;
}

void GalacticScriptWorld::use_evaluators(const script::foc::AiContent& content, script::ScriptModules modules,
    const bool multiplayer) const {
    // A host of its own, with no goal system: nothing in it reads an AI lane.
    auto host = std::make_shared<script::foc::detail::Host>();
    host->setup.seed = setup_->seed;
    host->setup.content = content;
    host->setup.multiplayer = multiplayer;
    for (const auto& type : host->setup.content.types) {
        host->types.emplace(type.type_id, &type);
        host->types_by_name.emplace(ai::upper_case(type.name), &type);
    }
    for (const auto& player : setup_->players)
        host->setup.players.push_back({player.player, player.faction, player.neutral, player.ai, "", player.human});
    for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
    std::vector<std::pair<std::string, gc::PlanetId>> planets;
    for (const auto& planet : setup_->planets) planets.emplace_back(planet.name, planet.planet);
    host->galactic_planets_by_name = script::foc::detail::newest_planets_by_name(planets);
    host->ai_world = world_;
    const std::lock_guard lock(mutex_);
    host_ = std::move(host);
    modules_ = std::move(modules);
    evaluators_.reset();
}

std::optional<ai::Real> GalacticScriptWorld::evaluate_script(std::string_view module, gc::PlayerId player,
    const std::vector<ai::Binding>& bindings, const script::foc::detail::WorldScriptReads& reads, std::string& why) const {
    if (!evaluators_) {
        auto created = script::foc::tactical_ai_detail::ScriptEvaluators::create(host_, modules_);
        if (!created) {
            why = created.error().message;
            return {};
        }
        evaluators_ = std::move(created).value();
    }
    // The reads and the view belong to this call; a nested one leaves the outer call's in place.
    struct Call {
        script::foc::detail::Host& host;
        const script::foc::detail::WorldScriptReads* reads;
        std::shared_ptr<const script::foc::detail::WorldView> view;
        ~Call() {
            host.world_reads = reads;
            host.view = std::move(view);
        }
    } call{*host_, host_->world_reads, host_->view};
    host_->world_reads = &reads;
    host_->view = world_->view();
    // GOL-22: every call starts from freshly loaded evaluator scripts and leaves nothing behind, so there is nothing to
    // save and a loaded campaign answers what the running one answers.
    const sim::InlineExecutor executor;
    auto phase = evaluators_->begin_phase(executor);
    if (!phase) {
        why = "an evaluator script cannot call another evaluator script here";
        return {};
    }
    const auto outcome = evaluators_->evaluate(module, player, nullptr, bindings);
    if (auto restored = phase.value()->rollback(); !restored) {
        why = restored.error().message;
        return {};
    }
    if (!outcome.value) why = outcome.note;
    return outcome.value;
}

std::optional<ai::Real> GalacticScriptWorld::lookup(const std::shared_ptr<const gc::GalacticSnapshot>& snapshot,
    gc::PlayerId player, std::optional<gc::PlanetId> target, const ai::Lookup& wanted, const std::vector<ai::Binding>& bindings,
    std::string& why, const script::foc::detail::WorldScriptReads* reads) const {
    if (!snapshot) return {};
    const std::lock_guard lock(mutex_);
    if (snapshot != bound_) {
        sim::EntityId next{1};
        for (const auto& actor : snapshot->actor_records()) next = std::max(next, actor.id + 1);
        for (const auto& fleet : snapshot->fleets()) next = std::max(next, fleet.id + 1);
        const sim::InlineExecutor executor; // a script call can already be inside a worker phase
        // WGA-185/360: the presence reads leave out a fleet that skips combat, from the same completed predicate the AI
        // reads. A fleet in transit is at no planet.
        ai::GalacticConnectivity connectivity;
        for (const auto& fleet : snapshot->fleets()) {
            if (fleet.motion.transit) continue;
            const auto skip = snapshot->fleet_combat_skip(fleet.id);
            if (!skip) {
                bound_.reset();
                why = "fleet presence is unavailable: " + skip.error().message;
                return {};
            }
            if (skip.value()) connectivity.stealth_fleets.insert(fleet.id);
        }
        if (auto done = world_->bind(snapshot, std::move(connectivity), executor, snapshot->completed_tick(), next); !done) {
            bound_.reset();
            why = done.error().message;
            return {};
        }
        bound_ = snapshot;
    }
    // GOL-22: Script_<Module>.Evaluate runs the mounted evaluator script, as the AI's lookups do (PE-29).
    if (wanted.tokens.size() == 2 && wanted.tokens[0].starts_with("SCRIPT_") && wanted.tokens[1] == "EVALUATE") {
        if (!reads || !host_) return {};
        return evaluate_script(std::string_view(wanted.tokens[0]).substr(7), player, bindings, *reads, why);
    }
    // GA-24: the budgets change between snapshots, so each BudgetAllocation read copies the shares as they are now. No other
    // lookup sees them: the rest of the economy inputs (build tasks, timeline) stay unavailable to scripts.
    std::shared_ptr<ai::GalacticEconomyRuntime> budgets;
    if (wanted.tokens.size() > 1 && wanted.tokens[1] == "BUDGETALLOCATION") {
        if (const auto held = budgets_ ? budgets_->read() : std::nullopt) {
            budgets = std::make_shared<ai::GalacticEconomyRuntime>();
            budgets->completed_tick = snapshot->completed_tick();
            budgets->build_tasks_complete = false;
            for (const auto id : budget_players_) {
                ai::GalacticBudgetPlayer row;
                row.player = id;
                if (const auto ledger = held->find(id); ledger != held->end())
                    for (const auto& [category, values] : ledger->second.categories)
                        row.categories[category].proportion = script::numeric::from_fixed(values.share);
                budgets->budgets.push_back(std::move(row));
            }
        }
    }
    if (auto bound = world_->bind_economy_runtime(std::move(budgets)); !bound) {
        why = bound.error().message;
        return {};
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
    const std::map<gc::PlanetId, std::string>* planet_types, const GalacticScriptView* script, const GalacticScriptStaged* staged) const {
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
        planet_types, script, staged);
    auto value = ai::run(*equation, resolver, random);
    if (!value && why.empty()) why = "equation " + equation->name + " did not evaluate";
    return value;
}

} // namespace eawr::campaign
