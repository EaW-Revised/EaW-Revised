#pragma once

// #2927: FoC's options dialogs as one screen (docs/ui/ui-settings.md). The hub (the main
// menu's or the in-game menu's options list) and its audio, video, advanced video, gameplay,
// keyboard and network pages are the retail dialogs built from the dialog resources through the
// kit's dialog builder, with the retail Accept / Cancel / Defaults / Apply meanings (ST-A3,
// ST-V5, ST-G3). The screen edits a draft of the settings record and commits it to the
// SettingsStore on Accept; an option this build cannot honour shows disabled, with its reason
// as a tooltip (ST-O1).
//
// Reuse: the main menu and the in-game menu create one screen, call build() once with the
// content they already mounted, then show(parent). The screen emits `closed` when the hub's
// Back (or Esc on the hub) is pressed and removes itself from the tree. It is a modal layer:
// while it is shown, no key or pointer event reaches the world (UI-I1).

#include "settings_store.hpp"

#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/retail_import.hpp"
#include "eawr/presentation/ui/settings.hpp"
#include "eawr/vfs/vfs.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::ui { struct SavedGameRequest; }
namespace eawr::presentation::godot_backend {

class EawrOptionsScreen final : public godot::CanvasLayer {
    GDCLASS(EawrOptionsScreen, godot::CanvasLayer)

public:
    // Which menu opened the screen: it picks the hub (ST-H1).
    enum class Context : std::uint8_t { main_menu, in_game };
    // `game_menu` is the in-game menu itself (IDD_GAME_OPTIONS_DIALOG, in_game context only): Options opens
    // the hub, whose Back returns here; Resume closes the screen; Quit Game asks first, then closes it with
    // quit_requested() set.
    // `save_game` is the game menu's Save page (IDD_SAVE_GAME_DIALOG, #3989), open only when Options::save_game is set.
    enum class Page : std::uint8_t { hub, audio, video, performance, tweaks, advanced_video, gameplay, keyboard, network, game_menu,
                                     save_game };

    struct Options final {
        // The content the caller already mounted (its VFS); otherwise the roots below are mounted
        // as the UI gallery does (mod over expansion over base).
        std::shared_ptr<const vfs::Vfs> filesystem;
        std::filesystem::path game_root;
        std::filesystem::path mod_root;
        // Empty: --eawr-font-cache, else EAWR_FONT_CACHE, else the checkout's out/fonts.
        std::filesystem::path font_cache;
        presentation::ui::LayoutRules rules{presentation::ui::LayoutRules::aspect_correct};
        Context context{Context::main_menu};
        // The file the settings persist in; empty is the user data folder's.
        std::filesystem::path settings_file;
        // False in a capture run, whose window is pinned: the window's mode and size are saved
        // but not applied.
        bool apply_window{true};
        std::function<void(presentation::ui::PlayerSettings&)> campaign_rules;
        bool multiplayer{}; // #5130 contextual hover-name default.
        // #3989: the game menu's Save, for a battle that can be saved (a local single-player skirmish).
        // `save_names` lists the saves the Save page shows; `save_game` saves under the chosen name
        // (`overwrite` once the player confirmed replacing a save) and is false when it refused. Unset:
        // Save stays disabled. The optional Load callback supplies the solo battle handoff.
        std::function<std::vector<std::string>()> save_names;
        std::function<bool(const std::string& name, bool overwrite)> save_game;
        std::filesystem::path load_directory;
        std::function<std::string(const presentation::ui::SavedGameRequest&)> load_game;
        // #9031: called after a page's Accept or Apply saved the settings, with the gameplay section before and after, so a
        // running game can take a changed setting live (the galactic game's speed step). Unset: nothing runs.
        std::function<void(const presentation::ui::GameplaySettings& before, const presentation::ui::GameplaySettings& after)>
            gameplay_committed;
        // #9031: where "Import from game" reads the retail settings (docs/ui/keyboard-map.md KM-I1). Unset: this PC's in a
        // player's run, none in a pinned (capture or test) run, so a test never reads the player's registry.
        std::shared_ptr<const presentation::ui::RetailSource> retail_settings;
    };

    // One state a control showed, for the report and the GPU case.
    struct ControlState final {
        std::string id;
        std::string kind;
        bool enabled{};
        bool visible{};
        double value{};      // slider value, check/radio 0/1, list or combo index
        std::string text;    // caption, edit text or the selected item's text
        std::string reason;  // why it is disabled, when it is
        bool focused{};      // the control has the keyboard (or pad) focus
        bool armed{};        // a keyboard-page row waiting for its key (#9031 PR 3)
        std::string warning; // a keyboard-page row sharing its chord with another command (KM-I6)
        std::string note;    // a keyboard-page row's import result (KM-I5, KM-I6)
    };

    EawrOptionsScreen();
    ~EawrOptionsScreen() override;

    // Loads the dialog catalogue, skin, fonts and text and the settings. False with failure() set
    // when the data could not be read; the screen then cannot be shown.
    enum class BuildProgress { pending, ready, failed };
    void begin_build(Options options);
    [[nodiscard]] BuildProgress advance_build();
    [[nodiscard]] bool build(Options options);
    [[nodiscard]] bool built() const noexcept { return built_; }
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    [[nodiscard]] const std::vector<std::string>& notes() const noexcept { return notes_; }

    // Adds the screen to `parent` (a CanvasLayer of its own, above the world and the HUD) and opens
    // `start`. Emits `closed` once the player leaves the hub; the screen is then out of the tree.
    [[nodiscard]] bool prewarm_theme(godot::Node& parent, bool finish = true, bool preload_standalone = false);
    void set_game_actions(Options options);
    void show(godot::Node& parent, Page start = Page::hub);
    [[nodiscard]] bool shown() const noexcept { return shown_; }
    // #8590: a screen built ahead (the main menu's prewarm) drops the CPU copies of its atlas page and pictures while a
    // campaign runs; the next texture it needs reloads them. Returns the bytes released; 0 while shown.
    std::uint64_t release_images();
    [[nodiscard]] Page page() const noexcept { return page_; }
    // The game menu's Quit Game was confirmed; the screen closed itself on it. Cleared by show().
    [[nodiscard]] bool quit_requested() const noexcept { return quit_requested_; }
    // Whether the quit confirmation box is up over the screen.
    [[nodiscard]] bool confirm_open() const;
    // A control's centre in viewport pixels while it is shown (a page gadget by id, or the
    // confirmation box's `yes` / `no`); scripted gestures click there.
    [[nodiscard]] std::optional<godot::Vector2> control_point(const std::string& name) const;
    [[nodiscard]] static const char* page_name(Page which) noexcept;
    [[nodiscard]] static bool parse_page(const std::string& name, Page& result) noexcept;

    // --- Scripted use (the standalone mode and the GPU case) ---
    // Switches to a page as a menu click would (the draft starts from the saved settings).
    void open_page(Page target);
    // Sets a control as the player would: a slider's value, a check's state, a list's or
    // combo's selected index. False when the control is not on the page or is disabled.
    [[nodiscard]] bool set_control(const std::string& id, double value);
    [[nodiscard]] bool set_text_control(const std::string& id, const std::string& value);
    // Presses a button as a click would. False when it is missing or disabled.
    [[nodiscard]] bool press(const std::string& id);
    // Delivers a physical key chord ("Q", "Ctrl+Y", "Escape", a bare "Ctrl") as a key press through the viewport's input
    // path, the one a real key takes (#9031 PR 3: no direct call into the capture). "Mouse 4" chords send a mouse button.
    [[nodiscard]] bool press_key(const std::string& chord);
    // The same for the other input a player has: a left click on a control's centre, keyboard focus, a focus-walk action
    // ("up", "down", "left", "right": the controller's D-pad and stick), and a pad button ("A", "B", "Up"...).
    [[nodiscard]] bool click(const std::string& id);
    [[nodiscard]] bool focus(const std::string& id);
    [[nodiscard]] bool navigate(const std::string& direction);
    [[nodiscard]] bool press_pad(const std::string& button);

    // The controls of the page as the player sees them.
    [[nodiscard]] std::vector<ControlState> control_states() const;
    [[nodiscard]] std::string rectangles() const;
    [[nodiscard]] const presentation::ui::PlayerSettings& committed() const noexcept { return committed_; }
    [[nodiscard]] const presentation::ui::PlayerSettings& draft() const noexcept { return draft_; }
    [[nodiscard]] const ApplyReport& last_apply() const noexcept { return last_apply_; }
    [[nodiscard]] const std::vector<std::string>& settings_notes() const noexcept { return settings_notes_; }
    [[nodiscard]] bool settings_file_existed() const noexcept { return file_existed_; }
    [[nodiscard]] std::string settings_file() const;

    void _input(const godot::Ref<godot::InputEvent>& event) override;

protected:
    static void _bind_methods();

private:
    struct Resources;
    struct PageState;

    void reload_settings();
    void rebuild_page();
    void clear_page();
    void wire_page();
    void disable(godot::Control& control, const std::string& id, const std::string& reason);
    void load_draft_into_controls();
    void sync_draft_from_controls();
    void apply_preview();
    void update_tweaks_dirty();
    void update_performance_dirty();
    void update_advanced_dirty();

    // Signal sinks, bound with the gadget id.
    void on_pressed(godot::String id);
    void on_toggled(bool pressed, godot::String id);
    void on_value_changed(double value, godot::String id);
    void on_item_selected(int64_t index, godot::String id);
    void on_focus_changed(godot::String id, bool focused);
    // #5856: the viewport changed size while the screen is up; re-centre by rebuilding the page.
    void on_viewport_resized();

    void handle_button(const std::string& id);
    // #5131: press-to-bind for the selection hotkeys (the Controls page's only rebindable rows).
    void begin_capture(std::size_t action);
    void end_capture();
    void capture_chord(const std::string& chord);
    // #9031 PR 3: the keyboard pages' rows. A row with a consumer arms on a click, Enter or the pad's A; the next chord is
    // its binding (docs/ui/keyboard-map.md). Rows are refreshed in place, never rebuilt, so a click that ends a capture
    // still reaches the button under it.
    void begin_row_capture(const std::string& command);
    void cancel_row_capture();
    void capture_row_chord(const presentation::ui::KeyChord& chord);
    void sync_key_rows();
    void restore_keys();
    // #9031 "Import from game" (KM-I1..KM-I9): the retail keys and settings into the draft; Accept saves, Cancel and Back
    // drop them.
    [[nodiscard]] const presentation::ui::RetailSource& retail_settings();
    void import_from_game();
    void forget_import();
    [[nodiscard]] std::string import_note(const presentation::ui::KeyMapCommand& row) const;
    [[nodiscard]] bool capture_active() const noexcept { return capturing_.has_value() || !row_capture_.empty(); }
    // The key row under a viewport point, or whose control has the keyboard focus: its command (empty when none).
    [[nodiscard]] std::string key_row_at(godot::Vector2 point) const;
    [[nodiscard]] std::string key_row_focused() const;
    [[nodiscard]] bool handle_row_input(const godot::Ref<godot::InputEvent>& event);
    void commit_page(bool leave);
    void cancel_page();
    void defaults_page();
    void leave_to_hub();
    // The hub's Back (and Esc on it): the game menu when that opened the screen, else closes it.
    void leave_hub();
    void ask_quit();
    void open_load_game();
    void on_load_closed();
    // #3989: the Save page's Save: a new name saves at once, an existing one asks first (TEXT_SAVE_CONFIRM).
    void save_named(const std::string& name, bool overwrite);
    void ask_overwrite(std::string name);
    void on_confirm_result(int64_t result);
    void close_screen();
    void apply_committed(const presentation::ui::VideoSettings& previous_video);

    std::unique_ptr<Resources> resources_;
    std::unique_ptr<PageState> state_;
    Options options_;
    SettingsStore store_;
    bool settings_save_failed_{};
    int build_stage_{};
    presentation::ui::PlayerSettings committed_;
    // Keep a restored campaign's rules out of the player's defaults until an explicit change.
    std::optional<presentation::ui::PlayerSettings> profile_rules_;
    presentation::ui::PlayerSettings draft_;
    ApplyReport last_apply_;
    std::vector<std::string> settings_notes_;
    std::vector<std::string> notes_;
    std::string failure_;
    Page page_{Page::hub};
    int keyboard_page_{1};
    // The binding waiting for a key: a selection action (0, 1) or the galactic build tray key (GBT-07).
    static constexpr std::size_t build_tray_capture = presentation::ui::selection_commands.size();
    // DC-2: the developer console's key, captured like the tray key (a key press only, no modifiers).
    static constexpr std::size_t console_capture = build_tray_capture + 1;
    [[nodiscard]] static constexpr bool key_only_capture(const std::size_t action) noexcept {
        return action == build_tray_capture || action == console_capture;
    }
    std::optional<std::size_t> capturing_;
    std::string selection_message_;        // the Controls page's binding status line
    bool import_pending_{};                // an import sits in the draft, not yet accepted (KM-I7)
    std::map<std::string, std::string> import_notes_; // command -> why its retail key was not taken
    std::string row_capture_;              // the key-map command whose row waits for a key (empty: none)
    std::string pending_focus_;            // a gadget to focus once the page is rebuilt
    int performance_scroll_{};
    bool file_existed_{};
    bool shown_{};
    bool built_{};
    // Opened on the game menu: the hub is one level below it.
    bool menu_root_{};
    bool quit_requested_{};
    // The viewport size the current page was laid out for (0 = none yet).
    float built_width_{};
    float built_height_{};
    bool resize_connected_{};
    int64_t load_screen_id_{};
    int64_t confirm_id_{};
    // What the open confirmation box answers: Quit Game, or replacing the save named `overwrite_name_`.
    enum class Confirm : std::uint8_t { quit, overwrite };
    Confirm confirm_{Confirm::quit};
    std::string overwrite_name_;
    // The page being filled: control signals fire while values are set and must not edit the draft.
    bool loading_{};
    bool dirty_{};
};

} // namespace eawr::presentation::godot_backend
