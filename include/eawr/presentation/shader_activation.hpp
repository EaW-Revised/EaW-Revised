#pragma once
#include "eawr/presentation/shader_translation_report.hpp"
#include "eawr/presentation/shader_translation_cache.hpp"
#include <atomic>
#include <chrono>
#include <compare>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

// SAC-01..06: CPU activation lifecycle. No draw-time compiler or renderer switch.
namespace eawr::presentation::shader_activation {
namespace report = shader_report;
enum class Policy { allowed, opted_out, malformed };
struct Artifact;
struct Diagnostic {
    report::FailureStage stage{};
    report::Reason reason{};
    report::Severity severity{report::Severity::error};
    std::string logical{};
    std::optional<report::Position> position{};
};
struct Input {
    std::string effect, sha256, layer, mount, logical, origin;
    report::SelectedForm form{report::SelectedForm::compiled};
    Policy policy{Policy::allowed};
    std::string adapter; // nonempty only for a qualified same-name adapter
    std::vector<std::byte> bytes; // owned activation snapshot, never reopened
    // Owned source/include closure or other producer metadata, never a VFS borrow.
    std::shared_ptr<const Artifact> context;
    std::optional<Diagnostic> snapshot_failure;
    std::optional<shader_cache::Key> cache_key;
};
struct Variant {
    std::uint64_t technique{}, state{};
    friend bool operator==(const Variant&, const Variant&) = default;
    friend auto operator<=>(const Variant&, const Variant&) = default;
};
// Owners derive immutable compiler/renderer payloads. A retained generation
// pins their lifetime independently of cache eviction or subsequent activation.
struct Artifact { virtual ~Artifact() = default; };
// SAC-37: a technique the activation's settings allow, and why it cannot be drawn. The producer bounds the count and the text.
struct Technique {
    std::uint64_t index{}; // Variant::technique
    std::string name;
    std::optional<Diagnostic> refusal{};
    std::string detail{}; // the refusal in fixed words and identifiers, never shader text
};
struct Prepared {
    std::shared_ptr<const Artifact> artifact;
    std::vector<Variant> variants; // complete supported finite reachable set
    std::vector<Diagnostic> diagnostics;
    std::vector<Technique> techniques{}; // the effect's order, the best one first
    bool pending{}; // still at work: ask again with the same input at the next step
};
struct Admitted {
    std::shared_ptr<const Artifact> artifact;
    std::vector<Diagnostic> diagnostics;
    bool no_room{}; // refused for a limit that begun variants count against: final only once none of them is left (SAC-42)
};
struct VariantResult {
    Variant variant;
    report::Route route{report::Route::surface_omitted};
    std::shared_ptr<const Artifact> artifact;
    std::vector<Diagnostic> diagnostics;
};
struct EffectResult {
    Input input;
    std::vector<Diagnostic> diagnostics;
    std::vector<VariantResult> variants;
    report::Route fallback{report::Route::surface_omitted};
    std::vector<Technique> techniques{};
};
// SAC-37: the best technique that was admitted, and the better ones that were refused. `taken` is null when none was admitted.
// It is the activation's answer: a surface it does not suit is drawn with a lower one (Generation::lower_techniques).
struct TechniqueChoice {
    struct Refused { const Technique* technique{}; Diagnostic diagnostic; };
    const Technique* taken{};
    std::vector<Refused> refused;
};
[[nodiscard]] TechniqueChoice technique_choice(const EffectResult& effect); // borrows the effect
// The name a log line or a report gives a technique: its own, escaped, or its number.
[[nodiscard]] std::string technique_label(const Technique& technique);
[[nodiscard]] std::string technique_label(const EffectResult& effect, std::uint64_t index);
struct Generation {
    std::uint64_t id{};
    std::string chain_identity;
    std::vector<EffectResult> effects;
    // SAC-12: made for the `gaps` policy. A surface another route draws must keep that route, whatever is admitted here.
    bool gaps_only{};
    // CEV-07: the effects (sorted identities) whose mounted file our own shader was not checked against. In a `gaps` generation
    // these are tried before our own shader; nobody reads a file to learn it.
    std::vector<std::string> unchecked;
    // SAC-15: the effects (identities) that were refused for a surface after the activation. One set for every renderer of this
    // generation, so that each effect is named once. Main thread only.
    std::shared_ptr<std::set<std::string>> late_refusals{std::make_shared<std::set<std::string>>()};
    // SAC-37: the same for a surface that is drawn with a lower technique than its effect's best admitted one: effect and technique.
    std::shared_ptr<std::set<std::string>> lower_techniques{std::make_shared<std::set<std::string>>()};
};
struct Limits {
    std::size_t effects{65536}, input_bytes{64U * 1024U * 1024U};
    std::size_t identifier_bytes{4096}, variants{262144}, diagnostics{262144};
    std::size_t variant_requests{1048576}; // pre-dedup callback output budget
};
struct Cancellation {
    std::atomic<bool> requested{false};
    [[nodiscard]] bool cancelled() const noexcept { return requested.load(); }
};
// prepare includes validated cache reuse OR translation and finite variant
// planning. admit must include real program admission AND prewarm; a payload
// without successful prewarm is not success. Callbacks run only from step().
struct Operations {
    std::function<Prepared(const Input&, const Cancellation&)> prepare;
    std::function<Admitted(const Input&, const Prepared&, Variant, const Cancellation&)> admit;
    // SAC-42: with `confirm`, admit only begins the prewarm and confirm ends it: the variant counts as admitted once confirm
    // answers without a diagnostic. Up to `together` variants are between the two; the oldest is confirmed first.
    std::function<std::vector<Diagnostic>(const Input&, const Artifact&, const Cancellation&)> confirm{};
    std::size_t together{1U};
};
// Runs prepare on a thread of its own, one effect at a time, and answers `pending`
// until it is done. A step waits up to `wait` for it, so work that takes less costs
// no extra step. Destroying the operations cancels the running one and waits for it.
[[nodiscard]] Operations background_prepare(Operations operations, std::chrono::milliseconds wait);
enum class State { running, complete, cancelled, failed };
struct Progress {
    State state{State::running};
    std::size_t effects{}, prepared{}, variants{}, admitted{}, failed_variants{}, work{};
};
class Job final {
public:
    Job(std::uint64_t id, std::string chain_identity, std::vector<Input> inputs,
        Operations operations, Limits limits = {}, bool gaps_only = false, std::vector<std::string> unchecked = {});
    // Single worker owns step/progress/result. Other threads may cancel only.
    // One unit is one prepare, one admission/prewarm or one confirmation, including failed calls.
    // The effects of one layer are worked on together; the result keeps its order.
    void step(std::size_t work_budget);
    void cancel() noexcept;
    [[nodiscard]] Progress progress() const noexcept { return progress_; }
    // Effects that need no further step, of progress().effects.
    [[nodiscard]] std::size_t finished_effects() const noexcept { return begun_.empty() ? effect_ : begun_.front().place; }
    // The last step ended while prepare is still at work on another thread.
    [[nodiscard]] bool waiting() const noexcept { return waiting_; }
    [[nodiscard]] std::shared_ptr<const Generation> result() const;
private:
    friend class Publisher;
    std::shared_ptr<Generation> generation_;
    Operations operations_;
    Limits limits_;
    Cancellation cancellation_;
    Progress progress_;
    Prepared prepared_;
    std::vector<std::size_t> order_; // effect_ counts in this order
    std::size_t effect_{}, variant_{}, diagnostic_count_{};
    bool preparing_{true}, waiting_{};
    struct Begun { std::size_t place{}, variant{}; }; // place counts in order_, like effect_
    std::deque<Begun> begun_; // admitted and not confirmed, the oldest first
    void advance();
    bool confirm_one_{}; // the next admission waits for room
    void end_when_done();
    [[nodiscard]] bool confirms_next() const noexcept;
    void confirm();
    bool retain(std::size_t count);
};
class Publisher final {
public:
    // Reserve before dispatching a job. IDs are monotonic and never reused.
    [[nodiscard]] std::uint64_t begin();
    // Serializes invalidation with publication; older active readers keep pins.
    void cancel(std::uint64_t id);
    [[nodiscard]] bool publish(const Job& job);
    [[nodiscard]] std::shared_ptr<const Generation> active() const;
private:
    mutable std::mutex mutex_;
    std::uint64_t latest_{};
    bool cancelled_{};
    std::shared_ptr<const Generation> active_;
};
// Pure lookup: unknown/late variants fall back without scheduling any work.
[[nodiscard]] report::Route route(const EffectResult& effect, Variant variant) noexcept;
} // namespace eawr::presentation::shader_activation
