#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/campaign/load_notes.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/core/ascii.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/units/unit_tables.hpp"

#include <algorithm>
#include <limits>
#include <memory>
#include <string>

namespace eawr::campaign {
namespace gc = sim::galactic;
namespace tactical = sim::tactical;
using sim::math::Fixed;
namespace {
template<class T> core::Result<T> fail(std::string message) {
    core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
    d.message = "tactical return content: " + std::move(message); return core::Result<T>::failure(std::move(d));
}
const data::XmlNode* find_child(const data::XmlNode& constants, std::string_view tag) {
    for (const auto& child : constants.children) if (child.name == tag) return &child;
    return nullptr;
}
core::Result<Fixed> number(const data::XmlNode& node) {
    const auto value = data::retail::float_value(node.raw_text);
    if (!value) return fail<Fixed>("invalid " + node.name);
    data::tag_trace::used(node); return core::Result<Fixed>::success(value->value);
}
core::Result<std::uint32_t> frames(const Fixed seconds) {
    // LSA-37: a nonpositive delay is already elapsed. Bound only the frame representation.
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    if (seconds <= Fixed{}) return core::Result<std::uint32_t>::success(0);
    if (seconds.raw() > static_cast<std::int64_t>(maximum) * Fixed::scale / gc::galactic_frames_per_second)
        return core::Result<std::uint32_t>::success(maximum);
    return core::Result<std::uint32_t>::success(static_cast<std::uint32_t>(
        seconds.raw() * gc::galactic_frames_per_second / Fixed::scale));
}
struct Inputs { data::Catalog catalog; CampaignSetupPlan plan; Fixed hero, factor; std::uint32_t lockout{}; Fixed refill; };
bool carries_named_hero(const std::span<const tactical::CarriedObject> children,
    const ConflictRecord& conflict, const CampaignSetupPlan& plan) {
    for (const auto& child : children) {
        const auto carried = std::find_if(conflict.forces.begin(), conflict.forces.end(),
            [&](const auto& row) { return row.id == child.entity_id; });
        const auto* original = carried == conflict.forces.end() ? nullptr : plan.original_type(carried->type);
        if (child.named_hero || (original && original->named_hero.value_or(false))
            || carries_named_hero(child.members, conflict, plan)) return true;
    }
    return false;
}
// WGM-80 / #9668: the type a defeated hero returns as. A hero carried inside a company or a squadron (a company's transport, a hero
// squadron's container) returns as the original type of that company or squadron, not as the member's own type; the object itself counts
// when it is one. A holder that is neither (a plain transport) leaves the type alone. Data decides: a type is a company or squadron
// when its original type lists company or squadron units. Walks the immediate-container chain of the actor records, bounded by the object limit.
gc::TypeId respawn_type_of(const gc::GalacticSnapshot& snapshot, const CampaignSetupPlan& plan, const sim::EntityId id, const gc::TypeId own) {
    const auto records = snapshot.actor_records();
    const auto find = [&](const sim::EntityId wanted) {
        return std::find_if(records.begin(), records.end(), [&](const auto& row) { return row.id == wanted; });
    };
    const auto groups = [&](const gc::TypeId original) {
        const auto* type = original ? plan.original_type(original) : nullptr;
        return type && (!type->company_units.empty() || !type->squadron_units.empty());
    };
    gc::TypeId type = own;
    auto at = find(id);
    if (at == records.end()) return type;
    if (groups(at->original_type)) type = at->original_type;
    for (std::size_t depth = 0; depth < gc::galactic_max_objects && at->container; ++depth) {
        at = find(at->container);
        if (at == records.end() || !groups(at->original_type)) break;
        type = at->original_type;
    }
    return type;
}
}
core::Result<std::shared_ptr<StartingForceInputs>> rebuild_starting_force_inputs(
    const gc::GalacticSnapshot& snapshot, const CampaignSetupPlan& plan) {
    using Result = core::Result<std::shared_ptr<StartingForceInputs>>;
    if (!snapshot.production() || !snapshot.production()->nested_creation)
        return fail<std::shared_ptr<StartingForceInputs>>("stock due heroes require live production authoring");
    const auto& creation = *snapshot.production()->nested_creation;
    auto starting = std::make_shared<StartingForceInputs>();
    starting->fleet_type = creation.fleet_type;
    for (const auto& row : creation.types) {
        const auto* original = plan.original_type(row.type);
        if (!original) return fail<std::shared_ptr<StartingForceInputs>>("stock due hero original binding is absent");
        starting->types.types.push_back(*original);
        starting->bindings.push_back({row.type, original->name});
        // WGM-38/163: a placed company or hero keeps the authored automatic ability state its nested creation row carries.
        starting->runtime_types.push_back({row.type, row.skips_combat, row.always_spawn_in_orbit, row.abilities});
        if (original->name == "Galactic_Squadron") starting->squadron_type = row.type;
    }
    for (const auto& relation : creation.relations)
        starting->relations.push_back({relation.player, relation.other, relation.enemy});
    return Result::success(std::move(starting));
}
core::Result<void> bind_stock_hero_returns(GameSession& game, std::shared_ptr<const StartingForceInputs> inputs) {
    const auto snapshot = game.galaxy().snapshot();
    if (!inputs || !snapshot->production() || !snapshot->production()->nested_creation
        || !snapshot->control() || !snapshot->movement() || !game.galaxy().setup().census)
        return fail<void>("due hero placement requires rebuilt authored production and census inputs");
    // TL-20: a story battle reinforcement's galactic object, made the way a due hero is placed. It tells the plots nothing (WST-U18):
    // the original's notice waits for the galaxy with a type name that is gone by then. A loaded battle makes the object again.
    game.set_story_spawner([inputs](gc::GalacticSession& world, gc::PlayerId player, gc::PlanetId planet, gc::TypeId type,
        const sim::PartitionExecutor& executor) -> core::Result<GameSession::StorySpawn> {
        using Result = core::Result<GameSession::StorySpawn>;
        const gc::GalacticSession::NativeProductionRequest request{player, planet, type, {}};
        // A due hero's placement commits its other changes even without an object of its own (WGM-135; a star base type raises the
        // planet's level). A reinforcement is its object, so such a placement is refused before the galaxy changes.
        const auto builder = [stock = stock_native_force_builder(inputs, request)](const gc::GalacticSnapshot& snapshot, sim::EntityId first)
            -> core::Result<gc::GalacticSession::NativeForcePlacement> {
            auto staged = stock(snapshot, first);
            // CGS-10: neither does a structure that its own additional base clears again.
            if (staged && (!staged.value().primary || std::any_of(staged.value().cleared_structures.begin(), staged.value().cleared_structures.end(),
                [&](const auto& row) { return row.id == staged.value().primary; })))
                return fail<gc::GalacticSession::NativeForcePlacement>("a placement of the type makes no galactic object of its own");
            return staged;
        };
        bool refused = false;
        auto placed = world.place_due_hero(request, builder, executor, &refused);
        if (!placed) return refused ? Result::success({{}, placed.error().message}) : Result::failure(placed.error());
        if (!placed.value().primary) return Result::success({{}, "the live campaign has no such type, planet or player"}); // WGM-132
        return Result::success({placed.value().primary, {}});
    });
    GameSession::LiveHeroReturns services;
    services.place = [inputs = std::move(inputs)](gc::GalacticSession& world, const gc::HeroReturnRecord& record,
        gc::PlanetId planet, const sim::PartitionExecutor& executor) -> core::Result<bool> {
        const gc::GalacticSession::NativeProductionRequest request{record.owner, planet, record.type, {}};
        // WST-33: the original makes a due hero through the creation that every unit takes, so the plots hear a construction.
        const auto stock = stock_native_force_builder(inputs, request);
        auto placed = world.place_due_hero(request, [&](const gc::GalacticSnapshot& view, const sim::EntityId first) {
            auto made = stock(view, first);
            if (made) made.value().announce_construction = true;
            return made;
        }, executor);
        if (!placed) return core::Result<bool>::failure(placed.error());
        return core::Result<bool>::success(placed.value().primary != 0);
    };
    services.structures = [](gc::GalacticSession& world, const gc::HeroReturnRecord& record, const sim::PartitionExecutor& executor) {
        return world.due_hero_structure_state(record, executor);
    };
    game.set_live_hero_returns(std::move(services));
    return core::Result<void>::success();
}
namespace {
// WR-86/87: one participant's retreat rules from its faction content (countdown, playability, tutorial permission).
core::Result<tactical::RetreatPlayer> faction_retreat_player(const Inputs& input, const gc::PlayerId player, const bool tutorial,
    Fixed* seconds = nullptr) {
    const auto binding = std::find_if(input.plan.player_bindings().begin(), input.plan.player_bindings().end(),
        [&](const auto& row) { return row.player.player_id == player; });
    if (binding == input.plan.player_bindings().end()) return fail<tactical::RetreatPlayer>("participant faction is unbound");
    auto faction = input.catalog.resolve(binding->faction, data::Category::faction);
    if (!faction) return core::Result<tactical::RetreatPlayer>::failure(faction.error());
    const auto* countdown = faction.value().value("Space_Retreat_Countdown_Seconds");
    const auto* playable = faction.value().value("Is_Playable");
    // WR-86: faction content starts with 15.99 seconds; XML overrides it.
    auto faction_seconds = Fixed::from_ratio(1599, 100).value();
    if (countdown) {
        auto authored = number(countdown->value); if (!authored) return core::Result<tactical::RetreatPlayer>::failure(authored.error());
        faction_seconds = authored.value();
    }
    if (seconds) *seconds = faction_seconds;
    auto duration = frames(faction_seconds); if (!duration) return core::Result<tactical::RetreatPlayer>::failure(duration.error());
    bool can_retreat = false;
    if (playable) {
        data::tag_trace::used(playable->value);
        can_retreat = data::retail::boolean(playable->value.raw_text).value_or(false);
    }
    // WR-87: playability gates requests in retreat_eligibility, never battle admission.
    return core::Result<tactical::RetreatPlayer>::success({player, duration.value(), can_retreat, !tutorial});
}
// WR-91/WR-92: one battle player's faction retreat factors (the pursuit speed factor of its ships while ANOTHER player retreats, and the
// damage factor of its ships while they retreat). A faction that authors neither tag reads 1.0 for both (WR-92, the faction default), and a
// battle player the campaign plan does not bind keeps both at 1.0.
core::Result<tactical::RetreatFactionMods> faction_retreat_mods(const Inputs& input, const gc::PlayerId player) {
    tactical::RetreatFactionMods mods; mods.player = player;
    const auto binding = std::find_if(input.plan.player_bindings().begin(), input.plan.player_bindings().end(),
        [&](const auto& row) { return row.player.player_id == player; });
    if (binding == input.plan.player_bindings().end()) return core::Result<tactical::RetreatFactionMods>::success(mods);
    auto faction = input.catalog.resolve(binding->faction, data::Category::faction);
    // A battle player whose faction has no definition (an observer or neutral slot) authors nothing: both factors stay 1.0.
    if (!faction) return core::Result<tactical::RetreatFactionMods>::success(mods);
    for (const auto& [tag, target] : {std::pair{"Space_Retreat_Pursue_Max_Speed_Mod_Factor", &mods.pursue_speed},
                                      std::pair{"Space_Retreat_Units_Damaged_Mod_Factor", &mods.damaged}}) {
        const auto* authored = faction.value().value(tag);
        if (!authored) continue;
        auto value = number(authored->value); if (!value) return core::Result<tactical::RetreatFactionMods>::failure(value.error());
        *target = value.value();
    }
    return core::Result<tactical::RetreatFactionMods>::success(mods);
}
} // namespace
core::Result<tactical::CompanyReturnRules> company_return_rules(const data::XmlNode& constants,
    const data::Catalog& catalog, const CampaignSetupPlan& plan, core::LoadNoteBuffer* notes) {
    using Result = core::Result<tactical::CompanyReturnRules>;
    tactical::CompanyReturnRules rules;
    // xml-fallback: Transport_Refill_Threshold
    if (const auto* child = find_child(constants, "Transport_Refill_Threshold")) {
        const auto threshold = number(*child);
        if (!threshold) return Result::failure(threshold.error());
        rules.threshold = threshold.value();
    } else {
        campaign_load_note(notes, "EAWR-LOAD-0352", nullptr, "GameConstants", "Transport_Refill_Threshold",
            units::fixed_decimal(rules.threshold), "code default (WGC-02)", core::LoadCategory::retail_accepts);
    }
    for (const auto& binding : plan.type_bindings()) {
        const auto* type = plan.original_type(binding.id);
        if (!type) continue;
        if (type->named_hero.value_or(false)) rules.excluded.push_back(binding.id);
        if (type->company_units.empty()) continue;
        auto effective = catalog.resolve(type->name, data::Category::game_object);
        if (!effective && stock_name_skippable(effective.error())) continue;
        if (!effective) return Result::failure(effective.error());
        const auto support = effective.value().single_text("Ignore_For_Reoptimization");
        if (support.empty()) {
            if (!data::retail::boolean(effective.value().single_text("Is_Homogeneous")).value_or(true))
                rules.excluded.push_back(binding.id);
            continue;
        }
        const auto bindings = plan.type_bindings();
        const auto unit = std::find_if(bindings.begin(), bindings.end(), [&](const auto& candidate) {
            const auto& name = candidate.original_type;
            return std::equal(name.begin(), name.end(), support.begin(), support.end(),
                [](unsigned char a, unsigned char b) { return core::ascii_upper(a) == core::ascii_upper(b); });
        });
        // An unbound name cannot produce a replacement. Preserve that company's survivors.
        if (unit == bindings.end()) rules.excluded.push_back(binding.id);
        else rules.support_types.emplace(binding.id, unit->id);
    }
    return Result::success(std::move(rules));
}
core::Result<StockTacticalReturnServices> prepare_stock_tactical_return(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const CampaignSetupPlan& plan, RetreatLocomotorQualifier locomotor) {
    auto constants = data::load_document(filesystem, "Data/XML/GameConstants.xml");
    if (!constants) return core::Result<StockTacticalReturnServices>::failure(constants.error());
    // #10518: an omitted constant keeps the code default (WGC-02): respawn 10 s, no attrition, no countdown.
    core::LoadNoteBuffer notes;
    const auto& root = constants.value().root;
    const auto read = [&](const std::string_view tag, const std::int64_t omitted) -> core::Result<Fixed> {
        const auto* node = find_child(root, tag);
        if (!node) {
            campaign_load_note(&notes, "EAWR-LOAD-0352", nullptr, "GameConstants", tag, std::to_string(omitted),
                "code default (WGC-02)", core::LoadCategory::retail_accepts);
            return core::Result<Fixed>::success(Fixed::from_raw(omitted * Fixed::scale));
        }
        return number(*node);
    };
    // xml-fallback: Default_Hero_Respawn_Time
    const auto hero = read("Default_Hero_Respawn_Time", 10);
    // xml-fallback: Space_Retreat_Attrition_Factor
    const auto factor = read("Space_Retreat_Attrition_Factor", 0);
    // xml-fallback: Space_Retreat_Allowed_Countdown_Seconds
    const auto seconds = read("Space_Retreat_Allowed_Countdown_Seconds", 0);
    // FL-23: a fraction, so the omitted value is not one of the whole numbers `read` takes.
    // xml-fallback: Squadron_Refill_Threshold
    const auto refill = find_child(root, "Squadron_Refill_Threshold") ? read("Squadron_Refill_Threshold", 0)
        : core::Result<Fixed>::success(Fixed::from_raw(Fixed::scale / 2));
    auto companies = company_return_rules(root, catalog, plan, &notes);
    if (!companies) return core::Result<StockTacticalReturnServices>::failure(companies.error());
    if (!hero || !factor || !seconds || !refill)
        return fail<StockTacticalReturnServices>("required return constants are unavailable");
    auto lockout = frames(seconds.value()); if (!lockout) return core::Result<StockTacticalReturnServices>::failure(lockout.error());
    auto input = std::make_shared<Inputs>(Inputs{catalog, plan, hero.value(), std::clamp(factor.value(), Fixed{}, Fixed::from_raw(Fixed::scale)), lockout.value(), refill.value()});
    StockTacticalReturnServices services;
    core::LoadNoteCollector collected;
    collected.merge(notes);
    services.notes = collected.snapshot();
    services.bind_game = [input](GameSession& game) -> core::Result<void> {
        auto starting = rebuild_starting_force_inputs(*game.galaxy().snapshot(), input->plan);
        if (!starting) return core::Result<void>::failure(starting.error());
        return bind_stock_hero_returns(game, std::move(starting).value());
    };
    services.bind = [input, locomotor, rules = std::move(companies).value()](const ConflictRecord& conflict,
        tactical::TacticalContent& content) -> core::Result<void> {
        tactical::RetreatConfig config; config.rules.campaign = true; config.rules.lockout_frames = input->lockout;
        config.attrition_factor = input->factor;
        config.flight_qualified = true;
        content.motion.squadrons.refill_threshold = input->refill;
        content.motion.companies = rules;
        // WIN-03 / WGT-60/91: active authored INTERDICT slots prevent every
        // enemy player's retreat, independent of radius or the passive XML flag.
        const auto prevent = [&](const sim::EntityId id, const tactical::TypeId type, const tactical::PlayerId owner) {
            const auto* profile = content.abilities.find(type);
            const auto player = std::find_if(conflict.tactical.players.begin(), conflict.tactical.players.end(),
                [&](const auto& row) { return row.player_id == owner; });
            if (!profile || player == conflict.tactical.players.end()) return;
            for (std::size_t slot = 0; slot < profile->abilities.size(); ++slot) {
                if (profile->abilities[slot].kind != tactical::AbilityKind::interdict) continue;
                tactical::RetreatPreventionSource source{id, static_cast<std::uint32_t>(slot), {}};
                for (const auto& enemy : conflict.tactical.players)
                    if (enemy.team_id != player->team_id) source.enemies.push_back(enemy.player_id);
                config.prevention.push_back(std::move(source));
            }
        };
        // WR-43: an owned object with the TACTICAL_SUPER_WEAPON behaviour forbids the retreat. The conflict's recorded ship of the
        // Super category (WGT-20) does not decide it: a mod's ship can have the category without the behaviour.
        const auto superweapon = [&](const sim::EntityId id, const tactical::TypeId type) {
            const auto* profile = content.combat.find(type);
            if (profile && profile->tactical_super_weapon) config.superweapons.push_back(id);
        };
        for (const auto& unit : conflict.tactical.units) {
            prevent(unit.entity_id, unit.type_id, unit.owner);
            superweapon(unit.entity_id, unit.type_id);
        }
        if (conflict.tactical.campaign) for (const auto& reserve : conflict.tactical.campaign->reserves) {
            const auto* deployment = content.economy.hero(reserve.type);
            const auto type = deployment ? deployment->deployed : reserve.type;
            prevent(reserve.id, type, reserve.owner);
            superweapon(reserve.id, type); // counts once it is deployed
        }
        for (const auto player : {conflict.invader, conflict.defender}) {
            auto row = faction_retreat_player(*input, player, conflict.tutorial);
            if (!row) return core::Result<void>::failure(row.error());
            config.rules.players.push_back(row.value());
        }
        std::sort(config.rules.players.begin(), config.rules.players.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
        // WR-91/WR-92: every battle player's retreat factors (an ally of the retreating side flies at its own faction's factor too).
        for (const auto& player : conflict.tactical.players) {
            auto mods = faction_retreat_mods(*input, player.player_id);
            if (!mods) return core::Result<void>::failure(mods.error());
            config.faction_mods.push_back(mods.value());
        }
        std::sort(config.faction_mods.begin(), config.faction_mods.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
        for (const auto& force : conflict.forces) {
            if (force.role == ForceRole::retained || force.role == ForceRole::rider || force.carrier != 0) continue;
            const auto* type = input->plan.original_type(force.type);
            if (!type) { if (force.role == ForceRole::escort) continue; return fail<void>("retreat original type is unbound"); }
            tactical::RetreatActor actor; actor.id = force.id; actor.owner = force.owner;
            actor.live = true; actor.locomotion = true; actor.hyperspace = type->hyperspace_capable.value_or(false);
            actor.locomotor_allowed = true; // WR-54: supported base locomotion is not suspended; stopped != suspended.
            actor.persistent = !force.destroy_after_tactical;
            const auto live = std::find_if(conflict.tactical.units.begin(), conflict.tactical.units.end(),
                [&](const auto& unit) { return unit.entity_id == force.id; });
            actor.carries_named_hero = live != conflict.tactical.units.end()
                && carries_named_hero(live->contained, conflict, input->plan);
            if (conflict.tactical.campaign) {
                const auto reserve = std::find_if(conflict.tactical.campaign->reserves.begin(), conflict.tactical.campaign->reserves.end(),
                    [&](const auto& row) { return row.id == force.id; });
                if (reserve != conflict.tactical.campaign->reserves.end())
                    actor.carries_named_hero |= carries_named_hero(reserve->contained, conflict, input->plan);
            }
            const auto tactical_type = force.tactical_type ? force.tactical_type : force.type;
            if (locomotor) { auto allowed = locomotor(tactical_type); if (!allowed) return core::Result<void>::failure(allowed.error()); actor.locomotor_allowed = allowed.value(); }
            config.actors.push_back(actor);
        }
        if (auto valid = tactical::validate_retreat_rules(config.rules); !valid) return valid;
        content.retreat = std::move(config); return core::Result<void>::success();
    };
    services.pending_retreat = [input, locomotor](const ConflictRecord& conflict, const units::UnitTables& tables) -> core::Result<PendingRetreatRules> {
        PendingRetreatRules rules;
        rules.attrition_factor = input->factor;
        const auto side_of = [&](const gc::PlayerId owner) -> PendingRetreatSide* {
            for (auto& side : rules.sides) if (side.player == owner) return &side;
            return nullptr;
        };
        for (const auto player : {conflict.invader, conflict.defender}) {
            PendingRetreatSide side;
            auto row = faction_retreat_player(*input, player, conflict.tutorial, &side.countdown_seconds);
            if (!row) return core::Result<PendingRetreatRules>::failure(row.error());
            side.player = player; side.playable = row.value().playable;
            side.tutorial_allowed = row.value().tutorial_allowed;
            rules.sides.push_back(side);
        }
        std::sort(rules.sides.begin(), rules.sides.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
        const auto equal = [](const std::string_view left, const std::string_view right) {
            return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
                [](const unsigned char a, const unsigned char b) { return core::ascii_upper(a) == core::ascii_upper(b); });
        };
        const bool space = conflict.layer == BattleLayer::space;
        const auto named_hero = [&](const sim::galactic::TypeId type) {
            const auto* original = input->plan.original_type(type);
            return original && original->named_hero.value_or(false);
        };
        // A force carries a named hero when a rider (any depth) bound to it is one.
        const auto carries_hero = [&](auto&& self, const sim::EntityId carrier, const unsigned depth) -> bool {
            if (depth > 8) return false;
            for (const auto& row : conflict.forces)
                if (row.carrier == carrier && (named_hero(row.type) || self(self, row.id, depth + 1))) return true;
            return false;
        };
        // WRP-01/02/04: a retreat-prevention ability enabled for its owner (the story/corruption locks override the authored
        // initial state) stops that owner's own retreat, as the in-battle countdown does. #9634 (owner): the same source also
        // disables every ENEMY side's Retreat at the prompt, named like an INTERDICT source (the first in force order).
        const auto note_prevention = [&](const ConflictForce& force, const units::UnitType& unit) {
            for (const auto& ability : unit.production.retreat_prevention) {
                bool enabled = ability.enabled;
                for (const auto& lock : tables.campaign_ability_locks)
                    if (lock.player == force.owner && equal(lock.type, unit.id) && lock.name == ability.name) enabled = lock.enabled;
                if (!enabled) continue;
                if (auto* bearer = side_of(force.owner)) bearer->own_prevention = true;
                for (auto& enemy : rules.sides) if (enemy.player != force.owner && !enemy.enemy_source) enemy.enemy_source = force.id;
            }
        };
        // One source pass in force order (DEV-43 names the FIRST source): a present force's own INTERDICT / retreat-prevention
        // abilities, then those of the riders bound to it (any depth, in force order), then the next force. WIN-03: an INTERDICT
        // ability prevents every enemy's retreat (space battles only).
        const auto note_sources = [&](const ConflictForce& force, const units::UnitType& unit) {
            if (!side_of(force.owner)) return;
            if (space && std::any_of(unit.abilities.begin(), unit.abilities.end(),
                    [](const auto& ability) { return ability.type == "INTERDICT"; }))
                for (auto& enemy : rules.sides) if (enemy.player != force.owner && !enemy.enemy_source) enemy.enemy_source = force.id;
            note_prevention(force, unit);
        };
        // A rider (a hero carried by a flagship) is in the battle with its carrier, and the in-battle ledger follows riders too
        // (WRP-02/03): its enabled retreat-prevention and INTERDICT abilities count like a top-level unit's; the riders of a
        // reinforcement or retained carrier are never reached.
        const auto note_riders = [&](auto&& self, const sim::EntityId carrier, const unsigned depth) -> void {
            if (depth > 8) return;
            for (const auto& row : conflict.forces) {
                if (row.carrier != carrier || row.role == ForceRole::retained) continue;
                const auto* type = input->plan.original_type(row.type);
                if (const auto* unit = type ? tables.find(type->name) : nullptr) note_sources(row, *unit);
                self(self, row.id, depth + 1);
            }
        };
        for (const auto& force : conflict.forces) {
            // A retained or carried object has no unit of its own (a carried one is visited with its carrier).
            if (force.role == ForceRole::retained || force.carrier != 0) continue;
            const bool present = force.role != ForceRole::reinforcement;
            if (force.role == ForceRole::rider) { if (present) note_riders(note_riders, force.id, 0); continue; }
            const auto* type = input->plan.original_type(force.type);
            if (!type) {
                if (force.role == ForceRole::escort) { note_riders(note_riders, force.id, 0); continue; }
                return fail<PendingRetreatRules>("retreat original type is unbound");
            }
            // Only units that start in the battle count: a reinforcement is not there until it is deployed, as the in-battle
            // gate treats an undeployed reserve.
            if (present) {
                if (conflict.superweapon && force.id == conflict.superweapon)
                    if (auto* owner = side_of(force.owner)) owner->owns_superweapon = true;
                if (const auto* unit = tables.find(type->name)) note_sources(force, *unit);
                note_riders(note_riders, force.id, 0);
            }
            tactical::RetreatActor actor; actor.id = force.id; actor.owner = force.owner;
            actor.live = present; actor.locomotion = true; actor.hyperspace = type->hyperspace_capable.value_or(false);
            actor.locomotor_allowed = true; // WR-54: supported base locomotion is not suspended; stopped != suspended.
            actor.persistent = !force.destroy_after_tactical;
            actor.carries_named_hero = carries_hero(carries_hero, force.id, 0);
            const auto tactical_type = force.tactical_type ? force.tactical_type : force.type;
            if (locomotor) { auto allowed = locomotor(tactical_type); if (!allowed) return core::Result<PendingRetreatRules>::failure(allowed.error()); actor.locomotor_allowed = allowed.value(); }
            rules.actors.push_back(actor);
        }
        // #10517: what a retreat would give up decides whether a side with no unit that can leave may still retreat (a forfeit).
        for (auto& side : rules.sides) side.forfeit_assets = pending_retreat_forfeits(conflict, side.player);
        return core::Result<PendingRetreatRules>::success(std::move(rules));
    };
    services.hero = [input](const ConflictRecord& conflict, const ConflictForce& force, const ForceResult& result,
        const gc::GalacticSnapshot& snapshot) -> core::Result<std::optional<gc::HeroDefeat>> {
        if (!force.hero || !result.hero_defeated) return core::Result<std::optional<gc::HeroDefeat>>::success({});
        const auto* type = input->plan.original_type(force.type); if (!type) return fail<std::optional<gc::HeroDefeat>>("hero original type is unbound");
        gc::HeroDefeat defeat; defeat.id = force.id; defeat.type = defeat.respawn_type = force.type;
        defeat.owner = force.owner; defeat.killer = result.final_blow_player; defeat.planet = conflict.planet;
        defeat.named = type->named_hero.value_or(false); defeat.default_seconds = input->hero;
        auto effective = input->catalog.resolve(type->name, data::Category::game_object);
        if (!effective) return core::Result<std::optional<gc::HeroDefeat>>::failure(effective.error());
        if (const auto* whole = effective.value().value("Respawn_Whole_Team_When_Killed")) {
            data::tag_trace::used(whole->value); defeat.respawn_whole_team = data::retail::boolean(whole->value.raw_text).value_or(false);
        }
        // WGM-80: a hero held by a company or squadron respawns as that holder's type.
        defeat.respawn_type = respawn_type_of(snapshot, input->plan, force.id, force.type);
        if (snapshot.movement()) for (const auto& container : snapshot.movement()->contents) {
            if (container.container != force.id && std::none_of(container.children.begin(), container.children.end(), [&](const auto& row) { return row.id == force.id; })) continue;
            defeat.parent = type->squadron_units.empty() ? gc::HeroParent::transport : gc::HeroParent::nested_squadron;
            for (const auto& child : container.children) defeat.companions.push_back({child.id});
            break;
        }
        return core::Result<std::optional<gc::HeroDefeat>>::success(std::move(defeat));
    };
    return core::Result<StockTacticalReturnServices>::success(std::move(services));
}
} // namespace eawr::campaign
