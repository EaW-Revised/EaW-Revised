#include "eawr/net/online_lobby_source.hpp"
#include "relay_directory_codec.hpp"
#include "menu_chat_poll.hpp"
#include <algorithm>
#include <stdexcept>
#include "eawr/core/stop_thread.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <map>
#include <thread>
#include <functional>

namespace eawr::net {
namespace {
using namespace presentation::ui;
using Clock = std::chrono::steady_clock;
// A retired source keeps its service alive until the bounded I/O call finishes.
// Joining is confined to this drain owner, never a frame or scene destructor.
class SourceDrains {
    struct State {
        std::mutex mutex;
        std::condition_variable condition;
        std::deque<std::function<void()>> work;
        bool stopping{};
    };
public:
    SourceDrains() : state_(std::make_shared<State>()), worker_([state = state_] {
        for (;;) {
            std::function<void()> work;
            { std::unique_lock lock(state->mutex);
              state->condition.wait(lock, [&] { return state->stopping || !state->work.empty(); });
              if (state->stopping) return;
              work = std::move(state->work.front()); state->work.pop_front(); }
            work();
        }
    }) {}
    ~SourceDrains() {
        { std::lock_guard lock(state_->mutex); state_->stopping = true; }
        state_->condition.notify_all();
        // The drain owns its state and retired sources. Process exit never waits
        // for a queued service call, and the detached worker never touches this.
        worker_.detach();
    }
    void retire(std::function<void()> work) {
        std::lock_guard lock(state_->mutex); state_->work.push_back(std::move(work)); state_->condition.notify_all();
    }
private:
    std::shared_ptr<State> state_;
    std::thread worker_;
};
SourceDrains& source_drains() { static SourceDrains drains; return drains; }

LobbyGame game_row(const OnlineRoomRow& row, const OnlineRoomMetadata* tags = nullptr) {
    LobbyGame game;
    game.name = row.metadata.name; game.map = row.metadata.map; game.game_type = row.metadata.mode;
    game.address = row.room; game.players = row.metadata.occupancy; game.max_players = row.metadata.capacity;
    game.passworded = row.passworded;
    game.version_matches = !tags || (row.metadata.build == tags->build && row.metadata.protocol == tags->protocol
        && row.metadata.content == tags->content && row.metadata.mod == tags->mod);
    game.player_names.push_back(row.metadata.host_name);
    return game;
}
LobbyGame running_row(const RunningGameRow& row, const OnlineRoomMetadata* tags = nullptr) {
    auto game = game_row({row.room, row.metadata, row.passworded}, tags);
    // A running row carries the campaign content ID. Compare it with the local campaign once loaded.
    game.version_matches = !tags || (row.metadata.build == tags->build && row.metadata.protocol == tags->protocol && row.metadata.mod == tags->mod);
    game.campaign_content = row.metadata.content;
    game.running = true; game.free_seats = row.free_seats; game.player_names.clear();
    return game;
}
std::vector<LobbyGame> all_games(const std::vector<LobbyGame>& open, const std::vector<LobbyGame>& running) {
    auto games = open; games.insert(games.end(), running.begin(), running.end()); return games;
}
}
struct OnlineLobbyGameSource::Impl {
    std::unique_ptr<OnlineLobbyService> service;
    OnlineRoomMetadata tags;
    mutable std::mutex mutex;
    std::condition_variable condition;
    LobbyPresence presence;
    std::string password;
    std::string bridge_invitation, bridge_owner;
    bool require_bridge{};
    bool presence_changed{}, changed{};
    struct Join { LobbyAttemptId attempt; std::string room, password, name; std::uint64_t generation{}; std::string build; };
    std::optional<Join> pending_join;
    std::atomic<std::uint64_t> generation{};
    std::optional<LobbyAttemptId> current_attempt;
    bool leave_requested{}, refresh_requested{};
    std::deque<std::string> sends;
    std::vector<LobbyGame> games;
    std::vector<LobbyGame> running; // hot join: started matches with a free seat
    std::map<std::string, std::string> room_builds;
    std::vector<LobbyPlayer> players;
    // Menu channel (#3758): the players in the online browser and the lines the player queued for it.
    std::vector<LobbyPlayer> menu_players;
    std::deque<std::string> menu_sends;
    OnlineMenuState menu{OnlineMenuState::idle};
    bool menu_visible{true}, menu_focused{};
    std::vector<LobbyChatMessage> incoming;
    std::vector<OnlineLobbyJoinCompletion> results;
    std::optional<core::Diagnostic> failure;
    std::vector<core::Diagnostic> notices;
    OnlineHostingState hosting{OnlineHostingState::idle};
    std::optional<OnlineHostedRoom> room_handle;
    std::string active_name;
    core::jthread worker;
    Impl(std::unique_ptr<OnlineLobbyService> s, OnlineRoomMetadata t, bool bridge) : service(std::move(s)), tags(std::move(t)), require_bridge(bridge) {}

    void error(const core::Diagnostic& value) {
        std::lock_guard lock(mutex); failure = value;
        if (notices.size() == 64) notices.erase(notices.begin());
        notices.push_back(value);
    }
    void success() { std::lock_guard lock(mutex); failure.reset(); }
    void state(OnlineHostingState value) { std::lock_guard lock(mutex); hosting = value; }
    void forget_room() { std::lock_guard lock(mutex); room_handle.reset(); }
    void run(core::stop_token stop) {
        std::optional<OnlineRoomPublication> publication;
        OnlineRoomMetadata hosted;
        bool admitted{}, wants_host{}, passworded{};
        std::string host_password;
        std::string invitation, invitation_owner;
        std::uint32_t chat_sequence{};
        // Menu channel state of this worker. menu_dead latches when the relay predates the channel (EAWR-NET-1521).
        bool menu_connected{}, menu_dead{};
        MenuChatPollSchedule menu_poll_schedule;
        std::string menu_name;
        std::uint32_t menu_after{}, menu_version{}, menu_seen{};
        auto menu_retry = std::chrono::seconds(5);
        auto next_menu_try = Clock::now(), next_menu_send = next_menu_try;
        auto next_list = Clock::now(), next_heartbeat = next_list, next_chat = next_list, next_publish = next_list;
        auto last_list = Clock::time_point{};
        // Running games. running_dead latches when the relay predates seat claims (EAWR-NET-1521).
        // Each page opens its own connection. Four one-page browsers behind one router used 48 of the
        // relay's 30 accepts per minute at 5 s. Leave headroom for joining and the host's probe.
        constexpr auto running_interval = std::chrono::seconds(15);
        bool running_dead{};
        auto running_expires = Clock::time_point{};
        auto next_running = next_list, last_running = Clock::time_point{};
        std::string cursor;
        std::vector<LobbyGame> page_games;
        std::map<std::string, std::string> page_builds;
        auto clear_admission = [&] {
            admitted = false; chat_sequence = 0;
            std::lock_guard lock(mutex); active_name.clear(); players.clear(); incoming.clear(); sends.clear(); changed = true;
        };
        // Applies a menu page: lines newer than the last one seen, then the roster.
        auto menu_apply = [&](const OnlineMenuPage& page) {
            std::lock_guard lock(mutex);
            for (const auto& line : page.lines) {
                if (line.sequence <= menu_seen) continue;
                if (incoming.size() == 200) incoming.erase(incoming.begin());
                incoming.push_back({LobbyChatScope::lobby, {}, line.name, line.text});
            }
            menu_seen = std::max(menu_seen, page.through); menu_after = page.through;
            if (page.roster_present) {
                menu_version = page.roster_version; menu_players.clear();
                for (const auto& member : page.members)
                    if (menu_players.size() < 1024) menu_players.push_back({member.id, member.name, 0, LobbyPlace::lobby, {}});
            }
            changed = true;
        };
        // Like the menu channel it never feeds error(): the list of open rooms does not depend on it.
        auto list_running = [&] {
            last_running = Clock::now();
            std::vector<LobbyGame> found; std::string after;
            for (unsigned page = 0; page < 4; ++page) { // of 50 each
                auto result = service->running(after);
                if (!result) {
                    running_dead = result.error().code == "EAWR-NET-1521";
                    next_running = Clock::now() + running_interval;
                    // Keep the last complete page set through one missed update. A successful empty reply clears it at once.
                    if (!running_dead && Clock::now() < running_expires) return;
                    std::lock_guard lock(mutex); if (!running.empty()) { running.clear(); changed = true; }
                    return;
                }
                for (const auto& row : result.value().games) found.push_back(running_row(row, &tags));
                after = result.value().next;
                if (after.empty()) break;
            }
            next_running = Clock::now() + running_interval;
            running_expires = next_running + running_interval;
            std::lock_guard lock(mutex); if (running != found) { running = std::move(found); changed = true; }
        };
        auto menu_drop = [&](OnlineMenuState state) {
            if (menu_connected) service->menu_leave();
            menu_connected = false; menu_name.clear();
            std::lock_guard lock(mutex); menu_players.clear(); menu_sends.clear(); menu = state; changed = true;
        };
        auto heartbeat = [&] {
            auto result = service->heartbeat(*publication, hosted);
            if (result) {
                admitted = true; success(); state(OnlineHostingState::hosted);
                std::lock_guard lock(mutex); active_name = hosted.name;
            } else {
                error(result.error());
                if (result.error().code == "EAWR-NET-1540" || result.error().code == "EAWR-NET-1541") {
                    publication.reset(); forget_room(); clear_admission(); state(OnlineHostingState::retrying); next_publish = Clock::now() + std::chrono::milliseconds(50);
                }
            }
            next_heartbeat = Clock::now() + std::chrono::seconds(10);
        };
        auto chat_error = [&](const core::Diagnostic& diagnostic) {
            error(diagnostic);
            if (diagnostic.code == "EAWR-NET-1541" || diagnostic.code == "EAWR-NET-1548") {
                const auto previous_sequence = chat_sequence;
                clear_admission();
                // Moderation may retain the seat until leave/disconnect. Release
                // that service membership before exposing an idle local source.
                auto released = service->leave(); if (!released) error(released.error()); else success();
                { std::lock_guard lock(mutex); current_attempt.reset(); }
                if (wants_host) {
                    if (publication) {
                        // The listing is still owned/published while its channel
                        // reattaches, so password edits remain locked.
                        state(OnlineHostingState::hosted); chat_sequence = previous_sequence;
                        next_heartbeat = Clock::now() + std::chrono::milliseconds(50);
                    } else { state(OnlineHostingState::retrying); next_publish = Clock::now() + std::chrono::milliseconds(50); }
                }
            }
        };
        while (!stop.stop_requested()) {
            std::optional<Join> join;
            std::optional<LobbyPresence> announced;
            std::string configured_password, text;
            bool leaving{}, refreshing{};
            {
                std::unique_lock lock(mutex);
                condition.wait_for(lock, std::chrono::milliseconds(50), [&] {
                    return stop.stop_requested() || presence_changed || pending_join || leave_requested || refresh_requested || !sends.empty();
                });
                if (stop.stop_requested()) break;
                if (presence_changed) { announced = presence; presence_changed = false; configured_password = password; invitation = bridge_invitation; invitation_owner = bridge_owner; }
                if (pending_join) { join = std::move(pending_join); pending_join.reset(); }
                leaving = leave_requested; leave_requested = false;
                refreshing = refresh_requested; refresh_requested = false;
                if (!sends.empty()) { text = std::move(sends.front()); sends.pop_front(); }
            }
            if (leaving || (announced && announced->place == LobbyPlace::lobby)) {
                if (publication) { auto result = service->remove(*publication); if (!result) error(result.error()); else success(); publication.reset(); forget_room(); }
                else if (admitted) { auto result = service->leave(); if (!result) error(result.error()); else success(); }
                wants_host = false; clear_admission(); state(OnlineHostingState::idle);
                invitation.clear(); invitation_owner.clear();
            }
            if (announced && announced->place == LobbyPlace::hosting) {
                wants_host = true; passworded = announced->passworded; host_password = std::move(configured_password);
                hosted = tags; hosted.name = relay::clean_text(announced->game, 24); hosted.host_name = relay::clean_text(announced->name, 20);
                hosted.mode = announced->game_type; hosted.map = announced->map;
                hosted.capacity = announced->max_players; hosted.starting = announced->locked;
                if (publication) heartbeat(); else { next_publish = Clock::now(); state(OnlineHostingState::publishing); }
            }
            if (wants_host && !publication && (!require_bridge || !invitation.empty()) && Clock::now() >= next_publish) {
                state(OnlineHostingState::publishing);
                auto result = passworded && host_password.empty()
                    ? core::Result<OnlineRoomPublication>::failure(relay::error(1540, "A private room needs a password"))
                    : service->publish_bridge(hosted, passworded ? host_password : std::string{}, invitation, invitation_owner);
                if (!result) {
                    error(result.error()); state(OnlineHostingState::retrying); next_publish = Clock::now() + std::chrono::seconds(5);
                } else {
                    publication = std::move(result).value(); admitted = true; chat_sequence = 0;
                    next_heartbeat = Clock::now() + std::chrono::seconds(10); success(); state(OnlineHostingState::hosted);
                    std::lock_guard lock(mutex); active_name = hosted.name;
                    // The match opens the room's signalling scope with these; the worker keeps the directory connection.
                    room_handle = OnlineHostedRoom{*publication, service->principal()};
                }
            }
            // The menu channel runs while the player is in the online browser: named, and no room joined, hosted or being joined.
            // It never feeds error() or the notices: a relay without it only changes the state, and the room list is unaffected.
            if (!menu_dead) {
                std::string want;
                bool focused{};
                { std::lock_guard lock(mutex);
                  focused = menu_visible && menu_focused;
                  if (menu_visible && presence.place == LobbyPlace::lobby && !current_attempt && !leave_requested) want = relay::clean_text(presence.name, 20); }
                menu_poll_schedule.set_focused(focused, Clock::now());
                if (admitted || publication || wants_host || join) want.clear();
                if (want.empty() || want != menu_name) { if (menu_connected || !menu_name.empty()) menu_drop(OnlineMenuState::idle); }
                const auto menu_now = Clock::now();
                if (!want.empty() && !menu_connected && menu_now >= next_menu_try) {
                    { std::lock_guard lock(mutex); menu = OnlineMenuState::connecting; }
                    auto result = service->menu_enter(want);
                    if (result) {
                        menu_connected = true; menu_name = want; menu_retry = std::chrono::seconds(5);
                        // #5358: the reply carries the service's recent lines, said while this player was not connected (a restarted
                        // service counts from the start again). Only what is said from here on is shown.
                        menu_seen = result.value().through;
                        menu_apply(result.value());
                        std::lock_guard lock(mutex); menu = OnlineMenuState::active;
                        menu_poll_schedule.received(Clock::now());
                    } else if (result.error().code == "EAWR-NET-1521") {
                        menu_dead = true; std::lock_guard lock(mutex); menu = OnlineMenuState::unavailable; changed = true;
                    } else {
                        next_menu_try = Clock::now() + menu_retry; menu_retry = std::min(menu_retry * 2, std::chrono::seconds(60));
                    }
                }
                if (menu_connected) {
                    std::string say;
                    { std::lock_guard lock(mutex);
                      if (!menu_sends.empty() && menu_now >= next_menu_send) { say = std::move(menu_sends.front()); menu_sends.pop_front(); } }
                    bool lost = false;
                    if (!say.empty()) {
                        // The relay spaces a player's lines one second apart; ours go out a little wider than that.
                        next_menu_send = Clock::now() + MenuChatPollSchedule::send_interval;
                        auto sent = service->menu_say(say);
                        if (!sent && sent.error().code != "EAWR-NET-1551" && sent.error().code != "EAWR-NET-1540") lost = true;
                    }
                    if (!lost && menu_poll_schedule.due(Clock::now(), !say.empty())) {
                        auto page = service->menu_poll(menu_after, menu_version);
                        if (page) { menu_apply(page.value()); menu_poll_schedule.received(Clock::now()); }
                        else lost = true;
                    }
                    if (lost) { menu_drop(OnlineMenuState::connecting); next_menu_try = Clock::now() + std::chrono::seconds(3); }
                }
            }
            if (join && join->generation == generation.load()) {
                auto result = service->join(join->room, join->password, join->name);
                if (join->generation != generation.load()) {
                    if (result) { auto released = service->leave(); if (!released) error(released.error()); else success(); }
                } else {
                    if (result) success(); else error(result.error());
                    std::lock_guard lock(mutex);
                    if (join->generation == generation.load()) {
                        OnlineLobbyJoinCompletion completion; completion.attempt = join->attempt;
                        if (result) {
                            completion.admission = std::move(result).value(); admitted = true; chat_sequence = 0;
                            completion.admission->build_identity = join->build;
                            const auto row = std::find_if(games.begin(), games.end(), [&](const auto& game) { return game.address == join->room; });
                            active_name = row == games.end() ? "Online game" : row->name;
                        } else { completion.refusal = result.error(); current_attempt.reset(); }
                        if (results.size() == 64) results.erase(results.begin());
                        results.push_back(std::move(completion));
                    } else if (result) { admitted = true; leave_requested = true; }
                }
            }
            if (!text.empty() && admitted) {
                auto result = service->send_chat(std::move(text)); if (!result) chat_error(result.error()); else success();
            }
            // A refresh never lists inside the directory's one-second spacing; it keeps the current rooms meanwhile.
            if (refreshing) { next_list = std::max(Clock::now(), last_list + std::chrono::seconds(1)); cursor.clear(); page_games.clear(); page_builds.clear();
                next_running = std::max(Clock::now(), last_running + std::chrono::seconds(1)); }
            const auto now = Clock::now();
            if (publication && now >= next_heartbeat) heartbeat();
            if (now >= next_list) {
                last_list = Clock::now();
                auto result = service->list(cursor);
                if (!result && result.error().code == "EAWR-NET-1542") {
                    // Too soon after the last list: keep the rooms on show and ask again after the spacing.
                    cursor.clear(); page_games.clear(); page_builds.clear();
                } else if (!result) {
                    error(result.error()); cursor.clear(); page_games.clear(); page_builds.clear();
                    std::lock_guard lock(mutex); games.clear(); room_builds.clear(); changed = true;
                } else {
                    success();
                    for (const auto& row : result.value().rooms) if (page_games.size() < 2048) {
                        page_games.push_back(game_row(row, &tags)); page_builds[row.room] = row.metadata.build;
                    }
                    cursor = result.value().next;
                    if (cursor.empty() || page_games.size() >= 2048) {
                        std::lock_guard lock(mutex); games = std::move(page_games); room_builds = std::move(page_builds);
                        page_games.clear(); page_builds.clear(); cursor.clear(); changed = true;
                    }
                }
                next_list = Clock::now() + std::chrono::seconds(1);
            }
            if (!running_dead && !publication && !admitted && !wants_host && now >= next_running) {
                bool browsing{};
                { std::lock_guard lock(mutex); browsing = menu_visible && presence.place == LobbyPlace::lobby && !current_attempt; }
                if (browsing) list_running();
            }
            if (admitted && now >= next_chat) {
                auto result = service->chat(chat_sequence);
                if (!result) chat_error(result.error());
                else {
                    success(); chat_sequence = result.value().through;
                    std::lock_guard lock(mutex); players.clear();
                    for (const auto& member : result.value().members)
                        players.push_back({member.seat, member.name, 0, member.seat == 1 ? LobbyPlace::hosting : LobbyPlace::joining, active_name});
                    for (const auto& line : result.value().lines) {
                        if (incoming.size() == 200) incoming.erase(incoming.begin());
                        incoming.push_back({LobbyChatScope::game, active_name, line.name, line.text});
                    }
                    changed = true;
                }
                next_chat = Clock::now() + std::chrono::seconds(2);
            }
        }
        if (publication) (void)service->remove(*publication);
        else if (admitted) (void)service->leave();
        service->menu_leave();
        forget_room();
    }

};
OnlineLobbyGameSource::OnlineLobbyGameSource(std::unique_ptr<OnlineLobbyService> service, OnlineRoomMetadata tags, bool require_bridge)
    : impl_(std::make_unique<Impl>(std::move(service), std::move(tags), require_bridge)) {
    if (!impl_->service) throw std::invalid_argument("Online lobby source needs a service");
    impl_->worker = core::jthread([state = impl_.get()](core::stop_token stop) { state->run(stop); });
}
OnlineLobbyGameSource::~OnlineLobbyGameSource() {
    impl_->worker.request_stop(); impl_->condition.notify_all();
    auto retired = std::shared_ptr<Impl>(std::move(impl_));
    source_drains().retire([retired] { if (retired->worker.joinable()) retired->worker.join(); });
}
void OnlineLobbyGameSource::set_bridge_invitation(std::string invitation, std::string ownership) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->bridge_invitation == invitation && impl_->bridge_owner == ownership) return;
    impl_->bridge_invitation = std::move(invitation); impl_->bridge_owner = std::move(ownership); impl_->presence_changed = true; impl_->condition.notify_all();
}
bool OnlineLobbyGameSource::set_host_password(std::string password) {
    std::lock_guard lock(impl_->mutex);
    const bool locked = impl_->hosting == OnlineHostingState::hosted || impl_->hosting == OnlineHostingState::publishing;
    if (locked || password.size() > 128) {
        const auto diagnostic = relay::error(locked ? 1554 : 1540, locked ? "Room password cannot change while published or publishing" : "Room password exceeds the service limit");
        impl_->failure = diagnostic;
        if (impl_->notices.size() == 64) impl_->notices.erase(impl_->notices.begin());
        impl_->notices.push_back(diagnostic); return false;
    }
    impl_->password = std::move(password); impl_->failure.reset();
    if (impl_->presence.place == LobbyPlace::hosting) { impl_->presence_changed = true; impl_->condition.notify_all(); }
    return true;
}
void OnlineLobbyGameSource::refresh() {
    std::lock_guard lock(impl_->mutex); impl_->refresh_requested = true; impl_->condition.notify_all();
}
void OnlineLobbyGameSource::announce(const LobbyPresence& presence) {
    std::lock_guard lock(impl_->mutex);
    if (presence.place == LobbyPlace::lobby && impl_->current_attempt) {
        ++impl_->generation; impl_->current_attempt.reset(); impl_->pending_join.reset(); impl_->results.clear();
        impl_->leave_requested = true; impl_->condition.notify_all();
    }
    if (presence == impl_->presence) return;
    impl_->presence = presence; impl_->presence_changed = true; impl_->condition.notify_all();
}
void OnlineLobbyGameSource::begin_join(LobbyAttemptId attempt, std::string room, std::string password, std::string name) {
    std::lock_guard lock(impl_->mutex);
    if (attempt.source != LobbySourceKind::online || password.size() > 128 || !relay::code_valid(room) || name.size() > 256 || relay::clean_text(name, 20).empty()) {
        const auto diagnostic = relay::error(1540, "Invalid online join request"); impl_->failure = diagnostic;
        if (impl_->results.size() == 64) impl_->results.erase(impl_->results.begin());
        impl_->results.push_back({attempt, {}, diagnostic}); return;
    }
    if (impl_->current_attempt) {
        if (impl_->results.size() == 64) impl_->results.erase(impl_->results.begin());
        impl_->results.push_back({attempt, {}, relay::error(1543, "An online join is already active")}); return;
    }
    const auto row = impl_->room_builds.find(room);
    const auto build = row == impl_->room_builds.end() ? std::string{} : row->second;
    if (!build.empty()) if (auto compatible = validate_online_build(build, impl_->tags.build); !compatible) {
        impl_->failure = compatible.error();
        if (impl_->results.size() == 64) impl_->results.erase(impl_->results.begin());
        impl_->results.push_back({attempt, {}, compatible.error()}); return;
    }
    impl_->current_attempt = attempt;
    impl_->pending_join = Impl::Join{attempt, std::move(room), std::move(password), std::move(name), ++impl_->generation, build};
    impl_->condition.notify_all();
}
void OnlineLobbyGameSource::cancel(LobbyAttemptId attempt) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->current_attempt != attempt) return;
    ++impl_->generation; impl_->current_attempt.reset(); impl_->pending_join.reset(); impl_->leave_requested = true;
    std::erase_if(impl_->results, [&](const auto& result) { return result.attempt == attempt; });
    impl_->condition.notify_all();
}
std::vector<OnlineLobbyJoinCompletion> OnlineLobbyGameSource::take_join_results() {
    std::lock_guard lock(impl_->mutex); auto results = std::move(impl_->results); impl_->results.clear();
    return results;
}
std::optional<core::Diagnostic> OnlineLobbyGameSource::last_error() const { std::lock_guard lock(impl_->mutex); return impl_->failure; }
OnlineHostingState OnlineLobbyGameSource::hosting_state() const { std::lock_guard lock(impl_->mutex); return impl_->hosting; }
void OnlineLobbyGameSource::close() {
    impl_->worker.request_stop(); impl_->condition.notify_all();
    if (impl_->worker.joinable()) impl_->worker.join();
}
std::optional<OnlineHostedRoom> OnlineLobbyGameSource::hosted_room() const { std::lock_guard lock(impl_->mutex); return impl_->room_handle; }
std::vector<core::Diagnostic> OnlineLobbyGameSource::take_notices() { std::lock_guard lock(impl_->mutex); auto result = std::move(impl_->notices); impl_->notices.clear(); return result; }
void OnlineLobbyGameSource::send_chat(LobbyChatScope scope, const std::string& game, const std::string&, const std::string& text) {
    std::lock_guard lock(impl_->mutex);
    if (scope == LobbyChatScope::lobby) {
        // Menu chat: only while the channel is active. An over-long line or a full queue is dropped here, never sent.
        const auto clean = relay::clean_text(text, 128);
        if (impl_->menu != OnlineMenuState::active || clean.empty() || text.size() > 128 || impl_->menu_sends.size() >= 16) return;
        impl_->menu_sends.push_back(clean); impl_->condition.notify_all(); return;
    }
    if (scope != LobbyChatScope::game || game != impl_->active_name || text.empty()) return;
    if (text.size() > 128 || impl_->sends.size() == 64) {
        // A refused line is a notice for the chat window, not a failure of the room list.
        if (impl_->notices.size() == 64) impl_->notices.erase(impl_->notices.begin());
        impl_->notices.push_back(relay::error(1549, "Room chat queue is full or text exceeds the limit"));
        return;
    }
    impl_->sends.push_back(text); impl_->condition.notify_all();
}
bool OnlineLobbyGameSource::pump() { std::lock_guard lock(impl_->mutex); const bool changed = impl_->changed; impl_->changed = false; return changed; }
std::vector<LobbyGame> OnlineLobbyGameSource::games() const { std::lock_guard lock(impl_->mutex); return all_games(impl_->games, impl_->running); }
void OnlineLobbyGameSource::set_menu_visible(bool visible) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->menu_visible != visible) { impl_->menu_visible = visible; impl_->condition.notify_all(); }
}
void OnlineLobbyGameSource::set_menu_focused(bool focused) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->menu_focused != focused) { impl_->menu_focused = focused; impl_->condition.notify_all(); }
}
OnlineMenuState OnlineLobbyGameSource::menu_state() const { std::lock_guard lock(impl_->mutex); return impl_->menu; }
std::vector<LobbyPlayer> OnlineLobbyGameSource::players() const {
    std::lock_guard lock(impl_->mutex);
    // The room's members once a room is joined or hosted; before that the players of the menu channel.
    return impl_->players.empty() ? impl_->menu_players : impl_->players;
}
std::vector<LobbyPlayer> OnlineLobbyGameSource::joining(const std::string& game) const {
    auto players = this->players(); std::erase_if(players, [&](const auto& p) { return p.place != LobbyPlace::joining || p.game != game; }); return players;
}
std::vector<LobbyChatMessage> OnlineLobbyGameSource::take_chat() { std::lock_guard lock(impl_->mutex); auto lines = std::move(impl_->incoming); impl_->incoming.clear(); return lines; }
void FixedOnlineLobbySource::set_rooms(std::vector<OnlineRoomRow> rows) {
    rows_ = rows;
    games_.clear(); for (const auto& row : rows) if (games_.size() < 2048 && !row.metadata.starting && !row.metadata.closed) games_.push_back(game_row(row)); changed_ = true;
}
void FixedOnlineLobbySource::set_running(const std::vector<RunningGameRow>& rows) {
    running_.clear(); for (const auto& row : rows) running_.push_back(running_row(row)); changed_ = true;
}
std::vector<LobbyGame> FixedOnlineLobbySource::games() const { return listing_failed_ ? std::vector<LobbyGame>{} : all_games(games_, running_); }
void FixedOnlineLobbySource::set_members(std::string game, std::vector<OnlineRoomMember> members) {
    players_.clear(); for (const auto& member : members) if (players_.size() < 64)
        players_.push_back({member.seat, relay::clean_text(member.name, 20), 0, member.seat == 1 ? LobbyPlace::hosting : LobbyPlace::joining, game});
    changed_ = true;
}
void FixedOnlineLobbySource::queue_chat(LobbyChatMessage message) {
    if (incoming_.size() == 200) incoming_.erase(incoming_.begin());
    message.name = relay::clean_text(message.name, 20); message.text = relay::clean_text(message.text, 128); incoming_.push_back(std::move(message));
}
void FixedOnlineLobbySource::set_room_password(const std::string& room, std::string password) {
    std::erase_if(passwords_, [&](const auto& entry) { return entry.first == room; });
    passwords_.emplace_back(room, std::move(password));
}
void FixedOnlineLobbySource::announce(const LobbyPresence& p) {
    presence_ = p;
    hosting_ = p.place == LobbyPlace::hosting ? OnlineHostingState::hosted : OnlineHostingState::idle;
}
void FixedOnlineLobbySource::begin_join(LobbyAttemptId attempt, std::string room, std::string password, std::string name) {
    OnlineLobbyJoinCompletion completion; completion.attempt = attempt;
    const auto row = std::find_if(rows_.begin(), rows_.end(), [&](const auto& r) { return r.room == room; });
    const auto expected = std::find_if(passwords_.begin(), passwords_.end(), [&](const auto& e) { return e.first == room; });
    if (attempt.source != LobbySourceKind::online || relay::clean_text(name, 20).empty()) completion.refusal = relay::error(1540, "Invalid online join request");
    else if (row == rows_.end() || row->metadata.starting || row->metadata.closed) completion.refusal = relay::error(1544, "Room is not available");
    else if (row->metadata.occupancy >= row->metadata.capacity) completion.refusal = relay::error(1545, "Room is full");
    else if (row->passworded && wrong_attempts_ >= 3) completion.refusal = relay::error(1547, "Password attempts are cooling down");
    else if (row->passworded && (expected == passwords_.end() || expected->second != password)) {
        ++wrong_attempts_;
        completion.refusal = relay::error(wrong_attempts_ >= 3 ? 1547 : 1546, "Password was not accepted");
    } else { wrong_attempts_ = 0; completion.admission = OnlineRoomAdmission{room, 2}; }
    if (completion.refusal) {
        if (notices_.size() == 64) notices_.erase(notices_.begin());
        notices_.push_back(*completion.refusal);
    }
    results_.push_back(std::move(completion)); changed_ = true;
}
void FixedOnlineLobbySource::cancel(LobbyAttemptId attempt) {
    std::erase_if(results_, [&](const auto& result) { return result.attempt == attempt; });
}
std::vector<OnlineLobbyJoinCompletion> FixedOnlineLobbySource::take_join_results() { return std::exchange(results_, {}); }
std::optional<core::Diagnostic> FixedOnlineLobbySource::last_error() const {
    if (listing_failed_) return relay::error(1552, "Room list is unavailable");
    return std::nullopt;
}
void FixedOnlineLobbySource::send_chat(LobbyChatScope scope, const std::string& game, const std::string& name, const std::string& text) {
    if (scope == LobbyChatScope::lobby && menu_ != OnlineMenuState::active) return;
    if (scope != LobbyChatScope::game && scope != LobbyChatScope::lobby) return;
    if (sent_.size() == 200) sent_.erase(sent_.begin());
    sent_.push_back({scope, game, relay::clean_text(name, 20), relay::clean_text(text, 128)});
}
void FixedOnlineLobbySource::set_menu_players(std::vector<std::string> names) {
    menu_players_.clear();
    std::uint64_t id = 0;
    for (const auto& name : names) if (menu_players_.size() < 1024) menu_players_.push_back({++id, relay::clean_text(name, 20), 0, LobbyPlace::lobby, {}});
    changed_ = true;
}
std::vector<LobbyPlayer> FixedOnlineLobbySource::joining(const std::string& game) const {
    auto result = players_; std::erase_if(result, [&](const auto& p) { return p.place != LobbyPlace::joining || p.game != game; }); return result;
}
std::vector<LobbyChatMessage> FixedOnlineLobbySource::take_chat() { auto result = std::move(incoming_); incoming_.clear(); return result; }
} // namespace eawr::net
