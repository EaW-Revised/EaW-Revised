#include "eawr/skirmish/start.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/units/content_selection.hpp"
#include "eawr/units/note_source.hpp"

#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/placement.hpp"
#include "eawr/sim/tactical/economy_load.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "land_income_research.hpp"
#include "land_recharge_research.hpp"
#include "land_reflect_research.hpp"
#include "skirmish_internal.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <set>
#include <string_view>
#include <sstream>
#include <utility>
#include <limits>

// #530 (docs/behaviour/space-purchasing.md): the economy content of a skirmish from its start and
// the unit tables. Nothing here is per faction or per station level: a station's menu is its own
// type's data (#540 swaps the type), and income is a list of sources (#541 adds mining).
namespace eawr::skirmish {

namespace {

namespace tactical = sim::tactical;

using sim::math::Fixed;

// WHE-13/14/53: resolve eligible recipients once from the same type closure as the battle.
void append_combat_sources(std::vector<tactical::CommandBonusProfile>& profiles, const units::UnitType& type,
    const std::span<const units::UnitType* const> targets) {
    for (std::size_t slot = 0; slot < type.production.combat_bonuses.size(); ++slot) {
        const auto& authored = type.production.combat_bonuses[slot];
        if (!authored.enabled) continue;
        tactical::CommandBonusProfile profile;
        profile.type = type_id(type.id);
        profile.slot = static_cast<std::uint32_t>(slot);
        profile.specific_faction = authored.specific_faction.empty() ? 0 : type_id(authored.specific_faction);
        profile.apply_to_self = authored.apply_to_self;
        profile.bonus.stacking_category = authored.stacking_category;
        profile.bonus.percentages = authored.percentages;
        for (const auto* target : targets) {
            const auto id = type_id(target->id);
            if (target->category_bits != 0 && tactical::special_type_matches(authored.filter, id, target->category_bits)
                && std::find(authored.excluded_containers.begin(), authored.excluded_containers.end(), id)
                    == authored.excluded_containers.end()) profile.bonus.applicable.push_back(id);
        }
        std::sort(profile.bonus.applicable.begin(), profile.bonus.applicable.end());
        profiles.push_back(std::move(profile));
    }
}

// Shown on an upgrade the project cannot apply yet (its authored effect is outside the supported set).
inline constexpr std::string_view unsupported_upgrade_reason =
    "Not available yet: this upgrade's effect is not supported in this version.";

// LR4-05/06: a land purchase must implement the whole object. Each nested effect
// has an inactive_abilities entry, including unknown and wrong-mode handlers.
// The start also checks actual recipients after optional companies are bound.
[[nodiscard]] bool land_research_supported(const units::UnitType& type) {
    const auto& p = type.production;
    if (p.level_up || !p.next_level.empty()
        || !type.lua_script.empty() || !type.abilities.empty() || !type.team_abilities.empty()
        || !type.team_special_abilities.empty() || !type.special_unlocks.empty() || type.consume_after_special_fire
        || !p.income.empty() || !p.income_bonuses.empty() || !p.ability_enables.empty()
        || !p.stealth_duration_bonuses.empty() || !p.retreat_prevention.empty()) return false;
    // WGCH-164: a held bounty card pays on the final blow; every authored node must be one of its rows.
    if (!p.bounties.empty()) {
        return type.inactive_abilities.size() == p.bounties.size() && type.special_abilities.empty()
            && type.team_type.empty() && p.combat_bonuses.empty() && p.battlefield_bonuses.empty() && !p.increments_tech
            && p.removes_previous.empty() && p.next_upgrade.empty()
            && std::all_of(p.bounties.begin(), p.bounties.end(), [](const auto& row) {
                return row.percentage > Fixed{} && !row.factions.empty();
            });
    }
    // WLEN-21: the immunity is the card's whole effect.
    if (p.weatherproof) {
        return type.inactive_abilities.size() == 1 && type.special_abilities.empty() && type.team_type.empty()
            && p.combat_bonuses.empty() && p.battlefield_bonuses.empty() && !p.increments_tech
            && p.removes_previous.empty() && p.next_upgrade.empty() && p.garrison_upgrades.empty();
    }
    if (!p.battlefield_bonuses.empty()) {
        const auto& row = p.battlefield_bonuses.front();
        return p.battlefield_bonuses.size() == 1 && type.inactive_abilities.size() == 1
            && type.special_abilities.empty() && type.team_type.empty() && p.combat_bonuses.empty() && !p.increments_tech
            && p.removes_previous.empty() && p.next_upgrade.empty()
            && detail::iequals(p.production_queue, "Tactical_Upgrades")
            && row.enabled && !row.reverse && !row.special_weapons && row.defence == Fixed{}
            && row.reveal_delta == Fixed{} && row.stealth_delta == Fixed{}
            // Exactly one held effect: the capture time (Secure Area), the deployment (LR5-10/23), the upgraded base shield
            // (LBS-01), the bombardment term (LC-68) or the bombing run term (LC-61).
            && ((p.current_allies == 1U && !row.planetary_bombardment && !row.bombing_runs
                    && ((row.capture_delta.raw() > -Fixed::scale && row.capture_delta.raw() < 0 && row.deploy_delta == Fixed{}
                            && !row.spares_landed_squads && !row.base_shield_upgrade)
                        || (row.capture_delta == Fixed{} && !row.base_shield_upgrade
                            && ((row.deploy_delta.raw() > -Fixed::scale && row.deploy_delta.raw() < 0)
                                || (row.deploy_delta == Fixed{} && row.spares_landed_squads)))
                        || (row.base_shield_upgrade && row.capture_delta == Fixed{} && row.deploy_delta == Fixed{}
                            && !row.spares_landed_squads)))
                || (row.planetary_bombardment != row.bombing_runs && !row.base_shield_upgrade && row.capture_delta == Fixed{}
                    && row.deploy_delta == Fixed{} && !row.spares_landed_squads));
    }
    if ((!p.increments_tech && p.combat_bonuses.empty()) || type.inactive_abilities.size() != p.combat_bonuses.size()
        || type.special_abilities.size() != p.combat_bonuses.size()) return false;
    for (std::size_t i = 0; i < p.combat_bonuses.size(); ++i) {
        const auto& handler = type.special_abilities[i];
        const auto& bonus = p.combat_bonuses[i];
        if (handler.kind != tactical::SpecialAbilityKind::combat_bonus
            || handler.style != tactical::SpecialActivationStyle::ground_automatic
            || handler.market_purchase_required || handler.causes_despawn || !bonus.enabled
            || bonus.apply_to_self || !bonus.specific_faction.empty() || !bonus.excluded_containers.empty()
            || !bonus.filter.excluded_types.empty() || bonus.filter.excluded_categories != 0
            || (bonus.types.empty() && bonus.categories.empty())
            || bonus.percentages[6] != Fixed{}) return false;
        if (bonus.ability_recharge != Fixed{}) {
            // WAB-11: only a standalone automatic duration reduction. Never
            // admit a partial card, an inert modifier or an instant reset.
            if (p.increments_tech || p.combat_bonuses.size() != 1 || bonus.percentages != tactical::CombatBonuses{}
                || bonus.ability_recharge.raw() <= -Fixed::scale || bonus.ability_recharge.raw() >= 0) return false;
        } else if (bonus.percentages == tactical::CombatBonuses{}) return false;
    }
    return true;
}

// LC-108: what a producer placed on the map as a capture point may sell: the capture-time card, and a named
// block switch (WRB-05) where the caller binds its recipients.
[[nodiscard]] bool placed_land_research(const units::UnitType* card, const bool switches) {
    if (!card || !card->production.upgrade_object) return false;
    if (switches && detail::land_reflector_upgrade(*card)) return true;
    return !card->production.battlefield_bonuses.empty()
        && card->production.battlefield_bonuses.front().capture_delta != Fixed{} && land_research_supported(*card);
}

// A space purchase is sold for its whole effect or not at all: nothing here beside its reveal or bounty rows.
[[nodiscard]] bool space_research_plain(const units::UnitType& type) {
    const auto& p = type.production;
    return p.upgrade_object && !p.level_up && !p.increments_tech && p.next_level.empty()
        && type.lua_script.empty() && type.abilities.empty() && type.team_abilities.empty()
        && type.special_abilities.empty() && type.team_special_abilities.empty() && type.special_unlocks.empty()
        && !type.consume_after_special_fire && type.team_type.empty()
        && p.income.empty() && p.income_bonuses.empty() && p.ability_enables.empty()
        && p.combat_bonuses.empty() && p.stealth_duration_bonuses.empty() && p.retreat_prevention.empty()
        && p.garrison_upgrades.empty();
}

// WBR-01, WST-03: the one authored node is an enabled, forward reveal multiplier.
[[nodiscard]] bool space_reveal_supported(const units::UnitType& type) {
    const auto& p = type.production;
    if (!space_research_plain(type) || !p.bounties.empty()
        || p.battlefield_bonuses.size() != 1 || type.inactive_abilities.size() != 1) return false;
    const auto& row = p.battlefield_bonuses.front();
    return row.enabled && !row.reverse && !row.special_weapons && row.reveal_delta != Fixed{} && row.defence == Fixed{}
        && row.stealth_delta == Fixed{} && row.capture_delta == Fixed{} && row.deploy_delta == Fixed{};
}

// WGCH-164: every authored node is a bounty row that can pay.
[[nodiscard]] bool space_bounty_supported(const units::UnitType& type) {
    const auto& p = type.production;
    return space_research_plain(type) && !p.weatherproof && p.battlefield_bonuses.empty() && !p.bounties.empty()
        && type.inactive_abilities.size() == p.bounties.size() && type.ground_only_abilities == 0
        && std::all_of(p.bounties.begin(), p.bounties.end(),
            [](const auto& row) { return row.percentage > Fixed{} && !row.factions.empty(); });
}

// PU-08: canonical names allow allocation-free heterogeneous WHD-05 lookup in workers.
[[nodiscard]] std::string income_name(std::string name) {
    for (auto& character : name)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    return name;
}

[[nodiscard]] core::Diagnostic failure(std::string message) {
    return detail::error(diagnostic_codes::input, "economy rules: " + std::move(message));
}

using tactical::economy_load::decimal;

void note_value(core::LoadNoteBuffer& notes, const char* code, const std::string& object,
    const std::string& tag, std::string authored, std::string effective, const std::string& message,
    const core::LoadAction action = core::LoadAction::clamped, const bool retail_default = false,
    const units::AuthoredSource* source = nullptr) {
    auto note = tactical::economy_load::make_note(code, object, tag, std::move(authored), std::move(effective),
        message, action, retail_default, diagnostic_codes::input);
    if (source) units::stamp_note(note, *source);
    notes.append(std::move(note));
}

// A pad uses the positive campaign cost when available and the multiplayer cost otherwise.
bool uses_campaign_price(const units::Production& costs, bool campaign, bool pad) {
    return campaign && (!pad || costs.build_cost_campaign.value_or(Fixed{}).raw() > 0);
}

// Filtering abilities can change row numbers. Keep the selected fields only until the normalizer runs.
using IncomeSources = std::map<std::pair<std::string_view, std::string_view>, std::vector<const units::AuthoredSource*>>;

struct StampContext {
    const units::UnitTables& tables;
    const IncomeSources& income;
    bool campaign{};
};

void stamp_normalized(const void* context, core::LoadNote& note, tactical::economy_load::Origin origin) {
    const auto& [tables, income, campaign] = *static_cast<const StampContext*>(context);
    const auto selected = income.find({note.object, note.tag});
    if (selected != income.end() && origin.row < selected->second.size()) {
        if (const auto* source = selected->second[origin.row]) units::stamp_note(note, *source);
        return;
    }
    const auto* type = tables.find(note.object);
    if (!type) return;
    std::string_view tag;
    if (note.tag == "purchase" || note.tag == "construction") {
        const bool pad = note.tag == "construction" || origin.kind == tactical::BuildKind::structure;
        tag = uses_campaign_price(type->production, campaign, pad)
            ? "Tactical_Build_Cost_Campaign" : "Tactical_Build_Cost_Multiplayer";
    } else if (note.tag == "Bounty") {
        tag = campaign && !tables.campaign_multiplayer ? "Override_Bounty_SP" : "Override_Bounty_MP";
    } else if (note.tag == "Bounty_Percentage") {
        tag = "Bounty_Percentage_Amount";
    } else if (note.tag == "stealth_duration") {
        tag = "Stealth_Duration_Multiplier";
    } else if (note.tag == "command_bonus" || note.tag == "upgrade_bonus") {
        tag = units::combat_bonus_tags[origin.stat];
    } else return;
    units::stamp_field(note, *type, tag, origin.row);
}

// #5382: an economy note names the node that authored the value: the type's own tag, or the GameConstants tag. The
// notes carry the name of the rule, so the tags that differ are mapped here. A type `tables` lacks is looked up in
// `other` (a land start keeps its starting types apart from its pads).
void stamp_economy_note(core::LoadNote& note, const units::UnitTables& tables, const units::UnitTables* other) {
    if (!note.file.empty()) return;
    if (note.object == "GameConstants" || note.object == "economy rules") {
        units::stamp_note(note, units::constant_source(tables, note.tag));
        return;
    }
    const auto* type = tables.find(note.object);
    if (!type && (note.tag == "purchase" || note.tag == "Tactical_Build_Time")) {
        for (const auto& company : tables.land_companies) {
            if (company.id != note.object) continue;
            const auto tag = note.tag == "purchase" ? "Tactical_Build_Cost_Multiplayer" : "Tactical_Build_Time_Seconds";
            if (const auto* source = units::field_source(company.economy_sources, tag)) units::stamp_note(note, *source);
            return;
        }
    }
    if (type == nullptr && other != nullptr) type = other->find(note.object);
    if (type == nullptr) return;
    constexpr std::array<std::pair<std::string_view, std::string_view>, 7> authored{{
        {"pad_rebuild_seconds", "Minimum_Time_Before_Pad_Can_Build_Again"},
        {"rebuild_frames", "Minimum_Time_Before_Pad_Can_Build_Again"},
        {"Build_Attachment", "Tactical_Build_Attachment_Bone_Name"},
        {"Tactical_Build_Time", "Tactical_Build_Time_Seconds"},
        {"AI_Tactical_Build_Time", "Tactical_Build_Time_Seconds"},
        {"Capture_Radius", "Capture_Point_Radius"},
        {"Capture_Time", "Capture_Point_Transition_Time_Seconds"},
    }};
    const auto named = std::find_if(authored.begin(), authored.end(), [&](const auto& row) { return row.first == note.tag; });
    units::stamp_note(note, units::economy_source(*type, named == authored.end() ? std::string_view(note.tag) : named->second));
}

Fixed duration(Fixed value, core::LoadNoteBuffer& notes, const char* code,
    const std::string& object, const char* tag, const bool allow_zero = false) {
    const auto effective = Fixed::from_raw(std::clamp(value.raw(), allow_zero ? std::int64_t{0} : Fixed::scale,
        86400 * Fixed::scale));
    if (effective != value) note_value(notes, code, object, tag, decimal(value), decimal(effective),
        "duration is out of range");
    return effective;
}

// WTA-45 (#735): what an AI player's difficulty does to its income and production time. Without a mounted
// difficulty table (synthetic content) both come from the selected difficulty of the unit tables.
struct AiEconomyScale final {
    Fixed credit;
    Fixed build_time;
};

// #3207 G1-c: the same conversion serves a land start (`land`), which reads Land_Build_Time_Multiplier.
[[nodiscard]] core::Result<AiEconomyScale> scaled_ai_economy(const StartInputs& inputs, const StartPlayer& player,
    AiEconomyScale scale, const bool land, core::LoadNoteBuffer& notes) {
    using Result = core::Result<AiEconomyScale>;
    if (player.human || !player.lobby || !inputs.difficulty || ai_player_type(inputs, player).empty()) return Result::success(scale);
    const auto adjustment = player_difficulty(inputs, player);
    const auto convert = [&](const script::numeric::LuaNumber value, const bool positive, const char* tag) {
        const auto converted = script::numeric::to_fixed(value);
        constexpr auto limit = (std::int64_t{1} << 32) * Fixed::scale;
        const auto lower = positive ? std::int64_t{1} : std::int64_t{0};
        const auto raw = converted ? converted.value().raw()
            : (value < script::numeric::LuaNumber{0} ? lower : limit);
        const auto effective = Fixed::from_raw(std::clamp(raw, lower, limit));
        if (!converted || effective != converted.value()) {
            char text[128]{};
            const auto size = script::numeric::ActiveBackend::format_lua(text, sizeof(text), value.repr);
            note_value(notes, "EAWR-LOAD-0350", player.faction, tag, std::string(text, std::min(size, sizeof(text) - 1)),
                decimal(effective), "AI difficulty multiplier is out of range or is not positive");
        }
        return effective;
    };
    scale.credit = convert(adjustment.credit, false, "Credit_Multiplier");
    scale.build_time = land ? convert(adjustment.land_build_time, true, "Land_Build_Time_Multiplier")
                            : convert(adjustment.space_build_time, true, "Space_Build_Time_Multiplier");
    return Result::success(scale);
}

[[nodiscard]] core::Result<AiEconomyScale> ai_economy_scale(
    const StartInputs& inputs, const StartPlayer& player, const units::UnitTables& tables, core::LoadNoteBuffer& notes) {
    const Fixed one = Fixed::from_raw(Fixed::scale);
    return scaled_ai_economy(inputs, player,
        AiEconomyScale{tables.ai_credit_multiplier.value_or(one), tables.pad_ai_build_multiplier.value_or(one)}, false, notes);
}

// PU-13: whole frames of `seconds` at 30 frames a second, rounded to nearest.
[[nodiscard]] std::uint32_t frames_of(const Fixed seconds) {
    const auto raw = seconds.raw() * 30;
    return static_cast<std::uint32_t>(std::max<std::int64_t>(0, (raw + Fixed::scale / 2) / Fixed::scale));
}

// PU-02: `value` per `interval_seconds`, paid every frame.
[[nodiscard]] core::Result<Fixed> per_frame(const Fixed value, const Fixed interval_seconds) {
    const auto frames = sim::math::multiply(interval_seconds, Fixed::from_raw(30 * Fixed::scale));
    if (!frames) return core::Result<Fixed>::failure(frames.error());
    return sim::math::divide(value, frames.value());
}

} // namespace

// LC-108 / WPR-33. A directly placed producer has no construction chain.
// Decode its effective menu in isolation so unrelated companies, streams and
// upgrade trees cannot enter the map through this additional load.
core::Result<void> load_land_capture_menus(
    LandStartInputs& inputs, units::LoadInput load, const std::span<const std::string> bodies) {
    using Result = core::Result<void>;
    if (load.campaign_scene || load.domain != tactical::BattleDomain::land || !load.catalog) return Result::success();
    auto& pads = inputs.pad_tables;
    const auto original_size = pads.units.size();
    load.types.clear();
    load.obstacles.clear();
    const auto body = [&](const std::string_view id) {
        return std::any_of(bodies.begin(), bodies.end(), [&](const std::string& name) { return detail::iequals(name, id); });
    };
    for (const auto& row : inputs.static_tables.land_static_objects) {
        if (!row.capture_point || !row.capture_radius || row.capture_radius->raw() <= 0
            || (pads.find(row.id) && !body(row.id)) || inputs.static_tables.find(row.id)
            || std::none_of(inputs.common.placements.begin(), inputs.common.placements.end(), [&](const auto& placed) {
                return is_map_object_placement(placed) && detail::iequals(placed.type, row.id);
            })) continue;
        const auto object = load.catalog->resolve_shared(row.id, data::Category::game_object);
        if (object && !object.value()->single_text("Tactical_Buildable_Objects_Multiplayer").empty())
            load.types.push_back(row.id);
    }
    if (load.types.empty()) return Result::success();
    load.script_named_types = false;
    // This load holds no building or vehicle, so the names are matched below with the battle's own types.
    load.keep_unmatched_switches = true;
    const auto decoded = units::load_unit_tables(load);
    if (!decoded) return Result::failure(decoded.error());
    const auto& tables = decoded.value();
    const auto authored_block = [&](const units::UnitType& card) {
        const auto& name = card.production.ability_enables.front().ability_name;
        const auto blocks = [&](const units::UnitType& unit) {
            return std::any_of(unit.special_abilities.begin(), unit.special_abilities.end(), [&](const auto& handler) {
                return handler.kind == tactical::SpecialAbilityKind::redirect_blaster && detail::iequals(handler.name, name);
            });
        };
        return std::any_of(pads.units.begin(), pads.units.end(), blocks)
            || (inputs.common.tables && std::any_of(inputs.common.tables->units.begin(), inputs.common.tables->units.end(), blocks));
    };
    for (const auto& id : load.types) {
        // WLEN-42: a destructible point keeps its pad-load body, but it sells this isolated menu only.
        if (body(id)) for (auto& unit : pads.units) if (detail::iequals(unit.id, id)) unit.production.buildable.clear();
        const auto* source = tables.find(id);
        if (!source || source->build_pad || source->under_construction) continue;
        auto groups = source->production.buildable;
        for (auto& group : groups) std::erase_if(group.types, [&](const auto& name) {
            const auto* card = tables.find(name);
            return !placed_land_research(card, true)
                || (!card->production.ability_enables.empty() && !authored_block(*card));
        });
        std::erase_if(groups, [](const auto& group) { return group.types.empty(); });
        if (groups.empty()) continue;
        if (pads.units.empty()) {
            pads.domain = tables.domain;
            pads.constants = tables.constants;
            pads.ai_credit_multiplier = tables.ai_credit_multiplier;
            pads.pad_ai_build_multiplier = tables.pad_ai_build_multiplier;
        }
        for (const auto& group : groups) for (const auto& name : group.types)
            if (!pads.find(name)) pads.units.push_back(*tables.find(name));
        // A menu is not a physical type. Keep it out of merge_land_pad_types,
        // capture influence, collision, durability and sensor discovery.
        auto& producer = inputs.static_tables.units.emplace_back();
        producer.id = source->id;
        producer.production.buildable = std::move(groups);
    }
    // Appending invalidates the name index for every ordinary pad lookup.
    if (pads.units.size() != original_size) pads.rebuild_unit_name_index();
    return Result::success();
}

core::Result<AiLandEconomy> land_ai_economy(
    const StartInputs& inputs, const StartPlayer& player, core::LoadNoteBuffer& notes) {
    const Fixed one = Fixed::from_raw(Fixed::scale);
    auto scale = scaled_ai_economy(inputs, player, AiEconomyScale{one, one}, true, notes);
    if (!scale) return core::Result<AiLandEconomy>::failure(scale.error());
    return core::Result<AiLandEconomy>::success(AiLandEconomy{scale.value().credit, scale.value().build_time});
}

core::Result<tactical::PadRules> capture_rules(const tactical::TacticalSetup& setup,
    const StartInputs& inputs, const units::UnitTables& tables, core::LoadNoteBuffer* load_notes) {
    using Result = core::Result<tactical::PadRules>;
    core::LoadNoteBuffer notes;
    tactical::PadRules rules;
    const units::ContentTypeSelection selection(tables);
    selection.emit_notes(tables, diagnostic_codes::input, &notes);
    for (const auto& player : setup.players) {
        const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(),
            [&](const StartFaction& entry) { return entry.neutral && faction_id(entry.name) == player.faction_id; });
        if (faction != inputs.factions.end()) rules.neutral = player.player_id;
    }
    for (const auto& type : tables.units) {
        if (!selection.keeps(type)) continue;
        // WBP-50: capture and palette queries use the projectile-collidable domain.
        rules.influence.push_back({type_id(type.id), type.influences_capture, type.construction_blocker,
            type.living_projectile_collision});
        if (type.tactical_respawn_seconds && type.tactical_respawn_seconds->raw() > 0) {
            const auto seconds = duration(*type.tactical_respawn_seconds, notes, "EAWR-LOAD-0351", type.id,
                "Tactical_Respawn_Time_In_Secs");
            rules.respawn.push_back({type_id(type.id), frames_of(seconds)});
        }
        // LC-92: a build pad is a pad profile whether or not it is a CAPTURE_POINT (build menu, WBP-07 proximity radius); only a
        // capture point captures. On land no pad captures until the land capture service (LE-CAPTURE) runs for pads: the land step
        // does not service them, and a capturing profile would require a declared neutral player that a land start does not always have.
        const bool land = tables.domain == sim::tactical::BattleDomain::land;
        // WGT-84: campaign fixtures can also supply a pad without proximity data.
        const bool campaign_pad = !land && tables.campaign_scene && type.build_pad && !type.capture_point;
        if (((type.capture_point || type.build_pad) && type.capture_radius && type.capture_seconds) || campaign_pad) {
            tactical::CaptureProfile profile;
            profile.type = type_id(type.id);
            profile.captures = !land && type.capture_point;
            profile.radius = type.capture_radius.value_or(Fixed{});
            profile.transition_seconds = type.capture_seconds.value_or(Fixed{});
            // The affiliation is kept for a capture point, so the land capture service finds it ready; a pad that is not one has none.
            if (type.capture_point) for (const auto& faction : inputs.factions) {
                // WBP-04: exact faction tokens, never substring affiliation matches.
                std::string text = type.affiliation;
                std::replace(text.begin(), text.end(), ',', ' ');
                std::istringstream names(text);
                std::string name;
                while (names >> name) if (detail::iequals(name, faction.name)) profile.affiliation.push_back(faction_id(name));
            }
            std::sort(profile.affiliation.begin(), profile.affiliation.end());
            profile.ownership_sticks = type.ownership_sticks;
            profile.community_property = type.community_property;
            profile.build_pad = type.build_pad;
            profile.destroy_when_child_dies = type.destroy_when_child_dies;
            if (type.pad_rebuild_seconds && type.pad_rebuild_seconds->raw() > 0) {
                profile.rebuild_frames = frames_of(duration(*type.pad_rebuild_seconds, notes, "EAWR-LOAD-0351",
                    type.id, "pad_rebuild_seconds"));
            }
            if (type.build_attachment.position) {
                const auto scale = type.scale_factor.value_or(Fixed::from_raw(Fixed::scale));
                bool degraded = false;
                std::string diagnostic;
                const auto scaled = [&](const Fixed value) {
                    const auto product = sim::math::multiply(value, scale);
                    if (product) return product.value();
                    degraded = true;
                    diagnostic = product.error().message;
                    constexpr auto limit = tactical::max_motion_coordinate * Fixed::scale;
                    return Fixed::from_raw((value.raw() < 0) != (scale.raw() < 0) ? -limit : limit);
                };
                const auto x = scaled(type.build_attachment.position->x);
                const auto y = scaled(type.build_attachment.position->y);
                const auto z = scaled(type.build_attachment.position->z);
                const bool bad_turn = y.raw() == std::numeric_limits<std::int64_t>::min();
                const auto turned_x = bad_turn ? tactical::max_motion_coordinate * Fixed::scale : -y.raw();
                profile.attachment = {Fixed::from_raw(turned_x), x, z}; // WBP-13, R-ROT-01
                if (degraded || bad_turn) note_value(notes, "EAWR-LOAD-0361", type.id, "Build_Attachment",
                    decimal(type.build_attachment.position->x) + "," + decimal(type.build_attachment.position->y)
                        + "," + decimal(type.build_attachment.position->z) + " scale " + decimal(scale),
                    decimal(profile.attachment.x) + "," + decimal(profile.attachment.y) + "," + decimal(profile.attachment.z),
                    diagnostic.empty() ? "attachment rotation is out of range" : diagnostic);

            }
            rules.capture.push_back(std::move(profile));
        }
    }
    for (const auto& obstacle : tables.obstacles) {
        rules.influence.push_back({type_id(obstacle.id), obstacle.influences_capture, obstacle.construction_blocker,
            obstacle.living_projectile_collision});
    }
    // WHZ-40: the opening delay belongs to single-player campaign space battles. The condition is the one the content
    // identity uses, so a battle whose timing differs never shares an identity with one that has no delay.
    if (tables.campaign_scene && !tables.campaign_multiplayer && tables.domain == sim::tactical::BattleDomain::space
        && !rules.capture.empty()) {
        constexpr const char* tag = "Space_Capture_Allowed_Countdown_Seconds";
        // The unit tables read this constant (load_constants); a missing one keeps the stock 30 seconds and leaves a note.
        const auto authored = tables.constants.space_capture_countdown;
        if (!authored) note_value(notes, "EAWR-LOAD-0352", "GameConstants", tag, "missing", "30",
            "the space capture countdown is absent; the stock value is used", core::LoadAction::default_used, true);
        rules.capture_countdown_frames = frames_of(duration(authored.value_or(Fixed::from_raw(30 * Fixed::scale)),
            notes, "EAWR-LOAD-0351", "GameConstants", tag, true));
    }
    const auto by_type = [](const auto& a, const auto& b) { return a.type < b.type; };
    std::sort(rules.capture.begin(), rules.capture.end(), by_type);
    if (load_notes) {
        core::LoadNoteCollector collected;
        collected.merge(notes);
        for (auto note : collected.snapshot()) {
            stamp_economy_note(note, tables, inputs.tables);
            load_notes->append(std::move(note));
        }
    }
    std::sort(rules.influence.begin(), rules.influence.end(), by_type);
    std::sort(rules.respawn.begin(), rules.respawn.end(), by_type);
    return Result::success(std::move(rules));
}

static core::Result<tactical::EconomyRules> build_economy_rules(
    const SkirmishStart& start, const StartInputs& inputs, const units::UnitTables& tables, const bool campaign,
    const LandStartBindings* land_bindings, std::span<const units::UnitType> placed_menus, const bool bind_reflectors) {
    using Result = core::Result<tactical::EconomyRules>;
    const auto land_candidate = [bind_reflectors](const units::UnitType& type) {
        return land_research_supported(type) || (bind_reflectors && detail::land_reflector_upgrade(type));
    };
    core::LoadNoteBuffer notes;
    for (const auto& note : inputs.placement_load_notes) notes.append(note);
    const auto read = [&tables](const std::string_view tag) -> std::optional<Fixed> {
        for (const auto& constant : tables.constants.scalars)
            if (constant.tag == tag && constant.value) return constant.value;
        return std::nullopt;
    };
    const auto scalar = [&read, &notes](const std::string_view tag, const std::int64_t fallback) -> Fixed {
        const auto value = read(tag);
        if (!value) {
            // LSA-P5: omitted constants retain defaults; values from stock GameConstants.xml.
            note_value(notes, "EAWR-LOAD-0352", "GameConstants", std::string(tag), "missing", std::to_string(fallback),
                "needs Tactical_Build_Time_Multiplier and the Space_Elevated_Vulnerability constants",
                core::LoadAction::default_used, true);
        }
        return value.value_or(Fixed::from_raw(fallback * Fixed::scale));
    };
    // xml-fallback: Tactical_Build_Time_Multiplier
    const auto build_multiplier = scalar("Tactical_Build_Time_Multiplier", 1);
    // xml-fallback: Space_Elevated_Vulnerability_Factor
    const auto vulnerability = scalar("Space_Elevated_Vulnerability_Factor", -3);
    // xml-fallback: Space_Elevated_Vulnerability_Duration
    const auto vulnerable_seconds = scalar("Space_Elevated_Vulnerability_Duration", 5);
    // xml-fallback: Space_Reinforcement_Collision_Check_Distance
    const auto collision_distance = scalar("Space_Reinforcement_Collision_Check_Distance", 200);
    if (start.match.start_tech < 0 || start.match.max_tech < start.match.start_tech) {
        return Result::failure(failure("invalid lobby tech levels"));
    }
    tactical::EconomyRules rules;
    IncomeSources income_sources;
    std::map<tactical::TypeId, tactical::UpgradeProfile> mine_research;
    const units::ContentTypeSelection selection(tables);
    std::vector<const units::UnitType*> command_targets;
    for (const auto& target : tables.units)
        if (selection.keeps(target) && !tables.is_script_named(target.id)) command_targets.push_back(&target);
    // The pad load owns land menus. Selected starting companies may bring additional bodies.
    std::optional<units::ContentTypeSelection> starting;
    if (tables.domain == tactical::BattleDomain::land && inputs.tables && inputs.tables != &tables)
        starting.emplace(*inputs.tables);
    // LC-82: a formation's live root uses the company ID. Match the company
    // precedence in the land adapter even if a pad offers a second definition.
    std::map<tactical::TypeId, std::string_view> team_names;
    if (tables.domain == tactical::BattleDomain::land && !campaign) {
        const auto index_teams = [&](const auto& source) {
            for (const auto& company : source.land_companies)
                team_names.try_emplace(type_id(company.id), company.team_type);
        };
        if (starting) index_teams(*inputs.tables);
        index_teams(tables);
    }
    rules.campaign = campaign;
    for (const auto& type : tables.units) if (selection.keeps(type)) rules.load_notes.type_names.emplace(type_id(type.id), type.id);
    for (const auto& type : tables.obstacles) rules.load_notes.type_names.emplace(type_id(type.id), type.id);
    rules.match_policy = replay_policy(start.match);
    rules.disabled_types = roster_disabled_types();
    auto capture = capture_rules(start.setup, inputs, tables, &notes);
    if (!capture) return Result::failure(capture.error());
    rules.pads = std::move(capture).value();
    // Skirmish starts also expose their resolved lobby names. Retain this exact
    // binding for callers that construct the economy before the setup player table.
    for (const auto& player : start.players) {
        const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(),
            [&](const StartFaction& entry) { return entry.neutral && detail::iequals(entry.name, player.faction); });
        if (faction != inputs.factions.end()) rules.pads.neutral = player.player.player_id;
    }
    rules.collision_distance = collision_distance; // WR-25

    // MAT-15: a demo battle's players keep an account (the reinforcement pool) without a lobby slot,
    // credits, income or a start marker.
    const bool attract = start.setup.attract_pool.has_value();
    // PU-01, PU-21, PU-34: the lobby players.
    for (const auto& player : start.players) {
        if (campaign) continue; // WGT-27: supplied galactic accounts, never lobby allocation
        if (!player.lobby && !attract) continue;
        const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(),
            [&](const StartFaction& entry) { return detail::iequals(entry.name, player.faction); });
        // MAT-15: neutral has no pool account and needs no AI difficulty data.
        if (attract && faction != inputs.factions.end() && faction->neutral) continue;
        if (!player.human && !tables.ai_credit_multiplier) {
            note_value(notes, "EAWR-LOAD-0353", player.faction, "Credit_Multiplier", "missing", "1",
                "AI credits require selected difficulty data", core::LoadAction::default_used, true);
        }
        if (!player.human && !tables.pad_ai_build_multiplier) note_value(notes, "EAWR-LOAD-0353", player.faction,
            "Space_Build_Time_Multiplier", "missing", "1", "AI construction needs selected difficulty build-time data",
            core::LoadAction::default_used, true);
        const auto scale = ai_economy_scale(inputs, player, tables, notes);
        if (!scale) return Result::failure(scale.error());
        // A demo player of a faction with no unit cap (neutral objects, or content that sets none) holds no
        // pool; the battle still runs, it just does not refill that player.
        if (attract && (faction == inputs.factions.end() || !faction->space_unit_cap)) continue;
        if (faction == inputs.factions.end() || !faction->space_unit_cap) {
            // Class C: no sourced retail cap default. Zero keeps the account and all
            // placed units, while preventing unbounded new reinforcement admission.
            note_value(notes, "EAWR-LOAD-0353", player.faction, "Space_Tactical_Unit_Cap", "missing", "0",
                faction == inputs.factions.end() ? "player faction is absent; using zero unit cap"
                    : "faction has no Space_Tactical_Unit_Cap", core::LoadAction::default_used);
        }
        if (attract) {
            rules.players.push_back(tactical::EconomyPlayer{
                player.player.player_id, Fixed{}, (faction != inputs.factions.end() ? faction->space_unit_cap.value_or(0) : 0), true, Fixed{}});
            rules.players.back().start_tech = static_cast<std::uint32_t>(start.match.start_tech);
            rules.players.back().max_tech = static_cast<std::uint32_t>(start.match.max_tech);
            rules.players.back().credit_multiplier = scale.value().credit;
            rules.players.back().ai_build_time_multiplier = rules.players.back().ai ? scale.value().build_time : Fixed::from_raw(Fixed::scale);
            continue;
        }
        const auto marker = std::find_if(start.markers.begin(), start.markers.end(), [&](const StartMarker& entry) {
            return entry.use == MarkerUse::spawn && entry.player == player.player.player_id;
        });
        // WSS-54: overflow still gets an account. Project mapping: zero yaw for retail's
        // unassigned zero facing vector; equivalence of those representations is unverified.
        const auto yaw = marker == start.markers.end() ? Fixed{} : marker->yaw_degrees;
        rules.players.push_back(tactical::EconomyPlayer{
            player.player.player_id, start.match.credits, (faction != inputs.factions.end() ? faction->space_unit_cap.value_or(0) : 0), !player.human, yaw});
        rules.players.back().start_tech = static_cast<std::uint32_t>(start.match.start_tech);
        rules.players.back().max_tech = static_cast<std::uint32_t>(start.match.max_tech);
        rules.players.back().credit_multiplier = scale.value().credit;
        rules.players.back().ai_build_time_multiplier = rules.players.back().ai ? scale.value().build_time : Fixed::from_raw(Fixed::scale);
    }
    std::sort(rules.players.begin(), rules.players.end(),
        [](const tactical::EconomyPlayer& left, const tactical::EconomyPlayer& right) { return left.player < right.player; });
    if (campaign && start.setup.campaign) rules.players = start.setup.campaign->players;
    if (!campaign && !attract) {
        // PU-06: the bonus needs three teams that hold an account; neutral objects have none. With four or more it pays nothing.
        std::set<tactical::TeamId> teams;
        for (const auto& player : start.players)
            if (std::any_of(rules.players.begin(), rules.players.end(),
                    [&](const auto& account) { return account.player == player.player.player_id; })) teams.insert(player.player.team_id);
        if (teams.size() >= 3) rules.losing_team_bonus = tables.constants.losing_team_bonus;
    }

    const auto pad_price = [campaign](const auto& production) {
        // WBP-11/31: both debit and generic sale cost use a positive campaign price, else MP.
        return uses_campaign_price(production, campaign, true)
            ? *production.build_cost_campaign : production.build_cost_multiplayer.value_or(Fixed{});
    };

    if (campaign || tables.domain != tactical::BattleDomain::land || start.setup.domain != tactical::BattleDomain::land)
        placed_menus = {};
    // Victim values exist where a source can collect them: every campaign, and a
    // skirmish whose content sells a bounty card (multiplayer values).
    const bool land_bounty = !campaign && tables.domain == tactical::BattleDomain::land
        && start.setup.domain == tactical::BattleDomain::land
        && std::any_of(tables.units.begin(), tables.units.end(),
            [](const units::UnitType& type) { return !type.production.bounties.empty(); });
    // Only a card an ordinary producer sells binds its rows: a script-created one keeps its creation (SSU-03),
    // and a lookup-only producer shapes no rule (SSU-09).
    std::set<tactical::TypeId> space_bounties;
    if (!campaign && tables.domain == tactical::BattleDomain::space)
        for (const auto& type : tables.units) if (selection.keeps(type) && !tables.is_script_named(type.id))
            for (const auto& group : type.production.buildable) for (const auto& name : group.types)
                if (const auto* card = selection.find(name); card && space_bounty_supported(*card))
                    space_bounties.insert(type_id(card->id));
    // WGCH-65: a negative authored override falls back to the largest category default.
    const auto victim_value = [&tables](const units::UnitType& type, const bool multiplayer) {
        auto bounty = (multiplayer ? type.bounty_mp : type.bounty_sp).value_or(Fixed::from_raw(-Fixed::scale));
        if (bounty < Fixed{}) {
            bounty = {};
            for (const auto& row : multiplayer ? tables.constants.bounty_mp : tables.constants.bounty_sp)
                if ((type.category_bits & row.category) != 0) bounty = std::max(bounty, row.value);
        }
        return bounty;
    };
    // The pad load has the structures; the companies' members are in the start's own tables.
    if (land_bounty && inputs.tables && inputs.tables != &tables) {
        std::set<tactical::TypeId> own;
        for (const auto& type : tables.units) if (selection.keeps(type)) own.insert(type_id(type.id));
        for (const auto& type : inputs.tables->units)
            if (own.insert(type_id(type.id)).second)
                rules.bounty_values.emplace_back(type_id(type.id), victim_value(type, true));
    }
    for (std::size_t index = 0; index < tables.units.size() + placed_menus.size(); ++index) {
        const bool placed = index >= tables.units.size();
        const auto& type = placed ? placed_menus[index - tables.units.size()] : tables.units[index];
        if (!placed && !selection.keeps(type)) continue;
        const auto& production = type.production;
        if ((campaign || land_bounty || !space_bounties.empty()) && !placed)
            rules.bounty_values.emplace_back(type_id(type.id),
                victim_value(type, !campaign || tables.campaign_multiplayer));
        if (!type.company_members.empty() && !type.deployed_space_type.empty()) {
            tactical::HeroDeployment hero{type_id(type.id), type_id(type.deployed_space_type), {}};
            if (type.creates_carried_heroes) {
                for (const auto& member : type.company_members) {
                    if (member.named_hero || member.generic_hero)
                        hero.riders.push_back({type_id(member.type), member.named_hero, member.generic_hero});
                }
            }
            rules.heroes.push_back(std::move(hero));
        }
        if (type.tactical_sale) {
            rules.pad_sales.push_back({type_id(type.id),
                type.tactical_sell_percentage.value_or(Fixed::from_raw(Fixed::scale / 2))});
        }
        if (type.under_construction && !type.constructed_type.empty() && production.build_time_seconds) {
            const auto bounded = duration(*production.build_time_seconds, notes, "EAWR-LOAD-0354", type.id, "Tactical_Build_Time");
            const auto whole_seconds = bounded.trunc_to_integer();
            const auto seconds = static_cast<std::uint32_t>(whole_seconds);
            if (!tables.pad_ai_build_multiplier) note_value(notes, "EAWR-LOAD-0353", type.id,
                "Space_Build_Time_Multiplier", "missing", "1", "pad construction needs difficulty build-time data",
                core::LoadAction::default_used, true);
            // WBP-15: truncate before and after the AI multiplier. Zero remains valid.
            const auto ai_time = sim::math::multiply(Fixed::from_raw(whole_seconds * Fixed::scale),
                tables.pad_ai_build_multiplier.value_or(Fixed::from_raw(Fixed::scale)));
            const auto ai_effective = duration(ai_time ? ai_time.value() : Fixed::from_raw(86400 * Fixed::scale),
                notes, "EAWR-LOAD-0354", type.id, "AI_Tactical_Build_Time", true);
            if (!ai_time) note_value(notes, "EAWR-LOAD-0354", type.id, "AI_Tactical_Build_Time", "overflow", "86400",
                "AI pad build duration is out of range");
            const auto ai_seconds = static_cast<std::uint32_t>(ai_effective.trunc_to_integer());
            rules.pads.construction.push_back({type_id(type.id), type_id(type.constructed_type),
                pad_price(production), seconds, ai_seconds, type.child_persists});
        }
        // PU-10 to PU-13, PU-20: one menu per faction group of a station's list.
        for (const auto& group : campaign ? production.buildable_campaign : production.buildable) {
            tactical::StationMenu menu;
            menu.station = type_id(type.id);
            // WPR-33/WBP-33: the authored menu admits ordinary producers independently
            // of object class, income or capture behavior; construction has its own route.
            menu.station_producer = !type.build_pad && !type.under_construction;
            menu.faction = faction_id(group.faction);
            menu.next_level = production.next_level.empty() ? 0 : type_id(production.next_level);
            auto production_build_multiplier = build_multiplier;
            if (!type.build_pad && campaign && start.setup.campaign) {
                const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(),
                    [&](const auto& row) { return faction_id(row.name) == menu.faction; });
                // WGCH-204: multiply seconds before converting to whole frames, once.
                const auto scaled = sim::math::multiply(build_multiplier,
                    faction == inputs.factions.end() ? Fixed::from_raw(Fixed::scale)
                        : faction->corruption_production_time[start.setup.campaign->corrupted ? 0U : 1U]);
                if (!scaled) return Result::failure(scaled.error());
                production_build_multiplier = scaled.value();
            }
            for (const auto& name : group.types) {
                tactical::BuildOption option;
                option.type = type_id(name);
                // WSS-29/30: one policy gate removes listing and authoritative
                // eligibility for both humans and AI; placed objects are unaffected.
                if ((!start.match.allow_heroes && std::binary_search(inputs.named_heroes.begin(), inputs.named_heroes.end(), option.type))
                    || (!start.match.allow_superweapons && std::binary_search(inputs.superweapons.begin(), inputs.superweapons.end(), option.type))) continue;
                option.disabled_reason = roster_disabled_reason(name);
                const auto* built = selection.find(name);
                // LC-108: a placed menu contributes capture research and bound
                // block switches only, even when the pad table also binds this
                // name at a regular factory.
                if (placed && !placed_land_research(built, bind_reflectors)) continue;
                if (built != nullptr && built->production.level_up && menu.next_level != 0
                    && rules.disabled_types.contains(menu.next_level)) {
                    option.disabled_reason = roster_disabled_reason(production.next_level);
                }
                if (built == nullptr) {
                    // LR4-05/06 (#6993): on land a producer's menu names companies, which are decoded as land companies, not as type rows.
                    // Cost, time, queue, limits and prerequisites are the company object's own; a finished company joins the pool.
                    const auto company = tables.domain != sim::tactical::BattleDomain::land ? tables.land_companies.end()
                        : std::find_if(tables.land_companies.begin(), tables.land_companies.end(),
                            [&](const units::LandCompany& row) { return detail::iequals(row.id, name); });
                    if (company != tables.land_companies.end()) {
                        rules.load_notes.type_names.emplace(option.type, company->id);
                        const auto& costs = company->production;
                        option.queue = detail::iequals(costs.production_queue, "Tactical_Upgrades") ? tactical::BuildQueue::upgrades
                                                                                                      : tactical::BuildQueue::units;
                        option.requirements = {costs.lifetime_player, costs.current_player, costs.lifetime_allies, costs.current_allies, {}};
                        for (const auto& prerequisite : costs.prerequisites) option.requirements.prerequisites.push_back(type_id(prerequisite));
                        option.price = costs.build_cost_multiplayer.value_or(Fixed{});
                        if (costs.build_time_seconds) {
                            const auto seconds = sim::math::multiply(*costs.build_time_seconds, production_build_multiplier);
                            const bool invalid_time = !seconds || seconds.value().raw() <= 0
                                || seconds.value().raw() > 86400 * Fixed::scale;
                            if (invalid_time) {
                                note_value(notes, "EAWR-LOAD-0355", company->id, "Tactical_Build_Time",
                                    decimal(*costs.build_time_seconds), "unavailable offer",
                                    "purchase build duration is out of range", core::LoadAction::skipped_object);
                                option.disabled_reason = "Invalid purchase build time";
                            } else option.build_frames = frames_of(seconds.value());
                            option.ai_build_frames = option.build_frames;
                        }
                        option.population = company->population_value.value_or(0);
                        option.available = option.disabled_reason.empty() && option.price.raw() > 0 && option.build_frames > 0
                            && !company->members.empty();
                        if (!option.available && option.disabled_reason.empty())
                            option.disabled_reason = "Not available yet: this company has no purchase price or build time in the game data.";
                        menu.options.push_back(option);
                        continue;
                    }
                    // Not a table type: an upgrade object, listed but not built in M2 (#540).
                    option.kind = tactical::BuildKind::upgrade;
                    if (option.disabled_reason.empty()) option.disabled_reason = std::string(unsupported_upgrade_reason);
                    menu.options.push_back(option);
                    continue;
                }
                const auto& costs = built->production;
                if (type.build_pad) {
                    // WBP-11/12/15: no queue multiplier, population or station gates.
                    if (option.disabled_reason.empty()) option.disabled_reason = roster_disabled_reason(built->constructed_type);
                    option.kind = tactical::BuildKind::structure;
                    option.price = pad_price(costs);
                    const auto seconds = costs.build_time_seconds
                        ? duration(*costs.build_time_seconds, notes, "EAWR-LOAD-0354", built->id, "Tactical_Build_Time").trunc_to_integer() : 0;
                    option.build_frames = static_cast<std::uint32_t>(std::max<std::int64_t>(0, seconds)) * 30;
                    option.ai_build_frames = option.build_frames;
                    option.available = option.disabled_reason.empty() && built->under_construction
                        && option.price.raw() >= 0 && option.build_frames > 0;
                    menu.options.push_back(option);
                    continue;
                }
                if (costs.upgrade_object) option.kind = tactical::BuildKind::upgrade;
                option.requirements = {costs.lifetime_player, costs.current_player, costs.lifetime_allies, costs.current_allies, {}};
                for (const auto& prerequisite : costs.prerequisites) option.requirements.prerequisites.push_back(type_id(prerequisite));
                // WPR-63: resolve the authored successor chain once, never while drawing cards.
                auto successor = costs.next_upgrade;
                while (!successor.empty()) {
                    const auto id = type_id(successor);
                    if (id == option.type || std::find(option.higher_upgrades.begin(), option.higher_upgrades.end(), id)
                        != option.higher_upgrades.end()) break;
                    option.higher_upgrades.push_back(id);
                    const auto* higher = selection.find(successor);
                    successor = higher != nullptr ? higher->production.next_upgrade : std::string{};
                }
                option.queue = detail::iequals(costs.production_queue, "Tactical_Upgrades") ? tactical::BuildQueue::upgrades
                                                                                              : tactical::BuildQueue::units;
                option.price = (campaign ? costs.build_cost_campaign : costs.build_cost_multiplayer).value_or(Fixed{});
                if (costs.build_time_seconds) {
                    const auto seconds = sim::math::multiply(*costs.build_time_seconds, production_build_multiplier);
                    const bool invalid_time = !seconds || seconds.value().raw() <= 0
                        || seconds.value().raw() > 86400 * Fixed::scale;
                    if (invalid_time) {
                        note_value(notes, "EAWR-LOAD-0355", built->id, "Tactical_Build_Time",
                            decimal(*costs.build_time_seconds), "unavailable offer",
                            "purchase build duration is out of range", core::LoadAction::skipped_object);
                        option.disabled_reason = "Invalid purchase build time";
                    } else option.build_frames = frames_of(seconds.value());
                    option.ai_build_frames = option.build_frames; // SK-42: Normal's Space_Build_Time_Multiplier is 1
                }
                option.population = units::population_in_space(costs.population_value, costs.space_override_population_value);
                const auto* deployed = built->deployed_space_type.empty() ? nullptr : selection.find(built->deployed_space_type);
                option.available = option.disabled_reason.empty() && option.price.raw() > 0 && option.build_frames > 0
                    && (costs.upgrade_object || built->hull.has_value() || !built->members.empty()
                        || (deployed != nullptr && (deployed->hull.has_value() || !deployed->members.empty())));
                // WPR-22/33: effect-free prerequisite tokens still complete as owned
                // objects. Replacing the previous level (WPR-22 step 4) is applied by
                // the session, so a token that replaces a token (a mod's faction or
                // doctrine choice, legacy #10523) is supported too. Authored effects outside our implemented subsystems remain
                // a project availability limit, rather than becoming paid no-ops.
                // WPR-15/16 (#6863): an upgrade-owned income stream pays from the held upgrade object, so a
                // valid automatic stream is not an unsupported effect (the loader below skips an invalid one, and
                // an activated stream waits for its activation rule). Every authored ability node is also listed
                // in inactive_abilities; the stream's own nodes are the only ones allowed there. The loader keeps one
                // stream per source type, so an upgrade authoring several streams stays gated (a second stream would
                // be a paid no-op).
                const bool income_streams = costs.income.size() <= 1 && std::all_of(costs.income.begin(), costs.income.end(), [&](const auto& stream) {
                    return stream.base_value && stream.interval_seconds && stream.interval_seconds->raw() > 0
                        && tactical::automatic_ability_style(stream.activation_style, start.setup.domain, !campaign);
                });
                const bool only_stream_nodes = std::all_of(built->inactive_abilities.begin(), built->inactive_abilities.end(),
                    [&](const std::string& node) {
                        return income_streams && !costs.income.empty()
                            && node.rfind("Income_Stream_Ability", 0) == 0;
                    });
                const bool no_other_effects = built->abilities.empty()
                    && built->special_abilities.empty() && built->team_abilities.empty() && built->team_special_abilities.empty()
                    && built->special_unlocks.empty() && !built->consume_after_special_fire
                    && costs.income_bonuses.empty() && costs.bounties.empty()
                    && !costs.level_up && !costs.increments_tech && costs.next_level.empty()
                    && costs.combat_bonuses.empty() && costs.stealth_duration_bonuses.empty()
                    && costs.battlefield_bonuses.empty() && costs.ability_enables.empty();
                const bool effect_free = only_stream_nodes && no_other_effects;
                const bool ground_only = built->abilities.empty() && built->team_abilities.empty()
                    && built->team_special_abilities.empty() && built->lua_script.empty()
                    && !built->consume_after_special_fire && !costs.level_up && !costs.increments_tech
                    && costs.next_level.empty() && costs.removes_previous.empty()
                    && start.setup.domain == tactical::BattleDomain::space && !built->inactive_abilities.empty()
                    && built->ground_only_abilities == built->inactive_abilities.size();
                const auto mine = costs.upgrade_object && !costs.income_bonuses.empty() && !campaign
                    && tables.domain == tactical::BattleDomain::land && start.setup.domain == tactical::BattleDomain::land
                    ? detail::land_income_modifier(type, *built, menu.station) : std::nullopt;
                // WSL-49: skirmish only. A script on the same upgrade object is not run yet, so it must not be sold on
                // the garrison effect alone.
                const bool garrison = !campaign && built->lua_script.empty() && !costs.garrison_upgrades.empty();
                const bool land_capture = !campaign && tables.domain == tactical::BattleDomain::land
                    && start.setup.domain == tactical::BattleDomain::land
                    && !costs.battlefield_bonuses.empty() && land_research_supported(*built);
                const bool land_bounty_card = !campaign && tables.domain == tactical::BattleDomain::land
                    && start.setup.domain == tactical::BattleDomain::land
                    && !costs.bounties.empty() && land_research_supported(*built);
                const bool weatherproof = !campaign && tables.domain == tactical::BattleDomain::land
                    && start.setup.domain == tactical::BattleDomain::land
                    && costs.weatherproof && land_research_supported(*built);
                const bool space_reveal = !campaign && tables.domain == tactical::BattleDomain::space
                    && space_reveal_supported(*built);
                const bool space_bounty = space_bounties.contains(type_id(built->id));
                // WBP-25: an absent source selects no stream. Add only standalone automatic
                // skirmish cards. Mixed cards still qualify through their supported effects below.
                const bool standalone_modifiers = costs.upgrade_object && !campaign && !costs.income_bonuses.empty()
                    && tables.domain == tactical::BattleDomain::space && start.setup.domain == tactical::BattleDomain::space
                    && built->lua_script.empty() && built->abilities.empty() && built->team_abilities.empty()
                    && built->special_abilities.empty() && built->team_special_abilities.empty() && built->special_unlocks.empty()
                    && !built->consume_after_special_fire && built->team_type.empty() && costs.income.empty()
                    && !costs.level_up && !costs.increments_tech && costs.next_level.empty() && costs.bounties.empty()
                    && costs.ability_enables.empty() && costs.combat_bonuses.empty() && costs.stealth_duration_bonuses.empty()
                    && costs.battlefield_bonuses.empty() && costs.garrison_upgrades.empty() && costs.retreat_prevention.empty()
                    && built->inactive_abilities.size() == costs.income_bonuses.size()
                    && std::all_of(costs.income_bonuses.begin(), costs.income_bonuses.end(), [&](const auto& bonus) {
                        return bonus.target_source.empty()
                            && tactical::automatic_ability_style(bonus.activation_style, start.setup.domain, true);
                    });
                const bool unsupported = !standalone_modifiers
                    && !mine && !space_reveal && !space_bounty && !land_capture && !land_bounty_card && !weatherproof
                    && !effect_free && !garrison && !costs.level_up
                    && costs.combat_bonuses.empty() && costs.ability_enables.empty()
                    && !costs.increments_tech
                    && costs.stealth_duration_bonuses.empty() && (!campaign || costs.bounties.empty())
                    && std::none_of(built->special_unlocks.begin(), built->special_unlocks.end(),
                        [](const units::UnitType::SpecialUnlock& unlock) { return unlock.enable; })
                    && std::none_of(costs.income_bonuses.begin(), costs.income_bonuses.end(), [&](const units::IncomeBonus& bonus) {
                        if (!tactical::automatic_ability_style(bonus.activation_style, start.setup.domain, !campaign))
                            return false;
                        if (bonus.target_source.empty()) return false;
                        // WBP-25: the value is one type name, never split. A list such as "A,B" names no type:
                        // the original still sells the research, which then raises no stream.
                        if (selection.find(bonus.target_source) == nullptr) return true;
                        return std::any_of(tables.units.begin(), tables.units.end(), [&](const units::UnitType& target) {
                            return selection.keeps(target) && !target.production.income.empty()
                                && selection.find(bonus.target_source) == &target;
                        });
                    });
                if (costs.upgrade_object && unsupported) {
                    option.available = false;
                    // The icon must not look buyable (legacy #6809): the card shows its disabled state and why.
                    if (option.disabled_reason.empty()) option.disabled_reason = std::string(unsupported_upgrade_reason);
                }
                if (costs.upgrade_object && ground_only) {
                    option.available = false;
                    if (option.disabled_reason.empty() || option.disabled_reason == unsupported_upgrade_reason)
                        option.disabled_reason = "Only works in ground battles";
                }
                if (costs.upgrade_object && tables.domain == tactical::BattleDomain::land) {
                    if (option.disabled_reason.empty()) {
                        if (campaign || start.setup.domain != tactical::BattleDomain::land
                            || (!mine && !land_candidate(*built)))
                            option.disabled_reason = "This research effect is not supported in land battles.";
                        else if (!detail::iequals(costs.production_queue, "Tactical_Units")
                            && !detail::iequals(costs.production_queue, "Tactical_Upgrades"))
                            option.disabled_reason = "This research has no tactical production queue.";
                        else if (!option.available)
                            option.disabled_reason = "This research has no valid purchase price or build time.";
                    }
                    option.available = option.available && option.disabled_reason.empty();
                    if (mine && option.available) {
                        auto& profile = mine_research[option.type];
                        profile.type = option.type;
                        profile.removes_previous = costs.removes_previous.empty() ? 0 : type_id(costs.removes_previous);
                        if (profile.income_modifiers.empty() || profile.income_modifiers.front() != *mine)
                            profile.income_modifiers.push_back(*mine);
                    }
                }
                // RG-04 (#10859, #6884): last, so every more specific reason above wins.
                if (!option.available && option.disabled_reason.empty())
                    option.disabled_reason = option.price.raw() > 0 && option.build_frames > 0
                        ? "Not available yet: this entry has no hull or members in the game data."
                        : "Not available yet: this entry has no purchase price or build time in the game data.";
                menu.options.push_back(option);
            }
            rules.menus.push_back(std::move(menu));
        }
        if (placed) continue;
        if (!production.upgrade_object) {
            append_combat_sources(rules.command_bonuses, type, command_targets);
            // WBR-01: reuse the source-owned player ledger for automatic live-body
            // reveal. Campaign locks and carried sources bind in WGT-49..51 instead.
            if (!campaign && tables.domain == tactical::BattleDomain::space) {
                auto slot = static_cast<std::uint32_t>(production.combat_bonuses.size());
                for (const auto& authored : production.battlefield_bonuses) {
                    if (authored.reveal_delta == Fixed{} && authored.stealth_delta == Fixed{}
                        && authored.capture_delta == Fixed{} && !authored.special_weapons) continue;
                    tactical::CommandBonusProfile profile;
                    profile.type = type_id(type.id); profile.slot = slot++;
                    profile.battlefield = true; profile.apply_to_self = true;
                    profile.all_allies = authored.all_allies; profile.reveal_delta = authored.reveal_delta;
                    profile.stealth_delta = authored.stealth_delta; profile.capture_delta = authored.capture_delta;
                    profile.special_weapons = authored.special_weapons;
                    // WBR-04/05: a disabled handler can be switched on later, and a reversed one acts once it has ended.
                    profile.ability_name = core::to_lower(authored.name);
                    profile.initially_enabled = authored.enabled; profile.reverse = authored.reverse;
                    profile.bonus.stacking_category = authored.category;
                    profile.bonus.applicable.push_back(profile.type);
                    for (const auto& player : start.setup.players) profile.enabled_players.push_back(player.player_id);
                    rules.command_bonuses.push_back(std::move(profile));
                }
            }
        }
        if (production.upgrade_object && (tables.domain != tactical::BattleDomain::land
            || (!campaign && land_candidate(type)))) {
            tactical::UpgradeProfile upgrade;
            upgrade.purchase_only_bounties = space_bounties.contains(type_id(type.id));
            if (campaign || land_bounty || upgrade.purchase_only_bounties) for (const auto& authored : production.bounties) {
                tactical::UpgradeProfile::Bounty bounty;
                bounty.percentage = authored.percentage; bounty.category = authored.category; bounty.all_allies = authored.all_allies;
                for (const auto& faction : authored.factions) bounty.factions.push_back(faction_id(faction));
                std::sort(bounty.factions.begin(), bounty.factions.end());
                bounty.factions.erase(std::unique(bounty.factions.begin(), bounty.factions.end()), bounty.factions.end());
                upgrade.bounties.push_back(std::move(bounty));
            }
            upgrade.type = type_id(type.id);
            const bool bombard_card = tables.domain == tactical::BattleDomain::land && !production.battlefield_bonuses.empty()
                && production.battlefield_bonuses.front().planetary_bombardment;
            if (bombard_card) {
                upgrade.bombard_term = true;
                upgrade.bombard_all_allies = production.battlefield_bonuses.front().all_allies;
            } else if (tables.domain == tactical::BattleDomain::land && !production.battlefield_bonuses.empty()
                && production.battlefield_bonuses.front().bombing_runs) {
                upgrade.bombing_term = true;
                upgrade.bombing_all_allies = production.battlefield_bonuses.front().all_allies;
            } else if (tables.domain == tactical::BattleDomain::land ? !production.battlefield_bonuses.empty()
                : !campaign && space_reveal_supported(type)) {
                const auto& authored = production.battlefield_bonuses.front();
                tactical::CommandBonusProfile profile;
                profile.type = upgrade.type;
                profile.battlefield = true;
                profile.all_allies = authored.all_allies;
                profile.bonus.stacking_category = authored.category;
                profile.reveal_delta = authored.reveal_delta;
                profile.capture_delta = authored.capture_delta;
                profile.deploy_delta = authored.deploy_delta;
                profile.spares_landed_squads = authored.spares_landed_squads;
                profile.base_shield_upgrade = authored.base_shield_upgrade;
                // Empty enabled_players prevents live registration. Only a held object contributes.
                rules.command_bonuses.push_back(std::move(profile));
            }
            upgrade.level_up = production.level_up;
            upgrade.weatherproof = production.weatherproof && !campaign && tables.domain == tactical::BattleDomain::land;
            upgrade.increments_tech = production.increments_tech;
            upgrade.loss_lowers_tech = production.loss_lowers_tech;
            upgrade.removes_previous = production.removes_previous.empty() ? 0 : type_id(production.removes_previous);
            for (const auto& authored : production.stealth_duration_bonuses) {
                // WST-03: the debug build stores the multiplier less one.
                const auto percentage = sim::math::subtract(authored.multiplier, Fixed::from_raw(Fixed::scale));
                if (!percentage) note_value(notes, "EAWR-LOAD-0363", type.id, "stealth_duration",
                    decimal(authored.multiplier), "-1 + one fixed-point quantum", "a stealth duration modifier is outside supported bounds",
                    core::LoadAction::clamped, false, units::field_source(type.economy_sources, "Stealth_Duration_Multiplier",
                                                                      upgrade.stealth_duration.size()));
                upgrade.stealth_duration.push_back({authored.stacking_category,
                    percentage ? percentage.value() : Fixed::from_raw(-Fixed::scale + 1), authored.all_allies});
            }
            upgrade.consume_after_special_fire = type.consume_after_special_fire;
            upgrade.consume_after_bombard = tables.domain == tactical::BattleDomain::land && type.consume_after_bombard;
            upgrade.consume_after_bombing = tables.domain == tactical::BattleDomain::land && type.consume_after_bombing;
            if (!campaign) for (const auto& authored : production.garrison_upgrades) {
                tactical::UpgradeProfile::GarrisonAddition addition;
                addition.all_allies = authored.all_allies;
                for (const auto& name : authored.units) {
                    const auto* target = selection.find(name);
                    if (target != nullptr && !roster_disabled_types().contains(type_id(target->id)))
                        addition.units.push_back(type_id(target->id));
                }
                if (!addition.units.empty()) upgrade.garrison.push_back(std::move(addition));
            }
            for (const auto& unlock : type.special_unlocks) if (unlock.enable)
                upgrade.special_unlocks.push_back({unlock.all_allies, unlock.reverse});
            for (const auto& authored : production.combat_bonuses) {
                tactical::UpgradeBonus bonus;
                bonus.stacking_category = authored.stacking_category;
                bonus.percentages = authored.percentages;
                const auto add_target = [&](const units::UnitType& target, const units::ContentTypeSelection& source) {
                    const bool exact = std::any_of(authored.types.begin(), authored.types.end(),
                        [&](const std::string& name) { return source.find(name) == &target; });
                    const bool category = std::any_of(authored.categories.begin(), authored.categories.end(),
                        [&](const std::string& name) { return std::any_of(target.category_mask.begin(), target.category_mask.end(),
                            [&](const std::string& mask) { return detail::iequals(name, mask); }); });
                    if (exact || category) bonus.applicable.push_back(type_id(target.id));
                };
                for (const auto& target : tables.units)
                    if (selection.keeps(target) && !tables.is_script_named(target.id)
                        && (!starting || !starting->find(target.id))) add_target(target, selection);
                if (starting) for (const auto& target : inputs.tables->units)
                    if (starting->keeps(target)) add_target(target, *starting);
                // Only an explicitly named team on a speed-only row can
                // target the extra tracker. The start checks the actual binding.
                auto other = bonus.percentages;
                other[5] = {};
                const bool speed_only = !team_names.empty() && bonus.percentages[5] != Fixed{} && other == tactical::CombatBonuses{};
                if (speed_only) for (const auto& [company, team] : team_names)
                    if (!team.empty() && std::any_of(authored.types.begin(), authored.types.end(),
                            [&](const auto& name) { return detail::iequals(name, team); }))
                        bonus.applicable.push_back(company);
                std::sort(bonus.applicable.begin(), bonus.applicable.end());
                if (speed_only)
                    bonus.applicable.erase(std::unique(bonus.applicable.begin(), bonus.applicable.end()), bonus.applicable.end());
                if (tables.domain == tactical::BattleDomain::land && authored.ability_recharge != Fixed{}) {
                    bonus.ability_recharge = authored.ability_recharge;
                    detail::bind_land_recharge(bonus, authored,
                        start.setup.campaign || start.setup.native_scene ? nullptr : land_bindings);
                }
                upgrade.bonuses.push_back(std::move(bonus));
            }
            for (const auto& authored : production.ability_enables) {
                // WRB-05: exact type names and categories resolved once from the content.
                tactical::AbilityEnableRule rule;
                rule.ability_name = authored.ability_name;
                for (auto& character : rule.ability_name) {
                    if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
                }
                rule.all_allies = authored.all_allies;
                for (const auto& target : tables.units) {
                    if (!selection.keeps(target) || tables.is_script_named(target.id)) continue; // SSU-09: lookup-only types join no rule list
                    const bool exact = std::any_of(authored.types.begin(), authored.types.end(),
                        [&](const std::string& name) { return selection.find(name) == &target; });
                    // Land follows the listed types alone; the original's switch never reads the category tag.
                    const bool category = tables.domain != tactical::BattleDomain::land
                        && std::any_of(authored.categories.begin(), authored.categories.end(),
                        [&](const std::string& name) { return std::any_of(target.category_mask.begin(), target.category_mask.end(),
                            [&](const std::string& mask) { return detail::iequals(name, mask); }); });
                    if (exact || category) rule.applicable.push_back(type_id(target.id));
                }
                std::sort(rule.applicable.begin(), rule.applicable.end());
                rule.applicable.erase(std::unique(rule.applicable.begin(), rule.applicable.end()), rule.applicable.end());
                upgrade.ability_enables.push_back(std::move(rule));
            }
            for (std::size_t row = 0; row < production.income_bonuses.size(); ++row) {
                const auto& authored = production.income_bonuses[row];
                if (authored.target_source.empty()
                    || !tactical::automatic_ability_style(authored.activation_style, start.setup.domain, !campaign)) continue;
                const auto* target = selection.find(authored.target_source);
                if (target == nullptr || target->production.income.empty()) continue;
                tactical::IncomeModifier modifier;
                modifier.target_source = type_id(target->id);
                modifier.stacking_category = authored.stacking_category;
                const auto one = Fixed::from_raw(Fixed::scale);
                const auto percentage = sim::math::subtract(authored.multiplier.value_or(one), one);
                const auto interval = sim::math::subtract(authored.interval_multiplier.value_or(one), one);
                if (!percentage || !interval) {
                    note_value(notes, "EAWR-LOAD-0359", type.id, "income_modifier", "overflow", "omitted modifier",
                        "an income modifier is out of range", core::LoadAction::skipped_object, false,
                        units::field_source(type.economy_sources, !percentage ? "Income_Multiplier" : "Interval_Multiplier", row));
                    continue;
                }
                modifier.percentage = percentage.value();
                modifier.additive = authored.additive.value_or(Fixed{});
                modifier.interval_percentage = interval.value();
                modifier.all_allies = authored.all_allied_sources;
                modifier.reverse = authored.reverse;
                modifier.name = income_name(authored.name);
                modifier.initially_enabled = authored.initially_enabled;
                modifier.automatic = tactical::automatic_ability_style(authored.activation_style, start.setup.domain, !campaign);
                income_sources[{type.id, "income_modifier"}].push_back(
                    units::field_source(type.economy_sources, "Target_Stream_Source", row));
                upgrade.income_modifiers.push_back(modifier);
            }
            rules.upgrades.push_back(std::move(upgrade));
        }
        // PU-02 to PU-04: the stream and the bonuses that target it.
        for (std::size_t row = 0; row < production.income.size(); ++row) {
            const auto& stream = production.income[row];
            if (type.build_pad || type.under_construction) continue; // WBP-22: completed sources only
            if (!stream.base_value || !stream.interval_seconds || stream.interval_seconds->raw() <= 0) continue;
            tactical::IncomeProfile income;
            income.source = type_id(type.id);
            const auto* base_source = units::field_source(type.economy_sources, "Base_Income_Value", row);
            income_sources[{type.id, "income"}].push_back(base_source);
            auto base = per_frame(*stream.base_value, *stream.interval_seconds);
            if (!base) note_value(notes, "EAWR-LOAD-0359", type.id, "income",
                decimal(*stream.base_value), "0", "an income amount is out of range", core::LoadAction::clamped, false, base_source);
            income.per_frame = base ? base.value() : Fixed{};
            income.base_value = *stream.base_value;
            income.interval_seconds = *stream.interval_seconds;
            income.split_with_allies = stream.split_with_allies;
            income.full_amount_to_everyone = stream.full_amount_to_everyone;
            income.name = income_name(stream.name);
            income.initially_enabled = stream.initially_enabled;
            income.automatic = tactical::automatic_ability_style(stream.activation_style, start.setup.domain, !campaign);
            // WIS-01: an event-styled stream pays once triggered, so its profile is otherwise an automatic one.
            income.event_style = tactical::income_event_style(stream.activation_style);
            if (income.event_style != tactical::IncomeEventStyle::none) income.automatic = true;
            income.split_favors_owner = stream.split_favors_owner;
            income.owner_income_percentage = stream.owner_income_percentage;
            for (std::size_t i = 0; i < production.income_bonuses.size(); ++i) {
                const auto& bonus = production.income_bonuses[i];
                if (!bonus.additive || (!bonus.target_source.empty() && selection.find(bonus.target_source) != &type)) {
                    continue;
                }
                const auto hardpoint = std::find_if(type.hardpoints.begin(), type.hardpoints.end(),
                    [&](const units::Hardpoint& entry) { return detail::iequals(entry.special_ability_name, bonus.name); });
                const auto* source = units::field_source(type.economy_sources, "Income_Additive_Value", i);
                auto amount = per_frame(*bonus.additive, *stream.interval_seconds);
                if (!amount) {
                    note_value(notes, "EAWR-LOAD-0359", type.id, "income_bonus", decimal(*bonus.additive), "omitted bonus",
                        "an income bonus is out of range", core::LoadAction::skipped_object, false, source);
                    continue;
                }
                tactical::IncomeBonus applied;
                applied.per_frame = amount.value();
                applied.hardpoint = hardpoint == type.hardpoints.end() ? tactical::always_on
                    : static_cast<std::uint32_t>(hardpoint - type.hardpoints.begin());
                applied.name = income_name(bonus.name);
                applied.initially_enabled = bonus.initially_enabled;
                applied.automatic = tactical::automatic_ability_style(bonus.activation_style, start.setup.domain, !campaign);
                income_sources[{type.id, "income_bonus"}].push_back(source);
                income.bonuses.push_back(std::move(applied));
            }
            rules.income.push_back(std::move(income));
            break; // one stream per source type
        }
        // PU-31.
        if (production.reinforcement_prevention_radius && production.reinforcement_prevention_radius->raw() > 0) {
            rules.prevention.push_back(tactical::PreventionProfile{type_id(type.id), *production.reinforcement_prevention_radius});
        }
    }
    if (attract) {
        // MAT-15: the demo's accounts hold no credits and its stations pay nothing, so only the pool
        // fills (unverified against the debug build, see the attract behaviour note's unknowns).
        rules.income.clear();
        for (auto& upgrade : rules.upgrades) upgrade.income_modifiers.clear();
    }
    // PL-02, LZ-01: every unit and map object type's placement box and height, for a bought unit's
    // arrival. A super capital has no box (it is placed on the point and never blocks).
    const auto footprint = [&](const std::string& name, const std::optional<PlacementBox>& box,
                               const std::string& layer, const std::optional<Fixed>& height,
                               const std::optional<PlacementBox>& model_box) {
        const auto id = type_id(name);
        if (std::any_of(rules.footprints.begin(), rules.footprints.end(),
                [id](const tactical::FootprintProfile& entry) { return entry.type == id; })) {
            return;
        }
        rules.footprints.push_back(tactical::FootprintProfile{
            id, detail::iequals(layer, "SuperCapital") ? std::nullopt : box, height.value_or(Fixed{})});
        if (model_box && box && !detail::iequals(layer, "SuperCapital")) rules.model_boxes.emplace_back(id, *model_box);
    };
    for (const auto& type : tables.units) {
        if (!selection.keeps(type)) continue;
        footprint(type.id, placement_box(type), type.movement.space_layer, type.movement.layer_z_adjust,
            model_placement_box(type));
    }
    for (const auto& obstacle : tables.obstacles) {
        footprint(obstacle.id, placement_box(obstacle), obstacle.space_layer, std::nullopt, std::nullopt);
    }
    std::sort(rules.footprints.begin(), rules.footprints.end(),
        [](const tactical::FootprintProfile& left, const tactical::FootprintProfile& right) { return left.type < right.type; });
    std::sort(rules.model_boxes.begin(), rules.model_boxes.end(),
        [](const auto& left, const auto& right) { return left.first < right.first; });
    std::sort(rules.heroes.begin(), rules.heroes.end(),
        [](const auto& left, const auto& right) { return left.purchase < right.purchase; });
    std::sort(rules.pads.construction.begin(), rules.pads.construction.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::sort(rules.menus.begin(), rules.menus.end(), [](const tactical::StationMenu& left, const tactical::StationMenu& right) {
        return std::pair{left.station, left.faction} < std::pair{right.station, right.faction};
    });
    std::sort(rules.pad_sales.begin(), rules.pad_sales.end(),
        [](const auto& left, const auto& right) { return left.type < right.type; });
    std::sort(rules.income.begin(), rules.income.end(),
        [](const tactical::IncomeProfile& left, const tactical::IncomeProfile& right) { return left.source < right.source; });
    std::sort(rules.prevention.begin(), rules.prevention.end(),
        [](const tactical::PreventionProfile& left, const tactical::PreventionProfile& right) { return left.type < right.type; });
    // One concrete target per card. Ambiguous producer sets fail the offer check below.
    for (auto& [id, profile] : mine_research)
        if (profile.income_modifiers.size() == 1) rules.upgrades.push_back(std::move(profile));
    std::sort(rules.upgrades.begin(), rules.upgrades.end(),
        [](const tactical::UpgradeProfile& left, const tactical::UpgradeProfile& right) { return left.type < right.type; });
    if (tables.domain == tactical::BattleDomain::land) for (auto& menu : rules.menus) for (auto& option : menu.options) {
        if (option.kind != tactical::BuildKind::upgrade || !option.available) continue;
        const auto* profile = rules.upgrade(option.type);
        if (!profile || std::any_of(profile->ability_enables.begin(), profile->ability_enables.end(),
                [](const auto& rule) { return rule.applicable.empty(); })
            || std::any_of(profile->bonuses.begin(), profile->bonuses.end(),
                [](const auto& bonus) { return bonus.applicable.empty(); })) {
            option.available = false;
            option.disabled_reason = "This research has no matching unit type.";
        }
    }
    std::sort(rules.bounty_values.begin(), rules.bounty_values.end());
    std::sort(rules.command_bonuses.begin(), rules.command_bonuses.end(), [](const auto& left, const auto& right) {
        return std::pair{left.type, left.slot} < std::pair{right.type, right.slot};
    });

    // PU-31: the map's declared extents about the origin, as the fog grid spans them.
    if (inputs.map_extents) {
        const auto width = detail::q24_from_binary32_bits(inputs.map_extents->first);
        const auto height = detail::q24_from_binary32_bits(inputs.map_extents->second);
        if (width && height && *width > 0 && *height > 0) {
            rules.bounds = std::array<Fixed, 4>{Fixed::from_raw(-(*width / 2)), Fixed::from_raw(-(*height / 2)),
                Fixed::from_raw(*width / 2), Fixed::from_raw(*height / 2)};
        }
    }
    // PU-14: signed admission comparison; nonpositive authored limits deny every human buy.
    // The effective count stays unsigned for the queue/UI consumers. Stock omits this tag.
    const auto queue_limit = read("Max_Build_Queue");
    rules.max_queue = queue_limit ? static_cast<std::uint32_t>(std::max<std::int64_t>(0, queue_limit->trunc_to_integer())) : 5;
    rules.pay_as_you_go = tables.constants.pay_as_you_go; // PU-15
    // WR-04: the fraction of a population point that does not round up (stock 0). A fraction lies in [0, 1), so values
    // outside that range act as its ends.
    rules.population_allow_fraction = std::clamp(read("Allow_Reinforcement_Percentage_Normalized").value_or(Fixed{}),
        Fixed{}, Fixed::from_raw(Fixed::scale));
    rules.vulnerability = vulnerability;
    rules.vulnerability_frames = frames_of(duration(vulnerable_seconds, notes, "EAWR-LOAD-0351",
        "GameConstants", "Space_Elevated_Vulnerability_Duration", true));
    // TL-20: every faction's Space_Tactical_Unit_Cap (the first definition of a faction wins).
    for (const auto& faction : inputs.factions) {
        if (!faction.space_unit_cap) continue;
        const auto id = faction_id(faction.name);
        if (std::none_of(rules.faction_space_caps.begin(), rules.faction_space_caps.end(), [id](const auto& row) { return row.first == id; }))
            rules.faction_space_caps.emplace_back(id, *faction.space_unit_cap);
    }
    std::sort(rules.faction_space_caps.begin(), rules.faction_space_caps.end());
    for (const auto& faction : inputs.factions) {
        if (!faction.flight_step) continue;
        const auto id = faction_id(faction.name);
        if (std::none_of(rules.faction_flight_steps.begin(), rules.faction_flight_steps.end(), [id](const auto& row) { return row.first == id; }))
            rules.faction_flight_steps.emplace_back(id, *faction.flight_step);
    }
    std::sort(rules.faction_flight_steps.begin(), rules.faction_flight_steps.end());
    const StampContext stamp_context{tables, income_sources, campaign};
    tactical::economy_load::normalize(rules, notes, stamp_normalized, &stamp_context);
    if (!mine_research.empty()) for (auto& menu : rules.menus) for (auto& option : menu.options) {
        if (!option.available || !mine_research.contains(option.type)) continue;
        const auto* profile = rules.upgrade(option.type);
        if (!profile || !detail::land_income_improves(rules, *profile, menu.station)) {
            option.available = false;
            option.disabled_reason = "This research cannot increase this producer's income.";
        }
    }
    core::LoadNoteCollector collected;
    collected.merge(notes);
    rules.load_notes.pending = collected.snapshot();
    for (auto note : rules.load_notes.pending) {
        if (note.object == "economy rules" || note.object == "GameConstants")
            for (const auto& constant : tables.constants.scalars)
                if (constant.tag == note.tag && !constant.text.empty()) note.authored_value = constant.text;
        stamp_economy_note(note, tables, inputs.tables);
        notes.append(std::move(note));
    }
    core::LoadNoteCollector bounded;
    bounded.merge(notes);
    rules.load_notes.pending = bounded.snapshot();
    if (auto valid = tactical::validate_economy(rules, start.setup.players); !valid) return Result::failure(valid.error());
    return Result::success(std::move(rules));
}

core::Result<tactical::EconomyRules> economy_rules(
    const SkirmishStart& start, const StartInputs& inputs, const units::UnitTables& tables, const bool campaign,
    const LandStartBindings* land_bindings, std::span<const units::UnitType> placed_menus) {
    return build_economy_rules(start, inputs, tables, campaign, land_bindings, placed_menus, false);
}

void detail::bind_land_command_sources(tactical::EconomyRules& rules, const tactical::TacticalSetup& setup,
    const std::span<const units::UnitTables* const> tables) {
    std::map<tactical::TypeId, const units::UnitType*> types;
    for (const auto* table : tables) {
        const units::ContentTypeSelection selection(*table);
        for (const auto& type : table->units)
            if (selection.keeps(type) && !table->is_script_named(type.id)) types.try_emplace(type_id(type.id), &type);
    }
    std::vector<const units::UnitType*> targets;
    for (const auto& entry : types) targets.push_back(entry.second);
    std::vector<tactical::PlayerId> owners;
    for (const auto& player : setup.players) owners.push_back(player.player_id);
    std::sort(owners.begin(), owners.end());
    for (const auto& [id, type] : types) {
        if (type->production.upgrade_object) continue;
        append_combat_sources(rules.command_bonuses, *type, targets);
        auto slot = static_cast<std::uint32_t>(type->production.combat_bonuses.size());
        for (const auto& authored : type->production.battlefield_bonuses) {
            // WGT-50: defence and reveal use the player ledger. Reversed rows
            // have no contribution while their source is present (WBR-04).
            const auto source_slot = slot++;
            if (!authored.enabled || authored.reverse || (authored.defence == Fixed{} && authored.reveal_delta == Fixed{}
                && authored.stealth_delta == Fixed{} && authored.capture_delta == Fixed{} && !authored.special_weapons)) continue;
            tactical::CommandBonusProfile profile;
            profile.type = id;
            profile.slot = source_slot;
            profile.battlefield = true;
            profile.all_allies = authored.all_allies;
            profile.reveal_delta = authored.reveal_delta;
            profile.stealth_delta = authored.stealth_delta;
            profile.capture_delta = authored.capture_delta;
            profile.special_weapons = authored.special_weapons;
            profile.bonus.stacking_category = authored.category;
            profile.bonus.percentages[4] = authored.defence;
            profile.enabled_players = owners;
            rules.command_bonuses.push_back(std::move(profile));
        }
    }
    std::sort(rules.command_bonuses.begin(), rules.command_bonuses.end(), [](const auto& a, const auto& b) {
        return std::pair{a.type, a.slot} < std::pair{b.type, b.slot};
    });
}

core::Result<tactical::EconomyRules> detail::land_pad_economy(
    const SkirmishStart& start, const StartInputs& inputs, const units::UnitTables& tables,
    const LandStartBindings& bindings, std::span<const units::UnitType> placed_menus) {
    const bool standalone = !tables.campaign_scene && !start.setup.campaign && !start.setup.native_scene
        && start.setup.domain == tactical::BattleDomain::land && inputs.tables && !inputs.tables->campaign_scene;
    return build_economy_rules(start, inputs, tables, false, &bindings, placed_menus, standalone);
}

} // namespace eawr::skirmish
