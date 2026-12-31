#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/forecast_observation.hpp"
#include "eawr/campaign/auto_resolve_exchange.hpp"
#include "eawr/campaign/auto_resolve_profile_content.hpp"
#include "eawr/campaign/auto_resolve_settings.hpp"
#include "eawr/data/ui/auto_resolve_text.hpp" // include-guard: keep
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/campaign/auto_resolve_solver.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/campaign/ai_selection_content.hpp"
#include "eawr/core/ascii.hpp"
#include "eawr/core/beside.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/diagnostics/gc_memory.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/campaign/planet_economy.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/shared_unit_tables.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/campaign/debug_console_live.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "../script/foc/tactical_ai_internal.hpp"
#include "../script/foc/host.hpp"
#include "checkpoint_fields_internal.hpp"
#include "battle_return_internal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>

namespace eawr::campaign {
namespace {
namespace gc = sim::galactic;
using sim::math::Fixed;
const auto one = Fixed::from_raw(Fixed::scale);
std::string key(std::string_view value) {
    const auto begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) return {};
    std::string out(value.substr(begin, value.find_last_not_of(" \t\r\n") - begin + 1)); for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A'); return out;
}
template<class T> core::Result<T> fail(std::string message) {
    core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup); d.message = "live conflict: " + message;
    return core::Result<T>::failure(std::move(d));
}
core::Diagnostic initiation_refused() {
    core::Diagnostic d; d.code = std::string(conflict_initiation_refused);
    d.message = "live conflict: one side has no combatant, so the battle is not initiated (WAR-18)";
    return d;
}
bool behaves(const units::GalacticType& type, std::string_view behavior) {
    for (const auto* list : {&type.behavior, &type.space_behavior, &type.land_behavior})
        if (std::any_of(list->begin(), list->end(), [&](const auto& name) { return key(name) == key(behavior); })) return true;
    return false;
}
const units::GalacticType* bound(const CampaignSetupPlan& plan, const units::GalacticTypeTable& types, gc::TypeId id) {
    const auto binding = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return row.id == id; });
    return binding == plan.type_bindings().end() ? nullptr : types.find(binding->original_type);
}
const gc::MovementContents* contents(const gc::GalacticSnapshot& snapshot, sim::EntityId id) {
    if (!snapshot.movement()) return nullptr;
    // The movement tables are validated strictly ordered by container, so the first match is the lower bound.
    const auto& rows = snapshot.movement()->contents;
    const auto at = std::lower_bound(rows.begin(), rows.end(), id, [](const auto& row, sim::EntityId value) { return row.container < value; });
    return at == rows.end() || at->container != id ? nullptr : &*at;
}
const gc::ControlPlanet* control_planet(const gc::GalacticSnapshot& snapshot, gc::PlanetId id) {
    if (!snapshot.control()) return nullptr;
    const auto& rows = snapshot.control()->planets;
    const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == id; });
    return at == rows.end() ? nullptr : &*at;
}
#include "auto_resolve_ground.inl"
// Session-local only. The ticket is an identity for this exact input snapshot, never a
// campaign id or a serialized hash. Prepared profiles are immutable for this adapter's
// lifetime. Copy caller-supplied tables too, so replacement in place invalidates a click.
struct ForecastResult {
    ForecastTicket view;
    AutoResolveBattleContext battle;
    AutoResolveTuning tuning;
    std::string settings_fingerprint;
    std::optional<AutoResolveProfiles> external;
    AutoResolveSolverResult solved;
    std::vector<ConflictForce> forces;
    std::map<sim::EntityId, gc::TypeId> land_types; // the campaign's own type number of each land unit's card cell

    bool matches(const AutoResolveBattleContext& current, const AutoResolveSettings& settings) const {
        return settings_fingerprint == settings.fingerprint && solved.record && !current.unavailable && battle.land == current.land
            && battle.conflict == current.conflict && battle.campaign_seed == current.campaign_seed
            && battle.defender == current.defender && battle.sides == current.sides
            && battle.category_bits == current.category_bits && battle.difficulty_enabled == current.difficulty_enabled
            && tuning == (current.tables.tuning ? *current.tables.tuning : AutoResolveTuning{})
            && battle.tables.profiles == current.tables.profiles
            && (!external || *external == *current.tables.profiles);
    }
};
using ForecastFuture = std::shared_future<ForecastResult>;
bool forecast_finished(const ForecastFuture& job) {
    return job.valid() && job.wait_for(std::chrono::seconds::zero()) == std::future_status::ready;
}
struct ForecastCache {
    sim::EntityId conflict{};
    gc::AutoResolveSelection rule;
    gc::PlayerId player{};
    ForecastFuture job;
};

AutoResolveForecast describe_forecast(const ForecastResult& result, gc::PlayerId player,
    const ConflictRecord& conflict, const AutoResolveSettings& settings,
    const std::shared_ptr<const gc::GalacticSnapshot>& snapshot, const std::shared_ptr<const gc::GalacticSnapshot>& map_view) {
    AutoResolveForecast view;
    view.status = AutoResolveForecast::Status::fallback;
    if (!result.solved.record) return view;
    const auto& record = *result.solved.record;
    const auto& sides = result.battle.sides;
    const std::size_t human = sides[0].owner == player ? 0 : 1;
    if (sides[human].owner != player) return view;
    view.status = AutoResolveForecast::Status::ready;
    // The exact verdict, in solo, co-op and versus alike (#14121). This is its only source: a room rule that hides it in
    // versus games belongs here.
    view.victory = result.solved.step.state.outcome->winner == player;
    view.verdict = view.victory ? forecast_wins[record.verdict] : forecast_defeats[record.verdict];
    const auto share = record.share[human];
    view.even = result.tuning.even_share(share);
    if (!view.even && view.victory && share < result.tuning.even_low)
        view.comment = result.battle.land ? forecast_land_upset : forecast_upset;
    if (!view.even && !view.victory && share > result.tuning.even_high)
        view.comment = forecast_reversal;
    const auto station_type = [&](const auto& unit) -> gc::TypeId {
        if (snapshot->production()) for (const auto& row : snapshot->production()->planets)
            if (row.planet == conflict.planet && row.starbase_type) return row.starbase_type;
        return conflict.station_type ? conflict.station_type : assets::object_type_crc(unit.type);
    };
    for (std::size_t i = 0; i < sides.size(); ++i) {
        auto& side = i == human ? view.player : view.enemy;
        side.owner = sides[i].owner;
        side.strength_share = record.share[i];
        side.losses = forecast_losses[record.losses[i]];
        if (result.battle.land) {
            std::vector<sim::EntityId> buildings;
            if (snapshot->production()) for (const auto& row : snapshot->production()->planets) if (row.planet == conflict.planet)
                for (const auto& object : row.objects)
                    if (object.domain == gc::ProductionDomain::ground && object.kind == gc::ProductionKind::structure)
                        buildings.push_back(object.id);
            if (i != human) {
                // Turrets on pads and native units show on no map of the galaxy.
                ForecastGroundForces ground;
                ground.unseen = !sides[i].local.empty();
                for (const auto& entry : sides[i].roster) if (!entry.unit.planet)
                    (std::find(buildings.begin(), buildings.end(), entry.unit.id) == buildings.end() ? ground.companies : ground.buildings)
                        .push_back(entry.unit.id);
                view.observation = std::make_shared<const ForecastObservation>(map_view, conflict.planet, player, side.owner, std::move(ground));
                continue;
            }
            const auto add = [&](gc::TypeId type, bool hero, bool building) {
                const auto at = std::find_if(side.units.begin(), side.units.end(),
                    [&](const auto& row) { return row.type == type && row.hero == hero && row.station == building; });
                if (at != side.units.end()) ++at->count;
                else side.units.push_back({type, 1, hero, building});
            };
            for (const auto& entry : sides[i].roster) {
                if (entry.unit.type.empty()) continue; // WAR-22: the planet itself
                const auto force = std::find_if(result.forces.begin(), result.forces.end(), [&](const auto& row) { return row.id == entry.unit.id; });
                const auto shown = result.land_types.find(entry.unit.id);
                const auto type = shown != result.land_types.end() ? shown->second : force != result.forces.end() ? force->type : gc::TypeId{};
                add(type, entry.unit.named_hero || (force != result.forces.end() && force->hero),
                    std::find(buildings.begin(), buildings.end(), entry.unit.id) != buildings.end());
            }
            if (const auto* control = control_planet(*snapshot, conflict.planet))
                for (const auto& built : control->built_structures) if (built.owner == player) add(built.type, false, true);
            continue;
        }
        if (i != human) {
            std::vector<sim::EntityId> combatants;
            combatants.reserve(sides[i].roster.size());
            gc::TypeId station{};
            for (const auto& entry : sides[i].roster) {
                if (entry.unit.planet) station = station_type(entry.unit);
                else combatants.push_back(entry.unit.id);
            }
            view.observation = std::make_shared<const ForecastObservation>(
                map_view, conflict.planet, player, side.owner, std::move(combatants), station);
            for (const auto& force : conflict.forces) if (force.owner == side.owner) {
                if (side.units.empty()) side.units.push_back({});
                ++side.units.front().count;
            }
            continue;
        }
        for (const auto& entry : sides[i].roster) {
            const auto& unit = entry.unit;
            const auto force = std::find_if(result.forces.begin(), result.forces.end(),
                [&](const auto& row) { return row.id == unit.id; });
            if (unit.planet) {
                side.units.insert(side.units.begin(), ForecastUnit{station_type(unit), 1, false, true});
                continue;
            }
            const auto type = force == result.forces.end() ? assets::object_type_crc(unit.type) : force->type;
            const bool hero = unit.named_hero || (force != result.forces.end() && force->hero);
            auto at = std::find_if(side.units.begin(), side.units.end(),
                [&](const auto& row) { return !row.station && row.type == type && row.hero == hero; });
            if (at == side.units.end()) side.units.push_back({type, 1, hero});
            else ++at->count;
        }
    }
    const auto redirect = [&](ForecastText& text) {
        for (const data::ui::AutoResolveText& item : data::ui::auto_resolve_texts) {
            if (item.key != text.key) continue;
            const auto found = settings.text_keys.find(std::string(item.slot));
            if (found != settings.text_keys.end()) text.key = found->second;
            break;
        }
    };
    redirect(view.verdict);
    redirect(view.comment);
    redirect(view.player.losses);
    redirect(view.enemy.losses);
    return view;
}

// #14121: one solve of a networked battle for the cards of both sides. A solve that failed leaves no record, and its cards
// are the hidden fallback.
class StockRoomForecast final : public GameSession::RoomForecast {
public:
    StockRoomForecast(ForecastFuture job, ConflictRecord conflict, std::shared_ptr<const gc::GalacticSnapshot> snapshot,
        std::shared_ptr<const AutoResolveSettings> settings)
        : job_(std::move(job)), conflict_(std::move(conflict)), snapshot_(std::move(snapshot)), settings_(std::move(settings)) {}
    bool finished() const override { return forecast_finished(job_); }
    ForecastTicket card(gc::PlayerId player, std::shared_ptr<const gc::GalacticSnapshot> view) const override {
        return std::make_shared<const AutoResolveForecast>(
            describe_forecast(job_.get(), player, conflict_, *settings_, snapshot_, view));
    }
    bool agrees(const AutoResolveOutcomeApplication& outcome) const override {
        const auto& solved = job_.get().solved;
        return !solved.record || (outcome.solver_record == solved.record
            && outcome.result.winner == solved.step.state.outcome->winner);
    }
private:
    ForecastFuture job_;
    ConflictRecord conflict_;
    std::shared_ptr<const gc::GalacticSnapshot> snapshot_;
    std::shared_ptr<const AutoResolveSettings> settings_;
};

struct ResolveState {
    sim::EntityId conflict{};
    AutoResolveRoundState round;
    std::optional<AutoResolveSolverRecord> record;
    std::optional<AutoResolveBattleContext> battle;
    std::optional<AutoResolveStrength> strength;
    AutoResolveRoster roster;
    std::optional<script::authoritative::RandomStream> random;
    std::optional<AutoResolveProgress> progress;
    // WAR-06/51, GFC-24: a pending dialog delay (conflict, due galactic tick). Only a positive frame count is kept, so
    // the stock delay (0.01 s truncates to zero frames) never sets it and never reaches the saved owner.
    std::optional<std::pair<sim::EntityId, std::uint64_t>> delay;
};
// Only the derived facts are saved. The retained strength owns the roster order and the
// campaign supplies the immutable profile tables again on restore.
template<class Archive>
void battle_fields(Archive& io, AutoResolveBattleContext& battle, const AutoResolveStrength& strength) {
    io(battle.campaign_seed, battle.conflict, battle.defender, battle.land, battle.difficulty_enabled,
        battle.category_bits, battle.notes, battle.unavailable);
    for (std::size_t i = 0; i < battle.sides.size(); ++i) {
        auto& side = battle.sides[i];
        const auto& source = strength.gathered.sides[i];
        side.owner = source.owner;
        if (!source.combatants.empty()) side.first_combatant = source.combatants.front().id;
        io(side.capacity, side.tech, side.countdown, side.can_retreat, side.computer,
            side.difficulty.health, side.difficulty.shield, side.difficulty.damage);
        side.roster.resize(source.combatants.size());
        for (std::size_t j = 0; j < side.roster.size(); ++j) {
            auto& entry = side.roster[j];
            entry.unit = source.combatants[j];
            io(entry.profile, entry.population, entry.learning_type, entry.waiting, entry.can_leave, entry.station_levels);
        }
    }
}
// GFC-24: seconds x FPS truncated to whole galactic frames; zero or a negative delay is due at once.
core::Result<std::uint64_t> delay_frames(const Fixed seconds) {
    if (seconds <= Fixed{}) return core::Result<std::uint64_t>::success(0);
    auto scaled = sim::math::multiply(seconds, Fixed::from_integer(gc::galactic_frames_per_second).value());
    if (!scaled) return core::Result<std::uint64_t>::failure(scaled.error());
    const auto frames = static_cast<std::uint64_t>(scaled.value().trunc_to_integer());
    return core::Result<std::uint64_t>::success(std::min<std::uint64_t>(frames, gc::galactic_max_ticks - 1));
}
// Everything facts() reads from a bound type, derived once: the type data never changes while a campaign runs.
struct TypeFact {
    bool bound{}, combatant{}, stays_in_transport{};
    Fixed ai_power{};
    CombatantKind kind{CombatantKind::ordinary};
};
core::LoadNote missing_profiles_note(std::string object, std::string message) {
    core::LoadNote note;
    note.code = "EAWR-LOAD-1260";
    note.object = std::move(object);
    note.action = core::LoadAction::runtime_degraded;
    note.message = std::move(message);
    note.effective_value = "original resolver";
    return note;
}
struct Prepared {
    CampaignSetupPlan plan;
    units::GalacticTypeTable types;
    data::Catalog catalog;
    data::galactic::GalacticData data;
    std::vector<units::EnumValue> bits;
    std::vector<AutoResolveCategory> contrast;
    std::vector<std::string> script_notes; // a contrast library that did not load (owner rule 2026-12-08); never saved or hashed
    script::foc::detail::Host host;
    AutoResolveRoundRules rules;
    sim::tactical::CompanyReturnRules companies;
    std::map<std::string, std::map<std::string, Fixed>> terrain;
    std::map<std::string, std::string> movement_class;
    // #3148: the modern solver's per-type combat data, built on first use, so a campaign on the original solver builds
    // none. The only state of the inputs that changes after they are returned, and each part changes once.
    // #14030: with an owner of the files (`deferred`) the inputs hold no unit tables: a build during the load finds the
    // shared ones, and a later one, after a switch during play, loads them again the way the start did.
    struct Profiles {
        std::shared_ptr<const units::UnitTables> tables; // kept only where no later load can give them; released by the build
        bool deferred{};
        std::shared_ptr<const vfs::Vfs> files; // set when deferred
        bool from_shared{};                    // the start read the shared unit tables, not an own load
        std::weak_ptr<const SharedUnitTables> shared;
        // Each side has its own one build, so space never waits for land. `ready` publishes `built`, `land_ready` publishes
        // `land` and `notes`. Whoever needs both takes `mutex` first.
        std::mutex mutex, land_mutex;
        std::atomic<bool> ready{}, land_ready{};
        AutoResolveProfiles built, land;
        std::optional<AutoResolveProfiles> raw; // the uncorrected space side, kept for the correction notes only
        std::vector<core::LoadNote> space_notes; // from the space build to the land build
        // #14111: the land side read at the start, set only without an owner; released by the build.
        std::optional<core::Result<std::shared_ptr<AutoResolveProfileSource>>> land_source;
        std::vector<core::LoadNote> notes;
        bool difficulty_read{}; // at the start; otherwise on first use
        std::once_flag difficulty_once;
        std::shared_ptr<const script::foc::AiDifficultyTable> difficulty; // WTA-46; null when the data carries none
        // #14131: the facts of every land map, read by the land build and published with it. A caller without an owner of the
        // files reads them at the start.
        std::map<std::string, GroundFacts> ground;
    };
    AutoResolveSettings settings;
    std::shared_ptr<Profiles> profiles{std::make_shared<Profiles>()};
    std::map<gc::PlanetId, std::string> planet_types, planet_terrain;
    std::set<std::string> immune, unqualified;
    std::map<std::string, Fixed> bounty; // WAR-U05: bounty value per bound type, keyed like `key`
    std::vector<StartingForceRelation> relations;
    std::unordered_map<gc::TypeId, TypeFact> type_facts; // first binding row per id, like bound()
    // WAR-04 Overrun_Auto_Resolve_Multiple; WAR-06/51 Space_/Land_Auto_Resolve_Delay_Seconds (seconds).
    Fixed overrun_multiple{}, space_delay{}, land_delay{};
    Prepared(const CampaignSetupPlan& p) : plan(p) {}
};
// The reference stays good for the life of the inputs. Never opens a file: the land build has read every map, and a battle
// waits for that build as it does for the profiles.
const GroundFacts& ground_facts(const Prepared& p, const std::string& map_name) {
    static const GroundFacts unread = [] { GroundFacts out; out.note = "the land map was not read with the profiles"; return out; }();
    const auto& state = *p.profiles;
    if (!state.land_ready.load(std::memory_order_acquire)) return unread;
    const auto at = state.ground.find(key(map_name));
    return at == state.ground.end() ? unread : at->second;
}
void derive_type_facts(Prepared& p) {
    for (const auto& binding : p.plan.type_bindings()) {
        if (p.type_facts.contains(binding.id)) continue; // bound() takes the first row with the id, even when it is unbound
        TypeFact fact;
        if (const auto* type = p.types.find(binding.original_type)) {
            fact.bound = true; fact.combatant = !behaves(*type, "FLEET"); fact.ai_power = type->ai_combat_power.value_or(Fixed{});
            fact.stays_in_transport = type->stays_in_transport.value_or(false);
            fact.kind = behaves(*type, "TRANSPORT") ? CombatantKind::transport : behaves(*type, "DUMMY_GROUND_COMPANY") ? CombatantKind::company
                : behaves(*type, "DUMMY_SPACE_FIGHTER_SQUADRON") || behaves(*type, "SQUADRON") ? CombatantKind::squadron
                : behaves(*type, "DUMMY_STAR_BASE") ? CombatantKind::space_base : behaves(*type, "DUMMY_GROUND_BASE") ? CombatantKind::ground_base
                : behaves(*type, "FLEET") ? CombatantKind::fleet : CombatantKind::ordinary;
        }
        p.type_facts.emplace(binding.id, fact);
    }
}
core::Result<CombatantFacts> facts(const Prepared& p, const gc::GalacticSnapshot& snapshot,
    gc::FleetMember member, unsigned depth = 0) {
    if (depth > 32) return fail<CombatantFacts>("cyclic combatant contents");
    const auto fact = p.type_facts.find(member.type);
    if (fact == p.type_facts.end() || !fact->second.bound) return fail<CombatantFacts>("unbound combatant type");
    CombatantFacts out; out.combatant = fact->second.combatant; out.ai_power = fact->second.ai_power;
    out.stays_in_transport = fact->second.stays_in_transport; out.kind = fact->second.kind;
    if (snapshot.movement()) {
        // Strictly ordered by type (validated with the movement setup): the first match is the lower bound.
        const auto& rows = snapshot.movement()->types;
        const auto at = std::lower_bound(rows.begin(), rows.end(), member.type, [](const auto& row, gc::TypeId value) { return row.type < value; });
        if (at != rows.end() && at->type == member.type) out.stealth = at->skips_combat;
    }
    if (const auto* children = contents(snapshot, member.id)) for (const auto& child : children->children) {
        auto value = facts(p, snapshot, child, depth + 1); if (!value) return value; out.contents.push_back(std::move(value).value());
    }
    return core::Result<CombatantFacts>::success(std::move(out));
}
// The live presence a conflict event finds at its planet: orbit fleets, flattened rosters and surface forces, qualified from the live
// type facts. Admission records its manifest from it, and Begin refreshes the staged roster from the same gather (#9636 follow-up).
core::Result<LayerPresence> live_presence(const Prepared& p, const gc::GalacticSnapshot& snapshot, const gc::GalacticEvent& event,
    const gc::GalacticSession::NativeInvasion* explicit_invasion) {
    const auto qualify = [&](gc::FleetMember member, gc::PlayerId owner, sim::EntityId parent) -> core::Result<AdmissionForce> {
        auto f = facts(p, snapshot, member); if (!f) return core::Result<AdmissionForce>::failure(f.error());
        const auto* type = bound(p.plan, p.types, member.type);
        AdmissionForce out; out.force = {member.id, member.type, owner, parent}; out.force.hero = type->named_hero.value_or(false);
        out.power = type->ai_combat_power.value_or(Fixed{}); out.population = type->population_value.value_or(Fixed{});
        out.space_allowed = type->can_participate_in_space.value_or(true); out.triggers_space = triggers_space_combat(f.value());
        out.ground_capable = can_participate_land_combat(f.value()); out.transport = f.value().kind == CombatantKind::transport;
        out.whole_squadron = f.value().kind == CombatantKind::squadron; out.fleet_behavior = f.value().kind == CombatantKind::fleet;
        out.skips_combat = f.value().stealth; return core::Result<AdmissionForce>::success(out);
    };
    return collect_conflict_presence(snapshot, event, qualify, [&](const gc::Fleet& fleet) -> core::Result<OuterFleetFacts> {
        OuterFleetFacts out; out.fleet_behavior = true;
        for (const auto& member : fleet.members) {
            auto value = qualify(member, fleet.owner, fleet.id); if (!value) return core::Result<OuterFleetFacts>::failure(value.error());
            out.space_allowed = out.space_allowed || value.value().space_allowed;
            out.ground_capable = out.ground_capable || value.value().ground_capable;
        }
        return core::Result<OuterFleetFacts>::success(out);
    }, explicit_invasion);
}
} // namespace

std::set<sim::EntityId> auto_resolve_named_hero_objects(const AutoResolveRoster& roster, const units::GalacticTypeTable& types) {
    std::set<sim::EntityId> heroes;
    const auto add = [&](sim::EntityId id, const std::string& current) {
        const auto* type = types.find(current);
        if (type && type->named_hero.value_or(false)) heroes.insert(id);
    };
    for (const auto& object : roster.objects) add(object.id, object.current_type);
    // WAR-15 represents a squadron by its fleet ID before combat type substitution.
    for (const auto& fleet : roster.fleets)
        if (!fleet.squadron_type.empty()) add(fleet.fleet.id, fleet.squadron_type);
    return heroes;
}

void restore_auto_resolve_transport_flags(AutoResolveStrength& strength, AutoResolveRoundState& round, const AutoResolveRoster& roster) {
    std::set<sim::EntityId> transports;
    for (const auto& object : roster.objects)
        if (object.kind == AutoResolveObjectKind::transport) transports.insert(object.id);
    const auto restore = [&](auto& queue) {
        for (auto& combatant : queue)
            combatant.transport_object = !combatant.planet && transports.contains(combatant.id);
    };
    for (auto& side : strength.gathered.sides) restore(side.combatants);
    if (round.outcome)
        for (auto& queue : round.outcome->retained_queues) restore(queue);
}

std::array<AutoResolveProgress::SideRoster, 2> live_auto_resolve_progress_roster(
    const AutoResolveStrength& strength, const AutoResolveRoster& roster, const AutoResolveRoundState& round) {
    std::array<AutoResolveProgress::SideRoster, 2> result;
    for (std::size_t side = 0; side < result.size(); ++side) {
        auto& publication = result[side]; publication.owner = strength.gathered.sides[side].owner;
        const auto& queue = round.outcome ? round.outcome->retained_queues[side] : strength.gathered.sides[side].combatants;
        for (const auto& combatant : queue) {
            AutoResolveProgress::Combatant entry; entry.owner = publication.owner;
            if (combatant.planet) {
                entry.current_type = combatant.type;
                const auto& prepared = strength.gathered.sides[side].combatants;
                const auto original = std::find_if(prepared.begin(), prepared.end(), [&](const auto& value) { return value.id == combatant.id; });
                if (original != prepared.end()) entry.original_type = original->type;
            }
            else if (const auto object = std::find_if(roster.objects.begin(), roster.objects.end(),
                [&](const auto& value) { return value.id == combatant.id; }); object != roster.objects.end()) {
                entry.original_type = object->original_type; entry.current_type = object->current_type;
            } else if (const auto fleet = std::find_if(roster.fleets.begin(), roster.fleets.end(),
                [&](const auto& value) { return value.fleet.id == combatant.id; }); fleet != roster.fleets.end())
                entry.original_type = entry.current_type = fleet->squadron_type;
            // WAR-113/115: no slot promotion or combat-rating type substitution.
            publication.queue.push_back(std::move(entry));
        }
    }
    return result;
}

std::vector<ConflictForce> live_conflict_force_manifest(const ConflictRecord& conflict, const LayerPresence& presence) {
    const bool land = conflict.layer == BattleLayer::land;
    const auto parties = resolve_conflict_parties(nullptr, {.admitted = &conflict});
    std::map<sim::EntityId, ConflictForce> forces;
    for (const auto* rows : {&presence.invading_forces, &presence.orbital_forces, &presence.landed}) {
        // WAR-14: raids add listed invaders and planet forces, excluding orbit fleets.
        if ((!land && rows == &presence.landed)
            || (land && conflict.raid && rows == &presence.orbital_forces)) continue;
        for (const auto& row : *rows) {
            if (!parties.contains(row.force.owner)) continue;
            if (land ? !row.ground_capable : !row.space_allowed) continue;
            forces.emplace(row.force.id, row.force);
        }
    }
    std::vector<ConflictForce> out;
    for (const auto& [id, force] : forces) { (void)id; out.push_back(force); }
    return out;
}

core::Result<AutoResolveRoster> collect_live_auto_resolve_roster(const ConflictRecord& conflict,
    const gc::GalacticSnapshot& snapshot, const CampaignSetupPlan& plan, const units::GalacticTypeTable& types,
    std::span<const gc::CensusObject> originals) {
    AutoResolveRoster out; out.planet.id = conflict.planet;
    const auto planet = std::find_if(snapshot.planets().begin(), snapshot.planets().end(), [&](const auto& row) { return row.id == conflict.planet; });
    if (planet == snapshot.planets().end()) return fail<AutoResolveRoster>("missing conflict planet");
    const auto parties = resolve_conflict_parties(&snapshot, {.admitted = &conflict});
    out.planet.owner = parties.planet_owner;
    if (!snapshot.player_economy()) return fail<AutoResolveRoster>("missing current player tech");
    for (const auto& row : snapshot.player_economy()->players) {
        if (row.current_tech < 0 || row.current_tech > std::numeric_limits<std::uint32_t>::max()) return fail<AutoResolveRoster>("invalid current tech");
        out.tech.push_back({row.player, static_cast<std::uint32_t>(row.current_tech)});
    }
    std::map<sim::EntityId, AutoResolveObject> objects;
    // A named std::function, not a generic self-passing lambda: clang 18 crashes instantiating the latter here.
    std::function<core::Result<void>(gc::FleetMember, gc::PlayerId, unsigned)> add;
    add = [&](gc::FleetMember member, gc::PlayerId owner, unsigned depth) -> core::Result<void> {
        if (depth > 32) return fail<void>("cyclic roster contents");
        const auto* current = bound(plan, types, member.type); if (!current) return fail<void>("unbound live roster type");
        const auto metadata = std::find_if(originals.begin(), originals.end(), [&](const auto& row) { return row.id == member.id; });
        const auto commissioned = snapshot.commissioned_originals();
        const auto live_original = std::lower_bound(commissioned.begin(), commissioned.end(), member.id,
            [](const auto& row, auto id) { return row.id < id; });
        const auto* original = live_original != commissioned.end() && live_original->id == member.id ? bound(plan, types, live_original->original_type)
            : metadata == originals.end() ? current : bound(plan, types, metadata->original_type);
        if (!original) return fail<void>("unbound original roster type");
        AutoResolveObject value; value.id = member.id; value.owner = owner; value.original_type = original->name; value.current_type = current->name; value.current_type_id = member.type;
        value.kind = behaves(*current, "TRANSPORT") ? AutoResolveObjectKind::transport : behaves(*current, "DUMMY_STARSHIP") ? AutoResolveObjectKind::dummy_starship : AutoResolveObjectKind::unit;
        value.space_capable = !behaves(*current, "DUMMY_GROUND_BASE") && current->can_participate_in_space.value_or(true);
        const auto* children = contents(snapshot, member.id);
        if (children) for (const auto& child : children->children) {
            if (value.kind == AutoResolveObjectKind::transport) value.contents.push_back(child.id); else value.fleet_members.push_back(child.id);
        }
        CombatantFacts f; f.kind = value.kind == AutoResolveObjectKind::transport ? CombatantKind::transport : CombatantKind::ordinary;
        f.stays_in_transport = current->stays_in_transport.value_or(false);
        if (children) for (const auto& child : children->children) {
            const auto* type = bound(plan, types, child.type); if (!type) return fail<void>("unbound payload type");
            CombatantFacts payload; payload.combatant = true; payload.ai_power = type->ai_combat_power.value_or(Fixed{}); payload.stays_in_transport = type->stays_in_transport.value_or(false); f.contents.push_back(payload);
        }
        value.land_capable = can_participate_land_combat(f);
        value.has_special_abilities = !original->strength_bonuses.empty();
        if (!original->company_units.empty()) if (const auto* first = types.find(original->company_units.front())) value.has_special_abilities = value.has_special_abilities || !first->strength_bonuses.empty();
        const auto at = objects.find(value.id);
        if (at != objects.end()) return at->second == value ? core::Result<void>::success() : fail<void>("ambiguous live roster identity");
        objects.emplace(value.id, value);
        if (objects.size() > gc::galactic_max_objects) return fail<void>("roster limit");
        if (children) for (const auto& child : children->children) { auto added = add(child, owner, depth + 1); if (!added) return added; }
        return core::Result<void>::success();
    };
    std::vector<const gc::Fleet*> orbit;
    for (const auto& fleet : snapshot.fleets()) if (fleet.orbit == conflict.planet && parties.contains(fleet.owner)) orbit.push_back(&fleet);
    std::stable_sort(orbit.begin(), orbit.end(), [](const auto* a, const auto* b) { return std::pair(a->motion.orbit_entry, a->id) < std::pair(b->motion.orbit_entry, b->id); });
    for (const auto* fleet : orbit) {
        AutoResolveFleet entry; entry.fleet = *fleet; entry.space_capable = true;
        for (const auto& member : fleet->members) { auto added = add(member, fleet->owner, 0); if (!added) return core::Result<AutoResolveRoster>::failure(added.error()); }
        out.fleets.push_back(std::move(entry)); out.orbit_fleets.push_back(fleet->id);
        (fleet->owner == parties.invader ? out.invader_entries : out.defender_entries).push_back(fleet->id);
    }
    if (const auto* control = control_planet(snapshot, conflict.planet)) {
        for (const auto& force : control->landed) {
            auto added = add(gc::FleetMember{force.id, force.type}, force.owner, 0); if (!added) return core::Result<AutoResolveRoster>::failure(added.error());
            out.planet.landed.push_back(force.id);
        }
    }
    if (snapshot.production()) for (const auto& production : snapshot.production()->planets) if (production.planet == conflict.planet) {
        if (conflict.layer == BattleLayer::space && production.starbase_type) {
            const auto* base = bound(plan, types, production.starbase_type); if (!base) return fail<AutoResolveRoster>("unbound starbase type"); out.planet.base_type = base->name;
            out.planet.owner = parties.station_side;
        }
        // WAR-14: ordinary galactic ground specials retain their own actor identity.
        for (const auto& object : production.objects) if (object.domain == gc::ProductionDomain::ground && object.kind == gc::ProductionKind::structure) {
            auto added = add(gc::FleetMember{object.id, object.type}, object.owner, 0);
            if (!added) return core::Result<AutoResolveRoster>::failure(added.error());
            out.planet.ground_specials.push_back(object.id);
        }
        // WGM-187: production actors are not tactical build records.
    }
    if (const auto* control = control_planet(snapshot, conflict.planet)) {
        for (const auto& record : control->built_structures) {
            const auto* type = bound(plan, types, record.type);
            if (!type) return fail<AutoResolveRoster>("unbound persistent tactical structure");
            out.planet.built_structures.push_back(type->name);
        }
    }
    if (conflict.layer == BattleLayer::space && out.planet.base_type.empty() && conflict.station_type) {
        const auto* base = bound(plan, types, conflict.station_type); if (!base) return fail<AutoResolveRoster>("unbound conflict base"); out.planet.base_type = base->name; out.planet.owner = parties.station_side;
    }
    if (conflict.raid) {
        // #9636: a raid force that left the galaxy since admission has no roster object to list.
        for (const auto& force : conflict.forces) if (force.owner == parties.invader && objects.contains(force.id)) out.raid_entries.push_back(force.id);
        out.invader_entries = out.raid_entries;
    }
    for (auto& [id, object] : objects) { (void)id; out.objects.push_back(std::move(object)); }
    return core::Result<AutoResolveRoster>::success(std::move(out));
}
bool has_unqualified_damage_handler(const data::XmlNode& abilities) {
    // The blaster redirect and absorb kinds accept only a projectile source (WAR-126); a galactic
    // request names the opposing combatant.
    const auto inspect = [](auto&& self, const data::XmlNode& node, bool projectile_gated) -> bool {
        const auto name = key(node.name);
        if (name == "ACTIVATION_STYLE" && key(node.raw_text) == "TAKE_DAMAGE" && !projectile_gated) return true;
        const bool gated = projectile_gated || name == "REDIRECT_BLASTER_ABILITY" || name == "ABSORB_BLASTER_ABILITY";
        return std::any_of(node.children.begin(), node.children.end(), [&](const auto& child) { return self(self, child, gated); });
    };
    return inspect(inspect, abilities, false);
}
std::string auto_resolve_learning_type(const units::GalacticTypeTable& types, const units::GalacticType& type) {
    // WAR-48: the first company member unless it creates a team, otherwise the type itself. CGS-22: a first member that is not
    // in the type table (its variant base resolves to nothing, or it is a type the table leaves out) is no learning source: the
    // company is learned under its own type, as in the selection content, and the fight is never refused for it.
    if (type.company_units.empty()) return type.name;
    const auto* first = types.find(type.company_units.front());
    return first && !behaves(*first, "TEAM") ? first->name : type.name;
}
namespace {
AutoResolveAttackServices attacks(const std::shared_ptr<const Prepared>& p, const AutoResolveRoster& roster, gc::PlanetId planet) {
    AutoResolveAttackServices out;
    out.contrast = [p](const auto& type, const auto& category) {
        const auto bit = std::find_if(p->bits.begin(), p->bits.end(), [&](const auto& row) { return key(row.name) == key(category.name); });
        if (bit == p->bits.end()) return fail<Fixed>("unknown contrast category");
        script::foc::AiType self; self.type_id = assets::object_type_crc(type.name);
        const auto* authored = p->host.type(self.type_id);
        if (!authored) return fail<Fixed>("contrast type lacks tactical behavior flags");
        self.targeting = authored->targeting; self.unit_ai = authored->unit_ai;
        self.category_bits = auto_resolve_category_bits(type.category_mask, p->bits);
        return script::numeric::to_fixed(script::foc::detail::average_contrast(p->host, self, static_cast<std::uint64_t>(bit->value)));
    };
    out.terrain = [p, planet](const auto& type, std::uint32_t) {
        const auto terrain = p->planet_terrain.find(planet); if (terrain == p->planet_terrain.end()) return core::Result<Fixed>::success(one);
        const auto row = p->terrain.find(terrain->second); if (row == p->terrain.end()) return core::Result<Fixed>::success(one);
        // CGS-22: a company moves as its first member; one whose first member is out of the type table has no movement class
        // of that name, so it keeps its own.
        auto movement = p->movement_class.end();
        if (!type.company_units.empty()) movement = p->movement_class.find(key(type.company_units.front()));
        if (movement == p->movement_class.end()) movement = p->movement_class.find(key(type.name));
        if (movement == p->movement_class.end()) return core::Result<Fixed>::success(one);
        const auto value = row->second.find(movement->second); return core::Result<Fixed>::success(value == row->second.end() ? one : value->second);
    };
    out.ground_attack = [](const auto& type) { return behaves(type, "DUMMY_GROUND_COMPANY") || behaves(type, "DUMMY_GROUND_BASE"); };
    const auto hero = [p, roster](const AutoResolveCombatant& combatant, bool after) -> core::Result<bool> {
        const auto object = std::find_if(roster.objects.begin(), roster.objects.end(), [&](const auto& row) { return row.id == combatant.id; });
        if (object == roster.objects.end()) return core::Result<bool>::success(false);
        for (const auto id : object->contents) {
            const auto child = std::find_if(roster.objects.begin(), roster.objects.end(), [&](const auto& row) { return row.id == id; });
            if (child == roster.objects.end()) return fail<bool>("missing hero payload");
            const auto* type = p->types.find(child->current_type); if (!type) return fail<bool>("missing hero type");
            if (type->named_hero.value_or(false) && (!after || p->immune.contains(key(type->name)))) return core::Result<bool>::success(true);
        }
        return core::Result<bool>::success(false);
    };
    out.named_hero_objects = auto_resolve_named_hero_objects(roster, p->types);
    out.contains_named_hero = [hero](const auto& combatant) { return hero(combatant, false); };
    out.post_transport_death_contains_hero = [hero](const auto& combatant) { return hero(combatant, true); };
    out.is_superweapon = [p](const auto& combatant) {
        const auto* type = p->types.find(combatant.hero_type.empty() ? combatant.type : combatant.hero_type);
        return core::Result<bool>::success(type && auto_resolve_is_superweapon(type->category_mask, p->bits));
    };
    out.learning_type = [p](const auto& combatant) {
        const auto* type = p->types.find(combatant.type); if (!type) return core::Result<std::string>::success(std::string{});
        return core::Result<std::string>::success(auto_resolve_learning_type(p->types, *type));
    };
    return out;
}
std::function<core::Result<Fixed>(std::string_view)> bounty_value_reader(const std::shared_ptr<const Prepared>& p) {
    return [p](std::string_view type) -> core::Result<Fixed> {
        const auto row = p->bounty.find(key(type)); if (row == p->bounty.end()) return fail<Fixed>("missing bounty value for ordinary casualty type");
        return core::Result<Fixed>::success(row->second);
    };
}
AutoResolveOutcomeInputs outcome_inputs(const std::shared_ptr<const Prepared>& p, AutoResolveRoster roster, gc::PlanetId planet, bool solver_casualties) {
    AutoResolveOutcomeInputs inputs; inputs.planet_type = p->planet_types.at(planet);
    inputs.raid_destination_entries = roster.raid_entries;
    inputs.lethal_closure = [p, roster, solver_casualties](const AutoResolveAllocation& allocation) -> core::Result<std::vector<sim::EntityId>> {
        std::vector<sim::EntityId> pending{allocation.id}, dead; std::set<sim::EntityId> seen;
        while (!pending.empty()) {
            const auto id = pending.back(); pending.pop_back(); if (!seen.insert(id).second) return fail<std::vector<sim::EntityId>>("cyclic lethal delivery");
            const auto object = std::find_if(roster.objects.begin(), roster.objects.end(), [&](const auto& row) { return row.id == id; });
            if (object == roster.objects.end()) return fail<std::vector<sim::EntityId>>("missing ordinary lethal recipient");
            const auto name = key(object->current_type);
            if (!solver_casualties && p->unqualified.contains(name)) return fail<std::vector<sim::EntityId>>("unqualified ordinary damage ability/restoration (WAR-U04): " + name);
            if (p->immune.contains(name)) continue;
            dead.push_back(id);
            pending.insert(pending.end(), object->contents.rbegin(), object->contents.rend());
            pending.insert(pending.end(), object->fleet_members.rbegin(), object->fleet_members.rend());
        }
        std::sort(dead.begin(), dead.end()); return core::Result<std::vector<sim::EntityId>>::success(std::move(dead));
    };
    inputs.post_delivery_record = [p, roster, closure = inputs.lethal_closure](const auto& allocation) {
        auto dead = closure(allocation); if (!dead) return core::Result<std::vector<AutoResolveRecordEntry>>::failure(dead.error());
        std::vector<AutoResolveRecordEntry> record;
        const auto object = std::find_if(roster.objects.begin(), roster.objects.end(), [&](const auto& row) { return row.id == allocation.id; });
        if (object == roster.objects.end()) return fail<std::vector<AutoResolveRecordEntry>>("missing post-delivery container");
        const auto* original = p->types.find(object->original_type);
        if (original && !original->company_units.empty() && std::binary_search(dead.value().begin(), dead.value().end(), allocation.id))
            record.push_back({object->original_type, object->owner}); // WAR-97: retained original company portrait.
        for (const auto id : object->contents) if (!std::binary_search(dead.value().begin(), dead.value().end(), id)) {
            const auto child = std::find_if(roster.objects.begin(), roster.objects.end(), [&](const auto& row) { return row.id == id; });
            if (child == roster.objects.end()) return fail<std::vector<AutoResolveRecordEntry>>("missing post-delivery child");
            record.push_back({child->original_type, child->owner});
        }
        return core::Result<std::vector<AutoResolveRecordEntry>>::success(std::move(record));
    };
    inputs.base_level = [p](std::string_view name) {
        if (name.empty()) return core::Result<std::uint32_t>::success(0);
        const auto* type = p->types.find(name); if (!type || !type->base_level || *type->base_level < 0 || *type->base_level > std::numeric_limits<std::uint32_t>::max()) return fail<std::uint32_t>("invalid retained base level");
        return core::Result<std::uint32_t>::success(static_cast<std::uint32_t>(*type->base_level));
    };
    return inputs;
}
// Detail timers (presentation only, never read by the simulation): the auto-resolver input preparation of a GC Start.
constexpr std::string_view resolver_scope = "prep.resolver_inputs";
// The per-phase profile of the unit-table load is opt-in on top of the load trace (--eawr-load-detail): it adds a clock
// read per catalog resolve and per unit, which a normal Start does not pay.
bool resolver_profile_requested() { return core::gc_load::detail.load(std::memory_order_relaxed) && core::gc_load::trace.active(); }
void mark_profile(const core::load_profile::Recording& recording, const std::string& prefix) {
    for (std::size_t i = 0; i < core::load_profile::names.size(); ++i) {
        const auto& cost = recording.costs[i];
        if (cost.calls == 0) continue;
        core::gc_load::trace.mark(prefix + ".profile." + std::string(core::load_profile::names[i]) + "=excl_ms:"
            + std::to_string(cost.exclusive_ms) + ".incl_ms:" + std::to_string(cost.inclusive_ms) + ".calls:" + std::to_string(cost.calls));
    }
    for (std::size_t i = 0; i < core::load_profile::counter_names.size(); ++i)
        if (recording.counters[i] != 0)
            core::gc_load::trace.mark(prefix + ".counter." + std::string(core::load_profile::counter_names[i]) + "=" + std::to_string(recording.counters[i]));
}
units::LoadInput unit_table_request(const Prepared& p, const vfs::Vfs& filesystem) {
    units::LoadInput input; input.catalog = &p.catalog; input.filesystem = &filesystem;
    input.script_named_types = false; // SSU-09 applies to scripted tactical sessions; auto-resolve runs no battle scripts
    for (const auto& type : p.types.types) input.types.push_back(type.name);
    return input;
}
// The unit tables the profiles are built from: the ones the start kept, else the same load again.
core::Result<std::shared_ptr<const units::UnitTables>> profile_tables(const Prepared& p, const std::atomic<bool>& stop) {
    using Result = core::Result<std::shared_ptr<const units::UnitTables>>;
    const auto& state = *p.profiles;
    if (state.tables) return Result::success(state.tables);
    const auto shared_rows = [](std::shared_ptr<const SharedUnitTables> shared) {
        const auto* tables = &shared->tables();
        return Result::success(std::shared_ptr<const units::UnitTables>(std::move(shared), tables));
    };
    if (state.from_shared)
        if (auto shared = state.shared.lock()) return shared_rows(std::move(shared)); // still the load's own: nothing is read
    const core::gc_load::Scope scope("prep.resolver_inputs.profiles.unit_tables");
    if (state.from_shared) {
        auto made = prepare_shared_unit_tables(*state.files, p.catalog, p.plan);
        if (!made) return Result::failure(made.error());
        return shared_rows(std::move(made).value());
    }
    auto request = unit_table_request(p, *state.files);
    request.cancel = &stop;
    auto loaded = units::load_unit_tables(request);
    if (!loaded) return Result::failure(loaded.error());
    return Result::success(std::make_shared<const units::UnitTables>(std::move(loaded).value()));
}
// `owner` holds `filesystem`; without it nothing can be read later, so everything is prepared here.
core::Result<void> load_inputs(Prepared& p, const vfs::Vfs& filesystem, const std::shared_ptr<const SharedUnitTables>& shared,
    const std::shared_ptr<const vfs::Vfs>& owner, const bool saved) {
    if (p.plan.type_bindings().empty()) return fail<void>("missing bound types");
    const auto input = unit_table_request(p, filesystem);
    std::optional<core::gc_load::Scope> step(std::in_place, "prep.resolver_inputs.load_unit_tables"); // ends at once when the shared load answers
    // The shared load answers for this step when every type the type loop below reads was part of its request: the flags
    // the loop reads (targeting, unit_ai, selectable) and the category enum come out the same as in an own load of these
    // types (other fields of a row, such as its index into the load's tables, are not read here). The coverage is checked
    // inside the type loop, as each name resolves, so a name is resolved once; the first resolvable type the shared load
    // does not cover abandons that pass and the step loads for itself and runs the pass again.
    bool shared_hit = shared != nullptr && shared->built_for(filesystem, p.catalog); // made from these files and this catalog
    std::optional<units::UnitTables> own_tables;
    std::map<std::string, Fixed> bounty_defaults;
    bool bounty_loaded = false;
    // One pass over the types with `tables`; with `coverage` set it returns false at the first uncovered resolvable type.
    const auto derive = [&](const units::UnitTables& tables, const SharedUnitTables* coverage) -> core::Result<bool> {
    p.bits = tables.categories;
    step.emplace("prep.resolver_inputs.game_constants");
    if (p.bits.empty()) return fail<bool>("missing dynamic category enum");
    for (const auto& row : p.bits) p.host.setup.content.categories.emplace(key(row.name), static_cast<std::uint64_t>(row.value));
    // WAR-U05: Default_Bounty_By_Category_SP rows, matched by category name.
    if (!bounty_loaded) {
        auto constants = data::load_document(filesystem, "Data/XML/GameConstants.xml"); if (!constants) return core::Result<bool>::failure(constants.error());
        auto companies = company_return_rules(constants.value().root, p.catalog, p.plan);
        if (!companies) return core::Result<bool>::failure(companies.error());
        p.companies = std::move(companies).value();
        for (const auto& child : constants.value().root.children) {
            if (key(child.name) != "DEFAULT_BOUNTY_BY_CATEGORY_SP") continue;
            data::tag_trace::used(child);
            const auto comma = child.raw_text.find(',');
            if (comma == std::string::npos) return fail<bool>("malformed default bounty row");
            const auto value = data::retail::leading_number(child.raw_text.substr(comma + 1));
            if (!value) return fail<bool>("malformed default bounty value");
            auto& slot = bounty_defaults[key(child.raw_text.substr(0, comma))]; slot = value->value;
        }
        bounty_loaded = true;
    }
    step.emplace("prep.resolver_inputs.type_loop");
    StockNameSkips skips;
    for (const auto& type : p.types.types) {
        auto resolved = resolve_stock_name(p.catalog, type.name, data::Category::game_object, "auto-resolve type", skips);
        if (!resolved) return core::Result<bool>::failure(resolved.error());
        if (!resolved.value()) continue;
        if (coverage && !coverage->covers(type.name)) return core::Result<bool>::success(false);
        const auto& effective = *resolved.value();
        script::foc::AiType ai; ai.name = key(type.name); ai.type_id = assets::object_type_crc(type.name);
        const auto* tactical_type = tables.find(type.name);
        if (!tactical_type) return fail<bool>("auto-resolve type lacks tactical behavior flags");
        ai.targeting = tactical_type->targeting; ai.unit_ai = tactical_type->unit_ai;
        ai.selectable = tactical_type->selectable; // WSU-21: Is_Selectable answers the type's SELECTABLE behaviour here too
        p.host.setup.content.types.push_back(ai);
        const auto text = [&](std::string_view tag) {
            const auto* value = effective.value(tag); if (!value) return std::string{}; data::tag_trace::used(value->value); return key(value->value.raw_text);
        };
        p.movement_class[key(type.name)] = text("MovementClass");
        {
            // WAR-U05: the authored override wins when it is not negative; otherwise the largest
            // default among the type's categories, never below zero.
            Fixed value = Fixed::from_integer(-1).value(); bool overridden = false;
            if (const auto* node = effective.value("Override_Bounty_SP")) {
                data::tag_trace::used(node->value);
                if (const auto number = data::retail::leading_number(node->value.raw_text)) { value = number->value; overridden = value.raw() >= 0; }
            }
            if (!overridden) {
                value = Fixed{};
                std::string category;
                const auto flush = [&]() { const auto row = bounty_defaults.find(key(category)); if (row != bounty_defaults.end()) value = std::max(value, row->second); category.clear(); };
                for (const char c : text("CategoryMask")) { if (c == '|' || c == ',' || core::ascii_space(static_cast<unsigned char>(c))) { if (!category.empty()) flush(); } else category.push_back(c); }
                if (!category.empty()) flush();
            }
            p.bounty[key(type.name)] = value;
        }
        const auto immune = text("Immune_To_Damage"); if (data::retail::boolean(immune).value_or(false)) p.immune.insert(key(type.name));
        if (const auto* abilities = effective.value("Abilities")) {
            // WAR-86/WAR-U04: a damage-triggered handler is an explicit diagnostic unless its kind is
            // sourced as inert for an auto-resolve request (WAR-126).
            if (has_unqualified_damage_handler(abilities->value)) p.unqualified.insert(key(type.name));
        }
    }
    return core::Result<bool>::success(true);
    };
    bool derived = false;
    if (shared_hit) {
        auto pass = derive(shared->tables(), shared.get());
        if (!pass) return core::Result<void>::failure(pass.error());
        derived = pass.value();
        if (!derived) { // abandon the partial pass: the own load answers for every type
            shared_hit = false;
            // Everything the pass wrote, the category enum included: the own pass must not keep a row of the shared one.
            p.bits.clear(); p.host.setup.content.categories.clear();
            p.host.setup.content.types.clear(); p.movement_class.clear(); p.bounty.clear(); p.immune.clear(); p.unqualified.clear();
        }
    }
    if (!shared_hit) {
        step.emplace("prep.resolver_inputs.load_unit_tables");
        std::optional<core::load_profile::Recording> profile;
        auto* const prior_recording = core::load_profile::active;
        if (resolver_profile_requested()) { profile.emplace(); core::load_profile::active = &*profile; }
        auto loaded_tables = units::load_unit_tables(input);
        core::load_profile::active = prior_recording;
        if (core::gc_load::trace.active() && loaded_tables) {
            const std::string prefix(resolver_scope);
            core::gc_load::trace.mark(prefix + ".unit_tables.requested_types=" + std::to_string(input.types.size())
                + ".units=" + std::to_string(loaded_tables.value().units.size()) + ".projectiles=" + std::to_string(loaded_tables.value().projectiles.size())
                + ".notes=" + std::to_string(loaded_tables.value().notes.size()) + ".unresolved=" + std::to_string(loaded_tables.value().unresolved.size()));
            if (profile) mark_profile(*profile, prefix + ".unit_tables");
        }
        if (!loaded_tables) return core::Result<void>::failure(loaded_tables.error());
        own_tables.emplace(std::move(loaded_tables).value());
        auto pass = derive(*own_tables, nullptr);
        if (!pass) return core::Result<void>::failure(pass.error());
    }
    if (core::gc_load::trace.active()) core::gc_load::trace.mark(std::string(resolver_scope) + ".unit_tables.shared=" + (shared_hit ? "hit" : "own"));
    for (const auto& type : p.host.setup.content.types) { p.host.types.emplace(type.type_id, &type); p.host.types_by_name.emplace(type.name, &type); }
    // Only solo games can switch solvers during play. One that starts with the original rules reads the settings file
    // (its identity and its own notes) and prepares nothing else (#14030).
    const bool modern = p.plan.galaxy().auto_resolve_selection.solver == sim::galactic::AutoResolveSolverId::modern;
    if (modern || p.plan.mode() != CampaignSetupMode::multiplayer) {
        step.emplace("prep.resolver_inputs.settings");
        p.settings = read_auto_resolve_settings(filesystem);
        if (p.plan.mode() == CampaignSetupMode::multiplayer &&
            p.plan.galaxy().auto_resolve_selection.fingerprint != auto_resolve_file_fingerprint(p.settings))
            return fail<void>("auto_resolve_fingerprint_mismatch: RevisedAutoResolve.xml changed during preparation");
        auto& state = *p.profiles;
        state.deferred = owner && owner.get() == &filesystem;
        if (state.deferred) {
            state.files = owner;
            state.from_shared = shared_hit;
            if (shared_hit) state.shared = shared;
        } else if (shared_hit) state.tables = std::shared_ptr<const units::UnitTables>(shared, &shared->tables());
        if (!shared_hit && (modern || saved || !state.deferred))
            state.tables = std::make_shared<const units::UnitTables>(std::move(*own_tables));
        if (modern || !state.deferred) {
            step.emplace("prep.resolver_inputs.difficulty");
            state.difficulty = skirmish::load_difficulty_table(filesystem);
            state.difficulty_read = true;
        }
        if (!state.deferred) {
            state.land_source.emplace(load_auto_resolve_land_source(filesystem, p.catalog, p.types,
                auto_resolve_land_types(p.catalog, p.types), p.immune, p.settings.land_rules));
            if (modern) state.ground = read_ground_maps(filesystem, p.catalog, p.data, p.plan, sim::InlineExecutor{}, nullptr);
        }
    }
    step.emplace("prep.resolver_inputs.lua_modules");
    // ML-31/ML-38/L-03a: the contrast scripts `require` over the whole mounted library, and a mod's own copies of the
    // base scripts name library modules of their own, so the manifest holds every module of the directories the
    // contrast scheduler searches, not a fixed list.
    auto modules = script::foc::tactical_ai_detail::read_contrast_modules(filesystem);
    if (!modules) return core::Result<void>::failure(modules.error());
    step.emplace("prep.resolver_inputs.load_contrast");
    // Owner rule 2026-12-08: a library that cannot load is a script fault, which retail reports and goes on without; only a refusal
    // of the host itself ends the preparation. The contrast the loader set before the fault stays, else the list is empty.
    auto contrast = script::foc::tactical_ai_detail::load_contrast(p.host, modules.value(), &p.script_notes); if (!contrast) return contrast;
    for (const auto category : p.host.contrast_order) for (const auto& bit : p.bits) if (static_cast<std::uint64_t>(bit.value) == category) {
        // WAR-21: the authored ground enemy contrast entries are classified by their combat categories.
        const auto name = key(bit.name); p.contrast.push_back({bit.name, name == "INFANTRY" || name == "VEHICLE" || name == "AIR" || name == "STRUCTURE" || name == "LANDHERO"}); break;
    }
    // A library that loaded and set nothing keeps its refusal (retail's auto-resolve on an empty list is unverified); a library
    // that faulted left the list empty on purpose, and a fight then has no contrast terms.
    if (p.contrast.empty() && p.script_notes.empty()) return fail<void>("empty authored contrast list");
    step.emplace("prep.resolver_inputs.terrain");
    auto terrain = data::load_document(filesystem, "Data/XML/AITerrainEffectiveness.xml"); if (!terrain) return core::Result<void>::failure(terrain.error());
    for (const auto& row : terrain.value().root.children) for (const auto& cell : row.children) {
        data::tag_trace::used(cell);
        p.terrain[key(row.name)][key(cell.name)] = terrain_effectiveness(cell.raw_text);
    }
    step.emplace("prep.resolver_inputs.planets");
    for (const auto& location : p.plan.locations()) if (location.planet) {
        p.planet_types.emplace(location.planet->id, location.original_type);
        auto effective = p.catalog.resolve(location.original_type, data::Category::game_object);
        // CGS-22: a planet type with no loadable base was skipped (and noted once) by space-entry preparation.
        if (!effective && stock_name_skippable(effective.error())) continue;
        if (!effective) return core::Result<void>::failure(effective.error());
        if (const auto* value = effective.value().value("Terrain")) { data::tag_trace::used(value->value); p.planet_terrain.emplace(location.planet->id, key(value->value.raw_text)); }
    }
    return core::Result<void>::success();
}
} // namespace

namespace {
// Runs the phases of `inner` until `stop` is set, then fails them: a profile build ends at its next partition.
class StoppableExecutor final : public sim::PartitionExecutor {
public:
    StoppableExecutor(const sim::PartitionExecutor& inner, const std::atomic<bool>& stop) : inner_(inner), stop_(stop) {}
    std::size_t worker_count() const noexcept override { return inner_.worker_count(); }
    core::Result<void> execute(const std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        return execute_phase({}, count, partition);
    }
    core::Result<void> execute_phase(const std::string_view phase, const std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        auto done = inner_.execute_phase(phase, count, [&](const std::size_t part) { if (!stop_.load()) partition(part); });
        if (done && stop_.load()) return fail<void>("stopped");
        return done;
    }
private:
    const sim::PartitionExecutor& inner_;
    const std::atomic<bool>& stop_;
};
} // namespace

// The session-independent half of the auto-resolver (everything but the census originals, the time provider and the
// checkpoint closures): built once, immutable afterwards, shared by every adapter set of one prepared campaign.
class AutoResolverInputs final {
public:
    // What the inputs were built from: a later use with other files, catalog, data, types or plan is refused (the inputs
    // would answer for a campaign they were not built for). The files are compared by identity: the address of the Vfs
    // object and the mount's own token (an attachment of the mount, held alive here), so a later Vfs allocated at a freed
    // one's address is a different mount and is refused. The address is never dereferenced. A Vfs with no mount behind it (a
    // moved-from object; a live session never holds one) gets a fresh token on every call, so inputs built from it are always refused.
    struct MountToken final {};
    struct Origin final {
        const vfs::Vfs* files{};
        std::shared_ptr<const void> mount;
        std::uint64_t catalog_generation{};
        std::array<std::uint8_t, 32> plan_identity{};
        std::string campaign;
        std::size_t type_bindings{}, galactic_types{}, data_inputs{};
        bool operator==(const Origin&) const = default;
    };
    [[nodiscard]] static Origin origin_of(const vfs::Vfs& files, const data::Catalog& catalog, const data::galactic::GalacticData& data,
        const units::GalacticTypeTable& types, const CampaignSetupPlan& plan) {
        return {&files, files.attachment<MountToken>(), catalog.generation(), plan.galaxy().content_identity, std::string(plan.campaign_name()),
            plan.type_bindings().size(), types.types.size(), data.inputs.size()};
    }
    explicit AutoResolverInputs(const CampaignSetupPlan& plan) : prepared(plan) {}
    Prepared prepared;
    Origin origin;
    ~AutoResolverInputs() { stop.store(true); }
    mutable std::atomic<bool> stop{}; // set only on the way out, when nobody else can ask for the profiles
    // The work reads `prepared`, so it is declared last: the future is destroyed first and waits for it.
    mutable std::mutex background_mutex;
    mutable std::future<void> background;
};
const std::vector<std::string>& auto_resolver_script_notes(const AutoResolverInputs& inputs) noexcept { return inputs.prepared.script_notes; }
namespace {
using LandSource = core::Result<std::shared_ptr<AutoResolveProfileSource>>;
void bind_player_factions(const Prepared& prepared, AutoResolveProfiles& set) {
    for (const auto& binding : prepared.plan.player_bindings())
        set.player_factions.emplace_back(binding.player.player_id, assets::object_type_crc(binding.faction));
}
// The land types are picked on the workers. Their load is one thread's work.
LandSource load_land_source(const AutoResolverInputs& inputs, std::vector<std::string> types) {
    const auto& prepared = inputs.prepared;
    try {
        return load_auto_resolve_land_source(*prepared.profiles->files, prepared.catalog, prepared.types, std::move(types),
            prepared.immune, prepared.settings.land_rules, &inputs.stop);
    } catch (const std::exception& error) {
        return fail<std::shared_ptr<AutoResolveProfileSource>>(error.what());
    }
}
std::vector<std::string> pick_land_types(const AutoResolverInputs& inputs, const sim::PartitionExecutor& pool) {
    const StoppableExecutor stoppable(pool, inputs.stop);
    return auto_resolve_land_types(inputs.prepared.catalog, inputs.prepared.types, &stoppable, &inputs.stop);
}
// The space side alone. A space battle never waits for the land load.
void build_space_profiles(const AutoResolverInputs& inputs, const sim::PartitionExecutor* executor) {
    const auto& prepared = inputs.prepared;
    auto& profiles = *prepared.profiles;
    if (profiles.ready.load(std::memory_order_acquire)) return;
    const std::lock_guard lock(profiles.mutex);
    if (profiles.ready.load(std::memory_order_relaxed) || (!profiles.tables && !profiles.deferred)) return;
    const auto stopped = [&] { return inputs.stop.load(); };
    const sim::InlineExecutor inline_executor;
    std::vector<core::LoadNote> notes;
    std::shared_ptr<AutoResolveProfileSource> source;
    const auto attempt = [&](const sim::PartitionExecutor& pool) {
        const StoppableExecutor stoppable(pool, inputs.stop);
        try {
            if (!source) {
                auto tables = profile_tables(prepared, inputs.stop);
                if (!tables) return core::Result<AutoResolveProfiles>::failure(tables.error());
                if (stopped()) return fail<AutoResolveProfiles>("stopped");
                const core::gc_load::Scope scope("prep.resolver_inputs.profiles");
                auto taken = prepare_auto_resolve_profiles(*tables.value(), prepared.types, prepared.immune,
                    prepared.settings.profile_rules, &stoppable);
                if (stopped()) return fail<AutoResolveProfiles>("stopped");
                read_auto_resolve_sizes(*taken, prepared.catalog);
                source = std::move(taken);
            }
            const core::gc_load::Scope scope("prep.resolver_inputs.profiles.build");
            return build_auto_resolve_profiles(*source, stoppable, &notes);
        } catch (const std::exception& error) {
            return fail<AutoResolveProfiles>(error.what());
        }
    };
    auto built = attempt(executor ? *executor : inline_executor);
    // Only the executor can fail: the calling thread then builds them.
    if (!built && !stopped()) {
        notes.clear();
        built = attempt(inline_executor);
    }
    if (stopped()) return; // the inputs are going away: nothing is kept
    if (!built) notes.push_back(missing_profiles_note("auto-resolve profiles", built.error().message));
    if (built) {
        const auto categories = built.value().categories;
        // The notes about corrections name a type neither side has, so they wait for the land side.
        if (prepared.settings.corrections) profiles.raw = built.value();
        profiles.built = apply_auto_resolve_settings(prepared.settings, std::move(built).value(), categories).profiles;
        bind_player_factions(prepared, profiles.built);
    }
    profiles.space_notes = std::move(notes);
    profiles.tables.reset();
    profiles.ready.store(true, std::memory_order_release);
}
// The land side, after the space side: the two take their locks in this order only. `beside` loads the source on a thread.
void build_land_profiles(const AutoResolverInputs& inputs, const sim::PartitionExecutor* executor, std::future<LandSource> beside) {
    build_space_profiles(inputs, executor);
    const auto& prepared = inputs.prepared;
    auto& profiles = *prepared.profiles;
    if (profiles.land_ready.load(std::memory_order_acquire)) return;
    const std::lock_guard lock(profiles.land_mutex);
    if (profiles.land_ready.load(std::memory_order_relaxed) || !profiles.ready.load(std::memory_order_acquire)) return;
    const auto stopped = [&] { return inputs.stop.load(); };
    const sim::InlineExecutor inline_executor;
    std::optional<LandSource> land_source = profiles.land_source;
    if (beside.valid()) land_source.emplace(beside.get());
    else if (!land_source) land_source.emplace(load_land_source(inputs, pick_land_types(inputs, executor ? *executor : inline_executor)));
    if (stopped()) return;
    std::vector<core::LoadNote> land_notes;
    const auto attempt = [&](const sim::PartitionExecutor& pool) {
        if (!*land_source) return core::Result<AutoResolveProfiles>::failure(land_source->error());
        const StoppableExecutor stoppable(pool, inputs.stop);
        const core::gc_load::Scope scope("prep.resolver_inputs.land_profiles.build");
        try {
            return build_auto_resolve_profiles(*land_source->value(), stoppable, &land_notes);
        } catch (const std::exception& error) {
            return fail<AutoResolveProfiles>(error.what());
        }
    };
    auto land = attempt(executor ? *executor : inline_executor);
    if (!land && *land_source && !stopped()) {
        land_notes.clear();
        land = attempt(inline_executor);
    }
    if (stopped()) return;
    if (profiles.files) {
        auto ground = read_ground_maps(*profiles.files, prepared.catalog, prepared.data, prepared.plan,
            executor ? *executor : inline_executor, &inputs.stop);
        if (stopped()) return;
        profiles.ground = std::move(ground);
    }
    if (!land) land_notes.push_back(missing_profiles_note("auto-resolve land profiles", land.error().message));
    auto notes = std::move(profiles.space_notes);
    notes.insert(notes.end(), std::make_move_iterator(land_notes.begin()), std::make_move_iterator(land_notes.end()));
    auto settings_notes = prepared.settings.notes;
    if (prepared.settings.corrections && profiles.raw) {
        const auto categories = profiles.raw->categories;
        settings_notes = apply_auto_resolve_settings(prepared.settings, std::move(*profiles.raw), categories,
            land ? land.value() : AutoResolveProfiles{}).notes;
        profiles.raw.reset();
    }
    if (land) {
        const auto categories = land.value().categories;
        profiles.land = apply_auto_resolve_settings(prepared.settings, {}, categories, std::move(land).value()).land_profiles;
        bind_player_factions(prepared, profiles.land);
    }
    notes.insert(notes.end(), settings_notes.begin(), settings_notes.end());
    profiles.notes = std::move(notes);
    profiles.land_source.reset();
    profiles.land_ready.store(true, std::memory_order_release);
}
} // namespace
const AutoResolveProfiles& auto_resolver_profiles(const AutoResolverInputs& inputs, const sim::PartitionExecutor* executor) {
    build_space_profiles(inputs, executor);
    return inputs.prepared.profiles->built;
}
const AutoResolveProfiles& auto_resolver_land_profiles(const AutoResolverInputs& inputs, const sim::PartitionExecutor* executor) {
    auto& profiles = *inputs.prepared.profiles;
    if (profiles.land_ready.load(std::memory_order_acquire)) return profiles.land;
    std::future<LandSource> beside; // waits for its thread when it goes out of scope; the stop flag ends the load
    // With workers the land load runs beside the space build, else after it. A build that is already running keeps its own.
    if (executor && executor->worker_count() > 1 && !data::tag_trace::enabled() && profiles.deferred
        && !profiles.ready.load(std::memory_order_acquire)) {
        auto types = pick_land_types(inputs, *executor);
        if (inputs.stop.load()) return profiles.land;
        beside = core::run_beside([&inputs, types = std::move(types)]() mutable { return load_land_source(inputs, std::move(types)); });
    }
    build_land_profiles(inputs, executor, std::move(beside));
    return profiles.land;
}
const std::map<std::string, AutoResolveGround>& auto_resolver_ground(const AutoResolverInputs& inputs, const sim::PartitionExecutor* executor) {
    static_cast<void>(auto_resolver_land_profiles(inputs, executor));
    return inputs.prepared.profiles->ground;
}
bool auto_resolver_profiles_ready(const AutoResolverInputs& inputs) noexcept {
    return inputs.prepared.profiles->land_ready.load(std::memory_order_acquire);
}
void release_auto_resolver_tables(const AutoResolverInputs& inputs) {
    auto& profiles = *inputs.prepared.profiles;
    if (!profiles.deferred || profiles.ready.load(std::memory_order_acquire)) return;
    const std::lock_guard lock(profiles.mutex);
    profiles.tables.reset();
}
void begin_auto_resolver_profiles(const AutoResolverInputs& inputs) {
    // A tag recording is process-wide: the first battle then builds the profiles on its own thread.
    if (data::tag_trace::enabled()) return;
    const std::lock_guard lock(inputs.background_mutex);
    if (inputs.background.valid()) return;
    // One thread: the campaign keeps its workers. A battle that comes first waits in auto_resolver_profiles.
    inputs.background = core::run_beside([&inputs] {
        try { static_cast<void>(auto_resolver_land_profiles(inputs)); } // space first, and published before land starts
        catch (...) {} // the battle that needs them builds them again and meets the error itself
    });
}
std::uint64_t auto_resolver_file_fingerprint(const AutoResolverInputs& inputs) {
    return auto_resolve_file_fingerprint(inputs.prepared.settings);
}
const std::vector<core::LoadNote>& auto_resolver_settings_notes(const AutoResolverInputs& inputs) {
    return inputs.prepared.settings.notes;
}
const std::vector<core::LoadNote>& auto_resolver_load_notes(const AutoResolverInputs& inputs) {
    static_cast<void>(auto_resolver_land_profiles(inputs));
    return inputs.prepared.profiles->notes;
}
AutoResolveDifficulty auto_resolver_difficulty(const AutoResolverInputs& inputs,
    const std::array<AutoResolveDifficultySeat, 2>& seats, const sim::tactical::AiLevel level, const bool enabled) {
    const Prepared& p = inputs.prepared;
    AutoResolveDifficulty out;
    out.enabled = enabled;
    const auto* campaign = p.data.campaign(p.plan.campaign_name());
    auto& state = *p.profiles;
    std::call_once(state.difficulty_once, [&] {
        if (state.difficulty_read || !state.deferred) return;
        const core::gc_load::Scope scope("prep.resolver_inputs.difficulty");
        state.difficulty = skirmish::load_difficulty_table(*state.files);
    });
    if (!state.difficulty || !campaign) return out;
    for (std::size_t side = 0; side < seats.size(); ++side) {
        const auto binding = std::find_if(p.plan.player_bindings().begin(), p.plan.player_bindings().end(),
            [&](const auto& row) { return row.player.player_id == seats[side].player; });
        if (binding == p.plan.player_bindings().end()) continue;
        const auto choice = ai_controller_choice(p.data, *campaign, p.plan.rules_flavour(), binding->faction);
        if (!choice.missing.empty()) continue;
        out.sides[side] = auto_resolve_side_difficulty(*state.difficulty, choice.type, level, seats[side].human,
            p.plan.rules_flavour() == CampaignRulesFlavour::multiplayer);
    }
    return out;
}
// Compares what load_inputs writes (and the derived type facts), field by field: keep it in step with the writes of the
// `derive` pass there. The pointer maps host.types / host.types_by_name and host.contrast_order follow from the compared
// rows and are not compared themselves; an AiType field that derive starts to write must be added below.
bool auto_resolver_inputs_equivalent(const AutoResolverInputs& left, const AutoResolverInputs& right) {
    const Prepared& a = left.prepared; const Prepared& b = right.prepared;
    const auto fixed_maps_equal = [](const std::map<std::string, Fixed>& x, const std::map<std::string, Fixed>& y) {
        return std::equal(x.begin(), x.end(), y.begin(), y.end(),
            [](const auto& l, const auto& r) { return l.first == r.first && l.second.raw() == r.second.raw(); });
    };
    // The rows the unit-table pass writes: each type's flags as the resolver reads them.
    const auto& rows_a = a.host.setup.content.types; const auto& rows_b = b.host.setup.content.types;
    if (rows_a.size() != rows_b.size()) return false;
    for (std::size_t i = 0; i < rows_a.size(); ++i)
        if (rows_a[i].type_id != rows_b[i].type_id || rows_a[i].name != rows_b[i].name || rows_a[i].targeting != rows_b[i].targeting
            || rows_a[i].unit_ai != rows_b[i].unit_ai || rows_a[i].selectable != rows_b[i].selectable) return false;
    if (a.host.setup.content.categories != b.host.setup.content.categories || a.bits != b.bits || a.contrast != b.contrast
        || a.script_notes != b.script_notes) return false;
    if (a.companies != b.companies) return false;
    if (a.movement_class != b.movement_class || a.immune != b.immune || a.unqualified != b.unqualified) return false;
    if (a.settings.fingerprint != b.settings.fingerprint || a.settings.text_keys != b.settings.text_keys
        || auto_resolver_profiles(left) != auto_resolver_profiles(right)
        || auto_resolver_land_profiles(left) != auto_resolver_land_profiles(right)
        || a.profiles->ground != b.profiles->ground || a.profiles->notes != b.profiles->notes) return false;
    if (a.planet_types != b.planet_types || a.planet_terrain != b.planet_terrain || !fixed_maps_equal(a.bounty, b.bounty)) return false;
    if (a.terrain.size() != b.terrain.size()) return false;
    for (auto x = a.terrain.begin(), y = b.terrain.begin(); x != a.terrain.end(); ++x, ++y)
        if (x->first != y->first || !fixed_maps_equal(x->second, y->second)) return false;
    if (a.type_facts.size() != b.type_facts.size()) return false;
    for (const auto& [id, fact] : a.type_facts) {
        const auto other = b.type_facts.find(id);
        if (other == b.type_facts.end() || fact.bound != other->second.bound || fact.combatant != other->second.combatant
            || fact.stays_in_transport != other->second.stays_in_transport || fact.ai_power.raw() != other->second.ai_power.raw()
            || fact.kind != other->second.kind) return false;
    }
    return true;
}
namespace {
core::Result<std::shared_ptr<const AutoResolverInputs>> build_auto_resolver_inputs(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const CampaignSetupPlan& plan, const std::shared_ptr<const SharedUnitTables>& shared = {},
    const std::shared_ptr<const vfs::Vfs>& owner = {}, const bool saved = false) {
    using Result = core::Result<std::shared_ptr<const AutoResolverInputs>>;
    std::optional<core::gc_load::Scope> phase(std::in_place, "prep.resolver_inputs.copy_inputs");
    auto inputs = std::make_shared<AutoResolverInputs>(plan);
    auto* const p = &inputs->prepared; p->catalog = catalog; p->data = data; p->types = types;
    inputs->origin = AutoResolverInputs::origin_of(filesystem, catalog, data, types, plan);
    if (core::gc_load::trace.active())
        core::gc_load::trace.mark(std::string(resolver_scope) + ".inputs.galactic_types=" + std::to_string(types.types.size())
            + ".type_bindings=" + std::to_string(plan.type_bindings().size())
            + ".catalog_definitions=" + std::to_string(catalog.definitions().size()));
    phase.emplace("prep.resolver_inputs.rules_relations");
    auto rules = auto_resolve_round_rules(data); if (!rules) return Result::failure(rules.error()); p->rules = rules.value();
    // WGM-44 / WAR-01: MP arbitration has no auto-resolve display countdown.
    if (plan.mode() == CampaignSetupMode::multiplayer) p->rules.display_seconds = Fixed{};
    // The galactic loader supplies EAR-61's zero for an omitted tag; a hand-built table without the row reads the same.
    for (const auto& [tag, target] : std::initializer_list<std::pair<std::string_view, Fixed*>>{{"Overrun_Auto_Resolve_Multiple", &p->overrun_multiple},
             {"Space_Auto_Resolve_Delay_Seconds", &p->space_delay}, {"Land_Auto_Resolve_Delay_Seconds", &p->land_delay}}) {
        const auto* authored = data.constant(tag);
        if (!authored) continue;
        if (!authored->number) return fail<std::shared_ptr<const AutoResolverInputs>>("malformed auto-resolve constant: " + std::string(tag));
        *target = *authored->number;
    }
    auto relations = prepare_initial_campaign_relations(data, plan.player_bindings());
    if (!relations) return Result::failure(relations.error());
    p->relations = std::move(relations).value().placement;
    phase.reset();
    if (auto loaded = load_inputs(*p, filesystem, shared, owner, saved); !loaded) return Result::failure(loaded.error());
    phase.emplace("prep.resolver_inputs.derive_type_facts");
    derive_type_facts(*p);
    phase.reset();
    if (core::gc_load::trace.active() && core::gc_load::detail.load(std::memory_order_relaxed)) {
        // What a restore closure keeps alive with the inputs: a lower bound of the listed storage (the catalog is shared).
        diagnostics::GcMemory memory;
        memory.row("inputs", p->types, p->data, p->host.setup.content.types, p->bits, p->contrast, p->terrain, p->movement_class,
            p->planet_types, p->planet_terrain, p->immune, p->unqualified, p->bounty, p->relations, p->type_facts);
        core::gc_load::trace.mark(std::string(resolver_scope) + ".retained_lower_bound_bytes=" + std::to_string(memory.rows["inputs"]));
    }
    return Result::success(std::move(inputs));
}
} // namespace

core::Result<std::shared_ptr<const AutoResolverInputs>> prepare_auto_resolver_inputs(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const CampaignSetupPlan& plan, std::shared_ptr<const SharedUnitTables> shared,
    std::shared_ptr<const vfs::Vfs> owner, const bool saved) {
    return build_auto_resolver_inputs(filesystem, catalog, data, types, plan, shared, owner, saved);
}

namespace {
// WAR-05: each side's overrun power, the raw galactic AI_Combat_Power (WAR-19); WAR-04: whether a named hero of that side
// would block an overrun in which it is the weaker side.
struct OverrunFacts {
    Fixed invader_power{}, defender_power{};
    bool invader_hero{}, defender_hero{};
};
core::Result<OverrunFacts> overrun_facts(const Prepared& p, const ConflictRecord& conflict, const AutoResolveRoster& roster) {
    std::map<sim::EntityId, const AutoResolveObject*> objects;
    for (const auto& object : roster.objects) objects.emplace(object.id, &object);
    const auto type_of = [&](const std::string& name) -> core::Result<const units::GalacticType*> {
        const auto* type = p.types.find(name);
        if (!type) return fail<const units::GalacticType*>("overrun power type is not in the type table: " + name);
        return core::Result<const units::GalacticType*>::success(type);
    };
    const auto object_of = [&](sim::EntityId id) -> core::Result<const AutoResolveObject*> {
        const auto found = objects.find(id);
        if (found == objects.end()) return fail<const AutoResolveObject*>("overrun roster object is missing");
        return core::Result<const AutoResolveObject*>::success(found->second);
    };
    OverrunFacts out;
    const auto add = [&](gc::PlayerId owner, Fixed value) -> core::Result<void> {
        if (owner != conflict.invader && owner != conflict.defender) return core::Result<void>::success();
        auto& total = owner == conflict.invader ? out.invader_power : out.defender_power;
        auto sum = sim::math::add(total, value); if (!sum) return core::Result<void>::failure(sum.error());
        total = sum.value(); return core::Result<void>::success();
    };
    const auto power = [&](const std::string& name) -> core::Result<Fixed> {
        auto type = type_of(name); if (!type) return core::Result<Fixed>::failure(type.error());
        return core::Result<Fixed>::success(type.value()->ai_combat_power.value_or(Fixed{}));
    };
    // A named hero is the object itself or anything it carries (transport cargo, fleet members), at any depth.
    // `land_only` keeps the heroes that can fight on land (WAR-04's invader orbit rule).
    std::function<core::Result<bool>(const AutoResolveObject&, bool, unsigned)> hero;
    hero = [&](const AutoResolveObject& object, bool land_only, unsigned depth) -> core::Result<bool> {
        if (depth > 32) return fail<bool>("cyclic overrun roster contents");
        auto type = type_of(object.current_type); if (!type) return core::Result<bool>::failure(type.error());
        if (type.value()->named_hero.value_or(false) && (!land_only || object.land_capable)) return core::Result<bool>::success(true);
        for (const auto* children : {&object.contents, &object.fleet_members}) for (const auto id : *children) {
            auto child = object_of(id); if (!child) return core::Result<bool>::failure(child.error());
            auto found = hero(*child.value(), land_only, depth + 1); if (!found) return found;
            if (found.value()) return found;
        }
        return core::Result<bool>::success(false);
    };
    const auto mark_hero = [&](gc::PlayerId owner) { (owner == conflict.invader ? out.invader_hero : out.defender_hero) = true; };
    const bool land = conflict.layer == BattleLayer::land;
    // Space: every orbit fleet's members (a squadron by its own type, transports included). Land: only the invader's
    // orbit fleets (its transports in orbit) count, and only an invader hero there that can fight on land blocks.
    for (const auto& entry : roster.fleets) {
        const auto owner = entry.fleet.owner;
        if (land && owner != conflict.invader) continue;
        for (const auto& member : entry.fleet.members) {
            auto object = object_of(member.id); if (!object) return core::Result<OverrunFacts>::failure(object.error());
            auto value = power(object.value()->current_type); if (!value) return core::Result<OverrunFacts>::failure(value.error());
            if (auto added = add(owner, value.value()); !added) return core::Result<OverrunFacts>::failure(added.error());
            auto found = hero(*object.value(), land, 0); if (!found) return core::Result<OverrunFacts>::failure(found.error());
            if (found.value()) mark_hero(owner);
        }
    }
    if (!land) {
        // The defender adds its current starbase's base type when the starbase level is not 0.
        if (conflict.station_level != 0 && !roster.planet.base_type.empty()) {
            auto value = power(roster.planet.base_type); if (!value) return core::Result<OverrunFacts>::failure(value.error());
            if (auto added = add(conflict.defender, value.value()); !added) return core::Result<OverrunFacts>::failure(added.error());
        }
        return core::Result<OverrunFacts>::success(out);
    }
    // Land: each side's landed transports (a transport carrying a company counts the company's power), and their heroes.
    for (const auto id : roster.planet.landed) {
        auto object = object_of(id); if (!object) return core::Result<OverrunFacts>::failure(object.error());
        const auto& row = *object.value();
        Fixed value{};
        if (row.kind == AutoResolveObjectKind::transport && !row.contents.empty()) {
            for (const auto child_id : row.contents) {
                auto child = object_of(child_id); if (!child) return core::Result<OverrunFacts>::failure(child.error());
                auto company = power(child.value()->current_type); if (!company) return core::Result<OverrunFacts>::failure(company.error());
                auto sum = sim::math::add(value, company.value()); if (!sum) return core::Result<OverrunFacts>::failure(sum.error());
                value = sum.value();
            }
        } else {
            auto own = power(row.current_type); if (!own) return core::Result<OverrunFacts>::failure(own.error());
            value = own.value();
        }
        if (auto added = add(row.owner, value); !added) return core::Result<OverrunFacts>::failure(added.error());
        auto found = hero(row, false, 0); if (!found) return core::Result<OverrunFacts>::failure(found.error());
        if (found.value()) mark_hero(row.owner);
    }
    // The defender adds each ground special structure and the planet's persistent built tactical structures.
    for (const auto id : roster.planet.ground_specials) {
        auto object = object_of(id); if (!object) return core::Result<OverrunFacts>::failure(object.error());
        auto value = power(object.value()->current_type); if (!value) return core::Result<OverrunFacts>::failure(value.error());
        if (auto added = add(conflict.defender, value.value()); !added) return core::Result<OverrunFacts>::failure(added.error());
    }
    for (const auto& name : roster.planet.built_structures) {
        auto value = power(name); if (!value) return core::Result<OverrunFacts>::failure(value.error());
        if (auto added = add(conflict.defender, value.value()); !added) return core::Result<OverrunFacts>::failure(added.error());
    }
    return core::Result<OverrunFacts>::success(out);
}
} // namespace

namespace {
// Whether the authored relations of the two factions make them enemies, from either side. The neutral faction is nobody's.
bool hostile_factions(const Prepared& p, const std::string& a, const std::string& b) {
    const auto* first = p.data.faction(a);
    const auto* second = p.data.faction(b);
    if (!first || !second || first->is_neutral.value_or(false) || second->is_neutral.value_or(false)) return false;
    const auto names = [](const auto& list, const std::string& wanted) {
        return std::any_of(list.begin(), list.end(), [&](const auto& name) { return key(name) == key(wanted); });
    };
    return names(first->enemies, b) || names(second->enemies, a);
}

// WAR-20 names a combatant by its strongest type, which can be a member, a team or the transport. On land the company is what
// fights: the object's own original type, or the company that a transport carries. Nothing for a unit without a company.
std::optional<std::uint32_t> company_profile(const Prepared& p, const AutoResolveRoster& roster, sim::EntityId id,
    const std::function<std::optional<std::uint32_t>(std::string_view)>& profile) {
    const auto object = [&](sim::EntityId wanted) {
        const auto at = std::find_if(roster.objects.begin(), roster.objects.end(), [&](const auto& row) { return row.id == wanted; });
        return at == roster.objects.end() ? nullptr : &*at;
    };
    const auto of = [&](const AutoResolveObject* row) -> std::optional<std::uint32_t> {
        const auto* type = row ? p.types.find(row->original_type) : nullptr;
        return type && !type->company_units.empty() ? profile(type->name) : std::nullopt;
    };
    const auto* own = object(id);
    if (const auto found = of(own)) return found;
    if (own) for (const auto child : own->contents) if (const auto found = of(object(child))) return found;
    return {};
}

// #14131: a ground battle's own facts. The two rosters are already there, as gathered.
void add_land_context(const Prepared& p, const StockSpaceEntry* space, const ConflictRecord& conflict,
    const gc::GalacticSnapshot& snapshot, const AutoResolveSides& gathered, const AutoResolveRoster& roster,
    const GameSession::BattleAiTypes& switched, const std::function<std::optional<std::uint32_t>(std::string_view)>& profile,
    AutoResolveBattleContext& battle) {
    const auto& ground = ground_facts(p, conflict.map_identity);
    if (!ground.note.empty()) battle.notes.push_back("Land map not used for this battle (" + ground.note + ")");
    // LC-47: both sides fight with at most this many companies at a time, the invader also with what its landing points hold.
    const auto limit = snapshot.control() ? snapshot.control()->max_ground_forces : 0U;
    for (auto& side : battle.sides) {
        side.capacity = limit ? std::optional<Fixed>(Fixed::from_integer(limit).value()) : std::nullopt;
        side.can_retreat = false; // nobody leaves a planet while its ground is fought for
        for (const auto& entry : side.roster) if (!entry.unit.type.empty()) {
            side.first_combatant = entry.unit.id;
            break;
        }
        if (!side.roster.empty()) side.tech = side.roster.front().unit.tech;
        if (side.owner == conflict.invader) side.landing = ground.landing;
        for (auto& entry : side.roster) {
            const bool building = entry.unit.planet
                || std::find(roster.planet.ground_specials.begin(), roster.planet.ground_specials.end(), entry.unit.id)
                    != roster.planet.ground_specials.end();
            const auto* type = p.types.find(entry.unit.type);
            entry.waiting = !building;
            entry.population = building ? Fixed{} : std::max(Fixed{}, type ? type->population_value.value_or(one) : one);
            entry.can_leave = false;
        }
        if (gathered.bombing_side == side.owner && !gathered.bomber_type.empty()) {
            side.bomber = profile(gathered.bomber_type);
            if (!side.bomber) battle.notes.push_back("No land profile for the bombing run of " + gathered.bomber_type);
        }
    }
    const auto faction = [&](gc::PlayerId player) {
        const auto at = std::find_if(p.plan.player_bindings().begin(), p.plan.player_bindings().end(),
            [&](const auto& row) { return row.player.player_id == player; });
        return at == p.plan.player_bindings().end() ? std::string{} : at->faction;
    };
    const auto invader = faction(conflict.invader), defender = faction(conflict.defender);
    // WGM-202 on the ground: whoever stands on the planet and is the invader's enemy fights beside the defender. Who is the
    // defender's enemy only helps the invader, and the rest keeps out of it.
    const auto side_of = [&](const std::string& name) -> AutoResolveBattleSide* {
        const auto of = [&](gc::PlayerId owner) {
            const auto at = std::find_if(battle.sides.begin(), battle.sides.end(), [&](const auto& side) { return side.owner == owner; });
            return at == battle.sides.end() ? nullptr : &*at;
        };
        if (key(name) == key(defender)) return of(conflict.defender);
        if (key(name) == key(invader)) return of(conflict.invader);
        if (hostile_factions(p, name, invader)) return of(conflict.defender);
        return hostile_factions(p, name, defender) ? of(conflict.invader) : nullptr;
    };
    // These have no object of the campaign. The high bit keeps their numbers apart from every real one.
    auto next = std::uint64_t{1} << 63U;
    const auto stand = [&](AutoResolveBattleSide* side, const std::string& type, std::uint32_t count) {
        const auto at = profile(type);
        if (!side || !at || !count) return;
        auto& entry = side->local.emplace_back();
        entry.unit.id = next++;
        entry.unit.type = type;
        entry.unit.tech = side->tech;
        entry.profile = at;
        entry.can_leave = false;
        entry.count = count;
    };
    if (const auto* control = control_planet(snapshot, conflict.planet))
        for (const auto& built : control->built_structures)
            if (const auto* type = bound(p.plan, p.types, built.type)) stand(side_of(faction(built.owner)), type->name, 1);
    for (const auto& row : ground.natives) stand(side_of(row.faction), row.type, row.count);
    if (space) space->auto_resolve_land_difficulty(conflict, battle, switched);
}
} // namespace

core::Result<LiveConflictAdapters> make_stock_auto_resolver(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const CampaignSetupPlan& plan, std::span<const gc::CensusObject> originals, AutoResolveTimeProvider time,
    std::pair<GameSession::AutoResolveStateWriter, GameSession::AutoResolveStateReader>* checkpoint,
    std::shared_ptr<const AutoResolverInputs> prepared, std::shared_ptr<const StockSpaceEntry> space,
    AutoResolveBattleTables tables, std::shared_ptr<const AutoResolveSolver> supplied_solver,
    std::function<GameSession::BattleAiTypes()> controllers,
    std::shared_ptr<const sim::PartitionExecutor> forecast_workers) {
    if (!prepared) {
        auto built = build_auto_resolver_inputs(filesystem, catalog, data, types, plan);
        if (!built) return core::Result<LiveConflictAdapters>::failure(built.error());
        prepared = std::move(built).value();
    } else if (prepared->origin != AutoResolverInputs::origin_of(filesystem, catalog, data, types, plan)) {
        return fail<LiveConflictAdapters>("prepared resolver inputs were built for other files, catalog, data, types or plan");
    }
    // Aliases the immutable inputs: every closure below reads them, none writes them.
    const std::shared_ptr<const Prepared> p(prepared, &prepared->prepared);
    if (!tables.tuning) tables.tuning = &p->settings.rules;
    if (!tables.land_rules) tables.land_rules = &p->settings.land_battle;
    const auto originals_owned = std::make_shared<const std::vector<gc::CensusObject>>(originals.begin(), originals.end());
    if (!time) time = [](const gc::GalacticSnapshot& snapshot) {
        return Fixed::from_ratio(static_cast<std::int64_t>(snapshot.completed_tick()), gc::galactic_frames_per_second);
    };
    const auto runtime = std::make_shared<ResolveState>();
    const auto random_tick = std::make_shared<std::uint64_t>(0);
    if (checkpoint) {
        checkpoint->first = [runtime, random_tick]() -> core::Result<std::vector<std::uint8_t>> {
            try {
                gc::checkpoint_detail::Writer out;
                std::optional<std::pair<std::uint64_t, std::uint64_t>> random;
                if (runtime->random) random.emplace(*random_tick, runtime->random->draws());
                out(runtime->conflict, runtime->round, runtime->strength, runtime->roster, runtime->progress, random);
                // Appended only while a positive dialog delay is pending (never for stock data), so other saves keep their bytes.
                const bool extension = runtime->record || runtime->battle;
                if (runtime->delay) out(runtime->delay->first, runtime->delay->second);
                else if (extension) out(sim::EntityId{}, std::uint64_t{});
                if (extension) {
                    out(std::uint8_t{2}, runtime->record, runtime->battle.has_value());
                    if (runtime->battle) battle_fields(out, *runtime->battle, *runtime->strength);
                }
                return core::Result<std::vector<std::uint8_t>>::success(std::move(out.bytes));
            } catch (const gc::checkpoint_detail::Invalid& error) { return fail<std::vector<std::uint8_t>>(error.what()); }
        };
        checkpoint->second = [p, runtime, random_tick, tables](std::span<const std::uint8_t> bytes, const ConflictRecord& conflict,
            const gc::GalacticSnapshot& snapshot) -> core::Result<void> {
            try {
                ResolveState restored;
                std::optional<std::pair<std::uint64_t, std::uint64_t>> random;
                gc::checkpoint_detail::Reader in(bytes);
                in(restored.conflict, restored.round, restored.strength, restored.roster, restored.progress, random);
                if (in.remaining()) { std::pair<sim::EntityId, std::uint64_t> delay; in(delay.first, delay.second); restored.delay = delay; }
                if (in.remaining()) {
                    if (*restored.delay == std::pair<sim::EntityId, std::uint64_t>{}) restored.delay.reset();
                    std::uint8_t format{};
                    in(format);
                    if (format != 2) return fail<void>("unsupported saved auto-resolve battle version");
                    bool has_context{};
                    in(restored.record, has_context);
                    if (restored.record && (!restored.round.outcome || !valid_solver_record(*restored.record)))
                        return fail<void>("invalid saved solver record");
                    if (has_context) {
                        if (!restored.strength) return fail<void>("saved battle context without roster");
                        auto& battle = restored.battle.emplace();
                        battle_fields(in, battle, *restored.strength);
                        if (battle.conflict != restored.conflict || battle.defender >= battle.sides.size()
                            || battle.campaign_seed != p->plan.galaxy().seed)
                            return fail<void>("inconsistent saved battle context");
                        battle.tables = tables;
                    }
                }
                // The owner may still hold the previous, finished conflict: a new one is admitted before its first resolver call,
                // which starts afresh on a different id. The state is kept as saved, so the loaded game does the same.
                if (in.remaining() || (restored.delay && (restored.delay->first != conflict.id
                        || restored.delay->second > snapshot.completed_tick() + gc::galactic_max_ticks))
                    || restored.strength.has_value() != random.has_value()
                    || restored.progress.has_value() != random.has_value()
                    || (restored.conflict != 0) != random.has_value()
                    || (random && random->first > snapshot.completed_tick())
                    || (restored.progress && restored.progress->conflict != restored.conflict))
                    return fail<void>("inconsistent saved resolver owner");
                if (random) {
                    restore_auto_resolve_transport_flags(*restored.strength, restored.round, restored.roster);
                    *random_tick = random->first;
                    restored.random.emplace(p->plan.galaxy().seed, random->first, 0, random->second);
                }
                *runtime = std::move(restored);
                return core::Result<void>::success();
            } catch (const gc::checkpoint_detail::Invalid& error) { return fail<void>(error.what()); }
        };
    }
    LiveConflictAdapters result;
    result.inputs = prepared;
    result.progress = [runtime]() { return runtime->progress; };
    result.bounty_value = bounty_value_reader(p);
    result.withdraw = [runtime](sim::EntityId conflict, gc::PlayerId player) {
        if (runtime->record || runtime->conflict != conflict || !runtime->progress || !runtime->progress->initiated
            || !runtime->strength || !request_auto_resolve_retreat(runtime->round, *runtime->strength, player)) return false;
        runtime->progress->retreating_player = runtime->round.retreating_player;
        runtime->progress->withdraw_admitted = false;
        return true;
    };
    // #9636 follow-up (WAR-18): the same live gather the resolver runs at initiation, asked without starting a solve. A gather that
    // cannot be built is not a refusal here: the battle is entered as admitted and fails where it always did.
    // The same call lists the live manifest (the forces a battle entered now is staged with), from the same live set the gather reads:
    // the invader's first orbit fleet at the planet stands in for the arrival, as when the conflict is arbitrated again. A raid keeps
    // its listed invaders (the resolver gathers only those), so only the surface side is refreshed there.
    const auto manifest = [p](const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot) {
        const gc::Fleet* arrival = nullptr;
        for (const auto& fleet : snapshot.fleets()) {
            if (fleet.orbit != conflict.planet || fleet.owner != conflict.invader) continue;
            if (!arrival || std::pair(fleet.motion.orbit_entry, fleet.id) < std::pair(arrival->motion.orbit_entry, arrival->id)) arrival = &fleet;
        }
        if (!arrival) return std::vector<ConflictForce>{};
        const bool land = conflict.layer == BattleLayer::land;
        const gc::GalacticEvent event{snapshot.completed_tick(), land ? gc::GalacticEventKind::land_conflict_requested
            : gc::GalacticEventKind::movement_conflict, {}, arrival->id, 0, conflict.planet};
        auto presence = live_presence(*p, snapshot, event, nullptr);
        if (!presence) return std::vector<ConflictForce>{};
        auto forces = live_conflict_force_manifest(conflict, presence.value());
        if (conflict.raid) std::erase_if(forces, [&](const auto& force) { return force.owner == conflict.invader; });
        return forces;
    };
    result.viability = [p, originals_owned, manifest](const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot,
        const sim::PartitionExecutor&) -> core::Result<GameSession::ConflictLiveCheck> {
        GameSession::ConflictLiveCheck check;
        auto roster = collect_live_auto_resolve_roster(conflict, snapshot, p->plan, p->types, *originals_owned);
        if (!roster) return core::Result<GameSession::ConflictLiveCheck>::success(std::move(check));
        auto gathered = gather_auto_resolve_sides(conflict, roster.value(), p->types);
        if (!gathered) return core::Result<GameSession::ConflictLiveCheck>::success(std::move(check));
        check.contested = auto_resolve_sides_contested(gathered.value());
        if (!check.contested) return core::Result<GameSession::ConflictLiveCheck>::success(std::move(check));
        check.forces = manifest(conflict, snapshot);
        return core::Result<GameSession::ConflictLiveCheck>::success(std::move(check));
    };
    // The catalog is immutable. Build the name index of each side once on its first modern battle.
    struct ProfileNames {
        std::once_flag once;
        std::map<std::string, std::uint32_t> at;
    };
    const auto indices = std::make_shared<std::array<ProfileNames, 2>>(); // space, land
    const auto restrict_story = [](const ConflictRecord& conflict, const gc::AutoResolveSelection& selection,
        AutoResolveSides& gathered) {
        // WST-50: Begin never adopts orbit arrivals into a scripted battle.
        if (selection.solver == gc::AutoResolveSolverId::modern && !conflict.story_plot.empty()
            && conflict.layer == BattleLayer::space) {
            for (auto& side : gathered.sides) std::erase_if(side.combatants, [&](const auto& unit) {
                if (unit.planet) return !conflict.station;
                return std::none_of(conflict.forces.begin(), conflict.forces.end(),
                    [&](const auto& force) { return force.id == unit.id; });
            });
        }
    };
    const auto traits = [p](const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot,
        const AutoResolveSides& gathered) -> core::Result<AutoResolveRoundContext> {
        AutoResolveRoundContext context; context.terrain_known = p->planet_terrain.contains(conflict.planet);
        for (std::size_t i = 0; i < 2; ++i) {
            const auto owner = gathered.sides[i].owner;
            const auto player = std::find_if(p->plan.player_bindings().begin(), p->plan.player_bindings().end(), [&](const auto& row) { return row.player.player_id == owner; });
            if (player == p->plan.player_bindings().end()) return fail<AutoResolveRoundContext>("missing player traits");
            const auto* faction = p->data.faction(player->faction); if (!faction) return fail<AutoResolveRoundContext>("missing faction traits");
            context.players[i] = {player->active, std::any_of(snapshot.seats().begin(), snapshot.seats().end(), [&](const auto& seat) { return seat.active && seat.player == owner && seat.kind == gc::SeatKind::human; }), faction->is_playable.value_or(false)};
        }
        return core::Result<AutoResolveRoundContext>::success(context);
    };
    const auto build_context = [p, prepared, space, tables, supplied_solver, indices, manifest](
        const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot, const AutoResolveSides& gathered,
        const AutoResolveRoster& roster, const AutoResolveAttackServices& services,
        const AutoResolveRoundContext& context, const gc::AutoResolveSelection& selection,
        const GameSession::BattleAiTypes& switched, const sim::PartitionExecutor* executor,
        std::vector<ConflictForce>* forces = nullptr, const sim::PartitionExecutor* workers = nullptr) {
        AutoResolveBattleContext battle;
        battle.campaign_seed = p->plan.galaxy().seed;
        battle.conflict = conflict.id;
        battle.land = conflict.layer != BattleLayer::space;
        battle.difficulty_enabled = selection.difficulty_modifiers;
        battle.tables = tables;
        // Profiles handed in serve the kind of battle they are made for.
        const bool given = tables.profiles && tables.profiles->land == battle.land;
        if (!given) {
            battle.tables.profiles = nullptr;
            battle.tables.profile_index = {};
            if (!supplied_solver) battle.tables.profiles = battle.land
                ? &auto_resolver_land_profiles(*prepared, executor) : &auto_resolver_profiles(*prepared, executor);
        }
        auto& names = (*indices)[battle.land];
        if (!battle.tables.profile_index && battle.tables.profiles) std::call_once(names.once, [&] {
            const auto& profiles = battle.tables.profiles->types;
            for (std::size_t n = 0; n < profiles.size(); ++n)
                names.at.emplace(key(profiles[n].type), static_cast<std::uint32_t>(n));
        });
        const std::function<std::optional<std::uint32_t>(std::string_view)> profile_of = [&](std::string_view type)
            -> std::optional<std::uint32_t> {
            if (battle.tables.profile_index) return battle.tables.profile_index(type);
            const auto at = names.at.find(key(type));
            return at == names.at.end() ? std::nullopt : std::optional{at->second};
        };
        for (const auto& bit : p->bits) battle.category_bits.push_back(bit.value);
        battle.defender = gathered.sides[1].owner == conflict.defender ? 1 : 0;
        const auto prepare_side = [&](std::size_t i) {
            auto& side = battle.sides[i];
            const auto& source = gathered.sides[i];
            side.owner = source.owner;
            side.computer = context.players[i].present && !context.players[i].human;
            if (!source.combatants.empty()) side.first_combatant = source.combatants.front().id;
            for (const auto& unit : source.combatants) {
                auto& entry = side.roster.emplace_back();
                entry.unit = unit;
                // WAR-38/45/48: a company or unique hero can supply the strength type.
                // Pursuit, armament and learning follow the actual transport in orbit.
                std::string_view profile_type = unit.type;
                if (!battle.land && unit.transport_object) {
                    const auto object = std::find_if(roster.objects.begin(), roster.objects.end(),
                        [&](const auto& row) { return row.id == unit.id; });
                    if (object != roster.objects.end()) profile_type = object->current_type;
                }
                if (battle.land && !unit.type.empty()) entry.profile = company_profile(*p, roster, unit.id, profile_of);
                if (!unit.type.empty() && !entry.profile) entry.profile = profile_of(profile_type);
                if (const auto* type = p->types.find(unit.type)) {
                    if (side.computer) entry.learning_type = auto_resolve_learning_type(p->types, *type);
                }
            }
        };
        if (workers) {
            if (!workers->execute_phase("battle-forecast", battle.sides.size(), prepare_side)) {
                battle.unavailable = true;
                return battle;
            }
        } else {
            for (std::size_t i = 0; i < battle.sides.size(); ++i) prepare_side(i);
        }
        const auto passengers = [&] {
            // Fingerprint the actual hero and transport passengers, leaving the gathered fallback roster untouched.
            for (auto& side : battle.sides) for (auto& entry : side.roster) {
                if (!resolve_exchange_hero(entry.unit, services)) {
                    battle.unavailable = true;
                    battle.notes.insert(battle.land ? battle.notes.begin() : battle.notes.end(), "missing transport payload");
                }
            }
        };
        if (battle.land) {
            add_land_context(*p, space.get(), conflict, snapshot, gathered, roster, switched, profile_of, battle);
            passengers();
            if (forces) *forces = conflict.forces;
        }
        else if (space) {
            auto live = conflict;
            if (conflict.story_plot.empty()) refresh_battle_forces(live, snapshot, manifest(conflict, snapshot));
            space->auto_resolve_context(live, snapshot, battle, switched);
            passengers();
            if (forces) *forces = std::move(live.forces);
        }
        else {
            battle.unavailable = true;
            battle.notes.emplace_back("space entry rules unavailable");
        }
        return battle;
    };
    const auto cache = std::make_shared<ForecastCache>();
    const auto preview = [p, originals_owned, traits, restrict_story, build_context](
        ConflictRecord conflict, const gc::GalacticSnapshot& snapshot,
        const gc::AutoResolveSelection& rule, const GameSession::BattleAiTypes& switched,
        std::vector<ConflictForce>* forces = nullptr, const sim::PartitionExecutor* workers = nullptr) {
        prune_departed_forces(conflict, snapshot);
        auto roster = collect_live_auto_resolve_roster(conflict, snapshot, p->plan, p->types, *originals_owned);
        if (!roster) return AutoResolveBattleContext{};
        auto gathered = gather_auto_resolve_sides(conflict, roster.value(), p->types);
        if (!gathered) return AutoResolveBattleContext{};
        restrict_story(conflict, rule, gathered.value());
        if (!auto_resolve_sides_contested(gathered.value())) return AutoResolveBattleContext{};
        auto context = traits(conflict, snapshot, gathered.value());
        if (!context) return AutoResolveBattleContext{};
        return build_context(conflict, snapshot, gathered.value(), roster.value(), attacks(p, roster.value(), conflict.planet),
            context.value(), rule, switched, nullptr, forces, workers);
    };
    const auto exchange = [preview, tables, forecast_workers, p](const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot,
        const gc::AutoResolveSelection& rule, const GameSession::BattleAiTypes& switched) {
        ForecastResult forecast;
        forecast.battle = preview(conflict, snapshot, rule, switched, &forecast.forces, forecast_workers.get());
        forecast.settings_fingerprint = p->settings.fingerprint;
        if (tables.tuning) forecast.tuning = *tables.tuning;
        if (tables.profiles && tables.profiles == forecast.battle.tables.profiles) forecast.external = *tables.profiles;
        if (forecast.battle.land) for (const auto& side : forecast.battle.sides) for (const auto& entry : side.roster) {
            if (entry.unit.type.empty()) continue;
            // A company shows as itself, not as the member that lent it its strength.
            const auto* profiles = forecast.battle.tables.profiles;
            const auto& shown = profiles && entry.profile && *entry.profile < profiles->types.size()
                && !profiles->types[*entry.profile].type.empty() ? profiles->types[*entry.profile].type : entry.unit.type;
            const auto bindings = p->plan.type_bindings();
            const auto at = std::find_if(bindings.begin(), bindings.end(), [&](const auto& row) { return key(row.original_type) == key(shown); });
            if (at != bindings.end()) forecast.land_types.emplace(entry.unit.id, at->id);
        }
        forecast.solved = modern_exchange(forecast.battle);
        return forecast;
    };
    if (!supplied_solver) result.room_forecast = [exchange, controllers, p](const ConflictRecord& conflict,
        std::shared_ptr<const gc::GalacticSnapshot> snapshot, const gc::AutoResolveSelection& rule) -> std::shared_ptr<const GameSession::RoomForecast> {
        const auto switched = controllers ? controllers() : GameSession::BattleAiTypes{};
        ForecastFuture job;
        try {
            job = std::async(std::launch::async, [exchange, conflict, snapshot, rule, switched] {
                try { return exchange(conflict, *snapshot, rule, switched); }
                catch (...) { return ForecastResult{}; }
            }).share();
        } catch (...) {
            std::promise<ForecastResult> failed;
            failed.set_value({});
            job = failed.get_future().share();
        }
        return std::make_shared<const StockRoomForecast>(std::move(job), conflict, std::move(snapshot),
            std::shared_ptr<const AutoResolveSettings>(p, &p->settings));
    };
    if (!supplied_solver) result.forecast = [cache, preview, exchange, controllers, p](const ConflictRecord& conflict,
        std::shared_ptr<const gc::GalacticSnapshot> snapshot, const gc::AutoResolveSelection& rule,
        gc::PlayerId player, const ForecastTicket& clicked) -> ForecastPoll {
        const bool same = cache->conflict == conflict.id && cache->rule == rule && cache->player == player;
        if (clicked || !same || !cache->job.valid()) {
            const auto switched = controllers ? controllers() : GameSession::BattleAiTypes{};
            if (clicked && cache->conflict == conflict.id && cache->player == player && forecast_finished(cache->job)) {
                const auto& shown = cache->job.get();
                if (shown.view != clicked) return {};
                try {
                    // Difficulty is checked by the gathered context, even for an otherwise identical selection.
                    auto identity = rule;
                    identity.difficulty_modifiers = cache->rule.difficulty_modifiers;
                    if (identity == cache->rule && shown.matches(preview(conflict, *snapshot, rule, switched), p->settings))
                        return [clicked] { return clicked; };
                } catch (...) {
                    // Rebuild below. The worker publishes fallback if preparation still fails.
                }
            }
            cache->conflict = conflict.id;
            cache->rule = rule;
            cache->player = player;
            auto hidden = std::make_shared<AutoResolveForecast>();
            hidden->status = AutoResolveForecast::Status::fallback;
            try {
                cache->job = std::async(std::launch::async,
                    [exchange, conflict, snapshot, rule, player, switched, hidden, p] {
                        ForecastResult forecast;
                        try {
                            forecast = exchange(conflict, *snapshot, rule, switched);
                            forecast.view = std::make_shared<const AutoResolveForecast>(describe_forecast(forecast, player, conflict, p->settings, snapshot, snapshot));
                        } catch (...) {
                            forecast.view = hidden;
                        }
                        return forecast;
                    }).share();
            } catch (...) {
                std::promise<ForecastResult> failed;
                ForecastResult fallback;
                fallback.view = hidden;
                failed.set_value(std::move(fallback));
                cache->job = failed.get_future().share();
            }
            if (clicked) return {};
        }
        return [job = cache->job] { return forecast_finished(job) ? job.get().view : ForecastTicket{}; };
    };
    result.resolve = [p, originals_owned, runtime, time, random_tick, supplied_solver, controllers, traits, restrict_story, build_context, cache](const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot,
        const sim::PartitionExecutor& executor, const Arbitration& arbitration) -> core::Result<std::optional<AutoResolveOutcomeApplication>> {
        auto now = time(snapshot); if (!now) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(now.error());
        // WAR-06 / GFC-24: a dialog auto-resolve (not instant) waits for the layer's delay, armed at the dialog start in whole
        // galactic frames (seconds x FPS, truncated); it is due once the tick reaches start + count. Counted on the session's
        // galactic ticks, which advance under the conflict pause (GFS-U07 leaves the retail clock under pause unqualified).
        const bool dialog = arbitration.route == ConflictRoute::dialog_auto;
        const auto tick = snapshot.completed_tick();
        if (dialog && runtime->conflict != conflict.id && !(runtime->delay && runtime->delay->first == conflict.id)) {
            auto count = delay_frames(conflict.layer == BattleLayer::land ? p->land_delay : p->space_delay);
            if (!count) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(count.error());
            if (count.value()) runtime->delay.emplace(conflict.id, tick + count.value());
        }
        if (runtime->delay && runtime->delay->first == conflict.id) {
            if (tick < runtime->delay->second) return core::Result<std::optional<AutoResolveOutcomeApplication>>::success({});
            runtime->delay.reset();
        }
        // WAR-04/50: the overrun loser asks to retreat on every round call.
        const gc::PlayerId overrun_loser = arbitration.overrun == OverrunLoser::defender ? conflict.defender
            : arbitration.overrun == OverrunLoser::invader ? conflict.invader : 0;
        const auto selection = arbitration.solver_rule.value_or(p->plan.galaxy().auto_resolve_selection);
        const bool fresh = runtime->conflict != conflict.id;
        const auto refuse = [&] {
            *runtime = {};
            cache->job = {};
            core::Diagnostic changed;
            changed.code = forecast_changed.key;
            changed.message = forecast_changed.english;
            return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(std::move(changed));
        };
        if (fresh) {
            auto roster = collect_live_auto_resolve_roster(conflict, snapshot, p->plan, p->types, *originals_owned); if (!roster) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(roster.error());
            auto gathered = gather_auto_resolve_sides(conflict, roster.value(), p->types); if (!gathered) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(gathered.error());
            restrict_story(conflict, selection, gathered.value());
            if (!auto_resolve_sides_contested(gathered.value())) {
                if (arbitration.forecast) return refuse();
                return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(initiation_refused());
            }
            auto strength = auto_resolve_strength(gathered.value(), p->types, p->contrast, p->bits, executor); if (!strength) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(strength.error());
            *runtime = {}; runtime->conflict = conflict.id; runtime->roster = std::move(roster).value(); runtime->strength = std::move(strength).value();
            runtime->random.emplace(p->plan.galaxy().seed, snapshot.completed_tick(), 0);
            *random_tick = snapshot.completed_tick();
            AutoResolveProgress progress; progress.conflict = conflict.id; progress.display_seconds = p->rules.display_seconds;
            for (std::size_t i = 0; i < 2; ++i) {
                const auto& side = runtime->strength->gathered.sides[i]; progress.combatants[i].owner = side.owner;
            }
            runtime->progress = std::move(progress);
        }
        const auto& gathered = runtime->strength->gathered;
        const auto& roster = runtime->roster;
        auto player_traits = traits(conflict, snapshot, gathered);
        if (!player_traits) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(player_traits.error());
        const auto& context = player_traits.value();
        const auto services = attacks(p, roster, conflict.planet);
        const auto frame = Fixed::from_ratio(1, gc::galactic_frames_per_second).value();
        if (snapshot.clock().pause_depth && p->rules.display_seconds > frame)
            return fail<std::optional<AutoResolveOutcomeApplication>>("unqualified positive modded resolver countdown under pause (GFS-U07)");
        // #3148: the campaign's chosen rules make the round; gathering above and the outcome's application below are shared.
        const auto* solver = supplied_solver ? supplied_solver.get() : find_auto_resolve_solver(selection.solver);
        // The original never requests exchange data. Avoid the tactical roster walk on that path.
        if (fresh && (supplied_solver || selection.solver != gc::AutoResolveSolverId::original)) {
            runtime->battle = build_context(conflict, snapshot, gathered, roster, services, context, selection,
                controllers ? controllers() : GameSession::BattleAiTypes{}, &executor);
        }
        if (!solver) return fail<std::optional<AutoResolveOutcomeApplication>>("the chosen auto-resolve is not available in this build");
        const AutoResolveSolverResult* shown = nullptr;
        if (fresh && arbitration.forecast) {
            if (!runtime->battle || overrun_loser || !forecast_finished(cache->job)) return refuse();
            const auto& cached = cache->job.get();
            if (cached.view != arbitration.forecast || !cached.matches(*runtime->battle, p->settings)
                || cache->rule != selection) return refuse();
            shown = &cached.solved;
        }
        auto solved = solver->solve({fresh, runtime->round, now.value(), *runtime->strength, p->types, p->bits, p->rules, context, services,
            *runtime->random, overrun_loser, selection, runtime->battle ? &*runtime->battle : nullptr, shown});
        if (!solved) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(solved.error());
        const auto& step = solved.value().step;
        runtime->round = step.state;
        if (solver->id() == gc::AutoResolveSolverId::modern && solved.value().record)
            runtime->record = std::move(solved.value().record);
        if (fresh && selection.solver == gc::AutoResolveSolverId::modern && runtime->battle) {
            auto& notes = runtime->battle->notes;
            if (!runtime->record) {
                const auto& reason = solved.value().fallback_reason;
                notes.assign(1, "Using original auto-resolve for this battle (" + reason + ")");
            }
            const auto unsupported = [&](const auto& side) {
                return std::any_of(side.combatants.begin(), side.combatants.end(), [&](const auto& unit) {
                    return p->unqualified.contains(key(unit.type));
                });
            };
            if (std::any_of(gathered.sides.begin(), gathered.sides.end(), unsupported))
                notes.emplace_back("Damage-triggered ability unsupported, using the solver casualty result (WAR-U04)");
        }
        runtime->progress->roster = live_auto_resolve_progress_roster(*runtime->strength, runtime->roster, runtime->round);
        runtime->progress->initiated = true;
        runtime->progress->retreating_player = runtime->round.retreating_player;
        runtime->progress->withdraw_admitted = !runtime->record && !runtime->round.retreating_player;
        auto elapsed = sim::math::subtract(now.value(), runtime->round.start_seconds); if (!elapsed) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(elapsed.error());
        runtime->progress->elapsed_mode_seconds = elapsed.value();
        if (step.progress == AutoResolveRoundProgress::not_done) {
            // WAR-51: an unfinished dialog round re-arms with the land delay (both layers), a third of it during a retreat.
            if (dialog) {
                auto seconds = auto_resolve_service_delay(std::max(p->land_delay, Fixed{}), runtime->round.retreating_player != 0);
                if (!seconds) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(seconds.error());
                auto count = delay_frames(seconds.value());
                if (!count) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(count.error());
                if (count.value()) runtime->delay.emplace(conflict.id, tick + count.value());
            }
            return core::Result<std::optional<AutoResolveOutcomeApplication>>::success({});
        }
        if (!p->planet_types.contains(conflict.planet)) return fail<std::optional<AutoResolveOutcomeApplication>>("missing original planet type");
        auto application = plan_auto_resolve_outcome(conflict, roster, *step.state.outcome, outcome_inputs(p, roster, conflict.planet,
            selection.solver == gc::AutoResolveSolverId::modern));
        if (!application) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(application.error());
        // WAR-43a: the space specials that the loser's destroyed base takes with it are results-screen losses. Nothing is
        // read from the planet's structures unless the base is destroyed, so a no-clear outcome can never fail here.
        std::span<const gc::ProductionObject> planet_objects;
        if (snapshot.production()) for (const auto& production : snapshot.production()->planets) if (production.planet == conflict.planet) {
            planet_objects = production.objects;
            break;
        }
        application.value().solver_record = runtime->record;
        if (runtime->battle) application.value().solver_notes = runtime->battle->notes;
        auto structure_losses = auto_resolve_structure_losses(application.value(), control_planet(snapshot, conflict.planet), planet_objects,
            [p](gc::TypeId id) -> std::optional<std::string> { const auto* type = bound(p->plan, p->types, id); return type ? std::optional<std::string>(type->name) : std::nullopt; });
        if (!structure_losses) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(structure_losses.error());
        application.value().structure_losses = std::move(structure_losses).value();
        return core::Result<std::optional<AutoResolveOutcomeApplication>>::success(std::move(application).value());
    };
    result.outcomes.bounty = [p, originals_owned](gc::GalacticSession& galaxy, const AutoResolveOutcomeApplication& a) -> core::Result<void> {
        if (a.deaths.empty() || a.destroyed.empty()) return core::Result<void>::success();
        const auto snapshot = galaxy.snapshot();
        ConflictRecord admitted; admitted.id = a.result.conflict; admitted.planet = a.planet; admitted.invader = a.invader; admitted.defender = a.defender;
        admitted.layer = a.land ? BattleLayer::land : BattleLayer::space;
        auto roster = collect_live_auto_resolve_roster(admitted, *snapshot, p->plan, p->types, *originals_owned);
        if (!roster) return core::Result<void>::failure(roster.error());
        std::map<sim::EntityId, const AutoResolveObject*> objects;
        for (const auto& object : roster.value().objects) objects.emplace(object.id, &object);
        const auto faction_benefits = [&](gc::PlayerId player) -> core::Result<bool> {
            const auto binding = std::find_if(p->plan.player_bindings().begin(), p->plan.player_bindings().end(), [&](const auto& row) { return row.player.player_id == player; });
            if (binding == p->plan.player_bindings().end()) return fail<bool>("missing bounty player traits");
            const auto* faction = p->data.faction(binding->faction); if (!faction) return fail<bool>("missing bounty faction traits");
            // WGS-94: an omitted faction flag retains the false constructor default.
            return core::Result<bool>::success(faction->benefits_from_corruption.value_or(false));
        };
        const auto allied = [&](gc::PlayerId left, gc::PlayerId right) {
            const auto* control = snapshot->control(); if (!control) return false;
            return std::any_of(control->relations.begin(), control->relations.end(), [&](const auto& row) { return row.allied && row.player == left && row.other == right; });
        };
        const auto owns_nalhutta = [&](gc::PlayerId player) {
            for (const auto& planet : snapshot->planets()) {
                if (planet.owner != player) continue;
                const auto type = p->planet_types.find(planet.id);
                if (type != p->planet_types.end() && (key(type->second) == "NALHUTTA" || key(type->second) == "NALHUTTA_STORY")) return true;
            }
            return false;
        };
        // Every victim of the battle dies in the conflict planet's system.
        auto corruption = gc::corruption_fixture::Type::none;
        if (const auto* economy = snapshot->economy_corruption())
            for (const auto& row : economy->planets) if (row.planet == a.planet) corruption = row.corruption;
        // WAR-87: each recipient death is its own event, in death-list order then container order. A death
        // that the lethal closure kept alive (immune) is absent from the casualty list and blocks its contents.
        std::set<sim::EntityId> casualties(a.destroyed.begin(), a.destroyed.end()), visited;
        for (const auto& death : a.deaths) {
            if (!death.final_blow_player) continue;
            std::vector<sim::EntityId> pending{death.id};
            while (!pending.empty()) {
                const auto id = pending.back(); pending.pop_back();
                const auto found = objects.find(id);
                if (found == objects.end() || !casualties.contains(id) || !visited.insert(id).second) continue;
                const auto& victim = *found->second;
                pending.insert(pending.end(), victim.fleet_members.rbegin(), victim.fleet_members.rend());
                pending.insert(pending.end(), victim.contents.rbegin(), victim.contents.rend());
                const auto value = p->bounty.find(key(victim.current_type));
                if (value == p->bounty.end()) return fail<void>("missing bounty value for ordinary casualty type");
                const auto killer = death.final_blow_player;
                // WAR-60: no payout to the victim's owner or ally.
                if (killer == victim.owner || allied(victim.owner, killer)) continue;
                auto killer_benefits = faction_benefits(killer); if (!killer_benefits) return core::Result<void>::failure(killer_benefits.error());
                auto victim_benefits = faction_benefits(victim.owner); if (!victim_benefits) return core::Result<void>::failure(victim_benefits.error());
                if (!strategic_bounty_pays({true, killer_benefits.value(), victim_benefits.value(), owns_nalhutta(killer), corruption})) continue;
                // WAR-127: collection starts enabled. The story rewards that switch it (ENABLE/DISABLE_BOUNTY_COLLECTION)
                // are not modelled (legacy #4911).
                if (auto paid = pay_strategic_bounty(galaxy, killer, value->second); !paid) return paid;
            }
        }
        return core::Result<void>::success();
    };
    result.outcomes.companies = p->companies;
    result.outcomes.control = apply_auto_resolve_control_return;
    result.outcomes.retreat = [](gc::GalacticSession& galaxy, const AutoResolveOutcomeApplication& a) {
        if (!a.result.retreat_player) return core::Result<void>::success();
        const auto snapshot = galaxy.snapshot();
        const bool orbital_raid = std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) {
            return fleet.raid_destination == a.planet && std::find(a.retreat_fleets.begin(), a.retreat_fleets.end(), fleet.id) != a.retreat_fleets.end();
        });
        const bool surface = a.land && !orbital_raid;
        // WGM-186: this comes before the losses are committed and before the winner's landing. WAR-57: a losing raid that
        // leaves the orbit too takes what it lifts along, so this planet is no choice for it.
        auto destination = surface && a.retreat_fleets.empty() ? surface_retreat_destination(*snapshot, a.planet, *a.result.retreat_player, a.destroyed)
            : retreat_destination(*snapshot, a.planet, *a.result.retreat_player, false);
        if (!destination) return core::Result<void>::failure(destination.error());
        return galaxy.apply_retreat_return(*a.result.retreat_player, a.planet, destination.value(), surface, a.retreat_fleets, a.destroyed);
    };
    result.access = [p](const gc::GalacticSnapshot& snapshot, const sim::PartitionExecutor& executor) -> core::Result<std::vector<gc::MovementAccess>> {
        if (!snapshot.movement() || !snapshot.control()) return fail<std::vector<gc::MovementAccess>>("runtime access requires current presence");
        std::vector<gc::MovementAccess> rows = snapshot.movement()->access;
        std::vector<std::optional<core::Diagnostic>> errors(rows.size());
        std::unordered_map<gc::PlanetId, const gc::ControlPlanet*> control_index; // first row per planet, like control_planet()
        for (const auto& planet : snapshot.control()->planets) control_index.emplace(planet.planet, &planet);
        // #6819: the live relationships (a script's Make_Ally / Make_Enemy changes them); the prepared ones without them.
        const auto* live = snapshot.production() && snapshot.production()->nested_creation
            ? &snapshot.production()->nested_creation->relations : nullptr;
        const auto enemy = [&](gc::PlayerId a, gc::PlayerId b) {
            const auto matches = [&](const auto& relation) { return relation.player == a && relation.other == b && relation.enemy; };
            return live ? std::any_of(live->begin(), live->end(), matches)
                : std::any_of(p->relations.begin(), p->relations.end(), matches);
        };
        // Index construction preserves snapshot fleet order within each orbit.
        // Both refresh boundaries rebuild this view from their current presence.
        const auto& fleets = snapshot.fleets();
        std::map<gc::PlanetId, std::vector<std::size_t>> presence;
        for (std::size_t i = 0; i < fleets.size(); ++i) presence[fleets[i].orbit].push_back(i);
        struct FleetPresence {
            bool any{}, all_stealth = true;
            std::optional<core::Diagnostic> error;
        };
        std::vector<FleetPresence> prepared(fleets.size());
        auto phase = executor.execute_phase("galactic-movement-presence", sim::tick_partition_count, [&](std::size_t partition) {
            const auto range = sim::partition_range(partition, fleets.size());
            for (auto i = range.begin; i < range.end; ++i) {
                auto& out = prepared[i];
                for (const auto& member : fleets[i].members) {
                    auto value = facts(*p, snapshot, member);
                    if (!value) { out.error = value.error(); break; }
                    const auto stealth = [&](auto&& self, const CombatantFacts& f) -> bool {
                        if (f.contents.empty()) return f.kind != CombatantKind::transport && f.stealth;
                        return std::all_of(f.contents.begin(), f.contents.end(), [&](const auto& child) { return self(self, child); });
                    };
                    out.any = true; out.all_stealth = out.all_stealth && stealth(stealth, value.value());
                }
            }
        });
        if (!phase) return core::Result<std::vector<gc::MovementAccess>>::failure(phase.error());
        phase = executor.execute_phase("galactic-movement-access", sim::tick_partition_count, [&](std::size_t partition) {
            const auto range = sim::partition_range(partition, rows.size());
            for (auto i = range.begin; i < range.end; ++i) {
                auto& row = rows[i];
                const auto indexed = control_index.find(row.planet);
                const auto* planet = indexed == control_index.end() ? nullptr : indexed->second;
                if (!planet) { errors[i] = fail<void>("missing runtime control planet").error(); continue; }
                row.potential_conflict = planet->starbase.level != 0 && enemy(row.player, planet->starbase.owner);
                const auto orbit = presence.find(row.planet);
                if (orbit == presence.end()) continue;
                for (const auto fleet : orbit->second) if (enemy(row.player, fleets[fleet].owner)) {
                    const auto& value = prepared[fleet];
                    if (value.error) errors[i] = value.error;
                    row.potential_conflict = row.potential_conflict || (value.any && !value.all_stealth);
                }
            }
        });
        if (!phase) return core::Result<std::vector<gc::MovementAccess>>::failure(phase.error());
        for (const auto& error : errors) if (error) return core::Result<std::vector<gc::MovementAccess>>::failure(*error);
        return core::Result<std::vector<gc::MovementAccess>>::success(std::move(rows));
    };
    const auto admission = [p, originals_owned](const gc::GalacticSnapshot& snapshot, const gc::GalacticEvent& event, sim::EntityId first_free,
        const gc::GalacticSession::NativeInvasion* explicit_invasion, bool forced = false) -> core::Result<std::optional<RecordedAdmission>> {
        auto presence = live_presence(*p, snapshot, event, explicit_invasion);
        if (!presence) return core::Result<std::optional<RecordedAdmission>>::failure(presence.error());
        const bool land = event.kind == gc::GalacticEventKind::land_conflict_requested;
        if (!forced && !(land ? admits_land_conflict(presence.value()) : admits_space_conflict(presence.value()))) return core::Result<std::optional<RecordedAdmission>>::success({});
        if (first_free == std::numeric_limits<sim::EntityId>::max()) return fail<std::optional<RecordedAdmission>>("conflict allocator exhausted");
        ConflictRecord record; record.id = first_free; record.layer = land ? BattleLayer::land : BattleLayer::space; record.planet = event.value;
        const auto parties = resolve_conflict_parties(&snapshot, {.arrival = &event, .presence = &presence.value(), .invasion = explicit_invasion});
        record.invader = parties.invader; record.defender = parties.defender; record.station_level = presence.value().starbase_level;
        record.station_owner = parties.station_owner;
        if (land && explicit_invasion) {
            const auto fleet = std::find_if(snapshot.fleets().begin(), snapshot.fleets().end(),
                [&](const auto& row) { return row.id == explicit_invasion->fleet; });
            record.raid = fleet != snapshot.fleets().end() && fleet->raid_destination == record.planet;
        }
        record.tactical.first_free_entity_id = first_free + 1;
        record.tactical.content_identity = p->plan.galaxy().content_identity;
        record.forces = live_conflict_force_manifest(record, presence.value());
        for (const auto& seat : snapshot.seats()) if (seat.active) record.seats.push_back({seat.seat_id, seat.player == record.invader || seat.player == record.defender ? seat.player : 0});
        const auto location = p->planet_types.find(record.planet); if (location == p->planet_types.end()) return fail<std::optional<RecordedAdmission>>("missing admission planet type");
        const auto* authored = p->data.planet(location->second); if (!authored) return fail<std::optional<RecordedAdmission>>("missing admission planet XML");
        record.map_identity = land ? authored->land_tactical_map : authored->space_tactical_map;
        ArbitrationInputs inputs; inputs.layer = record.layer;
        const auto human = [&](gc::PlayerId owner) { return std::any_of(snapshot.seats().begin(), snapshot.seats().end(), [&](const auto& seat) { return seat.active && seat.player == owner && seat.kind == gc::SeatKind::human; }); };
        if (const auto* queue = p->data.constant("Strategic_Queue_Tactical_Battles")) inputs.queue_tactical = data::retail::boolean(queue->text).value_or(false);
        inputs.multiplayer = p->plan.rules_flavour() == CampaignRulesFlavour::multiplayer;
        inputs.invader_human = human(record.invader); inputs.defender_human = human(record.defender);
        if (p->plan.mode() == CampaignSetupMode::single_player) {
            const auto local = p->plan.solo_reference_human();
            inputs.local_involved = local && (*local == record.invader || *local == record.defender);
        }
        const auto* campaign = p->data.campaign(p->plan.campaign_name()); if (!campaign) return fail<std::optional<RecordedAdmission>>("missing campaign admission rules");
        inputs.tutorial_disables_auto = campaign->tutorial.value_or(false);
        // WST-146: the local tutorial player gets no auto-resolve choice either.
        if (const auto* control = snapshot.control(); control && p->plan.mode() == CampaignSetupMode::single_player)
            if (const auto local = p->plan.solo_reference_human())
                inputs.tutorial_disables_auto = inputs.tutorial_disables_auto || std::any_of(control->players.begin(), control->players.end(),
                    [&](const auto& row) { return row.player == *local && row.tutorial; });
        inputs.story_restricts_auto = campaign->is_autoresolve_allowed == false; // WAR-03/75: the location list only gates UI.
        inputs.custom_option = p->plan.auto_resolve(); // WAR-03/06, WGP-71
        // WAR-04: overrun is weighed only in single player with a nonzero authored multiple; the powers are read only then.
        inputs.overrun_multiple = p->overrun_multiple;
        if (!inputs.multiplayer && p->overrun_multiple.raw() != 0) {
            auto roster = collect_live_auto_resolve_roster(record, snapshot, p->plan, p->types, *originals_owned);
            if (!roster) return core::Result<std::optional<RecordedAdmission>>::failure(roster.error());
            auto facts = overrun_facts(*p, record, roster.value());
            if (!facts) return core::Result<std::optional<RecordedAdmission>>::failure(facts.error());
            inputs.invader_power = facts.value().invader_power; inputs.defender_power = facts.value().defender_power;
            inputs.invader_named_hero = facts.value().invader_hero; inputs.defender_named_hero = facts.value().defender_hero;
        }
        auto arbitration = arbitrate_conflict(inputs); if (!arbitration) return core::Result<std::optional<RecordedAdmission>>::failure(arbitration.error());
        return core::Result<std::optional<RecordedAdmission>>::success(RecordedAdmission{event.tick, std::move(record), arbitration.value()});
    };
    result.admission = [admission](const gc::GalacticSnapshot& snapshot, const gc::GalacticEvent& event, sim::EntityId first_free) {
        return admission(snapshot, event, first_free, nullptr);
    };
    result.native_admission = [admission](const gc::GalacticSnapshot& snapshot, const gc::GalacticSession::NativeInvasion& invasion, sim::EntityId first_free) {
        const gc::GalacticEvent event{snapshot.completed_tick(), gc::GalacticEventKind::land_conflict_requested, {}, invasion.fleet, invasion.request, invasion.planet};
        return admission(snapshot, event, first_free, &invasion);
    };
    // WST-50: the story battle a LINK_TACTICAL asked for. With persistence on (parameter 8) the attacker's fleet at the planet
    // enters as it would arrive, and a side without a human brings only what the mission map places (its list is emptied);
    // with persistence off no galactic force enters. The map, the plot and the options are the reward's.
    result.story_battle = [admission, p](const gc::GalacticSnapshot& snapshot, const GameSession::StoryBattleRequest& request,
        sim::EntityId first_free) -> core::Result<std::optional<RecordedAdmission>> {
        using R = core::Result<std::optional<RecordedAdmission>>;
        if (first_free == std::numeric_limits<sim::EntityId>::max()) return fail<std::optional<RecordedAdmission>>("conflict allocator exhausted");
        const bool persistence = request.options.size() > 1 && request.options[1] != 0;
        const auto human = [&](gc::PlayerId owner) {
            return std::any_of(snapshot.seats().begin(), snapshot.seats().end(), [&](const auto& seat) {
                return seat.active && seat.kind == gc::SeatKind::human && seat.player == owner;
            });
        };
        std::optional<RecordedAdmission> built;
        const gc::Fleet* fleet = nullptr;
        for (const auto& row : snapshot.fleets())
            if (row.owner == request.invader && row.orbit == request.planet && !row.motion.transit && (!fleet || row.id < fleet->id)) fleet = &row;
        if (persistence && fleet) {
            const gc::GalacticEvent event{snapshot.completed_tick(), gc::GalacticEventKind::movement_conflict, {}, fleet->id, 0, request.planet};
            auto made = admission(snapshot, event, first_free, nullptr, true);
            if (!made) return made;
            built = std::move(made).value();
        }
        if (!built) {
            RecordedAdmission bare;
            bare.conflict.id = first_free; bare.conflict.layer = BattleLayer::space; bare.conflict.planet = request.planet;
            bare.conflict.tactical.first_free_entity_id = first_free + 1;
            bare.conflict.tactical.content_identity = p->plan.galaxy().content_identity;
            built = std::move(bare);
        }
        auto& record = built->conflict;
        record.invader = request.invader; record.defender = request.defender;
        std::erase_if(record.forces, [&](const ConflictForce& force) {
            return !persistence || !human(force.owner) || (force.owner != record.invader && force.owner != record.defender);
        });
        const auto kept = [&](sim::EntityId id) {
            return std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& force) { return force.id == id; });
        };
        if (record.station && !kept(record.station)) { record.station = 0; record.station_type = 0; record.station_level = 0; record.station_owner = 0; }
        if (record.superweapon && !kept(record.superweapon)) record.superweapon = 0;
        record.raid = false;
        record.seats = story_battle_seats(snapshot.seats(), record.invader, record.defender,
            p->plan.mode() == CampaignSetupMode::single_player);
        record.map_identity = request.map; record.story_plot = request.plot; record.linked_mission_options = request.options;
        built->arbitration = Arbitration{ConflictRoute::tactical, true, OverrunLoser::none};
        return R::success(std::move(built));
    };
    return core::Result<LiveConflictAdapters>::success(std::move(result));
}

core::Result<void> apply_auto_resolve_control_return(gc::GalacticSession& galaxy, const AutoResolveOutcomeApplication& a) {
    const auto snapshot = galaxy.snapshot();
    // WGM-202: the station stands for the planet's own starbase, whoever fought as the defender.
    ConflictRecord admitted; admitted.planet = a.planet; admitted.invader = a.invader; admitted.defender = a.defender;
    const auto parties = resolve_conflict_parties(snapshot.get(), {.admitted = &admitted, .current_station_owner = true});
    admitted.layer = a.land ? BattleLayer::land : BattleLayer::space;
    auto returned = build_control_battle_return(admitted, a.result, parties, a.result.station_level, false, a.destroyed); // both set below
    returned.station_level = a.result.station_level; // the solver's own base outcome (WAR-41..44), not the retreat rule
    if (!returned.land) returned.station_killer = parties.station_side == a.invader ? a.defender : a.invader; // WAR-43/44: the other side
    // WAR-43: the losing planet's destroyed base (never the winner's budget downgrade) also clears its space specials.
    returned.clear_space_structures = auto_resolve_clears_space_structures(a, control_planet(*snapshot, a.planet));
    returned.station_destroyer = auto_resolve_station_killer(a, control_planet(*snapshot, a.planet));
    for (const auto id : a.land_invaders) {
        std::optional<gc::SurfaceForce> force;
        if (const auto* planet = control_planet(*snapshot, a.planet)) for (const auto& row : planet->landed) if (row.id == id) force = row;
        for (const auto& fleet : snapshot->fleets()) if (fleet.orbit == a.planet && fleet.owner == a.invader) for (const auto& member : fleet.members) if (member.id == id) force = gc::SurfaceForce{id, member.type, fleet.owner};
        if (!force) { return fail<void>("missing surviving land transport"); }
        returned.surviving_invaders.push_back(*force);
    }
    return galaxy.apply_control_battle(returned);
}

std::vector<BattleSeat> story_battle_seats(const std::span<const gc::Seat> seats, const gc::PlayerId invader,
    const gc::PlayerId defender, const bool single_player) {
    std::vector<BattleSeat> bound;
    for (const auto& seat : seats) if (seat.active) {
        const bool plays = seat.player == invader || seat.player == defender
            || (single_player && seat.kind == gc::SeatKind::human);
        bound.push_back({seat.seat_id, plays ? seat.player : 0});
    }
    return bound;
}

core::Result<void> install_live_conflict_adapters(GameSession& game, const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const CampaignSetupPlan& plan, GameSession::ContentResolver content,
    AutoResolveTimeProvider time, std::shared_ptr<const StockSpaceEntry> space, std::shared_ptr<const AutoResolverInputs> prepared,
    AutoResolveBattleTables tables) {
    const auto constant_on = [&](const char* tag) {
        const auto* value = data.constant(tag);
        return value && data::retail::boolean(value->text).value_or(false);
    };
    game.set_auto_resolve_tags(constant_on("AutoResolveVoteDefaultToTactical"), constant_on("AlwaysBypassAutoResolve"));
    if (plan.mode() == CampaignSetupMode::multiplayer) {
        // The lobby host's agreed seconds win (#6156): every peer carries the same value in the roster, and a resumed save
        // carries the value it recorded. Without one (a setup that did not come from a lobby) the campaign's own constant applies.
        std::int64_t seconds{};
        if (plan.vote_timeout_seconds()) {
            seconds = *plan.vote_timeout_seconds();
        } else {
            // A setup that did not come from a lobby keeps the campaign's pending-battle timeout (WGM-47). The lobby's room
            // default (what a lobby setup carries above) is the vote-dialog tag AutoResolveVoteDefaultTimeOut (owner
            // decision 2026-11-30, WAR-74): the two retail timers stay separate.
            const auto* authored = data.constant("Battle_Pending_Timeout_Seconds");
            // LSA-40: signed atoi seconds; a negative timeout is already elapsed.
            // #10518: an omitted constant keeps the code default of 10 s (WGC-02).
            seconds = authored ? std::max<std::int64_t>(0, data::retail::integer_constant(authored->text)) : 10;
        }
        // A timeout beyond the campaign's entire representable lifetime cannot expire.
        const auto ticks = std::min<std::uint64_t>(static_cast<std::uint64_t>(seconds) * gc::galactic_frames_per_second,
            gc::galactic_max_ticks - 1);
        if (auto configured = game.configure_multiplayer_votes(ticks); !configured)
            return configured;
    }
    // Detail timers (presentation only): what the campaign conflict setup spends its time on during a GC Start.
    std::optional<core::gc_load::Scope> detail(std::in_place, "prep.ai_usability.conflict_setup.story_plots");
    bind_story_identities(game, plan); // also rebuilt for fresh checkpoint owners
    // WGS-07/WGS-140: the campaign's plots for its active players, installed before the first step (a checkpoint
    // restore fills the saved plot state afterwards). Missing files only log (the loader's notes).
    auto plots = load_story_plots(filesystem, data, plan);
    if (!plots) return core::Result<void>::failure(plots.error());
    detail.emplace("prep.ai_usability.conflict_setup.story_install");
    sim::galactic::story::Config story_config;
    story_config.solo = plan.rules_flavour() == CampaignRulesFlavour::single_player;
    story_config.untagged_events_fire = untagged_story_events_fire(plan, plots.value()); // WST-D1
    {
        // TRIGGER_AI names its faction and planet by text (the debug build's TRIGGER_AI reward, WST-49): the first active player of
        // the faction (lowest id, WST-91) and the first instance of the planet type (WST-40).
        const auto upper_name = [](std::string text) {
            for (auto& c : text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
            return text;
        };
        for (const auto& row : plan.player_bindings()) {
            if (!row.active) continue;
            const auto at = story_config.factions.try_emplace(upper_name(row.faction), row.player.player_id);
            if (!at.second && row.player.player_id < at.first->second) at.first->second = row.player.player_id;
        }
        for (const auto& location : plan.locations()) {
            if (!location.planet) continue;
            const auto at = story_config.planets.try_emplace(upper_name(location.original_type), location.planet->id);
            if (!at.second && location.planet->id < at.first->second) at.first->second = location.planet->id;
        }
        // WST-32/34: the Event_Param filters (friendly, neutral, enemy) are relative to the sub-plot's owner: the authored
        // allies and enemies of the campaign's players (WGS-89), the same rows the other live adapters read.
        auto story_relations = prepare_initial_campaign_relations(data, plan.player_bindings());
        if (!story_relations) return core::Result<void>::failure(story_relations.error());
        for (const auto& row : story_relations.value().placement)
            if (row.enemy) story_config.relations[{row.player, row.other}] = sim::galactic::story::Config::Relation::enemy;
        for (const auto& row : story_relations.value().control)
            if (row.allied) story_config.relations[{row.player, row.other}] = sim::galactic::story::Config::Relation::friendly;
    }
    // WST-108: the speech table that SPEECH and MULTIMEDIA rewards look their speech up in. Without it every speech is unknown.
    if (!plots.value().subplots.empty()) {
        if (auto speech = load_speech_event_names(filesystem)) story_config.speech = std::move(speech).value();
        else plots.value().notes.push_back("Data/XML/SpeechEvents.xml: speech table not loaded (" + speech.error().message
            + "); story speech never plays or completes (WST-108)");
    }
    // WST-44: the plots of the story missions these plots link to, loaded now so a mission can start (or be skipped, WST-116).
    std::vector<std::string> corruption_plots; // the corruption missions' tactical plots (WST-116 plays a land one as won)
    if (const auto& host = game.galaxy().setup().ability_host)
        for (const auto& location : host->corruption_planets)
            for (const auto& slot : location.slots) if (!slot.script.empty()) corruption_plots.push_back(slot.script);
    auto missions = load_story_missions(filesystem, plots.value().subplots, corruption_plots);
    plots.value().notes.insert(plots.value().notes.end(), missions.notes.begin(), missions.notes.end());
    if (auto installed = game.install_story(std::move(story_config), std::move(plots.value().plots),
        std::move(plots.value().subplots), std::move(plots.value().notes)); !installed) return installed;
    game.set_story_missions(std::move(missions.plots));
    // #683 part 2: the galaxy-changing rewards of those plots (WST-40/41/64) and their journal replayer.
    auto market_names = load_black_market_item_names(filesystem);
    if (!market_names) return core::Result<void>::failure(market_names.error());
    game.set_story_market_items(market_names.value()); // WST-113: STORY_BUY_BLACK_MARKET names the item
    if (auto bound = bind_story_rewards(game, plan, data, std::move(market_names).value()); !bound) return bound;
    // DC-5 #8378: the campaign-effect debug verbs and their journal replayer, in every campaign (the gate decides permission).
    if (auto bound = bind_stock_debug_console_verbs(game, plan); !bound) return bound;
    detail.emplace("prep.ai_usability.conflict_setup.auto_resolver");
    const auto& census = game.galaxy().setup().census;
    std::pair<GameSession::AutoResolveStateWriter, GameSession::AutoResolveStateReader> checkpoint;
    if (!space && !content) {
        auto stock = prepare_stock_space_entry(filesystem, catalog, data, types, plan);
        if (!stock) return core::Result<void>::failure(stock.error());
        space = std::move(stock).value();
    }
    auto adapters = make_stock_auto_resolver(filesystem, catalog, data, types, plan, census ? std::span<const gc::CensusObject>(census->objects) : std::span<const gc::CensusObject>{}, std::move(time), &checkpoint, std::move(prepared), space, std::move(tables), {}, game.battle_ai_type_provider());
    if (!adapters) return core::Result<void>::failure(adapters.error());
    detail.emplace("prep.ai_usability.conflict_setup.space_services");
    GameSession::ConflictLayerServices layer;
    if (content && !space) layer.script_requirement = ScriptRequirement::none;
    if (!content || space) {
        if (!content) content = [space](const ConflictRecord& record) { return space->content(record); };
        layer.entry = [space, types = game.battle_ai_type_provider()](const ConflictRecord& record,
            const gc::GalacticSnapshot& snapshot, sim::EntityId first_free) {
            return space->resolve(record, snapshot, first_free, types());
        };
        layer.decorate = [space](const ConflictRecord& record, const sim::tactical::TacticalSession& battle, BattleResult& result) {
            return space->decorate_result(record, battle, result);
        };
        layer.built = [space](const ConflictRecord& record, const sim::tactical::TacticalSession& battle, const auto before, const auto gone) {
            return space->built_changes(record, battle, before, gone);
        };
        layer.pending_retreat = [space](const ConflictRecord& record) {
            return space->pending_retreat(record);
        };
        layer.map_absent = [space](const ConflictRecord& record) { return space->map_absent(record); };
        if (auto bound = space->bind_game(game); !bound) return bound;
        // WGCH-126/197 (#7357): a solo human's space corruption choice queues its mission battle through the prepared
        // entry. Fresh starts and checkpoint restores both pass here, so a restored session keeps the service.
        game.set_corruption_mission_service([space](const gc::GalacticSnapshot& snapshot, const gc::LiveCorruptionMission& mission,
            const gc::CorruptionChoice& choice, sim::EntityId first_free) {
            return space->corruption_mission(snapshot, mission, choice, first_free);
        });
        game.set_corruption_mission_readiness([space](const gc::CorruptionChoice& choice, gc::PlayerId invader, gc::PlayerId defender) {
            return space->corruption_mission_ready(choice, invader, defender);
        });
        // WST-50: a LINK_TACTICAL's space battle, built from the live roster and admitted only on a prepared map.
        game.set_story_battle_service([space, story = adapters.value().story_battle](const gc::GalacticSnapshot& snapshot,
            const GameSession::StoryBattleRequest& request, sim::EntityId first_free) -> core::Result<std::optional<RecordedAdmission>> {
            auto built = story(snapshot, request, first_free);
            if (!built || !built.value() || space->available(built.value()->conflict)) return built;
            return core::Result<std::optional<RecordedAdmission>>::success(std::nullopt);
        });
        auto ai = space_entry_script_services(space, game.conflict_parent_queries(BattleLayer::space), {},
            game.child_globals(), game.story_battle_hook_provider());
        layer.scripts = std::move(ai.scripts);
        layer.configure = std::move(ai.bind);
    }
    game.set_movement_access_provider(std::move(adapters.value().access));
    game.set_auto_resolve_progress_reader(std::move(adapters.value().progress));
    game.set_auto_resolve_withdrawal(std::move(adapters.value().withdraw));
    game.set_forecast_service(std::move(adapters.value().forecast));
    game.set_room_forecast_service(std::move(adapters.value().room_forecast));
    game.set_auto_resolver_inputs(std::move(adapters.value().inputs));
    game.set_auto_resolver(std::move(adapters.value().resolve));
    game.set_conflict_viability(std::move(adapters.value().viability));
    // #8171: a multiplayer game falls back to this resolver on every peer when a battle cannot be entered; it is a required
    // piece of its setup.
    if (game.galaxy().multiplayer() && !game.has_auto_resolver())
        return fail<void>("a multiplayer game needs an auto-resolver to settle a battle that cannot be entered");
    game.set_auto_resolve_checkpoint_services(std::move(checkpoint.first), std::move(checkpoint.second));
    game.set_auto_resolve_outcome_services(std::move(adapters.value().outcomes));
    layer.admission = std::move(adapters.value().admission);
    layer.content = std::move(content);
    layer.native_admission = std::move(adapters.value().native_admission);
    GameSession::ConflictLayerServices land;
    land.admission = layer.admission;
    land.native_admission = std::move(layer.native_admission);
    land.pending_retreat = layer.pending_retreat; // DEV-43: the same data-driven gates; land has no tactical provider yet (#1460)
    land.tactical_refusal = "land tactical provider is unavailable";
    land.auto_resolve_always = plan.auto_resolve() == CampaignCustomOptions::auto_resolve_always;
    if (auto installed = game.install_conflict_layer(BattleLayer::space, std::move(layer)); !installed) return installed;
    return game.install_conflict_layer(BattleLayer::land, std::move(land));
}
} // namespace eawr::campaign
