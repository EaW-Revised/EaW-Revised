#pragma once

// Who holds each planet when a campaign starts, read from the campaign data alone (no galaxy load), for the galaxy
// preview. The session's own placement and political control stay the authority in a running game.

#include "eawr/data/galactic/galactic_data.hpp"

#include <string>
#include <vector>

namespace eawr::data { class Catalog; }

namespace eawr::campaign {

// One faction name per entry of `campaign.planets`, empty for a planet nobody holds. The starting forces go through the
// setup's own placement and political control, over only the types the campaign names.
[[nodiscard]] std::vector<std::string> campaign_start_owners(const data::galactic::GalacticData& data,
                                                             const data::Catalog& catalog,
                                                             const data::galactic::Campaign& campaign);

} // namespace eawr::campaign
