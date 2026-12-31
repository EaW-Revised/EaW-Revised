#pragma once

#include "eawr/net/setup.hpp"
#include "eawr/core/prepared_content.hpp"

#include <deque>
#include <array>
#include <variant>

namespace eawr::net {

// ADR-023: staging and match entry share one command-seat capacity.
inline constexpr std::uint32_t max_lobby_seats = static_cast<std::uint32_t>(max_match_seats);
inline constexpr std::size_t max_lobby_mod_description_bytes = 64U * 1024U;
inline constexpr std::size_t max_lobby_payload_bytes = max_setup_bytes > max_batch_bytes + 5
    ? max_setup_bytes : max_batch_bytes + 5;
inline constexpr std::size_t max_lobby_frame_bytes = max_lobby_payload_bytes + 256;
static_assert(max_lobby_payload_bytes >= max_batch_bytes + 5);
static_assert(max_lobby_frame_bytes >= max_batch_bytes + 5 + 21 + 64);
inline constexpr std::uint8_t lobby_snapshot_kind = 72, lobby_request_kind = 73;
inline constexpr std::uint8_t lobby_chat_request_kind = 74, lobby_chat_kind = 75;
inline constexpr std::uint8_t lobby_setup_kind = 76, lobby_cancel_kind = 77;
inline constexpr std::uint8_t lobby_closed_kind = 78, lobby_rejected_kind = 79;
inline constexpr std::uint8_t lobby_mod_review_ack_kind = 99;
inline constexpr std::uint8_t lobby_prepare_kind = 100, lobby_prepared_kind = 101;
inline constexpr std::uint8_t lobby_mods_refresh_kind = 102;
// Host to guests (campaign rooms): which players have finished checking the host's mods, so every lobby can say who is still
// checking. Display only; nothing in the match or a save reads it. Frame: kind, count, then (peer, done) byte pairs.
inline constexpr std::uint8_t lobby_mod_review_state_kind = 103;
// Guest to host (campaign rooms), while the guest reviews the host's mods: whether its "Mods differ" prompt is open (#9009). It tells
// "still comparing files" from "waits for the player's answer". Display only. Frame: kind, then one byte 0 or 1.
inline constexpr std::uint8_t lobby_mod_prompt_kind = 107;
// Every lobby frame carries this version after its kind byte. 5 adds effective skirmish content at admission; 6 adds the host report of
// who finished checking mods (kind 103); 7 adds the guest's open mod prompt (kind 107), which an older host would refuse as malformed.
// Version 8 adds each selection's autofire preference (AB-45).
inline constexpr std::uint32_t lobby_wire_version = 8;
using LobbyDigest = std::array<std::uint8_t, 32>;

enum class LobbyPhase : std::uint8_t { staging, starting, committed, closed };
enum class LobbyReason : std::uint8_t {
    malformed, authority, stale_revision, invalid_choice, full, denied,
    not_ready, frozen, chat_limit, setup_failed, left, kicked, host_closed,
    link_closed, resource_limit, recovery_unavailable,
    // Online room mesh (slice N4): their diagnostics are EAWR-NET-1762 and EAWR-NET-1764 (the 1760..1779 range), not 1600+n.
    pair_unreachable, mesh_incomplete,
    // Host-only start cancellation. The notice carries the frozen names still outstanding.
    load_timeout
};
struct LobbySelection {
    std::string name, faction;
    std::uint32_t colour{}, team{}, slot{};
    // AB-45: the seat's own "abilities default to autofire" preference; the room agrees it like any choice.
    bool autofire{true};
    friend bool operator==(const LobbySelection&, const LobbySelection&) = default;
};
struct LobbySeat {
    PeerIndex peer{};
    sim::SeatId seat{};
    sim::tactical::PlayerId player{}; // Host-owned shared-owner mapping.
    LobbySelection selection;
    bool ready{};
    friend bool operator==(const LobbySeat&, const LobbySeat&) = default;
};
struct LobbyGame {
    std::string map;
    std::vector<std::uint8_t> options; // Canonical application builder options, including AI/open/closed rows.
    friend bool operator==(const LobbyGame&, const LobbyGame&) = default;
};
struct LobbySnapshot {
    std::string room; // Immutable public session identifier, never an invitation/credential.
    std::uint64_t revision{1}, frozen_revision{};
    std::uint64_t chat_sequence{}; // Initial cursor for newly admitted clients; history stays locally bounded.
    std::uint32_t capacity{max_lobby_seats};
    PeerIndex host{};
    LobbyPhase phase{LobbyPhase::staging};
    LobbyGame game;
    std::vector<LobbySeat> seats; // Host first, then ascending stable seat IDs.
    std::vector<std::uint8_t> mounted_mods; // Host description for display, not simulation.
    LobbyDigest start_attempt{}; // Fresh host nonce for concurrent new-campaign preparation; zero on legacy/checkpoint paths.
    std::optional<core::PreparedContentIdentity> content{}; // Effective skirmish inputs, checked on the first snapshot and before freeze.
    friend bool operator==(const LobbySnapshot&, const LobbySnapshot&) = default;
};
// What a host's configure_game does to the acceptances: what the change itself calls for (docs/net-online-lobby.md, Ready), or always
// withdraw them (a saved game was applied, whatever it changed).
enum class LobbyReadyEffect : std::uint8_t { by_change, reset };
enum class LobbyAction : std::uint8_t { select, ready, unready, leave, snapshot };
struct LobbyRequest {
    std::string room;
    std::uint64_t revision{};
    LobbyAction action{};
    LobbySelection selection; // Only select uses this. No target peer or owner field.
};
struct LobbyChatRequest { std::string room, text; };
struct LobbyChat {
    std::string room;
    std::uint64_t sequence{};
    sim::SeatId seat{};
    std::string name, text; // Host captures the sender label when posting to the chat log.
    friend bool operator==(const LobbyChat&, const LobbyChat&) = default;
};
struct LobbySetupFrame { std::string room; std::uint64_t revision{}; std::vector<std::uint8_t> frame; LobbyDigest attempt{}; };
// RGC-126: a host-resolved default player name (a player the room gives no human name), carried in the preparation manifest.
struct LobbyPreparedName {
    std::uint32_t player{};
    std::string name;
    friend bool operator==(const LobbyPreparedName&, const LobbyPreparedName&) = default;
};
inline constexpr std::size_t max_lobby_prepared_names = 64;
inline constexpr std::size_t max_lobby_prepared_name_bytes = 256;
struct LobbyPrepare {
    // Wire 3, kind 100: room:text, revision:u64, snapshot:blob, input domains, layers. Text/blob/count lengths are LE u32;
    // a domain is name:text, version:u32, SHA-256:32, strictly ascending by ASCII name, at most 32 domains.
    // Manifest identity is SHA-256(text("eawr-gc-prepare-manifest-v1") || complete canonical frame).
    std::string room;
    std::uint64_t revision{};
    std::vector<std::uint8_t> snapshot;
    std::vector<sim::IdentityDomain> inputs; // Named locally verified initialization inputs.
    std::vector<core::ContentLayerIdentity> layers{}; // Ordered consumed-content checksums; names are diagnostic only.
    // Additive (RGC-126): after the layers, count:u32 then player:u32 + name:text(256), strictly ascending by player. Written only
    // when nonempty and read only when bytes remain, so a frame without names is byte-identical to the one before this field.
    std::vector<LobbyPreparedName> names{};
};
struct LobbyPrepared {
    // Wire 3, kind 101: room:text, revision:u64, attempt:32, manifest:32, sealed offer SHA-256:32, domains,
    // refusal:text, layers, prepared SHA-256:32. A layer is label:text (256 bytes), digest:32; at most 256 layers.
    // The claim checksum hashes text("eawr-gc-prepared-v1") then these fields, excluding layer labels.
    // Nonempty refusal carries zero offer, no domains/layers. Setup envelopes also carry attempt:32.
    // Guests send a claim; the host repeats its matching claim only after unanimity, releasing ordinary setup.
    std::string room;
    std::uint64_t revision{};
    LobbyDigest attempt{}, manifest{}, offer{};
    std::vector<sim::IdentityDomain> domains; // Strictly ordered names, independently derived state/content claims.
    std::string refusal; // Nonempty refuses the entire attempt, including failures detected before preparation.
    std::vector<core::ContentLayerIdentity> layers{};
    friend bool operator==(const LobbyPrepared&, const LobbyPrepared&) = default;
};
struct LobbyModsRefresh {
    // Wire 4, kind 102: room:text, description:blob (a valid non-empty mod description, at most 64 KiB). Host to guests only,
    // staging only: the host's mod description changed after the room opened (its content digests finished). Display only: it
    // carries no revision, never clears readiness and never reaches the sim, hash or replay state.
    std::string room;
    std::vector<std::uint8_t> mounted_mods;
    friend bool operator==(const LobbyModsRefresh&, const LobbyModsRefresh&) = default;
};
struct LobbyNotice {
    std::string room;
    std::uint64_t revision{};
    LobbyReason reason{};
    std::string message;
};
struct LobbyCancel : LobbyNotice {};
struct LobbyClosed : LobbyNotice {};
struct LobbyRejected : LobbyNotice {};
using LobbyFrame = std::variant<LobbySnapshot, LobbyRequest, LobbyChatRequest, LobbyChat,
    LobbySetupFrame, LobbyCancel, LobbyClosed, LobbyRejected, LobbyPrepare, LobbyPrepared, LobbyModsRefresh>;

[[nodiscard]] std::string sanitize_lobby_text(std::string_view value, std::size_t limit);
// True when the room frame codec accepts these mounted-mod bytes (empty means "not known"). The host checks before it opens a room.
[[nodiscard]] bool valid_lobby_mod_description(std::span<const std::uint8_t> bytes);
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_lobby_frame(const LobbyFrame& frame);
[[nodiscard]] core::Result<LobbyFrame> decode_lobby_frame(std::span<const std::uint8_t> frame);
[[nodiscard]] core::Diagnostic lobby_diagnostic(LobbyReason reason, std::string message);
[[nodiscard]] core::Result<void> validate_lobby_content(const core::PreparedContentIdentity& host,
    const core::PreparedContentIdentity& local);
// #11308: the refusal of a room whose selected map this computer lacks. Names the map file, never its folder. A guest reports
// it to the host before it leaves, like a content refusal; `is_lobby_missing_map` is the one test for it on every side.
[[nodiscard]] core::Diagnostic lobby_missing_map_diagnostic(std::string_view map);
[[nodiscard]] bool is_lobby_missing_map(const core::Diagnostic& diagnostic);

// #6045: a hook that needs minutes of local work (a Galactic Conquest campaign derivation) runs it on a worker thread and
// answers this diagnostic until the work has finished. The room stays serviced meanwhile: the host's `start` records a
// pending Start and every `pump` asks the hook again; a joiner's frozen-setup creation waits the same way. Never sent on the
// wire. Hooks that always answer at once never return it.
inline constexpr std::string_view start_pending_code = "EAWR-NET-1618";
[[nodiscard]] core::Diagnostic start_pending_diagnostic(std::string message);
[[nodiscard]] bool is_start_pending(const core::Diagnostic& diagnostic) noexcept;

// #7198: the one bound on campaign preparation, in whole minutes. The room's deadline (LobbyLimits::preparation_timeout_ms) and
// the wait text the lobby shows both come from this value. Measured on the rig (11-16, two-seat lobby preparation, Remake 5.0 Grand
// campaign 156 planets, slowest run 5.73 min on a loaded laptop, 2.8 min on a faster host; stock and mid-size chains well under a
// minute). The owner's ceiling is 5 minutes: min(5 min, 3 x slowest measured), never under 2 minutes. Change only this value.
inline constexpr std::uint64_t preparation_timeout_minutes = 5;
static_assert(preparation_timeout_minutes >= 2 && preparation_timeout_minutes <= 5, "owner ceiling 5 minutes, floor 2 minutes");
// What the room says when preparation passes its bound: names the bound and the elapsed time, and a hint (never a bare failure).
[[nodiscard]] std::string preparation_timeout_message(std::uint64_t limit_ms, std::uint64_t elapsed_ms);
struct LobbyLimits {
    std::size_t frames_per_pump{256}, queued_setup_bytes{8U * 1024U * 1024U};
    std::size_t chat_history{128}, chat_messages_per_window{4};
    std::uint64_t chat_window_ms{2'000};
    std::size_t denied_identities{128};
    std::uint64_t preparation_timeout_ms{preparation_timeout_minutes * 60'000}; // A large authored campaign may take minutes; links remain serviced.
};
struct LobbySetupContext {
    SetupProviders providers;
    SetupOptions options;
    std::shared_ptr<void> lifetime; // Optional owner of per-attempt monitors/executors/provider inputs.
};
struct LobbyHooks {
    // Presentation binds its live monitor after setup creation, before tick-zero pumping.
    std::function<bool()> setup_pump_ready;
    std::vector<std::uint8_t> mounted_mods;
    std::optional<core::PreparedContentIdentity> admission_content{};
    // Full local evidence before bounded wire refusal text is sanitized. Contains summaries, never capabilities.
    std::function<void(std::string)> setup_difference;
    // Empty disables concurrent preparation (checkpoint/skirmish). Called before expensive work on every peer;
    // equal canonical bytes prove the local interpretation of the frozen initialization inputs.
    std::function<core::Result<std::vector<sim::IdentityDomain>>(const LobbySnapshot&, const std::vector<SetupSeat>&)> preparation_inputs;
    // Completes the claim for the retained local offer; must include every initialized simulation state/service input.
    // RGC-126, host side: the room's default player names, resolved ONCE by the host before it derives its inputs and published in
    // the manifest. Every peer (the host too) hands the list to `accept_preparation_names` before `preparation_inputs`, so no peer
    // resolves a name from its own text database.
    std::function<core::Result<std::vector<LobbyPreparedName>>(const LobbySnapshot&, const std::vector<SetupSeat>&)> preparation_names;
    std::function<core::Result<void>(const LobbySnapshot&, const std::vector<LobbyPreparedName>&)> accept_preparation_names;
    std::function<core::Result<std::vector<sim::IdentityDomain>>(const SetupOffer&)> preparation_domains;
    // Null offer: verified simulation closure. Non-null: that closure plus the actual prepared tactical inputs.
    std::function<core::Result<std::vector<core::ContentLayerIdentity>>(const LobbySnapshot&, const SetupOffer*)> preparation_mounts;
    std::function<void()> discard_preparation;
    // Optional mode-specific staging traffic, consumed before ordinary lobby decoding.
    std::function<bool(MessageTransport&, const LobbySnapshot&, const Received&, std::uint64_t)> application_frame;
    // Returns true only for a changed host selection; the room clears all readiness.
    std::function<bool(MessageTransport&, const LobbySnapshot&, std::uint64_t)> application_pump;
    // Optional, host side: true when the room is settled without anybody's acceptance (a saved game every player has restored: there is
    // nothing left to choose). The room then counts every seat as ready. Asked during staging, after application_pump.
    std::function<bool(const LobbySnapshot&)> acceptance_settled;
    // Trusted mode provider maps ephemeral peers onto saved logical seats.
    std::function<core::Result<std::vector<SetupSeat>>(const LobbySnapshot&, const std::vector<SetupSeat>&)> bind_setup_seats;

    // Mandatory loaded-data validator. Validate choices/owner consistency, map
    // capacity and canonical options; starting=true checks complete teams at
    // Ready, Start and frozen snapshots. Editable staging may be incomplete.
    std::function<core::Result<void>(const LobbySnapshot&, bool starting)> validate;
    // Optional, host side: a seat's own choice may carry the room with it (a Galactic Conquest guest picking a faction that
    // was not planned for a player: the rows and every seat's side follow). Called with the room as it is, the candidate
    // room that holds the seat's new choice (which it may edit, game bytes and seats), and the peer. A failure refuses the
    // choice with its message. Runs before `validate`, which still checks the final candidate.
    // The same hook also runs when the host admits a newcomer (the candidate holds the new seat), so a mode can plan the row the
    // newcomer was seated on.
    std::function<core::Result<void>(const LobbySnapshot& before, LobbySnapshot& candidate, PeerIndex peer)> follow_choice;
    // Optional, host side: after a seat was removed (left, kicked, link lost) during staging. `before` is the room with the seat,
    // `after` the room without it, which the hook may edit (game bytes and seats); seats it changes are unreadied by the ready rule.
    std::function<void(const LobbySnapshot& before, LobbySnapshot& after, PeerIndex peer)> follow_departure;
    // Build the EXACT frozen revision; returned seats must match the supplied
    // dense setup roster. Never reuse a previously built offer after an edit.
    // May answer start_pending_diagnostic while a worker builds it: Start stays pending and locked until all required
    // preparation claims agree. A mode with preparation_inputs publishes its frozen manifest before this hook runs.
    std::function<core::Result<SetupOffer>(const LobbySnapshot&, const std::vector<SetupSeat>&)> offer;
    // Called once per attempt on every peer. Create fresh monitors here using
    // this transport (dense setup peers, host zero); they must outlive the result.
    std::function<core::Result<LobbySetupContext>(MessageTransport&, const LobbySnapshot&)> setup;
    // Host only: close admitted streams and cancel reservations for this identity.
    // The closed notice is best-effort; must not destroy the room transport.
    std::function<void(PeerIndex, LobbyReason)> remove_peer;
    // Host transport readiness (docs/net-online-npeer.md, section 3). mesh_complete is checked by Start:
    // every agreed seat present (online also verifies every pair). lock_room runs once the setup is agreed, just before the commitment
    // is published; a refusal returns the room to staging. Neither may block.
    std::function<core::Result<void>()> mesh_complete;
    std::function<core::Result<void>()> lock_room;
    // Optional asynchronous lock confirmation. Pending keeps Start frozen;
    // failure returns to staging with its named reason, never commits locally.
    std::function<core::Result<bool>()> lock_room_progress;
    // Capacity-based TCP staging freezes admissions before publishing Start.
    // Legacy/online rooms retain their setup-agreement lock timing.
    bool lock_at_start{};
    // With lock_at_start: a long campaign preparation does not freeze the roster; the freeze comes once the preparation is done and
    // the offer is ready, just before the setup is published (the setup needs the staged mesh open between every pair). A cancel or
    // a refusal while preparing returns to staging with the transport still open to joiners (#8130).
    bool lock_after_preparation{};
};
struct LobbyRuntime;
class LobbyResult final {
public:
    [[nodiscard]] SetupResult& setup() { return setup_; }
    [[nodiscard]] const LobbySnapshot& snapshot() const;
    // The transferred stream owns match framing and maps roster indices to
    // the underlying room peers. It remains valid for this result's lifetime.
    [[nodiscard]] MessageTransport& transport();
    // Hot join (#11147): the stream gets one more peer, for the room peer `room_peer` that had no seat at Start. Returns its index. The
    // thread that owns the match's stream calls it. Refused for a room peer that is in the match, and for one the room does not have.
    [[nodiscard]] core::Result<PeerIndex> add_peer(PeerIndex room_peer);
private:
    friend class LobbySession;
    LobbyResult(std::shared_ptr<LobbyRuntime> lifetime, SetupResult setup)
        : lifetime_(std::move(lifetime)), setup_(std::move(setup)) {}
    std::shared_ptr<LobbyRuntime> lifetime_;
    SetupResult setup_;
};

// Hot join C4: the match stream of a person who was not in the room at Start. The room, revision and attempt are those of the host's
// first frame; `slots` is the room slot of each match peer. It carries match frames only, as LobbyResult::transport() after Start.
// `outer` outlives it.
[[nodiscard]] std::unique_ptr<MessageTransport> open_match_stream(MessageTransport& outer, std::string room, std::uint64_t revision,
    LobbyDigest attempt, std::vector<PeerIndex> slots);
// Hot join A2: one more match peer on such a stream, as LobbyResult::add_peer. The result is its match peer index.
[[nodiscard]] core::Result<PeerIndex> add_match_stream_peer(MessageTransport& stream, PeerIndex slot);

// Single-threaded, caller-time-driven room over already authenticated/admitted
// reliable streams. Host serializes requests; changes take effect only on its
// authoritative snapshot. A request reaching the host before commitment may
// abort Start; after commitment the ordinary session departure path owns Leave.
// The outer transport outlives both session and result, and must negotiate a
// frame capacity of at least max_lobby_frame_bytes to carry maximal game frames.
class LobbySession final {
public:
    [[nodiscard]] static core::Result<LobbySession> host(MessageTransport& transport,
        std::string room, std::uint32_t capacity, LobbySelection selection,
        sim::tactical::PlayerId player, LobbyGame game, LobbyHooks hooks, LobbyLimits limits = {});
    [[nodiscard]] static core::Result<LobbySession> join(MessageTransport& transport,
        std::string room, PeerIndex host, LobbyHooks hooks, LobbyLimits limits = {});
    // Admission identity is trusted input from the admission bridge, NOT a guest
    // name. A kicked identity is denied for this room lifetime, even on a new peer.
    [[nodiscard]] core::Result<void> admit(PeerIndex peer, std::string identity,
        LobbySelection selection, sim::tactical::PlayerId player, std::uint64_t revision);
    [[nodiscard]] core::Result<void> assign(PeerIndex peer, LobbySelection selection,
        sim::tactical::PlayerId player, std::uint64_t revision);
    // Host commits repaired map/options and owner choices as one validated revision.
    [[nodiscard]] core::Result<void> configure_game(LobbyGame game, std::vector<LobbySeat> assignments, std::uint64_t revision,
        LobbyReadyEffect effect = LobbyReadyEffect::by_change);
    [[nodiscard]] core::Result<void> set_game(LobbyGame game, std::uint64_t revision);
    [[nodiscard]] core::Result<void> request(LobbyAction action, std::uint64_t revision,
        LobbySelection selection = {});
    [[nodiscard]] core::Result<void> chat(std::string text);
    // Host only, staging only, never blocks: replaces the host's mod description and sends it to every guest as a refresh
    // frame (later admissions get it in their snapshot). Refused with a typed reason while the room is starting or closed;
    // an equal or invalid description is a no-op/refusal. Used when the host's digests were not ready at room open.
    [[nodiscard]] core::Result<void> refresh_mounted_mods(std::vector<std::uint8_t> mounted_mods);
    // Guest: how many refresh frames this session applied. snapshot().mounted_mods is the current host description.
    [[nodiscard]] std::uint64_t mounted_mods_refreshes() const;
    [[nodiscard]] core::Result<void> kick(PeerIndex peer, std::uint64_t revision);
    // Host only, before Start. Online room mesh: `newcomer` could not reach `unreachable` (a seat of this room, or a seat that
    // already left) through any direct or relayed path, so it is refused, not the room (owner decision 1, #3669). The newcomer
    // gets a closed notice with mesh_newcomer_refusal_text(name, relay_configured); the room gets one chat line naming both
    // players; the host's notice() carries the diagnostic EAWR-NET-1762. No ban: the slot is free for another player.
    [[nodiscard]] core::Result<void> refuse_unreachable(PeerIndex newcomer, PeerIndex unreachable, bool relay_configured);
    [[nodiscard]] core::Result<void> close();
    // Host. Returns ok both when Start was published and when it is pending on an asynchronous offer hook (#6045): then
    // `start_pending()` is true, the room is locked against edits (a guest's select/ready is refused with the reason),
    // and `pump` publishes Start when the hook answers. Anything that changes the room meanwhile (a player leaves or
    // withdraws readiness, a link closes) cancels the pending Start with a notice; `cancel_start` does it on request.
    [[nodiscard]] core::Result<void> start(std::uint64_t revision);
    [[nodiscard]] bool start_pending() const;
    core::Result<void> cancel_start();
    // The viewer has taken the frozen room into a battle. Return everyone to the
    // lobby browser together, including transports whose roster cannot reopen.
    [[nodiscard]] core::Result<void> expire_skirmish_load(bool host_loaded);
    // Joiner: the room is frozen for Start but the local setup waits for the asynchronous offer hook.
    [[nodiscard]] bool setup_pending() const;
    [[nodiscard]] core::Result<void> accept_setup(); // Separate explicit SetupSession::accept.
    [[nodiscard]] core::Result<void> pump(std::uint64_t now_ms);
    // True once the host's commitment is accepted AND this peer's own setup barrier (tick-zero agreement with every
    // peer) is ready. Callers wait on this before take_result: the host commits on its own readiness, which does not prove
    // this guest has every other guest's tick-zero summary yet (#3929).
    [[nodiscard]] bool result_ready() const;
    [[nodiscard]] core::Result<LobbyResult> take_result();
    [[nodiscard]] const LobbySnapshot& snapshot() const;
    [[nodiscard]] const std::deque<LobbyChat>& chat_history() const;
    [[nodiscard]] const std::optional<LobbyNotice>& notice() const;
    [[nodiscard]] std::optional<SetupPhase> setup_phase() const;
    [[nodiscard]] std::uint64_t dropped_frames() const;
private:
    explicit LobbySession(std::shared_ptr<LobbyRuntime> runtime) : runtime_(std::move(runtime)) {}
    std::shared_ptr<LobbyRuntime> runtime_;
};

} // namespace eawr::net
