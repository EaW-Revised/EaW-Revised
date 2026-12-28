#pragma once
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/load_notes.hpp"

namespace eawr::campaign {
[[nodiscard]] core::Result<void> prepare_corruption_host(const data::Catalog&, const CampaignSetupPlan&,
    const sim::galactic::GalacticSetup&, sim::galactic::GalacticAbilitySetup&,
    const std::function<sim::galactic::TypeId(std::string_view)>& identity, core::LoadNoteBuffer* notes = nullptr);
// Fresh inputs only. The corruption/hero owning service supplies current type,
// siphon, piracy and buyer presence after startup; this loader does not poll it.
[[nodiscard]] core::Result<sim::galactic::EconomyCorruptionState> prepare_corruption_economy(
    const vfs::Vfs&, const data::Catalog&, const CampaignSetupPlan&, const sim::galactic::GalacticSetup&, core::LoadNoteBuffer* notes = nullptr);
[[nodiscard]] core::Result<sim::galactic::EconomyCorruptionState> prepare_corruption_economy(
    const data::XmlDocument& constants, const data::XmlDocument& market,
    const data::Catalog&, const CampaignSetupPlan&, const sim::galactic::GalacticSetup&, core::LoadNoteBuffer* notes = nullptr);
// WGEP-138/139: the registered black-market item names in registration order; the item with ordinal N (1-based, skipped
// items included) has the id prepare_corruption_economy gives it.
[[nodiscard]] core::Result<std::vector<std::string>> load_black_market_item_names(const vfs::Vfs&);
[[nodiscard]] core::Result<sim::galactic::BlackMarketBuyer> prepare_black_market_buyer(
    const data::Catalog&, std::string_view original_type, sim::EntityId, sim::galactic::PlayerId,
    bool opposing_planet, core::LoadNoteBuffer* notes = nullptr);
// WGEP-107, LSA-28: the two respawn lists of a buyer or slicer ability, indexed by tech level. Each entry is a retail float.
// Unless both hold five entries, each all zero or all positive, and no minimum is above its maximum, both are empty; a note says so.
struct RespawnLists {
    std::vector<sim::math::Fixed> low, high;
};
// The slicer's lists; an ability that authors neither has no times of its own (WGCH-36). A time past slicer_longest_absence
// is held there: the hero stays away as authored, never the default respawn time an empty list would select.
inline constexpr sim::math::Fixed slicer_longest_absence = sim::math::Fixed::from_raw(std::int64_t{1} << 56); // doubled (WGCH-34) and in frames it still fits
[[nodiscard]] RespawnLists read_slicer_respawn_lists(const data::XmlNode& slicer, std::string_view original_type,
    core::LoadNoteBuffer* notes = nullptr);
// LSA-27: the note of a type whose authored credit halt of zero or less became ten seconds (units::galactic_economic_table).
void note_credit_halt(const units::GalacticEconomicTable&, std::string_view type, core::LoadNoteBuffer* notes);
} // namespace eawr::campaign
