#pragma once

#include "eawr/platform/live_session.hpp"

#include <functional>
#include <optional>
#include <span>
#include <utility>

namespace eawr::platform {

// ADR-019 / A2: the battle view reads one immutable feed and sends commands.
// An adapter may own a standalone live battle or borrow the game's retained child.
// Neither the view nor this contract exposes mutable simulation state.
class TacticalFeed {
public:
    struct AgreedPacing {
        bool paused{};
        std::uint32_t target_rate{}; // rate when unpaused
    };
    virtual ~TacticalFeed() = default;
    // Only a retained GC lockstep feed publishes this. Presentation observes the agreed clock;
    // its local loading/Begin/end phases must not control that clock. Solo and skirmish default off.
    [[nodiscard]] virtual std::optional<AgreedPacing> agreed_pacing() const { return {}; }
    using ExecutionObserver = std::function<void(std::uint64_t producer_sequence, std::uint64_t tactical_tick)>;
    // Notification after shared execution, outside owner locks; only local presentation consumes it.
    virtual void set_execution_observer(ExecutionObserver) {}
    virtual void submit(LiveOrder order) = 0;
    // Retained feeds use ordinary queued admission; standalone recovery can
    // refuse immediately while its replacement world is staged.
    virtual core::Result<void> try_submit(LiveOrder order) {
        submit(std::move(order)); return core::Result<void>::success();
    }
    [[nodiscard]] virtual std::optional<core::Diagnostic> submission_notice() const { return {}; }
    virtual void advance_to(std::uint64_t tick) = 0;
    virtual void set_paused(bool paused) = 0;
    [[nodiscard]] virtual bool paused() const = 0;
    virtual void set_target_rate(std::uint32_t rate) = 0;
    virtual void halt_at(std::uint64_t tick) = 0;
    [[nodiscard]] virtual std::optional<std::uint64_t> halt_tick() const = 0;
    [[nodiscard]] virtual bool wait_for(std::uint64_t tick, std::chrono::milliseconds timeout) const = 0;
    [[nodiscard]] virtual LiveFrame frame() const = 0;
    [[nodiscard]] virtual std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot_at(std::uint64_t tick) const = 0;
    // L1.2: the kept snapshots at one instant (one lock; ticks are unique, the order is the feed's own);
    // LiveSession::snapshot_in() answers over it like snapshot_at().
    [[nodiscard]] virtual LiveSession::SnapshotHistory history_copy() const = 0;
    // Debug overlay copy of the land movement state (null for feeds without a land world, or when the session is busy).
    [[nodiscard]] virtual std::shared_ptr<const sim::tactical::LandOverlayData> land_overlay() const { return nullptr; }
    // #12420: the collision and navmesh overlays' copies (LiveSession's contract: null when busy or unchanged).
    [[nodiscard]] virtual std::shared_ptr<const sim::tactical::CollisionOverlayData> collision_overlay(
        sim::tactical::CollisionOverlayFilter, std::optional<std::uint64_t>) const { return nullptr; }
    [[nodiscard]] virtual std::shared_ptr<const sim::tactical::LandNavOverlayData> land_nav_overlay(
        sim::tactical::LandNavLayer, std::optional<std::uint64_t>) const { return nullptr; }
    [[nodiscard]] virtual std::optional<sim::tactical::LandNavLayer> land_nav_layer(sim::EntityId) const { return {}; }
    [[nodiscard]] virtual bool follow_land_nav_layer(std::span<const sim::EntityId>, bool, std::optional<sim::tactical::LandNavLayer>&) const { return true; }
    [[nodiscard]] virtual std::optional<LiveLandMotion> land_motion() const { return {}; }
    [[nodiscard]] virtual std::vector<LiveLandMotion> land_motion_after(std::uint64_t) const { return {}; }
    virtual std::size_t land_motion_through(std::uint64_t, std::uint64_t, std::vector<LiveLandMotion>&,
        std::vector<sim::EntityId>* next_riders = nullptr) const {
        if (next_riders) next_riders->clear();
        return 0;
    }
    [[nodiscard]] virtual std::shared_ptr<const LiveFog> fog_at(std::uint64_t tick) const = 0;
    [[nodiscard]] virtual LiveEvents events_after(std::uint64_t after, std::uint64_t through) const = 0;
    [[nodiscard]] virtual std::vector<LiveTickCost> tick_costs_after(std::uint64_t after) const = 0;
    // #8058: the diagnostics feed of the simulation behind this view (null for a feed without its own session, such as a
    // borrowed campaign child battle: the owning galactic session's feed covers it).
    [[nodiscard]] virtual core::perf_diag::SimFeed* perf_feed() noexcept { return nullptr; }
    [[nodiscard]] virtual std::uint64_t completed_tick() const = 0;
    // DC-7 #8374: the executed debug commands from an ordinal on (a watched replay's per-cheat announcement); nullopt while the
    // simulation holds the world. Feeds without their own session have none.
    [[nodiscard]] virtual std::optional<std::vector<sim::tactical::DebugUseRecord>> debug_use_records(std::uint64_t) const { return std::vector<sim::tactical::DebugUseRecord>{}; }
    [[nodiscard]] virtual std::optional<core::Diagnostic> failure() const = 0;
    [[nodiscard]] virtual std::vector<core::Diagnostic> rejected_orders() const = 0;
    [[nodiscard]] virtual std::size_t worker_count() const noexcept = 0;
    // Unsupported borrowed feeds explicitly report an incomplete inventory.
    [[nodiscard]] virtual diagnostics::MemoryCapacity memory_capacity() const {
        diagnostics::MemoryCapacity result; result.complete = false; return result;
    }
    [[nodiscard]] virtual LiveScriptReport script_report() const = 0;
    [[nodiscard]] virtual std::vector<LiveSubObjectHideRequest> take_sub_object_hide_requests() { return {}; }
    // The tactical scripts' story camera, letterbox (legacy #6634), fade and environment requests since the last call, in script order.
    // A feed whose scripts the view cannot hear has none.
    [[nodiscard]] virtual std::vector<LiveStoryRequest> take_story_requests() { return {}; }
    [[nodiscard]] virtual std::vector<LiveStoryPresentationRequest> take_story_presentation_requests() { return {}; }
    [[nodiscard]] virtual std::vector<LivePresentationCall> take_presentation_calls() { return {}; }
    [[nodiscard]] virtual std::vector<LivePresentationCall> take_audio_calls() { return {}; }
    virtual std::uint64_t take_presentation_drops() { return 0; }
    virtual void stop() = 0;
    [[nodiscard]] virtual std::vector<std::string> tick_hashes() const = 0;
    [[nodiscard]] virtual sim::tactical::TacticalReplay record() const = 0;
    [[nodiscard]] virtual sim::tactical::TacticalReplay failure_record() const = 0;
    [[nodiscard]] virtual std::optional<bool> reinforcement_point(sim::tactical::PlayerId player,
        sim::tactical::TypeId type, const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing = {}) const = 0;
    // #10000: the same verdict, waiting for the simulation (the drop of a reinforcement, one event; never a per-frame call).
    // The default asks without waiting and counts no answer as refused; the feeds with a simulation thread wait.
    [[nodiscard]] virtual bool reinforcement_point_wait(sim::tactical::PlayerId player, sim::tactical::TypeId type,
        const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing = {}) const {
        return reinforcement_point(player, type, point, facing).value_or(false);
    }
    // WHE-40: counts and the snapshot they were read at, taken under one lock.
    [[nodiscard]] virtual LiveSession::ProductionView production_view(sim::tactical::PlayerId player,
        sim::tactical::TypeId type) const = 0;
    // Borrowed feeds install the seat's scheduler. A GC lockstep feed drains it as untimed local seat input,
    // before sealing; it is never an engine-side command source or a presentation-readiness barrier.
    virtual void command_source(std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> source) = 0;
    // #10201: a solo borrowed feed also polls `source` while the battle is paused: the reinforcement call-ins of the local
    // player (see LiveSession::Options::paused_command_source) run in the paused frame between two session ticks, and `done`
    // hears which ran and which the paused frame could not take (those are the source's again, for the next tick). Feeds
    // that do not pause locally (lockstep, standalone) ignore it.
    virtual void paused_command_source(std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)>,
        std::function<void(std::vector<sim::tactical::PlayerCommand> ran, std::vector<sim::tactical::PlayerCommand> declined)>) {}
    // Authored base types opt into the same durable attack journal as M2.
    virtual void configure_notifications(std::vector<sim::tactical::TypeId>) {}
    // #3989: a player's save of a standalone battle (LiveSession::request_save). False: this feed
    // cannot save (a borrowed campaign child saves with its campaign), and `sink` is never called.
    [[nodiscard]] virtual bool request_save(LiveSession::SaveSink) { return false; }
};

class StandaloneTacticalFeed final : public TacticalFeed {
public:
    explicit StandaloneTacticalFeed(std::unique_ptr<LiveSession> session) : session_(std::move(session)) {}
    [[nodiscard]] std::vector<sim::EntityId> land_garrison_units(sim::tactical::PlayerId player,
        sim::EntityId host, sim::tactical::OrderKind order, std::span<const sim::EntityId> selected) const {
        return session_->land_garrison_units(player, host, order, selected);
    }
    [[nodiscard]] bool land_passenger_exit_open(sim::EntityId host, sim::EntityId occupant) const {
        return session_->land_passenger_exit_open(host, occupant);
    }
    [[nodiscard]] std::optional<sim::tactical::LandGarrisonPointer> land_garrison_pointer(sim::tactical::PlayerId player,
        sim::EntityId host, std::span<const sim::EntityId> selected) const {
        return session_->land_garrison_pointer(player, host, selected);
    }
    void submit(LiveOrder order) override { (void)try_submit(std::move(order)); }
    core::Result<void> try_submit(LiveOrder order) override { return session_->submit(std::move(order)); }
    std::optional<core::Diagnostic> submission_notice() const override { return session_->submission_notice(); }
    void advance_to(std::uint64_t tick) override { session_->advance_to(tick); }
    void set_paused(bool paused) override { session_->set_paused(paused); }
    bool paused() const override { return session_->paused(); }
    void set_target_rate(std::uint32_t rate) override { session_->set_target_rate(rate); }
    void halt_at(std::uint64_t tick) override { session_->halt_at(tick); }
    std::optional<std::uint64_t> halt_tick() const override { return session_->halt_tick(); }
    bool wait_for(std::uint64_t tick, std::chrono::milliseconds timeout) const override { return session_->wait_for(tick, timeout); }
    LiveFrame frame() const override { return session_->frame(); }
    std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot_at(std::uint64_t tick) const override { return session_->snapshot_at(tick); }
    LiveSession::SnapshotHistory history_copy() const override { return session_->history_copy(); }
    std::shared_ptr<const sim::tactical::LandOverlayData> land_overlay() const override { return session_->land_overlay(); }
    std::shared_ptr<const sim::tactical::CollisionOverlayData> collision_overlay(sim::tactical::CollisionOverlayFilter filter,
        std::optional<std::uint64_t> drawn_tick) const override { return session_->collision_overlay(filter, drawn_tick); }
    std::shared_ptr<const sim::tactical::LandNavOverlayData> land_nav_overlay(sim::tactical::LandNavLayer layer,
        std::optional<std::uint64_t> drawn_revision) const override { return session_->land_nav_overlay(layer, drawn_revision); }
    std::optional<sim::tactical::LandNavLayer> land_nav_layer(sim::EntityId object) const override { return session_->land_nav_layer(object); }
    bool follow_land_nav_layer(std::span<const sim::EntityId> selection, bool wait, std::optional<sim::tactical::LandNavLayer>& layer) const override {
        return session_->follow_land_nav_layer(selection, wait, layer);
    }
    std::optional<LiveLandMotion> land_motion() const override { return session_->land_motion(); }
    std::vector<LiveLandMotion> land_motion_after(std::uint64_t tick) const override { return session_->land_motion_after(tick); }
    std::size_t land_motion_through(std::uint64_t after, std::uint64_t through, std::vector<LiveLandMotion>& output,
        std::vector<sim::EntityId>* next_riders = nullptr) const override {
        return session_->land_motion_through(after, through, output, next_riders);
    }
    [[nodiscard]] bool land_deploy_allowed(std::uint64_t tick, sim::EntityId root, sim::EntityId member) const {
        return session_->land_deploy_allowed(tick, root, member);
    }
    [[nodiscard]] bool land_hunt_allowed(std::uint64_t tick, sim::EntityId root,
                                         std::span<const sim::EntityId> holders, bool active) const {
        return session_->land_hunt_allowed(tick, root, holders, active);
    }
    std::shared_ptr<const LiveFog> fog_at(std::uint64_t tick) const override { return session_->fog_at(tick); }
    LiveEvents events_after(std::uint64_t after, std::uint64_t through) const override { return session_->events_after(after, through); }
    std::vector<LiveTickCost> tick_costs_after(std::uint64_t after) const override { return session_->tick_costs_after(after); }
    core::perf_diag::SimFeed* perf_feed() noexcept override { return &session_->perf_feed(); }
    std::uint64_t completed_tick() const override { return session_->completed_tick(); }
    std::optional<std::vector<sim::tactical::DebugUseRecord>> debug_use_records(std::uint64_t from) const override { return session_->debug_use_records(from); }
    std::optional<core::Diagnostic> failure() const override { return session_->failure(); }
    std::vector<core::Diagnostic> rejected_orders() const override { return session_->rejected_orders(); }
    std::size_t worker_count() const noexcept override { return session_->worker_count(); }
    diagnostics::MemoryCapacity memory_capacity() const override { return session_->memory_capacity(); }
    LiveScriptReport script_report() const override { return session_->script_report(); }
    std::vector<LiveSubObjectHideRequest> take_sub_object_hide_requests() override { return session_->take_sub_object_hide_requests(); }
    std::vector<LiveStoryRequest> take_story_requests() override { return session_->take_story_requests(); }
    std::vector<LiveStoryPresentationRequest> take_story_presentation_requests() override { return session_->take_story_presentation_requests(); }
    std::vector<LivePresentationCall> take_presentation_calls() override { return session_->take_presentation_calls(); }
    std::vector<LivePresentationCall> take_audio_calls() override { return session_->take_audio_calls(); }
    void stop() override { session_->stop(); }
    bool request_save(LiveSession::SaveSink sink) override { session_->request_save(std::move(sink)); return true; }
    std::vector<std::string> tick_hashes() const override { return session_->tick_hashes(); }
    sim::tactical::TacticalReplay record() const override { return session_->record(); }
    sim::tactical::TacticalReplay failure_record() const override { return session_->failure_record(); }
    std::optional<bool> reinforcement_point(sim::tactical::PlayerId player, sim::tactical::TypeId type,
        const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing = {}) const override {
        return session_->reinforcement_point(player, type, point, facing);
    }
    bool reinforcement_point_wait(sim::tactical::PlayerId player, sim::tactical::TypeId type,
        const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing = {}) const override {
        return session_->reinforcement_point_wait(player, type, point, facing);
    }
    LiveSession::ProductionView production_view(sim::tactical::PlayerId player, sim::tactical::TypeId type) const override {
        return session_->production_view(player, type);
    }
    std::pair<LiveSession::ProductionView, bool> land_research_view(sim::tactical::PlayerId player,
        sim::EntityId seller, sim::tactical::TypeId type, const LiveSession::PendingLandBuys& pending) const {
        return session_->land_research_view(player, seller, type, pending);
    }
    void command_source(std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)>) override {}
private:
    std::unique_ptr<LiveSession> session_;
};

// UI-C2: the caller has admitted a finished battle. Join before recording, exactly as
// the replay-output path does; the serializer receives no presentation state.
[[nodiscard]] inline core::Result<std::vector<std::uint8_t>> serialize_finished_replay(TacticalFeed& feed) {
    feed.stop();
    return sim::tactical::write_replay(feed.record());
}

} // namespace eawr::platform
