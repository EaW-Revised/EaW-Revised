#include "galactic_ai_services.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/sync_digest.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"
#include "../script/foc/galactic_ai_funding.hpp"
#include "../script/foc/galactic_ai_goal_state.hpp"
#include "../script/foc/galactic_ai_world.hpp"

#include <algorithm>
#include <exception>
#include <cstdlib>
#include <cassert>
#include <chrono>

namespace eawr::campaign {
namespace ai = script::foc::galactic_ai;
namespace {
template<class T> core::Result<T> fail(std::string message) {
    core::Diagnostic error; error.code = "EAWR-GCAI-STATE-0001"; error.message = std::move(message);
    return core::Result<T>::failure(std::move(error));
}
void put(std::vector<std::uint8_t>& bytes, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8U)));
}
constexpr std::array<std::string_view, 6> components{
    "galactic-ai-lifecycle", "GALACTIC_PERCEPTION", "galactic-goals",
    "funding", "galactic-execution", "galactic-production"};
bool verification_requested() {
#ifdef _MSC_VER
    char* value{}; std::size_t size{};
    if (_dupenv_s(&value, &size, "EAWR_VERIFY_GALACTIC_HASH") || !value) return false;
    const bool enabled = std::string_view(value) == "1";
    std::free(value); return enabled;
#else
    const auto* value = std::getenv("EAWR_VERIFY_GALACTIC_HASH");
    return value && std::string_view(value) == "1";
#endif
}
class FundingContributor final : public ai::StateContributor {
public:
    FundingContributor(std::shared_ptr<script::foc::ai::GalacticFunding> funding,
        decltype(GalacticAiContributors::validate_funding) validator,
        std::function<core::Result<void>()> publish)
        : funding_(std::move(funding)), validator_(std::move(validator)), publish_(std::move(publish)) {}
    std::optional<std::uint64_t> state_revision() const noexcept override { return funding_->state_revision(); }
    core::Result<std::string> record_sync_hash(bool cold = false) const override { return core::Result<std::string>::success(funding_->record_sync_hash(cold)); }
    std::size_t record_byte_upper_bound() const noexcept override { return funding_->record_byte_upper_bound(); }
    core::Result<void> validate_current() const { return validate(funding_->state()); }
    core::Result<ai::NativeState> capture() const override {
        if (auto verified = verify_record_sync_hash(); !verified) return core::Result<ai::NativeState>::failure(verified.error());
        if (auto valid = validate(funding_->state()); !valid) return core::Result<ai::NativeState>::failure(valid.error());
        auto bytes = ai::encode_funding_state(funding_->state());
        if (!bytes) return core::Result<ai::NativeState>::failure(bytes.error());
        ai::NativeState state; state.components.emplace("funding", std::move(bytes).value());
        return core::Result<ai::NativeState>::success(std::move(state));
    }
    core::Result<void> restore(const ai::NativeState& state) override {
        const auto at = state.components.find("funding");
        if (state.version != ai::native_state_version || at == state.components.end())
            return fail<void>("required funding component is missing");
        auto decoded = ai::decode_funding_state(at->second);
        if (!decoded) return core::Result<void>::failure(decoded.error());
        if (auto valid = validate(decoded.value()); !valid) return valid;
        if (auto restored = funding_->restore(std::move(decoded).value()); !restored) return restored;
        return publish_ ? publish_() : core::Result<void>::success();
    }
    core::Result<std::string> state_hash() const override {
        auto saved = capture();
        if (!saved) return core::Result<std::string>::failure(saved.error());
        return ai::native_state_hash(saved.value());
    }
private:
    core::Result<void> validate(const ai::FundingState& state) const {
        if (validator_) return validator_(state);
        for (const auto& [player, ledger] : state) {
            static_cast<void>(player);
            if (!ledger.goals.empty()) return fail<void>("funding goal state requires its native identity validator");
        }
        return core::Result<void>::success();
    }
    std::shared_ptr<script::foc::ai::GalacticFunding> funding_;
    decltype(GalacticAiContributors::validate_funding) validator_;
    std::function<core::Result<void>()> publish_;
};
// Contributors run on the completed owner barrier. Convert a thrown consumer
// error to a refusal so a partial restore still takes the rollback path.
core::Result<void> restore_owner(ai::StateContributor& owner, const ai::NativeState& state) {
    try { return owner.restore(state); }
    catch (const std::exception& error) { return fail<void>("native restore threw: " + std::string(error.what())); }
    catch (...) { return fail<void>("native restore threw"); }
}
core::Result<void> publish_restored_copy(const std::function<core::Result<void>()>& publish) {
    if (!publish) return core::Result<void>::success();
    try { return publish(); }
    catch (const std::exception& error) { return fail<void>("native derived publication threw: " + std::string(error.what())); }
    catch (...) { return fail<void>("native derived publication threw"); }
}
} // namespace
ComposedGalacticAiState::ComposedGalacticAiState(std::array<Contributor, 6> owners)
    : owners_(std::move(owners)), verify_hash_(verification_requested()) {}
bool ComposedGalacticAiState::oracle_capture_due(const std::uint64_t completed_tick) const noexcept {
    return !owners_[0] || owners_[0]->oracle_capture_due(completed_tick);
}
core::Result<std::shared_ptr<ComposedGalacticAiState>> ComposedGalacticAiState::create(GalacticAiContributors owners) {
    using Result = core::Result<std::shared_ptr<ComposedGalacticAiState>>;
    if (!owners.lifecycle || !owners.perception || !owners.goals || !owners.funding || !owners.execution || !owners.production)
        return fail<std::shared_ptr<ComposedGalacticAiState>>("composition requires all six native owners");
    auto state = std::shared_ptr<ComposedGalacticAiState>(new ComposedGalacticAiState({
        std::move(owners.lifecycle), std::move(owners.perception), std::move(owners.goals),
        std::make_shared<FundingContributor>(std::move(owners.funding), std::move(owners.validate_funding), std::move(owners.after_funding_restore)), std::move(owners.execution), std::move(owners.production)}));
    for (auto& [name, owner] : owners.external) {
        if (name.empty() || !owner || std::find(components.begin(), components.end(), name) != components.end())
            return fail<std::shared_ptr<ComposedGalacticAiState>>("invalid external native owner identity");
        state->external_cache_.emplace(name, OwnerCache{});
    }
    state->external_ = std::move(owners.external);
    state->after_restore_ = std::move(owners.after_restore);
    auto saved = state->capture();
    if (!saved) return Result::failure(saved.error());
    return Result::success(std::move(state));
}
core::Result<ai::NativeState> ComposedGalacticAiState::capture() const {
    if (failure_) return core::Result<ai::NativeState>::failure(*failure_);
    ai::NativeState state;
    for (std::size_t i = 0; i < owners_.size(); ++i) {
        auto saved = owners_[i]->capture();
        if (!saved) return core::Result<ai::NativeState>::failure(saved.error());
        if (saved.value().version != ai::native_state_version || saved.value().components.size() != 1
            || !saved.value().components.contains(components[i]))
            return fail<ai::NativeState>("native owner has an unexpected component: " + std::string(components[i]));
        state.components.merge(saved.value().components);
    }
    for (const auto& [name, owner] : external_) {
        auto saved = owner->capture();
        if (!saved) return core::Result<ai::NativeState>::failure(saved.error());
        if (saved.value().version != ai::native_state_version || saved.value().components.size() != 1
            || !saved.value().components.contains(name)) return fail<ai::NativeState>("unexpected external native component: " + name);
        state.components.merge(saved.value().components);
    }
    auto encoded = ai::encode_native_state(state);
    if (!encoded) return core::Result<ai::NativeState>::failure(encoded.error());
    return core::Result<ai::NativeState>::success(std::move(state));
}
std::map<std::string, std::vector<std::uint8_t>> ComposedGalacticAiState::restored_components() const {
    std::map<std::string, std::vector<std::uint8_t>> out;
    const auto collect = [&](const Contributor& owner) {
        if (owner) for (auto& [name, bytes] : owner->restored_components()) out.insert_or_assign(name, std::move(bytes));
    };
    for (const auto& owner : owners_) collect(owner);
    for (const auto& [name, owner] : external_) { static_cast<void>(name); collect(owner); }
    return out;
}
core::Result<void> ComposedGalacticAiState::restore(const ai::NativeState& state) {
    if (failure_) return core::Result<void>::failure(*failure_);
    if (auto encoded = ai::encode_native_state(state); !encoded) return core::Result<void>::failure(encoded.error());
    if (state.components.size() != components.size() + external_.size()) return fail<void>("composed native component set differs");
    for (const auto name : components) if (!state.components.contains(name)) return fail<void>("composed native component missing: " + std::string(name));
    for (const auto& [name, owner] : external_) {
        static_cast<void>(owner);
        if (!state.components.contains(name)) return fail<void>("external native component missing: " + name);
    }
    auto previous = capture();
    if (!previous) return core::Result<void>::failure(previous.error());
    // Includes failed/throwing restore and rollback, even for external owners.
    for (auto& cache : owner_cache_) cache.revision.reset();
    for (auto& [name, cache] : external_cache_) { static_cast<void>(name); cache.revision.reset(); }
    for (auto* caches : {&sync_cache_.sim_side(), &sync_cache_.lane_side()})
        for (auto& [name, cache] : *caches) { static_cast<void>(name); cache.revision.reset(); }
    sync_validation_pending_.sim_side() = true; sync_validation_pending_.lane_side() = true;
    // External owners (the async outbox) restore first: goal validation asks whether a lane-decided invasion is pending.
    std::vector<Contributor> restore_order;
    for (const auto& [name, owner] : external_) { static_cast<void>(name); restore_order.push_back(owner); }
    restore_order.insert(restore_order.end(), owners_.begin(), owners_.begin() + 4);
    restore_order.insert(restore_order.end(), owners_.begin() + 4, owners_.end());
    auto restored = core::Result<void>::success();
    for (const auto& owner : restore_order) {
        restored = restore_owner(*owner, state);
        if (!restored) break;
    }
    if (restored) restored = publish_restored_copy(after_restore_);
    if (!restored) {
        // Even a rejecting owner or publisher might have made a partial write.
        // Reconstruct every prior dependency in the same forward order.
        // The refusal that started this is the cause; a rollback that then fails (the world stays restored, so an owner can
        // disagree with its own previous state) must not replace it.
        const auto first = (restored.error().code.empty() ? std::string() : "[" + restored.error().code + "] ") + restored.error().message;
        for (const auto& old_owner : restore_order) {
            if (auto rollback = restore_owner(*old_owner, previous.value()); !rollback) {
                failure_ = fail<void>("native restore failed: " + first + " (the rollback then failed too: " + rollback.error().message + ")").error();
                return core::Result<void>::failure(*failure_);
            }
        }
        if (auto rollback = publish_restored_copy(after_restore_); !rollback) {
            failure_ = fail<void>("native restore failed: " + first + " (the derived rollback publication then failed too: " + rollback.error().message + ")").error();
            return core::Result<void>::failure(*failure_);
        }
        return restored;
    }
    return core::Result<void>::success();
}
core::Result<ai::NativeDigests> ComposedGalacticAiState::sync_digests() const {
    if (failure_) return core::Result<ai::NativeDigests>::failure(*failure_);
    return collect_sync_digests({});
}
core::Result<ai::NativeDigests> ComposedGalacticAiState::collect_sync_digests(std::string_view only) const {
    using Digests = core::Result<ai::NativeDigests>;
    ai::NativeDigests digests;
    std::size_t total_bytes = 4 + std::string_view("eawr-galactic-ai-native").size() + 4 + 8;
    const auto account_bytes = [&](std::size_t bytes, std::string_view name) {
        const auto overhead = name.size() + 12;
        if (total_bytes > ai::native_state_max_bytes || bytes > ai::native_state_max_bytes
            || overhead > ai::native_state_max_bytes - bytes || total_bytes > ai::native_state_max_bytes - bytes - overhead)
            total_bytes = ai::native_state_max_bytes + 1;
        else total_bytes += bytes + overhead;
    };
    const auto append = [&](std::string name, const Contributor& owner) -> core::Result<void> {
        auto& cache = sync_cache_.get()[name];
        const auto revision = owner->state_revision();
        auto records = owner->record_sync_hash();
        if (!records) return core::Result<void>::failure(records.error());
        if (!records.value().empty()) {
            if (full_verification_enabled()) {
                auto cold = owner->record_sync_hash(true);
                if (!cold) return core::Result<void>::failure(cold.error());
                if (records.value() != cold.value()) return fail<void>("native record sum differs from cold recompute: " + name);
            }
            if ((name == components[2] || name == components[3]) && cache.digest != records.value()) sync_validation_pending_.get() = true;
            const auto upper = owner->record_byte_upper_bound();
            account_bytes(upper ? upper : ai::native_state_max_bytes + 1, name);
            cache.digest = std::move(records).value(); cache.revision = revision;
            digests.emplace(std::move(name), cache.digest);
            return core::Result<void>::success();
        }
        if (!revision || cache.revision != revision || cache.digest.empty()) {
            auto saved = owner->capture();
            if (!saved) return core::Result<void>::failure(saved.error());
            if (saved.value().version != ai::native_state_version || saved.value().components.size() != 1
                || !saved.value().components.contains(name)) return fail<void>("unexpected sync component: " + name);
            auto bytes = std::move(saved.value().components.begin()->second);
            if (bytes.empty() || bytes.size() > ai::native_state_max_bytes) return fail<void>("invalid sync component byte count");
            if ((name == components[2] || name == components[3]) && cache.bytes != bytes) sync_validation_pending_.get() = true;
            cache.digest = core::sync_state_digest(bytes); cache.bytes = std::move(bytes); cache.revision = revision;
            ++cache.encodes;
        }
        if (full_verification_enabled()) {
            auto saved = owner->capture(); if (!saved) return core::Result<void>::failure(saved.error());
            if (saved.value().components.size() != 1 || !saved.value().components.contains(name)
                || core::sync_state_digest(saved.value().components.at(name)) != cache.digest)
                return fail<void>("external native sync digest differs from cold capture: " + name);
        }
        account_bytes(cache.bytes.size(), name);
        digests.emplace(std::move(name), cache.digest);
        return core::Result<void>::success();
    };
    const auto measured_append = [&](std::string name, const Contributor& owner) {
        if (!measure_sync_owners_) return append(std::move(name), owner);
        const auto begin = std::chrono::steady_clock::now();
        auto result = append(name, owner);
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin).count();
        sync_owner_nanoseconds_.get()[name] = static_cast<std::uint64_t>(elapsed);
        return result;
    };
    if (!only.empty()) {
        // One sim-owned contributor alone (W1 S4: the live part of a published composition).
        const auto found = external_.find(only);
        if (found == external_.end()) return fail<ai::NativeDigests>("unknown live sync component: " + std::string(only));
        if (auto copied = measured_append(found->first, found->second); !copied) return Digests::failure(copied.error());
        return Digests::success(std::move(digests));
    }
    for (std::size_t i = 0; i < owners_.size(); ++i)
        if (auto copied = measured_append(std::string(components[i]), owners_[i]); !copied) return Digests::failure(copied.error());
    for (const auto& [name, owner] : external_)
        if (auto copied = measured_append(name, owner); !copied) return Digests::failure(copied.error());
    if (total_bytes > ai::native_state_max_bytes) {
        auto exact = capture(); if (!exact) return Digests::failure(exact.error());
    }
    if (sync_validation_pending_.get()) {
        if (auto valid = static_cast<const FundingContributor&>(*owners_[3]).validate_current(); !valid)
            return Digests::failure(valid.error());
        sync_validation_pending_.get() = false;
    }
    return Digests::success(std::move(digests));
}
core::Result<std::string> ComposedGalacticAiState::sync_hash() const {
    gc_profile::Scope profile_scope(gc_profile::Phase::native_digest);
    if (failure_) return core::Result<std::string>::failure(*failure_);
    ++digest_requests_;
    // W1 S4: on the async schedule the AI-owned digests are the window's published ones; only the sim-owned lane is read live.
    std::optional<ai::NativeDigests> published = published_sync_ ? published_sync_() : std::nullopt;
    if (published) {
        // An empty live component would collect every component live and overwrite the published ones without notice.
        if (live_sync_component_.empty()) return fail<std::string>("published native digests bound without the live lane component");
        // No full-verification cross-check (state_hash) here: the published digests are by design not the live state. The
        // observation oracle checks them cold once at their publication and the live lane part cold per tick.
        auto live = collect_sync_digests(live_sync_component_);
        if (!live) return core::Result<std::string>::failure(live.error());
        for (auto& [name, digest] : live.value()) published->insert_or_assign(name, std::move(digest));
        const auto composed = ai::compose_native_sync_digests(*published);
        if (cached_sync_digest_ != composed) { cached_sync_digest_ = composed; ++sync_generations_; }
        return core::Result<std::string>::success(composed);
    }
    auto digests = collect_sync_digests({});
    if (!digests) return core::Result<std::string>::failure(digests.error());
    const auto result = ai::compose_native_sync_digests(digests.value());
    if (cached_sync_digest_ != result) { cached_sync_digest_ = result; ++sync_generations_; }
    if (full_verification_enabled()) {
        // Independently rebuilt owner sums were compared above. Canonical
        // checkpoint SHA remains a separate oracle behind the same switch.
        if (auto full = state_hash(); !full) return full;
    }
    return core::Result<std::string>::success(result);
}
core::Result<std::string> ComposedGalacticAiState::record_sync_hash(bool cold) const {
    if (!cold) return sync_hash();
    if (failure_) return core::Result<std::string>::failure(*failure_);
    // W1 S4: a cold check of a published composition rebuilds the live part cold and takes the published AI digests as they are
    // (they were checked cold when the window published them; see cold_sync_digests).
    std::optional<ai::NativeDigests> published = published_sync_ ? published_sync_() : std::nullopt;
    auto digests = cold_sync_digests(published ? std::string_view(live_sync_component_) : std::string_view{});
    if (!digests) return core::Result<std::string>::failure(digests.error());
    if (published) {
        for (auto& [name, digest] : digests.value()) published->insert_or_assign(name, std::move(digest));
        return core::Result<std::string>::success(ai::compose_native_sync_digests(*published));
    }
    return core::Result<std::string>::success(ai::compose_native_sync_digests(digests.value()));
}
core::Result<ai::NativeDigests> ComposedGalacticAiState::cold_sync_digests(std::string_view only) const {
    using Digests = core::Result<ai::NativeDigests>;
    if (failure_) return Digests::failure(*failure_);
    ai::NativeDigests digests;
    const auto append = [&](std::string name, const Contributor& owner) -> core::Result<void> {
        auto records = owner->record_sync_hash(true); if (!records) return core::Result<void>::failure(records.error());
        if (records.value().empty()) {
            auto saved = owner->capture(); if (!saved) return core::Result<void>::failure(saved.error());
            if (saved.value().version != ai::native_state_version || saved.value().components.size() != 1 || !saved.value().components.contains(name))
                return fail<void>("unexpected cold sync component: " + name);
            records = core::Result<std::string>::success(core::sync_state_digest(saved.value().components.at(name)));
        }
        digests.emplace(std::move(name), std::move(records).value());
        return core::Result<void>::success();
    };
    if (!only.empty()) {
        const auto found = external_.find(only);
        if (found == external_.end()) return fail<ai::NativeDigests>("unknown live sync component: " + std::string(only));
        if (auto rebuilt = append(found->first, found->second); !rebuilt) return Digests::failure(rebuilt.error());
        return Digests::success(std::move(digests));
    }
    for (std::size_t i = 0; i < owners_.size(); ++i)
        if (auto rebuilt = append(std::string(components[i]), owners_[i]); !rebuilt) return Digests::failure(rebuilt.error());
    for (const auto& [name, owner] : external_)
        if (auto rebuilt = append(name, owner); !rebuilt) return Digests::failure(rebuilt.error());
    return Digests::success(std::move(digests));
}
core::Result<std::string> ComposedGalacticAiState::state_hash() const {
    ++digest_requests_;
    if (failure_) return core::Result<std::string>::failure(*failure_);
    bool changed = cached_digest_.empty();
    for (std::size_t i = 0; i < owners_.size(); ++i) {
        auto& cache = owner_cache_[i];
        const auto revision = owners_[i]->state_revision();
        if (revision && cache.revision == revision && !cache.digest.empty()) continue;
        auto saved = owners_[i]->capture();
        if (!saved) return core::Result<std::string>::failure(saved.error());
        if (saved.value().version != ai::native_state_version || saved.value().components.size() != 1
            || !saved.value().components.contains(components[i]))
            return fail<std::string>("native owner has an unexpected component: " + std::string(components[i]));
        if (auto valid = ai::encode_native_state(saved.value()); !valid) return core::Result<std::string>::failure(valid.error());
        auto bytes = std::move(saved.value().components.begin()->second);
        ++owner_encodes_[i];
        if (cache.digest.empty() || cache.bytes != bytes) {
            cache.digest = core::sha256_hex(bytes); cache.bytes = std::move(bytes); changed = true;
            // A later contributor may refuse: do not leave an old composition
            // paired with already updated owner caches on the next request.
            cached_digest_.clear();
        }
        cache.revision = revision;
    }
    for (const auto& [name, owner] : external_) {
        auto& cache = external_cache_.at(name);
        const auto revision = owner->state_revision();
        if (revision && cache.revision == revision && !cache.digest.empty()) continue;
        auto saved = owner->capture();
        if (!saved) return core::Result<std::string>::failure(saved.error());
        if (saved.value().version != ai::native_state_version || saved.value().components.size() != 1
            || !saved.value().components.contains(name)) return fail<std::string>("unexpected external native component: " + name);
        if (auto valid = ai::encode_native_state(saved.value()); !valid) return core::Result<std::string>::failure(valid.error());
        auto bytes = std::move(saved.value().components.begin()->second);
        ++cache.encodes;
        if (cache.digest.empty() || cache.bytes != bytes) {
            cache.digest = core::sha256_hex(bytes); cache.bytes = std::move(bytes); changed = true; cached_digest_.clear();
        }
        cache.revision = revision;
    }
    std::size_t total_bytes = 4 + std::string_view("eawr-galactic-ai-native").size() + 4 + 8;
    for (std::size_t i = 0; i < owners_.size(); ++i) {
        const auto size = owner_cache_[i].bytes.size() + components[i].size() + 12;
        if (size > ai::native_state_max_bytes - total_bytes) return fail<std::string>("native AI byte budget exceeded");
        total_bytes += size;
    }
    for (const auto& [name, cache] : external_cache_) {
        const auto size = cache.bytes.size() + name.size() + 12;
        if (size > ai::native_state_max_bytes - total_bytes) return fail<std::string>("native AI byte budget exceeded");
        total_bytes += size;
    }
    if (changed) {
        // Funding references consume restored/live goals; a goal change must
        // still validate them even when the ledger payload itself is unchanged.
        if (auto valid = static_cast<const FundingContributor&>(*owners_[3]).validate_current(); !valid)
            return core::Result<std::string>::failure(valid.error());
        ai::NativeDigests digests;
        for (std::size_t i = 0; i < owners_.size(); ++i) digests.emplace(components[i], owner_cache_[i].digest);
        for (const auto& [name, cache] : external_cache_) digests.emplace(name, cache.digest);
        cached_digest_ = ai::compose_native_digests(digests);
        ++digest_generations_;
    }
    bool verify = verify_hash_;
#ifndef NDEBUG
    verify = true;
#endif
    if (verify) {
        auto saved = capture();
        if (!saved) return core::Result<std::string>::failure(saved.error());
        auto full = ai::native_state_hash(saved.value());
        if (!full) return full;
        if (full.value() != cached_digest_) {
            assert(false && "native mutation skipped its owner revision bump");
            return fail<std::string>("incremental native digest differs from full recompute");
        }
    }
    return core::Result<std::string>::success(cached_digest_);
}
std::map<std::string, std::uint64_t, std::less<>> ComposedGalacticAiState::external_encodes() const {
    std::map<std::string, std::uint64_t, std::less<>> counts;
    for (const auto& [name, cache] : external_cache_) counts.emplace(name, cache.encodes);
    return counts;
}
std::map<std::string, std::uint64_t, std::less<>> ComposedGalacticAiState::sync_encodes() const {
    std::map<std::string, std::uint64_t, std::less<>> counts;
    for (const auto& [name, cache] : sync_cache_.get()) counts.emplace(name, cache.encodes);
    return counts;
}
bool ComposedGalacticAiState::full_verification_enabled() const noexcept {
#ifndef NDEBUG
    return true;
#else
    return verify_hash_;
#endif
}
GalacticAiBattleFacts galactic_ai_battle_facts(const GalacticAiBattleNotice& notice) {
    GalacticAiBattleFacts facts;
    facts.kind = notice.kind; facts.synchronization_tick = notice.synchronization_tick; facts.auto_resolve = notice.auto_resolve;
    facts.conflict.id = notice.conflict.id; facts.conflict.layer = notice.conflict.layer; facts.conflict.planet = notice.conflict.planet;
    facts.conflict.invader = notice.conflict.invader; facts.conflict.defender = notice.conflict.defender; // WGA-517
    std::vector<sim::EntityId> named;
    for (const auto& force : notice.conflict.forces) {
        ConflictForce kept; kept.id = force.id; kept.owner = force.owner; kept.parent = force.parent; kept.carrier = force.carrier;
        facts.conflict.forces.push_back(kept);
        for (const auto id : {force.id, force.parent, force.carrier}) if (id) named.push_back(id);
    }
    std::sort(named.begin(), named.end()); named.erase(std::unique(named.begin(), named.end()), named.end());
    for (const auto& fleet : notice.world.fleets())
        if (std::binary_search(named.begin(), named.end(), fleet.id)) facts.fleets.push_back(fleet.id);
    std::sort(facts.fleets.begin(), facts.fleets.end());
    for (const auto& fleet : notice.world.fleets())
        if (fleet.orbit && fleet.orbit == notice.conflict.planet) facts.orbiting.push_back(fleet.id);
    std::sort(facts.orbiting.begin(), facts.orbiting.end());
    if (notice.result) {
        BattleResult kept; kept.conflict = notice.result->conflict; kept.winner = notice.result->winner;
        kept.retreat_player = notice.result->retreat_player;
        for (const auto& force : notice.result->forces) { ForceResult row; row.id = force.id; row.disposition = force.disposition; kept.forces.push_back(row); }
        facts.result = std::move(kept);
    }
    return facts;
}
void record_galactic_ai_conflict(script::foc::ai::GalacticWorld& world, const GalacticAiBattleFacts& facts) {
    const bool ground = facts.conflict.layer == BattleLayer::land;
    // WGA-517: a conflict begins when its tactical child is entered, or when it is resolved without one.
    if (facts.kind == GalacticAiBattleKind::entered || facts.auto_resolve)
        world.conflict_began(facts.conflict.defender, facts.conflict.invader, ground, facts.synchronization_tick);
    if (facts.kind != GalacticAiBattleKind::returned) return;
    if (ground) world.ground_conflict_ended(facts.conflict.planet, facts.synchronization_tick); // WGA-518
    else world.space_conflict_ended(facts.conflict.planet, facts.synchronization_tick); // GGL-02
}
core::Result<std::shared_ptr<ComposedGalacticAiState>> install_composed_galactic_ai(GameSession& game,
    GalacticAiContributors owners, std::function<core::Result<void>(const GalacticAiBattleNotice&)> battle) {
    auto state = ComposedGalacticAiState::create(std::move(owners));
    if (!state) return state;
    if (auto installed = game.set_galactic_ai_services({state.value(), std::move(battle)}); !installed)
        return core::Result<std::shared_ptr<ComposedGalacticAiState>>::failure(installed.error());
    return state;
}
core::Result<std::shared_ptr<ComposedGalacticAiState>> install_composed_galactic_ai(GameSession& game,
    GalacticAiContributorsFactory factory, std::function<core::Result<void>(const GalacticAiBattleNotice&)> battle,
    GalacticAiStateAdapter adapt, bool controllers_installed, std::function<core::Result<void>()> bind_battle_galaxy) {
    if (!factory) return fail<std::shared_ptr<ComposedGalacticAiState>>("composed native owner factory is missing");
    std::shared_ptr<ComposedGalacticAiState> state;
    auto installed = game.configure_galactic_ai_services([&](ai::gc::GalacticSession& world) -> core::Result<GalacticAiServices> {
        auto owners = factory(world);
        if (!owners) return core::Result<GalacticAiServices>::failure(owners.error());
        auto composed = ComposedGalacticAiState::create(std::move(owners).value());
        if (!composed) return core::Result<GalacticAiServices>::failure(composed.error());
        state = std::move(composed).value();
        std::shared_ptr<ai::StateContributor> installed_state = state;
        if (adapt) {
            auto adapted = adapt(state);
            if (!adapted) return core::Result<GalacticAiServices>::failure(adapted.error());
            installed_state = std::move(adapted).value();
            if (!installed_state) return fail<GalacticAiServices>("native AI state adapter returned no owner");
        }
        return core::Result<GalacticAiServices>::success({std::move(installed_state), std::move(battle), controllers_installed,
            std::move(bind_battle_galaxy)});
    });
    if (!installed) return core::Result<std::shared_ptr<ComposedGalacticAiState>>::failure(installed.error());
    return core::Result<std::shared_ptr<ComposedGalacticAiState>>::success(std::move(state));
}
core::Result<std::vector<std::uint8_t>> encode_galactic_ai_save(const GalacticAiSave& save) {
    using Bytes = std::vector<std::uint8_t>;
    Bytes bytes; put(bytes, save.completed_tick); put(bytes, save.galactic_frame);
    bytes.push_back(save.state ? 1 : 0);
    if (save.state) {
        auto encoded = ai::encode_native_state(*save.state); if (!encoded) return core::Result<Bytes>::failure(encoded.error());
        bytes.insert(bytes.end(), encoded.value().begin(), encoded.value().end());
    }
    return core::Result<Bytes>::success(std::move(bytes));
}
std::optional<std::vector<std::uint8_t>> galactic_ai_with_current_goal_identity(
    std::span<const std::uint8_t> saved, std::span<const std::uint8_t> current, GalacticAiGoalIdentityDetail* detail) {
    auto old_save = decode_galactic_ai_save(saved);
    auto new_save = decode_galactic_ai_save(current);
    if (!old_save || !new_save || !old_save.value().state || !new_save.value().state) return std::nullopt;
    const std::string name(script::foc::ai::GoalStateContributor::component);
    auto& old_components = old_save.value().state->components;
    const auto& new_components = new_save.value().state->components;
    const auto old_goals = old_components.find(name);
    const auto new_goals = new_components.find(name);
    if (old_goals == old_components.end() || new_goals == new_components.end()) return std::nullopt;
    script::foc::ai::GoalStateContributor::IdentityDetail words;
    auto adjusted = script::foc::ai::GoalStateContributor::with_current_identity_detail(old_goals->second, new_goals->second, &words);
    if (!adjusted) return std::nullopt;
    old_goals->second = std::move(*adjusted);
    auto encoded = encode_galactic_ai_save(old_save.value());
    if (!encoded) return std::nullopt;
    if (detail) *detail = {std::move(words.saved), std::move(words.current)};
    return std::move(encoded).value();
}
core::Result<GalacticAiSave> decode_galactic_ai_save(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 17 || bytes[16] > 1) return fail<GalacticAiSave>("invalid native AI save boundary");
    const auto word = [&](std::size_t offset) {
        std::uint64_t value{}; for (unsigned i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes[offset + i]) << (i * 8U);
        return value;
    };
    GalacticAiSave save{word(0), word(8), {}};
    if (bytes[16]) {
        auto decoded = ai::decode_native_state(bytes.subspan(17)); if (!decoded) return core::Result<GalacticAiSave>::failure(decoded.error());
        save.state = std::move(decoded).value();
    } else if (bytes.size() != 17) return fail<GalacticAiSave>("trailing native AI save bytes");
    return core::Result<GalacticAiSave>::success(std::move(save));
}
} // namespace eawr::campaign
