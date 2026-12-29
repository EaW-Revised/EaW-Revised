#include "eawr/core/load_profile.hpp"
#include "eawr/vfs/vfs.hpp"
#include "live_session_view.hpp"
#include "eawr/presentation/particles/lane_guard.hpp"
#include "eawr/presentation/ui/pads.hpp"

#include "shutdown_trace.hpp"
#include "frame_timer.hpp"

#include "eawr/platform/live_ai.hpp"
#include "eawr/presentation/live/land_attack_clips.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables.hpp"

#include "viewer_path.hpp"
#include "presentation_constants.hpp"

#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sstream>
#include <utility>

#include "live_session_internal.hpp"

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
using namespace live_session_detail;

namespace {
[[nodiscard]] bool iequal(const std::string_view left, const std::string_view right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
}

[[nodiscard]] double seconds_tag(const data::EffectiveObject& object, const std::string_view tag, const double fallback) {
    std::string text = tag_text(object, tag);
    if (!text.empty() && (text.back() == 'f' || text.back() == 'F')) text.pop_back();
    return parse_double(text).value_or(fallback);
}

[[nodiscard]] bool land_infantry(const data::EffectiveObject& object, bool land) {
    return land && (iequal(object.type_name, "GroundInfantry")
        || iequal(tag_text(object, "MovementClass"), "Infantry"));
}

// UA-07/UA-P1: ordinary land infantry fall using their own model when no ordinary clone is authored.
[[nodiscard]] bool remove_upon_death_of(const data::EffectiveObject& object) {
    const std::string remove = tag_text(object, "Remove_Upon_Death");
    return iequal(remove, "true") || iequal(remove, "yes");
}

// UA-08: only a unit whose CategoryMask names Infantry leaves a body for the game constant's time.
[[nodiscard]] bool infantry_category(const data::EffectiveObject& object) {
    std::string list = tag_text(object, "CategoryMask");
    std::replace_if(list.begin(), list.end(), [](const char c) { return c == '|' || c == ','; }, ' ');
    std::istringstream words(list);
    for (std::string word; words >> word;) if (iequal(word, "Infantry")) return true;
    return false;
}

[[nodiscard]] std::vector<std::string> list_tag(const data::EffectiveObject& object, const std::string_view tag) {
    std::string list = tag_text(object, tag);
    std::replace(list.begin(), list.end(), ',', ' ');
    std::istringstream words(list);
    return {std::istream_iterator<std::string>(words), std::istream_iterator<std::string>()};
}

[[nodiscard]] bool has_end_explosion(const data::EffectiveObject& object) {
    return !list_tag(object, "Death_Explosions_End").empty();
}

[[nodiscard]] bool has_end_effects(const data::EffectiveObject& object) {
    return has_end_explosion(object) || !tag_text(object, "Death_SFXEvent_End_Die").empty();
}

// UA-18: the damage stage at no health: the last one listed, as every threshold is met.
[[nodiscard]] std::optional<std::uint32_t> wreck_alternate(const data::EffectiveObject& object) {
    const auto thresholds = list_tag(object, "Land_Damage_Thresholds");
    const auto alternates = list_tag(object, "Land_Damage_Alternates");
    std::optional<std::uint32_t> result;
    for (std::size_t index = 0; index < std::min(thresholds.size(), alternates.size()); ++index) {
        const auto health = parse_double(thresholds[index]);
        const auto alternate = parse_u64(alternates[index]);
        if (health && *health >= 0.0 && alternate && *alternate < 32U) result = static_cast<std::uint32_t>(*alternate);
    }
    return result;
}

[[nodiscard]] std::vector<std::string> death_clone_entries(const data::EffectiveObject& object) {
    std::vector<std::string> entries;
    for (const data::EffectiveValue& value : object.values) {
        if (iequal(value.value.name, "Death_Clone")) entries.push_back(value.value.raw_text);
    }
    return entries;
}

[[nodiscard]] bool tactical_super_weapon(const data::EffectiveObject& object) {
    for (const std::string_view tag : {"Behavior", "SpaceBehavior"}) {
        std::string list = tag_text(object, tag);
        std::replace(list.begin(), list.end(), ',', ' ');
        std::istringstream words(list);
        for (std::string word; words >> word;) {
            if (iequal(word, "TACTICAL_SUPER_WEAPON")) return true;
        }
    }
    return false;
}

// `draw` picks among several entries of the kind (UA-07).
[[nodiscard]] std::optional<std::string> death_clone_of(const data::EffectiveObject& object, bool infantry, bool land,
    const tactical::DamageKind kind = tactical::DamageKind::unspecified, const std::uint64_t draw = 0) {
    const auto entries = death_clone_entries(object);
    return animation::death_leftover_type(entries, object.object_id, infantry, remove_upon_death_of(object),
        !battle_model_path(object, land).empty(), tactical_super_weapon(object), tactical::damage_kind_name(kind), draw);
}

// The clip types #81 selects from tactical state, for the report.
constexpr std::array<std::size_t, 8> reported_clip_types{
    animation::clip_types::idle, animation::clip_types::space_idle, animation::clip_types::move,
    animation::clip_types::attack, animation::clip_types::attack_idle, animation::clip_types::die,
    animation::clip_types::deploy, animation::clip_types::undeploy};
} // namespace

void LiveSessionView::prepare_clips(const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    infantry_death_persistence_.reset();
    if (options_.land) {
        if (const auto constants = data::load_document(filesystem, "data/xml/gameconstants.xml")) {
            if (const auto* tag = presentation_constants::last_child(&constants.value(), "Override_Death_Persistence_Duration")) {
                data::tag_trace::used(*tag);
                infantry_death_persistence_ = presentation_constants::number<double>(tag->raw_text);
            }
        }
    }
    const auto exists = [&](const std::string& path) { return static_cast<bool>(filesystem.stat(path)); };
    const auto clip_counts = [&](const std::string& model, const std::string& anim_override) {
        std::string counts = "{";
        for (std::size_t index = 0; index < reported_clip_types.size(); ++index) {
            const std::size_t type = reported_clip_types[index];
            counts += (index ? ", " : "") + json(animation::clip_type_names[type]) + ": "
                + std::to_string(animation::model_clip_paths(model, type, exists, anim_override).size());
        }
        return counts + "}";
    };
    std::map<std::string, bool> reported;
    const std::size_t units = placed_ships_.size();
    // The session's units are the first placed ships; an m2 start lists them in the same order
    // (with their fighters' craft type), a replay only by type.
    for (std::size_t index = 0; index < units; ++index) {
        const std::string unit_type = placed_ships_[index].object_id;
        const sim::EntityId entity = placed_ships_[index].live_entity;
        const std::string craft_type = start_ && index < start_->units.size() ? start_->units[index].craft_type : "";
        for (const std::string& type : {unit_type, craft_type}) {
            if (type.empty() || reported[type]) continue;
            reported[type] = true;
            const auto object = catalog.resolve_shared(type, data::Category::game_object);
            if (!object) continue;
            const std::string model = battle_model_path(*object.value(), options_.land);
            std::string row = "{\"type\": " + json(type) + ", \"model\": " + json(model) + ", \"clips\": "
                + (model.empty() ? std::string("null")
                                 : clip_counts(model, tag_text(*object.value(), options_.land ? "Land_Model_Anim_Override_Name" : "Space_Model_Anim_Override_Name")));
            const auto clone_type = death_clone_of(*object.value(), land_infantry(*object.value(), options_.land), options_.land);
            row += ", \"death_clone\": " + (clone_type ? json(*clone_type) : std::string("null"));
            if (clone_type) {
                if (const auto clone = catalog.resolve_shared(*clone_type, data::Category::game_object)) {
                    const std::string clone_model = battle_model_path(*clone.value(), options_.land);
                    row += ", \"clone_model\": " + json(clone_model) + ", \"clone_clips\": "
                        + clip_counts(clone_model, tag_text(*clone.value(), options_.land ? "Land_Model_Anim_Override_Name" : "Space_Model_Anim_Override_Name"));
                }
            }
            unit_clip_rows_.push_back(row + "}");
        }

        // The unit's death clone, its clip variant drawn from the unit's ID (UA-P2).
        if (auto death = prepare_death_clone(filesystem, catalog, index, entity)) {
            death_clones_.emplace(entity, std::move(*death));
        }
    }
}

std::optional<LiveSessionView::DeathClone> LiveSessionView::prepare_death_clone(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const std::size_t source, const std::uint64_t variant_key, const tactical::DamageKind kind,
    const std::optional<std::uint64_t> clone_draw) {
    const auto exists = [&](const std::string& path) { return static_cast<bool>(filesystem.stat(path)); };
    const std::string unit_type = placed_ships_[source].object_id;
    const sim::EntityId entity = placed_ships_[source].live_entity;
    // Its type by the Death_Clone rule, its Specific_Death_Anim_Type clip (UA-08).
    // The shared object: this runs for every launch slot, thousands in a large battle, and only reads it.
    const auto object = catalog.resolve_shared(unit_type, data::Category::game_object);
    if (!object) return std::nullopt;
    const bool infantry = land_infantry(*object.value(), options_.land);
    const auto clone_type = death_clone_of(*object.value(), infantry, options_.land, kind,
        clone_draw.value_or(options_.land ? variant_key : 0U));
    if (!clone_type) return std::nullopt;
    const auto clone = *clone_type == unit_type ? object : catalog.resolve_shared(*clone_type, data::Category::game_object);
    std::string status = "ready";
    std::string clip_type(animation::clip_type_names[animation::clip_types::die]);
    bool removed = false;
    DeathClone death{.ship = placed_ships_.size(), .type = *clone_type, .clip = {}};
    death.own_type = *clone_type == unit_type;
    // UA-P3: a clone made for the killing blow's kind also starts from the soldier's last pose, if its skeleton fits.
    death.infantry_copy = infantry && (death.own_type || kind != tactical::DamageKind::unspecified);
    if (!clone) {
        status = "clone type not in the catalog";
    } else {
        const std::string declared = options_.death_anim_type.empty()
            ? tag_text(*clone.value(), "Specific_Death_Anim_Type") : options_.death_anim_type;
        std::size_t type = animation::clip_types::die;
        if (!declared.empty()) {
            if (const auto found = animation::clip_type_index(declared)) {
                type = *found;
            } else {
                status = "Specific_Death_Anim_Type " + declared + " is no clip type; DIE is used (unverified)";
            }
        }
        clip_type = animation::clip_type_names[type];
        std::optional<std::uint32_t> declared_index;
        if (const std::string text = tag_text(*clone.value(), "Specific_Death_Anim_Index"); !text.empty()) {
            if (const auto value = parse_u64(text); value && *value <= 0xFFFFU) {
                // 0xffff is retail's "draw one" (UC-E9).
                if (*value != 0xFFFFU) declared_index = static_cast<std::uint32_t>(*value);
            }
        }
        const std::string clone_model = battle_model_path(*clone.value(), options_.land);
        const auto clips = animation::model_clip_paths(clone_model, type, exists,
            tag_text(*clone.value(), options_.land ? "Land_Model_Anim_Override_Name" : "Space_Model_Anim_Override_Name"));
        // Retail draws an undeclared variant with the synchronized random generator; the view
        // takes it from the unit's ID, so every run shows the same one (UA-P2).
        const auto variant = animation::death_clip_variant(clips.size(), declared_index, variant_key);
        if (variant) death.clip = clips[*variant];
        death.remove_upon_death = remove_upon_death_of(*clone.value());
        if (!variant) {
            if (animation::death_start(false, death.remove_upon_death) == animation::DeathStart::removed) {
                removed = true;
                status = "no " + clip_type + " clip: removed at once (Remove_Upon_Death)";
            } else {
                status = "no " + clip_type + " clip: the clone keeps its pose";
            }
        }
        death.playback.blend_ticks = static_cast<std::uint32_t>(
            animation::seconds_to_ticks(0.5, tactical::logical_frames_per_second).value_or(0U));
        const double type_persistence = seconds_tag(*clone.value(), "Death_Persistence_Duration", -1.0);
        const double persistence = options_.death_persistence.value_or(infantry_category(*object.value())
            ? infantry_death_persistence_.value_or(type_persistence) : type_persistence);
        if (persistence >= 0.0) {
            death.playback.persistence_ticks = animation::seconds_to_ticks(persistence, tactical::logical_frames_per_second);
        }
        death.playback.fade_ticks = animation::seconds_to_ticks(
            seconds_tag(*clone.value(), "Death_Fade_Time", 0.25), tactical::logical_frames_per_second).value_or(0U);
        // UA-17: a wreck that ends in an explosion is gone at once, without a fade. Space plays no such explosion (UA-P7).
        if (options_.land && has_end_explosion(*clone.value())) death.playback.fade_ticks = 0;
        death.end_effects = has_end_effects(*clone.value());
        if (options_.land) death.damage_alternate = wreck_alternate(*clone.value());
    }
    death_clone_rows_.push_back("{\"unit\": " + std::to_string(entity) + ", \"type\": "
        + json(unit_type) + ", \"clone\": " + json(*clone_type) + ", \"clip_type\": " + json(clip_type)
        + ", \"clip\": " + json(death.clip) + ", \"remove_upon_death\": "
        + (death.remove_upon_death ? "true" : "false") + ", \"persistence_ticks\": "
        + (death.playback.persistence_ticks ? std::to_string(*death.playback.persistence_ticks) : "null")
        + ", \"status\": " + json(status) + "}");
    if (!clone || removed) return std::nullopt;
    BattleScene::PlacedUnit ship;
    ship.object_id = *clone_type;
    ship.position = placed_ships_[source].position;
    ship.yaw_degrees = placed_ships_[source].yaw_degrees;
    // The clone is its own live ship, never a session unit.
    ship.live_entity = std::numeric_limits<sim::EntityId>::max() - entity;
    ship.team_colour = placed_ships_[source].team_colour;
    ship.colour_record = placed_ships_[source].colour_record;
    ship.clip = death.clip;
    ship.death_clone = true;
    placed_ships_.push_back(std::move(ship));
    return death;
}

std::uint64_t LiveSessionView::death_clone_draw(const sim::EntityId unit, const std::uint64_t death_tick) const {
    return live::death_clone_draw(start_ ? start_->setup.seed : 0U, death_tick, unit);
}

void LiveSessionView::bind_death_clone(const sim::EntityId unit, const std::size_t source, const tactical::DamageKind kind,
                                       const std::uint64_t death_tick) {
    if (source >= placed_ships_.size() || !arrival_slots_.population
        || !arrival_slots_.renderer || !arrival_slots_.filesystem || !arrival_slots_.catalog) return;
    const auto object = arrival_slots_.catalog->resolve_shared(placed_ships_[source].object_id, data::Category::game_object);
    if (!object) return;
    // The prepared clone is an alternative of an ordinary kill: it stands unless there is something to choose.
    if (kind == tactical::DamageKind::unspecified
        && animation::death_clone_types(death_clone_entries(*object.value())).size() < 2) return;
    const auto draw = death_clone_draw(unit, death_tick);
    const auto wanted = death_clone_of(*object.value(), land_infantry(*object.value(), options_.land), options_.land, kind, draw);
    if (const auto prepared = death_clones_.find(unit); prepared != death_clones_.end()) {
        if (wanted && prepared->second.type == *wanted) return;
        death_clones_.erase(prepared); // the ordinary clone is not this death's, whatever becomes of the other
    }
    if (!wanted) return;
    auto& population = *arrival_slots_.population;
    auto& renderer = *arrival_slots_.renderer;
    adopt_composed_slots(population.placed_units());
    const auto first = placed_ships_.size();
    auto clone = prepare_death_clone(*arrival_slots_.filesystem, *arrival_slots_.catalog, source, unit, kind, draw);
    if (!clone) return;
    auto wreck = placed_ships_.back();
    placed_ships_.pop_back(); // until the scene has it, or a parked one serves
    if (const auto type = arrival_slots_.catalog->resolve_shared(wreck.object_id, data::Category::game_object);
        !type || battle_model_path(*type.value(), options_.land).empty()) return; // an explosion object has nothing to pose
    const auto in_use = [&](const std::size_t ship) {
        for (const auto* clones : {&active_clones_, &retiring_clones_})
            for (const ActiveClone& active : *clones) if (death_clones_.at(active.unit).ship == ship) return true;
        return false;
    };
    std::optional<std::size_t> recipe;
    for (const auto ship : damage_clone_ships_) {
        const auto& other = placed_ships_[ship];
        if (other.object_id != wreck.object_id || other.clip != wreck.clip || other.team_colour != wreck.team_colour
            || other.colour_record != wreck.colour_record) continue;
        recipe = ship;
        if (in_use(ship)) continue;
        population.restore_live_ship(renderer, ship);
        clone->ship = ship;
        death_clones_.insert_or_assign(unit, std::move(*clone));
        return;
    }
    // A launch slot's clone of the same type and colour was composed at load: copy it instead of composing another.
    if (!recipe) for (const DeathClone& prepared : launch_clones_) {
        const auto& other = placed_ships_[prepared.ship];
        if (other.object_id != wreck.object_id || other.clip != wreck.clip || other.team_colour != wreck.team_colour
            || other.colour_record != wreck.colour_record) continue;
        recipe = prepared.ship;
        population.restore_live_ship(renderer, prepared.ship); // a parked clone has no pieces to copy
        break;
    }
    // The ordinary clone of the same unit may be on the scene under the mirrored entity: number this one by its slot.
    wreck.live_entity = std::numeric_limits<sim::EntityId>::max() / 2U - first;
    const PlayUploads play_uploads(&renderer, phase_ == Phase::running);
    bool drawn = false;
    if (recipe) {
        const auto copied = population.append_model_proxies(renderer, *recipe, std::span(&wreck, 1));
        drawn = copied.outcome == GodotRenderer::ProxyOutcome::reserved && copied.first_slot == first;
        if (drawn) population.rest_live_ship(renderer, first); // the recipe is mid-fall
    } else {
        drawn = population.append_live_ships(renderer, *arrival_slots_.filesystem, std::span(&wreck, 1))
            && population.live_ship_drawn(first);
    }
    adopt_composed_slots(population.placed_units());
    if (!drawn) return;
    damage_clone_ships_.push_back(first);
    clone->ship = first;
    death_clones_.insert_or_assign(unit, std::move(*clone));
}

void LiveSessionView::push_wreck_end(const sim::EntityId unit, const std::string& type, const double presented_tick,
                                     const BattleScene::LivePose& pose) {
    // The explosion is an object of its own at that spot: fog there hides it. The wreck belongs to nobody.
    constexpr auto nobody = std::numeric_limits<tactical::PlayerId>::max();
    if (!options_.reveal && !snapshot_index_.point_visible(nobody, pose.position, battle_frame_.fog.get())) return;
    const auto real = [](const sim::math::Fixed value) {
        return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
    };
    wreck_ends_.push_back({++wreck_end_sequence_, unit, type, presented_tick,
        {real(pose.position.x), real(pose.position.y), real(pose.position.z)},
        real(pose.yaw_degrees), real(pose.roll_degrees), real(pose.pitch_degrees)});
    if (wreck_ends_.size() > 256) wreck_ends_.erase(wreck_ends_.begin(), wreck_ends_.end() - 256);
}

void LiveSessionView::record_wreck_end(const BattleScene& population, const ActiveClone& active) {
    const DeathClone& clone = death_clones_.at(active.unit);
    if (!clone.end_effects) return;
    const animation::Player* const player = population.live_clip(clone.ship);
    const double born = static_cast<double>(active.death_tick) - 1.0;
    // A wreck without a clip to play is removed as it appears (Remove_Upon_Death).
    const auto lasted = animation::death_start(player != nullptr, clone.remove_upon_death) == animation::DeathStart::removed
        ? std::optional<std::uint64_t>(0U)
        : animation::death_end_tick(clone.playback, player ? player->playable_frames() : 0U,
            player ? static_cast<std::uint32_t>(player->frames_per_second()) : tactical::logical_frames_per_second,
            tactical::logical_frames_per_second);
    if (lasted) push_wreck_end(active.unit, clone.type, born + static_cast<double>(*lasted), active.pose);
}

void LiveSessionView::record_instant_wreck(const tactical::Event& event, const std::uint64_t tick,
                                           const BattleScene::LivePose& pose) {
    if (!arrival_slots_.filesystem || !arrival_slots_.catalog || pose.ship >= placed_ships_.size()) return;
    const auto& catalog = *arrival_slots_.catalog;
    const auto object = catalog.resolve_shared(placed_ships_[pose.ship].object_id, data::Category::game_object);
    if (!object) return;
    const std::string type = animation::death_clone_type(death_clone_entries(*object.value()),
        tactical::damage_kind_name(event.damage_kind), death_clone_draw(event.unit, tick)).value_or(object.value()->object_id);
    const auto wreck = catalog.resolve_shared(type, data::Category::game_object);
    if (!wreck || !remove_upon_death_of(*wreck.value()) || !has_end_effects(*wreck.value())) return;
    const auto named = animation::clip_type_index(tag_text(*wreck.value(), "Specific_Death_Anim_Type"));
    const auto clips = animation::model_clip_paths(battle_model_path(*wreck.value(), options_.land),
        named.value_or(animation::clip_types::die),
        [&](const std::string& path) { return static_cast<bool>(arrival_slots_.filesystem->stat(path)); },
        tag_text(*wreck.value(), "Land_Model_Anim_Override_Name"));
    if (clips.empty()) push_wreck_end(event.unit, type, static_cast<double>(tick) - 1.0, pose);
}

std::optional<animation::DeathFrame> LiveSessionView::clone_death_frame(const DeathClone& clone,
                                                                       const animation::Player* player,
                                                                       const std::uint64_t tick) {
    if (animation::death_start(player != nullptr, clone.remove_upon_death) == animation::DeathStart::removed) {
        return std::nullopt;
    }
    return animation::death_frame(clone.playback, player ? player->playable_frames() : 0U,
        player ? static_cast<std::uint32_t>(player->frames_per_second()) : tactical::logical_frames_per_second,
        tick, tactical::logical_frames_per_second);
}

std::optional<LiveSessionView::CloneFrame> LiveSessionView::clone_frame(const BattleScene& population,
                                                                        const std::size_t ship,
                                                                        const double tick) const {
    // A clone that left this frame still stood in the samples before its fade (#429).
    for (const std::vector<ActiveClone>* clones : {&active_clones_, &retiring_clones_}) {
        for (const ActiveClone& active : *clones) {
            const DeathClone& clone = death_clones_.at(active.unit);
            if (clone.ship != ship) continue;
            // frame()'s clock: whole ticks since the clone appeared, one tick before its death tick.
            const double elapsed = tick - (static_cast<double>(active.death_tick) - 1.0);
            if (elapsed < -1.0e-9 || (active.hidden_since && elapsed + 1.0e-9 >= static_cast<double>(*active.hidden_since)))
                return std::nullopt;
            const animation::Player* player = population.live_clip(ship);
            const auto death = clone_death_frame(clone, player,
                                                 static_cast<std::uint64_t>(std::floor(elapsed + 1.0e-9)));
            if (!death || !death->shown) return std::nullopt;
            CloneFrame result{active.pose, std::nullopt};
            if (player != nullptr) result.death = *death;
            return result;
        }
    }
    return std::nullopt;
}

std::vector<std::size_t> LiveSessionView::clone_ships() const {
    std::vector<std::size_t> ships;
    ships.reserve(active_clones_.size() + retiring_clones_.size());
    for (const std::vector<ActiveClone>* clones : {&active_clones_, &retiring_clones_}) {
        for (const ActiveClone& active : *clones) ships.push_back(death_clones_.at(active.unit).ship);
    }
    std::ranges::sort(ships);
    return ships;
}

std::vector<std::size_t> LiveSessionView::retiring_ships() const {
    std::vector<std::size_t> ships;
    ships.reserve(retiring_clones_.size());
    for (const ActiveClone& retiring : retiring_clones_) ships.push_back(death_clones_.at(retiring.unit).ship);
    return ships;
}

void LiveSessionView::retire_clones(BattleScene& population, GodotRenderer& renderer,
    const std::function<bool(std::size_t)>& terminal_ready) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    for (const ActiveClone& retiring : retiring_clones_) {
        const auto ship = death_clones_.at(retiring.unit).ship;
        const bool launched = std::any_of(launch_clones_.begin(), launch_clones_.end(),
            [&](const DeathClone& clone) { return clone.ship == ship; });
        if (retiring.hidden_since && launched) terminal_source_leases_.insert(retiring.unit);
        population.retire_live_ship(renderer, ship, launched || std::ranges::find(damage_clone_ships_, ship) != damage_clone_ships_.end());
    }
    retiring_clones_.clear();
    // This callback is supplied only AFTER the emitter phase has consumed all
    // reached samples. Commit requests in active-clone order on the main thread;
    // next frame excludes their geometry before its instance list is assembled.
    if (!terminal_ready) return;
    for (auto& active : active_clones_) {
        const auto ship = death_clones_.at(active.unit).ship;
        if (!active.hidden_since && population.live_clip_terminal_hidden(ship) && terminal_ready(ship)) {
            const double elapsed = presented_tick_ - (static_cast<double>(active.death_tick) - 1.0);
            active.hidden_since = static_cast<std::uint64_t>(std::max(0.0, std::floor(elapsed + 1.0e-9)));
        }
    }
}

} // namespace eawr::presentation::godot_backend
