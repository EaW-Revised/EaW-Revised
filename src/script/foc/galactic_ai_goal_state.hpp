#pragma once

#include "ai_engine.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"

namespace eawr::script::foc::ai {
// WGA-56: providers restore world/targets before this owner, then funding and
// execution validate their saved references against the exact restored IDs.
// content_identity is the SHA-256 of the selected XML/Lua/content closure.
// A fresh Engine must use the same closure; pointers, derived producer caches,
// worker handles and diagnostic timelines are never archived.
class GoalStateContributor final : public galactic_ai::StateContributor {
public:
    // Serial phase owner; retains only first displaced dirty-record bytes and
    // new observer rows. No archive capture or retained-record scan on begin.
    // Owner/engine must outlive the token. Unsettled destruction refuses future
    // native hashes rather than silently publish speculative fields.
    class PhaseSavepoint {
    public:
        struct Work { std::size_t retained_records{}, retained_bytes{}; };
        ~PhaseSavepoint();
        PhaseSavepoint(const PhaseSavepoint&) = delete;
        PhaseSavepoint& operator=(const PhaseSavepoint&) = delete;
        [[nodiscard]] core::Result<void> commit();
        // Restore world/action/funding participants first: reference checks
        // validate the rebuilt native fields against those phase-start owners.
        [[nodiscard]] core::Result<void> rollback();
        [[nodiscard]] Work work() const noexcept;
    private:
        struct Saved;
        std::unique_ptr<Saved> saved_;
        explicit PhaseSavepoint(std::unique_ptr<Saved>);
        friend class GoalStateContributor;
    };
    [[nodiscard]] core::Result<std::unique_ptr<PhaseSavepoint>> begin_phase();
    // `identity_detail` is the digests of the groups the identity is made of. It is saved after the identity so a later
    // load that refuses can name the groups that changed; it never decides whether a save loads.
    GoalStateContributor(std::shared_ptr<Engine> engine, std::string content_identity, std::string identity_detail = {})
        : engine_(std::move(engine)), content_identity_(std::move(content_identity)), identity_detail_(std::move(identity_detail)) {
        if (engine_) engine_->enable_native_records();
    }
    [[nodiscard]] core::Result<galactic_ai::NativeState> capture() const override;
    [[nodiscard]] core::Result<void> restore(const galactic_ai::NativeState&) override;
    [[nodiscard]] core::Result<std::string> state_hash() const override;
    [[nodiscard]] core::Result<std::string> record_sync_hash(bool cold = false) const override;
    [[nodiscard]] std::size_t record_byte_upper_bound() const noexcept override { return engine_ ? engine_->native_records_.byte_size() + galactic_ai::native_record_archive_reserve : 0; }
    [[nodiscard]] std::optional<std::uint64_t> state_revision() const noexcept override {
        return engine_ ? std::optional{engine_->native_state_revision()} : std::nullopt;
    }
    static constexpr std::string_view component = "galactic-goals";
    // #8946: the identity text of a saved goal component is the content digest, then (documentation only) the digests of the groups
    // it is made of. `saved` with the text of `current` in its place, when both read as this component with the SAME content
    // digest and only the group words differ; nullopt when the digests differ, either cannot be read, or the texts are the same.
    // `detail` gets the saved and the current group lists (the words after the digest).
    struct IdentityDetail { std::string saved, current; };
    [[nodiscard]] static std::optional<std::vector<std::uint8_t>> with_current_identity_detail(
        std::span<const std::uint8_t> saved, std::span<const std::uint8_t> current, IdentityDetail* detail = nullptr);
private:
    friend class Engine;
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> encode(Engine&) const;
    [[nodiscard]] core::Result<void> validate(const Engine&, const detail::WorldView* completed_view = nullptr) const;
    std::shared_ptr<Engine> engine_;
    std::string content_identity_, identity_detail_;
};
} // namespace eawr::script::foc::ai
