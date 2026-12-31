// FoC tactical space AI host (#79, docs/behaviour/foc-tactical-ai.md "#79 host").
// Engine rules cite the host rules FH-xx of that note; each names its evidence.

#include "eawr/script/foc/tactical_ai.hpp"

#include "tactical_ai_internal.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <optional>
#include <set>
#include <utility>

namespace eawr::script::foc {
namespace tactical_ai_detail {

namespace tactical = sim::tactical;
namespace math = sim::math;
using authoritative::Binding;
using authoritative::BindingContext;
using authoritative::Handle;
using authoritative::ScriptEvent;
using authoritative::ScriptScheduler;
using authoritative::Value;
using authoritative::ValueList;
using numeric::LuaNumber;

using namespace detail;

// ---- Command translation (FH-40) --------------------------------------------------------

core::Result<authoritative::TacticalOrder> translate_order(const authoritative::ScriptCommand& command) {
    using OrderResult = core::Result<authoritative::TacticalOrder>;
    const auto bad = [&](std::string message) {
        return OrderResult::failure(make_error(authoritative::codes::command_unroutable, command.verb + ": " + std::move(message)));
    };
    const auto& arguments = command.arguments;
    // BHR-01: a map hint object is a view-only row, not a simulation entity. An order that names one as its unit or target
    // is refused here with a diagnostic (never reaching the world as an unknown unit that is skipped without a word).
    // The in-turn ability use skips an object with no such ability (a hint row has none), so it is not refused here: its
    // translation failing would end the turn.
    for (const auto& argument : arguments) {
        if (command.verb == verb_ability) break;
        const Handle* named = as_handle(argument, handle_game_object);
        if (named != nullptr && is_hint_object(named->id))
            return bad("a map hint object is not a simulation object and cannot take or be the target of this order");
    }
    if (command.verb == verb_create_object) {
        // TL-20: a story battle's Reinforce_Unit adds its reinforcement flags (script_creation_reinforcement, _kept);
        // SSU-06: Spawn_Unit adds script_creation_faces_origin; both add script_creation_population.
        // WGS-P11: a seventh argument names the object whose script made the creation (shared sides).
        if (arguments.size() < 5 || arguments.size() > 7) return bad("expects issuer, type, position, owner, identity, flags and source");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const auto* type = as_handle(arguments[1], handle_type);
        const auto* owner = as_handle(arguments[3], handle_player);
        const auto* identity = as_handle(arguments[4], handle_game_object);
        const auto* point = std::get_if<std::vector<Value>>(&arguments[2].data);
        if (!issuer || !type || !owner || !identity || !point || point->size() != 3)
            return bad("malformed creation arguments");
        const auto player = numeric::to_exact_integer(*issuer);
        if (!player || player.value() < 0 || player.value() > std::numeric_limits<tactical::PlayerId>::max()
            || owner->id > std::numeric_limits<tactical::PlayerId>::max()) return bad("invalid player");
        math::Vec3 position;
        math::Fixed* axes[] = {&position.x, &position.y, &position.z};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const auto* coordinate = std::get_if<LuaNumber>(&(*point)[axis].data);
            if (!coordinate) return bad("malformed coordinate");
            const auto fixed = numeric::to_fixed(*coordinate);
            if (!fixed) return bad("invalid coordinate");
            *axes[axis] = fixed.value();
        }
        std::uint32_t reinforcement = 0;
        if (arguments.size() >= 6) {
            const auto* flags = std::get_if<LuaNumber>(&arguments[5].data);
            if (flags == nullptr) return bad("invalid creation flags");
            const auto value = numeric::to_exact_integer(*flags);
            const bool none = arguments.size() == 7 && value && value.value() == 0;
            if (!none && (!value || value.value() <= 0 || value.value() > std::numeric_limits<std::uint32_t>::max()
                    || !tactical::valid_script_creation_flags(static_cast<std::uint32_t>(value.value()))))
                return bad("invalid creation flags");
            reinforcement = static_cast<std::uint32_t>(value.value());
        }
        std::vector<sim::EntityId> source;
        if (arguments.size() == 7) {
            const auto* object = as_handle(arguments[6], handle_game_object);
            if (object == nullptr) return bad("malformed creation source");
            source.push_back(object->id);
        }
        return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), std::move(source),
            tactical::ScriptCreateObjectPayload{type->id, static_cast<tactical::PlayerId>(owner->id), position, identity->id, reinforcement}});
    }
    if (command.verb == verb_poll_creations) { // TL-20
        if (arguments.size() != 2) return bad("expects issuer and creation references");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const auto* listed = std::get_if<std::vector<Value>>(&arguments[1].data);
        if (issuer == nullptr || listed == nullptr) return bad("malformed creation poll");
        const auto player = numeric::to_exact_integer(*issuer);
        if (!player || player.value() < 0 || player.value() > std::numeric_limits<tactical::PlayerId>::max()) return bad("malformed issuer");
        std::vector<sim::EntityId> references;
        for (const auto& entry : *listed) {
            const auto* reference = as_handle(entry, handle_reinforce_block);
            if (reference == nullptr) return bad("malformed creation reference");
            references.push_back(reference->id);
        }
        return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), std::move(references), tactical::ScriptPollCreationsPayload{}});
    }
    if (command.verb == verb_reveal_all) {
        if (arguments.size() != 2) return bad("expects issuer and player");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const Handle* recipient = as_handle(arguments[1], handle_player);
        if (issuer == nullptr) return bad("malformed issuer");
        const auto player = numeric::to_exact_integer(*issuer);
        if (!player || player.value() < 0 || player.value() > std::numeric_limits<tactical::PlayerId>::max()
            || recipient == nullptr || recipient->id > std::numeric_limits<tactical::PlayerId>::max())
            return bad("malformed issuer or player");
        return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {},
            tactical::RevealAllPayload{static_cast<tactical::PlayerId>(recipient->id)}});
    }
    if (command.verb == verb_force_weather) { // WLEN-13
        const auto* issuer = arguments.size() == 1 ? std::get_if<LuaNumber>(&arguments[0].data) : nullptr;
        const auto by = issuer != nullptr ? numeric::to_exact_integer(*issuer) : core::Result<std::int64_t>::success(-1);
        if (!by || by.value() < 0 || by.value() > std::numeric_limits<tactical::PlayerId>::max()) return bad("malformed issuer");
        return OrderResult::success(authoritative::TacticalOrder{static_cast<tactical::PlayerId>(by.value()), {},
            tactical::ScriptForceWeatherPayload{}});
    }
    if (command.verb == verb_fog_reveal || command.verb == verb_fog_undo_reveal) { // V-25
        const bool undo = command.verb == verb_fog_undo_reveal;
        if (arguments.size() != (undo ? 2U : 7U)) return bad(undo ? "expects issuer and reveal handle" : "expects issuer, player, centre, radii and reveal handle");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        if (issuer == nullptr) return bad("malformed issuer");
        const auto by = numeric::to_exact_integer(*issuer);
        if (!by || by.value() < 0 || by.value() > std::numeric_limits<tactical::PlayerId>::max()) return bad("malformed issuer");
        const Handle* reveal = as_handle(arguments.back(), handle_fog_reveal);
        if (reveal == nullptr || reveal->id == 0) return bad("malformed reveal handle");
        tactical::ScriptFogRevealPayload payload;
        payload.handle = reveal->id;
        payload.undo = undo;
        if (!undo) {
            const Handle* recipient = as_handle(arguments[1], handle_player);
            if (recipient == nullptr || recipient->id > std::numeric_limits<tactical::PlayerId>::max()) return bad("malformed player");
            payload.player = static_cast<tactical::PlayerId>(recipient->id);
            math::Fixed* fields[] = {&payload.x, &payload.y, &payload.inner, &payload.outer};
            for (std::size_t index = 0; index < 4; ++index) {
                const auto* number = std::get_if<LuaNumber>(&arguments[2 + index].data);
                if (number == nullptr) return bad("malformed reveal centre or radius");
                const auto fixed = numeric::to_fixed(*number);
                if (!fixed) return bad("invalid reveal centre or radius");
                *fields[index] = fixed.value();
            }
        }
        return OrderResult::success({static_cast<tactical::PlayerId>(by.value()), {}, payload});
    }
    if (command.verb == verb_despawn) {
        // TL-22: Hyperspace_Away adds whether the unit keeps its galactic link and flies out; Despawn removes it at once.
        if (arguments.size() != 2 && arguments.size() != 3) return bad("expects issuer, unit and the keep-link flag");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const Handle* unit = as_handle(arguments[1], handle_game_object);
        if (issuer == nullptr || unit == nullptr) return bad("malformed issuer or unit");
        const auto player = numeric::to_exact_integer(*issuer);
        if (!player || player.value() < 0 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("malformed issuer");
        const auto* keep_link = arguments.size() == 3 ? std::get_if<bool>(&arguments[2].data) : nullptr;
        if (arguments.size() == 3 && keep_link == nullptr) return bad("malformed keep-link flag");
        return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {unit->id},
            tactical::ScriptDespawnPayload{keep_link != nullptr && *keep_link, keep_link != nullptr}});
    }
    if (command.verb == verb_stop || command.verb == verb_pad_sell) { // TL-21: the player's stop order for the one object; WBP-30: its sale
        if (arguments.size() != 2) return bad("expects issuer and unit");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const Handle* unit = as_handle(arguments[1], handle_game_object);
        if (issuer == nullptr || unit == nullptr) return bad("malformed issuer or unit");
        const auto player = numeric::to_exact_integer(*issuer);
        if (!player || player.value() < 0 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("malformed issuer");
        if (command.verb == verb_pad_sell)
            return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {unit->id}, tactical::PadSellPayload{}});
        return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {unit->id}, tactical::StopPayload{}});
    }
    if (command.verb == verb_campaign_credit_release) { // WGA-54
        if (arguments.size() != 2) return bad("expects issuer and credits");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const auto* credits = std::get_if<LuaNumber>(&arguments[1].data);
        if (issuer == nullptr || credits == nullptr) return bad("malformed credit release");
        const auto player = numeric::to_exact_integer(*issuer);
        const auto amount = numeric::to_fixed(*credits);
        if (!player || player.value() < 0 || player.value() > std::numeric_limits<tactical::PlayerId>::max() || !amount)
            return bad("malformed credit release");
        return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {}, tactical::CampaignCreditReleasePayload{amount.value()}});
    }
    if (command.verb == verb_stance) { // TL-24
        if (arguments.size() != 4) return bad("expects issuer, player, other and ally");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const Handle* player = as_handle(arguments[1], handle_player);
        const Handle* other = as_handle(arguments[2], handle_player);
        const auto* ally = std::get_if<bool>(&arguments[3].data);
        if (issuer == nullptr || player == nullptr || other == nullptr || ally == nullptr) return bad("malformed stance change");
        const auto by = numeric::to_exact_integer(*issuer);
        if (!by || by.value() < 0 || by.value() > std::numeric_limits<tactical::PlayerId>::max()
            || player->id > std::numeric_limits<tactical::PlayerId>::max() || other->id > std::numeric_limits<tactical::PlayerId>::max())
            return bad("malformed issuer or player");
        return OrderResult::success({static_cast<tactical::PlayerId>(by.value()), {},
            tactical::ScriptStancePayload{static_cast<tactical::PlayerId>(player->id), static_cast<tactical::PlayerId>(other->id), *ally}});
    }
    if (command.verb == verb_force_recharge) { // TL-23
        if (arguments.size() != 4) return bad("expects issuer, unit, ability and frames");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const Handle* unit = as_handle(arguments[1], handle_game_object);
        const auto* kind = std::get_if<LuaNumber>(&arguments[2].data);
        const auto* frames = std::get_if<LuaNumber>(&arguments[3].data);
        if (issuer == nullptr || unit == nullptr || kind == nullptr || frames == nullptr) return bad("malformed recharge");
        const auto by = numeric::to_exact_integer(*issuer);
        const auto ability = numeric::to_exact_integer(*kind);
        const auto length = numeric::to_exact_integer(*frames);
        if (!by || by.value() < 0 || by.value() > std::numeric_limits<tactical::PlayerId>::max() || !ability || ability.value() <= 0
            || ability.value() > 255 || !length || length.value() < -1 || length.value() > std::numeric_limits<std::uint32_t>::max())
            return bad("malformed recharge");
        const bool authored = length.value() < 0;
        return OrderResult::success({static_cast<tactical::PlayerId>(by.value()), {unit->id}, tactical::ScriptRechargePayload{
            static_cast<tactical::AbilityKind>(ability.value()), authored, authored ? 0U : static_cast<std::uint32_t>(length.value())}});
    }
    if (command.verb == verb_teleport_position || command.verb == verb_face_immediate || command.verb == verb_attack_detour) {
        // TL-10: a teleport onto a map marker also carries the marker's facing as four quaternion components.
        const bool with_facing = command.verb == verb_teleport_position && arguments.size() == 9;
        if (arguments.size() != 5 && !with_facing) return bad("expects issuer, unit and three coordinates");
        const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
        const Handle* unit = as_handle(arguments[1], handle_game_object);
        if (issuer == nullptr || unit == nullptr) return bad("malformed issuer or unit");
        const auto player = numeric::to_exact_integer(*issuer);
        if (!player || player.value() < 0 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("malformed issuer");
        sim::math::Vec3 point;
        sim::math::Fixed* axes[] = {&point.x, &point.y, &point.z};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const auto* coordinate = std::get_if<LuaNumber>(&arguments[2 + axis].data);
            if (coordinate == nullptr) return bad("malformed coordinate");
            const auto fixed = numeric::to_fixed(*coordinate);
            if (!fixed) return bad("coordinate out of range");
            *axes[axis] = fixed.value();
        }
        if (command.verb == verb_face_immediate)
            return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {unit->id}, tactical::ScriptFaceImmediatePayload{point}});
        if (command.verb == verb_attack_detour)
            return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {unit->id}, tactical::AttackDetourPayload{point}});
        tactical::ScriptTeleportPositionPayload teleport{point, std::nullopt};
        if (with_facing) {
            sim::math::Quat facing;
            sim::math::Fixed* parts[] = {&facing.x, &facing.y, &facing.z, &facing.w};
            for (std::size_t part = 0; part < 4; ++part) {
                const auto* component = std::get_if<LuaNumber>(&arguments[5 + part].data);
                if (component == nullptr) return bad("malformed facing");
                const auto fixed = numeric::to_fixed(*component);
                if (!fixed) return bad("facing out of range");
                *parts[part] = fixed.value();
            }
            if (facing.x.raw() == 0 && facing.y.raw() == 0 && facing.z.raw() == 0 && facing.w.raw() == 0) return bad("zero facing");
            teleport.facing = facing;
        }
        return OrderResult::success({static_cast<tactical::PlayerId>(player.value()), {unit->id}, teleport});
    }
    if (arguments.size() < 3) return bad("too few arguments");
    const auto* issuer = std::get_if<LuaNumber>(&arguments[0].data);
    const Handle* unit = as_handle(arguments[1], handle_game_object);
    if (issuer == nullptr || unit == nullptr) return bad("malformed issuer or unit");
    auto player = numeric::to_exact_integer(*issuer);
    if (!player || player.value() < 0) return bad("malformed issuer");
    const auto make_order = [&](std::vector<sim::EntityId> units, auto payload) {
        return authoritative::TacticalOrder{static_cast<tactical::PlayerId>(player.value()),
            std::move(units), std::move(payload)};
    };
    if (command.verb == verb_make_invulnerable) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and enabled");
        const auto* enabled = std::get_if<bool>(&arguments[2].data);
        if (enabled == nullptr) return bad("malformed enabled flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptInvulnerablePayload{*enabled}));
    }
    if (command.verb == verb_set_cannot_be_killed) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and enabled");
        const auto* enabled = std::get_if<bool>(&arguments[2].data);
        if (enabled == nullptr) return bad("malformed enabled flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptCannotBeKilledPayload{*enabled}));
    }
    if (command.verb == verb_prevent_opportunity_fire) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and prevent");
        const auto* prevent = std::get_if<bool>(&arguments[2].data);
        if (prevent == nullptr) return bad("malformed prevent flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptPreventOpportunityFirePayload{*prevent}));
    }
    if (command.verb == verb_set_targeting_set) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and set index");
        const auto* index = std::get_if<LuaNumber>(&arguments[2].data);
        if (index == nullptr) return bad("malformed set index");
        const auto whole = static_cast<std::int64_t>(*index);
        if (whole < 0 || whole > std::numeric_limits<std::uint32_t>::max()) return bad("set index out of range");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptTargetingSetPayload{static_cast<std::uint32_t>(whole)}));
    }
    if (command.verb == verb_disable_capture) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and disable");
        const auto* disable = std::get_if<bool>(&arguments[2].data);
        if (disable == nullptr) return bad("malformed disable flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptCaptureDisablePayload{*disable}));
    }
    if (command.verb == verb_enable_behavior) {
        if (arguments.size() != 4 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit, behaviour and enabled");
        const auto* behavior = std::get_if<LuaNumber>(&arguments[2].data);
        const auto* enabled = std::get_if<bool>(&arguments[3].data);
        if (behavior == nullptr || static_cast<std::int64_t>(*behavior) != tactical::script_behavior_reveal || enabled == nullptr)
            return bad("malformed behaviour switch");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptEnableBehaviorPayload{tactical::script_behavior_reveal, *enabled}));
    }
    if (command.verb == verb_override_max_speed) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and a speed or false");
        if (const auto* clear = std::get_if<bool>(&arguments[2].data); clear != nullptr && !*clear)
            return OrderResult::success(make_order({unit->id}, tactical::ScriptMaxSpeedOverridePayload{false, {}}));
        const auto* speed = std::get_if<LuaNumber>(&arguments[2].data);
        if (speed == nullptr) return bad("malformed speed");
        const auto fixed = numeric::to_fixed(*speed);
        if (!fixed || fixed.value().raw() < 0) return bad("speed out of range");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptMaxSpeedOverridePayload{true, fixed.value()}));
    }
    if (command.verb == verb_hide) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and hidden");
        const auto* hidden = std::get_if<bool>(&arguments[2].data);
        if (hidden == nullptr) return bad("malformed hidden flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptHidePayload{*hidden}));
    }
    if (command.verb == verb_selectable) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and selectable");
        const auto* selectable = std::get_if<bool>(&arguments[2].data);
        if (selectable == nullptr) return bad("malformed selectable flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptSelectablePayload{*selectable}));
    }
    if (command.verb == verb_reset_ability_counter) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer and unit");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptResetAbilityCounterPayload{}));
    }
    if (command.verb == verb_cancel_hyperspace) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer and unit"); // the third argument is a zero placeholder
        return OrderResult::success(make_order({unit->id}, tactical::ScriptCancelHyperspacePayload{}));
    }
    if (command.verb == verb_hyperspace_in) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and frames");
        const auto* frames = std::get_if<LuaNumber>(&arguments[2].data);
        if (frames == nullptr) return bad("malformed frames");
        // The retail wrapper rounds the delay to the nearest whole frame (truncating value + 0.5); a delay outside 0 to the
        // sim's longest is clamped.
        const auto rounded = *frames + LuaNumber(1) / LuaNumber(2);
        const auto longest = static_cast<LuaNumber>(tactical::script_arrival_delay_max);
        const auto clamped = !(rounded > 0) ? std::uint32_t{0}
            : rounded >= longest ? tactical::script_arrival_delay_max : static_cast<std::uint32_t>(rounded);
        return OrderResult::success(make_order({unit->id}, tactical::ScriptHyperspaceInPayload{clamped}));
    }
    if (command.verb == verb_garrison_spawn) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and enabled");
        const auto* enabled = std::get_if<bool>(&arguments[2].data);
        if (enabled == nullptr) return bad("malformed enabled flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptGarrisonSpawnPayload{*enabled}));
    }
    if (command.verb == verb_garrison_enter) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and host");
        const Handle* target = as_handle(arguments[2], handle_game_object);
        if (target == nullptr || target->id == 0) return bad("malformed host");
        return OrderResult::success(make_order({unit->id}, tactical::LandGarrisonPayload{target->id, 0}));
    }
    if (command.verb == verb_garrison_leave) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, host and occupant");
        if (const auto* all = std::get_if<bool>(&arguments[2].data); all != nullptr && *all)
            return OrderResult::success(make_order({unit->id}, tactical::LandUnloadPayload{sim::invalid_entity_id, true}));
        const Handle* occupant = as_handle(arguments[2], handle_game_object);
        if (occupant == nullptr || occupant->id == 0) return bad("malformed occupant");
        return OrderResult::success(make_order({unit->id}, tactical::LandUnloadPayload{occupant->id, false}));
    }
    if (command.verb == verb_prevent_ai_usage) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and excluded");
        const auto* excluded = std::get_if<bool>(&arguments[2].data);
        if (excluded == nullptr) return bad("malformed excluded flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptPreventAiPayload{*excluded}));
    }
    if (command.verb == verb_prevent_all_fire) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and enabled");
        const auto* enabled = std::get_if<bool>(&arguments[2].data);
        if (enabled == nullptr) return bad("malformed enabled flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptHoldFirePayload{*enabled}));
    }
    if (command.verb == verb_suspend_locomotor) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and enabled");
        const auto* enabled = std::get_if<bool>(&arguments[2].data);
        if (!enabled) return bad("malformed enabled flag");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptSuspendLocomotorPayload{*enabled}));
    }
    if (command.verb == verb_change_owner) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and new owner");
        const Handle* owner = as_handle(arguments[2], handle_player);
        if (owner == nullptr || owner->id > std::numeric_limits<tactical::PlayerId>::max()) return bad("malformed new owner");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptChangeOwnerPayload{static_cast<tactical::PlayerId>(owner->id)}));
    }
    if (command.verb == verb_teleport_and_face) {
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and target");
        const Handle* target = as_handle(arguments[2], handle_game_object);
        if (target == nullptr || target->id == 0) return bad("malformed target");
        return OrderResult::success(make_order({unit->id}, tactical::ScriptTeleportPayload{target->id}));
    }
    if (command.verb == verb_take_damage) {
        // HD-30: the retail wrapper's debug-cheat damage. A hardpoint index of 0xffffffff is the hull.
        if ((arguments.size() != 3 && arguments.size() != 4) || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit, amount and an optional hardpoint");
        const auto* amount = std::get_if<LuaNumber>(&arguments[2].data);
        if (amount == nullptr) return bad("malformed amount");
        const auto fixed = numeric::to_fixed(*amount);
        if (!fixed || fixed.value().raw() < 0) return bad("invalid amount");
        std::uint32_t hardpoint = tactical::hull_target;
        if (arguments.size() == 4) {
            const auto* index = std::get_if<LuaNumber>(&arguments[3].data);
            if (index == nullptr) return bad("malformed hardpoint");
            const auto value = numeric::to_exact_integer(*index);
            if (!value || value.value() < 0 || value.value() >= std::numeric_limits<std::uint32_t>::max())
                return bad("malformed hardpoint");
            hardpoint = static_cast<std::uint32_t>(value.value());
        }
        return OrderResult::success(make_order({unit->id}, tactical::DamagePayload{fixed.value(), hardpoint}));
    }
    if (command.verb == verb_tactical_superweapon) {
        // TSW-07: the script call stages the shared switch command with the AI admission, never a human one.
        if (arguments.size() != 3 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, unit and stage");
        const auto* stage = std::get_if<LuaNumber>(&arguments[2].data);
        if (stage == nullptr) return bad("malformed stage");
        const auto value = numeric::to_exact_integer(*stage);
        if (!value || (value.value() != static_cast<std::int64_t>(tactical::TswStage::start_approach)
                && value.value() != static_cast<std::int64_t>(tactical::TswStage::start_power_up)))
            return bad("invalid super weapon stage");
        return OrderResult::success(make_order({unit->id}, tactical::TacticalSuperweaponPayload{
            static_cast<tactical::TswStage>(value.value()), tactical::TswAdmission::ai_object}));
    }
    if (command.verb == verb_special_fire) {
        if (arguments.size() != 4 || player.value() > std::numeric_limits<tactical::PlayerId>::max())
            return bad("expects issuer, source, target and AI admission");
        const auto* target = as_handle(arguments[2], handle_game_object);
        const auto* admission = std::get_if<LuaNumber>(&arguments[3].data);
        if (target == nullptr || admission == nullptr) return bad("malformed target or admission");
        const auto value = numeric::to_exact_integer(*admission);
        if (!value || (value.value() != static_cast<std::int64_t>(tactical::SpecialFireAdmission::ai_object) &&
            value.value() != static_cast<std::int64_t>(tactical::SpecialFireAdmission::ai_taskforce)))
            return bad("invalid AI admission");
        return OrderResult::success(make_order({unit->id}, tactical::SpecialFirePayload{target->id,
            static_cast<tactical::SpecialFireAdmission>(value.value())}));
    }
    if (command.verb == verb_credit_grant || command.verb == verb_reservation_debit || command.verb == verb_script_debit) {
        const auto* value = std::get_if<LuaNumber>(&arguments[2].data);
        if (arguments.size() != 3 || value == nullptr) return bad("malformed credit grant");
        const auto amount = numeric::to_fixed(*value);
        if (!amount || amount.value().raw() <= 0) return bad("invalid credit grant");
        if (command.verb == verb_script_debit)
            return OrderResult::success(make_order({}, tactical::ScriptDebitPayload{amount.value()}));
        if (command.verb == verb_reservation_debit)
            return OrderResult::success(make_order({}, tactical::AiReservationDebitPayload{amount.value()}));
        return OrderResult::success(make_order({}, tactical::CreditGrantPayload{amount.value()}));
    }
    if (command.verb == verb_buy || command.verb == verb_pad_build || command.verb == verb_reinforce) {
        const Handle* type = as_handle(arguments[2], handle_type);
        if (type == nullptr) return bad("malformed production type");
        if (command.verb == verb_buy || command.verb == verb_pad_build) {
            const bool flagged = arguments.size() == 4 && std::get_if<bool>(&arguments[3].data) != nullptr;
            if (arguments.size() != 3 && !flagged) return bad("buy expects producer and type");
            if (command.verb == verb_pad_build) {
                return OrderResult::success(make_order({unit->id}, tactical::PadBuildPayload{type->id, flagged && std::get<bool>(arguments[3].data)}));
            }
            return OrderResult::success(make_order({unit->id}, tactical::BuyPayload{type->id,
                arguments.size() == 4 && std::get<bool>(arguments[3].data)}));
        } else {
            if (arguments.size() != 4 && arguments.size() != 5 && arguments.size() != 7) return bad("reinforce expects type, position and optional purchase token and search metadata");
            const auto* token = arguments.size() >= 5 ? std::get_if<Handle>(&arguments[4].data) : nullptr;
            if (arguments.size() >= 5 && (token == nullptr || token->kind != handle_type || token->id == 0))
                return bad("malformed reinforcement purchase token");
            const auto* position = std::get_if<std::vector<Value>>(&arguments[3].data);
            if (position == nullptr || position->size() != 3) return bad("malformed reinforcement position");
            math::Vec3 point;
            math::Fixed* axes[] = {&point.x, &point.y, &point.z};
            for (std::size_t i = 0; i < 3; ++i) {
                const auto* value = std::get_if<LuaNumber>(&(*position)[i].data);
                if (value == nullptr) return bad("malformed reinforcement coordinate");
                const auto fixed = numeric::to_fixed(*value);
                if (!fixed) return bad("invalid reinforcement coordinate");
                *axes[i] = fixed.value();
            }
            auto order = make_order({}, tactical::ReinforcePayload{type->id, point, token != nullptr ? token->id : 0});
            if (arguments.size() == 7) {
                const auto* search_token = as_handle(arguments[5], ai::handle_block);
                const auto* ring = std::get_if<LuaNumber>(&arguments[6].data);
                if (search_token == nullptr || ring == nullptr) return bad("malformed reinforcement search");
                const auto ring_value = numeric::to_exact_integer(*ring);
                if (search_token->id == 0 || !ring_value || ring_value.value() < 0
                    || ring_value.value() > std::numeric_limits<std::uint32_t>::max()) return bad("invalid reinforcement search");
                order.reinforcement_search = tactical::TacticalSession::ReinforcementSearch{
                    search_token->id, static_cast<std::uint32_t>(ring_value.value())};
            }
            return OrderResult::success(std::move(order));
        }
    }
    if (command.verb == verb_attack) {
        const Handle* target = as_handle(arguments[2], handle_game_object);
        if (target == nullptr) return bad("malformed target");
        return OrderResult::success(make_order({unit->id}, tactical::AttackPayload{target->id}));
    }
    if (command.verb == verb_ability) {
        if (arguments.size() != 4 && arguments.size() != 5 && arguments.size() != 7) return bad("expects an ability and an action");
        std::int64_t values[2]{};
        for (std::size_t index = 0; index < 2; ++index) {
            const auto* value = std::get_if<LuaNumber>(&arguments[2 + index].data);
            if (value == nullptr) return bad("malformed ability or action");
            auto exact = numeric::to_exact_integer(*value);
            // AB-44: any modelled ability kind (the AbilityKind enum's named kinds) and any action
            // (switch on, off, autofire on, off); the session itself refuses what the unit cannot do.
            const bool valid = exact && exact.value() >= 1 && (index == 0
                ? exact.value() <= std::numeric_limits<std::uint8_t>::max()
                    && tactical::to_string(static_cast<tactical::AbilityKind>(exact.value())) != "NONE"
                : exact.value() <= static_cast<std::int64_t>(tactical::AbilityAction::autofire_off));
            if (!valid) return bad("malformed ability or action");
            values[index] = exact.value();
        }
        if (arguments.size() == 4) {
            return OrderResult::success(make_order({unit->id},
                tactical::AbilityPayload{static_cast<tactical::AbilityKind>(values[0]),
                    static_cast<tactical::AbilityAction>(values[1])}));
        }
        const bool targeted = tactical::ability_kind_flags(static_cast<tactical::AbilityKind>(values[0])).targeted;
        if (arguments.size() == 5) {
            const Handle* target = as_handle(arguments[4], handle_game_object);
            // WLS-04 and WSPL-10 in space, WLAB-77 on land: a targeted kind switches on at an object.
            if (!target || !targeted || values[1] != static_cast<std::int64_t>(tactical::AbilityAction::activate))
                return bad("an ability activation on an object expects a targeted ability and an object");
            return OrderResult::success(make_order({unit->id}, tactical::AbilityPayload{
                static_cast<tactical::AbilityKind>(values[0]), tactical::AbilityAction::activate, target->id}));
        }
        // WAB-76, WHE-61: BUZZ_DROIDS and WEAKEN_ENEMY from Lua switch on at a point; BARR-06: BARRAGE is fired at one;
        // WLAB-77: so are the land kinds that take a location.
        if (!targeted || values[1] != static_cast<std::int64_t>(tactical::AbilityAction::activate))
            return bad("only an area ability activation takes a point");
        math::Vec3 point;
        math::Fixed* axes[] = {&point.x, &point.y, &point.z};
        for (std::size_t i = 0; i < 3; ++i) {
            const auto* coordinate = std::get_if<LuaNumber>(&arguments[4 + i].data);
            if (coordinate == nullptr) return bad("malformed ability point");
            auto fixed = numeric::to_fixed(*coordinate);
            if (!fixed) return bad("invalid ability point");
            *axes[i] = fixed.value();
        }
        // BARR-01: a barrage is the area command its button issues on a point.
        if (values[0] == static_cast<std::int64_t>(tactical::AbilityKind::barrage))
            return OrderResult::success(make_order({unit->id}, tactical::AreaAbilityPayload{tactical::AbilityKind::barrage, point}));
        tactical::AbilityPayload payload{static_cast<tactical::AbilityKind>(values[0]), tactical::AbilityAction::activate};
        payload.position = point;
        return OrderResult::success(make_order({unit->id}, payload));
    }
    const bool attack_move = command.verb == verb_attack_move;
    if ((attack_move || command.verb == verb_guard) && arguments.size() == 3) {
        const Handle* target = as_handle(arguments[2], handle_game_object);
        if (target == nullptr) return bad("malformed target");
        if (attack_move) {
            return OrderResult::success(make_order({unit->id}, tactical::AttackMovePayload{math::Vec3{}, target->id}));
        } else {
            return OrderResult::success(make_order({unit->id}, tactical::GuardPayload{math::Vec3{}, target->id}));
        }
    }
    if (arguments.size() != 5) return bad("expects x, y and z");
    math::Vec3 destination;
    math::Fixed* axes[] = {&destination.x, &destination.y, &destination.z};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto* value = std::get_if<LuaNumber>(&arguments[2 + axis].data);
        if (value == nullptr) return bad("malformed coordinate");
        auto fixed = numeric::to_fixed(*value);
        if (!fixed) return bad(fixed.error().message);
        *axes[axis] = fixed.value();
    }
    if (command.verb == verb_face) {
        return OrderResult::success(make_order({unit->id}, tactical::FacePayload{destination}));
    } else if (command.verb == verb_attack_move) {
        return OrderResult::success(make_order({unit->id}, tactical::AttackMovePayload{destination, sim::invalid_entity_id}));
    } else if (command.verb == verb_guard) {
        return OrderResult::success(make_order({unit->id}, tactical::GuardPayload{destination, sim::invalid_entity_id}));
    } else {
        return OrderResult::success(make_order({unit->id}, tactical::MovePayload{destination}));
    }
}

} // namespace tactical_ai_detail

} // namespace eawr::script::foc
