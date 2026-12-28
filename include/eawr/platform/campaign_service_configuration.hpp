#pragma once

#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/campaign_loading_view.hpp"
#include "eawr/platform/campaign_tactical_view.hpp"
#include "eawr/platform/campaign_end_view.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/core/prepared_content.hpp"

#include <cstdint>
#include <functional>
#include <span>

namespace eawr::campaign { class CampaignSetupPlan; }
namespace eawr::data::galactic { struct GalacticData; }

namespace eawr::platform {
struct PreparedCampaignBattle;
class SaveNames;

// Derive presentation policy from the agreed campaign plan, including after restore.
[[nodiscard]] std::optional<CampaignRetreatPolicy> campaign_retreat_policy(
    const campaign::CampaignSetupPlan&, const data::galactic::GalacticData&,
    const campaign::ConflictRecord&, const std::map<sim::galactic::TypeId, bool>&);

// Engine-owned configuration, deliberately separate from the presentation-safe
// live facade. Runs before its simulation thread; captured services outlive stop().
struct CampaignServiceConfiguration {
    core::PreparedContentIdentity provider_identity{}; // Zero digest outside new MP preparation; layer names are diagnostic only.
    // WGP-97/105/111: named owning scoring and authored faction/movie provider.
    // Called once per admitted local player, before shutdown. No tactical scores
    // or guessed faction movie names substitute for an absent provider.
    std::function<core::Result<CampaignEndInputs>(const campaign::GameSession&,
        const sim::galactic::CampaignResult&, sim::galactic::PlayerId)> campaign_end_inputs;
    CampaignEndingMode ending_mode{CampaignEndingMode::solo};
    std::function<core::Result<void>(campaign::GameSession&)> configure;
    // Installs a fresh native AI owner before the simulation thread starts.
    // prepare_load uses it at the restored boundary when restore has no override.
    std::function<core::Result<void>(campaign::GameSession&)> configure_native_ai;
    checkpoint::GameLoadOptions restore;
    // Pre-story-only checkpoints have no native owner and need their original
    // object-only scheduler when loaded from an already running campaign.
    std::optional<checkpoint::GameLoadOptions> restore_without_native;
    std::function<core::Result<std::shared_ptr<const PreparedCampaignBattle>>(const campaign::ConflictRecord&)> presentation;
    std::function<core::Result<void>(const campaign::ConflictRecord&)> tactical_capability;
    std::function<std::optional<CampaignRetreatPolicy>(const campaign::ConflictRecord&)> retreat_policy;
    // WGP-161: copied before presentation preparation. The owning provider may
    // supply current-model and retained mission/map facts absent from the record.
    std::function<CampaignLoadingDescriptor(const campaign::ConflictRecord&,
        const sim::galactic::GalacticSnapshot&)> loading_descriptor;
    // Optional native progress producer. Legacy presentation emits no guessed
    // milestones; its verified result still supplies the preparation outcome.
    // The reporter is synchronous and must not be retained after this call.
    std::function<core::Result<std::shared_ptr<const PreparedCampaignBattle>>(
        const campaign::ConflictRecord&, const CampaignLoadingReporter&)> loading_presentation;
    // #10153: the setup seed these services were prepared for. The AI runtime, the story and object scripts, the
    // auto-resolver and battle entry all hold it, so prepare_load restores a save of this campaign that was started from
    // another seed with services prepared again by `for_seed` (given that seed and the save's bytes). Null: the
    // restore uses these services whatever the save's seed.
    std::uint64_t seed{};
    std::function<core::Result<std::shared_ptr<const CampaignServiceConfiguration>>(
        std::uint64_t seed, std::span<const std::uint8_t> checkpoint)> for_seed;
    // The names behind this campaign's numbers and the text of its mod scripts, written into every save (optional sections 0x8005
    // and 0x8006). Null for a synthetic galaxy.
    std::shared_ptr<const SaveNames> save_names;
};

} // namespace eawr::platform
