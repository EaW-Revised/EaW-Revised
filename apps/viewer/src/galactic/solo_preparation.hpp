#pragma once

#include "early_preparation.hpp"
#include "galaxy_snapshot_stub.hpp"

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/presentation/ui/front_end.hpp"
#include "eawr/units/galactic_types.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace eawr::presentation::godot_backend {

struct BattleContent;

// WGP-68..71: the accepted options of the setup page as the campaign setup takes them; heroes stay allowed.
[[nodiscard]] campaign::CampaignCustomOptions solo_custom_options(const presentation::ui::CampaignStartRequest::Economy& economy);

// Everything a fresh solo campaign preparation is made from. Start and the early preparation build it with the same function,
// so equal requests mean equal arguments to PreparedLiveCampaign::create (the seed is drawn once, by whoever prepares).
struct SoloRequest final {
    bool space_fleet_grouping{};
    std::shared_ptr<const BattleContent> content; // the mounted chain: one instance, one Vfs and catalog
    std::string campaign;                          // the authored entry, which also names the player's faction
    std::string difficulty_level;
    std::optional<presentation::ui::CampaignStartRequest::Economy> economy;
    std::uint32_t seat{};
    bool coop_preview{};
    bool native_ai{};
    bool all_ai{};
    bool fixed_run{};
    std::optional<std::uint64_t> requested_seed;

    [[nodiscard]] bool same(const SoloRequest& other) const noexcept;
};

struct SoloPrepared final {
    std::unique_ptr<platform::PreparedLiveCampaign> campaign;
    std::uint64_t seed{};
    std::string difficulty;
};

// The campaign's players, seats and types from the scene's snapshot (after its seats are configured).
struct SoloRoster final {
    units::GalacticTypeTable types;
    std::map<sim::galactic::TypeId, std::string> type_names;
    std::uint64_t neutral_owner{};
};
[[nodiscard]] SoloRoster bind_campaign_roster(campaign::CampaignSetupOptions& options,
    const viewer::galactic::GalaxySnapshotStub& snapshot, const data::galactic::GalacticData& tables,
    const data::Catalog& catalog, const std::string& campaign, bool all_ai);

// Engine-free; any thread. Nothing on a refusal: Start then prepares as usual and reports it.
[[nodiscard]] std::optional<SoloPrepared> prepare_solo_campaign(const SoloRequest& request,
    const std::atomic<bool>* abandoned = nullptr);

// One early preparation at a time, for the campaign the selection screen shows. Main thread only.
class SoloPreparation final : public viewer::galactic::EarlyPreparation<SoloRequest, SoloPrepared> {
public:
    SoloPreparation();
};

} // namespace eawr::presentation::godot_backend
