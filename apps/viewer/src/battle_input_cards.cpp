#include "battle_input.hpp"
#include "land_hardpoint_ui.hpp"
#include "settings_store.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/core/text.hpp"

#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/land_card_team.hpp"
#include "eawr/presentation/ui/land_spread.hpp"
#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world2d.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <limits>
#include <map>
#include <sstream>
#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;

std::optional<sim::tactical::TypeId> BattleInput::own_squadron_leader_type(const sim::EntityId squadron) const {
    const auto icons = world_ui_->icon_units();
    const auto icon = std::find_if(icons.begin(), icons.end(), [&](const ui::BattleUnit& unit) { return unit.entity == squadron; });
    if (icon == icons.end() || !icon->own || (live_ && !live_->can_control(squadron))) return std::nullopt;
    if (live_ != nullptr) {
        const auto latest = live_->battle_frame().latest;
        const auto members = live_->squadron_members().find(squadron);
        if (latest && members != live_->squadron_members().end()) {
            for (const sim::EntityId member : members->second) {
                if (const auto* craft = live_->snapshot_index().instance(member)) return craft->type_id;
            }
        }
    }
    return icon->type;
}

void BattleInput::refresh_cards(const LiveSessionView& live) {

    const auto& latest = live.battle_frame().latest;
    const units::UnitTables* tables = live.tables();
    if (!selection_.empty()) inspect_.reset(); // #4919: a selection replaces the inspect target
    if (cards_pending_revision_ == live.pending_revision() && cards_snapshot_ == latest && cards_selection_ == selection_.units() && cards_slots_ == card_slots_
        && card_tables_ == tables && cards_inspect_ == inspect_) {
        refresh_abilities(live);
        return;
    }
    cards_snapshot_ = latest;
    cards_pending_revision_ = live.pending_revision();
    cards_selection_ = selection_.units();
    cards_inspect_ = inspect_;
    cards_slots_ = card_slots_;
    card_units_.clear();
    card_layout_ = {};
    production_station_.reset();
    // #534: the ability bar mirrors the cards; an empty layout (deselect, the selection's last unit
    // dying or leaving a group) must clear it too, or its last button lingers over an empty panel.
    if (!latest || tables == nullptr) {
        inspect_.reset(); // #4919: nothing to revalidate the inspect target against
        cards_inspect_.reset();
    }
    if (card_slots_ == 0 || (selection_.empty() && !inspect_) || !latest || tables == nullptr) {
        build_buttons_.clear();
        build_diagnostics_.clear();
        pad_palette_.close();
        ability_bar_ = {};
        return;
    }
    if (card_tables_ != tables) {
        card_tables_ = tables;
        card_types_.clear();
        station_affiliations_.rebuild(*tables, hero_catalog_, live.economy().menus);
        for (const units::UnitType& type : tables->units) card_types_.emplace(battle::type_id(type.id), &type);
    }
    const auto& instances = live.snapshot_index();
    if (const auto entity = pad_palette_.entity(); entity && !selection_.contains(*entity)
        && !selection_.contains(live.company_of(*entity))) pad_palette_.close();
    if (const auto entity = pad_palette_.entity()) {
        const auto* pad = live.pad_view(*entity);
        const auto* instance = instances.instance(*entity);
        const auto faction = live.local_faction_id();
        const auto* menu = instance && faction ? live.economy().menu(instance->type_id, *faction) : nullptr;
        const bool builder = instance && live.mobile_builder(instance->type_id) && live.pad_action_allowed(*entity);
        if (instance && menu && (builder || (pad && live.economy().pads.point(instance->type_id)))) {
            const auto* economy = live.local_economy();
            std::array<std::uint32_t, ui::pad_slot_count> rows{};
            for (std::size_t index = 0; index < std::min(rows.size(), menu->options.size()); ++index) {
                if (const auto type = card_types_.find(menu->options[index].type); type != card_types_.end()) rows[index] = type->second->gui_row;
            }
            ui::update_pad_buttons(build_buttons_, *menu, economy ? economy->credits : sim::math::Fixed{},
                latest->completed_tick(), pad ? pad->state.cooldown_until : 0, card_slots_, rows,
                pad ? pad->state.cooldown_start : 0);
            ability_bar_ = {};
            return;
        }
        pad_palette_.close();
    }
    // WPR-33: a selected allied station offers production to the local buyer.
    if (const auto faction = live.local_faction_id(); faction && !live.economy().empty()) {
        for (const sim::EntityId entity : selection_.units()) {
            const auto* instance = instances.instance(entity);
            if (instance == nullptr) continue;
            if (live.builder_member(entity)) continue; // WLAB-17: its cards open like a pad's
            const auto* point = live.economy().pads.point(instance->type_id);
            if (point != nullptr && point->build_pad) continue; // WBP-08: explicit opening action above
            if (!live.is_ally_of_local(instance->owner)) continue;
            // PU-10/11: in skirmish the local player chooses the displayed list. The queue
            // still checks the owner's list when an ally submits a purchase.
            const auto* seller = live.producer_menu(*instance);
            const auto* menu = station_affiliations_.menu(live.economy(), instance->type_id, *faction, seller);
            if (menu == nullptr || menu->options.empty()) continue;
            const sim::tactical::EconomyView* economy = live.local_economy();
            std::array<std::size_t, sim::tactical::build_queue_count> sizes{};
            if (economy != nullptr) {
                for (std::size_t queue = 0; queue < sizes.size(); ++queue) sizes[queue] = economy->queues[queue].size();
            }
            production_station_ = entity;
            // One state query per entry (the button layout needs it anyway); the report keeps the answer by entry.
            build_diagnostics_.assign(menu->options.size(), {});
            ui::update_build_buttons(build_buttons_, *menu, economy != nullptr ? economy->credits : sim::math::Fixed{},
                sizes, live.economy().max_queue, card_slots_,
                [&](const auto& option) {
                    const auto* offer = seller == menu ? &option : seller ? seller->find(option.type) : nullptr;
                    const auto state = station_affiliations_.state(option.type, *faction, offer,
                        live.build_menu_state(option, entity));
                    const auto limit = [](const std::optional<std::uint32_t>& value) {
                        return value ? static_cast<std::int64_t>(*value) : std::int64_t{-1};
                    };
                    build_diagnostics_[static_cast<std::size_t>(&option - menu->options.data())] = {
                        option.available, state.visible, state.enabled, static_cast<std::uint8_t>(option.kind),
                        static_cast<std::uint8_t>(option.queue),
                        {limit(option.requirements.lifetime_player), limit(option.requirements.current_player),
                         limit(option.requirements.lifetime_allies), limit(option.requirements.current_allies)},
                        option.requirements.prerequisites.size()};
                    return state;
                }, live.economy().pay_as_you_go);
            ability_bar_ = {};
            return;
        }
    }

    build_buttons_.clear();
    build_diagnostics_.clear();
    const auto type_of = [&](const sim::tactical::TacticalInstance& instance) -> const units::UnitType* {
        const auto found = card_types_.find(instance.type_id);
        return found == card_types_.end() ? nullptr : found->second;
    };
    const auto ability_of = [](const units::UnitType* type) {
        return type == nullptr || type->abilities.empty() ? ui::ability_none : ui::ability_index(type->abilities.front().type);
    };
    // #454: the type's second unit ability, which gets a second button.
    const auto second_ability_of = [](const units::UnitType* type) {
        return type == nullptr || type->abilities.size() < 2 ? ui::ability_none : ui::ability_index(type->abilities[1].type);
    };
    // The display health, hull over maximum (WSU-52, L-9), shared with the world bars.
    const sim::tactical::DurabilityTable* durability_table = live.world_durability();
    const auto health_of = [durability_table](const sim::tactical::TacticalInstance& instance) {
        if (!instance.durability || instance.durability->max_hull.raw() <= 0) return 1.0;
        return static_cast<double>(ui::display_health(*instance.durability,
            durability_table != nullptr ? durability_table->find(instance.type_id) : nullptr));
    };
    const auto energy_of = [](const sim::tactical::TacticalInstance& instance) -> std::optional<double> {
        if (!instance.durability) return std::nullopt;
        const auto& durability = *instance.durability;
        if (!durability.energy || !durability.max_energy || durability.max_energy->raw() <= 0) return std::nullopt;
        return std::clamp(static_cast<double>(durability.energy->raw())
            / static_cast<double>(durability.max_energy->raw()), 0.0, 1.0);
    };
    // #4919: an inspected allied structure shows one health card; no ability, build or production
    // controls, and the cards never select it (card_click refuses while inspecting).
    if (inspect_) {
        build_buttons_.clear();
        build_diagnostics_.clear();
        pad_palette_.close();
        std::vector<ui::SelectedUnit> inspected;
        if (const auto* instance = instances.instance(*inspect_)) {
            const units::UnitType* type = type_of(*instance);
            ui::SelectedUnit unit;
            unit.entity = instance->entity_id;
            unit.type = type != nullptr ? type->id : std::to_string(instance->type_id);
            unit.health = health_of(*instance);
            if (live.show_energy_bars()) unit.energy = energy_of(*instance);
            const auto& durability = instance->durability;
            if (type != nullptr && type->shielded && durability && durability->shields
                && show_shield_pool(live.land_terrain() != nullptr, *durability)) {
                unit.shield = std::clamp(static_cast<double>(durability->shields->raw())
                                             / static_cast<double>(durability->max_shields->raw()), 0.0, 1.0);
            }
            inspected.push_back(std::move(unit));
        } else {
            inspect_.reset(); // the structure left the session
            cards_inspect_.reset();
        }
        card_units_ = ui::card_units(inspected);
        card_layout_ = ui::layout_unit_cards(card_units_, card_slots_);
        ability_bar_ = {};
        return;
    }
    // #435: the selection holds a squadron as its team container (#424). The card model reads a
    // squadron through its craft, so a container stands for its live craft here, and every card's
    // members map back to the container below: one card per homogeneous squadron, whose click
    // selects the squadron as one unit.
    std::vector<sim::EntityId> shown;
    for (const sim::EntityId entity : selection_.units()) {
        if (!live.can_control(entity)) continue;
        const auto squadron = live.squadron_members().find(entity);
        if (squadron == live.squadron_members().end()) {
            shown.push_back(entity);
            continue;
        }
        for (const sim::EntityId craft : squadron->second) {
            if (instances.instance(craft) != nullptr) shown.push_back(craft);
        }
    }
    std::vector<ui::SelectedUnit> selected;
    for (const sim::EntityId entity : shown) {
        const auto* instance = instances.instance(entity);
        if (instance == nullptr) continue;
        const units::UnitType* type = type_of(*instance);
        ui::SelectedUnit unit;
        unit.entity = entity;
        unit.type = type != nullptr ? type->id : std::to_string(instance->type_id);
        unit.ability = ability_of(type);
        unit.second_ability = second_ability_of(type);
        unit.health = health_of(*instance);
        if (live.show_energy_bars()) unit.energy = energy_of(*instance);
        const auto& durability = instance->durability;
        if (type != nullptr && type->shielded && durability && durability->shields
            && show_shield_pool(live.land_terrain() != nullptr, *durability)) {
            unit.shield = std::clamp(static_cast<double>(durability->shields->raw())
                                         / static_cast<double>(durability->max_shields->raw()), 0.0, 1.0);
        }
        // #5162: a land squad is a team too. Its roster (bind_land_roster) has no space Squadron
        // entry, so the team comes from the roster: the squad root is the container, its type (the
        // authored company) gives the card's icon, and the members' mean health is the card's.
        sim::EntityId container{};
        const std::vector<sim::EntityId>* roster = nullptr;
        if (const sim::tactical::Squadron* squadron = live.squadron_of(entity)) {
            container = squadron->container;
            roster = &squadron->members;
        } else if (const auto land = live.squadron_of().find(entity); land != live.squadron_of().end()) {
            const auto members = live.squadron_members().find(land->second);
            if (members != live.squadron_members().end()) {
                container = land->second;
                roster = &members->second;
            }
        }
        if (roster != nullptr) {
            const auto* container_instance = instances.instance(container);
            const units::UnitType* squadron_type = container_instance == nullptr ? nullptr : type_of(*container_instance);
            std::string team_name;
            bool homogeneous = true; // authored Is_Homogeneous, default yes (L-2)
            std::uint32_t team_ability = ability_of(squadron_type);
            std::uint32_t team_second = second_ability_of(squadron_type);
            if (squadron_type != nullptr) {
                team_name = squadron_type->id;
                homogeneous = squadron_type->homogeneous;
                // WHE-63 / CBA-01: the authored team container supplies the bar's
                // ability pair; the purchase squadron's default is not its display type.
                if (!squadron_type->team_abilities.empty()) {
                    team_ability = ui::ability_index(squadron_type->team_abilities.front().type);
                    team_second = squadron_type->team_abilities.size() < 2 ? ui::ability_none
                        : ui::ability_index(squadron_type->team_abilities[1].type);
                }
            } else if (container_instance != nullptr) {
                // #5162: an authored Create_Team_Type takes precedence. For a direct release
                // the member keeps the XML identity and the command root can have an internal key.
                const auto company = std::find_if(tables->land_companies.begin(), tables->land_companies.end(),
                    [&](const units::LandCompany& row) { return battle::type_id(row.id) == container_instance->type_id; });
                if (company != tables->land_companies.end()) {
                    // L-2: without a team the wrapper stands for this one member, which keeps its own identity.
                    if (const auto team = ui::land_card_team(*company)) team_name = *team;
                    else unit.entity = container;
                }
            }
            if (team_ability == ui::ability_none) {
                team_ability = unit.ability;
                team_second = unit.second_ability;
            }
            if (!team_name.empty()) {
                // L-9 (foc-unit-cards): a squadron's health is the mean health of the craft still standing.
                std::vector<ui::TeamMember> standing;
                for (const sim::EntityId craft : *roster) {
                    if (const auto* live_craft = instances.instance(craft)) standing.push_back({craft, health_of(*live_craft)});
                }
                unit.squadron = ui::make_squadron(container, std::move(team_name), team_ability, team_second,
                                                  homogeneous, standing);
            }
        }
        selected.push_back(std::move(unit));
    }
    card_units_ = ui::card_units(selected);
    const auto& container_of = live.squadron_of();
    for (ui::CardUnit& unit : card_units_) {
        std::vector<sim::EntityId> members;
        for (const sim::EntityId member : unit.members) {
            const auto squadron = container_of.find(member);
            const sim::EntityId selectable = squadron != container_of.end() ? squadron->second : member;
            if (std::find(members.begin(), members.end(), selectable) == members.end()) members.push_back(selectable);
        }
        unit.members = std::move(members);
    }
    card_layout_ = ui::layout_unit_cards(card_units_, card_slots_);
    refresh_abilities(live);
}

void BattleInput::refresh_hero_types(const units::UnitTables* tables) {
    if (heroes_tables_ == tables) return;
    heroes_tables_ = tables;
    heroes_snapshot_.reset();
    hero_types_ = {};
    if (tables != nullptr) {
        for (const units::UnitType& type : tables->units) {
            bool show_hero_head = false;
            bool transport = false;
            if (hero_catalog_ != nullptr) {
                if (const auto object = hero_catalog_->resolve(type.id, data::Category::game_object)) {
                    show_hero_head = data::retail::boolean(object.value().single_text("Show_Hero_Head")).value_or(false);
                    for (const auto tag : {"Behavior", "SpaceBehavior"}) {
                        auto value = object.value().single_text(tag);
                        std::replace(value.begin(), value.end(), ',', ' ');
                        std::istringstream words(value);
                        std::string word;
                        while (words >> word) if (core::iequals(word, "TRANSPORT")) transport = true;
                    }
                }
            }
            if (type.named_hero || show_hero_head || type.display_contained_hero_bars)
                hero_types_.add({battle::type_id(type.id), type.named_hero, type.generic_hero,
                                 type.display_contained_hero_bars, show_hero_head, transport});
        }
    }
    hero_types_.finish();
}

void BattleInput::refresh_heroes(const LiveSessionView& live) {
    const auto& latest = live.battle_frame().latest;
    const units::UnitTables* tables = live.tables();
    if (heroes_snapshot_ == latest && heroes_tables_ == tables) return;
    refresh_hero_types(tables);
    heroes_snapshot_ = latest;
    hero_next_.friendly.clear();
    hero_next_.hostile.clear();
    if (latest && tables != nullptr) {
        ui::collect_heroes({latest->instances(), latest->relations(), live.local_player(), live.snapshot_index().visible(),
                            &hero_types_, live.durability(), &live.squadron_of()}, hero_policy_, hero_next_);
    }
    if (hero_next_ == hero_roster_) return;
    std::swap(hero_roster_, hero_next_);
    ++hero_revision_;
}

void BattleInput::hero_click(const sim::EntityId hero, const bool hostile, const bool right,
                             const bool double_click, LiveSessionView& live, BattleCamera& space) {
    const auto& latest = live.battle_frame().latest;
    if (!latest || live.tables() == nullptr) return;
    refresh_hero_types(live.tables());
    left_.reset();
    right_start_.reset();
    // WHE-45/47/48: the shared, tested dispatcher owns input-time roster, hull,
    // ownership and visibility validation; these callbacks only apply admitted effects.
    ui::dispatch_hero_click({latest->instances(), latest->relations(), live.local_player(), live.snapshot_index().visible(),
                             &hero_types_, live.durability(), &live.squadron_of()}, hero_policy_, hero_next_, hero, hostile, right, double_click,
        [&live](const sim::EntityId represented) {
            const auto squadron = live.squadron_of().find(represented);
            return squadron == live.squadron_of().end() ? represented : squadron->second;
        },
        [&](const sim::tactical::TacticalInstance& target, const bool focus, const bool own) {
            const sim::EntityId entity = target.entity_id;
            // A teammate's hero (or a unit this seat cannot control) is never selected, but still takes the focus.
            const auto shape = pick_shapes_.find(target.type_id);
            // SEL-MOD-01 / WHE-47: the direct tray callback uses ordinary player-selection admission.
            if (own && live.can_control(target) && shape != pick_shapes_.end()
                && shape->second.selectable && !shape->second.selection_denied) {
                const std::array<sim::EntityId, 1> selected{entity};
                const bool changed = selection_.replace(selected);
                pad_palette_.close();
                refresh_cards(live);
                if (changed) acknowledge(Acknowledgement::Kind::select);
                note("hero select " + std::to_string(hero) + " represented " + std::to_string(entity));
            } else if (!focus) {
                return;
            }
            // WHE-75: sole selection, including a double click; no world type selection.
            if (focus) {
                const auto real = [](const sim::math::Fixed value) {
                    return static_cast<float>(value.raw()) / static_cast<float>(sim::math::Fixed::scale);
                };
                space.live_camera_focus(real(target.fixed_transform.rows[0][3]), real(target.fixed_transform.rows[1][3]));
                ++focuses_;
                note("hero focus " + std::to_string(hero));
            }
            draw();
        },
        [&](const sim::tactical::TacticalInstance& target) {
            if (!local_order_selection(live)) return;
            ui::OrderInput* input = live.order_input();
            if (input == nullptr) return;
            const sim::EntityId entity = target.entity_id;
            const sim::math::Vec3 point{target.fixed_transform.rows[0][3], target.fixed_transform.rows[1][3],
                                       target.fixed_transform.rows[2][3]};
            const ui::OrderMode mode = input->mode();
            input->set_selection(controlled_selection(live));
            const auto issued = input->world_command({point, entity, true}, ui::CommandOrigin::hud_button);
            if (!issued) {
                ++refused_;
                note("hero refused: " + issued.error().message);
            } else if (issued.value()) {
                ++orders_;
                const bool attacked = mode != ui::OrderMode::move && mode != ui::OrderMode::waypoint;
                note(std::string(attacked ? "hero attack " : "hero move ") + std::to_string(entity));
                acknowledge(attacked ? Acknowledgement::Kind::attack : Acknowledgement::Kind::move,
                            entity, sim::tactical::attack_hull, point);
            }
        });
}

void BattleInput::refresh_abilities(const LiveSessionView& live) {
    ready_abilities_.set_units(card_units_);
    ability_demo_ = live.options().ability_demo;
    std::vector<ui::ReadyAbilities::Staged> staged;
    if (live.options().ability_demo) {
        // --eawr-live-ability-demo: the first four ability groups in their demo states.
        const std::array<ui::UnitAbilityState, 4> demo{{{ui::AbilityStatus::active, 0.6, false},
                                                        {ui::AbilityStatus::recharging, 0.35, true},
                                                        {ui::AbilityStatus::disabled, 1.0, false},
                                                        {ui::AbilityStatus::ready, 1.0, true}}};
        std::size_t rank = 0;
        for (std::uint32_t ability = 1; ability < ui::ability_count && rank < demo.size(); ++ability) {
            if (card_layout_.by_ability[ability].empty()) continue;
            for (const std::size_t index : card_layout_.by_ability[ability]) {
                staged.push_back({card_units_[index].id, ability, demo[rank]});
            }
            ++rank;
        }
    }
    ready_abilities_.stage(std::move(staged));
    const ui::AbilityState& state = ability_state_ != nullptr ? *ability_state_ : ready_abilities_;
    ability_bar_ = card_slots_ == 0 ? ui::AbilityBar{} : ui::ability_bar(card_layout_, card_units_, state, ability_icon_);
    // RG-03: unsupported authored abilities retain their disabled button and a reason.
    for (auto& button : ability_bar_.buttons) {
        // CBA-09: active plus blocked has neither a ready unit nor an all-active group.
        if (live.options().land && ui::land_toggle_kind(button.ability) != sim::tactical::AbilityKind::none
            && (!ability_state_ || !ability_commands_ || !ui::ability_click(button, false, state))) button.disabled = true;
        for (const auto& unit : card_units_) {
            if (std::find(button.units.begin(), button.units.end(), unit.id) == button.units.end()) continue;
            const auto reason = skirmish::roster_ability_reason(unit.type, ui::ability_name(button.ability));
            if (!reason.empty()) button.disabled_reason = reason;
        }
    }
}

void BattleInput::NoteCommands::request(const ui::AbilityRequest& request) {
    std::string units;
    for (const sim::EntityId unit : request.units) units += (units.empty() ? "" : ",") + std::to_string(unit);
    owner->note("ability " + std::string(ui::to_string(request.kind)) + " " + std::string(ui::ability_name(request.ability))
                + (request.targeted ? " (targeted)" : "") + " units " + units + ": no-op until the simulation has abilities (#76)");
}

ui::SuperlaserSwitchView BattleInput::superlaser_switch(const LiveSessionView& live) const {
    const auto& snapshot = live.battle_frame().latest;
    if (!snapshot || !ability_state_ || live.phase() != LiveSessionView::Phase::running) return {};
    const bool deathstar_active = !snapshot->tsw_views().empty();
    return ui::superlaser_switch_view(snapshot->instances(), live.local_player(), *ability_state_,
        !live.options().land, live.options().tactical_production, deathstar_active);
}

bool BattleInput::superlaser_click(LiveSessionView& live) {
    const auto request = ui::superlaser_switch_click(superlaser_switch(live));
    if (!request || !ability_commands_ || !live.can_control(request->units.front())) {
        negative_feedback();
        return false;
    }
    cancel_special_target("super laser");
    cancel_ability_target("super laser");
    beacon_gate_.cancel();
    if (placing_) cancel_placement(live);
    if (auto* input = live.order_input()) input->cancel_mode();
    ++ability_requests_;
    ability_target_ = *request;
    note("ability SUPER_LASER: pick a target");
    return true;
}

bool BattleInput::ability_click(const std::size_t index, const bool right, const LiveSessionView& live) {
    // A refresh can move a different ability under a stale release.
    const auto manual_toggle = [&] {
        return live.options().land && index < ability_bar_.buttons.size()
            && ui::land_toggle_kind(ability_bar_.buttons[index].ability) != sim::tactical::AbilityKind::none
            ? std::optional{ability_bar_.buttons[index].ability} : std::nullopt;
    };
    const auto manual = manual_toggle();
    refresh_cards(live);
    if (index >= ability_bar_.buttons.size() || manual != manual_toggle()) return false;
    // Land switches are manual. A refused press must leave other targeting intact.
    if (manual && (right || !ability_state_ || !ability_commands_ || ability_bar_.buttons[index].disabled)) return false;
    const ui::AbilityState& state = ability_state_ != nullptr ? *ability_state_ : ready_abilities_;
    const auto request = ui::ability_click(ability_bar_.buttons[index], right, state);
    if (!request) {
        // BA-28: left presses with no ready/eligible member request refusal feedback.
        if (!right) negative_feedback();
        note("ability " + std::string(ui::ability_name(ability_bar_.buttons[index].ability)) + ": nothing can take it");
        return false;
    }
    cancel_special_target("ability");
    beacon_gate_.cancel();
    ++ability_requests_;
    note_commands_.owner = this;
    // #561 (CBA-11): a targeted activation first takes its target from the next world click.
    if (request->targeted && request->kind == ui::AbilityRequest::Kind::activate && ability_commands_ != nullptr) {
        ability_target_ = *request;
        note("ability " + std::string(ui::ability_name(request->ability)) + ": pick a target");
        return true;
    }
    (ability_commands_ != nullptr ? *ability_commands_ : static_cast<ui::AbilityCommands&>(note_commands_)).request(*request);
    return true;
}

void BattleInput::cancel_ability_target(const char* why) {
    if (!ability_target_) return;
    ++ability_target_cancels_;
    note("ability " + std::string(ui::ability_name(ability_target_->ability)) + " targeting cancelled: " + why);
    ability_target_.reset();
}

bool BattleInput::press_ability(const std::uint32_t ability, const LiveSessionView& live) {
    // CBA-10: the key presses every shown button of the ability.
    refresh_cards(live);
    bool pressed = false;
    for (std::size_t index = 0; index < ability_bar_.buttons.size(); ++index) {
        if (ability_bar_.buttons[index].ability != ability) continue;
        pressed = ability_click(index, false, live) || pressed;
    }
    return pressed;
}

bool BattleInput::release_occupant(const sim::EntityId host, const sim::EntityId occupant, LiveSessionView& live) {
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::land_unload;
    intent.units = {host};
    intent.target = occupant;
    auto* sink = live.view_only() ? nullptr : live.command_sink();
    const bool blocked = sink && !live.land_passenger_exit_open(host, occupant);
    if (blocked) negative_feedback();
    const bool issued = sink && !blocked && sink->issue(intent);
    note("card unload " + std::to_string(host) + " occupant " + std::to_string(occupant) + (issued ? "" : " refused"));
    return issued;
}

bool BattleInput::card_click(const std::size_t slot, const bool shift, const LiveSessionView& live) {
    // A world gesture or another card click may have changed selection since the last frame.
    refresh_cards(live);
    if (inspect_) return false; // #4919: an inspect card selects nothing
    const auto next = ui::card_click(card_layout_, card_units_, slot, shift, selection_.units());
    if (!next) return false;
    ++card_clicks_;
    auto controlled = *next;
    if (live.controller_policy_enabled()) std::erase_if(controlled, [&](const auto id) { return !live.can_control(id); });
    const bool changed = selection_.replace(controlled);
    if (changed && live.options().land) acknowledge(Acknowledgement::Kind::select);
    refresh_cards(live);
    note((shift ? "card deselect " : "card select ") + std::to_string(slot) + ": " + std::to_string(next->size())
         + " selected");
    draw();
    return changed;
}

} // namespace eawr::presentation::godot_backend
