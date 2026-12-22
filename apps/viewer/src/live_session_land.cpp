#include "live_session_view.hpp"
#include "live_session_internal.hpp"
#include "land_point_models.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/model_prefetch.hpp"
#include "eawr/units/simulation_model.hpp"
#include "eawr/presentation/live/land_deployment.hpp"
#include "eawr/presentation/live/land_transport.hpp"
#include "eawr/presentation/ui/land_garrison_click.hpp"
#include "eawr/presentation/ui/production.hpp"
#include <godot_cpp/classes/json.hpp>
#include <system_error>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/array.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>

namespace eawr::presentation::godot_backend {
namespace {
using namespace godot;
using sim::math::Fixed;
namespace tactical = sim::tactical;

double number(const Variant& value) {
    if (value.get_type() != Variant::INT && value.get_type() != Variant::FLOAT)
        throw std::runtime_error("land bindings: expected a number");
    const double result = value;
    if (!std::isfinite(result)) throw std::runtime_error("land bindings: non-finite number");
    return result;
}
std::uint32_t integer(const Variant& value) {
    const double result = number(value);
    if (result < 0 || result > std::numeric_limits<std::uint32_t>::max() || std::floor(result) != result)
        throw std::runtime_error("land bindings: expected an unsigned integer");
    return static_cast<std::uint32_t>(result);
}
Fixed fixed(const Variant& value) {
    const double result = number(value) * Fixed::scale;
    if (result < 0 || result > static_cast<double>(std::numeric_limits<std::int64_t>::max() / 2))
        throw std::runtime_error("land bindings: physical value outside range");
    return Fixed::from_raw(static_cast<std::int64_t>(std::llround(result)));
}
Dictionary dictionary(const Variant& value) {
    if (value.get_type() != Variant::DICTIONARY) throw std::runtime_error("land bindings: expected an object");
    return value;
}
Array array(const Variant& value, int size = -1) {
    if (value.get_type() != Variant::ARRAY) throw std::runtime_error("land bindings: expected an array");
    const Array result = value;
    if (size >= 0 && result.size() != size) throw std::runtime_error("land bindings: incorrect array size");
    return result;
}
std::string string(const Variant& value) {
    if (value.get_type() != Variant::STRING) throw std::runtime_error("land bindings: expected a string");
    return String(value).utf8().get_data();
}

// R2/R3 and LR3-10 are explicit unverified gates. Physical locomotion,
// footprints and formation spacing always come from the authored L2b adapter.
std::string read_bindings_text(const std::filesystem::path& path) {
    std::error_code code;
    const auto bytes = std::filesystem::file_size(path, code);
    if (code || bytes > 8 * 1024 * 1024) throw std::runtime_error("cannot read land bindings within byte limit");
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read land bindings");
    return std::string((std::istreambuf_iterator<char>(input)), {});
}

skirmish::LandContentInputs parse_bindings(const std::string& text) {
    Ref<JSON> json; json.instantiate();
    if (json->parse(String::utf8(text.c_str())) != OK) throw std::runtime_error("invalid land bindings JSON");
    const auto root = dictionary(json->get_data());
    if (string(root["format"]) != "eawr-land-inputs-v1") throw std::runtime_error("unknown land bindings format");
    skirmish::LandContentInputs result;
    const auto masks = dictionary(root["unverified_passability_bits"]);
    const auto mask_keys = masks.keys();
    for (int64_t i = 0; i < mask_keys.size(); ++i) {
        const auto key = mask_keys[i];
        result.unverified_passability_bits.push_back({string(key), integer(masks[key])});
    }
    const auto collisions = dictionary(root["collision_class_order"]);
    const auto collision_keys = collisions.keys();
    for (int64_t i = 0; i < collision_keys.size(); ++i) {
        const auto key = collision_keys[i];
        result.collision_class_order.push_back({string(key), integer(collisions[key])});
    }
    const auto contacts = array(root["contacts"], 4);
    result.contacts = {integer(contacts[0]), integer(contacts[1]), fixed(contacts[2]), fixed(contacts[3])};
    const auto capacities = array(root["capacities"]);
    for (int64_t i = 0; i < capacities.size(); ++i) {
        const auto row = array(capacities[i], 2);
        if (!result.last_known_capacity.emplace(integer(row[0]), integer(row[1])).second)
            throw std::runtime_error("duplicate land capacity player");
    }
    const auto occupations = array(root["occupations"]);
    for (int64_t i = 0; i < occupations.size(); ++i) {
        const auto row = dictionary(occupations[i]);
        tactical::LandOccupation occupation;
        occupation.object = integer(row["object"]);
        occupation.primary_passability = integer(row["primary_passability"]);
        occupation.secondary_passability = integer(row["secondary_passability"]);
        const auto primary = array(row["primary_cells"]), secondary = array(row["secondary_cells"]);
        for (int64_t cell = 0; cell < primary.size(); ++cell) occupation.primary_cells.push_back(integer(primary[cell]));
        for (int64_t cell = 0; cell < secondary.size(); ++cell) occupation.secondary_cells.push_back(integer(secondary[cell]));
        result.occupations.push_back(std::move(occupation));
    }
    return result;
}

skirmish::LandContentInputs read_bindings(const std::filesystem::path& path) {
    return parse_bindings(read_bindings_text(path));
}

// WLAN-10..12: the authored locomotor class of the speeder bike (a bike lean, fixed move rate and roll limit); the member's
// locomotor class name is the data's, compared by type id.
constexpr std::string_view bike_locomotor = "BIKE_LOCOMOTOR";

} // namespace

std::pair<bool, std::string> LiveSessionView::read_land_bindings_text(const std::filesystem::path& path) {
    try { return {true, read_bindings_text(path)}; }
    catch (const std::exception& error) { return {false, error.what()}; }
}

void LiveSessionView::stage_land_bindings(const bool read_ok, std::string text_or_error) {
    land_bindings_staged_ = true;
    staged_land_bindings_.reset();
    staged_land_bindings_error_.clear();
    if (!read_ok) { staged_land_bindings_error_ = std::move(text_or_error); return; }
    try { staged_land_bindings_ = std::make_shared<skirmish::LandContentInputs>(parse_bindings(text_or_error)); }
    catch (const std::exception& error) { staged_land_bindings_error_ = error.what(); }
}

bool LiveSessionView::prepare_land(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    std::string_view map_path, std::string& failure) {
    try {
        if (options_.fixture != "skirmish" || options_.lan || options_.borrowed_battle)
            throw std::runtime_error("land live view requires a standalone skirmish start");
        if (options_.skirmish.map && live_session_detail::lower_path(*options_.skirmish.map) != live_session_detail::lower_path(map_path))
            throw std::runtime_error("land skirmish map and viewed map differ");
        if (!options_.skirmish.slots) throw std::runtime_error("land live view requires explicit human --eawr-skirmish-slots");
        skirmish::Fixture fixture;
        fixture.map = map_path; fixture.slots = *options_.skirmish.slots;
        options_.skirmish_fixture_fleets.clear_implicit(fixture.slots);
        fixture.seed = options_.skirmish.seed.value_or(0); fixture.match = options_.skirmish.match;
        // #3207 G1-b: a non-human lobby slot runs the land AI (the land mode of the FoC host) unless the AI is off.
        const bool ai_enabled = options_.ai.value_or(true);
        if (!ai_enabled && std::any_of(fixture.slots.begin(), fixture.slots.end(), [](const auto& slot) { return !slot.human; }))
            throw std::runtime_error("land live view P1 requires human lobby slots");
        if (std::none_of(fixture.slots.begin(), fixture.slots.end(), [](const auto& slot) { return slot.human; }))
            throw std::runtime_error("land live view needs at least one human lobby slot");
        units::UnitTables empty;
        auto discovered = skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty);
        if (!discovered) throw std::runtime_error(core::format_diagnostic(discovered.error()));
        skirmish::set_land_vehicles_only(discovered.value(), options_.land_vehicles_only);
        fixture.map_sha256 = discovered.value().common.map_sha256;
        scene::VfsAssetCache cache(filesystem);
        std::unique_ptr<scene::ModelPrefetch> prefetch;
        if (options_.load_offload) {
            std::vector<units::DiskKind> kinds;
            for (const auto& root : options_.model_volumes) {
                std::error_code error;
                const auto absolute = std::filesystem::absolute(root, error);
                kinds.push_back(error ? units::DiskKind::unknown : units::volume_disk_kind(absolute.root_name().wstring()));
            }
            scene::ModelPrefetchOptions prefetch_options;
            prefetch_options.solid_state = units::slowest_disk(kinds) == units::DiskKind::solid_state;
            prefetch = std::make_unique<scene::ModelPrefetch>(filesystem, prefetch_options);
        }
        units::LoadInput load;
        load.domain = tactical::BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem;
        load.model = cache.access().model;
        if (prefetch) {
            auto* ahead = prefetch.get();
            load.model_hint = [ahead](const std::string& path) { ahead->offer(path); };
            load.model_taken = [ahead](const std::string& path) { ahead->taken(path); };
            load.model_skipped = [ahead](const std::string& path) { ahead->skipped(path); };
        }
        std::set<std::string> requested;
        for (const auto& slot : fixture.slots) {
            const auto faction = std::find_if(discovered.value().factions.begin(), discovered.value().factions.end(),
                [&](const auto& row) { return row.faction == slot.faction; });
            if (faction == discovered.value().factions.end()) continue;
            requested.insert(faction->forces.begin(), faction->forces.end());
            requested.insert(faction->vehicle_forces.begin(), faction->vehicle_forces.end());
        }
        if (requested.empty()) throw std::runtime_error("selected land factions have no authored starting companies");
        load.types.assign(requested.begin(), requested.end());
        auto tables = units::load_unit_tables(load);
        if (!tables) throw std::runtime_error(core::format_diagnostic(tables.error()));
        for (const auto& company : tables.value().land_companies)
            for (const auto& member : company.members) requested.insert({member.type, member.body_type()});
        load.types.assign(requested.begin(), requested.end());
        tables = units::load_unit_tables(load);
        if (!tables) throw std::runtime_error(core::format_diagnostic(tables.error()));
        auto inputs = skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables.value());
        if (!inputs) throw std::runtime_error(core::format_diagnostic(inputs.error()));
        skirmish::set_land_vehicles_only(inputs.value(), options_.land_vehicles_only);
        // A setup match is complete. For a direct start keep land's authored defaults except for the requested credits.
        if (!fixture.match && options_.skirmish_credits) {
            const auto credits = Fixed::from_integer(*options_.skirmish_credits);
            if (!credits) throw std::runtime_error(core::format_diagnostic(credits.error()));
            fixture.match = inputs.value().common.match_defaults;
            fixture.match->credits = credits.value();
        }
        // No bindings file (menu start): the authored adapter supplies the gates; the file is an override.
        skirmish::LandContentInputs bindings;
        if (options_.land_bindings.empty()) {
            auto authored = skirmish::authored_land_content_inputs(tables.value());
            if (!authored) throw std::runtime_error(core::format_diagnostic(authored.error()));
            bindings = std::move(authored.value());
        } else if (land_bindings_staged_) {
            if (!staged_land_bindings_) throw std::runtime_error(staged_land_bindings_error_);
            bindings = *staged_land_bindings_;
        } else bindings = read_bindings(options_.land_bindings);
        skirmish::LandDeployedSellers sellers;
        player_ = options_.player.value_or(std::find_if(fixture.slots.begin(), fixture.slots.end(),
            [](const auto& slot) { return slot.human; })->slot); // the first human (one exists, checked above)
        // Only a new local battle can take these orders. Keep the ordinary content identity
        // for load attempts. The viewer's battle-save gate still excludes land.
        const bool local_host = !view_only() && !observer_multiplayer() && !options_.borrowed_feed && !replay_
            && options_.replay_input.empty() && options_.load_path.empty() && !options_.save_tick
            && std::any_of(fixture.slots.begin(), fixture.slots.end(),
                [&](const auto& slot) { return slot.human && slot.slot == player_; });
        std::optional<units::UnitTables> console_tables;
        const auto build = [&](bool extend) {
            auto start = extend
                ? skirmish::build_land_console_start(fixture, inputs.value(), bindings, load, console_tables.emplace(), sellers)
                : skirmish::build_land_start(fixture, inputs.value(), bindings, load, sellers);
            if (start) {
                setup_ = start.value().start.setup;
                // As in space, the local skirmish grants permission at setup. A spectator has no console orders.
                setup_->debug_permitted = !options_.view_only;
            }
            return start;
        };
        auto start = build(local_host);
        // Check the actual setup before adopting the extension or its identity.
        if (console_tables && (!start || !tactical::local_land_console_permitted(*setup_, player_))) {
            if (!start) std::cerr << "land console extension unavailable: " << core::format_diagnostic(start.error()) << std::endl;
            console_tables.reset();
            start = build(false);
        }
        if (!start) throw std::runtime_error(core::format_diagnostic(start.error()));
        // #3207 G1-b: the AI players of the land start. The scripted session wraps the land TacticalSession in the
        // session start (LiveSession::Options::scripts); the closure, template and difficulty come from the mounted data.
        const auto& land_start = start.value();
        for (const auto& note : land_start.notes) std::cerr << note << std::endl;
        // #9238: the same host also runs the object scripts the map's placed objects name (Lua_Script), so it is mounted for a
        // start with only humans when any placed object carries one.
        const bool object_scripts = std::any_of(inputs.value().pad_tables.units.begin(), inputs.value().pad_tables.units.end(),
            [](const auto& unit) { return !unit.lua_script.empty(); });
        if (object_scripts || std::any_of(land_start.start.players.begin(), land_start.start.players.end(),
                [](const auto& player) { return player.lobby && !player.human; })) {
            auto ai = platform::live_land_ai(land_start, inputs.value(), tables.value(), filesystem);
            if (!ai) throw std::runtime_error("land AI scripts: " + core::format_diagnostic(ai.error()));
            for (const auto& note : ai.value().load_notes) std::cerr << core::format_diagnostic(note) << std::endl;
            ai_scripts_ = std::move(ai.value().scripts);
            ai_players_ = std::move(ai.value().players);
        }
        start_ = std::move(start.value().start);
        if (options_.load_path.empty()) setup_->queue_identities = true; // PU-17/63: HUD cancels by entry ID.
        land_content_ = std::move(start.value().content);
        land_passability_bits_ = bindings.unverified_passability_bits;
        content_.emplace(); // The complete tactical content, including LC-35/36 fog, is in land_content_.
        economy_ = land_content_->economy; victory_ = land_content_->victory;
        tables_ = std::move(tables).value();
        // build_land_start already validated the domain's positive locomotion multiplier.
        land_speed_multiplier_ = static_cast<float>(skirmish::land_speed_multiplier(*tables_).value().raw())
            / static_cast<float>(sim::math::Fixed::scale);
        // #6992: the viewer's tables hold the company types only; the owned pads, their menu structures and the pre-built
        // children are decoded in the start inputs. Merge them (the start build does the same for the bindings) so the
        // presentation, the pick shapes and the slot growth below know their models and selection flags.
        skirmish::merge_land_pad_types(*tables_, inputs.value().pad_tables);
        land_console_only_.clear();
        if (console_tables) {
            skirmish::merge_land_console_types(*tables_, *console_tables);
            for (const auto& company : console_tables->land_companies)
                land_console_only_.push_back(skirmish::type_id(company.id));
            std::sort(land_console_only_.begin(), land_console_only_.end());
            console_tables.reset();
        }
        // #7251: a company a structure's menu sells lands after tick zero, and its members must have a row here to get a drawn
        // slot then (the load above read the selected companies' members only). Read the missing member rows now, so the
        // landing frame composes a model and does not search the catalog.
        land_member_types_.clear();
        {
            std::set<std::string> missing;
            for (const auto& company : tables_->land_companies)
                for (const auto& member : company.members)
                    if (tables_->find(member.body_type()) == nullptr) missing.insert(member.body_type());
            if (!missing.empty()) {
                units::LoadInput more = load;
                more.types.assign(missing.begin(), missing.end());
                auto extra = units::load_unit_tables(more);
                if (extra) skirmish::merge_land_pad_types(*tables_, extra.value());
                else std::cerr << "land reinforcement members: " << core::format_diagnostic(extra.error()) << std::endl;
            }
            for (const auto& company : tables_->land_companies)
                for (const auto& member : company.members) land_member_types_.insert(skirmish::type_id(member.body_type()));
        }
        // OS-01/02: the land view reads the game constant and faction colours for the silhouettes only (faction_colours_ stays as it was).
        prepare_occlusion_silhouettes(catalog, ui::minimap_settings(filesystem));
        // Static points can have a live model without a unit table entry.
        land_capture_models_.clear();
        std::set<tactical::TypeId> reinforcement_types;
        land_object_names_.clear();
        for (const auto* table : {&inputs.value().static_tables, &*tables_})
            for (const auto& row : table->land_static_objects) {
                const auto type = skirmish::type_id(row.id);
                land_object_names_.emplace(type, row.id);
                const auto model = land_point_model(row);
                if (model == LandPointModel::capture) land_capture_models_.emplace(type, row.id);
                if (model == LandPointModel::reinforcement) reinforcement_types.insert(type);
            }
        land_reinforcement_stations_ = land_reinforcement_stations(start_->units, reinforcement_types);
        // A pad's construction and completed types get a slot when they first appear.
        land_structure_types_.clear();
        for (const auto& [member, seller] : land_content_->land.builder_sellers) {
            for (const auto& offer : seller.offers) {
                land_structure_types_.insert(offer.product.type);
                land_structure_types_.insert(offer.product.constructed);
            }
        }
        for (const auto& menu : economy_.menus) {
            if (economy_.pads.point(menu.station) == nullptr) continue;
            for (const auto& option : menu.options) {
                const auto* child = economy_.pads.child(option.type);
                if (child == nullptr) continue;
                land_structure_types_.insert(child->type);
                land_structure_types_.insert(child->constructed);
            }
        }
        // #10887: a structure the console places on open ground takes a draw slot when it first appears, like a pad child.
        for (const auto& row : land_content_->land.console_structures) land_structure_types_.insert(row.type);
        arrival_slots_.filesystem = &filesystem;
        arrival_slots_.catalog = &catalog;
        if (std::none_of(start_->players.begin(), start_->players.end(), [&](const auto& p) {
                return p.player.player_id == player_ && (options_.view_only || (p.lobby && p.human));
            }))
            throw std::runtime_error("land local player must identify a human lobby slot for play");
        if (local_host && tactical::local_land_console_permitted(*setup_, player_))
            prepare_console_names(filesystem, catalog);
        for (const auto& player : setup_->players) team_of_player_[player.player_id] = player.team_id;
        shield_flash_constants_ = presentation_constants::load_flash(filesystem);
        order_flash_constants_ = presentation_constants::load_order_flash(filesystem);
        const auto colours = ui::reinforcement_colours(filesystem);
        preview_colours_ = colours ? colours.value()
            : ui::ReinforcementColours{{{1.0F, 1.0F, 1.0F}, {1.0F, 1.0F, 1.0F}}};
        return true;
    } catch (const std::exception& error) { failure = error.what(); return false; }
}

void LiveSessionView::init_land_playback(LandPlayback& playback, const tactical::TypeId type) const {
    playback.member_type = type;
    for (const auto& company : tables_->land_companies) {
        bool found_member = false;
        for (std::size_t index = 0; index < company.members.size() && index < company.locomotion.size(); ++index) {
            if (skirmish::type_id(company.members[index].body_type()) != type) continue;
            playback.data = company.locomotion[index];
            playback.bike = skirmish::type_id(company.members[index].locomotor) == skirmish::type_id(bike_locomotor);
            playback.flyer = skirmish::type_id(company.members[index].locomotor) == skirmish::type_id("FLYING_LOCOMOTOR");
            playback.team = company.members.size() > 1 || company.members.front().create_team;
            playback.infantry = !playback.bike && company.members[index].kind == units::LandObjectKind::infantry;
            found_member = true;
            break;
        }
        if (found_member) break;
    }
}

std::optional<std::size_t> LiveSessionView::land_ship_of(const sim::EntityId entity) const {
    if (const auto found = ship_of_entity_.find(entity); found != ship_of_entity_.end()) return found->second;
    if (const auto found = launched_ship_of_entity_.find(entity); found != launched_ship_of_entity_.end()) return found->second;
    return std::nullopt;
}

// #7251: the start roster is bound once (bind_land_roster); a company that lands later is bound here, the first frame its
// members appear in a motion frame. The ship is the member type's own growing slot (grow_launch_slot, land branch); the squad
// entry, owner and clip playback follow the start roster's.
bool LiveSessionView::bind_landed_member(const platform::LiveLandMemberMotion& member) {
    // Bound already: a start-roster member (squad entry from bind_land_roster, even when its type has no table row) or a landed one.
    if (land_playback_.contains(member.entity) || squadron_of_.contains(member.entity)) return true;
    if (!battle_frame_.latest) return false;
    const auto instances = battle_frame_.latest->instances();
    const auto found = std::lower_bound(instances.begin(), instances.end(), member.entity,
        [](const auto& instance, auto id) { return instance.entity_id < id; });
    if (found == instances.end() || found->entity_id != member.entity) return false;
    if (!land_ship_of(member.entity) && !ship_of(member.entity, found->type_id, found->owner)) return false;
    owner_of_entity_[member.entity] = found->owner;
    if (member.squad_object != 0) {
        squadron_of_[member.entity] = member.squad_object;
        squadron_members_[member.squad_object].push_back(member.entity);
    }
    init_land_playback(land_playback_[member.entity], found->type_id);
    ++land_landed_bound_;
    return true;
}

std::optional<ui::TacticalIntent> LiveSessionView::land_garrison_click(const ui::BattleUnit& hit, const ui::RightRelease gesture,
    const ui::OrderMode mode, const ui::Modifiers modifiers, const std::span<const sim::EntityId> selected) {
    if (!land_content_) return {};
    const bool allied = land_garrison_allied(hit);
    auto intent = ui::land_garrison_click(hit, gesture, mode, modifiers, selected, land_content_->land, allied);
    if (!intent) return {};
    // Land skirmish uses a standalone feed. Recheck both the selected root and the physical
    // host against this frame, including true ownership for community-selectable structures.
    const auto* feed = dynamic_cast<const platform::StandaloneTacticalFeed*>(session_.get());
    const auto local = [&](const sim::EntityId id) {
        const auto* unit = snapshot_index_.instance(id);
        return unit && ui::land_garrison_controlled(*unit, player_, can_control(*unit), snapshot_index_.visible());
    };
    const auto enterable = [&](const sim::EntityId id) {
        const auto* unit = snapshot_index_.instance(id);
        return allied ? unit && ui::land_garrison_controlled(*unit, unit->owner, true, snapshot_index_.visible()) : local(id);
    };
    const bool unload = intent->verb == ui::TacticalVerb::land_unload;
    const auto host = unload ? intent->units.front() : intent->target;
    if (!feed || phase_ != Phase::running || outcome_ || view_only() || !battle_participant(player_) || !command_sink()
        || !enterable(hit.entity) || (hit.part != sim::invalid_entity_id && !enterable(hit.part))) {
        intent->units.clear();
        return intent;
    }
    if (!unload) std::erase_if(intent->units, [&](const auto id) { return !local(id); });
    intent->units = feed->land_garrison_units(player_, host,
        unload ? tactical::OrderKind::land_unload : tactical::OrderKind::land_garrison,
        unload ? selected : std::span<const sim::EntityId>{intent->units});
    return intent;
}

bool LiveSessionView::land_garrison_allied(const ui::BattleUnit& hit) const {
    const auto* unit = snapshot_index_.instance(hit.entity);
    // The pick list marks an ally's body own only when it is community property.
    return hit.own && unit && unit->owner != player_ && is_ally_of_local(unit->owner);
}

tactical::LandGarrisonPointer LiveSessionView::land_garrison_pointer(const ui::BattleUnit& hit,
    const std::span<const sim::EntityId> selected) const {
    constexpr auto none = tactical::LandGarrisonPointer::none;
    if (!land_content_ || selected.empty() || phase_ != Phase::running || outcome_ || view_only()
        || !battle_participant(player_)) return none;
    const auto intent = ui::land_garrison_click(hit, ui::RightRelease::click, ui::OrderMode::none, {}, selected,
        land_content_->land, land_garrison_allied(hit));
    const auto* feed = dynamic_cast<const platform::StandaloneTacticalFeed*>(session_.get());
    if (!intent || !feed) return none;
    const bool unload = intent->verb == ui::TacticalVerb::land_unload;
    const auto host = unload ? intent->units.front() : intent->target;
    const auto answer = feed->land_garrison_pointer(player_, host,
        unload ? selected : std::span<const sim::EntityId>{intent->units});
    const auto body = hit.part != sim::invalid_entity_id ? hit.part : hit.entity;
    if (answer) {
        garrison_pointer_.body = body;
        garrison_pointer_.selected.assign(selected.begin(), selected.end());
        garrison_pointer_.answer = *answer;
        return *answer;
    }
    return garrison_pointer_.body == body && std::ranges::equal(garrison_pointer_.selected, selected)
        ? garrison_pointer_.answer : none;
}

void LiveSessionView::bind_land_roster(const platform::LiveSession& session) {
    land_playback_.clear();
    land_point_records_.clear();
    land_transports_.clear();
    land_transport_slots_.clear();
    land_last_shot_.clear();
    land_playback_tick_ = 0;
    land_playback_started_ = false;
    const auto zero = session.frame().latest;
    for (const auto& instance : zero->instances()) owner_of_entity_[instance.entity_id] = instance.owner;
    for (const auto& [member, root] : session.land_roster()) {
        squadron_of_[member] = root;
        squadron_members_[root].push_back(member);
        const auto instances = zero->instances();
        const auto found = std::lower_bound(instances.begin(), instances.end(), member,
            [](const auto& instance, auto id) { return instance.entity_id < id; });
        if (found == instances.end() || found->entity_id != member) continue;
        const auto type = std::find_if(tables_->units.begin(), tables_->units.end(),
            [&](const auto& row) { return skirmish::type_id(row.id) == found->type_id; });
        if (type == tables_->units.end()) continue;
        BattleScene::PlacedUnit placed;
        placed.land_motion = true;
        init_land_playback(land_playback_[member], found->type_id);
        placed.object_id = type->id; placed.live_entity = member;
        placed.position = {live_session_detail::to_float(found->fixed_transform.rows[0][3]), live_session_detail::to_float(found->fixed_transform.rows[1][3]),
            live_session_detail::to_float(found->fixed_transform.rows[2][3])};
        placed.yaw_degrees = static_cast<float>(live::instance_yaw_degrees(found->fixed_transform));
        const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
            [&](const auto& p) { return p.player.player_id == found->owner; });
        if (owner != start_->players.end() && owner->colour) placed.team_colour = owner->colour->rgb;
        ship_of_entity_[member] = placed_ships_.size();
        placed_ships_.push_back(std::move(placed));
    }
    // #6992: the owned pads and the pre-built structures stand in the start as station units. They are drawn from the
    // session like the space path's start units (a ship bound to the entity), so each has a pick volume and a click can
    // select it or open a pad's palette. The map's own marker records are dropped from the static composition
    // (strip_session_owned_placements) so a structure is not drawn twice.
    // The binding is the space path's (battle_source_local, every start unit): the same containers, one ship per entity. It is
    // built here instead of shared because the pose comes from the tick-zero snapshot instance (as for the roster members above,
    // so the drawn pose is the simulated one), not from the start unit; the colour is the owner's, and there is no map-record
    // colour fallback. The record list (land_session_records_) names only what was bound.
    std::map<sim::EntityId, std::uint32_t> structures; // entity -> the map record it started on
    for (const auto& unit : start_->units) {
        // A placed obstacle with damageable equipment also needs a live pose.
        // Strip its static copy only after binding the actual host below.
        const auto* health = land_content_->durability.find(unit.state.type_id);
        const bool equipped = (unit.role == battle::UnitRole::map_object || unit.role == battle::UnitRole::placed)
            && health && !health->hardpoints.empty();
        if (unit.role == battle::UnitRole::station || land_capture_models_.contains(unit.state.type_id) || equipped)
            structures.emplace(unit.state.entity_id, unit.record);
    }
    land_session_records_.clear();
    for (const auto& instance : zero->instances()) {
        if (!structures.contains(instance.entity_id) || ship_of_entity_.contains(instance.entity_id)) continue;
        const auto type = std::find_if(tables_->units.begin(), tables_->units.end(),
            [&](const auto& row) { return skirmish::type_id(row.id) == instance.type_id; });
        // A station already names the team's resolved replacement. Static-only points compose by that
        // name too. A unit row still wins, including its authored pick and command rules.
        const auto point = land_capture_models_.find(instance.type_id);
        const bool crest = type == tables_->units.end() && point == land_capture_models_.end();
        BattleScene::PlacedUnit placed;
        if (crest) {
            const auto station = land_reinforcement_stations_.find(instance.entity_id);
            if (station == land_reinforcement_stations_.end() || station->second != instance.type_id) continue;
            placed.object_id = land_object_names_.at(instance.type_id);
        } else {
            placed.object_id = type != tables_->units.end() ? type->id : point->second;
        }
        placed.live_entity = instance.entity_id;
        placed.position = {live_session_detail::to_float(instance.fixed_transform.rows[0][3]), live_session_detail::to_float(instance.fixed_transform.rows[1][3]),
            live_session_detail::to_float(instance.fixed_transform.rows[2][3])};
        placed.yaw_degrees = static_cast<float>(live::instance_yaw_degrees(instance.fixed_transform));
        const auto owner = std::find_if(start_->players.begin(), start_->players.end(),
            [&](const auto& p) { return p.player.player_id == instance.owner; });
        if (owner != start_->players.end() && owner->colour) placed.team_colour = owner->colour->rgb;
        ship_of_entity_[instance.entity_id] = placed_ships_.size();
        const auto record = structures.at(instance.entity_id);
        if (crest)
            land_point_records_.emplace(placed_ships_.size(), record);
        else
            land_session_records_.push_back(record);
        placed_ships_.push_back(std::move(placed));
    }
    // Project choice (legacy #7210). Bind the admission offsets once. The frame
    // rotates them about the current hit and samples terrain for each clone.
    for (const auto& binding : land_content_->land.companies) {
        // Console-only companies have no dock card. Their bodies grow on demand.
        if (std::binary_search(land_console_only_.begin(), land_console_only_.end(), binding.type)) continue;
        const auto slots = tactical::land_company_placement_slots(binding, {}, {});
        if (!slots) continue;
        for (std::size_t i = 0; i < binding.company.members.size(); ++i) {
            if (!binding.members[i].type) continue;
            const auto& member = binding.company.members[i];
            if (!tables_->find(member.body_type())) continue;
            BattleScene::PlacedUnit preview;
            preview.object_id = member.body_type();
            preview.live_entity = std::numeric_limits<sim::EntityId>::max() / 8U + placement_clones_.size();
            preview.placement_preview = true;
            preview.launch_slot = true;
            preview.team_colour = model_colour(player_, member.body_type());
            const auto& offset = slots.value()[i].local;
            placement_clones_.push_back({binding.type, placed_ships_.size(), {offset.x, offset.y, {}}, {}});
            placed_ships_.push_back(std::move(preview));
        }
    }
}

namespace {
float motion_value(const sim::math::Fixed value) {
    return static_cast<float>(static_cast<double>(value.raw()) / sim::math::Fixed::scale);
}
// D-8: replace this path-derived estimate when the simulation publishes the desired heading.
float land_heading_error(const platform::LiveLandMemberMotion& member) {
    if (!member.has_path_target) return 0.0F;
    const double dx = static_cast<double>(member.path_target.x.raw()) - static_cast<double>(member.position.x.raw());
    const double dy = static_cast<double>(member.path_target.y.raw()) - static_cast<double>(member.position.y.raw());
    if (dx == 0.0 && dy == 0.0) return 0.0F;
    constexpr double radians_to_degrees = 57.29577951308232;
    return static_cast<float>(std::remainder(std::atan2(dy, dx) * radians_to_degrees
        - static_cast<double>(motion_value(member.facing)) * 360.0, 360.0));
}
// The clip type each LandClip choice plays (WLAN-03..05, 10, 11); the numbers are the named clip types.
std::size_t land_clip_type(const animation::LandClip kind, const std::uint32_t stop_index) {
    namespace types = animation::clip_types;
    using enum animation::LandClip;
    switch (kind) {
    case move: return types::move; case walk: return types::walk_move; case crouch: return types::crouch_move;
    case crouch_idle: return types::crouch_idle;
    case start: return types::move_start;
    case stop: return types::move_end_first + std::min<std::size_t>(stop_index, types::move_end_last - types::move_end_first);
    case turn_left: return types::turn_left; case turn_right: return types::turn_right;
    case turn_left_quarter: return types::turn_left_quarter; case turn_right_quarter: return types::turn_right_quarter;
    case turn_left_half: return types::turn_left_half; case turn_right_half: return types::turn_right_half;
    case turn_left_begin: return types::turn_left_begin; case turn_left_end: return types::turn_left_end;
    case turn_right_begin: return types::turn_right_begin; case turn_right_end: return types::turn_right_end;
    case attack: return types::attack; case attack_idle: return types::attack_idle;
    default: return types::idle;
    }
}
} // namespace

// On the first flight segment the displayed land clip already uses the floor (birth) tick.
// Its interpolated root may have moved or turned since that tick.
std::optional<BattleScene::LivePose> LiveSessionView::land_birth_pose(const sim::EntityId entity,
    const tactical::TacticalSnapshot& birth) const {
    const auto ship = composed_ship(entity);
    if (!ship) return std::nullopt;
    const auto instances = birth.instances();
    const auto found = std::lower_bound(instances.begin(), instances.end(), entity,
        [](const auto& row, const sim::EntityId id) { return row.entity_id < id; });
    if (found == instances.end() || found->entity_id != entity) return std::nullopt;
    const auto& transform = found->fixed_transform;
    const auto facing = live::instance_unit_facing(transform);
    const auto yaw = scene::fixed_from_binary32(static_cast<float>(facing[0]));
    const auto pitch = scene::fixed_from_binary32(static_cast<float>(facing[1]));
    const auto roll = scene::fixed_from_binary32(static_cast<float>(facing[2]));
    if (!yaw || !pitch || !roll) return std::nullopt;
    BattleScene::LivePose pose;
    pose.entity = entity;
    pose.ship = *ship;
    pose.position = {transform.rows[0][3], transform.rows[1][3], transform.rows[2][3]};
    pose.yaw_degrees = yaw.value();
    if (const auto* aim = infantry_aim(entity, birth.completed_tick())) {
        if (const auto drawn = scene::fixed_from_binary32(*aim->yaw)) pose.yaw_degrees = drawn.value();
    }
    pose.pitch_degrees = pitch.value();
    pose.roll_degrees = roll.value();
    if (const auto playback = land_playback_.find(entity); playback != land_playback_.end() && playback->second.initialized) {
        const auto bank = scene::fixed_from_binary32(playback->second.roll);
        if (bank) {
            const auto combined = sim::math::add(pose.roll_degrees, bank.value());
            if (combined) pose.roll_degrees = combined.value();
        }
    }
    return pose;
}

void LiveSessionView::compose_land_transports(BattleScene& population, std::vector<BattleScene::LivePose>& live,
        std::vector<BattleScene::LiveClipPose>& clips) {
    // pose_live hides every omitted slot. Reassign from the current sample
    // alone, including after skips, removal, or a loss of sight.
    for (auto& slot : land_transport_slots_) slot.row.reset();
    if (land_transports_.empty()) return;
    const auto tick = land_playback_tick_;
    const auto fog = options_.reveal || (battle_frame_.fog && battle_frame_.fog->tick == tick)
        ? battle_frame_.fog : session_->fog_at(tick);
    for (std::size_t row = 0; row < land_transports_.size(); ++row) {
        const auto& bound = land_transports_[row];
        const auto pose = live::land_transport_pose(bound, player_, tick, presented_tick_, fog.get(), options_.reveal);
        if (!pose) continue;
        const auto& data = *bound.transport;
        // One slot per simultaneous visible copy of a type. Keep a failed
        // binding too, so unsupported content is never retried every frame.
        std::optional<std::size_t> recipe;
        auto slot = land_transport_slots_.begin();
        for (; slot != land_transport_slots_.end(); ++slot) {
            if (slot->data->type != data.type) continue;
            if (!slot->row) break;
            recipe = slot->ship;
        }
        if (slot == land_transport_slots_.end()) {
            if (!arrival_slots_.remaining) continue;
            --arrival_slots_.remaining;
            land_transport_slots_.push_back({&data, grow_land_transport(data, recipe), {}, {}});
            slot = std::prev(land_transport_slots_.end());
        }
        if (!slot->ship) continue;
        const bool alternate = pose->takeoff && data.landing_clip_frames != 0;
        const auto* player = population.live_clip(*slot->ship, alternate);
        if (!player || player->playable_frames() != (pose->takeoff ? data.takeoff_clip_frames : data.landing_clip_frames)
            || player->frames_per_second() != motion_value(pose->takeoff ? data.takeoff_clip_fps : data.landing_clip_fps))
            continue;
        slot->row = row;
        slot->request = clips.size();
        BattleScene::LivePose placed;
        placed.ship = *slot->ship;
        placed.position = pose->position;
        placed.yaw_degrees = pose->yaw;
        live.push_back(std::move(placed));
        clips.push_back({*slot->ship, pose->sample, 0.0F, alternate});
    }
}

void LiveSessionView::advance_land_playback(BattleScene& population, const platform::LiveLandMotion& motion) {
    // Sample the combat choice on the clip clock, including intermediate catch-up ticks.
    // Event ticks count started steps, motion and snapshot ticks count completed ones.
    const auto snapshot = snapshot_at(motion.tick);
    std::map<sim::EntityId, const tactical::CombatEvent*> fired;
    if (snapshot) for (const auto& event : snapshot->combat_events()) {
        if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
        auto& latest = land_last_shot_[event.shooter];
        latest = std::max(latest, event.tick);
        if (event.weapon == tactical::object_weapon && motion.tick && event.tick == motion.tick - 1)
            fired.try_emplace(event.shooter, &event);
    }
    const auto seen = snapshot && !options_.reveal ? snapshot->visible_entities(player_) : std::vector<sim::EntityId>{};
    const auto shown = [&](const sim::EntityId id) -> const tactical::TacticalInstance* {
        if (!snapshot || !id || (!options_.reveal && !std::binary_search(seen.begin(), seen.end(), id))) return nullptr;
        const auto slot = std::lower_bound(visible_.begin(), visible_.end(), id,
            [](const auto& unit, auto key) { return unit.entity < key; });
        if (slot == visible_.end() || slot->entity != id || snapshot_index_.is_script_hidden(id)
            || !population.live_ship_drawn(slot->ship)) return nullptr;
        const auto rows = snapshot->instances();
        const auto row = std::lower_bound(rows.begin(), rows.end(), id,
            [](const auto& unit, auto key) { return unit.entity_id < key; });
        if (row == rows.end() || row->entity_id != id || row->script_hidden || row->arrival_hidden()
            || (row->durability && row->durability->hull.raw() <= 0)) return nullptr;
        return &*row;
    };
    constexpr auto subdivisions = animation::land_clip_subdivisions;
    animation::Pose pose_scratch;
    const auto authored = [](const auto& optional) { return optional ? motion_value(*optional) : 0.0F; };
    const auto constant = [&](const std::string_view name) {
        const auto found = std::find_if(tables_->land_animation_constants.begin(), tables_->land_animation_constants.end(),
            [&](const auto& row) { return row.tag == name; });
        return found == tables_->land_animation_constants.end() ? 0.0F : authored(found->value);
    };
    // N9: the constants do not change while the view lives; read them once per call, not once per member.
    const float walk_cutoff = constant("WalkAnimationCutoff"), move_blend = constant("MoveBlendTime"),
        crouch_blend = constant("CrouchMoveBlendTime"), team_move_blend = constant("TeamMoveBlendTime"),
        team_crouch_blend = constant("TeamCrouchMoveBlendTime"), infantry_turn_blend = constant("InfantryTurnBlendTime"),
        idle_walk_blend = constant("IdleWalkBlendTime"), crouch_idle_walk_blend = constant("CrouchIdleWalkBlendTime");
    for (const auto& member : motion.members) {
        if (!bind_landed_member(member)) continue; // #7251: a company that landed after tick zero joins here
        const auto entry = land_playback_.find(member.entity);
        const auto ship_index = land_ship_of(member.entity);
        if (entry == land_playback_.end() || !ship_index) continue;
        auto& playback = entry->second;
        // LR6-21/SND-46: the original starts the moving cue at each new flight leg.
        // Sample before clip selection (a rigid flyer may have no clips), including catch-up ticks.
        if (playback.flyer && snapshot) {
            auto& flight = playback.flight;
            const auto rows = snapshot->instances();
            const auto body = std::lower_bound(rows.begin(), rows.end(), member.entity,
                [](const auto& unit, auto id) { return unit.entity_id < id; });
            if (body != rows.end() && body->entity_id == member.entity) {
                const bool path = body->has_movement_path;
                // A return crosses perpendicular to the incoming course. Small corrections
                // and a moment of steady yaw within the turn do not start another leg.
                const bool continuous = flight.sampled && motion.tick == flight.tick + 1;
                const bool straight = member.facing == flight.facing;
                if (!continuous || path || straight || member.position == flight.position) {
                    flight.course = motion_value(member.facing);
                    flight.returning = false;
                }
                const bool reversal = !flight.returning
                    && std::abs(std::remainder(motion_value(member.facing) - flight.course, 1.0F)) >= 0.25F;
                if (reversal) flight.returning = true;
                const auto group = squadron_members_.find(member.squad_object);
                const bool leader = group == squadron_members_.end() || group->second.empty()
                    || group->second.front() == member.entity;
                if (leader && continuous && ((path && !flight.path) || reversal)) {
                    // Retain distinct starts across the motion catch-up window.
                    std::erase_if(flight.starts, [&](auto tick) { return motion.tick - tick > land_motion_buffer_.size(); });
                    flight.starts.push_back(motion.tick);
                }
                flight.tick = motion.tick;
                flight.sampled = true;
                flight.path = path;
                flight.position = member.position;
                flight.facing = member.facing;
            }
        }
        namespace types = animation::clip_types;
        const bool deploying = member.state >= tactical::LandWalkState::deploying;
        // AnimationSFXMaps.txt: where this tick's clip playback starts, read before the pose is reset or advanced.
        const bool clip_continues = playback.initialized;
        const auto clip_before = static_cast<std::int64_t>(playback.position);
        const auto clip_type_before = playback.type;
        const auto record_clip_sounds = [&](const std::size_t type, const bool continues, const bool loops) {
            const auto* stem = population.land_clip_stem(*ship_index, type);
            if (!stem) return;
            const auto span = audio::animation_clip_span(continues, clip_before,
                static_cast<std::int64_t>(playback.position), loops);
            if (!span) return;
            playback.clip_spans.push_back({motion.tick, stem, *span});
            std::erase_if(playback.clip_spans, [&](const auto& item) { return motion.tick - item.tick > land_motion_buffer_.size(); });
        };
        if (deploying || playback.deployment_clip()) {
            // Never advance or blend a deployment as a stride. Release and a
            // missing clip both start ordinary playback from a clean stance.
            playback.initialized = playback.turning = false;
            playback.blend.reset();
            playback.active = animation::LandClip::idle;
            playback.phase = animation::LandTurnPhase::main;
            playback.type = types::idle;
            playback.position = 0;
            playback.roll = 0;
            if (deploying) {
                // A deployed shot must neither replace the hull nor replay on pack-up.
                land_last_shot_.erase(member.entity);
                const auto pose = live::land_deployment_pose(land_content_->land, playback.member_type, member,
                    [&](const std::size_t type) {
                        const auto* player = population.land_clip(*ship_index, type);
                        return player ? player->playable_frames() : 0U;
                    });
                if (pose) {
                    playback.type = pose->type;
                    playback.position = pose->position;
                    playback.rate = motion_value(pose->rate);
                    playback.loop = false;
                    playback.tick = motion.tick;
                    playback.facing = motion_value(member.facing);
                    playback.initialized = true;
                    // A new deploy or pack-up clip counts from its start; a held pose passes no row. A unit first
                    // sampled already deployed (rebuilt or loaded view) has passed its rows before this view.
                    if (clip_continues) record_clip_sounds(pose->type, clip_type_before == pose->type, false);
                    continue;
                }
            }
        }
        const auto advance = [&](std::uint64_t position, const std::size_t type, const float rate, const bool loop) {
            const auto* player = population.land_clip(*ship_index, type);
            return player ? animation::land_clip_position(position, player->playable_frames(),
                player->frames_per_second(), rate, loop, 1.0) : std::uint64_t{};
        };
        if (playback.initialized) {
            playback.position = advance(playback.position, playback.type, playback.rate, playback.loop);
            if (playback.blend.active() && playback.blend.stance().empty()) playback.outgoing_position = advance(playback.outgoing_position,
                playback.outgoing_type, playback.outgoing_rate, playback.outgoing_loop);
        }
        const auto idle_position = population.land_idle_position(*ship_index, motion.tick);
        const auto idle_units = [&]() -> std::uint64_t {
            if (!idle_position || idle_position->subdivisions == 0) return 0;
            return (idle_position->position / idle_position->subdivisions) * subdivisions
                + (idle_position->position % idle_position->subdivisions) * subdivisions / idle_position->subdivisions;
        };
        if (playback.type == 0 && idle_position) playback.position = idle_units();
        if (playback.blend.active() && playback.outgoing_type == 0 && idle_position)
            playback.outgoing_position = idle_units();
        const auto* previous = population.land_clip(*ship_index, playback.type);
        const bool finished = previous && playback.position >= static_cast<std::uint64_t>(previous->playable_frames()) * subdivisions;
        animation::LandClipInputs input;
        switch (member.state) {
        case tactical::LandWalkState::starting: input.motion = animation::LandMotion::starting; break;
        case tactical::LandWalkState::moving: input.motion = animation::LandMotion::moving; break;
        case tactical::LandWalkState::turning: input.motion = animation::LandMotion::turning; break;
        case tactical::LandWalkState::stopping: input.motion = animation::LandMotion::stopping; break;
        default: input.motion = animation::LandMotion::stopped; break;
        }
        input.active = playback.active;
        input.turn_finished = finished;
        const float linear_speed = animation::land_clip_speed(motion_value(member.speed), motion_value(member.team_speed), member.has_team_speed);
        input.set_linear_speeds(linear_speed, motion_value(member.maximum_speed), land_speed_multiplier_, tactical::logical_frames_per_second);
        playback.phase = input.turn_phase = playback.data.has_pre_turn_animation
            ? animation::land_turn_phase(playback.phase, playback.turning, member.turning, finished, input.motion, input.speed)
            : animation::LandTurnPhase::main;
        if (member.turning || playback.phase == animation::LandTurnPhase::end) input.motion = animation::LandMotion::turning;
        if (!playback.bike && input.speed > 0.0F && input.motion == animation::LandMotion::turning)
            input.motion = animation::LandMotion::moving;
        input.heading_degrees = member.has_motion_input ? motion_value(member.heading_error) * 360.0F
            : land_heading_error(member);
        const float facing_delta = playback.initialized
            ? std::remainder(motion_value(member.facing) - playback.facing, 1.0F) : 0.0F;
        const float turn_rate_limit = motion_value(member.turn_rate_limit);
        input.turn_fraction = member.has_turn_fraction ? motion_value(member.turn_fraction)
            : animation::land_turn_fraction(facing_delta, turn_rate_limit, 30.0F);
        if (playback.bike && !member.has_motion_input && !member.has_path_target)
            input.heading_degrees = facing_delta * 360.0F;
        input.move_speed = authored(playback.data.movement_animation_speed); input.walk_speed = authored(playback.data.walk_animation_speed);
        input.crouch_speed = authored(playback.data.crouch_animation_speed); input.rotation_speed = authored(playback.data.rotation_animation_speed);
        input.stopped_turn_rate = authored(playback.data.stopped_rate_of_turn); input.cutoff = walk_cutoff;
        input.move_blend = move_blend; input.crouch_blend = crouch_blend;
        input.squad_move_blend = team_move_blend; input.squad_crouch_blend = team_crouch_blend;
        input.infantry_turn_blend = infantry_turn_blend;
        input.turn_duration = turn_rate_limit > 0.0F
            ? std::abs(input.heading_degrees) / (360.0F * turn_rate_limit) : 0.0F;
        input.idle_walk_blend = idle_walk_blend; input.crouch_idle_walk_blend = crouch_idle_walk_blend;
        input.bike = playback.bike; input.team = playback.team; input.walk_transition = playback.data.walk_transition;
        input.pre_turn = playback.data.has_pre_turn_animation; input.spread_out = member.spread_out;
        input.stop_point = member.stop_point; input.stop_variant = member.stop_variant;
        // Hold the opening pose while lining up, including the hand-off from a
        // planted stop into a new leg. A real stationary pivot keeps its own clips.
        input.aligning_start = member.state == tactical::LandWalkState::stopped && member.has_path_target
            && !member.turning && member.has_motion_input && member.heading_error.raw() != 0 && playback.data.stride_frames[1];
        input.blending = playback.blend.active();
        input.has_walk = population.land_clip(*ship_index, animation::clip_types::walk_move) != nullptr;
        input.has_crouch = population.land_clip(*ship_index, animation::clip_types::crouch_move) != nullptr;
        input.has_crouch_idle = population.land_clip(*ship_index, types::crouch_idle) != nullptr;
        constexpr std::array<std::size_t, 10> turn_types{types::turn_left, types::turn_right, types::turn_left_begin,
            types::turn_left_end, types::turn_right_begin, types::turn_right_end, types::turn_left_half, types::turn_left_quarter,
            types::turn_right_half, types::turn_right_quarter};
        input.has_turn = (member.has_path_target || input.turn_phase == animation::LandTurnPhase::end)
            && std::any_of(turn_types.begin(), turn_types.end(),
                [&](const auto type) { return population.land_clip(*ship_index, type) != nullptr; });
        if (input.pre_turn && input.turn_phase == animation::LandTurnPhase::begin
            && !population.land_clip(*ship_index, input.heading_degrees < 0 ? types::turn_left_begin : types::turn_right_begin)) {
            playback.phase = input.turn_phase = animation::LandTurnPhase::main;
        }
        const auto turn_end = animation::land_turn_end(playback.active);
        if (input.pre_turn && input.turn_phase == animation::LandTurnPhase::end
            && (turn_end == animation::LandClip::idle || !population.land_clip(*ship_index, land_clip_type(turn_end, 0)))) {
            playback.phase = input.turn_phase = animation::LandTurnPhase::main;
            input.motion = animation::LandMotion::stopped;
        }
        for (std::size_t type = types::move_end_first; type <= types::move_end_last && population.land_clip(*ship_index, type); ++type) ++input.stop_clip_count;
        if (previous && previous->playable_frames()) input.cycle_phase = static_cast<float>(playback.position)
            / static_cast<float>(static_cast<std::uint64_t>(previous->playable_frames()) * subdivisions);
        // UA-04 on land: the member's latest shot drives its ATTACK / ATTACKIDLE choice (presentation only; the model's
        // clips decide: none bound, no change).
        const auto shot = land_last_shot_.find(member.entity);
        const bool fresh_shot = shot != land_last_shot_.end() && shot->second != playback.shot_seen;
        input.ticks_since_shot = shot == land_last_shot_.end() ? animation::land_no_shot
            : fresh_shot || shot->second >= motion.tick ? 0U
            : static_cast<std::uint32_t>(std::min<std::uint64_t>(motion.tick - shot->second, animation::land_no_shot - 1));
        // Choose from this tick's visible combat state. Even without a clip a
        // rigid member can turn. The posed marker below refines the same step.
        auto& aim = playback.aim;
        const auto prior_yaw = aim.yaw;
        const bool moving = member.speed.raw() > 0 || input.motion == animation::LandMotion::moving
            || input.motion == animation::LandMotion::starting || input.motion == animation::LandMotion::turning;
        const float turn_step = !moving && playback.data.stopped_rate_of_turn
            ? input.stopped_turn_rate : turn_rate_limit * 360.0F / tactical::logical_frames_per_second;
        animation::LandAimDirection bearing{};
        std::optional<bool> tracking;
        const auto turn_body = [&](const animation::LandAimDirection marker) {
            return animation::land_aim_yaw(prior_yaw, motion_value(member.facing) * 360.0F,
                turn_step, moving, bearing, marker);
        };
        const auto track_target = [&] {
            aim.target = sim::invalid_entity_id;
            aim.fired = false;
            playback.tick = motion.tick;
            const auto* source = shown(member.entity);
            if (!source) return;
            const auto type = presentation_types_.find(source->type_id);
            if (type == presentation_types_.end() || !type->second->weapon || type->second->object_turret
                || !type->second->hardpoints.empty() || source->object_turret || !source->hardpoint_turrets.empty()
                || !source->manual_weapons.empty()) { aim = {}; return; }

            const auto fire = fired.find(member.entity);
            const auto* event = fire == fired.end() ? nullptr : fire->second;
            const bool path_turn = member.turning || input.motion == animation::LandMotion::turning;
            const auto target = event ? event->target : source->presentation_attack_target;
            const auto* enemy = !path_turn && (!moving || event || input.ticks_since_shot <= animation::land_attack_hold_ticks)
                ? shown(target) : nullptr;
            tracking = enemy != nullptr;
            if (enemy) {
                aim.target = target;
                aim.fired = event != nullptr;
                const auto& transform = enemy->fixed_transform.rows;
                const auto delta = [](const Fixed a, const Fixed b) {
                    return static_cast<double>(a.raw()) - static_cast<double>(b.raw());
                };
                bearing = {delta(transform[0][3], member.position.x), delta(transform[1][3], member.position.y)};
                // W-10/11: the actual ordinary bolt can lead or scatter away from the held target.
                if (event && !event->facing_only && event->launch == sim::math::Vec3{})
                    bearing = {delta(event->aim.x, event->origin.x), delta(event->aim.y, event->origin.y)};

                // Match Q5's resolved muzzle ordinal, including holes without a usable owner bone.
                if (event || !aim.bone) {
                    aim.bone.reset();
                    auto ordinal = event ? event->presentation_muzzle.value_or(0) : 0U;
                    for (const auto& muzzle : type->second->muzzle_bones) {
                        if (!muzzle.position) continue;
                        if (ordinal != 0) { --ordinal; continue; }
                        if (!muzzle.from_attached_model) aim.bone = muzzle.owner_bone_index;
                        break;
                    }
                }
            }
            aim.yaw = turn_body({});
        };
        if (playback.infantry) track_target();

        input.has_attack = population.land_clip(*ship_index, types::attack) != nullptr;
        input.has_attack_idle = population.land_clip(*ship_index, types::attack_idle) != nullptr;
        input.attack_finished = playback.active == animation::LandClip::attack && finished;
        input.attack_blend = 0.4F; // retail's global attack blend (its initial engine value, read from the debug build)
        // Retail draws the stance blend from the synchronized generator in [0.2, 0.75] s; a fixed spread by entity here.
        input.attack_idle_blend = 0.2F + 0.55F * static_cast<float>((member.entity * 2654435761ULL) % 1000) / 1000.0F;
        auto choice = animation::select_land_clip(input, tracking);
        auto selected = land_clip_type(choice.kind, choice.stop_index);
        if (!population.land_clip(*ship_index, selected)) {
            const auto stance = population.land_stance(*ship_index);
            if (!stance) {
                // Keep advancing the member's own last clip, if any. An interrupted
                // blend must not pin its outgoing pose or replay a stale shot.
                playback.blend.reset();
                playback.tick = motion.tick;
                if (shot != land_last_shot_.end()) playback.shot_seen = shot->second;
                continue;
            }
            selected = *stance;
            choice = {};
            if (selected == types::attack_idle) choice.kind = animation::LandClip::attack_idle;
        }
        const auto* player = population.land_clip(*ship_index, selected);
        if (!playback.initialized || playback.type != selected) {
            // Both previous clocks have advanced to this tick. Preserve their
            // mixture before replacing either endpoint, including a short
            // return step that ends while the soldier is still standing up.
            const auto* outgoing = playback.blend.active() ? population.land_clip(*ship_index, playback.outgoing_type) : nullptr;
            if (selected == types::idle && choice.blend_seconds == 0 && playback.blend.weight(motion.tick) > 0
                && (!playback.blend.stance().empty() || playback.active == animation::LandClip::crouch))
                choice.blend_seconds = input.idle_walk_blend;
            playback.blend.begin(motion.tick, animation::seconds_to_ticks(choice.blend_seconds, 30).value_or(0),
                playback.initialized ? previous : nullptr, playback.position, outgoing, playback.outgoing_position, pose_scratch);
            playback.outgoing_type = playback.type; playback.outgoing_position = playback.position;
            playback.outgoing_rate = playback.rate; playback.outgoing_loop = playback.loop;
            const auto end = static_cast<std::uint64_t>(player->playable_frames()) * subdivisions;
            if (choice.start_frame == animation::LandStartFrame::zero) playback.position = 0;
            else if (choice.start_frame == animation::LandStartFrame::random)
                playback.position = end ? (member.entity * 2654435761ULL) % end : 0;
            else if (choice.start_frame == animation::LandStartFrame::normalized && previous && previous->playable_frames())
                playback.position = playback.position * player->playable_frames() / previous->playable_frames();
            if (end) playback.position %= end;
        } else if (finished && input.pre_turn && input.motion == animation::LandMotion::turning
            && input.turn_phase == animation::LandTurnPhase::main && animation::land_turn_end(choice.kind) != animation::LandClip::idle) {
            // A long turn can need another full step of the same kind.
            playback.position = 0;
        } else if (choice.kind == animation::LandClip::attack && fresh_shot) {
            // A further shot restarts the ATTACK clip from its first frame.
            playback.position = 0; playback.blend.reset();
        }
        if (shot != land_last_shot_.end()) playback.shot_seen = shot->second;
        if (selected == 0 && idle_position) playback.position = idle_units();
        if (choice.kind == animation::LandClip::start && selected == 16) {
            const auto end = static_cast<std::uint64_t>(player->playable_frames()) * subdivisions;
            const double position = static_cast<double>(std::max(0.0F, motion_value(member.transition_frame)))
                * player->frames_per_second() * choice.rate * subdivisions / 30.0;
            if (std::isfinite(position) && position >= 0.0)
                playback.position = position >= static_cast<double>(end) ? end : static_cast<std::uint64_t>(position);
        }
        if (choice.kind == animation::LandClip::stop && member.stop_variant
            && selected == types::move_end_first + member.stop_variant - 1U) {
            const auto end = static_cast<std::uint64_t>(player->playable_frames()) * subdivisions;
            const auto cursor = static_cast<double>(motion_value(member.stop_frame)) * subdivisions;
            playback.position = cursor >= static_cast<double>(end) ? end : static_cast<std::uint64_t>(cursor);
            if (player->frames_per_second() > 0)
                choice.rate = motion_value(member.stop_step) * tactical::logical_frames_per_second / player->frames_per_second();
        }
        playback.active = selected == 0 ? animation::LandClip::idle : choice.kind;
        // A switch starts the new clip at its start frame: a row at time zero fires, and a clip entered at a
        // random or carried frame has played none of its rows yet.
        if (const bool continues = clip_continues && clip_type_before == selected; continues || playback.position == 0)
            record_clip_sounds(selected, continues, choice.loop);
        playback.type = selected; playback.rate = choice.rate; playback.loop = choice.loop; playback.tick = motion.tick;
        playback.facing = motion_value(member.facing); playback.turning = member.turning; playback.initialized = true;
        if (playback.blend.active() && playback.blend.weight(motion.tick) <= 0) playback.blend.reset();
        // Match prepare_live_clip's committed blend. The firing tick, including
        // a moving shot, never adds a fractional advance. Preserve all bone locals.
        if (aim.target && aim.bone && (aim.fired || selected == types::attack || selected == types::attack_idle)) {
            const auto* outgoing = playback.blend.active() ? population.land_clip(*ship_index, playback.outgoing_type) : nullptr;
            const bool blended = playback.blend.sample(*player, playback.position, outgoing, playback.outgoing_position,
                playback.blend.weight(motion.tick), pose_scratch);
            if ((blended || player->sample_position(playback.position, subdivisions, pose_scratch))
                && *aim.bone < pose_scratch.bones.size()) {
                const auto& axis = pose_scratch.bones[*aim.bone].model_asset;
                aim.yaw = turn_body({axis[0], axis[1]});
            }
        }
        if (playback.bike) playback.roll = animation::land_bike_roll(playback.roll, authored(playback.data.max_rate_of_roll),
            authored(playback.data.bank_turn_angle), playback.active);
        else if (playback.flyer) playback.roll = animation::land_flyer_roll(playback.roll,
            authored(playback.data.max_rate_of_roll), authored(playback.data.bank_turn_angle), facing_delta * 360.0F);
    }
}

} // namespace eawr::presentation::godot_backend
