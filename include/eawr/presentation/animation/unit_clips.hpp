#pragma once

#include "eawr/presentation/animation/idle_playback.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Unit clips from tactical state (#81). FoC names a model's clips by rule, not
// in XML: for every clip type it loads `<model>_<TYPE>_NN.ala` for NN = 00, 01,
// ... up to the first missing index. The facts and their evidence are in
// docs/behaviour/unit-animation.md. Engine-free; presentation only: the clip
// clock is the view's, never the simulation's.
namespace eawr::presentation::animation {

// The retail clip types in their table order; the index is the type.
inline constexpr std::array<std::string_view, 119> clip_type_names{
    "IDLE", "SPACE_IDLE", "MOVE", "TURNL", "TURNR", "ATTACK", "ATTACKIDLE", "DIE", "ROTATE",
    "SPECIAL_A", "SPECIAL_B", "SPECIAL_C", "TURNL_BEGIN", "TURNL_END", "TURNR_BEGIN", "TURNR_END",
    "MOVESTART", "MOVE_ENDONE", "MOVE_ENDTWO", "MOVE_ENDTHREE", "MOVE_ENDFOUR", "TURNL_HALF",
    "TURNL_QUARTER", "TURNR_HALF", "TURNR_QUARTER", "DEPLOY", "UNDEPLOY", "CINEMATIC",
    "BLOCK_BLASTER", "REDIRECT_BLASTER", "IDLE_BLOCKBLASTER", "FW_ATTACK", "FW_DIE", "FTK_ATTACK",
    "FTK_HOLD", "FTK_RELEASE", "FTK_DIE", "FB_ATTACK", "FB_HOLD", "FB_RELEASE", "FL_ATTACK", "FL_DIE",
    "FORCE_RUN", "LAND", "TAKEOFF", "FLAME_ATTACK", "DEMOLITION", "BOMBTOSS", "JUMP", "FLYIDLE",
    "FLYLAND", "FLYLANDIDLE", "FLYLANDDROP", "HC_WIN", "HC_LOSE", "HC_DRAW", "SHIELD_ON",
    "SHIELD_OFF", "CA_DIE", "DEPLOYED_CA_DIE", "DEPLOYED_DIE", "FIRE_MOVE", "FIRE_DIE",
    "POUND_ATTACK", "EAT_ATTACK", "EATEN_DIE", "WALKMOVE", "CROUCHMOVE", "OPEN", "HOLD", "CLOSE",
    "CROUCHIDLE", "CROUCHTURNL", "CROUCHTURNR", "BUILD", "TRANS", "SELF_DESTRUCT", "ATTENTION",
    "CELEBRATE", "FLINCHL", "FLINCHR", "FLINCHF", "FLINCHB", "ATTACKFLINCHL", "ATTACKFLINCHR",
    "ATTACKFLINCHF", "ATTACKFLINCHB", "TALK", "TALKGESTURE", "TALKQUESTION", "HACKING", "REPAIRING",
    "CHOKE", "CHOKEDEATH", "TROOPDROP", "ROPESLIDE", "ROPELAND", "ROPE_DROP", "ROPE_LIFT", "ALARM",
    "WARNING", "CRUSHED", "POWERDOWN", "POWERUP", "SPINMOVE", "FORCE_REVEAL_BEGIN",
    "FORCE_REVEAL_LOOP", "FORCE_REVEAL_END", "SWORD_THROW", "SWORD_CONTROL", "SWORD_CATCH",
    "SWORDSPIN", "CONTAMINATE_ATTACK", "CONTAIMINATE_LOOP", "CONTAMINATE_RELEASE", "WALK",
    "PAD_BUILD", "PAD_SELL", "HEAL"};

// The types the tactical states below use.
namespace clip_types {
inline constexpr std::size_t idle = 0;
inline constexpr std::size_t space_idle = 1;
inline constexpr std::size_t move = 2;
// The land locomotion clips (WLAN-03..05, 10, 11); each index is checked against the name table below.
inline constexpr std::size_t turn_left = 3;
inline constexpr std::size_t turn_right = 4;
inline constexpr std::size_t turn_left_begin = 12;
inline constexpr std::size_t turn_left_end = 13;
inline constexpr std::size_t turn_right_begin = 14;
inline constexpr std::size_t turn_right_end = 15;
inline constexpr std::size_t move_start = 16;
inline constexpr std::size_t move_end_first = 17; // MOVE_ENDONE; the next three are the further stop variants
inline constexpr std::size_t move_end_last = 20;
inline constexpr std::size_t turn_left_half = 21;
inline constexpr std::size_t turn_left_quarter = 22;
inline constexpr std::size_t turn_right_half = 23;
inline constexpr std::size_t turn_right_quarter = 24;
inline constexpr std::size_t walk_move = 66;
inline constexpr std::size_t walk = clip_type_names.size() - 4;
static_assert(clip_type_names[walk] == "WALK");
inline constexpr std::size_t crouch_move = 67;
inline constexpr std::size_t crouch_idle = 71;
inline constexpr std::size_t attack = 5;
inline constexpr std::size_t attack_idle = 6;
inline constexpr std::size_t die = 7;
inline constexpr std::size_t deploy = 25;
inline constexpr std::size_t undeploy = 26;
inline constexpr std::size_t force_lightning_attack = 40;
inline constexpr std::size_t shield_on = 56;
inline constexpr std::size_t shield_off = 57;
static_assert(clip_type_names[shield_on] == "SHIELD_ON" && clip_type_names[shield_off] == "SHIELD_OFF");
inline constexpr std::size_t sword_throw = 108;
inline constexpr std::size_t sword_control = 109;
inline constexpr std::size_t sword_catch = 110;
inline constexpr std::size_t sword_spin = 111;
inline constexpr std::size_t hacking = 90;
inline constexpr std::size_t repairing = 91;
inline constexpr std::size_t troopdrop = 94;
inline constexpr std::size_t ropeslide = 95;
inline constexpr std::size_t ropeland = 96;
inline constexpr std::size_t rope_drop = 97;
inline constexpr std::size_t rope_lift = 98;
inline constexpr std::size_t transition = 75; // a capture point changing hands
inline constexpr std::size_t power_down = 102;
inline constexpr std::size_t power_up = 103;
} // namespace clip_types
static_assert(clip_type_names[clip_types::troopdrop] == "TROOPDROP" && clip_type_names[clip_types::rope_drop] == "ROPE_DROP"
    && clip_type_names[clip_types::rope_lift] == "ROPE_LIFT");
static_assert(clip_type_names[clip_types::turn_left] == "TURNL" && clip_type_names[clip_types::turn_right] == "TURNR"
    && clip_type_names[clip_types::turn_left_begin] == "TURNL_BEGIN" && clip_type_names[clip_types::turn_left_end] == "TURNL_END"
    && clip_type_names[clip_types::turn_right_begin] == "TURNR_BEGIN" && clip_type_names[clip_types::turn_right_end] == "TURNR_END"
    && clip_type_names[clip_types::move_start] == "MOVESTART" && clip_type_names[clip_types::move_end_first] == "MOVE_ENDONE"
    && clip_type_names[clip_types::move_end_last] == "MOVE_ENDFOUR" && clip_type_names[clip_types::turn_left_half] == "TURNL_HALF"
    && clip_type_names[clip_types::turn_left_quarter] == "TURNL_QUARTER" && clip_type_names[clip_types::turn_right_half] == "TURNR_HALF"
    && clip_type_names[clip_types::turn_right_quarter] == "TURNR_QUARTER" && clip_type_names[clip_types::walk_move] == "WALKMOVE"
    && clip_type_names[clip_types::crouch_move] == "CROUCHMOVE" && clip_type_names[clip_types::crouch_idle] == "CROUCHIDLE",
    "the land clip type constants name the table's types");
static_assert(clip_type_names[clip_types::sword_throw] == "SWORD_THROW" && clip_type_names[clip_types::sword_control] == "SWORD_CONTROL"
    && clip_type_names[clip_types::sword_catch] == "SWORD_CATCH" && clip_type_names[clip_types::sword_spin] == "SWORDSPIN");
static_assert(clip_type_names[clip_types::force_lightning_attack] == "FL_ATTACK"
    && clip_type_names[clip_types::hacking] == "HACKING" && clip_type_names[clip_types::repairing] == "REPAIRING");
static_assert(clip_type_names[clip_types::transition] == "TRANS" && clip_type_names[clip_types::power_down] == "POWERDOWN"
    && clip_type_names[clip_types::power_up] == "POWERUP");

// The logical ALA paths of `model_path`'s clips of `type`: the model's
// directory and stem (or `anim_override`'s stem, the *_Model_Anim_Override_Name
// the object type declares) joined with `_<TYPE>_NN.ala`, lower case, for NN
// from 00 while `exists` finds the file. Empty for a type past the table or a
// model path without `.alo`.
[[nodiscard]] std::vector<std::string> model_clip_paths(
    std::string_view model_path, std::size_t type, const std::function<bool(const std::string&)>& exists,
    std::string_view anim_override = {});

// One reading of an ALA path under the naming rule: the model path it would
// belong to (`<dir>/<base>.alo`), its type and its index.
struct ClipName final {
    std::string model_path;
    std::size_t type{};
    std::uint32_t index{};

    friend bool operator==(const ClipName&, const ClipName&) = default;
};

// Every way `ala_path` splits as `<dir>/<base>_<TYPE>_NN.ala` (NN two decimal
// digits, TYPE in the table, ASCII case-insensitive), longest base first. An
// empty result means no model's load can ever reach this file.
[[nodiscard]] std::vector<ClipName> parse_clip_name(std::string_view ala_path);

// The Death_Clone entry a destroyed unit uses. Retail picks the entry for the
// killing blow's damage type, then the Damage_Misc entry, then the unit's own
// type. `damage` is the blow's kind as a Death_Clone entry names it
// ("Damage_Fire"). Empty when the simulation does not know the kind (UA-P1):
// the Damage_Normal entry stands in. Nullopt when neither entry is listed.
// `entries` are the Death_Clone values, "<damage type>, <object type>". Several entries of one damage
// type are alternatives with equal chances: `draw` modulo their count picks one.
[[nodiscard]] std::optional<std::string> death_clone_type(std::span<const std::string> entries,
                                                          std::string_view damage = {}, std::uint64_t draw = 0);
// Every alternative death_clone_type draws from, in entry order; empty when neither entry is listed.
[[nodiscard]] std::vector<std::string> death_clone_types(std::span<const std::string> entries,
                                                         std::string_view damage = {});

// UA-17: lowercase lookup key shared by the explosion and sound. An empty effect on a
// selected clone is deliberate. Only a missing clone entry selects the original type.
[[nodiscard]] std::string wreck_effect_key(std::span<const std::string> entries, std::string_view own_type,
                                           std::string_view damage, std::uint64_t draw);

// The object type a destroyed unit leaves behind (UA-07, UA-13): its
// death_clone_type entry, else its own type. Land infantry always leave their
// own type. Any other unit does only when the copy can be seen and can stay: it
// needs a model (a squadron container has none) and no Remove_Upon_Death, which
// would take it at once. A tactical super weapon (the TACTICAL_SUPER_WEAPON
// behaviour) leaves none either. Nullopt: nothing is left.
[[nodiscard]] std::optional<std::string> death_leftover_type(std::span<const std::string> entries,
                                                             std::string_view own_type, bool infantry,
                                                             bool remove_upon_death, bool has_model,
                                                             bool super_weapon, std::string_view damage = {},
                                                             std::uint64_t draw = 0);

// A clip type name's index in clip_type_names (ASCII case-insensitive,
// surrounding blanks ignored), as Specific_Death_Anim_Type names one; nullopt
// for a name not in the table.
[[nodiscard]] std::optional<std::size_t> clip_type_index(std::string_view name);

// Which of the clone model's `variants` clips of its death type starts
// (death handling): the declared
// Specific_Death_Anim_Index, or when none is declared the variant retail draws
// from the synchronized generator, here `draw` modulo the count (UA-P2).
// Nullopt when the clip cannot start: the model has no clip of the type or the
// declared index is past its last one.
[[nodiscard]] std::optional<std::size_t> death_clip_variant(std::size_t variants, std::optional<std::uint32_t> index,
                                                           std::uint64_t draw) noexcept;

// What a death clone does when it appears: plays its clip, or, when the clip
// did not start, is removed at once if its type has Remove_Upon_Death and
// otherwise stays in the pose it has (retail's death handling).
enum class DeathStart : std::uint8_t { clip, pose, removed };
[[nodiscard]] DeathStart death_start(bool clip_started, bool remove_upon_death) noexcept;

// HPT-07 / UA-12. The owner socket controls visibility on live units and
// death clones. With no sampled bone, use the hardpoint art gates alone.
[[nodiscard]] bool attached_art_shown(std::optional<std::uint32_t> attach_bone,
                                      std::span<const BonePose> pose) noexcept;

// How a death clone plays its death clip (death handling; Death_* tags):
// Specific_Death_Anim_Type (DIE) once, blended in from the pose it had over
// `blend_ticks`, then held on its last frame. With a Death_Persistence_Duration
// of zero or more the clone fades out over Death_Fade_Time once the clip has
// ended and that duration has passed; the default -1 never fades it.
struct DeathPlayback final {
    std::uint32_t blend_ticks{};
    std::optional<std::uint64_t> persistence_ticks;
    std::uint64_t fade_ticks{};

    friend bool operator==(const DeathPlayback&, const DeathPlayback&) = default;
};

// Seconds as whole ticks of a `ticks_per_second` clock, rounded to nearest in binary32 (TR-04);
// nullopt for a negative, non-finite or out-of-range value.
[[nodiscard]] std::optional<std::uint64_t> seconds_to_ticks(double seconds, std::uint32_t ticks_per_second) noexcept;

// The death clip at `tick` ticks after the clone appeared: the clip position
// (clamped to its last frame), the weight of the pose it blends in from (1 at
// the start, 0 from blend_ticks on) and whether the clone is still shown (it
// is hidden once its fade has run out, and never shown again). A clone whose
// clip did not start (DeathStart::pose) passes 0 playable frames: retail starts
// its persistence count at once, since its active clip is not the death type.
// Nullopt when the frame or tick rate is
// zero or the arithmetic does not fit 64 bits.
struct DeathFrame final {
    ClipPosition position{};
    float blend_from{};
    bool shown{true};

    friend bool operator==(const DeathFrame&, const DeathFrame&) = default;
};
[[nodiscard]] std::optional<DeathFrame> death_frame(const DeathPlayback& playback, std::uint32_t playable_frames,
                                                    std::uint32_t frames_per_second, std::uint64_t tick,
                                                    std::uint32_t ticks_per_second) noexcept;

// The tick from which death_frame() no longer shows the clone; nullopt when it never leaves or the
// values do not fit.
[[nodiscard]] std::optional<std::uint64_t> death_end_tick(const DeathPlayback& playback, std::uint32_t playable_frames,
                                                          std::uint32_t frames_per_second,
                                                          std::uint32_t ticks_per_second) noexcept;

// The pose of `player`'s death clip at `frame`: the clip sampled at the
// frame's position by Player::sample_position, blended in from the bind pose
// by the frame's blend_from while that is above 0. When the blended sample
// fails the unblended pose stands; an unblended failure is returned.
[[nodiscard]] core::Result<Pose> sample_death_frame(const Player& player, const DeathFrame& frame);

} // namespace eawr::presentation::animation
