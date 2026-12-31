#pragma once

#include "eawr/campaign/conflict.hpp"
#include "eawr/script/foc/galactic_ai.hpp"
#include "eawr/script/foc/galactic_ai_lane_role.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"
#include "eawr/sim/galactic/snapshot.hpp"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::foc::ai { class GalacticFunding; }

namespace eawr::script::foc::ai { class GalacticWorld; }
namespace eawr::campaign {
class GameSession;
// WGA-50..56: retained plan listeners observe actual admission/return. They do
// not choose the battle result or service the frozen parent manager.
enum class GalacticAiBattleKind : std::uint8_t { entered, returned }; // entered selects a real tactical child
struct GalacticAiBattleNotice {
    GalacticAiBattleKind kind{};
    std::uint64_t synchronization_tick{};
    const ConflictRecord& conflict;
    const sim::galactic::GalacticSnapshot& world;
    // Current finalized result at committed return. latest_tactical_result()
    // is published after this notice; listeners must consume this pointer.
    const BattleResult* result{};
    bool auto_resolve{};
};
// The same facts as GalacticAiBattleNotice with owned storage, for a holder that outlives the notifying call (tests keep one;
// the session hands its notice over directly). view() hands the borrowed form to the listener.
struct OwnedGalacticAiBattleNotice {
    GalacticAiBattleKind kind{};
    std::uint64_t synchronization_tick{};
    ConflictRecord conflict;
    std::shared_ptr<const sim::galactic::GalacticSnapshot> world;
    std::optional<BattleResult> result;
    bool auto_resolve{};
    [[nodiscard]] GalacticAiBattleNotice view() const {
        return GalacticAiBattleNotice{kind, synchronization_tick, conflict, *world, result ? &*result : nullptr, auto_resolve};
    }
};
// What the native AI battle listener reads of a notice (async lane inbox, A2.1). Owned plain data, so the AI side can apply it at its
// next window start and a save can hold it: the conflict keeps its identity, layer, planet, invader, defender and each force's id, owner, parent and
// carrier; the result keeps its conflict, winner, retreat player and each force's id and disposition; `fleets` lists, ascending, the
// fleets of the notice's world that a force names as its id, parent or carrier. Observers of the full notice read GalacticAiBattleNotice.
struct GalacticAiBattleFacts {
    GalacticAiBattleKind kind{};
    std::uint64_t synchronization_tick{};
    ConflictRecord conflict;
    std::optional<BattleResult> result;
    bool auto_resolve{};
    std::vector<sim::EntityId> fleets;
    std::vector<sim::EntityId> orbiting; // fleets in orbit of conflict.planet at the notice, ascending (a return resumes them)
    friend bool operator==(const GalacticAiBattleFacts&, const GalacticAiBattleFacts&) = default;
};
[[nodiscard]] GalacticAiBattleFacts galactic_ai_battle_facts(const GalacticAiBattleNotice&);
// What the runtime's battle listener records for the AI's "time since" values (WGA-517/518, GGL-02).
void record_galactic_ai_conflict(script::foc::ai::GalacticWorld&, const GalacticAiBattleFacts&);
struct GalacticAiServices {
    std::shared_ptr<script::foc::galactic_ai::StateContributor> state;
    std::function<core::Result<void>(const GalacticAiBattleNotice&)> battle;
    bool controllers_installed{true}; // Runtime-only status; the state owner can instead serve story scripts alone.
    // WGA-80, #13520: binds the galaxy as it stands for the questions of the battle in progress. The session calls it at the ticks every
    // machine agrees on: when the battle is entered, at an accepted save inside it, and when such a save is loaded.
    std::function<core::Result<void>()> bind_battle_galaxy{};
};
// Fresh native owners are constructed after world/child/Lua reconstruction.
// Restore publishes perception before goals, goals before funding, funding
// before execution reservations/routes, then producer billing identities.
struct GalacticAiContributors {
    std::shared_ptr<script::foc::galactic_ai::StateContributor> lifecycle, perception, goals;
    std::shared_ptr<script::foc::ai::GalacticFunding> funding;
    std::shared_ptr<script::foc::galactic_ai::StateContributor> execution, production;
    // Live goal identities are restored before this check. Dead obligations
    // may outlive their goals and must not be discarded for missing live IDs.
    std::function<core::Result<void>(const std::map<sim::galactic::PlayerId, sim::galactic::funding::Ledger>&)> validate_funding;
    // Qualified retained providers restore after parent/goals/funding, before
    // execution consumers. Identity keys also enter the canonical native hash.
    std::map<std::string, std::shared_ptr<script::foc::galactic_ai::StateContributor>, std::less<>> external;
    // Publish derived copies of the decoded funding owner before external/E
    // reconstruction. The same hook runs during transactional rollback.
    std::function<core::Result<void>()> after_funding_restore;
    // Pure derived publication after every native participant is restored.
    // Failure rolls native participants back before republishing their copies.
    std::function<core::Result<void>()> after_restore;
};
class ComposedGalacticAiState final : public script::foc::galactic_ai::StateContributor {
public:
    [[nodiscard]] static core::Result<std::shared_ptr<ComposedGalacticAiState>> create(GalacticAiContributors);
    [[nodiscard]] core::Result<script::foc::galactic_ai::NativeState> capture() const override;
    [[nodiscard]] core::Result<void> restore(const script::foc::galactic_ai::NativeState&) override;
    // #8952: what the owners changed in the last restore (their documented drops), by component name.
    [[nodiscard]] std::map<std::string, std::vector<std::uint8_t>> restored_components() const override;
    [[nodiscard]] core::Result<std::string> state_hash() const override;
    [[nodiscard]] core::Result<std::string> sync_hash() const override;
    [[nodiscard]] core::Result<std::string> record_sync_hash(bool cold = false) const override;
    // The lifecycle owner (owners_[0]) knows the ticks the AI ran.
    [[nodiscard]] bool oracle_capture_due(std::uint64_t completed_tick) const noexcept override;
    // W1 S4: the per-component sync digests that sync_hash composes, recomputed now (a window publishes them at its commit).
    [[nodiscard]] core::Result<script::foc::galactic_ai::NativeDigests> sync_digests() const;
    // The same digests rebuilt cold from every owner (no caches); `only` non-empty: that one external contributor alone.
    [[nodiscard]] core::Result<script::foc::galactic_ai::NativeDigests> cold_sync_digests(std::string_view only = {}) const;
    // W1 S4: on the async schedule sync_hash composes the AI-owned digests of the newest visible publication with the named
    // sim-owned component digested live. A source that returns nullopt (no publication yet, or the reference schedule) means: all live.
    using PublishedDigests = std::function<std::optional<script::foc::galactic_ai::NativeDigests>()>;
    void bind_published_sync(PublishedDigests source, std::string live_component) {
        published_sync_ = std::move(source); live_sync_component_ = std::move(live_component);
    }
    // Deterministic work receipt, excluded from saves/hashes.
    [[nodiscard]] std::uint64_t digest_generations() const noexcept { return digest_generations_; }
    [[nodiscard]] std::uint64_t digest_requests() const noexcept { return digest_requests_; }
    [[nodiscard]] const std::array<std::uint64_t, 6>& owner_encodes() const noexcept { return owner_encodes_; }
    [[nodiscard]] std::map<std::string, std::uint64_t, std::less<>> external_encodes() const;
    [[nodiscard]] std::map<std::string, std::uint64_t, std::less<>> sync_encodes() const;
    [[nodiscard]] std::uint64_t sync_generations() const noexcept { return sync_generations_; }
    [[nodiscard]] bool full_verification_enabled() const noexcept;
    // Quiescent test diagnostics only; never saved, hashed, or read by gameplay.
    void measure_sync_owners(bool enabled) const { measure_sync_owners_ = enabled; }
    [[nodiscard]] const auto& last_sync_owner_nanoseconds() const noexcept { return sync_owner_nanoseconds_.get(); }
private:
    mutable bool measure_sync_owners_{};
    // The sync digest caches below are touched by the sim thread (the live lane component, every tick) and by the AI lane thread (the
    // window publication, once per window): each thread has its own copy so the two never share a container.
    mutable script::foc::LaneRole<std::map<std::string, std::uint64_t, std::less<>>> sync_owner_nanoseconds_;
    using Contributor = std::shared_ptr<script::foc::galactic_ai::StateContributor>;
    explicit ComposedGalacticAiState(std::array<Contributor, 6>);
    // Empty `only`: every owner and external contributor; otherwise that one external contributor alone.
    [[nodiscard]] core::Result<script::foc::galactic_ai::NativeDigests> collect_sync_digests(std::string_view only) const;
    PublishedDigests published_sync_;
    std::string live_sync_component_;
    std::array<Contributor, 6> owners_;
    std::optional<core::Diagnostic> failure_;
    struct OwnerCache {
        std::optional<std::uint64_t> revision;
        std::vector<std::uint8_t> bytes;
        std::string digest;
        std::uint64_t encodes{};
    };
    mutable std::array<OwnerCache, 6> owner_cache_;
    std::map<std::string, Contributor, std::less<>> external_;
    std::function<core::Result<void>()> after_restore_;
    mutable std::map<std::string, OwnerCache, std::less<>> external_cache_;
    mutable script::foc::LaneRole<std::map<std::string, OwnerCache, std::less<>>> sync_cache_;
    mutable std::string cached_sync_digest_;
    mutable std::uint64_t sync_generations_{};
    mutable script::foc::LaneRole<bool> sync_validation_pending_{true};
    mutable std::array<std::uint64_t, 6> owner_encodes_{};
    bool verify_hash_{};
    mutable std::string cached_digest_;
    mutable std::uint64_t digest_generations_{};
    mutable std::uint64_t digest_requests_{};
};
[[nodiscard]] core::Result<std::shared_ptr<ComposedGalacticAiState>> install_composed_galactic_ai(
    GameSession&, GalacticAiContributors,
    std::function<core::Result<void>(const GalacticAiBattleNotice&)> battle = {});
using GalacticAiContributorsFactory = std::function<core::Result<GalacticAiContributors>(sim::galactic::GalacticSession&)>;
// Optional runtime adapter for observation; canonical capture/restore/hash
// delegate to the same retained composed owner.
using GalacticAiStateAdapter = std::function<core::Result<std::shared_ptr<script::foc::galactic_ai::StateContributor>>(
    std::shared_ptr<ComposedGalacticAiState>)>;
[[nodiscard]] core::Result<std::shared_ptr<ComposedGalacticAiState>> install_composed_galactic_ai(
    GameSession&, GalacticAiContributorsFactory,
    std::function<core::Result<void>(const GalacticAiBattleNotice&)> battle = {}, GalacticAiStateAdapter = {},
    bool controllers_installed = true, std::function<core::Result<void>()> bind_battle_galaxy = {});
struct GalacticAiSave {
    std::uint64_t completed_tick{}, galactic_frame{};
    std::optional<script::foc::galactic_ai::NativeState> state;
};
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_galactic_ai_save(const GalacticAiSave&);
[[nodiscard]] core::Result<GalacticAiSave> decode_galactic_ai_save(std::span<const std::uint8_t>);
// #8946: the group lists of the goal state's identity text (documentation of the content digest, which decides) in a saved native AI
// section and in the one a restored session captured.
struct GalacticAiGoalIdentityDetail { std::string saved, current; };
// `saved` (a native AI section) with its goal component's identity text replaced by `current`'s, when both sections read, the content
// digests are the same and only the group lists differ; nullopt otherwise (including a different digest, which still refuses).
[[nodiscard]] std::optional<std::vector<std::uint8_t>> galactic_ai_with_current_goal_identity(
    std::span<const std::uint8_t> saved, std::span<const std::uint8_t> current, GalacticAiGoalIdentityDetail* detail = nullptr);
} // namespace eawr::campaign
