#include "eawr/battle/start.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/load_profile.hpp"
#include "live_session_view.hpp"
#include "eawr/presentation/ui/pads.hpp"

#include "shutdown_trace.hpp"
#include "frame_timer.hpp"
#include "container_memory.hpp"
#include "owner_census.hpp"

#include "eawr/platform/live_ai.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables.hpp"

#include "viewer_degradation.hpp"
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
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "live_session_internal.hpp"
#include "viewer_log_path.hpp"

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
using namespace live_session_detail;

std::vector<std::uint8_t> LiveSessionView::finished_replay_bytes(std::string& error) {
    const auto lan = lan_view();
    const bool ended = (battle_end_ && battle_end_->ended_frame)
        || (multiplayer() && lan.phase == LanPhase::ended && lan.victory.has_value());
    if (!session_ || !ended || session_->failure()) {
        error = "There is no finished battle recording to save.";
        return {};
    }
    const auto final = session_->frame().latest;
    if (!final || !final->outcome() || session_->completed_tick() < final->outcome()->end_tick) {
        error = "The battle has not reached its recording end tick.";
        return {};
    }
    // record() requires the worker to be joined. The end screen is already holding the
    // completed tick; stopping here adds no command or presentation state (UI-C2).
    auto bytes = platform::serialize_finished_replay(*session_);
    if (!bytes) { error = core::format_diagnostic(bytes.error()); return {}; }
    error.clear();
    return std::move(bytes).value();
}

std::vector<std::uint8_t> LiveSessionView::finished_session_replay_bytes(std::string& error) {
    if (!options_.lan) { error.clear(); return {}; }
    // The main recording callback joins the worker before the companion is read.
    session_->stop();
    auto bytes = options_.lan->record_pause_replay();
    if (!bytes) { error = core::format_diagnostic(bytes.error()); return {}; }
    error.clear(); return std::move(bytes).value();
}

void LiveSessionView::save_failure_replay() {
    if (failure_replay_tried_ || !session_ || !session_->failure()) return;
    failure_replay_tried_ = true;
    const auto failure = session_->failure();
    // A failed session leaves its degradation summary beside the failure replay (the host teardown rewrites it later and
    // prints the log line; a crash after this point still leaves this file).
    publish_viewer_degradation_summary(core::degradation::Ended::failed, false);
    const bool connection_loss = failure && lan_connection_loss(failure->code);
    // A connection loss records only executed input, never the held/future tick.
    const tactical::TacticalReplay replay = connection_loss ? session_->record() : session_->failure_record();
    auto bytes = tactical::write_replay(replay);
    if (!bytes) {
        failure_replay_error_ = core::format_diagnostic(bytes.error());
        return;
    }
    // Beside godot.log: Godot's file log setting, user://logs/godot.log by default.
    auto* settings = godot::ProjectSettings::get_singleton();
    const godot::String log = settings->get_setting("debug/file_logging/log_path", godot::String("user://logs/godot.log"));
    const godot::CharString global = settings->globalize_path(log).utf8();
    const std::filesystem::path directory =
        ViewerPath{std::string(global.get_data(), static_cast<std::size_t>(global.length()))}.native().parent_path();
    const auto seconds = static_cast<std::int64_t>(godot::Time::get_singleton()->get_unix_time_from_system());
    // Concurrent lanes may fail at the same second and tick. Include the process
    // and monotonic time so even a shared custom log directory keeps both replays.
    const auto process = godot::OS::get_singleton()->get_process_id();
    const auto usec = godot::Time::get_singleton()->get_ticks_usec();
    const std::filesystem::path path = directory
        / ("eawr-live-failure-" + std::to_string(seconds) + "-pid" + std::to_string(process)
           + "-usec" + std::to_string(usec) + "-tick" + std::to_string(replay.final_tick_count) + ".eawr-replay");
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    // Each final file appears only after its complete temporary file closes.
    // Publish the companion first; the final replay is the pair's commit marker.
    const auto publish = [](const std::filesystem::path& target, std::string_view data) {
        auto temporary = target; temporary += ".tmp";
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(data.data(), static_cast<std::streamsize>(data.size()));
        output.flush(); output.close();
        std::error_code publish_error;
        if (output) std::filesystem::rename(temporary, target, publish_error);
        if (output && !publish_error) return true;
        std::filesystem::remove(temporary, publish_error);
        return false;
    };
    auto reason_path = path; reason_path += ".connection-loss.json";
    const auto build = json(core::build_identity());
    bool saved = true;
    if (failure) {
        auto diagnostic_path = path; diagnostic_path += ".failure.json";
        const auto comparison = options_.lan ? options_.lan->view().setup_difference : std::string{};
        const auto diagnostic = "{\"code\":" + json(failure->code) + ",\"message\":" + json(failure->message)
            + ",\"setup_difference\":" + json(comparison) + ",\"build\":" + build + "}\n";
        saved = publish(diagnostic_path, diagnostic);
    }
    if (connection_loss) {
        std::ostringstream reason;
        reason << "{\"end_reason\":\"connection-loss\",\"winner\":null,\"completed_tick\":" << replay.final_tick_count
            << ",\"local_player\":" << player_ << ",\"code\":" << json(failure->code)
            << ",\"reason\":" << json(failure->message)
            << ",\"peer\":" << json(options_.lan ? options_.lan->view().peer_name : std::string{})
            << ",\"build\":" << build << "}\n";
        saved = publish(reason_path, reason.str()) && saved;
    }
    if (saved) saved = publish(path, std::string_view(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
    if (!saved) {
        if (connection_loss) std::filesystem::remove(reason_path, error);
        failure_replay_error_ = "could not write " + ViewerPath::utf8(path);
        godot::UtilityFunctions::printerr(viewer_log_text("live session: " + failure_replay_error_));
        return;
    }
    failure_replay_ = ViewerPath::utf8(path);
    godot::UtilityFunctions::print("live session: the failure replay is ", viewer_log_path(failure_replay_));
}

std::vector<platform::LiveTickCost> LiveSessionView::tick_costs_after(const std::uint64_t after) const {
    return session_ ? session_->tick_costs_after(after) : std::vector<platform::LiveTickCost>{};
}

std::shared_ptr<const tactical::TacticalSnapshot> LiveSessionView::snapshot_at(const std::uint64_t tick) const {
    return session_ ? session_->snapshot_at(tick) : nullptr;
}

std::shared_ptr<const sim::tactical::LandOverlayData> LiveSessionView::land_overlay() const {
    return session_ ? session_->land_overlay() : nullptr;
}

std::shared_ptr<const tactical::CollisionOverlayData> LiveSessionView::collision_overlay(
    const tactical::CollisionOverlayFilter filter, const std::optional<std::uint64_t> drawn_tick) const {
    return session_ ? session_->collision_overlay(filter, drawn_tick) : nullptr;
}

std::shared_ptr<const tactical::LandNavOverlayData> LiveSessionView::land_nav_overlay(const tactical::LandNavLayer layer,
    const std::optional<std::uint64_t> drawn_revision) const {
    return session_ ? session_->land_nav_overlay(layer, drawn_revision) : nullptr;
}

std::optional<tactical::LandNavLayer> LiveSessionView::land_nav_layer(const sim::EntityId object) const {
    return session_ ? session_->land_nav_layer(object) : std::nullopt;
}

bool LiveSessionView::follow_land_nav_layer(const std::span<const sim::EntityId> selection, const bool wait,
    std::optional<tactical::LandNavLayer>& layer) const {
    return !session_ || session_->follow_land_nav_layer(selection, wait, layer);
}

platform::LiveSession::SnapshotHistory LiveSessionView::history_copy() const {
    return session_ ? session_->history_copy() : platform::LiveSession::SnapshotHistory{};
}

std::string LiveSessionView::slotless_report_rows() const {
    // #3957: live units that found no launch slot (squadron containers draw nothing by design).
    std::string rows;
    for (const auto& [key, entities] : slotless_hits_) {
        std::string name = "?";
        bool container = false;
        if (tables_) for (const auto& type : tables_->units) if (battle::type_id(type.id) == key.second) {
            name = type.id;
            container = type.kind == units::UnitKind::squadron && !type.members.empty();
        }
        if (container) continue;
        rows += (rows.empty() ? "" : ", ") + std::string("{\"owner\": ") + std::to_string(key.first)
            + ", \"type\": " + json(name) + ", \"units\": " + std::to_string(entities.size()) + "}";
    }
    return rows;
}

namespace {

// FNV-1a over 64-bit words: the draw digests are for equality between two runs of one build, not for security.
class DrawHash final {
public:
    void add(const std::uint64_t value) noexcept {
        for (unsigned shift = 0; shift < 64; shift += 8) {
            state_ = (state_ ^ ((value >> shift) & 0xFFU)) * 1099511628211ULL;
        }
    }
    void add(const std::int64_t value) noexcept { add(static_cast<std::uint64_t>(value)); }
    void add(const std::string_view text) noexcept {
        add(static_cast<std::uint64_t>(text.size()));
        for (const char letter : text) state_ = (state_ ^ static_cast<unsigned char>(letter)) * 1099511628211ULL;
    }
    [[nodiscard]] std::uint64_t value() const noexcept { return state_; }

private:
    std::uint64_t state_{14695981039346656037ULL};
};

[[nodiscard]] std::string hex16(const std::uint64_t value) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(value));
    return text;
}

[[nodiscard]] std::int64_t hundredths(const double value) noexcept { return std::llround(value * 100.0); }

} // namespace

void LiveSessionView::record_draw_digest(const std::vector<BattleScene::LivePose>& drawn,
                                       const std::vector<BattleScene::LiveClipPose>& clips, const std::uint64_t tick) {
    if (options_.hashes_path.empty() || draw_digest_rows_.size() >= 1U << 20) return;
    DrawHash visible_hash;
    for (const VisibleUnit& unit : visible_) {
        visible_hash.add(static_cast<std::uint64_t>(unit.entity));
        visible_hash.add(static_cast<std::uint64_t>(unit.ship));
        visible_hash.add(static_cast<std::uint64_t>(unit.type));
        visible_hash.add(static_cast<std::uint64_t>(unit.owner));
        visible_hash.add(static_cast<std::uint64_t>(unit.own) | static_cast<std::uint64_t>(unit.hostile) << 1U
                         | static_cast<std::uint64_t>(unit.neutral) << 2U);
        for (const double axis : unit.position) visible_hash.add(hundredths(axis));
        visible_hash.add(hundredths(unit.yaw));
    }
    DrawHash drawn_hash;
    for (const BattleScene::LivePose& pose : drawn) {
        drawn_hash.add(static_cast<std::uint64_t>(pose.ship));
        drawn_hash.add(static_cast<std::uint64_t>(pose.entity));
        for (const auto& value : {pose.position.x, pose.position.y, pose.position.z, pose.yaw_degrees, pose.roll_degrees,
                                  pose.pitch_degrees}) {
            drawn_hash.add(value.raw());
        }
        drawn_hash.add(static_cast<std::uint64_t>(pose.hardpoints.size()));
        for (const auto state : pose.hardpoints) drawn_hash.add(static_cast<std::uint64_t>(state));
        drawn_hash.add(static_cast<std::uint64_t>(pose.defend_active) | static_cast<std::uint64_t>(pose.stealth_active) << 1U
                       | static_cast<std::uint64_t>(pose.blast_charging) << 2U | static_cast<std::uint64_t>(pose.blast_charged) << 3U
                       | static_cast<std::uint64_t>(pose.turret.has_value()) << 4U);
        // Appended only for a raised dome, so that every other scene keeps its digest.
        if (pose.dome_upgraded) drawn_hash.add(static_cast<std::uint64_t>(*pose.dome_upgraded) | 2U);
        if (pose.turret) {
            drawn_hash.add(pose.turret->yaw.raw());
            drawn_hash.add(pose.turret->pitch.raw());
            drawn_hash.add(static_cast<std::uint64_t>(pose.turret->xy_only) | static_cast<std::uint64_t>(pose.turret->barrel) << 1U);
        }
        // Keep old scenes' digest bytes; append only when a manual pose is drawn.
        for (const auto& turret : pose.hardpoint_turrets) {
            drawn_hash.add(static_cast<std::uint64_t>(turret.hardpoint));
            drawn_hash.add(turret.angles.yaw.raw());
            drawn_hash.add(turret.angles.pitch.raw());
        }
    }
    drawn_hash.add(static_cast<std::uint64_t>(clips.size()));
    for (const BattleScene::LiveClipPose& clip : clips) {
        drawn_hash.add(static_cast<std::uint64_t>(clip.ship));
        drawn_hash.add(clip.position.position);
        drawn_hash.add(static_cast<std::uint64_t>(clip.position.subdivisions));
        drawn_hash.add(hundredths(static_cast<double>(clip.blend_from)));
        drawn_hash.add(static_cast<std::uint64_t>(clip.alternate));
        if (clip.power_type) drawn_hash.add(static_cast<std::uint64_t>(*clip.power_type));
        if (clip.land_type) {
            drawn_hash.add(static_cast<std::uint64_t>(*clip.land_type));
            drawn_hash.add(static_cast<std::uint64_t>(clip.outgoing_land_type.has_value()));
            if (clip.outgoing_land_type) {
                drawn_hash.add(static_cast<std::uint64_t>(*clip.outgoing_land_type));
                drawn_hash.add(clip.outgoing_position.position);
                drawn_hash.add(static_cast<std::uint64_t>(clip.outgoing_position.subdivisions));
                drawn_hash.add(hundredths(static_cast<double>(clip.land_blend)));
            }
            // Keep old scenes' digest bytes; append only while a firing layer plays.
            if (clip.land_layer) {
                drawn_hash.add(static_cast<std::uint64_t>(*clip.land_layer));
                drawn_hash.add(clip.layer_position.position);
                drawn_hash.add(static_cast<std::uint64_t>(clip.layer_position.subdivisions));
            }
        }
    }
    const DrawDigestRow row{frames_, tick, std::llround(presented_tick_ * 1000.0), visible_.size(), drawn.size(),
                            visible_hash.value(), drawn_hash.value()};
    if (!draw_digest_rows_.empty() && draw_digest_rows_.back().tick == tick) draw_digest_rows_.back() = row;
    else draw_digest_rows_.push_back(row);
}

std::string LiveSessionView::draw_digest_report() const {
    std::string rows;
    for (const DrawDigestRow& row : draw_digest_rows_) {
        rows += (rows.empty() ? "" : ", ") + std::string("[") + std::to_string(row.tick)
            + ", " + std::to_string(row.visible) + ", " + std::to_string(row.drawn)
            + ", \"" + hex16(row.visible_digest) + "\", \"" + hex16(row.drawn_digest) + "\", "
            + std::to_string(row.frame) + ", " + std::to_string(row.presented_milli) + "]";
    }
    // The slot plan as it stands at the end: the composed slots, the launch slots and which entity took which.
    DrawHash placed;
    for (const auto& ship : placed_ships_) {
        placed.add(std::string_view{ship.object_id});
        placed.add(static_cast<std::uint64_t>(ship.live_entity));
        placed.add(ship.team_colour ? static_cast<std::uint64_t>((ship.team_colour->at(0) << 16U) | (ship.team_colour->at(1) << 8U)
                                                                 | ship.team_colour->at(2)) + 1U : 0U);
        placed.add(static_cast<std::uint64_t>(ship.death_clone) | static_cast<std::uint64_t>(ship.breakoff) << 1U
                   | static_cast<std::uint64_t>(ship.launch_slot) << 2U | static_cast<std::uint64_t>(ship.placement_preview) << 3U
                   | static_cast<std::uint64_t>(ship.projectile_slot) << 4U | static_cast<std::uint64_t>(ship.beacon_model) << 5U
                   | static_cast<std::uint64_t>(ship.ability_proxy_owner) << 6U | static_cast<std::uint64_t>(ship.construction) << 7U);
    }
    DrawHash slots;
    for (const LaunchSlot& slot : launch_slots_) {
        slots.add(static_cast<std::uint64_t>(slot.type));
        slots.add(static_cast<std::uint64_t>(slot.ship));
        slots.add(static_cast<std::uint64_t>(slot.bound));
        slots.add(static_cast<std::uint64_t>(slot.required_station));
        slots.add(static_cast<std::uint64_t>(slot.station_owner));
    }
    DrawHash start_slots;
    for (const auto& [entity, ship] : ship_of_entity_) {
        start_slots.add(static_cast<std::uint64_t>(entity));
        start_slots.add(static_cast<std::uint64_t>(ship));
    }
    DrawHash launched;
    for (const auto& [entity, ship] : launched_ship_of_entity_) {
        launched.add(static_cast<std::uint64_t>(entity));
        launched.add(static_cast<std::uint64_t>(ship));
    }
    DrawHash arrivals;
    for (const auto& [entity, row] : arrivals_) {
        arrivals.add(static_cast<std::uint64_t>(entity));
        arrivals.add(static_cast<std::uint64_t>(row.owner));
        arrivals.add(static_cast<std::uint64_t>(row.type));
        arrivals.add(row.first_tick);
        arrivals.add(row.visible_tick);
        arrivals.add(row.landed_tick);
        arrivals.add(hundredths(row.facing_yaw));
    }
    DrawHash slotless;
    for (const auto& [key, entities] : slotless_hits_) {
        slotless.add(static_cast<std::uint64_t>(key.first));
        slotless.add(static_cast<std::uint64_t>(key.second));
        for (const sim::EntityId entity : entities) slotless.add(static_cast<std::uint64_t>(entity));
    }
    return std::string("{\"ticks\": [") + rows + "], \"plan\": {\"placed_ships\": [" + std::to_string(placed_ships_.size())
        + ", \"" + hex16(placed.value()) + "\"], \"launch_slots\": [" + std::to_string(launch_slots_.size()) + ", \""
        + hex16(slots.value()) + "\"], \"start_slots\": [" + std::to_string(ship_of_entity_.size()) + ", \""
        + hex16(start_slots.value()) + "\"], \"launched_slots\": [" + std::to_string(launched_ship_of_entity_.size()) + ", \""
        + hex16(launched.value()) + "\"], \"arrivals\": [" + std::to_string(arrivals_.size()) + ", \"" + hex16(arrivals.value())
        + "\"], \"slotless\": [" + std::to_string(slotless_hits_.size()) + ", \"" + hex16(slotless.value())
        + "\"], \"slots_released\": " + std::to_string(slots_released_) + "}}";
}

void LiveSessionView::write_report(std::ostream& output) const {
    output << "  \"live_session\": {";
    write_report_identity(output);
    write_report_carrier_riders(output);
    write_report_results(output);
    write_report_intentional_quits(output);
    write_report_beacons(output);
    write_report_runtime(output);
    write_report_slots(output);
    write_report_squadrons(output);
    write_report_frame_progress_and_visibility(output);
    write_report_fog(output);
    write_report_battle_start(output);
    write_report_time_controls(output);
    write_report_light_effects(output);
    write_report_visibility_blends(output);
    write_report_own_units(output);
    write_report_object_turrets(output);
    write_report_launch_colours(output);
    write_report_hostile_units(output);
    write_report_orders(output);
    write_report_first_hits(output);
    write_report_rejected_orders(output);
    write_report_ai(output);
    write_report_ability_effects(output);
    write_report_pads(output);
    write_report_economy(output);
    write_report_placement_preview(output);
    write_report_arrivals(output);
    write_report_death_clones(output);
    write_report_spin_away(output);
    write_report_event_gaps(output);
    write_report_final_state(output);
    write_report_battle_end(output);
    write_report_status(output);
    if (!memory_capacity_report_.empty()) output << ",\"memory_capacity\":" << memory_capacity_report_;
    if (!memory_capacity_600_report_.empty()) output << ",\"memory_capacity_tick_600\":" << memory_capacity_600_report_;
    if (!memory_capacity_post_load_report_.empty()) output << ",\"memory_capacity_post_load\":" << memory_capacity_post_load_report_;
    output << "},\n";
}

void LiveSessionView::write_report_identity(std::ostream& output) const {
    output << "\"fixture\": " << json(options_.fixture)
           << ", \"victory_condition\": " << json(tactical::to_string(victory_.condition))
           << ", \"phase\": " << json(phase_ == Phase::loading ? "loading" : phase_ == Phase::ready ? "ready"
                : phase_ == Phase::running ? "running" : phase_ == Phase::quitting ? "quitting"
                : phase_ == Phase::results ? "results" : "returning")
           << ", \"ready_tick\": " << (ready_tick_ ? std::to_string(*ready_tick_) : "null")
           << ", \"begin_tick\": " << (begin_tick_ ? std::to_string(*begin_tick_) : "null")
           << ", \"begin_frame\": " << (begin_frame_ ? std::to_string(*begin_frame_) : "null");
}

void LiveSessionView::write_report_carrier_riders(std::ostream& output) const {
    output << ", \"carrier_riders\": [" << [&] {
                std::string rows;
                if (battle_frame_.latest) for (const auto& instance : battle_frame_.latest->instances()) {
                    const auto named = [&](const tactical::TypeId type) {
                        if (tables_) for (const auto& row : tables_->units) if (battle::type_id(row.id) == type) return row.id;
                        return std::string{};
                    };
                    const auto* type = tables_ ? tables_->find(named(instance.type_id)) : nullptr;
                    const auto range = type ? units::sensor_range(*type) : std::nullopt;
                    const auto append = [&](auto&& self, const auto& contained) -> void {
                        for (const auto& rider : contained) {
                            rows += (rows.empty() ? "" : ", ") + std::string("{\"carrier\": ") + std::to_string(instance.entity_id)
                                + ", \"carrier_type\": " + json(named(instance.type_id)) + ", \"rider\": " + std::to_string(rider.entity_id)
                                + ", \"type\": " + json(named(rider.type_id)) + ", \"base_reveal_raw\": "
                                + (range ? std::to_string(range->raw()) : "null") + ", \"reveal_raw\": "
                                + (instance.reveal_range ? std::to_string(instance.reveal_range->raw()) : "null") + "}";
                            self(self, rider.members);
                        }
                    };
                    append(append, instance.contained);
                }
                return rows;
              }() << "]";
}

void LiveSessionView::write_report_results(std::ostream& output) const {
    output << ", \"results\": {\"elapsed_milliseconds\": " << results_.elapsed_milliseconds
           << ", \"time\": " << json(ui::battle_time_text(results_.elapsed_milliseconds))
           << ", \"picture\": " << json(results_.picture)
           << ", \"scoring_pumps\": " << (scoring_ ? scoring_->pumps() : 0U)
           << ", \"scoring_diagnostic\": " << json(results_.scoring_diagnostic)
           << ", \"sides\": [" << [&] {
                  std::string sides;
                  for (std::size_t side = 0; side < results_.losses.size(); ++side) {
                      std::string rows;
                      for (const auto& row : results_.losses[side]) {
                          rows += (rows.empty() ? "" : ", ") + std::string("{\"type\": ") + std::to_string(row.type)
                              + ", \"name\": " + json(row.name) + ", \"count\": " + std::to_string(row.count) + "}";
                      }
                      std::string statistics;
                      std::string heroes;
                      for (const auto& row : results_.heroes[side]) {
                          heroes += (heroes.empty() ? "" : ", ") + std::string("{\"type\": ") + std::to_string(row.type)
                              + ", \"name\": " + json(row.name) + ", \"count\": " + std::to_string(row.count) + "}";
                      }
                      for (const auto& [control, value] : results_.statistics[side])
                          statistics += (statistics.empty() ? "" : ", ") + json(control) + ": " + json(value);
                      sides += (sides.empty() ? "" : ", ") + std::string("{\"total\": ") + std::to_string(results_.totals[side])
                          + ", \"score_cost\": " + std::to_string(results_.score_cost[side])
                          + ", \"combat_power\": " + std::to_string(results_.combat_power[side])
                          + ", \"losses\": [" + rows + "], \"heroes\": [" + heroes + "], \"statistics\": {" + statistics + "}}";
                  }
                  return sides;
              }() << "]}";
}

void LiveSessionView::write_report_intentional_quits(std::ostream& output) const {
    output << ", \"intentional_quits\": [" << [&] {
                  std::string rows;
                  if (battle_frame_.latest) for (const auto& quit : battle_frame_.latest->quits()) {
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"player\": ") + std::to_string(quit.player)
                          + ", \"tick\": " + std::to_string(quit.tick) + "}";
                  }
                  return rows;
              }() << "]";
}

void LiveSessionView::write_report_beacons(std::ostream& output) const {
    output << ", \"beacons\": [" << [&] {
                  std::string rows;
                  for (const auto& beacon : visible_beacons())
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"player\": ") + std::to_string(beacon.player)
                          + ", \"type\": " + json(beacon_type(beacon.type))
                          + ", \"placed_tick\": " + std::to_string(beacon.placed_tick)
                          + ", \"expires_tick\": " + std::to_string(beacon.expires_tick)
                          + ", \"sequence\": " + std::to_string(beacon.sequence)
                          + ", \"position\": [" + std::to_string(beacon.position.x.raw()) + ", "
                          + std::to_string(beacon.position.y.raw()) + ", " + std::to_string(beacon.position.z.raw()) + "]}";
                  return rows;
              }() << "]";
}

void LiveSessionView::write_report_runtime(std::ostream& output) const {
    output << ", \"replay\": " << json(ViewerPath::utf8(options_.replay_input))
           << ", \"reveal\": " << (options_.reveal ? "true" : "false")
           << ", \"pacing\": " << json(options_.real_time ? "real_time" : "driven")
           << ", \"workers\": " << (session_ ? session_->worker_count() : 0U)
           << ", \"local_player\": " << player_
           << ", \"multiplayer\": " << (multiplayer() ? "true" : "false")
           << ", \"cheats_allowed_line\": " << (cheats_allowed_line() ? "true" : "false") // DC-7 #8374
           << ", \"debug_id\": {\"live\": " << (debug_ids_live() ? "true" : "false") << ", \"line\": " << json(debug_id_line_)
           << ", \"copies\": " << debug_id_copies_ << ", \"copied\": " << json(debug_id_copied_) << "}" // #10014
           << ", \"lan_message\": " << json(multiplayer() ? lan_message(lan_view()) : std::string{})
           << ", \"lan_input_delay\": " << (multiplayer() ? lan_view().input_delay : 0)
           << ", \"lan_desync\": " << (multiplayer() && lan_view().desync_tick ? "true" : "false")
           // #4444 (RC-07/RC-08): what the drawn retreat flight did, for the GPU proof.
           << ", \"retreat_flight\": {\"ships\": " << retreat_flight_report_.ships_max
           << ", \"max_distance\": " << retreat_flight_report_.distance_max
           << ", \"min_opacity\": " << retreat_flight_report_.opacity_min
           << ", \"jumps\": " << retreat_flight_report_.jumps
           << ", \"brightened\": " << retreat_flight_report_.brightened_max
           << ", \"last_frame\": " << retreat_flight_report_.frame_max << "}";
}

void LiveSessionView::write_report_slots(std::ostream& output) const {
    output << ", \"units\": " << ship_of_entity_.size()
           << ", \"launch_slots\": " << launch_slots_.size()
           << ", \"launched_drawn\": " << launched_ship_of_entity_.size()
           << ", \"slots_released\": " << slots_released_
           << ", \"slot_identity\": {\"shadow_held\": " << shadow_held_ << ", \"shadow_peak\": " << shadow_peak_
           << ", \"real_peak\": " << real_peak_ << ", \"fallbacks\": " << identity_fallbacks_
           << ", \"undrawn_fallbacks\": " << identity_undrawn_ << ", \"both_undrawn\": " << identity_both_undrawn_
           << ", \"entries\": " << slot_identity_of_entity_.size() << "}"
           << ", \"slots_grown\": " << arrival_slots_.grown
           << ", \"launch_read_bytes\": " << arrival_slots_.launch_read_bytes
           << ", \"preload_fallbacks\": " << preload_fallbacks()
           << ", \"campaign_warm\": {\"requested\": " << arrival_slots_.warm_requested
           << ", \"admitted\": " << arrival_slots_.warm_admitted
           << ", \"complete\": " << (arrival_slots_.warm_complete ? "true" : "false")
           << ", \"probe_available\": " << (arrival_slots_.warm_probe_available ? "true" : "false")
           << ", \"admission_policy\": " << json(arrival_slots_.warm_budget_off ? "off"
               : arrival_slots_.warm_probe_available ? "device" : "unknown_existing_only")
           << ", \"available_bytes\": " << arrival_slots_.warm_available_bytes
           << ", \"estimated_additional_bytes\": " << arrival_slots_.warm_estimated_bytes
           << ", \"resident_proxy_bytes\": " << arrival_slots_.warm_resident_bytes
           << ", \"load_ms\": " << arrival_slots_.warm_ms
           << ", \"driver_overhead_known\": false}"
           << ", \"hangar_warm\": {\"planned\": " << arrival_slots_.hangar_planned
           << ", \"recipes\": " << arrival_slots_.hangar_recipes
           << ", \"copies\": " << arrival_slots_.hangar_copies
           << ", \"skipped\": " << arrival_slots_.hangar_skipped
           << ", \"late\": " << arrival_slots_.hangar_late
           << ", \"proxy_bytes\": " << arrival_slots_.hangar_proxy_bytes
           << ", \"recipe_read_bytes_on_main\": " << arrival_slots_.hangar_recipe_bytes
           << ", \"main_ms_total\": " << arrival_slots_.hangar_total_ms
           << ", \"main_ms_worst_frame\": " << arrival_slots_.hangar_worst_ms
           << ", \"ahead\": {\"textures_planned\": " << arrival_slots_.hangar_ahead.planned
           << ", \"textures_decoded\": " << arrival_slots_.hangar_ahead.decoded
           << ", \"textures_unplanned\": " << arrival_slots_.hangar_ahead.unplanned
           << ", \"held_bytes_peak\": " << arrival_slots_.hangar_ahead.held_bytes_peak
           << ", \"preflight_ms\": " << arrival_slots_.hangar_ahead.preflight_ms << "}}"
           << ", \"undrawn_entities\": " << arrival_slots_.undrawn.size()
           << ", \"slot_growth_failure\": " << (arrival_slots_.failure.empty() ? "null" : json(arrival_slots_.failure))
           << ", \"slotless\": [" << slotless_report_rows() << "]";
}

void LiveSessionView::write_report_squadrons(std::ostream& output) const {
    output << ", \"squadrons\": [" << [&] {
                  // #518: every registered squadron, the setup's and the launched, as first seen.
                  std::string rows;
                  for (const auto& [container, squadron] : squadrons_) {
                      std::string members;
                      for (const sim::EntityId member : squadron.members) {
                          members += (members.empty() ? "" : ", ") + std::to_string(member);
                      }
                      // The owner from the newest snapshot that still holds the container, else 0.
                      tactical::PlayerId owner{};
                      if (battle_frame_.latest) {
                          for (const tactical::TacticalInstance& instance : battle_frame_.latest->instances()) {
                              if (instance.entity_id == container) owner = instance.owner;
                          }
                      }
                        const bool launched = squadron_launched(container);
                      // #614: how many of its craft have an S-foil clip pair, and how many hold the foils locked.
                      std::size_t foil_craft = 0;
                      std::size_t foils_locked = 0;
                      for (const sim::EntityId member : squadron.members) {
                          if (const auto foil = sfoils_.find(member); foil != sfoils_.end()) {
                              ++foil_craft;
                              foils_locked += foil->second.on ? 1U : 0U;
                          }
                      }
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"container\": ") + std::to_string(container)
                          + ", \"sfoil_craft\": " + std::to_string(foil_craft)
                          + ", \"sfoils_locked\": " + std::to_string(foils_locked)
                          + ", \"owner\": " + std::to_string(owner) + ", \"launched\": " + (launched ? "true" : "false")
                          + ", \"seen_tick\": " + std::to_string(squadron_seen_.at(container))
                          + ", \"members\": [" + members + "]}";
                  }
                  return rows;
              }() << "]"
           // #6931: every unit the newest snapshot carries as a garrison unit (the bracket flag's source).
           << ", \"garrison_units\": [" << [&] {
                  std::string rows;
                  if (battle_frame_.latest) {
                      for (const tactical::TacticalInstance& instance : battle_frame_.latest->instances()) {
                          if (!instance.garrison_unit) continue;
                          rows += (rows.empty() ? "" : ", ") + std::string("{\"entity\": ") + std::to_string(instance.entity_id)
                              + ", \"owner\": " + std::to_string(instance.owner)
                              + ", \"squadron_member\": " + (squadron_of_.contains(instance.entity_id) ? "true" : "false")
                              + ", \"squadron_container\": " + (squadrons_.contains(instance.entity_id) ? "true" : "false")
                              + ", \"arriving\": " + (instance.arrival.has_value() ? "true" : "false") + "}";
                      }
                  }
                  return rows;
              }() << "]";
}

void LiveSessionView::write_report_frame_progress_and_visibility(std::ostream& output) const {
    output << ", \"session_records\": " << session_records_.size()
           << ", \"frames\": " << frames_
           << ", \"presented_tick\": " << presented_tick_
           << ", \"latest_tick\": " << latest_tick_
           << ", \"stall\": " << (options_.stall ? "{\"tick\": "
                                                     + (options_.stall->start ? std::string("\"start\"")
                                                                              : std::to_string(options_.stall->tick))
                                                     + ", \"ticks\": " + std::to_string(options_.stall->ticks) + "}"
                                                 : std::string("null"))
           << ", \"visible_units\": " << visible_units_
           << ", \"hidden_units\": " << hidden_units_
           << ", \"unfogged_map_props\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& unit : start_->units) {
                      const auto entity = unit.state.entity_id;
                      if (!std::binary_search(unfogged_map_props_.begin(), unfogged_map_props_.end(), entity)) continue;
                      const auto contacts = battle_frame_.latest ? battle_frame_.latest->visible_entities(player_)
                          : std::vector<sim::EntityId>{};
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"entity\": ") + std::to_string(entity)
                          + ", \"type\": " + json(unit.type)
                          + ", \"sensor_visible\": " + (std::binary_search(contacts.begin(), contacts.end(), entity) ? "true" : "false")
                          + ", \"opacity\": " + std::to_string(fade_.opacity(entity).value_or(0)) + "}";
                  }
                  return rows;
              }() << "]";
}

void LiveSessionView::write_report_fog(std::ostream& output) const {
    output << ", \"fading_units\": " << fading_units_
           << ", \"occlusion_silhouettes\": {\"types\": " << silhouette_types_.size() << ", \"ships\": " << silhouette_sent_.size()
           << ", \"shown\": " << std::count_if(silhouette_sent_.begin(), silhouette_sent_.end(), [](const auto& sent) { return sent.second.shown; })
           << ", \"shown_units\": [" << [&] {
                  std::string units;
                  for (const auto& [ship, sent] : silhouette_sent_)
                      if (sent.shown) units += (units.empty() ? "" : ", ") + std::to_string(sent.entity);
                  return units;
              }() << "]"
           << ", \"scenery\": " << silhouette_gate_.scenery_count() << ", \"segments\": " << silhouette_gate_.segments() << "}"
           << ", \"fog_ghost_pieces\": " << fog_ghost_instances_.size()
           << ", \"fog_ghost_log\": [" << [&] {
                  std::string rows;
                  for (const auto& row : fog_ghost_rows_) rows += (rows.empty() ? "" : ", ") + row;
                  return rows;
              }() << "]"
           << ", \"fading\": ["
           << [&] {
                  std::string rows;
                  for (const sim::EntityId entity : fade_.drawn()) {
                      const auto opacity = fade_.opacity(entity);
                      if (!opacity) continue;
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"entity\": ") + std::to_string(entity)
                          + ", \"opacity\": " + std::to_string(*opacity) + "}";
                  }
                  return rows;
              }()
           << "]"
           << ", \"fading_log\": [" << [&] {
                  std::string rows;
                  for (const std::string& row : fading_log_rows_) rows += (rows.empty() ? "" : ", ") + row;
                  return rows;
              }() << "]";
}

void LiveSessionView::write_report_battle_start(std::ostream& output) const {
    output << ", \"scripted_inputs\": " << options_.inputs.size()
           << ", \"start_map\": " << json(start_ ? start_->map : "")
           << ", \"start_map_sha256\": " << json(start_ ? start_->map_sha256 : "")
           << ", \"start_removed\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& removed : start_->removed) {
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"record\": ") + std::to_string(removed.record)
                          + ", \"type\": " + json(removed.type) + "}";
                  }
                  return rows;
              }() << "]"
           << ", \"start_props\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& prop : start_->props) {
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"record\": ") + std::to_string(prop.record)
                          + ", \"type\": " + json(prop.type) + ", \"replaces\": " + std::to_string(prop.replaces)
                          + ", \"x\": " + std::to_string(static_cast<double>(prop.position.x.raw()) / static_cast<double>(sim::math::Fixed::scale)) + ", \"y\": " + std::to_string(static_cast<double>(prop.position.y.raw()) / static_cast<double>(sim::math::Fixed::scale))
                          + ", \"z\": " + std::to_string(static_cast<double>(prop.position.z.raw()) / static_cast<double>(sim::math::Fixed::scale)) + "}";
                  }
                  return rows;
              }() << "]"
           << ", \"match_policy\": {\"heroes\": " << (start_ && start_->match.allow_heroes ? "true" : "false")
           << ", \"superweapons\": " << (start_ && start_->match.allow_superweapons ? "true" : "false")
           << ", \"free_starting_units\": " << (start_ && start_->match.free_starting_units ? "true" : "false") << "}"
           << ", \"free_starting_forces\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& unit : start_->units) {
                      if (unit.role != battle::UnitRole::free_unit) continue;
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"player\": ") + std::to_string(unit.state.owner)
                          + ", \"type\": " + json(unit.type) + "}";
                  }
                  return rows;
              }() << "]"
           << ", \"start_slots\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& player : start_->players) {
                      if (!player.lobby) continue;
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"slot\": ")
                          + std::to_string(player.player.player_id) + ", \"faction\": " + json(player.faction)
                          + ", \"team\": " + std::to_string(player.player.team_id)
                          + ", \"human\": " + (player.human ? "true" : "false") + "}";
                  }
                  return rows;
              }() << "]"
           << ", \"start_seed\": " << (setup_ ? setup_->seed : 0)
           << ", \"start_colours\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& player : start_->players) {
                      if (!player.lobby || !player.colour) continue;
                      const auto& rgb = player.colour->rgb;
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"player\": ")
                          + std::to_string(player.player.player_id) + ", \"constant\": " + json(player.colour->constant)
                          + ", \"rgb\": [" + std::to_string(rgb[0]) + ", " + std::to_string(rgb[1]) + ", " + std::to_string(rgb[2]) + "]}";
                  }
                  return rows;
              }() << "]"
           << ", \"gc_colour_seats\": [" << [&] {
                  std::string rows;
                  for (const auto& seat : options_.colour_seats) {
                      const auto colour = gc_side_colours_.seats.find(seat.seat_id);
                      // #8822/#8872: "side" is the BATTLE side (the player the seat's active binding fights for, in the policy the
                      // colour table was built from), never the lobby side; "view_side" is this viewer's own side, so a
                      // per-viewer look check reads the colours of the seats with side == view_side.
                      const auto battle_side = gc_table_policy_ ? ui::battle_side_of(*gc_table_policy_, seat.seat_id) : 0U;
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"seat\": ")
                          + std::to_string(seat.seat_id.value) + ", \"player\": " + std::to_string(seat.player)
                          + ", \"side\": " + std::to_string(battle_side)
                          + ", \"lobby_side\": " + std::to_string(seat.human_side_id)
                          + ", \"view_side\": " + std::to_string(gc_view_side_)
                          + ", \"has_colour\": " + (colour == gc_side_colours_.seats.end() ? "false" : "true")
                          + ", \"rgb\": " + (colour == gc_side_colours_.seats.end() ? std::string("null")
                              : "[" + std::to_string(colour->second[0]) + ", " + std::to_string(colour->second[1]) + ", "
                                  + std::to_string(colour->second[2]) + "]") + "}";
                  }
                  return rows;
              }() << "]"
           << ", \"colours_before_toggle\": [" << gc_colours_before_toggle_ << "]"
           << ", \"rendered_colours\": [" << [&] {
                  std::string rows;
                  for (const auto& ship : placed_ships_) {
                      if (!ship.live_entity || !ship.team_colour) continue;
                      const auto found = owner_of_entity_.find(ship.live_entity);
                      const auto owner = found == owner_of_entity_.end() ? 0U : found->second;
                      sim::SeatId controller{};
                      if (battle_frame_.latest) for (const auto& instance : battle_frame_.latest->instances())
                          if (instance.entity_id == ship.live_entity) { controller = instance.controller_seat; break; }
                      const auto& rgb = *ship.team_colour;
                      // WGT-120: neutral owners use type/faction colour even in skirmish.
                      const char* source = model_uses_player_colour(owner) ? "lobby"
                          : type_no_colorization_.contains(ship.object_id) ? "type" : "faction";
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"entity\": ")
                          + std::to_string(ship.live_entity) + ", \"player\": " + std::to_string(owner)
                          + ", \"controller_seat\": " + std::to_string(controller.value)
                          + ", \"type\": " + json(ship.object_id) + ", \"source\": " + json(source)
                          + ", \"rgb\": [" + std::to_string(rgb[0]) + ", " + std::to_string(rgb[1]) + ", " + std::to_string(rgb[2]) + "]}";
                  }
                  return rows;
              }() << "]"
           << ", \"start_markers\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& marker : start_->markers) {
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"record\": ") + std::to_string(marker.record)
                          + ", \"player\": " + std::to_string(marker.player) + ", \"use\": " + json(battle::to_string(marker.use))
                          + ", \"position\": [" + std::to_string(to_float(marker.position.x)) + ", "
                          + std::to_string(to_float(marker.position.y)) + ", " + std::to_string(to_float(marker.position.z)) + "]}";
                  }
                  return rows;
              }() << "]"
           << ", \"start_fleet\": [" << [&] {
                  std::string rows;
                  if (start_) for (const auto& unit : start_->units) {
                      if (unit.role != battle::UnitRole::fleet && unit.role != battle::UnitRole::free_unit) continue;
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"entity\": ") + std::to_string(unit.state.entity_id)
                          + ", \"player\": " + std::to_string(unit.state.owner) + ", \"record\": " + std::to_string(unit.record)
                          + ", \"type\": " + json(unit.type) + ", \"position\": [" + std::to_string(to_float(unit.state.position.x))
                          + ", " + std::to_string(to_float(unit.state.position.y)) + ", "
                          + std::to_string(to_float(unit.state.position.z)) + "]}";
                  }
                  return rows;
              }() << "]"
           << ", \"ai_flag_ignored\": " << (ai_flag_ignored_ ? "true" : "false");
}

void LiveSessionView::write_report_time_controls(std::ostream& output) const {
    output << ", \"time\": {\"speed_step\": " << time_.speed_step() << ", \"state\": "
           << json(time_.ended() ? std::string("ended") : std::string(ui::to_string(time_.state())))
           << ", \"target_rate\": " << time_.target_rate() << ", \"track\": ["
           << [&] {
                  std::string rows;
                  for (const ui::TimeChange& change : time_.track()) {
                      rows += (rows.empty() ? "" : ", ") + std::string("{\"tick\": ") + std::to_string(change.tick)
                          + ", \"state\": " + json(ui::to_string(change.state)) + ", \"ticks_per_second\": "
                          + std::to_string(change.target_rate) + ", \"cause\": " + json(change.cause) + "}";
                  }
                  return rows;
              }()
           << "]}";
}

void LiveSessionView::write_report_light_effects(std::ostream& output) const {
    output << ", \"clone_light_samples\": " << clone_light_samples_;
    output << ", \"healing_light_samples\": [";
    bool first_healing_light = true;
    for (const auto& row : healing_light_samples_) {
        output << (first_healing_light ? "" : ",") << "{\"entity\":" << row.entity << ",\"frame\":" << row.frame
            << ",\"birth\":" << row.birth << ",\"linear\":" << (row.kind == light_effect::Kind::linear_pulse ? "true" : "false")
            << ",\"two_way\":" << (row.kind == light_effect::Kind::two_way_pulse ? "true" : "false")
            << ",\"pulses\":" << row.pulses << ",\"scale\":[" << row.scale[0] << ',' << row.scale[1] << ',' << row.scale[2] << "]}";
        first_healing_light = false;
    }
    output << ']';
    output << ", \"defend\": " << (options_.defend ? "true" : "false")
           << ", \"shield_flash\": " << (options_.shield_flash ? "true" : "false")
           << ", \"shield_flashes\": " << shield_flashes_
           << ", \"self_destruct_pulses\": " << self_destruct_pulses_
           << ", \"self_destruct_cancels\": " << self_destruct_cancels_
           << ", \"self_destruct_light_samples\": " << self_destruct_light_samples_
           << ", \"max_self_destruct_light_red\": " << max_self_destruct_light_red_
           << ", \"shield_flash_samples\": " << shield_flash_samples_
           << ", \"shield_flash_duration\": " << shield_flash_constants_.duration
           << ", \"order_flashes\": " << order_flashes_started_
           << ", \"order_flash_samples\": " << order_flash_samples_
           << ", \"max_order_flash_multiplier\": " << max_order_flash_multiplier_
           << ", \"order_flash_drawn\": [" << [&] {
                  std::ostringstream rows;
                  for (const sim::EntityId entity : order_flash_drawn_) rows << (rows.tellp() > 0 ? ", " : "") << entity;
                  return rows.str();
              }() << "], \"shield_flash_drawn\": [" << [&] {
                  std::ostringstream rows;
                  for (const auto& [entity, tick] : shield_flash_drawn_)
                      rows << (rows.tellp() > 0 ? ", " : "") << '[' << entity << ", " << tick << ']';
                  return rows.str();
              }() << "]"
           << ", \"uploaded_light_scale_samples\": " << uploaded_light_scale_samples_.size()
           << ", \"uploaded_light_scales\": [" << [&] {
                  std::ostringstream samples;
                  for (std::size_t index = 0; index < uploaded_light_scale_samples_.size(); ++index) {
                      const auto& sample = uploaded_light_scale_samples_[index];
                      samples << (index ? "," : "") << "{\"piece\": " << sample.piece << ", \"requested\": [" << sample.requested[0]
                              << ',' << sample.requested[1] << ',' << sample.requested[2] << "], \"uploaded\": [" << sample.uploaded[0]
                              << ',' << sample.uploaded[1] << ',' << sample.uploaded[2] << "]}";
                  }
                  return samples.str();
              }() << "]"
           << ", \"order_flash_level\": " << order_flash_constants_.level
           << ", \"order_flash_pulse_seconds\": " << order_flash_constants_.pulse_seconds
           << ", \"max_shield_flash_scale\": [" << max_shield_flash_scale_[0] << ','
           << max_shield_flash_scale_[1] << ',' << max_shield_flash_scale_[2] << ']';
}

void LiveSessionView::write_report_visibility_blends(std::ostream& output) const {
    output << ", \"stealth_blends\": [" << [&] {
                  std::ostringstream rows;
                  bool first = true;
                  for (const auto& [id, blend] : stealth_blends_) {
                      rows << (first ? "" : ", ") << "{\"entity\": " << id << ", \"blend\": " << blend.value();
                      if (battle_frame_.latest) {
                          const auto instances = battle_frame_.latest->instances();
                          const auto instance = std::lower_bound(instances.begin(), instances.end(), id,
                              [](const auto& unit, const sim::EntityId entity) { return unit.entity_id < entity; });
                          if (instance != instances.end() && instance->entity_id == id) {
                              rows << ", \"stealth_on\": " << (instance->stealth_on ? "true" : "false")
                                   << ", \"stealth_invisible\": " << (instance->stealth_invisible ? "true" : "false");
                          }
                      }
                      rows << "}";
                      first = false;
                  }
                  return rows.str();
              }() << "]"
           << ", \"nebula_blends\": [" << [&] {
                  std::ostringstream rows;
                  bool first = true;
                  for (const auto& [id, blend] : nebula_blends_) {
                      rows << (first ? "" : ", ") << "{\"entity\": " << id << ", \"blend\": " << blend.value() << "}";
                      first = false;
                  }
                  return rows.str();
              }() << "]"
           << ", \"nebula_blend_missing_ticks\": " << nebula_blend_missing_ticks_;
}

void LiveSessionView::write_report_own_units(std::ostream& output) const {
    output << ", \"own_units\": [";
    bool first_unit = true;
    for (const VisibleUnit& unit : visible_) {
        if (!unit.own) continue;
        output << (first_unit ? "" : ", ") << "{\"entity\": " << unit.entity << ", \"position\": [" << unit.position[0]
               << ", " << unit.position[1] << ", " << unit.position[2] << "], \"yaw\": " << unit.yaw
               << ", \"model_slot\": " << unit.ship << "}";
        first_unit = false;
    }
    output << "]";
}

void LiveSessionView::write_report_object_turrets(std::ostream& output) const {
    // Land snapshots also contain opponents outside the presented view. A visible
    // gun can retain a target that has since left sight.
    const auto shown = [&](const sim::EntityId entity) {
        if (!options_.land) return true;
        const auto row = std::lower_bound(visible_.begin(), visible_.end(), entity,
            [](const VisibleUnit& unit, const sim::EntityId id) { return unit.entity < id; });
        return row != visible_.end() && row->entity == entity && !snapshot_index_.is_script_hidden(entity);
    };
    const auto target = [&](const sim::EntityId id) { return shown(id) ? id : sim::invalid_entity_id; };
    output << ", \"object_turrets\": [";
    bool first_turret = true;
    if (ability_snapshot_) for (const auto& instance : ability_snapshot_->instances()) {
        if (!instance.object_turret || !shown(instance.entity_id)) continue;
        const auto& turret = *instance.object_turret;
        output << (first_turret ? "" : ", ") << "{\"entity\": " << instance.entity_id
               << ", \"target\": " << target(turret.target)
               << ", \"yaw\": " << static_cast<double>(turret.yaw.raw()) / sim::math::Fixed::scale
               << ", \"desired_yaw\": " << static_cast<double>(turret.desired_yaw.raw()) / sim::math::Fixed::scale
               << ", \"ready\": " << (turret.ready ? "true" : "false") << "}";
        first_turret = false;
    }
    output << "]";
    output << ", \"manual_turrets\": [";
    bool first_manual = true;
    if (ability_snapshot_) for (const auto& instance : ability_snapshot_->instances()) {
        for (const auto& turret : instance.manual_weapons) {
            if (!shown(instance.entity_id)) continue;
            output << (first_manual ? "" : ", ") << "{\"entity\": " << instance.entity_id
                   << ", \"hardpoint\": " << turret.hardpoint << ", \"target\": " << target(turret.target)
                   << ", \"yaw\": " << static_cast<double>(turret.yaw.raw()) / sim::math::Fixed::scale
                   << ", \"pitch\": " << static_cast<double>(turret.pitch.raw()) / sim::math::Fixed::scale << "}";
            first_manual = false;
        }
    }
    output << "]";
    output << ", \"hardpoint_turrets\": [";
    bool first_hardpoint = true;
    if (ability_snapshot_) for (const auto& instance : ability_snapshot_->instances()) {
        for (const auto& turret : instance.hardpoint_turrets) {
            if (!shown(instance.entity_id)) continue;
            output << (first_hardpoint ? "" : ", ") << "{\"entity\": " << instance.entity_id
                   << ", \"hardpoint\": " << turret.hardpoint << ", \"last_fired_target\": " << target(turret.target)
                   << ", \"yaw\": " << static_cast<double>(turret.yaw.raw()) / sim::math::Fixed::scale
                   << ", \"pitch\": " << static_cast<double>(turret.pitch.raw()) / sim::math::Fixed::scale << "}";
            first_hardpoint = false;
        }
    }
    output << "]";
}

void LiveSessionView::write_report_launch_colours(std::ostream& output) const {
    output << ", \"drawn_launch_colours\": [";
    bool first_launch = true;
    for (const VisibleUnit& unit : visible_) {
        if (!launched_ship_of_entity_.contains(unit.entity)) continue;
        const auto& ship = placed_ships_[unit.ship];
        if (!ship.team_colour) continue;
        const auto& rgb = *ship.team_colour;
        output << (first_launch ? "" : ", ") << "{\"entity\": " << unit.entity
               << ", \"player\": " << unit.owner << ", \"type\": " << json(ship.object_id)
               << ", \"rgb\": [" << std::to_string(rgb[0]) << ", " << std::to_string(rgb[1]) << ", " << std::to_string(rgb[2]) << "]";
        const auto clone = death_clones_.find(unit.entity);
        if (clone != death_clones_.end() && placed_ships_[clone->second.ship].team_colour) {
            const auto& death_rgb = *placed_ships_[clone->second.ship].team_colour;
            output << ", \"death_rgb\": [" << std::to_string(death_rgb[0]) << ", " << std::to_string(death_rgb[1]) << ", " << std::to_string(death_rgb[2]) << "]";
        }
        output << "}";
        first_launch = false;
    }
    output << "]";
}

void LiveSessionView::write_report_hostile_units(std::ostream& output) const {
    output << ", \"hostile_units\": [";
    bool first_hostile = true;
    for (const VisibleUnit& unit : visible_) {
        if (!unit.hostile) continue;
        output << (first_hostile ? "" : ", ") << "{\"entity\": " << unit.entity << "}";
        first_hostile = false;
    }
    output << "]";
}

void LiveSessionView::write_report_orders(std::ostream& output) const {
    if (last_strike_)
        output << ", \"last_strike\": {\"tick\": " << last_strike_->tick << ", \"reason\": "
               << json(tactical::to_string(last_strike_->reason)) << "}";
    if (options_.land && battle_frame_.latest) {
        output << ", \"raised_shields\": [";
        bool first = true;
        for (const auto& shield : battle_frame_.latest->land_base_shields()) {
            if (shield.owner != player_ || !shield.up || shield.radius.raw() <= 0) continue;
            const auto scale = static_cast<double>(sim::math::Fixed::scale);
            output << (first ? "" : ", ") << "{\"entity\": " << shield.object << ", \"point\": ["
                   << static_cast<double>(shield.position.x.raw()) / scale << ", " << static_cast<double>(shield.position.y.raw()) / scale << ", "
                   << static_cast<double>(shield.position.z.raw()) / scale << "]}";
            first = false;
        }
        output << "]";
    }
    output << ", \"orders\": [";
    for (std::size_t index = 0; index < options_.orders.size(); ++index) {
        const ScheduledOrder& order = options_.orders[index];
        output << (index ? ", " : "") << "{\"tick\": " << order.tick << ", \"kind\": " << json(tactical::to_string(order.kind))
               << ", \"unit\": " << order.unit;
        if (order.kind == tactical::OrderKind::land_strike)
            output << ", \"strike\": " << json(order.strike == tactical::LandStrikeKind::bombardment ? "bombardment" : "bombing_run");
        if (order.purchase != ScheduledOrder::Purchase::none)
            output << ", \"purchase\": " << json(order.purchase == ScheduledOrder::Purchase::buy ? "buy" : "reinforce")
                   << ", \"type\": " << json(order.type_name);
        if (order.target != 0) output << ", \"target\": " << order.target;
        output << "}";
    }
    output << "]";
}

void LiveSessionView::write_report_first_hits(std::ostream& output) const {
    output << ", \"first_hits\": [";
    for (auto hit = first_hits_.begin(); hit != first_hits_.end(); ++hit) {
        output << (hit == first_hits_.begin() ? "" : ", ") << "{\"shooter\": " << hit->first.first
               << ", \"target\": " << hit->first.second << ", \"tick\": " << hit->second << "}";
    }
    output << "]";
}

void LiveSessionView::write_report_rejected_orders(std::ostream& output) const {
    output << ", \"rejected\": [";
    if (session_) {
        const auto rejected = session_->rejected_orders();
        for (std::size_t index = 0; index < rejected.size(); ++index) {
            output << (index ? ", " : "") << json(rejected[index].code + " " + rejected[index].message);
        }
    }
    output << "]";
}

void LiveSessionView::write_report_ai(std::ostream& output) const {
    output << ", \"ai\": ";
    if (session_ && ai_scripts_) {
        // #79: the FoC AI's players, Lua load and the calls it could not make.
        const auto report = session_->script_report();
        output << "{\"players\": [";
        for (std::size_t index = 0; index < ai_players_.size(); ++index) output << (index ? ", " : "") << ai_players_[index];
        output << "], \"ticks\": " << report.ticks << ", \"max_instructions\": " << report.max_instructions
               << ", \"total_instructions\": " << report.total_instructions << ", \"diagnostics\": [";
        for (std::size_t index = 0; index < report.diagnostics.size(); ++index) {
            output << (index ? ", " : "") << json(report.diagnostics[index]);
        }
        output << "]}";
    } else {
        output << "null";
    }
}

void LiveSessionView::write_report_ability_effects(std::ostream& output) const {
    output << ", \"unit_clips\": [";
    for (std::size_t index = 0; index < unit_clip_rows_.size(); ++index) output << (index ? ", " : "") << unit_clip_rows_[index];
    output << "], \"ion_shots\": {\"squadrons\": [";
    for (auto row = ion_shot_rows_.begin(); row != ion_shot_rows_.end(); ++row) {
        output << (row == ion_shot_rows_.begin() ? "" : ", ") << "{\"squadron\": " << row->first << ", \"switched_on\": "
               << row->second.switched_on << ", \"first_on\": " << row->second.first_on << ", \"last_on\": "
               << row->second.last_on << ", \"on\": " << (row->second.on ? "true" : "false") << "}";
    }
    output << "], \"stunned\": [";
    for (auto row = ion_stun_rows_.begin(); row != ion_stun_rows_.end(); ++row) {
        output << (row == ion_stun_rows_.begin() ? "" : ", ") << "{\"unit\": " << row->first << ", \"first\": "
               << row->second.first << ", \"max_frames\": " << row->second.max_frames << "}";
    }
    output << "]}, \"sfoil_switches\": " << sfoil_switches_ << ", \"laser_clip_poses\": " << laser_clip_poses_
           << ", \"laser_clip_poses_before_fire\": " << laser_clip_poses_before_fire_
           << ", \"ability_requests\": {\"issued\": "
           << abilities_.issued() << ", \"refused\": " << abilities_.refused() << "}";
}

void LiveSessionView::write_report_pads(std::ostream& output) const {
    // #530: the economy requests, the local player's economy at the last frame and the arrivals.
    output << ", \"pads\": [";
    if (const auto snapshot = battle_frame_.latest) {
        for (std::size_t index = 0; index < snapshot->pads().size(); ++index) {
            const auto& pad = snapshot->pads()[index];
            const auto instance = std::find_if(snapshot->instances().begin(), snapshot->instances().end(),
                [&](const auto& unit) { return unit.entity_id == pad.entity; });
            output << (index ? ", " : "") << "{\"entity\": " << pad.entity << ", \"owner\": "
                << (instance != snapshot->instances().end() ? instance->owner : 0) << ", \"target\": "
                << pad.state.target << ", \"progress_raw\": " << pad.state.progress.raw()
                << ", \"under_construction\": " << pad.state.under_construction
                << ", \"constructed\": " << pad.state.constructed;
            // #3150: the colour the pad's capture bar and model tint take for its capture target (WBP-52).
            if (instance != snapshot->instances().end()) {
                const bool neutralizing = instance->owner != economy_.pads.neutral;
                if (const auto rgb = model_colour_of_type(neutralizing ? instance->owner : pad.state.target, instance->type_id)) {
                    output << ", \"capture_rgb\": [" << int((*rgb)[0]) << ", " << int((*rgb)[1]) << ", " << int((*rgb)[2]) << "]";
                }
            }
            // #9390: the colour and fill the capture point's hologram was last given (absent until a capture began there).
            if (const auto fill = pad_hologram_fills_.find(pad.entity); fill != pad_hologram_fills_.end()) {
                if (const auto* tint = pad_tint(pad.entity))
                    output << ", \"hologram\": {\"rgb\": [" << (*tint)[0] << ", " << (*tint)[1] << ", " << (*tint)[2]
                        << "], \"fill\": " << fill->second << "}";
            }
            if (pad.construction) {
                output << ", \"start_frame\": " << pad.construction->start_frame
                    << ", \"finish_frame\": " << pad.construction->finish_frame
                    << ", \"build_progress\": " << ui::pad_time_progress(presented_tick_,
                        pad.construction->start_frame, pad.construction->finish_frame);
            }
            output << "}";
        }
    }
    output << "]";
}

void LiveSessionView::write_report_economy(std::ostream& output) const {
    output << ", \"economy_requests\": {\"buys\": " << economy_requests_.buys << ", \"cancels\": "
           << economy_requests_.cancels << ", \"reinforcements\": " << economy_requests_.reinforcements
           << ", \"refused\": " << economy_requests_.refused << "}, \"economy\": ";
    if (const tactical::EconomyView* view = local_economy()) {
        output << "{\"credits\": " << json(ui::credits_text(view->credits)) << ", \"population\": " << view->population
               << ", \"population_cap\": " << view->population_cap << ", \"queued\": ["
               << view->queues[0].size() << ", " << view->queues[1].size() << "], \"pool\": [";
        for (std::size_t index = 0; index < view->pool.size(); ++index) output << (index ? ", " : "") << view->pool[index];
        output << "], \"tech_level\": " << view->tech_level << ", \"completed\": [";
        for (std::size_t index = 0; index < view->completed.size(); ++index) {
            const auto& held = view->completed[index];
            output << (index ? ", " : "") << "{\"type\": " << held.type << ", \"station\": "
                   << held.station << ", \"object\": " << held.object << "}";
        }
        output << "]}";
    } else {
        output << "null";
    }
}

void LiveSessionView::write_report_placement_preview(std::ostream& output) const {
    output << ", \"placement_preview\": {\"frames\": " << preview_frames_ << ", \"queries\": "
           << preview_queries_ << ", \"samples\": [";
    for (std::size_t index = 0; index < preview_rows_.size(); ++index) output << (index ? ", " : "") << preview_rows_[index];
    output << "]}";
}

void LiveSessionView::write_report_arrivals(std::ostream& output) const {
    output << ", \"arrivals\": [";
    std::size_t arrival_index = 0;
    for (const auto& [entity, row] : arrivals_) {
        output << (arrival_index++ ? ", " : "") << "{\"unit\": " << entity << ", \"owner\": " << row.owner
               << ", \"type\": " << row.type << ", \"first_tick\": " << row.first_tick << ", \"visible_tick\": "
               << row.visible_tick << ", \"landed_tick\": " << row.landed_tick << ", \"facing_yaw\": " << row.facing_yaw << "}";
    }
    output << "]";
}

void LiveSessionView::write_report_death_clones(std::ostream& output) const {
    output << ", \"death_clones\": [";
    for (std::size_t index = 0; index < death_clone_rows_.size(); ++index) output << (index ? ", " : "") << death_clone_rows_[index];
    output << "], \"death_clones_shown\": [";
    for (std::size_t index = 0; index < active_clones_.size(); ++index) {
        output << (index ? ", " : "") << "{\"unit\": " << active_clones_[index].unit
               << ", \"death_tick\": " << active_clones_[index].death_tick << "}";
    }
    output << "], \"death_clones_retired\": [";
    for (std::size_t index = 0; index < retired_clone_rows_.size(); ++index) {
        output << (index ? ", " : "") << retired_clone_rows_[index];
    }
    output << "]";
}

void LiveSessionView::write_report_spin_away(std::ostream& output) const {
    output << ", \"spin_away\": {\"drawn_max\": " << spinning_drawn_max_ << ", \"ships_max\": " << spinning_ships_max_
           << ", \"spins\": [";
    bool first_spin = true;
    for (const auto& [unit, row] : spin_rows_) {
        output << (first_spin ? "" : ", ") << "{\"unit\": " << unit << ", \"started\": " << row.started
               << ", \"ended\": " << (row.ended ? std::to_string(*row.ended) : std::string("null")) << "}";
        first_spin = false;
    }
    output << "]}";
}

void LiveSessionView::write_report_event_gaps(std::ostream& output) const {
    output << ", \"event_gaps\": [";
    for (std::size_t index = 0; index < event_gap_rows_.size(); ++index) output << (index ? ", " : "") << event_gap_rows_[index];
    output << "]";
}

void LiveSessionView::write_report_final_state(std::ostream& output) const {
    if (!options_.hashes_path.empty()) output << ", \"draw_digest\": " << draw_digest_report();
    output << ", \"completed_ticks\": " << hashes_.size()
           << ", \"final_state_sha256\": " << json(hashes_.empty() ? "" : hashes_.back())
           << ", \"headless_hashes_equal\": " << (headless_equal_ ? (*headless_equal_ ? "true" : "false") : "null")
           << ", \"outcome\": ";
    if (outcome_) {
        // The local player's result: the winner's team won, every other lobby team lost.
        const auto team = team_of_player_.find(player_);
        const bool won = team != team_of_player_.end() && team->second == outcome_->winner_team;
        output << "{\"condition\": " << json(tactical::to_string(outcome_->condition)) << ", \"winner\": "
               << outcome_->winner << ", \"winner_team\": " << outcome_->winner_team << ", \"decided_tick\": "
               << outcome_->decided_tick << ", \"deciding_unit\": " << outcome_->deciding_unit
               << ", \"end_tick\": " << outcome_->end_tick << ", \"local_result\": " << json(won ? "victory" : "defeat")
               << "}";
    } else {
        output << "null";
    }
}

void LiveSessionView::write_report_battle_end(std::ostream& output) const {
    output << ", \"battle_end\": ";
    if (battle_end_) {
        output << "{\"message\": " << json(ui::battle_message_key(battle_end_->result))
               << ", \"title\": " << json(ui::battle_end_title_key(battle_end_->result))
               << ", \"decided_tick\": " << battle_end_->decided_tick << ", \"end_tick\": " << battle_end_->end_tick
               << ", \"shown_frame\": " << battle_end_->shown_frame << ", \"ended_frame\": "
               << (battle_end_->ended_frame ? std::to_string(*battle_end_->ended_frame) : std::string("null"))
               << ", \"halt_tick\": "
               << (session_ && session_->halt_tick() ? std::to_string(*session_->halt_tick()) : std::string("null"))
               << ", \"quit\": " << (quit_ ? "true" : "false") << "}";
    } else {
        output << "null";
    }
}

void LiveSessionView::write_report_status(std::ostream& output) const {
    output << ", \"status\": " << json(finish_status_)
           << ", \"error\": " << (simulation_error_.empty() ? std::string("null") : json(simulation_error_))
           << ", \"failure_replay\": " << (failure_replay_.empty() ? std::string("null") : json(failure_replay_));
    // #3989: the in-game menu's saves (written, refused) and the last one that ended.
    output << ", \"player_saves\": {\"running\": " << (save_status_.running ? "true" : "false")
           << ", \"written\": " << save_status_.written << ", \"failed\": " << save_status_.failed
           << ", \"last_name\": " << json(save_status_.last_name) << ", \"last_tick\": " << save_status_.last_tick
           << ", \"last_problem\": " << json(save_status_.last_problem) << "}";
}


} // namespace eawr::presentation::godot_backend
