// GCMP-07 (#4363): the lobby's Galactic Conquest mode over the real lobby core and the #3768 setup offer. The
// options codec and its versioning, the campaign list, the staging refusals, and two-peer and nine-seat rooms that
// reach the tick-zero barrier on identities each peer derived from its own content. The skirmish options bytes stay
// pinned: a GC mode changes nothing about a skirmish room.
#include "setup_test_support.hpp"
#include "eawr/vfs/vfs.hpp"
#include "fake_transport.hpp"

#include "galactic_lobby_backend.hpp"
#include "match_transport.hpp"
#include "galactic_lan_match.hpp"
#include "galactic_newcomer.hpp"
#include "galactic_seat_door.hpp"
#include "online_match.hpp"
#include "lan_match.hpp"
#include "lan_match_internal.hpp"
#include "galactic_launch_options.hpp"
#include "../../apps/viewer/src/galactic/galactic_mode_seats.hpp"
#include "../../apps/viewer/src/galactic/faction_choices.hpp"
#include "../../apps/viewer/src/galactic/campaign_seed.hpp"
#include "eawr/presentation/ui/campaign_setup.hpp"
#include "../../apps/viewer/src/checkpoint_lobby_model.hpp"
#include "eawr/platform/agreed_campaign.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/campaign/mp_agreement.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/net/galactic_adapter.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/checkpoint/save_file.hpp"
#include "../../src/platform/galactic/live_save_transport.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/sim/tactical/victory.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/work_counters.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/mods/save_description.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/saved_games.hpp"
#include "eawr/platform/live_game_lockstep.hpp"
#include "../support/env.hpp"
#include "../support/temp_dir.hpp"

#include <algorithm>
#include <cctype>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <mutex>
#include <memory>
#include <numeric>
#include <future>
#include <condition_variable>
#include <deque>
#include <functional>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>
#include <variant>

namespace {
using namespace setup_test;
using eawr::core::Result;
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace dg = eawr::data::galactic;
namespace viewer = eawr::presentation::godot_backend;

void checkpoint_buffered_departure() {
    using namespace std::chrono_literals;
    net::TcpOptions options; options.build_identity = "checkpoint-buffered-departure";
    auto listening = require(net::TcpTransport::host("127.0.0.1", 0, options));
    auto connected = require(net::TcpTransport::connect("127.0.0.1", listening->port(), options));
    auto* raw_guest = connected.get();
    viewer::MatchTransport host(std::move(listening)), guest(std::move(connected));
    auto host_worker = std::make_shared<net::GalacticCheckpointWorker>();
    auto guest_worker = std::make_shared<net::GalacticCheckpointWorker>();
    host.start_checkpoint(host_worker); guest.start_checkpoint(guest_worker);
    const auto wait = [&](const auto& ready) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!ready()) {
            expect(std::chrono::steady_clock::now() < deadline, "buffered departure reaches its native boundary");
            std::this_thread::sleep_for(1ms);
        }
    };
    wait([&] { return host.link(1) == net::LinkState::open && guest.link(0) == net::LinkState::open; });
    const std::vector<std::uint8_t> ordinary{17, 42, 23};
    require(host.send(1, ordinary));
    wait([&] { return guest_worker->pending_from(0); });
    require(host.close_peer(1));
    wait([&] {
        const std::lock_guard lock(net::checkpoint_io_mutex());
        return raw_guest->link(0) == net::LinkState::closed;
    });
    expect(guest.link(0) == net::LinkState::open,
        "queued foreground traffic remains readable before publishing native departure");
    const auto last = guest.poll();
    expect(last && last->from == 0 && last->frame == ordinary,
        "the last foreground frame survives native peer departure exactly once");
    expect(guest.link(0) == net::LinkState::closed && !guest.poll(),
        "departure becomes visible immediately after the foreground queue drains");
    host.stop_checkpoint(); guest.stop_checkpoint();
}

void checkpoint_failure_stays_visible() {
    using namespace std::chrono_literals;
    net::TcpOptions options; options.build_identity = "checkpoint-sticky-failure";
    viewer::MatchTransport host(require(net::TcpTransport::host("127.0.0.1", 0, options)));
    auto guest = require(net::TcpTransport::connect("127.0.0.1", host.port(), options));
    const auto connected = std::chrono::steady_clock::now() + 5s;
    while (host.link(1) != net::LinkState::open || guest->link(0) != net::LinkState::open) {
        static_cast<void>(host.poll()); static_cast<void>(guest->poll());
        expect(std::chrono::steady_clock::now() < connected, "sticky failure pair connects");
        std::this_thread::sleep_for(1ms);
    }
    auto worker = std::make_shared<net::GalacticCheckpointWorker>();
    {
        const std::lock_guard lock(net::checkpoint_io_mutex());
        host.start_checkpoint(worker);
        // Native polling is blocked by this gate. At most one bounded command batch can drain,
        // so bounded repeated enqueueing deterministically reaches the fatal queue limit.
        for (unsigned attempt = 0; attempt < 256 && !worker->failure(); ++attempt)
            worker->cancel(host, "queue_limit_test");
        expect(worker->failure().has_value(), "command overflow publishes a fatal worker error");
    }
    host.stop_checkpoint();
    host.start_checkpoint(worker); // the lobby makes this automatic call before checking failure()
    expect(!worker->running() && worker->failure().has_value() && host.diagnostic().has_value(),
        "automatic staging attachment preserves a stopped worker failure for the lobby");
    const std::vector<std::uint8_t> checkpoint{net::save_manifest_kind, 0};
    const std::vector<std::uint8_t> ordinary{17, 23, 42};
    require(guest->send(0, checkpoint)); require(guest->send(0, ordinary));
    const auto delivered = std::chrono::steady_clock::now() + 5s;
    std::optional<net::Received> frame;
    while (!(frame = host.poll())) {
        static_cast<void>(guest->poll());
        expect(std::chrono::steady_clock::now() < delivered, "ordinary traffic drains after fatal checkpoint failure");
        std::this_thread::sleep_for(1ms);
    }
    expect(frame->frame == ordinary && !host.poll() && host.diagnostic().has_value(),
        "fatal checkpoint frames never escape to the lobby and ordinary frames arrive exactly once");
}
using Fixed = eawr::sim::math::Fixed;
using Digest = std::array<std::uint8_t, 32>;

Fixed whole(std::int64_t value) { return Fixed::from_integer(value).value(); }

struct Names {
    std::string a{"REBEL"}, b{"EMPIRE"}, ai{"UNDERWORLD"}, neutral{"NEUTRAL"};
};

// Two playable factions, one AI faction and a neutral one, plus campaigns the lobby must not list.
dg::GalacticData make_data(const Names& names) {
    dg::GalacticData d;
    for (const auto& name : {names.a, names.b, names.ai}) {
        dg::Faction row; row.name = name; row.is_neutral = false; row.is_playable = name == names.a || name == names.b;
        row.displayed_tech_level_adjustment = 0;
        row.multiplayer_campaign_heroes = {"Hero", "Hero"};
        d.factions.push_back(row);
    }
    dg::Faction neutral; neutral.name = names.neutral; neutral.is_neutral = true; neutral.displayed_tech_level_adjustment = 0;
    d.factions.push_back(neutral);
    dg::Planet planet; planet.name = "P"; planet.galactic_position = dg::Position{}; planet.behaviors = {"PLANET"};
    d.planets.push_back(planet);
    d.constants = {{"MaximumFleetMovementDistance", "10", whole(10)}, {"Fiscal_Cycle_Time_In_Secs", "45", whole(45)},
        {"AutoResolveVoteDefaultTimeOut", "15", whole(15)}};
    dg::Campaign campaign; campaign.name = "Multiplayer"; campaign.locations = {"P"}; campaign.planets = {"P"};
    campaign.supports_custom_settings = true; campaign.is_multiplayer = true;
    campaign.minimum_custom_tech = 1; campaign.maximum_custom_tech = 5;
    for (const auto& name : {names.a, names.b, names.ai}) {
        campaign.starting_credits.push_back({name, 9000}); campaign.starting_tech_levels.push_back({name, 2});
        campaign.max_tech_levels.push_back({name, 5}); campaign.home_locations.push_back({name, "P"});
    }
    d.campaigns.push_back(campaign);
    return d;
}
// D8 (#8071): a made-up campaign with `playable` player factions, `ai_only` AI factions and a neutral one, all at one planet (as
// make_data), for the tests that need more rows than stock has.
dg::GalacticData make_wide_data(const std::size_t playable, const std::size_t ai_only) {
    dg::GalacticData d;
    dg::Campaign campaign; campaign.name = "Multiplayer"; campaign.locations = {"P"}; campaign.planets = {"P"};
    campaign.supports_custom_settings = true; campaign.is_multiplayer = true;
    campaign.minimum_custom_tech = 1; campaign.maximum_custom_tech = 5;
    for (std::size_t index = 0; index < playable + ai_only; ++index) {
        const std::string name = (index < playable ? "PLAYER_" : "AI_") + std::to_string(index + 1);
        dg::Faction row; row.name = name; row.is_neutral = false; row.is_playable = index < playable;
        row.displayed_tech_level_adjustment = 0;
        row.multiplayer_campaign_heroes = {"Hero", "Hero"};
        d.factions.push_back(row);
        campaign.starting_credits.push_back({name, 9000}); campaign.starting_tech_levels.push_back({name, 2});
        campaign.max_tech_levels.push_back({name, 5}); campaign.home_locations.push_back({name, "P"});
    }
    dg::Faction neutral; neutral.name = "NEUTRAL"; neutral.is_neutral = true; neutral.displayed_tech_level_adjustment = 0;
    d.factions.push_back(neutral);
    dg::Planet planet; planet.name = "P"; planet.galactic_position = dg::Position{}; planet.behaviors = {"PLANET"};
    d.planets.push_back(planet);
    d.constants = {{"MaximumFleetMovementDistance", "10", whole(10)}, {"Fiscal_Cycle_Time_In_Secs", "45", whole(45)},
        {"AutoResolveVoteDefaultTimeOut", "15", whole(15)}};
    d.campaigns.push_back(campaign);
    return d;
}
eawr::units::GalacticTypeTable make_types() {
    eawr::units::GalacticType ship; ship.name = "Ship"; ship.object_class = "SpaceUnit"; ship.can_hyperspace_without_ability = true;
    auto hero = ship; hero.name = "Hero";
    eawr::units::GalacticTypeTable table; table.types = {ship, hero};
    return table;
}
// What one peer owns: its installed content. Pointers into itself: never moved.
struct Local {
    dg::GalacticData data;
    eawr::units::GalacticTypeTable types;
    cp::MpLocalContent content;
    explicit Local(const Names& names = {}) : Local(make_data(names)) {}
    explicit Local(dg::GalacticData made_up) : data(std::move(made_up)), types(make_types()) {
        content.data = &data; content.types = &types;
        content.script_manifest_digest = std::string(64, 'a'); content.xml_digest = std::string(64, 'b');
        content.command_quota = static_cast<std::uint32_t>(net::max_batch_commands);
        content.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
        content.ai_configuration = [](std::string_view faction, gc::PlayerId player, std::string_view) {
            std::string text = "ai:" + std::string(faction) + ":" + std::to_string(player);
            return eawr::core::Result<Bytes>::success(Bytes(text.begin(), text.end()));
        };
    }
    Local(const Local&) = delete;
    Local& operator=(const Local&) = delete;
    std::vector<gc::MpLobbyCampaign> catalog() const { return cp::list_mp_lobby_campaigns(data); }
};

constexpr std::uint64_t match_seed = 4242;
const char* const difficulty = "Normal_Default";

// ---- codec, versioning, mode ----

net::GalacticLobbyOptions two_side_options(const Local& local) {
    return require(net::default_galactic_lobby_options(local.catalog().front(), difficulty, match_seed, 3, 2));
}
net::GalacticLobbyOptions coop_options(const Local& local) {
    return require(net::default_galactic_lobby_options(local.catalog().front(), difficulty, match_seed, 3, 1));
}

void codec_and_mode() {
    // #10153 (CGS-28): a new local campaign takes the host's 32-bit draw, so consecutive new campaigns differ.
    std::set<std::uint64_t> drawn;
    for (int start = 0; start < 4; ++start)
        drawn.insert(eawr::viewer::galactic::local_campaign_seed({}, [] { return net::draw_galactic_session_seed(); }));
    expect(drawn.size() > 1 && *drawn.rbegin() <= std::numeric_limits<std::uint32_t>::max(),
        "new campaigns get different seeds that fit 32 bits");
    Local local;
    const auto options = two_side_options(local);
    const auto game = require(net::encode_galactic_lobby_game(options));
    expect(game.map == "Multiplayer", "the campaign is the room's map string");
    const std::string text(game.options.begin(), game.options.end());
    // The agreed bytes, pinned: any change to this text is a new version.
    expect(text == "gc7 3 4242 2 15 0 0 0 0 0 1 0 1 0 0 0 0 1 \"Normal_Default\" 4 1 1 0 \"REBEL\" 1 2 2 2 0 \"EMPIRE\" 1 2 3 3 0 \"UNDERWORLD\" 0 2 4 4 0 \"NEUTRAL\" 0 2",
        "gc7 options bytes: " + text);
    {   // DC-7 #8374: the host's cheats flag. A new room has it off; it rides the agreed bytes after the vote timeout and
        // the roster every peer derives, and an older gc2 text (no flag) is refused by name.
        expect(!options.cheats_permitted, "a new GC room starts with cheats off");
        auto cheats = options; cheats.cheats_permitted = true;
        const auto bytes = require(net::encode_galactic_lobby_game(cheats));
        const std::string cheat_text(bytes.options.begin(), bytes.options.end());
        expect(cheat_text.rfind("gc7 3 4242 2 15 1 0 0 ", 0) == 0, "the cheats flag follows the vote timeout: " + cheat_text);
        expect(require(net::decode_galactic_lobby_game(bytes)).cheats_permitted, "every peer decodes the host's cheats flag");
        auto old = game; old.options[2] = '2';
        const auto refused = net::decode_galactic_lobby_game(old);
        expect(!refused && refused.error().message.find("version 2") != std::string::npos, "a gc2 room text is refused by name");
        auto forged = bytes; forged.options[cheat_text.find(" 1 0 ") + 1] = '2';
        expect(!net::decode_galactic_lobby_game(forged), "a non-canonical cheats word is refused");
    }
    expect(net::lobby_game_mode(game) == net::LobbyGameMode::galactic, "the tag makes it a Galactic Conquest room");
    expect(require(net::decode_galactic_lobby_game(game)) == options, "options round trip");
    expect(require(net::encode_galactic_lobby_game(require(net::decode_galactic_lobby_game(game)))) == game, "re-encoding keeps the bytes");

    auto custom = options;
    custom.custom = true; custom.credits = 12000; custom.starting_tech = 2; custom.maximum_tech = 4; custom.allow_heroes = false;
    custom.auto_resolve = 3; custom.rows[1].dropout = gc::FactionControl::passive; custom.seed = 0xFFFFFFFFULL;
    custom.vote_timeout = 45;
    expect(require(net::decode_galactic_lobby_game(require(net::encode_galactic_lobby_game(custom)))) == custom, "custom options round trip");
    {   // #6156: the battle-vote timeout is a host setting. It defaults to the data's GameConstants AutoResolveVoteDefaultTimeOut
        // (stock 15; owner decision 2026-11-30 retired D11's fixed 30 s), the host range is 5..120, and it rides the agreed bytes.
        expect(options.vote_timeout == 15, "a new room offers the data's AutoResolveVoteDefaultTimeOut (stock 15)");
        expect(net::galactic_lobby_clamp_vote_timeout(-3) == 5 && net::galactic_lobby_clamp_vote_timeout(0) == 5
            && net::galactic_lobby_clamp_vote_timeout(4) == 5 && net::galactic_lobby_clamp_vote_timeout(5) == 5
            && net::galactic_lobby_clamp_vote_timeout(60) == 60 && net::galactic_lobby_clamp_vote_timeout(120) == 120
            && net::galactic_lobby_clamp_vote_timeout(121) == 120 && net::galactic_lobby_clamp_vote_timeout(100000) == 120,
            "the host range is 5 to 120 seconds");
        // A mod's authored value is the room's default (no project override); only the roster's own maximum bounds it.
        for (const auto& [authored, expected] : {std::pair{"15", 15U}, {"7", 7U}, {"45", 45U}, {"0", 0U}, {"-4", 0U},
                 {"900", std::min<std::uint32_t>(900U, gc::mp_roster_max_vote_timeout_seconds)}}) {
            Local authored_local;
            for (auto& constant : authored_local.data.constants)
                if (constant.tag == "AutoResolveVoteDefaultTimeOut") { constant.text = authored; constant.number = whole(std::stoll(authored)); }
            expect(require(net::default_galactic_lobby_options(authored_local.catalog().front(), difficulty, match_seed)).vote_timeout == expected,
                std::string("a room opens at the authored AutoResolveVoteDefaultTimeOut: ") + authored);
        }
        auto codec = options; codec.vote_timeout = 120;
        const auto bytes = require(net::encode_galactic_lobby_game(codec));
        expect(std::string(bytes.options.begin(), bytes.options.end()).find(" 2 120 0 ") != std::string::npos,
            "the timeout is in the agreed bytes after the auto-resolve value");
        expect(require(net::decode_galactic_lobby_game(bytes)).vote_timeout == 120, "the timeout round trips");
        codec.vote_timeout = gc::mp_roster_max_vote_timeout_seconds + 1U;
        expect(!net::encode_galactic_lobby_game(codec), "a timeout beyond the campaign's lifetime is refused");
    }

    // The AI perception seed is 32-bit: a wider seed is refused by name on every entry point.
    auto wide = options;
    wide.seed = (std::uint64_t{1} << 32U) + 5U;
    const auto wide_encoded = net::encode_galactic_lobby_game(wide);
    expect(!wide_encoded && wide_encoded.error().message.find("32 bits") != std::string::npos, "a seed above 32 bits is refused when encoding");
    const auto wide_default = net::default_galactic_lobby_options(local.catalog().front(), difficulty, wide.seed);
    expect(!wide_default && wide_default.error().message.find("32 bits") != std::string::npos, "default options refuse a seed above 32 bits");
    auto wide_game = game;
    const std::string narrow = std::to_string(options.seed), widened = std::to_string(wide.seed);
    std::string wide_bytes(wide_game.options.begin(), wide_game.options.end());
    wide_bytes.replace(wide_bytes.find(' ' + narrow + ' ') + 1, narrow.size(), widened);
    wide_game.options.assign(wide_bytes.begin(), wide_bytes.end());
    const auto wide_decoded = net::decode_galactic_lobby_game(wide_game);
    expect(!wide_decoded && wide_decoded.error().message.find("32 bits") != std::string::npos, "decoding refuses a seed above 32 bits by name");

    // Versioning: a newer tag is refused by name, never read as the current one.
    auto future = game;
    future.options[2] = '8'; // gc7 is this build's text
    const auto refused = net::decode_galactic_lobby_game(future);
    expect(!refused && refused.error().message.find("version 8") != std::string::npos, "an unknown version is refused by name");
    auto previous = game;
    previous.options[2] = '1';
    const auto old_refused = net::decode_galactic_lobby_game(previous);
    expect(!old_refused && old_refused.error().message.find("version 1") != std::string::npos,
        "the previous version, which has no vote timeout, is refused by name");
    expect(net::lobby_game_mode(future) == net::LobbyGameMode::galactic, "a future GC version is still a GC room");
    auto zero = game;
    zero.options[2] = '0';
    expect(!net::decode_galactic_lobby_game(zero), "version zero is refused");
    // Canonical bytes only.
    for (const auto& change : std::vector<std::function<void(net::LobbyGame&)>>{
             [](net::LobbyGame& g) { g.options.push_back(' '); },
             [](net::LobbyGame& g) { g.options.insert(g.options.begin() + 4, ' '); },
             [](net::LobbyGame& g) { g.options.push_back('0'); },
             [](net::LobbyGame& g) { g.options.insert(g.options.begin() + 4, '0'); },
             [](net::LobbyGame& g) { g.options.clear(); },
             [](net::LobbyGame& g) { g.options.assign({'g', 'c', '1'}); }})
    {
        auto changed = game;
        change(changed);
        expect(!net::decode_galactic_lobby_game(changed), "non-canonical option bytes are refused");
    }
    for (std::size_t size = 0; size < game.options.size(); ++size) {
        auto truncated = game;
        truncated.options.resize(size);
        expect(!net::decode_galactic_lobby_game(truncated), "a truncated option blob is refused at " + std::to_string(size));
    }
    // Encoder bounds.
    auto broken = options; broken.auto_resolve = 4;
    expect(!net::encode_galactic_lobby_game(broken), "auto-resolve is one of the four authored values");
    broken = options; broken.input_delay = 0;
    expect(!net::encode_galactic_lobby_game(broken), "an input delay is required");
    broken = options; broken.rows.resize(1);
    expect(!net::encode_galactic_lobby_game(broken), "a campaign has at least two factions");
    broken = options; broken.campaign.clear();
    expect(!net::encode_galactic_lobby_game(broken), "a campaign is named");
    auto bad_dropout = game;
    const std::string with_dropout = text;
    const auto at = with_dropout.rfind(" 2");
    bad_dropout.options.assign(with_dropout.begin(), with_dropout.begin() + static_cast<std::ptrdiff_t>(at));
    bad_dropout.options.push_back(' '); bad_dropout.options.push_back('9');
    expect(!net::decode_galactic_lobby_game(bad_dropout), "a dropout other than AI or passive is refused");

    // Mode detection never mistakes a skirmish room.
    net::LobbyGame skirmish{"data/art/maps/test.ted", {'1', ' ', '3', ' ', '0'}};
    expect(net::lobby_game_mode(skirmish) == net::LobbyGameMode::skirmish && !net::decode_galactic_lobby_game(skirmish),
        "a skirmish blob is not a GC room");
    expect(net::lobby_game_mode(net::LobbyGame{}) == net::LobbyGameMode::skirmish
        && net::lobby_game_mode(net::LobbyGame{"m", {'g', 'c'}}) == net::LobbyGameMode::skirmish
        && net::lobby_game_mode(net::LobbyGame{"m", {'g', 'c', 'x', ' '}}) == net::LobbyGameMode::skirmish, "no tag, no GC mode");
}

void skirmish_bytes_pinned() {
    eawr::skirmish::FixtureOptions options;
    options.map = "data/art/maps/test.ted"; options.seed = 7; options.victory_condition = eawr::sim::tactical::VictoryCondition::enemy_starbase_destroyed;
    options.match.emplace();
    auto& m = *options.match;
    m.allow_heroes = true; m.allow_superweapons = false; m.free_starting_units = true; m.pre_built_base = false; m.allow_random_events = true;
    m.credits = Fixed::from_raw(12345); m.start_tech = 2; m.max_tech = 5; m.game_timer = 30; m.win_integer = 3; m.auto_resolve = 2;
    m.win_float = Fixed::from_raw(99); m.win_condition = "WC"; m.tactical_win_condition = "SW";
    options.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 1, true, {}, 0}, {2, "Empire", 2, false, {}, 1}};
    const auto game = require(viewer::encode_lan_lobby_game(options, 3));
    const std::string text(game.options.begin(), game.options.end());
    expect(text == "6 3 0 0 1 7 1 1 1 0 1 0 1 12345 2 5 30 3 2 99 \"WC\" \"SW\" 2 1 \"Rebel\" 1 2 0 0 1 0 2 \"Empire\" 2 3 0 1 1 0 0",
        "skirmish options text v6 carries the cheats flag (DC-7) and each row's AI level and autofire preference (AB-45): " + text);
    {
        // DC-7 #8374: the host's cheats flag is the third word; a guest decodes exactly what the host encoded.
        auto with_cheats = options; with_cheats.cheats_permitted = true; with_cheats.space_fleet_grouping = true;
        const auto cheat_game = require(viewer::encode_lan_lobby_game(with_cheats, 3));
        const std::string cheat_text(cheat_game.options.begin(), cheat_game.options.end());
        expect(cheat_text.rfind("6 3 1 1 1 7 ", 0) == 0, "the cheats flag is carried in the staging text: " + cheat_text);
        net::LobbySnapshot cheat_snapshot; cheat_snapshot.game = cheat_game;
        const auto decoded = viewer::decode_lan_lobby_game(cheat_snapshot);
        expect(decoded && decoded.value().cheats_permitted && decoded.value().space_fleet_grouping, "every peer decodes the host's cheats flag");
        net::LobbySnapshot old_snapshot; old_snapshot.game = game;
        old_snapshot.game.options[0] = '4';
        expect(!viewer::decode_lan_lobby_game(old_snapshot), "a v4 staging text (no autofire preference) is refused by name");
        auto forged = cheat_game; forged.options[4] = '2';
        net::LobbySnapshot forged_snapshot; forged_snapshot.game = forged;
        expect(!viewer::decode_lan_lobby_game(forged_snapshot), "a non-canonical cheats word is refused");
    }
    expect(game.map == "data/art/maps/test.ted" && net::lobby_game_mode(game) == net::LobbyGameMode::skirmish,
        "a skirmish room stays a skirmish room");
    expect(!net::decode_galactic_lobby_game(game), "the GC codec never reads skirmish bytes");
    net::LobbySnapshot snapshot; snapshot.game = game;
    expect(viewer::decode_lan_lobby_game(snapshot).has_value(), "the skirmish codec still reads its own bytes");
    auto galactic = require(net::encode_galactic_lobby_game(two_side_options(Local{})));
    snapshot.game = galactic;
    expect(!viewer::decode_lan_lobby_game(snapshot), "the skirmish codec refuses GC bytes");
}

// ---- the campaign list ----

// #5512: the campaign content loads on a worker. While it runs the UI thread's other backend calls return at once
// instead of waiting behind the load, and a failed load still ends in a ready, refusing backend.
void content_load_never_blocks_the_ui_thread() {
    // The gate is shared with the detached prefetch thread, which may outlive a failing expect below.
    struct Gate {
        std::mutex mutex;
        std::condition_variable changed;
        bool released = false, entered = false;
        std::atomic<int> loads{0};
        void release() { { const std::lock_guard lock(mutex); released = true; } changed.notify_all(); }
    };
    const auto gate = std::make_shared<Gate>();
    auto backend = std::make_shared<viewer::GalacticLobbyBackend>(viewer::GalacticLobbyLoader([gate] {
        ++gate->loads;
        std::unique_lock lock(gate->mutex);
        gate->entered = true;
        gate->changed.notify_all();
        gate->changed.wait(lock, [&] { return gate->released; });
        return eawr::core::Result<viewer::GalacticLobbyContent>::failure(
            eawr::core::Diagnostic{.code = "EAWR-TEST-5512", .message = "synthetic slow load",
                .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    }));
    // A failing expect must still let the gated loader return (the frame task and the prefetch thread wait on it),
    // or the test hangs instead of failing; `frame` is declared outside the try so its wait happens after the release.
    std::future<bool> frame;
    try {
        expect(!backend->content_ready(), "a backend built from a loader is not ready before the load");
        viewer::GalacticLobbyBackend::prefetch_content(backend);
        viewer::GalacticLobbyBackend::prefetch_content(backend);
        {
            std::unique_lock lock(gate->mutex);
            expect(gate->changed.wait_for(lock, std::chrono::seconds(30), [&] { return gate->entered; }), "the prefetch thread runs the loader");
        }
        // The calls the lobby makes every frame, on a stand-in UI thread with a bounded deadline.
        frame = std::async(std::launch::async, [&] {
            const auto view = backend->checkpoint_view();
            backend->clear_checkpoint();
            return backend->agreement() == nullptr && !view && !backend->content_ready();
        });
        expect(frame.wait_for(std::chrono::seconds(10)) == std::future_status::ready,
            "agreement, checkpoint view and clear return while the content load is still running");
        if (frame.wait_for(std::chrono::seconds(0)) == std::future_status::ready) expect(frame.get(), "the frame calls saw an unloaded, empty backend");
        gate->release();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!backend->content_ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        expect(backend->content_ready(), "the backend becomes ready when the load returns");
        const auto error = backend->load_error();
        expect(error && error->code == "EAWR-TEST-5512", "a failed load is kept as the load error");
        expect(backend->campaigns().empty(), "a failed load lists no campaigns");
        expect(gate->loads == 1, "two prefetch requests run the loader once");
    } catch (...) {
        gate->release();
        throw;
    }
}

void campaign_list() {
    Local local;
    auto& data = local.data;
    const auto base = data.campaigns.front();
    auto add = [&](const std::string& name, auto change) { auto row = base; row.name = name; change(row); data.campaigns.push_back(row); };
    add("Solo", [](dg::Campaign& c) { c.is_multiplayer = false; });
    add("Unset", [](dg::Campaign& c) { c.is_multiplayer.reset(); });
    add("Hidden", [](dg::Campaign& c) { c.is_listed = false; });
    add("Tutorial", [](dg::Campaign& c) { c.tutorial = true; });
    add("Second", [](dg::Campaign& c) { c.supports_custom_settings = false; c.minimum_custom_tech.reset(); c.maximum_custom_tech.reset(); });
    const auto list = cp::list_mp_lobby_campaigns(data);
    expect(list.size() == 2 && list[0].name == "Multiplayer" && list[1].name == "Second",
        "only Is_Listed + Is_Multiplayer campaigns, registry order, no tutorial");
    expect(cp::find_mp_lobby_campaign(list, "multiplayer") == &list[0] && !cp::find_mp_lobby_campaign(list, "Solo"), "lookup is case-insensitive and filtered");
    const auto& first = list[0];
    expect(first.supports_custom_settings && first.minimum_custom_tech == 1 && first.maximum_custom_tech == 5 && !list[1].supports_custom_settings,
        "custom settings and their limits come from the campaign");
    expect(first.factions.size() == 4 && first.factions[0] == gc::MpLobbyFaction{1, 1, 0, "REBEL", true, false, true, {9000, 2, 5}}
        && first.factions[2] == gc::MpLobbyFaction{3, 3, 0, "UNDERWORLD", false, false, false, {9000, 2, 5}}
        && first.factions[3] == gc::MpLobbyFaction{4, 4, 0, "NEUTRAL", false, true, false, {0, 0, 5}},
        "faction rows follow the data's faction order; the neutral faction is listed and unplayable");
    // GCMP-AI-01/03: a playable faction's AI seat runs its Basic_AI; an ambient faction's runs only the entry's own pair.
    {
        auto assigned = local.data;
        assigned.campaigns.front().ai_player_control = {{"underworld", "Pirate_AI"}};
        const auto rows = cp::list_mp_lobby_campaigns(assigned).front().factions;
        expect(rows[2].ai_controller && !rows[3].ai_controller,
            "an ambient faction with an authored AI_Player_Control pair has a controller; Neutral never has one");
    }
    // A mod that renames and adds factions needs no code change.
    Local modded(Names{"CORPORATE_SECTOR", "ZANN_CONSORTIUM", "HUTT_CARTEL", "UNCLAIMED"});
    const auto modded_list = modded.catalog();
    expect(modded_list.size() == 1 && modded_list[0].factions[1].name == "ZANN_CONSORTIUM" && modded_list[0].factions[3].neutral,
        "renamed factions are listed as authored");
    auto extra = modded.data.factions[2];
    extra.name = "BLACK_SUN";
    modded.data.factions.insert(modded.data.factions.begin() + 3, extra);
    modded.data.campaigns[0].home_locations.push_back({"BLACK_SUN", "P"});
    expect(cp::list_mp_lobby_campaigns(modded.data)[0].factions.size() == 5, "a faction the campaign's records name is listed, however many there are");
    modded.data.campaigns[0].home_locations.pop_back();
    expect(cp::list_mp_lobby_campaigns(modded.data)[0].factions.size() == 4, "a faction no campaign record names is not listed");
    // #6812 / CGS-24: several Is_Neutral factions (a mod's free-mode team slots) are all listed, as retail creates a player for
    // every faction; the first neutral row is the root neutral.
    {
        auto team = *std::find_if(modded.data.factions.begin(), modded.data.factions.end(),
            [](const auto& faction) { return faction.is_neutral.value_or(false); });
        for (const char* name : {"NEUTRAL_TEAM_1", "NEUTRAL_TEAM_2"}) { team.name = name; modded.data.factions.push_back(team); }
        const auto rows = cp::list_mp_lobby_campaigns(modded.data)[0].factions;
        const auto neutrals = std::count_if(rows.begin(), rows.end(), [](const auto& row) { return row.neutral; });
        expect(neutrals == 3 && rows.size() == 6 && !rows[3].playable && rows[3].neutral,
            "every neutral faction is listed, unplayable, in table order");
    }
}

// #11873: the shown list goes by Sort_Order, then by name (WGP-66); a campaign without the tag counts as 1000 (WGP-74).
void campaign_list_order() {
    Local local;
    auto& data = local.data;
    const auto base = data.campaigns.front();
    data.campaigns.clear();
    const auto add = [&](const std::string& name, const std::optional<std::int64_t> order) {
        auto row = base; row.name = name; row.sort_order = order; data.campaigns.push_back(row);
    };
    add("Heading_One", 2); add("Heading_Two", 5); add("Untagged", std::nullopt); add("Last", 1001);
    add("Two_B", 6); add("One_B", 4); add("One_A", 4); add("Same_Title", 4); add("First", -1); add("Just_Before", 999);
    const auto catalog = cp::list_mp_lobby_campaigns(data);
    expect(catalog.size() == 10 && catalog.front().name == "Heading_One" && catalog[2].sort_order == 1000,
        "the catalog keeps the data's order; a missing Sort_Order is 1000");
    // The displayed names decide between equal numbers, not the IDs, and case does not count.
    const std::map<std::string, std::string> titles{{"One_B", "alpha Way"}, {"One_A", "Beta way"}, {"Same_Title", "ALPHA WAY"}};
    std::vector<cp::LobbyCampaignRow> rows;
    for (const auto& campaign : catalog) {
        const auto title = titles.find(campaign.name);
        rows.push_back({&campaign, title == titles.end() ? campaign.name : title->second});
    }
    cp::sort_lobby_campaign_rows(rows);
    std::vector<std::string> shown;
    for (const auto& row : rows) shown.push_back(row.campaign->name);
    expect(shown == std::vector<std::string>{"First", "Heading_One", "One_B", "Same_Title", "One_A", "Heading_Two", "Two_B",
            "Just_Before", "Untagged", "Last"},
        "rows go by Sort_Order, then by displayed name ignoring case, then in the data's order");
    expect(cp::first_hostable_lobby_campaign(catalog)->name == "Heading_One", "the campaign a new room opens on is not changed by the sort");
}

// ---- the campaign list shows the authored name and description (#4553) ----

void campaign_labels() {
    Local local;
    local.data.campaigns[0].text_id = "TEXT_CAMPAIGN_SINGLE_21";
    local.data.campaigns[0].description_text = "TEXT_CAMPAIGN_DESC_21";
    const auto list = local.catalog();
    expect(list[0].text_id == "TEXT_CAMPAIGN_SINGLE_21" && list[0].description_text == "TEXT_CAMPAIGN_DESC_21",
        "the list carries the campaign's Text_ID and Description_Text keys");
    expect(list[0].planet_points.size() == 1 && list[0].planet_points[0].first.raw() == 0 && list[0].planet_points[0].second.raw() == 0,
        "the list carries each planet's galactic position for the staging preview");
    const std::map<std::string, std::string, std::less<>> table{
        {"TEXT_CAMPAIGN_SINGLE_21", "Galactic Conquest"}, {"TEXT_CAMPAIGN_DESC_21", "Rule the galaxy.\\nSecond line."}};
    const auto resolve = [&](const std::string_view key) -> std::optional<std::string> {
        const auto found = table.find(key);
        if (found == table.end()) return std::nullopt;
        return found->second;
    };
    auto labels = cp::label_mp_lobby_campaign(list[0], resolve);
    expect(labels.title == "Galactic Conquest" && labels.description == "Rule the galaxy.\nSecond line." && labels.missing.empty(),
        "the stock campaign shows its localized name and description, with the line break expanded");
    auto gone = list[0];
    gone.text_id = "TEXT_MOD_NAME"; gone.description_text = "TEXT_MOD_DESC";
    labels = cp::label_mp_lobby_campaign(gone, resolve);
    expect(labels.title == gone.name && labels.description.empty()
            && labels.missing == std::vector<std::string>{"TEXT_MOD_NAME", "TEXT_MOD_DESC"},
        "a campaign whose text is missing falls back to its ID, no description, and names the missing keys");
    gone.text_id.clear(); gone.description_text.clear();
    labels = cp::label_mp_lobby_campaign(gone, resolve);
    expect(labels.title == gone.name && labels.description.empty() && labels.missing.empty(),
        "a campaign that authors no text shows its ID without a log line");
}

// ---- staging validation, on hand-built room snapshots ----

net::LobbySeat seat_of(std::uint32_t peer, std::uint32_t id, const net::GalacticLobbyOptions& options, gc::PlayerId row, const std::string& name) {
    const auto found = std::find_if(options.rows.begin(), options.rows.end(), [&](const auto& value) { return value.player == row; });
    std::uint32_t side{};
    for (const auto& value : options.rows) if (value.human) { ++side; if (value.player == row) break; }
    return {peer, sim::SeatId{id}, row, {name, found->faction, 0, side, row}, false};
}
net::LobbySnapshot snapshot_of(const net::GalacticLobbyOptions& options, std::vector<net::LobbySeat> seats) {
    net::LobbySnapshot snapshot;
    snapshot.game = require(net::encode_galactic_lobby_game(options));
    snapshot.seats = std::move(seats);
    return snapshot;
}
bool refused(const net::LobbySnapshot& snapshot, bool starting, const std::vector<gc::MpLobbyCampaign>& catalog, const std::string& fragment = {}) {
    const auto result = net::validate_galactic_lobby(snapshot, starting, catalog);
    if (result) return false;
    return fragment.empty() || result.error().message.find(fragment) != std::string::npos;
}

// A mod with no Is_Multiplayer campaign (#6010): its dummy entries start as a faction nobody can hold. Names are arbitrary.
void coop_catalog_without_multiplayer_campaign() {
    Local local(Names{"ALPHA_HOUSE", "BETA_GUILD", "GAMMA_SWARM", "OMEGA_NOBODY"});
    auto& data = local.data;
    // a faction the data lists as not playable, and one that is neutral
    dg::Faction hostile; hostile.name = "DELTA_RAIDERS"; hostile.is_neutral = false; hostile.is_playable = false;
    hostile.displayed_tech_level_adjustment = 0;
    data.factions.push_back(hostile);
    auto base = data.campaigns.front();
    base.is_multiplayer = false; base.name = "Filler_One"; base.starting_active_player = "Delta_Raiders";
    base.home_locations.push_back({"DELTA_RAIDERS", "P"});
    data.campaigns.front() = base;
    auto add = [&](const std::string& name, const std::string& starter) {
        auto row = base; row.name = name; row.starting_active_player = starter; data.campaigns.push_back(row);
    };
    add("Filler_Neutral", "OMEGA_NOBODY");     // neutral starter
    add("Filler_Missing", "NOT_IN_THE_DATA");  // starter is no faction
    add("Filler_AiOnly", "GAMMA_SWARM");       // a faction the data does not let a player hold
    expect(cp::list_all_lobby_campaigns(data).empty(), "entries whose starter cannot be held are not listed");
    expect(cp::first_hostable_lobby_campaign(cp::list_all_lobby_campaigns(data)) == nullptr, "an empty catalog has no hostable row");
    add("Real_Solo_Beta", "Beta_Guild");
    add("Real_Solo_Alpha", "ALPHA_HOUSE");
    const auto list = cp::list_all_lobby_campaigns(data);
    expect(list.size() == 2 && list[0].name == "Real_Solo_Beta" && list[1].name == "Real_Solo_Alpha",
        "playable starters are listed in registry order, whatever their names");
    const auto* first = cp::first_hostable_lobby_campaign(list);
    expect(first == &list[0], "the room opens on the first eligible row, not on the registry's first entry");
    auto options = net::default_galactic_lobby_options(*first, difficulty, match_seed);
    expect(options.has_value(), "the first eligible row opens a room");
    // the unplayable-first order still hosts: a hand-built catalog with a row that cannot seat anyone ahead of a good one
    auto catalog = list;
    catalog.insert(catalog.begin(), catalog[0]);
    for (auto& faction : catalog[0].factions) faction.playable = false;
    expect(cp::first_hostable_lobby_campaign(catalog) == &catalog[1], "a row with no playable faction is skipped");
    expect(!net::default_galactic_lobby_options(catalog[0], difficulty, match_seed).has_value(), "the skipped row is the one that would be refused");
    // #8497: a room opened again opens on the host's last pick (keeping its mode); an unknown or unhostable pick falls back to the first row.
    expect(net::galactic_lobby_host_campaign(list, "Real_Solo_Alpha") == &list[1], "the host's last pick is the row a new room opens on");
    expect(net::galactic_lobby_host_campaign(list, "") == &list[0] && net::galactic_lobby_host_campaign(list, "Gone") == &list[0],
        "no pick, or a pick the catalog no longer lists: the first hostable row");
    expect(net::galactic_lobby_host_campaign(catalog, catalog[0].name) == &catalog[1], "a pick with no playable faction is not opened on");
    // co-op rows name the faction the players take
    expect(cp::lobby_campaign_row_title(list[0], "Gateways") == "BETA_GUILD - Gateways"
        && cp::lobby_campaign_row_title(list[1], "Gateways") == "ALPHA_HOUSE - Gateways",
        "a co-op row names its faction first, so a cut caption keeps it");
    auto multiplayer = list[0]; multiplayer.single_player_rules = false;
    expect(cp::lobby_campaign_row_title(multiplayer, "Gateways") == "Gateways", "a multiplayer row keeps its title");
}

// Design B2: single-player entries join the list only on request, as co-op rows on their authored human faction.
void coop_single_player_sets() {
    Local local;
    auto& data = local.data;
    const auto base = data.campaigns.front();
    auto add = [&](const std::string& name, auto change) { auto row = base; row.name = name; change(row); data.campaigns.push_back(row); };
    add("SoloRebel", [](dg::Campaign& c) { c.is_multiplayer = false; c.starting_active_player = "Rebel"; });
    add("SoloHidden", [](dg::Campaign& c) { c.is_multiplayer = false; c.starting_active_player = "Rebel"; c.is_listed = false; });
    add("SoloTutorial", [](dg::Campaign& c) { c.is_multiplayer = false; c.starting_active_player = "Rebel"; c.tutorial = true; });
    add("SoloStory", [](dg::Campaign& c) { c.is_multiplayer = false; c.starting_active_player = "Rebel"; c.is_story_campaign = true; });
    add("SoloNoHuman", [](dg::Campaign& c) { c.is_multiplayer = false; c.starting_active_player.clear(); });
    expect(cp::list_mp_lobby_campaigns(data).size() == 1, "single-player entries stay out of the multiplayer list");
    const auto coop_tab = cp::list_coop_sp_lobby_campaigns(data);
    expect(coop_tab.size() == 1 && coop_tab[0].name == "SoloRebel" && coop_tab[0].single_player_rules,
        "the co-op list holds only listed, non-tutorial, non-story entries with a human faction");
    const auto list = cp::list_all_lobby_campaigns(data);
    expect(list.size() == 2 && list[0].name == "Multiplayer" && !list[0].single_player_rules && list[1] == coop_tab[0],
        "the combined list is the multiplayer tab then the co-op tab");
    expect(list[0] == cp::list_mp_lobby_campaigns(data)[0], "the multiplayer row is unchanged by the co-op list");
    std::size_t playable{};
    for (const auto& faction : list[1].factions) if (faction.playable) { ++playable; expect(faction.name == "REBEL", "only the authored human faction is playable"); }
    expect(playable == 1, "one playable faction on a single-player entry");
    auto options = require(net::default_galactic_lobby_options(list[1], difficulty, match_seed, 3, 2));
    std::size_t humans{};
    for (const auto& row : options.rows) humans += row.human ? 1 : 0;
    expect(humans == 1, "a single-player entry plans one co-op side even when two sides are asked for");
    const auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "host"), seat_of(1, 2, options, 1, "guest")});
    auto solo_game = snapshot; solo_game.game.map = "SoloRebel";
    expect(net::validate_galactic_lobby(solo_game, true, list).has_value(), "co-op seats validate on a single-player entry");
    expect(refused(solo_game, false, local.catalog(), "not an eligible campaign"), "the multiplayer catalog still refuses it");
    viewer::GalacticLobbyBackend backend(local.content);
    expect(backend.campaigns() == list && backend.validate(solo_game, true).has_value(),
        "the production backend offers and validates the co-op campaign at Start");
    auto two_rows = options; two_rows.rows[1].human = true;
    expect(refused(snapshot_of(two_rows, {}), false, list, "cannot be held"), "a human row off the authored faction is refused");
}

// #6047: the difficulties a room offers are the entries the AI seats of the selected campaign can run. Start reads only the
// AI seats' player types, so a human starter's and a neutral faction's type never count, and an offered value is never refused.
void difficulty_follows_the_campaigns_ai_types() {
    using Levels = std::array<std::string, 3>;
    using Entries = std::array<std::string, 3>;
    // Two families (a major and a minor type), a type that maps one entry to two levels, and a starter-only family.
    const cp::LobbyAiLevels ai_levels = [](const std::string_view type) -> Levels {
        if (type == "MAJOR_AI" || type == "MAJOR2_AI") return {"Easy_Default", "Normal_Default", "Hard_Default"};
        if (type == "MINOR_AI") return {"Easy_Minor", "Normal_Minor", "Hard_Minor"};
        if (type == "SKEWED_AI") return {"Easy_Default", "Hard_Default", "Hard_Default"};
        if (type == "R_AI") return {"Easy_R", "Normal_R", "Hard_R"};
        if (type == "E_AI") return {"Easy_E", "Normal_E", "Hard_E"};
        return {};
    };
    const Entries default_family{"Easy_Default", "Normal_Default", "Hard_Default"};
    Local local;
    auto& data = local.data;
    for (const char* extra : {"EXTRA_ONE", "EXTRA_TWO"}) {
        auto faction = data.factions[2]; faction.name = extra; data.factions.push_back(faction);
    }
    const auto base = data.campaigns.front();
    // AI types go to the AI factions in turn: EMPIRE, UNDERWORLD, EXTRA_ONE, EXTRA_TWO (the starter is REBEL).
    const auto add = [&](const std::string& name, const std::vector<std::string>& types,
                         const std::vector<std::pair<std::string, std::string>>& more = {}) {
        auto row = base; row.name = name; row.is_multiplayer = false; row.starting_active_player = "REBEL";
        row.ai_player_control.clear();
        const char* const factions[] = {"EMPIRE", "UNDERWORLD", "EXTRA_ONE", "EXTRA_TWO"};
        for (std::size_t index = 0; index < types.size(); ++index) row.ai_player_control.push_back({factions[index], types[index]});
        for (const auto& [faction, type] : more) row.ai_player_control.push_back({faction, type});
        data.campaigns.push_back(row);
    };
    add("Majors", {"Major_Ai", "Major_Ai"});
    add("Mixed", {"Minor_Ai", "Major_Ai", "Major2_Ai"});
    add("MinorOnly", {"Minor_Ai"});
    add("Skewed", {"Major_Ai", "Skewed_Ai"});
    add("NoAi", {});
    // The reviewer's case: the human starter runs R_AI, the only AI seat runs E_AI; R_AI's entries cannot be run at Start.
    add("StarterAndAi", {"E_Ai"}, {{"REBEL", "R_Ai"}});
    // A type of the starter is the only carrier of an entry: the list must not offer it.
    add("StarterOnlyCarrier", {"Skewed_Ai"}, {{"REBEL", "Major_Ai"}});
    add("NeutralPair", {"Major_Ai"}, {{"NEUTRAL", "Minor_Ai"}});
    const auto list = cp::list_coop_sp_lobby_campaigns(data, ai_levels);
    const auto named = [&](const std::string_view name) -> const gc::MpLobbyCampaign& {
        const auto* found = cp::find_mp_lobby_campaign(list, name);
        expect(found != nullptr, "the co-op entry is listed");
        return *found;
    };
    expect(named("Majors").difficulties == default_family, "one AI family offers its own three entries");
    expect(named("Mixed").difficulties == default_family, "per level the entry most of the always-AI types share wins, though the minor type comes first");
    expect(named("MinorOnly").difficulties == Entries{"Easy_Minor", "Normal_Minor", "Hard_Minor"}, "a campaign of minor AI offers the minor entries");
    expect(named("Skewed").difficulties == Entries{"Easy_Default", "Normal_Default", ""},
        "an entry the AI types map to two levels is not offered: the AI setup would refuse it as ambiguous");
    expect(named("NoAi").difficulties == Entries{}, "a campaign without AI types states no list");
    expect(named("StarterAndAi").difficulties == Entries{"Easy_E", "Normal_E", "Hard_E"},
        "the human starter's AI type is not counted: its entries would be refused at Start");
    expect(named("StarterOnlyCarrier").difficulties == Entries{"Easy_Default", "", ""},
        "an entry only the starter's type carries is not offered, and the AI types' ambiguity still counts");
    expect(named("NeutralPair").difficulties == default_family, "a neutral faction's AI type is not counted");
    expect(cp::list_coop_sp_lobby_campaigns(data)[0].difficulties == Entries{}, "without the AI levels no campaign states a list");

    // Multiplayer entries: a non-playable faction is always AI; playable factions run their Basic_AI only when left to the AI.
    {
        Local mp;
        mp.data.factions[0].basic_ai = "MAJOR_AI"; mp.data.factions[1].basic_ai = "MINOR_AI";
        auto certain = mp.data;
        certain.campaigns[0].ai_player_control = {{"UNDERWORLD", "Major2_Ai"}};
        expect(cp::list_mp_lobby_campaigns(certain, ai_levels)[0].difficulties == default_family,
            "a multiplayer entry with an always-AI faction offers that type's entries, not the playable factions' Basic_AI");
        expect(cp::list_mp_lobby_campaigns(mp.data, ai_levels)[0].difficulties == Entries{},
            "playable factions that disagree share no entry that is safe whichever of them the AI plays");
        // #8289: a playable faction left to the AI runs the entry's own AI_Player_Control type for it, so those types decide the list.
        auto rowed = mp.data;
        rowed.campaigns[0].ai_player_control = {{rowed.factions[0].name, "Major_Ai"}, {rowed.factions[1].name, "Major2_Ai"}};
        expect(cp::list_mp_lobby_campaigns(rowed, ai_levels)[0].difficulties == default_family,
            "a multiplayer entry's own rows for its playable factions, not their Basic_AI, decide the offered entries");
        mp.data.factions[1].basic_ai = "MAJOR2_AI";
        expect(cp::list_mp_lobby_campaigns(mp.data, ai_levels)[0].difficulties == default_family,
            "playable factions' Basic_AI types that all carry an entry offer it");
    }

    // The default and the room options follow the list; every offered entry validates, anything else is refused with a reason.
    const auto& mixed = named("Mixed");
    expect(gc::lobby_default_difficulty(mixed, "Normal_Default") == "Normal_Default"
        && gc::lobby_default_difficulty(named("MinorOnly"), "Normal_Default") == "Normal_Minor"
        && gc::lobby_default_difficulty(named("NoAi"), "Normal_Default") == "Normal_Default", "a room starts at the campaign's Normal entry");
    gc::MpLobbyCampaign gap;
    gap.difficulties = {"Easy_X", "", "Hard_X"};
    expect(gc::lobby_default_difficulty(gap, "F") == "Hard_X", "without a Normal entry the middle of the valid ones, never silently the easiest");
    gap.difficulties = {"Easy_X", "", ""};
    expect(gc::lobby_default_difficulty(gap, "F") == "Easy_X", "a single valid entry is the default");
    expect(gc::lobby_difficulty_offered(mixed, "HARD_DEFAULT") && !gc::lobby_difficulty_offered(mixed, "Hard_Minor"),
        "the offered test folds ASCII case only");
    expect(require(net::default_galactic_lobby_options(named("MinorOnly"), "Normal_Default", match_seed)).difficulty == "Normal_Minor",
        "default options replace a difficulty the campaign's AI does not author");
    expect(require(net::default_galactic_lobby_options(mixed, "Hard_Default", match_seed)).difficulty == "Hard_Default",
        "default options keep an offered difficulty");
    for (const auto& entry : mixed.difficulties) {
        auto options = require(net::default_galactic_lobby_options(mixed, entry, match_seed, 3, 1));
        expect(net::validate_galactic_lobby(snapshot_of(options, {seat_of(0, 1, options, 1, "host")}), false, list).has_value(),
            "every offered difficulty validates");
    }
    for (const char* wrong : {"Hard_Minor", "Normal_Skirmish", "Easy_Story"}) {
        auto options = require(net::default_galactic_lobby_options(mixed, "Normal_Default", match_seed, 3, 1));
        options.difficulty = wrong;
        expect(refused(snapshot_of(options, {seat_of(0, 1, options, 1, "host")}), false, list, "does not apply to campaign Mixed"),
            "a difficulty the campaign does not offer is refused with its reason");
    }
    auto lower = require(net::default_galactic_lobby_options(mixed, "Normal_Default", match_seed, 3, 1));
    lower.difficulty = "normal_default";
    expect(net::validate_galactic_lobby(snapshot_of(lower, {seat_of(0, 1, lower, 1, "host")}), false, list).has_value(),
        "the difficulty compares in any case, as the AI setup does");
    auto free_text = require(net::default_galactic_lobby_options(named("NoAi"), "Whatever_Mod", match_seed, 3, 1));
    expect(free_text.difficulty == "Whatever_Mod"
        && net::validate_galactic_lobby(snapshot_of(free_text, {seat_of(0, 1, free_text, 1, "host")}), false, list).has_value(),
        "a campaign without a list keeps accepting an authored name");
}

// #8071: the host's AI difficulty is ONE setting for every AI faction: a level of the campaign (Easy, Normal or Hard) that the
// room's options carry to every peer, the roster the start agrees, and the campaign's start refuses a peer that cannot offer it.
void host_ai_difficulty_is_one_agreed_setting() {
    Local local;
    auto catalog = local.catalog();
    catalog.front().difficulties = {"Easy_Default", "Normal_Minor", "Hard_Default"};
    const auto& campaign = catalog.front();
    expect(gc::lobby_difficulty_level(campaign, "easy_default") == 0U && gc::lobby_difficulty_level(campaign, "NORMAL_MINOR") == 1U
        && gc::lobby_difficulty_level(campaign, "Hard_Default") == 2U, "a room difficulty names the level of the entry it equals, in any case");
    expect(!gc::lobby_difficulty_level(campaign, "Normal_Default") && !gc::lobby_difficulty_level(campaign, ""),
        "a name none of the campaign's entries carries has no level");
    expect(gc::lobby_difficulty_entry(campaign, 2) == "Hard_Default" && gc::lobby_difficulty_entry(campaign, 3).empty(),
        "a level maps to the campaign's own entry for it");
    gc::MpLobbyCampaign gap;
    gap.difficulties = {"Easy_X", "", "Hard_X"};
    expect(gc::lobby_difficulty_entry(gap, 1).empty(), "a level the campaign's AI types author nothing for has no entry to agree");

    for (std::size_t level = 0; level < 3; ++level) {
        const auto entry = gc::lobby_difficulty_entry(campaign, level);
        // Two planned humans: the snapshot below seats a guest next to the host (D8 plans the host's row only by default).
        const auto options = require(net::default_galactic_lobby_options(campaign, entry, match_seed, 3, 2));
        expect(options.difficulty == entry, "the host's level is the room's difficulty");
        const auto game = require(net::encode_galactic_lobby_game(options));
        const auto guest = require(net::decode_galactic_lobby_game(game));
        expect(guest == options && guest.difficulty == entry, "a guest reads the host's difficulty from the room");
        const auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "host"), seat_of(1, 2, options, 2, "guest")});
        expect(net::validate_galactic_lobby(snapshot, true, catalog).has_value(), "the host's level validates at Start");
        expect(require(net::galactic_roster_draft(snapshot, catalog)).difficulty == entry,
            "the agreed roster carries the level's entry for every AI faction");
        // A peer whose own AI types cannot run the host's level refuses it with a reason instead of playing another level.
        auto other = catalog;
        other.front().difficulties[level].clear();
        other.front().difficulties[(level + 1) % 3] = "Other_Entry";
        expect(refused(snapshot, true, other, "does not apply to campaign Multiplayer"),
            "a peer that cannot offer the host's difficulty refuses the start with its reason");
    }
}

void staging_validation() {
    Local local;
    const auto catalog = local.catalog();
    const auto two = two_side_options(local);
    const auto coop = coop_options(local);
    const auto good = snapshot_of(two, {seat_of(0, 1, two, 1, "host"), seat_of(1, 2, two, 2, "guest")});
    expect(net::validate_galactic_lobby(good, true, catalog).has_value(), "two human sides validate at Start");
    expect(net::validate_galactic_lobby(snapshot_of(coop, {seat_of(0, 1, coop, 1, "host")}), false, catalog).has_value(),
        "editable staging may be incomplete");
    expect(refused(snapshot_of(coop, {seat_of(0, 1, coop, 1, "host")}), true, catalog, "two human seats"), "one human is not a multiplayer game");

    // Not a multiplayer campaign here: the catalog is the Is_Listed + Is_Multiplayer list.
    auto solo = good; solo.game.map = "Solo";
    expect(refused(solo, false, catalog, "not an eligible campaign"), "a campaign outside the multiplayer list is refused");
    auto missing = good; missing.game.map = "Nowhere";
    expect(refused(missing, false, catalog), "an unknown campaign is refused");
    // Rows must be this peer's own local content.
    Local other(Names{"A", "B", "C", "D"});
    expect(refused(good, false, other.catalog(), "differ from the installed content"), "another peer's campaign data is refused");
    auto renamed = local.catalog(); renamed[0].factions[1].name = "EMPIRE_B";
    expect(refused(good, false, renamed, "differ from the installed content"), "faction rows that differ from local content are refused");
    // Planned rows.
    auto third = two;
    third.rows[2].human = true;
    expect(refused(snapshot_of(third, {seat_of(0, 1, third, 1, "host")}), false, catalog, "cannot be held"), "a human row on an unplayable faction is refused");
    auto neutral = two; neutral.rows[3].human = true; neutral.rows[1].human = false;
    expect(refused(snapshot_of(neutral, {}), false, catalog, "cannot be held"), "a neutral faction cannot be held by a player");
    auto no_human = two; no_human.rows[0].human = no_human.rows[1].human = false;
    expect(refused(snapshot_of(no_human, {}), false, catalog, "at least one"), "a room plans at least one player faction");
    // A third human side: three planned rows. Needs a third playable faction.
    Local three_factions;
    three_factions.data.factions[2].is_playable = true;
    const auto three_catalog = three_factions.catalog();
    auto three = require(net::default_galactic_lobby_options(three_catalog.front(), difficulty, match_seed, 3, 3));
    expect(three.rows[0].human && three.rows[1].human && three.rows[2].human, "a room can plan every playable faction (D1, no constant of two)");
    expect(net::validate_galactic_lobby(snapshot_of(three, {seat_of(0, 1, three, 1, "host"), seat_of(1, 2, three, 2, "guest"),
        seat_of(2, 3, three, 3, "third")}), true, three_catalog).has_value(), "a third human side validates at Start");
    // Seats.
    expect(refused(snapshot_of(two, {seat_of(0, 1, two, 1, "host"), seat_of(1, 2, two, 3, "guest")}), false, catalog), "a seat on a row no human may hold is refused");
    auto wrong_side = seat_of(1, 2, two, 2, "guest"); wrong_side.selection.team = 1;
    expect(refused(snapshot_of(two, {seat_of(0, 1, two, 1, "host"), wrong_side}), false, catalog, "follow the faction row"), "a seat's side follows its row");
    auto wrong_faction = seat_of(1, 2, two, 2, "guest"); wrong_faction.selection.faction = "REBEL";
    expect(refused(snapshot_of(two, {seat_of(0, 1, two, 1, "host"), wrong_faction}), false, catalog, "follow the faction row"), "a seat's faction follows its row");
    expect(refused(snapshot_of(two, {seat_of(0, 1, two, 1, "host"), seat_of(1, 2, two, 2, "HOST")}), false, catalog, "duplicate"), "player names are unique, case-insensitively");
    auto uncommitted = good; uncommitted.seats[1].player = 1;
    expect(net::validate_galactic_lobby(uncommitted, false, catalog) && refused(uncommitted, true, catalog, "not committed"), "the owner mapping must be committed at Start");
    // Two planned rows are two places a player may sit; both seats on one row is a co-op game and the other faction is AI.
    const auto shared = snapshot_of(two, {seat_of(0, 1, two, 1, "host"), seat_of(1, 2, two, 1, "guest")});
    expect(net::validate_galactic_lobby(shared, true, catalog).has_value(), "both players on one planned row validate at Start");
    const auto shared_draft = require(net::galactic_roster_draft(shared, catalog));
    expect(shared_draft.teams.size() == 1 && shared_draft.seats.size() == 4 && shared_draft.seats[2].kind == sim::SeatKind::ai
        && shared_draft.seats[2].player == 2 && shared_draft.seats[3].player == 3, "the unclaimed planned faction becomes an AI seat");
    // Co-op: up to eight humans on one side, a ninth is refused with the offer's own rule.
    std::vector<net::LobbySeat> eight, nine;
    for (std::uint32_t peer = 0; peer < 9; ++peer) {
        nine.push_back(seat_of(peer, peer + 1, coop, 1, "p" + std::to_string(peer)));
        if (peer < 8) eight.push_back(nine.back());
    }
    expect(net::validate_galactic_lobby(snapshot_of(coop, eight), true, catalog).has_value(), "eight humans on one side validate");
    expect(refused(snapshot_of(coop, nine), true, catalog, "at most 8 human seats"), "a ninth human is refused");
    expect(net::validate_galactic_lobby(snapshot_of(coop, nine), false, catalog).has_value(), "staging with nine seats is editable; Start refuses");
    // Options.
    auto custom = two; custom.custom = true; custom.credits = 5000; custom.starting_tech = 2; custom.maximum_tech = 4;
    expect(net::validate_galactic_lobby(snapshot_of(custom, {seat_of(0, 1, custom, 1, "host"), seat_of(1, 2, custom, 2, "guest")}), true, catalog).has_value(),
        "custom credits and tech inside the campaign limits");
    auto too_high = custom; too_high.maximum_tech = 6;
    expect(refused(snapshot_of(too_high, {}), false, catalog, "out of range"), "custom tech above the campaign limit is refused");
    auto too_low = custom; too_low.starting_tech = 0;
    expect(refused(snapshot_of(too_low, {}), false, catalog, "out of range"), "custom tech below the campaign limit is refused");
    auto inverted = custom; inverted.maximum_tech = 1;
    expect(refused(snapshot_of(inverted, {}), false, catalog, "out of range"), "maximum tech below starting tech is refused");
    auto stray = two; stray.credits = 100;
    expect(refused(snapshot_of(stray, {}), false, catalog, "custom"), "custom values without the custom option are refused");
    auto no_heroes = two; no_heroes.allow_heroes = false;
    expect(refused(snapshot_of(no_heroes, {}), false, catalog), "heroes off is a custom setting");
    custom.allow_heroes = false;
    expect(net::validate_galactic_lobby(snapshot_of(custom, {seat_of(0, 1, custom, 1, "host"), seat_of(1, 2, custom, 2, "guest")}), true, catalog).has_value(),
        "custom heroes off validates (WGS-14)");
    Local no_custom;
    no_custom.data.campaigns[0].supports_custom_settings = false;
    expect(refused(snapshot_of(custom, {}), false, no_custom.catalog(), "does not support"), "a campaign without custom settings refuses them");
    expect(refused(snapshot_of(two, {}), false, catalog) == false, "options alone validate");
}

// #11871: the custom settings start at the campaign's own values and keep its limits (WGP-68..70); a campaign that leaves the tags out
// supports them, with credits 0 to 10000 and tech 1 to 5 (WGP-74).
void custom_settings_values_and_limits() {
    Local local;
    auto& campaign = local.data.campaigns.front();
    campaign.supports_custom_settings.reset(); campaign.minimum_custom_tech.reset(); campaign.maximum_custom_tech.reset();
    campaign.starting_credits = {{"rebel", 12000}, {"REBEL", 1}, {"EMPIRE", 7000}};
    campaign.starting_tech_levels = {{"REBEL", 0}, {"EMPIRE", 1}};
    campaign.max_tech_levels = {{"REBEL", 3}};
    local.data.factions[0].displayed_tech_level_adjustment = 1;
    auto catalog = local.catalog();
    const auto& row = catalog.front();
    const auto limits = gc::lobby_custom_limits(row);
    expect(row.supports_custom_settings, "a campaign without the Supports_Custom_Settings tag supports them");
    expect(limits.minimum_credits == 0 && limits.maximum_credits == 10000 && limits.minimum_tech == 1 && limits.maximum_tech == 5,
        "the limits a campaign leaves out");
    auto options = require(net::default_galactic_lobby_options(row, difficulty, match_seed, 3, 2));
    using Values = gc::MpLobbyCustomValues;
    expect(net::galactic_lobby_custom_values(row, options, 1) == Values{12000, 1, 4},
        "off: the host faction's first authored record, the tech levels as players see them");
    expect(net::galactic_lobby_custom_values(row, options, 2) == Values{7000, 1, 5}, "off: another faction's own values, maximum tech 5 when it has none");
    options.custom = true; options.credits = 12000; options.starting_tech = 0; options.maximum_tech = 9;
    expect(net::galactic_lobby_custom_values(row, options, 1) == Values{10000, 1, 5}, "on: the values are held to the limits");
    const auto room = [&](const net::GalacticLobbyOptions& value) {
        return snapshot_of(value, {seat_of(0, 1, value, 1, "host"), seat_of(1, 2, value, 2, "guest")});
    };
    // The start the old dialog made from an untouched page.
    options.credits = 0; options.starting_tech = 0; options.maximum_tech = 0;
    expect(refused(room(options), true, catalog, "credits 0 to 10000, tech levels 1 to 5"), "a start at tech 0 is refused with the limits named");
    expect(net::validate_galactic_lobby(room(options), false, catalog).has_value(),
        "staging still takes the settings of a saved game that was made that way");
    options.starting_tech = 1; options.maximum_tech = 5; options.credits = 10000;
    expect(net::validate_galactic_lobby(room(options), true, catalog).has_value(), "the limits themselves are allowed");
    options.credits = 10001;
    expect(refused(room(options), true, catalog, "out of range"), "credits above the limit are refused at Start");
    options.credits = 10000; options.maximum_tech = 6;
    expect(refused(room(options), true, catalog, "out of range"), "tech above the limit is refused at Start");
    // Authored limits replace the defaults.
    campaign.minimum_custom_credits = 500; campaign.maximum_custom_credits = 20000; campaign.minimum_custom_tech = 0; campaign.maximum_custom_tech = 6;
    catalog = local.catalog();
    options.credits = 20000; options.starting_tech = 0;
    expect(net::validate_galactic_lobby(room(options), true, catalog).has_value(), "a campaign's own limits apply");
    options.credits = 499;
    expect(refused(room(options), true, catalog, "credits 500 to 20000, tech levels 0 to 6"), "a campaign's own lower limit applies");
    campaign.minimum_custom_credits = 30000;
    expect(!local.catalog().front().supports_custom_settings, "limits no value fits in offer no custom settings");
}

// ---- the roster the agreed choices describe ----

void roster_draft() {
    Local local;
    const auto catalog = local.catalog();
    const auto two = two_side_options(local);
    const auto draft = require(net::galactic_roster_draft(snapshot_of(two, {seat_of(0, 1, two, 1, "host"), seat_of(1, 2, two, 2, "guest")}), catalog));
    expect(draft.campaign == "Multiplayer" && draft.difficulty == difficulty && !draft.custom && draft.allow_heroes, "campaign and difficulty carried");
    expect(draft.players[0].display_name == "host" && draft.players[1].display_name == "guest",
        "human lobby names reach their agreed faction players");
    {   // AB-45: each player's autofire preference reaches its own agreed faction.
        auto manual_guest = seat_of(1, 2, two, 2, "guest"); manual_guest.selection.autofire = false;
        const auto mixed = require(net::galactic_roster_draft(snapshot_of(two, {seat_of(0, 1, two, 1, "host"), manual_guest}), catalog));
        expect(!draft.players[0].manual_abilities && !draft.players[1].manual_abilities
            && !mixed.players[0].manual_abilities && mixed.players[1].manual_abilities,
            "only the player who turned autofire off is marked manual");
    }
    expect(draft.vote_timeout_seconds == 15, "the room's vote timeout is the roster's (#6156), the data's stock 15");
    {
        auto edited = two; edited.vote_timeout = 90;
        const auto timed = require(net::galactic_roster_draft(snapshot_of(edited, {seat_of(0, 1, edited, 1, "host"), seat_of(1, 2, edited, 2, "guest")}), catalog));
        expect(timed.vote_timeout_seconds == 90, "a host's edited timeout reaches the agreed roster");
    }
    expect(draft.players.size() == 4 && draft.players[0].faction == "REBEL" && draft.players[3].faction == "NEUTRAL"
        && draft.players[1].dropout == net::galactic_lobby_default_dropout && draft.players[0].ai_configuration.empty(),
        "every campaign faction is a player; claims are filled in at sealing");
    expect(draft.seats.size() == 3 && draft.seats[0].kind == sim::SeatKind::human && draft.seats[0].seat_id.value == 1 && draft.seats[0].human_side_id == 1
        && draft.seats[1].human_side_id == 2 && draft.seats[1].player == 2
        && draft.seats[2].kind == sim::SeatKind::ai && draft.seats[2].player == 3 && draft.seats[2].seat_id.value == 3 && draft.seats[2].human_side_id == 0,
        "humans on their rows and sides, one AI seat for the unheld faction, none for the neutral one");
    expect(draft.teams.size() == 2 && draft.teams[0].lead.value == 1 && draft.teams[1].lead.value == 2, "each side's first seat leads it");
    expect(gc::validate_mp_roster(draft, false).has_value(), "the draft is a roster the offer accepts");

    const auto coop = coop_options(local);
    std::vector<net::LobbySeat> seats;
    for (std::uint32_t peer = 0; peer < 8; ++peer) seats.push_back(seat_of(peer, peer + 1, coop, 1, "p" + std::to_string(peer)));
    std::reverse(seats.begin(), seats.end());
    const auto eight = require(net::galactic_roster_draft(snapshot_of(coop, seats), catalog));
    expect(eight.seats.size() == 10 && eight.teams.size() == 1 && eight.teams[0].lead.value == 1
        && eight.seats[0].seat_id.value == 1 && eight.seats[7].seat_id.value == 8 && eight.seats[8].kind == sim::SeatKind::ai
        && eight.seats[8].seat_id.value == 9 && eight.seats[9].seat_id.value == 10,
        "eight humans on one side, lowest seat leads, AI seats follow in ascending order");
    expect(gc::validate_mp_roster(eight, false).has_value(), "the co-op draft is a roster the offer accepts");
    // Sparse seat IDs (a departed guest): AI seats still follow the highest human seat.
    const auto sparse = require(net::galactic_roster_draft(snapshot_of(two, {seat_of(0, 1, two, 1, "host"), seat_of(1, 30, two, 2, "guest")}), catalog));
    expect(sparse.seats[1].seat_id.value == 30 && sparse.seats[2].seat_id.value == 31 && gc::validate_mp_roster(sparse, false).has_value(),
        "seat IDs stay strictly ascending when guests came and went");
}

// ---- a real room, a real offer, the tick-zero barrier ----

class TickZeroAdapter final : public net::SessionAdapter {
public:
    explicit TickZeroAdapter(std::shared_ptr<cp::GameSession> session) : session_(std::move(session)) {}
    std::uint64_t tick_limit() const override { return sim::galactic::galactic_max_ticks; }
    std::uint64_t completed_tick() const override { return 0; }
    std::string state_hash() const override { return session_->state_sha256(); }
    Bytes canonical_state() const override { const auto hash = state_hash(); return Bytes(hash.begin(), hash.end()); }
    eawr::core::Result<void> validate(const net::SeatInput&) const override { return unavailable<void>(); }
    eawr::core::Result<void> install(std::span<const net::SeatInput>) override { return unavailable<void>(); }
    eawr::core::Result<Bytes> canonical_input() const override { return eawr::core::Result<Bytes>::success(Bytes{}); }
    eawr::core::Result<net::CompletedTick> step() override { return unavailable<net::CompletedTick>(); }
    bool is_departure(const net::SeatInput&) const override { return false; }
private:
    template<class T> static eawr::core::Result<T> unavailable() {
        eawr::core::Diagnostic diagnostic; diagnostic.code = "EAWR-TEST-0001";
        diagnostic.message = "the galactic lockstep adapter is GCMP #3769";
        return eawr::core::Result<T>::failure(std::move(diagnostic));
    }
    std::shared_ptr<cp::GameSession> session_;
};

struct PeerState {
    std::shared_ptr<Local> local;
    std::unique_ptr<viewer::GalacticLobbyBackend> backend; // the code the viewer's lobby calls, on this peer's content
    int builds{};
    int contexts{};
    std::shared_ptr<const cp::MpAgreement> agreement() const { return backend->agreement(); }
};
struct MonitorOwner {
    net::DesyncMonitor monitor;
    struct Gate final : net::SessionMonitor {
        net::DesyncMonitor& monitor;
        bool advance{true};
        explicit Gate(net::DesyncMonitor& value) : monitor(value) {}
        bool needs_encoding(std::uint64_t tick, bool end) const override { return monitor.needs_encoding(tick, end); }
        eawr::core::Result<void> record(std::uint64_t tick, std::string_view hash, std::span<const std::uint8_t> state,
            std::span<const std::uint8_t> input, bool end) override { return monitor.record(tick, hash, state, input, end); }
        eawr::core::Result<void> receive(const net::Received& frame) override { return monitor.receive(frame); }
        eawr::core::Result<void> on_input_delay(std::uint64_t delay, std::uint64_t retained) override {
            return monitor.on_input_delay(delay, retained);
        }
        eawr::core::Result<void> on_departure(net::PeerIndex peer, std::uint64_t tick) override { return monitor.on_departure(peer, tick); }
        std::vector<net::PeerIndex> waiting_for_peers() const override { return monitor.waiting_for_peers(); }
        bool frozen() const override { return monitor.frozen(); }
        bool ready_for_resync() const override { return monitor.ready_for_resync(); }
        eawr::core::Result<void> on_resync(std::uint64_t tick, std::string_view hash) override { return monitor.on_resync(tick, hash); }
        eawr::core::Result<void> on_link_repair(net::PeerIndex peer, std::function<bool(net::PeerIndex)> ownership = {}) override {
            return monitor.on_link_repair(peer, std::move(ownership));
        }
        bool may_step() const override { return advance && monitor.may_step(); }
        eawr::core::Result<void> on_reconnect(std::uint64_t tick, std::string_view hash,
            std::span<const net::PeerIndex> inactive) override { return monitor.on_reconnect(tick, hash, inactive); }
    } gate;
    MonitorOwner(net::MessageTransport& transport, net::DesyncOptions options) : monitor(transport, options), gate(monitor) {}
};

class GcRoom {
public:
    // #9795: `room` names the room (a different room is a different identifier); `carried` holds the backends of peers that stay in the
    // game from an earlier room (an empty entry is a peer whose game started fresh).
    GcRoom(std::vector<std::shared_ptr<Local>> locals, const net::GalacticLobbyOptions& options, std::uint32_t host_row, std::uint32_t capacity = 0, bool concurrent = false,
           const std::string& room = "gc-room", std::vector<std::unique_ptr<viewer::GalacticLobbyBackend>> carried = {})
        : concurrent_prepare(concurrent), network(static_cast<std::uint32_t>(locals.size())) {
        const auto count = static_cast<unsigned>(locals.size());
        monitors.resize(count);
        for (unsigned peer = 0; peer < count; ++peer) {
            std::unique_ptr<viewer::GalacticLobbyBackend> backend;
            if (peer < carried.size() && carried[peer]) backend = std::move(carried[peer]);
            else backend = std::make_unique<viewer::GalacticLobbyBackend>(locals[peer]->content);
            peers.push_back({locals[peer], std::move(backend), 0, 0});
            peers[peer].backend->set_adapter_factory([this, peer](const net::SetupOffer&, const cp::MpAgreement& agreement)
                -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
                ++peers[peer].builds;
                if (agreement.resume) {
                    const sim::PartitionExecutor& workers = resumed_workers ? static_cast<const sim::PartitionExecutor&>(*resumed_workers) : executor;
                    net::GalacticAdapterOptions options; options.clock_policy = resumed_clock_policy;
                    auto adapter = std::make_unique<net::GalacticSessionAdapter>(*agreement.session, workers, options);
                    if (!agreement.session->network_resume_state().empty()) {
                        auto restored = adapter->restore_network_state(agreement.session->network_resume_state());
                        if (!restored) return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::failure(restored.error());
                    }
                    return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(adapter));
                }
                return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::make_unique<TickZeroAdapter>(agreement.session));
            });
            transports.push_back(std::make_unique<eawr::testing::FakeTransport>(network, peer));
        }
        const auto game = require(net::encode_galactic_lobby_game(options));
        net::LobbySelection host_choice;
        const auto row = std::find_if(options.rows.begin(), options.rows.end(), [&](const auto& value) { return value.player == host_row; });
        std::uint32_t side{};
        for (const auto& value : options.rows) if (value.human) { ++side; if (value.player == host_row) break; }
        host_choice = {"host", row->faction, 0, side, host_row};
        sessions.push_back(require(net::LobbySession::host(*transports[0], room, capacity ? capacity : std::min(count, net::max_lobby_seats),
            host_choice, host_row, game, hooks(0))));
        for (unsigned peer = 1; peer < count; ++peer) sessions.push_back(require(net::LobbySession::join(*transports[peer], room, 0, hooks(peer))));
        rounds(3);
    }
    net::LobbySession& host() { return sessions[0]; }
    // A kicked seat is out of the room: it takes no further part in readiness or the barrier.
    void drop_last() { sessions.pop_back(); }
    std::uint64_t revision() { return host().snapshot().revision; }
    void admit(unsigned peer, gc::PlayerId row, const std::string& name) {
        const auto options = require(net::decode_galactic_lobby_game(host().snapshot().game));
        const auto seat = seat_of(peer, 0, options, row, name);
        require(host().admit(peer, "identity-" + std::to_string(peer), seat.selection, row, revision()));
        rounds(3);
    }
    // D8: the seat the lobby's pump gives a newcomer: a planned row nobody holds, else it claims the first AI playable faction
    // (the admission hook plans the row), else it shares the emptiest planned row. Returns the faction row (player ID) it sits on.
    gc::PlayerId admit_newcomer(unsigned peer, const std::string& name) {
        const auto options = require(net::decode_galactic_lobby_game(host().snapshot().game));
        const gc::MpLobbyCampaign* campaign = nullptr;
        for (const auto& candidate : peers[0].backend->campaigns()) if (candidate.name == options.campaign) campaign = &candidate;
        expect(campaign != nullptr, "the room's campaign is in the host's catalog");
        const auto row = net::galactic_lobby_newcomer_row(options, *campaign, host().snapshot());
        expect(row.has_value(), "the room has a row for the newcomer");
        const auto found = std::find_if(options.rows.begin(), options.rows.end(), [&](const auto& value) { return value.player == *row; });
        const auto side = net::galactic_lobby_side(options, *row);
        net::LobbySelection selection{name, found->faction, 0, side.value_or(0U), *row};
        require(host().admit(peer, "identity-" + std::to_string(peer), selection, *row, revision()));
        rounds(3);
        return *row;
    }
    void round(std::uint64_t delta = 1) {
        network.round += delta;
        for (auto& session : sessions) require(session.pump(network.round));
    }
    void rounds(unsigned count) { for (unsigned i = 0; i < count; ++i) round(); }
    void all_ready() {
        round(2000);
        // #8887: only the guests ready up; the host's seat is ready without a request.
        for (unsigned peer = 1; peer < sessions.size(); ++peer) require(sessions[peer].request(net::LobbyAction::ready, revision()));
        rounds(3);
        for (const auto& seat : host().snapshot().seats) expect(seat.ready, "every seat readies the same revision");
    }
    void propose() { all_ready(); require(host().start(revision())); rounds(3); }
    void commit() {
        propose();
        for (unsigned peer = 1; peer < sessions.size(); ++peer) require(sessions[peer].accept_setup());
        for (unsigned i = 0; i < 400 && !std::all_of(sessions.begin(), sessions.end(), [](const auto& s) { return s.snapshot().phase == net::LobbyPhase::committed; }); ++i) round();
        expect(std::all_of(sessions.begin(), sessions.end(), [](const auto& s) { return s.snapshot().phase == net::LobbyPhase::committed; }),
            "every peer reaches the committed room");
        for (unsigned i = 0; i < 200 && !std::all_of(sessions.begin(), sessions.end(), [](const auto& s) { return s.result_ready(); }); ++i) round();
    }
    net::LobbyHooks hooks(unsigned peer) {
        net::LobbyHooks value;
        if (concurrent_prepare) {
            value.preparation_inputs = [this, peer](const auto& snapshot, const auto& seats) {
                return peers[peer].backend->preparation_inputs(snapshot, seats);
            };
            value.preparation_names = [this, peer](const auto& snapshot, const auto& seats) {
                return peers[peer].backend->preparation_names(snapshot, seats);
            };
            value.accept_preparation_names = [this, peer](const auto& snapshot, const auto& names) {
                return peers[peer].backend->accept_preparation_names(snapshot, names);
            };
            value.preparation_domains = [this, peer](const auto& offer) {
                return peers[peer].backend->preparation_domains(offer);
            };
            value.preparation_mounts = [this, peer](const auto& snapshot, const auto* offer) {
                return peers[peer].backend->preparation_mounts(snapshot, offer);
            };
            value.discard_preparation = [this, peer] { peers[peer].backend->abandon_prepare(); };
        }
        value.bind_setup_seats = [this, peer](const auto& snapshot, const auto& seats) {
            return peers[peer].backend->bind_setup_seats(snapshot, seats);
        };
        value.application_frame = [this, peer](auto& transport, const auto& snapshot, const auto& frame, auto now) {
            if (!net::GalacticCheckpointTransfer::handles(frame.frame)) return false;
            peers[peer].backend->receive_transfer(transport, snapshot, frame, now); return true;
        };
        value.application_pump = [this, peer](auto& transport, const auto& snapshot, auto now) {
            peers[peer].backend->pump_transfer(transport, snapshot, now);
            const auto epoch = peers[peer].backend->selection_epoch();
            const bool changed = epoch != observed_epochs[peer]; observed_epochs[peer] = epoch; return changed;
        };
        value.acceptance_settled = [this, peer](const net::LobbySnapshot&) { return peers[peer].backend->checkpoint_settled(); };
        value.validate = [this, peer](const net::LobbySnapshot& snapshot, bool starting) { return peers[peer].backend->validate(snapshot, starting); };
        value.follow_choice = [this, peer](const net::LobbySnapshot& before, net::LobbySnapshot& candidate, net::PeerIndex who) {
            if (peers[peer].backend->checkpoint_view()) return eawr::core::Result<void>::success();
            return net::follow_galactic_choice(before, candidate, who, peers[peer].backend->campaigns());
        };
        value.follow_departure = [this, peer](const net::LobbySnapshot& before, net::LobbySnapshot& after, net::PeerIndex who) {
            if (peers[peer].backend->checkpoint_view()) return;
            net::follow_galactic_departure(before, after, who, peers[peer].backend->campaigns());
        };
        value.offer = [this, peer](const net::LobbySnapshot& snapshot, const std::vector<net::SetupSeat>& seats) {
            auto result = peers[peer].backend->offer(snapshot, seats);
            if (result && amend_offer) amend_offer(peer, result.value());
            return result;
        };
        value.setup = [this, peer](net::MessageTransport& transport, const net::LobbySnapshot&) -> eawr::core::Result<net::LobbySetupContext> {
            ++peers[peer].contexts;
            net::DesyncOptions monitor_options; monitor_options.exchange_every = 1000;
            monitor_options.initial_tick = peers[peer].backend->initial_tick();
            auto owner = std::make_shared<MonitorOwner>(transport, monitor_options);
            monitors[peer] = owner;
            auto supplied = providers(owner->monitor, executor);
            supplied.monitor = &owner->gate;
            supplied.identify = [this, peer](const net::SetupOffer& selected) { return peers[peer].backend->identify(selected); };
            supplied.build = [this, peer](const net::SetupOffer& selected) { return peers[peer].backend->build(selected); };
            net::LobbySetupContext context; context.providers = std::move(supplied); context.lifetime = std::move(owner);
            context.options.session.initial_tick = peers[peer].backend->initial_tick();
            context.options.session.producer_sequences = peers[peer].backend->producer_sequences();
            context.options.session.final_tick_count = peers[peer].backend->final_tick_count();
            if (online_mesh) context.options.session.mesh.emplace(); // the online room mesh (3+ seats): lan_match_lobby.cpp
            if (online_timing) {
                viewer::lan_detail::configure_input_timing(context.options.session, true, net::LobbyGameMode::galactic);
                context.options.session.adaptive_timing->rtt_ms = [this, peer](net::PeerIndex) {
                    return std::optional<std::uint64_t>{measured_rtt[peer]};
                };
                // An endpoint may have a different local estimate. SetupSession
                // must replace it with the single delay in the accepted offer.
                context.options.session.input_delay = net::adaptive_input_delay(measured_rtt[peer]);
            }
            return eawr::core::Result<net::LobbySetupContext>::success(std::move(context));
        };
        value.remove_peer = [](auto, auto) {};
        return value;
    }
    bool concurrent_prepare;
    bool online_timing{};
    bool online_mesh{}; // #8892: the room mesh policy is configured during setup, departures only after it (as the viewer does)
    std::array<std::uint64_t, net::max_match_seats> measured_rtt{};
    std::function<void(unsigned, net::SetupOffer&)> amend_offer;
    eawr::testing::FakeNetwork network;
    sim::InlineExecutor executor;
    std::shared_ptr<eawr::platform::ThreadWorkerAdapter> resumed_workers;
    net::GalacticClockPolicy resumed_clock_policy{net::GalacticClockPolicy::unrestricted};
    std::array<std::uint64_t, net::max_match_seats> observed_epochs{};
    std::vector<std::shared_ptr<MonitorOwner>> monitors;
    std::vector<PeerState> peers;
    std::vector<std::unique_ptr<eawr::testing::FakeTransport>> transports;
    std::vector<net::LobbySession> sessions;
};

std::vector<std::shared_ptr<Local>> locals_of(std::size_t count) {
    std::vector<std::shared_ptr<Local>> out;
    for (std::size_t i = 0; i < count; ++i) out.push_back(std::make_shared<Local>());
    return out;
}
std::string hex(const Digest& digest) {
    std::string out;
    for (const auto byte : digest) { out.push_back("0123456789abcdef"[byte >> 4U]); out.push_back("0123456789abcdef"[byte & 15U]); }
    return out;
}

// The live drivers poll concurrently, so their in-memory transport owns a lock.
struct LivePipes {
    std::mutex mutex;
    explicit LivePipes(std::size_t count) : inbox(count) {}
    std::vector<std::deque<net::Received>> inbox;
};

eawr::core::Result<eawr::sim::tactical::TacticalContent> pending_fixture_content(const cp::ConflictRecord& entry) {
    eawr::sim::tactical::TacticalContent content;
    if (entry.tactical.campaign) {
        content.economy.campaign = true;
        content.economy.players = entry.tactical.campaign->players;
    }
    return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success(std::move(content));
}
class LivePipe final : public net::MessageTransport {
public:
    LivePipe(LivePipes& pipes, net::PeerIndex peer) : pipes_(pipes), peer_(peer) {}
    eawr::core::Result<void> send(net::PeerIndex to, std::span<const std::uint8_t> frame) override {
        const std::lock_guard lock(pipes_.mutex);
        pipes_.inbox.at(to).push_back({peer_, {frame.begin(), frame.end()}});
        return eawr::core::Result<void>::success();
    }
    std::optional<net::Received> poll() override {
        const std::lock_guard lock(pipes_.mutex);
        auto& queue = pipes_.inbox.at(peer_);
        if (queue.empty()) return {};
        auto value = std::move(queue.front()); queue.pop_front(); return value;
    }
    net::LinkState link(net::PeerIndex) const override { return net::LinkState::open; }
    net::PeerIndex self() const override { return peer_; }
    std::uint32_t peer_count() const override { return static_cast<std::uint32_t>(pipes_.inbox.size()); }
private:
    LivePipes& pipes_;
    net::PeerIndex peer_;
};

// Use the committed lobby core, the same retained file and the backend's
// private restore factory used by the live launch handover.
// #10670: a save made in a running battle, loaded with a saved seat taken back (`leaves` false: it was left to the AI or its
// co-op mate) or left without a player (`leaves` true: it held its side when saved). The battle hears of it on every worker
// count at the same tick, also under a pause, through a save made at the load barrier itself, and across a later drop.
void load_reseats_battle_seat(const Bytes& saved, const eawr::checkpoint::Identities& identities,
    const eawr::checkpoint::GameLoadOptions& load, const sim::SeatId mate, const sim::SeatId seat, const bool leaves) {
    namespace checkpoint = eawr::checkpoint;
    namespace tactical = eawr::sim::tactical;
    const std::string label = leaves ? "#10670 a load without a held seat: " : "#10670 a load with a departed seat back: ";
    std::optional<std::string> expected;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto restored = require(checkpoint::load_game_checkpoint(saved, identities, load, executor));
        const std::array extra{cp::MpExtraSeat{1, seat, !leaves, leaves}};
        require(cp::admit_mp_extra_seats(restored.session, extra));
        std::uint64_t sequence = 1000;
        const auto order = [&](cp::GameSession& game, const sim::SeatId from, const gc::CommandPayload& payload) {
            require(game.submit({{game.completed_tick(), from, ++sequence}, payload}));
        };
        const auto reload = [&](const cp::GameSession& game, const std::string& when) {
            const auto bytes = require(checkpoint::write_checkpoint(require(checkpoint::parse_checkpoint(
                require(checkpoint::save_game_checkpoint(game, identities))))));
            auto again = require(checkpoint::load_game_checkpoint(bytes, identities, load, executor));
            expect(again.session.state_sha256() == game.state_sha256(), label + "a save " + when + " reloads equal");
            return std::move(again.session);
        };
        const auto step = [&](cp::GameSession& game, const unsigned ticks) {
            for (unsigned tick = 0; tick < ticks; ++tick) require(game.step(executor));
        };
        const auto row_active = [&](const cp::GameSession& game) {
            const auto policy = game.battle()->controller_policy();
            return policy && std::any_of(policy->seats.begin(), policy->seats.end(), [&](const auto& row) {
                return row.seat == seat && row.active;
            });
        };
        const auto roots = [&](const cp::GameSession& game, const sim::SeatId holder) {
            std::size_t count{};
            for (const auto& unit : game.battle()->units())
                if (unit.owner == 1 && unit.control == tactical::UnitControl::mobile && unit.controller_seat == holder) ++count;
            return count;
        };
        static_cast<void>(reload(restored.session, "at the load barrier"));
        order(restored.session, mate, gc::PauseGalaxy{});
        step(restored.session, 3);
        expect(row_active(restored.session) == leaves, label + "a paused battle keeps its controllers");
        auto game = reload(restored.session, "paused after the load");
        order(game, mate, gc::ResumeGalaxy{});
        step(game, 3);
        expect(row_active(game) == !leaves, label + "the battle's controllers follow the seating");
        expect(leaves ? roots(game, seat) == 0 : roots(game, seat) > 0 && roots(game, seat) + 1 >= roots(game, mate),
            label + "units follow, " + std::to_string(roots(game, seat)) + " against " + std::to_string(roots(game, mate)));
        static_cast<void>(reload(game, "after the change"));
        if (!leaves) {
            order(game, seat, gc::SeatLeave{});
            step(game, 3);
            expect(!row_active(game) && roots(game, seat) == 0, label + "a second drop hands the units over again");
            static_cast<void>(reload(game, "after the second drop"));
        }
        if (!expected) expected = game.state_sha256();
        expect(game.state_sha256() == *expected, label + "1, 2, 4 and 8 workers agree");
    }
}

void recover_resumed_child(GcRoom& room, std::vector<net::LobbyResult> results,
    std::shared_ptr<const Bytes> bytes, unsigned workers) {
    namespace tactical = eawr::sim::tactical;
    using Refusal = net::GalacticRecoveryRefusal;
    std::array<std::shared_ptr<cp::GameSession>, 3> games;
    std::array<std::shared_ptr<net::LobbyResult>, 3> admissions;
    std::array<std::unique_ptr<viewer::GalacticLanMatch>, 3> matches;
    std::array<std::shared_ptr<eawr::platform::LiveGameStepDriver>, 3> drivers;
    std::array<unsigned, 3> publications{};
    std::vector<eawr::core::Diagnostic> rejected;
    auto refuse_restore = std::make_shared<std::atomic_bool>(false);
    for (unsigned peer = 0; peer < 3; ++peer) {
        games[peer] = room.peers[peer].agreement()->session;
        admissions[peer] = std::make_shared<net::LobbyResult>(std::move(results[peer]));
        const auto offer = admissions[peer]->setup().offer();
        viewer::GalacticLanOptions options;
        options.input_delay = offer.input_delay; options.final_tick_count = offer.final_tick_count;
        options.recovery_offer = offer; options.initial_checkpoint = bytes;
        options.recovery_restore = room.peers[peer].backend->recovery_factory(offer, workers, net::GalacticClockPolicy::limited);
        if (peer == 2) {
            auto restore = std::move(options.recovery_restore);
            options.recovery_restore = [restore = std::move(restore), refuse_restore](const auto& package)
                -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
                if (!refuse_restore->load()) return restore(package);
                eawr::core::Diagnostic error; error.code = "EAWR-TEST-RECOVERY"; error.message = "injected private restore failure";
                return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::failure(std::move(error));
            };
        }
        for (const auto& seat : offer.seats) options.seats.push_back({seat.seat, true});
        auto monitor = room.monitors[peer];
        matches[peer] = std::make_unique<viewer::GalacticLanMatch>(*room.transports[peer], std::move(options),
            admissions[peer], monitor->monitor, [monitor](bool advance) { monitor->gate.advance = advance; }, monitor);
        drivers[peer] = matches[peer]->driver();
    }
    {   // AB-45: the save does not hold the autofire preferences, so a returning peer's session takes them from the agreed offer.
        auto offer = admissions[0]->setup().offer();
        auto payload = require(net::decode_galactic_setup(offer.setup));
        for (auto& player : payload.roster.players) player.manual_abilities = player.player == 1;
        offer.setup = require(net::encode_galactic_setup(payload));
        const auto restore = room.peers[0].backend->recovery_factory(offer, workers, net::GalacticClockPolicy::limited);
        net::GalacticRecoveryPackage package; package.bytes = bytes;
        const auto returned = require(restore(package));
        const auto* adapter = dynamic_cast<const net::GalacticSessionAdapter*>(returned.get());
        expect(adapter && adapter->game().manual_ability_players() == std::vector<gc::PlayerId>{1},
            "a returning peer's session holds the agreed autofire preferences");
    }
    const auto clock_start = std::chrono::steady_clock::now();
    const auto clock_base = room.network.round;
    const auto step = [&](unsigned peer, bool advance, std::span<const eawr::platform::LiveGameOrder> orders = {}) {
        eawr::platform::LiveGameStepContext context{*games[peer], *room.resumed_workers, advance, {},
            [&](auto error) { rejected.push_back(std::move(error)); }};
        context.adopt_recovered_owner = [&](eawr::platform::RecoveredGameOwner owner) {
            games[peer] = std::move(owner.session); ++publications[peer];
            return eawr::core::Result<void>::success();
        };
        ++room.network.round;
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - clock_start).count();
        require(drivers[peer]->step(context, orders, clock_base + static_cast<std::uint64_t>(now)));
    };
    const auto run = [&](std::uint64_t target, bool include_returning = true) {
        const unsigned count = include_returning ? 3U : 2U;
        for (unsigned round = 0; round < 10000; ++round) {
            for (unsigned peer = 0; peer < count; ++peer) step(peer, games[peer]->completed_tick() < target);
            if (std::all_of(games.begin(), games.begin() + count,
                [&](const auto& game) { return game->completed_tick() == target; })) return;
        }
        std::string where;
        for (unsigned peer = 0; peer < count; ++peer) {
            const auto view = matches[peer]->view();
            where += " [" + std::to_string(games[peer]->completed_tick()) + " phase " + std::to_string(static_cast<int>(view.phase))
                + " reason " + std::to_string(static_cast<int>(view.reason)) + " '" + view.message + "' refusal '" + view.recovery_refusal
                + "' publications " + std::to_string(publications[peer]) + " child " + std::to_string(games[peer]->battle() != nullptr) + "]";
        }
        throw std::runtime_error("resumed child fixture did not reach its target " + std::to_string(target) + "; ticks" + where);
    };
    const auto initial = games[0]->completed_tick();
    const auto conflict = games[0]->pending_conflict()->id;
    const auto first = admissions[0]->setup().offer().seats[0].seat;
    const auto second = admissions[0]->setup().offer().seats[2].seat;
    const std::array<eawr::platform::LiveGameOrder, 1> choice{{{first, gc::BattleChoice{conflict, true}, {}}}};
    step(0, true, choice); run(initial + 12);
    expect(games[0]->battle() && games[1]->battle(), "saved pending conflict enters a child through the recorded choice");
    if (!games[0]->battle() || !games[1]->battle()) throw std::runtime_error("missing resumed child");
    const auto units = games[0]->battle()->units();
    const auto root = std::find_if(units.begin(), units.end(), [&](const auto& unit) {
        return unit.owner == 1 && unit.controller_seat == first;
    });
    if (root == units.end()) {
        std::string seen = "missing first-seat child unit " + std::to_string(first.value) + "; child units:";
        for (const auto& unit : units) seen += " [" + std::to_string(unit.entity_id) + " owner " + std::to_string(unit.owner)
            + " seat " + std::to_string(unit.controller_seat.value) + "]";
        throw std::runtime_error(seen);
    }
    const auto id = root->entity_id;
    const auto gift = [&](sim::SeatId from, sim::SeatId to) {
        tactical::PlayerCommand command{{0, 1, 1}, {id}, tactical::GiftPayload{to}};
        command.origin = tactical::CommandOrigin::seat; command.issuing_seat = from;
        const auto body = require(tactical::encode_command_body(command, games[0]->conflict()->tactical));
        return eawr::platform::LiveGameOrder{from,
            gc::TacticalLayerCommand{conflict, tactical::command_body_opcode(command), body}, {}};
    };
    const std::array<eawr::platform::LiveGameOrder, 1> first_gift{{gift(first, second)}};
    step(0, true, first_gift); run(initial + 24);
    const auto transferred = games[0]->battle()->units();
    expect(std::any_of(transferred.begin(), transferred.end(), [&](const auto& unit) {
        return unit.entity_id == id && unit.controller_seat == second;
    }), "the applied gift changes controller before recovery");
    // Rehash the container after damaging the child section: rejection must be
    // due to reconstruction, and it must not publish into the live owners.
    namespace checkpoint = eawr::checkpoint;
    const auto parent_before = games[0]->state_sha256();
    const auto child_before = games[0]->battle()->state_sha256();
    const auto identities = checkpoint::game_identities(games[0]->galaxy().setup());
    auto damaged = require(checkpoint::parse_checkpoint(require(checkpoint::save_game_checkpoint(*games[0], identities))));
    checkpoint::GameLoadOptions load; load.script_requirement = cp::ScriptRequirement::none;
    load.content = pending_fixture_content;
    load.conflict_service = [](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({});
    };
    expect(static_cast<bool>(checkpoint::load_game_checkpoint(require(checkpoint::write_checkpoint(damaged)), identities,
        load, *room.resumed_workers)), "the undamaged active-child checkpoint restores privately");
    bool found_child = false;
    for (auto& section : damaged.sections) if (section.id == static_cast<std::uint16_t>(checkpoint::SectionId::child_state)) {
        section.bytes.push_back(0); found_child = true;
    }
    expect(found_child, "active child checkpoint has a child-state section");
    expect(!checkpoint::load_game_checkpoint(require(checkpoint::write_checkpoint(damaged)), identities, load, *room.resumed_workers),
        "a rehashed corrupt child is refused by the private restore");
    expect(games[0]->state_sha256() == parent_before && games[0]->battle()->state_sha256() == child_before
        && publications[0] == 0 && publications[1] == 0 && publications[2] == 0,
        "corrupt child refusal leaves both live layers and publications untouched");
    load_reseats_battle_seat(require(checkpoint::save_game_checkpoint(*games[0], identities)), identities, load, first, second, true);
    const std::array<eawr::platform::LiveGameOrder, 1> second_gift{{gift(second, first)}};
    step(2, true, second_gift);
    const auto before_disconnect = games[2]->battle_record();
    expect(before_disconnect && std::count_if(before_disconnect->commands.begin(), before_disconnect->commands.end(), [](const auto& command) {
        return std::holds_alternative<tactical::GiftPayload>(command.payload);
    }) == 1, "the second gift is still pending when the returning peer disconnects");
    room.network.open[2] = false;
    run(initial + 45, false);
    expect(std::none_of(games[0]->galaxy().seats().begin(), games[0]->galaxy().seats().end(), [&](const auto& seat) {
        return seat.seat_id == second && seat.active;
    }), "the interrupted saved seat departs before recovery");
    load_reseats_battle_seat(require(checkpoint::save_game_checkpoint(*games[0], identities)), identities, load, first, second, false);
    room.network.open[2] = true;
    const auto survivor0 = games[0];
    const auto survivor1 = games[1];
    std::array<std::array<unsigned, 256>, 3> recovery_frames{};
    std::optional<std::uint64_t> recovery_barrier;
    room.network.before_send = [&](auto from, auto, std::span<const std::uint8_t> frame) {
        if (frame.empty()) return;
        const auto outer = net::decode_lobby_frame(frame);
        const auto* wrapped = outer ? std::get_if<net::LobbySetupFrame>(&outer.value()) : nullptr;
        const auto payload = wrapped ? std::span<const std::uint8_t>(wrapped->frame) : frame;
        ++recovery_frames[from][payload.front()];
        if (from != 0 || payload.front() != net::gc_recovery_proof_kind) return;
        const auto control = net::decode_galactic_recovery_control(payload);
        if (control && control.value().stage == net::GalacticRecoveryStage::fence)
            recovery_barrier = control.value().barrier;
    };
    const auto frame_summary = [&] {
        std::string result;
        for (std::size_t peer = 0; peer < recovery_frames.size(); ++peer)
            for (std::size_t kind = 0; kind < recovery_frames[peer].size(); ++kind)
                if (recovery_frames[peer][kind]) result += " " + std::to_string(peer) + ":"
                    + std::to_string(kind) + "=" + std::to_string(recovery_frames[peer][kind]);
        return result;
    };
    refuse_restore->store(true);
    auto refused = matches[2]->request_recovery(0);
    bool refused_settled = false;
    for (unsigned round = 0; round < 20000; ++round) {
        for (unsigned peer = 0; peer < 3; ++peer) step(peer, peer < 2 && games[peer]->completed_tick() < initial + 200);
        if (refused.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            const auto reason = refused.get();
            if (reason != Refusal::restore) throw std::runtime_error("injected recovery returned "
                + std::string(net::galactic_recovery_reason(reason)) + "; frames:" + frame_summary());
            refused_settled = true; break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    expect(refused_settled && publications[0] == 0 && publications[1] == 0 && publications[2] == 0
        && games[0] == survivor0 && games[1] == survivor1,
        "failed recovery publishes no partial owner and preserves the survivors");
    if (!refused_settled) throw std::runtime_error("injected recovery refusal did not settle");
    for (unsigned drain = 0; drain < 4; ++drain) for (unsigned peer = 0; peer < 3; ++peer) step(peer, false);
    // The fresh base was taken ahead of the refused attempt's fence: the survivors are past the old target.
    run(std::max(games[0]->completed_tick(), games[1]->completed_tick()) + 10, false);
    expect(games[0]->state_sha256() == games[1]->state_sha256() && games[0]->battle() && games[1]->battle(),
        "survivors continue equally in the child after a refused recovery");
    refuse_restore->store(false);
    recovery_frames = {};
    recovery_barrier.reset();
    auto recovered = matches[2]->request_recovery(0);
    bool settled = false;
    for (unsigned round = 0; round < 20000; ++round) {
        for (unsigned peer = 0; peer < 3; ++peer)
            step(peer, peer < 2 && (!recovery_barrier || games[peer]->completed_tick() < *recovery_barrier)); // the fresh base is taken ahead of the fence
        if (recovered.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            const auto reason = recovered.get();
            if (reason != Refusal::none) throw std::runtime_error("resumed child recovery refused: "
                + std::string(net::galactic_recovery_reason(reason)) + "; fence="
                + (recovery_barrier ? std::to_string(*recovery_barrier) : "unannounced")
                + "; ticks=" + std::to_string(games[0]->completed_tick()) + ","
                + std::to_string(games[1]->completed_tick()) + "," + std::to_string(games[2]->completed_tick())
                + "; frames:" + frame_summary());
            settled = true; break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    room.network.before_send = {};
    expect(recovery_barrier.has_value(), "the source announces a recovery barrier");
    expect(settled && publications[2] == 1 && publications[0] == 0 && publications[1] == 0,
        "only the returning owner is published");
    if (!settled) throw std::runtime_error("resumed child recovery did not settle");
    for (unsigned drain = 0; drain < 4; ++drain) for (unsigned peer = 0; peer < 3; ++peer) step(peer, false);
    expect(games[0]->completed_tick() == games[1]->completed_tick()
        && games[0]->state_sha256() == games[1]->state_sha256()
        && games[0]->battle() && games[1]->battle()
        && games[0]->battle()->state_sha256() == games[1]->battle()->state_sha256(),
        "parent and child agree at the recovered frontier");
    expect(games[2]->completed_tick() == games[0]->completed_tick()
        && games[2]->state_sha256() == games[0]->state_sha256() && games[2]->battle()
        && games[2]->battle()->state_sha256() == games[0]->battle()->state_sha256(),
        "the returning saved seat agrees at the recovered frontier");
    run(games[0]->completed_tick() + 20);
    expect(games[0]->state_sha256() == games[1]->state_sha256()
        && games[0]->battle() && games[1]->battle()
        && games[0]->battle()->state_sha256() == games[1]->battle()->state_sha256(),
        "recovered parent and active child agree after further play");
    for (const auto& game : games) {
        expect(game->state_sha256() == games[0]->state_sha256() && game->battle()
            && game->battle()->state_sha256() == games[0]->battle()->state_sha256(),
            "every rejoined owner retains equal parent and child state");
        expect(game->galaxy().setup().seed == match_seed, "#10153 every rejoined owner keeps the campaign seed");
        expect(std::any_of(game->galaxy().seats().begin(), game->galaxy().seats().end(), [&](const auto& seat) {
            return seat.seat_id == second && seat.active;
        }), "the original saved human seat is active after rejoin");
        // #10602: and it commands in the running battle again, with a share of the units its mate kept meanwhile.
        const auto& policy = game->battle()->controller_policy();
        expect(policy && std::any_of(policy->seats.begin(), policy->seats.end(), [&](const auto& row) {
            return row.seat == second && row.active;
        }), "the rejoined seat has its battle row back");
        std::size_t kept{}, returned{};
        for (const auto& unit : game->battle()->units()) {
            if (unit.owner != 1 || unit.control != tactical::UnitControl::mobile) continue;
            kept += unit.controller_seat == first ? 1U : 0U;
            returned += unit.controller_seat == second ? 1U : 0U;
        }
        expect(returned > 0 && returned + 1 >= kept, "the rejoined seat has a fair share of its side's units again, "
            + std::to_string(returned) + " against " + std::to_string(kept));
        const auto replay = game->battle_record();
        expect(replay && std::count_if(replay->commands.begin(), replay->commands.end(), [](const auto& command) {
            return std::holds_alternative<tactical::GiftPayload>(command.payload);
        }) == 2, "both gifts execute exactly once across recovery");
        const auto recording = game->recording();
        expect(std::count_if(recording.commands.commands.begin(), recording.commands.commands.end(), [](const auto& command) {
            return std::holds_alternative<gc::BattleChoice>(command.payload);
        }) == 1, "the resumed battle choice executes exactly once across recovery");
        expect(game->history_base() == games[0]->history_base(), "every rejoined owner keeps the same history base");
        expect(require(checkpoint::save_game_checkpoint(*game, identities)) == require(checkpoint::save_game_checkpoint(*games[0], identities)),
            "every rejoined owner would write the same checkpoint during the battle");
    }
    expect(rejected.empty(), "valid resumed child commands are not rejected");
    for (auto& driver : drivers) driver->session_ended();
}

// The guest restores a received save on its own thread (#6130), so "agreed" arrives in real time, not in lobby frames:
// keep the frames going, a millisecond apart, until the condition holds or the deadline passes.
template <class Condition>
bool frames_until(GcRoom& room, Condition done, unsigned seconds = 120) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!done() && std::chrono::steady_clock::now() < deadline) {
        room.round();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}

// #8912: every peer restores at the same time. The host's restore is held back at the moment its offer goes out; the guests must
// restore the file from the early offer meanwhile, the room must not be agreed (nor the host restored) before the host has restored
// too, the host's finished restore reproduces the early offer exactly, and the room then agrees.
// #8912 (review of #8940): the failure paths of the early route. mode 2: the host's restore ends (cancelled) after the guests have the
// file and have restored: abandon_early_offer must take every guest back to no selection and the host must never agree. mode 3: the
// host cancels BETWEEN the plan and the sink call (the cancel clears the selection, then the offer is staged): the stale offer must
// not start a transfer. mode 5 (#8950): a guest refuses while the host still restores; the host stops its restore with that cause.
template<class Roster, class Bindings, class Bytes>
void early_route_failure(GcRoom& room, const Roster& roster, const Bindings& bindings, const Bytes& bytes, const unsigned total, const unsigned mode) {
    std::atomic<bool> release{false}, cancel{false}, staged{false};
    std::optional<eawr::core::Result<viewer::GalacticLobbyBackend::PreparedCheckpoint>> prepared;
    const auto snapshot = room.host().snapshot();
    std::thread host_restore([&] {
        prepared.emplace(room.peers[0].backend->prepare_checkpoint(snapshot, roster, bindings, bytes, 1, &cancel,
            [&](viewer::GalacticLobbyBackend::EarlyOffer offer) {
                for (unsigned wait = 0; mode == 3 && wait < 24000 && !release; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                room.peers[0].backend->stage_early_offer(std::move(offer));
                staged = true;
                for (unsigned wait = 0; mode != 3 && wait < 24000 && !release; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }));
    });
    const auto guests_have_nothing = [&] {
        for (unsigned peer = 1; peer < total; ++peer)
            if (room.peers[peer].backend->checkpoint_manifest() || room.peers[peer].backend->checkpoint_progress().restored) return false;
        return true;
    };
    if (mode == 5) {
        expect(frames_until(room, [&] { return room.peers[1].backend->checkpoint_progress().epoch == 1; }), "the early offer reaches the guest");
        const std::string reason = "EAWR-CKP-0109: reconstructed section differs";
        std::vector<std::uint8_t> refusal{net::save_cancel_kind, 1,0,0,0,0,0,0,0, static_cast<std::uint8_t>(reason.size()),0,0,0};
        refusal.insert(refusal.end(), reason.begin(), reason.end());
        require(room.transports[1]->send(0, refusal));
        expect(frames_until(room, [&] { return room.peers[0].backend->checkpoint_progress().refusal.has_value(); }), "the host sees the refusal while it restores");
        const auto progress = room.peers[0].backend->checkpoint_progress();
        expect(eawr::viewer::checkpoint_refusal_ends_host_restore(true, 1, progress), "the refusal of the running selection ends the host's restore");
        cancel = true; room.peers[0].backend->clear_checkpoint(progress.refusal->message); release = true;
        host_restore.join();
        expect(prepared && !*prepared, "the host's worker stops at its next phase boundary");
        room.rounds(50);
        for (unsigned peer = 1; peer < total; ++peer) {
            const auto held = room.peers[peer].backend->checkpoint_progress().refusal;
            expect(held && held->message.find(reason) != std::string::npos, "every guest keeps the cause, not selection_cleared");
        }
        expect(!room.peers[0].backend->checkpoint_progress().refusal && !room.peers[0].backend->checkpoint_view(), "the host holds no selection and no stale refusal");
        return;
    }
    if (mode == 2 || mode == 4) {
        const bool restored = frames_until(room, [&] {
            for (unsigned peer = 1; peer < total; ++peer) if (!room.peers[peer].backend->checkpoint_progress().restored) return false;
            return true;
        });
        expect(restored, "the guests restored from the early offer before the host's restore ended");
        cancel = true; release = true;           // the host's restore ends without a selection
        host_restore.join();
        expect(prepared && !*prepared, "a cancelled host restore returns no selection");
        if (mode == 4) {
            // #9659: the host's restore ended in a refusal (a bound seat that cannot open the scene). Every guest gets the cause whole
            // (seat, faction and every row), holds it as its own refusal and is not restored; the host never agrees.
            std::string cause = "EAWR-NET-RESUME: checkpoint: seat_view_unavailable: seat 4 (player 4, faction FACTION_FOUR): the seat is not active. Bindings checked:";
            for (unsigned row = 1; row <= 8; ++row) cause += " [player " + std::to_string(row) + " active=1 faction=LONG_FACTION_NAME_" + std::to_string(row) + "]";
            cause += ". Seats:";
            for (unsigned row = 1; row <= 6; ++row) cause += " [seat " + std::to_string(row) + " player " + std::to_string(row) + " human active=" + (row == 4 ? "0" : "1") + "]";
            cause += ". Human observers: 1 2 3 5 6";
            expect(cause.size() > 256, "the cause is longer than the old wire cap");
            room.peers[0].backend->abandon_early_offer(cause);
            const auto guests_refused = [&] {
                for (unsigned peer = 1; peer < total; ++peer) {
                    const auto progress = room.peers[peer].backend->checkpoint_progress();
                    if (!progress.refusal || progress.refusal->message != "checkpoint transfer: " + cause || progress.restored || progress.agreed) return false;
                }
                return true;
            };
            expect(frames_until(room, guests_refused), "the host's refusal reaches every guest with the whole cause, not selection_cleared");
            expect(!room.peers[0].backend->checkpoint_progress().agreed && !room.peers[0].backend->checkpoint_view(),
                "the host never agrees a selection whose restore was refused");
            return;
        }
        room.peers[0].backend->abandon_early_offer();
        expect(frames_until(room, guests_have_nothing), "a host restore that ended takes every guest back to no selection");
        expect(!room.peers[0].backend->checkpoint_progress().agreed && !room.peers[0].backend->checkpoint_view(),
            "the host never agrees a selection whose restore ended");
        return;
    }
    // mode 3: the cancel (selection epoch moves on) happens before the plan's offer is staged
    room.peers[0].backend->clear_checkpoint();
    release = true;
    for (unsigned wait = 0; wait < 24000 && !staged; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    for (unsigned round = 0; round < 400; ++round) { room.round(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    expect(staged && guests_have_nothing(), "an offer made for a selection that was cancelled meanwhile starts no transfer");
    cancel = true;
    host_restore.join();
    expect(!room.peers[0].backend->checkpoint_progress().agreed, "the cancelled selection is never agreed");
}

template<class Roster, class Bindings, class Bytes>
void restore_simultaneously(GcRoom& room, const Roster& roster, const Bindings& bindings, const Bytes& bytes, const unsigned total) {
    std::atomic<bool> guests_done{false};
    std::atomic<bool> offered{false};
    std::optional<eawr::core::Result<viewer::GalacticLobbyBackend::PreparedCheckpoint>> prepared;
    const auto snapshot = room.host().snapshot();
    const auto epoch = room.peers[0].backend->selection_epoch() + 1;
    std::thread host_restore([&] {
        prepared.emplace(room.peers[0].backend->prepare_checkpoint(snapshot, roster, bindings, bytes, epoch, nullptr,
            [&](viewer::GalacticLobbyBackend::EarlyOffer offer) {
                room.peers[0].backend->stage_early_offer(std::move(offer));
                offered = true;
                for (unsigned wait = 0; wait < 24000 && !guests_done; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }, viewer::GalacticLobbyBackend::DisplayText{"Fixture save", "2026-11-18"}));
    });
    const bool guests_restored = frames_until(room, [&] {
        for (unsigned peer = 1; peer < total; ++peer)
            if (!room.peers[peer].backend->checkpoint_progress().restored) return false;
        return true;
    });
    const bool host_restored_meanwhile = room.peers[0].backend->checkpoint_progress().restored;
    const bool agreed_meanwhile = room.peers[0].backend->checkpoint_progress().agreed;
    guests_done = true;
    host_restore.join();
    expect(offered && guests_restored, "the guests restored from the early offer while the host's own restore had not started");
    expect(!host_restored_meanwhile && !agreed_meanwhile, "the room is not agreed before the host has restored too");
    for (unsigned peer = 1; peer < total; ++peer) {   // #11140: the guest keeps the early offer's manifest
        const auto manifest = room.peers[peer].backend->checkpoint_manifest();
        expect(manifest && manifest->description == "Fixture save" && manifest->date == "2026-11-18",
            "a guest restored from the early offer shows the host's description and date");
    }
    expect(prepared && static_cast<bool>(*prepared), "the host's restore reproduces the early offer exactly");
    require(room.peers[0].backend->commit_checkpoint(std::move(*prepared).value(), room.host().snapshot()));
    frames_until(room, [&] { return room.peers[0].backend->checkpoint_progress().agreed; });
}

// `three_humans_online` (#8892): the same 3-human save and reload with the online room mesh policy configured during setup, and the
// three live peers on DIFFERENT worker counts inside this one run. Before the fix a loaded room's setup session (built at the
// checkpoint's tick, not 0) failed its first pump with EAWR-NET-1784 "room mesh pair-loss agreement requires enabled departures",
// which setup reports as EAWR-NET-1609. A new room's links do not close at the offer (owner log godot-mp-0042: the offer at line 2213,
// the first link-lost at line 39375); the closes in the #8892 log are this guest tearing the failed setup down.
void production_file_resume(unsigned workers, bool single_player_rules, bool pending_battle = false, bool three_humans_online = false,
    bool simultaneous = false) {
    using Live = eawr::platform::LiveGameSession;
    using namespace std::chrono_literals;
    namespace tactical = eawr::sim::tactical;
    const unsigned count = pending_battle || three_humans_online ? 3U : 2U;
    auto locals = locals_of(count);
    if (pending_battle) for (auto& local : locals) {
        local->content.restore_session = [](const cp::CampaignSetupPlan& plan, std::string_view,
            std::span<const std::uint8_t> saved) -> eawr::core::Result<cp::MpPreparedSession> {
            eawr::checkpoint::GameLoadOptions load;
            load.script_requirement = cp::ScriptRequirement::none;
            load.content = pending_fixture_content;
            load.conflict_service = [](const auto&, const auto&, auto) {
                return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({});
            };
            const sim::InlineExecutor executor;
            auto restored = eawr::checkpoint::load_game_checkpoint(saved,
                eawr::checkpoint::game_identities(plan.galaxy()), load, executor);
            if (!restored) return eawr::core::Result<cp::MpPreparedSession>::failure(restored.error());
            return eawr::core::Result<cp::MpPreparedSession>::success({
                std::make_shared<cp::GameSession>(std::move(restored).value().session), {}, {}});
        };
    }
    if (single_player_rules) for (auto& local : locals) {
        auto entry = local->data.campaigns.front();
        entry.name = "CoopSinglePlayer"; entry.is_multiplayer = false; entry.starting_active_player = "REBEL";
        local->data.campaigns.push_back(std::move(entry));
    }
    GcRoom room(locals, coop_options(*locals[0]), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    room.online_mesh = three_humans_online;
    room.admit(1, 1, "guest");
    if (count == 3) room.admit(2, 1, "returning");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    if (single_player_rules) roster.campaign = "CoopSinglePlayer";
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands);
    terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto agreed = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    // #6156: every peer's plan carries the roster's agreed vote timeout; the live vote setup arms its tick count from it.
    expect(agreed.plan->vote_timeout_seconds() == std::optional<std::uint32_t>{roster.vote_timeout_seconds},
        "the agreed roster's vote timeout reaches the setup plan");
    std::shared_ptr<eawr::platform::CampaignServiceConfiguration> pending_services;
    if (pending_battle) {
        const auto initial = agreed.plan->galaxy();
        pending_services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
        pending_services->configure = [initial](cp::GameSession& game) {
            game.set_conflict_service([](const auto&, const auto&, auto) {
                return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({});
            }, pending_fixture_content, {}, cp::ScriptRequirement::none);
            cp::ConflictRecord entry;
            entry.id = game.galaxy().next_entity_id(); entry.planet = initial.planets.front().id;
            entry.invader = 1; entry.defender = 2;
            entry.tactical.content_identity = initial.content_identity;
            entry.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
            entry.tactical.campaign.emplace();
            for (const auto player : {1U, 2U}) {
                tactical::EconomyPlayer account; account.player = player; account.population_cap = 20; account.credit_cap = Fixed{};
                entry.tactical.campaign->players.push_back(account);
            }
            // The lobby fixture installs no placement services, so the planned galaxy has no fleets and
            // nothing to deploy. The conflict carries escort forces instead: they need no galactic parent,
            // and each human seat of the invading side gets one root to control.
            constexpr gc::TypeId escort_type = 2;
            const std::array<gc::PlayerId, 4> owners{1, 1, 1, 2};
            entry.tactical.first_free_entity_id = entry.id + 1 + owners.size();
            for (std::size_t index = 0; index < owners.size(); ++index) {
                const auto id = entry.id + 1 + index;
                cp::ConflictForce force{id, escort_type, owners[index], 0, cp::ForceRole::escort};
                entry.forces.push_back(force);
                entry.tactical.units.push_back({id, escort_type, owners[index]});
            }
            for (const auto& seat : initial.seats) if (seat.active && seat.player <= 2)
                entry.seats.push_back({seat.seat_id, seat.player});
            return game.queue_conflict(std::move(entry), {cp::ConflictRoute::pending_tactical, false});
        };
    }
    std::vector<net::SetupSeat> bindings;
    for (unsigned peer = 0; peer < count; ++peer) bindings.push_back({peer, roster.seats[peer].seat_id, roster.seats[peer].player});

    LivePipes pipes(count);
    std::vector<std::unique_ptr<LivePipe>> transports(count);
    std::vector<std::unique_ptr<viewer::GalacticLanMatch>> matches(count);
    std::vector<std::unique_ptr<Live>> live(count);
    const auto directory = std::filesystem::temp_directory_path() /
        ("eawr-lobby-live-resume-" + std::to_string(workers) + (single_player_rules ? "-sp" : "-mp"));
    std::filesystem::create_directories(directory);
    std::filesystem::remove(directory / "host.eawrsave");
    for (unsigned peer = 0; peer < count; ++peer) {
        transports[peer] = std::make_unique<LivePipe>(pipes, peer);
        viewer::GalacticLanOptions lan;
        for (const auto& binding : bindings) lan.seats.push_back({binding.seat, true});
        matches[peer] = std::make_unique<viewer::GalacticLanMatch>(*transports[peer], lan);
        Live::Options options; options.workers = workers; options.pacing = Live::Pacing::driven;
        if (three_humans_online) options.workers = std::array<unsigned, 3>{workers, workers == 1U ? 8U : 1U, workers == 4U ? 2U : 4U}[peer];
        options.step_driver = matches[peer]->driver(); options.saves.directory = directory.string();
        options.services = pending_services;
        eawr::platform::LiveSaveCampaignSource source;
        source.campaign = roster.campaign; source.difficulty = roster.difficulty; source.multiplayer = true;
        for (const auto& player : agreed.plan->player_bindings())
            source.factions.push_back({player.player.player_id, player.faction, player.display_name});
        options.saves.campaign = std::move(source);
        live[peer] = require(Live::start(agreed.plan->galaxy(), std::move(options)));
    }
    for (auto& peer : live) peer->advance_to(5);
    for (auto& peer : live) expect(peer->wait_for(5, 30s), "live save fixture reaches tick five");
    if (pending_battle) for (auto& peer : live)
        expect(peer->frame().pending_conflict && !peer->frame().battle, "player save starts at a pending conflict");
    // The multiplayer prebattle autosave (#7852) runs first at a pending conflict; the explicit save waits for it, as
    // a second save request while one is in flight is refused as busy.
    if (pending_battle) {
        for (auto& peer : live) peer->advance_to(20);
        for (auto& peer : live) expect(peer->wait_for(20, 30s), "live peers run on to the agreed autosave");
        const auto autosaves = live[0]->save_outcomes();
        expect(autosaves.size() == 1, "the host requested one reserved prebattle autosave");
        expect(!autosaves.empty() && live[0]->wait_save(autosaves.front().token, 30s),
            "the reserved prebattle autosave finishes before the explicit save");
    }
    eawr::platform::LiveSaveRequest request;
    request.seat = bindings[0].seat; request.name = "host";
    const auto token = live[0]->request_save(request);
    constexpr std::uint64_t horizon = 60;
    for (auto& peer : live) peer->advance_to(horizon);
    for (auto& peer : live) expect(peer->wait_for(horizon, 30s), "live peers continue after saving");
    expect(live[0]->wait_save(token, 30s), "host file publication finishes");
    const auto outcome = live[0]->save_outcomes().back();
    expect(outcome.phase == eawr::platform::LiveSavePhase::completed && outcome.completed_tick < horizon,
        "host publishes the agreed intermediate checkpoint");
    const auto hashes = live[0]->tick_hashes();
    for (const auto& peer : live)
        expect(hashes == peer->tick_hashes() && hashes.size() >= horizon, "uninterrupted live peers agree");
    auto bytes = std::make_shared<const Bytes>(require(eawr::platform::read_saved_game_file(directory.string(), "host")));
    for (auto& peer : live) peer->stop();
    auto candidate = require(room.peers[0].backend->inspect_checkpoint(*bytes));
    expect(candidate.seed == match_seed && candidate.saved.completed_tick == outcome.completed_tick,
        "inspection reads the real host file and its saved frontier");
    {   // #9041: the save list inspects a save it has already parsed, and the inspection parses nothing again
        const auto parsed = require(eawr::checkpoint::parse_checkpoint(*bytes));
        const auto before = eawr::core::work::Snapshot::take();
        const auto same = require(room.peers[0].backend->inspect_checkpoint(parsed));
        expect(eawr::core::work::Snapshot::take().since(before, eawr::core::work::Kind::checkpoint_parse) == 0
            && same.original_roster == candidate.original_roster && same.seed == candidate.seed
            && same.saved.state_digest == candidate.saved.state_digest, "a parsed save is inspected without a second parse");
    }
    auto corrupted = *bytes; corrupted.back() ^= 1;
    expect(!room.peers[0].backend->inspect_checkpoint(corrupted), "corrupt host file is refused");
    if (single_player_rules) {
        auto options = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
        options.campaign = candidate.original_roster.campaign;
        auto game = require(net::encode_galactic_lobby_game(options));
        require(room.host().configure_game(std::move(game), room.host().snapshot().seats, room.revision()));
        room.rounds(3);
        for (const auto& peer : room.peers)
            expect(peer.backend->validate(room.host().snapshot(), true).has_value(),
                "an eligible SP entry can start as a new co-op game before checkpoint selection");
    }
    // Exercise the saved logical identities against the actual published file,
    // before any checkpoint selection becomes visible in the room.
    auto unknown = bindings; unknown.back().seat = sim::SeatId{9999};
    const auto unknown_result = room.peers[0].backend->select_checkpoint(
        room.host().snapshot(), candidate.original_roster, unknown, bytes, 1);
    expect(!unknown_result && unknown_result.error().message.find("unknown_saved_human_seat") != std::string::npos,
        "the actual host file refuses an unknown saved seat");
    auto faction = bindings; faction.back().player = 2;
    const auto faction_result = room.peers[0].backend->select_checkpoint(
        room.host().snapshot(), candidate.original_roster, faction, bytes, 1);
    expect(!faction_result && faction_result.error().message.find("saved_faction_mismatch") != std::string::npos,
        "the actual host file refuses a different saved faction");
    auto duplicate = bindings; duplicate.back().seat = duplicate.front().seat;
    const auto duplicate_result = room.peers[0].backend->select_checkpoint(
        room.host().snapshot(), candidate.original_roster, duplicate, bytes, 1);
    expect(!duplicate_result && duplicate_result.error().message.find("duplicate_saved_seat") != std::string::npos,
        "the actual host file refuses a duplicate saved seat");
    expect(!room.peers[0].backend->checkpoint_view() && room.peers[0].backend->initial_tick() == 0,
        "refused mappings never publish a partial restored owner");
    for (auto& peer : room.peers) peer.backend->acceptance_final_tick(pending_battle ? 700 : horizon);
    if (simultaneous) restore_simultaneously(room, candidate.original_roster, bindings, bytes, count);
    else require(room.peers[0].backend->select_checkpoint(room.host().snapshot(), candidate.original_roster, bindings, bytes, 1));
    frames_until(room, [&] { return room.peers[0].backend->checkpoint_progress().agreed; });
    expect(room.peers[0].backend->checkpoint_progress().agreed, "both peers accept the transferred file");
    room.all_ready();
    require(room.host().start(room.revision())); room.rounds(3);
    for (unsigned peer = 1; peer < count; ++peer) require(room.sessions[peer].accept_setup());
    for (unsigned i = 0; i < 1000 && !std::all_of(room.sessions.begin(), room.sessions.end(),
        [](const auto& session) { return session.result_ready(); }); ++i) room.round();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    // A fake departure encoder ({0}) is enough for the monitor gate under test (#8892); the real departure encoder runs only in the
    // LAN 3-viewer save/quit/reload check, which is the real proof of the encoded path.
    if (three_humans_online) for (auto& result : results)
        result.setup().session().enable_departures([](auto) { return eawr::core::Result<Bytes>::success({0}); });
    for (std::size_t i = 0; i < room.peers.size(); ++i) {
        const auto& peer = room.peers[i];
        expect(peer.agreement()->session->completed_tick() == outcome.completed_tick
            && results[i].setup().adapter().state_hash() == hashes.at(outcome.completed_tick - 1)
            && peer.agreement()->plan->galaxy().uses_network_transport()
            && peer.agreement()->plan->rules_flavour() == (single_player_rules
                ? cp::CampaignRulesFlavour::single_player : cp::CampaignRulesFlavour::multiplayer),
            "restored N equals the uninterrupted live owner");
        if (pending_battle) expect(peer.agreement()->session->pending_conflict() != nullptr,
            "the real host file restores its pending conflict before the choice");
    }
    if (pending_battle) {
        recover_resumed_child(room, std::move(results), bytes, workers);
        eawr::testing::remove_temp_directory(directory);
        return;
    }
    for (unsigned i = 0; i < 2000; ++i) {
        ++room.network.round;
        for (auto& result : results) require(result.setup().session().pump(room.network.round));
    }
    for (std::size_t i = 0; i < room.peers.size(); ++i)
        expect(room.peers[i].agreement()->session->completed_tick() == horizon
            && results[i].setup().adapter().state_hash() == hashes.at(horizon - 1),
            "resumed N+k equals the uninterrupted live owner");
    eawr::testing::remove_temp_directory(directory);
}

// `joiners` humans join the loaded save on faction row 1 (#7869): their bindings carry saved seat 0 and the faction, the
// backend derives each seat id from the saved seat table, and every peer restores and agrees on the amended game.
// #8946: a multiplayer save made by a build with another list of script bindings restores by binding name. The host's claim of
// the saved state hash is compared with the restored hash in the view the older build had: the true claim is accepted, another
// one is still refused.
eawr::script::authoritative::ScriptScheduler binding_upgrade_scheduler(std::uint64_t id, bool extra_first) {
    namespace auth = eawr::script::authoritative;
    auth::SessionConfig config; config.seed = 913; config.galactic_clock = true;
    auth::ModuleManifest modules;
    require(modules.add("Main.lua", std::string("Count = 0\nfunction main()\n    while true do\n        Count = Count + 1\n        Sleep(0.1)\n    end\nend\nCreate_Thread(\"main\")\n")));
    auto scripts = require(auth::ScriptScheduler::create(config, std::move(modules)));
    const auto noop = [](auth::BindingContext&, const auth::ValueList&) { return eawr::core::Result<auth::ValueList>::success({}); };
    if (extra_first) require(scripts.register_binding("Probe_Extra", noop));
    require(scripts.register_binding("Probe_A", noop));
    require(scripts.register_binding("Probe_B", noop));
    require(scripts.create_instance(id, "Main.lua"));
    return scripts;
}

void script_binding_upgrade_mp_restore() {
    for (const unsigned peer_count : {2U, 4U}) {
    auto locals = locals_of(peer_count);
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false)), 1);
    for (unsigned peer = 1; peer < peer_count; ++peer) room.admit(peer, 1, "human" + std::to_string(peer));
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    for (auto& seat : roster.seats) seat.seat_id.value += 10;
    for (auto& team : roster.teams) team.lead.value += 10;
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    require(source.session->install_galactic_scripts(binding_upgrade_scheduler(1, false), binding_upgrade_scheduler(2, false)));
    const eawr::platform::ThreadWorkerAdapter workers(1);
    net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter source_adapter(*source.session, workers, clock_options);
    for (std::uint64_t tick = 0; tick < 7; ++tick) require(source_adapter.step());
    auto sequences = source.session->producer_sequences();
    for (unsigned peer = 0; peer < peer_count; ++peer) sequences[sim::SeatId{peer + 11}] = 100 + peer;
    require(source.session->retain_network_producer_sequences(sequences));
    require(source.session->retain_network_resume_state(source_adapter.checkpoint_network_state()));
    const auto bytes = require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())));
    const auto metadata = require(eawr::checkpoint::inspect_game_resume(require(eawr::checkpoint::parse_checkpoint(bytes))));
    const auto saved_hash = source.session->state_sha256();
    const auto restore_with = [&](bool extra_first) {
        auto content = locals[1]->content;
        content.restore_session = [extra_first](const cp::CampaignSetupPlan& plan, std::string_view,
            std::span<const std::uint8_t> saved) -> eawr::core::Result<cp::MpPreparedSession> {
            eawr::checkpoint::GameLoadOptions load;
            load.script_requirement = cp::ScriptRequirement::none;
            load.galactic_scripts = [extra_first] {
                return eawr::core::Result<eawr::checkpoint::GameLoadOptions::GalacticSchedulers>::success(
                    {binding_upgrade_scheduler(1, extra_first), binding_upgrade_scheduler(2, extra_first)});
            };
            const sim::InlineExecutor executor;
            auto restored = eawr::checkpoint::load_game_checkpoint(saved,
                eawr::checkpoint::game_identities(plan.galaxy()), load, executor);
            if (!restored) return eawr::core::Result<cp::MpPreparedSession>::failure(restored.error());
            return eawr::core::Result<cp::MpPreparedSession>::success({
                std::make_shared<cp::GameSession>(std::move(restored).value().session), {}, {}});
        };
        return content;
    };
    auto same = cp::restore_mp_agreement(restore_with(false), roster, terms, bytes, metadata);
    expect(bool(same) && same.value().session->galactic_scripts()->binding_upgrades().empty()
        && same.value().session->state_sha256() == saved_hash, "a save of the same binding list restores to the saved hash");
    expect(same && same.value().tick_zero == metadata.state_digest, "unchanged restore retains the saved claim");
    auto upgraded = cp::restore_mp_agreement(restore_with(true), roster, terms, bytes, metadata);
    expect(bool(upgraded), "a save of another binding list restores in a multiplayer agreement: "
        + (upgraded ? std::string{} : upgraded.error().message));
    if (upgraded) {
        expect(!upgraded.value().session->galactic_scripts()->binding_upgrades().empty()
            && upgraded.value().session->state_sha256() != saved_hash, "the multiplayer restore reports the upgrade and a rebased hash");
        expect(upgraded.value().resume && upgraded.value().resume->state_digest == metadata.state_digest,
            "the agreement keeps the saved resume claim");
        auto planned = require(cp::plan_mp_restore_identity(restore_with(true), roster, terms, bytes, metadata));
        expect(upgraded.value().tick_zero == metadata.state_digest && upgraded.value().content == planned.content,
            "rebased restore agrees with the early offer on the saved digest and identity");
    }
    for (const unsigned peers : {peer_count}) {
        std::vector<std::string> reference;
        for (const unsigned count : {1U, 2U, 4U, 8U}) {
            for (unsigned peer = 0; peer < peers; ++peer) {
                auto restored = require(cp::restore_mp_agreement(restore_with(true), roster, terms, bytes, metadata));
                expect(restored.tick_zero == metadata.state_digest, "each peer claims the saved digest");
                const eawr::platform::ThreadWorkerAdapter pool(count);
                net::GalacticSessionAdapter adapter(*restored.session, pool, clock_options);
                for (unsigned tick = 0; tick < 12; ++tick) {
                    require(adapter.step());
                    const auto hash = restored.session->state_sha256();
                    if (count == 1 && peer == 0) reference.push_back(hash);
                    else expect(hash == reference[tick], "rebased peers remain equal after restore");
                }
            }
        }
    }
    // Exercise the real lobby transfer: guests restore the upgraded file while the host is held at its early offer.
    auto lobby_locals = locals_of(peer_count);
    for (auto& local : lobby_locals) local->content.restore_session = restore_with(true).restore_session;
    GcRoom lobby(lobby_locals, require(net::default_galactic_lobby_options(lobby_locals[0]->catalog().front(), difficulty, match_seed, 3, false)), 1);
    for (unsigned peer = 1; peer < peer_count; ++peer) lobby.admit(peer, 1, "human" + std::to_string(peer));
    std::vector<net::SetupSeat> lobby_bindings;
    for (unsigned peer = 0; peer < peer_count; ++peer)
        lobby_bindings.push_back({peer, roster.seats[peer].seat_id, roster.seats[peer].player});
    auto lobby_save = require(eawr::checkpoint::parse_checkpoint(bytes));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
    description.faction = roster.players.front().faction; description.seat = lobby_bindings.front().seat.value;
    lobby_save.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
    auto lobby_bytes = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(lobby_save)));
    restore_simultaneously(lobby, roster, lobby_bindings, lobby_bytes, peer_count);
    expect(frames_until(lobby, [&] { return lobby.peers[0].backend->checkpoint_progress().agreed; }),
        "rebased early offer reaches lobby agreement");
    // A claim that is not the save's hash in the older view is refused, upgraded or not.
    auto wrong = metadata;
    wrong.state_digest[0] ^= 1;
    for (const bool extra_first : {false, true}) {
        const auto refused = cp::restore_mp_agreement(restore_with(extra_first), roster, terms, bytes, wrong);
        expect(!refused && refused.error().message.find("restored_state_hash_mismatch") != std::string::npos,
            "a state hash claim that differs from the save is refused");
    }
    }
}

// #8956: a room of two human sides (versus) starts with orders allowed while the galaxy is paused, on every peer; the roster drafted
// from the room says so, and the rule is what the campaign setup builds (the builder's own default for two sides is the retail refusal).
void pause_orders_versus_room() {
    auto locals = locals_of(2);
    const auto options = require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false));
    GcRoom room(locals, options, 1);
    room.admit(1, 2, "human1");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    expect(roster.teams.size() == 2 && roster.pause_orders, "a new versus room drafts a roster of two sides that allows orders while paused");
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    const auto host = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    const auto guest = require(cp::derive_mp_agreement(locals[1]->content, roster, terms));
    for (const auto* agreed : {&host, &guest})
        expect(agreed->plan->galaxy().fleet_control && agreed->plan->galaxy().fleet_control->pause == gc::PausePolicy::admit_all(),
            "every peer of a new versus room starts with orders allowed while paused");
    expect(host.content == guest.content && host.tick_zero == guest.tick_zero, "both peers agree on the identity and tick zero");
    auto refusing = roster; refusing.pause_orders = false;
    const auto retail = require(cp::derive_mp_agreement(locals[1]->content, refusing, terms));
    expect(retail.plan->galaxy().fleet_control && retail.plan->galaxy().fleet_control->pause == gc::PausePolicy{},
        "a roster that does not say it keeps the retail refusal for two sides");
    expect(retail.content != host.content, "the pause rule is part of the agreed identity of a versus room");
}

// DC-7 #8374: the host's ONE "cheats permitted" flag in a GC room. Off by default; only the host sets it; every peer sees it
// before Ready; it rides the agreed roster into every peer's GalacticSetup::debug_commands (the galactic permission and the
// one GC battles take as their tactical permission); a change after Start is refused; a save keeps it, and a resume
// offer that disagrees with the save is refused.
void cheats_flag_gc_room() {
    auto locals = locals_of(2);
    const auto options = require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false));
    expect(!options.cheats_permitted, "a new GC room starts with cheats off");
    GcRoom room(locals, options, 1);
    room.admit(1, 1, "human1");
    auto cheats = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
    expect(!cheats.cheats_permitted, "the room's agreed options carry cheats off");
    cheats.cheats_permitted = true;
    const auto cheat_game = require(net::encode_galactic_lobby_game(cheats));
    expect(!room.sessions[1].set_game(cheat_game, room.revision()), "a guest cannot turn cheats on");
    room.rounds(3);
    for (auto& session : room.sessions)
        expect(!require(net::decode_galactic_lobby_game(session.snapshot().game)).cheats_permitted, "a refused guest change leaves cheats off");
    require(room.host().set_game(cheat_game, room.revision())); room.rounds(3);
    for (auto& session : room.sessions)
        expect(require(net::decode_galactic_lobby_game(session.snapshot().game)).cheats_permitted, "every peer sees the host's cheats flag");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    expect(roster.cheats_permitted, "the agreed roster carries the flag");
    room.propose();
    auto off = cheats; off.cheats_permitted = false;
    expect(!room.host().set_game(require(net::encode_galactic_lobby_game(off)), room.revision()), "the host cannot change the cheats flag after Start");
    room.rounds(3);
    for (auto& session : room.sessions)
        expect(require(net::decode_galactic_lobby_game(session.snapshot().game)).cheats_permitted, "the flag is unchanged after Start on every peer");

    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    for (const bool flag : {false, true}) {
        auto draft = roster; draft.cheats_permitted = flag;
        const auto host = require(cp::seal_mp_agreement(locals[0]->content, draft, terms));
        const auto guest = require(cp::derive_mp_agreement(locals[1]->content, draft, terms));
        expect(host.plan->galaxy().debug_commands == flag && guest.plan->galaxy().debug_commands == flag,
            "every peer's campaign takes the agreed flag as its debug permission");
        expect(host.tick_zero == guest.tick_zero && host.content == guest.content, "both peers agree on the identity and tick zero");
    }

    // Save and load: the flag is part of the saved setup, restores with it, and a resume offer cannot flip it.
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    auto plain_roster = roster; plain_roster.cheats_permitted = false;
    const auto bytes = require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())));
    const auto parsed = require(eawr::checkpoint::parse_checkpoint(bytes));
    expect(require(eawr::checkpoint::inspect_game_setup(parsed)).debug_commands, "the save records the cheats flag");
    const auto metadata = require(eawr::checkpoint::inspect_game_resume(parsed));
    auto content = locals[1]->content;
    content.restore_session = [](const cp::CampaignSetupPlan& plan, std::string_view,
        std::span<const std::uint8_t> saved) -> eawr::core::Result<cp::MpPreparedSession> {
        eawr::checkpoint::GameLoadOptions load;
        load.script_requirement = cp::ScriptRequirement::none;
        const sim::InlineExecutor executor;
        auto restored = eawr::checkpoint::load_game_checkpoint(saved, eawr::checkpoint::game_identities(plan.galaxy()), load, executor);
        if (!restored) return eawr::core::Result<cp::MpPreparedSession>::failure(restored.error());
        return eawr::core::Result<cp::MpPreparedSession>::success({
            std::make_shared<cp::GameSession>(std::move(restored).value().session), {}, {}});
    };
    auto same = cp::restore_mp_agreement(content, roster, terms, bytes, metadata);
    expect(bool(same) && same.value().session->galaxy().setup().debug_commands
        && same.value().session->state_sha256() == source.session->state_sha256(),
        "the flag survives save/load: " + (same ? std::string{} : same.error().message));
    const auto flipped = cp::restore_mp_agreement(content, plain_roster, terms, bytes, metadata);
    expect(!flipped && flipped.error().message.find("saved_cheats_flag_mismatch") != std::string::npos,
        "a resume offer that turns the save's cheats flag off is refused");
}

// DEV-43 (#9634): the host's ONE "allow retreat at the battle prompt" rule in a GC room. Default from the project's single constant;
// only the host sets it; every peer sees it before Ready; a room with it OFF writes the flag as 0 in the one gc7 text and the one setup offer (one format per build, no version depends on the
// setting); ON writes 1; it rides the agreed roster into every
// peer's GalacticSetup::pending_retreat_allowed; a change after Start is refused; a save keeps it and a resume offer cannot flip it.
void pending_retreat_room_rule() {
    namespace camp = eawr::campaign;
    auto locals = locals_of(2);
    auto options = require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false));
    // MISSING is off, an explicit default is not: the options factory, the struct and the roster carry no value (off); only a room the
    // host's lobby opens takes the project's one default (owner decision 2026-12-08: on).
    expect(!options.pending_retreat && !net::GalacticLobbyOptions{}.pending_retreat && !gc::MpRoster{}.pending_retreat,
        "a value that is missing (factory options, struct, roster) is off");
    {
        auto opened = options; net::apply_new_room_defaults(opened);
        expect(opened.pending_retreat == camp::pending_retreat_default_on, "a NEW room opens with the project's one default");
        const auto text = require(net::encode_galactic_lobby_game(opened));
        const std::string opened_text(text.options.begin(), text.options.end());
        expect(opened_text.rfind("gc7 ", 0) == 0, "every room text is gc7: " + opened_text);
        expect(require(net::decode_galactic_lobby_game(text)).pending_retreat == camp::pending_retreat_default_on, "every peer reads the opened room's value");
        auto old_game = text; old_game.options[2] = '3';
        const auto old_refused = net::decode_galactic_lobby_game(old_game);
        expect(!old_refused && old_refused.error().message.find("version 3") != std::string::npos, "a gc3 text is refused by name");
    }
    // Codec: one gc7 format, the rule's word after the cheats word (0 off, 1 on).
    options.pending_retreat = false;
    const auto off_game = require(net::encode_galactic_lobby_game(options));
    const std::string off_text(off_game.options.begin(), off_game.options.end());
    expect(off_text.rfind("gc7 3 ", 0) == 0, "a room with the rule off writes gc7 with the word 0: " + off_text);
    auto on_options = options; on_options.pending_retreat = true;
    const auto on_game = require(net::encode_galactic_lobby_game(on_options));
    const std::string on_text(on_game.options.begin(), on_game.options.end());
    expect(on_text.rfind("gc7 3 ", 0) == 0, "a room with the rule on writes gc7: " + on_text);
    {
        std::istringstream words(on_text); std::string tag, delay, seed, auto_resolve, vote, cheats, retreat;
        words >> tag >> delay >> seed >> auto_resolve >> vote >> cheats >> retreat;
        expect(cheats == "0" && retreat == "1", "the rule's word follows the cheats word: " + on_text);
    }
    expect(require(net::decode_galactic_lobby_game(on_game)).pending_retreat, "every peer decodes the host's rule");
    expect(!require(net::decode_galactic_lobby_game(off_game)).pending_retreat, "a gc7 text with the word 0 decodes with the rule off");
    auto forged = on_game; // the word is a flag: anything but 0 or 1 is not canonical
    forged.options[on_text.find(" 0 1 ") + 3] = '2';
    expect(!net::decode_galactic_lobby_game(forged), "a rule word of 2 is refused as non-canonical");
    auto future = on_game; future.options[2] = '8';
    const auto refused = net::decode_galactic_lobby_game(future);
    expect(!refused && refused.error().message.find("version 8") != std::string::npos, "a version this build does not know is refused by name");
    // A room: only the host sets it, every peer sees it, it cannot change after Start.
    GcRoom room(locals, options, 1);
    room.admit(1, 1, "human1");
    expect(!require(net::decode_galactic_lobby_game(room.host().snapshot().game)).pending_retreat, "the room's agreed options carry the rule off");
    expect(!room.sessions[1].set_game(on_game, room.revision()), "a guest cannot turn the rule on");
    room.rounds(3);
    for (auto& session : room.sessions)
        expect(!require(net::decode_galactic_lobby_game(session.snapshot().game)).pending_retreat, "a refused guest change leaves the rule off");
    require(room.host().set_game(on_game, room.revision())); room.rounds(3);
    for (auto& session : room.sessions)
        expect(require(net::decode_galactic_lobby_game(session.snapshot().game)).pending_retreat, "every peer sees the host's rule");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    expect(roster.pending_retreat, "the agreed roster carries the rule");
    room.propose();
    expect(!room.host().set_game(off_game, room.revision()), "the host cannot change the rule after Start");
    room.rounds(3);
    for (auto& session : room.sessions)
        expect(require(net::decode_galactic_lobby_game(session.snapshot().game)).pending_retreat, "the rule is unchanged after Start on every peer");
    // The agreement: every peer derives the rule from the roster.
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    for (const bool flag : {false, true}) {
        auto agreed_roster = roster; agreed_roster.pending_retreat = flag;
        const auto host = require(cp::seal_mp_agreement(locals[0]->content, agreed_roster, terms));
        const auto guest = require(cp::derive_mp_agreement(locals[1]->content, agreed_roster, terms));
        expect(host.plan->galaxy().pending_retreat_allowed == flag && guest.plan->galaxy().pending_retreat_allowed == flag,
            "every peer's campaign takes the agreed rule");
        expect(host.session->galaxy().setup().pending_retreat_allowed == flag, "the host's session carries the rule");
        expect(host.tick_zero == guest.tick_zero && host.content == guest.content, "both peers agree on the identity and tick zero");
    }
    // Save and load: the rule is part of the saved setup, restores with it, and a resume offer cannot flip it.
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    auto plain_roster = roster; plain_roster.pending_retreat = false;
    const auto bytes = require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())));
    const auto parsed = require(eawr::checkpoint::parse_checkpoint(bytes));
    expect(require(eawr::checkpoint::inspect_game_setup(parsed)).pending_retreat_allowed, "the save records the rule");
    const auto metadata = require(eawr::checkpoint::inspect_game_resume(parsed));
    auto content = locals[1]->content;
    content.restore_session = [](const cp::CampaignSetupPlan& plan, std::string_view,
        std::span<const std::uint8_t> saved) -> eawr::core::Result<cp::MpPreparedSession> {
        eawr::checkpoint::GameLoadOptions load;
        load.script_requirement = cp::ScriptRequirement::none;
        const sim::InlineExecutor executor;
        auto restored = eawr::checkpoint::load_game_checkpoint(saved, eawr::checkpoint::game_identities(plan.galaxy()), load, executor);
        if (!restored) return eawr::core::Result<cp::MpPreparedSession>::failure(restored.error());
        return eawr::core::Result<cp::MpPreparedSession>::success({
            std::make_shared<cp::GameSession>(std::move(restored).value().session), {}, {}});
    };
    auto same = cp::restore_mp_agreement(content, roster, terms, bytes, metadata);
    expect(bool(same) && same.value().session->galaxy().setup().pending_retreat_allowed
        && same.value().session->state_sha256() == source.session->state_sha256(),
        "the rule survives save/load: " + (same ? std::string{} : same.error().message));
    const auto flipped = cp::restore_mp_agreement(content, plain_roster, terms, bytes, metadata);
    expect(!flipped && flipped.error().message.find("saved_retreat_rule_mismatch") != std::string::npos,
        "a resume offer that turns the save's retreat rule off is refused");
    // A save made with the rule off (every save before it existed) reads as off.
    auto plain_source = require(cp::seal_mp_agreement(locals[0]->content, plain_roster, terms));
    const auto plain_bytes = require(eawr::checkpoint::save_game_checkpoint(*plain_source.session,
        eawr::checkpoint::game_identities(plain_source.session->galaxy().setup())));
    const auto plain_parsed = require(eawr::checkpoint::parse_checkpoint(plain_bytes));
    expect(!require(eawr::checkpoint::inspect_game_setup(plain_parsed)).pending_retreat_allowed, "a save with the rule off reads as off");
    expect(plain_source.session->state_sha256() != source.session->state_sha256(), "the rule is part of the hashed state when on");
    const auto metadata_off = require(eawr::checkpoint::inspect_game_resume(plain_parsed));
    const auto flipped_on = cp::restore_mp_agreement(content, roster, terms, plain_bytes, metadata_off);
    expect(!flipped_on && flipped_on.error().message.find("saved_retreat_rule_mismatch") != std::string::npos,
        "a resume offer that turns the retreat rule on for a save made without it is refused");
}

// WST-D1 / RF-07: the host's story-event value (its RevisedFeatures.xml) rides the room text, the roster and the setup offer
// into every peer's GalacticSetup; a missing value is off, and a resume offer cannot flip a save's rule.
void untagged_story_events_host_value() {
    auto locals = locals_of(2);
    auto options = two_side_options(*locals[0]);
    expect(!options.untagged_story_events && !net::GalacticLobbyOptions{}.untagged_story_events && !gc::MpRoster{}.untagged_story_events,
        "a missing story-event value is off");
    {
        auto opened = options; net::apply_new_room_defaults(opened);
        expect(!opened.untagged_story_events, "a new room is off unless the host's feature file says otherwise");
        net::apply_new_room_defaults(opened, false, true);
        expect(opened.untagged_story_events && !opened.pending_retreat, "a new room takes the host's two values");
    }
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    options.space_fleet_grouping = true;
    options.untagged_story_events = true;
    const auto game = require(net::encode_galactic_lobby_game(options));
    expect(require(net::decode_galactic_lobby_game(game)).untagged_story_events, "every peer decodes the host's value");
    GcRoom room(locals, options, 1);
    room.admit(1, 2, "guest");
    room.commit();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    const auto payload = require(net::decode_galactic_setup(results.front().setup().offer().setup));
    expect(payload.roster.untagged_story_events, "the committed offer carries the value");
    expect(require(net::encode_galactic_setup(payload)) == results.front().setup().offer().setup, "the offer re-encodes to its own bytes");
    for (unsigned peer = 0; peer < results.size(); ++peer)
        expect(room.peers[peer].agreement()->plan->galaxy().space_fleet_grouping
            && room.peers[peer].agreement()->plan->galaxy().untagged_story_events, "every peer sets up the host's value");
    auto roster = payload.roster; // sealing writes the host's tick-zero digest into it
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    auto plain_roster = payload.roster; plain_roster.untagged_story_events = false;
    const auto plain_source = require(cp::seal_mp_agreement(locals[0]->content, plain_roster, terms));
    expect(plain_source.session->state_sha256() != source.session->state_sha256(), "the value is part of the hashed state when on");
    const auto bytes = require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())));
    const auto parsed = require(eawr::checkpoint::parse_checkpoint(bytes));
    expect(require(eawr::checkpoint::inspect_game_setup(parsed)).untagged_story_events, "the save records the value");
    auto changed = payload.roster;
    changed.space_fleet_grouping = false;
    expect(require(eawr::checkpoint::inspect_game_setup(parsed)).space_fleet_grouping
        && !cp::restore_mp_agreement(locals[1]->content, changed, terms, bytes,
            require(eawr::checkpoint::inspect_game_resume(parsed))), "a resume cannot replace the saved grouping rule");
    const auto flipped = cp::restore_mp_agreement(locals[1]->content, plain_roster, terms, bytes,
        require(eawr::checkpoint::inspect_game_resume(parsed)));
    expect(!flipped && flipped.error().message.find("saved_story_event_rule_mismatch") != std::string::npos,
        "a resume offer cannot change a save's story-event value: " + (flipped ? std::string{} : flipped.error().message));
}

// WAR-01 / WGP-71 (#11872): the host's Auto-resolve choice rides the roster and the setup offer into every peer's GalacticSetup. Only
// 0 is Always; every other value asks. A save keeps the choice, one made without it asks, and a resume offer cannot flip it.
void auto_resolve_room_choice() {
    auto locals = locals_of(2);
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    std::optional<gc::MpRoster> asking;
    for (const std::uint32_t choice : {3U, 1U, 2U, 0U}) {
        const bool always = choice == 0;
        auto options = two_side_options(*locals[0]);
        expect(options.auto_resolve == net::galactic_lobby_default_auto_resolve, "a new room asks");
        options.auto_resolve = choice;
        GcRoom room(locals, options, 1);
        room.admit(1, 2, "guest");
        room.commit();
        std::vector<net::LobbyResult> results;
        for (auto& session : room.sessions) results.push_back(require(session.take_result()));
        const auto payload = require(net::decode_galactic_setup(results.front().setup().offer().setup));
        expect(payload.roster.auto_resolve_always == always, "the committed offer carries the choice " + std::to_string(choice));
        expect(require(net::encode_galactic_setup(payload)) == results.front().setup().offer().setup, "the offer re-encodes to its own bytes");
        for (unsigned peer = 0; peer < results.size(); ++peer)
            expect(room.peers[peer].agreement()->plan->galaxy().auto_resolve_always == always, "every peer sets up the choice");
        if (!always) { asking = payload.roster; continue; }
        auto roster = payload.roster;
        auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
        auto plain_roster = *asking;
        const auto plain_source = require(cp::seal_mp_agreement(locals[0]->content, plain_roster, terms));
        expect(plain_source.session->state_sha256() != source.session->state_sha256(), "Always is part of the hashed state");
        const auto save = [](const auto& agreement) {
            return require(eawr::checkpoint::save_game_checkpoint(*agreement.session,
                eawr::checkpoint::game_identities(agreement.session->galaxy().setup())));
        };
        const auto bytes = save(source), plain_bytes = save(plain_source);
        const auto parsed = require(eawr::checkpoint::parse_checkpoint(bytes));
        const auto plain_parsed = require(eawr::checkpoint::parse_checkpoint(plain_bytes));
        expect(require(eawr::checkpoint::inspect_game_setup(parsed)).auto_resolve_always, "the save records Always");
        expect(!require(eawr::checkpoint::inspect_game_setup(plain_parsed)).auto_resolve_always, "a save without the flag asks");
        const auto refused_with = [&](const gc::MpRoster& offered, const Bytes& saved, const auto& checkpoint) {
            const auto resumed = cp::restore_mp_agreement(locals[1]->content, offered, terms, saved,
                require(eawr::checkpoint::inspect_game_resume(checkpoint)));
            return !resumed && resumed.error().message.find("saved_auto_resolve_mismatch") != std::string::npos;
        };
        expect(refused_with(plain_roster, bytes, parsed), "a resume offer cannot turn a save's Always off");
        expect(refused_with(roster, plain_bytes, plain_parsed), "a resume offer cannot turn Always on for a save that asks");
    }
}

// #3148: the host's auto-resolve rules ride the offer to every peer. A peer that cannot run them refuses and names what differs; a
// save without the field reads as the original with difficulty modifiers on.
void auto_resolve_room_rules() {
    auto locals = locals_of(2);
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto options = two_side_options(*locals[0]);
    expect(options.auto_resolve_selection == gc::AutoResolveSelection{}, "a new room has the original with difficulty modifiers on");
    options.auto_resolve_selection.solver = gc::AutoResolveSolverId::modern;
    options.auto_resolve_selection.difficulty_modifiers = false;
    GcRoom room(locals, options, 1);
    room.admit(1, 2, "guest");
    room.commit();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    const auto payload = require(net::decode_galactic_setup(results.front().setup().offer().setup));
    expect(payload.roster.auto_resolve_selection == options.auto_resolve_selection, "the committed offer carries the host's rules");
    for (unsigned peer = 0; peer < results.size(); ++peer)
        expect(room.peers[peer].agreement()->plan->galaxy().auto_resolve_selection == options.auto_resolve_selection, "every peer sets them up");
    struct Case { gc::AutoResolveSelection value; const char* named; };
    for (const auto& item : {Case{{static_cast<gc::AutoResolveSolverId>(2), 1, 0, true}, "auto_resolve_solver_mismatch"},
            Case{{gc::AutoResolveSolverId::original, 2, 0, true}, "auto_resolve_version_mismatch"},
            Case{{gc::AutoResolveSolverId::original, 1, 7, true}, "auto_resolve_fingerprint_mismatch"}}) {
        auto roster = payload.roster;
        roster.auto_resolve_selection = item.value;
        const auto refused = cp::seal_mp_agreement(locals[1]->content, roster, terms);
        expect(!refused && refused.error().message.find(item.named) != std::string::npos, std::string("refused by name: ") + item.named);
    }
    auto other_settings = locals[1]->content;
    other_settings.auto_resolve_fingerprint = [] { return std::uint64_t{42}; };
    const auto mismatch = cp::derive_mp_agreement(other_settings, payload.roster, terms);
    expect(!mismatch && mismatch.error().message.find("RevisedAutoResolve.xml") != std::string::npos,
        "different modern tuning is refused by file name");
    auto plain = payload.roster;
    plain.auto_resolve_selection = {};
    auto ignored = plain;
    expect(cp::seal_mp_agreement(other_settings, ignored, terms).has_value(), "original ignores modern tuning");
    const auto source = require(cp::seal_mp_agreement(locals[0]->content, plain, terms));
    const auto bytes = require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())));
    const auto parsed = require(eawr::checkpoint::parse_checkpoint(bytes));
    expect(require(eawr::checkpoint::inspect_game_setup(parsed)).auto_resolve_selection == gc::AutoResolveSelection{},
        "a save without the field reads as the original");
    const auto flipped = cp::restore_mp_agreement(locals[1]->content, payload.roster, terms, bytes,
        require(eawr::checkpoint::inspect_game_resume(parsed)));
    expect(!flipped && flipped.error().message.find("saved_auto_resolve_rules_mismatch") != std::string::npos,
        "a resume offer cannot change a save's rules");
}

// #14110: the host's choice in a room: Original by default, only the host changes it, every peer reads it, and it is fixed after Start.
void auto_resolve_rules_host_choice() {
    const auto original = net::galactic_lobby_auto_resolve_rules(false, false), modern = net::galactic_lobby_auto_resolve_rules(true, true),
        plain_modern = net::galactic_lobby_auto_resolve_rules(true, false);
    expect(original == gc::AutoResolveSelection{}, "Original has no difficulty switch, so it equals a room from before the choice");
    expect(modern.solver == gc::AutoResolveSolverId::modern && modern.version == gc::auto_resolve_modern_version && modern.difficulty_modifiers
        && modern.fingerprint == 0 && !plain_modern.difficulty_modifiers, "Modern carries its version and the difficulty choice; Start stamps the file");
    auto locals = locals_of(2);
    auto options = two_side_options(*locals[0]);
    net::apply_new_room_defaults(options, options.pending_retreat, options.untagged_story_events);
    expect(options.auto_resolve_selection == original, "a new room opens with the original rules");
    auto on_options = options; on_options.auto_resolve_selection = plain_modern;
    const auto on_game = require(net::encode_galactic_lobby_game(on_options)), off_game = require(net::encode_galactic_lobby_game(options));
    GcRoom room(locals, options, 1);
    room.admit(1, 2, "guest");
    const auto rules = [](const net::LobbySession& session) {
        return require(net::decode_galactic_lobby_game(session.snapshot().game)).auto_resolve_selection;
    };
    expect(!room.sessions[1].set_game(on_game, room.revision()), "a guest cannot choose the rules");
    room.rounds(3);
    for (auto& session : room.sessions) expect(rules(session) == original, "a refused guest change leaves the original rules");
    require(room.host().set_game(on_game, room.revision())); room.rounds(3);
    for (auto& session : room.sessions) expect(rules(session) == plain_modern, "every peer sees the host's rules and its difficulty choice");
    room.propose();
    expect(!room.host().set_game(off_game, room.revision()), "the host cannot change the rules after Start");
}

// The setup offer of a committed room: the rule's version byte and the extra flag, decoded by every peer.
void pending_retreat_setup_offer() {
    auto locals = locals_of(2);
    auto options = two_side_options(*locals[0]);
    {   // A room built from the factory carries no value (off) and writes the flag byte 0; a room the lobby opened carries the default.
        expect(!options.pending_retreat, "the factory's room is off");
        auto opened = options; net::apply_new_room_defaults(opened);
        GcRoom room(locals, opened, 1);
        room.admit(1, 2, "guest");
        room.commit();
        std::vector<net::LobbyResult> results;
        for (auto& session : room.sessions) results.push_back(require(session.take_result()));
        const auto payload = require(net::decode_galactic_setup(results.front().setup().offer().setup));
        expect(payload.roster.pending_retreat == eawr::campaign::pending_retreat_default_on, "a room opened with the default offers the default");
        for (unsigned peer = 0; peer < results.size(); ++peer)
            expect(room.peers[peer].agreement()->plan->galaxy().pending_retreat_allowed == eawr::campaign::pending_retreat_default_on,
                "every peer of a room opened with the default sets up the default");
    }
    for (const bool on : {false, true}) {
        options.pending_retreat = on;
        GcRoom room(locals, options, 1);
        room.admit(1, 2, "guest");
        room.commit();
        std::vector<net::LobbyResult> results;
        for (auto& session : room.sessions) results.push_back(require(session.take_result()));
        const auto& offer = results.front().setup().offer();
        const auto payload = require(net::decode_galactic_setup(offer.setup));
        expect(payload.roster.pending_retreat == on, std::string("the committed offer carries the rule: ") + (on ? "on" : "off"));
        const auto again = require(net::encode_galactic_setup(payload));
        expect(again == offer.setup, "the offer re-encodes to its own bytes");
        auto other = payload; other.roster.pending_retreat = !on;
        const auto flipped = require(net::encode_galactic_setup(other));
        const auto& shorter = on ? flipped : again; const auto& longer = on ? again : flipped;
        expect(longer.size() == shorter.size(), "the rule is one flag byte of the one offer version");
        std::size_t at = 0; while (at < shorter.size() && shorter[at] == longer[at]) ++at;
        std::size_t differing = 0; for (std::size_t i = 0; i < shorter.size(); ++i) differing += shorter[i] != longer[i] ? 1U : 0U;
        expect(at < shorter.size() && shorter[at] == 0 && longer[at] == 1 && differing == 1, "off writes flag byte 0, on writes 1, nothing else differs");
        expect(shorter[4] == 13 && longer[4] == 13, "both are offer version 13");
        for (unsigned peer = 0; peer < results.size(); ++peer) {
            expect(room.peers[peer].agreement()->plan->galaxy().pending_retreat_allowed == on, "every peer's setup carries the agreed rule");
            expect(results[peer].setup().adapter().state_hash() == hex(payload.roster.tick_zero), "every peer reached the agreed tick zero");
        }
    }
}

// RGC-126: REAL mounted text databases. Every simulated peer mounts its own English MasterTextFile, written in the retail binary
// layout, in which each faction's Text_ID reads differently from the other peers' (a different localisation or text mod). The
// resolver a peer gets is the production campaign::DefaultPlayerNames over that peer's own mounted files, never a stand-in
// lambda, and each peer also mounts the identical story script that asks every player for Player.Get_Name.
void write_text_database(const std::filesystem::path& path, std::vector<std::pair<std::string, std::u16string>> rows) {
    std::stable_sort(rows.begin(), rows.end(), [](const auto& left, const auto& right) {
        return eawr::data::ui::text_key_crc(left.first) < eawr::data::ui::text_key_crc(right.first);
    });
    std::vector<std::uint8_t> bytes;
    const auto word = [&](std::uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    };
    word(static_cast<std::uint32_t>(rows.size()));
    for (const auto& [key, value] : rows) {
        word(eawr::data::ui::text_key_crc(key)); word(static_cast<std::uint32_t>(value.size())); word(static_cast<std::uint32_t>(key.size()));
    }
    for (const auto& row : rows) for (const char16_t unit : row.second) {
        bytes.push_back(static_cast<std::uint8_t>(unit & 0xffU)); bytes.push_back(static_cast<std::uint8_t>((unit >> 8U) & 0xffU));
    }
    for (const auto& row : rows) for (const char character : row.first) bytes.push_back(static_cast<std::uint8_t>(character));
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!output) throw std::runtime_error("could not write the peer text database fixture");
}
struct PeerTexts {
    std::filesystem::path root;
    std::vector<std::shared_ptr<const eawr::vfs::Vfs>> files;
    static std::string text_id(const std::string& faction) { return "TEXT_FACTION_" + faction; }
    // What peer `peer`'s database says for `faction`, as the resolver returns it: UTF-8, with a non-ASCII letter on purpose.
    static std::string expected(std::size_t peer, const std::string& faction) { return "P" + std::to_string(peer) + ":" + faction + "\xC3\xA9"; }
    PeerTexts(std::size_t peers, const std::vector<std::string>& factions) {
        static std::atomic<unsigned> serial{0};
        root = std::filesystem::temp_directory_path() / ("eawr-gc-peer-texts-" + std::to_string(serial.fetch_add(1)) + "-"
            + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::string script = "local function name_of(faction)\n"
            "    local ok, value = pcall(function() return Find_Player(faction).Get_Name() end)\n"
            "    if ok then return value end\n"
            "    return \"<error>\"\n"
            "end\n"
            "function main()\n";
        for (const auto& faction : factions) script += "    Name_" + faction + " = name_of(\"" + faction + "\")\n";
        script += "end\n";
        for (std::size_t peer = 0; peer < peers; ++peer) {
            const auto data = root / ("peer" + std::to_string(peer));
            std::vector<std::pair<std::string, std::u16string>> rows{{"TEXT_UNRELATED_ROW", u"unrelated"}};
            for (const auto& faction : factions) {
                std::u16string value;
                for (const char character : expected(peer, faction).substr(0, expected(peer, faction).size() - 2))
                    value.push_back(static_cast<char16_t>(static_cast<unsigned char>(character)));
                value.push_back(char16_t{0x00E9});
                rows.emplace_back(text_id(faction), std::move(value));
            }
            write_text_database(data / "Text" / "MasterTextFile_ENGLISH.dat", std::move(rows));
            std::filesystem::create_directories(data / "scripts" / "story");
            std::ofstream output(data / "scripts" / "story" / "Name_Probe.lua", std::ios::binary);
            output << script;
            if (!output) throw std::runtime_error("could not write the name probe script fixture");
            output.close();
            eawr::vfs::MountSpec mount; mount.layer_id = "peer-texts-" + std::to_string(peer); mount.data_root = data;
            files.push_back(std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}))));
        }
    }
    PeerTexts(const PeerTexts&) = delete;
    PeerTexts& operator=(const PeerTexts&) = delete;
    ~PeerTexts() { eawr::testing::remove_temp_directory(root); }
    // The same resolver production builds for a peer's lobby backend, over this peer's own mounted files.
    void install(Local& local, std::size_t peer) const {
        for (auto& faction : local.data.factions) faction.text_id = text_id(faction.name);
        local.content.default_player_name = [names = std::make_shared<cp::DefaultPlayerNames>(*files[peer], local.data),
            keep = files[peer]](std::string_view faction) {
            static_cast<void>(keep);
            return names->name(faction);
        };
    }
};
// Real story Lua on one peer: the mounted probe script runs in the production story scheduler (the real Player.Get_Name
// binding) over the players of that peer's AGREED plan, and answers each faction's name as the script saw it.
std::map<std::string, std::string> lua_player_names(const eawr::vfs::Vfs& files, const cp::CampaignSetupPlan& plan,
    const dg::GalacticData& data, const sim::PartitionExecutor& executor) {
    namespace auth = eawr::script::authoritative;
    cp::GalacticStoryPlayers players;
    for (const auto& faction : data.factions) players.factions.push_back(faction.name);
    for (const auto& binding : plan.player_bindings())
        players.players.push_back({binding.player.player_id, binding.faction, "Normal", false, false, binding.display_name});
    eawr::sim::galactic::story::SubPlotDef probe;
    probe.name = "Names.xml"; probe.script = "Name_Probe"; probe.owner = 1;
    const std::vector<eawr::sim::galactic::story::SubPlotDef> subs{probe};
    const auto content = require(cp::GalacticStoryScripts::load(files, subs));
    auth::SessionConfig config;
    config.seed = match_seed; config.galactic_clock = true; config.tick_duration = {1, 30};
    auto scripts = require(cp::create_galactic_story_scheduler(*content, config, true, players));
    std::vector<std::string> notes;
    require(cp::start_galactic_story_scripts(scripts, *content, notes));
    expect(notes.empty(), "the name probe script starts");
    auth::ServiceOptions options; options.time_tick = 1;
    static_cast<void>(require(scripts.service(executor, options)));
    const auto instance = content->find("Names.xml")->instance;
    std::map<std::string, std::string> names;
    for (const auto& faction : data.factions) {
        const auto value = require(scripts.read_global(instance, "Name_" + faction.name));
        const auto* text = value ? std::get_if<std::string>(&value->data) : nullptr;
        names[faction.name] = text ? *text : "<nil>";
    }
    return names;
}
// The campaign identity section exactly as the version-2 build wrote it (transcribed from the encoder at base 06dc6849d, before
// the player-name list): section version 2, no names. A real older save, not a version-3 section with an empty list.
eawr::checkpoint::Section encode_campaign_as_version_two(const eawr::platform::LiveSaveCampaign& campaign) {
    eawr::checkpoint::Section result{static_cast<std::uint16_t>(eawr::checkpoint::SectionId::campaign_identity), 2, false, {}};
    const auto length = [&](std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) result.bytes.push_back(static_cast<std::uint8_t>(value >> (8U * i)));
    };
    for (const auto* text : {&campaign.campaign, &campaign.campaign_set, &campaign.faction, &campaign.difficulty}) {
        length(static_cast<std::uint32_t>(text->size()));
        result.bytes.insert(result.bytes.end(), text->begin(), text->end());
    }
    length(campaign.seat);
    result.bytes.push_back(campaign.multiplayer ? 1 : 0);
    result.bytes.push_back(campaign.custom ? 1 : 0);
    if (campaign.custom) {
        for (const auto value : {campaign.custom->credits, campaign.custom->starting_tech, campaign.custom->maximum_tech}) {
            const auto bits = std::bit_cast<std::uint64_t>(value);
            for (unsigned b = 0; b < 8; ++b) result.bytes.push_back(static_cast<std::uint8_t>(bits >> (b * 8U)));
        }
        result.bytes.push_back(campaign.custom->allow_heroes ? 1 : 0);
    }
    return result;
}

std::string checkpoint_room_resume(unsigned workers, unsigned count, bool relay, bool departed = false, unsigned lobby_failure = 0,
    bool single_player_rules = false, unsigned joiners = 0, const char* room_difficulty = difficulty, bool simultaneous = false,
    unsigned early_failure = 0, bool versus = false, bool version_two_save = false) {
    const unsigned total = count + joiners;
    auto locals = locals_of(total);
    // RGC-126 (version_two_save): the save is a genuine version-2 save and every peer mounts a DIFFERENT real text database.
    std::unique_ptr<PeerTexts> texts;
    if (version_two_save) {
        std::vector<std::string> factions;
        for (const auto& faction : locals[0]->data.factions) factions.push_back(faction.name);
        texts = std::make_unique<PeerTexts>(total, factions);
    }
    for (unsigned peer = 0; peer < total; ++peer) {
        auto& local = locals[peer];
        auto campaign = local->data.campaigns.front();
        campaign.name = "CoopSinglePlayer"; campaign.is_multiplayer = false;
        campaign.starting_active_player = "REBEL";
        local->data.campaigns.push_back(std::move(campaign));
        if (texts) texts->install(*local, peer);
        else local->content.default_player_name = [](std::string_view faction) { return "Resolved " + std::string(faction); };
    }
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), room_difficulty, match_seed, 3, false)), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    // #8956: `versus` makes the second human a side of its own (faction row 2), the room the orders-while-paused rule is about.
    for (unsigned peer = 1; peer < count; ++peer) room.admit(peer, versus && peer == 1 ? 2 : 1, "human" + std::to_string(peer));
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    if (single_player_rules) roster.campaign = "CoopSinglePlayer";
    // A version-2 save stores no player names, so the host that loads it names EVERY saved player from its own text database
    // (the faction's Text_ID): that is the roster the setup transfers and the one the file must restore into.
    if (texts) for (auto& player : roster.players) player.display_name = locals[0]->content.default_player_name(player.faction);
    if (departed) {
        for (auto& seat : roster.seats) if (seat.kind != sim::SeatKind::human) ++seat.seat_id.value;
        roster.seats.insert(roster.seats.begin() + static_cast<std::ptrdiff_t>(count),
            gc::Seat{sim::SeatId{count + 1}, 1, sim::SeatKind::human, count, true, 1});
    }
    // Logical saved IDs deliberately differ from the new room's ephemeral IDs.
    for (auto& seat : roster.seats) seat.seat_id.value += 10;
    for (auto& team : roster.teams) team.lead.value += 10;
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter source_adapter(*source.session, *room.resumed_workers, clock_options);
    constexpr std::uint64_t boundary = 7, horizon = 20;
    if (departed) require(source.session->submit({{0, sim::SeatId{count + 11}, 0}, gc::SeatLeave{}}));
    for (std::uint64_t tick = 0; tick < boundary; ++tick) require(source_adapter.step());
    auto sequences = source.session->producer_sequences();
    std::vector<net::SetupSeat> bindings;
    for (unsigned peer = 0; peer < count; ++peer) {
        const sim::SeatId seat{peer + 11}; sequences[seat] = 100 + peer;
        bindings.push_back({peer, seat, static_cast<sim::tactical::PlayerId>(versus && peer == 1 ? 2 : 1)});
        room.peers[peer].backend->acceptance_final_tick(horizon);
    }
    require(source.session->retain_network_producer_sequences(sequences));
    require(source.session->retain_network_resume_state(source_adapter.checkpoint_network_state()));
    auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())))));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
    description.faction = roster.players.front().faction; description.seat = bindings.front().seat.value;
    for (const auto& player : source.plan->player_bindings())
        description.player_names.emplace_back(player.player.player_id, player.display_name);
    saved.sections.push_back(version_two_save ? encode_campaign_as_version_two(description)
                                              : eawr::platform::save_detail::encode_campaign(description));
    const auto bytes = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    if (version_two_save) {   // RGC-126: the stored file really is a version-2 identity section, with no player names in it
        const auto stored = require(eawr::checkpoint::parse_checkpoint(*bytes));
        const auto section = std::find_if(stored.sections.begin(), stored.sections.end(), [](const auto& row) {
            return row.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::campaign_identity); });
        expect(section != stored.sections.end() && section->version == 2, "the stored save carries a version 2 identity section");
        const auto decoded = require(eawr::platform::save_detail::decode_campaign(stored));
        expect(decoded && decoded->player_names.empty(), "the version 2 identity section carries no player names");
    }
    for (unsigned peer = count; peer < total; ++peer) {
        room.admit(peer, 1, "joiner" + std::to_string(peer));
        // With a departed saved seat in the save (#7876) the joiner takes that seat back instead of joining the faction.
        bindings.push_back({peer, departed ? sim::SeatId{count + 11} : sim::SeatId{0}, 1});
        room.peers[peer].backend->acceptance_final_tick(horizon);
    }
    auto candidate = require(room.peers[0].backend->inspect_checkpoint(*bytes));
    if (version_two_save)   // the host's own inspection of the version-2 file resolves every name from the host's database
        for (const auto& player : candidate.original_roster.players)
            expect(player.display_name == PeerTexts::expected(0, player.faction),
                "inspecting a version 2 save names " + player.faction + " from the host's text database");
    if (!version_two_save) {   // RGC-126: a save with no stored names (an older identity section) takes the HOST's resolved default names in the roster
        // the setup transfers, so no guest resolves one from its own text database.
        auto legacy_description = description; legacy_description.player_names.clear();
        auto legacy = saved; legacy.sections.back() = eawr::platform::save_detail::encode_campaign(legacy_description);
        const auto legacy_bytes = require(eawr::checkpoint::write_checkpoint(legacy));
        const auto legacy_candidate = require(room.peers[0].backend->inspect_checkpoint(legacy_bytes));
        for (const auto& player : legacy_candidate.original_roster.players)
            expect(player.display_name == "Resolved " + player.faction, "an unnamed saved player takes the host's resolved default name");
    }
    if (single_player_rules) {
        expect(room.peers[0].backend->campaigns().size() == 2,
            "the eligible SP campaign is offered in the co-op catalog");
        auto wrong = roster; wrong.campaign = "Multiplayer";
        expect(!room.peers[0].backend->select_checkpoint(room.host().snapshot(), wrong, bindings, bytes, 1),
            "saved SP setup cannot be restored as the MP entry");
    }
    if (!single_player_rules) {
        auto wrong = roster; wrong.campaign = "CoopSinglePlayer";
        expect(!room.peers[0].backend->select_checkpoint(room.host().snapshot(), wrong, bindings, bytes, 1),
            "saved MP setup cannot be restored as the SP entry");
    }
    candidate.original_roster.tick_zero = roster.tick_zero;
    // #6156: this fixture arms no vote service, so its save recorded no vote timeout and the inspected roster carries none.
    expect(candidate.original_roster.vote_timeout_seconds == 0 && roster.vote_timeout_seconds == 15,
        "a save without a vote service recorded no timeout; the room's roster has the data's default");
    candidate.original_roster.vote_timeout_seconds = roster.vote_timeout_seconds;
    expect(candidate.original_roster == roster && candidate.seed == match_seed, "UI inspection recovers original saved roster and seed without new-game placement");
    // #8071: the save records the room's one AI difficulty and the resumed room reads it back, whatever the level was.
    expect(roster.difficulty == room_difficulty && candidate.original_roster.difficulty == room_difficulty,
        "a multiplayer save carries the agreed AI difficulty back into the resumed room");
    expect(candidate.original_roster.players.size() == 4
        && candidate.original_roster.players[2].faction == "UNDERWORLD"
        && candidate.original_roster.players[3].faction == "NEUTRAL"
        && std::any_of(candidate.original_roster.seats.begin(), candidate.original_roster.seats.end(), [](const auto& seat) {
            return seat.player == 3 && seat.kind == sim::SeatKind::ai;
        }), "saved roster retains the non-playable AI and neutral owners");
    if (workers == 1 && !relay && !joiners) {
        auto wrong_seed_room = room.host().snapshot();
        auto wrong_seed_options = require(net::decode_galactic_lobby_game(wrong_seed_room.game));
        ++wrong_seed_options.seed;
        wrong_seed_room.game = require(net::encode_galactic_lobby_game(wrong_seed_options));
        expect(!room.peers[0].backend->prepare_checkpoint(wrong_seed_room, roster, bindings, bytes, 1),
            "a room seed that differs from the saved setup is refused");
        auto missing = bindings; missing.pop_back();
        const auto missing_result = room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, missing, bytes, 1);
        expect(!missing_result && missing_result.error().message.find("missing_human_seat") != std::string::npos, "missing saved human refuses by name");
        auto unknown = bindings; unknown.back().seat = sim::SeatId{9999};
        const auto unknown_result = room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, unknown, bytes, 1);
        expect(!unknown_result && unknown_result.error().message.find("unknown_saved_human_seat") != std::string::npos, "unknown saved seat is refused");
        auto faction = bindings; faction.back().player = bindings.back().player == 2 ? 1 : 2;
        const auto faction_result = room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, faction, bytes, 1);
        expect(!faction_result && faction_result.error().message.find("saved_faction_mismatch") != std::string::npos, "saved faction mismatch is refused");
        auto duplicate = bindings; duplicate.back().seat = duplicate.front().seat;
        const auto duplicate_result = room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, duplicate, bytes, 1);
        expect(!duplicate_result && duplicate_result.error().message.find("duplicate_saved_seat") != std::string::npos, "duplicate saved human refuses by name");
        auto extra = bindings; extra.push_back({count, sim::SeatId{99}, 1});
        const auto extra_result = room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, extra, bytes, 1);
        expect(!extra_result && extra_result.error().message.find("extra_human_seat") != std::string::npos, "extra human refuses by name");
        if (departed) {
            // #8890: a departed seat taken in place of an active saved human no longer refuses: that human's seat is unclaimed and
            // the AI plays it from the load.
            auto inactive = bindings; inactive.back().seat = sim::SeatId{count + 11};
            const auto inactive_result = room.peers[0].backend->prepare_checkpoint(room.host().snapshot(), roster, inactive, bytes, 1);
            expect(static_cast<bool>(inactive_result), "a departed seat taken in place of an active saved human leaves that human's seat to the AI");
        }
    }
    bool selected_by_commit = false;
    // Backend-level cases of a joining human (#7869), taken on copies so the flow below is unchanged: a joiner on a faction the
    // save had no human on takes it from its AI (a second human side), and another joiner takes a third side; two joiners claiming one
    // departed seat are refused.
    if (!relay && !lobby_failure && !single_player_rules && joiners) {
        const auto claim = [&](const std::vector<gc::PlayerId>& factions, const bool one_seat) {
            auto snapshot = room.host().snapshot();
            auto claimed = bindings;
            for (std::size_t index = 0; index < factions.size(); ++index) {
                snapshot.seats[count + index].player = factions[index];
                claimed[count + index].player = factions[index];
                if (one_seat) claimed[count + index].seat = claimed[count].seat;
            }
            return room.peers[0].backend->prepare_checkpoint(snapshot, roster, claimed, bytes, 1);
        };
        if (!departed && joiners == 1) {
            auto taken = require(claim({2}, false));
            const auto& session = *taken.agreement->session;
            const auto seats = session.galaxy().seats();
            const auto& controllers = session.galaxy().seat_control()->control.controllers;
            const auto controller = std::find_if(controllers.begin(), controllers.end(), [](const auto& row) { return row.player == 2; });
            expect(std::any_of(seats.begin(), seats.end(), [](const auto& row) {
                       return row.player == 2 && row.kind == sim::SeatKind::human && row.active && row.human_side_id != 1; })
                && std::none_of(seats.begin(), seats.end(), [](const auto& row) {
                       return row.player == 2 && row.kind == sim::SeatKind::ai && row.active; })
                && controller != controllers.end() && controller->kind == gc::FactionControl::human,
                "a joiner on a faction without humans takes it from its AI, as a second human side");
        }
        if (!departed && joiners == 2) {
            const auto taken = require(claim({2, 3}, false));
            const auto& session = *taken.agreement->session;
            const auto seats = session.galaxy().seats();
            std::set<gc::HumanSideId> sides;
            for (const auto& row : seats) if (row.kind == sim::SeatKind::human && row.active) sides.insert(row.human_side_id);
            expect(sides == std::set<gc::HumanSideId>{1, 2, 3} && session.galaxy().seat_control()->control.teams.size() == 3,
                "two joiners on two AI factions make a second and a third human side");
            expect(std::none_of(seats.begin(), seats.end(), [](const auto& row) {
                       return (row.player == 2 || row.player == 3) && row.kind == sim::SeatKind::ai && row.active; }),
                "both factions' AI stops acting");
            expect(session.state_sha256() == require(claim({2, 3}, false)).agreement->session->state_sha256(),
                "a second restore of the three-sided room gives the same game");
        }
        if (departed && joiners == 2) {
            const auto twice = claim({1, 1}, true);
            expect(!twice, "two joiners claiming one departed seat are refused");
            return "refused";
        }
    }
    if (versus) {
        // AB-45: Apply can capture the admission default just before the guest's first selection arrives.
        using Backend = viewer::GalacticLobbyBackend;
        const auto admitted = room.host().snapshot();
        auto stale = require(room.peers[0].backend->prepare_checkpoint(admitted, roster, bindings, bytes, 1));
        auto choice = admitted.seats.back().selection;
        choice.autofire = false;
        require(room.sessions[1].request(net::LobbyAction::select, admitted.revision, choice));
        room.rounds(3);
        const auto& current = room.host().snapshot();
        expect(current.revision > admitted.revision && !current.seats.back().selection.autofire,
            "the guest changed only its autofire preference after admission");
        expect(!Backend::same_checkpoint_room(admitted, current)
            && Backend::describe_checkpoint_room_change(admitted, current).find("autofire") != std::string::npos,
            "a guest autofire change invalidates the restore and names the reason");
        expect(!room.peers[0].backend->commit_checkpoint(std::move(stale), current),
            "a restore prepared with the temporary guest default cannot commit");
    }
    room.all_ready();
    if (workers == 1 && !relay && !early_failure && !simultaneous) { // those two make their own selection below
        auto prepared = require(room.peers[0].backend->prepare_checkpoint(room.host().snapshot(), roster, bindings, bytes, 1));
        auto display_only = room.host().snapshot();
        display_only.mounted_mods = {3, 1, 0, 0, 0, 0};
        const auto with_mods = require(room.peers[0].backend->prepare_checkpoint(display_only, roster, bindings, bytes, 1));
        expect(with_mods.manifest.offer.setup == prepared.manifest.offer.setup
            && with_mods.manifest.offer.identity.build == prepared.manifest.offer.identity.build
            && with_mods.manifest.offer.identity.content == prepared.manifest.offer.identity.content
            && with_mods.agreement->session->state_sha256() == prepared.agreement->session->state_sha256(),
            "lobby mod descriptions do not affect checkpoint setup, identity or simulation hash");
        expect(!room.peers[0].backend->checkpoint_view(), "preparation does not publish a checkpoint");
        // #7878: a real change (a player leaves, a seat or the settings move) refuses the prepared restore and is named; what a
        // long restore sees without anything real happening (revision, readiness, chat cursor, the host's display-only mod
        // description) does not.
        using Backend = viewer::GalacticLobbyBackend;
        const auto live = room.host().snapshot();
        auto left = live; left.seats.pop_back();
        expect(!room.peers[0].backend->commit_checkpoint(std::move(prepared), left),
            "a room that lost a player refuses an asynchronously prepared checkpoint");
        expect(!room.peers[0].backend->checkpoint_view(), "stale preparation leaves the room unchanged");
        expect(!Backend::same_checkpoint_room(live, left)
                && Backend::describe_checkpoint_room_change(live, left).find("left the room") != std::string::npos,
            "a leave is named");
        expect(Backend::describe_checkpoint_room_change(left, live).find("joined the room") != std::string::npos, "a join is named");
        auto reseated = live; reseated.seats.back().selection.slot += 1;
        auto reconfigured = live; reconfigured.game.options.push_back(1);
        expect(!Backend::same_checkpoint_room(live, reseated) && !Backend::describe_checkpoint_room_change(live, reseated).empty()
                && !Backend::same_checkpoint_room(live, reconfigured)
                && Backend::describe_checkpoint_room_change(live, reconfigured).find("settings") != std::string::npos,
            "a moved seat and changed game settings are real changes");
        auto quiet = live;
        quiet.revision += 7; quiet.chat_sequence += 3; quiet.mounted_mods = {3, 1, 0, 0, 0, 0};
        for (auto& seat : quiet.seats) seat.ready = !seat.ready;
        expect(Backend::same_checkpoint_room(live, quiet) && Backend::describe_checkpoint_room_change(live, quiet).empty(),
            "revision, readiness, chat cursor and mod description are not a room change");
        auto starting = quiet; starting.phase = net::LobbyPhase::starting;
        auto refused_phase = require(room.peers[0].backend->prepare_checkpoint(live, roster, bindings, bytes, 1));
        expect(!room.peers[0].backend->commit_checkpoint(std::move(refused_phase), starting), "a room that is no longer staging refuses the restore");
        // The restore that finishes after only those quiet changes commits; it is this fixture's selection.
        auto finished = require(room.peers[0].backend->prepare_checkpoint(live, roster, bindings, bytes, 1));
        require(room.peers[0].backend->commit_checkpoint(std::move(finished), quiet));
        expect(static_cast<bool>(room.peers[0].backend->checkpoint_view()), "a restore finishing after quiet room changes is selected");
        selected_by_commit = true;
    }
    if (lobby_failure == 2) room.network.fault = [](auto, auto, std::span<const std::uint8_t> frame) {
        eawr::testing::FakeDelivery delivery; delivery.drop = !frame.empty() && frame.front() == net::save_chunk_kind; return delivery;
    };
    if (early_failure && !selected_by_commit && !lobby_failure && !joiners) {
        early_route_failure(room, roster, bindings, bytes, total, early_failure);
        if (early_failure == 2 || early_failure == 5) {
            restore_simultaneously(room, roster, bindings, bytes, total);
            expect(room.peers[0].backend->checkpoint_progress().agreed, "a new Apply after the ended restore agrees");
        }
        return "early-route-failure";
    }
    if (simultaneous && !selected_by_commit && !lobby_failure && !joiners) {
        restore_simultaneously(room, roster, bindings, bytes, total);
        selected_by_commit = true;
    }
    if (!selected_by_commit) require(room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, bindings, bytes, 1));
    if (lobby_failure == 2) {
        room.rounds(3);
        expect(room.peers[1].backend->checkpoint_manifest() && !room.peers[1].backend->checkpoint_progress().restored,
            "failure before private restore retains a pending manifest");
    }
    if (relay) room.network.emulate(eawr::testing::wan_profiles[1]);
    if (lobby_failure != 2) {
        if (!lobby_failure && !room.peers[0].backend->checkpoint_progress().agreed) {
            room.round();
            if (!room.peers[0].backend->checkpoint_settled())
                for (const auto& seat : room.host().snapshot().seats) expect(seat.ready == (seat.peer == 0), "choosing a saved game withdraws every guest's acceptance until all have restored it");
        }
        frames_until(room, [&] { return room.peers[0].backend->checkpoint_progress().agreed; });
        expect(room.peers[0].backend->checkpoint_progress().agreed, "all restored proofs agree before Start");
    }
    if (lobby_failure) {
        if (lobby_failure == 3) {
            require(room.host().kick(2, room.revision())); room.drop_last();
            const auto survived = room.sessions[1].pump(++room.network.round);
            expect(static_cast<bool>(survived), "saved-seat refusal preserves surviving guest staging room");
            expect(room.sessions[1].snapshot().seats.size() == 2, "survivor accepts reduced authoritative roster");
            room.rounds(3);
            for (unsigned peer = 0; peer < room.sessions.size(); ++peer) {
                const auto progress = room.peers[peer].backend->checkpoint_progress();
                expect(progress.refusal && progress.refusal->message.find("missing_human_seat") != std::string::npos,
                    "missing saved human is a named refusal on every survivor");
            }
            const auto started = room.host().start(room.revision());
            expect(!started && started.error().message.find("missing_human_seat") != std::string::npos,
                "incomplete saved mapping cannot activate setup");
        } else {
            Bytes cancel{net::save_cancel_kind, 1,0,0,0,0,0,0,0, 14,0,0,0};
            const std::string reason = "peer_cancelled"; cancel.insert(cancel.end(), reason.begin(), reason.end());
            require(room.transports[1]->send(0, cancel)); room.rounds(3);
            expect(room.peers[0].backend->checkpoint_progress().refusal.has_value(), "host receives peer cancellation");
        }
        require(room.sessions[1].chat("still in the staging room")); room.rounds(3);
        expect(!room.host().chat_history().empty(), "chat remains usable after saved-seat/transfer refusal");
        room.peers[0].backend->clear_checkpoint(); room.network.fault = {}; room.rounds(3);
        for (unsigned peer = 0; peer < room.sessions.size(); ++peer) {
            expect(!room.peers[peer].backend->checkpoint_manifest() && room.peers[peer].backend->initial_tick() == 0,
                "explicit New Campaign clears even an already-refused transfer on every peer");
            expect(room.sessions[peer].snapshot().phase == net::LobbyPhase::staging && !room.sessions[peer].setup_phase(),
                "refusal never partially activates a setup");
        }
        room.commit();
        for (auto& session : room.sessions) {
            auto launch = require(session.take_result());
            expect(launch.setup().adapter().completed_tick() == 0, "ordinary new-game launch succeeds after refused checkpoint is cleared");
        }
        return "cleared";
    }
    // Owner order 2026-12-24: once every player has restored the save nobody has to accept it.
    room.round();
    for (const auto& seat : room.host().snapshot().seats) expect(seat.ready, "a save every player restored needs no acceptance");
    for (unsigned peer = 0; peer < total; ++peer) {
        expect(room.peers[peer].backend->initial_tick() == boundary, "every peer restored completed N");
        expect(room.peers[peer].backend->producer_sequences() == sequences, "logical producer continuation agrees");
    }
    // WAN delivery needs more than the fixture's three-round readiness helper.
    room.round(2000);
    room.rounds(300);
    for (const auto& session : room.sessions) for (const auto& seat : session.snapshot().seats) expect(seat.ready, "every player sees the restored room as ready");
    require(room.host().start(room.revision())); room.rounds(300);
    for (unsigned peer = 1; peer < total; ++peer) require(room.sessions[peer].accept_setup());
    for (unsigned round = 0; round < 1000 && !std::all_of(room.sessions.begin(), room.sessions.end(),
        [](const auto& session) { return session.result_ready(); }); ++round) room.round();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    if (joiners) {
        const auto agreed = room.peers[0].agreement()->session->state_sha256();
        const auto& offered = results[0].setup().offer().seats;
        for (unsigned peer = 0; peer < total; ++peer) {
            expect(room.peers[peer].agreement()->session->state_sha256() == agreed
                && results[peer].setup().adapter().completed_tick() == boundary, "every peer, the joiners included, restores the same amended game");
            expect(room.peers[peer].agreement()->session->galaxy().setup().seed == match_seed
                && results[peer].setup().offer().seed == match_seed, "#10153 every peer, late joiners included, gets the stored seed");
            expect(results[peer].setup().offer().seats == offered, "every peer holds the same seat bindings");
        }
        for (unsigned extra = count; extra < total; ++extra) {
            const auto& seats = room.peers[0].agreement()->session->galaxy().seats();
            const auto found = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == offered[extra].seat; });
            expect(offered[extra].seat.value > 0 && found != seats.end() && found->kind == sim::SeatKind::human && found->active
                && found->player == 1 && found->human_side_id == 1, "a joining human is a seat of the saved faction, its id derived from the saved table");
        }
        std::vector<sim::SeatId> keys;
        for (unsigned peer = 0; peer < total; ++peer) {
            const auto key = require(results[peer].setup().session().submit([](auto stamp) {
                return net::encode_galactic_input(stamp, gc::PauseGalaxy{});
            }));
            keys.push_back(key.seat);
        }
        for (unsigned round = 0; round < 2000; ++round) {
            ++room.network.round;
            for (auto& result : results) require(result.setup().session().pump(room.network.round));
        }
        for (unsigned peer = 0; peer < total; ++peer)
            expect(room.peers[peer].agreement()->session->state_sha256() == room.peers[0].agreement()->session->state_sha256()
                && keys[peer] == offered[peer].seat, "every seat, joiners included, commands the same continued game");
        return room.peers[0].agreement()->session->state_sha256();
    }
    for (unsigned peer = 0; peer < count; ++peer) {
        expect(results[peer].setup().adapter().completed_tick() == boundary, "setup hash barrier never steps restored owner");
        if (versus) expect(room.peers[peer].agreement()->session->manual_ability_players() == std::vector<gc::PlayerId>{2},
            "the re-prepared campaign starts only the guest's new units on manual on both peers");
        expect(room.peers[peer].agreement()->session->state_sha256() == source.session->state_sha256()
            && results[peer].setup().adapter().state_hash() == source_adapter.state_hash(), "restored N equals the source state and limited clock");
        expect(results[peer].setup().offer().seats == bindings, "authenticated peers retain assigned saved logical seats");
        expect(room.peers[peer].agreement()->session->galaxy().setup().seed == match_seed
            && results[peer].setup().offer().seed == match_seed, "#10153 the transferred save keeps the stored seed on every peer");
        {   // #8956: a save made by a new room restores with orders allowed while paused (the rule it was played with)
            const auto agreement = room.peers[peer].agreement();
            expect(agreement && agreement->plan, "the restored peer has its agreed plan");
            if (agreement && agreement->plan) {
                const auto& control = agreement->plan->galaxy().fleet_control;
                expect(control && control->pause == gc::PausePolicy::admit_all(), "a save made by a new room restores with orders allowed while paused");
                expect(!versus || roster.teams.size() == 2, "the versus run is a room of two human sides");
            }
        }
    }
    if (texts) {   // RGC-126: the guests restored the HOST's resolved names; their own, different, text databases never entered
        const sim::InlineExecutor lua_executor;
        std::vector<std::map<std::string, std::string>> seen;
        for (unsigned peer = 0; peer < count; ++peer) {
            const auto agreement = room.peers[peer].agreement();
            expect(agreement && agreement->plan, "the restored peer has its agreed plan");
            if (!agreement || !agreement->plan) continue;
            std::map<std::string, std::string> stored;
            for (const auto& binding : agreement->plan->player_bindings()) {
                stored[binding.faction] = binding.display_name;
                expect(binding.display_name == PeerTexts::expected(0, binding.faction),
                    "peer " + std::to_string(peer) + " restored the host's resolution of " + binding.faction);
                expect(peer == 0 || binding.display_name != PeerTexts::expected(peer, binding.faction),
                    "the guest's own text database for " + binding.faction + " never reaches the restored player");
            }
            seen.push_back(lua_player_names(*texts->files[peer], *agreement->plan, locals[peer]->data, lua_executor));
            expect(seen.back() == stored && stored.size() == 4, "Player.Get_Name in real Lua returns the restored stored names on peer "
                + std::to_string(peer));
        }
        expect(seen.size() == count && std::all_of(seen.begin(), seen.end(), [&](const auto& row) { return row == seen.front(); }),
            "every restored peer's Lua sees identical player names");
    }
    std::vector<net::SeatInput> source_inputs;
    for (unsigned peer = 0; peer < count; ++peer) {
        const auto admission_tick = std::max(results[peer].setup().session().next_seal(), boundary + 3);
        const auto key = require(results[peer].setup().session().submit([](auto stamp) {
            return net::encode_galactic_input(stamp, gc::PauseGalaxy{});
        }));
        expect(key.sequence == sequences.at(bindings[peer].seat) + 1 && key.tick == admission_tick,
            "actual resumed campaign command follows saved inclusive maximum at the preserved lead");
        source_inputs.push_back({key, require(net::encode_galactic_input(key, gc::PauseGalaxy{}))});
    }
    for (unsigned round = 0; round < 2000; ++round) {
        ++room.network.round;
        for (auto& result : results) require(result.setup().session().pump(room.network.round));
    }
    std::sort(source_inputs.begin(), source_inputs.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
    for (std::uint64_t tick = boundary; tick < horizon; ++tick) {
        std::vector<net::SeatInput> inputs;
        for (const auto& input : source_inputs) if (input.key.tick == tick) inputs.push_back(input);
        require(source_adapter.install(inputs));
        require(source_adapter.step());
    }
    for (std::size_t peer = 0; peer < room.peers.size(); ++peer)
        expect(room.peers[peer].agreement()->session->completed_tick() == horizon
            && room.peers[peer].agreement()->session->state_sha256() == source.session->state_sha256()
            && results[peer].setup().adapter().state_hash() == source_adapter.state_hash(), "continued N+k equals uninterrupted campaign and limited clock");
    return source.session->state_sha256();
}


// #8913: one row of the save/load matrix. `seats` people play a campaign, the host's save of it is loaded by the same people in a
// real room (transfer, restore, Start), and the loaded game must run on exactly as the game that never stopped. The third faction
// is always the AI's; `split` says how the people share the two playable ones.
enum class MatrixSplit { even, coop, one_against_the_rest };
enum class MatrixPoint { first_tick, unit_in_production, research_in_production };
std::string save_matrix_row(const unsigned workers, const unsigned seats, const MatrixSplit split, const MatrixPoint point) {
    const std::string label = "save matrix seats=" + std::to_string(seats) + " split=" + std::to_string(static_cast<int>(split))
        + " point=" + std::to_string(static_cast<int>(point)) + " workers=" + std::to_string(workers) + ": ";
    const auto faction = [&](const unsigned peer) -> gc::PlayerId {
        if (peer == 0 || split == MatrixSplit::coop) return 1;
        return split == MatrixSplit::one_against_the_rest || peer % 2U == 1U ? 2 : 1;
    };
    auto locals = locals_of(seats);
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false)), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    for (unsigned peer = 1; peer < seats; ++peer) room.admit(peer, faction(peer), "human" + std::to_string(peer));
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto agreed = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));

    // The fixture's campaign has no shipyard. The rows with a queue give its one planet two offers; a save carries its own setup,
    // so every peer restores them from the file.
    constexpr gc::TypeId unit = 1, research = 2;
    auto setup = agreed.plan->galaxy();
    const auto planet = setup.planets.front().id;
    if (point != MatrixPoint::first_tick) {
        setup.planets.front().owner = 1;
        setup.player_economy.emplace(); setup.production.emplace(); setup.production->maximum_human_queue = 5;
        setup.fiscal.emplace(); setup.fiscal->credit_cap_per_planet = whole(5000); setup.fiscal->planets.push_back({planet, whole(10)});
        if (!setup.fleet_control) setup.fleet_control.emplace();
        if (setup.fleet_control->types.empty()) setup.fleet_control->types = {{unit, false, true, false}, {research, false, true, false}};
        for (const auto& player : setup.players) {
            setup.player_economy->players.push_back({player.player_id, whole(1000), whole(5000), 2, 5});
            const bool human = std::any_of(setup.seats.begin(), setup.seats.end(), [&](const auto& seat) {
                return seat.player == player.player_id && seat.kind == sim::SeatKind::human; });
            setup.fiscal->players.push_back({player.player_id, human, whole(1)});
            gc::ProductionPlayer row; row.player = player.player_id; row.human = row.uses_population_cap = human; row.pay_as_you_go = !human;
            row.population_capacity = whole(100);
            setup.production->players.push_back(row);
        }
        gc::PlanetProduction yard; yard.planet = planet; yard.target_owner = 1; yard.enabled = true; yard.surface_accessible = true;
        yard.starbase_owner = 1; yard.space_level = 1; yard.maximum_space_level = 5; yard.space_slots = 3;
        gc::ProductionOffer ship; ship.type = unit; ship.domain = gc::ProductionDomain::space; ship.price = ship.authored_price = whole(100); ship.tech = 2;
        ship.seconds = whole(20); ship.affiliated = true; ship.direct_build_allowed = true;
        auto study = ship; study.type = research; study.kind = gc::ProductionKind::technology; study.target_tech = 3; study.price = study.authored_price = whole(300);
        yard.offers = {ship, study};
        setup.production->planets.push_back(yard);
    }
    auto source = std::make_shared<cp::GameSession>(require(cp::GameSession::create(setup)));
    net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter source_adapter(*source, *room.resumed_workers, clock_options);
    const auto queued = [planet](const cp::GameSession& game) {
        std::vector<gc::ProductionEntry> rows;
        const auto world = game.galaxy().snapshot();
        if (const auto& production = world->production())
            for (const auto& row : production->planets) if (row.planet == planet)
                for (const auto& queue : row.queues) rows.insert(rows.end(), queue.begin(), queue.end());
        return rows;
    };
    const gc::ProductionCommand buy{planet, point == MatrixPoint::research_in_production ? research : unit,
        gc::ProductionAction::buy, gc::ProductionDomain::space, 0, {}};
    const bool ordered = point != MatrixPoint::first_tick;
    const std::uint64_t boundary = ordered ? 7 : 1, horizon = boundary + 20;
    if (ordered) require(source->submit({{1, roster.seats.front().seat_id, 1}, buy}));
    for (std::uint64_t tick = 0; tick < boundary; ++tick) require(source_adapter.step());
    const auto in_production = queued(*source);
    expect(in_production.size() == (ordered ? 1U : 0U) && (!ordered || in_production.front().type == buy.type),
        label + "the game is saved with the order in its queue");

    auto sequences = source->producer_sequences();
    std::vector<net::SetupSeat> bindings;
    for (unsigned peer = 0; peer < seats; ++peer) {
        bindings.push_back({peer, room.host().snapshot().seats[peer].seat, faction(peer)});
        sequences[bindings.back().seat] = 100 + peer;
        room.peers[peer].backend->acceptance_final_tick(horizon);
    }
    require(source->retain_network_producer_sequences(sequences));
    require(source->retain_network_resume_state(source_adapter.checkpoint_network_state()));
    auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(*source,
        eawr::checkpoint::game_identities(setup)))));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
    description.faction = roster.players.front().faction; description.seat = bindings.front().seat.value;
    for (const auto& player : agreed.plan->player_bindings()) description.player_names.emplace_back(player.player.player_id, player.display_name);
    saved.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
    const auto bytes = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));

    const auto candidate = require(room.peers[0].backend->inspect_checkpoint(*bytes));
    expect(candidate.saved.completed_tick == boundary, label + "the save's frontier is read back");
    require(room.peers[0].backend->select_checkpoint(room.host().snapshot(), candidate.original_roster, bindings, bytes, 1));
    frames_until(room, [&] { return room.peers[0].backend->checkpoint_progress().agreed; });
    const auto progress = room.peers[0].backend->checkpoint_progress();
    expect(progress.agreed, label + "every seat restores the save" + (progress.refusal ? ": " + progress.refusal->message : std::string{}));
    room.all_ready();
    require(room.host().start(room.revision())); room.rounds(3);
    for (unsigned peer = 1; peer < seats; ++peer) require(room.sessions[peer].accept_setup());
    for (unsigned round = 0; round < 1000 && !std::all_of(room.sessions.begin(), room.sessions.end(),
        [](const auto& session) { return session.result_ready(); }); ++round) room.round();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    for (unsigned peer = 0; peer < seats; ++peer) {
        const auto& game = *room.peers[peer].agreement()->session;
        expect(game.completed_tick() == boundary && game.state_sha256() == source->state_sha256()
            && results[peer].setup().adapter().state_hash() == source_adapter.state_hash(), label + "every peer restores the saved state");
        expect(queued(game) == in_production, label + "the production queue is restored entry for entry");
        expect(results[peer].setup().offer().seats == bindings, label + "every player keeps the saved seat");
    }

    // Everyone gives one order in the loaded game; the uninterrupted game gets the same ones.
    std::vector<net::SeatInput> orders;
    for (unsigned peer = 0; peer < seats; ++peer) {
        Bytes payload;
        const auto key = require(results[peer].setup().session().submit([&](auto stamp) {
            auto encoded = ordered ? net::encode_galactic_input(stamp, buy) : net::encode_galactic_input(stamp, gc::PauseGalaxy{});
            if (encoded) payload = encoded.value();
            return encoded;
        }));
        orders.push_back({key, payload});
    }
    for (unsigned round = 0; round < 2000 && !std::all_of(room.peers.begin(), room.peers.end(),
        [&](const auto& peer) { return peer.agreement()->session->completed_tick() == horizon; }); ++round) {
        ++room.network.round;
        for (auto& result : results) require(result.setup().session().pump(room.network.round));
    }
    std::sort(orders.begin(), orders.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
    for (std::uint64_t tick = boundary; tick < horizon; ++tick) {
        std::vector<net::SeatInput> inputs;
        for (const auto& order : orders) if (order.key.tick == tick) inputs.push_back(order);
        require(source_adapter.install(inputs));
        require(source_adapter.step());
    }
    if (ordered) expect(queued(*source).size() > in_production.size(), label + "the orders given after the load are accepted");
    for (unsigned peer = 0; peer < seats; ++peer)
        expect(room.peers[peer].agreement()->session->completed_tick() == horizon
            && room.peers[peer].agreement()->session->state_sha256() == source->state_sha256()
            && results[peer].setup().adapter().state_hash() == source_adapter.state_hash(),
            label + "the loaded game runs on as the game that never stopped");
    return source->state_sha256();
}
void save_matrix() {
    unsigned rows = 0;
    for (const auto seats : {4U, 6U, 8U})
        for (const auto split : {MatrixSplit::even, MatrixSplit::coop, MatrixSplit::one_against_the_rest})
            for (const auto point : {MatrixPoint::first_tick, MatrixPoint::unit_in_production, MatrixPoint::research_in_production}) {
                std::string agreed;
                for (const auto workers : {1U, 2U, 4U, 8U}) {
                    const auto hash = save_matrix_row(workers, seats, split, point);
                    if (agreed.empty()) agreed = hash;
                    expect(hash == agreed, "save matrix: equal across worker counts");
                    ++rows;
                }
            }
    std::cout << "save matrix rows passed: " << rows << '\n';
}

// #8890: a 3-human save (peer 2 alone on a second faction) is loaded by two players. The vacant seat leaves at the load barrier
// (a recorded SeatLeave) and the AI plays its faction; both peers agree on the hash, whatever the worker count.
std::string checkpoint_room_fewer_humans(unsigned workers) {
    constexpr unsigned count = 3, present = 2;
    auto locals = locals_of(count);
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false)), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    room.admit(1, 1, "human1");
    room.admit(2, 2, "human2");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    for (auto& seat : roster.seats) seat.seat_id.value += 10;
    for (auto& team : roster.teams) team.lead.value += 10;
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter source_adapter(*source.session, *room.resumed_workers, clock_options);
    constexpr std::uint64_t boundary = 7, horizon = 20;
    for (std::uint64_t tick = 0; tick < boundary; ++tick) require(source_adapter.step());
    auto sequences = source.session->producer_sequences();
    std::vector<net::SetupSeat> bindings;
    for (unsigned peer = 0; peer < count; ++peer) {
        const sim::SeatId seat{peer + 11}; sequences[seat] = 100 + peer;
        bindings.push_back({peer, seat, peer == 2 ? gc::PlayerId{2} : gc::PlayerId{1}});
        room.peers[peer].backend->acceptance_final_tick(horizon);
    }
    require(source.session->retain_network_producer_sequences(sequences));
    require(source.session->retain_network_resume_state(source_adapter.checkpoint_network_state()));
    auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())))));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
    description.faction = roster.players.front().faction; description.seat = bindings.front().seat.value;
    for (const auto& player : source.plan->player_bindings())
        description.player_names.emplace_back(player.player.player_id, player.display_name);
    saved.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
    const auto bytes = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    // The third player is not in the room when the save is loaded.
    require(room.host().kick(2, room.revision())); room.drop_last();
    room.rounds(3);
    bindings.pop_back();
    expect(room.host().snapshot().seats.size() == present, "two players are in the room");
    expect(!room.peers[0].backend->prepare_checkpoint(room.host().snapshot(), roster, {bindings.front()}, bytes, 1),
        "bindings that do not cover the room are refused");
    auto prepared = require(room.peers[0].backend->prepare_checkpoint(room.host().snapshot(), roster, bindings, bytes, 1));
    {
        const auto& session = *prepared.agreement->session;
        const auto seats = session.galaxy().seats();
        expect(std::any_of(seats.begin(), seats.end(), [](const auto& row) { return row.seat_id.value == 13 && row.kind == sim::SeatKind::human && !row.active; }),
            "the unclaimed saved human seat has left");
        expect(std::any_of(seats.begin(), seats.end(), [](const auto& row) { return row.seat_id.value == 11 && row.active; }),
            "the claimed saved human seat stays active");
        const auto& controllers = session.galaxy().seat_control()->control.controllers;
        const auto controller = std::find_if(controllers.begin(), controllers.end(), [](const auto& row) { return row.player == 2; });
        expect(controller != controllers.end() && controller->kind == gc::FactionControl::ai, "the vacant faction is played by the AI controller");
    }
    room.all_ready();
    require(room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, bindings, bytes, 1));
    frames_until(room, [&] { return room.peers[0].backend->checkpoint_progress().agreed; });
    expect(room.peers[0].backend->checkpoint_progress().agreed, "both players restored the save and agree before Start");
    room.round(2000);
    for (auto& session : room.sessions) require(session.request(net::LobbyAction::ready, room.revision()));
    room.rounds(300);
    require(room.host().start(room.revision())); room.rounds(300);
    require(room.sessions[1].accept_setup());
    for (unsigned round = 0; round < 1000 && !std::all_of(room.sessions.begin(), room.sessions.end(),
        [](const auto& session) { return session.result_ready(); }); ++round) room.round();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    for (unsigned peer = 0; peer < present; ++peer) {
        expect(room.peers[peer].agreement()->session->state_sha256() == room.peers[0].agreement()->session->state_sha256()
            && results[peer].setup().adapter().completed_tick() == boundary && results[peer].setup().offer().seats == bindings,
            "both players hold the same amended game and the same seat bindings");
        const auto seats = room.peers[peer].agreement()->session->galaxy().seats();
        expect(std::any_of(seats.begin(), seats.end(), [](const auto& row) { return row.seat_id.value == 13 && !row.active; }), "seat 13 left on every peer");
    }
    for (unsigned peer = 0; peer < present; ++peer)
        require(results[peer].setup().session().submit([](auto stamp) { return net::encode_galactic_input(stamp, gc::PauseGalaxy{}); }));
    for (unsigned round = 0; round < 2000; ++round) {
        ++room.network.round;
        for (auto& result : results) require(result.setup().session().pump(room.network.round));
    }
    for (unsigned peer = 0; peer < present; ++peer)
        expect(room.peers[peer].agreement()->session->state_sha256() == room.peers[0].agreement()->session->state_sha256(),
            "the continued game stays equal on both players");
    // The recorded SeatLeave prologue round-trips through a save of the restored game: the tail row is written, read back and
    // replayed, and the loaded game holds the same state.
    {
        auto& live = *prepared.agreement->session;
        auto again = require(eawr::checkpoint::save_game_checkpoint(live, eawr::checkpoint::game_identities(live.galaxy().setup())));
        eawr::checkpoint::GameLoadOptions load; load.script_requirement = cp::ScriptRequirement::none;
        const sim::InlineExecutor executor;
        auto reloaded = require(eawr::checkpoint::load_game_checkpoint(again, eawr::checkpoint::game_identities(live.galaxy().setup()), load, executor));
        expect(reloaded.session.state_sha256() == live.state_sha256() && reloaded.session.completed_tick() == live.completed_tick(),
            "a save of the restored game reloads to the same state with the leave prologue replayed");
        const auto seats = reloaded.session.galaxy().seats();
        expect(std::any_of(seats.begin(), seats.end(), [](const auto& row) { return row.seat_id.value == 13 && !row.active; }),
            "the reloaded game still has seat 13 departed");
    }
    return room.peers[0].agreement()->session->state_sha256();
}

// #12287: a third player joins a loaded save on `joined_faction` (1: the two saved humans play it, 2: the AI played it) and the game is
// saved again. That save, and one more made after it, load with all three in their own seats, through the host's check and through a
// real room. The joiner's seat is only in the save's own table; a seat neither table has and a seat of another faction are refused.
std::string checkpoint_room_joined_player_returns(const unsigned workers, const gc::PlayerId joined_faction) {
    constexpr unsigned saved_humans = 2, total = 3;
    constexpr std::uint64_t boundary = 7, played = 5, horizon = 30;
    const std::string label = "joined player returns, faction " + std::to_string(joined_faction) + ": ";
    auto locals = locals_of(total);
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false)), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    room.admit(1, 1, "human1");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    for (auto& seat : roster.seats) seat.seat_id.value += 10;
    for (auto& team : roster.teams) team.lead.value += 10;
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    const auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    std::vector<net::SetupSeat> bindings{{0, sim::SeatId{11}, 1}, {1, sim::SeatId{12}, 1}};
    // Plays on for `ticks` and saves as the host does.
    const auto play_and_save = [&](cp::GameSession& game, const cp::CampaignSetupPlan& plan, const std::uint64_t ticks) {
        net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
        net::GalacticSessionAdapter adapter(game, *room.resumed_workers, clock_options);
        for (std::uint64_t tick = 0; tick < ticks; ++tick) require(adapter.step());
        auto sequences = game.producer_sequences();
        for (const auto& binding : bindings) sequences[binding.seat] = 100 + binding.peer;
        require(game.retain_network_producer_sequences(sequences));
        require(game.retain_network_resume_state(adapter.checkpoint_network_state()));
        auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(game,
            eawr::checkpoint::game_identities(game.galaxy().setup())))));
        eawr::platform::LiveSaveCampaign description;
        description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
        description.faction = roster.players.front().faction; description.seat = bindings.front().seat.value;
        for (const auto& player : plan.player_bindings())
            description.player_names.emplace_back(player.player.player_id, player.display_name);
        saved.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
        return std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    };
    const auto first_save = play_and_save(*source.session, *source.plan, boundary);

    room.admit(2, joined_faction, "joiner");
    for (auto& peer : room.peers) peer.backend->acceptance_final_tick(horizon);
    const auto& host = *room.peers[0].backend;
    const auto prepare = [&](const std::vector<net::SetupSeat>& claimed, const std::shared_ptr<const Bytes>& bytes) {
        return host.prepare_checkpoint(room.host().snapshot(), roster, claimed, bytes, 1);
    };
    bindings.push_back({2, sim::SeatId{0}, joined_faction});
    const auto joined = require(prepare(bindings, first_save));
    bindings.back().seat = joined.manifest.offer.seats.at(saved_humans).seat;
    const auto joiner = bindings.back().seat;
    expect(joiner.value != 0 && std::none_of(roster.seats.begin(), roster.seats.end(), [&](const auto& row) { return row.seat_id == joiner; }),
        label + "the joiner's seat is not a seat of the campaign's start");
    const auto second_save = play_and_save(*joined.agreement->session, *joined.agreement->plan, played);

    const auto holds_joiner = [&](std::span<const gc::Seat> seats) {
        return std::any_of(seats.begin(), seats.end(), [&](const auto& row) {
            return row.seat_id == joiner && row.kind == sim::SeatKind::human && row.active && row.player == joined_faction; });
    };
    const auto candidate = require(host.inspect_checkpoint(*second_save));
    expect(candidate.original_roster.seats == roster.seats && holds_joiner(candidate.saved.seats),
        label + "only the save's own seat table has the joiner");
    const auto refused = [&](const std::vector<net::SetupSeat>& claimed, const std::string_view reason, const std::string& what) {
        const auto result = prepare(claimed, second_save);
        expect(!result && result.error().message.find(reason) != std::string::npos, label + what);
    };
    auto unknown = bindings; unknown.back().seat = sim::SeatId{joiner.value + 1};
    refused(unknown, "unknown_saved_human_seat", "a seat that neither table has is refused");
    auto other_faction = bindings; other_faction.back().player = joined_faction == 1 ? 2 : 1;
    refused(other_faction, "saved_faction_mismatch", "the joiner's seat on another faction is refused");
    auto issuer = bindings;
    issuer.back().seat = std::find_if(roster.seats.begin(), roster.seats.end(), [](const auto& row) { return row.kind == sim::SeatKind::ai; })->seat_id;
    refused(issuer, "unknown_saved_human_seat", "an AI seat is refused");
    // A restore that fails for its own reason says so: the save's setup matched, so the other rules flavour is not tried in its place.
    auto broken = locals[0]->content;
    unsigned restores = 0;
    broken.restore_session = [&](const cp::CampaignSetupPlan&, std::string_view, std::span<const std::uint8_t>) {
        ++restores;
        eawr::core::Diagnostic error; error.code = "EAWR-TEST-0003"; error.message = "the session did not restore";
        return eawr::core::Result<cp::MpPreparedSession>::failure(error);
    };
    const auto cause = cp::restore_mp_agreement(broken, candidate.original_roster, terms, *second_save, candidate.saved);
    expect(!cause && cause.error().message.find("the session did not restore") != std::string::npos && restores == 1,
        label + "a failed restore names its own cause");

    const auto second = require(prepare(bindings, second_save));
    expect(second.manifest.offer.seats == bindings && second.agreement->session->completed_tick() == boundary + played,
        label + "the second save loads with all three players in their seats");
    expect(second.hash == joined.agreement->session->state_sha256(), label + "the second load is the game that was saved");
    const auto third_save = play_and_save(*second.agreement->session, *second.agreement->plan, played);

    // The save made after that load, in the room: every guest reads the offer, restores the file and checks its own seat.
    room.all_ready();
    require(room.peers[0].backend->select_checkpoint(room.host().snapshot(), roster, bindings, third_save, 1));
    frames_until(room, [&] { return room.peers[0].backend->checkpoint_progress().agreed; });
    expect(room.peers[0].backend->checkpoint_progress().agreed, label + "all three players restored the third save");
    room.round(); room.round(2000); room.rounds(300);
    require(room.host().start(room.revision())); room.rounds(300);
    for (unsigned peer = 1; peer < total; ++peer) require(room.sessions[peer].accept_setup());
    for (unsigned round = 0; round < 1000 && !std::all_of(room.sessions.begin(), room.sessions.end(),
        [](const auto& session) { return session.result_ready(); }); ++round) room.round();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    for (unsigned peer = 0; peer < total; ++peer) {
        const auto& game = *room.peers[peer].agreement()->session;
        expect(results[peer].setup().offer().seats == bindings && holds_joiner(game.galaxy().seats())
            && game.completed_tick() == boundary + 2 * played && game.state_sha256() == second.agreement->session->state_sha256(),
            label + "every peer starts the saved game with the same three seats");
    }
    for (unsigned peer = 0; peer < total; ++peer) {
        const auto key = require(results[peer].setup().session().submit([](auto stamp) { return net::encode_galactic_input(stamp, gc::PauseGalaxy{}); }));
        expect(key.seat == bindings[peer].seat, label + "every player commands from their own seat");
    }
    for (unsigned round = 0; round < 2000; ++round) {
        ++room.network.round;
        for (auto& result : results) require(result.setup().session().pump(room.network.round));
    }
    const auto end = room.peers[0].agreement()->session->state_sha256();
    for (unsigned peer = 0; peer < total; ++peer)
        expect(room.peers[peer].agreement()->session->completed_tick() == horizon && room.peers[peer].agreement()->session->state_sha256() == end,
            label + "the continued game is equal on every peer");
    return end;
}

// #9796: a 3-human save carries who held each seat (the seating record). The same players, different players, fewer and more players
// all load: the returning players are seated on their own saved seats whatever the room's order, the vacant seats are played by the
// AI, strangers take the free seats and a surplus player joins; nothing is refused. A save made before the record (no section)
// seats by order exactly as before. Returns the state hash of the fewer-and-reordered case (equal on every worker count).
std::string saved_seating_resume(unsigned workers) {
    constexpr unsigned count = 3;
    auto locals = locals_of(count);
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, false)), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    room.admit(1, 1, "human2");
    room.admit(2, 2, "human3");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    for (auto& seat : roster.seats) seat.seat_id.value += 10;
    for (auto& team : roster.teams) team.lead.value += 10;
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter source_adapter(*source.session, *room.resumed_workers, clock_options);
    constexpr std::uint64_t boundary = 7;
    for (std::uint64_t tick = 0; tick < boundary; ++tick) require(source_adapter.step());
    auto sequences = source.session->producer_sequences();
    std::vector<net::SetupSeat> same;
    for (unsigned peer = 0; peer < count; ++peer) {
        const sim::SeatId seat{peer + 11}; sequences[seat] = 100 + peer;
        same.push_back({peer, seat, peer == 2 ? gc::PlayerId{2} : gc::PlayerId{1}});
    }
    require(source.session->retain_network_producer_sequences(sequences));
    require(source.session->retain_network_resume_state(source_adapter.checkpoint_network_state()));
    auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())))));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
    description.faction = roster.players.front().faction; description.seat = same.front().seat.value;
    saved.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
    const auto without_record = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    const std::vector<eawr::checkpoint::SeatName> record{{sim::SeatId{11}, "human1"}, {sim::SeatId{12}, "human2"}, {sim::SeatId{13}, "human3"}};
    saved.sections.push_back(eawr::checkpoint::encode_seating_record(record));
    const auto with_record = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    // (e) a save written before the record has none, loads, and (a) the new one reads back its seating.
    const auto old_candidate = require(room.peers[0].backend->inspect_checkpoint(*without_record));
    const auto new_candidate = require(room.peers[0].backend->inspect_checkpoint(*with_record));
    expect(old_candidate.saved.seat_names.empty() && new_candidate.saved.seat_names == record,
        "the seating record is read from the save; a save made before it reads as no names");
    expect(old_candidate.saved.seats == new_candidate.saved.seats && old_candidate.saved.state_digest == new_candidate.saved.state_digest,
        "the record changes nothing of the saved state");
    const auto saved_roster = [&](const auto& candidate) { auto display = candidate.original_roster; display.seats = candidate.saved.seats; return display; };
    const auto joins = eawr::viewer::checkpoint_join_choices(saved_roster(new_candidate), [](const auto&) { return true; });
    eawr::viewer::SavedSeatNames saved_names;
    for (const auto& row : new_candidate.saved.seat_names) saved_names.emplace_back(row.seat, row.name);
    // One room at a time: the lobby snapshot of the three-human room, its seats renamed and reseated to the players present.
    const auto load = [&](const std::vector<std::string>& names, const bool record_known, std::vector<std::uint32_t>& seats_out) {
        auto snapshot = room.host().snapshot();
        auto seats = snapshot.seats; seats.resize(names.size(), snapshot.seats.back());
        std::vector<net::PeerIndex> peers;
        for (std::size_t i = 0; i < names.size(); ++i) {
            seats[i].peer = static_cast<net::PeerIndex>(i); seats[i].selection.name = names[i]; peers.push_back(seats[i].peer);
        }
        auto bindings = eawr::viewer::reconcile_checkpoint_bindings(saved_roster(new_candidate), {}, {}, peers, names,
            record_known ? saved_names : eawr::viewer::SavedSeatNames{});
        bindings = eawr::viewer::normalize_checkpoint_bindings(saved_roster(new_candidate), bindings, names.size(), joins);
        for (std::size_t i = 0; i < names.size(); ++i) {
            seats[i].player = bindings[i].player;
            seats_out.push_back(bindings[i].seat.value);
        }
        snapshot.seats = seats;
        return room.peers[0].backend->prepare_checkpoint(snapshot, roster, bindings, record_known ? with_record : without_record, 1);
    };
    const auto active_humans = [](const auto& prepared) {
        std::set<std::uint32_t> result;
        for (const auto& row : prepared.agreement->session->galaxy().seats())
            if (row.kind == sim::SeatKind::human && row.active) result.insert(row.seat_id.value);
        return result;
    };
    // (a) the same players, in the saved order.
    {
        std::vector<std::uint32_t> seats;
        auto prepared = require(load({"human1", "human2", "human3"}, true, seats));
        expect(seats == std::vector<std::uint32_t>{11, 12, 13} && active_humans(prepared) == std::set<std::uint32_t>{11, 12, 13},
            "the same players sit on their own saved seats");
    }
    // The same players, joining in another order: the record seats each on their own seat, not by place in the room.
    {
        std::vector<std::uint32_t> seats;
        auto prepared = require(load({"human3", "human1", "human2"}, true, seats));
        expect(seats == std::vector<std::uint32_t>{13, 11, 12} && active_humans(prepared) == std::set<std::uint32_t>{11, 12, 13},
            "returning players are seated on their own saved seats whatever the order of the room");
        std::vector<std::uint32_t> by_order;
        auto old_way = require(load({"human3", "human1", "human2"}, false, by_order));
        expect(by_order == std::vector<std::uint32_t>{11, 12, 13} && active_humans(old_way) == std::set<std::uint32_t>{11, 12, 13},
            "a save without the record seats by order exactly as before (e)");
    }
    // (b) different players.
    {
        std::vector<std::uint32_t> seats;
        auto prepared = require(load({"alice", "bob", "carol"}, true, seats));
        expect(seats == std::vector<std::uint32_t>{11, 12, 13} && active_humans(prepared).size() == 3, "different players take the saved seats in order");
    }
    // (c) fewer players, one returning in another place: the vacant seat is played by the AI.
    std::string hash;
    {
        std::vector<std::uint32_t> seats;
        auto prepared = require(load({"human3", "human1"}, true, seats));
        expect(seats == std::vector<std::uint32_t>{13, 11} && active_humans(prepared) == std::set<std::uint32_t>{11, 13},
            "fewer players: the two present hold their own seats and the vacant seat is left to the AI");
        hash = prepared.agreement->session->state_sha256();
        std::vector<std::uint32_t> alone;
        auto host_only = require(load({"stranger"}, true, alone));
        expect(alone == std::vector<std::uint32_t>{11} && active_humans(host_only) == std::set<std::uint32_t>{11}, "one stranger alone loads the save");
    }
    // (d) more players than saved: the saved three keep their seats, the fourth joins a held faction.
    {
        std::vector<std::uint32_t> seats;
        auto prepared = require(load({"newcomer", "human2", "human3", "human1"}, true, seats));
        expect(seats[1] == 12 && seats[2] == 13 && seats[3] == 11 && seats[0] == 0 && active_humans(prepared).size() == 4,
            "more players: every returning player holds their seat and the newcomer joins");
    }
    return hash;
}

// #9794: five saved players (3 + 2 on two sides) come back in every order. Each takes their own saved seat, every seat opens the galaxy
// on the table the lobby checked (#9637), and a save made before the seating record loads by order without a refusal. A sixth player
// joins the loaded game: that seat is in the live seat table only (the plan's starting table is the campaign as it started), so the
// galaxy screen must read the live table or it refuses the joiner with "campaign requires an active human observer seat".
// `three_sides` seats the players of the report instead: two, one and two on three factions, with the report's own room orders.
std::string five_saved_players_rejoin(unsigned workers, const bool three_sides) {
    constexpr unsigned count = 5;
    std::vector<std::shared_ptr<Local>> locals;
    if (three_sides) for (unsigned i = 0; i < count; ++i) locals.push_back(std::make_shared<Local>(make_wide_data(3, 1)));
    else locals = locals_of(count);
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, three_sides ? 3 : 1)), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    // The faction of p1 (the host) to p5, in the save's seat order. Three sides: the report's Rebellion, Separatists, Empire, Separatists, Rebellion.
    const std::vector<gc::PlayerId> factions = three_sides ? std::vector<gc::PlayerId>{1, 3, 2, 3, 1} : std::vector<gc::PlayerId>{1, 2, 1, 2, 1};
    for (unsigned peer = 1; peer < count; ++peer) room.admit(peer, factions[peer], "p" + std::to_string(peer + 1));
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    expect(roster.teams.size() == (three_sides ? 3U : 2U), "the saved game has the planned number of human sides");
    for (auto& seat : roster.seats) seat.seat_id.value += 10;
    for (auto& team : roster.teams) team.lead.value += 10;
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter source_adapter(*source.session, *room.resumed_workers, clock_options);
    constexpr std::uint64_t boundary = 7;
    for (std::uint64_t tick = 0; tick < boundary; ++tick) require(source_adapter.step());
    auto sequences = source.session->producer_sequences();
    for (unsigned peer = 0; peer < count; ++peer) sequences[sim::SeatId{peer + 11}] = 100 + peer;
    require(source.session->retain_network_producer_sequences(sequences));
    require(source.session->retain_network_resume_state(source_adapter.checkpoint_network_state()));
    auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())))));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
    description.faction = roster.players.front().faction; description.seat = 11;
    saved.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
    const auto without_record = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    const std::vector<eawr::checkpoint::SeatName> record{{sim::SeatId{11}, "p1"}, {sim::SeatId{12}, "p2"}, {sim::SeatId{13}, "p3"},
        {sim::SeatId{14}, "p4"}, {sim::SeatId{15}, "p5"}};
    saved.sections.push_back(eawr::checkpoint::encode_seating_record(record));
    const auto with_record = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    const auto candidate = require(room.peers[0].backend->inspect_checkpoint(*with_record));
    const auto saved_roster = [&] { auto display = candidate.original_roster; display.seats = candidate.saved.seats; return display; }();
    const auto humans_in = [](const auto& seats) {
        std::set<std::uint32_t> result;
        for (const auto& row : seats) if (row.kind == sim::SeatKind::human && row.active) result.insert(row.seat_id.value);
        return result;
    };
    const std::set<std::uint32_t> saved_seats{11, 12, 13, 14, 15};
    expect(humans_in(candidate.saved.seats) == saved_seats, "the save holds five human seats");
    const auto joins = eawr::viewer::checkpoint_join_choices(saved_roster, [](const auto&) { return true; });
    eawr::viewer::SavedSeatNames saved_names;
    for (const auto& row : candidate.saved.seat_names) saved_names.emplace_back(row.seat, row.name);
    std::string hashes;
    const auto load = [&](const std::vector<std::string>& names, const bool record_known, const std::vector<std::uint32_t>& expected) {
        auto snapshot = room.host().snapshot();
        auto seats = snapshot.seats; seats.resize(names.size(), snapshot.seats.back());
        std::vector<net::PeerIndex> peers;
        for (std::size_t i = 0; i < names.size(); ++i) {
            seats[i].peer = static_cast<net::PeerIndex>(i); seats[i].selection.name = names[i]; peers.push_back(seats[i].peer);
        }
        auto bindings = eawr::viewer::reconcile_checkpoint_bindings(saved_roster, {}, {}, peers, names,
            record_known ? saved_names : eawr::viewer::SavedSeatNames{});
        bindings = eawr::viewer::normalize_checkpoint_bindings(saved_roster, bindings, names.size(), joins);
        std::vector<std::uint32_t> got;
        for (std::size_t i = 0; i < names.size(); ++i) { seats[i].player = bindings[i].player; got.push_back(bindings[i].seat.value); }
        snapshot.seats = seats;
        for (const auto& binding : bindings)
            expect(binding.seat.value == 0 || binding.player == factions.at(binding.seat.value - 11), "every seat keeps the faction it had in the save");
        expect(got == expected, std::string(record_known ? "every returning player sits on their own saved seat"
            : "a save without the record seats by the place in the room"));
        auto prepared = require(room.peers[0].backend->prepare_checkpoint(snapshot, roster, bindings, record_known ? with_record : without_record, 1));
        const auto& session = *prepared.agreement->session;
        const auto live_humans = humans_in(session.galaxy().seats());
        expect(live_humans.size() == names.size() && std::includes(live_humans.begin(), live_humans.end(), saved_seats.begin(), saved_seats.end()),
            "every player present holds an active human seat (Humans present 5 of 5)");
        // The galaxy screen's own check: the seat table it builds from the launch is the live one, and every seat a player holds opens on it.
        viewer::GalacticLaunch launch;
        launch.plan = prepared.agreement->plan; launch.owner = std::make_shared<eawr::platform::PreparedLiveAgreement>();
        launch.owner->session = prepared.agreement->session;
        // The very call galactic_mode.cpp makes (#9794): the view snapshot takes the live table and the local seat must open on it.
        const auto opens = [&](const sim::SeatId seat) {
            eawr::viewer::galactic::GalaxySnapshotStub snapshot;
            const auto observer = eawr::viewer::galactic::lan_campaign_observer(snapshot, launch.seats(), seat.value);
            return observer.has_value() && observer->id == seat.value && launch.view_problem(seat).empty();
        };
        for (const auto& binding : bindings)
            if (binding.seat.value != 0)
                expect(opens(binding.seat), "campaign requires an active human observer seat is never reached: seat " + std::to_string(binding.seat.value) + " opens");
        // A joiner's seat is the one live seat the save did not hold; the plan's starting table does not have it.
        std::set<std::uint32_t> joined;
        for (const auto id : live_humans) if (!saved_seats.contains(id)) joined.insert(id);
        expect(joined.size() == names.size() - saved_seats.size(), "each joiner holds a seat of their own");
        for (const auto id : joined)
            expect(opens(sim::SeatId{id}) && !humans_in(prepared.agreement->plan->galaxy().seats).contains(id),
                "the joiner's seat opens on the live table, which the plan's starting table lacks");
        hashes += prepared.agreement->session->state_sha256() + "\n"; // every load is compared across worker counts, not only the last
        return std::tuple{prepared, snapshot, joined};
    };
    load({"p1", "p2", "p3", "p4", "p5"}, true, {11, 12, 13, 14, 15});   // the save's own order
    if (three_sides) {
        load({"p1", "p4", "p3", "p2", "p5"}, true, {11, 14, 13, 12, 15});   // the two Separatists swap
        load({"p5", "p2", "p3", "p4", "p1"}, true, {15, 12, 13, 14, 11});   // the two Rebels swap
        load({"p1", "p3", "p2", "p4", "p5"}, true, {11, 13, 12, 14, 15});   // a Separatist and the Empire's only player swap
        load({"p1", "p2", "p4", "p3", "p5"}, true, {11, 12, 14, 13, 15});   // the report's first attempt
        load({"p1", "p3", "p5", "p2", "p4"}, true, {11, 13, 15, 12, 14});   // the report's second attempt
        load({"p4", "p6", "p5", "p1", "p3", "p2"}, true, {14, 0, 15, 11, 13, 12}); // a sixth player joins the loaded game
        // The report's own save was made before the record: by place in the room, and it still opens the galaxy for all five.
        load({"p1", "p3", "p5", "p2", "p4"}, false, {11, 12, 13, 14, 15});
        return hashes;
    }
    load({"p5", "p4", "p3", "p2", "p1"}, true, {15, 14, 13, 12, 11});   // the reverse
    load({"p3", "p2", "p1", "p4", "p5"}, true, {13, 12, 11, 14, 15});   // two players of one faction swap
    load({"p2", "p1", "p3", "p4", "p5"}, true, {12, 11, 13, 14, 15});   // two players of different factions swap
    load({"p4", "p5", "p1", "p3", "p2"}, true, {14, 15, 11, 13, 12});   // a shuffle across both factions
    const auto [six, six_room, six_joined] = load({"p4", "p6", "p5", "p1", "p3", "p2"}, true, {14, 0, 15, 11, 13, 12}); // a sixth player joins the loaded game
    {   // That game is saved again. The joiner's seat is in the new save's own seat table, not in the table of the campaign's start, and it
        // loads with the joiner seated. A seat that neither table has is still refused.
        auto& game = *six.agreement->session;
        const auto seat = sim::SeatId{*six_joined.begin()};
        net::GalacticSessionAdapter playing(game, *room.resumed_workers, clock_options);
        for (std::uint64_t tick = 0; tick < 3; ++tick) require(playing.step());
        require(game.retain_network_resume_state(playing.checkpoint_network_state()));
        auto again = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(game,
            eawr::checkpoint::game_identities(game.galaxy().setup())))));
        again.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
        const auto file = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(again)));
        const auto resaved = require(room.peers[0].backend->inspect_checkpoint(*file));
        expect(humans_in(resaved.saved.seats).contains(seat.value) && !humans_in(resaved.original_roster.seats).contains(seat.value),
            "only the new save's own seat table holds the joiner's seat");
        std::vector<net::SetupSeat> bindings;
        for (const auto id : {14U, seat.value, 15U, 11U, 13U, 12U})
            bindings.push_back({static_cast<net::PeerIndex>(bindings.size()), sim::SeatId{id}, six_room.seats[bindings.size()].player});
        const auto reloaded = require(room.peers[0].backend->prepare_checkpoint(six_room, resaved.original_roster, bindings, file, 2));
        expect(reloaded.manifest.offer.seats == bindings && reloaded.agreement->session->state_sha256() == game.state_sha256()
            && humans_in(reloaded.agreement->session->galaxy().seats()).size() == 6, "a game saved after a player joined loads with that player seated");
        bindings[1].seat = sim::SeatId{seat.value + 1};
        const auto unknown = room.peers[0].backend->prepare_checkpoint(six_room, resaved.original_roster, bindings, file, 3);
        expect(!unknown && unknown.error().message.find("unknown_saved_human_seat") != std::string::npos, "a seat that neither seat table has is refused");
    }
    // A save made before the record (the 12-06 event save) seats by place in the room, and still opens the galaxy for all five.
    load({"p5", "p4", "p3", "p2", "p1"}, false, {11, 12, 13, 14, 15});
    return hashes;
}

// The guest's restore of a received save runs on its own thread (#6130): the lobby frame never waits for it, a selection
// cleared or replaced while it runs leaves nothing of the old one, and only the newest selection is installed. The restore
// callback of the guest blocks on a gate the test opens, so the thread is provably still running while the frames go on.
struct RestoreGate {
    std::mutex mutex;
    std::condition_variable condition;
    bool open{};
    std::atomic<int> entered{};
    void wait() {
        std::unique_lock lock(mutex);
        condition.wait_for(lock, std::chrono::seconds(30), [&] { return open; }); // a regression times out, it does not hang
    }
    void release() {
        { const std::lock_guard lock(mutex); open = true; }
        condition.notify_all();
    }
};

enum class GuestSaveFile { valid, corrupt, truncated };

void compressed_guest_refusal(const eawr::checkpoint::Checkpoint& saved, const gc::MpRoster& roster,
    const std::vector<net::SetupSeat>& bindings, GuestSaveFile contents, bool fail_thread_start) {
    auto locals = locals_of(2);
    std::atomic<unsigned> restore_calls{};
    locals[1]->content.restore_session = [&](const cp::CampaignSetupPlan&, std::string_view, std::span<const std::uint8_t>) {
        ++restore_calls;
        return Result<cp::MpPreparedSession>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "unexpected restore"));
    };
    GcRoom room(locals, coop_options(*locals[0]), 1);
    room.admit(1, 1, "guest");
    room.all_ready();
    auto& host = *room.peers[0].backend;
    auto& guest = *room.peers[1].backend;
    const auto file = std::make_shared<const Bytes>(require(eawr::checkpoint::write_save_file(saved)));
    expect(eawr::checkpoint::compressed_save_file(*file), "the guest refusal fixture starts with a compressed slot");
    const auto expected = fail_thread_start ? "restore_worker_unavailable" : "Invalid compressed checkpoint payload";
    if (fail_thread_start) {
        guest.set_restore_thread_launcher([](std::function<void()>) {
            throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
        });
    }
    if (contents == GuestSaveFile::valid) {
        require(host.select_checkpoint(room.host().snapshot(), roster, bindings, file, 1));
    } else {
        const auto snapshot = room.host().snapshot();
        auto prepared = require(host.prepare_checkpoint(snapshot, roster, bindings, file, 1));
        auto damaged = *file;
        if (contents == GuestSaveFile::corrupt) {
            damaged.back() ^= 1; // corrupt the zlib checksum
        } else {
            // Truncate a longer compressed slot to the offered length so every advertised wire byte arrives.
            auto longer = saved;
            Bytes metadata(16384);
            std::iota(metadata.begin(), metadata.end(), std::uint8_t{0});
            longer.sections.push_back({0xfffe, 1, false, std::move(metadata)});
            damaged = require(eawr::checkpoint::write_save_file(longer));
            expect(eawr::checkpoint::compressed_save_file(damaged) && damaged.size() > file->size(),
                "the longer slot contains a complete compressed stream before truncation");
            damaged.resize(file->size());
        }
        // Give the damaged wire bytes their correct transport hash. Only the guest decoder can refuse the bad stream.
        auto payload = require(net::decode_galactic_setup(prepared.manifest.offer.setup));
        payload.checkpoint_digest = eawr::core::sha256(damaged);
        prepared.manifest.offer.setup = require(net::encode_galactic_setup(payload));
        host.stage_early_offer({std::move(prepared.manifest), snapshot, std::make_shared<const Bytes>(std::move(damaged))});
    }
    expect(frames_until(room, [&] { return guest.checkpoint_progress().refusal.has_value(); }, 20),
        "the guest refuses the complete transfer");
    const auto progress = guest.checkpoint_progress();
    expect(progress.refusal && progress.refusal->message.find(expected) != std::string::npos,
        std::string("the guest reports ") + expected + (progress.refusal ? ": " + progress.refusal->message : ""));
    expect(!progress.restored && !guest.checkpoint_bytes() && guest.initial_tick() == 0 && restore_calls == 0,
        "the refusal never enters the game loader or installs a checkpoint");
    expect(!host.checkpoint_progress().agreed, "the host cannot agree a refused checkpoint");
}

void guest_restore_runs_off_the_ui_thread() {
    const auto gate = std::make_shared<RestoreGate>();
    auto locals = locals_of(2);
    // A held or dropped restore thread keeps raw pointers into these peers' data until it ends: keep them for the process.
    static std::vector<std::vector<std::shared_ptr<Local>>> kept_alive;
    kept_alive.push_back(locals);
    locals[1]->content.restore_session = [gate](const cp::CampaignSetupPlan& plan, std::string_view,
        std::span<const std::uint8_t> saved) -> eawr::core::Result<cp::MpPreparedSession> {
        ++gate->entered; gate->wait();
        eawr::checkpoint::GameLoadOptions load; load.script_requirement = cp::ScriptRequirement::none;
        const sim::InlineExecutor executor;
        auto restored = eawr::checkpoint::load_game_checkpoint(saved, eawr::checkpoint::game_identities(plan.galaxy()), load, executor);
        if (!restored) return eawr::core::Result<cp::MpPreparedSession>::failure(restored.error());
        return eawr::core::Result<cp::MpPreparedSession>::success({
            std::make_shared<cp::GameSession>(std::move(restored).value().session), {}, {}});
    };
    GcRoom room(locals, coop_options(*locals[0]), 1);
    room.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(1);
    room.resumed_clock_policy = net::GalacticClockPolicy::limited;
    room.admit(1, 1, "guest");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    for (auto& seat : roster.seats) seat.seat_id.value += 10;
    for (auto& team : roster.teams) team.lead.value += 10;
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto source = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    net::GalacticAdapterOptions clock_options; clock_options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter source_adapter(*source.session, *room.resumed_workers, clock_options);
    for (std::uint64_t tick = 0; tick < 7; ++tick) require(source_adapter.step());
    auto sequences = source.session->producer_sequences();
    std::vector<net::SetupSeat> bindings;
    for (unsigned peer = 0; peer < 2; ++peer) {
        const sim::SeatId seat{peer + 11}; sequences[seat] = 100 + peer;
        bindings.push_back({peer, seat, 1});
    }
    require(source.session->retain_network_producer_sequences(sequences));
    require(source.session->retain_network_resume_state(source_adapter.checkpoint_network_state()));
    auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(*source.session,
        eawr::checkpoint::game_identities(source.session->galaxy().setup())))));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = roster.campaign; description.difficulty = roster.difficulty; description.multiplayer = true;
    description.faction = roster.players.front().faction; description.seat = bindings.front().seat.value;
    for (const auto& player : source.plan->player_bindings())
        description.player_names.emplace_back(player.player.player_id, player.display_name);
    saved.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
    compressed_guest_refusal(saved, roster, bindings, GuestSaveFile::valid, true);
    for (auto contents : {GuestSaveFile::corrupt, GuestSaveFile::truncated}) {
        compressed_guest_refusal(saved, roster, bindings, contents, false);
        compressed_guest_refusal(saved, roster, bindings, contents, true);
    }
    const auto bytes = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    room.all_ready();
    const auto wait_for_entries = [&](int count) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (gate->entered < count && std::chrono::steady_clock::now() < deadline) room.round();
        return gate->entered >= count;
    };
    const auto guest = [&]() -> viewer::GalacticLobbyBackend& { return *room.peers[1].backend; };
    const auto host = [&]() -> viewer::GalacticLobbyBackend& { return *room.peers[0].backend; };

    // 1. The restore is blocked: the frames go on, nothing is restored or agreed, and the wait is on the thread, not the frame.
    require(host().select_checkpoint(room.host().snapshot(), roster, bindings, bytes, 1));
    expect(wait_for_entries(1), "the guest's restore starts on its own thread");
    const auto before = std::chrono::steady_clock::now();
    room.rounds(60);
    const auto blocked_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before).count();
    expect(blocked_ms < 5000, "lobby frames do not wait for a running restore (60 frames took " + std::to_string(blocked_ms) + " ms)");
    expect(!guest().checkpoint_progress().restored && guest().initial_tick() == 0, "the guest is not restored while its restore runs");
    expect(!host().checkpoint_progress().agreed, "the host does not see agreement while the guest's restore runs");

    // 2. The selection is cleared while the restore runs: the finished restore leaves no selection behind.
    host().clear_checkpoint();
    room.rounds(6);
    gate->release();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    room.rounds(30);
    expect(!guest().checkpoint_manifest() && !guest().checkpoint_view() && guest().initial_tick() == 0,
        "a selection cleared while the restore ran installs nothing when the restore finishes");
    expect(!host().checkpoint_progress().agreed, "no agreement survives a cleared selection");

    // 2b. A failure that persists across frames is traced once, not once per frame: the room changes under a selection, and
    // the host keeps refusing its binding.
    {
        std::vector<std::string> cancels;
        host().set_checkpoint_trace([&](std::string_view event, const std::string& detail) {
            if (event == "cancel" || event == "select-failed") cancels.push_back(std::string(event) + " " + detail);
        });
        require(host().select_checkpoint(room.host().snapshot(), roster, bindings, bytes, host().selection_epoch() + 1));
        frames_until(room, [&] { return host().checkpoint_progress().agreed; });
        expect(host().checkpoint_progress().agreed, "the reselected checkpoint is agreed before the room changes");
        require(room.host().kick(1, room.revision())); room.drop_last();
        for (unsigned frame = 0; frame < 60; ++frame) room.round();
        expect(cancels.size() <= 1, "a binding refusal that persists is traced once, not once per frame (" + std::to_string(cancels.size()) + " lines)");
        host().set_checkpoint_trace({});
    }

    // 3. A second selection replaces the first while the first restore still runs: only the newer epoch is installed.
    {
        const auto replace_gate = std::make_shared<RestoreGate>();
        auto fresh = locals_of(2);
        kept_alive.push_back(fresh);
        fresh[1]->content.restore_session = [replace_gate](const cp::CampaignSetupPlan& plan, std::string_view,
            std::span<const std::uint8_t> data) -> eawr::core::Result<cp::MpPreparedSession> {
            const int entry = ++replace_gate->entered;
            if (entry == 1) replace_gate->wait(); // only the first (older) restore is held; the newer one runs straight through
            eawr::checkpoint::GameLoadOptions load; load.script_requirement = cp::ScriptRequirement::none;
            const sim::InlineExecutor executor;
            auto restored = eawr::checkpoint::load_game_checkpoint(data, eawr::checkpoint::game_identities(plan.galaxy()), load, executor);
            if (!restored) return eawr::core::Result<cp::MpPreparedSession>::failure(restored.error());
            return eawr::core::Result<cp::MpPreparedSession>::success({
                std::make_shared<cp::GameSession>(std::move(restored).value().session), {}, {}});
        };
        GcRoom second(fresh, coop_options(*fresh[0]), 1);
        second.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(1);
        second.resumed_clock_policy = net::GalacticClockPolicy::limited;
        second.admit(1, 1, "guest");
        second.all_ready();
        require(second.peers[0].backend->select_checkpoint(second.host().snapshot(), roster, bindings, bytes, 1));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (replace_gate->entered < 1 && std::chrono::steady_clock::now() < deadline) second.round();
        expect(replace_gate->entered >= 1, "the first selection's restore is running");
        second.all_ready();
        require(second.peers[0].backend->select_checkpoint(second.host().snapshot(), roster, bindings, bytes, 2));
        frames_until(second, [&] { return second.peers[0].backend->checkpoint_progress().agreed; });
        expect(second.peers[0].backend->checkpoint_progress().agreed, "the newer selection restores while the older restore is still held");
        const auto manifest = second.peers[1].backend->checkpoint_manifest();
        expect(manifest && manifest->epoch == 2, "the guest holds the newer selection");
        replace_gate->release();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        second.rounds(30);
        const auto after = second.peers[1].backend->checkpoint_manifest();
        expect(after && after->epoch == 2 && second.peers[0].backend->checkpoint_progress().agreed,
            "the older restore finishing late does not replace the newer selection");
    }

    // 4. #9795: a guest that stays in the game from room A (a save transferred at epoch 5) receives the first selection of a new
    // room B, whose epochs count from the start again, and restores it, without a restart. The host may be a fresh game (its epoch 2
    // is below the guest's 5) or the same one (its backend forgets room A's epochs too).
    for (const bool host_stays : {false, true}) {
        auto fresh = locals_of(2);
        kept_alive.push_back(fresh);
        fresh[1]->content.restore_session = [](const cp::CampaignSetupPlan& plan, std::string_view,
            std::span<const std::uint8_t> data) -> eawr::core::Result<cp::MpPreparedSession> {
            eawr::checkpoint::GameLoadOptions load; load.script_requirement = cp::ScriptRequirement::none;
            const sim::InlineExecutor executor;
            auto restored = eawr::checkpoint::load_game_checkpoint(data, eawr::checkpoint::game_identities(plan.galaxy()), load, executor);
            if (!restored) return eawr::core::Result<cp::MpPreparedSession>::failure(restored.error());
            return eawr::core::Result<cp::MpPreparedSession>::success({
                std::make_shared<cp::GameSession>(std::move(restored).value().session), {}, {}});
        };
        const std::string label = host_stays ? "the same host and guest" : "a fresh host and the same guest";
        GcRoom room_a(fresh, coop_options(*fresh[0]), 1, 0, false, "gc-room-a");
        room_a.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(1);
        room_a.resumed_clock_policy = net::GalacticClockPolicy::limited;
        room_a.admit(1, 1, "guest");
        room_a.all_ready();
        require(room_a.peers[0].backend->select_checkpoint(room_a.host().snapshot(), roster, bindings, bytes, 5));
        frames_until(room_a, [&] { return room_a.peers[0].backend->checkpoint_progress().agreed; });
        expect(room_a.peers[0].backend->checkpoint_progress().agreed && room_a.peers[1].backend->checkpoint_progress().epoch == 5,
            label + ": room A transfers the save at epoch 5");
        std::vector<std::string> guest_log;
        room_a.peers[1].backend->set_checkpoint_trace([&](std::string_view event, const std::string& detail) { guest_log.push_back(std::string(event) + " " + detail); });
        std::vector<std::unique_ptr<viewer::GalacticLobbyBackend>> carried;
        if (host_stays) carried.push_back(std::move(room_a.peers[0].backend)); else carried.emplace_back();
        carried.push_back(std::move(room_a.peers[1].backend));

        GcRoom room_b(fresh, coop_options(*fresh[0]), 1, 0, false, "gc-room-b", std::move(carried));
        room_b.resumed_workers = std::make_shared<eawr::platform::ThreadWorkerAdapter>(1);
        room_b.resumed_clock_policy = net::GalacticClockPolicy::limited;
        room_b.admit(1, 1, "guest");
        room_b.all_ready();
        auto& host_b = *room_b.peers[0].backend;
        auto& guest_b = *room_b.peers[1].backend;
        expect(host_b.selection_epoch() == 0 && !guest_b.checkpoint_manifest() && !guest_b.checkpoint_view(),
            label + ": the new room starts without the earlier room's selection or epoch");
        require(host_b.select_checkpoint(room_b.host().snapshot(), roster, bindings, bytes, host_b.selection_epoch() + 1));
        frames_until(room_b, [&] { return host_b.checkpoint_progress().agreed || host_b.checkpoint_progress().refusal.has_value(); });
        const auto manifest = guest_b.checkpoint_manifest();
        expect(host_b.checkpoint_progress().agreed && !host_b.checkpoint_progress().refusal && guest_b.checkpoint_progress().restored
                && manifest && manifest->epoch == 1,
            label + ": the guest of room A receives room B's first selection (epoch 1) and restores it"
            + (host_b.checkpoint_progress().refusal ? " refusal: " + host_b.checkpoint_progress().refusal->message : std::string{}));
        expect(std::none_of(guest_log.begin(), guest_log.end(), [](const auto& line) { return line.rfind("manifest-dropped", 0) == 0; }),
            label + ": the guest drops no manifest");
    }
}

// ---- #6134: a guest picks any free playable faction, still two human sides ----

void free_faction_choice() {
    Local three_factions;
    three_factions.data.factions[2].is_playable = true; // REBEL, EMPIRE and UNDERWORLD are all playable
    const auto catalog = three_factions.catalog();
    const auto& campaign = catalog.front();
    const auto options = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed, 3, 2));
    expect(options.rows[0].human && options.rows[1].human && !options.rows[2].human, "two planned rows leave the third playable faction to be taken");
    const auto before = snapshot_of(options, {seat_of(0, 1, options, 1, "host"), seat_of(1, 2, options, 2, "guest")});
    // The pure rule.
    const auto moved = net::galactic_lobby_options_with_seat_on(options, campaign, before, 1, 3);
    expect(moved.has_value() && moved->rows[0].human && !moved->rows[1].human && moved->rows[2].human,
        "the guest moving to the free faction opens it and closes the row it leaves");
    expect(net::galactic_lobby_options_with_seat_on(options, campaign, before, 1, 2) == options, "a planned row stays as it is");
    expect(!net::galactic_lobby_options_with_seat_on(options, campaign, before, 1, 4).has_value(), "a neutral faction cannot be taken");
    expect(!net::galactic_lobby_options_with_seat_on(options, campaign, before, 1, 9).has_value(), "an unknown row cannot be taken");
    const auto shared = snapshot_of(options, {seat_of(0, 1, options, 2, "host"), seat_of(1, 2, options, 2, "guest")});
    const auto third_side = net::galactic_lobby_options_with_seat_on(options, campaign, shared, 1, 3);
    expect(third_side.has_value() && third_side->rows[0].human && third_side->rows[1].human && third_side->rows[2].human,
        "a third human side is planned when the other seat still holds the row the guest leaves");
    Local two_playable;
    expect(!net::galactic_lobby_options_with_seat_on(options, two_playable.catalog().front(), before, 1, 3).has_value(),
        "a faction the campaign does not let a player hold cannot be taken");
    // The choice hook rewrites the room.
    auto candidate = before;
    candidate.seats[1].selection.slot = 3; candidate.seats[1].selection.faction = "UNDERWORLD"; candidate.seats[1].selection.team = 0;
    expect(net::follow_galactic_choice(before, candidate, 1, catalog).has_value(), "the choice hook accepts a free faction");
    const auto planned = require(net::decode_galactic_lobby_game(candidate.game));
    expect(planned.rows[0].human && !planned.rows[1].human && planned.rows[2].human, "the hook reshapes the rows");
    expect(candidate.seats[0].selection.team == 1 && candidate.seats[1].selection.team == 2 && candidate.seats[1].selection.faction == "UNDERWORLD",
        "every seat's side and faction follow its row");
    expect(net::validate_galactic_lobby(candidate, false, catalog).has_value(), "the reshaped room validates");
    // The faction dropdown offers the same rows the hook accepts.
    const auto offered = eawr::viewer::galactic::faction_choices(options, eawr::data::Catalog{}, nullptr, campaign, before, 1);
    expect(offered.size() == 3 && offered[2].row == 2, "the guest's dropdown lists the free playable faction");
    const auto host_offered = eawr::viewer::galactic::faction_choices(options, eawr::data::Catalog{}, nullptr, campaign, shared, 1);
    expect(host_offered.size() == 3, "every playable faction is listed while the human side ceiling allows another side");
    expect(eawr::viewer::galactic::faction_choice_player(options, 2, campaign) == std::optional<gc::PlayerId>{3}
        && !eawr::viewer::galactic::faction_choice_player(options, 3, campaign).has_value(),
        "the free faction maps to its player, a neutral row to none");

    // A live room: the guest picks the free faction through the lobby, the host's session reshapes the room.
    std::vector<std::shared_ptr<Local>> locals;
    for (int i = 0; i < 2; ++i) { locals.push_back(std::make_shared<Local>()); locals.back()->data.factions[2].is_playable = true; }
    GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed, 3, 2)), 1, 0, true);
    room.admit(1, 2, "guest");
    expect(room.host().snapshot().seats.size() == 2, "the guest holds the Empire row");
    // The host opens its options modal now: it keeps a copy of the options, rows included.
    const auto opened = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
    auto choice = room.sessions[1].snapshot().seats[1].selection;
    choice.slot = 3; choice.faction = "UNDERWORLD"; choice.team = 0;
    require(room.sessions[1].request(net::LobbyAction::select, room.revision(), choice));
    room.rounds(6);
    const auto live = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
    expect(live.rows[0].human && !live.rows[1].human && live.rows[2].human, "the host's room plans the guest's new faction");
    const auto guest_view = require(net::decode_galactic_lobby_game(room.sessions[1].snapshot().game));
    expect(guest_view == live, "the guest sees the same rows");
    for (const auto& seat : room.host().snapshot().seats)
        expect(seat.selection.team == (seat.selection.slot == 1 ? 1U : 2U), "each seat is on the side of its row");
    expect(net::validate_galactic_lobby(room.host().snapshot(), false, locals[0]->catalog()).has_value(), "the live room validates");
    // The host presses OK in the modal it opened before the guest moved: its copy has the old rows (the guest's new row not planned).
    auto edited = opened;
    edited.auto_resolve = opened.auto_resolve == 1 ? 2U : 1U;
    const auto stale = room.host().configure_game(require(net::encode_galactic_lobby_game(edited)), room.host().snapshot().seats, room.revision());
    expect(!stale, "the modal's stale rows are refused (the guest's new row would be AI)");
    edited.rows = live.rows; // what the screen now does on accept: the rows come from the room as it is
    require(room.host().configure_game(require(net::encode_galactic_lobby_game(edited)), room.host().snapshot().seats, room.revision()));
    const auto after_ok = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
    expect(after_ok.auto_resolve == edited.auto_resolve && after_ok.rows == live.rows,
        "OK after a guest reshape succeeds: the modal's setting is applied and the guest's row stays planned");
    const auto guest = room.host().snapshot().seats[1];
    require(room.host().assign(guest.peer, guest.selection, guest.selection.slot, room.revision()));
    room.rounds(3);
    room.propose();
    const auto frozen = room.host().snapshot();
    expect(frozen.start_attempt != net::LobbyDigest{} && require(net::decode_galactic_lobby_game(frozen.game)).rows == live.rows,
        "the concurrent preparation manifest freezes the guest's normalized free-faction choice");
    expect(!room.sessions[1].request(net::LobbyAction::select, room.revision(), before.seats[1].selection),
        "a guest cannot reshape the faction rows after the preparation manifest freezes");
    require(room.sessions[1].accept_setup());
    room.rounds(20);
    for (auto& session : room.sessions) {
        auto result = require(session.take_result());
        const auto& offer = result.setup().offer();
        expect(offer.seats.size() == 2 && offer.seats[0].player == 1 && offer.seats[1].player == 3,
            "the unanimous Start and setup retain the reshaped normalized human seats");
    }
}

void check_committed(GcRoom& room, const std::string& label, std::size_t humans, std::uint64_t seed = match_seed) {
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    const auto& first = results.front().setup().offer();
    expect(first.domain == net::galactic_setup_domain && first.seats.size() == humans, label + ": the offer is the galactic domain with a peer per human");
    const auto payload = require(net::decode_galactic_setup(first.setup));
    for (std::size_t peer = 0; peer < results.size(); ++peer) {
        auto& setup = results[peer].setup();
        expect(setup.adapter().completed_tick() == 0, label + ": the barrier never steps tick one");
        expect(setup.adapter().state_hash() == hex(payload.roster.tick_zero), label + ": every peer's own tick-zero digest equals the agreed one");
        expect(setup.offer().seats == first.seats && setup.offer().seed == first.seed && setup.offer().seed == seed, label + ": seats and seed agreed");
        expect(room.peers[peer].builds == 1, label + ": each peer built from its own derivation once");
        expect(room.peers[peer].agreement()->content == room.peers[0].agreement()->content, label + ": identical derived identities");
        expect(room.peers[peer].agreement()->plan->galaxy().seed == seed && room.peers[peer].agreement()->session->galaxy().setup().seed == seed,
            label + ": #10153 every peer's own campaign holds the host's seed");
    }
    for (std::size_t index = 0; index < payload.roster.seats.size(); ++index) {
        const auto& seat = payload.roster.seats[index];
        if (seat.kind != sim::SeatKind::human) continue;
        expect(first.seats[index].seat == seat.seat_id && first.seats[index].player == seat.player, label + ": a peer per roster human seat");
    }
}

void online_start_uses_host_delay() {
    // Both the concurrent preparation used by new campaigns and the ordinary
    // admission path retain one host delay despite different RTT measurements.
    for (const bool concurrent : {false, true}) {
        auto locals = locals_of(2);
        const auto options = two_side_options(*locals[0]);
        GcRoom room(locals, options, 1, 0, concurrent);
        room.online_timing = true;
        room.measured_rtt[0] = 120; room.measured_rtt[1] = 700;
        expect(net::adaptive_input_delay(room.measured_rtt[0]) != net::adaptive_input_delay(room.measured_rtt[1]),
            "the endpoints would choose different delays from their local RTT measurements");
        if (!concurrent) room.amend_offer = [](unsigned peer, net::SetupOffer& offer) {
            if (peer == 1) offer.input_delay = net::adaptive_input_delay(700);
        };
        room.admit(1, 2, "guest");
        room.commit();
        std::string tick_zero;
        for (auto& session : room.sessions) {
            auto result = require(session.take_result());
            expect(result.setup().offer().input_delay == options.input_delay
                && result.setup().session().input_delay() == options.input_delay,
                "both online GC endpoints accept the host delay rather than their local estimate");
            const auto hash = result.setup().adapter().state_hash();
            if (tick_zero.empty()) tick_zero = hash;
            else expect(hash == tick_zero, "different RTT measurements retain the identical GC tick-zero state");
        }
    }
}

// legacy #7472: the whole online handover. The lobby configures its session through the helper production uses, commits, and the
// match takes that very session over: it must still be adaptive there and apply an agreed delay change on both peers at one tick.
std::string online_handover_keeps_adaptive_timing(const unsigned workers) {
    auto locals = locals_of(2);
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1, 0, true);
    room.online_timing = true;
    room.measured_rtt = {120, 700};
    const auto pool = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers, eawr::platform::ThreadWorkerAdapter::Dispatch::always_pool);
    // The match drives a playing campaign, so these peers build the real adapter instead of the lobby fixture's tick-zero one.
    for (auto& peer : room.peers) peer.backend->set_adapter_factory([pool](const net::SetupOffer&, const cp::MpAgreement& agreement)
        -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
        return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success(
            std::make_unique<net::GalacticSessionAdapter>(*agreement.session, *pool, net::GalacticAdapterOptions{}));
    });
    room.admit(1, 2, "guest");
    room.commit();
    std::array<std::shared_ptr<cp::GameSession>, 2> games;
    std::array<std::shared_ptr<net::LobbyResult>, 2> admissions;
    std::array<std::unique_ptr<viewer::GalacticLanMatch>, 2> matches;
    std::array<std::shared_ptr<eawr::platform::LiveGameStepDriver>, 2> drivers;
    for (unsigned peer = 0; peer < 2; ++peer) {
        games[peer] = room.peers[peer].agreement()->session;
        admissions[peer] = std::make_shared<net::LobbyResult>(require(room.sessions[peer].take_result()));
        const auto offer = admissions[peer]->setup().offer();
        expect(admissions[peer]->setup().session().adaptive_timing_enabled(), "the lobby's session is adaptive before the handover");
        viewer::GalacticLanOptions lan;
        lan.input_delay = offer.input_delay; lan.final_tick_count = offer.final_tick_count;
        for (const auto& seat : offer.seats) lan.seats.push_back({seat.seat, true});
        auto monitor = room.monitors[peer];
        matches[peer] = std::make_unique<viewer::GalacticLanMatch>(*room.transports[peer], std::move(lan),
            admissions[peer], monitor->monitor, [monitor](bool advance) { monitor->gate.advance = advance; }, monitor);
        drivers[peer] = matches[peer]->driver();
    }
    const auto agreed = net::adaptive_input_delay(600);
    expect(agreed != options.input_delay, "the changed link needs another delay than the offer's");
    room.measured_rtt[0] = 600; // only the host's measurement proposes
    std::array<std::uint64_t, 2> changed_at{};
    std::string refused;
    constexpr std::uint64_t target = 200;
    for (unsigned round = 0; round < 20'000 && std::any_of(games.begin(), games.end(),
        [](const auto& game) { return game->completed_tick() < target; }); ++round) {
        room.network.round += 34;
        for (unsigned peer = 0; peer < 2; ++peer) {
            eawr::platform::LiveGameStepContext context{*games[peer], *pool, games[peer]->completed_tick() < target, {},
                [&](auto error) { refused = error.message; }};
            require(drivers[peer]->step(context, {}, room.network.round));
            const auto& session = admissions[peer]->setup().session();
            if (games[peer]->completed_tick() == 0)
                expect(session.input_delay() == options.input_delay, "the match starts on the offered delay");
            if (changed_at[peer] == 0 && session.input_delay() != options.input_delay) changed_at[peer] = games[peer]->completed_tick();
        }
    }
    for (unsigned peer = 0; peer < 2; ++peer) {
        expect(games[peer]->completed_tick() == target, "the handed-over match runs past the change");
        expect(admissions[peer]->setup().session().input_delay() == agreed, "the match applies the agreed delay to the lobby's session");
        expect(matches[peer]->view().net_input_delay == agreed, "the match's network view shows the agreed delay");
    }
    expect(changed_at[0] != 0 && changed_at[0] == changed_at[1], "both peers change the delay at one completed tick");
    expect(refused.empty(), "no order was refused: " + refused);
    expect(games[0]->state_sha256() == games[1]->state_sha256(), "the delay change leaves both campaigns equal");
    return games[0]->state_sha256();
}

// RGC-126: the default player names are resolved once, by the host, and carried to every peer before preparation. Two peers that
// mount REAL English text databases which disagree for the factions' Text_IDs (PeerTexts, read by the production resolver) agree on
// every name, on what real story Lua gets from Player.Get_Name, on the tick-zero state and on the bytes of a real live save.
void divergent_text_databases_agree_on_default_names(unsigned workers) {
    using Live = eawr::platform::LiveGameSession;
    using namespace std::chrono_literals;
    auto locals = locals_of(2);
    std::vector<std::string> factions;
    for (const auto& faction : locals[0]->data.factions) factions.push_back(faction.name);
    PeerTexts texts(2, factions);
    for (std::size_t peer = 0; peer < 2; ++peer) texts.install(*locals[peer], peer);
    expect(locals[0]->content.default_player_name("UNDERWORLD") == PeerTexts::expected(0, "UNDERWORLD")
        && locals[1]->content.default_player_name("UNDERWORLD") == PeerTexts::expected(1, "UNDERWORLD")
        && PeerTexts::expected(0, "UNDERWORLD") != PeerTexts::expected(1, "UNDERWORLD"),
        "the two mounted text databases really read differently for the same Text_ID");
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1, 0, true);
    room.admit(1, 2, "guest");
    room.commit();
    check_committed(room, "divergent text", 2);

    const auto directory = std::filesystem::temp_directory_path() / ("eawr-lobby-divergent-text-" + std::to_string(workers) + "-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path root; ~Cleanup() { eawr::testing::remove_temp_directory(root); } } cleanup{directory};
    const sim::InlineExecutor lua_executor;
    std::vector<std::vector<std::pair<gc::PlayerId, std::string>>> names;
    std::vector<std::map<std::string, std::string>> lua;
    std::vector<std::string> tick_zero;
    std::vector<std::vector<std::string>> hashes;
    std::vector<Bytes> files;
    std::vector<std::uint64_t> saved_tick;
    for (std::size_t peer = 0; peer < 2; ++peer) {
        const auto agreement = room.peers[peer].agreement();
        expect(agreement && agreement->plan, "the peer has its agreed plan");
        if (!agreement || !agreement->plan) return;
        const auto& plan = *agreement->plan;
        names.emplace_back();
        for (const auto& player : plan.player_bindings()) names.back().emplace_back(player.player.player_id, player.display_name);
        lua.push_back(lua_player_names(*texts.files[peer], plan, locals[peer]->data, lua_executor));
        tick_zero.push_back(agreement->session->state_sha256());

        // A real live session over this peer's own agreed galaxy, and a real save of it with the production campaign source.
        Live::Options live_options; live_options.workers = workers; live_options.pacing = Live::Pacing::driven;
        live_options.state_hash_policy = sim::StateHashPolicy::always; // every tick's real hash, not the skipped-tick placeholders
        live_options.saves.directory = (directory / ("peer" + std::to_string(peer))).string();
        live_options.saves.campaign = room.peers[peer].backend->save_campaign_source(options);
        expect(live_options.saves.campaign.has_value(), "the backend builds the live save's campaign source from the agreed plan");
        auto setup = plan.galaxy();
        const auto human = std::find_if(setup.seats.begin(), setup.seats.end(), [](const auto& seat) {
            return seat.kind == sim::SeatKind::human && seat.active; });
        expect(human != setup.seats.end(), "the agreed galaxy has a human seat to save from");
        if (human == setup.seats.end() || !live_options.saves.campaign) return;
        const auto saving_seat = human->seat_id;
        auto live = require(Live::start(setup, std::move(live_options)));
        live->advance_to(3);
        expect(live->wait_for(3, 30s), "the live peer reaches its save boundary");
        eawr::platform::LiveSaveRequest request;
        request.seat = saving_seat; request.name = "names"; request.overwrite = true;
        const auto token = live->request_save(request);
        live->advance_to(6);   // the save is admitted at the next boundary while the owner is idle, then the peer runs on
        expect(live->wait_for(6, 30s), "the live peer runs on past the save boundary");
        const bool published = live->wait_save(token, 30s);
        if (!published) {
            for (const auto& row : live->save_outcomes())
                std::cerr << "live save token=" << row.token << " phase=" << static_cast<int>(row.phase) << " tick=" << row.completed_tick
                    << " diagnostic=" << (row.diagnostic ? row.diagnostic->message : std::string{}) << '\n';
            if (const auto failure = live->failure()) std::cerr << "live session failure: " << failure->message << '\n';
        }
        expect(published, "the live save finishes");
        const auto outcomes = live->save_outcomes();
        const auto found = std::find_if(outcomes.begin(), outcomes.end(), [token](const auto& row) { return row.token == token; });
        expect(found != outcomes.end() && found->phase == eawr::platform::LiveSavePhase::completed, "the live save completed: "
            + (found != outcomes.end() && found->diagnostic ? found->diagnostic->message : std::string{}));
        if (found == outcomes.end()) return;
        saved_tick.push_back(found->completed_tick);
        hashes.push_back(live->tick_hashes());
        live->stop();
        std::ifstream file(directory / ("peer" + std::to_string(peer)) / "names.eawrsave", std::ios::binary);
        files.emplace_back((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        expect(!files.back().empty(), "the saved file was written");
        const auto parsed = require(eawr::checkpoint::parse_checkpoint(files.back()));
        const auto section = std::find_if(parsed.sections.begin(), parsed.sections.end(), [](const auto& row) {
            return row.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::campaign_identity); });
        expect(section != parsed.sections.end() && section->version == 3, "the save stores a version 3 identity section");
        const auto identity = require(eawr::platform::save_detail::decode_campaign(parsed));
        expect(identity && identity->player_names == names.back(), "the saved identity stores exactly this peer's agreed names");
    }
    if (names.size() != 2 || files.size() != 2) return;
    expect(names[0] == names[1], "both peers' planned players carry identical display names");
    expect(lua[0] == lua[1], "real story Lua gets identical names from Player.Get_Name on both peers");
    expect(tick_zero[0] == tick_zero[1], "both peers' tick-zero state hashes agree");
    expect(saved_tick[0] == saved_tick[1] && hashes[0] == hashes[1] && hashes[0].size() >= 6
            && std::none_of(hashes[0].begin(), hashes[0].end(), [](const auto& hash) { return hash.empty(); }),
        "both live peers hash every tick identically and save at the same tick");
    expect(files[0] == files[1], "both peers write byte-identical saves");
    // The host's database decides every default name; the guest's text appears nowhere.
    std::map<std::string, std::string> by_faction;
    for (const auto& binding : room.peers[1].agreement()->plan->player_bindings()) by_faction[binding.faction] = binding.display_name;
    expect(by_faction["UNDERWORLD"] == PeerTexts::expected(0, "UNDERWORLD") && by_faction["NEUTRAL"] == PeerTexts::expected(0, "NEUTRAL"),
        "the guest's default players carry the host's resolution of their Text_IDs");
    expect(by_faction["REBEL"] == "host" && by_faction["EMPIRE"] == "guest", "human players keep their lobby names");
    for (std::size_t peer = 0; peer < 2; ++peer) {
        for (const auto& [faction, name] : lua[peer]) {
            expect(name != "<nil>" && name != "<error>" && name != "", "Player.Get_Name answered for " + faction);
            expect(name.rfind("P1:", 0) != 0, "no text from the guest's own database reaches Lua: " + faction);
        }
        expect(lua[peer]["UNDERWORLD"] == PeerTexts::expected(0, "UNDERWORLD") && lua[peer]["REBEL"] == "host" && lua[peer]["EMPIRE"] == "guest",
            "Lua names: the host's resolution for default players, the lobby name for humans");
    }
}

void offer_refusal_names_every_field() {
    const std::array<std::string_view, 7> names{"seed", "domain", "setup", "seats", "input_delay", "final_tick_count", "recovery"};
    for (const auto name : names) {
        auto locals = locals_of(2);
        GcRoom room(locals, two_side_options(*locals[0]), 1);
        room.amend_offer = [name](unsigned peer, net::SetupOffer& offer) {
            if (peer != 1) return;
            if (name == "seed") ++offer.seed;
            if (name == "domain") offer.domain = std::string(net::tactical_setup_domain);
            if (name == "setup") {
                auto payload = require(net::decode_galactic_setup(offer.setup));
                ++payload.roster.vote_timeout_seconds;
                offer.setup = require(net::encode_galactic_setup(payload));
            }
            if (name == "seats") ++offer.seats.back().seat.value;
            if (name == "input_delay") ++offer.input_delay; // LAN retains strict frozen-delay agreement.
            if (name == "final_tick_count") --offer.final_tick_count;
            if (name == "recovery") ++offer.recovery.grace_ms;
        };
        room.admit(1, 2, "guest"); room.propose();
        static_cast<void>(room.sessions[1].accept_setup()); room.rounds(30);
        expect(room.host().notice().has_value(), "a differing " + std::string(name) + " refuses setup");
        const auto& message = room.host().notice()->message;
        expect(message.find("; " + std::string(name) + "(host=") != std::string::npos
            && message.find(",local=") != std::string::npos,
            "the refusal names both values for " + std::string(name) + ": " + message);
        if (name == "input_delay") expect(message.find("input_delay(host=3,local=4)") != std::string::npos,
            "the diagnostic retains exact input-delay values");
    }
}

void two_peer_room() {
    auto locals = locals_of(2);
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1);
    room.admit(1, 2, "guest");
    expect(net::lobby_game_mode(room.host().snapshot().game) == net::LobbyGameMode::galactic
        && net::lobby_game_mode(room.sessions[1].snapshot().game) == net::LobbyGameMode::galactic, "host and guest agree on the mode");
    expect(room.host().snapshot() == room.sessions[1].snapshot() && room.host().snapshot().seats.size() == 2, "both peers hold one snapshot");
    expect(!room.host().start(room.revision()), "Start needs every seat ready");
    // A host edit of the GC options reaches the guest and keeps its acceptance (owner order 2026-12-24).
    room.all_ready();
    auto changed = options; changed.custom = true; changed.credits = 7000; changed.starting_tech = 2; changed.maximum_tech = 4;
    require(room.host().set_game(require(net::encode_galactic_lobby_game(changed)), room.revision())); room.rounds(3);
    expect(room.sessions[1].snapshot().game == room.host().snapshot().game && room.host().snapshot().seats[1].ready
        && require(net::decode_galactic_lobby_game(room.sessions[1].snapshot().game)).credits == 7000, "GC option edits are one shared revision and keep readiness");
    auto bad = options; bad.rows[2].human = true;
    expect(!room.host().set_game(require(net::encode_galactic_lobby_game(bad)), room.revision()), "the host's validator refuses an unplayable human row");
    auto non_mp = require(net::encode_galactic_lobby_game(options)); non_mp.map = "Solo";
    expect(!room.host().set_game(non_mp, room.revision()), "the host's validator refuses a campaign outside the multiplayer list");
    // A skirmish option blob in a GC room's place is refused by the GC validator.
    expect(!room.host().set_game(net::LobbyGame{"Multiplayer", {'1', ' ', '3'}}, room.revision()), "skirmish bytes are not GC options");
    room.commit();
    check_committed(room, "two peers", 2);
}

// Owner order 2026-12-24 (#8887): a campaign host is always ready and never accepts; its Start waits for the guests only.
void campaign_host_is_always_ready() {
    static_assert(net::lobby_ready_rules(net::LobbyGameMode::galactic).host_always_ready
        && !net::lobby_ready_rules(net::LobbyGameMode::skirmish).host_always_ready, "campaign rooms only; a skirmish host still accepts");
    auto locals = locals_of(2);
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1);
    const auto ready = [&](const std::size_t peer) { return room.host().snapshot().seats[peer].ready; };
    expect(ready(0), "the host is ready as soon as the room exists");
    expect(!room.host().start(room.revision()), "a host alone in the room cannot start");
    room.admit(1, 2, "guest");
    expect(ready(0) && !ready(1) && room.sessions[1].snapshot().seats[0].ready, "the guest sees a ready host and has yet to accept");
    expect(!room.host().start(room.revision()), "Start waits for the guest");
    room.round(2000);
    require(room.host().request(net::LobbyAction::unready, room.revision())); room.rounds(2);
    expect(ready(0), "nothing takes the host's readiness away, not even its own request");
    auto changed = options; changed.custom = true; changed.credits = 7000; changed.starting_tech = 2; changed.maximum_tech = 4;
    require(room.host().set_game(require(net::encode_galactic_lobby_game(changed)), room.revision())); room.rounds(3);
    expect(ready(0) && room.sessions[1].snapshot().seats[0].ready, "a host edit leaves the host ready on both peers");
    require(room.sessions[1].request(net::LobbyAction::ready, room.revision())); room.rounds(3);
    expect(ready(1), "the guest accepts");
    require(room.host().start(room.revision()));
    expect(room.host().snapshot().phase == net::LobbyPhase::starting || room.host().start_pending(), "the host starts without ever accepting");
}

// Owner order 2026-12-24: which lobby changes withdraw a campaign guest's acceptance, one case per change.
void campaign_edits_and_acceptance() {
    const auto two_peers = [] { // three player factions, so one stays free
        std::vector<std::shared_ptr<Local>> locals;
        for (int i = 0; i < 2; ++i) locals.push_back(std::make_shared<Local>(make_wide_data(3, 1)));
        return locals;
    };
    const auto opened = [&](std::vector<std::shared_ptr<Local>>& locals) {
        auto room = std::make_unique<GcRoom>(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed)), 1);
        room->admit_newcomer(1, "guest"); room->all_ready();
        return room;
    };
    const auto rows_of = [](GcRoom& room) { return require(net::decode_galactic_lobby_game(room.host().snapshot().game)); };
    const auto accepted = [](GcRoom& room, const bool wanted, const std::string& what) {
        for (unsigned peer = 0; peer < 2; ++peer) {
            const auto& seats = room.sessions[peer].snapshot().seats;
            expect(seats[0].ready && seats[1].ready == wanted, what + (wanted ? " keeps the guest's acceptance" : " withdraws the guest's acceptance"));
        }
    };
    const auto host_edit = [&](const std::string& what, const bool keeps, const auto& change) {
        auto locals = two_peers(); auto room = opened(locals); const auto before = room->host().snapshot().game;
        auto edited = rows_of(*room); change(edited);
        require(room->host().configure_game(require(net::encode_galactic_lobby_game(edited)), room->host().snapshot().seats, room->revision())); room->rounds(3);
        expect(room->host().snapshot().game != before, what + " changes the room");
        accepted(*room, keeps, what);
        return room;
    };
    static_cast<void>(host_edit("adding a free row for a player", true, [](auto& value) { value.rows[2].human = true; }));
    static_cast<void>(host_edit("another AI difficulty", true, [](auto& value) {
        expect(value.difficulty != "Hard_Default", "the room starts at another difficulty"); value.difficulty = "Hard_Default"; }));
    {
        const auto room = host_edit("custom credits and tech", true, [](auto& value) { value.custom = true; value.credits = 7000; value.starting_tech = 2; value.maximum_tech = 4; });
        require(room->host().start(room->revision()));
        expect(room->host().start_pending() || room->host().snapshot().phase == net::LobbyPhase::starting, "the host starts the edited game without a new acceptance");
    }
    static_cast<void>(host_edit("another vote timeout", true, [](auto& value) { value.vote_timeout = value.vote_timeout == 30 ? 31 : 30; }));
    static_cast<void>(host_edit("the retreat rule", true, [](auto& value) { value.pending_retreat = !value.pending_retreat; }));
    // #14110: the auto-resolve rules follow the same ready rule as the retreat rule (DEV-59).
    static_cast<void>(host_edit("the auto-resolve rules", true, [](auto& value) { value.auto_resolve_selection = net::galactic_lobby_auto_resolve_rules(true, true); }));
    {
        const auto room = host_edit("switching cheats on", false, [](auto& value) { value.cheats_permitted = true; });
        expect(!room->host().start(room->revision()), "Start waits until the guest accepts a game with cheats");
    }
    { // an AI player in place of a free player row, and cheats switched off again
        auto locals = two_peers(); const auto room = opened(locals);
        auto edited = rows_of(*room); edited.rows[2].human = true; edited.cheats_permitted = true;
        require(room->host().set_game(require(net::encode_galactic_lobby_game(edited)), room->revision())); room->rounds(3); room->all_ready();
        edited.rows[2].human = false;
        require(room->host().set_game(require(net::encode_galactic_lobby_game(edited)), room->revision())); room->rounds(3);
        accepted(*room, true, "adding an AI player");
        edited.cheats_permitted = false;
        require(room->host().set_game(require(net::encode_galactic_lobby_game(edited)), room->revision())); room->rounds(3);
        accepted(*room, true, "switching cheats off");
    }
    for (const unsigned mover : {0U, 1U}) { // the host or the guest takes the third faction, and the first two sides are renumbered
        auto locals = two_peers(); const auto room = opened(locals); auto choice = room->host().snapshot().seats[mover].selection;
        choice.slot = 3; choice.faction = rows_of(*room).rows[2].faction;
        require(room->host().assign(mover, choice, 3, room->revision())); room->rounds(3);
        expect(room->host().snapshot().seats[mover].selection.slot == 3 && room->host().snapshot().seats[mover].player == 3, "the player moved to the third faction");
        accepted(*room, true, mover == 0 ? "the host's own faction change (and the side it moves)" : "the guest's own faction change");
    }
    { // colour and team: any difference in a seat's own choice, compared directly because a campaign room gives both itself
        auto locals = locals_of(2); GcRoom room(locals, two_side_options(*locals[0]), 1); room.admit(1, 2, "guest"); room.all_ready();
        auto choice = room.host().snapshot().seats[1].selection; choice.colour = 5;
        room.round(2000);
        require(room.sessions[1].request(net::LobbyAction::select, room.revision(), choice)); room.rounds(3);
        expect(room.host().snapshot().seats[1].selection.colour == 5, "the guest's colour changed");
        accepted(room, true, "a colour change");
    }
    { // another campaign, with the same factions so nothing but the campaign differs
        std::vector<std::shared_ptr<Local>> locals;
        for (int i = 0; i < 2; ++i) {
            auto data = make_data({}); auto second = data.campaigns.front(); second.name = "Second"; data.campaigns.push_back(second);
            locals.push_back(std::make_shared<Local>(std::move(data)));
        }
        GcRoom room(locals, two_side_options(*locals[0]), 1); room.admit(1, 2, "guest"); room.all_ready();
        auto other = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
        other.campaign = other.campaign == "Second" ? "Multiplayer" : "Second";
        require(room.host().set_game(require(net::encode_galactic_lobby_game(other)), room.revision())); room.rounds(3);
        accepted(room, false, "another campaign");
        expect(!room.host().start(room.revision()), "Start waits until the guest accepts the new campaign");
    }
}

// #6609: an Accept that crosses an edit on its way to the host counts, unless that edit withdrew the acceptances.
void campaign_accept_crosses_edits() {
    for (const bool cheats : {false, true}) {
        auto locals = locals_of(2); GcRoom room(locals, two_side_options(*locals[0]), 1); room.admit(1, 2, "guest"); room.round(2000);
        const auto base = room.revision();
        auto edited = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
        if (cheats) edited.cheats_permitted = true; else edited.pending_retreat = !edited.pending_retreat;
        require(room.host().set_game(require(net::encode_galactic_lobby_game(edited)), base));
        require(room.sessions[1].request(net::LobbyAction::ready, base)); // the guest has not seen the edit yet
        room.rounds(4);
        const auto notice = room.sessions[1].notice();
        expect(room.revision() == base + 1 && room.host().snapshot().seats[1].ready != cheats, "#6609 a crossing Accept counts unless the edit asks for a new one");
        expect(room.sessions[1].snapshot() == room.host().snapshot(), "#6609 both peers hold the same room after the crossing");
        expect((notice && notice->reason == net::LobbyReason::stale_revision
            && notice->message.find("before your Accept arrived") != std::string::npos) == cheats, "#6609 a refused crossing Accept says why in plain words");
    }
}

// #12057 review: a guest's own last click decides, also when it crosses a host edit that keeps the acceptances. Every case runs
// before the verdict, so one failure does not hide the others.
void campaign_clicks_cross_neutral_edits() {
    std::string wrong;
    const auto check = [&](const bool holds, const std::string& what) { if (!holds) wrong += "\n  " + what; };
    const auto edit = [](GcRoom& room) { // the retreat rule, which keeps every acceptance
        auto edited = require(net::decode_galactic_lobby_game(room.host().snapshot().game)); edited.pending_retreat = !edited.pending_retreat;
        require(room.host().set_game(require(net::encode_galactic_lobby_game(edited)), room.revision()));
    };
    const auto guest = [](GcRoom& room) { return room.host().snapshot().seats[1]; };
    const auto accepts_again = [&](GcRoom& room, const std::string& what) {
        check(room.sessions[1].snapshot() == room.host().snapshot(), what + ": both peers hold the same room");
        if (room.host().snapshot().phase != net::LobbyPhase::staging || room.host().start_pending() || room.host().start(room.revision())) {
            check(false, what + ": Start waits for the guest"); return;
        }
        room.round(2000);
        require(room.sessions[1].request(net::LobbyAction::ready, room.revision())); room.rounds(3);
        check(guest(room).ready, what + ": an Accept of the room as it is now counts");
    };
    for (const bool started : {false, true}) { // Cancel behind an edit, and behind an edit and the host's Start
        auto locals = locals_of(2); GcRoom room(locals, two_side_options(*locals[0]), 1); room.admit(1, 2, "guest"); room.all_ready(); room.round(2000);
        const std::string what = started ? "Cancel crossing an edit and Start" : "Cancel crossing an edit";
        const auto base = room.revision();
        edit(room);
        if (started) require(room.host().start(room.revision()));
        require(room.sessions[1].request(net::LobbyAction::unready, base)); room.rounds(4);
        check(!guest(room).ready, what + " withdraws the acceptance");
        check(room.host().snapshot().phase == net::LobbyPhase::staging && !room.host().start_pending(), what + ": the room is open again");
        accepts_again(room, what);
    }
    const auto third_faction = [](GcRoom& room) {
        const auto options = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
        auto choice = room.host().snapshot().seats[1].selection; choice.slot = 3; choice.faction = options.rows[2].faction; return choice;
    };
    for (const bool accepted : {false, true}) { // pick a faction and accept, or pick another one after accepting
        std::vector<std::shared_ptr<Local>> locals;
        for (int i = 0; i < 2; ++i) locals.push_back(std::make_shared<Local>(make_wide_data(3, 1)));
        GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed)), 1);
        room.admit_newcomer(1, "guest"); if (accepted) room.all_ready(); room.round(2000);
        const std::string what = accepted ? "a faction pick after Accept, crossing an edit" : "a faction pick and Accept crossing an edit";
        const auto base = room.revision(); const auto choice = third_faction(room);
        edit(room);
        require(room.sessions[1].request(net::LobbyAction::select, base, choice));
        if (!accepted) require(room.sessions[1].request(net::LobbyAction::ready, base));
        room.rounds(4);
        check(guest(room).selection.slot != 3 && !guest(room).ready, what + ": the guest is not accepted on the faction it left");
        accepts_again(room, what);
    }
    { // a pick the current room refuses, behind a join, which makes nothing stale
        auto locals = locals_of(3); GcRoom room(locals, two_side_options(*locals[0]), 1); room.admit(1, 2, "guest"); room.round(2000);
        const auto base = room.revision(); auto choice = guest(room).selection; choice.slot = 9;
        require(room.sessions[1].request(net::LobbyAction::select, base, choice));
        require(room.sessions[1].request(net::LobbyAction::ready, base));
        room.admit(2, 1, "third"); room.rounds(1);
        check(guest(room).selection.slot == 2 && !guest(room).ready, "an invalid pick and Accept crossing a join: the guest is not accepted on the old choice");
        accepts_again(room, "an invalid pick and Accept crossing a join");
    }
    { // a new name is no match choice: its refusal takes no acceptance away
        auto locals = locals_of(2); GcRoom room(locals, two_side_options(*locals[0]), 1); room.admit(1, 2, "guest"); room.all_ready(); room.round(2000);
        const auto base = room.revision(); auto choice = guest(room).selection; choice.name = "renamed";
        edit(room);
        require(room.sessions[1].request(net::LobbyAction::select, base, choice)); room.rounds(4);
        check(guest(room).ready, "a refused new name keeps the acceptance");
    }
    expect(wrong.empty(), "#12057 a crossing click left the guest in a state it did not choose:" + wrong);
}

void saved_mapping_clears_every_acceptance() {
    auto locals = locals_of(2);
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1);
    room.admit(1, 2, "guest");
    room.all_ready();
    auto assignments = room.host().snapshot().seats;
    expect(std::all_of(assignments.begin(), assignments.end(), [](const auto& row) { return row.ready; }),
        "the guest accepted and the host is ready before saved mapping changes");
    const auto first = assignments[0].selection;
    assignments[0].selection = assignments[1].selection; assignments[0].selection.name = first.name;
    assignments[1].selection = first; assignments[1].selection.name = "guest";
    assignments[0].player = 2; assignments[1].player = 1;
    require(room.host().configure_game(room.host().snapshot().game, assignments, room.revision(), net::LobbyReadyEffect::reset));
    room.rounds(3);
    for (const auto& session : room.sessions)
        expect(session.snapshot().seats[0].ready && !session.snapshot().seats[1].ready,
            "atomic saved faction mapping clears the guest's prior acceptance on both peers; the host needs none");
}

// The host switches a playable row Open <-> AI; a joined peer sees each edit and cannot be left on an AI row.
void host_toggles_row_open_ai() {
    auto locals = locals_of(2);
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1);
    room.admit(1, 1, "guest");
    const auto toggled = [&](bool human) {
        auto edited = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
        edited.rows[1].human = human; // EMPIRE
        return edited;
    };
    require(room.host().set_game(require(net::encode_galactic_lobby_game(toggled(false))), room.revision())); room.rounds(3);
    expect(!require(net::decode_galactic_lobby_game(room.sessions[1].snapshot().game)).rows[1].human, "the guest sees the Empire row switched to AI");
    require(room.host().set_game(require(net::encode_galactic_lobby_game(toggled(true))), room.revision())); room.rounds(3);
    expect(require(net::decode_galactic_lobby_game(room.sessions[1].snapshot().game)).rows[1].human, "AI -> Open frees the row again");
    // A guest holding the row blocks the switch to AI.
    auto other = locals_of(2);
    GcRoom held(other, two_side_options(*other[0]), 1);
    held.admit(1, 2, "guest");
    expect(!held.host().set_game(require(net::encode_galactic_lobby_game([&] {
        auto edited = require(net::decode_galactic_lobby_game(held.host().snapshot().game)); edited.rows[1].human = false; return edited; }())),
        held.revision()), "a row a guest holds cannot become AI");
    // Both humans on Rebel, Empire host-toggled to AI, on the highest seed the AI perception accepts: the peers agree on the AI setup.
    auto fresh = locals_of(2);
    auto start = two_side_options(*fresh[0]);
    start.seed = std::numeric_limits<std::uint32_t>::max();
    GcRoom ai_room(fresh, start, 1);
    ai_room.admit(1, 1, "guest");
    auto ai_empire = require(net::decode_galactic_lobby_game(ai_room.host().snapshot().game));
    ai_empire.rows[1].human = false;
    require(ai_room.host().set_game(require(net::encode_galactic_lobby_game(ai_empire)), ai_room.revision())); ai_room.rounds(3);
    ai_room.all_ready();
    ai_room.commit();
    check_committed(ai_room, "highest 32-bit seed", 2, std::numeric_limits<std::uint32_t>::max());
}

void nine_seat_room() {
    auto locals = locals_of(9);
    const auto options = coop_options(*locals[0]);
    GcRoom room(locals, options, 1);
    for (unsigned peer = 1; peer < 9; ++peer) room.admit(peer, 1, "p" + std::to_string(peer));
    expect(room.host().snapshot().seats.size() == 9 && room.sessions[8].snapshot() == room.host().snapshot(), "a nine-seat GC room stages");
    // Ready and Start run the offer's own rules: nine humans cannot start (at most eight human seats).
    room.round(2000);
    expect(!room.host().request(net::LobbyAction::ready, room.revision()), "nine humans are refused at Ready");
    const auto refusal = net::validate_galactic_lobby(room.host().snapshot(), true, locals[0]->catalog());
    expect(!refusal && refusal.error().message.find("at most 8 human seats") != std::string::npos, "the refusal names the human seat limit");
    expect(room.host().snapshot().phase == net::LobbyPhase::staging, "a refused Ready leaves the room staging");
    require(room.host().kick(8, room.revision())); room.rounds(4);
    expect(room.host().snapshot().seats.size() == 8, "the host removes the ninth seat");
    room.drop_last();
    room.commit();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    const auto payload = require(net::decode_galactic_setup(results[0].setup().offer().setup));
    expect(results.size() == 8 && payload.roster.teams.size() == 1 && payload.roster.seats.size() == 10 && results[0].setup().offer().seats.size() == 8,
        "eight humans on one side against two AI factions");
    for (unsigned peer = 0; peer < 8; ++peer) {
        expect(results[peer].setup().adapter().state_hash() == hex(payload.roster.tick_zero), "peer " + std::to_string(peer) + " reached the agreed tick zero");
        expect(room.peers[peer].agreement()->content == room.peers[0].agreement()->content, "peer " + std::to_string(peer) + " derived the same identities");
    }
}

// ---- D8 (#8071): a row for every playable faction; a player takes a row to make it human ----

// The pure placement rule and the room's planned rows, on the stock shape (three playable factions and a neutral one).
void d8_default_rows_and_placement() {
    Local stock;
    stock.data.factions[2].is_playable = true; // REBEL, EMPIRE and UNDERWORLD
    const auto catalog = stock.catalog();
    const auto& campaign = catalog.front();
    const auto options = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed));
    expect(options.rows.size() == 4 && options.rows[0].human && !options.rows[1].human && !options.rows[2].human && !options.rows[3].human,
        "a new room plans the host's row only; every other playable faction starts as an AI faction");
    const auto two = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed, 3, 2));
    expect(two.rows[0].human && two.rows[1].human && !two.rows[2].human, "a caller may still plan two rows");
    const auto many = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed, 3, 99));
    expect(many.rows[0].human && many.rows[1].human && many.rows[2].human && !many.rows[3].human,
        "planned rows are bounded by the campaign's playable factions, never the neutral one");
    const auto none = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed, 3, 0));
    expect(none.rows[0].human && !none.rows[1].human, "a room always plans the host's row");

    const auto room = snapshot_of(options, {seat_of(0, 1, options, 1, "host")});
    expect(net::galactic_lobby_newcomer_row(options, campaign, room) == std::optional<gc::PlayerId>{2},
        "a newcomer claims the first playable faction that is still an AI faction");
    auto planned = options; planned.rows[2].human = true;
    expect(net::galactic_lobby_newcomer_row(planned, campaign, snapshot_of(planned, {seat_of(0, 1, planned, 1, "host")}))
            == std::optional<gc::PlayerId>{3},
        "a row the host planned and nobody holds comes before an AI faction");
    auto held = options; held.rows[1].human = held.rows[2].human = true;
    expect(net::galactic_lobby_newcomer_row(held, campaign, snapshot_of(held, {seat_of(0, 1, held, 1, "a"), seat_of(1, 2, held, 2, "b"),
        seat_of(2, 3, held, 3, "c")})) == std::optional<gc::PlayerId>{1},
        "with every faction held the newcomer shares the emptiest row (a co-op seat)");
    auto coop = campaign; coop.single_player_rules = true;
    const auto coop_room = require(net::default_galactic_lobby_options(coop, difficulty, match_seed, 3, 3));
    expect(coop_room.rows[0].human && !coop_room.rows[1].human, "a co-op campaign plans exactly one row");
    expect(net::galactic_lobby_newcomer_row(coop_room, coop, snapshot_of(coop_room, {seat_of(0, 1, coop_room, 1, "host")}))
            == std::optional<gc::PlayerId>{1},
        "a co-op campaign seats the newcomer beside the host, never on an AI faction");
    expect(net::galactic_lobby_newcomer_row(options, campaign, net::LobbySnapshot{}).has_value(),
        "a room with a planned row always has a place for a newcomer");
    auto no_rows = options; for (auto& row : no_rows.rows) row.human = false;
    expect(!net::galactic_lobby_newcomer_row(no_rows, campaign, room).has_value(), "a room with no planned row has no place");
}

// Three peers on the stock shape: each newcomer takes the next faction, a leaver gives its faction back to the AI, no join or
// leave withdraws another player's acceptance, and the room starts with three human sides.
void d8_three_peer_lobby() {
    // Three playable factions, one AI faction and a neutral one.
    const auto three = [] {
        std::vector<std::shared_ptr<Local>> locals;
        for (int i = 0; i < 3; ++i) locals.push_back(std::make_shared<Local>(make_wide_data(3, 1)));
        return locals;
    };
    const auto rows_of = [](GcRoom& room) { return require(net::decode_galactic_lobby_game(room.host().snapshot().game)); };
    {
        auto locals = three();
        GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed)), 1);
        expect(room.host().snapshot().seats.size() == 1 && rows_of(room).rows[0].human && !rows_of(room).rows[1].human,
            "the room opens with the host's row planned and the other playable factions as AI");
        expect(room.admit_newcomer(1, "guest") == 2U, "the first guest takes the Empire row");
        auto planned = rows_of(room);
        expect(planned.rows[0].human && planned.rows[1].human && !planned.rows[2].human
                && room.host().snapshot().seats[1].selection.team == 2 && room.host().snapshot().seats[1].selection.faction == "PLAYER_2",
            "claiming the row plans it: a second human side");
        // Ready for both seats; the third player's claim of the last faction moves no side, so both stay ready.
        room.round(2000);
        require(room.sessions[0].request(net::LobbyAction::ready, room.revision()));
        require(room.sessions[1].request(net::LobbyAction::ready, room.revision()));
        room.rounds(3);
        expect(room.host().snapshot().seats[0].ready && room.host().snapshot().seats[1].ready, "host and guest are ready");
        expect(room.admit_newcomer(2, "third") == 3U, "the second guest takes the Underworld row");
        const auto after = room.host().snapshot();
        expect(after.seats.size() == 3 && after.seats[0].ready && after.seats[1].ready && !after.seats[2].ready,
            "a claim that moves no other seat's side keeps their ready");
        expect(after.seats[2].selection.team == 3 && rows_of(room).rows[2].human, "the third human side is planned");
        expect(net::validate_galactic_lobby(after, true, locals[0]->catalog()).has_value(), "three human sides validate at Start");
        // The guest on the second side leaves: its row is an AI faction again and the third side moves up to the second.
        room.round(2000);
        require(room.sessions[2].request(net::LobbyAction::ready, room.revision()));
        room.rounds(3);
        require(room.sessions[1].request(net::LobbyAction::leave, room.revision()));
        room.rounds(4);
        const auto left = room.host().snapshot();
        const auto left_rows = rows_of(room);
        expect(left.seats.size() == 2 && left_rows.rows[0].human && !left_rows.rows[1].human && left_rows.rows[2].human,
            "a leaver's row goes back to the AI");
        expect(left.seats[1].selection.slot == 3 && left.seats[1].selection.team == 2 && left.seats[0].ready && left.seats[1].ready,
            "a leave that moves another player's side keeps that player's acceptance");
        expect(net::validate_galactic_lobby(left, false, locals[0]->catalog()).has_value(), "the room after a leave validates");
    }
    {
        // A claim of an earlier faction moves the host's side: the host stays ready (#8887) and so does the unmoved guest.
        auto locals = three();
        auto options = require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed));
        options.rows[0].human = false; options.rows[2].human = true; // the host plays the third faction
        GcRoom room(locals, options, 3);
        expect(room.admit_newcomer(1, "guest") == 1U, "the first newcomer takes the first AI faction");
        room.round(2000);
        require(room.sessions[0].request(net::LobbyAction::ready, room.revision()));
        require(room.sessions[1].request(net::LobbyAction::ready, room.revision()));
        room.rounds(3);
        expect(room.host().snapshot().seats[0].ready && room.host().snapshot().seats[1].ready
                && room.host().snapshot().seats[0].selection.team == 2 && room.host().snapshot().seats[1].selection.team == 1,
            "host and guest are ready on sides two and one");
        expect(room.admit_newcomer(2, "third") == 2U, "the second newcomer takes the remaining faction between them");
        const auto after = room.host().snapshot();
        expect(after.seats[0].selection.team == 3 && after.seats[1].selection.team == 1 && after.seats[2].selection.team == 2,
            "the sides follow the faction order");
        expect(after.seats[0].ready && after.seats[1].ready && !after.seats[2].ready,
            "a join that moves a side keeps every acceptance; only the newcomer has yet to accept");
    }
    {
        // Three real peers start: three human sides in the offer, one tick-zero digest on every peer.
        auto locals = three();
        GcRoom room(locals, require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed)), 1);
        room.admit_newcomer(1, "guest");
        room.admit_newcomer(2, "third");
        room.commit();
        std::vector<net::LobbyResult> results;
        for (auto& session : room.sessions) results.push_back(require(session.take_result()));
        const auto payload = require(net::decode_galactic_setup(results[0].setup().offer().setup));
        expect(payload.roster.teams.size() == 3 && payload.roster.seats.size() == 4 && results[0].setup().offer().seats.size() == 3,
            "the room's Start hands three human sides to setup, one AI faction left");
        for (std::size_t peer = 0; peer < results.size(); ++peer) {
            expect(results[peer].setup().adapter().completed_tick() == 0, "the barrier never steps tick one");
            expect(results[peer].setup().adapter().state_hash() == hex(payload.roster.tick_zero),
                "peer " + std::to_string(peer) + " reached the agreed tick zero");
            expect(room.peers[peer].agreement()->content == room.peers[0].agreement()->content, "every peer derived the same identities");
        }
    }
}

// The made-up eight-faction campaign: eight rows, eight planned sides, a ninth seat cannot be a ninth side.
void d8_eight_faction_campaign() {
    const auto wide = [] { return std::make_shared<Local>(make_wide_data(8, 1)); };
    std::vector<std::shared_ptr<Local>> locals;
    for (int i = 0; i < 9; ++i) locals.push_back(wide());
    const auto catalog = locals[0]->catalog();
    const auto& campaign = catalog.front();
    expect(campaign.factions.size() == 10, "eight playable factions, one AI faction and a neutral one");
    GcRoom room(locals, require(net::default_galactic_lobby_options(campaign, difficulty, match_seed)), 1);
    for (unsigned peer = 1; peer < 8; ++peer)
        expect(room.admit_newcomer(peer, "p" + std::to_string(peer)) == peer + 1U, "each newcomer takes the next faction");
    const auto options = require(net::decode_galactic_lobby_game(room.host().snapshot().game));
    for (std::size_t row = 0; row < 8; ++row) expect(options.rows[row].human, "all eight playable rows are human sides");
    expect(!options.rows[8].human && !options.rows[9].human, "the AI-only and neutral rows stay AI");
    const auto full = room.host().snapshot();
    expect(full.seats.size() == 8 && full.seats[7].selection.team == 8, "eight seats, eight sides");
    expect(net::validate_galactic_lobby(full, true, catalog).has_value(), "eight human sides validate at Start");
    const auto draft = require(net::galactic_roster_draft(full, catalog));
    expect(draft.teams.size() == 8 && draft.seats.size() == 9, "the roster has eight human sides and the AI faction");
    // The ninth peer finds no free faction: it shares a row, which the human seat limit refuses at Ready and Start, with the reason.
    expect(room.admit_newcomer(8, "ninth") == 1U, "with every playable faction held, the ninth seat is a co-op seat on the first row");
    const auto nine = room.host().snapshot();
    expect(net::validate_galactic_lobby(nine, false, catalog).has_value(), "staging holds the ninth seat");
    const auto refusal = net::validate_galactic_lobby(nine, true, catalog);
    expect(!refusal && refusal.error().message.find("at most 8 human seats") != std::string::npos
            && refusal.error().message.find("second one") != std::string::npos,
        "Ready and Start say that no faction can take a second player once all eight have one");
}

// A ninth playable faction: the human side ceiling is what stops a ninth side, not the campaign's playable count.
void d8_side_ceiling() {
    Local wide(make_wide_data(9, 0));
    const auto catalog = wide.catalog();
    const auto& campaign = catalog.front();
    const auto options = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed, 3, 8));
    for (std::size_t row = 0; row < 8; ++row) expect(options.rows[row].human, "eight sides are planned");
    expect(!options.rows[8].human, "the ninth playable faction stays AI");
    std::vector<net::LobbySeat> seats;
    for (std::uint32_t peer = 0; peer < 8; ++peer) seats.push_back(seat_of(peer, peer + 1, options, peer + 1, "p" + std::to_string(peer)));
    const auto before = snapshot_of(options, seats);
    const auto moved_row = net::galactic_lobby_options_with_seat_on(options, campaign, before, 7, 9);
    expect(moved_row.has_value() && !moved_row->rows[7].human && moved_row->rows[8].human, "a seat moving to the ninth faction closes the row it leaves");
    auto shared = seats; shared.push_back(seat_of(8, 9, options, 8, "ninth"));
    const auto refused_move = net::galactic_lobby_options_with_seat_on(options, campaign, snapshot_of(options, shared), 7, 9);
    expect(!refused_move.has_value(), "a ninth side is refused while another seat still holds the row the seat leaves");
    auto candidate = snapshot_of(options, shared);
    candidate.seats[7].selection.slot = 9; candidate.seats[7].selection.faction = "PLAYER_9"; candidate.seats[7].selection.team = 0;
    const auto refusal = net::follow_galactic_choice(snapshot_of(options, shared), candidate, 7, catalog);
    expect(!refusal && refusal.error().message.find("at most 8 human sides") != std::string::npos,
        "the refusal names the ceiling");
    auto nine = options; nine.rows[8].human = true;
    expect(refused(snapshot_of(nine, {}), false, catalog, "at most 8 human sides"), "nine planned sides are refused");
    const auto offered = eawr::viewer::galactic::faction_choices(options, eawr::data::Catalog{}, nullptr, campaign,
        snapshot_of(options, shared), 7);
    expect(offered.size() == 8, "the dropdown lists no faction that would make a ninth side");
}

// D8 (#8071), review fix: a dialog with fewer player rows than the campaign has factions never seats a player on a row it does not draw.
// A campaign switch in staging with guests seated: every guest keeps (claims) a row of its own; only a co-op campaign, or a room with no
// row left on the dialog, shares the host's row.
void d8_campaign_switch() {
    {
        Local stock(make_wide_data(3, 1));
        const auto catalog = stock.catalog();
        const auto& campaign = catalog.front();
        const auto fresh = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed));
        auto room = snapshot_of(fresh, {seat_of(0, 1, fresh, 1, "host"), seat_of(1, 2, fresh, 1, "g1"), seat_of(2, 3, fresh, 1, "g2")});
        const auto switched = net::galactic_lobby_reseat(fresh, campaign, room, 9);
        expect(switched.has_value() && switched->slots.size() == 3, "a switch re-seats every seat");
        if (switched) {
            expect(switched->slots[0] == 1U && switched->slots[1] == 2U && switched->slots[2] == 3U,
                "the host takes the first planned row and each guest a row of its own, not the host's");
            std::size_t humans{};
            for (const auto& row : switched->options.rows) humans += row.human ? 1U : 0U;
            expect(humans == 3, "the rows the guests claimed are planned: three human sides");
        }
        // With two seats only two rows are planned.
        auto two = snapshot_of(fresh, {seat_of(0, 1, fresh, 1, "host"), seat_of(1, 2, fresh, 1, "g1")});
        const auto pair = net::galactic_lobby_reseat(fresh, campaign, two, 9);
        expect(pair && pair->slots[0] == 1U && pair->slots[1] == 2U, "one guest: its own row");
        // A co-op campaign is one side: every seat shares the host's row.
        auto coop = campaign;
        coop.single_player_rules = true;
        const auto coop_fresh = require(net::default_galactic_lobby_options(coop, difficulty, match_seed));
        const auto shared = net::galactic_lobby_reseat(coop_fresh, coop, room, 9);
        expect(shared && shared->slots[0] == shared->slots[1] && shared->slots[1] == shared->slots[2], "a co-op campaign seats everyone on the host's row");
    }
    {
        // A campaign with fewer playable factions than seated players (#8130: the switch is no longer refused): the host and the first guest
        // take the two rows, the others share a planned row; nobody is left without one.
        Local small(make_wide_data(2, 1));
        const auto catalog = small.catalog();
        const auto& campaign = catalog.front();
        const auto fresh = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed));
        std::vector<net::LobbySeat> seats{seat_of(0, 1, fresh, 1, "host")};
        for (std::uint32_t peer = 1; peer <= 3; ++peer) seats.push_back(seat_of(peer, peer + 1, fresh, 1, "g" + std::to_string(peer)));
        const auto room = snapshot_of(fresh, std::move(seats));
        const auto switched = net::galactic_lobby_reseat(fresh, campaign, room, 9);
        expect(switched.has_value() && switched->slots.size() == 4, "four players on a two faction campaign are all placed");
        if (switched) {
            std::size_t humans{};
            for (const auto& row : switched->options.rows) humans += row.human ? 1U : 0U;
            expect(humans == 2 && switched->slots[0] == 1U && switched->slots[1] == 2U
                    && switched->slots[2] >= 1U && switched->slots[2] <= 2U && switched->slots[3] >= 1U && switched->slots[3] <= 2U,
                "two planned rows, the host and the first guest on their own, the rest share one");
        }
    }
    {
        // Eight playable factions on a four row dialog: three rows of their own, then shared rows; nobody on a hidden row.
        Local wide(make_wide_data(8, 1));
        const auto catalog = wide.catalog();
        const auto& campaign = catalog.front();
        const auto fresh = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed));
        std::vector<net::LobbySeat> seats{seat_of(0, 1, fresh, 1, "host")};
        for (std::uint32_t peer = 1; peer <= 4; ++peer) seats.push_back(seat_of(peer, peer + 1, fresh, 1, "g" + std::to_string(peer)));
        const auto room = snapshot_of(fresh, std::move(seats));
        const auto switched = net::galactic_lobby_reseat(fresh, campaign, room, 4);
        expect(switched.has_value(), "five seats on a four row dialog are placed");
        if (switched) {
            std::size_t humans{};
            for (const auto& row : switched->options.rows) humans += row.human ? 1U : 0U;
            expect(humans == 3 && switched->slots[1] == 2U && switched->slots[2] == 3U && switched->slots[3] <= 3U && switched->slots[4] <= 3U,
                "three rows of their own, the rest share a drawn row");
        }
    }
}

// #8497, #8820: the host's pump seats a newcomer through galactic_lobby_admission_row. Every campaign room's transport is the seat limit (here
// eight) and the transport bounds a versus room, so a three faction room admits eight humans: the ones past the third share a side.
// The joins below are the pump's: one newcomer at a time on the room as it stands, a claimed AI faction planned with its seat.
std::optional<gc::PlayerId> pump_join(net::GalacticLobbyOptions& options, std::vector<net::LobbySeat>& seats, const gc::MpLobbyCampaign& campaign,
    const std::uint32_t capacity, const bool staged, const std::size_t dialog_rows) {
    auto room = snapshot_of(options, seats);
    room.capacity = capacity;
    const auto row = net::galactic_lobby_admission_row(options, campaign, room, staged, dialog_rows);
    if (!row) return std::nullopt;
    for (auto& candidate : options.rows) if (candidate.player == *row) candidate.human = true;
    const auto peer = static_cast<std::uint32_t>(seats.size());
    seats.push_back(seat_of(peer, peer + 1U, options, *row, "p" + std::to_string(peer)));
    return row;
}

void d8_admission_with_reserved_capacity() {
    Local few(make_wide_data(3, 0));
    const auto catalog = few.catalog();
    const auto& campaign = catalog.front();
    const auto fresh = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed));
    // A multiplayer room of three factions, on a transport of three and on the seat limit (8, #8820).
    std::vector<std::optional<gc::PlayerId>> seated[2];
    std::size_t index = 0;
    for (const std::uint32_t capacity : {3U, 8U}) {
        auto options = fresh;
        std::vector<net::LobbySeat> seats{seat_of(0, 1, options, 1, "host")};
        for (int newcomer = 0; newcomer < 7; ++newcomer) seated[index].push_back(pump_join(options, seats, campaign, capacity, true, 8));
        // The transport (the seat limit) bounds the humans, not the three factions: a room of three refuses the fourth, a room of eight
        // admits all of them.
        expect(seats.size() == capacity, "a three faction room holds " + std::to_string(capacity) + " humans on a transport of " + std::to_string(capacity));
        // A seat leaves: the room has space again and the next newcomer takes the freed row.
        const auto freed = seats.back().player;
        seats.pop_back();
        for (auto& candidate : options.rows)
            if (candidate.player == freed && std::none_of(seats.begin(), seats.end(), [&](const auto& seat) { return seat.selection.slot == freed; }))
                candidate.human = false;
        expect(pump_join(options, seats, campaign, capacity, true, 8) == std::optional<gc::PlayerId>{freed},
            "after a leave the next newcomer takes the freed row on a transport of " + std::to_string(capacity));
        ++index;
    }
    expect(seated[0].size() == 7 && seated[0][0] == std::optional<gc::PlayerId>{2} && seated[0][1] == std::optional<gc::PlayerId>{3}
            && !seated[0][2], "on a transport of three two newcomers claim the AI factions; the next has no room");
    // #8820: on the seat limit, every newcomer is admitted: the two first claim the AI factions, the others share a side (the emptiest row).
    expect(seated[1][0] == std::optional<gc::PlayerId>{2} && seated[1][1] == std::optional<gc::PlayerId>{3}
            && seated[1][2] == std::optional<gc::PlayerId>{1} && seated[1][3] == std::optional<gc::PlayerId>{2},
        "two newcomers claim the AI factions; the third and fourth share a side");
    expect(std::all_of(seated[1].begin(), seated[1].end(), [](const auto& row) { return row.has_value(); }),
        "all seven newcomers of a three faction room are admitted on a transport of eight");
    // The fourth joiner of a three faction campaign: admitted by the staged room, shares a side, and the list shows 4/8.
    {
        auto options = fresh;
        std::vector<net::LobbySeat> seats{seat_of(0, 1, options, 1, "host")};
        pump_join(options, seats, campaign, 8, true, 8); pump_join(options, seats, campaign, 8, true, 8);
        auto room = snapshot_of(options, seats);
        room.capacity = 8;
        expect(room.seats.size() == 3, "three humans hold the three factions");
        const auto fourth = net::galactic_lobby_admission_row(options, campaign, room, true, 8);
        expect(fourth.has_value(), "the staged room admits the fourth human of a three faction campaign");
        expect(fourth && *fourth >= 1 && *fourth <= 3, "the fourth human shares one of the three sides");
        expect(net::galactic_lobby_admission_row(options, campaign, room, false, 8).has_value(), "a fixed roster (not staged) admits the same");
        const auto joined = pump_join(options, seats, campaign, 8, true, 8);
        expect(joined == fourth, "the pump seats the fourth human on the row the admission chose");
        expect(std::count_if(seats.begin(), seats.end(), [&](const auto& seat) { return seat.selection.slot == *joined; }) == 2,
            "that side now has two humans (a co-op pair)");
        expect(std::count_if(options.rows.begin(), options.rows.end(), [](const auto& row) { return row.human; }) == 3,
            "the human sides stay the three factions");
        expect(seats.size() == 4 && net::galactic_lobby_max_humans(campaign, 8) == 8, "the room list shows 4/8");
    }
    // #8853: a co-op campaign of the same catalog holds the seat limit too: every human sits on the one side, whatever the dialog rows.
    auto coop = campaign;
    coop.single_player_rules = true;
    {
        auto options = require(net::default_galactic_lobby_options(coop, difficulty, match_seed));
        std::vector<net::LobbySeat> seats{seat_of(0, 1, options, 1, "host")};
        const auto slots = net::galactic_lobby_max_humans(coop, 8);
        expect(slots == 8, "a co-op campaign holds eight humans, not the dialog rows its campaign leaves free");
        for (std::uint32_t newcomer = 1; newcomer < slots; ++newcomer)
            expect(pump_join(options, seats, coop, 8, true, 8) == std::optional<gc::PlayerId>{1}, "a co-op newcomer sits beside the host");
        expect(seats.size() == slots && !pump_join(options, seats, coop, 8, true, 8).has_value(), "the co-op room refuses the ninth human");
    }
}

// #8820: a campaign room is opened at the seat limit (eight) whatever the campaign, LAN and online alike. The relay publishes the room's
// transport size and the online list shows it, so a three faction multiplayer room reads N/8 and no campaign pick changes the room.
void d8_room_capacity_is_the_seat_limit() {
    Local few(make_wide_data(3, 0));
    const auto catalog_few = few.catalog();
    auto coop = catalog_few.front();
    coop.name = "Co-op campaign";
    coop.single_player_rules = true;
    expect(net::galactic_lobby_room_capacity(9) == 8, "a room never opens above the eight human seats");
    expect(net::galactic_lobby_room_capacity(8) == 8, "the seat limit is eight");
    expect(net::galactic_lobby_room_capacity(5) == 5, "a smaller transport bounds the room");
    // What the list shows and the room admits: eight for a multiplayer campaign and for a co-op one (#8853, a vanilla co-op room read 5).
    expect(net::galactic_lobby_max_humans(catalog_few.front(), net::galactic_lobby_room_capacity(9)) == 8, "a three faction multiplayer room lists N/8");
    expect(net::galactic_lobby_max_humans(coop, net::galactic_lobby_room_capacity(9)) == 8, "a co-op room lists N/8");
    // The campaign pick never resizes the room: the same transport admits what each campaign admits.
    for (std::size_t occupied = 0; occupied <= 8; ++occupied) {
        expect(net::galactic_lobby_has_admission_space(catalog_few.front(), 8, occupied) == (occupied < 8), "a multiplayer campaign admits up to eight");
        expect(net::galactic_lobby_has_admission_space(coop, 8, occupied) == (occupied < 8), "a co-op campaign admits up to eight after a mode switch");
    }
}

// #8557 round 3, item 1, #8820: a saved game's LAN room lists and admits what the host's own picked campaign admits: it never admits more
// players than the room list shows.
void d8_saved_game_admission_bounded_by_listing() {
    Local few(make_wide_data(3, 0));
    const auto catalog_few = few.catalog();
    auto coop = catalog_few.front();
    coop.name = "Co-op campaign";
    coop.single_player_rules = true;
    const std::vector<gc::MpLobbyCampaign> catalog{catalog_few.front(), coop};
    const auto& multiplayer = catalog.front();
    const std::uint32_t reserved = net::galactic_lobby_room_capacity(9);
    // A saved game's LAN room: the host picked the three faction campaign, so the room lists eight (the factions are sides, not seats).
    const auto fresh = require(net::default_galactic_lobby_options(multiplayer, difficulty, match_seed));
    expect(net::galactic_lobby_saved_room_humans(catalog, multiplayer.name, reserved) == 8, "the saved game's room lists the host campaign's eight");
    expect(net::galactic_lobby_saved_room_humans(catalog, coop.name, reserved) == 8, "a host who picked co-op lists eight as well");
    auto options = fresh;
    for (auto& row : options.rows) row.human = true; // a save's rows belong to the save
    std::vector<net::LobbySeat> seats{seat_of(0, 1, options, 1, "host")};
    std::size_t admitted = 0;
    for (std::uint32_t guest = 1; guest <= 9; ++guest) {
        auto room = snapshot_of(options, seats);
        room.capacity = reserved;
        const auto row = net::galactic_lobby_saved_admission_row(options, catalog, multiplayer.name, room, true);
        if (!row) break;
        seats.push_back(seat_of(guest, guest + 1U, options, *row, "g" + std::to_string(guest)));
        ++admitted;
    }
    expect(admitted == 7 && seats.size() == 8, "a saved game's room admits the eight humans it lists: the fourth on shares a side");
    // A leave gives the space back; a fixed-roster room (not staged) is bounded by its transport only, as before.
    seats.pop_back();
    {
        auto room = snapshot_of(options, seats);
        room.capacity = reserved;
        expect(net::galactic_lobby_saved_admission_row(options, catalog, multiplayer.name, room, true).has_value(), "after a leave the saved room has space again");
        seats.push_back(seat_of(2, 3, options, 1, "again"));
        room = snapshot_of(options, seats);
        room.capacity = reserved;
        expect(!net::galactic_lobby_saved_admission_row(options, catalog, multiplayer.name, room, true).has_value(), "and is full again at eight");
        expect(net::galactic_lobby_saved_admission_row(options, catalog, multiplayer.name, room, false).has_value(),
            "a fixed-roster room is not bounded again by the campaign");
    }
}

void d8_dialog_row_limit() {
    // The limit: eight drawn factions on a nine row dialog all fit; nine drawn on a four row dialog keep the last row for the line.
    {
        Local wide(make_wide_data(8, 1));
        const auto catalog = wide.catalog();
        const auto& campaign = catalog.front(); // eight playable, one AI faction (nine drawn) and a neutral one (never drawn)
        expect(net::galactic_lobby_human_row_limit(campaign, 0) == 8, "no dialog: the human side ceiling");
        expect(net::galactic_lobby_human_row_limit(campaign, 9) == 8 && net::galactic_lobby_human_row_limit(campaign, 12) == 8,
            "nine drawn factions on a nine row dialog all fit: the ceiling");
        expect(net::galactic_lobby_human_row_limit(campaign, 4) == 3, "four rows for nine factions: three players and the line");
        expect(net::galactic_lobby_human_row_limit(campaign, 1) == 1, "a one row dialog draws its player and cannot draw a line");
        Local few(make_wide_data(3, 0));
        expect(net::galactic_lobby_human_row_limit(few.catalog().front(), 3) == 3 && net::galactic_lobby_human_row_limit(few.catalog().front(), 4) == 4,
            "three drawn factions on a three row dialog: no row is cut, so no line is kept");
        // #8130, #8820: a room opens at the seat limit whatever its faction count (the factions bound the sides) and starts with the humans present.
        Local one(make_wide_data(1, 2));
        expect(net::galactic_lobby_max_humans(one.catalog().front(), 1) == 2, "a room is for at least two humans");
        expect(net::galactic_lobby_max_humans(one.catalog().front(), 9) == 8, "a one faction campaign still opens at eight: the humans share its side");
        expect(net::galactic_lobby_max_humans(campaign, 9) == 8 && net::galactic_lobby_max_humans(few.catalog().front(), 9) == 8,
            "a room holds eight humans whatever the playable factions, never above eight: no room for nine");
        expect(net::galactic_lobby_max_humans(campaign, 5) == 5, "the transport's seats bound the capacity");
        Local many(make_wide_data(8, 1));
        expect(net::galactic_lobby_max_humans(many.catalog().front(), 12) == 8, "a nine seat map still offers eight at most");
        // A co-op campaign (one side, co-op seats) opens with the seat ceiling: all the humans on one side.
        auto coop = few.catalog().front();
        coop.single_player_rules = true;
        expect(net::galactic_lobby_max_humans(coop, 9) == 8, "a co-op campaign opens with the seat ceiling (#8853)");
        expect(net::galactic_lobby_max_humans(coop, 4) == 4, "the transport's seats still bound a co-op room");
        expect(net::galactic_lobby_max_humans(coop, 12) == 8, "a larger transport never lifts a co-op room above eight");
        const auto reserved = net::galactic_lobby_room_capacity(9);
        expect(reserved == 8, "the room opens at the seat limit before the mode is picked");
        for (std::size_t occupied = 0; occupied <= 5; ++occupied) {
            expect(net::galactic_lobby_has_admission_space(few.catalog().front(), reserved, occupied) == (occupied < 8),
                "a multiplayer room admits up to the seat limit");
            expect(net::galactic_lobby_has_admission_space(few.catalog().front(), 3, occupied) == (occupied < 3),
                "a smaller transport bounds a multiplayer room");
            expect(net::galactic_lobby_has_admission_space(coop, reserved, occupied) == (occupied < 8),
                "co-op admits up to the seat limit after a mode switch");
        }
    }
    // A four row mod dialog on the eight faction campaign, five humans: the room seats the first three on rows of their own; every other
    // joiner shares one of those rows (a co-op seat, drawn), and a claim of a row past the limit is refused with the dialog named.
    {
        std::vector<std::shared_ptr<Local>> locals;
        for (int i = 0; i < 6; ++i) locals.push_back(std::make_shared<Local>(make_wide_data(8, 1)));
        const auto catalog = locals[0]->catalog();
        const auto& campaign = catalog.front();
        const auto options = require(net::default_galactic_lobby_options(campaign, difficulty, match_seed));
        auto room = snapshot_of(options, {seat_of(0, 1, options, 1, "host")});
        auto planned = options;
        const auto seat_in = [&](const net::GalacticLobbyOptions& rows, const net::LobbySnapshot& before, const net::PeerIndex peer) {
            const auto row = net::galactic_lobby_newcomer_row(rows, campaign, before, 4);
            expect(row.has_value(), "a newcomer always has a row");
            auto next = before;
            next.seats.push_back(seat_of(peer, peer + 1, rows, *row, "p" + std::to_string(peer)));
            return std::make_pair(*row, next);
        };
        for (net::PeerIndex peer = 1; peer <= 2; ++peer) {
            const auto [row, next] = seat_in(planned, room, peer);
            expect(row == peer + 1U && !planned.rows[row - 1U].human, "a newcomer claims the next AI faction while the dialog has rows");
            auto candidate = next;
            require(net::follow_galactic_choice(room, candidate, peer, catalog, 4));
            planned = require(net::decode_galactic_lobby_game(candidate.game));
            room = candidate;
        }
        std::size_t humans{};
        for (const auto& row : planned.rows) humans += row.human ? 1U : 0U;
        expect(humans == 3 && !planned.rows[3].human, "three rows are planned; the fourth dialog row is the line");
        // The fourth and fifth humans do not claim a fourth row: they share one that is drawn.
        for (net::PeerIndex peer = 3; peer <= 4; ++peer) {
            const auto [row, next] = seat_in(planned, room, peer);
            expect(row <= 3U && planned.rows[row - 1U].human, "past the limit a newcomer shares a planned row, never claims a hidden one");
            auto candidate = next;
            require(net::follow_galactic_choice(room, candidate, peer, catalog, 4));
            expect(require(net::decode_galactic_lobby_game(candidate.game)) == planned, "a shared row changes no row");
            room = candidate;
        }
        expect(room.seats.size() == 5, "five humans in the room, all on drawn rows");
        for (const auto& seat : room.seats) expect(seat.selection.slot <= 3U, "no seat sits on a row the dialog does not draw");
        // A guest that asks for a hidden faction is refused, with the dialog named; without a dialog the same choice stands.
        auto asking = room;
        asking.seats[4].selection.slot = 6; asking.seats[4].selection.faction = "PLAYER_6"; asking.seats[4].selection.team = 0;
        const auto refusal = net::follow_galactic_choice(room, asking, 4, catalog, 4);
        expect(!refusal && refusal.error().message.find("draws only 3 player rows") != std::string::npos,
            "the claim of a hidden row is refused with the window's row count named");
        auto without = room;
        without.seats[4].selection.slot = 6; without.seats[4].selection.faction = "PLAYER_6"; without.seats[4].selection.team = 0;
        expect(net::follow_galactic_choice(room, without, 4, catalog).has_value(), "no dialog, no limit: the same claim is allowed");
        expect(!net::galactic_lobby_options_with_seat_on(planned, campaign, room, 4, 6, 4).has_value()
                && net::galactic_lobby_options_with_seat_on(planned, campaign, room, 4, 6).has_value(),
            "the faction list offers no hidden row to a window that cannot draw it");
        // The room's own validation (a host edit that plans a fourth row, a loaded save) is refused the same way.
        auto fourth = planned; fourth.rows[3].human = true;
        const auto check = net::validate_galactic_lobby(snapshot_of(fourth, {}), false, catalog, 4);
        expect(!check && check.error().message.find("draws only 3 player rows") != std::string::npos, "a fourth planned row is refused by the room");
        expect(net::validate_galactic_lobby(snapshot_of(fourth, {}), false, catalog).has_value(), "the same room validates without a dialog limit");
        expect(net::validate_galactic_lobby(snapshot_of(planned, {}), false, catalog, 4).has_value(), "three rows validate on four");
    }
}

void two_sides_with_extra_ai() {
    // Eight seats on two human sides (up to the human limit), one more faction left to the AI.
    auto locals = locals_of(8);
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1);
    for (unsigned peer = 1; peer < 8; ++peer) room.admit(peer, peer % 2 == 0 ? 1 : 2, "p" + std::to_string(peer));
    room.commit();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    const auto payload = require(net::decode_galactic_setup(results[0].setup().offer().setup));
    expect(payload.roster.teams.size() == 2 && results[0].setup().offer().seats.size() == 8, "two human sides of four");
    for (std::size_t peer = 0; peer < results.size(); ++peer)
        expect(results[peer].setup().adapter().state_hash() == hex(payload.roster.tick_zero), "every seat reached the agreed tick zero");
}

void content_mismatch_returns_to_staging() {
    auto locals = locals_of(2);
    locals[1]->content.xml_digest = std::string(64, 'd');
    const auto options = two_side_options(*locals[0]);
    GcRoom room(locals, options, 1);
    room.admit(1, 2, "guest");
    room.propose();
    (void)room.sessions[1].accept_setup();
    room.rounds(30);
    expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.peers[1].builds == 0,
        "a peer whose installed AI data differs is refused before any shared step and the room returns to staging");
}

void mounted_mod_warning() {
    namespace mods = eawr::mods;
    mods::DescriptionEntry alpha; alpha.kind = mods::DescriptionKeyKind::workshop;
    alpha.key = "workshop:alpha"; alpha.name = "Alpha"; alpha.version = "1";
    alpha.checksum = std::array<std::uint8_t, 32>{};
    auto beta = alpha; beta.key = "workshop:beta"; beta.name = "Beta";
    const mods::ModDescription host{true, {alpha, beta}};
    expect(eawr::viewer::mod_mismatch_message(host, host).empty(), "matching mods do not prompt");
    const auto missing = eawr::viewer::mod_mismatch_message(host, {true, {alpha}});
    expect(missing.find("Beta") != std::string::npos, "missing mod is named");
    const auto reordered = eawr::viewer::mod_mismatch_message(host, {true, {beta, alpha}});
    expect(reordered.find("Alpha") != std::string::npos && reordered.find("Beta") != std::string::npos,
        "both orders name their mods");
    expect(eawr::viewer::mod_mismatch_message(host, {}).empty(), "incomplete identities do not invent a mismatch");
    expect(eawr::viewer::mod_comparison_incomplete(host, {}), "unavailable identities require an uncertain review");
    expect(!eawr::viewer::mod_comparison_incomplete(host, host), "complete identical content needs no uncertain review");
    auto changed = beta; changed.version = "2";
    const auto version = eawr::viewer::mod_mismatch_message(host, {true, {alpha, changed}});
    expect(version.find("Beta") != std::string::npos && version.find("host version 1") != std::string::npos
        && version.find("your version 2") != std::string::npos, "version differences identify the host and guest");
}

// #5573: a campaign Start that the room aborts keeps the room's own reason, and the player's text names the part
// of the two setups that differs instead of blaming the online service.
void refused_start_is_diagnosed() {
    const auto refused = [](GcRoom& room) {
        room.admit(1, 2, "guest");
        room.propose();
        (void)room.sessions[1].accept_setup();
        room.rounds(30);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.host().notice()
            && room.host().notice()->reason == net::LobbyReason::setup_failed, "the host reopens staging with a setup_failed notice");
        return *room.host().notice();
    };
    const auto text_of = [](const net::LobbyNotice& notice) {
        const auto diagnostic = viewer::galactic_start_aborted(notice);
        expect(diagnostic.code == "EAWR-NET-1609", "a setup refusal is EAWR-NET-1609");
        return viewer::online_start_failure_text(diagnostic, viewer::LanReason::refused, true);
    };
    const std::string tail = " Both players need the same game version, mods and campaign data.";
    {
        auto locals = locals_of(2);
        locals[1]->content.ai_configuration = [](std::string_view faction, gc::PlayerId player, std::string_view) {
            std::string text = "other:" + std::string(faction) + ":" + std::to_string(player);
            return eawr::core::Result<Bytes>::success(Bytes(text.begin(), text.end()));
        };
        const auto options = two_side_options(*locals[0]);
        GcRoom room(locals, options, 1);
        const auto notice = refused(room);
        expect(notice.message.starts_with("host offer differs from frozen room choices: ai-configuration; setup(host="),
            "the guest names its differing AI claim: " + notice.message);
        expect(text_of(notice) == "The campaign could not be set up with the other player. The AI configuration differs between your games." + tail,
            "a differing AI claim is named in plain words");
    }
    {
        auto locals = locals_of(2);
        locals[1]->content.xml_digest = std::string(64, 'd');
        const auto options = two_side_options(*locals[0]);
        GcRoom room(locals, options, 1);
        const auto notice = refused(room);
        expect(notice.message == "match identity mismatch: gc-ai-data", "the identity refusal names its domain: " + notice.message);
        expect(text_of(notice) == "The campaign could not be set up with the other player. The AI configuration differs between your games." + tail,
            "differing AI data is named in plain words");
    }
    {
        auto locals = locals_of(2);
        locals[1]->content.script_manifest_digest = std::string(64, 'e');
        const auto options = two_side_options(*locals[0]);
        GcRoom room(locals, options, 1);
        const auto notice = refused(room);
        const auto text = text_of(notice);
        expect(text.find("online service") == std::string::npos && text.ends_with(tail), "any other refusal gets the curated sentence: " + notice.message);
    }
    // #14110: another RevisedAutoResolve.xml. A new campaign's players compare their preparation first (concurrent), before an offer exists;
    // there the file has to be named too, on both sides, because the lobby screen shows this very notice.
    for (const bool concurrent : {false, true}) {
        auto locals = locals_of(2);
        for (std::size_t peer = 0; peer < 2; ++peer)
            locals[peer]->content.auto_resolve_fingerprint = [value = std::uint64_t{41} + peer] { return value; };
        auto options = two_side_options(*locals[0]);
        options.auto_resolve_selection = net::galactic_lobby_auto_resolve_rules(true, true);
        GcRoom room(locals, options, 1, 0, concurrent);
        const auto notice = refused(room);
        const std::string named = "host offer differs from frozen room choices: RevisedAutoResolve.xml";
        expect(notice.message.find(named) != std::string::npos, "the host reads which file differs: " + notice.message);
        const auto& guest = room.sessions[1].notice();
        expect(guest && guest->message.find("RevisedAutoResolve.xml") != std::string::npos, "the guest reads which file differs");
        if (!concurrent) expect(text_of(notice).find("The auto-resolve settings in RevisedAutoResolve.xml differ between your games.") != std::string::npos,
            "the refusal is worded with the file's name: " + text_of(notice));
        // The original rules read no such file, so the same two players can play an Original room.
        options.auto_resolve_selection = {};
        GcRoom plain(locals, options, 1, 0, concurrent);
        plain.admit(1, 2, "guest");
        plain.commit();
    }
    // The room's own reason survives (a withdrawn guest used to read as a setup failure).
    auto locals = locals_of(2);
    const auto options = two_side_options(*locals[0]);
    GcRoom withdrawn(locals, options, 1);
    withdrawn.admit(1, 2, "guest");
    withdrawn.propose();
    require(withdrawn.sessions[1].request(net::LobbyAction::unready, withdrawn.revision()));
    withdrawn.rounds(3);
    const auto& notice = withdrawn.host().notice();
    expect(withdrawn.host().snapshot().phase == net::LobbyPhase::staging && notice && notice->reason == net::LobbyReason::not_ready,
        "a guest withdrawing during Start aborts it with not_ready");
    const auto diagnostic = viewer::galactic_start_aborted(notice);
    expect(diagnostic.code == net::lobby_diagnostic(net::LobbyReason::not_ready, "").code && diagnostic.message == notice->message,
        "the Start diagnostic keeps the notice's reason and message");
    expect(viewer::online_start_failure_text(diagnostic, viewer::LanReason::cancelled, true).find("no longer ready") != std::string::npos,
        "a withdrawn guest has its own online text");
}

// The Start log line both peers write: equal for agreeing peers, and it shows which input differs when they do not.
void start_summary_compares_peers() {
    const auto summary_of = [](Local& local, bool host) {
        viewer::GalacticLobbyBackend backend(local.content);
        const auto options = two_side_options(local);
        const auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
        const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
        return backend.start_summary(require(backend.offer(snapshot, seats)), host);
    };
    const auto field = [](const std::string& line, const std::string& name) {
        const auto at = line.find(" " + name + "=");
        if (at == std::string::npos) return std::string{};
        const auto start = at + name.size() + 2;
        return line.substr(start, line.find(' ', start) - start);
    };
    Local host, same, other_ai;
    other_ai.content.ai_configuration = [](std::string_view faction, gc::PlayerId player, std::string_view) {
        std::string text = "other:" + std::string(faction) + ":" + std::to_string(player);
        return eawr::core::Result<Bytes>::success(Bytes(text.begin(), text.end()));
    };
    const auto a = summary_of(host, true), b = summary_of(same, false), c = summary_of(other_ai, false);
    expect(a.starts_with("role=host ") && b.starts_with("role=guest "), "the line names the role: " + a);
    for (const char* name : {"mods", "scripts", "xml", "payload", "ai", "tick_zero", "identity", "domains"})
        expect(!field(a, name).empty() && field(a, name) == field(b, name), std::string("agreeing peers log an equal ") + name);
    expect(field(a, "payload") != field(c, "payload") && field(a, "ai") != field(c, "ai") && field(a, "domains") != field(c, "domains"),
        "a differing AI claim shows in the payload, AI and domain digests");
    expect(field(a, "xml") == field(c, "xml") && field(a, "scripts") == field(c, "scripts"), "the content digests that did not change stay equal");
    expect(a.find("gc-room") == std::string::npos && a.find("Host") == std::string::npos && a.find("Guest") == std::string::npos,
        "the line carries no room code or player name");
    expect(a.find("domains=gc-ai-controllers:") != std::string::npos || a.find("gc-ai-controllers:") != std::string::npos, "identity domains are listed by name");
}

// The message strings the setup service and the guest derivation produce, and what the player is told for each.
void setup_failure_texts() {
    const std::string generic = "The campaign could not be set up with the other player. Both players need the same game version, mods and campaign data.";
    const auto setup_failed = [](std::string message) { return net::lobby_diagnostic(net::LobbyReason::setup_failed, std::move(message)); };
    const auto text = [&](std::string message, viewer::LanReason reason = viewer::LanReason::refused) {
        return viewer::online_start_failure_text(setup_failed(std::move(message)), reason, true);
    };
    expect(text("host offer differs from frozen room choices") == generic, "an unnamed offer difference gets the generic sentence");
    expect(text("tick-zero state differs") == generic, "a tick-zero refusal gets the generic sentence");
    expect(text("Campaign content is unavailable.") == generic, "a guest derivation error gets the generic sentence");
    expect(text("cannot read C:\\Users\\someone\\data\\file.xml") == generic, "a raw implementation string is never passed on");
    expect(text("host offer differs from frozen room choices: start-state").find("The mods or campaign data differ between your games.") != std::string::npos,
        "a differing start state is named as campaign data");
    expect(text("match identity mismatch: gc-map").find("differs") == std::string::npos, "the data sentence is plural");
    expect(text("match identity mismatch: gc-rules").find("The game version differs") != std::string::npos, "differing rules read as the game version");
    expect(text("match identity mismatch: gc-map").find("The mods or campaign data differ between your games.") != std::string::npos, "a differing map reads as campaign data");
    expect(text("match identity mismatch: something-new") == generic, "an unknown identity domain gets the generic sentence");
    // #8892: a lockstep-core failure during setup is a network setup error, not a version, mod or data difference; the code is named, the raw text is not.
    const auto network = text("network setup error EAWR-NET-1784: room mesh pair-loss agreement requires enabled departures");
    expect(network.find("(EAWR-NET-1784)") != std::string::npos && network.find("network setup error") != std::string::npos,
        "a setup-time core failure names its code as a network setup error");
    expect(network.find("game version") == std::string::npos && network.find("room mesh") == std::string::npos
        && network.find("not a difference in versions, mods or campaign data") != std::string::npos,
        "it never blames versions, mods or data, and never passes the raw text on");
    expect(text("network setup error not-a-code: x").find("(") == std::string::npos, "an odd code is left out rather than printed");
    expect(text("setup readiness wait expired", viewer::LanReason::timeout) == "The campaign setup took too long. Try again.", "a timeout says so");
    expect(text("peer disconnected during setup", viewer::LanReason::peer_left).find("left while") != std::string::npos, "a lost peer says so");
    expect(viewer::online_start_failure_text(net::lobby_diagnostic(net::LobbyReason::link_closed, "peer lost during Start announcement"),
        viewer::LanReason::peer_left, true).find("connection to the other player was lost") != std::string::npos, "link_closed has its own text");
    expect(viewer::online_start_failure_text(net::lobby_diagnostic(net::LobbyReason::invalid_choice, "x"), viewer::LanReason::refused, true).empty(),
        "other codes keep their existing handling");
    // Online skirmish rooms fail Start with the same codes; none of the campaign wording reaches them.
    for (const auto reason : {net::LobbyReason::setup_failed, net::LobbyReason::not_ready, net::LobbyReason::link_closed,
             net::LobbyReason::left, net::LobbyReason::kicked, net::LobbyReason::host_closed})
        expect(viewer::online_start_failure_text(net::lobby_diagnostic(reason, "match identity mismatch: gc-ai-data"),
            viewer::LanReason::refused, false).empty(), "a skirmish room keeps the generic online text for every Start code");
    const auto absent = viewer::galactic_start_aborted(std::nullopt);
    expect(absent.code == "EAWR-NET-1609" && absent.message == "The campaign room ended before commitment.", "a room without a notice is a setup failure");

    expect(viewer::failure_log_detail(setup_failed("host offer differs from frozen room choices: ai-configuration"))
        == "message=\"host offer differs from frozen room choices: ai-configuration\"", "the log carries the real setup message");
    expect(viewer::failure_log_detail(setup_failed("cannot read C:\\Users\\someone\\data\\file.xml now")) == "message=\"cannot read <path> now\"",
        "path-like tokens are cut from the logged message");
    expect(viewer::failure_log_detail(setup_failed("say \"hi\"")) == "message=\"say 'hi'\"", "quotes cannot break the log line");
    expect(viewer::failure_log_detail(setup_failed(std::string(400, 'a'))).size() < 200, "the logged message is bounded");
    eawr::core::Diagnostic unsaved; unsaved.code = "EAWR-NET-0402"; unsaved.message = "could not write C:\\Users\\someone\\lan-desync";
    expect(viewer::failure_log_detail(unsaved) == "message=\"could not write <path>\"", "why a desync folder was not saved is logged, without its path");
    eawr::core::Diagnostic named; named.code = "EAWR-NET-1762"; named.message = "Player Name could not reach Other Name";
    expect(viewer::failure_log_detail(named).empty(), "messages that may name players are not logged");
    named.code = "EAWR-NET-1520";
    expect(viewer::failure_log_detail(named).empty(), "service messages are not logged");
}

// ---- the viewer's own match (what the lobby screen drives) over real loopback TCP ----

// The legacy two-build path remains an independent reference for the combined preparation.
void combined_agreement_identity() {
    Local local;
    const auto options = two_side_options(local);
    const auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const auto draft = require(net::galactic_roster_draft(snapshot, cp::list_mp_lobby_campaigns(local.data)));
    const cp::MpSessionTerms terms{options.seed, local.content.command_quota, local.content.byte_quota};
    const auto sealed = require(cp::seal_mp_roster(local.content, draft, terms));
    auto reference = require(cp::derive_mp_agreement(local.content, sealed, terms));
    std::vector<std::string> hashes;
    const eawr::platform::ThreadWorkerAdapter reference_workers(1);
    for (unsigned tick = 0; tick < 12; ++tick) hashes.push_back(require(reference.session->step(reference_workers)).state_hash.get());
    const auto replay = require(gc::write_replay(reference.session->record()));
    for (const unsigned workers : {1u, 2u, 4u, 8u}) {
        auto candidate = draft;
        auto combined = require(cp::seal_mp_agreement(local.content, candidate, terms));
        expect(candidate == sealed && combined.content == reference.content && combined.tick_zero == reference.tick_zero
            && combined.ai_configuration == reference.ai_configuration, "combined preparation retains every legacy claim and identity domain");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const auto& hash : hashes) expect(require(combined.session->step(executor)).state_hash.get() == hash,
            "combined preparation preserves every legacy tick on 1/2/4/8 workers");
        expect(require(gc::write_replay(combined.session->record())) == replay, "combined preparation preserves legacy replay bytes");
    }
    auto unchanged_draft = draft;
    auto bad_terms = terms; ++bad_terms.command_quota;
    expect(!cp::seal_mp_agreement(local.content, unchanged_draft, bad_terms) && unchanged_draft == draft,
        "failed preparation retains refusal and leaves the caller's draft unchanged");
}

void preparation_attempt_lifetime() {
    Local local;
    unsigned preparations = 0;
    local.content.prepare_session = [&](const cp::CampaignSetupPlan& plan, std::string_view)
        -> eawr::core::Result<cp::MpPreparedSession> {
        ++preparations;
        return eawr::core::Result<cp::MpPreparedSession>::success({
            std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy()))), {}});
    };
    viewer::GalacticLobbyBackend backend(local.content);
    const auto options = two_side_options(local);
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    auto offer = require(backend.offer(snapshot, seats));
    require(backend.offer(snapshot, seats));
    const auto local_identity = require(backend.identify(offer));
    const auto owner = backend.agreement();
    expect(preparations == 1, "one preparation covers sealing, repeated offer and identify in one attempt");
    auto claimed = offer; claimed.identity.build = "foreign build";
    expect(require(backend.identify(claimed)).content == local_identity.content && preparations == 1,
        "cached identity remains local even when the remote identity claim differs");
    auto changed_payload = require(net::decode_galactic_setup(offer.setup));
    changed_payload.roster.tick_zero[0] ^= 1;
    claimed = offer; claimed.setup = require(net::encode_galactic_setup(changed_payload));
    expect(require(backend.identify(claimed)).content != local_identity.content && preparations == 2,
        "changed tick-zero claim independently derives a differing identity");
    ++snapshot.revision;
    offer = require(backend.offer(snapshot, seats));
    require(backend.identify(offer));
    expect(preparations == 3 && backend.agreement()->session != owner->session, "changed revision creates a fresh owner");
    snapshot.room += "-next";
    offer = require(backend.offer(snapshot, seats));
    require(backend.identify(offer));
    expect(preparations == 4, "identical choices in a different room cannot reuse an owner");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    require(backend.agreement()->session->step(executor));
    require(backend.identify(offer));
    expect(preparations == 5 && backend.agreement()->session->completed_tick() == 0,
        "an advanced candidate is independently rebuilt at tick zero");
    offer = require(backend.offer(snapshot, seats));
    require(backend.identify(offer));
    expect(preparations == 6, "discarded advanced preparation cannot reenter through offer");
    backend.set_adapter_factory([](const net::SetupOffer&, const cp::MpAgreement&)
        -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
        return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::failure(
            net::lobby_diagnostic(net::LobbyReason::setup_failed, "intentional factory failure"));
    });
    expect(!backend.build(offer), "factory failure is reported");
    require(backend.offer(snapshot, seats));
    expect(preparations == 7, "handover invalidates preparation even when the factory fails");
    auto bad_ai = require(net::decode_galactic_setup(offer.setup));
    auto ai = std::find_if(bad_ai.roster.players.begin(), bad_ai.roster.players.end(), [](const auto& player) {
        return !player.ai_configuration.empty();
    });
    expect(ai != bad_ai.roster.players.end(), "fixture includes an AI claim");
    ai->ai_configuration.push_back(42);
    claimed = offer; claimed.setup = require(net::encode_galactic_setup(bad_ai));
    expect(require(backend.identify(claimed)).content != local_identity.content,
        "changed AI claim independently derives a differing identity");
}

// #6045: the derivation runs on a worker thread and the caller keeps polling. Pending while it runs, one derivation for equal
// inputs (a different revision or readiness does not restart it), another request waits for it, and the result is the one a
// synchronous offer() would have cached.
void asynchronous_offer() {
    Local local;
    std::mutex gate_mutex;
    std::condition_variable gate_changed;
    bool open = false;
    std::atomic<unsigned> preparations{};
    std::atomic<bool> off_thread{};
    const auto caller = std::this_thread::get_id();
    local.content.prepare_session = [&](const cp::CampaignSetupPlan& plan, std::string_view)
        -> eawr::core::Result<cp::MpPreparedSession> {
        ++preparations;
        if (std::this_thread::get_id() != caller) off_thread = true;
        std::unique_lock lock(gate_mutex);
        gate_changed.wait(lock, [&] { return open; });
        return eawr::core::Result<cp::MpPreparedSession>::success({
            std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy()))), {}});
    };
    auto backend = std::make_shared<viewer::GalacticLobbyBackend>(local.content);
    auto options = two_side_options(local);
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    const auto pending = [](const eawr::core::Result<net::SetupOffer>& answer) { return !answer && net::is_start_pending(answer.error()); };
    const auto wait_for = [](const auto& condition) {
        for (unsigned i = 0; i < 3000 && !condition(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return condition();
    };

    expect(viewer::GalacticLobbyBackend::PrepareProgress{}.state == viewer::GalacticLobbyBackend::PrepareProgress::State::idle
        && backend->prepare_progress().state == viewer::GalacticLobbyBackend::PrepareProgress::State::idle,
        "#6045 nothing is being prepared before the first request");
    expect(pending(viewer::GalacticLobbyBackend::offer_async(backend, snapshot, seats)), "#6045 the first request answers pending at once");
    expect(wait_for([&] { return preparations.load() == 1; }), "#6045 the worker started the derivation");
    expect(off_thread.load(), "#6045 the derivation does not run on the calling thread");
    expect(backend->prepare_progress().state == viewer::GalacticLobbyBackend::PrepareProgress::State::running,
        "#6045 progress reads running while the derivation runs");

    // The room moved on (revision, readiness) without changing what is derived: the running derivation serves it.
    auto later = snapshot; later.revision += 3; later.frozen_revision = later.revision;
    for (auto& seat : later.seats) seat.ready = !seat.ready;
    for (unsigned i = 0; i < 5; ++i)
        expect(pending(viewer::GalacticLobbyBackend::offer_async(backend, later, seats)), "#6045 an equal request stays pending");
    expect(preparations.load() == 1, "#6045 equal inputs never start a second derivation");

    // Different inputs (another seed) wait for the running derivation to end and say so.
    auto other_options = options; other_options.seed += 7;
    const auto other = snapshot_of(other_options, {seat_of(0, 1, other_options, 1, "Host"), seat_of(1, 2, other_options, 2, "Guest")});
    expect(pending(viewer::GalacticLobbyBackend::offer_async(backend, other, seats)), "#6045 a different request answers pending");
    expect(backend->prepare_progress().state == viewer::GalacticLobbyBackend::PrepareProgress::State::waiting_for_earlier
        && preparations.load() == 1, "#6045 a different request waits for the earlier derivation and says so, no second derivation runs");

    // A second backend in the same process waits too: one derivation at a time.
    auto sibling = std::make_shared<viewer::GalacticLobbyBackend>(local.content);
    expect(pending(viewer::GalacticLobbyBackend::offer_async(sibling, snapshot, seats))
        && sibling->prepare_progress().state == viewer::GalacticLobbyBackend::PrepareProgress::State::waiting_for_earlier
        && preparations.load() == 1, "#6045 another backend waits for the running derivation");
    sibling->abandon_prepare();

    { const std::lock_guard lock(gate_mutex); open = true; }
    gate_changed.notify_all();
    // Back to the first request: it gets the result of the derivation that ran, once.
    auto answered = viewer::GalacticLobbyBackend::offer_async(backend, later, seats);
    expect(wait_for([&] { answered = viewer::GalacticLobbyBackend::offer_async(backend, later, seats); return !pending(answered); }),
        "#6045 the finished derivation answers");
    const auto offer = require(std::move(answered));
    expect(preparations.load() == 1, "#6045 the answer is the one derivation, not a new one");
    expect(backend->prepare_progress().state == viewer::GalacticLobbyBackend::PrepareProgress::State::idle,
        "#6045 progress reads idle once the answer is taken");
    require(backend->identify(offer));
    expect(preparations.load() == 1 && backend->agreement(), "#6045 identify reuses the asynchronous preparation");
    const auto repeated = viewer::GalacticLobbyBackend::offer_async(backend, later, seats);
    expect(repeated && repeated.value().setup == offer.setup, "#6045 a repeated request is answered from the cache");

    // The different request now gets its own derivation (the earlier one ended, its result was for other inputs).
    expect(wait_for([&] { return !pending(viewer::GalacticLobbyBackend::offer_async(backend, other, seats)); }),
        "#6045 the different request is derived after the earlier one ended");
    expect(preparations.load() == 2, "#6045 exactly one more derivation ran for the different inputs");
    backend->release_prepare();
    sibling->release_prepare();
}

// #6117 review: the previous preparation (a whole prepared campaign session) is freed before the next derivation starts, so a retry
// after an aborted attempt never holds two sessions at the derivation's peak.
void asynchronous_offer_frees_the_previous_preparation() {
    Local local;
    std::mutex gate_mutex;
    std::condition_variable gate_changed;
    bool second_may_finish = false;
    std::mutex sessions_mutex;
    std::vector<std::weak_ptr<cp::GameSession>> sessions;
    local.content.prepare_session = [&](const cp::CampaignSetupPlan& plan, std::string_view)
        -> eawr::core::Result<cp::MpPreparedSession> {
        auto session = std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy())));
        std::size_t index{};
        { const std::lock_guard lock(sessions_mutex); sessions.push_back(session); index = sessions.size(); }
        if (index > 1) {
            std::unique_lock lock(gate_mutex);
            gate_changed.wait(lock, [&] { return second_may_finish; });
        }
        return eawr::core::Result<cp::MpPreparedSession>::success({std::move(session), {}});
    };
    auto backend = std::make_shared<viewer::GalacticLobbyBackend>(local.content);
    const auto options = two_side_options(local);
    const auto first = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    const auto wait_for = [](const auto& condition) {
        for (unsigned i = 0; i < 3000 && !condition(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return condition();
    };
    eawr::core::Result<net::SetupOffer> answer = viewer::GalacticLobbyBackend::offer_async(backend, first, seats);
    expect(wait_for([&] {
        answer = viewer::GalacticLobbyBackend::offer_async(backend, first, seats);
        return answer || !net::is_start_pending(answer.error());
    }) && answer, "#6045 the first derivation answers");
    std::weak_ptr<cp::GameSession> first_session;
    { const std::lock_guard lock(sessions_mutex); expect(sessions.size() == 1, "one session was built"); first_session = sessions.front(); }
    expect(!first_session.expired(), "#6045 the answered preparation holds its session for the identify that follows");
    // A retry with other inputs (the room changed after an aborted attempt): the old session is gone before the new derivation finishes.
    auto changed = options; changed.seed += 11;
    const auto second = snapshot_of(changed, {seat_of(0, 1, changed, 1, "Host"), seat_of(1, 2, changed, 2, "Guest")});
    const auto pending = viewer::GalacticLobbyBackend::offer_async(backend, second, seats);
    expect(!pending && net::is_start_pending(pending.error()), "#6045 the retry derives again");
    expect(first_session.expired(), "#6045 the previous preparation's session is freed before the new derivation runs");
    { const std::lock_guard lock(gate_mutex); second_may_finish = true; }
    gate_changed.notify_all();
    expect(wait_for([&] {
        const auto result = viewer::GalacticLobbyBackend::offer_async(backend, second, seats);
        return result || !net::is_start_pending(result.error());
    }), "#6045 the retry's derivation finishes");
    backend->release_prepare();
}

// #6045: a failing derivation answers its failure once, then a retry derives again.
void asynchronous_offer_failure() {
    Local local;
    std::atomic<unsigned> attempts{};
    local.content.prepare_session = [&](const cp::CampaignSetupPlan& plan, std::string_view)
        -> eawr::core::Result<cp::MpPreparedSession> {
        if (++attempts == 1) return eawr::core::Result<cp::MpPreparedSession>::failure(
            net::lobby_diagnostic(net::LobbyReason::setup_failed, "synthetic derivation failure"));
        return eawr::core::Result<cp::MpPreparedSession>::success({
            std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy()))), {}});
    };
    auto backend = std::make_shared<viewer::GalacticLobbyBackend>(local.content);
    const auto options = two_side_options(local);
    const auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    std::optional<eawr::core::Result<net::SetupOffer>> answer;
    for (unsigned i = 0; i < 3000; ++i) {
        answer = viewer::GalacticLobbyBackend::offer_async(backend, snapshot, seats);
        if (!(!*answer && net::is_start_pending(answer->error()))) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(answer && !*answer && !net::is_start_pending(answer->error())
        && answer->error().message.find("synthetic derivation failure") != std::string::npos,
        "#6045 a failed derivation answers its own failure, not pending");
    for (unsigned i = 0; i < 3000; ++i) {
        answer = viewer::GalacticLobbyBackend::offer_async(backend, snapshot, seats);
        if (!(!*answer && net::is_start_pending(answer->error()))) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(answer && *answer && attempts.load() == 2, "#6045 a retry after the failure derives again and succeeds");
    backend->release_prepare();
}

void wire_identity_and_preparation_keys() {
    Local local;
    unsigned preparations = 0;
    local.content.prepare_session = [&](const cp::CampaignSetupPlan& plan, std::string_view)
        -> eawr::core::Result<cp::MpPreparedSession> {
        ++preparations;
        return eawr::core::Result<cp::MpPreparedSession>::success({
            std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy()))), {}});
    };
    viewer::GalacticLobbyBackend backend(local.content);
    const auto options = two_side_options(local);
    const auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    const auto offer = require(backend.offer(snapshot, seats));
    const auto cached_identity = require(backend.identify(offer));
    const auto cached = backend.agreement();
    expect(preparations == 1, "wire identity fixture has one cached preparation");
    viewer::GalacticLobbyBackend fresh(local.content);
    const auto decoded_identity = require(fresh.identify(offer));
    expect(preparations == 2 && decoded_identity.build == cached_identity.build
        && decoded_identity.content == cached_identity.content && fresh.agreement()->tick_zero == cached->tick_zero,
        "fresh identify of the decoded wire roster agrees with the cached sealed preparation");

    const auto misses = [&](const auto& change, const char* message) {
        auto changed = offer;
        change(changed);
        const auto before = preparations;
        require(backend.identify(changed));
        expect(preparations == before + 1 && backend.agreement()->session != cached->session, message);
        const auto after_miss = preparations;
        require(backend.identify(offer));
        expect(preparations == after_miss && backend.agreement()->session == cached->session,
            "only the exact original inputs recover the unchanged candidate");
    };
    misses([](auto& value) { ++value.seed; }, "changed seed independently derives");
    misses([](auto& value) { ++value.seats.front().peer; }, "changed seat mapping independently derives");
    misses([](auto& value) { --value.final_tick_count; }, "changed final tick independently derives");
    misses([](auto& value) { value.recovery.reconnect = !value.recovery.reconnect; }, "changed recovery independently derives");
    misses([](auto& value) { ++value.input_delay; }, "changed input delay independently derives");
    misses([](auto& value) { value.domain += "-other"; }, "changed domain independently derives");

    const auto payload = require(net::decode_galactic_setup(offer.setup));
    // GCSU: magic/version, two length-prefixed texts, custom, three i64 options, heroes, the u32 vote timeout, the u8 cheats
    // flag (DC-7), the u8 pause-orders flag (#8956), the u8 retreat-rule flag (DEV-43), the u8 story-event flag (WST-D1), the u8 fleet-grouping flag, the u8 auto-resolve flag (WAR-01), the auto-resolve rules (u8 solver, u32 version, u64 fingerprint, u8 difficulty), then two u32 quotas.
    const auto quota_offset = 8U + 4U + payload.roster.campaign.size() + 4U + payload.roster.difficulty.size() + 1U + 24U + 1U + 4U + 6U + 14U; // 14: the auto-resolve rules (#3148)
    for (const auto offset : {quota_offset, quota_offset + 4U}) {
        auto changed = offer;
        changed.setup.at(offset) ^= 1U; // Invalid quotas cannot be produced by the canonical encoder.
        const auto before = preparations;
        const auto agreed = backend.agreement();
        expect(!backend.identify(changed) && preparations == before && backend.agreement() == agreed,
            "identify refuses a changed wire quota before reuse or derivation and preserves the agreement");
    }
}

void reoffer_keeps_agreed_services() {
    auto local = std::make_shared<Local>();
    using Services = eawr::platform::CampaignServiceConfiguration;
    std::vector<std::pair<std::shared_ptr<cp::GameSession>, std::shared_ptr<Services>>> prepared;
    local->content.prepare_session = [&](const cp::CampaignSetupPlan& plan, std::string_view)
        -> eawr::core::Result<cp::MpPreparedSession> {
        auto session = std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy())));
        auto services = std::make_shared<Services>();
        prepared.emplace_back(session, services);
        return eawr::core::Result<cp::MpPreparedSession>::success({session, services});
    };
    viewer::GalacticLobbyBackend backend(local->content);
    auto options = two_side_options(*local);
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    const auto offer_a = require(backend.offer(snapshot, seats));
    auto changed = options; changed.seed += 1;
    snapshot.game = require(net::encode_galactic_lobby_game(changed));
    const auto offer_b = require(backend.offer(snapshot, seats));
    require(backend.identify(offer_a));
    const auto agreed_a = backend.agreement();
    const auto services_a = prepared.back().second;
    expect(agreed_a->session == prepared.back().first && agreed_a->runtime_services == services_a,
        "agree A retains A's session and matching runtime services after a re-offer");
    require(backend.offer(snapshot, seats));
    expect(backend.agreement() == agreed_a && backend.runtime_services() == services_a,
        "a later re-offer cannot replace the agreed root's services");
    require(backend.identify(offer_b));
    expect(backend.agreement()->session != agreed_a->session && backend.runtime_services() != services_a,
        "a new agreement switches owner and services together");
    expect(agreed_a->runtime_services == services_a, "a retained launch still owns A's services");
}

// #4554: the scripted GC LAN acceptance (--eawr-gc-lan-final-tick) shortens host and joiner alike. The backend exposes
// the value so the lobby's setup hook can apply it to the session limit that setup.cpp checks against the offer;
// a real game never sets it and keeps the default cap.
void preparation_content_manifest() {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-prepare-content-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path root; ~Cleanup() { eawr::testing::remove_temp_directory(root); } } cleanup{root};
    for (const auto* folder : {"base/xml", "base/scripts", "base/custom", "leaf/scripts", "parent/scripts"}) std::filesystem::create_directories(root / folder);
    const auto write = [&](const auto& path, std::string_view bytes) {
        std::ofstream output(root / path); output << bytes;
        if (!output) throw std::runtime_error("could not write preparation content fixture");
    };
    write("base/xml/factionfiles.xml", "<Faction_Files><File>factions.xml</File></Faction_Files>");
    write("base/xml/factions.xml", "<Factions><Faction Name=\"SYNTHETIC\"/></Factions>");
    write("base/xml/traderoutefiles.xml", "<Trade_Route_Files><File>data/custom/routes.xml</File></Trade_Route_Files>");
    write("base/custom/routes.xml", "<Trade_Routes/>");
    write("base/xml/gameconstants.xml", "<Game_Constants/>");
    write("base/scripts/test.lua", "return 1");
    write("leaf/scripts/leaf.lua", "return 3");
    write("parent/scripts/parent.lua", "return 4");
    std::filesystem::create_directories(root / "relocated");
    for (const auto* folder : {"base", "leaf", "parent"})
        std::filesystem::copy(root / folder, root / "relocated" / folder, std::filesystem::copy_options::recursive);
    const auto relocated_xml = root / "relocated/base/xml/factions.xml";
    std::filesystem::last_write_time(relocated_xml, std::filesystem::last_write_time(relocated_xml) + std::chrono::hours(1));
    // Per-install caches are outside the mounted data roots and never enter the content commitment.
    std::filesystem::create_directories(root / "translated-shaders");
    std::filesystem::create_directories(root / "model-cache");
    write("translated-shaders/cache.bin", "local shader cache");
    write("model-cache/cache.bin", "local model cache");
    const auto load = [&](bool reverse, bool aliases = false, bool relocated = false) {
        const auto mounted = relocated ? root / "relocated" : root;
        std::vector<eawr::vfs::MountSpec> mounts{{aliases ? "workshop:123" : "leaf", mounted / "leaf", "data", {}},
            {aliases ? "path:manual-parent" : "parent", mounted / "parent", "data", {}}, {"base", mounted / "base", "data", {}}};
        if (reverse) std::swap(mounts[0], mounts[1]);
        auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
        const auto catalog = require(eawr::data::load_catalog(*files, eawr::data::Profile::foc));
        std::vector<eawr::units::InputFile> receipts;
        const auto legacy = require(eawr::skirmish::read_data_identity(*files));
        // Independently encode the synthetic manifest with the active sandbox policy.
        // Comparing the two overloads alone would miss a shared encoding regression;
        // pinning an older policy would reject an intentional sandbox version bump.
        std::string manifest(eawr::script::authoritative::sandbox_policy_identity);
        for (const auto& [path, source] : std::array<std::pair<std::string_view, std::string_view>, 3>{{
                 {"DATA/SCRIPTS/LEAF.LUA", "return 3"}, {"DATA/SCRIPTS/PARENT.LUA", "return 4"},
                 {"DATA/SCRIPTS/TEST.LUA", "return 1"}}}) {
            for (unsigned shift = 0; shift < 64; shift += 8)
                manifest.push_back(static_cast<char>(static_cast<std::uint64_t>(path.size()) >> shift));
            manifest.append(path);
            const auto digest = eawr::script::program_digest(eawr::script::ScriptText(std::string(source)));
            manifest.append(reinterpret_cast<const char*>(digest.data()), digest.size());
        }
        expect(legacy.script_manifest_digest == eawr::core::sha256_hex(
                   std::span(reinterpret_cast<const std::uint8_t*>(manifest.data()), manifest.size()))
            && legacy.ai_data_digest == "5d8f3c58a624c5a021eee7f6d5889e42e492f61ffbf9c1d5284c82710fc188e0",
            "the original overload preserves the active-policy Lua and XML identity encoding");
        const auto collected = require(eawr::skirmish::read_data_identity(*files, &receipts));
        expect(legacy.script_manifest_digest == collected.script_manifest_digest && legacy.ai_data_digest == collected.ai_data_digest
            && !receipts.empty(), "consumed-byte receipts preserve existing XML/Lua identity bytes");
        return require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    };
    auto first = load(false), second = load(true);
    {
        // load() independently pins read_data_identity, both without a file and with these layers.
        write("base/xml/RevisedAutoResolve.xml", "<RevisedAutoResolve/>");
        const auto defaults = load(false);
        expect(defaults.local.xml_digest == first.local.xml_digest && defaults.local.auto_resolve_fingerprint
            && defaults.local.auto_resolve_fingerprint() == 0, "an empty rules file matches no file");
        write("base/xml/RevisedAutoResolve.xml", R"(<RevisedAutoResolve><Rules medium=".4"/></RevisedAutoResolve>)");
        auto locals = locals_of(2);
        for (auto& local : locals) local->content.auto_resolve_fingerprint = load(false).local.auto_resolve_fingerprint;
        const auto expected = locals[0]->content.auto_resolve_fingerprint();
        expect(expected != 0, "the mounted lobby callback retains and reads the rules file");
        auto options = two_side_options(*locals[0]);
        options.auto_resolve_selection.solver = gc::AutoResolveSolverId::modern;
        GcRoom room(locals, options, 1);
        room.admit(1, 2, "guest");
        room.commit();
        auto result = require(room.sessions.front().take_result());
        expect(require(net::decode_galactic_setup(result.setup().offer().setup)).roster.auto_resolve_selection.fingerprint == expected,
            "the host seals the mounted fingerprint into the offer");
        std::filesystem::remove(root / "base/xml/RevisedAutoResolve.xml");
    }
    expect(first.local.xml_digest == second.local.xml_digest
        && first.local.script_manifest_digest == second.local.script_manifest_digest
        && first.local.mounted_chain_digest != second.local.mounted_chain_digest,
        "mount order is explicit even when effective XML/Lua bytes happen to match");
    const auto renamed = load(false, true), moved = load(false, true, true);
    expect(first.local.mounted_chain_digest == renamed.local.mounted_chain_digest
        && first.local.mounted_chain_digest == moved.local.mounted_chain_digest,
        "identical mounted content agrees across workshop/manual keys, installation locations and file timestamps");
    std::filesystem::create_directories(root / "base/art/maps");
    std::filesystem::create_directories(root / "relocated/base/art/maps");
    write("base/art/maps/unchosen.ted", "host map");
    write("relocated/base/art/maps/unchosen.ted", "different map");
    write("relocated/base/art/maps/extra.ted", "extra map");
    const auto host_maps = load(false), guest_maps = load(false, false, true);
    expect(host_maps.local.mounted_chain_digest == guest_maps.local.mounted_chain_digest
        && host_maps.local.mounted_chain_digest == first.local.mounted_chain_digest,
        "unselected custom maps are not inputs to galactic lobby admission");
    auto peers = locals_of(2);
    peers[0]->content.mounted_layers = host_maps.local.mounted_layers;
    peers[1]->content.mounted_layers = guest_maps.local.mounted_layers;
    peers[0]->content.mounted_chain_digest = host_maps.local.mounted_chain_digest;
    peers[1]->content.mounted_chain_digest = guest_maps.local.mounted_chain_digest;
    GcRoom map_room(peers, two_side_options(*peers[0]), 1, 0, true);
    map_room.admit(1, 2, "guest");
    expect(map_room.host().snapshot().seats.size() == 2 && !map_room.sessions[1].notice(),
        "galactic lobby admits a guest with a different custom map collection");
    require(first.local.verify_preparation_content());
    write("base/scripts/test.lua", "return 2");
    expect(!first.local.verify_preparation_content(), "a changed Lua module invalidates the verified preparation inputs");
    write("base/scripts/test.lua", "return 1"); require(first.local.verify_preparation_content());
    write("base/custom/routes.xml", "<Trade_Routes><!--same world, changed consumed input--></Trade_Routes>");
    expect(!first.local.verify_preparation_content(), "world registry includes outside data/xml are reverified");
    expect(load(false).local.mounted_chain_digest != first.local.mounted_chain_digest,
        "per-layer checksums cover actual world inputs outside the conventional closure");
    write("base/custom/routes.xml", "<Trade_Routes/>"); require(first.local.verify_preparation_content());
    write("base/xml/factions.xml", "<Factions><Faction Name=\"CHANGED\"/></Factions>");
    expect(!first.local.verify_preparation_content(), "changed XML invalidates earlier loaded catalog inputs");
}

void late_preparation_content_reads() {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-late-content-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path root; ~Cleanup() { eawr::testing::remove_temp_directory(root); } } cleanup{root};
    std::filesystem::create_directories(root / "scripts"); std::filesystem::create_directories(root / "custom");
    const auto write = [&](std::string_view path, std::string_view bytes) {
        std::ofstream output(root / path); output << bytes;
        if (!output) throw std::runtime_error("cannot write late-read fixture");
    };
    write("scripts/lazy.lua", "return 1");
    write("custom/late-story.txt", "unagreed story input");
    write("custom/unused-hint.bin", "speculative bytes");
    write("custom/consumed.bin", "prepared bytes");
    std::filesystem::create_directories(root / "art/models");
    // The shared decoder's minimal synthetic model fixture: no retail bytes or geometry.
    const std::array<std::uint32_t, 11> words{
        0x200, 0x8000000cU, 0x201, 4, 0, 0x600, 0x80000014U, 0x601, 12, 0x00000401, 0x04040000};
    std::vector<std::byte> model_bytes;
    for (const auto word : words) for (unsigned shift = 0; shift < 32; shift += 8)
        model_bytes.push_back(static_cast<std::byte>((word >> shift) & 0xffU));
    model_bytes.insert(model_bytes.end(), 4, std::byte{});
    {
        std::ofstream output(root / "art/models/unlisted.alo", std::ios::binary);
        output.write(reinterpret_cast<const char*>(model_bytes.data()), static_cast<std::streamsize>(model_bytes.size()));
        if (!output) throw std::runtime_error("cannot write cached-model fixture");
    }
    const std::array mounts{eawr::vfs::MountSpec{"fixture", root, "data", {}}};
    auto original = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    eawr::scene::VfsAssetCache cached(*original);
    const auto* unlisted_model = cached.model("data/art/models/unlisted.alo");
    expect(unlisted_model != nullptr, "unlisted model is already decoded in the shared presentation cache");
    std::vector<eawr::units::InputFile> scripts;
    require(eawr::skirmish::read_data_identity(*original, &scripts));
    std::vector<eawr::core::ContentInputReceipt> known;
    for (const auto& script : scripts) known.push_back({script.logical_path, script.layer_id, script.sha256});
    auto view = require(eawr::vfs::Vfs::preparation_view(original, known));
    expect(!original->has_content_contract() && view.has_content_contract(),
        "only the private new-MP preparation view enables the content contract");
    require(view.open("data/custom/consumed.bin"));
    require(view.open_for_prefetch("data/custom/unused-hint.bin"));
    const auto closure = require(view.seal_content());
    expect(closure.size() == known.size() + 1, "only consumed preparation inputs enter the sealed closure");
    require(view.open("data/scripts/lazy.lua")); // The module may first execute after Start; its bytes were agreed.
    const auto late = view.open("data/custom/late-story.txt");
    expect(!late && late.error().code == eawr::vfs::diagnostic_codes::content_unagreed,
        "late story input outside the Start-time closure is explicitly refused before bytes escape");
    require(original->open("data/custom/late-story.txt"));
    eawr::scene::VfsAssetCache checked_cache(view);
    expect(checked_cache.model("data/art/models/unlisted.alo") == nullptr
        && cached.model("data/art/models/unlisted.alo") == unlisted_model,
        "a previously decoded unlisted model cannot bypass the sealed view through the shared cache");
    expect(!view.stat("data/custom/late-story.txt") && !view.candidates("data/custom/late-story.txt")
        && !view.open_for_prefetch("data/custom/unused-hint.bin"), "late metadata and prefetch cannot bypass the agreed set");
    const auto listed = require(view.enumerate("data/custom/"));
    expect(listed.size() == 1 && listed.front().canonical_path == "data/custom/consumed.bin",
        "sealed enumeration excludes unagreed inputs while the original presentation view remains unrestricted");
    expect(require(original->enumerate("data/custom/")).size() == 3
        && require(original->open_for_prefetch("data/custom/unused-hint.bin"))
            == require(original->open("data/custom/unused-hint.bin")),
        "the shared unrestricted VFS keeps its original enumeration and decode-ahead access after MP seals");
    const auto candidate = require(original->stat("data/custom/late-story.txt"));
    std::array<std::byte, 3> buffer{};
    unsigned delivered{};
    expect(!view.open(candidate) && !view.open_prefix(candidate.canonical_path, 3)
        && !view.read_chunks(candidate, buffer, [&](auto) { ++delivered; }) && delivered == 0,
        "exact-candidate, prefix and chunk reads expose no unagreed bytes");
    const auto raw_bytes = require(original->open(candidate));
    expect(require(original->open_prefix(candidate.canonical_path, 3))
        == std::vector<std::byte>(raw_bytes.begin(), raw_bytes.begin() + 3),
        "unrestricted SP/skirmish/checkpoint/presentation reads keep the existing prefix behavior");
    std::vector<std::byte> raw_chunks;
    require(original->read_chunks(candidate, buffer, [&](const auto bytes) {
        raw_chunks.insert(raw_chunks.end(), bytes.begin(), bytes.end());
    }));
    expect(raw_chunks == raw_bytes,
        "unrestricted streaming still reads an input excluded from the separate MP closure");
    write("scripts/lazy.lua", "return 2"); // Same prefix/length: only checking a requested prefix would miss this.
    const auto script = require(original->stat("data/scripts/lazy.lua"));
    expect(original->read_location(script).has_value() && !view.read_location(script),
        "the checked view cannot expose a native-file bypass even for an agreed path");
    expect(!view.open(script) && !view.open_prefix(script.canonical_path, 3)
        && !view.read_chunks(script, buffer, [&](auto) { ++delivered; }) && delivered == 0,
        "every late-read API verifies the complete agreed bytes before delivery, including unchanged prefixes");
    const auto changed_bytes = require(original->open(script));
    expect(changed_bytes.size() == 8 && changed_bytes.back() == static_cast<std::byte>('2'),
        "unrestricted reads still expose current bytes rather than applying the MP agreement check");
    write("scripts/lazy.lua", "return 1"); require(view.open(script));
    auto failed = require(eawr::vfs::Vfs::preparation_view(original, known));
    write("scripts/lazy.lua", "return 2"); expect(!failed.open(script), "changed preparation input is refused");
    write("scripts/lazy.lua", "return 1");
    expect(!failed.seal_content(), "an ignored content verification failure cannot publish a prepared claim");
}

void cached_model_content_refresh() {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-mp-model-refresh-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path root; ~Cleanup() { eawr::testing::remove_temp_directory(root); } } cleanup{root};
    std::filesystem::create_directories(root / "art/models");
    // Empty skeleton/connections with an ignored extension mini-field: both same-size variants are valid models.
    const std::array<std::uint32_t, 11> words{
        0x200, 0x8000000cU, 0x201, 4, 0, 0x600, 0x8000001aU, 0x601, 18, 0x00000401, 0x04040000};
    std::vector<std::byte> bytes;
    for (const auto word : words) for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<std::byte>((word >> shift) & 0xffU));
    bytes.insert(bytes.end(), 4, std::byte{});
    bytes.push_back(std::byte{0x7f}); bytes.push_back(std::byte{4}); bytes.insert(bytes.end(), 4, std::byte{});
    const auto write = [&](std::string_view name, const auto& data) {
        std::ofstream file(root / "art/models" / name, std::ios::binary);
        file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!file) throw std::runtime_error("cannot write MP cached-model fixture");
    };
    write("refresh.alo", bytes); write("unused.alo", bytes);
    const std::vector<std::byte> empty; write("invalid.alo", empty);
    const std::array mounts{eawr::vfs::MountSpec{"fixture", root, "data", {}}};
    auto source = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    eawr::scene::VfsAssetCache raw(*source);
    raw.end_model_load(std::numeric_limits<std::uint64_t>::max());
    eawr::core::load_profile::Recording ordinary;
    eawr::core::load_profile::active = &ordinary;
    const auto* old = raw.model("data/art/models/refresh.alo");
    eawr::core::load_profile::active = nullptr;
    expect(old && ordinary.counters[static_cast<std::size_t>(eawr::core::load_profile::Counter::sha_reused_bytes)] == 0,
        "unrestricted gameplay keeps its original no-hash decode behavior");
    const auto initial_decodes = raw.model_stats().unique_loads;
    bytes.back() = std::byte{1}; write("refresh.alo", bytes);
    const auto expected = eawr::core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    auto view = require(eawr::vfs::Vfs::preparation_view(source, {}));
    eawr::scene::VfsAssetCache first(view), second(view);
    auto unproven_ahead = require(first.shared_model_ahead("data/art/models/refresh.alo"));
    expect(unproven_ahead.get() == old && view.model_refresh_cost().entries == 0,
        "an unused hint does not refresh or publish an unproven cached model");
    auto unused = require(first.shared_model_ahead("data/art/models/unused.alo"));
    expect(unused != nullptr, "the unused speculative model was decoded successfully");
    std::promise<void> start; const auto ready = start.get_future().share();
    auto a = std::async(std::launch::async, [&] { ready.wait(); return first.shared_model("data/art/models/refresh.alo"); });
    auto b = std::async(std::launch::async, [&] { ready.wait(); return second.shared_model("data/art/models/refresh.alo"); });
    start.set_value();
    auto refreshed = require(a.get()), same = require(b.get());
    expect(refreshed.get() == same.get() && refreshed.get() != old && old->bones.empty(),
        "racing MP consumers share one fresh decode while the old raw owner remains valid");
    expect(raw.model_stats().unique_loads == initial_decodes + 2 && view.model_refresh_cost().entries == 1,
        "one unused decode-ahead and exactly one required refresh were decoded");
    eawr::core::load_profile::Recording memo;
    eawr::core::load_profile::active = &memo;
    const auto digest = first.sha256("data/art/models/refresh.alo");
    const auto other_digest = second.sha256("data/art/models/refresh.alo");
    eawr::core::load_profile::active = nullptr;
    expect(digest == expected && other_digest == expected
        && memo.counters[static_cast<std::size_t>(eawr::core::load_profile::Counter::sha_bytes)] == 0,
        "the consumed fresh decode supplies its SHA to both getters without rereading current bytes");
    expect(!first.shared_model_ahead("data/art/models/invalid.alo") && !first.shared_model("data/art/models/invalid.alo"),
        "parse refusal is stable through the ordered consumer");
    const auto closure = require(view.seal_content());
    expect(closure.size() == 2 && std::none_of(closure.begin(), closure.end(), [](const auto& input) {
        return input.logical_path.find("unused") != std::string::npos;
    }), "only consumed model/refusal bytes enter the closure; unused successful hints do not");
    expect(!first.shared_model("data/art/models/unused.alo"), "an unused decoded hint cannot bypass the sealed agreement");
    bytes.back() = std::byte{2}; write("refresh.alo", bytes);
    expect(first.sha256("data/art/models/refresh.alo") == expected && !view.open("data/art/models/refresh.alo"),
        "cached immutable model bytes keep their own identity while a changed late file read is refused");
    require(source->open("data/art/models/refresh.alo"));

    // #6288 review: a verified view's refused read stays out of the store the unrestricted presentation cache shares.
    write("view_failure.alo", bytes);
    auto failing_source = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    auto failing_view = require(eawr::vfs::Vfs::preparation_view(failing_source, {}));
    require(failing_view.open("data/art/models/view_failure.alo"));
    static_cast<void>(require(failing_view.seal_content()));
    bytes.back() = std::byte{3}; write("view_failure.alo", bytes);
    eawr::scene::VfsAssetCache failing_viewer(failing_view), presentation(*failing_source);
    expect(!failing_viewer.shared_model("data/art/models/view_failure.alo"),
        "an agreed file that changed after sealing is refused through the verified view");
    expect(static_cast<bool>(presentation.shared_model("data/art/models/view_failure.alo")),
        "the unrestricted presentation cache is not served the view's cached refusal");

    // A concurrent service consumer must not spend the ordered provider's incoming-entry protection on a refresh.
    auto protected_source = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    eawr::scene::VfsAssetCache incoming(*protected_source);
    incoming.end_model_load(std::numeric_limits<std::uint64_t>::max());
    expect(incoming.model("data/art/models/refresh.alo") != nullptr, "incoming gameplay model has an unproven decode");
    incoming.begin_galactic_preparation();
    auto protected_view = require(eawr::vfs::Vfs::preparation_view(protected_source, {}));
    eawr::scene::VfsAssetCache::ModelPreparationScope preparation(protected_view, 0);
    expect(preparation.active(), "incoming entries permit a bounded preparation window");
    eawr::scene::VfsAssetCache service(protected_view), owner(protected_view);
    auto service_model = require(service.shared_model("data/art/models/refresh.alo"));
    std::weak_ptr<const eawr::assets::Model> protected_refresh = service_model;
    service_model.reset();
    expect(!protected_refresh.expired(), "a non-owning refresh retains the ordered provider's incoming protection at zero budget");
    const auto refreshed_loads = incoming.model_stats().unique_loads;
    std::string owner_digest;
    auto consumed = require(owner.shared_model("data/art/models/refresh.alo", owner_digest, &preparation));
    expect(!owner_digest.empty() && incoming.model_stats().unique_loads == refreshed_loads,
        "the ordered owner consumes the same protected refresh without another decode");
    consumed.reset();
    expect(protected_refresh.expired(), "ordered consumption releases the transferred protection and applies the zero budget");
}

void nonce_bound_preparation() {
    const auto wait_for = [](const auto& condition) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!condition()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    };
    struct Gate {
        std::mutex mutex;
        std::condition_variable changed;
        bool entered{}, open{};
        std::atomic<unsigned> builds{};
        std::weak_ptr<cp::GameSession> abandoned;
    };
    auto gate = std::make_shared<Gate>();
    struct OpenOnExit {
        std::shared_ptr<Gate> gate;
        ~OpenOnExit() { { const std::lock_guard lock(gate->mutex); gate->open = true; } gate->changed.notify_all(); }
    } unblock{gate};
    auto local = std::make_shared<Local>(); auto content = local->content;
    content.prepare_session = [local, gate](const cp::CampaignSetupPlan& plan, std::string_view) -> Result<cp::MpPreparedSession> {
        static_cast<void>(local);
        const auto number = ++gate->builds;
        auto game = std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy())));
        if (number == 1) {
            std::unique_lock lock(gate->mutex); gate->abandoned = game; gate->entered = true;
            gate->changed.wait(lock, [&] { return gate->open; });
        }
        return Result<cp::MpPreparedSession>::success({game, {}, {}, sim::identity_domain("provider", "immutable fixture").digest});
    };
    auto backend = std::make_shared<viewer::GalacticLobbyBackend>(content);
    const auto options = two_side_options(*local);
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    snapshot.start_attempt[0] = 1;
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    const auto pending = [](const auto& result) { return !result && net::is_start_pending(result.error()); };
    expect(pending(viewer::GalacticLobbyBackend::offer_async(backend, snapshot, seats)), "first nonce-bound preparation starts asynchronously");
    expect(wait_for([&] { const std::lock_guard lock(gate->mutex); return gate->entered; }), "first attempt owns a running candidate");
    backend->abandon_prepare(); snapshot.start_attempt[0] = 2;
    expect(pending(viewer::GalacticLobbyBackend::offer_async(backend, snapshot, seats)), "retry waits for an uninterruptible old worker without reusing it");
    { const std::lock_guard lock(gate->mutex); gate->open = true; } gate->changed.notify_all();
    std::optional<net::SetupOffer> offered;
    expect(wait_for([&] {
        auto result = viewer::GalacticLobbyBackend::offer_async(backend, snapshot, seats);
        if (pending(result)) return false;
        offered = require(std::move(result)); return true;
    }), "fresh attempt completes after discarding the old result");
    expect(gate->builds == 2 && gate->abandoned.expired(), "old nonce result is freed and equal choices derive anew exactly once");
    const auto domains = require(backend->preparation_domains(*offered));
    expect(std::any_of(domains.begin(), domains.end(), [](const auto& domain) { return domain.name == "gc-prepared-owner"; })
        && std::any_of(domains.begin(), domains.end(), [](const auto& domain) { return domain.name == "gc-prepared-provider"; }),
        "prepared claim supplements all ordinary identities with owner archives and provider content");
    require(backend->identify(*offered));
    expect(gate->builds == 2, "sealing and final identify retain the exact same candidate");
    std::weak_ptr<cp::GameSession> accepted = backend->agreement()->session;
    backend->abandon_prepare();
    expect(!backend->agreement() && accepted.expired(), "cancelling an identified attempt releases its owner and services");

    Local plain;
    auto draft = require(net::galactic_roster_draft(snapshot, plain.catalog()));
    const cp::MpSessionTerms terms{options.seed, plain.content.command_quota, plain.content.byte_quota};
    auto agreement = require(cp::seal_mp_agreement(plain.content, draft, terms));
    const auto before = require(cp::prepared_mp_domains(agreement));
    agreement.provider_identity.digest[0] = 7;
    expect(require(cp::prepared_mp_domains(agreement)) != before, "provider input mismatch is visible even with an equal galaxy hash");
    agreement.provider_identity = {}; agreement.provider_identity_required = true;
    expect(!cp::prepared_mp_domains(agreement), "an opaque custom runtime without an input identity fails closed");
}

void acceptance_final_tick_agrees() {
    auto local = std::make_shared<Local>();
    viewer::GalacticLobbyBackend backend(local->content);
    auto options = two_side_options(*local);
    const auto snapshot = snapshot_of(options, {seat_of(0, 1, options, 1, "Host"), seat_of(1, 2, options, 2, "Guest")});
    const std::vector<net::SetupSeat> seats{{0, {1}, 1}, {1, {2}, 2}};
    expect(backend.final_tick_count() == sim::galactic::galactic_max_ticks, "a real game carries no acceptance tick limit");
    expect(require(backend.offer(snapshot, seats)).final_tick_count == sim::galactic::galactic_max_ticks, "the ordinary offer keeps the default cap");
    backend.acceptance_final_tick(3900);
    expect(backend.final_tick_count() == 3900, "the acceptance limit is readable by the setup hook");
    expect(require(backend.offer(snapshot, seats)).final_tick_count == 3900, "host and joiner offers carry the same acceptance limit");
}

// The same projection used by ViewerHost, compiled without Godot.
struct LaunchOptions {
    std::shared_ptr<viewer::GalacticLanMatch> lan_match;
    std::shared_ptr<viewer::GalacticSeatDoor> lan_door;
    std::shared_ptr<viewer::GalacticLaunch> lan_start;
    std::vector<eawr::viewer::galactic::LanPlayer> lan_players;
    std::vector<eawr::viewer::galactic::LanFaction> lan_factions;
    std::string campaign;
    std::uint32_t seat{};
};
// #4453: a room whose guests came and went. Staging slots and seat ids have gaps and are not in roster order; the expected
// rows are written out, so the check does not repeat the projection it tests.
void launch_projection_of_a_sparse_roster() {
    const auto launch = std::make_shared<viewer::GalacticLaunch>();
    launch->options.campaign = "Sparse";
    launch->seat = 9;
    launch->roster.seats = {
        {0, sim::SeatId{4}, 2, {"Host", "Empire", 0, 0, 2}, true},
        {7, sim::SeatId{9}, 1, {"Late guest", "Rebel", 0, 0, 1}, true},
        {3, sim::SeatId{6}, 2, {"Partner", "Empire", 0, 0, 2}, true},
    };
    LaunchOptions options;
    options.lan_players.push_back({42, sim::SeatId{42}, "Stale", "Stale", {}});
    eawr::viewer::galactic::apply_lobby_launch(options, launch);
    expect(options.seat == 9 && options.campaign == "Sparse" && options.lan_start == launch && !options.lan_match,
        "the local seat is the agreed seat id, not a position in the roster");
    struct Row { net::PeerIndex peer; std::uint32_t seat; std::string player, faction; };
    const std::vector<Row> expected{{0, 4, "Host", "Empire"}, {1, 9, "Late guest", "Rebel"}, {2, 6, "Partner", "Empire"}};
    expect(options.lan_players.size() == expected.size(), "a new launch replaces the identities of the last one");
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& shown = options.lan_players[i];
        expect(shown.peer == expected[i].peer && shown.seat.value == expected[i].seat && shown.player == expected[i].player
            && shown.faction == expected[i].faction, "each match peer keeps the seat, name and faction of its own roster row");
    }
    expect(options.lan_players[0].departure_control == options.lan_players[2].departure_control
        && options.lan_players[0].departure_control != options.lan_players[1].departure_control,
        "players who share a faction are recognised by their logical player, wherever they sit in the roster");
}
void verify_launch(const std::vector<std::shared_ptr<viewer::GalacticLaunch>>& launches, bool host_saves = false) {
    const auto initial_tick = launches.front()->owner->initial_tick;
    using Live = eawr::platform::LiveGameSession;
    std::vector<std::unique_ptr<Live>> games;
    // #6012: a save made by the host of a lobby-started game, on the start path itself (no hand-set save campaign).
    const auto save_directory = std::filesystem::temp_directory_path() / "eawr-lobby-launch-save-6012";
    if (host_saves) {
        std::filesystem::create_directories(save_directory);
        std::filesystem::remove(save_directory / "lobby save.eawrsave");
    }
    for (std::size_t peer = 0; peer < launches.size(); ++peer) {
        const auto& launch = launches[peer];
        LaunchOptions options;
        eawr::viewer::galactic::apply_lobby_launch(options, launch);
        expect(options.lan_match && options.lan_start == launch && options.campaign == "Multiplayer"
            && options.seat == launch->seat, "viewer options retain the agreed campaign, local seat and match");
        expect(options.lan_players.size() == launches.size(), "one LAN HUD identity per human seat");
        for (std::size_t i = 0; i < options.lan_players.size(); ++i) {
            const auto& player = options.lan_players[i];
            const auto& seat = launch->roster.seats[i];
            expect(player.peer == i && player.seat == seat.seat && player.player == seat.selection.name
                && player.faction == seat.selection.faction, "LAN HUD identities follow the dense agreed seat order");
        }
        expect(options.lan_match->local_seat().value == launch->seat, "driver and viewer use the same local seat");
        expect(launch->owner->session && launch->owner->session->completed_tick() == initial_tick,
            "launch keeps the agreed initial owner");
        Live::Options live; live.pacing = Live::Pacing::driven; live.workers = peer % 2 == 0 ? 1 : 4;
        if (host_saves) live.saves.directory = save_directory.string();
        games.push_back(require(launch->start(std::move(live))));
    }
    constexpr std::uint64_t ticks = 12;
    for (auto& game : games) game->advance_to(initial_tick + ticks);
    for (auto& game : games) expect(game->wait_for(initial_tick + ticks, std::chrono::seconds(20)), "committed GC lobby advances agreed ticks");
    for (std::size_t peer = 0; peer < launches.size(); ++peer) {
        const auto& launch = launches[peer];
        const auto recovery = launch->match->view();
        expect(recovery.recovery_anchor && recovery.recovery_anchor->completed_tick >= initial_tick + ticks
            && recovery.recovery_refusal.empty(),
            "real committed launches retain recovery through their current completed frontier");
        const auto remote = static_cast<net::PeerIndex>((peer + 1) % launches.size());
        auto retained = launch->match->recovery_package(remote,
            {*recovery.recovery_anchor, launch->roster.seats[remote].seat});
        expect(retained.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "the live loading owner answers its retained-checkpoint query");
        const auto package = require(retained.get());
        expect(package.checkpoint.completed_tick == initial_tick
            && package.frontier.completed_tick >= initial_tick + ticks,
            "new and resumed launches retain the initial checkpoint separately from the advancing frontier");
    }
    if (host_saves) {
        // After the recovery checks above: a save refreshes the retained checkpoint, which those checks pin to the initial one.
        eawr::platform::LiveSaveRequest request; request.seat = sim::SeatId{launches.front()->seat}; request.name = "lobby save";
        const auto save_token = games.front()->request_save(request);
        expect(save_token != 0, "the host requests a save of the lobby-started game");
        const auto save_horizon = initial_tick + ticks + 12;
        for (auto& game : games) game->advance_to(save_horizon);
        for (auto& game : games) expect(game->wait_for(save_horizon, std::chrono::seconds(20)), "lobby-started games continue past the save");
        expect(games.front()->wait_save(save_token, std::chrono::seconds(30)), "the lobby-started game's save is published");
        const auto slot = require(eawr::platform::read_save_slot(save_directory.string(), "lobby save"));
        expect(slot.campaign && slot.campaign->multiplayer && slot.campaign->campaign == "Multiplayer" && !slot.campaign->faction.empty()
            && slot.campaign->seat == launches.front()->seat,
            "a save made on the lobby start path records its campaign (campaign_identity), as the lobby's Load Game needs");
        const auto listed = require(eawr::platform::list_saved_games(save_directory));
        expect(std::any_of(listed.begin(), listed.end(), [](const auto& row) {
                   return row.name == "lobby save" && row.campaign && row.campaign->multiplayer && !row.diagnostic; }),
            "the saved game is listed as a loadable multiplayer campaign");
        eawr::testing::remove_temp_directory(save_directory);
    }
    for (auto& game : games) game->stop();
    const auto hashes = games.front()->tick_hashes();
    expect(hashes.size() >= ticks, "all agreed tick hashes were recorded");
    for (const auto& game : games) expect(game->tick_hashes() == hashes, "lobby-launched peers have equal state hashes on every tick");
}

// The mod description accepts some invisible direction marks that the room codec refuses. The host must see that before it
// opens a room, so it can send "not known" instead of a list that would refuse its first guest.
void mod_text_the_room_cannot_carry() {
    eawr::mods::ModDescription plain;
    plain.complete = true;
    plain.entries.push_back({eawr::mods::DescriptionKeyKind::manual, "", "Plain Mod", std::nullopt, std::nullopt});
    const auto fine = eawr::mods::encode_description(plain);
    expect(fine && net::valid_lobby_mod_description(*fine), "an ordinary mod list passes the room codec check");
    auto marked = plain;
    marked.entries.front().name = "Mod" "\xE2\x80\x8E";
    const auto bytes = eawr::mods::encode_description(marked);
    expect(bytes.has_value(), "the description model accepts a left-to-right mark in a name");
    expect(bytes && !net::valid_lobby_mod_description(*bytes), "the room codec check refuses it, so the host falls back to an empty list");
    expect(net::valid_lobby_mod_description({}), "an empty list is always carried");
    if (fine && !fine->empty()) {
        auto old = *fine;
        old[0] = 1;
        expect(!net::valid_lobby_mod_description(old), "the previous mod-description format is refused");
        const std::vector<std::uint8_t> truncated(fine->begin(), fine->end() - 1);
        expect(!net::valid_lobby_mod_description(truncated), "a truncated list is refused");
    }
}

// slow_load: every peer's session build takes this long, as a Remake campaign build does for minutes. With it the
// link and setup timeouts are cut to a fraction of the build, so the room only starts if (1) the room is serviced
// through each build (#6045: the derivation runs on a worker thread and the offer hook answers pending, so this
// thread keeps pumping both peers; #6042's while_pumping still covers the identify and build hooks) and (2) the host
// does not time the guest's preview wait while the guest derives (SetupOptions::untimed_preview_wait). Removing
// either one fails the room. With `slow_load` the host's Start must also return at once and show a pending Start
// with its progress text, and a worker-side derivation never touches the peers (it only sleeps).
void viewer_staging_room(std::uint64_t final_tick_count = 0, bool resume = false,
    std::chrono::milliseconds slow_load = std::chrono::milliseconds::zero(), bool decline = false, bool host_leaves = false,
    bool uncheckable = false) {
    Local host_content, guest_content;
    std::atomic<unsigned> slow_builds{};
    const auto slow_build = [slow_load, &slow_builds] {
        ++slow_builds;
        std::this_thread::sleep_for(slow_load);
    };
    if (slow_load.count() > 0) {
        for (auto* local : {&host_content, &guest_content})
            local->content.prepare_session = [slow_build](const cp::CampaignSetupPlan& plan, std::string_view)
                -> eawr::core::Result<cp::MpPreparedSession> {
                slow_build();
                return eawr::core::Result<cp::MpPreparedSession>::success({
                    std::make_shared<cp::GameSession>(require(cp::GameSession::create(plan.galaxy()))), {}, {},
                    sim::identity_domain("synthetic-runtime", "no external services").digest});
            };
    }
    for (auto* local : {&host_content, &guest_content}) {
        auto solo = local->data.campaigns.front();
        solo.name = "SoloEmpire"; solo.is_multiplayer = false; solo.starting_active_player = "EMPIRE";
        local->data.campaigns.push_back(std::move(solo));
    }
    auto host_backend = std::make_shared<viewer::GalacticLobbyBackend>(host_content.content);
    auto guest_backend = std::make_shared<viewer::GalacticLobbyBackend>(guest_content.content);
    // An uncheckable list is what the host sends when its mod text cannot travel: no bytes, and the room still opens.
    if (uncheckable) host_backend->set_mounted_mods({});
    else host_backend->set_mounted_mods({3, 1, 0, 0, 0, 0});
    expect(host_backend->final_tick_count() == sim::galactic::galactic_max_ticks
        && guest_backend->final_tick_count() == sim::galactic::galactic_max_ticks, "ordinary GC keeps the default session cap");
    if (final_tick_count) {
        host_backend->acceptance_final_tick(final_tick_count);
        guest_backend->acceptance_final_tick(final_tick_count);
    }
    const viewer::LanLobbyBuilder builder = [](const auto&) {
        eawr::core::Diagnostic failure; failure.code = "EAWR-TEST-0002"; failure.message = "a campaign room never builds a skirmish setup";
        return eawr::core::Result<eawr::sim::tactical::TacticalSetup>::failure(std::move(failure));
    };
    std::vector<std::string> host_waits; // #9009: the host's lines about the guest's mod review
    auto host = viewer::make_lan_match(), guest = viewer::make_lan_match();
    host->set_diagnostic_logger([&host_waits](const std::string_view line) {
        if (line.find("reason=blocked-mod-review") != std::string_view::npos) host_waits.emplace_back(line);
    });
    host->configure_seats({1, 2}); guest->configure_seats({1, 2});
    host->configure_lobby("Host", 0, {}, builder); guest->configure_lobby("Guest", 1, {}, builder);
    host->configure_galactic(host_backend); guest->configure_galactic(guest_backend);
    if (slow_load.count() > 0) {
        const std::chrono::milliseconds cut = slow_load * 4 / 9; // each timeout is under half of a build
        host->set_timeouts_for_test(cut, cut); guest->set_timeouts_for_test(cut, cut);
    }

    // The mode is the host's: a room that never gets the options is a skirmish room.
    {
        auto plain = viewer::make_lan_match();
        plain->configure_seats({1, 2}); plain->configure_lobby("Plain", 0, {}, builder); plain->configure_galactic(host_backend);
        plain->host(0);
        expect(!plain->galactic_room() && !plain->take_galactic_launch() && !plain->set_galactic_game(net::GalacticLobbyOptions{}), "no GC options, no GC room (and empty options are refused)");
        plain->cancel();
    }
    host->host(0);
    const auto options = two_side_options(host_content);
    expect(host->set_galactic_game(options), "the host opens the room in Galactic Conquest mode");
    expect(host->galactic_room(), "the room's mode is read from the host's options");
    const eawr::skirmish::FixtureOptions none{};
    host->pump_setup(none);
    guest->join("127.0.0.1:" + std::to_string(host->view().port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::string milestone = "admission";
    const auto wait = [&](const auto& predicate) {
        while (true) {
            host->pump_setup(none);
            guest->pump_setup(none);
            if (predicate()) return;
            if (std::chrono::steady_clock::now() >= deadline) {
                const auto describe = [](const auto& peer) {
                    const auto state = peer->lobby_state();
                    const auto start = peer->galactic_start();
                    return "room=" + std::to_string(state ? static_cast<int>(state->snapshot.phase) : -1)
                        + " setup=" + std::to_string(start && start->room->setup_phase()
                            ? static_cast<int>(*start->room->setup_phase()) : -1)
                        + " revision=" + std::to_string(state ? state->snapshot.revision : 0)
                        + " ready=" + (state && !state->snapshot.seats.empty() && state->snapshot.seats[0].ready ? "1" : "0")
                        + (state && state->snapshot.seats.size() > 1 && state->snapshot.seats[1].ready ? "1" : "0")
                        + " notice=" + (state && state->notice ? state->notice->message : "none")
                        + " phase=" + std::to_string(static_cast<int>(peer->view().phase))
                        + " reason=" + std::to_string(static_cast<int>(peer->view().reason))
                        + " is_host=" + std::to_string(peer->view().host)
                        + " connected=" + std::to_string(peer->view().connected)
                        + " port=" + std::to_string(peer->view().port)
                        + " code=" + peer->view().diagnostic_code + " " + peer->view().message;
                };
                expect(false, "galactic staging deadline at " + milestone + " resume=" + std::to_string(resume)
                    + " final=" + std::to_string(final_tick_count) + "; host " + describe(host) + "; guest " + describe(guest));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto synchronized = [&] {
        const auto host_state = host->lobby_state();
        const auto guest_state = guest->lobby_state();
        return host_state && guest_state && host_state->snapshot.seats.size() == 2 && guest_state->snapshot == host_state->snapshot
            && !guest_state->identity_pending && !host_state->identity_pending;
    };
    wait([&] { return guest->view().mod_review_pending; });
    expect(guest->view().host_mod_description == (uncheckable ? Bytes{} : Bytes({3, 1, 0, 0, 0, 0})),
        "guest review receives the host's description before staging");
    for (unsigned i = 0; i < 10; ++i) { host->pump_setup(none); guest->pump_setup(none); }
    expect(guest->view().mod_review_pending && !guest->lobby_state()
        && !guest_backend->checkpoint_progress().restored,
        "guest does not process lobby or checkpoint traffic before mod review");
    const auto before_review = host->lobby_state()->snapshot;
    std::vector<net::SetupSeat> pending_bindings;
    for (std::size_t i = 0; i < before_review.seats.size(); ++i)
        pending_bindings.push_back({static_cast<net::PeerIndex>(i), before_review.seats[i].seat, before_review.seats[i].player});
    expect(!host->lobby_galactic_checkpoint(options, pending_bindings)
        && host->lobby_state()->snapshot == before_review,
        "host cannot start checkpoint selection while a guest is reviewing mods");
    {
        // Owner 2026-11-19: the room says who is still checking the host's mods. The host knows the guest's acknowledgement is missing.
        const auto pending = host->lobby_state();
        expect(pending && pending->mod_checks_known && pending->mod_checks.size() == 2 && pending->mod_checks[0].done && !pending->mod_checks[1].done,
            "the host sees the reviewing guest as still checking mods and itself as done");
        expect(pending && !pending->mod_checks[0].prompt_open && !pending->mod_checks[1].prompt_open, "no prompt is open yet");
        // #9009: the guest says when its "Mods differ" prompt opens and closes; the host shows it, and nothing else changes.
        const auto prompt_open = [&] {
            const auto state = host->lobby_state();
            return state && state->mod_checks.size() == 2 && state->mod_checks[1].prompt_open;
        };
        guest->report_mod_prompt(true);
        wait(prompt_open);
        guest->report_mod_prompt(false);
        wait([&] { return !prompt_open(); });
        guest->report_mod_prompt(true);
        wait(prompt_open);
        expect(host->lobby_state()->snapshot == before_review && !host->lobby_state()->mod_checks[1].done,
            "an open prompt changes no room state and does not count as an answer");
        for (unsigned i = 0; i < 50; ++i) { host->pump_setup(none); guest->pump_setup(none); }
        const auto says = [&](const std::size_t line, const std::string_view reason) {
            return host_waits[line].find(reason) != std::string::npos;
        };
        expect(host_waits.size() == 4 && says(0, "waiting_for=guest-message") && says(1, "waiting_for=prompt-answer")
                && says(2, "waiting_for=guest-message") && says(3, "waiting_for=prompt-answer"),
            "the host's log names what the review waits for, one line per change (got " + std::to_string(host_waits.size()) + ")");
    }
    if (host_leaves) {
        milestone = "host leaves during review";
        host->cancel();
        wait([&] { return guest->view().phase == viewer::LanPhase::ended; });
        expect(!guest->view().mod_review_pending, "host disconnect ends a pending mod review");
        guest->cancel();
        return;
    }
    if (decline) {
        milestone = "guest declines review";
        guest->lobby_leave(); guest->cancel();
        wait([&] { const auto state = host->lobby_state(); return state && state->snapshot.seats.size() == 1; });
        expect(host->lobby_state()->snapshot.phase == net::LobbyPhase::staging, "declining leaves the host in staging");
        host->cancel();
        return;
    }
    guest->accept_mod_review();
    wait(synchronized);
    {
        // Both lobbies show every player's mod check as done: the host from the acknowledgements, the guest from the host's report.
        const auto all_done = [](const std::optional<viewer::LanLobbyState>& state) {
            return state && state->mod_checks_known && state->mod_checks.size() == 2
                && std::all_of(state->mod_checks.begin(), state->mod_checks.end(), [](const auto& row) { return row.done && !row.prompt_open; });
        };
        wait([&] { return all_done(host->lobby_state()) && all_done(guest->lobby_state()); });
        expect(all_done(host->lobby_state()) && all_done(guest->lobby_state()), "after the review every player's mod check shows as done in both lobbies");
    }
    expect(guest->galactic_room() && net::lobby_game_mode(guest->lobby_state()->snapshot.game) == net::LobbyGameMode::galactic,
        "the guest reads the same mode from the same revision");
    {
        const auto state = host->lobby_state();
        const auto& seats = state->snapshot.seats;
        expect(seats[0].selection.slot == 1 && seats[0].selection.faction == "REBEL" && seats[0].selection.team == 1
            && seats[1].selection.slot == 2 && seats[1].selection.faction == "EMPIRE" && seats[1].selection.team == 2
            && seats[0].player == 1 && seats[1].player == 2, "the host sits on the first human row, the guest on the free one");
    }
    {
        const auto& campaigns = host_backend->campaigns();
        const auto* solo = cp::find_mp_lobby_campaign(campaigns, "SoloEmpire");
        expect(solo != nullptr, "the co-op campaign is available in the room");
        if (solo) {
            const auto coop = require(net::default_galactic_lobby_options(*solo, difficulty, match_seed));
            expect(host->lobby_galactic_game(coop), "host can switch both seats to a different co-op faction");
            wait([&] { return synchronized() && host->lobby_state()->snapshot.game.map == "SoloEmpire"; });
            const auto seats = host->lobby_state()->snapshot.seats;
            expect(seats[0].player == 2 && seats[1].player == 2, "both seats share the authored human faction");
            expect(host->lobby_galactic_game(options), "host can return to multiplayer campaigns");
            wait([&] { return synchronized() && host->lobby_state()->snapshot.game.map == "Multiplayer"; });
            {
                // D8: back on a multiplayer campaign the guest has a faction row of its own again, not the host's.
                const auto back = host->lobby_state()->snapshot.seats;
                expect(back.size() == 2 && back[0].selection.slot == 1 && back[1].selection.slot == 2 && back[0].player != back[1].player,
                    "after the switch back each seat holds its own faction row");
            }
            {
                // The same with the campaign's fresh default (the host's row planned only, what the lobby screen publishes on a switch):
                // the guest claims the next row, so the room plans two human sides again.
                expect(host->lobby_galactic_game(coop), "host switches to the co-op campaign again");
                wait([&] { return synchronized() && host->lobby_state()->snapshot.game.map == "SoloEmpire"; });
                const auto* multiplayer = cp::find_mp_lobby_campaign(campaigns, "Multiplayer");
                expect(multiplayer != nullptr, "the multiplayer campaign is in the room list");
                if (multiplayer) {
                    const auto fresh_default = require(net::default_galactic_lobby_options(*multiplayer, difficulty, match_seed));
                    expect(host->lobby_galactic_game(fresh_default), "host switches back to the multiplayer campaign with its fresh default");
                    wait([&] { return synchronized() && host->lobby_state()->snapshot.game.map == "Multiplayer"; });
                    const auto again = host->lobby_state()->snapshot;
                    const auto planned = require(net::decode_galactic_lobby_game(again.game));
                    std::size_t humans{};
                    for (const auto& row : planned.rows) humans += row.human ? 1U : 0U;
                    expect(again.seats.size() == 2 && humans == 2 && again.seats[0].selection.slot != again.seats[1].selection.slot
                            && again.seats[0].player != again.seats[1].player,
                        "the guest claims its own row on the fresh default: two planned rows, one seat each");
                    expect(host->lobby_galactic_game(options), "host restores the room options");
                    wait([&] { return synchronized() && host->lobby_state()->snapshot.game.map == "Multiplayer"; });
                }
            }
            expect(host->lobby_galactic_checkpoint(options, {{0, {11}, 1}, {1, {12}, 2}}), "restore separate rows for later checks");
            wait([&] { return synchronized() && host->lobby_state()->snapshot.seats[0].player == 1; });
        }
    }
    // The checkpoint UI changes rows and owner assignments in one existing lobby revision.
    {
        // Keep the guest's request budget for the faction-move checks below. Its admission/name,
        // two moves and final Ready already exercise the four-request staging window.
        auto colour_choice = host->lobby_state()->snapshot.seats[0].selection;
        colour_choice.colour = 5;
        expect(host->lobby_select(colour_choice), "host selects its profile colour before saved assignment");
        wait(synchronized);
        expect(host->lobby_ready(true), "host accepts before saved mapping changes");
        wait([&] { return synchronized() && host->lobby_state()->snapshot.seats[0].ready; });
        const std::vector<net::SetupSeat> swapped{{0, {12}, 2}, {1, {11}, 1}};
        expect(host->lobby_galactic_checkpoint(options, swapped), "host atomically maps saved factions");
        wait([&] { return synchronized() && host->lobby_state()->snapshot.seats[0].player == 2; });
        expect(host->lobby_state()->snapshot.seats[1].player == 1, "both owners change in the same snapshot");
        expect(host->lobby_state()->snapshot.seats[0].selection.colour == 5,
            "saved faction mapping preserves the host's existing colour choice");
        const auto mapped = host->lobby_state()->snapshot;
        expect(mapped.seats[0].ready && !mapped.seats[1].ready, "saved mapping changes leave the guest to accept again");
        const auto before = host->lobby_state()->snapshot;
        expect(!guest->lobby_galactic_checkpoint(options, swapped), "joiner cannot assign saved factions");
        auto invalid = swapped; invalid[1].player = 999;
        expect(!host->lobby_galactic_checkpoint(options, invalid) && host->lobby_state()->snapshot == before,
            "invalid saved faction refuses without partially changing the room");
        expect(host->lobby_galactic_checkpoint(options, {{0, {11}, 1}, {1, {12}, 2}}), "host restores the room factions");
        wait([&] { return synchronized() && host->lobby_state()->snapshot.seats[0].player == 1; });
    }
    // A difficulty-only edit must also become a live room revision on the guest.
    auto difficulty_only = options;
    difficulty_only.difficulty = "Hard_Default";
    expect(host->lobby_galactic_game(difficulty_only), "the host edits only difficulty");
    milestone = "difficulty edit";
    wait([&] { return synchronized() && require(net::decode_galactic_lobby_game(guest->lobby_state()->snapshot.game)) == difficulty_only; });
    // A host edit of the options is one shared revision.
    auto changed = options;
    changed.custom = true; changed.credits = 6500; changed.starting_tech = 2; changed.maximum_tech = 4;
    changed.allow_heroes = false; changed.difficulty = "Hard_Default"; changed.auto_resolve = 3; changed.vote_timeout = 45;
    expect(host->lobby_galactic_game(changed), "the host edits the campaign options");
    milestone = "option edit";
    wait([&] { return synchronized() && require(net::decode_galactic_lobby_game(guest->lobby_state()->snapshot.game)) == changed; });
    expect(!guest->lobby_galactic_game(options) && !guest->set_galactic_game(options), "a guest cannot edit the options or the mode");
    {   // Not a multiplayer campaign: refused by the host's validator, the room unchanged.
        const auto before = host->lobby_state()->snapshot;
        auto solo = changed; solo.campaign = "Solo";
        expect(!host->lobby_galactic_game(solo) && host->lobby_state()->snapshot == before, "a campaign outside the multiplayer list is refused");
    }
    {   // Invalid custom settings must not replace the published room.
        const auto before = host->lobby_state()->snapshot;
        auto invalid = changed; invalid.maximum_tech = invalid.starting_tech - 1;
        expect(!host->lobby_galactic_game(invalid) && host->lobby_state()->snapshot == before,
            "inverted custom tech range is refused without publishing");
    }
    // A seat moves to another faction row; its side follows the row.
    auto choice = guest->lobby_state()->snapshot.seats[1].selection;
    choice.slot = 1;
    expect(guest->lobby_select(choice), "the guest picks the host's faction row");
    milestone = "seat move";
    wait([&] { return synchronized() && host->lobby_state()->snapshot.seats[1].selection.slot == 1 && host->lobby_state()->snapshot.seats[1].player == 1; });
    expect(host->lobby_state()->snapshot.seats[1].selection.faction == "REBEL" && host->lobby_state()->snapshot.seats[1].selection.team == 1
        && host->lobby_state()->snapshot.seats[1].player == 1, "the seat's faction, side and owner follow the row (co-op on one faction)");
    choice = guest->lobby_state()->snapshot.seats[1].selection; choice.slot = 2;
    expect(guest->lobby_select(choice), "the guest moves back to the second faction");
    wait([&] { return synchronized() && host->lobby_state()->snapshot.seats[1].selection.slot == 2 && host->lobby_state()->snapshot.seats[1].player == 2; });

    if (resume) {
        auto roster = require(net::galactic_roster_draft(host->lobby_state()->snapshot, host_content.catalog()));
        for (auto& seat : roster.seats) seat.seat_id.value += 10;
        for (auto& team : roster.teams) team.lead.value += 10;
        cp::MpSessionTerms terms; terms.seed = changed.seed;
        terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
        auto prepared = require(cp::seal_mp_agreement(host_content.content, roster, terms));
        const sim::InlineExecutor executor;
        for (unsigned tick = 0; tick < 7; ++tick) require(prepared.session->step(executor));
        const auto bytes = std::make_shared<const Bytes>(require(eawr::checkpoint::save_game_checkpoint(*prepared.session,
            eawr::checkpoint::game_identities(prepared.session->galaxy().setup()))));
        require(host_backend->select_checkpoint(host->lobby_state()->snapshot, roster, {{0, {11}, 1}, {1, {12}, 2}}, bytes, 1));
        milestone = "checkpoint transferred and privately restored";
        wait([&] { return host_backend->checkpoint_progress().agreed && guest_backend->checkpoint_progress().restored; });
        expect(host_backend->checkpoint_bytes() && guest_backend->checkpoint_bytes()
            && *guest_backend->checkpoint_bytes() == *bytes,
            "the restored guest retains its verified transfer buffer for recovery at N");
        expect(host_backend->initial_tick() == 7 && guest_backend->initial_tick() == 7, "TCP staging resumes at completed N");
        const auto saved_view = guest_backend->checkpoint_view();
        expect(saved_view && saved_view->completed_tick == 7 && saved_view->bindings[1].seat.value == 12
            && saved_view->peers[1] == guest->view().seat, "joiner reads the checkpoint tick and authenticated saved-seat mapping");
    }

    if (resume) {
        // #6128: the real handshake: only the host ever sees `agreed`, and the lobby's gate must let the guest go on its own restore
        // (it blocked the guest for ever, so no saved co-op game could start). From here the guest is present and restored.
        const auto guest_view = guest_backend->checkpoint_progress(), host_view = host_backend->checkpoint_progress();
        expect(guest_view.restored && !guest_view.agreed && host_view.agreed,
            "#6128 after the restore handshake only the host has agreed; the guest has restored");
        expect(!eawr::viewer::checkpoint_start_blocked(false, false, false, true, guest_view),
            "#6128 the guest is not blocked after its own restore");
        expect(!eawr::viewer::checkpoint_start_blocked(true, false, false, true, host_view), "#6128 the host's Start is not blocked once every guest restored");
    }
    if (resume) {
        milestone = "restored save needs no acceptance";
        wait([&] { return host->lobby_state()->start_enabled && guest->lobby_state()->snapshot.seats[1].ready; });
        const auto waiting = guest->lobby_state();
        expect(waiting->saved_game_restored && !waiting->ready_enabled && waiting->ready_reason == "The saved game is restored. Waiting for the host to start it.",
            "a guest with the save restored has nothing to press and reads what it waits for");
        expect(guest->lobby_ready(false) && guest->lobby_state()->snapshot.seats[1].ready, "a guest's press changes nothing in a restored room");
    } else {
        const auto waiting = host->lobby_state();
        expect(waiting && waiting->local_ready && !waiting->ready_enabled && !waiting->start_enabled
            && waiting->start_reason == "Waiting for every other player to accept the current setup.",
            "#8887 the campaign host has nothing to accept; Start names the players it waits for");
    }
    expect(guest->lobby_ready(true), "the guest readies the campaign setup; the host's seat already is (#8887)");
    milestone = "ready";
    wait([&] { return host->lobby_state()->snapshot.seats[0].ready && host->lobby_state()->snapshot.seats[1].ready; });
    expect(host_backend->can_start() && !host->galactic_start(), "production adapter is installed, but no launch precedes Start");
    {
        // #6468: while the host's mod digests are still being computed, Start waits for the refresh to the guests. A match never starts
        // with a mod list the guests were not given to check; the button is off with a reason, and a press does nothing.
        milestone = "mod refresh owed";
        host->expect_host_mod_refresh(true);
        const auto owed = host->lobby_state();
        expect(owed && !owed->start_enabled && owed->start_reason.find("mod") != std::string::npos,
            "#6468 Start is off with a reason while the host's mod list refresh is owed");
        host->start(none);
        expect(!host->galactic_start() && host->lobby_state()->snapshot.phase == net::LobbyPhase::staging && !host->lobby_state()->start_preparing,
            "#6468 pressing Start while the refresh is owed does not start the room");
        eawr::mods::ModDescription settled;
        settled.complete = true;
        settled.entries.push_back({eawr::mods::DescriptionKeyKind::manual, "", "Refresh Mod", std::nullopt, std::nullopt});
        const auto settled_bytes = eawr::mods::encode_description(settled);
        // A refused refresh (bytes the room codec rejects) keeps Start off and the refresh owed, and the retry with the real list works.
        expect(!host->refresh_host_mod_description({1, 2, 3}) && !host->lobby_state()->start_enabled
            && host->lobby_state()->start_reason.starts_with("Checking mod files"), "#6468 a refused refresh keeps Start off and stays owed");
        expect(!host->refresh_host_mod_description({}) && !host->lobby_state()->start_enabled, "#6468 an empty refresh is refused too");
        expect(settled_bytes && host->refresh_host_mod_description(*settled_bytes), "#6468 the retry with the settled mod list goes out as a refresh");
        wait([&] { return settled_bytes && guest->lobby_state()->snapshot.mounted_mods == *settled_bytes; });
        expect(!host->lobby_state()->start_reason.starts_with("Checking mod files"), "#6468 the owed-refresh reason is gone once the refresh went out");
    }
    milestone = "Start enabled";
    wait([&] { return host->lobby_state()->start_enabled; });
    const auto start_pressed = std::chrono::steady_clock::now();
    host->start(none);
    const auto start_returned = std::chrono::steady_clock::now() - start_pressed;
    const bool slow = slow_load.count() > 0 && !resume;
    if (slow) {
        // #6045: Start returns at once; the host shows a pending Start, locked, with a progress line the player can read.
        const auto pending = host->lobby_state();
        expect(start_returned < slow_load / 2, "#6045 the host's Start returns at once: the derivation is not on the calling thread");
        expect(pending && pending->start_preparing && !pending->start_enabled && !pending->ready_enabled
            && pending->prepare_status.find("Preparing the campaign (") != std::string::npos && !host->galactic_start(),
            "the host shows pending preparation with a progress line before setup is published");
        expect(pending && pending->snapshot.phase == net::LobbyPhase::starting, "the manifest freezes inputs before the host prepares");
        wait([&] { return guest->lobby_state()->snapshot.phase == net::LobbyPhase::starting
            && !guest->lobby_state()->prepare_status.empty(); });
        const auto old_attempt = pending->snapshot.start_attempt;
        // A second press is refused. Cancel invalidates all candidates and a retry requires explicit readiness.
        host->start(none);
        host->cancel_galactic_start();
        expect(!host->lobby_state()->start_preparing, "#6045 Cancel stops waiting");
        wait([&] { return host->lobby_state()->snapshot.phase == net::LobbyPhase::staging
            && guest->lobby_state()->snapshot.phase == net::LobbyPhase::staging; });
        // The earlier faction moves and Ready used the guest's four-request window. This new attempt needs a new
        // explicit Ready; keep pumping until that window expires rather than treating throttled transport as ready.
        milestone = "retry readiness window";
        const auto retry_after = std::chrono::steady_clock::now() + std::chrono::milliseconds(net::LobbyLimits{}.chat_window_ms);
        wait([&] { return std::chrono::steady_clock::now() >= retry_after; });
        expect(guest->lobby_ready(true), "a retry needs the guest's explicit Ready again");
        milestone = "retry Start enabled";
        wait([&] { return host->lobby_state()->start_enabled; });
        host->start(none);
        expect(host->lobby_state()->start_preparing && host->lobby_state()->snapshot.start_attempt != old_attempt,
            "retry waits on a fresh attempt and cannot reuse the abandoned candidate");
    }
    milestone = "Start frozen";
    bool guest_status_seen = false, host_waited_visibly = false;
    wait([&] {
        if (const auto guest_state = guest->lobby_state(); guest_state && guest_state->prepare_status.find("Preparing your copy (") != std::string::npos)
            guest_status_seen = true;
        if (const auto host_state = host->lobby_state(); host_state && host_state->start_preparing) host_waited_visibly = true;
        return host->galactic_start() && guest->galactic_start() && guest->lobby_state()->snapshot.phase == net::LobbyPhase::starting;
    });
    if (slow) {
        expect(host_waited_visibly && guest_status_seen, "#6045 both seats showed their own progress line while their derivation ran");
        expect(slow_builds.load() >= 3 && slow_builds.load() <= 4, "retry derives both peers anew after the abandoned attempt");
    }
    const auto host_start = *host->galactic_start(), guest_start = *guest->galactic_start();
    expect(host_start.options == changed && host_start.options == guest_start.options && host_start.room && guest_start.room,
        "both peers hold the frozen room and the agreed options at the seam");
    expect(host_start.room->snapshot().phase == net::LobbyPhase::starting && guest_start.room->snapshot().frozen_revision != 0
        && guest_start.room->snapshot().frozen_revision == host_start.room->snapshot().frozen_revision,
        "the frozen revision is the same on both peers");
    std::shared_ptr<viewer::GalacticLaunch> host_launch, guest_launch;
    milestone = "committed launch";
    wait([&] {
        if (!host_launch) host_launch = host->take_galactic_launch();
        if (!guest_launch) guest_launch = guest->take_galactic_launch();
        return host_launch && guest_launch;
    });
    expect(!host->take_galactic_launch() && !guest->take_galactic_launch(), "a committed launch is taken exactly once");
    verify_launch({host_launch, guest_launch}, true);
    host_launch.reset(); guest_launch.reset();
    host->cancel(); guest->cancel();
}

// #11179: a joining guest reads its mod content on a worker first, and every room revision that arrives meanwhile waits in the order the host
// sent it. The host seats all the guests and switches the room to a Co-op campaign before any of them is done reading, so each guest
// opens the room with several revisions queued: it must reach the newest one, not end on an older one read last (EAWR-NET-1602).
void co_op_switch_while_guests_check_content(const std::size_t guests) {
    const std::size_t count = guests + 1;
    std::promise<void> release;
    // Also released when a check fails: the content reads run on drain workers that are joined at exit.
    struct Release { std::promise<void>& gate; bool done{}; void now() { if (!std::exchange(done, true)) gate.set_value(); } ~Release() { now(); } } gate{release};
    const auto held = release.get_future().share();
    const eawr::core::PreparedContentIdentity content(sim::identity_domain("co-op switch", "same").digest);
    std::vector<std::shared_ptr<Local>> locals;
    std::vector<std::shared_ptr<viewer::GalacticLobbyBackend>> backends;
    std::vector<std::shared_ptr<viewer::LanMatch>> peers;
    std::vector<gc::PlayerId> owners;
    for (unsigned i = 1; i <= count; ++i) owners.push_back(i);
    for (std::size_t i = 0; i < count; ++i) {
        locals.push_back(std::make_shared<Local>());
        auto solo = locals.back()->data.campaigns.front();
        solo.name = "SoloEmpire"; solo.is_multiplayer = false; solo.starting_active_player = "EMPIRE";
        locals.back()->data.campaigns.push_back(std::move(solo));
        backends.push_back(std::make_shared<viewer::GalacticLobbyBackend>(locals.back()->content));
        auto match = viewer::make_lan_match();
        match->configure_seats(owners); match->configure_staging_capacity(true);
        if (i != 0) match->configure_skirmish_content([content, held] {
            held.wait();
            return eawr::core::Result<eawr::core::PreparedContentIdentity>::success(content);
        });
        match->configure_lobby("Player " + std::to_string(i + 1), 0, {}, [](const auto&) {
            eawr::core::Diagnostic error; error.code = "EAWR-TEST-0002"; error.message = "a campaign room never builds a skirmish setup";
            return eawr::core::Result<eawr::sim::tactical::TacticalSetup>::failure(error);
        });
        match->configure_galactic(backends.back());
        peers.push_back(std::move(match));
    }
    const eawr::skirmish::FixtureOptions none{};
    const auto pump = [&] {
        for (const auto& peer : peers) {
            peer->pump_setup(none);
            if (peer->view().mod_review_pending) peer->accept_mod_review();
        }
        for (std::size_t i = 0; i < peers.size(); ++i) expect(peers[i]->view().phase != viewer::LanPhase::ended,
            "seat " + std::to_string(i) + " of " + std::to_string(count) + " left the room: " + peers[i]->view().diagnostic_code + " " + peers[i]->view().message);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    // Every wait ends on its own event (#6503); the ctest TIMEOUT ends a true hang.
    const auto wait = [&](const auto& predicate) { while (!predicate()) pump(); };
    peers[0]->host(0);
    expect(peers[0]->set_galactic_game(two_side_options(*locals[0])), "the host opens a multiplayer campaign room");
    peers[0]->pump_setup(none);
    for (std::size_t i = 1; i < count; ++i) peers[i]->join("127.0.0.1:" + std::to_string(peers[0]->view().port));
    wait([&] { const auto state = peers[0]->lobby_state(); return state && state->snapshot.seats.size() == count; });
    const auto* solo = cp::find_mp_lobby_campaign(backends[0]->campaigns(), "SoloEmpire");
    expect(solo != nullptr, "the co-op campaign is in the host's list");
    expect(peers[0]->lobby_galactic_game(require(net::default_galactic_lobby_options(*solo, difficulty, match_seed))),
        "the host switches the seated guests to the co-op campaign");
    for (unsigned i = 0; i < 100; ++i) pump(); // the queued revisions reach the guests while they still read
    for (std::size_t i = 1; i < count; ++i) expect(!peers[i]->lobby_state(), "a guest still reading its content has not opened the room");
    gate.now();
    wait([&] {
        const auto room = peers[0]->lobby_state();
        return room && std::all_of(peers.begin() + 1, peers.end(), [&](const auto& peer) {
            const auto state = peer->lobby_state();
            return state && !state->identity_pending && state->snapshot == room->snapshot;
        });
    });
    const auto room = peers[0]->lobby_state()->snapshot;
    expect(room.phase == net::LobbyPhase::staging && room.game.map == "SoloEmpire" && room.seats.size() == count
        && std::all_of(room.seats.begin(), room.seats.end(), [](const auto& seat) { return seat.player == 2; }),
        "every guest stays seated and shares the co-op faction");
    for (const auto& peer : peers) peer->cancel();
}

// `claims` is the room the lobby screen opens for a campaign (D8, #8071) through the same seat path: the host's "Human players"
// count is the seats it configures (configure_seats, the room's capacity and the mesh), and the room opens with the default options,
// the host's row only. `count` peers then join a stock-shaped campaign (three playable factions, one AI faction, a neutral one) and
// each claims the next row, so the room starts with `count` human sides and the rest of the factions AI.
// `modded` is a campaign room whose host mounts a mod list (#8195): every guest holds its mod review for two seconds after all of
// them are waiting (a player reading the "Mods differ" box, a harness with nobody to answer it), the host must keep every pending
// guest in the room and show each as still checking, and once all have answered the room reaches staging and a GC start.
// `room_seats` > `count` is a room opened for more players than joined (#8130 T2): the transport holds capacity for `room_seats`
// (staged capacity, as the lobby screen opens it once the capacity dropdown is gone), only `count` humans join, the rest of the rows
// stay AI, and Start must reach the game with the humans present; the roster and the seat ids are the same on every peer.
void viewer_many_seat_launch(std::size_t count, bool lose_during_load = false, bool claims = false, bool modded = false,
    std::size_t room_seats = 0) {
    std::vector<std::shared_ptr<Local>> locals;
    std::vector<std::shared_ptr<viewer::LanMatch>> peers;
    std::vector<gc::PlayerId> owners;
    const bool sparse_room = room_seats > count;
    for (unsigned i = 1; i <= (sparse_room ? room_seats : count); ++i) owners.push_back(i);
    for (std::size_t i = 0; i < count; ++i) {
        locals.push_back(claims ? std::make_shared<Local>(make_wide_data(sparse_room ? room_seats : 3, 1)) : std::make_shared<Local>());
        auto match = viewer::make_lan_match();
        match->configure_seats(owners);
        if (sparse_room) match->configure_staging_capacity(true);
        match->configure_lobby("Player " + std::to_string(i + 1), 0, {}, [](const auto&) {
            eawr::core::Diagnostic error; error.code = "EAWR-TEST-0002"; error.message = "GC never builds tactical setup";
            return eawr::core::Result<eawr::sim::tactical::TacticalSetup>::failure(error);
        });
        auto backend = std::make_shared<viewer::GalacticLobbyBackend>(locals.back()->content);
        if (modded && i == 0) backend->set_mounted_mods({3, 1, 0, 0, 0, 0});
        match->configure_galactic(std::move(backend));
        peers.push_back(std::move(match));
    }
    peers[0]->host(0);
    expect(peers[0]->set_galactic_game(claims ? require(net::default_galactic_lobby_options(locals[0]->catalog().front(), difficulty, match_seed))
                                               : two_side_options(*locals[0])), "open nine-seat campaign room");
    const eawr::skirmish::FixtureOptions none{};
    peers[0]->pump_setup(none);
    for (std::size_t i = 1; i < count; ++i) peers[i]->join("127.0.0.1:" + std::to_string(peers[0]->view().port));
    // #6503: every wait ends on its own event, never on a wall-clock budget. Eight seats deriving their campaigns on load
    // workers took 40-96 s on a busy host, and a Ready sent from a stale room revision is not retried by anyone. A refused or
    // ended peer still fails at once; a true hang is ended by this test's ctest TIMEOUT, and a phase that has made no progress
    // for two minutes prints the per-seat state once so the log says what it waited on.
    std::optional<std::chrono::steady_clock::time_point> reviews_held_since;
    bool reviews_released = !modded;
    const auto hold_reviews = [&] {
        if (reviews_released) return;
        const bool all_waiting = std::all_of(peers.begin() + 1, peers.end(), [](const auto& peer) { return peer->view().mod_review_pending; });
        if (!all_waiting) return;
        const auto now = std::chrono::steady_clock::now();
        if (!reviews_held_since) {
            reviews_held_since = now;
            for (std::size_t i = 1; i < peers.size(); ++i)
                expect(!peers[i]->lobby_state(), "a guest in its mod review has no lobby view yet");
        }
        if (now - *reviews_held_since < std::chrono::seconds(2)) return;
        const auto host_state = peers[0]->lobby_state();
        expect(host_state && host_state->mod_checks_known && host_state->mod_checks.size() == count,
            "the host lists every seat while the guests are reviewing mods");
        std::size_t checking = 0;
        for (const auto& row : host_state->mod_checks) checking += row.done ? 0U : 1U;
        expect(checking == count - 1, "the host shows every reviewing guest as still checking mods");
        reviews_released = true;
    };
    const auto wait = [&](const char* phase, const auto& predicate) {
        const auto entered = std::chrono::steady_clock::now();
        bool described = false;
        while (true) {
            for (const auto& peer : peers) peer->pump_setup(none);
            hold_reviews();
            if (reviews_released)
                for (const auto& peer : peers) if (peer->view().mod_review_pending) peer->accept_mod_review();
            if (predicate()) return;
            for (const auto& peer : peers) expect(peer->view().phase != viewer::LanPhase::ended,
                "nine-seat campaign connection refused: " + peer->view().message);
            if (!described && std::chrono::steady_clock::now() - entered > std::chrono::minutes(2)) {
                described = true;
                std::cerr << "nine-seat GC launch still waiting in '" << phase << "' after two minutes\n";
                for (std::size_t i = 0; i < peers.size(); ++i) {
                    const auto state = peers[i]->lobby_state();
                    std::cerr << "  seat " << i << " phase=" << static_cast<int>(peers[i]->view().phase);
                    if (state) {
                        std::cerr << " revision=" << state->snapshot.revision << " seats=" << state->snapshot.seats.size()
                                  << " local_ready=" << state->local_ready << " identity_pending=" << state->identity_pending
                                  << " start_enabled=" << state->start_enabled << " preparing=" << state->start_preparing
                                  << " status='" << state->prepare_status << "' start_reason='" << state->start_reason << "'";
                    }
                    std::cerr << "\n";
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    wait("roster", [&] {
        for (const auto& peer : peers) {
            const auto state = peer->lobby_state();
            if (!state || state->snapshot.seats.size() != count || state->identity_pending) return false;
        }
        return true;
    });
    if (claims) {
        // Every joiner took a seat and claimed the next playable faction: one human side per peer.
        const auto room = peers[0]->lobby_state()->snapshot;
        const auto rows = require(net::decode_galactic_lobby_game(room.game));
        std::size_t humans{};
        for (const auto& row : rows.rows) humans += row.human ? 1U : 0U;
        expect(humans == count, "every peer of the room holds a faction row of its own");
        std::set<gc::PlayerId> held;
        for (const auto& seat : room.seats) held.insert(seat.selection.slot);
        expect(held.size() == count && *held.begin() == 1U && *held.rbegin() == count, "the peers claimed the first rows in turn, one each");
    }
    if (modded) {
        // Both sides of the review agree: the host from the guests' acknowledgements, every guest from the host's report.
        wait("mod checks", [&] {
            for (const auto& peer : peers) {
                const auto state = peer->lobby_state();
                if (!state || !state->mod_checks_known || state->mod_checks.size() != count) return false;
                for (const auto& row : state->mod_checks) if (!row.done) return false;
            }
            return true;
        });
    }
    if (count == 9) {
        // The room can stage nine peers, but the agreed GC roster permits at most eight humans.
        for (const auto& peer : peers) {
            expect(!peer->lobby_ready(true), "a ninth human is refused before Start");
            expect(peer->lobby_state()->ready_reason.find("at most 8 human seats") != std::string::npos,
                "the nine-human refusal names the existing roster limit");
            expect(!peer->take_galactic_launch(), "a refused nine-human room cannot launch a solo or mismatched campaign");
        }
        // Display identities have no authority to bypass that roster rule; qualify the nine-row projection independently.
        eawr::testing::FakeNetwork network(static_cast<std::uint32_t>(count));
        const auto snapshot = peers[0]->lobby_state()->snapshot;
        for (std::size_t i = 0; i < count; ++i) {
            eawr::testing::FakeTransport transport(network, static_cast<net::PeerIndex>(i));
            viewer::GalacticLanOptions roster;
            for (const auto& seat : snapshot.seats) roster.seats.push_back({seat.seat, true});
            auto launch = std::make_shared<viewer::GalacticLaunch>();
            launch->options = two_side_options(*locals[0]); launch->roster = snapshot;
            launch->seat = snapshot.seats[i].seat.value;
            launch->match = std::make_shared<viewer::GalacticLanMatch>(transport, std::move(roster));
            LaunchOptions projected;
            eawr::viewer::galactic::apply_lobby_launch(projected, launch);
            expect(projected.lan_match && projected.lan_match->local_seat().value == projected.seat
                && projected.lan_players.size() == count, "nine-row projection retains the match and local seat");
            for (std::size_t row = 0; row < count; ++row)
                expect(projected.lan_players[row].peer == row && projected.lan_players[row].seat == snapshot.seats[row].seat
                    && projected.lan_players[row].player == snapshot.seats[row].selection.name
                    && projected.lan_players[row].faction == snapshot.seats[row].selection.faction,
                    "nine-row projection follows every agreed display identity");
        }
        for (const auto& peer : peers) peer->cancel();
        return;
    }
    // Ready carries the room revision its seat last saw, and every seat's name edit advances that revision. Send Ready only
    // once each seat holds the host's final roster; otherwise a slow seat's Ready is answered "room revision changed" and the
    // host never reaches Start (#6503). Nothing after this point changes the revision until Start.
    wait("settled roster", [&] {
        std::set<std::string> expected;
        for (std::size_t i = 1; i <= count; ++i) expected.insert("Player " + std::to_string(i));
        const auto host_revision = peers[0]->lobby_state()->snapshot.revision;
        for (const auto& peer : peers) {
            const auto state = peer->lobby_state();
            if (!state || state->snapshot.revision != host_revision) return false;
            std::set<std::string> names;
            for (const auto& seat : state->snapshot.seats) names.insert(seat.selection.name);
            if (names != expected) return false;
        }
        return true;
    });
    for (const auto& peer : peers) expect(peer->lobby_ready(true), "multi-seat ready");
    wait("start enabled", [&] { return peers[0]->lobby_state()->start_enabled; });
    peers[0]->start(none);
    std::vector<std::shared_ptr<viewer::GalacticLaunch>> launches(count);
    wait("launches", [&] {
        bool all = true;
        for (std::size_t i = 0; i < count; ++i) {
            if (!launches[i]) launches[i] = peers[i]->take_galactic_launch();
            all = all && static_cast<bool>(launches[i]);
        }
        return all;
    });
    if (lose_during_load) {
        // Every launch owns its stream on a load worker here. Lose one seat
        // before either survivor starts its live driver, then let the galactic
        // departure protocol decide the roster rather than aborting the load.
        peers.back()->cancel();
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        expect(launches[0]->finish_load_transport && launches[1]->finish_load_transport,
            "surviving launches retain their load handoffs");
        using Live = eawr::platform::LiveGameSession;
        std::vector<std::unique_ptr<Live>> survivors;
        for (std::size_t i = 0; i < 2; ++i) {
            Live::Options live; live.pacing = Live::Pacing::driven; live.workers = 1;
            survivors.push_back(require(launches[i]->start(std::move(live))));
        }
        for (auto& game : survivors) game->advance_to(12);
        for (auto& game : survivors)
            expect(game->wait_for(12, std::chrono::seconds(20)), "galactic survivors advance after a seat is lost during loading");
        for (auto& game : survivors) game->stop();
        expect(survivors[0]->tick_hashes() == survivors[1]->tick_hashes(),
            "galactic survivors agree after the loading departure");
    } else {
        verify_launch(launches);
        if (sparse_room) {
            // T2: the agreed roster is the present humans in seat order on every peer, and a seat keeps its id.
            const auto& first = launches.front()->roster.seats;
            expect(first.size() == count, "the launched roster holds the humans present, not the room's capacity");
            for (std::size_t i = 0; i < count; ++i) {
                const auto& roster = launches[i]->roster.seats;
                expect(roster.size() == first.size(), "every peer launches with the same number of seats");
                // Guests join at once, so a peer's index need not be its seat order: find its seat by id and check the name.
                const auto own = std::find_if(roster.begin(), roster.end(),
                    [&](const auto& entry) { return entry.seat.value == launches[i]->seat; });
                expect(own != roster.end() && own->selection.name == "Player " + std::to_string(i + 1),
                    "every peer launches with its own seat id");
                for (std::size_t row = 0; row < first.size(); ++row)
                    expect(roster[row].seat == first[row].seat && roster[row].player == first[row].player
                        && roster[row].selection.slot == first[row].selection.slot, "the roster rows match on every peer");
            }
        }
    }
    launches.clear();
    for (const auto& peer : peers) peer->cancel();
}

void installed_stock_native_ai_agreement(const cp::MpLocalContent& local,
    const gc::MpLobbyCampaign& campaign, std::uint64_t seed) {
    // The real AI perception setup must accept every seed the lobby can hand out. The default rows are the owner's
    // layout: two human sides (Rebel host, Empire guest) and the remaining stock faction (Underworld) as AI.
    auto options = require(net::default_galactic_lobby_options(campaign, difficulty, seed, 3, 2));
    expect(options.seed == seed, "the lobby options carry the host's seed");
    options.custom = true; options.credits = 10000; options.allow_heroes = false;
    options.starting_tech = 2; options.maximum_tech = 5;
    std::vector<gc::PlayerId> humans;
    for (const auto& row : options.rows) if (row.human) humans.push_back(row.player);
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, humans.at(0), "host"),
        seat_of(1, 2, options, humans.at(1), "guest")});
    for (auto& seat : snapshot.seats) seat.ready = true;
    viewer::GalacticLobbyBackend backend(local);
    const auto offered = backend.offer(snapshot, {{0, {1}, humans.at(0)}, {1, {2}, humans.at(1)}});
    if (!offered) throw std::runtime_error(campaign.name + ": " + eawr::core::format_diagnostic(offered.error()));
    const auto& offer = offered.value();
    const auto identity = require(backend.identify(offer));
    const auto first = backend.agreement();
    expect(first && first->session && first->session->native_ai_installed(),
        "stock MP campaign prepares native AI through the real lobby loader: " + campaign.name);
    const auto prepared_domains = require(cp::prepared_mp_domains(*first));
    std::vector<std::string> baseline;
    std::vector<std::shared_ptr<const gc::GalacticSnapshot>> baseline_views;
    // Two independent peers per stock map, reusing the host's actual preparation.
    // The authored observer case below retains the full 1/2/4/8-by-view matrix.
    for (const auto workers : {1U, 8U}) {
        const std::size_t peer_index = workers == 1 ? 0 : 1;
        viewer::GalacticLobbyBackend peer(local);
        auto agreement = first;
        if (workers != 1) {
            expect(require(peer.identify(offer)).content == identity.content, "stock peers independently agree all content domains");
            agreement = peer.agreement();
        }
        expect(agreement && agreement->tick_zero == first->tick_zero, "stock peers agree tick-zero digest");
        expect(require(cp::prepared_mp_domains(*agreement)) == prepared_domains,
            "stock peers agree complete owner/provider preparation before 1/8-worker continuation");
        auto& session = *agreement->session;
        expect(session.native_ai_installed(), "each stock peer installs native AI before tick zero");
        const auto native = require(session.save_galactic_ai());
        expect(native.state && native.state->components.contains("galactic-ai-lifecycle"),
            "stock preparation includes the selected native AI lifecycle in canonical state");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes{session.state_sha256()};
        const auto check_view = [&](std::size_t tick) {
            const auto player = humans.at(peer_index);
            const auto view = session.galaxy().view_snapshot({player});
            expect(view && view->view_player() == player, "stock peer publishes its own human view");
            expect(!view->observations().empty(), "stock human view contains observer rows");
            for (const auto& row : view->observations())
                expect(row.player == player, "stock view filters foreign private observer rows");
            for (const auto& row : view->production_offers())
                expect(row.player == player, "stock view filters foreign private production offers");
            if (const auto* forecast = view->economy_forecast())
                expect(forecast->player == player, "stock view filters foreign economy forecast");
            if (peer_index == 0) baseline_views.push_back(view);
            else {
                const auto& other = *baseline_views.at(tick);
                const auto same_rows = [](const auto a, const auto b) {
                    return std::equal(a.begin(), a.end(), b.begin(), b.end());
                };
                expect(view->completed_tick() == other.completed_tick() && view->clock() == other.clock()
                    && same_rows(view->players(), other.players()) && same_rows(view->planets(), other.planets())
                    && same_rows(view->routes(), other.routes()) && same_rows(view->fleets(), other.fleets()),
                    "stock peer views agree shared state at every tick while private rows remain observer-local");
            }
        };
        check_view(0);
        for (unsigned tick = 0; tick < 12; ++tick) {
            hashes.push_back(require(session.step(executor)).state_hash.get());
            check_view(tick + 1);
        }
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "stock campaign agrees every tick across both peers at 1 and 8 workers");
        std::cout << "stock native AI agreement campaign=" << campaign.name << " workers=" << workers
            << " peer=" << peer_index << " ticks=12 tick_zero=" << hashes.front() << " digest=" << hashes.back() << '\n';
    }
}

// WGS-P10 in a stock campaign, through the real lobby backend: two humans share one faction, the native AI plays the others, the game
// is saved, and new players join the loaded save on factions the AI played: one faction at a time, then two at once, which makes three human
// sides. Every seat of the room must open its campaign view.
void installed_stock_loaded_join() {
    constexpr std::uint64_t saved_at = 60, tail = 60;
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: stock multiplayer installed data not requested\n"; return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(require(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto catalog = require(eawr::data::load_catalog(*files, eawr::data::Profile::foc));
    auto loaded = require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    const auto campaigns = cp::list_mp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
    const auto* entry = cp::find_mp_lobby_campaign(campaigns, "Multiplayer_Sandbox_Equal_Footing");
    if (!entry) throw std::runtime_error("the stock multiplayer campaign is missing");
    auto options = require(net::default_galactic_lobby_options(*entry, difficulty, match_seed, 3, 1));
    options.custom = true; options.credits = 10000; options.allow_heroes = false; options.starting_tech = 2; options.maximum_tech = 5;
    const auto host_row = std::find_if(options.rows.begin(), options.rows.end(), [](const auto& row) { return row.human; });
    const auto shared = host_row->player;
    const auto run = [](cp::GameSession& game, const std::uint64_t until, const sim::PartitionExecutor& executor) {
        while (game.completed_tick() < until) require(game.step(executor));
    };
    const auto save = [&](const cp::MpAgreement& agreement, const sim::PartitionExecutor& executor) {
        auto& session = *agreement.session;
        net::GalacticSessionAdapter network(session, executor);
        require(session.retain_network_resume_state(network.checkpoint_network_state()));
        auto file = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(session,
            eawr::checkpoint::game_identities(session.galaxy().setup())))));
        eawr::platform::LiveSaveCampaign description;
        description.campaign = entry->name; description.difficulty = options.difficulty; description.multiplayer = true;
        description.faction = host_row->faction; description.seat = 1;
        description.custom = cp::CampaignCustomOptions{options.credits, options.starting_tech, options.maximum_tech, options.allow_heroes};
        for (const auto& player : agreement.plan->player_bindings()) description.player_names.emplace_back(player.player.player_id, player.display_name);
        file.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
        return std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(file)));
    };
    // The lobby's way into a saved game: the seats of `bindings` that name a saved seat are kept, one without a seat joins.
    const auto resume = [&](viewer::GalacticLobbyBackend& backend, const std::shared_ptr<const Bytes>& bytes, const std::vector<net::SetupSeat>& bindings) {
        const auto candidate = require(backend.inspect_checkpoint(*bytes));
        auto roster = candidate.original_roster; roster.seats = candidate.saved.seats;
        std::set<sim::SeatId> assigned; std::set<gc::PlayerId> joined;
        for (const auto& row : bindings) if (row.seat.value) assigned.insert(row.seat); else joined.insert(row.player);
        const auto room = eawr::viewer::checkpoint_room_options(options, roster, eawr::viewer::checkpoint_humans(roster), candidate.seed, assigned, joined);
        std::vector<net::LobbySeat> seats;
        for (std::uint32_t peer = 0; peer < bindings.size(); ++peer)
            seats.push_back(seat_of(peer, peer + 1, room, bindings[peer].player, "player" + std::to_string(peer)));
        return require(backend.prepare_checkpoint(snapshot_of(room, seats), candidate.original_roster, bindings, bytes, 1));
    };
    const eawr::platform::ThreadWorkerAdapter wide(8), narrow(1);
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, shared, "host"), seat_of(1, 2, options, shared, "guest")});
    for (auto& seat : snapshot.seats) seat.ready = true;
    viewer::GalacticLobbyBackend source(loaded.local);
    require(source.identify(require(source.offer(snapshot, {{0, {1}, shared}, {1, {2}, shared}}))));
    const auto first = source.agreement();
    expect(first && first->session, "the lobby prepares the campaign");
    run(*first->session, saved_at, wide);
    const auto bytes = save(*first, wide);

    // Each AI faction joined alone (the second human side), then two of them at once (the second and the third side, DEV-54).
    std::vector<std::vector<gc::PlayerId>> groups; std::vector<gc::PlayerId> played_by_ai;
    for (const auto& faction : entry->factions)
        if (faction.playable && !faction.neutral && faction.player != shared) { groups.push_back({faction.player}); played_by_ai.push_back(faction.player); }
    expect(played_by_ai.size() >= 2, "the campaign has two AI factions, so a third human side can join");
    if (played_by_ai.size() >= 2) groups.push_back({played_by_ai[0], played_by_ai[1]});
    for (const auto& group : groups) {
        std::vector<net::SetupSeat> bindings{{0, {1}, shared}, {1, {2}, shared}};
        for (const auto taken : group) bindings.push_back({static_cast<net::PeerIndex>(bindings.size()), {}, taken});
        viewer::GalacticLobbyBackend host(loaded.local), guest(loaded.local);
        const auto host_game = resume(host, bytes, bindings), guest_game = resume(guest, bytes, bindings);
        auto& game = *host_game.agreement->session;
        auto& other = *guest_game.agreement->session;
        // The faction's AI rests while a human plays it: it orders nothing, and it does not fail (a failed AI never plays again).
        std::size_t ai_failures{};
        const auto play = [&](const std::uint64_t until) {
            while (game.completed_tick() < until) {
                const auto tick = require(game.step(wide));
                ai_failures += static_cast<std::size_t>(std::count_if(tick.diagnostics.begin(), tick.diagnostics.end(),
                    [](const auto& row) { return row.code == "EAWR-GCAI-PROVIDER-0001"; }));
            }
            run(other, until, narrow);
        };
        const auto orders = [&] {
            std::set<sim::EntityId> ids;
            for (const auto& planet : game.galaxy().snapshot()->production()->planets) for (const auto& queue : planet.queues)
                for (const auto& row : queue) if (std::find(group.begin(), group.end(), row.builder) != group.end()) ids.insert(row.build_id);
            return ids;
        };
        const auto orders_of = [&](const gc::PlayerId player) {
            std::set<sim::EntityId> ids;
            for (const auto& planet : game.galaxy().snapshot()->production()->planets) for (const auto& queue : planet.queues)
                for (const auto& row : queue) if (row.builder == player) ids.insert(row.build_id);
            return ids;
        };
        const auto new_orders = [&](const std::set<sim::EntityId>& before) {
            const auto now = orders();
            return std::count_if(now.begin(), now.end(), [&](const auto id) { return !before.contains(id); });
        };
        const auto under_way = orders();
        play(saved_at + tail);
        expect(game.state_sha256() == other.state_sha256(), "the peers hash the same on 8 workers and on 1");
        expect(ai_failures == 0 && new_orders(under_way) == 0, "the AI of a taken faction orders nothing and does not fail");
        std::set<decltype(gc::Seat::human_side_id)> sides; std::size_t humans{};
        for (const auto& seat : game.galaxy().seats()) if (seat.kind == sim::SeatKind::human && seat.active) { ++humans; sides.insert(seat.human_side_id); }
        std::cout << "stock loaded join: " << humans << " players on " << sides.size() << " human sides\n";
        expect(humans == bindings.size() && sides.size() == group.size() + 1, "every joined faction is a human side of its own");
        for (const auto taken : group) {
            const auto view = game.galaxy().view_snapshot({taken});
            expect(view != nullptr, "the joiner has a campaign view");
            if (!view) continue;
            std::size_t owned{}, seen{};
            for (const auto& row : view->observations())
                for (const auto& planet : view->planets()) if (planet.id == row.planet && planet.owner == taken) { ++owned; seen += row.discovered ? 1 : 0; }
            std::cout << "stock loaded join: player " << taken << " sees " << seen << " of its " << owned << " planets\n";
            expect(owned > 0 && seen == owned, "the joiner sees every planet of the faction");
            // The faction began under the AI, which has no unit cap (0 of 0) and may not buy the way a human does.
            const auto& accounts = view->production()->players;
            const auto account = std::find_if(accounts.begin(), accounts.end(), [&](const auto& row) { return row.player == taken; });
            const auto offers = view->production_offers();
            const auto allowed = std::count_if(offers.begin(), offers.end(), [&](const auto& row) {
                return row.player == taken && row.admission == gc::ProductionAdmission::allowed; });
            expect(account != accounts.end() && account->human && account->population_capacity.raw() > 0, "the joiner has a human's unit cap");
            std::cout << "stock loaded join: player " << taken << " may buy " << allowed << " offers\n";
            expect(allowed > 0, "the joiner can buy");
        }
        // The joiners leave: the same AI plays each faction again.
        const auto left_behind = orders();
        for (const auto taken : group) {
            const auto seats = game.galaxy().seats();
            const auto joiner = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.kind == sim::SeatKind::human && row.player == taken; });
            expect(joiner != seats.end(), "the joiner has a seat");
            if (joiner == seats.end()) continue;
            const gc::GameCommand leave{{game.completed_tick(), joiner->seat_id, 1}, gc::SeatLeave{}};
            require(game.submit(leave)); require(other.submit(leave));
        }
        play(saved_at + 4 * tail);
        expect(game.state_sha256() == other.state_sha256(), "the peers hash the same after the joiners have left");
        const auto after = game.galaxy().seats();
        for (const auto taken : group)
            expect(ai_failures == 0 && std::any_of(after.begin(), after.end(), [&](const auto& row) {
                return row.kind == sim::SeatKind::ai && row.player == taken && row.active; }), "the AI plays the faction again and does not fail");
        std::cout << "stock loaded join: the AI has " << new_orders(left_behind) << " new orders after " << group.size() << " joiners left\n";
        // #13153: the player comes back for a moment. What the AI had decided before that is void, although the AI plays the faction again
        // when it falls due. A window reserves the identities of its orders at its cut, so an order from before is one below the counter of
        // the return. Two turns: one between two ticks, one of a few ticks.
        // With two joiners each takes its turn alone: the other faction's AI plays on, so only the orders of the taken faction count.
        for (const auto taken : group) {
            const auto rows = game.galaxy().seats();
            const auto joiner = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.kind == sim::SeatKind::human && row.player == taken; });
            expect(joiner != rows.end(), "the joiner keeps its seat");
            if (joiner == rows.end()) continue;
            const auto seat_id = joiner->seat_id;
            std::uint64_t sequence = 1;
            for (const std::uint64_t stay : {std::uint64_t{0}, std::uint64_t{4}}) {
                const auto before = orders_of(taken);
                const auto send = [&](const gc::CommandPayload& payload) {
                    const gc::GameCommand command{{game.completed_tick(), seat_id, ++sequence}, payload};
                    require(game.submit(command)); require(other.submit(command));
                };
                send(gc::SeatRejoin{});
                const auto decided_before = game.galaxy().next_entity_id();
                if (stay) play(game.completed_tick() + stay);
                send(gc::SeatLeave{});
                std::set<sim::EntityId> old_orders;
                for (const auto until = game.completed_tick() + 90; game.completed_tick() < until;) {
                    play(game.completed_tick() + 1);
                    for (const auto id : orders_of(taken)) if (id < decided_before && !before.contains(id)) old_orders.insert(id);
                }
                expect(old_orders.empty(), "no order from before a player's turn of " + std::to_string(stay) + " ticks comes back after it");
                expect(ai_failures == 0 && game.state_sha256() == other.state_sha256(), "the AI does not fail and the peers hash the same after a short turn");
            }
            // The same with a save while the player is there: the player leaves the loaded game, and nothing from before the return comes back.
            // Each faction is joined alone in a group of its own, so the group of two needs no save.
            if (group.size() != 1) continue;
            const auto before = orders_of(taken);
            const gc::GameCommand back{{game.completed_tick(), seat_id, ++sequence}, gc::SeatRejoin{}};
            require(game.submit(back));
            const auto decided_before = game.galaxy().next_entity_id();
            run(game, game.completed_tick() + 2, wide);
            const auto during = save(*host_game.agreement, wide);
            viewer::GalacticLobbyBackend later(loaded.local);
            const auto later_game = resume(later, during, {{0, {1}, shared}, {1, {2}, shared}, {2, seat_id, taken}});
            auto& again = *later_game.agreement->session;
            require(again.submit({{again.completed_tick(), seat_id, ++sequence}, gc::SeatLeave{}}));
            std::set<sim::EntityId> old_orders;
            for (const auto until = again.completed_tick() + 90; again.completed_tick() < until;) {
                run(again, again.completed_tick() + 1, wide);
                for (const auto& planet : again.galaxy().snapshot()->production()->planets) for (const auto& queue : planet.queues) for (const auto& row : queue)
                    if (row.builder == taken && row.build_id < decided_before && !before.contains(row.build_id)) old_orders.insert(row.build_id);
            }
            expect(old_orders.empty(), "nor does one after a save during the player's turn");
        }
    }
}

// The orders the native galactic AI gave, per player: the entries of the session's native-effect journal that name the player who acts
// (fleet, launch, land, actor landing, invasion, paid production). Every one of them is a decision of the AI scripts.
class NativeOrders {
public:
    // Call after every step, with the tick that step executed.
    void collect(const cp::GameSession& game, const std::uint64_t executed) {
        for (const auto& effect : game.galaxy().native_effects()) {
            if (effect.frontier < executed || !seen_.emplace(effect.frontier, effect.sequence).second) continue;
            if (const auto player = player_of(effect)) ++orders_[player];
        }
        while (!seen_.empty() && seen_.begin()->first < executed) seen_.erase(seen_.begin());
    }
    [[nodiscard]] std::size_t of(const gc::PlayerId player) const { const auto at = orders_.find(player); return at == orders_.end() ? 0 : at->second; }
    [[nodiscard]] std::string text() const {
        std::string out;
        for (const auto& [player, count] : orders_) out += " p" + std::to_string(player) + "=" + std::to_string(count);
        return out.empty() ? " none" : out;
    }
private:
    static gc::PlayerId player_of(const gc::NativeEffect& effect) {
        const auto word = [&](const std::size_t at, const unsigned width) {
            std::uint64_t value{};
            if (effect.payload.size() < at + width) return value;
            for (unsigned i = 0; i < width; ++i) value |= std::uint64_t{effect.payload[at + i]} << (8U * i);
            return value;
        };
        switch (effect.kind) {
        case gc::NativeEffectKind::fleet: case gc::NativeEffectKind::launch: case gc::NativeEffectKind::land: case gc::NativeEffectKind::actor_land:
            return static_cast<gc::PlayerId>(word(0, 4));
        case gc::NativeEffectKind::production: return static_cast<gc::PlayerId>(word(8, 8));
        case gc::NativeEffectKind::invasion: return word(8, 8) == 1 || word(8, 8) == 4 ? static_cast<gc::PlayerId>(word(16, 8)) : gc::PlayerId{};
        default: return {};
        }
    }
    std::set<std::pair<std::uint64_t, std::uint64_t>> seen_;
    std::map<gc::PlayerId, std::size_t> orders_;
};

// WGS-P04, WGS-P10: a human who joins a loaded save on a faction the stock galactic AI played takes it from that AI. Two humans
// share one faction of a stock multiplayer campaign and the native AI plays the others. The game is saved, then restored twice by the
// real lobby backend: once as it was, once with a third player on an AI faction. In the second game that faction's AI must give no order
// from the load on, the other AI factions must go on, and when the human leaves the same AI must play again.
void installed_stock_ai_takeover() {
    constexpr std::uint64_t saved_at = 900, tail = 1800;
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: stock multiplayer AI installed data not requested\n"; return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(require(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto catalog = require(eawr::data::load_catalog(*files, eawr::data::Profile::foc));
    auto loaded = require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    const auto campaigns = cp::list_mp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
    const auto* entry = cp::find_mp_lobby_campaign(campaigns, "Multiplayer_Sandbox_Equal_Footing");
    if (!entry) throw std::runtime_error("the stock multiplayer campaign is missing");
    const eawr::platform::ThreadWorkerAdapter executor(8);
    // Steps the game and lets its players answer a battle prompt with auto-resolve: a prompt no player answers holds the galaxy.
    using Sequences = std::map<sim::SeatId, std::uint64_t>;
    const auto run = [&](cp::GameSession& game, const std::uint64_t until, Sequences& sequence, const std::string& what) {
        NativeOrders orders;
        std::uint64_t held{}; std::set<sim::EntityId> prompts;
        while (game.completed_tick() < until) {
            const auto tick = game.completed_tick();
            if (const auto* conflict = game.pending_conflict()) {
                ++held; prompts.insert(conflict->id);
                const auto view = game.pending_conflict_view();
                if (tick % 15 == 0 && view) for (const auto& seat : std::vector<gc::Seat>(game.galaxy().seats().begin(), game.galaxy().seats().end())) {
                    const bool voted = std::any_of(view->votes.begin(), view->votes.end(), [&](const auto& row) { return row.first == seat.player; });
                    if (!seat.active || seat.kind != sim::SeatKind::human || voted || (seat.player != conflict->invader && seat.player != conflict->defender)) continue;
                    if (game.submit({{tick, seat.seat_id, sequence[seat.seat_id] + 1}, gc::BattleChoice{conflict->id, view->arbitration.forced_tactical}}))
                        ++sequence[seat.seat_id];
                }
            } else if (game.battle()) ++held;
            require(game.step(executor));
            orders.collect(game, tick);
        }
        std::cout << "stock AI takeover: " << what << ", orders to tick " << until << ':' << orders.text() << " (battle prompts " << prompts.size()
            << ", ticks held by a battle " << held << ")\n";
        return orders;
    };
    auto options = require(net::default_galactic_lobby_options(*entry, difficulty, match_seed, 3, 1));
    options.custom = true; options.credits = 10000; options.allow_heroes = false; options.starting_tech = 2; options.maximum_tech = 5;
    const auto host_row = std::find_if(options.rows.begin(), options.rows.end(), [](const auto& row) { return row.human; });
    const auto shared = host_row->player;
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, shared, "host"), seat_of(1, 2, options, shared, "guest")});
    for (auto& seat : snapshot.seats) seat.ready = true;
    viewer::GalacticLobbyBackend source(loaded.local);
    require(source.identify(require(source.offer(snapshot, {{0, {1}, shared}, {1, {2}, shared}}))));
    const auto first = source.agreement();
    expect(first && first->session, "the lobby prepares the campaign"); expect(first->session->native_ai_installed(), "the campaign runs the stock galactic AI");
    Sequences played;
    const auto before = run(*first->session, saved_at, played, "the source game");

    net::GalacticSessionAdapter network(*first->session, executor);
    require(first->session->retain_network_resume_state(network.checkpoint_network_state()));
    auto saved = require(eawr::checkpoint::parse_checkpoint(require(eawr::checkpoint::save_game_checkpoint(*first->session,
        eawr::checkpoint::game_identities(first->session->galaxy().setup())))));
    eawr::platform::LiveSaveCampaign description;
    description.campaign = entry->name; description.difficulty = options.difficulty; description.multiplayer = true;
    description.faction = host_row->faction; description.seat = 1;
    description.custom = cp::CampaignCustomOptions{options.credits, options.starting_tech, options.maximum_tech, options.allow_heroes};
    for (const auto& player : first->plan->player_bindings()) description.player_names.emplace_back(player.player.player_id, player.display_name);
    saved.sections.push_back(eawr::platform::save_detail::encode_campaign(description));
    const auto bytes = std::make_shared<const Bytes>(require(eawr::checkpoint::write_checkpoint(saved)));
    // The playable AI faction that acted most in the source game: the one the human takes.
    gc::PlayerId taken{};
    for (const auto& faction : entry->factions)
        if (faction.playable && !faction.neutral && faction.player != shared && (taken == 0 || before.of(faction.player) > before.of(taken))) taken = faction.player;
    expect(taken != 0, "the campaign has a playable AI faction");
    const auto resume = [&](const bool joiner) {
        auto backend = std::make_unique<viewer::GalacticLobbyBackend>(loaded.local);
        const auto candidate = require(backend->inspect_checkpoint(*bytes));
        auto roster = candidate.original_roster; roster.seats = candidate.saved.seats;
        const auto humans = eawr::viewer::checkpoint_humans(roster);
        std::vector<net::SetupSeat> bindings{{0, {1}, shared}, {1, {2}, shared}};
        const std::set<sim::SeatId> assigned{sim::SeatId{1}, sim::SeatId{2}}; std::set<gc::PlayerId> joined;
        if (joiner) { bindings.push_back({2, {}, taken}); joined.insert(taken); }
        const auto room_options = eawr::viewer::checkpoint_room_options(options, roster, humans, candidate.seed, assigned, joined);
        std::vector<net::LobbySeat> seats;
        for (std::uint32_t peer = 0; peer < bindings.size(); ++peer)
            seats.push_back(seat_of(peer, peer + 1, room_options, bindings[peer].player, "player" + std::to_string(peer)));
        auto prepared = backend->prepare_checkpoint(snapshot_of(room_options, seats), candidate.original_roster, bindings, bytes, 1);
        return std::pair{std::move(backend), std::move(prepared)};
    };
    const auto without = resume(false);
    auto alone = played;
    const auto control = run(*require(without.second).agreement->session, saved_at + tail, alone, "nobody joins");

    const auto with = resume(true);
    auto& game = *require(with.second).agreement->session;
    const auto seats = game.galaxy().seats();
    const auto joiner = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.player == taken && row.kind == sim::SeatKind::human && row.active; });
    if (joiner == seats.end()) throw std::runtime_error("the joiner has no seat");
    const auto joiner_seat = joiner->seat_id;
    auto joined = played;
    const auto human = run(game, saved_at + tail, joined, "a human took player " + std::to_string(taken));
    require(game.submit({{game.completed_tick(), joiner_seat, ++joined[joiner_seat]}, gc::SeatLeave{}}));
    const auto again = run(game, saved_at + 2 * tail, joined, "the human left");

    expect(control.of(taken) > 0, "without a joiner the AI goes on playing the faction (the test measures something)");
    expect(human.of(taken) == 0, "the galactic AI gives no order for a faction a human took over");
    expect(std::any_of(entry->factions.begin(), entry->factions.end(), [&](const auto& faction) {
        return faction.player != taken && faction.player != shared && human.of(faction.player) > 0; }), "the other AI factions go on");
    expect(again.of(taken) > 0, "the same AI plays the faction again when its last human leaves");
}

void installed_observer_agreement(bool stock_only = false) {
    const auto root = eawr::testing::game_root();
    if (!root) {
        std::cout << (stock_only ? "SKIPPED: stock multiplayer AI installed data not requested\n"
                                : "installed observer campaign not requested\n");
        return;
    }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(require(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto catalog = require(eawr::data::load_catalog(*files, eawr::data::Profile::foc));
    auto loaded = require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    // The real viewer loader owns the fiscal planner, stock placement, conflict services and native AI.
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    auto campaigns = cp::list_mp_lobby_campaigns(*loaded.data);
    std::sort(campaigns.begin(), campaigns.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    expect(!campaigns.empty(), "installed data contains a multiplayer campaign");
    if (stock_only) {
        // #7017: a solo start's staging level maps, for every stock single-player entry, to the stock adjustment of that level
        // (Normal stays the Normal_Default every solo start used before the radios worked).
        const auto solo_entries = cp::list_coop_sp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
        expect(!solo_entries.empty(), "installed data contains single-player campaign entries");
        for (const auto& solo : solo_entries)
            for (const auto& [level, stock] : {std::pair<const char*, const char*>{"easy", "Easy_Default"},
                     {"normal", "Normal_Default"}, {"hard", "Hard_Default"}})
                expect(cp::solo_difficulty_entry(*loaded.data, solo.name, level, loaded.local.ai_levels) == stock,
                    "stock solo entry " + solo.name + " runs the " + level + " level on " + stock);
        const std::array stock_names{
            "Multiplayer_Sandbox_Clusters", "Multiplayer_Sandbox_Equal_Footing", "Multiplayer_Sandbox_Gateways",
            "Multiplayer_Sandbox_Heart_Of_The_Maw", "Multiplayer_Sandbox_Origin", "Multiplayer_Sandbox_Rim_Worlds"};
        expect(campaigns.size() == stock_names.size(), "all six stock MP campaigns exercise native AI agreement");
        for (const auto* name : stock_names) {
            const auto* campaign = cp::find_mp_lobby_campaign(campaigns, name);
            expect(campaign != nullptr, "stock native AI campaign exists: " + std::string(name));
            if (!campaign) continue;
            // The seed a host really draws, and (once) the widest one the lobby accepts.
            const auto drawn = net::draw_galactic_session_seed();
            expect(drawn <= std::numeric_limits<std::uint32_t>::max(), "a drawn host seed fits in 32 bits");
            installed_stock_native_ai_agreement(loaded.local, *campaign, drawn);
            if (name == stock_names.front()) installed_stock_native_ai_agreement(loaded.local, *campaign, std::numeric_limits<std::uint32_t>::max());
        }
        return;
    }

    // Author a three-home campaign using installed identifiers, leaving all production
    // loaders, placement, services, AI and lobby agreement callbacks untouched.
    // Stock MP native AI and inert starting protection have their own batch-only CTest entry.
    const auto* source = loaded.data->campaign("Sandbox_Equal_Footing_Empire");
    if (!source) throw std::runtime_error("installed fixture identifier source missing");
    struct FixtureDirectory {
        std::filesystem::path root;
        ~FixtureDirectory() { eawr::testing::remove_temp_directory(root); }
    } fixture{std::filesystem::temp_directory_path() / ("eawr-observer-campaign-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    std::filesystem::create_directories(fixture.root / "XML");
    const auto xml_name = [](std::string_view name) {
        if (name.empty() || name.find_first_of("<>&\"'") != std::string_view::npos)
            throw std::runtime_error("fixture identifier needs XML escaping");
        return std::string(name);
    };
    std::ostringstream authored;
    authored << "<Campaigns><Campaign Name=\"Observer_Agreement_Test\">"
        "<Is_Listed>Yes</Is_Listed><Is_Multiplayer>Yes</Is_Multiplayer>"
        "<Supports_Custom_Settings>Yes</Supports_Custom_Settings>"
        "<Min_Custom_Tech_Level>1</Min_Custom_Tech_Level><Max_Custom_Tech_Level>5</Max_Custom_Tech_Level>"
        "<Is_Story_Campaign>No</Is_Story_Campaign><Planet_Auto_Reveal>No</Planet_Auto_Reveal>"
        "<Starting_Active_Player>Empire</Starting_Active_Player>";
    std::set<std::string> homes;
    for (const auto* faction : {"Empire", "Rebel", "Underworld"}) {
        const auto force = std::find_if(source->starting_forces.begin(), source->starting_forces.end(), [&](const auto& row) {
            const auto* type = loaded.types->find(row.type);
            return row.faction == faction && type && type->object_class == "SpaceUnit"
                && type->can_hyperspace_without_ability.value_or(true) && !type->named_hero.value_or(false);
        });
        if (force == source->starting_forces.end()) throw std::runtime_error("fixture needs an installed ordinary ship");
        const auto home = std::find_if(source->home_locations.begin(), source->home_locations.end(),
            [&](const auto& row) { return row.faction == faction; });
        const auto planet = home == source->home_locations.end() ? force->location : home->name;
        expect(homes.insert(planet).second, "fixture factions have distinct secret home planets");
        authored << "<Home_Location>" << faction << ',' << xml_name(planet) << "</Home_Location>"
            << "<Starting_Forces>" << faction << ',' << xml_name(planet) << ',' << xml_name(force->type) << "</Starting_Forces>"
            << "<Starting_Credits>" << faction << ",10000</Starting_Credits>"
            << "<Starting_Tech_Level>" << faction << ",2</Starting_Tech_Level>"
            << "<Max_Tech_Level>" << faction << ",5</Max_Tech_Level>";
        // The solo observer reference needs explicit campaign pairs. Derive these
        // from faction data; MP selection itself does not consume those pairs.
        const auto* definition = loaded.data->faction(faction);
        if (!definition || definition->basic_ai.empty()) throw std::runtime_error("fixture needs an authored faction Basic_AI");
        authored << "<AI_Player_Control>" << faction << ',' << xml_name(definition->basic_ai) << "</AI_Player_Control>";
    }
    authored << "<Locations>";
    for (const auto& home : homes) authored << xml_name(home) << ",";
    authored << "</Locations></Campaign></Campaigns>";
    const auto write = [&](const char* name, const std::string& text) {
        std::ofstream output(fixture.root / "XML" / name); output << text;
        if (!output) throw std::runtime_error("cannot write authored observer campaign");
    };
    write("CampaignFiles.xml", "<Campaign_Files><File>Observer_Test_Campaign.xml</File></Campaign_Files>");
    write("Observer_Test_Campaign.xml", authored.str());
    mounts.insert(mounts.begin(), eawr::vfs::MountSpec{"observer-test", fixture.root, "data", {}});
    const auto fixture_files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto fixture_catalog = require(eawr::data::load_catalog(*fixture_files, eawr::data::Profile::foc));
    loaded = require(viewer::load_galactic_lobby_content(*fixture_files, fixture_catalog.catalog, fixture_files));
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    campaigns = cp::list_mp_lobby_campaigns(*loaded.data);
    expect(campaigns.size() == 1 && campaigns.front().name == "Observer_Agreement_Test", "real XML loader selects the authored fixture");
    const auto& selected = campaigns.front();
    auto options = require(net::default_galactic_lobby_options(selected, difficulty, match_seed, 3, 2));
    options.custom = true; options.credits = 10000; options.allow_heroes = false;
    options.starting_tech = 2; options.maximum_tech = 5;
    const auto human = std::find_if(options.rows.begin(), options.rows.end(), [](const auto& row) { return row.human; });
    cp::CampaignSetupOptions solo; solo.forced_seed = match_seed; solo.solo_reference_human = human->player;
    solo.custom = cp::CampaignCustomOptions{options.credits, options.starting_tech, options.maximum_tech, false};
    for (const auto& faction : selected.factions) {
        solo.players.push_back({{faction.player, faction.faction_id, faction.flags}, faction.name, true});
        if (!faction.neutral) solo.seats.push_back({{faction.player}, faction.player,
            faction.player == *solo.solo_reference_human ? gc::SeatKind::human : gc::SeatKind::ai,
            faction.player, true, faction.player == *solo.solo_reference_human ? faction.player : 0});
    }
    std::vector<std::string> type_names;
    for (const auto& type : loaded.types->types) type_names.push_back(type.name);
    std::sort(type_names.begin(), type_names.end());
    for (const auto& name : type_names) solo.types.push_back({solo.types.size() + 1, name});
    const auto solo_prepared = require(eawr::platform::PreparedLiveCampaign::create(fixture_files,
        fixture_catalog.catalog, *loaded.data, *loaded.types, selected.name, std::move(solo), difficulty, true));
    expect(solo_prepared->native_ai_installed(), "same authored campaign prepares the real solo native AI path");
    std::cout << "authored observer campaign=" << options.campaign << " allow_heroes=false solo_prepare=passed\n";
    std::vector<gc::PlayerId> humans;
    for (const auto& row : options.rows) if (row.human) humans.push_back(row.player);
    expect(humans.size() == 2, "installed campaign offers two different human factions");
    auto snapshot = snapshot_of(options, {seat_of(0, 1, options, humans.at(0), "host"),
        seat_of(1, 2, options, humans.at(1), "guest")});
    for (auto& seat : snapshot.seats) seat.ready = true;
    viewer::GalacticLobbyBackend host(loaded.local);
    const auto offer = require(host.offer(snapshot, {{0, {1}, humans.at(0)}, {1, {2}, humans.at(1)}}));
    const auto identity = require(host.identify(offer));
    const auto first = host.agreement();
    expect(first && first->session->native_ai_installed() && first->runtime_services,
        "real prepared lobby path installs native AI before tick zero");
    const auto prepared_domains = require(cp::prepared_mp_domains(*first));
    expect(std::any_of(first->plan->galaxy().seats.begin(), first->plan->galaxy().seats.end(),
        [](const auto& row) { return row.active && row.kind == gc::SeatKind::ai; }),
        "installed observer campaign retains an active AI faction alongside the two humans");
    expect(first->plan->human_observers().size() == 2 && !first->plan->solo_reference_human(),
        "multiplayer plan has canonical human contexts and no solo reference");
    std::vector<std::string> baseline;
    std::vector<std::uint8_t> replay;
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto seat : {1U, 2U}) {
        viewer::GalacticLobbyBackend peer(loaded.local);
        expect(require(peer.identify(offer)).content == identity.content, "prepared peers agree all content domains");
        const auto agreement = peer.agreement();
        expect(agreement->tick_zero == first->tick_zero, "prepared peers agree tick-zero digest");
        expect(require(cp::prepared_mp_domains(*agreement)) == prepared_domains,
            "authored mod overlay agrees complete owner/provider preparation across worker/view continuations");
        auto& session = *agreement->session;
        const auto player = humans.at(seat - 1);
        const auto view = session.galaxy().view_snapshot({player});
        expect(view && view->view_player() == player, "peer resolves its own agreed human context");
        for (const auto& row : view->observations()) expect(row.player == player, "prepared view excludes foreign observer rows");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes{session.state_sha256()};
        for (unsigned tick = 0; tick < 12; ++tick) {
            (void)session.galaxy().view_snapshot({player});
            hashes.push_back(require(session.step(executor)).state_hash.get());
        }
        const auto bytes = require(gc::write_replay(session.record()));
        if (baseline.empty()) { baseline = hashes; replay = bytes; }
        else expect(hashes == baseline && bytes == replay,
            "real prepared lobby campaign agrees each tick and replay on both views and 1/2/4/8 workers");
        std::cout << "prepared observer agreement campaign=" << options.campaign << " workers=" << workers << " seat=" << seat
            << " ticks=12 digest=" << hashes.back() << '\n';
    }
}

// #5572: the room has ONE AI difficulty; every AI seat caption derives from it (never a fixed "Medium").
void ai_seat_caption_follows_room_difficulty() {
    using eawr::net::GalacticAiCaption;
    using eawr::net::galactic_ai_caption;
    expect(galactic_ai_caption("Easy_Default") == GalacticAiCaption::easy, "Easy_Default names the Easy caption");
    expect(galactic_ai_caption("Normal_Default") == GalacticAiCaption::normal, "Normal_Default names the Normal caption");
    expect(galactic_ai_caption("HARD_default") == GalacticAiCaption::hard, "Hard names the Hard caption, any case");
    expect(!galactic_ai_caption("Brutal_Mod") && !galactic_ai_caption(""), "a mod's own difficulty keeps its authored name");
    expect(!galactic_ai_caption("Hardened_Mod") && !galactic_ai_caption("Normal_Brutal") && !galactic_ai_caption("Easyish"),
        "a mod level that merely starts with a stock name keeps its authored name");
    expect(galactic_ai_caption("easy") == GalacticAiCaption::easy && galactic_ai_caption("Medium_Default") == GalacticAiCaption::normal,
        "a bare stock name and Medium_Default are stock levels");
    // The lobby never shows a raw entry name: a name with no stock level shows the level its first word names, else Normal.
    using eawr::net::galactic_ai_display_level;
    expect(galactic_ai_display_level("Medium_Skirmish") == GalacticAiCaption::normal && galactic_ai_display_level("Easy_Skirmish") == GalacticAiCaption::easy
            && galactic_ai_display_level("Hard_Story") == GalacticAiCaption::hard && galactic_ai_display_level("Normal_Minor") == GalacticAiCaption::normal,
        "a mod's own entry shows the level its first word names");
    expect(galactic_ai_display_level("Hardened_Mod") == GalacticAiCaption::normal && galactic_ai_display_level("Brutal") == GalacticAiCaption::normal
            && galactic_ai_display_level("") == GalacticAiCaption::normal && galactic_ai_display_level("Hard_Default") == GalacticAiCaption::hard,
        "a name with no level word shows Normal, and a stock name keeps its level");
    // A text stack that words no AI caption shows the plain level words, never the key.
    using eawr::net::galactic_ai_caption_key;
    using eawr::net::galactic_ai_caption_words;
    expect(galactic_ai_caption_words(galactic_ai_caption_key(GalacticAiCaption::easy)) == "Easy"
            && galactic_ai_caption_words(galactic_ai_caption_key(GalacticAiCaption::normal)) == "Normal"
            && galactic_ai_caption_words(galactic_ai_caption_key(GalacticAiCaption::hard)) == "Hard" && galactic_ai_caption_words("Medium_Skirmish") == "Normal",
        "without text the captions read Easy, Normal and Hard");
    // Roster level: every AI seat of a room built at a difficulty takes that difficulty's caption, none a fixed Medium.
    const Local local;
    for (const auto& level : {std::pair{"Easy_Default", GalacticAiCaption::easy}, std::pair{"Normal_Default", GalacticAiCaption::normal},
             std::pair{"Hard_Default", GalacticAiCaption::hard}}) {
        const auto options = require(eawr::net::default_galactic_lobby_options(local.catalog().front(), level.first, match_seed));
        std::size_t ai_rows{};
        for (const auto& row : options.rows) {
            if (row.human) continue;
            ++ai_rows;
            expect(galactic_ai_caption(options.difficulty) == level.second, "every AI row of the room takes the room difficulty's caption");
        }
        expect(ai_rows > 0, "the room has an AI row to caption");
    }
}

void faction_captions_and_selection() {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-gc-faction-labels-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    std::filesystem::create_directories(root / "base/xml");
    std::filesystem::create_directories(root / "mod/xml");
    std::ofstream(root / "base/xml/factionfiles.xml") << "<Faction_Files><File>factions.xml</File></Faction_Files>";
    std::ofstream(root / "base/xml/factions.xml") << "<Factions><Faction Name=\"REBEL\"><Text_ID>BASE</Text_ID></Faction>"
        "<Faction Name=\"EMPIRE\"><Text_ID>BASE</Text_ID></Faction></Factions>";
    std::ofstream(root / "mod/xml/factions.xml") << "<Factions><Faction Name=\"REBEL\"><Text_ID>MOD_NAME</Text_ID></Faction>"
        "<Faction Name=\"EMPIRE\"><Text_ID>MOD_NAME</Text_ID></Faction></Factions>";
    const std::array mounts{eawr::vfs::MountSpec{"mod", root / "mod", "data", {}},
        eawr::vfs::MountSpec{"base", root / "base", "data", {}}};
    const auto files = require(eawr::vfs::Vfs::mount(mounts));
    const auto catalog = require(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    eawr::data::ui::TextDatabase database;
    database.entries.push_back({eawr::data::ui::text_key_crc("MOD_NAME"), "MOD_NAME", u"Republic"});
    database.crc_order.push_back(0);
    eawr::data::ui::TextLookup text(database);
    const Local local;
    const auto host = require(net::default_galactic_lobby_options(local.catalog().front(), difficulty, match_seed, 3, 2));
    const auto joiner = require(net::decode_galactic_lobby_game(require(net::encode_galactic_lobby_game(host))));
    const auto choices = eawr::viewer::galactic::faction_choices(joiner, catalog.catalog, &text);
    expect(choices.size() == 2 && choices[0].caption == "Republic" && choices[1].caption == "Republic",
        "both lobby rows resolve the synthetic mod chain, even with identical captions");
    const auto without_text = eawr::viewer::galactic::faction_choices(joiner, catalog.catalog, nullptr);
    expect(without_text.size() == choices.size(), "missing text lookup retains every lobby faction choice");
    for (const auto& choice : without_text)
        expect(choice.caption == joiner.rows[choice.row].faction,
            "missing text lookup shows the faction identity rather than its Text_ID key");
    std::vector<eawr::presentation::ui::FactionFacts> facts;
    for (const auto& row : host.rows) {
        eawr::presentation::ui::FactionFacts faction{};
        faction.name = row.faction;
        faction.title = eawr::presentation::ui::faction_display_name(catalog.catalog, &text, row.faction);
        faction.playable = row.human;
        facts.push_back(std::move(faction));
    }
    const eawr::presentation::ui::CampaignSetupModel setup({}, std::move(facts));
    expect(setup.factions().size() == choices.size(), "campaign and lobby offer the same synthetic factions");
    for (const auto& choice : choices) {
        const auto& identity = joiner.rows[choice.row].faction;
        const auto campaign = std::find_if(setup.factions().begin(), setup.factions().end(),
            [&](const auto& faction) { return faction.name == identity; });
        expect(campaign != setup.factions().end() && campaign->title == choice.caption,
            "campaign setup and decoded joiner lobby show the same mod caption for each identity");
    }
    expect(eawr::viewer::galactic::faction_choice_player(joiner, choices[0].row) == host.rows[0].player
        && eawr::viewer::galactic::faction_choice_player(joiner, choices[1].row) == host.rows[1].player,
        "identical captions retain distinct host row identities on the joiner");
    expect(!eawr::viewer::galactic::faction_choice_player(joiner, joiner.rows.size()), "invalid picker row is ignored");
}

// The workshop folder of a mod id on this host (a pool mod host names one item, EAWR_REMAKE_MOD_ROOT; its siblings are the
// other items it holds), or empty.
std::filesystem::path workshop_item(const std::filesystem::path& game, const std::string& id) {
    std::vector<std::filesystem::path> roots;
    if (const auto configured = eawr::testing::environment("EAWR_WORKSHOP_ROOT")) roots.emplace_back(*configured);
    if (const auto mod_root = eawr::testing::environment("EAWR_REMAKE_MOD_ROOT"))
        roots.push_back(std::filesystem::path(*mod_root).parent_path());
    roots.push_back(game.parent_path().parent_path() / "workshop" / "content" / "32470");
    roots.push_back(game.parent_path() / "workshop" / "content" / "32470");
    for (const auto& base : roots) {
        std::error_code unreadable;
        if (std::filesystem::is_directory(base / id, unreadable) && !unreadable) return base / id;
    }
    return {};
}

// The owner's online room (11-17): host and guest hold the entry's two human sides and every other listed faction is an AI
// seat. Through the real lobby loader, offer, agreement and campaign preparation, as a host's Start runs them. The native AI
// is installed exactly when an AI seat's faction acquires a controller (GCMP-AI-01/03): a room whose AI seats are all
// ambient factions without an authored pair starts with none, where it used to refuse with 'selected stock players'.
// A co-op entry seats both players on its one human side.
int mod_versus_start(const std::string& mod_id) {
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: the modded lobby start requires EAWR_EAW_GAME_ROOT\n"; return 77; }
    const auto item = workshop_item(*root, mod_id);
    if (item.empty()) { std::cout << "SKIPPED: workshop mod " << mod_id << " is not installed on this host\n"; return 77; }
    auto layers = eawr::vfs::mod_chain_roots(item);
    layers.emplace_back("expansion", std::filesystem::path(*root) / "corruption" / "Data");
    layers.emplace_back("base", std::filesystem::path(*root) / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : require(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(manifest.mount));
    const auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto catalog = require(eawr::data::load_catalog(*files, eawr::data::Profile::remake));
    auto loaded = require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    auto campaigns = cp::list_mp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
    const auto coop = cp::list_coop_sp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
    if (!coop.empty()) campaigns.push_back(coop.front()); // co-op still starts, with its authored pairs
    expect(!campaigns.empty(), "mod " + mod_id + " lists a lobby campaign");
    std::size_t ambient_only{};
    for (const auto& campaign : campaigns) {
        auto options = require(net::default_galactic_lobby_options(campaign, difficulty, 42, 3, 2));
        std::vector<gc::PlayerId> humans;
        bool controlled_ai = false;
        for (std::size_t index = 0; index < options.rows.size(); ++index) {
            if (options.rows[index].human) humans.push_back(options.rows[index].player);
            else controlled_ai = controlled_ai || campaign.factions.at(index).ai_controller;
        }
        if (humans.empty()) continue;
        const auto guest_row = humans.size() > 1 ? humans[1] : humans[0];
        auto snapshot = snapshot_of(options, {seat_of(0, 1, options, humans[0], "host"), seat_of(1, 2, options, guest_row, "guest")});
        for (auto& seat : snapshot.seats) seat.ready = true;
        viewer::GalacticLobbyBackend backend(loaded.local);
        const auto offered = backend.offer(snapshot, {{0, {1}, humans[0]}, {1, {2}, guest_row}});
        expect(offered.has_value(), "mod " + mod_id + " " + campaign.name + " starts through the lobby"
            + (offered ? std::string{} : ": " + eawr::core::format_diagnostic(offered.error())));
        if (!offered) continue;
        require(backend.identify(offered.value()));
        const auto agreement = backend.agreement();
        expect(agreement && agreement->session, "mod " + mod_id + " " + campaign.name + " prepares a tick-zero session");
        if (!agreement || !agreement->session) continue;
        expect(agreement->session->native_ai_installed() == controlled_ai, "mod " + mod_id + " " + campaign.name
            + (controlled_ai ? " runs the native AI of its controlled AI seats" : " starts its ambient-only AI seats without a native AI"));
        if (!controlled_ai) ++ambient_only;
        std::cout << "mod lobby start mod=" << mod_id << " campaign=" << campaign.name << " co_op=" << campaign.single_player_rules
                  << " native_ai=" << agreement->session->native_ai_installed() << '\n';
    }
    std::cout << "mod lobby starts: " << campaigns.size() << " campaigns, " << ambient_only << " with ambient-only AI seats\n";
    return 0;
}


// #8391 / WST-D1 (owner 2026-12-11: the Revised layer's file switches untagged story events on): two peers of one online
// multiplayer galactic game on a real mod stack, each preparing the host's offer on its own and stepping its own session, with
// the rule off and on. Both peers must see identical story triggers and identical state hashes on every tick; where the stack
// ships an event with the `Multiplayer` flag the guard keeps the original rule, so the rule on runs exactly the events the rule
// off runs; where it ships none, the rule on must not run fewer. A stack with no multiplayer campaign is reported (the Remake
// chain: co-op entries only, on single-player rules). `limit` bounds the ticks stepped per campaign.
int mod_untagged_story_two_peers(const std::string& mod_id, const std::string& limit_text) {
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: the two-peer story check requires EAWR_EAW_GAME_ROOT\n"; return 77; }
    // "remake": the whole Remake chain as the owner plays it (EAWR_REMAKE_MOD_CHAIN, leaf first); any other value is one workshop item.
    std::filesystem::path item;
    if (mod_id == "remake") {
        const auto chain = eawr::testing::remake_mount();
        if (!chain || !chain->chain) { std::cout << "SKIPPED: Remake chain not configured (EAWR_REMAKE_MOD_CHAIN)\n"; return 77; }
        item = chain->mod_root;
    } else {
        item = workshop_item(*root, mod_id);
    }
    if (item.empty()) { std::cout << "SKIPPED: workshop mod " << mod_id << " is not installed on this host\n"; return 77; }
    const unsigned limit = limit_text.empty() ? 3000U : static_cast<unsigned>(std::stoul(limit_text));
    auto layers = eawr::vfs::mod_chain_roots(item);
    layers.emplace_back("expansion", std::filesystem::path(*root) / "corruption" / "Data");
    layers.emplace_back("base", std::filesystem::path(*root) / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : require(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(manifest.mount));
    const auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto catalog = require(eawr::data::load_catalog(*files, eawr::data::Profile::remake));
    auto loaded = require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    const auto campaigns = cp::list_mp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
    if (campaigns.empty()) {
        // A stack whose campaigns all lack Is_Multiplayer (the Remake chain) is offered only as co-op on single-player rules: every
        // story event already fires there (WST-14 applies to multiplayer rules only), so WST-D1 has nothing to change. Reported.
        std::cout << "two-peer story: mod " << mod_id << " lists no multiplayer campaign (" << loaded.data->campaigns.size()
                  << " campaigns, none with Is_Multiplayer); co-op entries run on single-player rules\n";
        return 0;
    }
    struct Run {
        std::size_t untagged_events{}, flagged_events{}, triggers{}, spawn_heroes{}, empire_heroes{};
        unsigned first_hero_tick{};
    };
    std::size_t campaigns_with_heroes = 0, campaigns_with_untagged = 0;
    for (const auto& campaign : campaigns) {
        Run runs[2]; // [0] rule off, [1] rule on
        for (const bool rule_on : {false, true}) {
            auto options = require(net::default_galactic_lobby_options(campaign, difficulty, 42, 3, 2));
            options.untagged_story_events = rule_on;
            std::vector<gc::PlayerId> humans;
            for (const auto& row : options.rows) if (row.human) humans.push_back(row.player);
            if (humans.empty()) continue;
            const auto guest_row = humans.size() > 1 ? humans[1] : humans[0];
            auto snapshot = snapshot_of(options, {seat_of(0, 1, options, humans[0], "host"), seat_of(1, 2, options, guest_row, "guest")});
            for (auto& seat : snapshot.seats) seat.ready = true;
            viewer::GalacticLobbyBackend host_peer(loaded.local), guest_peer(loaded.local);
            const auto offered = host_peer.offer(snapshot, {{0, {1}, humans[0]}, {1, {2}, guest_row}});
            expect(offered.has_value(), "mod " + mod_id + " " + campaign.name + " offers"
                + (offered ? std::string{} : ": " + eawr::core::format_diagnostic(offered.error())));
            if (!offered) continue;
            require(host_peer.identify(offered.value()));
            require(guest_peer.identify(offered.value()));
            const auto host_agreement = host_peer.agreement();
            const auto guest_agreement = guest_peer.agreement();
            expect(host_agreement && guest_agreement && host_agreement->session && guest_agreement->session, "both peers prepare a session");
            if (!host_agreement || !guest_agreement || !host_agreement->session || !guest_agreement->session) continue;
            expect(host_agreement->plan->galaxy().untagged_story_events == rule_on && guest_agreement->plan->galaxy().untagged_story_events == rule_on,
                "both peers set up the host's story-event value");
            expect(host_agreement->tick_zero == guest_agreement->tick_zero, "both peers agree on tick zero");
            auto& mine = runs[rule_on ? 1 : 0];
            if (const auto* engine = host_agreement->session->story_engine()) {
                for (const auto& plot : engine->definitions())
                    for (const auto& event : plot.events) ++(event.multiplayer ? mine.flagged_events : mine.untagged_events);
            }
            gc::PlayerId empire = 0;
            for (const auto& faction : campaign.factions) {
                std::string name = faction.name; for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (name.find("empire") != std::string::npos) { empire = faction.player; break; }
            }
            const eawr::platform::ThreadWorkerAdapter host_workers(1), guest_workers(4);
            bool equal = true;
            for (unsigned tick = 0; tick < limit && equal; ++tick) {
                auto a = require(host_agreement->session->step(host_workers));
                auto b = require(guest_agreement->session->step(guest_workers));
                equal = a.state_hash.get() == b.state_hash.get() && a.story_triggers == b.story_triggers;
                expect(equal, "mod " + mod_id + " " + campaign.name + " rule " + (rule_on ? "on" : "off") + ": the peers agree at tick " + std::to_string(tick + 1));
                for (const auto& trigger : a.story_triggers) {
                    ++mine.triggers;
                    if (trigger.reward_type == "SPAWN_HERO") {
                        ++mine.spawn_heroes;
                        if (empire && static_cast<gc::PlayerId>(trigger.owner) == empire) {
                            ++mine.empire_heroes;
                            if (!mine.first_hero_tick) mine.first_hero_tick = tick + 1;
                        }
                    }
                }
            }
            std::cout << "two-peer story mod=" << mod_id << " campaign=" << campaign.name << " rule=" << (rule_on ? "on" : "off")
                      << " untagged_events=" << mine.untagged_events << " flagged_events=" << mine.flagged_events << " triggers=" << mine.triggers
                      << " spawn_hero=" << mine.spawn_heroes << " empire_spawn_hero=" << mine.empire_heroes << " first_empire_hero_tick=" << mine.first_hero_tick
                      << " equal_hashes=" << equal << '\n';
        }
        // The guard (WST-D1 b): a stack that ships a flagged event keeps the original rule, so the two runs match.
        if (runs[1].flagged_events != 0)
            expect(runs[1].triggers == runs[0].triggers, "a stack with a flagged event keeps the original rule (" + campaign.name + ")");
        else if (runs[1].untagged_events != 0)
            expect(runs[1].triggers >= runs[0].triggers, "the rule on never runs fewer events than off (" + campaign.name + ")");
        if (runs[1].empire_heroes > runs[0].empire_heroes) ++campaigns_with_heroes;
        if (runs[1].triggers > runs[0].triggers) ++campaigns_with_untagged;
    }
    std::cout << "two-peer story: untagged events ran in " << campaigns_with_untagged << " campaigns\n";
    std::cout << "two-peer story: " << campaigns.size() << " campaigns, " << campaigns_with_heroes << " with Empire heroes from untagged events\n";
    return 0;
}

// #9886: the variable that names the saved campaign of one game: EAWR_RESTORE_SAVE_<workshop id>, or EAWR_RESTORE_SAVE_VANILLA for
// mod id "-". One shared name gave a save of one mod to the tests of the others, which refused it (EAWR-NET-1609).
std::string restore_save_variable(const std::string& mod_id) {
    return "EAWR_RESTORE_SAVE_" + (mod_id == "-" ? std::string("VANILLA") : mod_id);
}

// Timing probe (not a contract): restore a real saved campaign the way the host's Apply does and print the wall time per phase.
int restore_timing(const std::string& mod_id, const std::string& peer_counts = {}) {
    using Clock = std::chrono::steady_clock;
    const auto seconds = [](Clock::time_point from) { return std::chrono::duration<double>(Clock::now() - from).count(); };
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: needs EAWR_EAW_GAME_ROOT\n"; return 77; }
    // mod id "-": a vanilla (Forces of Corruption) save, no workshop mod; any failure to restore it is a test failure, not a timing note.
    const bool vanilla = mod_id == "-";
    const auto item = vanilla ? std::filesystem::path{} : workshop_item(*root, mod_id);
    if (!vanilla && item.empty()) { std::cout << "SKIPPED: workshop mod " << mod_id << " is not installed on this host\n"; return 77; }
    std::filesystem::path save;
    const auto save_variable = restore_save_variable(mod_id);
    if (const auto configured = eawr::testing::environment(save_variable.c_str())) save = *configured;
    if (vanilla && save.empty()) {   // the v0.3.9-built vanilla fixture, read only, found by name in the directory the environment names
        if (const auto directory = eawr::testing::environment("EAWR_RESTORE_FIXTURE_DIR")) {
            std::error_code ignored;
            for (std::filesystem::directory_iterator it(*directory, ignored), end; !ignored && it != end; it.increment(ignored)) {
                const auto name = it->path().filename().string();
                if (name.find("v039") != std::string::npos && name.find(".eawrsave") != std::string::npos) save = it->path();
            }
        }
    }
    if (save.empty()) { std::cout << "SKIPPED: no saved campaign (set " << save_variable << " to a file"
        << (vanilla ? ", or EAWR_RESTORE_FIXTURE_DIR to a directory" : "") << ")\n"; return 77; }
    auto started = Clock::now();
    auto layers = vanilla ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(item);
    layers.emplace_back("expansion", std::filesystem::path(*root) / "corruption" / "Data");
    layers.emplace_back("base", std::filesystem::path(*root) / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : require(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(manifest.mount));
    const auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto catalog = require(eawr::data::load_catalog(*files, vanilla ? eawr::data::Profile::foc : eawr::data::Profile::remake));
    std::cout << "TIMING mount+catalog " << seconds(started) << " s\n";
    started = Clock::now();
    auto loaded = require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    std::cout << "TIMING lobby content " << seconds(started) << " s\n";
    started = Clock::now();
    std::ifstream in(save, std::ios::binary);
    Bytes raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto bytes = std::make_shared<const Bytes>(std::move(raw));
    std::cout << "TIMING read file " << seconds(started) << " s (" << bytes->size() << " bytes)\n";
    viewer::GalacticLobbyBackend backend(loaded.local);
    started = Clock::now();
    auto candidate = require(backend.inspect_checkpoint(*bytes));
    std::cout << "TIMING inspect " << seconds(started) << " s campaign=" << candidate.original_roster.campaign << " tick="
              << candidate.saved.completed_tick << " seats=" << candidate.saved.seats.size() << '\n';
    auto campaigns = cp::list_mp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
    for (auto& coop : cp::list_coop_sp_lobby_campaigns(*loaded.data, loaded.local.ai_levels)) campaigns.push_back(std::move(coop));
    const auto* entry = cp::find_mp_lobby_campaign(campaigns, candidate.original_roster.campaign);
    if (!entry) { std::cout << "FAILED: the campaign is not in the lobby list\n"; return 1; }
    auto options = require(net::default_galactic_lobby_options(*entry, candidate.original_roster.difficulty, candidate.seed));
    const auto& roster = candidate.original_roster;
    options.campaign = roster.campaign; options.seed = candidate.seed; options.custom = roster.custom; options.credits = roster.credits;
    options.starting_tech = roster.starting_tech; options.maximum_tech = roster.maximum_tech; options.allow_heroes = roster.allow_heroes;
    std::vector<sim::galactic::Seat> humans;
    for (const auto& seat : candidate.saved.seats) if (seat.kind == sim::SeatKind::human && seat.active) humans.push_back(seat);
    std::cout << "saved humans=" << humans.size() << '\n';
    options.rows.clear();
    for (const auto& player : roster.players) {
        net::GalacticLobbyRow row{}; row.player = player.player; row.faction_id = player.faction_id; row.flags = player.flags;
        row.faction = player.faction; row.dropout = player.dropout;
        row.human = std::any_of(humans.begin(), humans.end(), [&](const auto& seat) { return seat.player == player.player; });
        options.rows.push_back(std::move(row));
    }
    std::vector<net::LobbySeat> seats;
    std::vector<net::SetupSeat> bindings;
    for (std::uint32_t peer = 0; peer < humans.size(); ++peer) {
        seats.push_back(seat_of(peer, peer + 1, options, humans[peer].player, peer == 0 ? "host" : "guest" + std::to_string(peer)));
        bindings.push_back({peer, humans[peer].seat_id, humans[peer].player});
    }
    auto snapshot = snapshot_of(options, seats);
    // #8912: the host's restore, phase by phase (the same gc_load spans the viewer prints), twice: the second run shows what is warm.
    for (unsigned round = 1; round <= 3; ++round) {
        started = Clock::now();
        eawr::core::gc_load::trace.begin("restore_probe_host", true);
        // Run 3 is the simultaneous route: the early offer (plan only) is made first and the finished restore must reproduce it.
        std::size_t early_offers = 0;
        auto prepared = round < 3 ? backend.prepare_checkpoint(snapshot, candidate.original_roster, bindings, bytes, round)
            : backend.prepare_checkpoint(snapshot, candidate.original_roster, bindings, bytes, round, nullptr,
                [&](viewer::GalacticLobbyBackend::EarlyOffer) { ++early_offers; });
        if (round == 3) std::cout << "early offers made: " << early_offers << '\n';
        if (vanilla && (!prepared || (round == 3 && early_offers != 1))) {
            std::cout << "FAILED: the vanilla fixture did not restore (run " << round << ")\n";
            return 1;
        }
        std::cout << "TIMING prepare_checkpoint run " << round << ": " << seconds(started) << " s "
                  << (prepared ? std::string("OK") : "REFUSED " + eawr::core::format_diagnostic(prepared.error())) << '\n';
        if (const auto phases = eawr::core::gc_load::trace.finish("probe")) std::cout << "PHASES " << *phases << '\n';
    }
    // The guests: every one of N-1 guests repeats the same restore from the received bytes. On N PCs that is N-1 restores at the
    // same time; here they share one process (CPU and memory), so a peer count is a worst case for one machine.
    std::vector<unsigned> counts{1, 2, 4};
    const auto configured = peer_counts.empty() ? eawr::testing::environment("EAWR_RESTORE_TIMING_PEERS") : std::optional<std::string>(peer_counts);
    if (configured) {
        counts.clear();
        std::stringstream list(*configured);
        for (std::string item; std::getline(list, item, ',');) counts.push_back(static_cast<unsigned>(std::stoul(item)));
    }
    for (const unsigned peers : counts) {
        if (peers < 2) continue;   // one peer has no guest; the host's runs above are its whole cost
        const auto guests = peers - 1;
        std::vector<std::unique_ptr<viewer::GalacticLobbyBackend>> backends;
        for (unsigned i = 0; i < guests; ++i) backends.push_back(std::make_unique<viewer::GalacticLobbyBackend>(loaded.local));
        std::vector<double> wall(guests, 0.0);
        std::vector<std::string> outcome(guests);
        started = Clock::now();
        std::vector<std::thread> threads;
        for (unsigned i = 0; i < guests; ++i) threads.emplace_back([&, i] {
            const auto own = Clock::now();
            auto result = backends[i]->prepare_checkpoint(snapshot, candidate.original_roster, bindings, bytes, 10 + i);
            wall[i] = seconds(own);
            outcome[i] = result ? "OK" : "REFUSED " + eawr::core::format_diagnostic(result.error());
        });
        for (auto& thread : threads) thread.join();
        std::cout << "TIMING peers=" << peers << ": " << guests << " concurrent guest restores took " << seconds(started) << " s in all;";
        for (unsigned i = 0; i < guests; ++i) std::cout << " guest" << (i + 1) << "=" << wall[i] << " s " << outcome[i];
        std::cout << '\n';
    }
    return 0;
}
// #9637: a saved online campaign in which a player left during play (their saved seat is inactive in the live seat table), resumed by
// the players who are present now: the left player takes the seat back, the others keep theirs, and every saved human nobody holds
// is played by the AI. The room is built exactly as the lobby screen builds it (live seat table for the humans, the departed and the
// room rows, the original roster for the restore). Every peer restores from the same file, the lobby refuses what the scene would
// refuse, and the peers agree on the state hash over a few ticks at mixed worker counts. Needs a saved game (restore_save_variable),
// the seats present now (EAWR_RESUME_PRESENT, comma separated saved seat ids, in room order) and the workshop mod it was played with.
int resume_left_player_with(const std::string& mod_id, const std::string& worker_list, const eawr::data::Profile profile) {
    std::cout << std::unitbuf; // a long run shows its progress; a timeout keeps what was printed
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: needs EAWR_EAW_GAME_ROOT\n"; return 77; }
    const bool vanilla = mod_id == "-";
    const auto item = vanilla ? std::filesystem::path{} : workshop_item(*root, mod_id);
    if (!vanilla && item.empty()) { std::cout << "SKIPPED: workshop mod " << mod_id << " is not installed on this host\n"; return 77; }
    const auto save_variable = restore_save_variable(mod_id);
    const auto configured_save = eawr::testing::environment(save_variable.c_str());
    if (!configured_save || configured_save->empty()) { std::cout << "SKIPPED: set " << save_variable << " to the saved campaign\n"; return 77; }
    // Variants of who is present, separated by ';': "1,2,3,6" holds saved seat ids (a number), "j2" a player joining faction 2, and
    // "auto5" five players seated by the lobby's own rule (the save's names are not known to the probe, so by order, fitted again).
    std::vector<std::string> variants;
    {
        // The default variants: the owner event seating (seats 1,2,3 and the departed 6), one player alone (fewer than the saved
        // humans), one saved seat plus a player joining faction 2 (a seat the save did not give them) and all four saved seats
        // present in the reverse of the saved order (#9794). A restore of this save takes
        // minutes per player, so the list stays short; set EAWR_RESUME_PRESENT for more.
        std::stringstream list(eawr::testing::environment("EAWR_RESUME_PRESENT").value_or("1,2,3,6;auto1;3,j2;6,3,2,1"));
        for (std::string part; std::getline(list, part, ';');) variants.push_back(part);
    }
    std::vector<unsigned> workers;
    {
        std::stringstream list(worker_list.empty() ? "1,2,4,8" : worker_list);
        for (std::string part; std::getline(list, part, ',');) workers.push_back(static_cast<unsigned>(std::stoul(part)));
    }
    auto layers = vanilla ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(item);
    layers.emplace_back("expansion", std::filesystem::path(*root) / "corruption" / "Data");
    layers.emplace_back("base", std::filesystem::path(*root) / "GameData" / "Data");
    // The saved identity includes the Revised data layer the game was played with: EAWR_REVISED_LAYER names its folder (the one that holds Data).
    // Unset: a "Revised" folder beside the save file.
    std::filesystem::path layer_root = eawr::testing::environment("EAWR_REVISED_LAYER").value_or("");
    if (layer_root.empty()) {
        std::error_code ignored;
        const auto beside = std::filesystem::path(*configured_save).parent_path() / "Revised";
        if (std::filesystem::is_directory(beside / "Data", ignored)) layer_root = beside;
    }
    if (!layer_root.empty()) {
        if (!eawr::vfs::insert_revised_layer(layers, true, {}, layer_root)) { std::cout << "FAILED: the Revised layer has no Data folder\n"; return 1; }
        std::cout << "Revised layer mounted from " << layer_root.string() << '\n';
    } else std::cout << "no Revised layer (EAWR_REVISED_LAYER unset, none beside the save): a save made with it will not match\n";
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : require(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(manifest.mount));
    const auto files = std::make_shared<const eawr::vfs::Vfs>(require(eawr::vfs::Vfs::mount(mounts)));
    const auto catalog = require(eawr::data::load_catalog(*files, vanilla ? eawr::data::Profile::foc : profile));
    auto loaded = require(viewer::load_galactic_lobby_content(*files, catalog.catalog, files));
    loaded.local.data = loaded.data.get(); loaded.local.types = loaded.types.get();
    std::ifstream in(*configured_save, std::ios::binary);
    Bytes raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto bytes = std::make_shared<const Bytes>(std::move(raw));
    viewer::GalacticLobbyBackend backend(loaded.local);
    auto candidate = require(backend.inspect_checkpoint(*bytes));
    auto saved_roster = candidate.original_roster; saved_roster.seats = candidate.saved.seats; // the lobby's display roster: the LIVE seat table
    auto campaigns = cp::list_mp_lobby_campaigns(*loaded.data, loaded.local.ai_levels);
    for (auto& coop : cp::list_coop_sp_lobby_campaigns(*loaded.data, loaded.local.ai_levels)) campaigns.push_back(std::move(coop));
    const auto* entry = cp::find_mp_lobby_campaign(campaigns, candidate.original_roster.campaign);
    if (!entry) { std::cout << "FAILED: the campaign is not in the lobby list\n"; return 1; }
    const auto humans = eawr::viewer::checkpoint_humans(saved_roster);
    const auto departed = eawr::viewer::checkpoint_departed(saved_roster);
    const auto joins = eawr::viewer::checkpoint_join_choices(saved_roster, [&](const sim::galactic::MpRosterPlayer& player) {
        return std::any_of(entry->factions.begin(), entry->factions.end(), [&](const auto& faction) { return faction.player == player.player && faction.playable; });
    });
    std::cout << "saved seats:";
    for (const auto& seat : candidate.saved.seats)
        std::cout << " [seat " << seat.seat_id.value << " player " << seat.player << (seat.kind == sim::SeatKind::human ? " human" : " other") << " active=" << seat.active << "]";
    std::cout << "\nseating record: " << candidate.saved.seat_names.size() << " names\n";
    const auto run_variant = [&](const std::string& variant) -> int {
        std::cout << "== variant " << variant << " at " << std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count() << " s\n";
        std::vector<net::SetupSeat> bindings;
        std::stringstream list(variant);
        std::size_t room_seats = 0; bool automatic = false;
        for (std::string part; std::getline(list, part, ',');) {
            if (part.rfind("auto", 0) == 0) { automatic = true; room_seats = static_cast<std::size_t>(std::stoul(part.substr(4))); break; }
            const auto peer = static_cast<std::uint32_t>(bindings.size());
            if (part.rfind('j', 0) == 0) { bindings.push_back({peer, sim::SeatId{}, static_cast<gc::PlayerId>(std::stoul(part.substr(1)))}); continue; }
            const sim::SeatId id{static_cast<std::uint32_t>(std::stoul(part))};
            const auto active = std::find_if(humans.begin(), humans.end(), [&](const auto& seat) { return seat.seat_id == id; });
            const auto left = std::find_if(departed.begin(), departed.end(), [&](const auto& seat) { return seat.seat_id == id; });
            if (active != humans.end()) bindings.push_back({peer, id, active->player});
            else if (left != departed.end()) bindings.push_back({peer, id, left->player});
            else { std::cout << "FAILED: seat " << id.value << " is not a saved human seat\n"; return 1; }
        }
        if (automatic) {   // the lobby's own first assignment for that many players, then fitted: it must never need a refusal
            std::vector<net::PeerIndex> peers;
            for (std::size_t i = 0; i < room_seats; ++i) peers.push_back(static_cast<net::PeerIndex>(i));
            bindings = eawr::viewer::reconcile_checkpoint_bindings(saved_roster, {}, {}, peers);
        }
        bindings = eawr::viewer::normalize_checkpoint_bindings(saved_roster, bindings, bindings.size(), joins);
        std::set<sim::SeatId> assigned; std::set<gc::PlayerId> joined;
        for (const auto& binding : bindings) {
            if (binding.seat.value == 0) joined.insert(binding.player);
            else if (std::any_of(humans.begin(), humans.end(), [&](const auto& seat) { return seat.seat_id == binding.seat; })) assigned.insert(binding.seat);
            else joined.insert(binding.player);
        }
        std::cout << "present:";
        for (const auto& binding : bindings) std::cout << " [seat " << binding.seat.value << " player " << binding.player << "]";
        std::cout << '\n';
        auto options = require(net::default_galactic_lobby_options(*entry, candidate.original_roster.difficulty, candidate.seed));
        options = eawr::viewer::checkpoint_room_options(std::move(options), saved_roster, humans, candidate.seed, assigned, joined);
        std::vector<net::LobbySeat> seats;
        for (std::uint32_t peer = 0; peer < bindings.size(); ++peer)
            seats.push_back(seat_of(peer, peer + 1, options, bindings[peer].player, peer == 0 ? "host" : "guest" + std::to_string(peer)));
        const auto snapshot = snapshot_of(options, seats);
        std::vector<std::unique_ptr<viewer::GalacticLobbyBackend>> backends;
        for (std::size_t peer = 0; peer < bindings.size(); ++peer) backends.push_back(std::make_unique<viewer::GalacticLobbyBackend>(loaded.local));
        std::vector<std::string> outcome(bindings.size());
        std::vector<std::optional<viewer::GalacticLobbyBackend::PreparedCheckpoint>> prepared(bindings.size());
        for (std::size_t peer = 0; peer < bindings.size(); ++peer) {
            auto result = backends[peer]->prepare_checkpoint(snapshot, candidate.original_roster, bindings, bytes, 1);
            if (result) prepared[peer].emplace(std::move(result).value());
            else outcome[peer] = "REFUSED " + eawr::core::format_diagnostic(result.error());
        }
        bool failed = false;
        for (std::size_t peer = 0; peer < bindings.size(); ++peer) {
            std::cout << "peer " << peer << ": " << (prepared[peer] ? std::string("OK") : outcome[peer]) << '\n';
            failed = failed || !prepared[peer];
        }
        if (failed) {
            const bool identity = std::any_of(outcome.begin(), outcome.end(), [](const auto& text) { return text.find("saved_setup_identity_mismatch") != std::string::npos; });
            std::cout << "FAILED: a present player's restore was refused\n";
            return identity ? 3 : 1;   // 3: the data profile may be the wrong one for this mod; the caller tries the other
        }
        for (std::size_t peer = 1; peer < bindings.size(); ++peer)
            if (prepared[peer]->manifest.offer.setup != prepared[0]->manifest.offer.setup || prepared[peer]->hash != prepared[0]->hash) {
                std::cout << "FAILED: peer " << peer << " differs from the host (setup, state hash)\n"; return 1;
            }
        // The saved humans nobody holds are played by the AI; every seat a present player holds is an active human seat.
        const auto live = prepared[0]->agreement->session->galaxy().seats();
        std::size_t active_humans = 0;
        for (const auto& row : live) if (row.kind == sim::SeatKind::human && row.active) ++active_humans;
        if (active_humans != bindings.size()) {
            std::cout << "FAILED: " << active_humans << " active human seats after the restore for " << bindings.size() << " players\n"; return 1;
        }
        for (const auto& binding : bindings) {
            if (binding.seat.value == 0) continue;
            const auto found = std::find_if(live.begin(), live.end(), [&](const auto& row) { return row.seat_id == binding.seat; });
            if (found == live.end() || !found->active || found->kind != sim::SeatKind::human) {
                std::cout << "FAILED: seat " << binding.seat.value << " is not an active human seat after the restore\n"; return 1;
            }
        }
        // #9794: the galaxy screen opens the seat of every present player on the live seat table, as the lobby checked it.
        {
            viewer::GalacticLaunch launch;
            launch.plan = prepared[0]->agreement->plan; launch.owner = std::make_shared<eawr::platform::PreparedLiveAgreement>();
            launch.owner->session = prepared[0]->agreement->session;
            for (const auto& binding : bindings) {
                if (binding.seat.value == 0) continue;
                eawr::viewer::galactic::GalaxySnapshotStub snapshot;
                const auto observer = eawr::viewer::galactic::lan_campaign_observer(snapshot, launch.seats(), binding.seat.value);
                if (!observer || !launch.view_problem(binding.seat).empty()) {
                    std::cout << "FAILED: the galaxy screen cannot open seat " << binding.seat.value << ": " << launch.view_problem(binding.seat) << '\n'; return 1;
                }
            }
        }
        // Mixed worker counts in one run: every peer steps its own session; the hashes agree on every tick.
        std::vector<std::unique_ptr<eawr::platform::ThreadWorkerAdapter>> executors;
        std::vector<std::unique_ptr<net::GalacticSessionAdapter>> adapters;
        net::GalacticAdapterOptions adapter_options; adapter_options.clock_policy = net::GalacticClockPolicy::limited;
        for (std::size_t peer = 0; peer < bindings.size(); ++peer) {
            executors.push_back(std::make_unique<eawr::platform::ThreadWorkerAdapter>(workers[peer % workers.size()]));
            adapters.push_back(std::make_unique<net::GalacticSessionAdapter>(*prepared[peer]->agreement->session, *executors.back(), adapter_options));
        }
        for (unsigned tick = 0; tick < 12; ++tick) {
            std::string expected;
            for (std::size_t peer = 0; peer < bindings.size(); ++peer) {
                require(adapters[peer]->step());
                const auto hash = adapters[peer]->state_hash();
                if (peer == 0) expected = hash;
                else if (hash != expected) { std::cout << "FAILED: peer " << peer << " (" << workers[peer % workers.size()] << " workers) differs at step " << tick << '\n'; return 1; }
            }
        }
        std::cout << "resume-left-player: " << bindings.size() << " peers restored, equal state on every peer over 12 ticks\n";
        return 0;
    };
    for (const auto& variant : variants)
        if (const int code = run_variant(variant); code != 0) return code;
    return 0;
}
// The data profile a workshop mod is played with is not named by the save: try the FoC profile, then the Remake one.
int resume_left_player(const std::string& mod_id, const std::string& worker_list) {
    for (const auto profile : {eawr::data::Profile::foc, eawr::data::Profile::remake}) {
        std::cout << "profile " << (profile == eawr::data::Profile::foc ? "foc" : "remake") << '\n';
        const int code = resume_left_player_with(mod_id, worker_list, profile);
        if (code != 3) return code;
    }
    return 1;
}
} // namespace


// The host's "load without old battle history" reaches the conversion only after the saved game's own setup checks, with the
// plan of the saved game, and hands back exactly what the conversion produced.
void old_battle_history_recovery_plumbing() {
    auto locals = locals_of(2);
    GcRoom room(locals, coop_options(*locals[0]), 1);
    room.admit(1, 1, "guest");
    auto roster = require(net::galactic_roster_draft(room.host().snapshot(), locals[0]->catalog()));
    cp::MpSessionTerms terms; terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands);
    terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    auto agreed = require(cp::seal_mp_agreement(locals[0]->content, roster, terms));
    const auto saved = require(eawr::checkpoint::save_game_checkpoint(*agreed.session,
        eawr::checkpoint::game_identities(agreed.plan->galaxy())));

    auto& content = locals[0]->content;
    expect(!cp::recover_mp_history(content, roster, terms, saved), "without a recovery service the conversion is refused");
    unsigned calls = 0; std::string seen_difficulty; std::uint64_t seen_seed = 0;
    content.recover_history = [&](const cp::CampaignSetupPlan& plan, std::string_view difficulty,
        std::span<const std::uint8_t> bytes) -> eawr::core::Result<eawr::checkpoint::RecoveredCheckpoint> {
        ++calls; seen_difficulty = std::string(difficulty); seen_seed = plan.galaxy().seed;
        eawr::checkpoint::RecoveredCheckpoint converted;
        converted.bytes.assign(bytes.begin(), bytes.end()); converted.bytes.push_back(0x5a);
        converted.battles = {7, 9}; converted.latest_summary_dropped = true;
        return eawr::core::Result<eawr::checkpoint::RecoveredCheckpoint>::success(std::move(converted));
    };
    const auto converted = require(cp::recover_mp_history(content, roster, terms, saved));
    expect(calls == 1 && seen_seed == terms.seed && seen_difficulty == roster.difficulty,
        "the conversion runs once, with the saved game's plan and difficulty");
    expect(converted.bytes.size() == saved.size() + 1 && converted.bytes.back() == 0x5a
        && converted.battles == std::vector<eawr::sim::EntityId>({7, 9}) && converted.latest_summary_dropped,
        "the conversion's bytes, dropped battles and summary flag come back unchanged");
    // A save of another campaign or seed never reaches the conversion.
    auto other = terms; other.seed = match_seed + 1;
    const auto wrong_seed = cp::recover_mp_history(content, roster, other, saved);
    expect(!wrong_seed && calls == 1, "a save whose setup differs from the room's is refused before the conversion");
    expect(!cp::recover_mp_history(content, roster, terms, std::span<const std::uint8_t>{}) && calls == 1,
        "an empty file is refused before the conversion");
    std::vector<std::uint8_t> damaged(saved.begin(), saved.begin() + static_cast<std::ptrdiff_t>(saved.size() / 2));
    expect(!cp::recover_mp_history(content, roster, terms, damaged) && calls == 1,
        "a damaged file is refused before the conversion");
}
// ---- hot join C4: a new person's own client ----

// A running match as its host has it: the offer it started with and the state after the third player left.
struct RunningMatch {
    std::vector<std::shared_ptr<Local>> locals{locals_of(3)};
    net::SetupOffer offer;
    std::shared_ptr<const Bytes> start, base; // the saved file a loaded match began from; the state a new person gets
    sim::SeatId seat;                         // the free one
    std::string hash;                         // of `base`
};
std::shared_ptr<const Bytes> captured(cp::GameSession& session, const net::GalacticSessionAdapter& adapter) {
    require(session.retain_network_producer_sequences(session.producer_sequences()));
    require(session.retain_network_resume_state(adapter.checkpoint_network_state()));
    return std::make_shared<const Bytes>(require(eawr::checkpoint::save_game_checkpoint(session,
        eawr::checkpoint::game_identities(session.galaxy().setup()))));
}
RunningMatch running_match(const bool loaded) {
    RunningMatch match;
    auto options = two_side_options(*match.locals[0]);
    options.space_fleet_grouping = loaded; // one match with the host's rule, one without
    GcRoom room(match.locals, options, 1);
    room.admit(1, 2, "guest"); room.admit(2, 2, "third");
    const sim::InlineExecutor executor;
    net::GalacticAdapterOptions limited; limited.clock_policy = net::GalacticClockPolicy::limited;
    std::shared_ptr<cp::GameSession> session;
    if (loaded) {
        // The match began from a save in which all three played.
        auto roster = require(net::galactic_roster_draft(room.host().snapshot(), match.locals[0]->catalog()));
        cp::MpSessionTerms terms; terms.seed = match_seed;
        terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands); terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
        const auto source = require(cp::seal_mp_agreement(match.locals[0]->content, roster, terms));
        net::GalacticSessionAdapter adapter(*source.session, executor, limited);
        for (unsigned tick = 0; tick < 5; ++tick) require(adapter.step());
        match.start = captured(*source.session, adapter);
        std::vector<net::SetupSeat> bindings;
        for (const auto& seat : roster.seats) if (seat.kind == sim::SeatKind::human)
            bindings.push_back({static_cast<net::PeerIndex>(bindings.size()), seat.seat_id, seat.player});
        auto prepared = require(room.peers[0].backend->prepare_checkpoint(room.host().snapshot(), roster, bindings, match.start, 1));
        match.offer = prepared.manifest.offer; session = prepared.agreement->session;
    } else {
        room.commit();
        match.offer = require(room.host().take_result()).setup().offer();
        session = room.peers[0].agreement()->session;
    }
    match.seat = match.offer.seats[2].seat;
    limited.host_seat = match.offer.seats.front().seat;
    net::GalacticSessionAdapter adapter(*session, executor, limited);
    if (loaded) require(adapter.restore_network_state(session->network_resume_state()));
    for (unsigned tick = 0; tick < 3; ++tick) require(adapter.step());
    require(session->submit({{session->completed_tick(), match.seat, 0}, gc::SeatLeave{}}));
    for (unsigned tick = 0; tick < 3; ++tick) require(adapter.step());
    match.base = captured(*session, adapter); match.hash = adapter.state_hash(); // with the match clock, as the peers compare it
    return match;
}
bool seat_active(const cp::GameSession& session, const sim::SeatId id) {
    const auto seats = session.galaxy().seats();
    return std::any_of(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == id && row.active && row.kind == sim::SeatKind::human; });
}
void new_person_prepares_its_campaign() {
    for (const bool loaded : {false, true}) {
        const std::string label = loaded ? "a match that began from a save: " : "a match that began as a new campaign: ";
        const auto match = running_match(loaded);
        Local own;
        viewer::GalacticLobbyBackend backend(own.content);
        auto entry = require(backend.prepare_entry(match.offer, *match.base, match.seat));
        expect(entry.agreement == backend.agreement() && entry.agreement->content == match.offer.identity.content, label + "every identity comes out as the match has it");
        const auto& session = *entry.agreement->session;
        expect(entry.base_tick == session.completed_tick() && entry.base_tick == (loaded ? 11U : 6U), label + "the own game stands at the base");
        expect(seat_active(session, match.seat) && cp::mp_seat_view_problem(*entry.agreement->plan, session, match.seat).empty(), label + "the seat opens its scene in the own game");
        expect(!entry.agreement->resume, label + "a later base already holds everybody");
        expect(entry.options.campaign == "Multiplayer" && entry.options.difficulty == difficulty && entry.options.seed == match.offer.seed
            && std::count_if(entry.options.rows.begin(), entry.options.rows.end(), [](const auto& row) { return row.human; }) == 2 && entry.options.space_fleet_grouping == loaded
            && entry.agreement->plan->galaxy().space_fleet_grouping == loaded, label + "the agreed options are read from the offer");
        // The return uses this backend's private factory: it gets the agreed state, without the seat taken back.
        const auto factory = backend.recovery_factory(match.offer, 2);
        expect(static_cast<bool>(factory), label + "the return can restore");
        net::GalacticRecoveryPackage package; package.bytes = match.base;
        const auto again = require(factory(package));
        expect(again->state_hash() == match.hash && again->completed_tick() == entry.base_tick, label + "what the return restores is the match's own state");

        {   // AB-45: the base does not hold the autofire preferences, so the new person's session takes them from the agreed offer.
            auto offer = match.offer;
            auto payload = require(net::decode_galactic_setup(offer.setup));
            for (auto& player : payload.roster.players) player.manual_abilities = player.player == 1;
            offer.setup = require(net::encode_galactic_setup(payload));
            viewer::GalacticLobbyBackend manual(own.content);
            const auto prepared = require(manual.prepare_entry(offer, *match.base, match.seat));
            expect(prepared.agreement->session->manual_ability_players() == std::vector<gc::PlayerId>{1} && session.manual_ability_players().empty(),
                label + "the new person's session holds the agreed autofire preferences");
        }
        if (loaded) {   // the first base of a loaded match is the saved file itself: everybody in the room is seated in it
            viewer::GalacticLobbyBackend first(own.content);
            const auto from_start = require(first.prepare_entry(match.offer, *match.start, match.seat));
            expect(from_start.base_tick == 5 && from_start.agreement->resume && seat_active(*from_start.agreement->session, match.seat), label + "the saved file is a base too");
        }
        const auto refused = [&](const std::string& what, viewer::GalacticLobbyBackend& with, const net::SetupOffer& offer, const Bytes& base,
            const sim::SeatId seat, const std::string& text) {
            const auto result = with.prepare_entry(offer, base, seat);
            expect(!result && result.error().message.find(text) != std::string::npos, label + what + ": " + (result ? "accepted" : result.error().message));
            expect(!with.agreement(), label + what + ": nothing is kept");
        };
        {   Local other; other.content.xml_digest = std::string(64, 'c');
            viewer::GalacticLobbyBackend modded(other.content);
            refused("other data files", modded, match.offer, *match.base, match.seat, "gc-ai-data"); }
        {   Local other; other.content.ai_configuration = [](std::string_view, gc::PlayerId, std::string_view) {
                return eawr::core::Result<Bytes>::success(Bytes{1, 2, 3}); };
            viewer::GalacticLobbyBackend modded(other.content);
            refused("another computer player", modded, match.offer, *match.base, match.seat, ""); }
        viewer::GalacticLobbyBackend fresh(own.content);
        auto build = match.offer; build.identity.build += "x";
        refused("another build", fresh, build, *match.base, match.seat, "");
        refused("a seat nobody plays", fresh, match.offer, *match.base, sim::SeatId{99}, "unknown_saved_human_seat");
        auto damaged = *match.base; damaged[damaged.size() / 2] ^= 1U;
        refused("a damaged base", fresh, match.offer, damaged, match.seat, "");
        const std::atomic<bool> cancelled{true};
        expect(!fresh.prepare_entry(match.offer, *match.base, match.seat, &cancelled), label + "a cancelled preparation stops");
    }
}
// The client against a host that speaks the wire. The room has four places and the new person sits on the last, so slots and match peers differ.
struct NewcomerRig {
    static constexpr net::PeerIndex slot = 3;
    explicit NewcomerRig(const RunningMatch& running) : match(running) {
        viewer::GalacticNewcomerRoom room;
        room.transport = std::make_shared<LivePipe>(pipes, slot);
        room.enter_match = [this](net::TcpRejoinAuth keys, const std::uint64_t pair_epoch, std::vector<std::string> names) {
            auth = std::move(keys); epoch = pair_epoch; identities = std::move(names); ++entered;
            return eawr::core::Result<void>::success();
        };
        room.hand_over = [this](net::GnsSeatHandover row) { handed.push_back(std::move(row)); return eawr::core::Result<void>::success(); };
        room.failure = [this] { return failure; };
        client = viewer::GalacticNewcomer::create(std::move(room), backend);
        entry.epoch = 2; entry.self = 2; entry.room_slots = 4; entry.input_delay = 7;
        entry.match_identity = eawr::core::sha256(require(net::encode_setup_offer(match.offer))); entry.lineage.fill(9);
        const std::array<std::string, 3> names{"Host", "Guest", "Nova"};
        for (std::uint32_t peer = 0; peer < 3; ++peer) {
            net::GalacticSeatRow row;
            row.slot = peer == 2 ? slot : peer; row.seat = match.offer.seats[peer].seat; row.identity = "id-" + names[peer]; row.name = names[peer]; row.colour = peer + 1;
            if (peer != 2) row.key.fill(static_cast<std::uint8_t>(peer + 1));
            entry.rows.push_back(std::move(row));
        }
    }
    void say(const Bytes& frame, const net::PeerIndex from = 0, const std::uint64_t revision = 12) {
        require(LivePipe(pipes, from).send(slot, require(net::encode_lobby_frame(net::LobbySetupFrame{"gc-room", revision, frame, attempt}))));
    }
    // What the host has heard since the last call, as match frames.
    std::vector<Bytes> heard() {
        std::vector<Bytes> frames;
        LivePipe host(pipes, 0);
        while (const auto raw = host.poll()) {
            const auto decoded = require(net::decode_lobby_frame(raw->frame));
            const auto* frame = std::get_if<net::LobbySetupFrame>(&decoded);
            expect(frame && raw->from == slot && frame->room == "gc-room" && frame->revision == 12 && frame->attempt == attempt, "the client answers in the match's own envelope");
            frames.push_back(frame->frame);
        }
        return frames;
    }
    void enter() { say(require(net::encode_galactic_seat_entry(entry))); client->pump(++now); }
    void prepare() {
        require(client->receive_base(match.offer, match.base));
        while (client->view().stage == viewer::GalacticNewcomerStage::preparing) { client->pump(++now); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    }
    // The same over the wire, as the host's match sends it. False: the client refused.
    bool prepare_from_host() {
        LivePipe raw(pipes, 0);
        const auto stream = net::open_match_stream(raw, "gc-room", 12, attempt, {0, 1, slot});
        net::GalacticPairStream pair(*stream, 0, 2);
        net::GalacticCheckpointTransfer transfer{true};
        transfer.require_acceptance();
        net::SaveManifest manifest;
        manifest.epoch = net::galactic_entry_transfer_epoch(entry.epoch); manifest.byte_length = match.base->size();
        manifest.peers = {0, 1}; manifest.offer = match.offer;
        net::RecoveryTransferIdentity identity;
        identity.initial_tick = base_tick; identity.source = entry.rows[0].seat; identity.target = entry.rows[2].seat;
        identity.proof = {eawr::core::sha256(*match.base), eawr::core::sha256(Bytes{1}), entry.lineage, entry.match_identity};
        manifest.recovery = identity;
        require(transfer.select(pair, std::move(manifest), match.base, [](const auto&, auto) { return eawr::core::Result<void>::success(); }, now));
        bool accepted = true;
        for (unsigned pass = 0; pass < 20'000 && accepted && (stage() == viewer::GalacticNewcomerStage::receiving || stage() == viewer::GalacticNewcomerStage::preparing); ++pass) {
            client->pump(++now);
            while (auto frame = stream->poll()) {
                if (!net::GalacticFirstBase::handles(frame->frame)) continue;
                frame->from = 1;
                accepted = accepted && transfer.receive_recovery(pair, *frame,
                    [](const net::SaveManifest&, const std::shared_ptr<const Bytes>&) { return eawr::core::Result<bool>::success(false); }, now);
            }
            accepted = accepted && transfer.pump(pair, now);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        transfer.detach(pair);
        return accepted;
    }
    [[nodiscard]] viewer::GalacticNewcomerStage stage() const { return client->view().stage; }
    std::uint64_t base_tick{6};
    const RunningMatch& match;
    LivePipes pipes{4};
    Local own;
    std::shared_ptr<viewer::GalacticLobbyBackend> backend{std::make_shared<viewer::GalacticLobbyBackend>(own.content)};
    std::shared_ptr<viewer::GalacticNewcomer> client;
    net::GalacticSeatEntry entry;
    net::LobbyDigest attempt{5};
    net::TcpRejoinAuth auth;
    std::vector<std::string> identities;
    std::vector<net::GnsSeatHandover> handed;
    std::optional<eawr::core::Diagnostic> failure;
    std::uint64_t epoch{}, now{};
    unsigned entered{};
};
void new_person_enters_and_launches() {
    using Stage = viewer::GalacticNewcomerStage;
    const auto match = running_match(false);
    {
        NewcomerRig rig(match);
        rig.say({1, 2, 3}); rig.say(require(net::encode_galactic_seat_entry(rig.entry)), 1); rig.client->pump(++rig.now);
        expect(rig.stage() == Stage::linking && rig.entered == 0 && rig.heard().empty(), "nothing but the host's entry starts anything");
        rig.enter();
        expect(rig.stage() == Stage::receiving && rig.entered == 1 && rig.epoch == 2 && rig.auth.epoch == net::galactic_pair_epoch
            && rig.auth.seat_tokens[1] == rig.entry.rows[1].key && rig.identities == std::vector<std::string>{"id-Host", "id-Guest", "", "id-Nova"},
            "the keys go to the room by place");
        rig.enter();
        const auto answers = rig.heard();
        expect(answers.size() == 2 && rig.entered == 1, "a repeated entry is answered again and changes nothing");
        for (const auto& frame : answers) {
            const auto answer = require(net::decode_galactic_seat_answer(frame));
            expect(answer.epoch == 2 && answer.peer == 2 && answer.take && answer.refusal == net::GalacticSeatRefusal::none, "the answer takes the seat");
        }
        auto other = match.offer; other.input_delay += 1;
        expect(!rig.client->receive_base(other, match.base) && rig.stage() == Stage::receiving, "a setup of another match is refused");
        expect(!rig.client->take_launch(), "no launch before the game is there");
        rig.prepare();
        expect(rig.stage() == Stage::ready, "the campaign is ready: " + (rig.client->view().failure ? rig.client->view().failure->message : std::string{}));
        const auto launch = rig.client->take_launch();
        expect(launch && !rig.client->take_launch() && rig.stage() == Stage::launched, "one launch");
        if (!launch) return;
        expect(launch->seat == match.seat.value && launch->snapshot() && launch->view_problem(match.seat).empty() && launch->plan && launch->saved_campaign, "the viewer can open the seat's scene");
        LaunchOptions options;
        eawr::viewer::galactic::apply_lobby_launch(options, launch);
        expect(options.lan_players.size() == 3 && options.lan_players[2].player == "Nova" && options.lan_players[1].player == "Guest"
            && options.lan_players[2].faction == "EMPIRE" && options.lan_match == launch->match, "the players by name and faction, in match order");
        expect(launch->seating.size() == 3 && launch->match->local_seat() == match.seat, "saves name the new person");
        // While the scene loads somebody still reads the links; what came then is there afterwards, in order.
        for (std::uint8_t n = 1; n <= 3; ++n) rig.say({200, n});
        const auto drained = [&] { const std::lock_guard lock(rig.pipes.mutex); return rig.pipes.inbox[NewcomerRig::slot].empty(); };
        while (!drained()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        rig.client.reset();
        require(launch->finish_load_transport());
    }
    {   NewcomerRig rig(match);
        rig.enter(); static_cast<void>(rig.heard());
        expect(rig.prepare_from_host() && rig.stage() == Stage::ready, "the first state comes from the host: " + (rig.client->view().failure ? rig.client->view().failure->message : std::string{}));
        expect(rig.client->view().total_bytes == match.base->size() && rig.client->view().received_bytes == match.base->size(), "with its progress");
        expect(rig.client->take_launch() != nullptr, "and the launch follows"); }
    {   NewcomerRig rig(match); // the players are in a battle: the host says so, and sends the game when it is over
        rig.enter(); static_cast<void>(rig.heard());
        Bytes wait(15); wait[0] = net::gc_recovery_refusal_kind; wait[9] = static_cast<std::uint8_t>(net::GalacticRecoveryRefusal::battle_running);
        rig.say(wait, 1); rig.client->pump(++rig.now);
        expect(!rig.client->view().waiting_battle, "only the host says that");
        rig.say(wait); rig.client->pump(++rig.now);
        rig.now += 600'000; rig.client->pump(++rig.now);
        expect(rig.client->view().waiting_battle && rig.stage() == Stage::receiving && rig.heard().empty(), "it waits as long as the battle takes");
        expect(rig.prepare_from_host() && rig.stage() == Stage::ready, "and then the game comes"); }
    {   NewcomerRig rig(match);
        rig.enter(); static_cast<void>(rig.heard());
        rig.base_tick = 5;
        static_cast<void>(rig.prepare_from_host());
        expect(rig.stage() == Stage::failed, "a state of another tick than the host named is refused"); }
    {   NewcomerRig rig(match);
        rig.enter(); static_cast<void>(rig.heard());
        rig.client->cancel();
        const auto frames = rig.heard();
        expect(rig.stage() == Stage::failed && frames.size() == 1 && require(net::decode_galactic_seat_end(frames.front())).peer == 2, "who gives up tells the host"); }
    {   NewcomerRig rig(match);
        rig.own.content.xml_digest = std::string(64, 'c');
        rig.backend = std::make_shared<viewer::GalacticLobbyBackend>(rig.own.content);
        viewer::GalacticNewcomerRoom room; room.transport = std::make_shared<LivePipe>(rig.pipes, NewcomerRig::slot);
        room.enter_match = [](auto, auto, auto) { return eawr::core::Result<void>::success(); };
        rig.client = viewer::GalacticNewcomer::create(std::move(room), rig.backend);
        rig.enter(); static_cast<void>(rig.heard());
        const auto other = rig.client->receive_base(match.offer, match.base);
        expect(!other && other.error().source_id == net::galactic_seat_refusal_reason(net::GalacticSeatRefusal::wrong_content) && rig.stage() == Stage::receiving,
            "a base of other content is not prepared");
        rig.client = {};
        viewer::GalacticNewcomerRoom again; again.transport = std::make_shared<LivePipe>(rig.pipes, NewcomerRig::slot);
        again.enter_match = [](auto, auto, auto) { return eawr::core::Result<void>::success(); };
        rig.client = viewer::GalacticNewcomer::create(std::move(again), rig.backend);
        rig.enter(); static_cast<void>(rig.heard()); static_cast<void>(rig.prepare_from_host());
        expect(rig.stage() == Stage::failed && rig.client->view().failure->source_id == net::galactic_seat_refusal_reason(net::GalacticSeatRefusal::wrong_content)
            && rig.client->view().received_bytes == 0, "the offer alone shows it: nothing of the game is sent"); }
    {   NewcomerRig rig(match);
        rig.enter(); static_cast<void>(rig.heard());
        rig.say(require(net::encode_galactic_seat_end({2, 2, net::GalacticSeatRefusal::cancelled})), 1); rig.client->pump(++rig.now);
        expect(rig.stage() == Stage::receiving, "only the host ends an entry");
        rig.say(require(net::encode_galactic_seat_end({2, 2, net::GalacticSeatRefusal::cancelled}))); rig.client->pump(++rig.now);
        expect(rig.stage() == Stage::failed && rig.client->view().failure->source_id == "cancelled" && rig.heard().empty(), "the host ends it, with the reason"); }
    {   NewcomerRig rig(match);
        rig.failure.emplace(); rig.failure->code = "EAWR-NET-1793"; rig.client->pump(++rig.now);
        expect(rig.stage() == Stage::failed && rig.client->view().failure->code == "EAWR-NET-1793", "no first link: the room's own code, so the caller can try again"); }
}

// Hot join A2: the table of the running match has a row more than its offer. Nobody played there: it changes nothing. Or it is the
// new person's own, or one of somebody who came earlier: the base does not have those seats yet, and the own game gets them.
void new_person_enters_a_grown_table() {
    using Stage = viewer::GalacticNewcomerStage;
    const auto match = running_match(false);
    std::uint32_t highest{};
    for (const auto& seat : require(net::decode_galactic_setup(match.offer.setup)).roster.seats) highest = std::max(highest, seat.seat_id.value);
    const auto why = [](const NewcomerRig& rig) { return rig.client->view().failure ? rig.client->view().failure->message : std::string{}; };
    {   NewcomerRig rig(match);
        rig.entry.rows.push_back({2, {highest + 1}, "", "", 0, true, {}, 0});
        rig.enter(); rig.prepare();
        expect(rig.stage() == Stage::ready, "a vacant row stops nobody: " + why(rig));
        const auto launch = rig.client->take_launch();
        expect(launch && launch->roster.seats.size() == 3 && launch->seat == match.seat.value, "and is no player"); }
    {   NewcomerRig rig(match);
        rig.entry.rows[2].slot = 2; rig.entry.rows[2].identity.clear(); rig.entry.rows[2].away = true; // the seat that was left stays free
        rig.entry.rows.push_back({NewcomerRig::slot, {highest + 1}, "id-Nova", "Nova", 3, false, {}, match.offer.seats[1].player});
        rig.entry.self = 3;
        rig.enter(); rig.prepare();
        expect(rig.stage() == Stage::ready, "the own seat is an added one: " + why(rig));
        const auto launch = rig.client->take_launch();
        expect(launch && launch->seat == highest + 1 && launch->view_problem({highest + 1}).empty() && launch->roster.seats.size() == 4
            && launch->roster.seats[3].player == match.offer.seats[1].player && launch->match->local_seat() == sim::SeatId{highest + 1}, "the viewer can open the scene of the added seat"); }
    {   Local own; viewer::GalacticLobbyBackend backend(own.content);
        const std::vector<cp::MpExtraSeat> added{{match.offer.seats[1].player, {highest + 1}, false, false}, {match.offer.seats[0].player, {highest + 2}, false, false}};
        const auto entry = require(backend.prepare_entry(match.offer, *match.base, match.seat, nullptr, added));
        expect(seat_active(*entry.agreement->session, {highest + 1}) && seat_active(*entry.agreement->session, {highest + 2})
            && seat_active(*entry.agreement->session, match.seat), "everybody who came to an added row is there");
        viewer::GalacticLobbyBackend other(own.content);
        const std::vector<cp::MpExtraSeat> there{{match.offer.seats[1].player, {highest}, false, false}};
        expect(static_cast<bool>(other.prepare_entry(match.offer, *match.base, match.seat, nullptr, there)), "a row the base already has is passed over"); }
    {   LivePipes pipes{4}; LivePipe raw(pipes, 0);
        const auto stream = net::open_match_stream(raw, "gc-room", 12, net::LobbyDigest{5}, {0, 1});
        expect(!net::add_match_stream_peer(*stream, 1) && !net::add_match_stream_peer(*stream, 4) && !net::add_match_stream_peer(raw, 3) && stream->peer_count() == 2, "a place in use, one the room lacks and another stream are refused");
        expect(require(net::add_match_stream_peer(*stream, 3)) == 2U && stream->peer_count() == 3 && stream->self() == 0, "the stream takes one more peer"); }
}

// The host's door: who asks, the match's agreement, and only then the relay's yes.
struct DoorRelay final : viewer::GalacticDoorRelay {
    Support known{Support::pending};
    unsigned checks{};
    bool acknowledged{true};
    std::vector<std::pair<bool, std::uint32_t>> told;
    std::vector<net::SeatOffer> offers; // the last ones
    std::deque<net::SeatClaimNotice> claims;
    std::deque<net::SeatClaimClosed> closed;
    std::vector<std::pair<std::uint32_t, net::PeerIndex>> accepted;
    std::vector<std::pair<std::uint32_t, net::SeatClaimRefusal>> refused;
    Support supported() override { ++checks; return known; }
    bool confirmed(bool, std::uint32_t) const override { return acknowledged; }
    bool allow(bool on, std::uint32_t seats, const net::SeatOfferList& list) override { told.emplace_back(on, seats); offers = list.rows; return true; }
    template <class T> static std::optional<T> take(std::deque<T>& queue) {
        if (queue.empty()) return {};
        auto value = std::move(queue.front()); queue.pop_front(); return value;
    }
    std::optional<net::SeatClaimNotice> next_claim() override { return take(claims); }
    std::optional<net::SeatClaimClosed> next_closed() override { return take(closed); }
    void accept(std::uint32_t number, net::PeerIndex slot) override { accepted.emplace_back(number, slot); }
    void refuse(std::uint32_t number, net::SeatClaimRefusal reason) override { refused.emplace_back(number, reason); }
};
void host_retries_the_listing() {
    using Listing = viewer::GalacticSeatDoor::Listing;
    auto owned = std::make_unique<DoorRelay>();
    auto& relay = *owned;
    viewer::GalacticSeatDoor door(std::move(owned), {});
    viewer::GalacticLanView view; view.phase = viewer::GalacticLanPhase::running;
    view.shared_places = 1; view.shared_factions = {2};
    door.pump(view, 0);
    expect(relay.checks == 0, "A closed room spends no probe at Start");
    door.set_open(true);
    relay.known = DoorRelay::Support::retry;
    door.pump(view, 1); door.pump(view, 5000);
    expect(relay.checks == 1 && relay.told.empty() && door.listing() == Listing::retrying, "A failed check warns and backs off");
    door.pump(view, 5001);
    expect(relay.checks == 2, "A paused host retries without another click");
    door.set_open(false); door.pump(view, 5002);
    expect(door.listing() == Listing::ok && relay.checks == 2, "Closing cancels a pending retry");
    relay.known = DoorRelay::Support::ready; relay.acknowledged = false;
    door.set_open(true); door.pump(view, 5003);
    expect(relay.told.size() == 1 && relay.told.front().first, "Opting in again checks immediately");
    door.pump(view, 10003);
    expect(relay.told.size() == 2 && door.listing() == Listing::retrying, "A missing acknowledgement warns and resends");
    relay.acknowledged = true; door.pump(view, 10004);
    expect(door.listing() == Listing::ok && relay.told.size() == 2, "Confirmation clears the warning");
    view.shared_places = 0; view.shared_factions.clear(); door.pump(view, 10005); door.pump(view, 10006);
    expect(door.listing() == Listing::no_seats, "The host knows why a full room is not listed");
}
void host_answers_the_door() {
    using Refusal = net::SeatClaimRefusal;
    auto owned = std::make_unique<DoorRelay>();
    auto& relay = *owned;
    std::vector<viewer::GalacticLanNewcomer> people;
    std::promise<viewer::GalacticLanSeatAnswer> agreed;
    unsigned cancelled{};
    viewer::GalacticSeatDoor door(std::move(owned), {[&](viewer::GalacticLanNewcomer person) {
        people.push_back(std::move(person)); agreed = std::promise<viewer::GalacticLanSeatAnswer>(); return agreed.get_future(); }, [&](const sim::SeatId seat) { ++cancelled; expect(seat == sim::SeatId{2}, "only the entry on that seat"); }, "build-1", "files-1", {{sim::SeatId{2}, 6}}, {}, {{1, "REBEL"}, {2, "EMPIRE"}}});
    viewer::GalacticLanView view; view.phase = viewer::GalacticLanPhase::running;
    const auto ask = [&](std::uint32_t number, const std::string& build = "build-1", const std::string& content = "files-1", const std::uint32_t faction = 2, const net::SeatOfferKind kind = {}) {
        relay.claims.push_back({number, "id-" + std::to_string(number), "Nova", build, content, faction, kind}); };
    expect(!door.open(), "a new host takes nobody until opting in");
    door.set_open(true);
    door.pump(view, 0); relay.known = DoorRelay::Support::unsupported; door.pump(view, 1);
    expect(relay.told.empty(), "a relay that does not know claims is never told anything");
    relay.known = DoorRelay::Support::ready; door.pump(view, 2); door.pump(view, 3); view.free_seats = {{2}}; view.free_seat_factions = {2}; door.pump(view, 4);
    expect(relay.told == std::vector<std::pair<bool, std::uint32_t>>{{true, 0}, {true, 1}}, "the relay hears each change of the free seats once");
    expect(relay.offers == std::vector<net::SeatOffer>{{2, "EMPIRE", net::SeatOfferKind::free_seat}}, "and which faction can be played");
    ask(1, "build-2"); ask(2); ask(3); door.pump(view, 1000);
    expect(relay.refused == std::vector<std::pair<std::uint32_t, Refusal>>{{1, Refusal::other_build}, {3, Refusal::not_now}} && door.request() && door.request()->name == "Nova" && door.request()->faction == 2, "another build and a second person are refused at once");
    door.accept(); door.accept();
    expect(people.size() == 1 && people[0].seat == sim::SeatId{2} && people[0].identity == "id-2" && people[0].colour_index == 6 && people[0].content == "files-1" && relay.accepted.empty() && door.request()->answering, "the match agrees first");
    door.refuse(); door.pump(view, 200'000); expect(door.request().has_value() && relay.refused.size() == 2, "a yes is not taken back by the clock");
    agreed.set_value({net::GalacticSeatRefusal::none, {2}, 5}); door.pump(view, 1002);
    expect(relay.accepted == std::vector<std::pair<std::uint32_t, net::PeerIndex>>{{2, 5}} && !door.request(), "then the relay gives the room's place away");
    relay.closed.push_back({2, "", 5}); door.pump(view, 1003); expect(cancelled == 0, "given");
    door.cancel_entry({2}); expect(cancelled == 1 && relay.refused.size() == 2, "the host may take the yes back while that person waits for a battle"); cancelled = 0;
    ask(4); door.pump(view, 2000); door.accept(); agreed.set_value({net::GalacticSeatRefusal::none, {2}, 5}); door.pump(view, 2001);
    relay.closed.push_back({4, "EAWR-NET-1825", 0}); door.pump(view, 2002); expect(cancelled == 1, "the relay could not: the match takes the seat back");
    ask(5); door.pump(view, 3000); door.accept(); relay.closed.push_back({5, "EAWR-NET-1823", 0}); door.pump(view, 3001);
    expect(!door.request() && cancelled == 2, "who asked is gone: the match stops asking the players at once"); agreed.set_value({net::GalacticSeatRefusal::none, {2}, 5}); door.pump(view, 3002);
    expect(cancelled == 2 && relay.accepted.size() == 2, "their late yes gives nobody a seat");
    ask(6); door.pump(view, 4000); door.accept(); agreed.set_value({net::GalacticSeatRefusal::no_answer, {2}, 0}); door.pump(view, 4001);
    expect(relay.refused.back() == std::pair{std::uint32_t{6}, Refusal::not_now}, "a match that could not agree");
    ask(7); door.pump(view, 5000); door.refuse(); expect(relay.refused.back() == std::pair{std::uint32_t{7}, Refusal::refused} && !door.request(), "the host's no");
    ask(8); door.pump(view, 6000); door.pump(view, 6000 + viewer::GalacticSeatDoor::answer_ms);
    expect(relay.refused.back() == std::pair{std::uint32_t{8}, Refusal::refused} && !door.request(), "no answer is a no");
    ask(9); door.pump(view, 60'000); view.free_seats.clear(); view.free_seat_factions.clear(); door.pump(view, 60'001);
    expect(relay.refused.back() == std::pair{std::uint32_t{9}, Refusal::not_now} && !door.request(), "the seat's player came back first");
    // The person chose the faction. One that is not on offer is refused without a question, and one that goes meanwhile is no longer asked about.
    view.free_seats = {{2}}; view.free_seat_factions = {2}; ask(11, "build-1", "files-1", 1); door.pump(view, 60'001);
    expect(relay.refused.back() == std::pair{std::uint32_t{11}, Refusal::faction_taken} && !door.request() && people.size() == 4, "a faction the match does not offer is never given, whoever names it");
    ask(12); door.pump(view, 60'001); expect(door.request().has_value(), "asked");
    view.free_seats = {{3}}; view.free_seat_factions = {1}; door.pump(view, 60'001);
    expect(relay.refused.back() == std::pair{std::uint32_t{12}, Refusal::faction_taken} && !door.request(), "taken meanwhile, with another one left: the person may choose again");
    // The person saw a seat somebody left. In another way the faction is another choice: on arrival, and while the host thinks.
    view.free_seats = {{2}}; view.free_seat_factions = {2}; ask(14, "build-1", "files-1", 2, net::SeatOfferKind::computer); door.pump(view, 60'001);
    expect(relay.refused.back() == std::pair{std::uint32_t{14}, Refusal::faction_taken} && !door.request(), "the computer's place is not on offer, a free seat is");
    ask(15); door.pump(view, 60'001); expect(door.request() && door.request()->kind == net::SeatOfferKind::free_seat, "asked for the free seat");
    view.free_seats.clear(); view.free_seat_factions.clear(); view.shared_factions = {2}; view.shared_places = 1; door.pump(view, 60'001);
    expect(relay.refused.back() == std::pair{std::uint32_t{15}, Refusal::faction_taken} && !door.request() && people.size() == 4, "its player came back: nobody is put beside them unasked");
    view.shared_factions.clear(); view.shared_places = 0;
    view.free_seats = {{3}, {2}}; view.free_seat_factions = {1, 2}; ask(13); door.pump(view, 60'001); door.accept();
    expect(people.size() == 5 && people.back().seat == sim::SeatId{2} && people.back().player == 0, "the free seat of the chosen faction, not the first one");
    agreed.set_value({net::GalacticSeatRefusal::seat_taken, {2}, 0}); door.pump(view, 60'001);
    expect(relay.refused.back() == std::pair{std::uint32_t{13}, Refusal::faction_taken} && relay.accepted.size() == 2, "the match has the last word");
    view.free_seats = {{2}}; view.free_seat_factions = {2}; ask(10, "build-1", "files-2"); door.pump(view, 60'001);
    expect(relay.refused.back() == std::pair{std::uint32_t{10}, Refusal::other_content} && !door.request(), "other mods: the host is not even asked");
    ask(16); door.pump(view, 60'002); expect(door.request().has_value(), "one request is open");
    door.set_open(false); door.accept();
    expect(!door.request() && relay.refused.back().first == 16 && people.size() == 5, "switching off ends a request immediately");
    ask(17); door.pump(view, 60'003);
    expect(!door.request() && relay.refused.back() == std::pair{std::uint32_t{17}, Refusal::not_now}, "even a claim already in flight is refused by the host");
    door.set_open(true); ask(18); door.pump(view, 60'004); door.accept();
    const auto before = cancelled;
    door.set_open(false); agreed.set_value({net::GalacticSeatRefusal::none, {2}, 5}); door.pump(view, 60'005);
    expect(cancelled == before + 1 && relay.accepted.size() == 2 && !door.request(), "a late agreement cannot grant a seat after closing");
    expect(relay.told.back() == std::pair{false, std::uint32_t{0}}, "the host's setting closes the door");
}

// Nobody left, but there is room beside a player: the match opens a row for the new person first (hot join A3).
void host_gives_a_place_beside_a_player() {
    using Refusal = net::SeatClaimRefusal;
    auto owned = std::make_unique<DoorRelay>();
    auto& relay = *owned;
    relay.known = DoorRelay::Support::ready;
    std::vector<viewer::GalacticLanNewcomer> people;
    std::promise<viewer::GalacticLanSeatAnswer> agreed;
    std::vector<std::uint32_t> rows;
    std::promise<std::optional<net::PeerIndex>> opened;
    viewer::GalacticSeatDoor door(std::move(owned), {[&](viewer::GalacticLanNewcomer person) {
        people.push_back(std::move(person)); agreed = std::promise<viewer::GalacticLanSeatAnswer>(); return agreed.get_future(); }, [](sim::SeatId) {}, "build-1", "files-1", {},
        [&](const std::uint32_t slot) { rows.push_back(slot); opened = std::promise<std::optional<net::PeerIndex>>(); return opened.get_future(); }});
    viewer::GalacticLanView view; view.phase = viewer::GalacticLanPhase::running;
    const auto offer = [&](std::vector<sim::SeatId> vacant, std::optional<std::uint32_t> slot) {
        view.shared_factions = {4}; view.shared_places = 3; view.vacant_seats = std::move(vacant); view.spare_slot = slot; };
    const auto ask = [&](std::uint32_t number, const std::uint32_t faction = 4) { relay.claims.push_back({number, "id-" + std::to_string(number), "Nova", "build-1", "files-1", faction,
        faction == 6 ? net::SeatOfferKind::computer : net::SeatOfferKind::beside_players}); };
    door.set_open(true);
    offer({}, 5); ask(1); door.pump(view, 0);
    expect(relay.told == std::vector<std::pair<bool, std::uint32_t>>{{true, 3}} && door.request(), "the relay hears of the places beside the players, and the host is asked");
    expect(relay.offers == std::vector<net::SeatOffer>{{4, "", net::SeatOfferKind::beside_players}}, "which faction, and that others play it");
    door.accept(); door.accept(); door.pump(view, 10);
    expect(rows == std::vector<std::uint32_t>{5} && people.empty() && door.request()->answering, "a row first, once");
    view.shared_factions.clear(); view.shared_places = 0; view.spare_slot.reset(); door.pump(view, 20);
    expect(relay.refused.empty() && door.request(), "while the row opens the match offers nothing, and the request waits");
    opened.set_value(3); offer({{9}}, {}); door.pump(view, 30);
    expect(people.size() == 1 && people[0].seat == sim::SeatId{9} && people[0].player == 4 && people[0].identity == "id-1", "then the match is asked for that row and faction");
    agreed.set_value({net::GalacticSeatRefusal::none, {9}, 5}); door.pump(view, 40);
    expect(relay.accepted == std::vector<std::pair<std::uint32_t, net::PeerIndex>>{{1, 5}} && !door.request(), "and the relay gives the place away");
    relay.closed.push_back({1, "", 5}); ask(2); door.pump(view, 50); door.accept();
    expect(rows.size() == 1 && people.size() == 2 && people[1].seat == sim::SeatId{9}, "a row that is still vacant is used again");
    agreed.set_value({net::GalacticSeatRefusal::invalid, {9}, 0}); door.pump(view, 60);
    expect(relay.refused.back() == std::pair{std::uint32_t{2}, Refusal::not_now}, "a ninth person: the match says no");
    offer({}, 6); ask(3); door.pump(view, 100); door.accept(); opened.set_value(std::nullopt); door.pump(view, 110);
    expect(rows.size() == 2 && relay.refused.back() == std::pair{std::uint32_t{3}, Refusal::not_now} && !door.request(), "no row, no place");
    ask(4); door.pump(view, 200); door.accept(); door.pump(view, 210); door.pump(view, 209 + viewer::GalacticSeatDoor::open_row_ms);
    expect(door.request().has_value(), "a row takes a moment");
    door.pump(view, 210 + viewer::GalacticSeatDoor::open_row_ms);
    expect(relay.refused.back() == std::pair{std::uint32_t{4}, Refusal::not_now} && !door.request(), "but not longer than the relay waits");
    ask(5); door.pump(view, 9000); door.accept(); relay.closed.push_back({5, "EAWR-NET-1823", 0}); offer({{10}}, {}); door.pump(view, 9010);
    expect(!door.request() && people.size() == 2, "who asked is gone: nobody is asked about the row");
    // Hot join A4: a faction the computer plays is given the same way, also when no player's faction takes anybody.
    view.shared_factions.clear(); view.computer_factions = {6}; ask(6, 6); door.pump(view, 9100);
    expect(relay.offers == std::vector<net::SeatOffer>{{6, "", net::SeatOfferKind::computer}} && relay.refused.back().first == 4, "the computer's faction is what can be played now");
    door.accept(); expect(people.size() == 3 && people[2].seat == sim::SeatId{10} && people[2].player == 6, "the match is asked for the computer's faction");
    agreed.set_value({net::GalacticSeatRefusal::none, {10}, 6}); door.pump(view, 9110);
    expect(relay.accepted.back() == std::pair<std::uint32_t, net::PeerIndex>{6, 6}, "and the relay gives the place away");
    relay.closed.push_back({6, "", 6}); ask(7, 6); door.pump(view, 9200); view.computer_factions.clear(); view.vacant_seats.clear(); view.shared_places = 0; door.pump(view, 9210);
    expect(relay.refused.back() == std::pair{std::uint32_t{7}, Refusal::not_now} && !door.request(), "nothing left to give");
    // The host's yes finds no seat and no row to open: the person hears so at once, instead of the host's silence.
    offer({}, {}); ask(8); door.pump(view, 9300); expect(door.request().has_value(), "asked"); door.accept();
    expect(relay.refused.back() == std::pair{std::uint32_t{8}, Refusal::faction_taken} && !door.request() && people.size() == 3, "no place for this faction: it may choose again");
    // The computer's faction gets a player while the row opens: the host said yes to something else.
    view.shared_factions.clear(); view.computer_factions = {6}; view.spare_slot = 7; ask(9, 6); door.pump(view, 9400); door.accept();
    expect(rows.back() == 7 && door.request()->answering, "a row for the computer's place");
    opened.set_value(4); view.computer_factions.clear(); view.shared_factions = {6}; view.vacant_seats = {{11}}; view.spare_slot.reset(); door.pump(view, 9410);
    expect(relay.refused.back() == std::pair{std::uint32_t{9}, Refusal::faction_taken} && !door.request() && people.size() == 3, "nobody is put beside that player unasked");
}

// The online client itself needs a relay (net_relay tests and the rig run); here: what it does without one, and that it never hosts.
void asks_only_as_a_newcomer() {
    Local local;
    const auto lobby = viewer::make_lan_match();
    lobby->configure_staging_capacity(true);
    expect(lobby->offers_joining_after_start() && !lobby->joining_after_start(), "the lobby defaults to closed");
    lobby->set_joining_after_start(true);
    expect(lobby->joining_after_start(), "the host can opt in");
    const auto client = [&] {
        viewer::OnlineMatchOptions options; options.identity = "NOVA"; options.service.address = "127.0.0.1"; options.service.port = 1;
        return viewer::make_newcomer_match(std::move(options), "Nova", "", std::make_shared<viewer::GalacticLobbyBackend>(local.content)); };
    const auto host = client(); host->host(0);
    expect(host->view().phase == viewer::LanPhase::ended && host->view().diagnostic_code == "EAWR-NET-1530", "it cannot host");
    const auto asks = client();
    expect(asks->view().phase == viewer::LanPhase::idle && !asks->galactic_room() && !asks->take_galactic_launch(), "nothing happens before join");
    asks->join("ABCD");
    while (asks->view().phase == viewer::LanPhase::connecting) { asks->pump_setup({}); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    expect(asks->view().phase == viewer::LanPhase::ended && !asks->view().diagnostic_code.empty() && !asks->view().message.empty(), "no relay: it says why");
    expect(!asks->choose_faction(1) && asks->view().seat_offers.empty(), "and there is nothing to choose");
    const auto leaves = client(); leaves->join("ABCD"); leaves->cancel();
    expect(leaves->view().phase == viewer::LanPhase::ended && !leaves->take_galactic_launch(), "it can be cancelled at once");
}

// A real newcomer looks up a typed LAN address, with no discovery row to warn it first.
void incompatible_campaign_stops_before_choice() {
    using namespace std::chrono_literals;
    Local local;
    net::TcpOptions config;
    config.build_identity = viewer::OnlineMatchOptions{}.build_identity;
    config.max_frame_size = static_cast<std::uint32_t>(net::max_lobby_frame_bytes);
    config.staging_capacity = true; config.peers = 3;
    auto host = require(net::TcpTransport::host("127.0.0.1", 0, config));
    config.seat = 1;
    auto guest = require(net::TcpTransport::connect("127.0.0.1", host->port(), config));
    const auto wait = [&](auto ready) {
        const auto until = std::chrono::steady_clock::now() + 5s;
        while (!ready()) {
            expect(std::chrono::steady_clock::now() < until, "LAN campaign reached its next step");
            static_cast<void>(host->poll()); static_cast<void>(guest->poll());
            std::this_thread::sleep_for(1ms);
        }
    };
    wait([&] { return host->link(1) == net::LinkState::open && guest->link(0) == net::LinkState::open; });
    static_cast<void>(require(host->lock_staging_roster(3)));
    wait([&] { return host->staging_mesh_ready() && guest->staging_mesh_ready(); });
    const auto backend = std::make_shared<viewer::GalacticLobbyBackend>(local.content);
    const auto look = [&](const std::string& content) {
        host->allow_claims(true, 1, {"Outer Rim", config.build_identity, content, {{1, "REBEL", {}}}});
        auto person = viewer::make_lan_newcomer_match("Nova", backend);
        person->join("127.0.0.1:" + std::to_string(host->port()));
        wait([&] {
            person->pump_setup({});
            return person->view().phase == viewer::LanPhase::ended || !person->view().seat_offers.empty();
        });
        return person;
    };
    const auto other = look("other-files");
    expect(other->view().diagnostic_code == "EAWR-NET-1827" && other->view().seat_offers.empty()
        && !other->choose_faction(1) && !host->next_claim(), "other content shows the reason without choices or a claim");
    const auto same = look(backend->content_id());
    expect(same->view().seat_offers.size() == 1 && same->view().seat_campaign == "Outer Rim" && !host->next_claim(),
        "a matching newcomer sees the campaign and faction before asking");
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--new-person") {
            new_person_prepares_its_campaign();
            new_person_enters_and_launches(); new_person_enters_a_grown_table();
            host_retries_the_listing();
            host_answers_the_door();
            host_gives_a_place_beside_a_player();
            asks_only_as_a_newcomer();
            incompatible_campaign_stops_before_choice();
            viewer::shutdown_lan_drains();
            std::cout << "a new person's own client: checked\n";
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--stock-loaded-join") {
            if (!eawr::testing::game_root()) return 77;
            installed_stock_loaded_join();
            viewer::shutdown_lan_drains();
            std::cout << "a player joins a loaded stock campaign on a faction the AI played: checked\n";
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--stock-ai-takeover") {
            installed_stock_ai_takeover();
            viewer::shutdown_lan_drains();
            return eawr::testing::game_root() ? 0 : 77;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--stock-ai") {
            installed_observer_agreement(true);
            viewer::shutdown_lan_drains();
            std::cout << "stock galactic lobby AI contracts passed\n";
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--save-matrix") {
            save_matrix();
            viewer::shutdown_lan_drains();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--online-handover") {
            const auto reference = online_handover_keeps_adaptive_timing(1);
            for (const unsigned workers : {2U, 4U, 8U})
                expect(online_handover_keeps_adaptive_timing(workers) == reference, "the handed-over match is equal at 1, 2, 4 and 8 workers");
            viewer::shutdown_lan_drains();
            std::cout << "online lobby handover contracts passed\n";
            return 0;
        }
        if (argc >= 3 && std::string_view(argv[1]) == "--restore-timing") {
            const int code = restore_timing(argv[2], argc >= 4 ? argv[3] : "");
            viewer::shutdown_lan_drains();
            return code;
        }
        if (argc >= 3 && std::string_view(argv[1]) == "--resume-left-player") {
            const int code = resume_left_player(argv[2], argc >= 4 ? argv[3] : "");
            viewer::shutdown_lan_drains();
            return code;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--mod-versus") {
            const int code = mod_versus_start(argv[2]);
            viewer::shutdown_lan_drains();
            return code;
        }
        if (argc >= 3 && std::string_view(argv[1]) == "--mod-untagged-story") {
            const int code = mod_untagged_story_two_peers(argv[2], argc >= 4 ? argv[3] : "");
            viewer::shutdown_lan_drains();
            return code;
        }
        if (argc != 1) throw std::runtime_error("usage: net_galactic_lobby_tests [--stock-ai | --save-matrix | --mod-versus <workshop id> | --mod-untagged-story <workshop id> [ticks]]");
        checkpoint_buffered_departure();
        checkpoint_failure_stays_visible();
        old_battle_history_recovery_plumbing();
        for (const auto workers : {1U, 2U, 4U, 8U})
            for (const bool sp : {false, true}) production_file_resume(workers, sp);
        for (const auto workers : {1U, 2U, 4U, 8U}) production_file_resume(workers, false, true);
        for (const auto workers : {1U, 2U, 4U, 8U}) production_file_resume(workers, false, false, true); // #8892
        // #8912: the same three live peers on different worker counts in this one run, restored simultaneously
        for (const auto workers : {1U, 2U, 4U, 8U}) production_file_resume(workers, false, false, true, true);
        for (const unsigned joiners : {1U, 2U}) static_cast<void>(checkpoint_room_resume(1, 2, false, false, 0, false, joiners));
        static_cast<void>(checkpoint_room_resume(1, 2, false, true, 0, false, 1)); // #7876: a joiner takes the departed seat back
        static_cast<void>(checkpoint_room_resume(1, 2, false, true, 0, false, 2)); // two joiners claim the one departed seat
        static_cast<void>(checkpoint_room_resume(4, 2, false, true, 0, false, 1));
        static_cast<void>(checkpoint_room_resume(4, 2, false, false, 0, false, 1));
        static_cast<void>(checkpoint_room_resume(1, 2, false, false, 1));
        static_cast<void>(checkpoint_room_resume(1, 2, false, false, 2));
        static_cast<void>(checkpoint_room_resume(1, 3, false, false, 3));
        { std::string fewer; for (const auto workers : {1U, 2U, 4U, 8U}) { const auto hash = checkpoint_room_fewer_humans(workers); if (fewer.empty()) fewer = hash; expect(hash == fewer, "fewer humans: equal across worker counts (#8890)"); } }
        for (const gc::PlayerId faction : {1U, 2U}) { std::string returned; for (const auto workers : {1U, 2U, 4U, 8U}) { const auto hash = checkpoint_room_joined_player_returns(workers, faction); if (returned.empty()) returned = hash; expect(hash == returned, "a joined player returns: equal across worker counts (#12287)"); } }
        { std::string seating; for (const auto workers : {1U, 2U, 4U, 8U}) { const auto hash = saved_seating_resume(workers); if (seating.empty()) seating = hash; expect(hash == seating, "saved seating: equal across worker counts (#9796)"); } }
        for (const bool three_sides : {false, true}) {
            std::string five;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const auto hash = five_saved_players_rejoin(workers, three_sides);
                if (five.empty()) five = hash;
                expect(hash == five, "five saved players rejoining: equal across worker counts (#9794)");
            }
        }
        guest_restore_runs_off_the_ui_thread();
        free_faction_choice();
        std::string resume_reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto count : {2U, 3U}) for (const bool relay : {false, true}) {
            const auto hash = checkpoint_room_resume(workers, count, relay);
            if (workers == 1 && count == 2 && !relay) resume_reference = hash;
            if (count == 2) expect(hash == resume_reference, "resumed state is equal across transport profiles and 1/2/4/8 workers");
        }
        for (const auto workers : {1U, 2U, 4U, 8U})
            for (const bool relay : {false, true}) static_cast<void>(checkpoint_room_resume(workers, 2, relay, true));
        for (const unsigned failure : {1U, 2U, 3U})
            static_cast<void>(checkpoint_room_resume(1, failure == 3 ? 3 : 2, false, false, failure, true));
        static_cast<void>(checkpoint_room_resume(1, 2, false, true, 0, true));
        static_cast<void>(checkpoint_room_resume(1, 2, false, false, 0, false, 0, "Hard_Default")); // #8071: a Hard room saves and resumes Hard
        for (const unsigned mode : {2U, 3U, 4U, 5U})   // #8912 review: the early route's failure paths (#9659: 4 = a refusal with its cause; #8950: 5 = a guest refuses), with 2 and 3 peers
            for (const auto count : {2U, 3U}) static_cast<void>(checkpoint_room_resume(1, count, false, false, 0, false, 0, difficulty, false, mode));
        for (const auto workers : {1U, 2U, 4U, 8U})   // #8912: simultaneous restore; the same state as the host-first route, on every worker count
            for (const auto count : {2U, 3U}) {
                const auto hash = checkpoint_room_resume(workers, count, false, false, 0, false, 0, difficulty, true);
                if (count == 2) expect(hash == resume_reference, "a simultaneous restore ends in the same state as the host-first restore, on 1/2/4/8 workers");
            }
        for (const auto workers : {1U, 2U, 4U, 8U}) // #8956: a versus room's save restores with orders allowed while paused
            static_cast<void>(checkpoint_room_resume(workers, 2, false, false, 0, false, 0, difficulty, false, 0, true));
        // RGC-126: a genuine version-2 save (no player names) transferred host -> guests whose own text databases differ: every
        // peer restores the host's resolved names, and the restored state is the same on 1/2/4/8 workers.
        for (const auto count : {2U, 3U}) {
            std::string version_two_reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const auto hash = checkpoint_room_resume(workers, count, false, false, 0, false, 0, difficulty, false, 0, false, true);
                if (workers == 1) version_two_reference = hash;
                else expect(hash == version_two_reference, "a version 2 save restores the same state on 1/2/4/8 workers");
            }
        }
        std::string sp_resume_reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto hash = checkpoint_room_resume(workers, 2, false, false, 0, true);
            if (workers == 1) sp_resume_reference = hash;
            else expect(hash == sp_resume_reference, "SP co-op resume is equal across worker counts");
        }
        script_binding_upgrade_mp_restore();
        cheats_flag_gc_room();
        pending_retreat_room_rule();
        pending_retreat_setup_offer(); untagged_story_events_host_value(); auto_resolve_room_choice(); auto_resolve_room_rules(); auto_resolve_rules_host_choice();
        pause_orders_versus_room();
        codec_and_mode();
        faction_captions_and_selection();
        skirmish_bytes_pinned();
        content_load_never_blocks_the_ui_thread();
        campaign_list();
        coop_catalog_without_multiplayer_campaign();
        coop_single_player_sets();
        campaign_labels(); custom_settings_values_and_limits();
        campaign_list_order();
        staging_validation();
        difficulty_follows_the_campaigns_ai_types();
        host_ai_difficulty_is_one_agreed_setting();
        ai_seat_caption_follows_room_difficulty();
        roster_draft();
        two_peer_room();
        online_start_uses_host_delay();
        for (const unsigned workers : {1U, 2U, 4U, 8U}) divergent_text_databases_agree_on_default_names(workers);
        offer_refusal_names_every_field();
        campaign_host_is_always_ready();
        campaign_edits_and_acceptance();
        campaign_accept_crosses_edits();
        campaign_clicks_cross_neutral_edits();
        saved_mapping_clears_every_acceptance();
        host_toggles_row_open_ai();
        nine_seat_room();
        d8_default_rows_and_placement();
        d8_three_peer_lobby();
        d8_eight_faction_campaign();
        d8_side_ceiling();
        d8_dialog_row_limit();
        d8_admission_with_reserved_capacity();
        d8_room_capacity_is_the_seat_limit();
        d8_saved_game_admission_bounded_by_listing();
        d8_campaign_switch();
        two_sides_with_extra_ai();
        content_mismatch_returns_to_staging();
        mounted_mod_warning();
        refused_start_is_diagnosed();
        setup_failure_texts();
        start_summary_compares_peers();
        combined_agreement_identity();
        preparation_attempt_lifetime();
        asynchronous_offer();
        asynchronous_offer_failure();
        asynchronous_offer_frees_the_previous_preparation();
        wire_identity_and_preparation_keys();
        reoffer_keeps_agreed_services();
        nonce_bound_preparation();
        preparation_content_manifest();
        late_preparation_content_reads();
        cached_model_content_refresh();
        acceptance_final_tick_agrees();
        launch_projection_of_a_sparse_roster();
        viewer_staging_room();
        viewer_staging_room(0, false, {}, true);
        viewer_staging_room(0, false, {}, false, true);
        viewer_staging_room(0, false, {}, false, false, true);
        co_op_switch_while_guests_check_content(1);
        co_op_switch_while_guests_check_content(7);
        mod_text_the_room_cannot_carry();
        viewer_staging_room(12000);
        viewer_staging_room(0, true);
        viewer_staging_room(0, false, std::chrono::milliseconds(4500));
        viewer_many_seat_launch(9);
        viewer_many_seat_launch(8);
        viewer_many_seat_launch(3, true);
        viewer_many_seat_launch(3, false, true);
        viewer_many_seat_launch(3, false, false, true);
        viewer_many_seat_launch(2, false, true, false, 3); // #8130 T2: a room for three starts with the two humans present
        viewer_many_seat_launch(3, false, true, false, 8); // #8130 T1: three humans claim rows of a room with a seat for every row of an eight faction campaign
        viewer_many_seat_launch(4, false, false, true);
        installed_observer_agreement();
        viewer::shutdown_lan_drains();
        std::cout << "galactic lobby contracts passed: gc7 codec and versioning, campaign list, staging refusals, two-peer and nine-seat rooms, skirmish bytes pinned\n";
        return 0;
    } catch (const std::exception& error) {
        viewer::shutdown_lan_drains();
        std::cerr << error.what() << '\n';
        return 1;
    }
}
