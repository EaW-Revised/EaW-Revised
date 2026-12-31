#pragma once

#include "galactic_ai.hpp"
#include "eawr/core/record_digest.hpp"

#include <atomic>

namespace eawr::script::foc::galactic_ai {
inline core::Diagnostic lifecycle_error(std::string message) {
    core::Diagnostic error;
    error.code = "EAWR-GCAI-0001";
    error.message = std::move(message);
    return error;
}
struct Manager::Impl {
    ai::AiData data;
    std::vector<PlanInput> plans;
    Capabilities capabilities;
    LifecycleState state;
    // GFS-A01/02: human profiles have a place in the first sweep but no service chain.
    // Only the in-progress sweep needs a cursor. Saves are between sweeps.
    std::optional<gc::PlayerId> startup_cursor;
    [[nodiscard]] bool before_first_sweep() const noexcept;
    [[nodiscard]] bool human_pending(gc::PlayerId) const noexcept;
    AsyncSchedule schedule{synchronous_reference_schedule};
    std::uint32_t virtual_tick{1}; // batch driver: the 1-based virtual tick before_service serves next
    std::atomic<std::uint64_t> last_served_tick{}; // diagnostic tick only; never saved, hashed, or used to publish AI state
    std::string configuration_digest;
    core::RecordDigest records;
    void update_record(gc::PlayerId player = 0);
    [[nodiscard]] core::RecordDigest rebuild_records() const;
    // Immutable policy copies shared by every due service input. A snapshot is
    // current only while its revision equals the player's policy revision; each
    // policy write and every restore bumps the revision and drops the copy.
    struct PolicyCache {
        std::uint64_t revision{1}, built_revision{};
        std::shared_ptr<const TemplatePolicy> snapshot;
    };
    struct PlayerState {
        PolicyCache policy;
        PolicySnapshotStats policy_stats;
        core::RecordDigest records;
        std::vector<ServiceTrace> traces;
        bool faulted{}; // set by the player's own chain; resolved after the chains, lowest player first
    };
    std::map<gc::PlayerId, PlayerState> player_state;
    void reset_records();
    void publish_traces(gc::PlayerId);
    void policy_changed(gc::PlayerId);
    void policy_restored();
    [[nodiscard]] std::shared_ptr<const TemplatePolicy> policy_snapshot(const PlayerLifecycle&);
    std::vector<ServiceTrace> traces;
    std::uint64_t traces_dropped{};
    std::optional<core::Diagnostic> failure;
    PhaseSavepoint::Saved* phase{};
    bool phase_abandoned{}, servicing{}, service_threw{};
    std::optional<gc::PlayerId> faulted_provider; // diagnostic attribution, reset on rollback/service
    void retain_player(const PlayerLifecycle&);
    [[nodiscard]] core::Result<bool> positive(const PlayerSelection&, std::string_view) const;
    [[nodiscard]] core::Result<void> initialize(PlayerLifecycle&);
    [[nodiscard]] core::Result<void> templates(PlayerLifecycle&);
    // One virtual tick: every live player's due services in ascending player order, then the shared settle.
    [[nodiscard]] core::Result<void> serve_tick(const Clocks&, const Admission&,
        const std::shared_ptr<const WorldInput>&, authoritative::ScriptScheduler&);
    [[nodiscard]] core::Result<void> serve_player(PlayerLifecycle&, const Clocks&, const Admission&,
        const std::shared_ptr<const WorldInput>&, authoritative::ScriptScheduler&);
};
} // namespace eawr::script::foc::galactic_ai
