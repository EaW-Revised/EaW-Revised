#pragma once

#include "../support/result_require.hpp"

#include "eawr/net/match_chat_hub.hpp"
#include "eawr/platform/live_session.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend { class LanMatch; }
namespace eawr::net { enum class LobbyReason : std::uint8_t; struct SetupOffer; }
namespace eawr::sim {
struct MatchAgreement;
namespace math { class Fixed; }
namespace tactical { struct TacticalSetup; struct TacticalContent; }
}

namespace viewer_lan_test {
using Bytes = std::vector<std::uint8_t>;
extern std::string stage;
void expect(bool value, const std::string& message);
eawr::sim::math::Fixed units(std::int64_t value);
eawr::sim::MatchAgreement identity();
eawr::sim::tactical::TacticalSetup setup();
eawr::sim::tactical::TacticalContent content();
eawr::net::SetupOffer offer();
eawr::sim::tactical::TacticalSetup human_setup(unsigned count);
using eawr::testing::result_code_colon::require;
std::shared_ptr<eawr::presentation::godot_backend::LanMatch> make_match(std::filesystem::path root = {}, std::uint64_t delay = 3,
    bool progress = false, std::filesystem::path trace = {});
// #10655: the match chat through the real drivers. Both matches of one process publish into the same ActiveMatchChat slot, so
// each peer's hub is taken from the drive call that published it.
using ChatHubs = std::vector<std::shared_ptr<eawr::net::MatchChatHub>>;
eawr::platform::LiveStepDriver keep_chat_hub(eawr::platform::LiveStepDriver inner, std::shared_ptr<eawr::net::MatchChatHub>& hub);
// Every seat sends one line to all and one to its allies; `round` drives every peer once. Each line must reach the sender and,
// for the line to all, every other peer.
void exchange_chat(const ChatHubs& hubs, const std::string& moment, const std::function<void()>& round);
void player_row_parser();
void staging_ingress_bounds();
void refused_rosters();
void separate_mesh(std::uint32_t count, bool coop, bool ability_triage = false, unsigned workers = 1);
void shared_builder_matches_former_live_encoding();
void lan_overflow_human_keeps_its_seat();
void lan_ai_defaults_follow_authored_constraints();
void lobby_refusal_and_placeholder_contracts();
void terminal_lobby_commands_are_inert();
void close_one_mesh_edge();
void capacity_does_not_create_players();
void arrival_during_a_departure();
void nine_seat_staging(const std::vector<std::uint32_t>& owners);
void editable_staging_team_rules();
void edition_hint_contract();
void ready_reaches_host_before_prepare();
void left_room_prepare_failure_is_silent();
void advanced_options_three_peers();
void cheats_flag_two_peers();
void ai_difficulty_two_peers();
enum class LoadCase { play, slow_host, slow_guest, silent_host };
void seat_controls_three_peers(bool drop_during_formation = false, LoadCase load = LoadCase::play);
void lowest_vacant_row_admission_and_refill();
void refusal_before_the_first_snapshot();
void authoritative_staging(bool play, std::optional<eawr::net::LobbyReason> end_during_start = {}, LoadCase load = LoadCase::play);
void loopback(bool abrupt, bool departed_ahead = false, bool closed_before_launch = false, int final_window = 0,
    bool speed_during_departure = false, std::shared_ptr<eawr::presentation::godot_backend::LanMatch> existing_host = {},
    std::shared_ptr<eawr::presentation::godot_backend::LanMatch> existing_join = {}, unsigned workers = 1, bool fail_recovery = false,
    int policy_disagreement = 0, bool script_only = false, LoadCase load = LoadCase::play);
}
