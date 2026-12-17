#pragma once

// The in-game multiplayer chat window (#9181, docs/ui/mp-chat-window.md): the retail authored chat dialog
// (IDD_INGAME_CHAT_DIALOG, built from the effective guidialogs.rc / GUIDialogs.xml through the dialog catalogue) and the
// message window (the retail code numbers, shipped as Data/XML/RevisedMpChat.xml). One CanvasLayer under the scene root,
// made by whichever mode starts a LAN or online match (ensure), alive while the match's chat hub is. It reads the hub
// the driver publishes (net::ActiveMatchChat) and writes only to it: no simulation order, no pause, no log, no file.
//
// Input. ViewerHost::_input offers every key press to handle_key() before the world: Enter (the player's INITIATE_CHAT
// binding in the key map) opens the box in the galaxy and in space and land battles alike; while it is open Enter sends,
// Tab ticks the team-only box, Escape closes, and every other key goes to the edit line. The box takes keyboard focus, so
// the input policy (UI-07) keeps typed keys from the world, and a console key typed in the box is text, never the console.

#include "eawr/net/match_chat_hub.hpp"
#include "eawr/presentation/ui/match_chat_window.hpp"
#include "eawr/vfs/vfs_fwd.hpp"
#include "interface_switch.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/variant/dictionary.hpp>

#include <memory>
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

class EawrMatchChat final : public godot::CanvasLayer {
    GDCLASS(EawrMatchChat, godot::CanvasLayer)

public:
    // Under the message boxes (100) and the console (1100), over the HUDs.
    static constexpr int layer_index = 90;

    EawrMatchChat();
    ~EawrMatchChat() override;

    // A mode that starts an MP match calls this once (cheap; nothing is built until the match's hub exists). `files` is
    // the match's content filesystem, held until the chat ends. A second call while one is alive only refreshes the hold.
    static void ensure(std::shared_ptr<const vfs::Vfs> files, std::string font_cache_utf8);
    [[nodiscard]] static EawrMatchChat* active() noexcept;
    using SeatColour = std::optional<std::array<std::uint8_t, 3>>;
    void set_seat_colours(std::vector<SeatColour> colours);
    // The picture harness (`--eawr-match-chat`, ui_gallery_chat.cpp): a presenter under `parent` over a borrowed
    // filesystem that outlives it, for the hub the harness publishes. It is never freed by the idle rule.
    [[nodiscard]] static EawrMatchChat* make_for_harness(godot::Node& parent, const vfs::Vfs& files, std::string font_cache_utf8);
    void harness_set_text(const std::string& text);
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    [[nodiscard]] bool ready() const noexcept;

    // ViewerHost::_input: true when the chat took the key (the host then marks the event handled).
    [[nodiscard]] bool handle_key(const godot::InputEventKey& event);
    [[nodiscard]] bool typing() const noexcept;
    // The window and the box follow the process-wide interface switch.
    void set_interface_hidden(bool hidden);
    // Test/report: state as JSON (rows, typing, team-only, build failure).
    [[nodiscard]] std::string report_json() const;
    // Scripted use (tests and the picture harness): the box as if the player typed `text` and pressed Enter.
    void type_and_send(const std::string& text, bool team_only);
    // The harness' stand-in for a mouse click on the team-only check box (the box flips and emits, as a click does).
    void harness_click_team();

    void _process(double delta) override;

protected:
    static void _bind_methods();
    bool test_setup(godot::String game_root, godot::String layer_root, godot::String font_cache);
    bool test_press_interface();
    godot::Dictionary test_state() const;
    void test_set_text(godot::String text);

private:
    struct Resources;
    bool build_resources();
    void drop_resources();
    void rebuild_layout();
    void refresh_rows();
    void avoid_top_bar();
    void open_box();
    void close_box();
    void send_box();
    void refresh_hub();

    std::shared_ptr<const vfs::Vfs> files_;
    const vfs::Vfs* vfs_{}; // files_ or, for the harness, a borrowed filesystem
    bool harness_{};
    bool test_fixture_{};
    std::string font_cache_; // UTF-8; empty finds the default cache
    std::unique_ptr<Resources> resources_;
    std::shared_ptr<net::MatchChatHub> hub_;
    std::vector<SeatColour> seat_colours_;
    std::uint64_t seen_revision_{};
    bool seen_hub_{}, failed_{}, hidden_{};
    struct Follower final : InterfaceFollower {
        explicit Follower(EawrMatchChat& chat) : chat_(chat) {}
        void follow_interface(bool hidden) override { chat_.set_interface_hidden(hidden); }
        EawrMatchChat& chat_;
    } follower_{*this};
    InterfaceSwitch::Subscription interface_follow_;
    std::string failure_;
    std::uint64_t idle_after_end_ms_{};
};

} // namespace eawr::presentation::godot_backend
