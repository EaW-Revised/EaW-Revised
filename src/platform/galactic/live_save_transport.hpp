#pragma once
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/sim/galactic/offer_pool.hpp"

#include <array>
#include <span>

namespace eawr::platform::save_detail {
// Unexecuted local transport input is outside the completed simulation hash.
// The checkpoint container's integrity digest still covers this optional section.
inline constexpr std::uint16_t input_section = 0x8001;
struct Input {
    std::vector<LiveGameOrder> orders;
    std::vector<sim::galactic::GameCommand> commands;
};
using InputWindows = std::array<sim::galactic::ReplayCommandWindow, 2>;
[[nodiscard]] core::Result<InputWindows> input_windows(std::uint64_t frontier, const Input&);
[[nodiscard]] core::Result<checkpoint::Section> input_section_from(const InputWindows&, bool pooled);
// The section's two recordings carry the setup. With a pool (version 4) its production offer tables are written as
// indices into that pool, which must be the pool of the checkpoint the section joins (decode_input reads it from the
// container's offer-pool section); without one (version 3) the tables stay inline. A table the pool lacks is refused.
[[nodiscard]] core::Result<checkpoint::Section> encode_input(
    const sim::galactic::GalacticSetup&, std::uint64_t, const Input&, sim::galactic::OfferPool* pool = nullptr);
// The offer pool of a galaxy checkpoint container (its required section 21).
[[nodiscard]] core::Result<sim::galactic::OfferPool> read_offer_pool(const checkpoint::Checkpoint&);
[[nodiscard]] core::Result<Input> decode_input(const checkpoint::Checkpoint&);
// WGP-190 section 0x8002: authored identity and accepted custom startup values (never hashed). Version 3; version 4 only for a
// campaign that always auto-resolves, version 5 only for a save of one PC (#8876), so every other save keeps its bytes.
// Null when the session has no authored campaign or the seat's player has no faction name. `seats` is the session's current table:
// a human who joined a loaded save (#7869) has no seat in the setup.
[[nodiscard]] std::optional<LiveSaveCampaign> save_campaign(const LiveSaveOptions&,
    std::span<const sim::galactic::Seat> seats, sim::galactic::SeatId);
[[nodiscard]] checkpoint::Section encode_campaign(const LiveSaveCampaign&);
// #9796 section 0x8004: who held each logical seat (never hashed). Null when the session records no seating.
// `changes`: the names that replace the start's for the seats somebody else took since.
[[nodiscard]] std::optional<checkpoint::Section> seating_section(const LiveSaveOptions&, const std::vector<LiveSaveSeating>& changes = {});
// Absent section: no identity. A present but malformed section fails.
[[nodiscard]] core::Result<std::optional<LiveSaveCampaign>> decode_campaign(const checkpoint::Checkpoint&);
// DC-7 #8374: a multiplayer game whose agreed setup has the host's cheats switch on. It counts as cheated from its start. The
// setup is fixed at Start and is part of every save, so the mark needs no record of its own. A single-player game never matches.
[[nodiscard]] inline bool host_allowed_cheats(const sim::galactic::GalacticSetup& setup) noexcept {
    return setup.debug_commands && setup.uses_network_transport();
}
} // namespace eawr::platform::save_detail
