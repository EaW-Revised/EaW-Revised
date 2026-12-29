#pragma once

#include "eawr/checkpoint/tactical.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/mods/save_description.hpp"

namespace eawr::checkpoint {

// Galaxy v19 retains live ability and representation lifecycle alongside tactical built records.
// v25 (coordinator-reserved, WGEP-163..165): the income section retains source-scoped income blockers
// and the authored credit-halt profile; native effect 18 journals their writes.
// v26 (coordinator-reserved, #2912): conflicts retain their corruption request; native effect 16 journals
// corruption lifecycle writes.
// v27 (coordinator-reserved, ruins adapter #2928): native effect 17 and the authored ruined-income inputs.
// v28 (coordinator-reserved, hacking #2946): the hack service state and authored hack constants.
// v29 (coordinator-reserved, destruction #2948): destruction service state, contested-space flag and routing names.
// v30 (coordinator-reserved, GHUD-S61, WGP-97..103): the campaign-scoring section retains the
// raw build/death/planet-change counters and the quit table the authored scoring module reads.
// v32: complete direct owner/barrier payload; recordings retain history only.
// v33 (#4058): the owner keeps only the native journal's length (the recording carries its entries), and a
// production bill journals just its outcome (build, accepted, payer, charge).
// v34 (#4058): a save keeps the history since the previous save or load. The session section carries the history base
// (boundary tick, chained frontier digest, last sealed key, dropped counts); the frontier input digest is
// sha256(previous digest || replay window bytes), never a digest of the window alone.
// v48 (#2044): the owner tail ends with the holocron story goals and objectives per plot owner, after the plot state.
// Campaign owner format 7 (legacy #236): objectives store a Boolean suggestion and the goals state ends with the objective numbering counter.
// Campaign owner format 8 (story intake, 2026-12-01): the story state saves its Lua edits, TRIGGER_AI flags, event counters and
// speech queue as ordinary fields (no optional tails), and the owner scalars end with the pending story battle, the skipped
// battle-end flag and the pending land mission (WST-50/114/123).
// Campaign owner format 9 (WST-45): no new field. A plot's VICTORY and ENABLE_VICTORY act on the saved victory monitor; an older
// save lost them when they fired, so its campaign could never end and is refused.
// v49: agreed resume metadata, producer continuation and complete policy site archives.
// v53: authored corruption-removal profiles, planet costs and live enabled/cancelled service state.
// v54: ordered market-item ability identities.
// v56: the production offer tables are stored once, in the required offer-pool section; the session recording, the
// production state and the owner barrier carry one table index per planet (docs/checkpoint-format.md, Offer pool).
// v57: optional galactic object-script scheduler.
// v60: authored credit-siphon profiles and their live enabled/cancelled service state.
// v61: the credit-siphon profile stores its authored respawn-time endpoints.
// v62: each production reduction row stores the optional owner of the source it qualifies (WGEP-73/74).
// v63: the seat-control section carries the child-battle readiness gate rows (#8449).
// v64: each economic type stores its income block positions and further income blocks (WGEP-168).
// v65: the AI perception component (version 5) stores each player's per-planet owner-change stamps (WGA-513).
// v66: each planet access row stores whether the story disabled invasion of the planet (WST-42).
// v68: the income state stores the sources an ownership change withdrew (WGEP-10).
// v69: a campaign squadron's further battle teams name their squadron (FL-23).
// v70: each production player row stores the types a story disabled (WST-40 DISABLE_BUILDABLE).
// v73: the AI perception component (version 6) stores ground-conflict stamps and each player's last defence and attack frames (WGA-517/518).
// v75: the story state stores the named-ability locks its plots set (WST-41 NEW_POWER_FOR_ALL).
// v78: the story state stores the tactical plots of the battle that runs (WST-35 STORY_SPACE_TACTICAL).
// v79: the story state stores the players whose retreat a galactic plot disabled (WST-43 DISABLE_RETREAT).
// v80: the income state stores the order its modifiers were registered in (WGEP-176).
// v81: a story battle's world state stores its reinforcement block and fog switch (WST-42/43).
// v82: the story state stores the reinforcement blocks and the fog switch its plots left (WST-42/43).
// v83: a holocron goal stores the sub-plot file and event name that set it (WST-68).
// v84: a fleet stores how many orbital retreats it has made (WST-132).
// v85: the story state stores the full-screen movie whose end it waits for (WST-73).
// v86: the galaxy stores the space conflicts a story reward's relink left for the next step (WST-40).
// v87: the galaxy stores when each planet last saw a battle or changed owner, and each player's last conflicts (GOL-17).
// v88: the latest battle result stores every player's collected salvage (GHUD-S88), each planet's corruption row the story's
// black-market restriction (WGEP-139), and the income offer basis is stored once, in the offer-pool section (#9463).
// v89: the campaign owner blob ends with the story rewards that wait for the next story service, when any do (WST-20).
// v90: a galaxy player stores whether a story made it the tutorial player (WST-146).
// v91: a planet's credit siphon stores its source's type and the type of the transport it came in (WGCH-105).
// v92: the ability set-up stores which types carry the generic-hero mark (WGCH-52).
inline constexpr std::uint16_t galaxy_section_version = 92;
inline constexpr std::uint16_t mod_list_section_version = 1;

// Transport starts a fresh epoch at completed_tick. Both cursors denote the first
// unsealed/unsent tick; producer sequences continue by logical seat, never peer index.
// #9796: the player (lobby display name) who held a logical seat when a multiplayer save was written. A side record of the save,
// never part of the simulation state: a save without it (made before the record existed) loads exactly as before.
struct SeatName {
    sim::SeatId seat{};
    std::string name;
    friend bool operator==(const SeatName&, const SeatName&) = default;
};
inline constexpr std::size_t seat_name_limit = 64; // bytes of one name; a longer one is cut at a character boundary
[[nodiscard]] Section encode_seating_record(std::span<const SeatName>);
// Reads the optional seating record: no section, an unknown version or a damaged section all give an empty list, never a refusal.
[[nodiscard]] std::vector<SeatName> inspect_game_seating(const Checkpoint&);
struct GameResumeMetadata {
    std::uint64_t completed_tick{}, next_send{}, next_seal{}, hash_tick{};
    Digest capture_commitment{}, state_digest{}, frontier_digest{}, monitor_digest{};
    std::vector<std::uint8_t> network_state;
    std::vector<sim::galactic::GalacticPlayer> players;
    std::vector<sim::galactic::Seat> seats;
    std::optional<sim::galactic::SeatControlState> control;
    std::map<sim::SeatId, std::uint64_t> producer_sequences;
    std::vector<SeatName> seat_names; // #9796: from the optional seating record; empty when the save has none
};
[[nodiscard]] core::Result<GameResumeMetadata> inspect_game_resume(const Checkpoint&);

// Observer-only wall-clock microseconds of one capture, by phase (#8828). Written once per capture, never read by the
// simulation, never part of a section, a hash or a byte.
struct GameCaptureTimings {
    std::uint64_t recording_us{}, replay_us{}, sections_us{}, frontier_us{}, state_hash_us{}, scripts_us{}, ai_us{},
        owner_us{}, resume_us{}, other_us{}, write_us{}, total_us{};
    std::uint64_t bytes{};
};
// One agreed-save capture of a live game: the container (so a later step can edit sections without a parse), its bytes, the
// three proof digests plus the monitor digest the resume section binds, and the history boundary the capture sealed. The
// bytes are exactly what save_game_checkpoint returns with no hints and an empty mod description.
struct GameCapture {
    Checkpoint container;
    std::vector<std::uint8_t> bytes;
    Digest capture_commitment{}, state_digest{}, frontier_digest{}, monitor_digest{};
    campaign::HistoryBoundary frontier;
    GameCaptureTimings timings;
};
[[nodiscard]] core::Result<GameCapture> capture_game_agreement(const campaign::GameSession&, const Identities&);
// The commitment the resume section binds to every other section (and the header). A tool or test that rewrites a
// section must store the new value in the resume section, bytes 32..64, or the load refuses the file.
[[nodiscard]] Digest game_capture_commitment(const Checkpoint&);
// Original recording setup for private mounted-service preparation, without a restore.
[[nodiscard]] core::Result<sim::galactic::GalacticSetup> inspect_game_setup(const Checkpoint&);
[[nodiscard]] core::Result<mods::ModDescription> inspect_game_mods(const Checkpoint&);
// The battle-vote timeout a multiplayer save recorded, in galactic ticks (#6156); empty for a game without voting. Read
// from the session section's prologue, without restoring anything.
[[nodiscard]] core::Result<std::optional<std::uint64_t>> inspect_game_vote_timeout(const Checkpoint&);

[[nodiscard]] Identities game_identities(const sim::galactic::GalacticSetup& setup);
// Owned snapshot taken at the save tick. Its envelope can be serialized after the session advances.
[[nodiscard]] core::Result<Checkpoint> capture_save_sections(
    const campaign::GameSession& session, const Identities& build,
    std::span<const std::uint8_t> hints, const mods::ModDescription& description,
    std::span<sim::galactic::ReplayCommandWindow> queued = {});
[[nodiscard]] core::Result<std::vector<std::uint8_t>> save_game_checkpoint(
    const campaign::GameSession& session, const Identities& build,
    std::span<const std::uint8_t> presentation_hints = {},
    const mods::ModDescription& mod_description = {});

struct GameLoadOptions {
    mods::ModDescription mounted_mods;
    // Reinstall pure runtime adapters before direct owner import. Never run new-game placement.
    std::function<core::Result<void>(campaign::GameSession&)> configure_session;
    // Space assembly callbacks. Complete providers for other layers register
    // through configure_session before owner/child reconstruction.
    campaign::GameSession::ContentResolver content;
    campaign::GameSession::ScriptFactory scripts;
    campaign::ScriptRequirement script_requirement{campaign::ScriptRequirement::required};
    campaign::GameSession::ResultApplier apply_result;
    campaign::AutoResolveOutcomeServices auto_resolve_outcomes;
    campaign::GameSession::ChildConfigurator configure_child;
    campaign::GameSession::AutoResolver auto_resolve;
    campaign::GameSession::VoteProgress vote_progress;
    campaign::GameSession::ConflictGate conflict_gate;
    campaign::GameSession::ConflictService conflict_service;
    // Fresh schedulers include pinned modules/bindings; configure reinstalls pure translators/engines.
    using GalacticSchedulers = std::pair<script::authoritative::ScriptScheduler, script::authoritative::ScriptScheduler>;
    std::function<core::Result<GalacticSchedulers>()> galactic_scripts;
    // Bindings must precede Lua restoration; this per-load closure binds their
    // exact native owners only after world/child/Lua reconstruction (WGA-56).
    struct PreparedGalacticScripts {
        GalacticSchedulers schedulers;
        std::function<core::Result<void>(campaign::GameSession&)> configure_native_ai;
        campaign::GameSession::ScriptFactory child_scripts;
        campaign::GameSession::ChildConfigurator configure_child;
        campaign::GalacticParentQueryFactory child_parent_queries{};
        std::optional<script::authoritative::ScriptScheduler> object_scheduler{};
        // Installs the world-owned script adapter independently of native AI.
        std::function<core::Result<void>(campaign::GameSession&)> configure_world_scripts{};
    };
    std::function<core::Result<PreparedGalacticScripts>()> prepare_galactic;
    std::function<core::Result<void>(script::authoritative::ScriptedGalacticSession&)> configure_galactic;
    // Fresh native adapters, after world/child/Lua/return reconstruction. This
    // callback must not initialize goals or step the AI; restore follows it.
    std::function<core::Result<void>(campaign::GameSession&)> configure_native_ai;
    // Saved session length bound, independent of the byte budget; direct restore never steps.
    std::uint64_t max_restore_ticks{sim::galactic::galactic_max_ticks};
    bool player_load{}; // false for exact runtime/resync restoration
    bool reserved_autosave{}; // WGS-64 presentation recovery, only for a player load
    bool fog_on{}; // WST-42: a player load turns on the fog a plot had switched off in the save
};
struct GameRestore {
    campaign::GameSession session;
    Header header;
    RestoreWork work;
    std::vector<std::uint8_t> presentation_hints;
    std::vector<sim::galactic::GameCommand> first_commands;
    std::vector<mods::DescriptionFinding> mod_findings;
    // #8946: one note per script host whose save was made with another list of script bindings and was mapped by name.
    std::vector<core::LoadNote> load_notes;
};

[[nodiscard]] core::Result<GameRestore> load_game_checkpoint(std::span<const std::uint8_t> bytes,
    const Identities& build, const GameLoadOptions& options, const sim::PartitionExecutor& executor,
    std::string_view logical_path = {});
// Development equality oracle for the current format, never selected by production loads.
// A save whose history starts at an earlier save needs that save as `base` (its window is replayed on top of the base
// state, never from tick 0); a save from a new game needs none.
[[nodiscard]] core::Result<GameRestore> replay_game_checkpoint_for_testing(std::span<const std::uint8_t> bytes,
    const Identities& build, const GameLoadOptions& options, const sim::PartitionExecutor& executor,
    std::span<const std::uint8_t> base = {});
// A save whose finished-battle records were written by another build is refused with
// diagnostic_codes::other_build_battle_record (only a campaign setup of an older version; any other unreadable entry stays
// a refusal). This is the host-side way out: the galaxy loads as saved (state hash and every byte of every other section
// must match; only the replaced records, the dropped summary and the resume commitment may differ), each unreadable battle
// setup becomes an empty one, the latest battle summary is dropped when its record is unreadable, and the result is written
// as a new ordinary checkpoint that the strict loader accepts, so every peer that receives it reads the same bytes. Refused
// when a battle is in progress or when no record needed replacing. `options.player_load` is ignored (a conversion).
struct RecoveredCheckpoint {
    std::vector<std::uint8_t> bytes;
    std::vector<sim::EntityId> battles; // the replaced records, ascending
    bool latest_summary_dropped{};
};
[[nodiscard]] core::Result<RecoveredCheckpoint> recover_checkpoint_history(std::span<const std::uint8_t> bytes,
    const Identities& build, const GameLoadOptions& options, const sim::PartitionExecutor& executor,
    std::string_view logical_path = {});
// Any decode, identity, section, reconstruction or fixup failure leaves running untouched.
[[nodiscard]] core::Result<void> restore_game_checkpoint(GameRestore& running,
    std::span<const std::uint8_t> bytes, const Identities& build, const GameLoadOptions& options,
    const sim::PartitionExecutor& executor, std::string_view logical_path = {});

// WGS-34: only the initiating local seat retains its requested slot. This callback projection
// never enters authoritative state; every peer sees the same save event.
[[nodiscard]] std::int64_t local_save_slot(const sim::galactic::GalacticEvent& event,
    sim::galactic::SeatId local_seat) noexcept;

} // namespace eawr::checkpoint
