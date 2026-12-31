#pragma once

#include "eawr/campaign/pending_retreat_default.hpp"
#include "eawr/net/galactic_setup.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/sim/galactic/mp_lobby_catalog.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// GCMP-07 (#4363, M-GC1): the lobby's Galactic Conquest mode. The lobby core is mode-agnostic (LobbyGame is a
// map string and opaque options); this layer gives those bytes a second meaning. The host owns the mode: a
// room's options either start with the skirmish text v1 (a digit, unchanged since the LAN wave) or with the tag
// below, so every peer reads the same mode from the same revision and a skirmish room's bytes never move.
//
// A GC room names the campaign in LobbyGame::map and the agreed choices in the options. A seat's selection means:
// `slot` = the faction row it plays (the row's player ID), `faction` = that row's authored name, `team` = the
// human side (1..galactic_lobby_max_human_sides, the row's rank among the host's human rows), `colour` unused (zero).
// Several seats may share one row (a co-op side; eight humans in all, galactic_max_human_seats). The room shows a row
// for every playable faction of the campaign (D8, #8071): a row nobody holds is an AI faction, and a player takes a row
// (claims it) to make it a human side; the number of human sides (not of humans, #8820) is bounded by the campaign's playable rows and by
// galactic_lobby_max_human_sides. A planned row nobody takes at Start is an AI faction too.
namespace eawr::net {

inline constexpr std::string_view galactic_lobby_options_tag = "gc";
// The line a room shows while a campaign is being prepared (#7198): the bound it names is preparation_timeout_minutes, the same
// value the deadline uses. The elapsed time is shown in whole seconds. The lines stay short: the lobby shows the counter in place
// and puts it in chat only when the line is new (presentation::ui::StatusChatThrottle).
[[nodiscard]] std::string galactic_prepare_wait_text(bool host_waits, std::uint64_t elapsed_seconds);
// Added once, to the host's first preparation line in chat: the room refuses changes until preparation ends.
inline constexpr std::string_view galactic_prepare_locked_note = "Room locked while preparing.";
// gc3 added the host's cheats flag (DC-7 #8374); gc4 adds the room's retreat rule after it (DEV-43 #9634). One format per build: the
// rule is a field of every text (off = 0). gc5 adds the story-event rule after the retreat rule (WST-D1), gc6 the fleet grouping rule
// and gc7 the auto-resolve rules (#3148) after it; only the current version decodes.
inline constexpr unsigned galactic_lobby_options_version = 7;
// The auto-resolve option (WAR-01: 0 always, 1 never, 2 ask, 3 overwhelming odds). A campaign room offers Always and Ask only, and any
// value but 0 is Ask (WGP-71). A new room and the dialog's Defaults start at Ask (WGP-70); whether the original's room starts at the
// data's MP_Default_Allow_Auto_Resolve instead is not established (#11872).
inline constexpr std::uint32_t galactic_lobby_auto_resolve_always = 0;
inline constexpr std::uint32_t galactic_lobby_default_auto_resolve = 2;
inline constexpr std::uint32_t galactic_lobby_max_auto_resolve = 3;
// Battle-vote timeout, a host setting (#6156, owner D9): seconds a battle vote waits between different human sides. A room's
// default is the campaign data's vote-timeout GameConstants tag (a mod overrides it; see the vote walk, WAR-74). Owner decision
// 2026-11-30 retired D11's fixed project default. The host's range is below. Players on one side never vote against a clock
// (GameSession::untimed_votes).
inline constexpr std::uint32_t galactic_lobby_min_vote_timeout = 5;
inline constexpr std::uint32_t galactic_lobby_max_vote_timeout = 120;
[[nodiscard]] constexpr std::uint32_t galactic_lobby_clamp_vote_timeout(const std::int64_t seconds) noexcept {
    return seconds < galactic_lobby_min_vote_timeout ? galactic_lobby_min_vote_timeout
        : seconds > galactic_lobby_max_vote_timeout ? galactic_lobby_max_vote_timeout : static_cast<std::uint32_t>(seconds);
}
// Owner decision D5 (#4358) is open: what a human faction becomes when its side empties. Plan recommendation: AI.
inline constexpr sim::galactic::FactionControl galactic_lobby_default_dropout = sim::galactic::FactionControl::ai;
// Lobby rule (D1, #8071): at most galactic_max_human_sides human sides, at most galactic_max_human_seats humans in total.
// The campaign's playable rows bound the human SIDES (#8820: not the humans, who share a side past the last free row); this is the
// room-independent ceiling.
inline constexpr std::size_t galactic_lobby_max_human_sides = sim::galactic::galactic_max_human_sides;

// Whether the staging dialog draws a row for this faction. A row no player can take whose AI seat runs no controller (Neutral,
// or an ambient faction the entry assigns nothing) is not drawn: it has neither a player nor an AI to name.
[[nodiscard]] bool galactic_lobby_row_drawn(const sim::galactic::MpLobbyFaction& faction) noexcept;

// The most human rows a room of `campaign` may plan when the staging dialog has `dialog_rows` player rows (0: no dialog, no
// limit but the ceiling). Every planned row is drawn: when the campaign has more drawn factions than the dialog has rows, the
// last row is kept for the "+N AI factions" line, so one row fewer can be a player. Never above galactic_lobby_max_human_sides.
// A claim that would plan more rows is refused with a message, so no seat is ever on a row the dialog does not draw.
[[nodiscard]] std::size_t galactic_lobby_human_row_limit(const sim::galactic::MpLobbyCampaign& campaign, std::size_t dialog_rows) noexcept;

// The most humans a campaign room is opened for (its capacity, #8130, #8820, #8853): nobody picks a player count in advance, so every
// campaign, multiplayer (versus) or co-op, opens at the seat limit whatever its faction count: the factions bound the human SIDES, and a
// human past the last free faction shares a side as a co-op seat (a co-op campaign's one side takes them all). The staging dialog's row
// count does not bound it: a shared row's stacked cells each list every human of the row (#8020).
// At least two, at most `seat_limit` (the transport's seats) and the human seat ceiling (eight).
[[nodiscard]] std::uint32_t galactic_lobby_max_humans(const sim::galactic::MpLobbyCampaign& campaign, std::uint32_t seat_limit) noexcept;

// The transport seats a campaign room opens with, LAN and online alike (#8820): always the seat limit (at most eight), whatever campaign
// the host picks. The selected campaign still bounds admission (`galactic_lobby_has_admission_space`). An online room is published with
// this size, so the relay and every peer agree on it before a campaign is known.
[[nodiscard]] std::uint32_t galactic_lobby_room_capacity(std::uint32_t seat_limit) noexcept;

[[nodiscard]] bool galactic_lobby_has_admission_space(const sim::galactic::MpLobbyCampaign& campaign,
    std::uint32_t transport_capacity, std::size_t occupied) noexcept;

// The row a new campaign room opens on (#8497): the campaign the host last picked (so a room opened again keeps its mode,
// Multiplayer or Co-op) while the catalog still lists it with a playable faction, else the catalog's first row with one (the
// catalog order puts multiplayer rows first). Nullptr when no row can host.
[[nodiscard]] const sim::galactic::MpLobbyCampaign* galactic_lobby_host_campaign(std::span<const sim::galactic::MpLobbyCampaign> campaigns,
    std::string_view preferred) noexcept;

enum class LobbyGameMode : std::uint8_t { skirmish, galactic };
// Which text the room's options carry. An empty or unrecognised option blob is a skirmish room (its own codec refuses it).
[[nodiscard]] LobbyGameMode lobby_game_mode(const LobbyGame& game) noexcept;
// The ready rules of a room, per room type (docs/net-online-lobby.md, Ready). The one switch: every place that asks reads it here.
struct LobbyReadyRules {
    // The host's seat is ready for as long as the room exists: its Start is its acceptance, so it has no Accept (#8887).
    bool host_always_ready{};
    // Owner order 2026-12-24: an acceptance survives every edit but those `lobby_edit_resets_ready` names, whoever made the edit, and
    // a Ready that crosses such an edit on its way to the host counts. Off: a game edit clears every seat and a changed seat its own.
    bool edits_keep_ready{};
};
[[nodiscard]] constexpr LobbyReadyRules lobby_ready_rules(const LobbyGameMode mode) noexcept {
    const bool campaign = mode == LobbyGameMode::galactic;
    return {.host_always_ready = campaign, .edits_keep_ready = campaign};
}
// Whether replacing the room's game `before` by `after` withdraws every acceptance. A room type without `edits_keep_ready`: any
// difference. A campaign room: another campaign, or cheats switched on. The rows (factions, AI players), the AI difficulty and the other
// options do not. Choosing a saved game always does; its caller says so (LobbyReadyEffect::reset).
[[nodiscard]] bool lobby_edit_resets_ready(const LobbyGame& before, const LobbyGame& after);

// One faction row of the room: the campaign's faction, whether humans may hold it and what it becomes when its
// last human leaves (WGS-P04).
struct GalacticLobbyRow {
    sim::galactic::PlayerId player{};
    sim::galactic::FactionId faction_id{};
    std::uint32_t flags{};
    std::string faction;
    bool human{}; // a human side holds this faction
    sim::galactic::FactionControl dropout{galactic_lobby_default_dropout};
    friend bool operator==(const GalacticLobbyRow&, const GalacticLobbyRow&) = default;
};

struct GalacticLobbyOptions {
    std::string campaign;       // LobbyGame::map
    std::string difficulty;
    std::uint64_t input_delay{3};
    std::uint64_t seed{};       // the session seed every peer derives the galaxy and the AI draws from
    // WGS-13/14 custom settings; without `custom` every value stays zero and heroes stay on (the roster rule).
    bool custom{};
    std::int64_t credits{}, starting_tech{}, maximum_tech{};
    bool allow_heroes{true};
    // WAR-01 / WGP-71: 0 resolves every battle of the campaign at once, without a prompt; any other value asks. The roster and the
    // setup offer carry it to every peer (MpRoster::auto_resolve_always).
    std::uint32_t auto_resolve{galactic_lobby_default_auto_resolve};
    // Seconds a battle vote waits between different human sides (#6156). The host sets it, every peer arms the same tick
    // count from it. A new room starts at the campaign data's vote-dialog tag AutoResolveVoteDefaultTimeOut (owner decision
    // 2026-11-30; bounded by the roster maximum, not by the host range). A resumed save shows the value it recorded, which can lie outside the host range.
    std::uint32_t vote_timeout{}; // set from the campaign data by default_galactic_lobby_options
    // DC-7 #8374: the lobby host's "cheats permitted" setting, the ONE input for a multiplayer campaign's debug-command
    // permission (GalacticSetup::debug_commands, which GC battles also take as their tactical permission). Off by
    // default; carried in the roster and the setup offer, fixed at Start, and a resumed save shows the value it recorded.
    bool cheats_permitted{};
    // DEV-43 (#9634): the room rule "Retreat is offered at the battle prompt", set by the lobby host and carried to every peer in the
    // staging options, the roster and the setup offer; it becomes GalacticSetup::pending_retreat_allowed. A MISSING value is off (the
    // original's prompt): this struct and a saved game's roster (replay header or checkpoint without the flag) read as off. A NEW room opens with
    // the project's default instead (`apply_new_room_defaults`, owner decision 2026-12-08: on); a resumed save shows the value it recorded.
    bool pending_retreat{};
    // WST-D1: story events without the `Multiplayer` flag run in this room. No lobby control: the host's RevisedFeatures.xml value.
    bool untagged_story_events{};
    bool space_fleet_grouping{};
    // #3148: the host's auto-resolve rules; the host's value counts, on the same path as the retreat rule.
    sim::galactic::AutoResolveSelection auto_resolve_selection{};
    std::vector<GalacticLobbyRow> rows;
    friend bool operator==(const GalacticLobbyOptions&, const GalacticLobbyOptions&) = default;
};

// #14110: the auto-resolve rules a host picks for a room. The original has no difficulty switch, so its value is always the default one
// and an Original room stays byte-equal to a room from before the choice. The fingerprint is stamped from the mounted file at Start.
[[nodiscard]] inline sim::galactic::AutoResolveSelection galactic_lobby_auto_resolve_rules(const bool modern, const bool difficulty) noexcept {
    sim::galactic::AutoResolveSelection rules;
    if (!modern) return rules;
    rules.solver = sim::galactic::AutoResolveSolverId::modern;
    rules.version = sim::galactic::auto_resolve_modern_version;
    rules.difficulty_modifiers = difficulty;
    return rules;
}

// The retreat rule of a NEW room: the project's one default (campaign::pending_retreat_default_on). Called by the host's lobby when it
// opens a room; the options factory below and every decoder keep a missing value off, so a saved game, an old text or an old offer is
// never changed by the default.
// The viewer passes its feature file's values instead (RF-07).
inline void apply_new_room_defaults(GalacticLobbyOptions& options, const bool pending_retreat = eawr::campaign::pending_retreat_default_on,
    const bool untagged_story_events = false, const sim::galactic::AutoResolveSelection& auto_resolve_rules = {}) noexcept {
    options.pending_retreat = pending_retreat;
    options.untagged_story_events = untagged_story_events;
    options.auto_resolve_selection = auto_resolve_rules;
}

// Canonical text, same style as the skirmish v1 codec (the room rules follow `<cheats>`): `gc7 <delay> <seed> <auto resolve> <vote timeout> <cheats> <pending retreat> <story events> <grouping> <solver>
// <solver version> <fingerprint> <difficulty modifiers> <custom> <credits>
// <start tech> <max tech> <heroes> "<difficulty>" <row count>` then per row `<player> <faction id> <flags>
// "<faction>" <human> <dropout>`. Decode accepts only bytes that re-encode to themselves; an unknown version is
// refused by name.
[[nodiscard]] core::Result<LobbyGame> encode_galactic_lobby_game(const GalacticLobbyOptions& options);
[[nodiscard]] core::Result<GalacticLobbyOptions> decode_galactic_lobby_game(const LobbyGame& game);

// The one place a host draws a session seed: random, and 32-bit because the AI perception seed is (the world-generation
// seed rule). Every host path (lobby screen, acceptance run) uses it, so none can hand out a seed the AI setup refuses.
[[nodiscard]] std::uint64_t draw_galactic_session_seed();

// The options a host starts a room with: the campaign's factions as rows, the first `planned_humans` playable ones planned
// for a player (default one: the host's own row; every other playable row starts as an AI faction and a player takes it,
// D8), stock custom settings off. `planned_humans` is clamped to 1..galactic_lobby_max_human_sides and to the campaign's
// playable rows; a co-op campaign (single-player rules) always plans exactly one. Fails when the campaign has no playable faction.
[[nodiscard]] core::Result<GalacticLobbyOptions> default_galactic_lobby_options(
    const sim::galactic::MpLobbyCampaign& campaign, std::string_view difficulty, std::uint64_t seed,
    std::uint64_t input_delay = 3, std::size_t planned_humans = 1);

// The credits and tech the host's options dialog shows (WGP-68..70). Custom settings on: the room's own values, held to the
// campaign's limits. Off: what the campaign authors for the host's faction row, unclamped (stock credits of 12000 lie above the
// limit of 10000); the dialog clamps them when the host switches custom settings on.
[[nodiscard]] sim::galactic::MpLobbyCustomValues galactic_lobby_custom_values(const sim::galactic::MpLobbyCampaign& campaign,
    const GalacticLobbyOptions& options, sim::galactic::PlayerId row);
// Custom settings outside the campaign's limits, refused with the limits named. The host's dialog asks on Accept and every peer at
// Ready and Start (validate_galactic_lobby).
[[nodiscard]] core::Result<void> check_galactic_custom_limits(const sim::galactic::MpLobbyCampaign& campaign, const GalacticLobbyOptions& options);
// "credits 0 to 10000, tech levels 1 to 5", for the refusal and the dialog's tooltip.
[[nodiscard]] std::string galactic_custom_limits_text(const sim::galactic::MpLobbyCampaign& campaign);

// The stock AI caption level a room difficulty name stands for ("Easy_Default" -> easy, "Normal_Default" -> normal,
// "Hard_Default" -> hard; case-insensitive prefix). Nothing for a mod's own name: the lobby shows that name as authored.
// The room has one difficulty, so every AI seat caption comes from this, never from a fixed "Medium".
enum class GalacticAiCaption : std::uint8_t { easy, normal, hard };
[[nodiscard]] std::optional<GalacticAiCaption> galactic_ai_caption(std::string_view difficulty) noexcept;
// The level a lobby SHOWS for a room difficulty whose campaign entry list is not at hand (a room of a campaign this install lacks): the stock
// caption level when the name has one, else the level named by the name's first word (Medium_Skirmish -> normal, Hard_Story -> hard), else
// normal. Never a raw entry name: the lobby words a difficulty as Easy, Normal or Hard (or the stack's own text for that level).
[[nodiscard]] GalacticAiCaption galactic_ai_display_level(std::string_view difficulty) noexcept;
// The text keys the AI captions are worded under (the stock Easy / Medium / Hard AI player names, which a mod may reword), and the plain
// words a lobby shows for a key when its text stack words none: Easy, Normal or Hard (anything else reads Normal).
[[nodiscard]] std::string_view galactic_ai_caption_key(GalacticAiCaption level) noexcept;
[[nodiscard]] std::string_view galactic_ai_caption_words(std::string_view key) noexcept;

// The human side (1..galactic_lobby_max_human_sides) a faction row forms: the row's rank among the host's human rows. Nothing for an AI row
// or a player ID the room does not list. A seat's `team` is this value; a seat's `faction` is the row's name.
[[nodiscard]] std::optional<sim::galactic::HumanSideId> galactic_lobby_side(const GalacticLobbyOptions& options,
    sim::galactic::PlayerId player) noexcept;

// Staging validation. Run on the lobby's validate hook for a GC room: refuses a campaign that is not in the
// local multiplayer list, rows that differ from local content, a human row on an unplayable or neutral faction,
// more human sides than the ceiling, more seats than the human seat limit, seats outside the planned rows, two sides on one faction and, when `starting`, everything
// the setup offer would refuse (galactic_roster_draft + validate_mp_roster: at least two humans, at most eight,
// a lead per side). Editable staging may be incomplete.
// `dialog_rows` is the host's staging dialog (galactic_lobby_human_row_limit); 0 when there is none.
[[nodiscard]] core::Result<void> validate_galactic_lobby(const LobbySnapshot& snapshot, bool starting,
    std::span<const sim::galactic::MpLobbyCampaign> catalog, std::size_t dialog_rows = 0);

// #6134: the options after the seat of `peer` sits on faction row `slot`, for a row that is not planned for a player yet.
// The row becomes a planned (human) row; the row the seat leaves is closed when no other seat holds it, so the number of
// human sides does not grow when a guest moves to a free faction. Nothing when the row cannot be held (unplayable, neutral,
// unknown) or the move would plan more human sides than a campaign game has (galactic_lobby_max_human_sides). A row that
// is already planned is unchanged.
// `before` is the room as it was, so the seat's old row and the other holders are known.
[[nodiscard]] std::optional<GalacticLobbyOptions> galactic_lobby_options_with_seat_on(const GalacticLobbyOptions& options,
    const sim::galactic::MpLobbyCampaign& campaign, const LobbySnapshot& before, PeerIndex peer, sim::galactic::PlayerId slot,
    std::size_t dialog_rows = 0);

// The lobby's choice hook for a Galactic Conquest room (host side, while a seat edits its own choice): when the choice
// names a faction row that is not planned for a player yet, the room's rows are reshaped with galactic_lobby_options_with_seat_on
// and every seat's side and faction follow its row again, so a guest can pick any free playable faction without the host
// closing another row first. A choice that cannot be reshaped is refused with the reason (the human side ceiling). The same
// hook runs when a seat is admitted (the row a newcomer was seated on becomes a human side when it was an AI row).
[[nodiscard]] core::Result<void> follow_galactic_choice(const LobbySnapshot& before, LobbySnapshot& candidate, PeerIndex peer,
    std::span<const sim::galactic::MpLobbyCampaign> catalog, std::size_t dialog_rows = 0);

// D8 (#8071): the faction row a newcomer is seated on. In order: a row the host planned for a player that nobody holds, else
// the first playable row that is still an AI faction (the newcomer claims it, follow_galactic_choice plans it) while the human
// side ceiling allows it (never in a co-op campaign), else the planned row with the fewest seats (the lowest faction on a tie:
// a co-op seat). Nothing when the room has no planned row.
[[nodiscard]] std::optional<sim::galactic::PlayerId> galactic_lobby_newcomer_row(const GalacticLobbyOptions& options,
    const sim::galactic::MpLobbyCampaign& campaign, const LobbySnapshot& room, std::size_t dialog_rows = 0);

// The row the host's pump seats a newcomer on (#8497, #8820). A `staged` room's transport is the seat limit (`room.capacity`), so the
// selected campaign bounds it (the seat limit for versus and co-op alike, #8853): with no admission space (`galactic_lobby_has_admission_space`) there is no row and the newcomer is refused.
// A fixed-roster room (not staged) sized itself to its campaign, so every newcomer takes `galactic_lobby_newcomer_row`.
[[nodiscard]] std::optional<sim::galactic::PlayerId> galactic_lobby_admission_row(const GalacticLobbyOptions& options,
    const sim::galactic::MpLobbyCampaign& campaign, const LobbySnapshot& room, bool staged, std::size_t dialog_rows = 0);

// A saved game's room (#8497): its roster belongs to the save, so a newcomer takes the human row with the fewest seats, and the number of
// humans is what the room list shows: the host's own picked campaign's (`galactic_lobby_host_campaign` of `host_campaign`), not the transport's
// seat limit. `staged` is a room whose transport is the seat limit; a fixed-roster room is bounded by its transport.
[[nodiscard]] std::uint32_t galactic_lobby_saved_room_humans(std::span<const sim::galactic::MpLobbyCampaign> campaigns,
    std::string_view host_campaign, std::uint32_t transport_capacity) noexcept;
[[nodiscard]] std::optional<sim::galactic::PlayerId> galactic_lobby_saved_admission_row(const GalacticLobbyOptions& options,
    std::span<const sim::galactic::MpLobbyCampaign> campaigns, std::string_view host_campaign, const LobbySnapshot& room, bool staged);

// A campaign switch in staging (D8): the rows of the room's seats after the host changed the campaign to `fresh` (the new campaign's
// default options, host row planned only). The host takes the first planned row; every guest, in seat order, keeps a row of its own:
// a planned row nobody holds, else the next playable AI faction (planned with the seat while the human rows allow, see
// galactic_lobby_human_row_limit), else the emptiest planned row (a co-op seat; a co-op campaign always shares the host's row).
// `options` are `fresh` with the claimed rows planned and `slots` the faction row of each seat in `room.seats` order. Nothing when the
// campaign has no row for a seat.
struct GalacticLobbyReseat final {
    GalacticLobbyOptions options;
    std::vector<sim::galactic::PlayerId> slots;
};
[[nodiscard]] std::optional<GalacticLobbyReseat> galactic_lobby_reseat(GalacticLobbyOptions fresh,
    const sim::galactic::MpLobbyCampaign& campaign, const LobbySnapshot& room, std::size_t dialog_rows);


// The room's departure hook (host side), after `peer`'s seat was removed (left, kicked, link lost): the row it held, when no
// other seat holds it any more, goes back to an AI faction (unclaimed), every seat's side follows the rows and a seat whose
// side moved is unreadied by the room's ready rule. The room is left as it is when nothing changes.
void follow_galactic_departure(const LobbySnapshot& before, LobbySnapshot& after, PeerIndex peer,
    std::span<const sim::galactic::MpLobbyCampaign> catalog);

// The roster the agreed choices describe: every campaign faction as a player, a human seat per lobby seat on its
// row and side, an AI seat per remaining non-neutral faction, the lowest seat of each side as its lead. The host
// seals it (AI configurations and the tick-zero claim) with campaign::seal_mp_roster before it becomes an offer.
[[nodiscard]] core::Result<sim::galactic::MpRoster> galactic_roster_draft(const LobbySnapshot& snapshot,
    std::span<const sim::galactic::MpLobbyCampaign> catalog);

// The offer a host publishes at Start: the sealed roster, the host's own locally derived content identity, the
// lobby's dense setup seats, the room's seed and delay. The result passes validate_galactic_offer, so a lobby
// seat set that does not match the roster is refused here, before any peer sees the offer.
[[nodiscard]] core::Result<SetupOffer> make_galactic_lobby_offer(const GalacticLobbyOptions& options,
    const sim::galactic::MpRoster& sealed, const sim::MatchAgreement& identity, const std::vector<SetupSeat>& seats);

} // namespace eawr::net
