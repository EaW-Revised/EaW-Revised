#pragma once

#include "eawr/campaign/setup.hpp"

namespace eawr::campaign {
// WGEP-27 / PU-14: the galactic human build-queue cap from the `Max_Build_Queue` GameConstants text (`std::nullopt` when the tag is
// absent). Stock data does not author the tag; the original then keeps its built-in default 5 (PU-14, debug build; WGEP-27), as does
// an empty or `TBD` placeholder. An authored value is read as the retail signed integer: zero and negative values are accepted
// as 0 (retail refuses every human buy then, WGEP-174); a value above 62 is refused with the cap in the message (the original's
// saves break once a queue holds 63 entries).
[[nodiscard]] core::Result<std::uint32_t> galactic_human_queue_cap(std::optional<std::string_view> authored);
[[nodiscard]] core::Result<void> validate_live_campaign_seats(const data::galactic::GalacticData&,
    std::span<const CampaignPlayerBinding>, std::span<const sim::galactic::Seat>);
// Prepare immutable stock providers. The root owns the placement/control pass;
// callers retain it through live-session startup and ordinary child return.
[[nodiscard]] core::Result<CampaignSetupServices> prepare_live_campaign_services(
    const vfs::Vfs&, const data::Catalog&, const data::galactic::GalacticData&,
    const units::GalacticTypeTable&, const CampaignSetupPlan&, std::string_view difficulty);
} // namespace eawr::campaign
