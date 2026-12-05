#include "ui_gallery_internal.hpp"

#include "match_chat_overlay.hpp"
#include "viewer_path.hpp"

#include "eawr/net/match_chat_hub.hpp"

#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/time.hpp>

// `--eawr-match-chat <idle|all|team|refused|spectator>` (#9181): the real chat presenter (the authored dialog, the
// message window, the key routing through ViewerHost::_input) over a harness hub, for the four-state pictures. No match
// is running: the hub is a host with a bare transport, and the other seats' lines arrive as the request frames a guest
// would send, so the stamping, the display filter and the rate cap are the production code. Enter and Tab are real key
// events through Godot's input dispatch. Nothing here is a second chat implementation.
namespace eawr::presentation::godot_backend {
namespace {

// A transport with no peers behind it: sends succeed and go nowhere, nothing ever arrives.
class BareTransport final : public net::MessageTransport {
public:
    BareTransport(net::PeerIndex self, std::uint32_t peers) : self_(self), peers_(peers) {}
    core::Result<void> send(net::PeerIndex, std::span<const std::uint8_t>) override { return core::Result<void>::success(); }
    std::optional<net::Received> poll() override { return std::nullopt; }
    net::LinkState link(net::PeerIndex) const override { return net::LinkState::open; }
    net::PeerIndex self() const override { return self_; }
    std::uint32_t peer_count() const override { return peers_; }
private:
    net::PeerIndex self_;
    std::uint32_t peers_;
};

struct ChatHarness final {
    BareTransport transport{0, 4};
    std::shared_ptr<net::MatchChatHub> hub;
    EawrMatchChat* chat{};
    int step{};
    int wait{};
    std::uint64_t clock_ms{};
    std::uint64_t last_ticks{};
    std::vector<std::string> notes;
};
ChatHarness* g_harness = nullptr;

net::ChatAllianceTable teams() {
    net::ChatAllianceTable table(4);
    for (net::PeerIndex a = 0; a < 4; ++a) for (net::PeerIndex b = 0; b < 4; ++b) table.set(a, b, a / 2 == b / 2);
    return table;
}

void request(ChatHarness& harness, net::PeerIndex from, net::ChatChannel channel, const std::string& text) {
    std::vector<std::uint8_t> frame{net::match_chat_request_kind, static_cast<std::uint8_t>(channel),
        static_cast<std::uint8_t>(text.size() & 0xFFU), static_cast<std::uint8_t>(text.size() >> 8U)};
    frame.insert(frame.end(), text.begin(), text.end());
    harness.hub->receive_frame(net::Received{from, std::move(frame)});
    harness.hub->pump(harness.clock_ms);
}

void press(Key code) {
    for (const bool down : {true, false}) {
        Ref<InputEventKey> event;
        event.instantiate();
        event->set_keycode(code);
        event->set_physical_keycode(code);
        event->set_pressed(down);
        Input::get_singleton()->parse_input_event(event);
    }
}

} // namespace

void UiGalleryMode::State::build_chat_page(Node3D& parent) {
    const std::string& variant = options.match_chat;
    if (variant != "idle" && variant != "all" && variant != "team" && variant != "refused" && variant != "spectator") {
        failure = "--eawr-match-chat must be idle, all, team, refused or spectator";
        return;
    }
    auto harness = std::make_unique<ChatHarness>();
    const bool spectator = variant == "spectator";
    net::MatchChatHub::Options hub_options;
    hub_options.self = 0;
    hub_options.host = 0;
    hub_options.roles.assign(4, net::ChatRole::player);
    if (spectator) { hub_options.roles[0] = net::ChatRole::bystander; hub_options.roles[3] = net::ChatRole::bystander; }
    hub_options.seats = {{"Anna", 0}, {"Bo", 1}, {"Cy", 2}, {"Dax", 3}};
    harness->hub = std::make_shared<net::MatchChatHub>(std::move(hub_options));
    harness->hub->set_alliance(teams());
    harness->hub->attach(harness->transport, 0);
    net::ActiveMatchChat::publish(harness->hub);
    harness->chat = EawrMatchChat::make_for_harness(parent, *filesystem, ViewerPath::utf8(options.font_cache));
    // Synthetic seat colours for the picture harness; live matches supply their own roster colours.
    harness->chat->set_seat_colours({std::array<std::uint8_t, 3>{220, 220, 220},
        std::array<std::uint8_t, 3>{240, 80, 80}, std::array<std::uint8_t, 3>{80, 160, 240},
        std::array<std::uint8_t, 3>{220, 190, 80}});
    // The lines of a few seconds of play: an ally, an enemy, a team line, an enemy team line (hidden from this seat).
    request(*harness, 1, net::ChatChannel::all, "Form up on the Corellian cruiser");
    request(*harness, 2, net::ChatChannel::all, "You will not hold that sector");
    request(*harness, 1, net::ChatChannel::allies, "Hit their shipyard first");
    request(*harness, 2, net::ChatChannel::allies, "Fall back to the repair dock");
    request(*harness, 3, net::ChatChannel::all, spectator ? "Good luck, everyone" : "Two fighters on your left");
    g_harness = harness.release();
}

bool UiGalleryMode::State::run_chat_script() {
    ChatHarness& harness = *g_harness;
    const auto ticks = Time::get_singleton()->get_ticks_msec();
    harness.clock_ms += harness.last_ticks == 0 ? 16 : ticks - harness.last_ticks;
    harness.last_ticks = ticks;
    harness.hub->pump(harness.clock_ms); // the driver's per-frame pump
    if (harness.wait > 0) { --harness.wait; return false; }
    const std::string& variant = options.match_chat;
    EawrMatchChat* chat = harness.chat;
    switch (harness.step++) {
    case 0:
        if (!chat->ready()) { --harness.step; harness.wait = 2; if (!chat->failure().empty()) failure = chat->failure(); return false; }
        harness.wait = 6;
        return false;
    case 1:
        if (variant == "idle") { harness.wait = 6; return false; }
        if (variant == "refused") {
            for (int i = 0; i < 5; ++i) chat->type_and_send("spam " + std::to_string(i), false);
            harness.wait = 8;
            return false;
        }
        press(KEY_ENTER); // the real key through ViewerHost::_input, the key map's INITIATE_CHAT
        harness.wait = 6;
        return false;
    case 2:
        if (variant == "all" || variant == "team" || variant == "spectator") {
            if (!chat->typing()) { failure = "Enter did not open the chat box"; return true; }
            chat->harness_set_text(variant == "spectator" ? "Good luck, both of you" : "Pushing the left flank now");
            // Mouse and keyboard share one state: a click ticks the box, the first Tab clears it, the second Tab ticks it again.
            if (variant == "team") { chat->harness_click_team(); press(KEY_TAB); }
            harness.wait = 6;
        }
        return false;
    case 3:
        if (variant == "team") press(KEY_TAB);
        harness.wait = 6;
        return false;
    case 4:
        if (!capture()) return true;
        chat_report = chat->report_json();
        if (variant == "team" && (chat_report.find("\"team_only\": true") == std::string::npos || chat_report.find("\"team_box\": true") == std::string::npos))
            failure = "click, Tab, Tab did not leave the team-only box ticked in both the box and the input";
        if (variant == "refused" && chat_report.find("\"notice\": true") == std::string::npos) failure = "the rate cap showed no notice";
        if (variant == "spectator" && chat_report.find("\"spectator\": true") == std::string::npos) failure = "the spectator's box has a team-only choice";
        return true;
    default:
        return true;
    }
}

} // namespace eawr::presentation::godot_backend
