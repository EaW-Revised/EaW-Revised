#include "eawr/campaign/conflict.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/core/load_profile.hpp"
#include "live_session_view.hpp"
#include "settings_store.hpp"
#include "eawr/presentation/ui/gc_battle_colours.hpp"
#include "eawr/presentation/ui/land_spread.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/ui/skirmish_setup.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "beacon_attribution.hpp"

#include "shutdown_trace.hpp"
#include "frame_timer.hpp"

#include "eawr/platform/live_ai.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables.hpp"

#include "viewer_path.hpp"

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
#include <utility>

#include "live_session_internal.hpp"

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
using namespace live_session_detail;

const tactical::BattleControllerPolicy* LiveSessionView::roster_policy() const noexcept {
    return battle_frame_.latest && battle_frame_.latest->controller_policy()
        ? &*battle_frame_.latest->controller_policy() : setup_ && setup_->controllers ? &*setup_->controllers : nullptr;
}

std::vector<ui::ObserverOwner> LiveSessionView::observer_owners() const {
    std::vector<ui::ObserverOwner> result;
    if (!start_) return result;
    const auto lobby = options_.lan ? options_.lan->lobby_state() : std::nullopt;
    std::vector<ui::ObserverOwner> seats;
    if (lobby) {
        for (const auto& seat : lobby->snapshot.seats)
            seats.push_back({seat.player ? seat.player : seat.selection.slot, seat.selection.name, {}, {}});
    }
    for (const auto& [player, name] : options_.observer_names) {
        const auto count = std::count_if(seats.begin(), seats.end(),
            [&](const auto& seat) { return seat.player == player; });
        if (count == 0) seats.push_back({player, name, {}, {}});
        else if (count == 1) {
            const auto seat = std::find_if(seats.begin(), seats.end(),
                [&](const auto& candidate) { return candidate.player == player; });
            if (seat->name.empty()) seat->name = name;
        }
    }
    const auto* controller_policy = roster_policy();
    for (const auto& entry : start_->players) {
        std::string name(ui::resolve_owner_name(entry.player.player_id, seats, entry.faction,
            entry.lobby ? std::string_view{} : std::string_view(entry.faction), controller_policy));
        std::string text_key, faction;
        if (options_.story_faction_names && !entry.human) {
            // A story campaign's sides are its factions: an AI side shows its faction's caption, never an AI level.
            name.clear();
            faction = entry.faction;
        } else if (name.empty() && !entry.human && entry.lobby)
            text_key = ui::skirmish_setup_text_key(entry.difficulty == tactical::AiLevel::easy
                ? ui::SetupText::ai_easy_player : entry.difficulty == tactical::AiLevel::hard
                ? ui::SetupText::ai_hard_player : ui::SetupText::ai_player);
        result.push_back({entry.player.player_id, std::move(name),
            participant_colour({}, entry.player.player_id).value_or(ui::Rgb{255, 255, 255}), std::move(text_key), {},
            std::move(faction)});
    }
    const auto ai_seat = [&](ui::ObserverOwner& owner, const std::string& faction) {
        owner.name.clear();
        if (options_.story_faction_names && !faction.empty()) owner.faction = faction;
        else owner.text_key = ui::skirmish_setup_text_key(ui::SetupText::ai_player);
    };
    if (controller_policy) {
        for (const auto& binding : controller_policy->seats) {
            // #10600: the dormant takeover binding is nobody until the AI has the side.
            if (!binding.active && campaign::is_battle_fallback_seat(binding.seat)) continue;
            const auto identity = std::find_if(options_.controller_names.begin(), options_.controller_names.end(),
                [&](const auto& row) { return row.first == binding.seat; });
            const auto fallback = std::find_if(result.begin(), result.end(),
                [&](const auto& row) { return row.player == binding.player; });
            ui::ObserverOwner owner{binding.player, identity != options_.controller_names.end() ? identity->second
                : fallback != result.end() ? fallback->name : std::string{},
                participant_colour(binding.seat, binding.player).value_or(ui::Rgb{255, 255, 255}), {}, binding.seat};
            if (binding.kind == sim::SeatKind::ai && identity == options_.controller_names.end())
                ai_seat(owner, fallback != result.end() ? fallback->faction : std::string{});
            else if (owner.name.empty() && fallback != result.end()) {
                owner.text_key = fallback->text_key;
                owner.faction = fallback->faction;
            }
            result.push_back(std::move(owner));
        }
    } else if (options_.borrowed_battle) {
        // The borrowed feed may publish its controller policy after the UI is prepared.
        for (const auto& binding : options_.colour_seats) {
            if (!binding.active) continue;
            const auto identity = std::find_if(options_.controller_names.begin(), options_.controller_names.end(),
                [&](const auto& row) { return row.first == binding.seat_id; });
            const auto fallback = std::find_if(result.begin(), result.end(),
                [&](const auto& row) { return row.player == binding.player && row.seat.value == 0; });
            if (fallback == result.end()) continue;
            ui::ObserverOwner owner{binding.player, identity != options_.controller_names.end() ? identity->second : fallback->name,
                participant_colour(binding.seat_id, binding.player).value_or(ui::Rgb{255, 255, 255}),
                fallback->text_key, binding.seat_id, identity != options_.controller_names.end() ? std::string{} : fallback->faction};
            if (binding.kind == sim::SeatKind::ai && identity == options_.controller_names.end())
                ai_seat(owner, fallback->faction);
            result.push_back(std::move(owner));
        }
    }
    return result;
}

bool LiveSessionView::shared_authority(const tactical::TacticalInstance& instance) const noexcept {
    // Existing authored community/pad rights survive the mobile-seat gate.
    bool shared = instance.control == tactical::UnitControl::shared_structure && is_ally_of_local(instance.owner);
    if (instance.control == tactical::UnitControl::none && is_ally_of_local(instance.owner)) {
        const auto type = presentation_types_.find(instance.type_id);
        shared = type != presentation_types_.end() && type->second->station_community_property;
        if (const auto* point = economy_.pads.point(instance.type_id)) shared = shared || point->community_property || point->build_pad;
    }
    return shared;
}

bool LiveSessionView::can_control(const tactical::TacticalInstance& instance) const noexcept {
    if (options_.view_only) return false;
    if (!controller_policy_enabled()) return true;
    return ui::can_control(options_.controller_seat, instance, battle_frame_.latest->controller_policy(), shared_authority(instance));
}

bool LiveSessionView::hears_unit_feedback(const tactical::TacticalInstance& instance) const noexcept {
    if (!controller_policy_enabled()) return instance.owner == player_;
    return ui::hears_unit_feedback(options_.controller_seat, player_, instance, battle_frame_.latest->controller_policy(),
        shared_authority(instance));
}

const std::vector<ui::ObserverOwner>& LiveSessionView::gift_recipients() const {
    if (!controller_policy_enabled()) {
        gift_policy_.reset(); gift_roster_.clear();
        return gift_roster_;
    }
    const auto& policy = battle_frame_.latest->controller_policy();
    if (gift_policy_ == policy) return gift_roster_;
    gift_policy_ = policy;
    gift_roster_.clear();
    const auto eligible = ui::gift_recipients(options_.controller_seat, policy);
    const auto owners = observer_owners();
    for (const auto seat : eligible) {
        const auto owner = std::find_if(owners.begin(), owners.end(), [seat](const auto& row) { return row.seat == seat; });
        if (owner != owners.end() && !owner->name.empty()) gift_roster_.push_back(*owner);
    }
    return gift_roster_;
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::player_colour(const tactical::PlayerId player) const {
    if (!start_) return std::nullopt;
    for (const battle::StartPlayer& entry : start_->players) {
        if (entry.player.player_id == player && entry.colour) return entry.colour->rgb;
    }
    return std::nullopt;
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::owner_ui_colour(const tactical::PlayerId player) const {
    // WSU-31: the player's colour in a multiplayer tactical game (a skirmish), else the faction's.
    if (colorization_enabled_) return player_colour(player);
    const auto faction = ui::faction_colour(faction_colours_, player_faction(player));
    if (!faction) return std::nullopt;
    return std::array<std::uint8_t, 3>{faction->r, faction->g, faction->b};
}

std::optional<ui::OcclusionSilhouetteStyle> LiveSessionView::occlusion_silhouette_style(
        const tactical::TypeId type, const tactical::PlayerId owner) const {
    ui::OcclusionSilhouetteInput input;
    input.type_enabled = silhouette_types_.contains(type);
    if (!input.type_enabled) return std::nullopt;
    input.constant_enabled = silhouette_settings_.occlusion_silhouettes;
    // OS-03: this pass only sees live units; a death clone and a dead unit are never posed here.
    input.multiplayer_mode = observer_multiplayer();
    // prepare_land accepts only standalone skirmishes. Keep view-only sessions on their existing mode.
    input.land_player_view = land_content_ && !options_.view_only;
    input.lobby_colour = player_colour(owner);
    if (const auto faction = ui::faction_colour(silhouette_settings_, player_faction(owner))) {
        // OS-05: the owner faction's resolver colour, as the unit icon tint takes it (WGUI-187).
        const auto* saved = ActiveSettings::get();
        ui::TacticalColourInput colour_input{silhouette_settings_, player_faction(owner),
            options_.view_only ? std::string{} : local_faction(), static_cast<bool>(options_.borrowed_battle),
            observer_multiplayer(), saved && saved->gameplay.simplified_faction_colours};
        if (battle_frame_.latest) colour_input.apply_relations(*battle_frame_.latest, player_, owner);
        const auto resolved = ui::tactical_row_colour(colour_input, *faction);
        input.faction_colour = std::array<std::uint8_t, 3>{resolved.r, resolved.g, resolved.b};
    }
    return ui::occlusion_silhouette_style(input);
}

ui::TacticalColourInput LiveSessionView::tactical_colour_input(const tactical::PlayerId player) const {
    const auto* saved = ActiveSettings::get();
    ui::TacticalColourInput input{faction_colours_, player_faction(player),
        options_.view_only ? std::string{} : local_faction(), static_cast<bool>(options_.borrowed_battle),
        observer_multiplayer(), saved && saved->gameplay.simplified_faction_colours};
    if (battle_frame_.latest) input.apply_relations(*battle_frame_.latest, player_, player);
    return input;
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::drag_box_colour() const {
    // Legacy #9305, WGUI-187: no controllable local faction (an observer) takes the ordinary colour. The tutorial player
    // (also an input of the rule) is not modelled in the tactical view yet; the option alone drives it here.
    const auto* saved = ActiveSettings::get();
    const bool simplified = saved && saved->gameplay.simplified_faction_colours;
    // Land already loads the effective palette for silhouettes (even when those are disabled).
    // Keep the choice local to the box so it cannot recolour models, icons or the radar.
    const auto& palette = land_content_ ? silhouette_settings_ : faction_colours_;
    const auto colour = ui::select_box_colour(palette, local_faction(), simplified);
    if (!colour) return std::nullopt;
    return std::array<std::uint8_t, 3>{colour->r, colour->g, colour->b};
}

void LiveSessionView::ensure_gc_seat_colours() const {
    if (!options_.borrowed_battle || !start_ || team_of_player_.empty()) return;
    // GCC-08: who is #1 of a side follows the battle's shared controller policy (a seat that left turns inactive on every peer
    // at the same tick), so the table is rebuilt whenever a new policy is published.
    // Called per instance: the same snapshot needs no check at all.
    if (gc_seat_colours_ready_ && gc_seat_frame_ == battle_frame_.latest.get()) return;
    gc_seat_frame_ = battle_frame_.latest.get();
    const auto* policy = battle_frame_.latest && battle_frame_.latest->controller_policy()
        ? &*battle_frame_.latest->controller_policy() : setup_ && setup_->controllers ? &*setup_->controllers : nullptr;
    if (gc_seat_colours_ready_ && gc_seat_policy_ == (policy ? std::optional{*policy} : std::nullopt)) return;
    gc_seat_policy_ = policy ? std::optional{*policy} : std::nullopt;
    gc_seat_colours_ready_ = true;
    gc_side_colours_ = {};
    gc_table_policy_.reset();
    gc_view_side_ = 0;
    // No published policy (no side has two humans in the agreed roster): the saved seats fight for their own lobby faction,
    // the co-op path of #8554, so a co-op room never loses its colours.
    const auto lobby_policy = policy ? sim::tactical::BattleControllerPolicy{} : ui::gc_lobby_policy(options_.colour_seats);
    if (!policy) policy = &lobby_policy;
    gc_live_seats_ = ui::gc_live_seats(options_.colour_seats, *policy);
    // Owner rule 11-28 (#8822, table v3): the viewer sees the split of its OWN battle side only; the opponent stays plain. The
    // side is the one the local seat is bound to in the agreed policy (a joiner is on the side it joined), else the viewed
    // player (a spectator). The colours come from that side's own FACTION data (Factions.xml `Color`, `No_Colorization_Color`,
    // `Coop_Player_Colours`), never from the joiner's home faction.
    auto view_side = static_cast<sim::galactic::PlayerId>(player_);
    if (const auto local = std::find_if(policy->seats.begin(), policy->seats.end(),
            [&](const auto& row) { return row.seat == options_.controller_seat && row.active; }); local != policy->seats.end())
        view_side = local->player;
    gc_table_policy_ = *policy;
    gc_view_side_ = view_side;
    // The galaxy passes the exact same match looks used by its Players list, including missing entries.
    const auto& match_looks = options_.colour_looks;
    const auto match = ui::gc_match_colours(gc_live_seats_, match_looks, lobby_palette_);
    gc_side_colours_ = ui::gc_side_colours(gc_live_seats_, *policy, view_side, match_looks, team_of_player_,
        ui::gc_single_human_side_tinted, lobby_palette_, match);
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::participant_colour(
        sim::SeatId seat, const tactical::PlayerId owner) const {
    if (options_.borrowed_battle) {
        ensure_gc_seat_colours();
        // The unit icon frames and owner rows: a split side's colour of the seat (a unit with no seat: its side's #1).
        if (const auto colour = ui::gc_seat_colour(gc_side_colours_, seat, owner)) return colour;
    }
    return owner_ui_colour(owner);
}

std::optional<sim::SeatId> LiveSessionView::beacon_sender(const tactical::BeaconState& beacon) const {
    if (options_.fixture == "replay" || beacon.expires_tick <= beacon.placed_tick) return std::nullopt;
    const auto hub = net::ActiveMatchChat::current();
    if (!hub) return std::nullopt;
    const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    const auto lifetime_ms = static_cast<double>(beacon.expires_tick - beacon.placed_tick) * 1000.0
        / static_cast<double>(tactical::logical_frames_per_second);
    for (const auto& entry : hub->ping_snapshot()) {
        if (viewer::beacon_message_matches(entry, beacon)
            && entry.received_ms <= now && static_cast<double>(now - entry.received_ms) < lifetime_ms)
            return sim::SeatId{entry.seat_id};
    }
    return std::nullopt;
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::beacon_colour(const tactical::BeaconState& beacon) const {
    const auto seat = beacon_sender(beacon);
    return seat ? participant_colour(*seat, beacon.player) : owner_ui_colour(beacon.player);
}

std::vector<LiveSessionView::SpectatorPing> LiveSessionView::spectator_pings() const {
    std::vector<SpectatorPing> result;
    if (!view_only() || !setup_ || setup_->beacon_rules.empty()) return result;
    const auto hub = net::ActiveMatchChat::current();
    const auto chat = hub ? hub->snapshot() : nullptr;
    if (!chat || !chat->attached || chat->self_role != net::ChatRole::bystander) return result;
    auto rule = std::find_if(setup_->beacon_rules.begin(), setup_->beacon_rules.end(),
        [this](const auto& entry) { return entry.player == player_; });
    if (rule == setup_->beacon_rules.end()) rule = setup_->beacon_rules.begin();
    const auto type = beacon_type(rule->type);
    const double lifetime = static_cast<double>(rule->lifetime_frames) / tactical::logical_frames_per_second;
    if (type.empty() || lifetime <= 0.0) return result;
    const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    for (const auto& entry : hub->ping_snapshot()) {
        if (!entry.spectator || entry.message.payload.target != net::MatchPingTarget::battle_spectator
            || entry.received_ms > now || entry.message.seat >= chat->seats.size()) continue;
        const double age = static_cast<double>(now - entry.received_ms) / 1000.0;
        if (age >= lifetime) continue;
        const auto& sender = chat->seats[entry.message.seat];
        const auto colour = ping_palette_.empty() ? std::array<std::uint8_t, 3>{255, 255, 255}
            : ping_palette_[std::min<std::size_t>(sender.colour_index, ping_palette_.size() - 1)];
        result.push_back({entry.message.seat, entry.message.sequence, entry.message.payload.point,
                          colour, "[Spec] " + sender.name, type, age});
    }
    return result;
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::instance_model_colour(
        const tactical::TacticalInstance& instance, const std::string& object_id) const {
    const auto faction = model_colour(instance.owner, object_id);
    const bool participating = !neutral_model_owners_.contains(instance.owner);
    const bool participant_units = gc_participant_units() && participating;
    if (participant_units) ensure_gc_seat_colours();
    return ui::gc_unit_model_colour(participant_units, instance, faction, gc_side_colours_);
}

void LiveSessionView::apply_gc_colour_toggle() {
    if (gc_follow_mate_ && battle_frame_.latest) {
        ensure_gc_seat_colours();
        for (const auto& instance : battle_frame_.latest->instances()) {
            if (!gc_side_colours_.seats.contains(instance.controller_seat) || !composed_ship(instance.entity_id)) continue;
            options_.follow = instance.entity_id;
            gc_follow_mate_ = false;
            break;
        }
    }
    if (!gc_colour_toggle_ || presented_tick_ < gc_colour_toggle_->first) return;
    const auto* saved = ActiveSettings::stored();
    if (saved) {
        for (const auto& ship : placed_ships_) {
            if (!ship.live_entity || !ship.team_colour) continue;
            gc_colours_before_toggle_ += (gc_colours_before_toggle_.empty() ? "" : ", ") + std::string("{\"entity\": ")
                + std::to_string(ship.live_entity) + ", \"rgb\": [" + std::to_string((*ship.team_colour)[0]) + ", "
                + std::to_string((*ship.team_colour)[1]) + ", " + std::to_string((*ship.team_colour)[2]) + "]}";
        }
        auto changed = *saved;
        changed.gameplay.gc_battle_colours = gc_colour_toggle_->second;
        ActiveSettings::set(std::move(changed));
    }
    gc_colour_toggle_.reset();
}

bool LiveSessionView::gc_participant_units() const noexcept {
    // #8822: the split of the viewer's own side shows at the default settings (owner: paint job, icons and minimap); the
    // participant-colours setting no longer gates it.
    return static_cast<bool>(options_.borrowed_battle);
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::minimap_unit_colour(
        const tactical::TacticalInstance& instance, const std::string& object_id) const {
    (void)object_id;
    if (!options_.borrowed_battle) return std::nullopt;
    ensure_gc_seat_colours();
    const bool participating = !neutral_model_owners_.contains(instance.owner);
    return ui::gc_unit_minimap_colour(gc_participant_units() && participating, instance, gc_side_colours_);
}

bool LiveSessionView::model_uses_player_colour(const tactical::PlayerId player) const noexcept {
    return colorization_enabled_ && !neutral_model_owners_.contains(player);
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::model_colour(const tactical::PlayerId player,
                                                                         const std::string& object_id) const {
    if (model_uses_player_colour(player)) return player_colour(player);
    if (const auto type = type_no_colorization_.find(object_id); type != type_no_colorization_.end()) return type->second;
    // Land keeps its palette with the silhouettes (see drag_box_colour).
    const auto faction = ui::faction_colour(land_content_ ? silhouette_settings_ : faction_colours_, player_faction(player), true);
    if (!faction) return std::nullopt;
    return std::array<std::uint8_t, 3>{faction->r, faction->g, faction->b};
}

std::optional<std::array<std::uint8_t, 3>> LiveSessionView::model_colour_of_type(const tactical::PlayerId player,
                                                                                 const sim::tactical::TypeId type_id) const {
    // WBP-52: a pad's capture progress feeds the model's colourisation constant, so it takes the model's colour.
    if (tables_) {
        // presentation_types_ holds every unit of the table once its frame indexing has run (first match wins, like the
        // scan below), so a lookup replaces one string CRC per unit; the scan covers the frames before that.
        if (!presentation_types_.empty()) {
            const auto found = presentation_types_.find(type_id);
            return found != presentation_types_.end() ? model_colour(player, found->second->id) : model_colour(player, std::string{});
        }
        for (const auto& unit : tables_->units) {
            if (battle::type_id(unit.id) == type_id) return model_colour(player, unit.id);
        }
    }
    return model_colour(player, std::string{});
}

bool LiveSessionView::is_ally_of_local(const tactical::PlayerId owner) const {
    if (owner == player_) return true;
    if (options_.borrowed_battle && battle_frame_.latest)
        return battle_frame_.latest->relations().allied(player_, owner);
    const auto own = team_of_player_.find(player_);
    const auto other = team_of_player_.find(owner);
    return own != team_of_player_.end() && other != team_of_player_.end() && own->second == other->second;
}

const tactical::PadView* LiveSessionView::pad_view(const sim::EntityId entity) const noexcept {
    if (!battle_frame_.latest) return nullptr;
    const auto views = battle_frame_.latest->pads();
    const auto found = std::lower_bound(views.begin(), views.end(), entity,
        [](const auto& view, const auto id) { return view.entity < id; });
    return found != views.end() && found->entity == entity ? &*found : nullptr;
}

bool LiveSessionView::pad_visible(const sim::EntityId entity) const noexcept {
    const auto* pad = pad_view(entity);
    if (pad == nullptr) return true;
    if (const auto* body = snapshot_index_.instance(entity); body && mobile_builder(body->type_id)) return true;
    const auto* instance = snapshot_index_.instance(entity);
    if (instance == nullptr || !tables_) return false;
    // #7192: a point nobody owns is a map object every player sees, built-on or not; the empty-pad gate below hides a pad from
    // those who do not own it, which would hide a neutral capture point (drawn by its own slot) until someone captured it.
    if (instance->owner == economy_.pads.neutral && !pad->state.under_construction && !pad->state.constructed) return true;
    const auto named = presentation_types_.find(instance->type_id);
    // WBP-01/35: empty-pad visibility gates build pads, not ordinary capturable structures.
    const auto* profile = economy_.pads.point(instance->type_id);
    if (named == presentation_types_.end()) {
        return land_content_ && !economy_.campaign && !options_.lan && profile
            && land_capture_models_.contains(instance->type_id)
            && ui::placed_research_model(economy_, *profile, pad->state);
    }
    if (profile != nullptr && !profile->build_pad) return true;
    // WBP-35: object visibility and fog remain separate gates.
    if (pad->state.under_construction || pad->state.constructed) return !named->second->hides_when_built_on;
    return named->second->visible_to_enemies_when_empty || is_ally_of_local(instance->owner);
}

bool LiveSessionView::pad_action_allowed(const sim::EntityId entity) const {
    ui::TacticalIntent pending; pending.verb = ui::TacticalVerb::pad_build; pending.units = {entity};
    if (command_pending(pending)) return false;
    const auto* pad = pad_view(entity);
    const auto* instance = snapshot_index_.instance(entity);
    const auto faction = local_faction_id();
    if (instance && faction && mobile_builder(instance->type_id)) {
        // WLAB-17 / WBP-19: own, deploying or deployed, without a standing child. The
        // simulation rechecks the held pose, the site and the proximity rule on the order.
        if (instance->owner != player_ || (pad && (pad->state.under_construction || pad->state.constructed))) return false;
        const auto* menu = economy_.menu(instance->type_id, *faction);
        return menu && !menu->options.empty() && std::any_of(instance->abilities.begin(), instance->abilities.end(),
            [](const auto& status) { return status.kind == tactical::AbilityKind::deploy && status.active; });
    }
    if (pad == nullptr || instance == nullptr || !faction || !setup_ || !pad_visible(entity)
        || !is_ally_of_local(instance->owner)
        || ((!options_.reveal || local_reveal_) && !std::binary_search(snapshot_index_.visible().begin(), snapshot_index_.visible().end(), entity))) return false;
    const auto* profile = economy_.pads.point(instance->type_id);
    const auto* menu = economy_.menu(instance->type_id, *faction);
    if (profile == nullptr || !profile->build_pad || menu == nullptr || menu->options.empty()) return false;
    // WBP-08: proximity is evaluated only for the opening action, never for a palette refresh.
    std::vector<tactical::CaptureCandidate> candidates;
    candidates.reserve(battle_frame_.latest->instances().size());
    for (const auto& candidate : battle_frame_.latest->instances()) {
        candidates.push_back({{candidate.entity_id, candidate.owner,
            {candidate.fixed_transform.rows[0][3], candidate.fixed_transform.rows[1][3], candidate.fixed_transform.rows[2][3]}},
            candidate.type_id, !candidate.arrival.has_value()});
    }
    const sim::math::Vec3 position{instance->fixed_transform.rows[0][3], instance->fixed_transform.rows[1][3], instance->fixed_transform.rows[2][3]};
    return tactical::pad_construction_allowed(*profile, pad->state, player_, setup_->players, candidates,
        economy_.pads, entity, position);
}

sim::EntityId LiveSessionView::pad_selection_target(const sim::EntityId entity) const noexcept {
    if (const auto found = construction_successors_.find(entity); found != construction_successors_.end()) return found->second;
    const auto* pad = pad_view(entity);
    const auto* body = pad ? snapshot_index_.instance(entity) : nullptr;
    if (body && mobile_builder(body->type_id)) return entity; // the builder stays selectable beside its structure
    return pad ? ui::pad_pick_target(entity, !pad_visible(entity), pad->state.under_construction, pad->state.constructed) : entity;
}

const tactical::ConstructionState* LiveSessionView::pad_construction(const sim::EntityId child) const noexcept {
    const auto found = presented_construction_.find(child);
    return found == presented_construction_.end() ? nullptr : &found->second;
}

std::optional<ui::UnitAbilityState> LiveSessionView::Abilities::land_state(const sim::EntityId unit,
                                                                          const std::uint32_t ability) const {
    const auto& snapshot = view_.ability_snapshot_;
    if (!snapshot) return std::nullopt;
    const ui::UnitAbilityState disabled{ui::AbilityStatus::disabled};
    const auto kind = ui::land_toggle_kind(ability);
    if (kind == tactical::AbilityKind::none || view_.options_.ability_demo || view_.replay_
        || !view_.land_content_ || !view_.scheduler_ || view_.phase() != Phase::running) return disabled;
    const auto& land = view_.land_content_->land;
    if (!land.ability_effects || !land.ability_effects->find(kind)) return disabled;
    const ui::LandAbilityCards cards{view_.squadron_of_, view_.squadron_members_};
    const auto lookup = [&](sim::EntityId id) { return space::find_instance(*snapshot, id); };
    const auto commandable = [&](const tactical::TacticalInstance& company) {
        if (company.owner != view_.player_ || !view_.can_control(company)
            || std::none_of(land.companies.begin(), land.companies.end(),
                [&](const auto& binding) { return binding.type == company.type_id; })) return false;
        ui::TacticalIntent pending;
        pending.verb = ui::TacticalVerb::ability;
        pending.unit_ability = kind;
        pending.units = {company.entity_id};
        return !view_.command_pending(pending);
    };
    using Kind = tactical::AbilityKind;
    if (kind == Kind::spread_out || kind == Kind::self_destruct || kind == Kind::untargeted_sticky_bomb
        || kind == Kind::sticky_bomb || kind == Kind::proximity_mines || kind == Kind::place_remote_bomb
        || kind == Kind::detonate_remote_bomb || kind == Kind::radioactive_contaminate
        || kind == Kind::summon || kind == Kind::deploy_troopers)
        return cards.state(unit, lookup, commandable, view_.land_content_->abilities, kind);

    const auto* feed = dynamic_cast<const platform::StandaloneTacticalFeed*>(view_.session_.get());
    if (!feed || view_.outcome_ || view_.view_only() || !view_.battle_participant(view_.player_)
        || snapshot != view_.battle_frame_.latest) return disabled;
    const auto& visible = view_.snapshot_index_.visible();
    const auto root_id = cards.root(unit);
    const auto controlled = [&](const tactical::TacticalInstance& holder) {
        if (!std::binary_search(visible.begin(), visible.end(), holder.entity_id)) return false;
        if (holder.entity_id == root_id) return commandable(holder);
        return holder.owner == view_.player_ && view_.can_control(holder);
    };
    if (kind == tactical::AbilityKind::capture_vehicle || kind == tactical::AbilityKind::eject_vehicle_thief
        || kind == tactical::AbilityKind::targeted_hack || kind == tactical::AbilityKind::tactical_bribe
        || kind == tactical::AbilityKind::force_confuse || kind == tactical::AbilityKind::cable_attack
        || kind == tactical::AbilityKind::area_effect_convert)
        return cards.control_state(unit, kind, lookup, controlled, land);
    if (kind == tactical::AbilityKind::force_lightning
        || kind == tactical::AbilityKind::saber_throw
        || kind == tactical::AbilityKind::infection
        || kind == tactical::AbilityKind::area_effect_stun
        || kind == tactical::AbilityKind::lure || kind == tactical::AbilityKind::berserker
        || kind == tactical::AbilityKind::flame_thrower
        || kind == tactical::AbilityKind::drain_life || kind == tactical::AbilityKind::stun
        || kind == tactical::AbilityKind::force_telekinesis || kind == tactical::AbilityKind::force_whirlwind)
        return cards.attack_state(unit, kind, lookup, controlled, land, view_.land_content_->abilities);
    if (kind == tactical::AbilityKind::deploy) {
        const auto allowed = [&](sim::EntityId root, sim::EntityId member) {
            return feed->land_deploy_allowed(snapshot->completed_tick(), root, member);
        };
        return cards.deploy_state(unit, lookup, controlled, allowed, land, view_.land_content_->abilities);
    }
    if (kind == tactical::AbilityKind::targeted_repair)
        return cards.repair_state(unit, lookup, controlled, view_.land_content_->abilities);
    const auto allowed = [&](sim::EntityId root, const auto& holders, bool active) {
        if (kind == tactical::AbilityKind::hunt)
            return feed->land_hunt_allowed(snapshot->completed_tick(), root, holders, active);
        if (kind != tactical::AbilityKind::jet_pack || active) return true;
        return std::ranges::all_of(holders, [&](sim::EntityId id) {
            return std::ranges::binary_search(land.jumps, lookup(id)->type_id, {}, &tactical::LandSessionContent::Jump::type);
        });
    };
    return cards.member_state(kind, unit, lookup, controlled, allowed, view_.land_content_->abilities);
}

std::optional<ui::UnitAbilityState> LiveSessionView::Abilities::state(const sim::EntityId unit,
                                                                     const std::uint32_t ability) const {
    if (view_.options_.land) return land_state(unit, ability);
    const tactical::AbilityKind kind = tactical::ability_kind(ui::ability_name(ability));
    // An unsupported ability: a kind the unit's type authors keeps its button, never usable.
    if (kind == tactical::AbilityKind::none) return ui::UnitAbilityState{ui::AbilityStatus::disabled, 1.0, false};
    ui::TacticalIntent pending;
    pending.verb = ui::TacticalVerb::ability; pending.units = {unit}; pending.unit_ability = kind;
    if (view_.command_pending(pending)) return ui::UnitAbilityState{ui::AbilityStatus::disabled, 0.0, false};
    const auto& snapshot = view_.ability_snapshot_;
    if (!snapshot) return std::nullopt;
    const std::array<sim::EntityId, 1> single{unit};
    std::span<const sim::EntityId> holders = single;
    // A squadron's container stands for its craft (AB-15), except for a team ability, which the
    // container holds itself (#561, AB-60; WAB-70 for BUZZ_DROIDS).
    const auto squadron = view_.squadron_members_.find(unit);
    if (squadron != view_.squadron_members_.end() && kind != tactical::AbilityKind::ion_cannon_shot
        && kind != tactical::AbilityKind::buzz_droids && kind != tactical::AbilityKind::lucky_shot) {
        holders = squadron->second;
    }
    bool has = false;
    bool all_active = true;
    bool all_autofire = true;
    bool blocked = false;
    std::optional<double> recharge;
    bool running_countdown = false; // WLD-10
    std::optional<double> active_dial; // CBA-05: the largest share of a timed duration left among the units that are on
    // WU-46: the cards and world overlays share this lookup. Visit only this unit's holders;
    // sorted snapshot lookup neither allocates nor scans unrelated units on each drawn frame.
    for (const sim::EntityId holder : holders) {
        const auto* instance = space::find_instance(*snapshot, holder);
        if (instance == nullptr) continue;
        for (const tactical::AbilityStatus& status : instance->abilities) {
            if (status.kind != kind) continue;
            has = true;
            all_active = all_active && status.active;
            all_autofire = all_autofire && status.autofire;
            if (status.active && status.countdown_total_frames > 0) {
                // WLD-10: a countdown running during the run is shown as the recharge fill, not the run.
                const double done = 1.0 - static_cast<double>(status.countdown_remaining_frames) / status.countdown_total_frames;
                recharge = recharge ? std::min(*recharge, done) : done;
                running_countdown = true;
            } else if (status.active && status.total_frames > 0) {
                const double left = static_cast<double>(status.remaining_frames) / status.total_frames;
                active_dial = active_dial ? std::max(*active_dial, left) : left;
            }
            if (!status.active && !status.ready) {
                if (status.remaining_frames > 0 && status.total_frames > 0) {
                    const double done = 1.0 - static_cast<double>(status.remaining_frames) / status.total_frames;
                    recharge = recharge ? std::min(*recharge, done) : done;
                } else {
                    blocked = true; // AB-14, AB-16: its gate holds it
                }
            }
        }
    }
    if (!has) return ui::UnitAbilityState{ui::AbilityStatus::disabled, 1.0, false};
    ui::UnitAbilityState result;
    result.autofire = all_autofire;
    if (all_active && running_countdown && recharge) {
        result.status = ui::AbilityStatus::recharging;
        result.recharge = std::clamp(*recharge, 0.0, 1.0);
    } else if (all_active) {
        result.status = ui::AbilityStatus::active;
        if (active_dial) result.recharge = std::clamp(*active_dial, 0.0, 1.0);
    } else if (recharge) {
        result.status = ui::AbilityStatus::recharging;
        result.recharge = std::clamp(*recharge, 0.0, 1.0);
    } else if (blocked) {
        result.status = ui::AbilityStatus::disabled;
    }
    return result;
}

void LiveSessionView::Abilities::request(const ui::AbilityRequest& request) {
    if (view_.options_.land) {
        const ui::LandAbilityCards cards{view_.squadron_of_, view_.squadron_members_};
        const auto intent = cards.intent(request, *this);
        if (intent && view_.scheduler_ && !view_.view_only()
            && (view_.input_sink_ ? *view_.input_sink_ : *view_.scheduler_).issue(*intent)) {
            ++issued_;
            // BA-52: keep card order for the first speaker. The submitted
            // roots are sorted and may omit cards that were not ready.
            auto units = request.units;
            std::erase_if(units, [&](const auto id) {
                return !std::binary_search(intent->units.begin(), intent->units.end(), cards.root(id));
            });
            view_.ability_clicks_.push_back({intent->unit_ability,
                intent->ability_action == tactical::AbilityAction::activate, std::move(units), request.targeted});
        } else {
            ++refused_;
        }
        return;
    }
    const tactical::AbilityKind kind = tactical::ability_kind(ui::ability_name(request.ability));
    // #561: a targeted activation goes out once it has its target (the battle input's targeting).
    const bool aimed = request.targeted && (request.target != sim::invalid_entity_id || request.position.has_value());
    if (kind == tactical::AbilityKind::none || (request.targeted && !aimed) || !view_.scheduler_ || view_.view_only()) {
        ++refused_;
        return;
    }
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::ability;
    intent.units = request.units;
    if (view_.controller_policy_enabled()) std::erase_if(intent.units, [&](const auto id) { return !view_.can_control(id); });
    intent.unit_ability = kind;
    intent.target = aimed ? request.target : sim::invalid_entity_id;
    if (request.position) intent.destination = *request.position;
    intent.origin = aimed ? ui::CommandOrigin::world_click : ui::CommandOrigin::hud_button;
    switch (request.kind) {
    case ui::AbilityRequest::Kind::activate: intent.ability_action = tactical::AbilityAction::activate; break;
    case ui::AbilityRequest::Kind::deactivate: intent.ability_action = tactical::AbilityAction::deactivate; break;
    case ui::AbilityRequest::Kind::autofire_on: intent.ability_action = tactical::AbilityAction::autofire_on; break;
    case ui::AbilityRequest::Kind::autofire_off: intent.ability_action = tactical::AbilityAction::autofire_off; break;
    }
    // The simulation decides which units act; a unit that cannot is rejected alone (AB-11 to AB-15).
    if ((view_.input_sink_ ? *view_.input_sink_ : *view_.scheduler_).issue(intent)) {
        ++issued_;
        if (intent.ability_action == tactical::AbilityAction::activate
            || intent.ability_action == tactical::AbilityAction::deactivate) {
            view_.ability_clicks_.push_back({kind, intent.ability_action == tactical::AbilityAction::activate, request.units, aimed});
        }
    } else {
        ++refused_;
    }
}

const tactical::EconomyView* LiveSessionView::local_economy() const {
    if (!battle_frame_.latest) return nullptr;
    for (const tactical::EconomyView& view : battle_frame_.latest->economy()) {
        if (view.player != player_) continue;
        const auto revision = pending_revision();
        if ((options_.borrowed_feed ? pending_economy_state_.tick != battle_frame_.latest->completed_tick()
                                    : pending_economy_state_.snapshot.lock() != battle_frame_.latest)
            || pending_economy_state_.revision != revision) {
            const auto rows = scheduler_ ? scheduler_->reservations() : std::vector<ui::PendingCommand>{};
            if (rows.empty()) pending_economy_state_.view.reset();
            else pending_economy_state_.view = ui::pending_economy(view, rows, [this](const sim::EntityId station, const tactical::TypeId type) -> const tactical::BuildOption* {
                if (station) {
                    const auto* instance = space::find_instance(*battle_frame_.latest, station);
                    const auto* menu = instance ? producer_menu(*instance) : nullptr;
                    return menu ? menu->find(type) : nullptr;
                }
                for (const auto& menu : economy_.menus) if (const auto* option = menu.find(type)) return option;
                return nullptr;
            }, battle_frame_.latest->completed_tick(), economy_.pay_as_you_go);
            pending_economy_state_.tick = battle_frame_.latest->completed_tick();
            pending_economy_state_.snapshot = battle_frame_.latest;
            pending_economy_state_.revision = revision;
        }
        return pending_economy_state_.view ? &*pending_economy_state_.view : &view;
    }
    return nullptr;
}

const tactical::GarrisonTimerView* LiveSessionView::local_garrison_timer() const noexcept {
    if (!battle_frame_.latest) return nullptr;
    for (const auto& timer : battle_frame_.latest->garrison_timers())
        if (timer.player == player_) return &timer;
    return nullptr;
}

ui::BuildOptionState LiveSessionView::build_menu_state(const tactical::BuildOption& option, const sim::EntityId producer) const {
    const bool land_research = producer != sim::invalid_entity_id && option.kind == tactical::BuildKind::upgrade
        && setup_ && setup_->domain == tactical::BattleDomain::land && !setup_->campaign;
    const auto finish = [&](ui::BuildOptionState state, const tactical::TacticalSnapshot* snapshot) {
        if (!land_research || !state.enabled || !snapshot) return state;
        const auto* seller = space::find_instance(*snapshot, producer);
        const auto allied = [&](const tactical::PlayerId left, const tactical::PlayerId right) {
            return snapshot->relations().allied(left, right);
        };
        state.enabled = seller && allied(player_, seller->owner)
            && !tactical::redundant_land_research(economy_, snapshot->economy(), option.type, player_, seller->owner, allied);
        return state;
    };
    if (session_) {
        std::shared_ptr<const tactical::TacticalSnapshot> research_snapshot;
        // Ask the payment path about capture targets and pending equivalent vehicle switches.
        const auto* research = land_research && !options_.lan ? economy_.upgrade(option.type) : nullptr;
        const bool capture = research && economy_.capture_upgrade(option.type);
        const auto* standalone = research && (capture || !research->ability_enables.empty())
            ? dynamic_cast<const platform::StandaloneTacticalFeed*>(session_.get()) : nullptr;
        if (capture && (!standalone || !pad_visible(producer))) return {false, false};
        bool allowed = true;
        auto state = ui::build_option_state(option, [&](const tactical::TypeId type) {
            platform::LiveSession::ProductionView view;
            if (standalone && type == option.type) {
                auto verdict = standalone->land_research_view(player_, producer, type, [&](std::uint64_t tick) {
                    return scheduler_ ? scheduler_->pending_buys(tick) : std::vector<tactical::TypeId>{};
                });
                view = std::move(verdict.first);
                allowed = verdict.second;
            } else view = session_->production_view(player_, type);
            // Use the option's own tick for the seller and held upgrades, even if a
            // prerequisite or successor is queried from a later tick.
            if (land_research && type == option.type) research_snapshot = view.snapshot;
            // Read execution assignments after the live snapshot: the driver may
            // hand off a command while production_view waits for the session lock.
            const auto rows = scheduler_ ? scheduler_->reservations() : std::vector<ui::PendingCommand>{};
            if (!view.snapshot || rows.empty()) return view.counts;
            for (const auto& ledger : view.snapshot->economy()) {
                if (ledger.player != player_) continue;
                return ui::pending_production_counts(view.counts, ledger, view.snapshot->completed_tick(), rows,
                    [&](const sim::EntityId station, const tactical::TypeId queued_type) -> const tactical::BuildOption* {
                        const auto* instance = space::find_instance(*view.snapshot, station);
                        const auto* menu = instance ? producer_menu(*instance) : nullptr;
                        return menu ? menu->find(queued_type) : nullptr;
                    }, type);
            }
            return view.counts;
        });
        state.enabled = state.enabled && allowed;
        return finish(state, research_snapshot.get());
    }
    const auto snapshot = battle_frame_.latest;
    if (!snapshot) return {false, false};
    const auto state = ui::build_option_state(option, [&](const tactical::TypeId type) {
        tactical::ProductionCounts counts;
        for (const auto& player : snapshot->players()) {
            if (!is_ally_of_local(player.player_id)) continue;
            const auto owner = player.player_id;
            auto owned = static_cast<std::uint64_t>(std::count_if(snapshot->instances().begin(), snapshot->instances().end(),
                [&](const tactical::TacticalInstance& unit) { return unit.owner == owner && unit.type_id == type; }));
            std::uint64_t current = owned, lifetime = 0;
            for (const auto& ledger : snapshot->economy()) {
                if (ledger.player != owner) continue;
                owned += static_cast<std::uint64_t>(std::count_if(ledger.completed.begin(), ledger.completed.end(),
                    [&](const tactical::CompletedBuild& object) { return object.type == type; }));
                current = owned + static_cast<std::uint64_t>(std::count(ledger.pool.begin(), ledger.pool.end(), type));
                for (const auto& queue : ledger.queues) {
                    const auto queued = static_cast<std::uint64_t>(std::count_if(queue.begin(), queue.end(),
                        [&](const tactical::QueueEntry& entry) { return entry.type == type; }));
                    current += queued;
                    counts.queued_allies += queued;
                    if (owner == player_) counts.queued_player += queued;
                }
                if (const auto built = ledger.lifetime.find(type); built != ledger.lifetime.end()) lifetime = built->second;
            }
            counts.current_allies += current; counts.lifetime_allies += lifetime;
            if (owner == player_) {
                counts.owned_player = owned; counts.current_player = current; counts.lifetime_player = lifetime;
            }
        }
        return counts;
    });
    return finish(state, snapshot.get());
}

std::optional<tactical::FactionId> LiveSessionView::local_faction_id() const noexcept {
    if (!setup_) return std::nullopt;
    for (const tactical::Player& player : setup_->players) {
        if (player.player_id == player_) return player.faction_id;
    }
    return std::nullopt;
}

const tactical::StationMenu* LiveSessionView::producer_menu(const tactical::TacticalInstance& instance) const noexcept {
    const auto local = local_faction_id();
    if (!local || !setup_) return nullptr;
    auto owner = *local;
    for (const tactical::Player& player : setup_->players) {
        if (player.player_id == instance.owner) { owner = player.faction_id; break; }
    }
    return economy_.producer_menu(instance.type_id, owner, *local);
}

namespace {

// #530: an economy intent through the order scheduler; false when the scheduler refused it.
bool issue_economy(ui::CommandSink* scheduler, const ui::TacticalIntent& intent) {
    return scheduler != nullptr && static_cast<bool>(scheduler->issue(intent));
}

} // namespace

bool LiveSessionView::pad_sale_allowed(const sim::EntityId child, const bool single_step) const {
    ui::TacticalIntent pending; pending.verb = ui::TacticalVerb::pad_sell; pending.units = {child};
    if (command_pending(pending)) return false;
    const auto* instance = snapshot_index_.instance(child);
    if (instance == nullptr || !battle_frame_.latest || local_economy() == nullptr) return false;
    const auto parents = battle_frame_.latest->pads();
    const auto parent = std::find_if(parents.begin(), parents.end(),
        [child](const auto& pad) { return pad.state.constructed == child; });
    return tactical::pad_sale_permission(player_, instance->owner, economy_.pad_sale(instance->type_id) != nullptr,
        parent != parents.end() ? &parent->state : nullptr, single_step);
}

bool LiveSessionView::sell_pad_structure(const sim::EntityId child, const bool single_step) {
    if (options_.view_only) return false; // #8182: a watched battle issues no order
    if (!pad_sale_allowed(child, single_step)) return false;
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::pad_sell;
    intent.units = {child};
    intent.origin = ui::CommandOrigin::world_click;
    return issue_economy(command_sink(), intent);
}

bool LiveSessionView::special_fire(const sim::EntityId source, const sim::EntityId target) {
    if (phase_ != Phase::running || options_.view_only || (controller_policy_enabled() && !can_control(source))) return false;
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::special_fire;
    intent.units = {source};
    intent.target = target;
    return issue_economy(command_sink(), intent);
}

bool LiveSessionView::superweapon_request(const sim::EntityId unit, const sim::tactical::TswStage stage) {
    if (phase_ != Phase::running || options_.view_only || (controller_policy_enabled() && !can_control(unit))) return false;
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::tactical_superweapon;
    intent.units = {unit};
    intent.tsw_stage = stage;
    intent.origin = ui::CommandOrigin::hud_button;
    if (command_pending(intent)) return false; // the same click is already waiting for its tick
    return issue_economy(command_sink(), intent);
}

bool LiveSessionView::hardpoint_repair_allowed(const sim::EntityId station, const std::uint32_t hardpoint) const {
    if (land_content_) return false; // Land has no paid hardpoint repair command, even for a host with a menu.
    ui::TacticalIntent pending; pending.verb = ui::TacticalVerb::repair_hardpoint; pending.units = {station}; pending.hardpoint = hardpoint;
    if (command_pending(pending)) return false;
    const auto* instance = snapshot_index_.instance(station);
    if (!instance || !instance->durability || !local_economy()) return false;
    // WSL-40/USL-03: ordinary own selection or allied community-station selection.
    // Repair adds no second owner gate after that admission (debug build EUS-01).
    if (instance->owner != player_) {
        const auto type = presentation_types_.find(instance->type_id);
        if (type == presentation_types_.end() || !type->second->station_community_property
            || !is_ally_of_local(instance->owner)) return false;
    }
    if (std::none_of(economy_.menus.begin(), economy_.menus.end(),
        [&](const tactical::StationMenu& menu) { return menu.station == instance->type_id; })) return false;
    if (hardpoint >= instance->durability->hardpoints.size()) return false;
    const auto& slot = instance->durability->hardpoints[hardpoint];
    // HR-05 recovery: automatic healing can fill a disabled slot before paid repair completes it.
    return slot.max_health.raw() > 0 && slot.health.raw() > 0 && (slot.health < slot.max_health || !slot.enabled)
        && std::find(slot.repairing_players.begin(), slot.repairing_players.end(), player_) == slot.repairing_players.end();
}

bool LiveSessionView::repair_hardpoint(const sim::EntityId station, const std::uint32_t hardpoint) {
    if (options_.view_only) return false; // #8182: a watched battle issues no order
    if (!hardpoint_repair_allowed(station, hardpoint)) return false;
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::repair_hardpoint;
    intent.units = {station};
    intent.hardpoint = hardpoint;
    intent.origin = ui::CommandOrigin::world_click;
    return issue_economy(command_sink(), intent);
}

bool LiveSessionView::buy(const sim::EntityId station, const tactical::TypeId type) {
    if (options_.view_only) return false; // #8182: a watched battle issues no order
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::buy;
    if (const auto latest = battle_frame_.latest) {
        const auto pad = std::find_if(latest->pads().begin(), latest->pads().end(),
            [station](const tactical::PadView& view) { return view.entity == station; });
        if (pad != latest->pads().end()) {
            const auto* instance = snapshot_index_.instance(station);
            const auto* profile = instance != nullptr ? economy_.pads.point(instance->type_id) : nullptr;
            // WBP-33: capturable producers use the ordinary queue, not pad construction.
            if (profile != nullptr && profile->build_pad) intent.verb = ui::TacticalVerb::pad_build;
        }
    }
    const auto* instance = snapshot_index_.instance(station);
    if (instance != nullptr && mobile_builder(instance->type_id)) intent.verb = ui::TacticalVerb::pad_build;
    const auto* menu = instance ? producer_menu(*instance) : nullptr;
    const auto* option = menu ? menu->find(type) : nullptr;
    const auto* ledger = local_economy();
    // PU-15: a queued purchase billed as it builds needs no credits up front; a pad does.
    const bool billed_later = economy_.pay_as_you_go && intent.verb == ui::TacticalVerb::buy;
    if (!option || !ledger || (!billed_later && ledger->credits < option->price)
        || !build_menu_state(*option, intent.verb == ui::TacticalVerb::buy ? station : sim::invalid_entity_id).enabled
        || (intent.verb == ui::TacticalVerb::buy && ledger->queues[static_cast<std::size_t>(option->queue)].size() >= economy_.max_queue)) {
        ++economy_requests_.refused; return false;
    }
    intent.units = {station};
    intent.type = type;
    intent.origin = ui::CommandOrigin::hud_button;
    const bool issued = issue_economy(command_sink(), intent);
    ++(issued ? economy_requests_.buys : economy_requests_.refused);
    return issued;
}

bool LiveSessionView::cancel_build(const tactical::BuildQueue queue, const std::uint64_t entry_id) {
    if (options_.view_only) return false; // #8182: a watched battle issues no order
    if (entry_id == 0) { ++economy_requests_.refused; return false; }
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::cancel;
    intent.queue = queue;
    intent.queue_entry_id = entry_id;
    intent.origin = ui::CommandOrigin::hud_button;
    const bool issued = issue_economy(command_sink(), intent);
    ++(issued ? economy_requests_.cancels : economy_requests_.refused);
    return issued;
}

sim::math::Fixed LiveSessionView::reinforcement_facing() const noexcept {
    const auto* player = economy_.player(player_);
    return deployment_facing_.value_or(player ? player->reinforcement_yaw : sim::math::Fixed{});
}

bool LiveSessionView::rotate_reinforcement(const double detents) {
    if (options_.view_only) return false; // #8182: a watched battle issues no order
    if (!reinforcement_allowed() || !std::isfinite(detents) || detents == 0.0) return false;
    constexpr double degrees_per_detent = 15.0; // WR-X01: owner-requested project constant
    const auto step = scene::fixed_from_binary32(static_cast<float>(std::fmod(detents * degrees_per_detent, 360.0)));
    if (!step) return false;
    return ui::rotate_placement(options_.land, reinforcement_facing(), step.value(), deployment_facing_, preview_checked_tick_);
}

bool LiveSessionView::reinforce(const tactical::TypeId type, const sim::math::Vec3& point) {
    if (options_.view_only) return false; // #8182: a watched battle issues no order
    // #7190: on land the simulation alone admits a company (cap, then the whole company at the point); a drop it refuses comes
    // back as an order-rejected event with its own reason, which the reinforcement pane shows. So only the pool entry is
    // checked here, and the command carries the click whatever the preview said.
    if (land_terrain() != nullptr) {
        const auto* pooled = local_economy();
        if (!reinforcement_allowed() || pooled == nullptr
            || std::find(pooled->pool.begin(), pooled->pool.end(), type) == pooled->pool.end()) {
            ++economy_requests_.refused;
            return false;
        }
    } else {
        // WR-15: drop checks placement before room. #10000: the preview keeps its last real verdict while the simulation is
        // busy, so only one waiting query on this single event decides the drop (never a kept preview verdict, never a
        // per-frame wait); the command independently rechecks state.
        const bool valid = reinforcement_allowed() && ui::placement_drop(preview_verdict_, [&] {
            return session_ && session_->reinforcement_point_wait(player_, type, point, deployment_facing_);
        });
        if (!valid || !reinforcement_room(type)) {
            ++economy_requests_.refused;
            return false;
        }
    }
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::reinforce;
    intent.type = type;
    intent.destination = point;
    intent.reinforcement_facing = deployment_facing_;
    // WGM-48: grouped type slots still deploy an existing reserve, never a new
    // type-only purchase. Pending commands claim distinct published identities.
    const auto* ledger = local_economy();
    const auto* reserve = economy_.campaign ? campaign_reserve(type) : nullptr;
    if (reserve) intent.reinforcement_token = reserve->token;
    // Ordinary network skirmish admits the first pooled unit of a type; persistent
    // reserve identities require the campaign route's separate authorization.
    if (!economy_.campaign && !options_.lan && ledger) for (std::size_t index = 0; index < ledger->pool.size() && index < ledger->pool_tokens.size(); ++index) {
        if (ledger->pool[index] != type || ledger->pool_tokens[index] == 0) continue;
        const auto token = ledger->pool_tokens[index];
        intent.reinforcement_token = token;
        break;
    }
    if (economy_.campaign && intent.reinforcement_token == 0) {
        ++economy_requests_.refused;
        return false;
    }
    intent.origin = ui::CommandOrigin::world_click;
    const bool issued = issue_economy(command_sink(), intent);
    ++(issued ? economy_requests_.reinforcements : economy_requests_.refused);
    if (issued) {
        reinforcement_feedback(ReinforcementFeedback::Kind::enroute, type);
    }
    return issued;
}

void LiveSessionView::reinforcement_feedback(const ReinforcementFeedback::Kind kind, const tactical::TypeId type) {
    // WR-07/11/16: local presentation gestures/submissions, separate from authoritative arrival.
    if (reinforcement_allowed()) reinforcement_feedback_.push_back({kind, type});
}

std::vector<tactical::ReserveView> LiveSessionView::campaign_reinforcement_pool() const {
    const auto* ledger = local_economy();
    return ledger ? ledger->reserves : std::vector<tactical::ReserveView>{};
}

const tactical::ReserveView* LiveSessionView::campaign_reserve(const tactical::TypeId type) const noexcept {
    const auto* ledger = local_economy();
    if (!ledger) return nullptr;
    for (const auto& row : ledger->reserves) {
        if (row.type != type || !row.token || row.restricted || (deployment_token_ && row.token != deployment_token_)
            || ledger->population > ledger->population_cap
            || row.population > ledger->population_cap - ledger->population) continue;
        return &row;
    }
    return nullptr;
}

bool LiveSessionView::select_campaign_reinforcement(const std::uint64_t token) {
    if (options_.view_only) return false; // #8182: a watched battle issues no order
    deployment_token_ = token;
    const auto* ledger = local_economy();
    if (!economy_.campaign || !ledger || !token) return false;
    for (const auto& row : ledger->reserves) if (row.token == token) return campaign_reserve(row.type) != nullptr;
    return false;
}

std::uint32_t LiveSessionView::population_of(const tactical::TypeId type) const noexcept {
    if (economy_.campaign) for (const auto& [id, population] : economy_.campaign_population)
        if (id == type) return population;
    for (const auto& menu : economy_.menus) {
        if (const auto* option = menu.find(type)) return option->population;
    }
    return 0U;
}

std::vector<tactical::TypeId> LiveSessionView::reinforcement_pool() const {
    const auto* ledger = local_economy();
    return ledger ? ledger->pool : std::vector<tactical::TypeId>{};
}

std::vector<LiveSessionView::LandDeployRing> LiveSessionView::land_deploy_rings() const {
    std::vector<LandDeployRing> rings;
    const auto& latest = battle_frame_.latest;
    if (!land_content_ || !latest) return rings;
    const auto& rules = land_content_->land.reinforcement;
    if (!rules.enabled || !rules.use_points) return rings;
    const auto scale = static_cast<double>(sim::math::Fixed::scale);
    for (const auto& instance : latest->instances()) {
        const auto* point = rules.point(instance.type_id);
        if (point == nullptr || point->enabling_radius.raw() <= 0 || !is_ally_of_local(instance.owner)) continue;
        rings.push_back({static_cast<double>(instance.fixed_transform.rows[0][3].raw()) / scale,
            static_cast<double>(instance.fixed_transform.rows[1][3].raw()) / scale,
            static_cast<double>(point->enabling_radius.raw()) / scale, instance.type_id});
    }
    return rings;
}

std::vector<std::pair<tactical::TypeId, std::string>> LiveSessionView::land_deploy_types() const {
    std::vector<std::pair<tactical::TypeId, std::string>> types;
    if (!land_content_) return types;
    for (const auto& point : land_content_->land.reinforcement.points)
        types.emplace_back(point.type, std::string(unit_type_name(point.type)));
    return types;
}

bool LiveSessionView::local_player_retreating() const {
    const auto& latest = battle_frame_.latest;
    if (!latest) return false;
    const auto views = latest->retreat_views();
    return std::any_of(views.begin(), views.end(), [this](const tactical::RetreatView& view) {
        return view.state.phase != tactical::RetreatPhase::idle && view.state.player == player_;
    });
}

std::size_t LiveSessionView::pending_reinforcements() const {
    const auto rows = scheduler_ ? scheduler_->reservations() : std::vector<ui::PendingCommand>{};
    return static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(),
        [](const auto& row) { return row.intent.verb == ui::TacticalVerb::reinforce; }));
}

bool LiveSessionView::reinforcement_allowed() const {
    const auto* ledger = local_economy();
    if (!setup_ || outcome_ || ledger == nullptr || ledger->reinforcement_blocked) return false; // WST-43: story block
    const auto found = std::find_if(setup_->players.begin(), setup_->players.end(), [this](const tactical::Player& player) {
        return player.player_id == player_;
    });
    return found != setup_->players.end() && (found->flags & tactical::player_flag_commandable) != 0;
}

bool LiveSessionView::reinforcement_room(const tactical::TypeId type) const {
    const auto* ledger = local_economy();
    if (ledger == nullptr) return false;
    if (economy_.campaign) return campaign_reserve(type) != nullptr;
    const std::uint64_t population = ledger->population;
    if (std::find(ledger->pool.begin(), ledger->pool.end(), type) == ledger->pool.end()) return false;
    const std::uint32_t added = population_of(type);
    return population <= ledger->population_cap && added <= ledger->population_cap - population
        && (economy_.campaign || std::any_of(economy_.menus.begin(), economy_.menus.end(),
            [type](const auto& menu) { return menu.find(type) != nullptr; }));
}

void LiveSessionView::placement_preview(const std::optional<tactical::TypeId> type,
    const std::optional<sim::math::Vec3> point) {
    if (!type) deployment_token_ = 0;
    // #10000: a frame the simulation cannot answer keeps the last real verdict (retail has no unanswered frame); the
    // question is asked again every frame, and the drawn state is false only for a real invalid answer.
    if (ui::placement_frame(preview_verdict_, preview_checked_tick_, preview_type_, preview_point_, type, point,
            type && point && reinforcement_allowed(), [&] { return session_->completed_tick(); },
            [&] { return session_->reinforcement_point(player_, *type, *point, deployment_facing_); }))
        ++preview_queries_;
}

std::string LiveSessionView::player_faction(const tactical::PlayerId player) const {
    if (start_) {
        for (const battle::StartPlayer& candidate : start_->players) {
            if (candidate.player.player_id == player) return candidate.faction;
        }
        return {};
    }
    // Replays retain faction IDs rather than lobby names; all owners need arrival audio.
    if (!setup_) return {};
    for (const auto& candidate : setup_->players) {
        if (candidate.player_id == player) return battle::faction_name(faction_names_, candidate.faction_id);
    }
    return {};
}

std::optional<tactical::TeamId> LiveSessionView::team_of(const tactical::PlayerId player) const {
    const auto found = team_of_player_.find(player);
    if (found == team_of_player_.end()) return std::nullopt;
    return found->second;
}

std::string LiveSessionView::local_faction() const {
    return player_faction(player_);
}

} // namespace eawr::presentation::godot_backend
