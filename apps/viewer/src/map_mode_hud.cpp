#include "eawr/core/from_chars.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/build_tray_queue.hpp"
#include "eawr/presentation/ui/land_card_team.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"
// The tactical HUD over a map (P2-20a, #83): `--eawr-hud tactical` draws the
// space HUD shell for `--eawr-hud-faction <empire|rebel|underworld>` (default
// rebel), laid out by `--eawr-hud-rules <aspect|retail>` (default aspect, D4).
// A live session (#316) draws it by default for its local player's faction;
// `--eawr-hud off` leaves it out.
// Its fonts come from `--eawr-font-cache <dir>`, EAWR_FONT_CACHE or the
// checkout's out/fonts, as for `--eawr-ui-gallery`.

#include "battle_content.hpp"
#include "frame_timer.hpp"
#include "bink_load_notes.hpp"
#include "bink_child.hpp"
#include "helper_program.hpp"
#include "movie_library.hpp"
#include "land_battle_camera.hpp"
#include "map_mode_internal.hpp"
#include "match_chat_overlay.hpp"
#include "minimap_frame.hpp"
#include "land_minimap.hpp"
#include "memory_attribution.hpp"
#include "texture_census_journal.hpp"
#include "menu_timeline.hpp"
#include "viewer_path.hpp"
#include "skirmish_save_hints.hpp"
#include "galactic/planet_hud.hpp"
#include "galactic/galactic_lan_hud.hpp"
#include "ui/kit.hpp"

#include "eawr/platform/saved_games.hpp"

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/os.hpp>

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/core/object.hpp>

#include "eawr/battle/start.hpp"
#include "eawr/platform/story_request.hpp"
#include "eawr/presentation/space/space.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <sstream>

namespace eawr::presentation::godot_backend {

using namespace godot;

namespace {

[[nodiscard]] std::string utf8(const String& value) {
    const CharString converted = value.utf8();
    return std::string(converted.get_data(), static_cast<std::size_t>(converted.length()));
}

[[nodiscard]] double to_double(const sim::math::Fixed value) {
    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
}

[[nodiscard]] std::array<float, 7> battlecam_weights(const vfs::Vfs& filesystem) {
    std::array<float, 7> result{1, 1, 1, 1, 1, 1, 1};
    constexpr std::array<std::string_view, 7> names{"Saliency_Size", "Saliency_Power", "Saliency_X",
        "Saliency_Y", "Saliency_Health", "Saliency_Targets", "Saliency_Speed"};
    if (const auto xml = data::load_document(filesystem, "data/xml/gameconstants.xml")) {
        for (const auto& node : xml.value().root.children) for (std::size_t i = 0; i < names.size(); ++i) {
            if (!core::iequals(node.name, names[i])) continue;
            data::tag_trace::used(&node);
            std::string_view value = node.raw_text;
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
            if (!value.empty() && (value.back() == 'f' || value.back() == 'F')) value.remove_suffix(1);
            float parsed{};
            const auto [end, error] = eawr::core::from_chars(value.data(), value.data() + value.size(), parsed);
            if (error == std::errc{} && end == value.data() + value.size() && std::isfinite(parsed)) result[i] = parsed;
        }
    }
    return result;
}

} // namespace

namespace {

// The font cache directory for `flag` (--eawr-font-cache), else EAWR_FONT_CACHE, else the checkout's
// out/fonts, and which of the three chose it.
[[nodiscard]] std::filesystem::path font_cache_directory(const std::string& flag, std::string& source) {
    if (!flag.empty()) {
        source = "flag";
        return ViewerPath{flag}.native();
    }
    if (const String environment = OS::get_singleton()->get_environment("EAWR_FONT_CACHE"); !environment.is_empty()) {
        source = "environment";
        return ViewerPath{utf8(environment)}.native();
    }
    source = "checkout";
    const std::filesystem::path project =
        ViewerPath{utf8(ProjectSettings::get_singleton()->globalize_path("res://"))}.native();
    return (project / ".." / ".." / ".." / "out" / "fonts").lexically_normal();
}

} // namespace

BinkSourceFactory hud_bink_factory(const std::filesystem::path& game_root) {
    BinkSourceFactory child;
#ifdef _WIN32
    const auto helper = helper_program("res://common/eawr_bink_helper.exe");
    if (std::error_code missing; std::filesystem::is_regular_file(helper.path, missing))
        child = [helper, game_root](std::vector<std::byte> source, std::shared_ptr<std::atomic_bool> cancelled) {
            return open_bink_child(helper.path, helper.role_build, game_root, std::move(source), std::move(cancelled));
        };
#else
    (void)game_root;
#endif
    const auto choice = movie_decoder_choice();
    const bool wanted = choice == MovieDecoderChoice::automatic || choice == MovieDecoderChoice::library;
    auto library = wanted ? MovieLibrary::installed() : nullptr;
    if (static bool told = false; !std::exchange(told, true)) {
        const auto line = movie_ways(choice, library.get(), wanted ? MovieLibrary::installed_problem() : "", static_cast<bool>(child));
        UtilityFunctions::print(String::utf8(line.c_str()));
    }
    return movie_decoder_factory(choice, std::move(library), std::move(child));
}
void hud_bink_note(std::string file, std::string layer, std::string movie) {
    enqueue_bink_load_note(std::move(file), std::move(layer), std::move(movie));
}

presentation::ui::FontCache load_hud_font_cache(const std::filesystem::path& directory) {
    // The cache is its own loose layer at fonts/; a missing directory is an empty cache.
    const vfs::MountSpec mount{.layer_id = "font-cache", .data_root = directory,
                               .loose_logical_prefix = std::string(presentation::ui::font_cache_prefix),
                               .active_archives = {}};
    auto mounted = vfs::Vfs::mount(std::span<const vfs::MountSpec>(&mount, 1));
    const vfs::Vfs unmounted;
    return presentation::ui::load_font_cache(mounted ? mounted.value() : unmounted, ViewerPath::utf8(directory));
}

std::string parse_hud_arguments(const PackedStringArray& arguments, const bool live_session,
                                std::optional<TacticalHud::Options>& hud, bool& faction_given) {
    std::string mode;
    std::string faction;
    std::string rules;
    std::string font_cache;
    bool probe = false;
    for (int64_t index = 0; index < arguments.size(); ++index) {
        const String argument = arguments[index];
        if (argument == String("--eawr-hud-probe")) {
            probe = true;
            continue;
        }
        std::string* target = argument == String("--eawr-hud") ? &mode
            : argument == String("--eawr-hud-faction") ? &faction
            : argument == String("--eawr-hud-rules") ? &rules
            : argument == String("--eawr-font-cache") ? &font_cache : nullptr;
        if (target == nullptr) continue;
        if (index + 1 >= arguments.size()) return "missing value for " + utf8(argument);
        *target = utf8(arguments[++index]);
    }
    faction_given = !faction.empty();
    if (mode.empty() && live_session) mode = "tactical";
    if (mode == "off") {
        if (!faction.empty() || !rules.empty() || probe) {
            return "--eawr-hud off contradicts --eawr-hud-faction, --eawr-hud-rules and --eawr-hud-probe";
        }
        return {};
    }
    if (mode.empty()) {
        if (!faction.empty() || !rules.empty() || probe) {
            return "--eawr-hud-faction, --eawr-hud-rules and --eawr-hud-probe need --eawr-hud tactical";
        }
        return {};
    }
    if (mode != "tactical") return "--eawr-hud expects tactical or off";
    TacticalHud::Options options;
    options.probe = probe;
    if (!faction.empty()) {
        const auto parsed = presentation::ui::hud_faction_from(faction);
        if (!parsed) return "--eawr-hud-faction expects empire, rebel or underworld";
        options.faction = *parsed;
    }
    if (!rules.empty() && rules != "aspect" && rules != "retail") return "--eawr-hud-rules expects aspect or retail";
    options.rules = rules == "retail" ? presentation::ui::LayoutRules::retail : presentation::ui::LayoutRules::aspect_correct;
    const std::filesystem::path directory = font_cache_directory(font_cache, options.font_cache_source);
    options.font_cache = load_hud_font_cache(directory);
    hud = std::move(options);
    return {};
}

std::string parse_perf_overlay_argument(const PackedStringArray& arguments, bool& requested) {
    requested = false;
    for (int64_t index = 0; index < arguments.size(); ++index) {
        if (arguments[index] != String("--eawr-perf-overlay")) continue;
        if (index + 1 >= arguments.size()) return "missing value for --eawr-perf-overlay";
        const std::string value = utf8(arguments[++index]);
        if (value == "on") requested = true;
        else if (value != "off") return "--eawr-perf-overlay expects on or off";
    }
    return {};
}

void MapMode::State::set_perf_overlay(const bool shown) {
    if (perf == nullptr) {
        if (!shown || perf_host == nullptr) return;
        // The viewer's UI font: the HUD's face from the font cache, the engine font without a cache.
        std::string flag;
        const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
        for (int64_t index = 0; index + 1 < arguments.size(); ++index) {
            if (arguments[index] == String("--eawr-font-cache")) flag = utf8(arguments[index + 1]);
        }
        std::string source;
        perf_fonts = std::make_shared<FontProvider>(load_hud_font_cache(font_cache_directory(flag, source)));
        const presentation::ui::ResolvedFont face = perf_fonts->resolve({"EmpireAtWar-Medium", 7}, "ENGLISH");
        // Above the HUD (canvas layer 1) and the battle overlay.
        auto* layer = memnew(CanvasLayer);
        layer->set_name("EawrPerfOverlayLayer");
        layer->set_layer(100);
        perf = memnew(EawrPerfOverlay);
        perf->set_name("EawrPerfOverlay");
        perf->setup(perf_fonts->font(face), face.face.empty() ? std::string("engine font") : face.face);
        layer->add_child(perf);
        perf_host->add_child(layer);
    }
    perf->set_shown(shown);
}

void MapMode::State::sync_net_perf(const double delta) {
    if (!live_session || !live_session->multiplayer()) return;
    const LanView lan = live_session->lan_view();
    if (lan.phase == LanPhase::ended || lan.phase == LanPhase::idle) return;
    if (delta > 0.0) net_stats.record_frame(delta);
    for (const platform::LiveTickCost& cost : live_session->tick_costs_after(net_last_tick)) {
        net_last_tick = cost.tick;
        net_stats.record_tick({cost.tick, cost.total_ms, {}});
    }
    const presentation::ui::PerfSummary summary = net_stats.summary();
    presentation::ui::NetPerfReport report;
    report.seat = lan.seat;
    report.peers = lan.net_peers;
    report.stall = lan.net_stall;
    report.input_delay_ticks = lan.net_input_delay;
    report.lead_ticks = lan.net_lead_ticks;
    report.local_tick_ms = lan.net_local_tick_ms;
    report.max_poll_gap_ms = lan.net_poll_gap_ms;
    report.tick_ms = lan.net_tick_ms;
    report.frame_ms = summary.frame_avg_ms;
    report.sim_ms = summary.tick_avg_ms;
    net_report = std::move(report);
    // Every 5 s, so a log read after the fact shows game against network for the whole match.
    net_log_clock += delta;
    if (net_log_clock >= presentation::ui::net_perf_log_seconds) {
        net_log_clock = 0.0;
        const std::string line = presentation::ui::net_summary_line(*net_report);
        UtilityFunctions::print(String::utf8(line.data(), static_cast<int64_t>(line.size())));
    }
}

std::string MapMode::State::net_perf_json() const {
    return net_report ? presentation::ui::net_report_json(*net_report) : std::string("null");
}

void MapMode::State::sync_perf_overlay() {
    // #8058 P4: the diagnostics hub runs only while the overlay is shown (or a recorded run asks for it).
    DiagHubHost& host = DiagHubHost::instance();
    host.request(DiagOwner::tactical, core::perf_diag::Consumer::overlay, perf != nullptr && perf->shown());
    diag_binding.sync(live_session ? live_session->perf_feed() : nullptr, "tactical");
    host.pump();
    if (perf != nullptr) perf->set_diag(perf->shown() ? &host.hub().view() : nullptr);
    if (perf == nullptr || !perf->shown()) return;
    perf->set_network(net_report);
    std::vector<presentation::ui::PerfTick> ticks;
    if (live_session) {
        // After a hidden spell the old ticks are skipped, not drawn as one burst.
        const bool rebase = perf->wants_rebase();
        for (const platform::LiveTickCost& cost : live_session->tick_costs_after(perf_last_tick)) {
            perf_last_tick = cost.tick;
            if (rebase) continue;
            presentation::ui::PerfTick tick{cost.tick, cost.total_ms, {}};
            for (const platform::LivePhaseCost& phase : cost.phases) tick.phases.push_back({phase.name, phase.ms});
            ticks.push_back(std::move(tick));
        }
    }
    perf->frame(ticks, live_session ? std::optional<std::size_t>(live_session->visible_units().size()) : std::nullopt,
                live_session != nullptr);
}

std::string MapMode::State::perf_report_json() const {
    if (perf != nullptr) return perf->report_json();
    return std::string("{\"key\": \"") + EawrPerfOverlay::key_name + "\", \"shown\": false}";
}

// MNU-19: the in-game menu opens while the battle runs and pauses it (UI-S1); a multiplayer battle
// cannot pause, so its menu opens over the running game. Resume and Esc close it.
bool MapMode::State::prepare_game_menu(const bool finish) {
    if (menu_handler || menu_host == nullptr || !filesystem || !live_session) return false;
    if (game_menu != nullptr && !UtilityFunctions::is_instance_id_valid(game_menu_id)) game_menu = nullptr;
    if (game_menu == nullptr) {
        auto* screen = memnew(EawrOptionsScreen);
        EawrOptionsScreen::Options screen_options;
        screen_options.filesystem = filesystem;
        screen_options.game_root = options.game_root;
        screen_options.mod_root = options.mod_root;
        screen_options.context = EawrOptionsScreen::Context::in_game;
        screen_options.multiplayer = live_session->observer_multiplayer();
        screen_options.apply_window = options.capture_path.empty();
        screen->begin_build(std::move(screen_options));
        game_menu = screen;
        game_menu_id = static_cast<int64_t>(screen->get_instance_id());
        game_menu_warm_done = false;
    }
    if (!game_menu->built()) {
        auto progress = game_menu->advance_build();
        while (finish && progress == EawrOptionsScreen::BuildProgress::pending) progress = game_menu->advance_build();
        if (progress == EawrOptionsScreen::BuildProgress::failed) {
            UtilityFunctions::printerr("EAWR in-game menu: ", String::utf8(game_menu->failure().c_str()));
            memdelete(game_menu);
            game_menu = nullptr;
            return false;
        }
        if (!finish) return false;
    }
    if (!game_menu_warm_done) {
        if (!game_menu->prewarm_theme(*menu_host, finish)) return false;
        game_menu_warm_done = true;
    }
    return true;
}

void MapMode::State::plan_game_menu_prewarm(Node3D& host) {
    menu_host = &host;
    game_menu_deferred = true;
}

// After Begin, a few steps of the menu's build and theme a frame, until it is built. The menu pauses the battle when it
// opens, so an Escape that comes first waits for the end of these steps (a few frames at a larger budget) instead of
// building the whole menu in one frame.
void MapMode::State::service_deferred_game_menu() {
    if (!game_menu_deferred) return;
    if (menu_handler || game_menu_prewarm_failed || !live_session || !menu_host || !menu_host->get_viewport()) {
        game_menu_deferred = false;
        return;
    }
    if (live_session->phase() != LiveSessionView::Phase::running || (loading != nullptr && loading->shown())) return;
    const auto budget = game_menu_open_wanted ? std::chrono::milliseconds(8) : std::chrono::microseconds(1500);
    const auto deadline = std::chrono::steady_clock::now() + budget;
    bool done = false;
    do {
        done = prepare_game_menu(false);
        if (!done && !game_menu) { game_menu_prewarm_failed = true; break; }
    } while (!done && std::chrono::steady_clock::now() < deadline);
    if (!done && !game_menu_prewarm_failed) return;
    game_menu_deferred = false;
    if (done) UtilityFunctions::print("EAWR in-game menu prepared after Begin");
    if (std::exchange(game_menu_open_wanted, false) && done) static_cast<void>(open_game_menu());
}

bool MapMode::State::open_game_menu() {
    if (options.attract || !live_session) return false;
    if (live_session->phase() != LiveSessionView::Phase::running || live_session->time().ended()) return false;
    if (loading != nullptr && loading->shown()) return false;
    if (menu_handler) {
        menu_handler();
        return true;
    }
    if (menu_host == nullptr || !filesystem) return false;
    if (game_menu != nullptr && !UtilityFunctions::is_instance_id_valid(game_menu_id)) game_menu = nullptr;
    if (game_menu != nullptr && game_menu->shown()) return true;
    if (game_menu_deferred) {
        game_menu_open_wanted = true; // the prewarm ends in the next frames, then this opens the menu
        return true;
    }
    if (!prepare_game_menu(true)) return false;
    EawrOptionsScreen::Options screen_options;
    if (live_session->can_save()) {
        // #3989: a local single-player skirmish saves from its menu.
        screen_options.save_names = [directory = player_save_directory()] {
            auto names = platform::list_saved_game_names(directory);
            return names ? std::move(names).value() : std::vector<std::string>{};
        };
        screen_options.save_game = [this](const std::string& name, const bool overwrite) {
            return save_battle(name, overwrite);
        };
        screen_options.load_directory = player_save_directory();
        screen_options.load_game = options.battle_load;
    }
    game_menu->set_game_actions(std::move(screen_options));
    menu_paused = false;
    if (!options.lan && !live_session->time().paused()) {
        live_session->press_pause();
        menu_paused = live_session->time().paused();
    }
    game_menu->show(*menu_host, EawrOptionsScreen::Page::game_menu);
    menu_open = game_menu->shown();
    if (menu_open) ++game_menu_opens;
    UtilityFunctions::print("EAWR in-game menu opened: paused ", live_session->time().paused(), "; by menu ", menu_paused);
    return true;
}

std::filesystem::path MapMode::State::player_save_directory() const {
    return save_directory.empty()
        ? ViewerPath{std::string(OS::get_singleton()->get_user_data_dir().utf8().get_data())}.native() / "saves"
        : save_directory;
}

// BVS-01: the camera's own pose and this screen's control groups. A space battle's camera lives in its space view.
eawr::viewer::BattleSaveView MapMode::State::save_view() const {
    eawr::viewer::BattleSaveView view;
    if (space) view.camera = space->live_camera_save_view();
    else if (map_camera) view.camera = map_camera->save_view();
    if (battle) view.groups = battle->control_groups();
    return view;
}

// #3989: the Save page's Save. The view saves the battle between two ticks and writes the file off the frame;
// the hints keep the camera, the control groups and the map's name for the load and the list.
bool MapMode::State::save_battle(const std::string& name, const bool overwrite) {
    if (!live_session || !platform::valid_saved_game_name(name)) return false;
    eawr::viewer::SkirmishSaveHints hints;
    hints.view = save_view();
    hints.label = std::filesystem::path(options.map_path).stem().string();
    const auto scoring = live_session->save_scoring();
    if (scoring) hints.scoring = scoring.value();
    else UtilityFunctions::printerr("EAWR battle scoring save: ", String::utf8(core::format_diagnostic(scoring.error()).c_str()));
    const bool begun = live_session->save_game(player_save_directory(), name, overwrite,
                                                 eawr::viewer::encode_skirmish_save_hints(hints));
    UtilityFunctions::print("EAWR battle save requested: ", String::utf8(name.c_str()), "; started ", begun);
    return begun;
}

void MapMode::State::service_game_menu() {
    service_deferred_game_menu();
    if (live_session) static_cast<void>(live_session->service_save());
    if (!menu_open) return;
    if (game_menu != nullptr && !UtilityFunctions::is_instance_id_valid(game_menu_id)) game_menu = nullptr;
    if (game_menu != nullptr && game_menu->shown()) return;
    menu_open = false;
    const bool resumed = menu_paused && live_session;
    if (resumed) live_session->resume();
    menu_paused = false;
    const bool quit = game_menu != nullptr && game_menu->quit_requested();
    UtilityFunctions::print("EAWR in-game menu closed: resumed ", resumed, "; quit ", quit);
    if (!quit) return;
    // Quit Game confirmed: the departure ends the battle with its results (WBF-48), and Exit then returns as
    // after any ended battle. A multiplayer battle leaves through its abort route (the other peers are told)
    // and goes to the main menu afterwards.
    if (live_session && live_session->leave() && live_session->multiplayer()) leave_to_menu = true;
}

void MapMode::State::free_game_menu() {
    if (game_menu != nullptr && UtilityFunctions::is_instance_id_valid(game_menu_id)) {
        if (Node* parent = game_menu->get_parent()) parent->remove_child(game_menu);
        memdelete(game_menu);
    }
    game_menu = nullptr;
    menu_open = false;
}

std::optional<std::array<float, 2>> MapMode::State::game_menu_point(const std::string& name) const {
    if (game_menu == nullptr || !UtilityFunctions::is_instance_id_valid(game_menu_id)) return std::nullopt;
    const char* gadget = name == "menu_resume" ? "IDC_GAME_OPTIONS_RESUME" : name == "menu_options" ? "IDC_INGAME_OPTIONS"
        : name == "menu_quit" ? "IDC_GAME_OPTIONS_QUIT" : name == "menu_yes" ? "yes" : name == "menu_no" ? "no"
        : name == "menu_back" ? "IDC_OK_IN_GAME" : name == "menu_save" ? "IDC_SAVE_GAME"
        : name == "menu_load" ? "IDC_LOAD_GAME" : name == "menu_load_first" ? "load_first"
        : name == "menu_load_button" ? "load_button"
        : name == "menu_save_first" ? "IDC_SAVE_GAME_LIST#0" : name == "menu_save_button" ? "IDC_SAVE_GAME_BUTTON" : nullptr;
    if (gadget == nullptr) return std::nullopt;
    const auto point = game_menu->control_point(gadget);
    if (!point) return std::nullopt;
    return std::array<float, 2>{point->x, point->y};
}

void MapMode::play_story_movie(const std::string_view movie, const bool loop) {
    if (state_->hud && state_->filesystem)
        state_->hud->play_story_movie(*state_->filesystem, movie, loop, hud_bink_factory(state_->options.game_root), hud_bink_note);
}
void MapMode::stop_story_movie() { if (state_->hud) state_->hud->stop_story_movie(); }

bool MapMode::State::build_hud(Node3D& host, const std::optional<std::string>& context_name,
                               const EnqueueLoadStep* enqueue, const bool finish) {
    core::load_profile::Scope load_scope(core::load_profile::Phase::hud);
    // #558: the overlay's parent; `--eawr-perf-overlay on` shows it from the first frame.
    perf_host = &host;
    menu_host = &host;
    if (!options.attract && live_session && !menu_handler && !game_menu_prewarm_failed && !game_menu_deferred)
        static_cast<void>(prepare_game_menu(true));
    if (perf_requested) set_perf_overlay(true);
    if (!hud_options) return true;
    if (live_session && !hud_faction_given) {
        // The live session's local player; a faction without a shell variant keeps the default.
        if (const auto faction = presentation::ui::hud_faction_from(live_session->local_faction())) {
            hud_options->faction = *faction;
        }
    }
    hud_options->land_radar = live_options.land;
    hud_options->bombardment = live_session && live_session->has_bombardment();
    hud = std::make_unique<TacticalHud>(*hud_options);
    hud_shortcut_keys.reset();
    // Over the 3D view on its own canvas layer. The host routes world input after
    // the GUI, so the HUD's hit mask keeps its clicks off the world (UI-I1).
    const auto& planet_context = options.campaign_planet ? options.campaign_planet : context_name;
    if (enqueue) {
        const auto queue = *enqueue;
        hud->build_in_steps(*filesystem, catalog ? &*catalog : nullptr, planet_context, host, queue,
                            [] { wait_load_worker(); }, [this] {
            failure = "--eawr-hud tactical: " + hud->failure();
            hud.reset();
            return fail_ready(failure);
        });
        if (finish) queue([this, &host] { return finish_build_hud(host); });
        return true;
    }
    if (!hud->build(*filesystem, catalog ? &*catalog : nullptr, planet_context, host)) {
        failure = "--eawr-hud tactical: " + hud->failure();
        hud.reset();
        return false;
    }
    return !finish || finish_build_hud(host);
}

bool MapMode::State::finish_build_hud(Node3D& host) {
    core::load_profile::Scope load_scope(core::load_profile::Phase::hud);
    host.set_process_input(true);
    if (options.campaign_objective)
        hud->set_objective(presentation::ui::objective_primary_key(options.campaign_objective->space, options.campaign_objective->defender));
    if (!options.campaign_briefing_movie.empty()) {
        hud->prepare_command_bar_movie(*filesystem, options.campaign_briefing_movie, hud_bink_factory(options.game_root), hud_bink_note);
        if (loading && hud->hud()) {
            const auto identity = static_cast<uint64_t>(hud->hud()->get_instance_id());
            loading->hold_dismiss([identity] {
                // The child HUD may leave before its loading screen during teardown.
                const auto* node = godot::ObjectDB::get_instance(identity);
                return !node || static_cast<bool>(node->get_meta("eawr_movie_ready", true));
            });
        }
    }
    host.set_process_unhandled_input(true);
    // #459 and #453: the time panel's buttons, the pause banner's Resume Game and the end panel's
    // Quit Game drive the live session; scripted hud=<name> gestures find them by name.
    if (live_session) {
        LiveSessionView* live = live_session.get();
        // BE-06: LAN currently has no replay-permission setting; assume allowed.
        hud->set_replay_writer(live->multiplayer(), [live](std::string& error) { return live->finished_replay_bytes(error); },
            [live](std::string& error) { return live->finished_session_replay_bytes(error); });
        hud->set_click_listener([this](const std::string& control) { if (story_hooks.click) story_hooks.click(control); });
        hud->set_movie_handler([this] { if (space) set_movie_mode(true); });
        // TOGGLE_INTERFACE (owner 12-02): a battle starts with the interface shown; the switch hides the command bar and the radar in
        // a space and a land battle alike, and the battle's end shows it again (~State).
        InterfaceSwitch::instance().reset();
        interface_follow = InterfaceSwitch::instance().subscribe(hud_interface_follower);
        hud->set_time_handlers({[live] { live->press_pause(); }, [live] { live->press_fast_forward(); },
                                [live] { live->resume(); }, [live] { live->quit(); }});
        // The options button (tooltip TEXT_BUTTON_MAIN_MENU) opens the in-game menu, as Escape does.
        hud->set_options_handler([this] { static_cast<void>(open_game_menu()); });
        if (battle) {
            TacticalHud* named = hud.get();
            // WR-93, WR-94: what a held reinforcement's release or pointer is over.
            battle->set_drop_surface([named](const std::array<float, 2> at) {
                return named->drop_surface({at[0], at[1]});
            });
            battle->set_grab_probe([named] {
                const auto* production = named->production();
                return production && production->pointer_can_grab();
            });
            // #1923: while the loading screen shows, its own Begin button is the "begin" a hand reaches.
            battle->set_hud_point([named, this](const std::string& name) -> std::optional<std::array<float, 2>> {
                if (name == "begin" && loading != nullptr && loading->shown()) {
                    if (const auto rect = loading->begin_rect()) {
                        const godot::Vector2 centre = rect->get_center();
                        return std::array<float, 2>{centre.x, centre.y};
                    }
                }
                if (name.starts_with("menu_")) return game_menu_point(name);
                return named->control_point(name);
            });
            BattleInput* input = battle.get();
            hud->set_bombardment_handler([input, live] { input->strike_click(*live, sim::tactical::LandStrikeKind::bombardment); });
            hud->set_special_weapon_handler([input, live] {
                if (live->options().land) input->strike_click(*live, sim::tactical::LandStrikeKind::bombing_run);
                else input->special_weapon_click(*live);
            });
            hud->set_beacon_handler([input, live] { input->beacon_click(*live); });
            hud->set_superlaser_handler([input, live] { input->superlaser_click(*live); });
            TacticalHud* switch_hud = hud.get();
            hud->set_superweapon_handler([input, live, switch_hud] { input->superweapon_click(*live, switch_hud->superweapon_art()); });
            hud->set_gift_handler([input, live](const sim::SeatId recipient) { input->gift_click(recipient, *live); });
            hud->set_order_handler([input, live](const std::string_view name) {
                const ui::OrderMode mode = name == "attack" ? ui::OrderMode::attack
                    : name == "attack_move" ? ui::OrderMode::attack_move : name == "guard" ? ui::OrderMode::guard
                    : name == "waypoint" ? ui::OrderMode::waypoint : name == "move" ? ui::OrderMode::move : ui::OrderMode::none;
                input->command_click(mode, name == "stop", *live, ui::CommandOrigin::hud_button);
            });
        }
        sync_battle_hud();
    }
    // #425: the live battle's selection fills the command bar's unit cards, and a card click
    // changes the selection (presentation only).
    if (battle) {
        battle->set_ping_view([ping_hud = hud.get()] { return ping_hud->ping_free_view(); });
        battle->set_world_group_fonts(hud->world_group_font(true), hud->world_group_font(false));
        if (EawrUnitCards* cards = hud->unit_cards()) {
            BattleInput* input = battle.get();
            battle->set_card_slots(cards->slot_count());
            if (live_session) {
                LiveSessionView* live = live_session.get();
                cards->set_click([this, input, live](const std::size_t slot, const bool shift) {
                    // #530 PU-60: while the station is the production object the slots are its
                    // build buttons, and a click buys. LC-98: an occupant's card releases that occupant.
                    const auto occupant = presentation::ui::passenger_click(passenger_cards.layout,
                        passenger_cards.display, slot);
                    if (occupant) {
                        input->release_occupant(passenger_cards.hosts.at(*occupant), *occupant, *live);
                    } else if (input->production_station()) {
                        static_cast<void>(input->build_click(slot, *live));
                    } else {
                        input->card_click(slot, shift, *live);
                    }
                    sync_cards();
                });
            }
            if (live_session) {
                const LiveSessionView* live = live_session.get();
                cards->set_clock([live]() {
                    // Card clicks use wall time when interactive, presented time in a driven run.
                    if (live->options().real_time) {
                        using clock = std::chrono::steady_clock;
                        static const clock::time_point start = clock::now();
                        return std::chrono::duration<double>(clock::now() - start).count();
                    }
                    return live->presented_tick() / static_cast<double>(sim::tactical::logical_frames_per_second);
                });
            }
            battle->set_card_point([cards](const std::size_t slot) -> std::optional<std::array<float, 2>> {
                const auto rect = cards->slot_rect(slot);
                if (!rect) return std::nullopt;
                const Vector2 centre = rect->get_center();
                return std::array<float, 2>{centre.x, centre.y};
            });
        }
    }
    if (battle && live_session && space && hud->hero_tray() != nullptr) {
        hud->hero_tray()->set_click([this](const EawrHeroTray::Tray tray, const EawrHeroTray::Icon& icon,
                                         const bool right, const bool double_click) {
            if (!battle || !live_session || !space) return;
            battle->hero_click(icon.hero, tray == EawrHeroTray::Tray::hostile, right, double_click,
                               *live_session, *space);
            sync_cards();
        });
        // #9412: the automatic-ability glow runs on game time, so a paused game freezes it.
        const LiveSessionView* live = live_session.get();
        hud->hero_tray()->set_game_clock([live]() {
            return live->presented_tick() / static_cast<double>(sim::tactical::logical_frames_per_second);
        });
    }
    // #454: an ability button's release becomes the battle input's ability request (a report line
    // until #76); scripted ability=N gestures find the N-th shown button.
    if (battle && live_session) {
        battle->set_ability_icon([this](const ui::CardUnit& unit, const bool second) -> std::string_view {
            return hud ? std::string_view(hud->ability_button_icon(unit.type, second ? unit.second_ability : unit.ability)) : std::string_view{};
        });
        if (EawrAbilityButtons* abilities = hud->ability_buttons()) {
            BattleInput* input = battle.get();
            const LiveSessionView* live = live_session.get();
            TacticalHud* ability_hud = hud.get();
            abilities->set_click([input, live, ability_hud](const std::size_t index, const bool right) {
                static_cast<void>(input->ability_click(index, right, *live));
                ability_hud->set_ability_bar(input->ability_bar());
            });
            abilities->set_clock([live]() {
                if (live->options().real_time) {
                    using clock = std::chrono::steady_clock;
                    static const clock::time_point start = clock::now();
                    return std::chrono::duration<double>(clock::now() - start).count();
                }
                return live->presented_tick() / static_cast<double>(sim::tactical::logical_frames_per_second);
            });
            battle->set_ability_point([abilities](const std::size_t index) -> std::optional<std::array<float, 2>> {
                const auto rect = abilities->button_rect(index);
                if (!rect) return std::nullopt;
                const Vector2 centre = rect->get_center();
                return std::array<float, 2>{centre.x, centre.y};
            });
        }
    }
    // #530 PU-63, PU-68: a release on a queued slot cancels that entry; a press on a pool slot
    // starts placing its type. Both reach the simulation only as commands.
    if (battle && live_session) {
        if (EawrProductionPanel* production = hud->production()) {
            BattleInput* input = battle.get();
            LiveSessionView* live = live_session.get();
            production->set_cancel([live](const std::size_t component, const std::uint64_t entry_id) {
                const bool upgrades = component < presentation::ui::queue_slot_count;
                const auto queue = upgrades ? sim::tactical::BuildQueue::upgrades : sim::tactical::BuildQueue::units;
                static_cast<void>(live->cancel_build(queue, entry_id));
            });
            production->set_pick([this, input](const std::size_t slot) {
                if (!live_session->reinforcement_allowed() || (input->placing() && !input->placement_held())
                    || slot >= pool_types.size()) return;
                input->replace_held();
                if (live_session->economy().campaign && (slot >= pool_tokens.size()
                    || !live_session->select_campaign_reinforcement(pool_tokens[slot]))) return;
                input->begin_placement(pool_types[slot], *live_session);
            });
            production->set_open([live] { live->reinforcement_feedback(LiveSessionView::ReinforcementFeedback::Kind::pane); });
            input->set_reinforce_key([this] {
                if (EawrProductionPanel* panel = hud ? hud->production() : nullptr) panel->press_reinforce();
            });
            production->set_drag([input](const Vector2 point) { input->placement_move({point.x, point.y}); },
                [input, live](const Vector2 point) { input->placement_drop({point.x, point.y}, *live); },
                [input, live](const Vector2 point, const bool pressed) { input->placement_right({point.x, point.y}, pressed, *live); },
                [live](const double detents) { static_cast<void>(live->rotate_reinforcement(detents)); });
        }
    }
    // #455 MM-11: a left press or drag on the minimap looks at the point; a right click orders the
    // selection there. Both are presentation or player commands only.
    if (battle && live_session && space && hud->minimap() != nullptr) {
        BattleInput* input = battle.get();
        LiveSessionView* live = live_session.get();
        SpaceEnvironment* battle_space = space.get();
        TacticalHud* minimap_hud = hud.get();
        hud->set_minimap_handlers(
            [battle_space, input](const double x, const double y, const bool double_click) {
                input->tether_minimap_click(double_click); // TT-10: a double click on the minimap ends a tethered camera
                battle_space->live_camera_focus(static_cast<float>(x), static_cast<float>(y));
            },
            [input, live](const double x, const double y, const bool double_click) {
                static_cast<void>(input->minimap_move(x, y, double_click, *live));
            });
        battle->set_minimap_point([minimap_hud](const double x, const double y) { return minimap_hud->minimap_point(x, y); });
    } else if (battle && live_session && land_population && live_session->land_terrain() && hud->minimap()
               && !options.attract && !live_session->multiplayer() && !options.borrowed_battle) {
        // The HUD converts to source coordinates using the last published radar
        // extents. Never use its initial placeholder square for a land gesture.
        const auto enabled = [this] {
            return minimap_syncs != 0 && !completed && !story_controls_locked && !menu_open
                && live_session->phase() == LiveSessionView::Phase::running && !battle->placing();
        };
        hud->set_minimap_handlers(
            [this, enabled](const double x, const double y, const bool double_click) {
                if (!enabled() || !map_camera || !map_camera->active() || map_camera->free_active()
                    || map_camera->controller().capture_locked()) return;
                LandBattleCamera view(camera, map_camera.get());
                battle->land_minimap_look(x, y, double_click, *live_session, view);
            },
            [this, enabled](const double x, const double y, const bool double_click) {
                if (enabled()) static_cast<void>(battle->minimap_move(x, y, double_click, *live_session));
            });
        battle->set_minimap_point([this](const double x, const double y) { return hud->minimap_point(x, y); });
    }
    return true;
}

void MapMode::State::fill_type_names() {
    if (!minimap_type_names.empty() || !live_session || live_session->tables() == nullptr) return;
    for (const units::UnitType& type : live_session->tables()->units) minimap_type_names.emplace(battle::type_id(type.id), type.id);
    for (const auto& type : live_session->tables()->obstacles) minimap_type_names.emplace(battle::type_id(type.id), type.id);
    if (live_options.land) {
        const auto& companies = live_session->tables()->land_companies;
        for (std::size_t index = 0; index < companies.size(); ++index)
            minimap_land_companies.emplace(battle::type_id(companies[index].id), index);
    }
    // #530: the station build lists also name objects outside the unit tables (the upgrades, PU-20),
    // so their build buttons find their Icon_Name.
    for (const units::UnitType& type : live_session->tables()->units) {
        for (const auto& group : type.production.buildable) {
            for (const std::string& name : group.types) minimap_type_names.emplace(battle::type_id(name), name);
        }
    }
}

namespace {
// Runs apply_view_only() when a sync returns, whichever way it returns.
template <class Owner> struct ViewOnlyApply final {
    Owner& state;
    ~ViewOnlyApply() { state.apply_view_only(); }
};
} // namespace

void MapMode::State::apply_view_only() {
    if (hud && live_session && live_session->view_only()) hud->set_view_only(true);
}

void MapMode::State::note_panel_sync() {
    ++panel_syncs;
    if (!hud || hud->shell_shown()) return;
    ++panel_syncs_hidden;
    ++hidden_panel_syncs;
}

bool MapMode::State::command_panels_update() const {
    return presentation::ui::command_panels_update(hud->shell_shown(), space && space->live_camera_movie());
}

// The panels that show the current selection: order buttons, cards or build menu, ability bar. They keep nothing from the
// states they were not given, so a hidden shell needs none of this. The research dock (observed completion order) and the
// hero tray (its glow runs from the first active frame) do, and stay in sync_cards().
void MapMode::State::sync_command_cards() {
    note_panel_sync();
    if (live_session && live_session->order_input()) {
        const auto mode = live_session->order_input()->mode();
        const bool orders_enabled = !live_options.land
            || (!live_session->view_only() && battle->local_order_selection(*live_session));
        hud->set_order_mode(mode == ui::OrderMode::attack ? "attack" : mode == ui::OrderMode::attack_move ? "attack_move"
            : mode == ui::OrderMode::waypoint ? "waypoint" : mode == ui::OrderMode::guard ? "guard" : mode == ui::OrderMode::move ? "move" : "",
            orders_enabled);
    }
    passenger_cards = {}; // LC-98: a click releases only through a card this pass shows
    if (battle->production_station()) {
        if (EawrUnitCards* cards = hud->unit_cards(); cards && production_menu_cache.refresh(battle->build_buttons())) {
            if (production_menu_cache.layout_changed || !cards->update_build_states(battle->build_buttons())) {
                fill_type_names();
                std::vector<EawrUnitCards::Card> buttons;
                for (const presentation::ui::BuildButton& button : battle->build_buttons()) {
                    EawrUnitCards::Card card;
                    card.slot = button.slot;
                    const auto name = minimap_type_names.find(button.type);
                    card.type = name != minimap_type_names.end() ? name->second : std::to_string(button.type);
                    card.price = button.price;
                    // PU-62: an option the session never builds (PU-20) carries no price; show the listed one.
                    if (button.price == 0) card.price = hud->listed_build_cost(card.type).value_or(0);
                    card.room = button.room;
                    card.disabled = !button.enabled;
                    card.build_frames = button.build_frames;
                    card.pad = button.pad;
                    card.cooldown_progress = button.cooldown_progress;
                    card.disabled_reason = button.disabled_reason;
                    buttons.push_back(std::move(card));
                }
                cards->show(std::move(buttons), {});
            }
        }
    } else {
        production_menu_cache.close();
        // LC-98: the selected host's occupants get cards of their own. They are never part of the input
        // selection, ability groups or the orderable card list; a click on one only releases it.
        const auto* snapshot = live_session ? live_session->battle_frame().latest.get() : nullptr;
        const auto selected = battle->card_units();
        if (snapshot && !snapshot->land_passengers().empty() && selected.size() == 1
            && hud->unit_cards() && live_session->tables()) {
            fill_type_names();
            const auto& roots = live_session->squadron_of();
            const auto here = [&](const sim::tactical::LandPassengerView& passenger) {
                const auto root = roots.find(passenger.host);
                return passenger.host == selected.front().id || (root != roots.end() && root->second == selected.front().id);
            };
            // The owner of the host sees every occupant; an ally only on a host that holds one of their own.
            const bool visible = live_session->can_control(selected.front().id)
                || std::any_of(snapshot->land_passengers().begin(), snapshot->land_passengers().end(),
                    [&](const auto& passenger) { return here(passenger) && passenger.owner == live_session->local_player(); });
            std::vector<ui::CardUnit> occupants;
            for (const auto& passenger : snapshot->land_passengers()) {
                if (!visible || !here(passenger)) continue;
                ui::CardUnit card;
                card.id = passenger.entrant;
                const auto company = minimap_land_companies.find(passenger.type);
                // L-2: a rider without a team is one unit, so its card names its body, not the company bought.
                const auto identity = company != minimap_land_companies.end()
                    ? ui::land_card_team(live_session->tables()->land_companies[company->second]) : std::nullopt;
                if (identity) {
                    card.type = *identity;
                } else {
                    const auto body = company != minimap_land_companies.end() && !passenger.bodies.empty()
                        ? passenger.bodies.front().type : passenger.type;
                    const auto name = minimap_type_names.find(body);
                    if (name == minimap_type_names.end()) continue;
                    card.type = name->second;
                }
                double total = 0.0;
                std::size_t count = 0;
                for (const auto& body : passenger.bodies) {
                    if (body.max_hull.raw() <= 0) continue;
                    total += std::clamp(to_double(body.hull) / to_double(body.max_hull), 0.0, 1.0);
                    ++count;
                }
                if (count) card.health = total / static_cast<double>(count);
                occupants.push_back(std::move(card));
                passenger_cards.hosts.emplace(passenger.entrant, passenger.host);
            }
            if (!occupants.empty()) {
                passenger_cards.layout = battle->card_layout();
                passenger_cards.display.assign(selected.begin(), selected.end());
                ui::add_passenger_cards(passenger_cards.layout, passenger_cards.display, occupants,
                    hud->unit_cards()->slot_count());
            }
        }
        if (!passenger_cards.display.empty())
            hud->set_unit_cards(passenger_cards.layout, passenger_cards.display);
        else
            hud->set_unit_cards(battle->card_layout(), battle->card_units());
    }
    hud->set_ability_bar(battle->ability_bar());
}

void MapMode::State::sync_cards() {
    const ViewOnlyApply<State> view_only_apply{*this};
    if (!hud || !battle) return;
    const auto* production_hover = hud->shell_shown() && hud->production()
        ? hud->production()->hovered_entry() : nullptr;
    hud->set_production_hover(production_hover);
    if (live_session) {
        FrameTimer roster_timer(perf_trace ? &hud_laps[hud_trace::roster] : nullptr, true);
        if (auto* chat = EawrMatchChat::active()) {
            if (live_session->multiplayer()) {
                const auto view = live_session->lan_view();
                chat->set_seat_colours(presentation::ui::match_chat::roster_peer_colours(view.roster,
                    [&](const auto player) { return live_session->player_colour(player); }));
            } else if (!options.chat_seats.empty()) {
                const auto* policy = live_session->roster_policy();
                viewer::galactic::update_battle_chat_colours(battle_chat_colours, options.chat_seats, policy, options.colour_seats,
                    [&](const auto seat, const auto owner) { return live_session->participant_colour(seat, owner); });
                chat->set_seat_colours(battle_chat_colours);
            }
        }
        const auto research = live_session->team_research_view();
        // Name lookup is shared with production; no unit/world census for the dock.
        fill_type_names();
        hud->set_team_dock(research, live_session->economy().upgrades, minimap_type_names);
        // The multiplayer roster follows the interface switch and starts hidden.
        if (ui::player_roster_available(live_session->multiplayer(), static_cast<bool>(options.shared_roster), hud->mp_roster_available())) {
            if (battle && battle->player_list_presses() != roster_presses_seen) {
                const auto presses = battle->player_list_presses() - roster_presses_seen;
                roster_presses_seen = battle->player_list_presses();
                roster_display_state = ui::advance_player_roster(roster_display_state, presses, static_cast<bool>(options.shared_roster));
            }
            auto rows = options.shared_roster ? options.shared_roster() : live_session->roster_rows();
            if (options.shared_roster) {
                const auto& snapshot = live_session->battle_frame().latest;
                const auto* policy = live_session->roster_policy();
                for (auto& row : rows) {
                    const sim::SeatId seat{row.seat_id};
                    auto owner = row.player;
                    if (policy) for (const auto& binding : policy->seats)
                        if (binding.seat == seat && binding.active) { owner = binding.player; break; }
                    if (const auto colour = live_session->participant_colour(seat, owner)) row.colour = colour;
                    if (snapshot) for (const auto& player : snapshot->players()) {
                        if (player.player_id != owner) continue;
                        row.team = player.team_id;
                        row.has_team = !player.neutral;
                        if (!row.spectator) row.ally = row.local || snapshot->relations().allied(live_session->local_player(), owner);
                        break;
                    }
                }
            }
            hud->set_mp_roster(rows, roster_display_state == ui::PlayerRosterView::full,
                roster_display_state != ui::PlayerRosterView::hidden && !InterfaceSwitch::instance().hidden());
        }
    }
    SumLapTimer lap(hud_lap_slots());
    if (command_panels_update()) sync_command_cards();
    lap.mark(hud_trace::cards);
    // #944 (WHE-44): the hero tray follows the snapshot; its icons are rebuilt only when the roster changed.
    if (hud->hero_tray() != nullptr && live_session) {
        battle->refresh_heroes(*live_session);
        if (hero_tray_revision != battle->hero_revision()) {
            hero_tray_revision = battle->hero_revision();
            fill_type_names();
            const auto icons = [&](const std::vector<presentation::ui::HeroEntry>& entries) {
                std::vector<EawrHeroTray::Icon> out;
                out.reserve(entries.size());
                for (const presentation::ui::HeroEntry& entry : entries) {
                    const auto name = minimap_type_names.find(entry.type);
                    out.push_back({name != minimap_type_names.end() ? name->second : std::to_string(entry.type), entry.health, 0,
                                   entry.automatic, entry.hero, entry.represented});
                }
                return out;
            };
            hud->set_hero_tray(icons(battle->hero_roster().friendly), icons(battle->hero_roster().hostile));
        }
    }
    lap.mark(hud_trace::heroes);
    const bool dock_hover = hud->team_dock_hovered();
    bool ability_hover{};
    if (auto* abilities = hud->ability_buttons(); abilities && hud->shell_shown() && !dock_hover && !production_hover) {
        if (const auto index = abilities->hovered_button()) {
            const auto& button = abilities->bar().buttons[*index];
            if (!button.units.empty()) {
                const auto& units = battle->card_units();
                const auto source = std::find_if(units.begin(), units.end(), [&](const auto& unit) {
                    return unit.id == button.units.front();
                });
                if (source != units.end()) {
                    hud->set_ability_hover(source->type, button.ability, button.component);
                    ability_hover = true;
                }
            }
        }
    }
    if (hud->unit_cards() && !ability_hover && !dock_hover && !production_hover) {
        const auto hovered = hud->shell_shown() ? battle->encyclopedia_unit() : std::nullopt;
        // A model hover describes the member that supplied the pick volume.
        // Its squadron icon and selection card still describe the whole group.
        const auto identity = hovered
            ? std::optional(hovered->part != sim::invalid_entity_id
                ? std::pair{hovered->part, hovered->part_type} : std::pair{hovered->entity, hovered->type})
            : std::nullopt;
        if (identity != encyclopedia_world_hover || encyclopedia_ui_hover) {
            encyclopedia_world_hover = identity;
            const auto name = identity ? minimap_type_names.find(identity->second) : minimap_type_names.end();
            hud->set_world_hover(identity && name != minimap_type_names.end()
                ? std::optional(std::pair{static_cast<std::uint64_t>(identity->first), name->second}) : std::nullopt);
        }
    }
    encyclopedia_ui_hover = ability_hover || dock_hover || production_hover != nullptr;
    lap.mark(hud_trace::encyclopedia);
}

void MapMode::State::sync_production() {
    const ViewOnlyApply<State> view_only_apply{*this};
    if (!hud || !live_session || hud->production() == nullptr) return;
    const LiveSessionView& live = *live_session;
    const bool movie = space && space->live_camera_movie();
    const bool allowed = presentation::ui::reinforcement_available(live.reinforcement_allowed(), overview_ui.tactical_shell, movie);
    if ((!allowed || movie) && battle->placing()) battle->cancel();
    const auto* ledger = live.local_economy();
    const presentation::ui::ReinforcementPaneEvents events{allowed,
        !ledger || (ledger->pool.empty() && ledger->reserves.empty()), live.reinforcement_notifications()};
    if (!presentation::ui::production_panel_update(hud->shell_shown(), movie, pane_events, events)) return;
    pane_events = events;
    note_panel_sync();
    fill_type_names();
    const auto name_of = [this](const sim::tactical::TypeId type) {
        const auto name = minimap_type_names.find(type);
        return name != minimap_type_names.end() ? name->second : std::to_string(type);
    };
    auto& view = production_view;
    if (live_options.land) view.tactical_tech.reset();
    view.garrison_progress.reset();
    if (const auto* timer = live.local_garrison_timer()) {
        view.garrison_progress = presentation::ui::hud_timer_progress(
            static_cast<std::uint64_t>(std::max(0.0, live.presented_tick())), timer->due_frame, timer->duration_frames);
    }
    view.notifications = live.reinforcement_notifications();
    view.notification_seconds = live.reinforcement_notification_tick() / sim::tactical::logical_frames_per_second;
    view.reinforcement_allowed = allowed;
    view.tactical_population.clear();
    // #7190: the simulation's reason for the last refused drop, for four seconds.
    view.refusal.clear();
    if (const auto& refusal = live.reinforcement_refusal()) {
        const auto presented = static_cast<std::uint64_t>(std::max(0.0, live.presented_tick()));
        if (presented >= refusal->tick && presented - refusal->tick <= presentation::ui::reinforcement_refusal_frames)
            view.refusal = std::string(presentation::ui::reinforcement_refusal_label(refusal->reason));
    }
    if (const sim::tactical::EconomyView* economy = live.local_economy()) {
        // Queue identities change only on purchase, cancellation or completion. Keep the
        // owned names and vectors between frames; progress and its short label update in place.
        if (production_queues != economy->queues) {
            production_queues = economy->queues;
            view.queue.clear();
            for (const auto& slot : presentation::ui::layout_build_queue(economy->queues, 0, live.economy().max_queue))
                view.queue.push_back({slot.component, name_of(slot.type), slot.progress, slot.percent, slot.entry_id,
                    slot.count, slot.hidden, slot.refund, presentation::ui::build_tray::stack_queue(live.economy().max_queue)});
        }
        const auto presented_frame = static_cast<std::uint64_t>(std::max(0.0, live.presented_tick()));
        for (auto& slot : view.queue) {
            if (!slot.percent) continue;
            const auto kind = slot.component < presentation::ui::queue_slot_count
                ? sim::tactical::BuildQueue::upgrades : sim::tactical::BuildQueue::units;
            const auto& front = economy->queues[static_cast<std::size_t>(kind)].front();
            const auto left = front.complete_frame > presented_frame ? front.complete_frame - presented_frame : 0U;
            const auto remaining = std::min<std::uint64_t>(left, front.frames);
            slot.progress = front.frames > 0 ? static_cast<double>(front.frames - remaining) / static_cast<double>(front.frames) : 0.0;
            std::array<char, 4> label{};
            const auto percent = live_options.land
                ? presentation::ui::queue_front_percent(front.frames - remaining, front.frames, 0)
                : static_cast<std::uint32_t>(slot.progress * 100.0);
            const auto formatted = std::to_chars(label.data(), label.data() + label.size() - 1, percent);
            *formatted.ptr = '%';
            slot.percent->assign(label.data(), static_cast<std::size_t>(formatted.ptr - label.data()) + 1);
        }
        view.credits = presentation::ui::credits_text(economy->credits);
        // #9403: shown like the galaxy reserve readout (digit-grouped with the engine's localized separator, GHUD-S63).
        // The credit glyph is "$" in the authored face (CARD-14; FoC has no i_icon_money_big.tga archive entry), as on the galaxy reserve.
        view.credits_shown = "$ " + eawr::viewer::galactic::grouped_number(*view.credits, hud_options ? hud_options->language : std::string("english"));
        // HCB-61: use lobby faction identity for allies. The multiplayer rules do not ask for the Consortium.
        const auto faction = live.local_faction();
        if (live_options.land) {
            if (live_options.fixture == "skirmish" && !live.view_only()) {
                const auto level = live.team_research_view().land_displayed_tech(economy->tech_level, [&](const auto player) {
                    return !faction.empty() && core::iequals(faction, live.player_faction(player));
                });
                view.tactical_tech = presentation::ui::TacticalTechView{
                    static_cast<std::int32_t>(level), false, true, false};
            }
        } else {
            // Campaign space uses the host's adjusted level. Space skirmishes keep the hidden label.
            const bool campaign_label = options.campaign_displayed_tech.has_value() && space;
            view.tactical_tech = presentation::ui::TacticalTechView{
                campaign_label ? static_cast<std::int32_t>(*options.campaign_displayed_tech)
                               : static_cast<std::int32_t>(economy->tech_level),
                options.campaign_hides_tech, !campaign_label, true};
        }
        // PU-21: a type's population value from the station menus.
        const auto population_of = [&live](const sim::tactical::TypeId type) {
            if (live.economy().campaign) for (const auto& [id, population] : live.economy().campaign_population)
                if (id == type) return population;
            for (const sim::tactical::StationMenu& menu : live.economy().menus) {
                if (const sim::tactical::BuildOption* option = menu.find(type)) return option->population;
            }
            return 0U;
        };
        // TM-10: pending drops leave the pane before execution. A refused land drop can
        // return as another type with the same population becomes pending between draws.
        const std::size_t pending = live.pending_reinforcements();
        const auto pending_key = live_options.land && pending != 0 ? live.pending_revision() : pending;
        // LC-48: acceptance retires a pending click before passenger shares exist.
        // Keep the displayed ceiling and the simulation's live capacity check separate.
        const auto population = live.pool_population(*economy);
        view.population = presentation::ui::population_text(population.displayed, economy->population_cap);
        view.tactical_population = view.population;
        if (production_pool_cache.refresh(*economy, pending_key, population.for_slots)) {
            const auto used = population.for_slots;
            const auto pool = live.economy().campaign
                ? presentation::ui::layout_campaign_pool(live.campaign_reinforcement_pool(), used, economy->population_cap)
                : presentation::ui::layout_pool(live.reinforcement_pool(), used, economy->population_cap, population_of);
            view.pool.clear();
            pool_types.clear();
            pool_tokens.clear();
            for (const auto& slot : pool) {
                view.pool.push_back({slot.slot, name_of(slot.type), slot.text, slot.enabled});
                pool_types.push_back(slot.type);
                pool_tokens.push_back(slot.token);
            }
            view.rows = presentation::ui::pool_rows(pool.size());
        }
    }
    hud->production()->show(view, live.presented_tick() / sim::tactical::logical_frames_per_second);
}

bool MapMode::State::cinematics_allowed() {
    if (in_game_cinematics) return *in_game_cinematics;
    if (!filesystem) return false;
    in_game_cinematics = true;
    if (const auto xml = data::load_document(*filesystem, "data/xml/gameconstants.xml")) {
        for (const auto& node : xml.value().root.children) {
            if (!core::iequals(node.name, "In_Game_Cinematics")) continue;
            data::tag_trace::used(&node);
            std::string_view value = node.raw_text;
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
            if (core::iequals(value, "false") || value == "0" || core::iequals(value, "no")) in_game_cinematics = false;
            break;
        }
    }
    return *in_game_cinematics;
}

std::vector<BattlecamCandidate> MapMode::State::movie_candidates() {
    if (!live_session || !space_population) return {};
    const auto& visible = live_session->visible_units();
    if (!movie_weights && filesystem) movie_weights = battlecam_weights(*filesystem);
    const auto tick = static_cast<std::uint64_t>(std::max(0.0, live_session->presented_tick()));
    const auto snapshot = live_session->snapshot_at(tick);
    const auto previous_snapshot = tick ? live_session->snapshot_at(tick - 1) : nullptr;
    const auto* tables = live_session->tables();
    if (!snapshot || !tables || !movie_weights) return {};
    std::map<sim::tactical::TypeId, const units::UnitType*> types;
    for (const auto& type : tables->units) types.emplace(battle::type_id(type.id), &type);
    std::map<sim::EntityId, const sim::tactical::TacticalInstance*> instances, previous;
    std::map<sim::EntityId, float> targets;
    for (const auto& instance : snapshot->instances()) {
        instances.emplace(instance.entity_id, &instance);
        const auto add_target = [&](const sim::EntityId id) {
            if (id) { targets[instance.entity_id] += 1.0F; targets[id] += 1.0F; }
        };
        add_target(instance.presentation_attack_target);
        for (const auto& turret : instance.hardpoint_turrets) add_target(turret.target);
    }
    if (previous_snapshot) for (const auto& instance : previous_snapshot->instances()) previous.emplace(instance.entity_id, &instance);
    std::optional<BattlecamMapBounds> map_bounds;
    if (space) if (const auto bounds = space->live_camera_bounds()) map_bounds = BattlecamMapBounds{bounds->min_x, bounds->max_x, bounds->min_y, bounds->max_y};
    std::vector<BattlecamCandidate> candidates;
    for (const auto& unit : visible) {
        const auto model = space_population->live_ship_box(unit.ship);
        if (const auto state = instances.find(unit.entity); state != instances.end()) {
            // Retail's subject rule: not a unit hidden in its arrival, nor one outside the map's own bounds (K1204b).
            if (!battlecam_subject_ok(unit.position[0], unit.position[1], state->second->arrival_hidden(), map_bounds))
                continue;
        }
        const auto info = types.find(unit.type);
        const auto state = instances.find(unit.entity);
        if (!model || info == types.end() || state == instances.end() || !info->second->movie_object
            || !info->second->locomotion || !state->second->durability || state->second->durability->hull.raw() <= 0) continue;
        if (std::any_of(info->second->category_mask.begin(), info->second->category_mask.end(),
            [](const auto& category) { return core::iequals(category, "Wall"); })) continue;
        const float x = (model->high[0] - model->low[0]) * 0.5F;
        const float y = (model->high[1] - model->low[1]) * 0.5F;
        const float z = (model->high[2] - model->low[2]) * 0.5F;
        float distance_squared{};
        if (const auto old = previous.find(unit.entity); old != previous.end()) for (std::size_t axis = 0; axis < 3; ++axis) {
            const float displacement = static_cast<float>(to_double(state->second->fixed_transform.rows[axis][3])
                - to_double(old->second->fixed_transform.rows[axis][3]));
            distance_squared += displacement * displacement;
        }
        const float power = info->second->ai_combat_power ? static_cast<float>(to_double(*info->second->ai_combat_power)) : 0.0F;
        const auto squadron = live_session->squadron_of().find(unit.entity);
        const auto selection_id = squadron == live_session->squadron_of().end() ? unit.entity : squadron->second;
        candidates.push_back({unit.entity, unit.type, state->second->presentation_attack_target,
            {x*x+y*y+z*z, power, static_cast<float>(unit.position[0]), static_cast<float>(unit.position[1]),
             static_cast<float>(to_double(state->second->durability->hull)), targets[unit.entity], std::sqrt(distance_squared)},
            battle && battle->selected(selection_id), 0.0F});
    }
    return candidates;
}

namespace {
[[nodiscard]] std::string_view shot_kind_name(const BattlecamShotKind kind) noexcept {
    switch (kind) {
    case BattlecamShotKind::chase: return "chase";
    case BattlecamShotKind::circle: return "circle";
    case BattlecamShotKind::flyby: return "flyby";
    case BattlecamShotKind::belly: return "belly";
    case BattlecamShotKind::floating: return "floating";
    case BattlecamShotKind::frigate: return "frigate";
    }
    return "";
}
} // namespace

bool MapMode::State::begin_movie_shot(const LiveSessionView::VisibleUnit& subject) {
    if (!space_population || !live_session || !live_session->tables()) return false;
    const auto box = space_population->live_ship_box(subject.ship);
    if (!box) return false;
    std::array<float, 3> extents{};
    for (std::size_t i = 0; i < 3; ++i) extents[i] = (box->high[i] - box->low[i]) * 0.5F;
    if (!(extents[0]*extents[0] + extents[1]*extents[1] + extents[2]*extents[2] > 0.0F)) return false;
    BattlecamCategory category;
    movie_tec.reset();
    movie_hardpoint.reset();
    movie_frigate_target = 0;
    std::optional<std::array<float, 3>> frigate_target_extents;
    sim::EntityId transfer_target{};
    movie_anchor = {static_cast<float>(subject.position[0]), static_cast<float>(subject.position[1]),
                    static_cast<float>(subject.position[2])};
    movie_elapsed = 0.0;
    movie_lag.reset();
    movie_overshoot.reset();
    movie_pose_guard.reset();
    movie_subject_cache.reset();
    movie_subject_unit.reset();
    movie_target_cache.reset();
    movie_hardpoint_distance = 0.0F;
    movie_hardpoint_extent = 0.0F;
    movie_auto_fov = {};
    movie_base_fov = BattlecamAutoFov::fallback_degrees;
    if (space) { // BCAM-14: the game's field of view as the shot begins
        if (const auto drawn = space->live_camera_frame()) movie_base_fov = BattlecamAutoFov::game_degrees_from_vertical(drawn->vertical_fov_degrees);
    }
    movie_shake_seed = movie_random.next();
    for (const auto& type : live_session->tables()->units) {
        if (battle::type_id(type.id) != subject.type) continue;
        if (!type.glory_cinematics.empty() && filesystem) {
            const auto& name = type.glory_cinematics[movie_random.next() % type.glory_cinematics.size()];
            if (const auto bytes = filesystem->open("Data/Art/Cinematics/" + name))
                movie_tec = parse_battlecam_tec(bytes.value());
            if (movie_tec) {
                for (std::size_t row = 0; row < 3; ++row) for (std::size_t col = 0; col < 3; ++col)
                    movie_tec_rotation[row][col] = static_cast<float>(to_double(box->model_to_world.rows[row][col]));
                movie_shot.duration = static_cast<float>(movie_tec->duration) / 30.0F;
                return true;
            }
        }
        const auto snapshot = live_session->snapshot_at(static_cast<std::uint64_t>(std::max(0.0, live_session->presented_tick())));
        if (snapshot) {
            const auto instance = std::find_if(snapshot->instances().begin(), snapshot->instances().end(),
                [&](const auto& item) { return item.entity_id == subject.entity; });
            if (instance != snapshot->instances().end()) {
                const auto& visible = live_session->visible_units();
                const auto transfer = std::find_if(visible.begin(), visible.end(),
                    [&](const auto& unit) { return unit.entity == instance->presentation_attack_target; });
                if (transfer != visible.end() && frigate_target_eligible(static_cast<float>(subject.yaw),
                    static_cast<float>(transfer->yaw), static_cast<float>(transfer->position[0] - subject.position[0]),
                    static_cast<float>(transfer->position[1] - subject.position[1]))) {
                    if (const auto target_box = space_population->live_ship_box(transfer->ship)) {
                        std::array<float, 3> half{};
                        for (std::size_t axis = 0; axis < 3; ++axis)
                            half[axis] = (target_box->high[axis] - target_box->low[axis]) * 0.5F;
                        frigate_target_extents = half;
                        transfer_target = transfer->entity;
                    }
                }
                std::vector<MovieHardpoint> hardpoints;
                for (const auto& weapon : instance->hardpoint_turrets) {
                    if (!weapon.available || !weapon.target || weapon.hardpoint >= type.hardpoints.size()) continue;
                    if (instance->durability && weapon.hardpoint < instance->durability->hardpoints.size()
                        && !instance->durability->hardpoints[weapon.hardpoint].enabled) continue;
                    const auto& hardpoint = type.hardpoints[weapon.hardpoint];
                    if (!hardpoint.fire_a.owner_bone_index || !hardpoint.attachment.owner_bone_index) continue;
                    const auto target = std::find_if(visible.begin(), visible.end(),
                        [&](const auto& unit) { return unit.entity == weapon.target; });
                    if (target == visible.end() || !space_population->live_ship_box(target->ship)) continue;
                    const auto fire = space_population->live_bone_frame(subject.entity, *hardpoint.fire_a.owner_bone_index);
                    const auto anchor = space_population->live_bone_frame(subject.entity, *hardpoint.attachment.owner_bone_index);
                    if (!fire || !anchor || !fire->visible || !anchor->visible) continue;
                    std::array<float, 3> direction{};
                    for (std::size_t axis = 0; axis < 3; ++axis)
                        direction[axis] = static_cast<float>(to_double(fire->transform.rows[axis][0]));
                    if (!hardpoint_camera_offset(direction)) continue;
                    hardpoints.push_back({*hardpoint.fire_a.owner_bone_index, *hardpoint.attachment.owner_bone_index, weapon.target});
                }
                if (!hardpoints.empty()) {
                    movie_hardpoint = hardpoints[movie_random.next() % hardpoints.size()];
                    movie_shot.duration = static_cast<float>(120U + movie_random.next() % 61U) / 30.0F;
                    movie_auto_fov = BattlecamAutoFov::make(movie_random.next(), movie_shot.duration * 30.0F); // BCAM-30
                    return true;
                }
            }
        }
        for (const auto& value : type.category_mask) {
            category.fighter = category.fighter || core::iequals(value, "Fighter");
            category.bomber = category.bomber || core::iequals(value, "Bomber");
            category.corvette = category.corvette || core::iequals(value, "Corvette");
            category.frigate = category.frigate || core::iequals(value, "Frigate");
        }
        category.no_belly = battlecam_belly_excluded(type.id);
        break;
    }
    movie_shot = make_battlecam_shot(extents, category, movie_random, frigate_target_extents);
    if (movie_shot.kind == BattlecamShotKind::frigate) movie_frigate_target = transfer_target;
    return true;
}

std::optional<BattlecamSubjectPose> MapMode::State::movie_target_pose(const sim::EntityId entity) const {
    std::optional<BattlecamSubjectPose> live;
    const auto& visible = live_session->visible_units();
    const auto found = std::find_if(visible.begin(), visible.end(), [entity](const auto& unit) { return unit.entity == entity; });
    if (found != visible.end()) {
        if (const auto box = space_population->live_ship_box(found->ship)) {
            BattlecamSubjectPose pose{found->position, {}, 0.0F};
            float length_squared{};
            for (std::size_t row = 0; row < 3; ++row) {
                const float extent = (box->high[row] - box->low[row]) * 0.5F;
                length_squared += extent * extent;
                for (std::size_t col = 0; col < 3; ++col) pose.rotation[row][col] = to_double(box->model_to_world.rows[row][col]);
            }
            pose.extent = std::sqrt(length_squared);
            live = pose;
        }
    }
    std::optional<std::array<double, 3>> tracked;
    const auto& frames = live_session->unit_frames();
    if (const auto drawn = frames.find(entity); drawn != frames.end())
        tracked = std::array<double, 3>{drawn->second.position[0], drawn->second.position[1], drawn->second.position[2]};
    const auto resolution = resolve_battlecam_subject(live, tracked, movie_target_cache);
    if (resolution.source == BattlecamSubjectSource::none) return std::nullopt;
    movie_target_cache = resolution.pose;
    return resolution.pose;
}

std::optional<AttractCameraPose> MapMode::State::movie_pose(const LiveSessionView::VisibleUnit& subject,
    const std::optional<RotationMatrix>& held_rotation) const {
    if (movie_hardpoint && !movie_preview) {
        const auto fire = space_population->live_bone_frame(subject.entity, movie_hardpoint->fire_bone);
        const auto anchor = space_population->live_bone_frame(subject.entity, movie_hardpoint->attachment_bone);
        const auto target = movie_target_pose(movie_hardpoint->target);
        if (!fire || !anchor || !fire->visible || !anchor->visible || !target) return std::nullopt;
        std::array<float, 3> forward{};
        for (std::size_t i = 0; i < 3; ++i) forward[i] = static_cast<float>(to_double(fire->transform.rows[i][0]));
        const auto offset = hardpoint_camera_offset(forward);
        if (!offset) return std::nullopt;
        std::array<float, 3> source{};
        for (std::size_t i = 0; i < 3; ++i) source[i] = static_cast<float>(to_double(anchor->transform.rows[i][3])) + (*offset)[i];
        source = movie_lag.step(source, battlecam_hardpoint_lag, movie_elapsed); // BCAM-24: position only, the aim stays exact
        std::array<float, 3> hardpoint_aim{static_cast<float>(target->position[0]), static_cast<float>(target->position[1]),
            static_cast<float>(target->position[2])};
        movie_hardpoint_distance = std::hypot(hardpoint_aim[0] - source[0], hardpoint_aim[1] - source[1], hardpoint_aim[2] - source[2]);
        movie_hardpoint_extent = target->extent; // BCAM-30: the target box half-extent length the auto field of view measures
        const auto hardpoint_shake = battlecam_hardpoint_shake(); // BCAM-25
        BattlecamShake::apply(source, hardpoint_aim,
            hardpoint_shake.offset(movie_shake_seed, static_cast<float>(movie_elapsed), movie_shot.duration));
        const auto eye = presentation::space::render_from_source({source[0], source[1], source[2]});
        const auto aim = presentation::space::render_from_source({hardpoint_aim[0], hardpoint_aim[1], hardpoint_aim[2]});
        return AttractCameraPose{{eye.x, eye.y, eye.z}, {aim.x, aim.y, aim.z}};
    }
    // A subject not in the visible set carries its held rotation; its (stale) ship slot is not read (battlecam_subject.hpp).
    const auto frame = select_subject_rotation(held_rotation, [&]() -> std::optional<RotationMatrix> {
        const auto box = space_population->live_ship_box(subject.ship);
        if (!box) return std::nullopt;
        RotationMatrix rotation{};
        for (std::size_t row = 0; row < 3; ++row)
            for (std::size_t col = 0; col < 3; ++col) rotation[row][col] = to_double(box->model_to_world.rows[row][col]);
        return rotation;
    });
    if (!frame) return std::nullopt;
    if (!movie_preview && !movie_tec && movie_shot.kind == BattlecamShotKind::frigate) {
        const auto target = movie_target_pose(movie_frigate_target);
        if (!target) return std::nullopt;
        const RotationMatrix& subject_frame = *frame;
        const float t = std::clamp(static_cast<float>(movie_elapsed) / movie_shot.duration, 0.0F, 1.0F);
        const auto point = [](const auto& position, const RotationMatrix& frame, const auto& offset) {
            std::array<float, 3> result{};
            for (std::size_t row = 0; row < 3; ++row) {
                result[row] = static_cast<float>(position[row]);
                for (std::size_t col = 0; col < 3; ++col) result[row] += static_cast<float>(frame[row][col]) * offset[col];
            }
            return result;
        };
        const auto start = point(subject.position, subject_frame, movie_shot.start);
        const auto middle = point(subject.position, subject_frame, movie_shot.middle);
        const auto end = point(target->position, target->rotation, movie_shot.end);
        std::array<float, 3> eye{}, aim{};
        const float phase = t < 0.5F ? t * 2.0F : (t - 0.5F) * 2.0F;
        for (std::size_t i = 0; i < 3; ++i) {
            const float from = t < 0.5F ? start[i] : middle[i];
            const float to = t < 0.5F ? middle[i] : end[i];
            eye[i] = from + (to - from) * phase;
            aim[i] = static_cast<float>(subject.position[i] + (target->position[i] - subject.position[i]) * t);
        }
        eye = movie_lag.step(eye, movie_shot.lag(), movie_elapsed); // BCAM-24
        if (const auto overshoot = movie_shot.overshoot()) aim = movie_overshoot.step(aim, *overshoot, movie_elapsed); // BCAM-27
        if (const auto shake = movie_shot.shake()) // BCAM-25
            BattlecamShake::apply(eye, aim, shake->offset(movie_shake_seed, static_cast<float>(movie_elapsed), movie_shot.duration));
        const auto rendered_eye = presentation::space::render_from_source({eye[0], eye[1], eye[2]});
        const auto rendered_aim = presentation::space::render_from_source({aim[0], aim[1], aim[2]});
        return AttractCameraPose{{rendered_eye.x, rendered_eye.y, rendered_eye.z}, {rendered_aim.x, rendered_aim.y, rendered_aim.z}};
    }
    std::array<float, 3> offset{};
    std::array<float, 3> target_offset{};
    // #6563: the ordinary shots and the C-key preview turn their offsets by the subject's rotation low-passed in time, so the
    // tick-rate steps of a fighter's turn rate do not kick the eye (battlecam_rotation_filter.hpp). A TEC sequence keeps its
    // fixed rotation; hardpoint and frigate shots (capital ships) returned above and are unchanged.
    RotationMatrix subject_rotation{};
    if (!movie_tec || movie_preview) {
        if (movie_rotation_subject != subject.entity) {
            movie_rotation_filter.reset();
            movie_rotation_subject = subject.entity;
        }
        subject_rotation = *frame;
        subject_rotation = movie_rotation_filter.evaluate(subject_rotation, movie_rotation_dt);
        if (movie_preview)
            for (std::size_t row = 0; row < 3; ++row)
                for (std::size_t col = 0; col < 3; ++col) preview_rotation[row][col] = static_cast<float>(subject_rotation[row][col]);
    }
    if (movie_preview) {
        offset = preview_offset(preview_distance, preview_azimuth, preview_elevation);
    } else if (movie_tec) {
        offset = tec_position(movie_tec->camera, static_cast<float>(movie_elapsed * 30.0));
        target_offset = tec_position(movie_tec->target, static_cast<float>(movie_elapsed * 30.0));
    } else { offset = movie_shot.at(static_cast<float>(movie_elapsed)); target_offset = movie_shot.target; }
    std::array<float, 3> source{}, target{};
    for (std::size_t row = 0; row < 3; ++row) {
        const bool floating = !movie_preview && !movie_tec && movie_shot.kind == BattlecamShotKind::floating;
        source[row] = floating ? movie_anchor[row] : static_cast<float>(subject.position[row]);
        target[row] = floating ? movie_anchor[row] : static_cast<float>(subject.position[row]);
        for (std::size_t col = 0; col < 3; ++col) {
            const float rotation = movie_tec && !movie_preview ? movie_tec_rotation[row][col]
                : static_cast<float>(subject_rotation[row][col]);
            source[row] += floating ? (row == col ? offset[col] : 0.0F) : rotation * offset[col];
            if (!movie_preview) target[row] += rotation * target_offset[col];
        }
    }
    // BCAM-24: the camera position lags its key position per shot; the preview and an authored sequence keep the exact eye.
    // The preview's lag smooths the eye's offset from the subject (the orbit input), not the subject's own travel (BCAM-28).
    if (movie_preview) {
        const std::array<float, 3> pivot{static_cast<float>(subject.position[0]), static_cast<float>(subject.position[1]),
            static_cast<float>(subject.position[2])};
        source = movie_lag.step_about(pivot, source, battlecam_preview_lag, movie_elapsed);
    } else if (!movie_tec) source = movie_lag.step(source, movie_shot.lag(), movie_elapsed);
    if (!movie_preview && !movie_tec) { // BCAM-27: the aim point looks ahead of the subject (flyby, belly)
        if (const auto overshoot = movie_shot.overshoot()) target = movie_overshoot.step(target, *overshoot, movie_elapsed);
    }
    if (movie_preview) { // BCAM-28: the C camera drifts with the default shake for as long as it is on
        BattlecamShake::apply(source, target, battlecam_preview_shake().offset(movie_shake_seed, static_cast<float>(movie_elapsed),
            battlecam_preview_shake_seconds));
    } else if (movie_tec) { // BCAM-29: the authored shake keys (the same effect, per key)
        BattlecamShake::apply(source, target, tec_shake_offset(movie_tec->shake, movie_shake_seed, static_cast<float>(movie_elapsed * 30.0)));
    } else { // BCAM-25/BCAM-26: the handheld shake and the chase spiral add into one offset; the eye moves a tenth of it, the far aim point all of it
        const auto shake = movie_shot.shake();
        apply_battlecam_effects(source, target,
            shake ? std::optional<std::array<float, 2>>{shake->offset(movie_shake_seed, static_cast<float>(movie_elapsed), movie_shot.duration)}
                  : std::nullopt,
            movie_shot.spiral(), movie_shot.subject_radius);
    }
    const auto eye = presentation::space::render_from_source({source[0], source[1], source[2]});
    const auto aim = presentation::space::render_from_source({target[0], target[1], target[2]});
    return AttractCameraPose{{eye.x, eye.y, eye.z}, {aim.x, aim.y, aim.z}};
}

std::optional<float> MapMode::State::movie_roll() const {
    if (movie_preview || !movie_tec || movie_tec->roll.empty()) return std::nullopt; // BCAM-29
    return tec_roll(movie_tec->roll, static_cast<float>(movie_elapsed * 30.0));
}

std::optional<float> MapMode::State::movie_fov() const {
    if (movie_hardpoint && !movie_preview) { // BCAM-30: hardpoint auto field of view, in game degrees
        return movie_auto_fov.evaluate(static_cast<float>(movie_elapsed * 30.0), movie_shot.duration * 30.0F, movie_base_fov,
            movie_hardpoint_extent, movie_hardpoint_distance);
    }
    if (movie_preview || !movie_tec) return std::nullopt;
    return tec_fov(movie_tec->fov, static_cast<float>(movie_elapsed * 30.0));
}

void MapMode::State::enter_unit_preview() {
    if (!space || !live_session || !space_population || !battle
        || live_session->phase() != LiveSessionView::Phase::running || !cinematics_allowed() || cinematic_owns_camera()) return;
    if (movie_preview && space->live_camera_movie()) {
        preview_azimuth = std::fmod(preview_azimuth - 45.0F + 360.0F, 360.0F);
        preview_elevation = 30.0F;
        perf_camera.shot_cut = true; // trace only: the orbit steps 45 degrees at once
        advance_movie(0.0);
        return;
    }
    const auto& visible = live_session->visible_units();
    const auto hovered = battle->hovered_subject();
    const auto subject = find_preview_candidate(visible, hovered,
        [&](const auto& unit) {
            const auto team = live_session->squadron_of().find(unit.entity);
            const auto selected = team == live_session->squadron_of().end() ? unit.entity : team->second;
            return battle->selected(selected);
        },
        [&](const auto& unit) { return space_population->live_ship_box(unit.ship).has_value(); });
    if (subject == visible.end() || find_preview_subject(visible, live_session->alive_units(),
        live_session->sensor_visible_units(), subject->entity, live_session->reveal_all()) == visible.end()) return;
    const auto box = space_population->live_ship_box(subject->ship);
    if (!box) return;
    float length_squared{};
    for (std::size_t i = 0; i < 3; ++i) {
        const float extent = (box->high[i] - box->low[i]) * 0.5F;
        length_squared += extent * extent;
    }
    preview_radius = std::sqrt(length_squared);
    if (!(preview_radius > 0.0F)) return;
    movie_preview = true;
    movie_tec.reset();
    movie_hardpoint.reset();
    movie_pose_guard.reset();
    movie_subject_cache.reset();
    movie_subject_unit.reset();
    movie_target_cache.reset();
    movie_subject = subject->entity;
    movie_rotation_filter.reset(); // #6563: the preview is a cut
    movie_elapsed = 0.0; // BCAM-28: the preview's lag and drift start with it
    movie_lag.reset();
    movie_overshoot.reset();
    movie_shake_seed = movie_random.next();
    // Trace only: the C-key preview starts here (a cut for the drawn camera).
    ++perf_camera.shot_id;
    perf_camera.shot_cut = true;
    perf_camera.input.reset();
    perf_camera.shot_type = "preview";
    preview_azimuth = 0.0F;
    preview_elevation = 30.0F;
    // #6569: the smaller playable-map dimension caps the start and the zoom-out limit (0 = unknown).
    preview_extent = 0.0F;
    if (const auto& bounds = live_session->economy().bounds) {
        const float width = static_cast<float>(to_double((*bounds)[2]) - to_double((*bounds)[0]));
        const float height = static_cast<float>(to_double((*bounds)[3]) - to_double((*bounds)[1]));
        if (width > 0.0F && height > 0.0F) preview_extent = std::min(width, height);
    }
    preview_distance = preview_start_distance(preview_radius, preview_extent);
    const auto target = presentation::space::render_from_source({static_cast<float>(subject->position[0]),
        static_cast<float>(subject->position[1]), static_cast<float>(subject->position[2])});
    space->live_camera_movie(true, {target.x, target.y, target.z});
    if (live_fog) live_fog->set_movie_hidden(space->live_camera_movie());
    if (hud) hud->set_movie_mode(space->live_camera_movie());
    advance_movie(0.0);
}

void MapMode::State::set_movie_mode(const bool on, const bool immediate) {
    if (!on) {
        const bool stop_bands = immediate || !live_session
            || live_session->phase() != LiveSessionView::Phase::running || live_session->time().paused();
        restore_battlecam([&] { if (space) space->live_camera_movie(false, {}); },
            [&] { if (live_fog) live_fog->set_movie_hidden(false); },
            [&] { if (hud) hud->set_movie_mode(false, stop_bands); },
            movie_subject, movie_key_down, movie_tab_down);
        movie_preview = false;
        preview_key_down = false;
        return;
    }
    if (!space || !live_session || !space_population || live_session->phase() != LiveSessionView::Phase::running || !cinematics_allowed()
        || cinematic_owns_camera()) return;
    const auto& visible = live_session->visible_units();
    if (visible.empty()) { set_movie_mode(false); return; }
    movie_preview = false;
    auto candidates = movie_candidates();
    if (candidates.empty() || !movie_weights) { set_movie_mode(false); return; }
    const auto chosen = choose_battlecam_subject(std::move(candidates), *movie_weights, movie_subject,
        !space->live_camera_movie(), movie_random);
    const auto subject_it = std::find_if(visible.begin(), visible.end(), [chosen](const auto& unit) { return unit.entity == chosen; });
    if (subject_it == visible.end()) { set_movie_mode(false); return; }
    const auto* subject = &*subject_it;
    movie_subject = subject->entity;
    movie_rotation_filter.reset(); // #6563: a new shot is a cut
    if (!begin_movie_shot(*subject)) { set_movie_mode(false); return; }
    // Trace only: a new battlecam shot starts here (a cut for the drawn camera).
    ++perf_camera.shot_id;
    perf_camera.shot_cut = true;
    perf_camera.input.reset();
    perf_camera.shot_type = movie_hardpoint ? std::string("hardpoint") : movie_tec ? std::string("tec") : std::string(shot_kind_name(movie_shot.kind));
    const auto target = presentation::space::render_from_source({static_cast<float>(subject->position[0]),
        static_cast<float>(subject->position[1]), static_cast<float>(subject->position[2])});
    space->live_camera_movie(true, {target.x, target.y, target.z});
    if (live_fog) live_fog->set_movie_hidden(space->live_camera_movie());
    advance_movie(0.0);
    if (hud) hud->set_movie_mode(space->live_camera_movie());
    // Movie entry cancels an armed world order without issuing it.
    if (battle) {
        battle->command_click(ui::OrderMode::none, false, *live_session, ui::CommandOrigin::hud_button);
        battle->cancel();
    }
}


void MapMode::State::advance_movie(const double delta) {
    if (!space || !space->live_camera_movie() || cinematic_owns_camera()) return; // a campaign cinematic owns its camera
    const bool playing = live_session && space_population && live_session->phase() == LiveSessionView::Phase::running && cinematics_allowed();
    const bool paused = playing && live_session->time().paused();
    // #6563: the camera's rotation filter takes the frame's step (held while paused) and starts from last frame's result.
    movie_rotation_dt = paused ? 0.0 : std::max(delta, 0.0);
    movie_rotation_filter.commit();
    const auto before = battlecam_advance(playing, paused, false, false);
    if (before == BattlecamAdvance::exit) { set_movie_mode(false, true); return; }
    const auto& visible = live_session->visible_units();
    if (movie_preview && preview_subject_lost(visible, live_session->alive_units(),
        live_session->sensor_visible_units(), movie_subject, live_session->reveal_all())) {
        set_movie_mode(false); return;
    }
    // A zero-time call initializes the shot pose even if the battle is paused.
    if (before == BattlecamAdvance::hold && delta != 0.0) return;
    if (!paused) movie_elapsed += std::max(delta, 0.0);
    if (battlecam_advance(true, paused, !movie_preview && movie_elapsed >= movie_shot.duration, movie_key_down || movie_tab_down)
        == BattlecamAdvance::next) {
        set_movie_mode(true);
        return;
    }
    apply_movie_pose();
}

bool MapMode::State::apply_movie_pose() {
    if (!space || !live_session || !space_population) return false;
    const auto& visible = live_session->visible_units();
    const auto subject = std::find_if(visible.begin(), visible.end(),
        [this](const auto& unit) { return unit.entity == movie_subject; });
    // #9831 BCAM-04/BCAM-08: the shot follows its subject through the pose table (sensor list, ghosts, props), and its last resolved
    // position once the subject is gone; the pose is held only for a key with nothing to resolve. Deliberate deviation: retail
    // resolves by ID with fog off, but whether it then shows units the sensors miss is unproven, so a hidden subject is followed only
    // to its last seen position and held rotation (an open item for a retail capture). The hardpoint shot reads the subject's bone
    // frames, which a gone subject has none of: it keeps the retained pose.
    std::optional<LiveSessionView::VisibleUnit> followed;
    std::optional<RotationMatrix> held_rotation;
    if (subject != visible.end()) {
        followed = *subject;
        if (const auto box = space_population->live_ship_box(subject->ship)) {
            BattlecamSubjectPose resolved{subject->position, {}};
            for (std::size_t row = 0; row < 3; ++row)
                for (std::size_t col = 0; col < 3; ++col) resolved.rotation[row][col] = to_double(box->model_to_world.rows[row][col]);
            movie_subject_cache = resolved;
            movie_subject_unit = *subject;
        }
    } else if (!movie_preview && !movie_hardpoint && movie_subject_unit) {
        std::optional<std::array<double, 3>> tracked;
        const auto& frames = live_session->unit_frames();
        if (const auto drawn = frames.find(movie_subject); drawn != frames.end())
            tracked = std::array<double, 3>{drawn->second.position[0], drawn->second.position[1], drawn->second.position[2]};
        const auto resolution = resolve_battlecam_subject(std::nullopt, tracked, movie_subject_cache);
        if (resolution.source == BattlecamSubjectSource::none) return false;
        followed = *movie_subject_unit;
        followed->position = resolution.pose.position;
        held_rotation = resolution.pose.rotation;
        movie_subject_cache = resolution.pose;
        movie_subject_unit = followed;
    } else {
        return false; // no subject to follow: the last pose stays drawn until the shot expires
    }
    const auto raw = movie_pose(*followed, held_rotation);
    if (!raw) return false;
    // K1204b: a pose that is not finite or leaves the range the camera-centred sky can follow never reaches the space view. The last
    // good pose stays drawn and the shot ends (the next one starts from a subject that is in range).
    bool rejected = false;
    const auto good = movie_pose_guard.accept({raw->eye, raw->target}, rejected);
    if (rejected && !movie_preview) movie_elapsed = std::max(movie_elapsed, static_cast<double>(movie_shot.duration));
    if (!good) return false;
    const AttractCameraPose guarded{good->eye, good->aim};
    const auto* pose = &guarded;
    // Trace only: the subject position this pose was built from (the visible-unit list as of the start of this frame, before this
    // frame's session frame; the drawn camera of this frame is aimed there, not at where the subject is drawn this frame).
    if (PerfTrace::movers() > 0) perf_camera.input = followed->position;
    space->live_camera_movie(true, pose->target);
    space->live_camera_movie_eye(pose->eye);
    if (options.attract) { // the menu battle's locked view keeps the player's widened angle (BCAM-31: not captured there)
        std::optional<float> vertical;
        if (const auto game = movie_fov())
            if (const auto value = presentation::camera::vertical_fov_degrees(*game)) vertical = value.value();
        space->live_camera_movie_fov(battlecam_fov_ok(vertical));
    } else {
        // BCAM-31: the battle camera draws its angle (a key's, else the controller's) across the screen, unwidened.
        space->live_camera_movie_cinematic_fov(battlecam_fov_ok(movie_fov()));
    }
    space->live_camera_movie_roll(battlecam_roll_ok(movie_roll()));
    if (options.attract) { // #8105: the attract's locked view takes the shot pose; the status reports the drawn eye
        space->set_attract_pose(pose->eye, pose->target);
        if (attract_camera_updates == 0) attract_first_eye = pose->eye;
        attract_last_eye = pose->eye;
        ++attract_camera_updates;
    }
    return true;
}

void MapMode::State::sync_overview_ui() {
    if (!live_session || !space) return;
    const std::string level = space->live_camera_overview();
    const auto is_level = [](const std::string& value) { return value == "off" || value == "overview" || value == "map"; };
    bool movie = space->live_camera_movie();
    if (hud) hud->set_movie_mode(movie && !story_cinematic.camera.active(), story_cinematic.camera.active());
    const bool on = level == "overview" || level == "map";
    const bool first = overview_level.empty();
    if (level != overview_level) {
        // V-5g: every level change, by the wheel or the overview key, fades from the last old frame.
        if (is_level(overview_level) && is_level(level) && perf_host != nullptr && perf_host->get_viewport() != nullptr) {
            if (!overview_fade) overview_fade = std::make_unique<OverviewFadeView>(*perf_host);
            overview_fade->request(*perf_host->get_viewport());
        }
        overview_level = level;
    }
    // V-5a: x1 and x2 hide the same set.
    overview_ui = presentation::ui::overview_ui(on || movie);
    if (movie) overview_ui.world_markers = false;
    overview_ui.distance_fog = !on; // V-5f: the overview turns it off; a cinematic keeps it
    if (first || overview_ui.distance_fog != distance_fog_shown) space->show_distance_fog(overview_ui.distance_fog);
    distance_fog_shown = overview_ui.distance_fog;
    if (hud) hud->set_overview(!overview_ui.tactical_shell);
    if (battle) {
        battle->set_overview_ui(overview_ui);
        if (first) battle->set_overview_probe([this] {
            std::ostringstream output;
            output << "{\"shell\": ";
            if (hud) output << (hud->shell_shown() ? "true" : "false");
            else output << "null";
            output << ", \"pause_banner\": ";
            if (hud) output << (hud->pause_banner_shown() ? "true" : "false");
            else output << "null";
            output << ", \"distance_fog\": " << (overview_ui.distance_fog ? "true" : "false")
                   << ", \"minimap_syncs\": " << minimap_syncs << ", \"panel_syncs\": " << panel_syncs << ", \"fade_opacity\": ";
            if (overview_fade && overview_fade->opacity()) output << *overview_fade->opacity();
            else output << "null";
            output << "}";
            return output.str();
        });
    }
    if (overview_fade) overview_fade->frame();
}

std::string MapMode::State::overview_report_json() const {
    std::ostringstream output;
    output << "{\"level\": \"" << overview_level << "\", \"tactical_shell\": " << (overview_ui.tactical_shell ? "true" : "false")
           << ", \"pause_banner\": " << (overview_ui.pause_banner ? "true" : "false")
           << ", \"radar_contents\": " << (overview_ui.radar_contents ? "true" : "false")
           << ", \"unit_brackets\": " << (overview_ui.unit_brackets ? "true" : "false")
           << ", \"world_markers\": " << (overview_ui.world_markers ? "true" : "false")
           << ", \"distance_fog\": " << (overview_ui.distance_fog ? "true" : "false") << ", \"minimap_syncs\": " << minimap_syncs
           << ", \"panel_syncs\": " << panel_syncs << ", \"panel_syncs_hidden\": " << panel_syncs_hidden << ", \"fade\": ";
    if (overview_fade) output << overview_fade->report_json();
    else output << "null";
    output << "}";
    return output.str();
}

std::string MapMode::State::minimap_outline_report_json() const {
    std::ostringstream output;
    output << "{\"reference_height\": ";
    if (minimap_height) output << *minimap_height;
    else output << "null";
    output << ", \"units\": [";
    for (std::size_t index = 0; index < minimap_height_units.size(); ++index) {
        output << (index ? ", " : "") << "[" << json(minimap_height_units[index].first) << ", "
               << minimap_height_units[index].second << "]";
    }
    output << "]}";
    return output.str();
}

void MapMode::State::collect_minimap_background(const scene::Placement& placement, const assets::Model& model,
    const assets::Map& map, const FixedCamera& camera) {
    if (!live_session || !catalog || !placement.transform || placement.object_id.empty()) return;
    if (placement.record_ordinal >= map.placements.size() || !map.placements[placement.record_ordinal].position) return;
    const auto looks = presentation::ui::minimap_type_looks(placement.object_id, catalog.get());
    if (!looks.visible || !looks.background || looks.register_foreground || looks.hazard || looks.icon.empty()) return;
    const auto frames = units::bind_frames(model);
    double low{}, high{};
    bool first = true;
    for (const auto& mesh : model.meshes) for (unsigned corner = 0; corner < 8; ++corner) {
        const std::array<double, 3> local{(corner & 1U) ? mesh.bounds_max.x : mesh.bounds_min.x,
            (corner & 2U) ? mesh.bounds_max.y : mesh.bounds_min.y,
            (corner & 4U) ? mesh.bounds_max.z : mesh.bounds_min.z};
        double z = local[2];
        if (frames && mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) < frames.value().size()) {
            const auto& frame = frames.value()[static_cast<std::size_t>(mesh.bone)];
            z = to_double(frame.rows[2][3]) + to_double(frame.rows[2][0]) * local[0]
                + to_double(frame.rows[2][1]) * local[1] + to_double(frame.rows[2][2]) * local[2];
        }
        low = first ? z : std::min(low, z);
        high = first ? z : std::max(high, z);
        first = false;
    }
    if (first) return;
    const double extent = (high - low) * 0.5 * to_double(sim::math::Fixed::from_raw(placement.scale_raw));
    const auto& position = *map.placements[placement.record_ordinal].position;
    minimap_backgrounds.push_back({looks.icon,
        {position.x, position.z, -position.y}, extent});
    if (!minimap_background_camera) minimap_background_camera = camera;
}

void MapMode::State::prepare_minimap_squadrons() {
    // The overview state is still the previous frame's. Use it as a hint only.
    // sync_minimap checks this frame's state and builds inline if necessary.
    if (!hud || !hud->minimap() || !space || !overview_ui.radar_contents
        || !live_session || !live_session->battle_frame().latest) return;
    FrameTimer timer(perf_trace ? &minimap_prepare_ms : nullptr);
    minimap_squadrons.prepare(*live_session, to_double);
}

void MapMode::State::sync_minimap() {
    FrameTimer timer(perf_trace ? &minimap_sync_ms : nullptr);
    if (!hud || !live_session || !battle || hud->minimap() == nullptr) return;
    const LiveSessionView& live = *live_session;
    const auto& latest = live.battle_frame().latest;
    const auto terrain = live.land_terrain();
    TacticalHud::MinimapView view;
    if (terrain) {
        view.extents = land_minimap_extents(*terrain, minimap_land_playable);
        auto* radar = hud->minimap();
        const auto size = radar->pixel_size();
        if (size != radar->terrain_size()) radar->set_terrain(land_minimap_passability(*terrain,
            live.land_static_occupations(), hud->minimap_passability(minimap_land_environment), view.extents, size,
            live.land_passability_bits()), size);
        const auto& cells = live.battle_frame().fog;
        // LC-85: never substitute sensor circles or keep the previous observer's
        // blips when the matching local grid is unavailable.
        if (!latest || (!live_options.reveal && (!cells || cells->player != live.local_player()
            || cells->tick != latest->completed_tick()))) {
            radar->retain_beacons({});
            hud->set_minimap(view);
            return;
        }
        ++minimap_syncs;
        radar->order_frame(live.presented_tick() / sim::tactical::logical_frames_per_second);
        view.ground = land_minimap_ground(camera, *terrain);
    } else {
        // V-5c: the radar's contents stop updating while either overview level is on.
        if (!space || !overview_ui.radar_contents) return;
        ++minimap_syncs;
        const auto bounds = space->live_camera_bounds();
        if (!bounds || !latest) return;
        view.extents = presentation::ui::minimap_extents(bounds->min_x, bounds->max_x, bounds->min_y, bounds->max_y);
    }
    const auto local_radar = std::find_if(latest->players().begin(), latest->players().end(),
        [&](const auto& player) { return player.player_id == live.local_player(); });
    // MM-24: the space radar grant does not control land sight.
    const bool display_enemies = terrain || (local_radar != latest->players().end() && local_radar->radar_enabled);
    fill_type_names();
    if (!terrain && !minimap_height) {
        // MM-09: the mean height of the lobby players' radar-visible units, taken once there are any
        // (until then the outline uses the plane z = 0).
        double sum = 0.0;
        std::size_t count = 0;
        for (const sim::tactical::TacticalInstance& instance : latest->instances()) {
            if (!live.player_colour(instance.owner)) continue;
            const auto name = minimap_type_names.find(instance.type_id);
            if (name == minimap_type_names.end() || !hud->minimap_looks(name->second).visible) continue;
            // Our unverified exclusion departs from MM-09: stock special weapons have
            // Is_Visible_On_Radar=Yes, but including their backdrop height enlarges the outline.
            // A retail read of this exclusion is pending.
            const auto* body = live.tables() ? live.tables()->find(name->second) : nullptr;
            if (body && body->special_weapon_in_space) continue;
            const double z = to_double(instance.fixed_transform.rows[2][3]);
            sum += z;
            ++count;
            minimap_height_units.emplace_back(name->second, z);
        }
        if (count > 0) minimap_height = sum / static_cast<double>(count);
        else minimap_height_units.clear();
    }
    if (!terrain && battle_audio) {
        for (const auto& warning : battle_audio->radar_warnings()) {
            view.warnings.push_back({warning.position[0], warning.position[1], warning.age});
        }
    }
    // BHR-06: a script's radar blip is the same pulsing marker, kept until the script removes it; one placed on an object
    // follows the object while it lives. The call is the same in a land battle, so both radars show it (#8639).
    for (const auto& mark : script_blips.marks(latest->instances())) view.warnings.push_back({mark.x, mark.y, mark.age});
    if (!terrain && minimap_background_camera) for (const auto& background : minimap_backgrounds) {
        if (auto blip = presentation::ui::minimap_background(background, minimap_background_reference,
                                                              *minimap_background_camera, view.extents))
            view.backgrounds.push_back(std::move(*blip));
    }
    if (const auto& cells = live.battle_frame().fog) {
        const auto& rules = cells->rules;
        view.cells = presentation::ui::MinimapFogCells{to_double(rules.map_left), to_double(rules.map_top),
            to_double(rules.cell_size), rules.cells_wide, rules.cells_tall,
            {}, std::shared_ptr<const std::vector<std::shared_ptr<const std::vector<std::uint8_t>>>>(cells, &cells->values)};
    }
    // DEFAULT_UNIT_DIE: the dying object's last live position, if its death was not
    // fogged to the local player. The event journal is presentation-only and each
    // reached tick is consumed once, including multiple deaths in the same frame.
    if (!terrain && filesystem) for (const auto& record : live.battle_frame().reached) {
        const auto before = record.tick > 0 ? live.snapshot_at(record.tick - 1) : nullptr;
        if (!before) continue;
        // The death check precedes removal of the unit and its own vision.
        const auto fog = live.fog_at(record.tick > 0 ? record.tick - 1 : record.tick);
        std::optional<presentation::ui::MinimapFogCells> event_fog;
        if (fog) {
            const auto& rules = fog->rules;
            event_fog = presentation::ui::MinimapFogCells{to_double(rules.map_left), to_double(rules.map_top),
                to_double(rules.cell_size), rules.cells_wide, rules.cells_tall, {},
                std::shared_ptr<const std::vector<std::shared_ptr<const std::vector<std::uint8_t>>>>(fog, &fog->values)};
        }
        for (const auto& event : record.events) {
            if (event.kind != sim::tactical::EventKind::unit_destroyed) continue;
            const auto instance = std::find_if(before->instances().begin(), before->instances().end(),
                [&](const auto& candidate) { return candidate.entity_id == event.unit; });
            if (instance == before->instances().end()) continue;
            const double x = to_double(instance->fixed_transform.rows[0][3]);
            const double y = to_double(instance->fixed_transform.rows[1][3]);
            if (!live.reveal_all() && ((live.battle_frame().fog && !event_fog)
                || (event_fog && !event_fog->revealed(x, y)))) continue;
            const double age = std::max(0.0, live.presented_tick() - static_cast<double>(record.tick))
                / sim::tactical::logical_frames_per_second;
            hud->minimap()->event_feedback(*filesystem, "DEFAULT_UNIT_DIE",
                presentation::ui::minimap_point(view.extents, x, y), age);
        }
    }
    const auto compute_owner_colour = [&](const sim::tactical::PlayerId owner) {
        if (const auto colour = live.player_colour(owner)) return data::ui::Rgba8{(*colour)[0], (*colour)[1], (*colour)[2], 255};
        return hud->faction_colour(live.player_faction(owner)).value_or(data::ui::Rgba8{100, 100, 100, 255});
    };
    struct CachedPlayerRadar {
        sim::tactical::PlayerId player{};
        data::ui::Rgba8 colour{};
        bool hostile{};
        presentation::ui::TacticalColourInput tactical;
    };
    std::vector<presentation::ui::MinimapPlayerColour> radar_players;
    std::vector<CachedPlayerRadar> cached_players;
    radar_players.reserve(latest->players().size());
    cached_players.reserve(latest->players().size());
    for (const auto& player : latest->players()) {
        const auto col = compute_owner_colour(player.player_id);
        radar_players.push_back({player.player_id, player.team_id, player.neutral, col});
        cached_players.push_back({player.player_id, col,
            latest->relations().hostile(live.local_player(), player.player_id),
            live.tactical_colour_input(player.player_id)});
    }
    const auto find_cached_player = [&](const sim::tactical::PlayerId owner) -> const CachedPlayerRadar* {
        for (const auto& entry : cached_players) if (entry.player == owner) return &entry;
        return nullptr;
    };
    const auto owner_colour = [&](const sim::tactical::PlayerId owner) {
        if (const auto* entry = find_cached_player(owner)) return entry->colour;
        return compute_owner_colour(owner);
    };
    // #8355: with per-player unit colours on, a blip wears the colour of its model (own faction colour, mates' shades).
    const auto participant_blip_colour = [&](const sim::tactical::TacticalInstance& instance, const std::string& type,
                                             presentation::ui::MinimapUnit& blip) {
        if (const auto colour = live.minimap_unit_colour(instance, type))
            blip.owner_colour = data::ui::Rgba8{(*colour)[0], (*colour)[1], (*colour)[2], 255};
        if (const auto* entry = find_cached_player(instance.owner)) {
            blip = presentation::ui::tactical_radar_unit(std::move(blip), entry->tactical);
        } else {
            blip = presentation::ui::tactical_radar_unit(std::move(blip), live.tactical_colour_input(instance.owner));
        }
    };
    MinimapFrameTypes frame_types(minimap_type_names, *hud, live.tables());
    // WHZ-70/72: all hazard flags share the static mask, regardless of radar visibility or fog.
    if (!terrain) for (const auto& instance : latest->instances()) {
        const auto* name = frame_types.name(instance.type_id);
        if (!name || !frame_types.looks(instance.type_id).hazard) continue;
        auto size = minimap_hazard_sizes.find(instance.type_id);
        if (size == minimap_hazard_sizes.end()) {
            std::array<double, 3> half{};
            std::string path;
            double scale = 1.0;
            if (const auto* tables = live.tables()) {
                const auto read = [&](const auto& types) {
                    for (const auto& type : types) if (type.id == *name) {
                        path = type.model_path;
                        if (type.scale_factor) scale = to_double(*type.scale_factor);
                        break;
                    }
                };
                read(tables->units);
                read(tables->obstacles);
            }
            if (!path.empty() && filesystem) if (auto model = assets::load_model(*filesystem, path)) {
                const auto frames = units::bind_frames(model.value());
                std::array<double, 3> low{}, high{};
                bool first = true;
                for (const auto& mesh : model.value().meshes) for (unsigned corner = 0; corner < 8; ++corner) {
                    const std::array<double, 3> local{(corner & 1U) ? mesh.bounds_max.x : mesh.bounds_min.x,
                        (corner & 2U) ? mesh.bounds_max.y : mesh.bounds_min.y,
                        (corner & 4U) ? mesh.bounds_max.z : mesh.bounds_min.z};
                    auto point = local;
                    if (frames && mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) < frames.value().size()) {
                        const auto& bone_frame = frames.value()[static_cast<std::size_t>(mesh.bone)];
                        for (std::size_t row = 0; row < 3; ++row) point[row] = to_double(bone_frame.rows[row][3])
                            + to_double(bone_frame.rows[row][0]) * local[0] + to_double(bone_frame.rows[row][1]) * local[1]
                            + to_double(bone_frame.rows[row][2]) * local[2];
                    }
                    // The model's fixed quarter turn precedes the instance's own yaw.
                    point = {-point[1] * scale, point[0] * scale, point[2] * scale};
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        low[axis] = first ? point[axis] : std::min(low[axis], point[axis]);
                        high[axis] = first ? point[axis] : std::max(high[axis], point[axis]);
                    }
                    first = false;
                }
                for (std::size_t axis = 0; axis < 3; ++axis) half[axis] = (high[axis] - low[axis]) * 0.5;
            }
            size = minimap_hazard_sizes.emplace(instance.type_id, half).first;
        }
        std::array<double, 2> extent{};
        for (std::size_t row = 0; row < 2; ++row) for (std::size_t axis = 0; axis < 3; ++axis) {
            extent[row] += std::abs(to_double(instance.fixed_transform.rows[row][axis])) * size->second[axis];
        }
        view.hazards.push_back({to_double(instance.fixed_transform.rows[0][3]), to_double(instance.fixed_transform.rows[1][3]),
            extent[0], extent[1], frame_types.looks(instance.type_id).hazard_kind});
    }
    const auto make_blip = [&](const sim::EntityId entity, const sim::tactical::TypeId type,
                               const sim::tactical::PlayerId owner, const bool hostile) {
        presentation::ui::MinimapUnit blip;
        blip.id = entity;
        if (const auto* name = frame_types.name(type)) blip.type = *name;
        else if (terrain) blip.type = live.unit_type_name(type); // static capture and structure rows
        // MM-07: the owner's lobby colour; a player without one (a map's Neutral or Pirates owner)
        // takes its faction's Factions.xml colour, else Neutral's grey.
        blip.owner_colour = owner_colour(owner);
        blip.hostile = hostile;
        blip.selected = battle->selected(entity);
        return blip;
    };
    const auto physical_blip = [&](const sim::tactical::TacticalInstance& instance) {
        const auto entity = instance.entity_id;
        const auto* cached_owner = find_cached_player(instance.owner);
        const bool hostile = cached_owner ? cached_owner->hostile
            : latest->relations().hostile(live.local_player(), instance.owner);
        auto blip = make_blip(entity, instance.type_id, instance.owner, hostile);
        blip.radar = live.radar_state(entity);
        blip.radar.display_enemies = display_enemies;
        blip.in_nebula = instance.in_nebula;
        const auto pose = live.unit_frame(entity);
        blip.x = pose ? pose->position[0] : to_double(instance.fixed_transform.rows[0][3]);
        blip.y = pose ? pose->position[1] : to_double(instance.fixed_transform.rows[1][3]);
        blip.yaw_degrees = pose ? pose->yaw_degrees : 0.0;
        if (terrain) {
            const auto& looks = hud->minimap_looks(blip.type);
            blip.map_object = live.land_map_object(instance.type_id) || looks.base_shield || looks.reinforcement_point;
            if (looks.reinforcement_point && battle->placing()) blip.deploy_radius = live.land_deploy_radius(instance);
            if (instance.script_hidden) blip.radar.limbo = true;
            // Static map objects may have no live slot. An actual slot with no
            // model differs from a missing pick box, just as in MM-17.
            if (const auto ship = live.composed_ship(entity)) {
                blip.radar.model_present = land_population->live_ship_model_present(*ship);
                if (blip.radar.locally_visible && hud->minimap_looks(blip.type).draw_to_scale) {
                    if (const auto box = land_population->live_ship_box(*ship))
                        blip.world_half_size = ui::minimap_world_half_size(box->model_to_world, box->low, box->high);
                }
            }
        } else {
            const auto* type = frame_types.unit(instance.type_id);
            blip.radar.capital_layer = type && type->movement.space_layer == "Capital";
        }
        return blip;
    };
    if (!terrain) minimap_squadrons.consume(live, to_double);
    const auto& visible = live.visible_units();
    MinimapOrderedKeys member_ids(live.squadron_of());
    MinimapOrderedKeys team_ids(live.squadron_members());
    const bool has_pads = !live.economy().pads.capture.empty();
    view.units.reserve(latest->instances().size() / 4U + minimap_squadrons.rows.size() + 16U);
    // WNO-41: candidates come from copied live snapshots, independently of model visibility.
    for (const auto& instance : latest->instances()) {
        const auto entity = instance.entity_id;
        // MM-15: members contribute to their team's identity instead of submitting another blip.
        if (member_ids.contains(entity) || team_ids.contains(entity)) continue;
        auto blip = physical_blip(instance);
        participant_blip_colour(instance, blip.type, blip);
        // WNO-43: the capture colours are a capture point's; another space build pad keeps its owner's blip.
        if (const auto* pad_profile = has_pads ? live.economy().pads.point(instance.type_id) : nullptr;
            pad_profile && (terrain || pad_profile->captures)) {
            const auto capture_colour = [&](const sim::tactical::PlayerId owner) {
                auto fallback = owner_colour(owner);
                if (pad_profile->community_property) {
                    const auto player = std::find_if(radar_players.begin(), radar_players.end(),
                        [owner](const auto& p) { return p.player == owner; });
                    // WNO-43: Neutral capture endpoints use faction colour, not community fallback.
                    if (player == radar_players.end() || (!player->neutral && player->team == 0xffffffffU)) {
                        const auto unassigned = frame_types.looks(instance.type_id).no_colorization;
                        fallback = unassigned && *unassigned != data::ui::Rgba8{0,0,0,0} ? *unassigned
                            : hud->faction_colour(live.player_faction(owner), true).value_or(fallback);
                    }
                    // Tactical starts use multiplayer lobby bindings, including their recorded replays.
                    fallback = presentation::ui::minimap_community_colour(radar_players, owner,
                        live.local_player(), true, fallback);
                }
                return presentation::ui::tactical_capture_endpoint(fallback, live.tactical_colour_input(owner));
            };
            const auto* pad = live.pad_view(entity);
            const auto target = pad && pad->state.progress.raw() > 0 ? pad->state.target : instance.owner;
            const bool raw_fog = view.cells && !view.cells->revealed(blip.x, blip.y);
            blip.capture = presentation::ui::MinimapCaptureColour{raw_fog, capture_colour(instance.owner),
                capture_colour(target), pad ? to_double(pad->state.progress) : 0.0};
        }
        if (terrain) {
            view.units.push_back(std::move(blip));
            continue;
        }
        const auto* shown = minimap_squadrons.shown(visible, entity);
        const auto box = space_population && shown
            ? space_population->live_ship_box(shown->ship) : std::nullopt;
        // MM-17: current visibility and pick-box availability do not establish model absence.
        if (space_population) if (const auto ship = live.composed_ship(entity)) {
            blip.radar.model_present = space_population->live_ship_model_present(*ship);
        }
        if (frame_types.looks(instance.type_id).draw_to_scale && box) {
            blip.world_half_size = presentation::ui::minimap_world_half_size(box->model_to_world, box->low, box->high);
        }
        view.units.push_back(std::move(blip));
    }
    if (terrain && live.tables()) {
        // LC-01/02: the command wrapper holds the purchased company type.
        // Its physical roster includes reinforcements bound after tick zero.
        for (const auto& [root, members] : live.squadron_members()) {
            const auto* wrapper = live.snapshot_index().instance(root);
            if (!wrapper || wrapper->arrival_hidden() || wrapper->script_hidden) continue;
            const auto company = minimap_land_companies.find(wrapper->type_id);
            const auto* definition = company == minimap_land_companies.end()
                ? nullptr : &live.tables()->land_companies[company->second];
            auto contact = land_minimap_contact(root, definition, members,
                [&](const sim::EntityId id) -> std::optional<ui::MinimapUnit> {
                    const auto* member = live.snapshot_index().instance(id);
                    if (!member) return std::nullopt;
                    auto blip = physical_blip(*member);
                    const auto& looks = hud->minimap_looks(blip.type);
                    blip.team_radar_visible = looks.visible;
                    blip.radar.display_enemies = display_enemies && looks.visible_to_enemy;
                    return blip;
                });
            if (!contact) continue;
            contact->selected = contact->selected || battle->selected(root);
            view.units.push_back(std::move(*contact));
        }
    } else for (const auto& team : minimap_squadrons.rows) {
        const auto* container = live.snapshot_index().instance(team.entity);
        if (container == nullptr) continue;
        bool member_radar_visible = false;
        for (auto index = team.first_type; index < team.end_type; ++index) {
            const auto member_type = minimap_squadrons.types[index];
            if (frame_types.name(member_type) && frame_types.looks(member_type).visible) {
                member_radar_visible = true;
                break;
            }
        }
        const auto& pose = team.pose;
        if (!pose) continue;
        auto blip = make_blip(team.entity, container->type_id, container->owner, team.hostile);
        participant_blip_colour(*container, blip.type, blip);
        // MM-15: the team's authored type supplies geometry/style. Live craft supply
        // radar permission, including teams whose own type omits the radar flag.
        const auto* type = frame_types.unit(container->type_id);
        if (type == nullptr || type->team_type.empty()) continue;
        blip.type = type->team_type;
        blip.team = true; // MM-17: model-free team extent, independent of member spread
        blip.team_radar_visible = member_radar_visible;
        blip.radar.display_enemies = display_enemies;
        blip.x = pose->x;
        blip.y = pose->y;
        blip.yaw_degrees = pose->yaw_degrees;
        // WHZ-25/MM-12: the published team hazard state still controls nebula suppression.
        blip.in_nebula = container->in_nebula;
        view.units.push_back(std::move(blip));
    }
    std::vector<std::uint32_t> visible_beacon_players;
    for (const auto& beacon : live.visible_beacons()) {
        visible_beacon_players.push_back(beacon.player);
        presentation::ui::MinimapUnit blip;
        blip.id = std::numeric_limits<sim::EntityId>::max() / 16U + beacon.player;
        blip.type = live.beacon_type(beacon.type);
        if (const auto rgb = live.beacon_colour(beacon))
            blip.owner_colour = {(*rgb)[0], (*rgb)[1], (*rgb)[2], 255};
        else blip.owner_colour = owner_colour(beacon.player);
        blip.x = to_double(beacon.position.x);
        blip.y = to_double(beacon.position.y);
        blip.team = true; // authored icon scale, independent of a model bounding box.
        blip.beacon = true;
        const auto tick = live.presented_tick();
        blip.beacon_age = std::max(0.0, tick - static_cast<double>(beacon.placed_tick))
            / sim::tactical::logical_frames_per_second;
        if (hud->minimap() && filesystem && catalog) {
            const auto object = catalog->resolve(blip.type, data::Category::game_object);
            const auto* field = object ? object.value().value("Beacon_Radar_Map_Event_Name") : nullptr;
            if (field) {
                data::tag_trace::used(field->value);
                const auto event = core::trim(field->value.raw_text, core::xml_whitespace);
                hud->minimap()->beacon_feedback(*filesystem, event,
                    presentation::ui::minimap_point(view.extents, blip.x, blip.y), beacon.player, beacon.placed_tick, beacon.sequence, blip.beacon_age);
            }
        }
        view.units.push_back(std::move(blip));
    }
    // Spectator markers are presentation messages, not tactical commands or replay state.
    for (const auto& ping : live.spectator_pings()) {
        const auto key = std::numeric_limits<std::uint32_t>::max() - ping.seat;
        visible_beacon_players.push_back(key);
        presentation::ui::MinimapUnit blip;
        blip.id = std::numeric_limits<sim::EntityId>::max() / 8U + ping.seat;
        blip.type = ping.beacon_type;
        blip.owner_colour = {ping.colour[0], ping.colour[1], ping.colour[2], 255};
        blip.x = ping.point[0]; blip.y = ping.point[1];
        blip.team = true; blip.beacon = true; blip.beacon_age = ping.age;
        if (hud->minimap() && filesystem && catalog) {
            const auto object = catalog->resolve(blip.type, data::Category::game_object);
            const auto* field = object ? object.value().value("Beacon_Radar_Map_Event_Name") : nullptr;
            if (field) {
                data::tag_trace::used(field->value);
                hud->minimap()->beacon_feedback(*filesystem, core::trim(field->value.raw_text, core::xml_whitespace),
                    presentation::ui::minimap_point(view.extents, blip.x, blip.y), key, 0, ping.sequence, ping.age);
            }
        }
        view.units.push_back(std::move(blip));
    }
    if (hud->minimap()) hud->minimap()->retain_beacons(visible_beacon_players);
    std::sort(view.units.begin(), view.units.end(), [](const auto& left, const auto& right) { return left.id < right.id; });
    // WNO-44: retained copies never enter visible_units(), selection or attack cursor queries.
    for (const auto& [entity, stored] : live.radar_memories()) {
        if (!stored.retained_model) continue;
        const auto name = minimap_type_names.find(stored.type);
        presentation::ui::MinimapMemory memory;
        memory.id = entity;
        if (name != minimap_type_names.end()) memory.type = name->second;
        else if (terrain) memory.type = live.unit_type_name(stored.type);
        if (memory.type.empty()) continue;
        memory.owner_colour = owner_colour(stored.owner);
        memory.hostile = latest->relations().hostile(live.local_player(), stored.owner);
        memory.capture_point = stored.capture_point;
        memory.previously_revealed = true;
        memory.retained_model = true;
        memory.display_enemies = display_enemies;
        memory.x = stored.position[0];
        memory.y = stored.position[1];
        memory.yaw_degrees = stored.yaw;
        memory.world_half_size = stored.world_half_size;
        view.memories.push_back(presentation::ui::tactical_radar_memory(std::move(memory), live.tactical_colour_input(stored.owner)));
    }
    // MM-10: the local player's fog cells where the battle has them (#494: the cells the fog in
    // the world draws), else the local team's units with a sensor range reveal.
    if (!terrain) for (const auto& revealer : live.snapshot_index().revealers()) {
        view.revealers.push_back({revealer.x, revealer.y, revealer.range});
    }
    if (!terrain) view.ground = battle->ground_corners(minimap_height.value_or(0.0));
    // FW-14: `--eawr-live-reveal on` draws no fog plane in the world, so the minimap's fog layer
    // stays consistent with it (MM-10) and draws nothing either, without touching the fog cells
    // or revealers the session actually published (the sim stays presentation-untouched).
    view.fog = !live.reveal_all();
    hud->set_minimap(view);
}

void MapMode::State::open_loading_screen(Node3D& host, const assets::Map& map) {
    loading = options.loading;
    // BLD-12: a setup host waits for Begin; a campaign host releases its
    // retained-child readiness after scene preparation instead.
    if (loading != nullptr) {
        live_options.begin_barrier = options.loading_begin_barrier && live_begin_barrier(static_cast<bool>(options.lan));
        return;
    }
    if (!live_options.begin_barrier.value_or(live_options.real_time) || !filesystem) return;
    auto* screen = memnew(EawrLoadingScreen);
    EawrLoadingScreen::Options screen_options;
    screen_options.content = options.content ? options.content
        : std::make_shared<const BattleContent>(BattleContent{filesystem, catalog, profile, layers});
    screen_options.map_path = options.map_path;
    screen_options.context_name = map.context_name;
    if (live_options.land) screen_options.battle = presentation::ui::LoadingBattle::land;
    if (!screen->build(host, std::move(screen_options))) {
        // The battle still starts, behind the HUD's own Begin (WBF-10), and the report says why.
        loading_failure = screen->failure();
        memdelete(screen);
        return;
    }
    loading = screen;
}

void MapMode::State::load_report(const std::size_t stage, const std::uint64_t done, const std::uint64_t total) {
    // The battle audio's file reads run beside the load; publish what they have finished (a few ms at most).
    if (battle_audio) battle_audio->pump_loading();
    load_progress.report(stage, done, total);
    if (GodotRenderer::texture_census_enabled()) {
        if (done == total) TextureCensusJournal::snapshot(("stage" + std::to_string(stage)).c_str());
        else TextureCensusJournal::periodic("load_periodic");
    }
    if (done == total && MenuTimeline::active()) {
        const std::string label = "battle_stage" + std::to_string(stage);
        MenuTimeline::mark(label.c_str());
    }
    if (done == total && MemoryAttribution::enabled()) {
        const std::string label = "stage" + std::to_string(stage);
        const auto stats = filesystem ? scene::VfsAssetCache(*filesystem).model_stats() : scene::VfsAssetCache::ModelStats{};
        MemoryAttribution::load_mark(label.c_str(), stats.cache_retained_bytes, stats.capacity.total_bytes());
    }
    if (loading != nullptr) loading->report(load_progress);
}

void MapMode::State::HudInterfaceFollower::follow_interface(const bool hidden) {
    if (owner_.hud) owner_.hud->set_interface_hidden(hidden);
}

void MapMode::State::begin_battle() {
    // BLD-13: Begin starts the battle and the screen leaves in the same frame.
    if (live_session) live_session->begin();
    if (loading != nullptr) loading->dismiss();
    sync_battle_hud();
}

void MapMode::State::sync_battle_hud() {
    const ViewOnlyApply<State> view_only_apply{*this};
    if (!live_session) return;
    const bool waiting = live_session->phase() == LiveSessionView::Phase::loading
        || live_session->phase() == LiveSessionView::Phase::ready;
    // A battle that began some other way (a time-panel press) takes the screen with it.
    if (loading != nullptr && loading->shown() && !waiting) loading->dismiss();
    if (!hud) return;
    // #9031: the shortcut shown is the key the order answers to in the player's map (an override, the camera preset's
    // move, else the default), so a rebound order shows its new key.
    const auto* saved_keys = ActiveSettings::get();
    const ui::PlayerSettings no_settings;
    const ui::PlayerSettings& keys = saved_keys != nullptr ? *saved_keys : no_settings;
    std::string shown_keys;
    for (const char* command : {"ATTACK", "STOP", "WAYPOINT"}) shown_keys += ui::effective_key_text(keys, command) + "|";
    if (hud_shortcut_keys != shown_keys) {
        hud_shortcut_keys = shown_keys;
        for (const auto& [order, command] : std::array<std::pair<const char*, const char*>, 3>{{
             {"attack", "ATTACK"}, {"stop", "STOP"}, {"waypoint", "WAYPOINT"}}}) {
            const std::string key = ui::effective_key_text(keys, command);
            hud->set_order_shortcut(order, key.empty() ? std::string(order) : std::string(order) + " (" + keyboard_key_label(key) + ")");
        }
    }
    const presentation::ui::TimeControls& time = live_session->time();
    const bool running = live_session->phase() == LiveSessionView::Phase::running;
    const auto& end = live_session->battle_end();
    const auto lan = live_session->lan_view();
    const bool departure = live_session->multiplayer() && lan.phase == LanPhase::ended && lan.victory.has_value();
    // WBF-42: a campaign battle opens no results dialog of its own; the campaign shows the one summary on its return.
    const bool results_shown = !options.borrowed_battle && (departure || (end && end->ended_frame));
    if (battle) {
        hud->set_special_weapon(battle->special_weapon_button(*live_session));
        if (live_options.land)
            hud->set_bombardment(battle->strike_button(*live_session, sim::tactical::LandStrikeKind::bombardment));
        hud->set_beacon(battle->beacon_enabled(*live_session), battle->beacon_targeting(), battle->beacon_cooldown());
        hud->set_superlaser_switch(battle->superlaser_switch(*live_session));
        hud->set_superweapon_switch(battle->superweapon_switch(*live_session, hud->superweapon_art()));
        const bool gift_enabled = battle->gift_enabled(*live_session);
        static const std::vector<ui::ObserverOwner> no_recipients;
        hud->set_gift(live_session->controller_side_shared(), gift_enabled,
            gift_enabled ? live_session->gift_recipients() : no_recipients);
    }
    hud->set_begin(live_session->phase() == LiveSessionView::Phase::ready && (loading == nullptr || !loading->shown()));
    static const std::string no_child_pause_notice;
    const auto& child_pause_notice = options.shared_pause_notice ? options.shared_pause_notice() : no_child_pause_notice;
    // #5355: a multiplayer battle's fast forward (skirmish LAN or a LAN GC battle child) is the agreed shared 2x
    // (TP-MP06), not the local 4x.
    const auto agreed_pace = live_session->agreed_pacing();
    const bool shared_speed = agreed_pace || live_session->multiplayer();
    hud->set_time_view({!live_session->view_only() && time.paused() && (!options.shared_pause_notice || !child_pause_notice.empty()) && (!live_session->multiplayer() || lan_gameplay_enabled(live_session->lan_view())),
                        shared_speed ? live_session->shared_fast_forward_pressed() : time.state() == presentation::ui::TimeState::fast_forward,
                        running && time.pause_enabled() && !live_session->tutorial_player(),
                        running && !live_session->tutorial_player() && (agreed_pace ? !agreed_pace->paused
                            : live_session->multiplayer() ? lan_gameplay_enabled(lan) && !lan.clock_paused
                            : !options.shared_pause_notice && time.fast_forward_enabled()),
                        live_session->multiplayer(), time.speed_step()});
    const auto pause_view = live_session->lan_view();
    const bool shared_pause = live_session->multiplayer() && pause_view.clock_paused && lan_gameplay_enabled(pause_view);
    const auto& save_status = live_session->save_status();
    if (options.shared_pause_notice) {
        if (child_pause_notice != shown_child_pause_notice) {
            shown_child_pause_notice = child_pause_notice;
            hud->set_pause_notice(child_pause_notice);
        }
    } else hud->set_pause_notice(shared_pause ? "Paused by " + pause_view.pause_name : "");
    if (save_status.failed != shown_save_failures) {
        shown_save_failures = save_status.failed;
        hud->set_retreat_countdown("Save failed: " + save_status.last_problem, {255, 100, 100, 255});
        save_notice_until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }
    if (save_notice_until && std::chrono::steady_clock::now() >= *save_notice_until) {
        hud->set_retreat_countdown({}, {255, 255, 255, 255});
        save_notice_until.reset();
    }
    if (shared_speed) update_speed_notice(running, lan, agreed_pace);
    update_cheats_marker();
    update_debug_id_label();
    if (live_session->multiplayer()) {
        if (!lan_overlay) {
            auto* layer = memnew(CanvasLayer); layer->set_layer(40); perf_host->add_child(layer);
            lan_overlay = memnew(Control); layer->add_child(lan_overlay);
            lan_incident = memnew(Control); lan_incident->set_theme(hud->hud()->get_theme());
            lan_incident->set_oversampling_with_scale(CanvasItem::OVERSAMPLING_WITH_SCALE_ENABLED);
            lan_incident->set_size(Vector2(1280, 96)); lan_incident->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            layer->add_child(lan_incident);
            auto* incident_frame = memnew(EawrUiFrame); incident_frame->set_small(true);
            incident_frame->set_position(Vector2(12, 8)); incident_frame->set_size(Vector2(1256, 88));
            lan_incident->add_child(incident_frame);
            auto* incident = memnew(EawrUiLabel); incident->set_name("LanIncidentText"); incident->set_role("L_Text"); incident->set_wrap(true);
            incident->set_position(Vector2(24, 20)); incident->set_size(Vector2(950, 72));
            incident->set_mouse_filter(Control::MOUSE_FILTER_IGNORE); lan_incident->add_child(incident);
            auto* retry = memnew(EawrUiButton); retry->set_name("LanIncidentSave"); retry->set_toggle_mode(true);
            retry->set_fit_to_rect(true);
            retry->set_text(String::utf8(hud->localized_text("TEXT_BUTTON_SAVE", "Save").c_str()));
            retry->set_position(Vector2(1030, 20)); retry->set_size(Vector2(200, 36)); lan_incident->add_child(retry);
            lan_overlay->set_size(Vector2(820, 280));
            lan_overlay->set_oversampling_with_scale(CanvasItem::OVERSAMPLING_WITH_SCALE_ENABLED);
            lan_overlay->set_theme(hud->hud()->get_theme());
            lan_overlay->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            auto* lan_frame = memnew(EawrUiFrame); lan_frame->set_size(Vector2(820, 280));
            lan_frame->set_mouse_filter(Control::MOUSE_FILTER_IGNORE); lan_overlay->add_child(lan_frame);
            auto* message = memnew(EawrUiLabel); message->set_name("LanStatus");
            message->set_role("L_Text"); message->set_wrap(true);
            message->set_position(Vector2(24, 20)); message->set_size(Vector2(772, 190));
            message->set_mouse_filter(Control::MOUSE_FILTER_IGNORE); lan_overlay->add_child(message);
            auto* leave = memnew(EawrUiButton); leave->set_name("LanLeave");
            leave->set_fit_to_rect(true);
            leave->set_text(String::utf8(hud->localized_text("TEXT_BUTTON_DISCONNECT_QUIT", "Leave").c_str())); leave->set_toggle_mode(true);
            leave->set_position(Vector2(280, 228)); leave->set_size(Vector2(200, 36));
            lan_overlay->add_child(leave);
            auto* rejoin = memnew(EawrUiButton); rejoin->set_name("LanRejoin");
            rejoin->set_fit_to_rect(true);
            rejoin->set_text("Rejoin"); rejoin->set_toggle_mode(true);
            rejoin->set_position(Vector2(590, 228)); rejoin->set_size(Vector2(200, 36));
            lan_overlay->add_child(rejoin);
            auto* save = memnew(EawrUiButton); save->set_name("LanSaveDiagnostic");
            save->set_fit_to_rect(true);
            save->set_text(String::utf8(hud->localized_text("TEXT_BUTTON_SAVE", "Save").c_str()));
            save->set_toggle_mode(true); save->set_position(Vector2(24, 228)); save->set_size(Vector2(200, 36));
            save->set_tooltip_text("Confirm automatically saved diagnostic details, or retry the local save"); lan_overlay->add_child(save);
        }
        auto view = live_session->lan_view();
        if (lan_recovered_notice.advance(view, live_session->presented_tick(), time.paused()) && options.lan) {
            options.lan->acknowledge_recovery(); view = live_session->lan_view();
        }
        const auto message = lan_message(view);
        const bool can_leave = lan_escape_aborts(view);
        auto* leave = static_cast<EawrUiButton*>(lan_overlay->get_node<Node>("LanLeave"));
        leave->set_visible(can_leave);
        if (leave->is_pressed()) {
            leave->set_pressed_no_signal(false);
            if (can_leave) live_session->quit();
        }
        auto* rejoin = static_cast<EawrUiButton*>(lan_overlay->get_node<Node>("LanRejoin"));
        const bool recovered = view.recovery == LanRecovery::recovered;
        rejoin->set_text(recovered ? String::utf8(hud->localized_text("TEXT_BUTTON_OK", "OK").c_str()) : String("Rejoin"));
        rejoin->set_visible(view.rejoin_enabled || recovered);
        if (rejoin->is_pressed()) {
            rejoin->set_pressed_no_signal(false);
            if (options.lan && recovered) options.lan->acknowledge_recovery();
            else if (view.rejoin_enabled && options.lan) (void)options.lan->rejoin();
        }
        auto* save = static_cast<EawrUiButton*>(lan_overlay->get_node<Node>("LanSaveDiagnostic"));
        save->set_visible(view.diagnostic_available);
        if (save->is_pressed()) {
            save->set_pressed_no_signal(false);
            if (view.diagnostic_available && options.lan) (void)options.lan->save_diagnostic_details();
        }
        lan_overlay->set_visible(!message.empty() && !results_shown);
        const auto incident_text = lan_incident_message(view);
        lan_incident->set_visible(!incident_text.empty() && !results_shown && lan_gameplay_enabled(view));
        static_cast<EawrUiLabel*>(lan_incident->get_node<Node>("LanIncidentText"))->set_text(String::utf8(incident_text.c_str()));
        auto* retry = static_cast<EawrUiButton*>(lan_incident->get_node<Node>("LanIncidentSave"));
        retry->set_visible(view.diagnostic_available);
        if (retry->is_pressed()) {
            retry->set_pressed_no_signal(false);
            if (view.diagnostic_available && options.lan) (void)options.lan->save_diagnostic_details();
        }
        const auto size = perf_host->get_viewport()->get_visible_rect().size;
        const auto layout = fit_letterbox_canvas(*lan_overlay, size, Vector2(1280, 720));
        lan_incident->set_scale(Vector2(layout.scale, layout.scale));
        static_cast<EawrUiLabel*>(lan_overlay->get_node<Node>("LanStatus"))->set_text(String::utf8(message.c_str()));

    }
    if (results_shown && !live_session->view_only()) {
        auto results = live_session->results();
        results.status_message = live_session->multiplayer() ? lan_message(lan) : std::string{};
        // DC-4 #8372: a battle that used debug commands says so on its results screen; DC-7 #8374: so does one whose host allowed them.
        const auto notice = results.cheats_used ? ui::CheatNotice::used : live_session->cheat_notice();
        if (const auto text = ui::cheat_battle_result(notice); !text.key.empty()) {
            const auto line = hud->localized_text(text.key, text.fallback);
            results.status_message = results.status_message.empty() ? line : results.status_message + "\n" + line;
        }
        hud->set_results(results);
    }
    if (!live_session->view_only())
        hud->set_battle(departure ? lan.victory : end ? std::optional<bool>(end->result == presentation::ui::BattleResult::victory) : std::nullopt,
                        results_shown);
}

// DC-4 #8372: a small label that appears once the battle has used a debug command and stays for the rest of it.
// Nothing is built before the first debug command.
void MapMode::State::update_cheats_marker() {
    if (!live_session || !perf_host || !hud || !hud->hud()) return;
    // DC-7 #8374: the same label first reads "Cheats allowed" (a multiplayer battle whose lobby host switched cheats on) and turns
    // to "CHEATS" once one was used.
    const auto text = ui::cheat_label(live_session->cheat_notice());
    if (text.key.empty()) return;
    if (!cheats_marker) {
        auto* layer = memnew(CanvasLayer); layer->set_layer(41); perf_host->add_child(layer);
        auto* label = memnew(EawrUiLabel); label->set_name("CheatsMarker"); label->set_role("L_Text");
        label->set_theme(hud->hud()->get_theme());
        label->set_position(Vector2(24, 76)); label->set_size(Vector2(300, 28));
        label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        layer->add_child(label);
        cheats_marker = label;
    }
    if (auto* label = static_cast<EawrUiLabel*>(cheats_marker)) {
        const String shown = String::utf8(hud->localized_text(text.key, text.fallback).c_str());
        if (label->get_text() != shown) label->set_text(shown);
    }
}

// #10014: see the declaration. The hovered unit comes from the battle input's observer-filtered pick list (the one the
// encyclopedia uses), so a unit the local player cannot see names nothing. The gate is DebugIdContext: `debug_ids on` typed in
// the console (#10137), the agreed setup permitting debug commands, a live battle that takes orders.
void MapMode::State::update_debug_id_label() {
    // A chord pressed over nothing (or while the viewer cannot show) is dropped here, never kept for a later hover.
    const bool copy_requested = std::exchange(debug_id_copy_requested, false);
    if (!live_session || !perf_host || !battle) return;
    const bool live_permitted = live_session->debug_ids_live(); // a live battle that takes orders AND the agreed debug permission
    presentation::console::DebugIdContext context{debug_ids_on, live_permitted, live_permitted, false};
    std::string text, clipboard;
    if (context.toggled && live_permitted && hud && hud->shell_shown()) {
        if (const auto hovered = battle->encyclopedia_unit()) {
            context.visible = true;
            if (const auto subject = live_session->debug_id_subject(hovered->entity)) {
                text = presentation::console::debug_id_line(context, subject->id, subject->name, subject->faction);
                if (!text.empty()) clipboard = presentation::console::debug_id_clipboard_text(subject->id);
            }
        }
    }
    live_session->note_debug_id_line(text);
    if (copy_requested && !clipboard.empty()) {
        if (auto* display = DisplayServer::get_singleton()) display->clipboard_set(String::utf8(clipboard.c_str()));
        live_session->note_debug_id_copy(clipboard);
    }
    if (text.empty() && !debug_id_label) return;
    if (!debug_id_label) {
        auto* layer = memnew(CanvasLayer); layer->set_layer(42); perf_host->add_child(layer);
        auto* label = memnew(EawrUiLabel); label->set_name("DebugIdLabel"); label->set_role("L_Text");
        label->set_theme(hud->hud()->get_theme());
        label->set_size(Vector2(420, 28));
        label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        layer->add_child(label);
        debug_id_label = label;
    }
    if (auto* label = static_cast<EawrUiLabel*>(debug_id_label)) {
        const String shown = String::utf8(text.c_str());
        if (label->get_text() != shown) label->set_text(shown);
        label->set_visible(!text.empty());
        if (!text.empty()) {
            const auto picked = battle->pointer();
            const auto pointer = picked ? Vector2((*picked)[0], (*picked)[1]) : perf_host->get_viewport()->get_mouse_position();
            label->set_position(pointer + Vector2(18, 22));
        }
    }
}

// #5355 (TP-MP06): who changed the shared battle speed, for five presentation seconds, and while the agreed rate is not
// the nominal 30, what really runs (lockstep follows the slowest seat and never skips a tick, MP-31).
void MapMode::State::update_speed_notice(const bool running, const LanView& lan,
    const std::optional<platform::TacticalFeed::AgreedPacing>& agreed) {
    namespace ui = presentation::ui;
    if (!speed_notice) {
        if (!perf_host || !hud || !hud->hud()) return;
        auto* layer = memnew(CanvasLayer); layer->set_layer(41); perf_host->add_child(layer);
        auto* label = memnew(EawrUiLabel); label->set_name("SharedSpeedNotice"); label->set_role("L_Text");
        label->set_theme(hud->hud()->get_theme());
        label->set_position(Vector2(24, 104)); label->set_size(Vector2(900, 48)); label->set_wrap(true);
        label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        layer->add_child(label);
        speed_notice = label;
    }
    const auto now_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    std::uint32_t requested = ui::nominal_rate;
    bool advancing = running;
    // A speed event is formatted once, when its identity is new: the GC child's clock event count (lock-free; the
    // owner view is read only for a new one), or the skirmish options change tick.
    if (agreed) {
        requested = agreed->target_rate;
        advancing = advancing && !agreed->paused;
        if (options.shared_speed_notice) {
            std::string line;
            if (const auto revision = options.shared_speed_notice(speed_notice_text.revision(), line); revision != speed_notice_text.revision())
                speed_notice_text.change(revision, std::move(line), now_ms);
        }
    } else {
        requested = ui::speed_step_rates[std::min<std::size_t>(lan.options.tactical_speed, ui::speed_step_rates.size() - 1)];
        advancing = advancing && lan.phase == LanPhase::running && !lan.clock_paused;
        if (lan.options_actor && lan.options_change_tick != speed_notice_text.revision())
            speed_notice_text.change(lan.options_change_tick,
                lan.options_name + " set the battle speed to " + ui::speed_factor_label(requested), now_ms);
    }
    if (!speed_notice_text.refresh(static_cast<std::uint64_t>(live_session->presented_tick()), now_ms, requested, advancing)) return;
    auto* label = static_cast<EawrUiLabel*>(speed_notice);
    label->set_text(String::utf8(speed_notice_text.text().c_str()));
    label->set_visible(!speed_notice_text.text().empty());
}

// FS-R07, WR-90: the ATTACKER ENTRY POSITION marker the retreat cinematic is framed from. The original takes the first
// listed attacker marker (no nearest-to-defender test, #8368); the countdown turn and the exit flight use the same one.
void MapMode::State::read_retreat_entry(const assets::Map& map) {
    retreat_cinematic = {};
    const auto named = [](const assets::Placement& placement, const std::string_view name) {
        return !placement.type_candidates.empty() && ieq(placement.type_candidates.front().logical_name, name);
    };
    const auto complete = [](const assets::Placement& placement) {
        return placement.position && placement.orientation_degrees
            && (placement.orientation_status == assets::OrientationStatus::yaw_only
                || placement.orientation_status == assets::OrientationStatus::three_axis);
    };
    const assets::Placement* entry = nullptr;
    for (const auto& placement : map.placements) {
        if (!complete(placement) || !named(placement, "Attacker Entry Position")) continue;
        entry = &placement;
        break;
    }
    if (!entry) return;
    const auto geometry_of = [](const assets::Placement& marker) {
        presentation::camera::RetreatCameraInput geometry;
        geometry.entry = {marker.position->x, marker.position->y, marker.position->z};
        geometry.departure_direction = presentation::camera::retreat_departure_direction(
            marker.orientation_degrees->y, marker.orientation_degrees->z);
        // UFS-R02: the retained entry/destination span is unresolved; the constructor value is zero. The destination is the
        // marker itself until a capture says otherwise.
        geometry.destination = geometry.entry;
        return geometry;
    };
    retreat_cinematic.geometry = geometry_of(*entry);
    // SK-ARR-02, UAR-01: the campaign battle entry places the invading fleet at the attacker marker nearest the first defender
    // marker (the retreat cinematic above keeps the first listed one, #8368), so the arrival camera frames that one.
    retreat_cinematic.arrival_geometry = retreat_cinematic.geometry;
    std::vector<const assets::Placement*> attackers;
    const assets::Placement* first_defender = nullptr;
    for (const auto& placement : map.placements) {
        if (!placement.position || !placement.orientation_degrees) continue;
        if (named(placement, "Attacker Entry Position")) attackers.push_back(&placement);
        else if (!first_defender && named(placement, "Defending Forces Position")) first_defender = &placement;
    }
    std::vector<std::array<float, 3>> attacker_points;
    for (const auto* marker : attackers) attacker_points.push_back({marker->position->x, marker->position->y, marker->position->z});
    std::optional<std::array<float, 3>> defender_point;
    if (first_defender) defender_point = std::array<float, 3>{first_defender->position->x, first_defender->position->y, first_defender->position->z};
    if (const auto nearest = presentation::camera::arrival_entry_marker(attacker_points, defender_point)) {
        const assets::Placement& marker = *attackers[*nearest];
        // A nearest marker whose facing the map does not give completely cannot be framed: the first listed one stays.
        if (complete(marker)) retreat_cinematic.arrival_geometry = geometry_of(marker);
    }
}

bool MapMode::State::retreat_cinematic_ready() {
    if (!retreat_cinematic.geometry || !filesystem || !space || !live_session || !cinematics_allowed()) return false;
    if (!retreat_cinematic.unlocked_tried) {
        retreat_cinematic.unlocked_tried = true;
        constexpr std::string_view tactical_path = "data/xml/tacticalcameras.xml";
        constexpr std::string_view constants_path = "data/xml/gameconstants.xml";
        auto tactical_bytes = filesystem->open(tactical_path);
        auto constants_bytes = filesystem->open(constants_path);
        if (tactical_bytes && constants_bytes) {
            const std::string tactical_sha = hash_bytes(tactical_bytes.value());
            const std::string constants_sha = hash_bytes(constants_bytes.value());
            auto loaded = presentation::camera::load_constants({tactical_bytes.value(), tactical_path, tactical_sha},
                {constants_bytes.value(), constants_path, constants_sha}, presentation::camera::Mode::unlocked);
            if (loaded) retreat_cinematic.unlocked = loaded.value().constants;
        }
    }
    return retreat_cinematic.unlocked.has_value();
}

void MapMode::State::update_retreat_cinematic(const sim::tactical::RetreatState& retreat, const std::uint64_t tick) {
    if (!retreat_cinematic_ready()) return;
    if (retreat.phase != sim::tactical::RetreatPhase::escaping) { end_retreat_cinematic(); return; }
    auto& cinematic = retreat_cinematic;
    cinematic.frame = retreat.cinematic_frame;
    cinematic.tick = tick;
    cinematic.roster = !retreat.actors.empty();
    // FS-R09: the attached shots follow the retreating player's station; a removed station keeps its last transform.
    // Read from the session itself: this runs every drawn frame, and prepared_battle() copies the whole battle (#12687).
    if (const auto* combat = live_session->combat()) {
        const auto& starbases = live_session->victory().starbase_types;
        for (const auto& unit : live_session->visible_units()) {
            if (unit.owner != retreat.player || !std::binary_search(starbases.begin(), starbases.end(), unit.type)) continue;
            // The model path includes the type's ranged-target Z adjust.
            const auto* profile = combat->find(unit.type);
            const double adjust = profile ? to_double(profile->ranged_target_z_adjust) : 0.0;
            cinematic.station = std::array<float, 3>{static_cast<float>(unit.position[0]),
                static_cast<float>(unit.position[1]), static_cast<float>(unit.position[2] + adjust)};
            break;
        }
    }
    if (!cinematic.roster && !cinematic.station) { end_retreat_cinematic(); return; }
    if (cinematic.ended_by_script) { apply_retreat_flight(retreat); return; } // TSC-16: the escape runs on, seen by the player's camera
    if (!cinematic.active) {
        cinematic.active = true;
        // The battle UI and fog hide for the cinematic like the battlecam's; its world input is dropped.
        space->live_camera_movie(true, {});
        if (live_fog) live_fog->set_movie_hidden(true);
        if (hud) hud->set_movie_mode(true);
        if (battle) {
            battle->command_click(ui::OrderMode::none, false, *live_session, ui::CommandOrigin::hud_button);
            battle->cancel();
        }
    }
    live_session->set_cinematic_pacing(true);
    apply_retreat_flight(retreat);
    apply_retreat_pose();
}

// FC-R04: the faction numbers of the escape flight. A faction that does not author a tag (stock Empire does not
// author the consumed increment: its Space_Retreat_Flight_Increment is a different, ignored spelling) uses the debug
// build's defaults, 250 and 2.
presentation::camera::RetreatFlightRates MapMode::State::read_retreat_flight_rates(const std::string& faction) const {
    presentation::camera::RetreatFlightRates rates;
    if (!catalog) return rates;
    const auto resolved = catalog->resolve(faction, data::Category::faction);
    if (!resolved) return rates;
    const auto number = [&](const std::string_view key) -> std::optional<double> {
        const auto* field = resolved.value().value(key);
        if (!field) return std::nullopt;
        data::tag_trace::used(field->value);
        const std::string text = field->value.raw_text;
        char* end = nullptr;
        const double parsed = std::strtod(text.c_str(), &end);
        if (end == text.c_str() || !std::isfinite(parsed)) return std::nullopt;
        return parsed;
    };
    if (const auto increment = number("Space_Retreat_Flight_Move_Increment"))
        rates.increment = static_cast<float>(*increment);
    if (const auto wait = number("Space_Retreat_Unit_Increment_Wait_Frames"))
        rates.wait_frames = static_cast<std::int32_t>(std::clamp(*wait, -1.0e6, 1.0e6));
    return rates;
}

// FS-R07, FC-R04, FC-R05, RC-07: the escape flight is drawn by the live view from the simulation's cinematic frame.
void MapMode::State::apply_retreat_flight(const sim::tactical::RetreatState& state) {
    auto& cinematic = retreat_cinematic;
    if (!cinematic.roster || !cinematic.geometry || !cinematic.unlocked || !live_session) {
        if (live_session) live_session->set_retreat_flight(std::nullopt);
        return;
    }
    if (cinematic.rates_player != state.player) {
        cinematic.rates = read_retreat_flight_rates(live_session->player_faction(state.player));
        cinematic.rates_player = state.player;
    }
    LiveSessionView::RetreatFlightSetup setup;
    setup.geometry = {cinematic.geometry->entry, cinematic.geometry->departure_direction};
    setup.rates = cinematic.rates;
    // The object fade is measured from the ship shot's camera, where the cinematic starts.
    auto ship_shot = *cinematic.geometry;
    ship_shot.station.reset();
    ship_shot.ship_shot = true;
    const auto first = presentation::camera::retreat_camera(ship_shot, 0, *cinematic.unlocked);
    setup.eye = first ? first.value().eye : cinematic.geometry->entry;
    setup.fade_begin = cinematic.unlocked->object_fade_begin;
    setup.fade_end = cinematic.unlocked->object_fade_end;
    live_session->set_retreat_flight(std::move(setup));
}

bool MapMode::State::apply_retreat_pose() {
    auto& cinematic = retreat_cinematic;
    if (!cinematic.active || !cinematic.geometry || !cinematic.unlocked || !space || !live_session) return false;
    auto input = *cinematic.geometry;
    input.station = cinematic.station;
    input.ship_shot = cinematic.roster;
    // The battle presents between its last two ticks; only the orbit uses the part of a frame.
    const double lag = std::clamp(live_session->presented_tick() - static_cast<double>(cinematic.tick), -1.0, 0.0);
    const double position = static_cast<double>(cinematic.frame) + lag;
    const auto whole = static_cast<std::uint32_t>(std::max(0.0, std::floor(position)));
    const float fraction = static_cast<float>(std::max(0.0, position - std::floor(position)));
    const auto pose = presentation::camera::retreat_camera(input, whole, *cinematic.unlocked, fraction);
    if (!pose) return false;
    const auto eye = presentation::space::render_from_source({pose.value().eye[0], pose.value().eye[1], pose.value().eye[2]});
    const auto aim = presentation::space::render_from_source({pose.value().target[0], pose.value().target[1], pose.value().target[2]});
    space->live_camera_movie(true, {aim.x, aim.y, aim.z});
    space->live_camera_movie_eye({eye.x, eye.y, eye.z});
    space->live_camera_movie_fov(std::nullopt);
    space->live_camera_movie_clip(std::pair{pose.value().near_clip, pose.value().far_clip});
    return true;
}

void MapMode::State::end_retreat_cinematic() {
    auto& cinematic = retreat_cinematic;
    if (!cinematic.active && !cinematic.ended_by_script) return;
    cinematic.ended_by_script = false;
    cinematic.rates_player.reset();
    if (live_session) live_session->set_retreat_flight(std::nullopt);
    if (cinematic.active) end_retreat_shot(true);
}

void MapMode::State::end_retreat_shot(const bool immediate) {
    retreat_cinematic.active = false;
    if (live_session) live_session->set_cinematic_pacing(false);
    set_movie_mode(false, immediate);
}

// SK-ARR-01: the arrival cinematic needs the attacker entry marker (the retreat cinematic's geometry), a space battle and
// In_Game_Cinematics. Nothing else gates it here: the campaign parent has already refused multiplayer, a held hyperspace
// arrival and a story-linked battle (SK-ARR-13).
bool MapMode::State::arrival_cinematic_ready() {
    return retreat_cinematic.geometry && filesystem && space && live_session && cinematics_allowed();
}

void MapMode::State::update_arrival_cinematic(const MapMode::ArrivalRequest& request, const std::uint64_t tick) {
    auto& cinematic = arrival_cinematic;
    if (cinematic.finished) return;
    if (!presentation::camera::arrival_cinematic_running(static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 1U << 30)))) {
        end_arrival_cinematic();
        cinematic.finished = true;
        return;
    }
    if (!arrival_cinematic_ready()) return; // not drawable yet, or the map has no entry marker
    if (!cinematic.active) {
        // SK-ARR-03/04: every shot ends on the tactical camera's pose at the start, read once here.
        const auto frame = space->live_camera_frame();
        if (!frame || !retreat_cinematic.arrival_geometry) return;
        presentation::camera::ArrivalCameraInput input;
        input.role = request.attacker ? presentation::camera::ArrivalRole::attacker : presentation::camera::ArrivalRole::defender;
        input.shot_choice = presentation::camera::arrival_shot_from_seed(request.seed);
        // SK-ARR-02: the fleet arrives at the attacker entry marker, along its facing reversed (the retreat cinematic's
        // departure direction is the same reversed facing).
        input.destination = retreat_cinematic.arrival_geometry->entry;
        input.departure_direction = retreat_cinematic.arrival_geometry->departure_direction;
        const auto eye = presentation::space::source_from_render(frame->eye);
        const auto aim = presentation::space::source_from_render(frame->target);
        input.rest_eye = {eye.x, eye.y, eye.z};
        input.look_at = {aim.x, aim.y, aim.z};
        if (!request.attacker) {
            // SK-ARR-04: the defender's first star base, at ground height; the camera's own look-at without one.
            const auto& starbases = live_session->victory().starbase_types;
            for (const auto& unit : live_session->visible_units()) {
                if (unit.owner != request.defender || !std::binary_search(starbases.begin(), starbases.end(), unit.type)) continue;
                input.look_at = {static_cast<float>(unit.position[0]), static_cast<float>(unit.position[1]), 0.0F};
                break;
            }
        }
        cinematic.input = input;
        cinematic.active = true;
        // SK-ARR-05: the battle UI and fog hide for the cinematic like the battlecam's; its world input is dropped and any
        // selection and armed order cleared.
        space->live_camera_movie(true, {});
        if (live_fog) live_fog->set_movie_hidden(true);
        if (hud) hud->set_movie_mode(true);
        if (battle) {
            battle->command_click(ui::OrderMode::none, false, *live_session, ui::CommandOrigin::hud_button);
            battle->cancel();
            battle->clear_selection();
        }
    }
    live_session->set_cinematic_pacing(true);
    apply_arrival_pose();
}

bool MapMode::State::apply_arrival_pose() {
    auto& cinematic = arrival_cinematic;
    if (!cinematic.active || !cinematic.input || !space || !live_session) return false;
    // The battle presents between its last two ticks: the keyed camera is continuous in the presented time.
    const double position = std::clamp(live_session->presented_tick(), 0.0, static_cast<double>(presentation::camera::arrival_rules::duration_frames));
    const auto whole = static_cast<std::uint32_t>(std::floor(position));
    const auto fraction = static_cast<float>(position - std::floor(position));
    cinematic.frame = whole;
    const auto pose = presentation::camera::arrival_camera(*cinematic.input, whole, fraction);
    if (!pose) return false;
    const auto eye = presentation::space::render_from_source({pose.value().eye[0], pose.value().eye[1], pose.value().eye[2]});
    const auto aim = presentation::space::render_from_source({pose.value().target[0], pose.value().target[1], pose.value().target[2]});
    space->live_camera_movie(true, {aim.x, aim.y, aim.z});
    space->live_camera_movie_eye({eye.x, eye.y, eye.z});
    space->live_camera_movie_fov(std::nullopt);
    space->live_camera_movie_clip(std::pair{pose.value().near_clip, pose.value().far_clip});
    return true;
}

void MapMode::State::end_arrival_cinematic(const bool immediate) {
    auto& cinematic = arrival_cinematic;
    if (!cinematic.active) return;
    cinematic.active = false;
    if (live_session) live_session->set_cinematic_pacing(false);
    set_movie_mode(false, immediate);
}

// TSW-16: the model's first fire bone (the debug build's convention for a weapon's muzzle), in the model's own space: its
// position and the direction of its first axis, which is the direction the weapon fires along.
std::optional<MapMode::State::TswDishBone> MapMode::State::read_tsw_dish_bone(const LiveSessionView& live,
        const sim::tactical::TypeId type, const vfs::Vfs& filesystem) {
    const auto* tables = live.tables();
    if (tables == nullptr) return std::nullopt;
    std::string path;
    for (const auto& candidate : tables->units) if (battle::type_id(candidate.id) == type) { path = candidate.model_path; break; }
    if (path.empty()) return std::nullopt;
    const auto model = assets::load_model(filesystem, path);
    if (!model) return std::nullopt;
    const auto frames = units::bind_frames(model.value());
    if (!frames) return std::nullopt;
    for (std::size_t index = 0; index < model.value().bones.size() && index < frames.value().size(); ++index) {
        if (!ieq(model.value().bones[index].name, "MuzzleA_00")) continue;
        const auto& frame = frames.value()[index];
        TswDishBone bone;
        for (std::size_t row = 0; row < 3; ++row) {
            bone.position[row] = static_cast<float>(to_double(frame.rows[row][3]));
            bone.forward[row] = static_cast<float>(to_double(frame.rows[row][0]));
        }
        return bone;
    }
    return std::nullopt;
}

// TSW-16: the dish bone of each super weapon object, read once when the battle first shows the object, so the power-up
// itself never reads a model file on the frame thread.
void MapMode::State::resolve_tsw_dish_bones() {
    const auto& latest = live_session->battle_frame().latest;
    if (!latest || latest->tsw_views().empty() || !filesystem) return;
    for (const auto& view : latest->tsw_views()) {
        if (!tsw_cinematic.seen.insert(view.unit).second) continue;
        for (const auto& instance : latest->instances()) {
            if (instance.entity_id != view.unit) continue;
            if (!tsw_cinematic.bones.contains(instance.type_id))
                tsw_cinematic.bones.emplace(instance.type_id, read_tsw_dish_bone(*live_session, instance.type_id, *filesystem));
            break;
        }
    }
}

// TSW-16: the super weapon's power-up cinematic. The event names the object and the battle tick that accepted the power-up;
// the shot is a function of the presented tick from there. The object must be drawn (its model box gives the dish's pose
// and the shot's scale); an object the local view does not draw (fog, no model) plays no cinematic: the least visible
// choice while it is unverified whether the debug build shows it for an object the player cannot see.
void MapMode::State::update_tsw_cinematic() {
    auto& cinematic = tsw_cinematic;
    if (!live_session || !space || !space_population) return;
    const bool running = live_session->phase() == LiveSessionView::Phase::running;
    const double presented = live_session->presented_tick();
    if (running) resolve_tsw_dish_bones();
    if (cinematic.active) {
        const auto frame = static_cast<std::uint64_t>(std::max(0.0, std::floor(presented - static_cast<double>(cinematic.start_tick))));
        if (!running || !presentation::camera::tsw_cinematic_running(static_cast<std::uint32_t>(std::min<std::uint64_t>(frame, 1U << 30))))
            end_tsw_cinematic();
        return;
    }
    // The cinematic takes the camera from a battlecam shot too; a campaign cinematic never overlaps a super weapon.
    if (!running || !filesystem || !cinematics_allowed() || retreat_cinematic.active || arrival_cinematic.active) return;
    for (const auto& record : live_session->battle_frame().reached) {
        for (const auto& event : record.events) {
            if (event.kind != sim::tactical::EventKind::tsw_power_up_started || event.tick <= cinematic.handled_tick) continue;
            cinematic.handled_tick = event.tick;
            const double frame = std::floor(presented - static_cast<double>(event.tick));
            if (!presentation::camera::tsw_cinematic_running(
                    static_cast<std::uint32_t>(std::clamp(frame, 0.0, static_cast<double>(1U << 30))))) continue;
            const auto& visible = live_session->visible_units();
            const auto unit = std::find_if(visible.begin(), visible.end(), [&event](const auto& item) { return item.entity == event.unit; });
            if (unit == visible.end()) continue;
            const auto box = space_population->live_ship_box(unit->ship);
            if (!box) continue;
            // The model's radius and centre in source coordinates: the box is model-local, so its centre goes through the
            // model's rotation and its radius is the largest half extent scaled by that axis' column length.
            std::array<float, 3> center_local{};
            for (std::size_t i = 0; i < 3; ++i) center_local[i] = (box->low[i] + box->high[i]) * 0.5F;
            std::array<float, 3> center{};
            float radius = 0.0F;
            for (std::size_t col = 0; col < 3; ++col) {
                float norm = 0.0F;
                for (std::size_t row = 0; row < 3; ++row) {
                    const auto element = static_cast<float>(to_double(box->model_to_world.rows[row][col]));
                    norm += element * element;
                    center[row] += element * center_local[col];
                }
                radius = std::max(radius, (box->high[col] - box->low[col]) * 0.5F * std::sqrt(norm));
            }
            for (std::size_t row = 0; row < 3; ++row) center[row] += static_cast<float>(unit->position[row]);
            presentation::camera::TswCameraInput input;
            input.radius = radius;
            // The dish is where the model puts its first fire bone, firing along that bone's forward axis (TSW-16). A model
            // without one falls back to its surface along the object's facing, which the sequence points at the target.
            const auto cached = cinematic.bones.find(unit->type);
            const auto dish_bone = cached == cinematic.bones.end() ? std::optional<TswDishBone>{} : cached->second;
            if (dish_bone) {
                for (std::size_t row = 0; row < 3; ++row) {
                    input.dish[row] = static_cast<float>(unit->position[row]);
                    input.dish_axis[row] = 0.0F;
                    for (std::size_t col = 0; col < 3; ++col) {
                        const auto element = static_cast<float>(to_double(box->model_to_world.rows[row][col]));
                        input.dish[row] += element * dish_bone->position[col];
                        input.dish_axis[row] += element * dish_bone->forward[col];
                    }
                }
                // The fire bone is an emitter point that floats above the hull (stock Death Star: about a tenth of the radius), so
                // looking at it from the side points the camera beside the dish. The dish is where the line from the model's
                // centre (the object's position) through the bone meets the hull as drawn (the pick box's radius).
                const std::array<float, 3> origin{static_cast<float>(unit->position[0]), static_cast<float>(unit->position[1]),
                                                  static_cast<float>(unit->position[2])};
                input.dish = presentation::camera::tsw_dish_on_hull(origin, input.dish, radius);
            } else {
                const auto snapshot = live_session->snapshot_at(event.tick);
                const sim::tactical::TacticalInstance* instance = nullptr;
                if (snapshot) for (const auto& item : snapshot->instances()) if (item.entity_id == event.unit) { instance = &item; break; }
                if (instance == nullptr) continue;
                for (std::size_t row = 0; row < 3; ++row)
                    input.dish_axis[row] = static_cast<float>(to_double(instance->fixed_transform.rows[row][0]));
                const float axis_length = std::sqrt(input.dish_axis[0] * input.dish_axis[0]
                    + input.dish_axis[1] * input.dish_axis[1] + input.dish_axis[2] * input.dish_axis[2]);
                if (!(axis_length > 0.0F)) continue;
                for (std::size_t row = 0; row < 3; ++row) input.dish[row] = center[row] + input.dish_axis[row] / axis_length * radius;
            }
            if (!presentation::camera::tsw_camera(input, 0)) continue; // a degenerate box: no cinematic
            cinematic.input = input;
            cinematic.start_tick = event.tick;
            cinematic.active = true;
            // The battle UI and fog hide like the other cinematics' (SK-ARR-05); the world input is dropped and any
            // selection and armed order cleared.
            space->live_camera_movie(true, {});
            if (live_fog) live_fog->set_movie_hidden(true);
            if (hud) hud->set_movie_mode(true);
            if (battle) {
                battle->command_click(ui::OrderMode::none, false, *live_session, ui::CommandOrigin::hud_button);
                battle->cancel();
                battle->clear_selection();
            }
            live_session->set_cinematic_pacing(true);
            apply_tsw_pose();
            return;
        }
    }
}

bool MapMode::State::apply_tsw_pose() {
    auto& cinematic = tsw_cinematic;
    if (!cinematic.active || !cinematic.input || !space || !live_session) return false;
    const double position = std::max(0.0, live_session->presented_tick() - static_cast<double>(cinematic.start_tick));
    const auto frame = static_cast<std::uint32_t>(std::min(std::floor(position),
        static_cast<double>(presentation::camera::tsw_rules::duration_frames - 1U)));
    const auto pose = presentation::camera::tsw_camera(*cinematic.input, frame);
    if (!pose) return false;
    const auto eye = presentation::space::render_from_source({pose.value().eye[0], pose.value().eye[1], pose.value().eye[2]});
    const auto aim = presentation::space::render_from_source({pose.value().target[0], pose.value().target[1], pose.value().target[2]});
    space->live_camera_movie(true, {aim.x, aim.y, aim.z});
    space->live_camera_movie_eye({eye.x, eye.y, eye.z});
    space->live_camera_movie_fov(std::nullopt);
    space->live_camera_movie_clip(std::pair{pose.value().near_clip, pose.value().far_clip});
    return true;
}

void MapMode::State::end_tsw_cinematic(const bool immediate) {
    auto& cinematic = tsw_cinematic;
    if (!cinematic.active) return;
    cinematic.active = false;
    cinematic.input.reset();
    if (live_session) live_session->set_cinematic_pacing(false);
    set_movie_mode(false, immediate);
}

// TSC-01..TSC-16, HCB-75 (the letterbox) and OPC-13 (Point_Camera_At). The requests of the tactical scripts since the last frame, in
// script order. A battle that is not running ends a cinematic (as the other cinematics) and drops the requests, except that the
// letterbox still follows them.
void MapMode::State::apply_story_requests() {
    if (!live_session) return;
    const auto requests = live_session->take_story_requests();
    const bool running = live_session->phase() == LiveSessionView::Phase::running;
    if (!running && story_cinematic.camera.active()) end_story_cinematic();
    if (!running) script_scroll.stop();
    using script::authoritative::StoryRequestKind;
    if (!running) {
        for (const auto& item : requests) {
            if (!hud) break;
            if (item.request.kind == StoryRequestKind::letter_box) hud->set_script_letterbox(item.request.flag, item.request.seconds);
            else if (item.request.kind == StoryRequestKind::cinematic_mode_start || item.request.kind == StoryRequestKind::cinematic_mode_end)
                hud->release_letterbox(true); // TSC-16: both calls take it off
        }
        return;
    }
    if (!space) {
        // TSC-12 on land: the light follows the script at once, without a blend (R-SEL-08). The camera calls need the space view; the
        // letterbox does not, so the two cinematic mode calls still take it off (TSC-16).
        const auto cinematic = [this](const bool on) {
            ++story_cinematic.environment_requests;
            story_cinematic.environment_cinematic = on;
            if (const auto record = light_change.cinematic(on)) change_light(*record, false);
        };
        const auto select = [this](const std::int64_t index) {
            ++story_cinematic.environment_requests;
            story_cinematic.environment_index = index;
            if (const auto record = light_change.select(index)) change_light(*record, true);
        };
        for (const auto& item : requests) {
            ++story_cinematic.requests;
            if (item.request.kind == StoryRequestKind::environment_index) select(item.request.index);
            else if (item.request.kind == StoryRequestKind::environment_cinematic) cinematic(item.request.flag);
            else if (item.request.kind == StoryRequestKind::letter_box) {
                if (hud) hud->set_script_letterbox(item.request.flag, item.request.seconds);
            } else if (item.request.kind == StoryRequestKind::cinematic_mode_start || item.request.kind == StoryRequestKind::cinematic_mode_end) {
                if (hud) hud->release_letterbox(live_session->time().paused());
            }
        }
        if (light_change_test && live_session->presented_tick() >= static_cast<double>(light_change_test->first))
            select(std::exchange(light_change_test, std::nullopt)->second);
        return;
    }
    namespace cam = presentation::camera;
    for (const auto& item : requests) {
        const auto& request = item.request;
        ++story_cinematic.requests;
        const double now = static_cast<double>(item.tick);
        const auto key = [&request] {
            cam::StoryKeyInput input;
            input.position = request.position;
            input.distance = request.distance;
            input.pitch = request.pitch;
            input.yaw = request.yaw;
            input.euler = request.euler;
            input.object = request.object;
            input.use_object_rotation = request.use_object_rotation;
            input.centre = request.bounds_center;
            return input;
        };
        switch (request.kind) {
        case StoryRequestKind::fade_screen_out: if (hud) hud->set_script_fade("out", request.seconds); break;
        case StoryRequestKind::fade_screen_in: if (hud) hud->set_script_fade("in", request.seconds); break;
        case StoryRequestKind::fade_on: if (hud) hud->set_script_fade("on", 0.0); break;
        case StoryRequestKind::fade_off: if (hud) hud->set_script_fade("off", 0.0); break;
        case StoryRequestKind::environment_index:
            // TSC-12: the space view composes its sky and light from environment record 0 and cannot change record in a battle,
            // so the request is kept (clamped by the map's record count when read) and not drawn: a fidelity-list line.
            ++story_cinematic.environment_requests;
            story_cinematic.environment_index = request.index;
            break;
        case StoryRequestKind::environment_cinematic:
            ++story_cinematic.environment_requests;
            story_cinematic.environment_cinematic = request.flag;
            break;
        case StoryRequestKind::camera_start: {
            // The camera and the target hold where the player's camera is; the battle UI, fog overlay and world input go like the
            // other cinematics'. Starting a running cinematic starts it over.
            const auto frame = space->live_camera_frame();
            if (!frame) break;
            const auto eye = presentation::space::source_from_render(frame->eye);
            const auto aim = presentation::space::source_from_render(frame->target);
            const bool was_active = story_cinematic.camera.active();
            story_cinematic.camera.start(now, {eye.x, eye.y, eye.z}, {aim.x, aim.y, aim.z});
            attract_tries.story_started();
            if (!was_active) {
                space->live_camera_movie(true, {});
                if (live_fog) live_fog->set_movie_hidden(true);
                if (hud) hud->set_story_cinematic(true);
            }
            apply_story_pose();
            break;
        }
        case StoryRequestKind::camera_end: end_story_cinematic(); break;
        case StoryRequestKind::cinematic_mode_start: apply_cinematic_mode(true); break;
        case StoryRequestKind::cinematic_mode_end: apply_cinematic_mode(false); break;
        case StoryRequestKind::letter_box: if (hud) hud->set_script_letterbox(request.flag, request.seconds); break;
        case StoryRequestKind::point_camera:
            // OPC-13: the player's camera looks at the point at once, also under a story cinematic (M12's hand-back), in script order
            // with the camera calls around it.
            space->live_camera_point_at(static_cast<float>(request.position[0]), static_cast<float>(request.position[1]));
            break;
        case StoryRequestKind::scroll_camera:
            // OPC-20: under a cinematic the scroll is the cinematic camera's; else the player's camera scrolls, frame by frame.
            if (story_cinematic.camera.active())
                story_cinematic.camera.scroll_to(now, request.position, request.object, presentation::camera::script_scroll_step);
            else script_scroll.start({request.position[0], request.position[1]}, request.object);
            break;
        case StoryRequestKind::camera_key:
            if (request.transition) story_cinematic.camera.transition_camera_key(now, key(), request.seconds);
            else story_cinematic.camera.set_camera_key(now, key());
            break;
        case StoryRequestKind::target_key:
            if (request.transition) story_cinematic.camera.transition_target_key(now, key(), request.seconds);
            else story_cinematic.camera.set_target_key(now, key());
            break;
        case StoryRequestKind::to_tactical: {
            // TSC-04: back to the player's camera over the time, put first at its farthest zoom. The goal is the player's camera,
            // not the drawn one (that is the cinematic's own pose). Outside a cinematic the call changes nothing (unverified).
            if (!story_cinematic.camera.active()) break;
            const auto frame = space->live_camera_hand_back_frame();
            if (!frame) break;
            const auto eye = presentation::space::source_from_render(frame->eye);
            const auto aim = presentation::space::source_from_render(frame->target);
            story_cinematic.camera.transition_to_tactical(now, request.seconds, {eye.x, eye.y, eye.z}, {aim.x, aim.y, aim.z});
            break;
        }
        }
    }
}

void MapMode::State::apply_cinematic_mode(const bool start) {
    const auto mode = script_cinematic_mode(start, cinematic_owner(story_cinematic.camera.active(),
        arrival_cinematic.active || retreat_cinematic.active, tsw_cinematic.active, space->live_camera_movie(), attract_tries.retry()));
    attract_tries.scripted(mode);
    run_script_cinematic_mode(mode, [this] { end_cinematic_by_script(); }, [this] { set_movie_mode(true); });
    // The demo battle has no player camera to give back: its view is the map's saved camera.
    if (mode == ScriptCinematicMode::end && options.attract && attract_motion)
        space->set_attract_pose(attract_motion->pose().eye, attract_motion->pose().target);
}

// Every cinematic that runs ends for good, and the letterbox leaves over half a second (at once while the game is paused), a script's
// own Letter_Box_In included, also when no cinematic runs. The simulation is not told: a retreat goes on by its own clock (FS-R05).
void MapMode::State::end_cinematic_by_script() {
    end_story_cinematic(false);
    if (arrival_cinematic.active) { end_arrival_cinematic(false); arrival_cinematic.finished = true; }
    if (retreat_cinematic.active) { retreat_cinematic.ended_by_script = true; end_retreat_shot(false); }
    end_tsw_cinematic(false); // its start event is handled already, so the shot does not come back
    if (space->live_camera_movie()) set_movie_mode(false);
    if (hud) hud->release_letterbox(live_session->time().paused());
}

bool MapMode::State::apply_story_pose() {
    auto& cinematic = story_cinematic.camera;
    if (!cinematic.active() || !space || !live_session) return false;
    // TSC-06: an attached object is read from where the last frame posed it, seen by the local player or not (fog, a script
    // hide), with its whole drawn transform. One the frame did not pose leaves the last matrix it had.
    const auto read_unit = [this](const std::uint64_t id) -> std::optional<presentation::camera::StoryAttachment> {
        const auto unit = live_session->unit_pose(id);
        if (!unit) return std::nullopt;
        presentation::camera::StoryAttachment attached;
        attached.position = unit->position;
        attached.transform = unit->transform;
        attached.z_adjust = unit->z_adjust;
        return attached;
    };
    const presentation::camera::StoryAttachmentReader reader(read_unit);
    const auto pose = cinematic.pose(live_session->presented_tick(), reader);
    if (!pose) return false;
    const auto eye = presentation::space::render_from_source({pose->eye[0], pose->eye[1], pose->eye[2]});
    const auto aim = presentation::space::render_from_source({pose->target[0], pose->target[1], pose->target[2]});
    space->live_camera_movie(true, {aim.x, aim.y, aim.z});
    space->live_camera_movie_eye({eye.x, eye.y, eye.z});
    space->live_camera_movie_cinematic_fov(std::nullopt); // TSC-15
    space->live_camera_movie_clip(std::nullopt);
    // The demo battle's locked view draws the pose it is given, as it does for the battle camera's shots.
    if (options.attract) space->set_attract_pose({eye.x, eye.y, eye.z}, {aim.x, aim.y, aim.z});
    return true;
}

bool MapMode::State::step_script_scroll() {
    if (!script_scroll.active() || !space || !live_session || space->live_camera_movie()) return false;
    const auto frame = space->live_camera_frame();
    if (!frame) return false;
    // The scroll moves the camera's pivot, which the drawn frame's target leaves at a signed distance (CAMIN-NEG-1).
    const auto pivot = space->live_camera_pivot();
    const auto from = presentation::space::source_from_render(pivot ? *pivot : frame->target);
    std::optional<std::array<double, 2>> object_at;
    if (const auto object = script_scroll.object(); object && battle) object_at = battle->tether_position(*live_session, *object);
    presentation::camera::ScriptScroll::Bounds bounds;
    if (const auto map = space->live_camera_bounds()) bounds = {{map->min_x, map->min_y}, {map->max_x, map->max_y}};
    const auto step = script_scroll.step({from.x, from.y}, object_at, bounds);
    if (!step) return false;
    space->live_camera_point_at(static_cast<float>(step->look_at[0]), static_cast<float>(step->look_at[1]));
    if (step->follow && battle) battle->tether_follow(*step->follow);
    return true;
}

void MapMode::State::end_story_cinematic(const bool immediate) {
    if (!story_cinematic.camera.active()) return;
    story_cinematic.camera.end();
    if (hud) hud->set_story_cinematic(false);
    set_movie_mode(false, immediate); // the player's camera, fog overlay and UI come back at once
}

} // namespace eawr::presentation::godot_backend
