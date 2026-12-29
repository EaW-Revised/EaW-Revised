#include "eawr/presentation/shader_activation.hpp"
#include "eawr/core/sha256.hpp"
#include <algorithm>
#include <chrono>
#include <future>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <tuple>

namespace eawr::presentation::shader_activation {
namespace {
report::Route fallback(const Input& input) {
    if (input.form == report::SelectedForm::absent) return report::Route::missing_effect_green;
    return input.adapter.empty() ? report::Route::surface_omitted : report::Route::hand_adapter_approximation;
}
bool same(const Input& a, const Input& b) {
    if (a.cache_key.has_value() != b.cache_key.has_value() ||
        (a.cache_key && a.cache_key->sha256 != b.cache_key->sha256)) return false;
    if ((!a.cache_key && a.context != b.context) || a.snapshot_failure.has_value() != b.snapshot_failure.has_value()) return false;
    if (a.snapshot_failure) {
        const auto& x = *a.snapshot_failure; const auto& y = *b.snapshot_failure;
        if (std::tie(x.stage, x.reason, x.severity, x.logical) != std::tie(y.stage, y.reason, y.severity, y.logical) ||
            x.position.has_value() != y.position.has_value()) return false;
        if (x.position && (x.position->line != y.position->line || x.position->column != y.position->column)) return false;
    }
    return std::tie(a.effect, a.sha256, a.layer, a.mount, a.logical, a.origin, a.form, a.policy, a.adapter, a.bytes) ==
        std::tie(b.effect, b.sha256, b.layer, b.mount, b.logical, b.origin, b.form, b.policy, b.adapter, b.bytes);
}
}
Job::Job(std::uint64_t id, std::string chain_identity, std::vector<Input> inputs,
    Operations operations, Limits limits, bool gaps_only, std::vector<std::string> unchecked)
    : generation_(std::make_shared<Generation>()), operations_(std::move(operations)), limits_(limits) {
    generation_->id = id; generation_->gaps_only = gaps_only; generation_->chain_identity = std::move(chain_identity);
    std::sort(unchecked.begin(), unchecked.end()); generation_->unchecked = std::move(unchecked);
    if (id == 0 || generation_->chain_identity.size() > limits_.identifier_bytes || inputs.size() > limits_.effects) {
        progress_.state = State::failed; return;
    }
    std::size_t bytes = 0;
    for (const auto& input : inputs) {
        for (const auto* text : {&input.effect, &input.sha256, &input.layer, &input.mount, &input.logical, &input.origin, &input.adapter}) {
            if (text->size() > limits_.identifier_bytes) { progress_.state = State::failed; return; }
        }
        if (input.effect.empty() || input.bytes.size() > limits_.input_bytes - bytes) { progress_.state = State::failed; return; }
        bytes += input.bytes.size();
        if (input.cache_key && (input.cache_key->sha256.size() != 64 ||
            !std::all_of(input.cache_key->sha256.begin(), input.cache_key->sha256.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            }))) { progress_.state = State::failed; return; }
        if (input.snapshot_failure && input.snapshot_failure->logical.size() > limits_.identifier_bytes) {
            progress_.state = State::failed; return;
        }
        if (input.form == report::SelectedForm::absent || input.policy != Policy::allowed || input.snapshot_failure) {
            if (!input.bytes.empty() || !input.sha256.empty()) { progress_.state = State::failed; return; }
        } else if ((input.form != report::SelectedForm::compiled && input.form != report::SelectedForm::source) ||
            input.sha256 != core::sha256_hex({reinterpret_cast<const std::uint8_t*>(input.bytes.data()), input.bytes.size()})) {
            progress_.state = State::failed; return;
        }
    }
    const auto key = [](const Input& input) -> std::string_view { return input.cache_key ? input.cache_key->sha256 : std::string_view{}; };
    std::sort(inputs.begin(), inputs.end(), [&](const Input& a, const Input& b) {
        return std::pair(std::string_view(a.effect), key(a)) < std::pair(std::string_view(b.effect), key(b));
    });
    for (auto& input : inputs) {
        if (!generation_->effects.empty() && generation_->effects.back().input.effect == input.effect && key(generation_->effects.back().input) == key(input)) {
            if (!same(generation_->effects.back().input, input)) { progress_.state = State::failed; return; }
            continue;
        }
        const auto selected_fallback = fallback(input);
        generation_->effects.push_back({std::move(input), {}, {}, selected_fallback, {}});
    }
    progress_.effects = generation_->effects.size();
    order_.resize(generation_->effects.size());
    std::iota(order_.begin(), order_.end(), std::size_t{0});
    std::stable_sort(order_.begin(), order_.end(), [&](const std::size_t x, const std::size_t y) {
        return generation_->effects[x].input.layer < generation_->effects[y].input.layer;
    });
    if (progress_.effects == 0) progress_.state = State::complete;
}
bool Job::retain(std::size_t count) {
    if (count > limits_.diagnostics - diagnostic_count_) { progress_.state = State::failed; return false; }
    diagnostic_count_ += count; return true;
}
void Job::advance() {
    // Published resources own their actual dependencies. Raw input/expanded
    // compiler text is transient and must not remain pinned by old generations.
    std::vector<std::byte>().swap(generation_->effects[order_[effect_]].input.bytes);
    generation_->effects[order_[effect_]].input.context.reset();
    prepared_ = {}; preparing_ = true; variant_ = 0; ++effect_;
    end_when_done();
}
void Job::end_when_done() {
    if (effect_ == generation_->effects.size() && begun_.empty()) progress_.state = State::complete;
}
bool Job::confirms_next() const noexcept {
    return !begun_.empty() && (confirm_one_ || begun_.size() >= std::max<std::size_t>(operations_.together, 1U) || effect_ == generation_->effects.size());
}
void Job::confirm() {
    confirm_one_ = false;
    const auto begun = begun_.front();
    auto& effect = generation_->effects[order_[begun.place]];
    auto& result = effect.variants[begun.variant];
    auto diagnostics = operations_.confirm(effect.input, *result.artifact, cancellation_);
    if (cancellation_.cancelled() || std::any_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& item) {
        return item.reason == report::Reason::cancelled;
    })) { progress_.state = State::cancelled; return; }
    begun_.pop_front();
    if (diagnostics.empty()) { result.route = report::Route::translated; ++progress_.admitted; }
    else {
        if (!retain(diagnostics.size())) return;
        ++progress_.failed_variants;
        result.artifact.reset();
        result.diagnostics.insert(result.diagnostics.end(), diagnostics.begin(), diagnostics.end());
    }
    end_when_done();
}
Operations background_prepare(Operations operations, const std::chrono::milliseconds wait) {
    struct Work {
        std::function<Prepared(const Input&, const Cancellation&)> prepare;
        Cancellation cancellation; // its own: the job's may be gone before the thread is
        std::future<Prepared> running;
        ~Work() { cancellation.requested.store(true); if (running.valid()) running.wait(); }
    };
    if (!operations.prepare) return operations;
    auto work = std::make_shared<Work>();
    work->prepare = std::move(operations.prepare);
    operations.prepare = [work, wait](const Input& input, const Cancellation& cancellation) {
        if (!work->running.valid()) work->running = std::async(std::launch::async,
            [&held = *work, &input] { return held.prepare(input, held.cancellation); });
        if (cancellation.cancelled()) work->cancellation.requested.store(true);
        else if (work->running.wait_for(wait) != std::future_status::ready) {
            Prepared unfinished;
            unfinished.pending = true;
            return unfinished;
        }
        return work->running.get();
    };
    return operations;
}
void Job::cancel() noexcept { cancellation_.requested.store(true); }
void Job::step(std::size_t work_budget) {
    waiting_ = false; // whatever ends this step, only a pending answer sets it again
    if (progress_.state != State::running) return;
    if (cancellation_.cancelled()) { progress_.state = State::cancelled; return; }
    while (work_budget != 0 && progress_.state == State::running) {
        --work_budget;
        ++progress_.work;
        try {
            if (confirms_next()) {
                confirm();
                if (cancellation_.cancelled()) progress_.state = State::cancelled;
                continue;
            }
            auto& effect = generation_->effects[order_[effect_]];
            if (preparing_) {
                ++progress_.prepared;
                if (effect.input.form == report::SelectedForm::absent || effect.input.policy != Policy::allowed) {
                    const auto reason = effect.input.form == report::SelectedForm::absent ? report::Reason::missing_effect :
                        effect.input.policy == Policy::opted_out ? report::Reason::opted_out : report::Reason::malformed_policy;
                    if (!retain(1)) return;
                    effect.diagnostics.push_back({report::FailureStage::selection, reason, report::Severity::warning});
                    advance();
                } else if (effect.input.snapshot_failure) {
                    if (effect.input.snapshot_failure->reason == report::Reason::cancelled) { progress_.state = State::cancelled; return; }
                    if (!retain(1)) return;
                    effect.diagnostics.push_back(*effect.input.snapshot_failure); advance();
                } else {
                    if (!operations_.prepare) { progress_.state = State::failed; return; }
                    prepared_ = operations_.prepare(effect.input, cancellation_);
                    waiting_ = prepared_.pending;
                    if (waiting_) { --progress_.work; --progress_.prepared; return; }
                    if (cancellation_.cancelled()) { progress_.state = State::cancelled; return; }
                    if (std::any_of(prepared_.diagnostics.begin(), prepared_.diagnostics.end(), [](const Diagnostic& item) {
                        return item.reason == report::Reason::cancelled;
                    })) { progress_.state = State::cancelled; return; }
                    if (!retain(prepared_.diagnostics.size())) return;
                    effect.diagnostics = std::move(prepared_.diagnostics);
                    effect.techniques = std::move(prepared_.techniques);
                    if (prepared_.variants.size() > limits_.variant_requests) { progress_.state = State::failed; return; }
                    std::sort(prepared_.variants.begin(), prepared_.variants.end());
                    prepared_.variants.erase(std::unique(prepared_.variants.begin(), prepared_.variants.end()), prepared_.variants.end());
                    if (prepared_.variants.size() > limits_.variants - progress_.variants) { progress_.state = State::failed; return; }
                    if (!prepared_.artifact || prepared_.variants.empty()) {
                        if (effect.diagnostics.empty()) {
                            if (!retain(1)) return;
                            effect.diagnostics.push_back({report::FailureStage::technique_admission, report::Reason::no_fallback, report::Severity::error});
                        }
                        advance();
                    } else {
                        progress_.variants += prepared_.variants.size();
                        effect.variants.reserve(prepared_.variants.size()); preparing_ = false;
                    }
                }
            } else {
                if (!operations_.admit) { progress_.state = State::failed; return; }
                auto admitted = operations_.admit(effect.input, prepared_, prepared_.variants[variant_], cancellation_);
                if (cancellation_.cancelled()) { progress_.state = State::cancelled; return; }
                if (std::any_of(admitted.diagnostics.begin(), admitted.diagnostics.end(), [](const Diagnostic& item) {
                    return item.reason == report::Reason::cancelled;
                })) { progress_.state = State::cancelled; return; }
                // A begun variant that does not draw gives its room back, so this one is asked again after each confirmation.
                if (!admitted.artifact && admitted.no_room && !begun_.empty()) { confirm_one_ = true; continue; }
                if (!retain(admitted.diagnostics.size())) return;
                VariantResult result{prepared_.variants[variant_], effect.fallback, std::move(admitted.artifact), std::move(admitted.diagnostics)};
                if (result.artifact && operations_.confirm) begun_.push_back({effect_, effect.variants.size()});
                else if (result.artifact) { result.route = report::Route::translated; ++progress_.admitted; }
                else {
                    ++progress_.failed_variants;
                    if (result.diagnostics.empty()) {
                        if (!retain(1)) return;
                        result.diagnostics.push_back({report::FailureStage::godot_admission, report::Reason::admission_failure, report::Severity::error});
                    }
                }
                effect.variants.push_back(std::move(result));
                if (++variant_ == prepared_.variants.size()) advance();
            }
        } catch (...) {
            // Unexpected owner/allocator failure invalidates the candidate
            // generation. No partially processed generation may be published.
            progress_.state = State::failed; return;
        }
        if (cancellation_.cancelled()) progress_.state = State::cancelled;
    }
}
std::shared_ptr<const Generation> Job::result() const {
    return progress_.state == State::complete && !cancellation_.cancelled() ? generation_ : nullptr;
}
std::uint64_t Publisher::begin() {
    const std::lock_guard lock(mutex_);
    if (latest_ == std::numeric_limits<std::uint64_t>::max()) throw std::overflow_error("shader generation exhausted");
    cancelled_ = false; return ++latest_;
}
void Publisher::cancel(std::uint64_t id) {
    const std::lock_guard lock(mutex_);
    if (id == latest_) cancelled_ = true;
}
bool Publisher::publish(const Job& job) {
    const std::lock_guard lock(mutex_);
    const auto candidate = job.result();
    if (!candidate || candidate->id != latest_ || cancelled_ || (active_ && active_->id == latest_)) return false;
    active_ = candidate; return true;
}
std::shared_ptr<const Generation> Publisher::active() const {
    const std::lock_guard lock(mutex_); return active_;
}
TechniqueChoice technique_choice(const EffectResult& effect) {
    TechniqueChoice choice;
    for (const auto& technique : effect.techniques) {
        if (technique.refusal) { choice.refused.push_back({&technique, *technique.refusal}); continue; }
        // Prepared, so the renderer had the last word on it.
        Diagnostic refusal{report::FailureStage::godot_admission, report::Reason::admission_failure};
        for (const auto& variant : effect.variants) {
            if (variant.variant.technique != technique.index) continue;
            if (variant.route == report::Route::translated) { choice.taken = &technique; return choice; }
            if (!variant.diagnostics.empty()) refusal = variant.diagnostics.front();
        }
        choice.refused.push_back({&technique, std::move(refusal)});
    }
    return choice;
}
std::string technique_label(const Technique& technique) {
    return technique.name.empty() ? "number " + std::to_string(technique.index) : report::escaped(technique.name);
}
std::string technique_label(const EffectResult& effect, const std::uint64_t index) {
    for (const auto& technique : effect.techniques) if (technique.index == index) return technique_label(technique);
    return technique_label(Technique{index, {}});
}
report::Route route(const EffectResult& effect, Variant variant) noexcept {
    const auto found = std::lower_bound(effect.variants.begin(), effect.variants.end(), variant,
        [](const VariantResult& candidate, Variant requested) { return candidate.variant < requested; });
    return found != effect.variants.end() && found->variant == variant ? found->route : effect.fallback;
}
} // namespace eawr::presentation::shader_activation
