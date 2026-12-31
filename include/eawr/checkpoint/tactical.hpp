#pragma once

#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/sim/seat.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

// The seats section and the child-log section, and a whole checkpoint of a tactical battle
// (docs/checkpoint-format.md).
namespace eawr::checkpoint {

// ADR-020: a seat is a controller seated in exactly one player; players own, seats command.
using sim::SeatId;
using sim::SeatKind;

inline constexpr std::uint16_t seats_section_version = 1;
// Controller capacity is a byte-budget bound, independent of faction/lobby policy.
inline constexpr std::size_t max_seats = (max_bytes - 4U) / 16U;
inline constexpr std::uint32_t no_lobby_slot = 0xffffffffU;

// Section 2 v1 DTO: 16 encoded bytes, with tactical side derived from the team.
// Galactic replay v1 uses its own 18-byte row with an explicit human side;
// shared identity/kind types do not change either format.
struct Seat {
    SeatId seat_id{};
    std::uint32_t player_id{};
    SeatKind kind{SeatKind::human};
    bool active{true};
    std::uint32_t lobby_slot{no_lobby_slot};
    friend bool operator==(const Seat&, const Seat&) = default;
};

// Fails on a seat ID that does not strictly increase, an unknown kind or more than max_seats.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_seats(std::span<const Seat> seats);
[[nodiscard]] core::Result<std::vector<Seat>> decode_seats(std::span<const std::uint8_t> bytes,
    std::string_view logical_path = {});

// One seat per player of the setup, seat ID = player ID: human when the recorded lobby says so,
// AI otherwise. A tactical battle has no seats of its own; this is the one-seat-per-player case.
[[nodiscard]] std::vector<Seat> default_seats(const sim::tactical::TacticalSetup& setup);

inline constexpr std::uint16_t child_log_section_version = 1;
// Child state version 9: an order's last-seen record also keeps the unit's own place from its target (WMV-13).
// Child state version 10: script fog reveals (V-25, FogOfWar.Reveal) follow the fog archive's full-reveal players.
// Child state version 11: the campaign squadron a further battle team belongs to (FL-23).
// Child state version 12: damage per remembered attacker (WTA-30), a diverted attack-move's route point, a squadron's way back
// and the wait before it (WMV-17, FT-08) and the formation it diverts in (FT-09).
// Child state version 13: each saved path search leads with its search layout (PC-06).
inline constexpr std::uint16_t child_state_section_version = 13; // Combined campaign and Skirmish continuation with retained squadron hardpoints and the station ship ledger (#3956), section 11
// Version 9: a formation squad is one collision body (container class, jiggle, own terrain refusal, contact speeds); soldier detours removed.
// Version 10 (Q2 PR2): corner speed and start gate retain the squad's first-corner heading,
// the splice-anchor flag and the profile's move-start angle and minimum turn speed fraction.
// Version 11: the sorted ids of the objects the economy created after setup (a pad's construction site and its completed child).
// Version 12 (formations, LMF-01..LMF-08): each squad retains its formation lead and slot, and the pending formation orders
// (the centre-path request and slots of a formation whose search has not ended) follow the retained combat state.
// Version 13: the companies on their way down (landing records), the ids of every squad and member a landing created, and
// the landing sequence counter (LC-51), after the formation orders.
// Version 14: the profile's start clip clock for members that start through a clip.
// Version 15: walking formations retain their shared centre paths and member slots (LMF-09).
// Version 16 (land garrisons, G-04..G-09): the garrison records after the walking formations: entrant, host, bone, slot cost, phase,
// fade frames, the host's last pose, and for an occupant its squad roster, path request, held target and live rows.
// Version 17 (land free garrison, G-14): each landing record ends with the flag that its landed objects join the player's free garrison.
// Version 18 (Force disabling, WLAB-08, #3238): the Force disabling stamps follow the garrison records: an ascending map from a unit id to the
// tick a carrier's scan last reached it.
// Version 19 (land ability motion, WLAB-16/17, #3239): the ability motion records follow the Force disabling stamps: an ascending
// map from a unit id to its locomotor in use, deploy phase and pending jump (the point is kept with the flag).
// Version 20 (land projectile index, WLAB-19/71, #3239): each ability motion record ends with the unit's current projectile index
// (0 the first projectile type, 1 the second); a record is the default one only when that is 0 too.
// Version 21 (land jump flight, WLAB-16, #7084): each ability motion record carries the jump phase (0 none, 1 waiting, 2 flying, 3
// coming down) where the pending flag was, and ends with the frames waited, the planar speed and the flying body's position.
// Version 22 (landing transport, LR5-19, #6219): each landing record drops its finalize frame and carries the handler state
// instead: the phase (0 waiting, 1 landing, 2 unloading, 3 departing), the frame the phase began, the unload timer's expiry, the
// number of groups deployed and the objects still pending completion (a u64 count and the ids, ascending).
// Version 23 (LP-14): each pending path search stores its pass's starting work count after its statistics.
// Version 24 (LR5-11, coordinator-reserved): each counted unload group takes its size from its first authored entry.
// Version 25 (LC-71, coordinator-reserved): optional Domination recipient and remaining services after clear_bit.
// Version 26 (WLPA-102): hover hull heading and independent turning coefficients.
// Version 27 (WLAB-44..46): tagged ongoing land effects in activation order.
// Version 28 (LR13-18): authored walker stride, stop selection and playback cursor.
// Version 29: walker pivot timing, committed turn step and turn-only chase orders.
// Version 30 (LDU-02): active melee duels and paired animation clocks.
// Version 31: the timed trooper drop from a walker (effect tag 21) and the riders of its current wave.
// Version 32: the committed walker displacement used by the next braking step.
// Version 40 (R-SEL-03; 33 to 39 are reserved for other changes): the light the battle started in, after the Domination hold.
// Version 41 (WLEN-04, #3224; WLEN-06..14, #3225): on a map with environment records, the weather's random stream (u64) ends the
// section, then the running weather: loaded flag, pattern, easing flag, timer, frames served, type, strength and number of changes.
// The record it runs in is version 40's light.
// Version 44 (WLAB-55): a drain effect ends with the tick its caster may drain again (u64).
// Version 45 (LBS-02/03): base shield states after the ability motion records.
// Version 46 (LBS-07): the units crossing a base shield dome after the shield states.
// Version 47 (LC-64..68): the orbital bombardment records (one per bombardment row) after the crossing units.
// Version 51 (WLAB-83): each land conversion record ends with a u8 conversion-blast mark.
// Version 52 (42, 43 and 48 to 50 are unused): each hidden garrison unit carries its optional script view, with the capture and
// reveal disable counters, after its invulnerability flag.
// Version 53 (LR13-26, #12886): each walker record ends with the member's height off the ground and its descent flag.
// Version 54 (WLAB-42): running Force lightning is ongoing effect 22: caster, first and end tick (u64 each) and the victims in
// activation order.
// Version 55 (WLPA-105): the restart tick of each land contact row, after its retry count.
// Version 56 (WGT-104..107, WLEN-46): indigenous spawner, spawned-unit home and wandering unit records among the ongoing land effects.
// Version 57 (LR6-18) saves each flying member's attack leg (u8) and the height and initial length of an active leg.
// Version 60 (LC-58..61; 58 and 59 are reserved for other changes): the bombing run records (one per bombing run row, with the
// bombers of a run under way) after the bombardment records.
// Version 61 (LC-60, LC-61): each bomber record ends with the identity of its live bomber.
// Version 62 (LC-38): each garrison record keeps, after its fade frames, the tick its
// walk to the entrance last found no reachable spot (optional u64).
// Version 63 (LBS-03): version 62's layout; the land content identity now carries
// whether each base shield type needs base power.
// Version 66 saves land weapon clip clocks, blend, bank, last launch and stance countdown after the target map.
// Version 67 (LR13-18, coordinator-reserved) saves the active MOVE rate for walkers with stop clips.
inline constexpr std::uint16_t land_state_section_version = 67;
// Section 22 (DC-4 #8372): u32 tag 1, u64 command count, u64 first tick, u64 last tick, u32 last inner opcode. Written only by a
// battle that used debug commands, so a clean save has no such section; a load checks it against the battle's own log.
inline constexpr std::uint16_t battle_debug_section_version = 1;
// The conflict record is the galactic session's (FT-08); the container bounds it only.
inline constexpr std::size_t max_conflict_record_bytes = 1U * 1024U * 1024U;

// A battle saved as its entry plus its commands, re-simulated on load. `log` holds the setup and
// every command the battle accepted, executed or still queued, in canonical order; its final tick
// is the completed tick, or one past the last queued command's tick when that is later.
struct ChildLog {
    std::vector<std::uint8_t> conflict_record; // empty for a battle outside a galaxy
    std::uint64_t completed_tick{};
    Digest state_sha256{}; // the battle's state hash at completed_tick
    sim::tactical::TacticalReplay log;
    friend bool operator==(const ChildLog&, const ChildLog&) = default;
};

[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_child_log(const ChildLog& child);
// Validates the framing, the embedded replay and that its final tick is the canonical one.
[[nodiscard]] core::Result<ChildLog> decode_child_log(std::span<const std::uint8_t> bytes,
    std::string_view logical_path = {});

// The child log of `session`. `queued` is every command the caller submitted and the session
// accepted but has not executed yet, in canonical order. Fails unless the supplied commands
// equal the session's pending queue, including every key and payload.
[[nodiscard]] core::Result<ChildLog> capture_child_log(const sim::tactical::TacticalSession& session,
    std::span<const sim::tactical::PlayerCommand> queued, std::vector<std::uint8_t> conflict_record = {});

// Builds a session from a replay with the content its setup names (sensors, durability, motion,
// fog, combat, victory, abilities, economy). Content is rebuilt by the loader, never saved.
using TacticalSessionFactory =
    std::function<core::Result<sim::tactical::TacticalSession>(const sim::tactical::TacticalReplay&)>;
// TacticalSession::from_replay without content tables: the way the replay corpus runs.
[[nodiscard]] TacticalSessionFactory content_free_factory();

// Deterministic restore work (never wall-clock): the ticks re-simulated and the bytes decoded.
struct RestoreWork {
    std::uint64_t resimulated_ticks{};
    std::uint64_t checkpoint_bytes{};
    friend bool operator==(const RestoreWork&, const RestoreWork&) = default;
};

// Re-simulates the battle to its completed tick into a new session and checks its state hash
// and queue against the saved ones.
[[nodiscard]] core::Result<sim::tactical::TacticalSession> resimulate_child_log(const ChildLog& child,
    const TacticalSessionFactory& factory, const sim::PartitionExecutor& executor,
    RestoreWork* work = nullptr, std::string_view logical_path = {});

// The identities of a build that runs tactical battles of `content` without Lua state.
[[nodiscard]] Identities tactical_identities(const Digest& content);

// A checkpoint of a battle outside a galaxy: the seats section and the child-log section.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> save_tactical_checkpoint(
    const sim::tactical::TacticalSession& session, std::span<const sim::tactical::PlayerCommand> queued,
    std::span<const Seat> seats, const Identities& build);

struct TacticalRestore {
    sim::tactical::TacticalSession session;
    std::vector<Seat> seats;
    Header header;
    RestoreWork work;
};

// Validates everything and re-simulates into a new inactive session; nothing outside the result
// is touched.
[[nodiscard]] core::Result<TacticalRestore> load_tactical_checkpoint(std::span<const std::uint8_t> bytes,
    const Identities& build, const TacticalSessionFactory& factory, const sim::PartitionExecutor& executor,
    std::string_view logical_path = {});
// Validate-then-swap: replaces `running` only when the whole load succeeded; on any defect
// `running` is untouched and the diagnostic names the section.
[[nodiscard]] core::Result<void> restore_tactical_checkpoint(TacticalRestore& running,
    std::span<const std::uint8_t> bytes, const Identities& build, const TacticalSessionFactory& factory,
    const sim::PartitionExecutor& executor, std::string_view logical_path = {});

} // namespace eawr::checkpoint
