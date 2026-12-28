#pragma once

#include "eawr/skirmish/setup.hpp"
#include "eawr/presentation/ui/settings.hpp"
#include <godot_cpp/classes/base_button.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace eawr::vfs { class Vfs; }
namespace eawr::data { class Catalog; }
namespace eawr::data { struct XmlNode; }
namespace eawr::data::ui { struct DialogCatalog; }
namespace eawr::presentation::ui { struct ThemeModel; }

namespace eawr::presentation::godot_backend {

class LanMatch;
class EawrLanLobby;
class FontProvider;
class UiTextures;
struct BattleContent;
class GodotShaderCache;

class SkirmishSetupMode final {
public:
    struct Options final {
        std::filesystem::path game_root, mod_root, report_path, capture_path;
        std::string profile;
        bool cache_shaders{true};
        bool live_front_end{};
        bool front_end_fixture{};
    };
    explicit SkirmishSetupMode(Options options);
    ~SkirmishSetupMode();
    [[nodiscard]] bool prepare_startup(godot::Node3D& host);
    // Once a frame between prepare_startup() and ready(): true while a start with `gaps` shader translation still prepares its
    // shaders over the startup picture (shader_first_run_view.hpp). False at once, with nothing touched, for every other start.
    [[nodiscard]] bool preparing_shaders();
    void stop_preparing_shaders(); // the host closes: ends the work before the host's children go
    void dismiss_startup();
    void resize_startup();
    [[nodiscard]] bool ready(godot::Node3D& host);
    [[nodiscard]] const std::string& failure() const;
    void process();
    // The menu's and the lobby's frames: the land maps and their pictures are read ahead on a worker (no-op without the
    // land build option, whose list holds no land map); a battle or campaign load stops it.
    void preload_land_maps();
    void cancel_land_preload();
    void request_start();
    [[nodiscard]] std::optional<skirmish::FixtureOptions> take_start();
    // The options a local single-player Start would take now (the screen shown, a space map, nothing being edited, no Start
    // pending), for the preparation ahead of Start; nothing otherwise (LAN/online, land, an invalid choice).
    [[nodiscard]] std::optional<skirmish::FixtureOptions> previewed_start() const;
    [[nodiscard]] const std::string& local_player_name() const;
    // A start was asked for and the host has not taken it yet (the front end stops the attract then).
    [[nodiscard]] bool start_pending() const;
    [[nodiscard]] std::shared_ptr<const BattleContent> content() const;
    // The listed map at a logical path (any filter), or null.
    [[nodiscard]] const skirmish::SetupMap* map(const std::string& path) const;
    [[nodiscard]] std::shared_ptr<GodotShaderCache> shaders() const;
    [[nodiscard]] godot::BaseButton* start_button() const;
    // The LAN connection's Host button, which only shows once the LAN connection is chosen (the GPU
    // contract's text-sharpness probe: a part that was hidden while the window was sized).
    [[nodiscard]] godot::BaseButton* lan_host_button() const;
    [[nodiscard]] std::shared_ptr<LanMatch> lan_match() const;
    [[nodiscard]] const std::filesystem::path& gc_acceptance_directory() const;
    void show(std::string message = {});
    // A start the battle load refused: the setup screen with the error code and the first line of the error in
    // its status line and in a message box, and the full text in the viewer log (#6816).
    void show_refusal(const std::string& reason, std::string_view headline = "The battle could not start.");
    void hide();
    // MNU-21: the staging's Cancel button. A shell that owns the screen calls route_cancel() once and then
    // polls take_cancel(); without a shell Cancel quits the stand-alone screen, as closing its window does.
    void route_cancel();
    [[nodiscard]] bool take_cancel();

    // What the front end shell (front_end_mode.hpp) shares with this screen: the mounted data, the
    // skin and the theme it built, so the main menu is drawn from the same load. All pointers are
    // null until ready() succeeded and stay valid for this object's life.
    struct UiResources final {
        const vfs::Vfs* filesystem{};
        const data::Catalog* catalog{};
        const data::XmlNode* game_constants{};
        const data::ui::DialogCatalog* dialogs{};
        const presentation::ui::ThemeModel* theme_model{};
        godot::Ref<godot::Theme> theme;
        FontProvider* fonts{}; // the credits screen draws with it (FES-08); owned by the setup screen
    };
    [[nodiscard]] UiResources ui_resources() const;
    // The shell opens the screen at the single-player or the LAN connection and closes it again.
    void enter(bool lan);
    void enter_online(presentation::ui::NetworkSettings settings);
    [[nodiscard]] EawrLanLobby* online_lobby() const;
    void leave();
    [[nodiscard]] bool visible() const;
    [[nodiscard]] bool lan_selected() const;
    // MAT-14: the shell says whether the demo battle runs behind the screen. The single-player
    // staging then leaves its backing clear so the battle shows; the LAN connection (a multiplayer
    // menu, which retail draws over a hidden battle) and a screen without a battle stay opaque.
    void scene_behind(bool running);
    [[nodiscard]] bool scene_visible() const;
    // The GPU probe: hides the dialog's own controls so the pixels behind them can be read.
    void set_content_visible(bool visible);
    // The shell's Back (and Escape) is the staging's Cancel: enable_back routes it like route_cancel,
    // back_button is the Cancel button and take_back the same request as take_cancel.
    void enable_back(const std::string& caption);
    [[nodiscard]] godot::BaseButton* back_button() const;
    [[nodiscard]] bool take_back();
    // #8590: a campaign or saved game is starting and the setup screen stays hidden behind it: drops the CPU copies of
    // the UI atlas page and pictures. The next screen that needs one reloads it. Returns the bytes released.
    std::uint64_t release_for_campaign();
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace eawr::presentation::godot_backend
