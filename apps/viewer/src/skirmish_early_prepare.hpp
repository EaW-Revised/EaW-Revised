#pragma once

#include "battle_content.hpp" // include-guard: keep
#include "galactic/early_preparation.hpp"
#include "model_cache_budget.hpp"
#include "eawr/skirmish/start.hpp"

#include <atomic>
#include <future>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::presentation::godot_backend {

// The first three load stages of a skirmish (fixture, unit tables, data identity, start inputs, start, session content) and,
// in single player, the scoring and AI scripts and the battle effects' data, run while the setup screen shows the choice Start would make (single player)
// or by the lobby's own preparation at Ready (LAN/online, lobby_early_prepare.hpp). Opaque here; built and taken in
// battle_source_local.cpp, by the same functions the Start path runs.
struct SkirmishHead;

// Everything those stages are made from. The single-player setup draws no seed (the fixture's own), so the setup screen's
// options, the mounted content and the defaults below decide the result; the battle takes it only when they are equal and
// it runs with none of the staging flags (destroyed planet, TSW conflict, credits), no save, and not as a LAN/online match.
struct SkirmishEarlyRequest final {
    std::shared_ptr<const BattleContent> content;      // one mounted chain instance: its Vfs and catalog
    skirmish::FixtureOptions options;                  // what Start would hand the battle now
    // The strong model-cache budget Start's load applies, for the preparation's own store (battle_model_load_budget,
    // read on the main thread). Fixed for the process, so it is no part of the key.
    std::uint64_t model_load_budget{viewer::model_cache_load_budget_min_bytes};
    // The battle effects' data reads its unit models on several threads (solid state volumes only). Fixed for the process
    // (`--eawr-effect-models-ahead off|on`, an A/B switch; on by default), so no part of the key.
    bool effect_models_ahead{true};
    // AB-45: the local profile has "abilities default to autofire" off. Single player only; a room's options carry each
    // player's own preference.
    bool manual_abilities{};
    bool multiplayer{}; // a LAN/online battle: the model facts store is neither read nor written
    // Set once Start has taken the preparation (SkirmishPreparation): it then ends without waiting for the effects' data,
    // which the battle joins where it needs it. No part of the key.
    std::shared_ptr<std::atomic<bool>> started{};
    [[nodiscard]] bool same(const SkirmishEarlyRequest& other) const noexcept {
        return content == other.content && options == other.options && multiplayer == other.multiplayer
            && (multiplayer || manual_abilities == other.manual_abilities);
    }
};

// The request Start would make for `options` from the setup screen's mounted content. (The read-ahead policy reads the
// content's own game and mod folders, as map_mode_ready.cpp does for a setup start.)
[[nodiscard]] inline SkirmishEarlyRequest skirmish_early_request(std::shared_ptr<const BattleContent> content,
                                                                 skirmish::FixtureOptions options) {
    return SkirmishEarlyRequest{std::move(content), std::move(options)};
}

struct SkirmishEarly final {
    std::shared_ptr<SkirmishHead> head;
    // Multiplayer only: the setup the lobby offers, taken from the prepared start before stage 3 edits it. Set whenever
    // stage 1 succeeded, also when a later stage did not (head is then null).
    std::optional<sim::tactical::TacticalSetup> lobby_setup{};
};

// Engine-free; any thread. Nothing when the request cannot be prepared ahead, a stage fails (Start then fails the same way
// and reports it), or `cancelled` is set (checked by the loaders and between the stages). See lobby_setup for multiplayer.
[[nodiscard]] std::optional<SkirmishEarly> prepare_skirmish_head(const SkirmishEarlyRequest& request,
    const std::atomic<bool>& cancelled);

// What Start hands the battle: the job for exactly the started request, joined by the battle's first load stage (on the load
// worker). Destroying a handoff nobody joined stops the job first; the wait is then one unit type at most.
struct SkirmishHandoff final {
    SkirmishEarlyRequest request;
    std::shared_ptr<std::atomic<bool>> cancelled;
    std::future<std::optional<SkirmishEarly>> result;
    bool consumed{}; // set by the stage that took it (one stage, one thread)
    SkirmishHandoff(SkirmishEarlyRequest started, std::shared_ptr<std::atomic<bool>> flag,
                    std::future<std::optional<SkirmishEarly>> job)
        : request(std::move(started)), cancelled(std::move(flag)), result(std::move(job)) {}
    ~SkirmishHandoff() {
        if (!consumed && cancelled) cancelled->store(true);
    }
    SkirmishHandoff(const SkirmishHandoff&) = delete;
    SkirmishHandoff& operator=(const SkirmishHandoff&) = delete;
};

// The model budget Start's load would apply, --eawr-model-cache-load-budget included. Main thread.
[[nodiscard]] std::uint64_t skirmish_early_model_budget();

// One early preparation at a time, for the choice the skirmish setup screen shows. Main thread only.
class SkirmishPreparation final : public viewer::galactic::EarlyPreparation<SkirmishEarlyRequest, SkirmishEarly> {
public:
    SkirmishPreparation() : EarlyPreparation([](const SkirmishEarlyRequest& request, const std::atomic<bool>& cancelled) {
        return prepare_skirmish_head(request, cancelled);
    }) {}
    void offer(SkirmishEarlyRequest request) {
        request.started = started_;
        EarlyPreparation::offer(std::move(request));
    }
    // At Start: the job for exactly this request, without waiting; nothing (and a stale job dropped) otherwise.
    [[nodiscard]] std::shared_ptr<SkirmishHandoff> hand_over(const SkirmishEarlyRequest& request) {
        auto running = take_running(request);
        if (!running) return {};
        std::exchange(started_, std::make_shared<std::atomic<bool>>(false))->store(true);
        return std::make_shared<SkirmishHandoff>(request, std::move(running->cancelled), std::move(running->result));
    }

private:
    std::shared_ptr<std::atomic<bool>> started_ = std::make_shared<std::atomic<bool>>(false);
};

} // namespace eawr::presentation::godot_backend
