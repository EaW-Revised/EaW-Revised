#include "eawr/units/content_selection.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/revised_fixes.hpp"
#include "eawr/skirmish/setup.hpp"
#include "eawr/core/text.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/skirmish/placement.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/script/authoritative/clock_rng.hpp"
#include "eawr/script/numeric/lua_number.hpp"
#include "skirmish_internal.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace eawr::skirmish {

namespace detail {

core::Diagnostic error(const std::string_view code, std::string message) {
    return core::Diagnostic{
        .code = std::string(code),
        .severity = core::Severity::error,
        .message = std::move(message),
        .logical_path = std::nullopt,
        .line = std::nullopt,
        .column = std::nullopt,
        .source_id = std::string("skirmish"),
    };
}

std::string trim(const std::string_view value) {
    return core::trim(value, core::xml_whitespace);
}

bool iequals(const std::string_view left, const std::string_view right) noexcept {
    return core::iequals(left, right);
}

std::vector<std::string> tokens(const std::string_view text) {
    std::vector<std::string> result;
    std::string current;
    for (const char c : text) {
        if (c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!current.empty()) result.push_back(std::move(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) result.push_back(std::move(current));
    return result;
}

std::optional<bool> boolean(const std::string_view text) {
    const auto value = trim(text);
    if (iequals(value, "yes") || iequals(value, "true") || value == "1") return true;
    if (iequals(value, "no") || iequals(value, "false") || value == "0") return false;
    return std::nullopt;
}

bool retail_flag(const std::string_view text, const bool fallback) {
    const auto value = trim(text);
    if (value.empty() || iequals(value, "TBD")) return fallback;
    const char first = value.front();
    return value == "1" || first == 'Y' || first == 'y' || first == 'T' || first == 't';
}

std::optional<Fixed> number(const std::string_view text) {
    const auto value = trim(text);
    if (value.empty()) return std::nullopt;
    auto parsed = Fixed::from_decimal(value);
    if (!parsed) return std::nullopt;
    return parsed.value();
}

std::optional<std::array<std::uint8_t, 3>> colour(const std::string_view text) {
    std::vector<std::uint32_t> values;
    for (const auto& token : tokens(text)) {
        if (token.empty() || token.size() > 3) return std::nullopt;
        std::uint32_t value = 0;
        for (const char c : token) {
            if (c < '0' || c > '9') return std::nullopt;
            value = value * 10U + static_cast<std::uint32_t>(c - '0');
        }
        if (value > 255U) return std::nullopt;
        values.push_back(value);
    }
    if (values.size() != 3 && values.size() != 4) return std::nullopt;
    return std::array<std::uint8_t, 3>{static_cast<std::uint8_t>(values[0]), static_cast<std::uint8_t>(values[1]),
        static_cast<std::uint8_t>(values[2])};
}

} // namespace detail

namespace {

// SK-05, LZ-02: the height a starting company is created at; a squadron company is its team
// container, which FoC creates without one.
std::optional<Fixed> own_height(const units::UnitType& type) {
    if (type.kind == units::UnitKind::squadron) return std::nullopt;
    return type.movement.layer_z_adjust;
}

using Result = core::Result<SkirmishStart>;
using sim::tactical::PlayerId;

[[nodiscard]] core::Diagnostic fixture_error(std::string message) {
    return detail::error(diagnostic_codes::fixture, std::move(message));
}

[[nodiscard]] std::string team_prefix(const std::uint32_t team) {
    return "Team_" + std::string(team < 10U ? "0" : "") + std::to_string(team) + "_";
}

// The rotation by `yaw` degrees counter-clockwise about +Z: (0, 0, sin h, cos h)
// with h half the yaw in turns, normalized.
[[nodiscard]] core::Result<sim::math::Quat> yaw_rotation(const Fixed yaw_degrees) {
    auto half_turn_degrees = Fixed::from_integer(720);
    if (!half_turn_degrees) return core::Result<sim::math::Quat>::failure(half_turn_degrees.error());
    auto turns = sim::math::divide(yaw_degrees, half_turn_degrees.value());
    if (!turns) return core::Result<sim::math::Quat>::failure(turns.error());
    const Fixed half = sim::math::wrap_turn(turns.value());
    return sim::math::normalize(sim::math::Quat{Fixed{}, Fixed{}, sim::math::sin_turn(half), sim::math::cos_turn(half)});
}

// An object's whole facing from its TED triple (roll x, pitch y, yaw z degrees):
// Rz(yaw) Ry(pitch) Rx(roll), as WSW-01 and the campaign station (WGT-09) copy it.
[[nodiscard]] core::Result<sim::math::Quat> facing_rotation(const Vec3& degrees) {
    using QuatResult = core::Result<sim::math::Quat>;
    const auto yaw = yaw_rotation(degrees.z);
    const auto pitch = yaw_rotation(degrees.y);
    const auto roll = yaw_rotation(degrees.x);
    if (!yaw) return QuatResult::failure(yaw.error());
    if (!pitch) return QuatResult::failure(pitch.error());
    if (!roll) return QuatResult::failure(roll.error());
    auto combined = sim::math::compose(yaw.value(), {Fixed{}, pitch.value().z, Fixed{}, pitch.value().w});
    if (!combined) return QuatResult::failure(combined.error());
    combined = sim::math::compose(combined.value(), {roll.value().z, Fixed{}, Fixed{}, roll.value().w});
    if (!combined) return QuatResult::failure(combined.error());
    return sim::math::normalize(combined.value());
}

[[nodiscard]] std::optional<Fixed> sum(const Fixed left, const Fixed right) {
    auto value = sim::math::add(left, right);
    if (!value) return std::nullopt;
    return value.value();
}

// A squadron slot offset turned about the vertical axis by `yaw_degrees` counter-clockwise.
[[nodiscard]] core::Result<Vec3> turn_offset(const Vec3 offset, const Fixed yaw_degrees) {
    using Out = core::Result<Vec3>;
    auto full_turn = Fixed::from_integer(360);
    if (!full_turn) return Out::failure(full_turn.error());
    auto turns = sim::math::divide(yaw_degrees, full_turn.value());
    if (!turns) return Out::failure(turns.error());
    const Fixed angle = sim::math::wrap_turn(turns.value());
    const Fixed sine = sim::math::sin_turn(angle);
    const Fixed cosine = sim::math::cos_turn(angle);
    Fixed x_cos, y_sin, x_sin, y_cos, x, y;
    if (!sim::math::try_multiply(offset.x, cosine, x_cos) || !sim::math::try_multiply(offset.y, sine, y_sin)
        || !sim::math::try_multiply(offset.x, sine, x_sin) || !sim::math::try_multiply(offset.y, cosine, y_cos)
        || !sim::math::try_subtract(x_cos, y_sin, x) || !sim::math::try_add(x_sin, y_cos, y)) {
        return Out::failure(fixture_error("squadron offset turn overflows"));
    }
    return Out::success(Vec3{x, y, offset.z});
}

// AI_Combat_Power; a squadron counts as the sum of its craft (SK-24, AG-12).
[[nodiscard]] std::optional<Fixed> combat_power(const units::ContentTypeSelection& selection,
    const units::UnitType& type, core::LoadNoteBuffer& notes) {
    if (type.kind != units::UnitKind::squadron) return type.ai_combat_power;
    if (type.members.empty()) return std::nullopt;
    Fixed total{};
    for (const auto& member : type.members) {
        const auto* craft = selection.find(member.craft);
        if (craft == nullptr || !craft->ai_combat_power) return std::nullopt;
        total = units::add_power(total, *craft->ai_combat_power, type.id,
            type.id + " squadron combat rating: ", diagnostic_codes::input, &notes);
    }
    return total;
}

[[nodiscard]] bool affiliated(const std::string_view affiliation, const std::string_view faction) {
    const auto names = detail::tokens(affiliation);
    return std::any_of(names.begin(), names.end(), [&](const std::string& name) { return detail::iequals(name, faction); });
}

// Markers of one name in retail search order: the engine links each new object at the head
// of its object list and creates the map's placements in record order, so a marker search
// meets them in reverse TED record order (SK-11, docs/skirmish-start.md).
[[nodiscard]] std::vector<const MapPlacement*> markers_named(const StartInputs& inputs, const std::string& type) {
    std::vector<const MapPlacement*> found;
    for (auto placement = inputs.placements.rbegin(); placement != inputs.placements.rend(); ++placement) {
        if (placement->marker && detail::iequals(placement->type, type)) found.push_back(&*placement);
    }
    return found;
}

// Position and yaw of a record that places something; both are required. A
// record may carry roll or pitch: retail creates a marker's replacement with the
// marker's position and whole facing (SK-20), and a map object keeps its own.
// A station takes that whole facing; other callers keep the yaw and report the
// other angles as dropped. The yaw is the TED yaw unchanged: FoC keeps the placement's orientation
// triple as the object's facing, and the fixed model turn belongs to the model
// transform only (R-ROT-04, scene::placement_transform).
[[nodiscard]] core::Result<std::pair<Vec3, Fixed>> pose(const MapPlacement& placement) {
    using PoseResult = core::Result<std::pair<Vec3, Fixed>>;
    if (!placement.position || !placement.orientation_degrees) {
        return PoseResult::failure(fixture_error("TED record " + std::to_string(placement.record) + " (" + placement.type
            + ") has no position or no orientation"));
    }
    return PoseResult::success({*placement.position, placement.orientation_degrees->z});
}

[[nodiscard]] bool tilted(const MapPlacement& placement) {
    return placement.orientation_degrees
        && (placement.orientation_degrees->x != Fixed{} || placement.orientation_degrees->y != Fixed{});
}

// WGT-121: a miss consumes only the gate draw. Keep the two single-precision roundings
// on the weighted draw, including the closed upper endpoint of each interval.
[[nodiscard]] const battle::MapSpawnChoice* map_spawn_choice(const MapPlacement& placement,
    script::authoritative::RandomStream& random) {
    using namespace script::numeric;
    const auto uniform = [&] { return round_to_single(LuaNumber(random.next_word() >> 49U) / 32767); };
    const auto& choices = placement.map_load_spawns;
    const auto total = LuaNumber::from_repr(choices.back().cumulative_weight_bits);
    if (uniform() < round_to_single(1 - total)) return nullptr;
    const auto draw = round_to_single(uniform() * total);
    const auto selected = std::lower_bound(choices.begin(), choices.end(), draw, [](const auto& choice, LuaNumber value) {
        return LuaNumber::from_repr(choice.cumulative_weight_bits) < value;
    });
    return selected == choices.end() ? &choices.back() : &*selected;
}

class Builder final {
public:
    Builder(const Fixture& fixture, const StartInputs& inputs,
        const std::optional<std::span<const SelectedStartUnit>> selected = std::nullopt, bool map_first = false,
        const MapObjectFilter& map_filter = {})
        : fixture_(fixture), inputs_(inputs), selected_(selected), map_first_(map_first), map_filter_(map_filter) {}

    Result run() {
        if (inputs_.tables == nullptr) return Result::failure(detail::error(diagnostic_codes::input, "no unit tables"));
        type_selection_.emplace(*inputs_.tables);
        type_selection_->emit_notes(*inputs_.tables, diagnostic_codes::input, &power_notes_);
        if (inputs_.map != fixture_.map || inputs_.map_sha256 != fixture_.map_sha256) {
            return Result::failure(fixture_error("map " + inputs_.map + " (SHA-256 " + inputs_.map_sha256
                + ") is not the fixture map " + fixture_.map + " (SHA-256 " + fixture_.map_sha256 + ")"));
        }
        start_.map = fixture_.map;
        start_.map_sha256 = fixture_.map_sha256;
        start_.match = fixture_.match.value_or(inputs_.match_defaults);
        if (!fixture_.match) {
            // Preserve explicit fixture controls; space prebuilt semantics remain SS-U3.
            start_.match.pre_built_base = fixture_.pre_built_base;
            start_.match.free_starting_units = fixture_.free_starting_units;
        }
        start_.setup.seed = fixture_.seed;
        const auto tables_digest = tables_identity(inputs_); // once: the setup and the match identity both carry it (#9742)
        start_.setup.content_identity = tables_digest;
        start_.identity = match_identity(inputs_, {}, tables_digest);
        const auto policy = replay_policy(start_.match);
        if (policy.disabled_flags() != 0) start_.setup.match_policy = policy;
        if (fixture_.placed) {
            // MAT-08: a demo map has no lobby; its placed forces are the start.
            if (!fixture_.slots.empty()) return Result::failure(fixture_error("a placed-forces start has no lobby slots"));
            if (auto added = add_placed_forces(); !added) return Result::failure(added.error());
            // MAT-15: the attract returns a destroyed force's type to its owner's pool; the setup carries
            // the loaded content's Build_Tab_Space_Units set, so the session reads no content tags.
            sim::tactical::AttractPoolReturn pool;
            for (const auto& type : inputs_.tables->units) {
                if (!type_selection_->keeps(type)) continue;
                if (type.build_tab_space_units && !inputs_.tables->is_script_named(type.id)) pool.types.push_back(type_id(type.id));
            }
            std::sort(pool.types.begin(), pool.types.end());
            pool.types.erase(std::unique(pool.types.begin(), pool.types.end()), pool.types.end());
            start_.setup.attract_pool = std::move(pool);
        } else {
            if (!selected_ && !inputs_.new_markers) {
                std::vector<std::string> names;
                for (const auto& faction : inputs_.factions) names.push_back(faction.name);
                if (auto valid = detail::validate_legacy_setup(fixture_.slots, names, inputs_.map); !valid)
                    return Result::failure(valid.error());
            }
            for (std::size_t index = 0; index < fixture_.slots.size(); ++index) {
                if (auto added = add_lobby_player(index); !added) return Result::failure(added.error());
            }
        }
        if (map_first_ && !fixture_.placed) if (auto added = add_map_objects(); !added) return Result::failure(added.error());
        if (selected_ && !fixture_.placed) for (const auto& selection : *selected_) {
            if (selection.role != UnitRole::station && selection.role != UnitRole::fleet)
                return Result::failure(fixture_error("selected force needs a station or fleet role"));
            if (std::none_of(fixture_.slots.begin(), fixture_.slots.end(), [&](const auto& slot) { return slot.slot == selection.owner; }))
                return Result::failure(fixture_error("selected force owner is not an installed player"));
            const auto marker = std::find_if(inputs_.placements.begin(), inputs_.placements.end(),
                [&](const auto& value) { return value.record == selection.marker && value.marker; });
            if (marker == inputs_.placements.end()) return Result::failure(fixture_error("selected force marker is missing"));
            if (auto added = add_unit(selection.owner, selection.type, selection.role, *marker); !added)
                return Result::failure(added.error());
            start_.units.back().state.garrison_enabled = selection.garrison_enabled;
            start_.units.back().state.garrison_unit = selection.escort_object;
            const auto use = selection.role == UnitRole::station ? MarkerUse::station : MarkerUse::spawn;
            if (std::none_of(start_.markers.begin(), start_.markers.end(), [&](const auto& value) {
                return value.record == selection.marker && value.player == selection.owner && value.use == use;
            })) start_.markers.push_back({selection.marker, marker->type, selection.owner, use,
                *marker->position, marker->orientation_degrees->z});
        }
        if (!map_first_ && !fixture_.placed) if (auto added = add_map_objects(); !added) return Result::failure(added.error());
        if (auto added = add_squadron_craft(); !added) return Result::failure(added.error());
        if (auto placed = place_companies(); !placed) return Result::failure(placed.error());
        if (!selected_ && !fixture_.placed) if (auto added = add_special_weapons(); !added) return Result::failure(added.error());
        if (!selected_ && !fixture_.placed) if (auto placed = place_tactical_super_weapons(); !placed) return Result::failure(placed.error());
        if (auto checked = check_ids(); !checked) return Result::failure(checked.error());
        add_launches();
        for (const auto& player : start_.players) start_.setup.players.push_back(player.player);
        for (const auto& player : start_.players) {
            if (!player.player.commandable() || fixture_.placed) continue;
            const auto faction = std::find_if(inputs_.factions.begin(), inputs_.factions.end(),
                [&](const auto& value) { return detail::iequals(value.name, player.faction); });
            if (faction == inputs_.factions.end() || !faction->beacon) continue;
            auto rule = *faction->beacon;
            rule.player = player.player.player_id;
            start_.setup.beacon_rules.push_back(rule);
        }
        std::sort(start_.setup.beacon_rules.begin(), start_.setup.beacon_rules.end(),
            [](const auto& left, const auto& right) { return left.player < right.player; });
        for (const auto& unit : start_.units) start_.setup.units.push_back(unit.state);
        if (!selected_ && start_.match.free_starting_units) for (const auto& player : start_.players) {
            if (!player.lobby) continue;
            const auto forces = std::find_if(inputs_.faction_forces.begin(), inputs_.faction_forces.end(),
                [&](const auto& value) { return detail::iequals(value.faction, player.faction); });
            if (forces == inputs_.faction_forces.end() || !forces->garrison_delay_frames) continue;
            sim::tactical::FreeGarrisonSetup binding;
            binding.player = player.player.player_id;
            binding.delay_frames = *forces->garrison_delay_frames;
            for (const auto& company : start_.units) {
                if (company.state.owner != binding.player || company.role != UnitRole::free_unit) continue;
                if (!split_tails_.contains(company.state.entity_id)) binding.templates.push_back(company.state.type_id);
                const auto squadron = std::find_if(start_.setup.squadrons.begin(), start_.setup.squadrons.end(),
                    [&](const auto& value) { return value.container == company.state.entity_id; });
                if (squadron == start_.setup.squadrons.end()) binding.registered.push_back(company.state.entity_id);
                else binding.registered.insert(binding.registered.end(), squadron->members.begin(), squadron->members.end());
            }
            std::sort(binding.registered.begin(), binding.registered.end());
            if (!binding.templates.empty()) start_.setup.free_garrisons.push_back(std::move(binding));
        }
        std::sort(start_.markers.begin(), start_.markers.end(),
            [](const StartMarker& left, const StartMarker& right) {
                // One map object can serve two uses: its rows keep one order whatever the library's sort does with equal records.
                return std::tuple{left.record, left.player, left.use} < std::tuple{right.record, right.player, right.use};
            });
        core::LoadNoteCollector collected_notes;
        collected_notes.merge(power_notes_);
        start_.load_notes = collected_notes.snapshot();
        return Result::success(std::move(start_));
    }

private:
    std::set<sim::EntityId> split_tails_; // FL-06: one free-force template can create several teams

    core::Result<void> add_lobby_player(const std::size_t index) {
        using Void = core::Result<void>;
        const LobbySlot& slot = fixture_.slots[index];
        if (slot.slot == 0 || (index != 0 && slot.slot <= fixture_.slots[index - 1].slot)) {
            return Void::failure(fixture_error("lobby slots must be nonzero and strictly increasing"));
        }
        std::uint32_t within_team = 0;
        for (std::size_t other = 0; other < index; ++other) {
            if (!selected_ && inputs_.new_markers && fixture_.slots[other].team == slot.team
                && !detail::iequals(fixture_.slots[other].faction, slot.faction)) {
                return Void::failure(fixture_error("Players sharing a team must choose the same faction."));
            }
            within_team += fixture_.slots[other].team == slot.team ? 1U : 0U;
        }
        const std::string prefix = team_prefix(slot.team);

        StartPlayer player;
        player.player = {slot.slot, slot.team, faction_id(slot.faction), sim::tactical::player_flag_commandable
            | (slot.human && !slot.abilities_autofire ? sim::tactical::player_flag_manual_abilities : 0U)};
        player.faction = slot.faction;
        player.lobby = true;
        player.human = slot.human;
        player.difficulty = slot.difficulty;
        player.start_side = prefix.substr(0, prefix.size() - 1);
        if (selected_) {
            // Conflict selection supplies its own authored markers; lobby spawn/capacity and
            // multiplayer economy/colour policy do not constrain this placement seam.
            start_.players.push_back(std::move(player));
            return Void::success();
        }
        // WSS-52: selected match credits are assigned directly, before the free forces.
        // Income scaling and legacy purchase budgets do not change this grant.
        player.credits = start_.match.credits.trunc_to_integer();
        player.income = true;
        player.production_queue = true;
        player.population_cap = true;
        // WSS-20/47: selected palette index; SK-12 remains the omitted preset default.
        const auto colour = slot.colour_index.value_or(slot.slot - 1U);
        if (colour >= inputs_.lobby_colours.size()) {
            return Void::failure(fixture_error("no MP_Color_* constant for lobby slot " + std::to_string(slot.slot)));
        }
        player.colour = inputs_.lobby_colours[colour];

        if (!inputs_.new_markers) return add_legacy_player(std::move(player), index);

        const auto stations = markers_named(inputs_, prefix + "Space_Station");
        const auto bases = markers_named(inputs_, prefix + "Base_Position_Marker");
        const auto spawns = markers_named(inputs_, prefix + "Spawn_Point_Marker");
        // WSS-54/61: stations belong to the team; a missing player spawn does not reject Start.
        // SK-20: a team without a station marker starts without a pre-built station (mod wave maps spawn their own).
        if (start_.match.pre_built_base && stations.empty() && within_team == 0) {
            core::LoadNote note;
            note.code = "EAWR-LOAD-0460";
            note.object = player.start_side;
            note.tag = "Space_Station";
            note.action = core::LoadAction::skipped_object;
            note.effective_value = "no pre-built station";
            note.diagnostic_code = std::string(diagnostic_codes::input);
            note.message = "the map has no station marker for " + player.start_side + "; slot "
                + std::to_string(slot.slot) + " starts without a pre-built station";
            power_notes_.append(std::move(note));
        }
        const bool has_spawn = within_team < spawns.size();
        const auto add_marker = [&](const MapPlacement& placement, const MarkerUse use, const PlayerId owner) -> Void {
            auto where = pose(placement);
            if (!where) return Void::failure(where.error());
            start_.markers.push_back({placement.record, placement.type, owner, use, where.value().first, where.value().second});
            return Void::success();
        };
        // Team markers are listed once, by the team's first slot.
        if (within_team == 0) {
            for (const auto* base : bases) {
                if (auto added = add_marker(*base, MarkerUse::base_position, slot.slot); !added) return added;
            }
            for (std::size_t spawn = 0; spawn < spawns.size(); ++spawn) {
                if (auto added = add_marker(*spawns[spawn], MarkerUse::spawn_unused, 0); !added) return added;
            }
        }
        if (has_spawn) for (auto& marker : start_.markers) {
            if (marker.record == spawns[within_team]->record) {
                marker.use = MarkerUse::spawn;
                marker.player = slot.slot;
            }
        }

        if (!selected_ && start_.match.pre_built_base && within_team == 0) {
            // WSS-61: replace each authored station once, owned by the team's first player.
            for (const auto* station_marker : stations) {
                const MapPlacement& station = *station_marker;
                if (auto added = add_marker(station, MarkerUse::station, slot.slot); !added) return added;
                // SK-20: the candidate whose Affiliation names the slot's faction.
                const auto& candidates = station.marker_for;
                const auto match = std::find_if(candidates.begin(), candidates.end(),
                    [&](const MarkerCandidate& candidate) { return affiliated(candidate.affiliation, slot.faction); });
                if (match == candidates.end()) {
                    return Void::failure(fixture_error("station marker record " + std::to_string(station.record)
                        + " names no " + slot.faction + " station"));
                }
                if (auto added = add_unit(slot.slot, match->type, UnitRole::station, station); !added) return added;
            }
            // SK-20b: every other team structure marker (a mod's research or defence station position) is replaced the
            // same way, after the Space_Station ones. Verified (debug build): retail replaces them by class and team
            // prefix through the candidate list. Unverified: the order across different marker names (this loop walks
            // the placements in reverse record order, which only matches retail within one marker name) and the
            // no-candidate case, which stays unreplaced here. A marker with no candidate for the team's faction stays
            // unreplaced; a team without a Space_Station marker only gets the load note above. The type-not-loaded
            // guard is reachable only from a direct build_start call: a real start loads every candidate type of
            // the slot factions first (missing_start_types), so a type this content cannot load refuses the start
            // there, as it does for the Space_Station marker.
            for (auto placement = inputs_.placements.rbegin(); placement != inputs_.placements.rend(); ++placement) {
                if (!detail::is_other_station_marker(*placement, prefix)) continue;
                const auto match = std::find_if(placement->marker_for.begin(), placement->marker_for.end(),
                    [&](const MarkerCandidate& candidate) { return affiliated(candidate.affiliation, slot.faction); });
                if (match == placement->marker_for.end() || type_selection_->find(match->type) == nullptr) continue;
                if (auto added = add_marker(*placement, MarkerUse::station, slot.slot); !added) return added;
                if (auto added = add_unit(slot.slot, match->type, UnitRole::station, *placement); !added) return added;
            }
        }

        // WSS-54: overflow selects no marker and skips starting companies, without reusing
        // another player's spawn. Keep the player and the team's shared station above.
        if (!has_spawn) {
            start_.players.push_back(std::move(player));
            return Void::success();
        }

        std::vector<std::pair<std::string, UnitRole>> companies;
        if (!selected_ && start_.match.free_starting_units) {
            const auto forces = std::find_if(inputs_.faction_forces.begin(), inputs_.faction_forces.end(),
                [&](const FactionForces& entry) { return detail::iequals(entry.faction, slot.faction); });
            if (forces == inputs_.faction_forces.end()) {
                return Void::failure(fixture_error("no starting forces were read for faction " + slot.faction));
            }
            for (const auto& type : forces->space_skirmish_default_forces) {
                if (default_force_resolves(slot.faction, type)) companies.emplace_back(type, UnitRole::free_unit);
            }
        }
        if (!selected_) for (const auto& type : slot.fleet) {
            if (defined_name("LobbySlot::fleet", slot.faction, type)) companies.emplace_back(type, UnitRole::fleet);
        }
        for (const auto& [type, role] : companies) {
            // RG-05: skip unsupported default and authored fleet ships; keep the station.
            if (roster_disabled_types().contains(type_id(type))) continue;
            if (auto added = add_unit(slot.slot, type, role, *spawns[within_team]); !added) return added;
        }
        start_.players.push_back(std::move(player));
        return Void::success();
    }

    bool invalid_squadron(const std::string_view name) const {
        // FL-06: the loader retains the named type/tag/value diagnostic while dropping
        // its invalid definition. Do not turn that per-type skip into a battle refusal.
        return std::any_of(inputs_.tables->unresolved.begin(), inputs_.tables->unresolved.end(),
            [&](const auto& row) { return detail::iequals(row.owner, name) && row.field == "Max_Squad_Size"; });
    }

    // WSS-19/50/54: legacy starts are faction-based, independently of lobby team labels.
    core::Result<void> add_legacy_player(StartPlayer player, const std::size_t index) {
        using Void = core::Result<void>;
        const auto& slot = fixture_.slots[index];
        const auto faction = std::find_if(inputs_.factions.begin(), inputs_.factions.end(),
            [&](const auto& value) { return detail::iequals(value.name, slot.faction); });
        if (faction == inputs_.factions.end()) {
            auto diagnostic = fixture_error("Legacy player faction is absent from the authored faction order: " + slot.faction);
            diagnostic.logical_path = inputs_.map;
            return Void::failure(std::move(diagnostic));
        }
        player.player.team_id = static_cast<std::uint32_t>(faction - inputs_.factions.begin());
        player.start_side = slot.faction;
        std::size_t within_faction{};
        for (std::size_t other = 0; other < index; ++other)
            if (detail::iequals(fixture_.slots[other].faction, slot.faction)) ++within_faction;
        const auto name = "PLAYER_" + std::to_string(within_faction) + "_SPAWN_POINT_MARKER";
        auto spawns = markers_named(inputs_, name);
        std::erase_if(spawns, [&](const auto* placement) {
            return !placement->owner_index || *placement->owner_index < 0
                || static_cast<std::size_t>(*placement->owner_index) >= inputs_.factions.size()
                || !detail::iequals(inputs_.factions[static_cast<std::size_t>(*placement->owner_index)].name, slot.faction);
        });
        if (spawns.empty()) {
            // Project refusal: keep unsupported authored starts located, rather than inventing a spawn.
            auto diagnostic = fixture_error("Legacy slot " + std::to_string(slot.slot) + " has no " + name
                + " owned by faction " + slot.faction);
            diagnostic.logical_path = inputs_.map;
            return Void::failure(std::move(diagnostic));
        }
        for (const auto* spawn : spawns) {
            auto where = pose(*spawn);
            if (!where) return Void::failure(where.error());
            start_.markers.push_back({spawn->record, spawn->type, slot.slot,
                spawn == spawns.front() ? MarkerUse::spawn : MarkerUse::spawn_unused,
                where.value().first, where.value().second});
        }
        std::vector<std::pair<std::string, UnitRole>> companies;
        if (start_.match.free_starting_units) {
            const auto forces = std::find_if(inputs_.faction_forces.begin(), inputs_.faction_forces.end(),
                [&](const auto& value) { return detail::iequals(value.faction, slot.faction); });
            if (forces == inputs_.faction_forces.end()) {
                auto diagnostic = fixture_error("no starting forces were read for faction " + slot.faction);
                diagnostic.logical_path = inputs_.map;
                return Void::failure(std::move(diagnostic));
            }
            for (const auto& type : forces->space_skirmish_default_forces) {
                if (default_force_resolves(slot.faction, type)) companies.emplace_back(type, UnitRole::free_unit);
            }
        }
        for (const auto& type : slot.fleet) {
            if (defined_name("LobbySlot::fleet", slot.faction, type)) companies.emplace_back(type, UnitRole::fleet);
        }
        std::size_t selected_spawn{};
        for (const auto& [type, role] : companies) {
            if (roster_disabled_types().contains(type_id(type)) || invalid_squadron(type)) continue;
            if (auto added = add_unit(slot.slot, type, role, *spawns[selected_spawn]); !added) return added;
            selected_spawn = (selected_spawn + 1) % spawns.size();
        }
        start_.players.push_back(std::move(player));
        return Void::success();
    }

    // A default-force name that no loaded type answers to is skipped with a note, never a refusal (data mistakes
    // stay as authored). Roster-disabled names stay for the existing RG-05 skip; the original's own answer for
    // an unresolved name is unverified (fidelity list).
    bool default_force_resolves(const std::string& faction, const std::string& type_name) {
        if (roster_disabled_types().contains(type_id(type_name))) return true;
        if (type_selection_->find(type_name) == nullptr) {
            skip_name("Space_Skirmish_AI_Default_Forces", faction, type_name);
            return false;
        }
        return defined_name("Space_Skirmish_AI_Default_Forces", faction, type_name);
    }

    // The loader keeps an empty row for a name no mounted definition answers to; spawning it would put a ship nobody
    // draws into the battle. A name absent from the tables stays for add_unit to refuse.
    bool defined_name(const std::string_view tag, const std::string& faction, const std::string& type_name) {
        if (roster_disabled_types().contains(type_id(type_name))) return true;
        const auto undefined = std::any_of(inputs_.tables->unresolved.begin(), inputs_.tables->unresolved.end(),
            [&](const auto& row) { return row.field == "type" && detail::iequals(row.owner, type_name); });
        if (undefined) skip_name(tag, faction, type_name);
        return !undefined;
    }

    void skip_name(const std::string_view tag, const std::string& faction, const std::string& type_name) {
        core::LoadNote note;
        note.code = "EAWR-LOAD-0457";
        note.object = faction;
        note.tag = std::string(tag);
        note.authored_value = type_name;
        note.action = core::LoadAction::skipped_object;
        note.effective_value = "omitted";
        note.diagnostic_code = std::string(diagnostic_codes::input);
        note.message = "faction " + faction + (tag == "LobbySlot::fleet" ? " starting fleet" : " default force")
            + " names '" + type_name + "', which no unit type defines; skipped";
        power_notes_.append(std::move(note));
    }

    // `own_record`: the placement is the unit's own map record (an authored force, WSS-50), which already holds its height
    // (space-movement LZ-05); otherwise it is a marker the unit is created on, raised by its type's height (SK-05).
    core::Result<void> add_unit(const PlayerId owner, const std::string& type_name, const UnitRole role, const MapPlacement& marker,
                                const bool own_record = false) {
        using Void = core::Result<void>;
        if (invalid_squadron(type_name)) return Void::success();
        const auto* type = type_selection_->find(type_name);
        if (type == nullptr) return Void::failure(fixture_error("unit type " + type_name + " is not in the unit tables"));
        if (invalid_squadron(type->id)) return Void::success();
        auto where = pose(marker);
        if (!where) return Void::failure(where.error());
        // SK-20: a station replaces its marker with the marker's whole facing, as the
        // campaign station does (WGT-09); a company keeps the marker's yaw (SK-21).
        const bool whole_facing = (role == UnitRole::station
            || (role == UnitRole::placed && !own_record && !marker.map_load_spawns.empty())) && tilted(marker);
        auto rotation = whole_facing ? facing_rotation(*marker.orientation_degrees) : yaw_rotation(where.value().second);
        if (!rotation) return Void::failure(rotation.error());
        // SK-05: raised by its type's height; a squadron company is its team container, which is not (LZ-02).
        auto position = layer_position(where.value().first, own_record ? std::nullopt : own_height(*type));
        if (!position) return Void::failure(position.error());
        StartUnit unit;
        unit.state.entity_id = static_cast<sim::EntityId>(start_.units.size() + 1U);
        unit.state.type_id = type_id(type->id);
        unit.state.owner = owner;
        unit.state.position = position.value();
        unit.state.rotation = rotation.value();
        // FL-13: skirmish station placement disables garrison spawning on this object.
        unit.state.garrison_enabled = role != UnitRole::station;
        unit.type = type->id;
        unit.role = role;
        unit.record = marker.record;
        unit.yaw_degrees = where.value().second;
        if (tilted(marker) && !whole_facing) unit.dropped_orientation_degrees = marker.orientation_degrees;
        unit.combat_power = combat_power(*type_selection_, *type, power_notes_);
        unit.reveal_range = units::sensor_range(*type);
        unit.victory_relevant = type->victory_relevant;
        unit.hull = type->hull;
        if (type->kind == units::UnitKind::squadron) {
            unit.craft = static_cast<std::uint32_t>(type->members.size());
            if (!type->members.empty()) unit.craft_type = type->members.front().craft;
        }
        start_.units.push_back(std::move(unit));
        return Void::success();
    }

    // TSW-01: a tactical super weapon is repositioned at its first service from the nearest enemy-owned target; a
    // selected (campaign) start does it after formation (form_space_entry).
    core::Result<void> place_tactical_super_weapons() {
        using Void = core::Result<void>;
        bool any = false;
        for (auto& unit : start_.units) {
            const auto* type = type_selection_->find(unit.type);
            if (type == nullptr || !type->tactical_super_weapon) continue;
            any = true;
            // Enemy-owned only: a target owned by the object's own faction is skipped. Skirmish has no defender (both
            // sides arrive the same way), so every start uses the start distance.
            const auto owner = std::find_if(start_.players.begin(), start_.players.end(), [&](const StartPlayer& p) { return p.player.player_id == unit.state.owner; });
            const auto targets = tactical_super_weapon_targets(inputs_.placements, owner == start_.players.end() ? std::string_view{} : std::string_view{owner->faction});
            if (!targets) return Void::failure(targets.error());
            const auto started = tactical_super_weapon_start(*type->tactical_super_weapon, unit.state.position, targets.value(), false);
            if (!started) return Void::failure(started.error());
            const auto rotation = yaw_rotation(started.value().yaw_degrees);
            if (!rotation) return Void::failure(rotation.error());
            unit.state.position = started.value().position;
            unit.state.rotation = rotation.value();
            unit.yaw_degrees = started.value().yaw_degrees;
        }
        // TSW-03: the sim's own target list; a skirmish has no parent conflict, so the gate input stays absent.
        if (any) start_.setup.tsw = tactical_super_weapon_setup(inputs_.placements);
        return Void::success();
    }

    core::Result<void> add_special_weapons() {
        using Void = core::Result<void>;
        // WSW-01: shared source transform, or the origin without a candidate.
        // WSW-44: multiple-candidate ordering remains unverified; retain the
        // project's reverse creation order until a covering capture resolves it.
        Vec3 position{};
        Fixed yaw{};
        sim::math::Quat rotation = sim::math::identity_quat();
        std::uint32_t record{};
        for (auto it = inputs_.placements.rbegin(); it != inputs_.placements.rend(); ++it) {
            if (!it->special_weapon_source) continue;
            // WSW-01: scenic source backdrops may carry pitch/roll; their
            // authored position and yaw remain valid in the tactical setup.
            auto transform = pose(*it);
            if (!transform) return Void::failure(transform.error());
            // LZ-05: the source stands where the map puts it; the weapon below adds its own height.
            position = transform.value().first; yaw = transform.value().second; record = it->record;
            // WSW-01: copy the object's facing Rz(yaw) Ry(pitch) Rx(roll).
            // The backdrop's model quarter-turn is not part of that facing.
            auto facing = facing_rotation(*it->orientation_degrees);
            if (!facing) return Void::failure(facing.error());
            rotation = facing.value();
            break;
        }
        for (const auto& player : start_.players) {
            const auto faction = std::find_if(inputs_.factions.begin(), inputs_.factions.end(),
                [&](const auto& entry) { return detail::iequals(entry.name, player.faction); });
            if (faction == inputs_.factions.end() || !faction->playable) continue;
            std::set<std::uint32_t> registered;
            for (const auto& name : faction->standalone_special_weapons) {
                if (name.empty()) continue;
                const auto* type = type_selection_->find(name);
                if (!type || !type->planetary_weapon || type->planetary_weapon->index >= 2
                    || !registered.insert(type->planetary_weapon->index).second)
                    return Void::failure(fixture_error("unsupported standalone special weapon mapping: " + name));
                const auto raised = layer_position(position, type->movement.layer_z_adjust);
                if (!raised) return Void::failure(raised.error());
                StartUnit unit;
                unit.state.entity_id = static_cast<sim::EntityId>(start_.units.size() + 1U);
                unit.state.type_id = type_id(type->id);
                unit.state.owner = player.player.player_id;
                unit.state.position = raised.value();
                unit.state.rotation = rotation;
                unit.type = type->id; unit.role = UnitRole::special_weapon;
                unit.record = record; unit.yaw_degrees = yaw;
                start_.units.push_back(std::move(unit));
            }
        }
        return Void::success();
    }

    // FL-13: a map object keeps the garrison-spawn flag its record stores. Only a squadron spawner reads that flag, so an
    // object of another type keeps the value it starts with.
    void keep_map_garrison(StartUnit& unit, const MapPlacement& placement) const {
        const auto* type = type_selection_ ? type_selection_->find(placement.type) : nullptr;
        if (type != nullptr && type->spawner) unit.state.garrison_enabled = placement.garrison_spawn;
    }

    // SK-04: every placement that is neither a marker nor a SpaceProp is a map object. Retail
    // then remaps its ownership by faction (docs/skirmish-start.md, retail map-object
    // ownership): after the lobby, one player per non-playable faction that
    // Create_Player_In_Multiplayer_Games names, in faction order; each map object goes to the
    // player of the faction its TED owner index names, a non-discardable decoration without
    // one to the Neutral player, and anything else is deleted. Every object's outcome depends
    // on that object alone, so the pass keeps TED record order.
    core::Result<void> add_map_objects() {
        using Void = core::Result<void>;
        PlayerId next_player = 1;
        std::uint32_t next_team = 0;
        for (const auto& player : start_.players) {
            next_player = std::max(next_player, player.player.player_id + 1U);
            next_team = std::max(next_team, player.player.team_id + 1U);
        }
        const auto& factions = inputs_.factions;
        std::map<std::size_t, PlayerId> player_of; // faction index -> its player
        std::optional<PlayerId> neutral_player;
        const auto install = [&](std::size_t index) {
            const StartFaction& faction = factions[index];
            if (map_first_) {
                const auto installed = std::find_if(start_.players.begin(), start_.players.end(), [&](const auto& p) { return detail::iequals(p.faction, faction.name); });
                if (installed != start_.players.end()) {
                    player_of[index] = installed->player.player_id;
                    if (faction.neutral && !neutral_player) neutral_player = installed->player.player_id;
                    return;
                }
            }
            StartPlayer player;
            player.player = {next_player, next_team, faction_id(faction.name), 0U};
            player.faction = faction.name;
            player.owner_index = static_cast<std::int32_t>(index);
            player_of[index] = next_player;
            if (faction.neutral && !neutral_player) neutral_player = next_player;
            start_.players.push_back(std::move(player));
            ++next_player;
            ++next_team;
        };
        for (std::size_t index = 0; index < factions.size(); ++index)
            if (!factions[index].playable && factions[index].multiplayer_player) install(index);
        const auto neutral_faction = std::find_if(factions.begin(), factions.end(),
            [](const StartFaction& faction) { return faction.neutral; });

        // WGT-57 (interim): a destroyed planet's battle starts without the planet backdrop. A backdrop is a SpaceProp,
        // which is no simulation object (is_map_object_placement), so the record is only reported as removed: that is
        // what the viewer reads to leave it out.
        std::optional<std::uint32_t> destroyed_backdrop;
        if (inputs_.destroyed_planet_backdrop) {
            auto record = battle::destroyed_backdrop_record(inputs_.placements);
            if (!record) return Void::failure(record.error());
            destroyed_backdrop = record.value();
            if (destroyed_backdrop) for (const auto& placement : inputs_.placements) if (placement.record == *destroyed_backdrop) {
                start_.removed.push_back({placement.record, placement.type, placement.owner_faction, Removal::destroyed_planet});
                // WGT-57: the target's Death_By_TSW_Replacements stand where it was, at its position and facing.
                if (placement.position && placement.orientation_degrees) {
                    start_.props = replace_target_prop(placement, placement.death_by_tsw_replacements, *placement.position,
                        *placement.orientation_degrees, battle::replacement_prop_record_base);
                }
                break;
            }
        }

        // WGT-121: campaign entry has prepared all the possible types. Resolve in record order
        // after source admission, then create in that same order after ordinary map objects.
        struct Spawn { PlayerId owner; const units::UnitType* type; const MapPlacement* source; };
        std::vector<Spawn> pending;
        script::authoritative::RandomStream random(fixture_.seed, 0, 0);
        for (const auto& placement : inputs_.placements) {
            if (destroyed_backdrop && placement.record == *destroyed_backdrop) continue;
            const bool spawn = map_filter_ && !placement.map_load_spawns.empty();
            if (!spawn && (!is_map_object_placement(placement) || invalid_squadron(placement.type))) continue;
            if (!placement.owner_index || *placement.owner_index < 0) {
                return Void::failure(fixture_error("map object record " + std::to_string(placement.record) + " ("
                    + placement.type + ") has no owner index"));
            }
            // An index past the editor's players belongs to the Neutral one.
            auto index = static_cast<std::size_t>(*placement.owner_index);
            if (index >= factions.size()) {
                if (neutral_faction == factions.end()) {
                    return Void::failure(fixture_error("map object record " + std::to_string(placement.record) + " ("
                        + placement.type + ") has an owner index past the factions and there is no neutral faction"));
                }
                index = static_cast<std::size_t>(neutral_faction - factions.begin());
            }
            const StartFaction& faction = factions[index];
            std::optional<PlayerId> owner;
            if (!faction.playable) {
                if (const auto found = player_of.find(index); found != player_of.end()) {
                    owner = found->second;
                } else if (placement.decoration && !placement.discardable) {
                    owner = neutral_player;
                }
            }
            if (!owner && (map_first_ || (!selected_ && !inputs_.new_markers)) && (faction.playable || map_filter_)) {
                const auto installed = std::find_if(start_.players.begin(), start_.players.end(), [&](const auto& p) { return detail::iequals(p.faction, faction.name); });
                if (installed != start_.players.end()) owner = installed->player.player_id;
            }
            if (!owner && !selected_ && !inputs_.new_markers && placement.decoration && !placement.discardable)
                owner = neutral_player;
            if (!owner) {
                start_.removed.push_back({placement.record, placement.type, faction.name,
                    faction.playable ? Removal::playable_faction : Removal::no_player});
                continue;
            }
            if (map_filter_ && !map_filter_(placement, faction, *owner)) {
                start_.removed.push_back({placement.record, placement.type, faction.name, Removal::campaign_branch});
                continue;
            }
            if (spawn) {
                start_.removed.push_back({placement.record, placement.type, faction.name, Removal::map_load_spawn});
                const auto* choice = map_spawn_choice(placement, random);
                if (!choice) continue;
                const auto* type = type_selection_->find(choice->type);
                if (!type) continue; // An unresolved name consumes its probability and creates nothing.
                for (const auto& name : detail::tokens(type->affiliation)) {
                    const auto player = std::find_if(start_.players.begin(), start_.players.end(),
                        [&](const auto& p) { return detail::iequals(p.faction, name); });
                    if (player == start_.players.end()) continue;
                    owner = player->player.player_id;
                    break;
                }
                pending.push_back({*owner, type, &placement});
                continue;
            }
            if (!selected_ && !inputs_.new_markers) {
                if (const auto* type = type_selection_->find(placement.type)) {
                    // WSS-50: retain the authored force as a live unit of its mapped faction.
                    const auto role = type->kind == units::UnitKind::station ? UnitRole::station : UnitRole::placed;
                    if (auto added = add_unit(*owner, placement.type, role, placement, true); !added) return added;
                    keep_map_garrison(start_.units.back(), placement);
                    continue;
                }
            }
            auto where = pose(placement);
            if (!where) return Void::failure(where.error());
            auto rotation = yaw_rotation(where.value().second);
            if (!rotation) return Void::failure(rotation.error());
            const Vec3 position = where.value().first; // LZ-05: the map record holds its height
            StartUnit unit;
            unit.state.entity_id = static_cast<sim::EntityId>(start_.units.size() + 1U);
            unit.state.type_id = type_id(placement.type);
            unit.state.owner = *owner;
            unit.state.position = position;
            unit.state.rotation = rotation.value();
            unit.type = placement.type;
            unit.role = UnitRole::map_object;
            keep_map_garrison(unit, placement);
            unit.record = placement.record;
            unit.yaw_degrees = where.value().second;
            if (tilted(placement)) unit.dropped_orientation_degrees = placement.orientation_degrees;
            unit.victory_relevant = placement.victory_relevant;
            unit.hull = placement.hull;
            start_.units.push_back(std::move(unit));
        }
        for (const auto& spawn : pending)
            if (auto added = add_unit(spawn.owner, spawn.type->id, UnitRole::placed, *spawn.source); !added) return added;
        // SSU-11: seats and admitted map owners keep their IDs. On oversized maps, put unused
        // multiplayer players back in data order with the other optional campaign factions.
        if (map_first_ && map_filter_) {
            if (factions.size() > sim::tactical::max_players) {
                std::set<PlayerId> owners;
                for (const auto& unit : start_.units) owners.insert(unit.state.owner);
                std::erase_if(start_.players, [&](const StartPlayer& player) {
                    return !player.lobby && !owners.contains(player.player.player_id);
                });
            }
            for (std::size_t index = 0; index < factions.size() && start_.players.size() < sim::tactical::max_players; ++index)
                install(index);
        }
        return Void::success();
    }

    // MAT-08, MAT-09: a demo map's start. Every map-object placement stays, owned by the player of the
    // editor faction its owner index names (an index past the factions is the Neutral one); no
    // ownership deletion applies. A player exists for each faction that owns something and for the
    // authored neutral faction (capture's endpoint even without neutral placements); its id is its
    // editor index plus one and it stands on its own team. A type in the unit tables becomes a force
    // (role placed), anything else an inert map object as in a lobby start. The retail pass that
    // deleted playable factions' objects belongs to the lobby start only.
    core::Result<void> add_placed_forces() {
        using Void = core::Result<void>;
        const auto& factions = inputs_.factions;
        const auto neutral_faction = std::find_if(factions.begin(), factions.end(),
            [](const StartFaction& faction) { return faction.neutral; });
        struct Kept final {
            const MapPlacement* placement{};
            std::size_t faction{};
        };
        std::vector<Kept> kept;
        std::set<std::size_t> owners;
        for (const auto& placement : inputs_.placements) {
            if (!is_map_object_placement(placement) || invalid_squadron(placement.type)) continue;
            if (!placement.owner_index || *placement.owner_index < 0) {
                return Void::failure(fixture_error("map object record " + std::to_string(placement.record) + " ("
                    + placement.type + ") has no owner index"));
            }
            auto index = static_cast<std::size_t>(*placement.owner_index);
            if (index >= factions.size()) {
                if (neutral_faction == factions.end()) {
                    return Void::failure(fixture_error("map object record " + std::to_string(placement.record) + " ("
                        + placement.type + ") has an owner index past the factions and there is no neutral faction"));
                }
                index = static_cast<std::size_t>(neutral_faction - factions.begin());
            }
            if (roster_disabled_types().contains(type_id(placement.type))) {
                start_.removed.push_back({placement.record, placement.type, factions[index].name, Removal::roster_gated});
                continue;
            }
            kept.push_back({&placement, index});
            owners.insert(index);
        }
        // MAT-08: retail's default players include the neutral faction independently of map objects.
        // Props and markers do not create live owners, but their absence cannot remove capture's endpoint.
        if (neutral_faction != factions.end()) {
            owners.insert(static_cast<std::size_t>(neutral_faction - factions.begin()));
        }
        // MAT-08, MAT-23: retail makes a player of every authored faction. A scripted marker names factions that may own
        // nothing on the map (a mod's menu battle spawns all its fleets), so such a map gets every one of them.
        if (std::any_of(inputs_.placements.begin(), inputs_.placements.end(),
                [](const MapPlacement& placement) { return placement.marker && !placement.lua_script.empty(); })) {
            for (std::size_t index = 0; index < factions.size() && index < sim::tactical::max_players; ++index)
                owners.insert(index);
        }
        std::map<std::size_t, PlayerId> player_of;
        for (const std::size_t index : owners) {
            const auto controlled = std::find_if(fixture_.placed->ai.begin(), fixture_.placed->ai.end(),
                [&](const auto& entry) { return !factions[index].neutral && entry.first == index; });
            StartPlayer player;
            const auto id = static_cast<PlayerId>(index + 1U);
            if (id > sim::tactical::max_players) return Void::failure(fixture_error("too many editor players"));
            player.player = {id, static_cast<std::uint32_t>(index), faction_id(factions[index].name),
                controlled == fixture_.placed->ai.end() ? 0U : sim::tactical::player_flag_commandable};
            player.faction = factions[index].name;
            player.owner_index = static_cast<std::int32_t>(index);
            if (controlled != fixture_.placed->ai.end()) player.ai_player_type = controlled->second;
            player_of[index] = id;
            start_.players.push_back(std::move(player));
        }
        for (const Kept& entry : kept) {
            const MapPlacement& placement = *entry.placement;
            auto where = pose(placement);
            if (!where) return Void::failure(where.error());
            auto rotation = yaw_rotation(where.value().second);
            if (!rotation) return Void::failure(rotation.error());
            const Vec3 position = where.value().first; // LZ-05: the map record holds its height
            StartUnit unit;
            unit.state.entity_id = static_cast<sim::EntityId>(start_.units.size() + 1U);
            unit.state.type_id = type_id(placement.type);
            unit.state.owner = player_of.at(entry.faction);
            unit.state.position = position;
            unit.state.rotation = rotation.value();
            unit.type = placement.type;
            unit.role = UnitRole::map_object;
            keep_map_garrison(unit, placement);
            unit.record = placement.record;
            unit.yaw_degrees = where.value().second;
            if (tilted(placement)) unit.dropped_orientation_degrees = placement.orientation_degrees;
            unit.victory_relevant = placement.victory_relevant;
            unit.hull = placement.hull;
            if (const auto* type = type_selection_->find(placement.type)) {
                unit.type = type->id;
                unit.role = UnitRole::placed;
                unit.combat_power = combat_power(*type_selection_, *type, power_notes_);
                unit.reveal_range = units::sensor_range(*type);
                unit.victory_relevant = type->victory_relevant;
                unit.hull = type->hull;
                if (type->kind == units::UnitKind::squadron) {
                    unit.craft = static_cast<std::uint32_t>(type->members.size());
                    if (!type->members.empty()) unit.craft_type = type->members.front().craft;
                }
            }
            start_.units.push_back(std::move(unit));
        }
        return Void::success();
    }

    // #75: every squadron company is its squadron's team container; its craft follow the map
    // objects, in company then member order. Each craft is created on the company's marker and
    // placed on its own by place_companies() (PL-01, space-fighters FC-02): retail gives the craft
    // no Squadron_Offsets slot at creation. The company keeps the squadron's combat power (SK-24).
    core::Result<void> add_squadron_craft() {
        using Void = core::Result<void>;
        const auto companies = start_.units.size();
        for (std::size_t index = 0; index < companies; ++index) {
            const StartUnit company = start_.units[index];
            // WGT-125: a campaign battle's map-placed squadron (a corruption mission's own fighters) brings its craft too.
            if (company.role == UnitRole::map_object && !selected_) continue;
            const auto* type = type_selection_->find(company.type);
            if (type == nullptr || type->kind != units::UnitKind::squadron || type->members.empty()) continue;
            sim::tactical::Squadron squadron;
            squadron.container = company.state.entity_id;
            for (const auto& member : type->members) {
                const auto* craft = type_selection_->find(member.craft);
                if (craft == nullptr) return Void::failure(fixture_error("craft type " + member.craft + " is not in the unit tables"));
                // SK-05: the craft is created at its company's point raised by its own height;
                // place_companies() then moves it to its free point at that height. A demo map's
                // placed company and a campaign map's squadron have no marker to search from: their
                // craft stand on their Squadron_Offsets slots turned by the company's yaw (MAT-08, WGT-125).
                Vec3 at = company.state.position;
                if ((company.role == UnitRole::placed || company.role == UnitRole::map_object) && member.offset) {
                    auto turned = turn_offset(*member.offset, company.yaw_degrees);
                    if (!turned) return Void::failure(turned.error());
                    const auto x = sum(at.x, turned.value().x);
                    const auto y = sum(at.y, turned.value().y);
                    const auto z = sum(at.z, turned.value().z);
                    if (!x || !y || !z) return Void::failure(fixture_error("squadron offset overflows"));
                    at = {*x, *y, *z};
                }
                auto position = layer_position(at, craft->movement.layer_z_adjust);
                if (!position) return Void::failure(position.error());
                StartUnit unit;
                unit.state.entity_id = static_cast<sim::EntityId>(start_.units.size() + 1U);
                unit.state.type_id = type_id(craft->id);
                unit.state.owner = company.state.owner;
                unit.state.position = position.value();
                unit.state.rotation = company.state.rotation;
                unit.type = craft->id;
                unit.role = UnitRole::craft;
                unit.record = company.record;
                unit.yaw_degrees = company.yaw_degrees;
                unit.reveal_range = units::sensor_range(*craft);
                unit.victory_relevant = craft->victory_relevant;
                unit.hull = craft->hull;
                squadron.members.push_back(unit.state.entity_id);
                start_.units.push_back(std::move(unit));
            }
            // FL-06: create all craft first, then partition them in authored order.
            // Keep the already allocated company ID for the first team.
            const auto members = std::move(squadron.members);
            for (std::size_t begin = 0; begin < members.size();) {
                const auto count = std::min<std::size_t>(members.size() - begin, type->max_squad_size);
                sim::tactical::Squadron team;
                if (begin == 0) {
                    team.container = company.state.entity_id;
                    start_.units[index].craft = static_cast<std::uint32_t>(count);
                }
                else {
                    StartUnit extra = company;
                    extra.split_tail = true;
                    extra.state.entity_id = static_cast<sim::EntityId>(start_.units.size() + 1U);
                    team.container = extra.state.entity_id;
                    team.company = company.state.entity_id; // FL-23
                    split_tails_.insert(team.container);
                    extra.craft = static_cast<std::uint32_t>(count);
                    start_.units.push_back(std::move(extra));
                }
                team.members.assign(members.begin() + begin, members.begin() + begin + count);
                start_.setup.squadrons.push_back(std::move(team));
                begin += count;
            }
        }
        std::sort(start_.setup.squadrons.begin(), start_.setup.squadrons.end(), [](const auto& a, const auto& b) {
            return a.container < b.container;
        });
        return Void::success();
    }

    // #597 (docs/behaviour/space-movement.md PL-01 to PL-07): each starting company, and each craft
    // of a squadron company, goes to the first free point near its spawn marker, in the order
    // retail creates them: the lobby players in slot order, each player's companies in list order,
    // a squadron's craft in member order. The map objects and the stations are there first
    // (unverified for the stations: the order of the base and the forces is untraced; on
    // Coruscant they are over 1000 units apart). Each placed object blocks the ones after it. A
    // squadron company's team container stands where the tick puts it (V-03).
    core::Result<void> place_companies() {
        using Void = core::Result<void>;
        std::vector<PlacementBox> blockers;
        const auto block = [&](const std::optional<PlacementBox>& box, const StartUnit& unit) -> Void {
            if (!box) return Void::success();
            auto bounds = blocker_bounds(*box, unit.state.position, unit.yaw_degrees);
            if (!bounds) return Void::failure(bounds.error());
            blockers.push_back(bounds.value());
            return Void::success();
        };
        // PL-02: a super capital is placed on the point and never blocks.
        const auto box_of = [](const units::UnitType& type) -> std::optional<PlacementBox> {
            if (detail::iequals(type.movement.space_layer, "SuperCapital")) return std::nullopt;
            return placement_box(type);
        };
        for (const auto& unit : start_.units) {
            if (unit.role == UnitRole::map_object) {
                const auto& obstacles = inputs_.tables->obstacles;
                const auto obstacle = std::find_if(obstacles.begin(), obstacles.end(),
                    [&](const units::ObstacleType& entry) { return detail::iequals(entry.id, unit.type); });
                if (obstacle != obstacles.end() && !detail::iequals(obstacle->space_layer, "SuperCapital")) {
                    if (auto added = block(placement_box(*obstacle), unit); !added) return added;
                } else if (const auto* type = type_selection_->find(unit.type)) {
                    // WBP-01: a promoted live pad keeps blocking initial fleet placement (PL-02).
                    if (auto added = block(box_of(*type), unit); !added) return added;
                }
            } else if (unit.role == UnitRole::station) {
                const auto* type = type_selection_->find(unit.type);
                if (type != nullptr) {
                    if (auto added = block(box_of(*type), unit); !added) return added;
                }
            }
        }
        // SK-05: FoC creates each object at the point placement found, raised by its type's
        // Layer_Z_Adjust (space-movement LZ-01); `centre` is the marker on its own plane.
        const auto place = [&](StartUnit& unit, const Vec3 centre) -> Void {
            const auto* type = type_selection_->find(unit.type);
            const auto box = type == nullptr ? std::nullopt : box_of(*type);
            const auto height = type == nullptr ? std::optional<Fixed>{} : type->movement.layer_z_adjust;
            const auto raise = [&](const Vec3 at) -> Void {
                auto raised = layer_position(at, height);
                if (!raised) return Void::failure(raised.error());
                unit.state.position = raised.value();
                return Void::success();
            };
            if (!box) return raise(centre); // PL-02
            // PL-03: the search starts at the marker's facing yaw less 45 degrees.
            Fixed start_angle;
            if (!sim::math::try_add(
                    unit.yaw_degrees, Fixed::from_raw(start_search_angle_offset_degrees * Fixed::scale), start_angle)) {
                return Void::failure(fixture_error("start angle overflows"));
            }
            const FreeSpaceSearch search{centre, *box, start_angle};
            auto found = find_free_space(search, blockers);
            if (!found) return Void::failure(found.error());
            // PL-07: nothing free puts it at the origin.
            if (auto raised = raise(found.value().value_or(Vec3{})); !raised) return raised;
            return block(box, unit);
        };
        std::map<sim::EntityId, const sim::tactical::Squadron*> squadrons;
        for (const auto& squadron : start_.setup.squadrons) squadrons.emplace(squadron.container, &squadron);
        for (auto& company : start_.units) {
            if (company.role != UnitRole::free_unit && company.role != UnitRole::fleet) continue;
            // The company was created raised by its own height (add_unit); the search runs on the
            // marker's plane.
            Vec3 marker = company.state.position;
            if (const auto* type = type_selection_->find(company.type); type != nullptr && own_height(*type)) {
                if (!sim::math::try_subtract(marker.z, *own_height(*type), marker.z)) {
                    return Void::failure(fixture_error(company.type + " marker height overflows"));
                }
            }
            const auto squadron = squadrons.find(company.state.entity_id);
            if (squadron == squadrons.end()) {
                if (auto placed = place(company, marker); !placed) return placed;
                continue;
            }
            Vec3 low{};
            Vec3 high{};
            bool first = true;
            for (const auto member : squadron->second->members) {
                auto& craft = start_.units[member - 1U];
                if (auto placed = place(craft, marker); !placed) return placed;
                const Vec3& at = craft.state.position;
                low = first ? at : Vec3{std::min(low.x, at.x), std::min(low.y, at.y), std::min(low.z, at.z)};
                high = first ? at : Vec3{std::max(high.x, at.x), std::max(high.y, at.y), std::max(high.z, at.z)};
                first = false;
            }
            // Space-visibility V-03: the container stands at the centre of its craft's bounding box,
            // per axis halfway between the extreme craft (the floor of the Q24 midpoint).
            const auto midpoint = [](const Fixed from, const Fixed to) {
                const auto half = (static_cast<std::uint64_t>(to.raw()) - static_cast<std::uint64_t>(from.raw())) / 2U;
                return Fixed::from_raw(static_cast<std::int64_t>(static_cast<std::uint64_t>(from.raw()) + half));
            };
            company.state.position = {midpoint(low.x, high.x), midpoint(low.y, high.y), midpoint(low.z, high.z)};
        }
        return Void::success();
    }

    core::Result<void> check_ids() const {
        std::map<std::uint64_t, std::string> names;
        const auto claim = [&](const std::uint64_t id, const std::string& name) {
            const auto [found, inserted] = names.emplace(id, name);
            return inserted || detail::iequals(found->second, name);
        };
        for (const auto& unit : start_.units) {
            if (!claim(unit.state.type_id, unit.type)) {
                return core::Result<void>::failure(fixture_error("type ID collision: " + unit.type));
            }
        }
        names.clear();
        for (const auto& player : start_.players) {
            if (!claim(player.player.faction_id, player.faction)) {
                return core::Result<void>::failure(fixture_error("faction ID collision: " + player.faction));
            }
        }
        return core::Result<void>::success();
    }

    void add_launches() {
        for (const auto& unit : start_.units) {
            const auto* type = unit.role == UnitRole::map_object ? nullptr : type_selection_->find(unit.type);
            if (type == nullptr || !type->spawner || !unit.state.garrison_enabled) continue;
            for (const auto& entry : type->spawner->starting) {
                Launch launch;
                launch.spawner = unit.state.entity_id;
                launch.spawner_type = unit.type;
                launch.owner = unit.state.owner;
                launch.squadron = entry.squadron;
                launch.count = entry.count;
                launch.delay_seconds = type->spawner->delay_seconds;
                const auto* squadron = type_selection_->find(entry.squadron);
                const auto power = squadron == nullptr ? std::nullopt : combat_power(*type_selection_, *squadron, power_notes_);
                launch.combat_power = power ? units::multiply_power(*power, entry.count, unit.type,
                    unit.type + " launch combat power: ", diagnostic_codes::input, &power_notes_) : Fixed{};
                start_.launches.push_back(std::move(launch));
            }
        }
        for (auto& player : start_.players) {
            for (const auto& unit : start_.units) {
                if (unit.state.owner == player.player.player_id && unit.combat_power && unit.role != UnitRole::map_object) {
                    player.combat_power_tick_zero = units::add_power(player.combat_power_tick_zero, *unit.combat_power,
                        "player " + std::to_string(player.player.player_id), "starting combat power: ",
                        diagnostic_codes::input, &power_notes_);
                }
            }
            for (const auto& launch : start_.launches) {
                if (launch.owner == player.player.player_id) {
                    player.combat_power_launches = units::add_power(player.combat_power_launches, launch.combat_power,
                        "player " + std::to_string(player.player.player_id), "launch combat power: ",
                        diagnostic_codes::input, &power_notes_);
                }
            }
        }
    }

    const Fixture& fixture_;
    const StartInputs& inputs_;
    std::optional<std::span<const SelectedStartUnit>> selected_;
    bool map_first_{};
    MapObjectFilter map_filter_{};
    SkirmishStart start_;
    std::optional<units::ContentTypeSelection> type_selection_;
    core::LoadNoteBuffer power_notes_;
};

} // namespace

const Fixture& m2_fixture() {
    static const Fixture fixture = [] {
        Fixture value;
        value.map = "data/art/maps/_mp_space_coruscant.ted";
        value.map_sha256 = "91a1fd50ae8ac521e43773f60a3743d64eceb3a00736d80f0ae2234d95108286";
        value.slots.push_back({1, "Rebel", 0, true, {"Y-Wing_Squadron", "Corellian_Corvette", "Nebulon_B_Frigate", "Calamari_Cruiser"}});
        value.slots.push_back({2, "Empire", 1, false, {"Tartan_Patrol_Cruiser", "Acclamator_Assault_Ship"}});
        value.pre_built_base = true;
        value.free_starting_units = true;
        value.seed = 67;
        return value;
    }();
    return fixture;
}

bool is_map_object_placement(const MapPlacement& placement) noexcept {
    // WHZ-01: authored hazard participation admits space props to the simulation.
    return (!placement.marker || placement.reinforcement_point || placement.ability_source) && !placement.type.empty()
        && (placement.space_hazard || !core::is_space_prop_element(placement.element));
}

std::vector<std::string> placed_force_types(const std::vector<MapPlacement>& placements) {
    std::vector<std::string> types;
    for (const MapPlacement& placement : placements) {
        if (!is_map_object_placement(placement) || placement.space_hazard
            || core::is_space_prop_element(placement.element)) continue;
        if (roster_disabled_types().contains(type_id(placement.type))) continue;
        types.push_back(placement.type);
    }
    std::sort(types.begin(), types.end());
    types.erase(std::unique(types.begin(), types.end(),
        [](const std::string& a, const std::string& b) { return detail::iequals(a, b); }), types.end());
    return types;
}

std::map<sim::tactical::TypeId, std::string> map_object_type_names(const std::vector<MapPlacement>& placements) {
    std::map<sim::tactical::TypeId, std::string> names;
    for (const MapPlacement& placement : placements) {
        if (is_map_object_placement(placement)) names.emplace(type_id(placement.type), placement.type);
    }
    return names;
}

std::vector<sim::tactical::SensorProfile> sensor_table(const units::UnitTables& tables, core::LoadNoteBuffer* load_notes) {
    const units::ContentTypeSelection type_selection(tables);
    std::map<sim::tactical::TypeId, sim::tactical::SensorProfile> profiles;
    for (const auto& type : tables.units) {
        if (!type_selection.keeps(type)) continue;
        const auto range = units::sensor_range(type);
        if (!range && !type.multisample_fow && !type.team_of_one_reveal_range) continue;
        sim::tactical::SensorProfile profile;
        profile.type_id = type_id(type.id);
        profile.reveals = range.has_value();
        profile.reveal_range = range.value_or(Fixed{});
        profile.team_of_one_range = type.team_of_one_reveal_range.value_or(Fixed{});
        profile.team_of_one_dense_multiplier = type.team_of_one_dense_fow_multiplier;
        profile.dense_multiplier = type.kind == units::UnitKind::squadron
            ? type.team_dense_fow_multiplier : type.dense_fow_multiplier;
        profile.multisample = type.multisample_fow;
        const auto scale = type.scale_factor.value_or(Fixed::from_raw(Fixed::scale));
        profile.box_offset = {sim::math::multiply(type.fog_box_offset.x, scale).value(),
            sim::math::multiply(type.fog_box_offset.y, scale).value()};
        if (type.footprint.route_box != units::RouteBoxMode::off && type.kind != units::UnitKind::craft) {
            profile.half_extents = units::scaled_route_box(type, load_notes);
        } else if (type.footprint.collision_x || (type.footprint.custom_hard_x && type.footprint.custom_hard_y
            && type.footprint.custom_hard_x->raw() > 0 && type.footprint.custom_hard_y->raw() > 0)) {
            const auto [along, across] = units::route_box_extents(type.footprint, false);
            profile.half_extents = {sim::math::multiply(along, scale).value(), sim::math::multiply(across, scale).value()};
        }
        if (type.collision) {
            // V-19: the model box's centre is added without unit yaw.
            const auto midpoint = [](const Fixed low, const Fixed high) {
                return Fixed::from_raw(low.raw() / 2 + high.raw() / 2);
            };
            const auto half = [](const Fixed low, const Fixed high) {
                return Fixed::from_raw(high.raw() / 2 - low.raw() / 2);
            };
            profile.flash_offset = {midpoint(type.collision->min.x, type.collision->max.x),
                midpoint(type.collision->min.y, type.collision->max.y), Fixed{}};
            profile.flash_radius = std::max(half(type.collision->min.x, type.collision->max.x),
                half(type.collision->min.y, type.collision->max.y));
        } else {
            profile.flash_radius = Fixed::from_raw((type.model_path.empty() ? 10 : 1) * Fixed::scale); // V-19
        }
        profiles.emplace(profile.type_id, profile);
    }
    std::vector<sim::tactical::SensorProfile> sensors;
    for (const auto& [id, profile] : profiles) { static_cast<void>(id); sensors.push_back(profile); }
    return sensors;
}

std::vector<sim::tactical::SensorProfile> revealed_sensor_table(const std::span<const sim::tactical::TypeId> types) {
    std::vector<sim::tactical::TypeId> sorted(types.begin(), types.end());
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    std::vector<sim::tactical::SensorProfile> sensors;
    for (const auto id : sorted) sensors.push_back({id, Fixed::from_raw(revealed_sensor_range * Fixed::scale)});
    return sensors;
}

core::Result<SkirmishStart> build_start(const Fixture& fixture, const StartInputs& inputs) {
    auto start = Builder(fixture, inputs).run();
    if (start) {
        start.value().victory_condition = fixture.victory_condition.value_or(inputs.space_victory_condition);
        if (inputs.tables) start.value().arrivals = battle::plan_start_arrivals(start.value(), *inputs.tables);
    }
    return start;
}

core::Result<SkirmishStart> build_selected_start(const Fixture& fixture, const StartInputs& inputs,
    const std::span<const SelectedStartUnit> selected, const bool map_first, const MapObjectFilter& map_filter) {
    auto start = Builder(fixture, inputs, selected, map_first, map_filter).run();
    if (start) {
        start.value().victory_condition = fixture.victory_condition.value_or(inputs.space_victory_condition);
        if (inputs.tables) start.value().arrivals = battle::plan_start_arrivals(start.value(), *inputs.tables);
    }
    return start;
}

sim::tactical::TacticalSetup recording_setup(const Fixture& fixture, const SkirmishStart& start) {
    auto setup = start.setup;
    setup.fitted_space_fog = setup.domain == sim::tactical::BattleDomain::space && fixture.fitted_space_fog;
    setup.space_fleet_grouping = setup.domain == sim::tactical::BattleDomain::space && fixture.space_fleet_grouping;
    setup.match_identity = start.identity;
    sim::tactical::ReplaySkirmishSetup metadata;
    metadata.map = start.map;
    if (const auto canonical = vfs::canonicalize(metadata.map); canonical) metadata.map = canonical.value();
    metadata.map_sha256 = start.map_sha256;
    metadata.match = start.match;
    metadata.victory_condition = static_cast<std::uint32_t>(start.victory_condition);
    for (const auto& slot : fixture.slots)
        metadata.slots.push_back({slot.slot, slot.human, slot.colour_index, slot.fleet,
            slot.human ? sim::tactical::AiLevel::normal : slot.difficulty});
    setup.skirmish = std::move(metadata);
    return setup;
}

core::Result<void> validate_replay_identity(const sim::tactical::TacticalSetup& setup, const StartInputs& inputs) {
    if (setup.match_identity) {
        if (auto valid = sim::validate_match_identity(*setup.match_identity); !valid) return valid;
        // #4589: a recording made on lenient content names the types it skipped; derive ours the same way.
        std::vector<std::string> skipped_types;
        const auto& domains = setup.match_identity->domains;
        if (inputs.tables != nullptr && std::any_of(domains.begin(), domains.end(),
                [](const auto& domain) { return domain.name == "skipped-types"; })) {
            skipped_types = skipped_type_ids_of(*inputs.tables);
        }
        if (auto mismatch = sim::describe_mismatch(*setup.match_identity, match_identity(inputs, skipped_types)))
            return core::Result<void>::failure(std::move(*mismatch));
    }
    return core::Result<void>::success();
}

FixtureOptions recorded_fixture_options(const sim::tactical::TacticalSetup& setup, std::string map,
    const data::Catalog& catalog) {
    FixtureOptions options;
    options.map = std::move(map);
    if (!setup.skirmish || setup.skirmish->campaign_origin || setup.campaign) return options;
    const auto playable = setup_factions(catalog);
    std::vector<LobbySlot> seats;
    for (const auto& player : setup.players) {
        if (!player.commandable()) continue;
        const auto faction = std::find_if(playable.begin(), playable.end(),
            [&](const auto& entry) { return faction_id(entry.name) == player.faction_id; });
        if (faction == playable.end()) return options;
        const auto recorded = std::find_if(setup.skirmish->slots.begin(), setup.skirmish->slots.end(),
            [&](const auto& entry) { return entry.player == player.player_id; });
        if (recorded == setup.skirmish->slots.end()) return options;
        LobbySlot seat{player.player_id, faction->name, player.team_id, recorded->human, recorded->fleet, recorded->colour_index};
        seat.difficulty = recorded->difficulty;
        seats.push_back(std::move(seat));
    }
    if (seats.size() >= 2) options.slots = std::move(seats);
    return options;
}

core::Result<Fixture> replay_fixture(const Fixture& base, const StartInputs& inputs,
    const sim::tactical::TacticalSetup& setup, const bool check_identity) {
    if (check_identity) if (auto valid = validate_replay_identity(setup, inputs); !valid)
        return core::Result<Fixture>::failure(valid.error());
    auto fixture = base;
    fixture.seed = setup.seed;
    fixture.space_fleet_grouping = setup.space_fleet_grouping;
    fixture.fitted_space_fog = setup.fitted_space_fog;
    fixture.match = replay_match_options(setup, inputs.match_defaults);
    if (setup.skirmish) {
        fixture.map = setup.skirmish->map;
        fixture.map_sha256 = setup.skirmish->map_sha256;
        fixture.victory_condition = static_cast<sim::tactical::VictoryCondition>(setup.skirmish->victory_condition);
    }
    fixture.slots.clear();
    const auto humans = human_slots(base);
    for (const auto& player : setup.players) {
        if (!player.commandable()) continue;
        const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(), [&](const auto& entry) {
            return faction_id(entry.name) == player.faction_id;
        });
        if (faction == inputs.factions.end()) {
            return core::Result<Fixture>::failure(detail::error(diagnostic_codes::fixture,
                "replay lobby faction is absent from the selected map's content"));
        }
        LobbySlot slot{player.player_id, faction->name, player.team_id,
            std::find(humans.begin(), humans.end(), player.player_id) != humans.end(), {}, std::nullopt};
        if (setup.skirmish) {
            const auto recorded = std::find_if(setup.skirmish->slots.begin(), setup.skirmish->slots.end(),
                [&](const auto& entry) { return entry.player == player.player_id; });
            if (recorded == setup.skirmish->slots.end()) {
                return core::Result<Fixture>::failure(detail::error(diagnostic_codes::fixture, "SKSU lacks a lobby slot"));
            }
            slot.human = recorded->human;
            slot.difficulty = recorded->difficulty;
            slot.colour_index = recorded->colour_index;
            slot.fleet = recorded->fleet;
        }
        slot.abilities_autofire = (player.flags & sim::tactical::player_flag_manual_abilities) == 0U;
        fixture.slots.push_back(std::move(slot));
    }
    return core::Result<Fixture>::success(std::move(fixture));
}

} // namespace eawr::skirmish
