#pragma once
#include "eawr/battle/start.hpp"
#include "eawr/vfs/vfs.hpp"
#include "lan_lobby_screen.hpp"
#include "eawr/skirmish/land_flag.hpp"
#include "online_service_settings.hpp"
#include "dialog_rectangles.hpp"
#include "settings_store.hpp"
#include "skirmish_prepare.hpp"
#include "galactic_lobby_backend.hpp"
#include "checkpoint_lobby_model.hpp"
#include "galactic/seat_offer_words.hpp"
#include "ui/load_game_view.hpp"
#include "saved_games.hpp"
#include <array>
#include <future>

#include "viewer_path.hpp"

#include "ui/dialog_builder.hpp"
#include "ui/font_provider.hpp"
#include "ui/input_routing.hpp"
#include "ui/kit.hpp"
#include "ui/message_box_view.hpp"
#include "ui/theme_builder.hpp"
#include "ui/staging_preview.hpp"
#include "galaxy_preview.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/ui/dialog_catalog.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/net/tcp_transport.hpp"
#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/presentation/ui/lan_lobby.hpp"
#include "eawr/presentation/ui/faction_display.hpp"
#include "eawr/presentation/ui/skirmish_setup.hpp"
#include "eawr/presentation/ui/theme.hpp"
#include "eawr/skirmish/setup.hpp"
#include "eawr/scene/scene.hpp"

#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/popup_menu.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/v_scroll_bar.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <map>
#include <functional>
#include <optional>
#include <numeric>
#include <set>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace model = presentation::ui;
namespace data = eawr::data::ui;

// The text key a Galactic Conquest difficulty entry shows as in the lobby (lan_lobby_screen_galactic.cpp): the stock AI caption
// of the level it stands for, or the entry's own authored name.
[[nodiscard]] std::string ai_seat_caption(std::string_view difficulty);
// What an AI caption key shows: the stack's own text for it (a mod's "AI on Spice"), else Easy / Normal / Hard.
[[nodiscard]] godot::String ai_caption_text(std::optional<data::TextLookup>& lookup, const std::string& key);
// The same, by the level the campaign's own entry stands for (campaign may be null).
[[nodiscard]] std::string ai_seat_caption(const sim::galactic::MpLobbyCampaign* campaign, std::string_view difficulty);
static_assert(model::lan_command_seat_limit == sim::max_match_seats);
// WGP-71: a campaign room's two auto-resolve choices, in the drop-down's order; any value but Always shows as Ask.
struct GalacticAutoResolveChoice { std::uint32_t value; const char* caption; };
inline constexpr std::array<GalacticAutoResolveChoice, 2> galactic_auto_resolve_choices{{
    {net::galactic_lobby_auto_resolve_always, "Always"}, {net::galactic_lobby_default_auto_resolve, "Ask"}}};
[[nodiscard]] constexpr std::size_t galactic_auto_resolve_choice(const std::uint32_t value) noexcept {
    return value == net::galactic_lobby_auto_resolve_always ? 0U : 1U;
}

// #14110 / RF-07: the auto-resolve rules a new room opens with and the dialog's Defaults restore: the feature file's values.
[[nodiscard]] inline sim::galactic::AutoResolveSelection new_room_auto_resolve_rules() {
    const auto& features = ActiveSettings::features();
    return net::galactic_lobby_auto_resolve_rules(features.session_value(model::RevisedFeature::modern_auto_resolve) != 0,
        features.session_value(model::RevisedFeature::auto_resolve_difficulty) != 0);
}

namespace lan_lobby_detail {

// Above the loading screen (98) and under the message box (100): modal, so nothing under it takes
// input (UI-I1).
inline constexpr int screen_layer = 99;
// Keep the established 1080p geometry while following the front end's letterbox rule.
inline constexpr float lobby_width = 1920.0F;
inline constexpr float lobby_height = 1080.0F;

// The retail game types the host options list shows, with the text keys of the name and of the
// description (debug build, MNU-27). The space game and the campaign (Galactic Conquest, GCMP-07) are playable in this build.
struct GameTypeEntry {
    const char* name;
    const char* description;
    bool available;
};
inline constexpr GameTypeEntry game_types[] = {
    {"TEXT_GAME_TYPE_CAMPAIGN", "TEXT_GAME_DESCRIPTION_CAMPAIGN", true},
    {"TEXT_GAME_TYPE_TEAM_LAND", "TEXT_GAME_DESCRIPTION_TEAM_LAND", skirmish::land_skirmish_enabled},
    {"TEXT_GAME_TYPE_TEAM_SPACE", "TEXT_GAME_DESCRIPTION_TEAM_SPACE01", true},
    {"TEXT_GAME_TYPE_CAPTURE_CONTROL_POINTS", "TEXT_GAME_DESCRIPTION_CAPTURE_CONTROL_POINTS", false},
};

// The game type that opens a Galactic Conquest room (GCMP-07); every other type is a skirmish room.
inline constexpr const char* galactic_game_type = "TEXT_GAME_TYPE_CAMPAIGN";
// #3776 L3: under the land skirmish build option this host game type lists land maps; every other skirmish type lists space maps.
inline constexpr const char* land_game_type = "TEXT_GAME_TYPE_TEAM_LAND";

inline constexpr const char* lobby_dialog = "IDD_LAN_LOBBY_DIALOG";
inline constexpr const char* host_dialog = "IDD_INTERNET_HOST_OPTIONS_DIALOG";
inline constexpr const char* staging_dialog = "IDD_LAN_STAGING_DIALOG";
inline constexpr const char* filter_dialog = "IDD_LOBBY_GAME_LIST_FILTER_DIALOG";
inline constexpr const char* direct_dialog = "IDD_IP_DIRECT_CONNECT_DIALOG";

// Our own extra control on the lobby: retail has no way in for a typed address.
inline constexpr const char* direct_button = "EAWR_LAN_DIRECT_CONNECT_BUTTON";
inline constexpr const char* lan_source_button = "EAWR_LOBBY_LAN_SOURCE";
inline constexpr const char* online_source_button = "EAWR_LOBBY_ONLINE_SOURCE";
inline constexpr const char* invitation_edit = "EAWR_LOBBY_INVITATION_CODE";
inline constexpr const char* cancel_join_button = "EAWR_LOBBY_CANCEL_JOIN";
inline constexpr const char* refresh_button = "EAWR_LOBBY_REFRESH";
inline constexpr const char* prev_button = "EAWR_LOBBY_PREV_PAGE";
inline constexpr const char* next_button = "EAWR_LOBBY_NEXT_PAGE";
inline constexpr const char* page_label = "EAWR_LOBBY_PAGE_LABEL";
inline constexpr const char* code_button = "EAWR_LOBBY_JOIN_CODE";
inline constexpr const char* online_notice_label = "EAWR_LOBBY_ONLINE_NOTICE";
inline constexpr const char* prompt_panel = "EAWR_LOBBY_PROMPT";
inline constexpr const char* prompt_edit = "EAWR_LOBBY_PROMPT_PASSWORD";
inline constexpr const char* prompt_title_label = "EAWR_LOBBY_PROMPT_TITLE";
inline constexpr const char* prompt_error_label = "EAWR_LOBBY_PROMPT_ERROR";
inline constexpr const char* prompt_ok_button = "EAWR_LOBBY_PROMPT_OK";
// Hot join: the factions a new person can choose in a running game; the buttons are numbered.
inline constexpr const char* faction_choice_panel = "EAWR_FACTION_CHOICE";
inline constexpr const char* faction_choice_button = "EAWR_FACTION_CHOICE_";
inline constexpr const char* faction_choice_cancel = "EAWR_FACTION_CHOICE_CANCEL";
inline constexpr const char* prompt_cancel_button = "EAWR_LOBBY_PROMPT_CANCEL";

[[nodiscard]] inline String text(const std::string& value) {
    return String::utf8(value.c_str(), static_cast<int64_t>(value.size()));
}

[[nodiscard]] inline std::string utf8(const String& value) {
    const CharString converted = value.utf8();
    return std::string(converted.get_data(), static_cast<std::size_t>(converted.length()));
}

[[nodiscard]] inline bool same_ci(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const char x, const char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

// True when the two names differ by at most one insertion, deletion, substitution or adjacent swap.
[[nodiscard]] inline bool within_one_edit(const std::string& a, const std::string& b) {
    if (a.size() > b.size() + 1 || b.size() > a.size() + 1) return false;
    if (a.size() == b.size()) {
        std::vector<std::size_t> differ;
        for (std::size_t index = 0; index < a.size() && differ.size() <= 2; ++index) {
            if (std::tolower(static_cast<unsigned char>(a[index])) != std::tolower(static_cast<unsigned char>(b[index]))) {
                differ.push_back(index);
            }
        }
        if (differ.size() <= 1) return true;
        return differ.size() == 2 && differ[1] == differ[0] + 1
            && std::tolower(static_cast<unsigned char>(a[differ[0]])) == std::tolower(static_cast<unsigned char>(b[differ[1]]))
            && std::tolower(static_cast<unsigned char>(a[differ[1]])) == std::tolower(static_cast<unsigned char>(b[differ[0]]));
    }
    const std::string& shorter = a.size() < b.size() ? a : b;
    const std::string& longer = a.size() < b.size() ? b : a;
    std::size_t skipped = 0;
    for (std::size_t index = 0, other = 0; index < shorter.size(); ++other) {
        if (other >= longer.size()) return false;
        if (std::tolower(static_cast<unsigned char>(shorter[index])) == std::tolower(static_cast<unsigned char>(longer[other]))) {
            ++index;
        } else if (++skipped > 1) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline std::filesystem::path default_font_cache(const std::filesystem::path& given) {
    if (!given.empty()) return given;
    const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
    for (int64_t index = 0; index + 1 < arguments.size(); ++index) {
        if (arguments[index] == String("--eawr-font-cache")) return ViewerPath{utf8(arguments[index + 1])}.native();
    }
    if (const String environment = OS::get_singleton()->get_environment("EAWR_FONT_CACHE"); !environment.is_empty()) {
        return ViewerPath{utf8(environment)}.native();
    }
    const std::filesystem::path project =
        ViewerPath{utf8(ProjectSettings::get_singleton()->globalize_path("res://"))}.native();
    return (project / ".." / ".." / ".." / "out" / "fonts").lexically_normal();
}

// "MP_Color_Red" shows as "Red".
[[nodiscard]] inline std::string colour_name(const std::string& constant) {
    constexpr std::string_view prefix = "MP_Color_";
    return constant.compare(0, prefix.size(), prefix) == 0 ? constant.substr(prefix.size()) : constant;
}

[[nodiscard]] inline bool same_slots(const std::optional<std::vector<skirmish::LobbySlot>>& a,
                              const std::optional<std::vector<skirmish::LobbySlot>>& b) {
    if (a.has_value() != b.has_value()) return false;
    if (!a) return true;
    if (a->size() != b->size()) return false;
    for (std::size_t index = 0; index < a->size(); ++index) {
        const skirmish::LobbySlot& x = (*a)[index];
        const skirmish::LobbySlot& y = (*b)[index];
        if (x.slot != y.slot || x.faction != y.faction || x.team != y.team || x.human != y.human
            || x.colour_index != y.colour_index) return false;
    }
    return true;
}

// LLB-08: network staging has nine authored row gadgets; local setup keeps WSS-08's eight.
[[nodiscard]] inline std::uint32_t network_row_count(const skirmish::SetupMap& map) {
    return skirmish::setup_row_count(map, false);
}

// Staging is editable before admission too; WSS-17/18 gate Ready and Start.
[[nodiscard]] inline skirmish::FixtureOptions staging_options(const skirmish::SetupSelection& selection) {
    skirmish::FixtureOptions options;
    options.map = selection.map;
    options.slots = selection.slots;
    options.open_slots = selection.open_slots;
    options.match = selection.match;
    options.space_fleet_grouping = local_fleet_grouping();
    options.cheats_permitted = selection.cheats_permitted; // DC-7 #8374: the host's switch reaches every peer in the staging options
    if (options.match) {
        if (auto condition = sim::tactical::parse_victory_condition(options.match->tactical_win_condition))
            options.victory_condition = condition.value();
    }
    return options;
}

[[nodiscard]] inline std::uint32_t now_ms() { return static_cast<std::uint32_t>(Time::get_singleton()->get_ticks_msec()); }

// #7842: the faction combos' list for the map this lobby shows (the host's pick, else the map the host offered):
// skirmish::setup_factions_for_map, the helper the local setup screen uses. A template so it can name the private nested types.
template <class ImplT, class ResourcesT>
[[nodiscard]] inline std::vector<skirmish::SetupFaction> lobby_factions(const ImplT& impl, const ResourcesT& resources) {
    const skirmish::SetupMap* map = nullptr;
    if (impl.host && impl.map_index >= 0 && static_cast<std::size_t>(impl.map_index) < resources.maps.size())
        map = &resources.maps[static_cast<std::size_t>(impl.map_index)];
    if (!impl.host && impl.offered && impl.offered->map) {
        for (const skirmish::SetupMap& candidate : resources.maps) {
            if (candidate.path == *impl.offered->map) map = &candidate;
        }
    }
    const auto all = skirmish::setup_factions(*resources.content->catalog);
    return skirmish::setup_factions_for_map(all, map);
}

} // namespace lan_lobby_detail
using namespace lan_lobby_detail;

// The lobby's game list: the retail columns at the retail positions of the row (name, type,
// players, map, ping), a selection bar, the wheel and a double click to join. An ItemList draws one
// text per row, so the five columns need their own control.
class EawrLobbyGameList final : public Control {
    GDCLASS(EawrLobbyGameList, Control)

public:
    struct Row {
        std::array<String, 5> cells;
        Color colour;
        bool running{};
        bool locked{}; // a password room: a padlock before the name
    };

    EawrLobbyGameList() {
        set_theme_type_variation("EawrUi");
        set_focus_mode(FOCUS_ALL);
        set_clip_contents(true);
    }
    void set_rows(std::vector<Row> rows, const int selected) {
        rows_ = std::move(rows);
        selected_ = selected;
        if (first_ >= rows_.size()) first_ = rows_.empty() ? 0 : rows_.size() - 1;
        queue_redraw();
    }
    [[nodiscard]] int selected() const noexcept { return selected_; }
    void select(const int index) {
        selected_ = index;
        queue_redraw();
    }
    [[nodiscard]] std::size_t row_count() const noexcept { return rows_.size(); }

    void _draw() override {
        const Vector2 size = get_size();
        draw_small_frame(*this, Rect2(Vector2(), size), true);
        const KitTextStyle style = kit_text_style(*this, "List_Box");
        const float height = row_height(style);
        const float pad = 4.0F;
        constexpr float columns[5] = {0.0F, 0.25F, 0.45F, 0.56F, 0.91F};
        const std::size_t visible = static_cast<std::size_t>(std::max(1.0F, (size.y - 2.0F * pad) / height));
        for (std::size_t line = 0; line < visible && line + first_ < rows_.size(); ++line) {
            const std::size_t index = line + first_;
            const float y = pad + static_cast<float>(line) * height;
            if (static_cast<int>(index) == selected_) {
                draw_rect(Rect2(pad, y, size.x - 2.0F * pad, height), Color(0.12F, 0.32F, 0.52F, 0.65F));
            }
            const float lock_width = rows_[index].locked ? height * 0.8F : 0.0F;
            if (rows_[index].locked) {
                // The retail look has no lock art: a small body and shackle in the row's colour.
                const float side = height * 0.5F;
                const float left = pad + 3.0F;
                const float top = y + height * 0.3F;
                draw_rect(Rect2(left, top + side * 0.45F, side, side * 0.6F), rows_[index].colour);
                draw_arc(Vector2(left + side * 0.5F, top + side * 0.45F), side * 0.28F, 3.14159265F, 6.2831853F, 12,
                         rows_[index].colour, 1.5F);
            }
            for (std::size_t column = 0; column < 5; ++column) {
                if (style.font.is_null()) continue;
                // The free-seat line already gives the relevant count. Span type, players and map so the title fits.
                if (rows_[index].running && (column == 1 || column == 2)) continue;
                const auto start = rows_[index].running && column == 3 ? 1U : column;
                const float shift = column == 0 ? lock_width : 0.0F;
                const float x = pad + 2.0F + columns[start] * (size.x - 2.0F * pad) + shift;
                const float width = (column == 4 ? 1.0F : columns[column + 1]) * (size.x - 2.0F * pad)
                    - columns[start] * (size.x - 2.0F * pad) - 4.0F - shift;
                draw_string(style.font, Vector2(x, y + height * 0.75F), rows_[index].cells[column],
                            HORIZONTAL_ALIGNMENT_LEFT, width, style.size, rows_[index].colour);
            }
        }
    }

    void _gui_input(const Ref<InputEvent>& event) override {
        const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr());
        if (button == nullptr || !button->is_pressed()) return;
        const KitTextStyle style = kit_text_style(*this, "List_Box");
        const float height = row_height(style);
        if (button->get_button_index() == MOUSE_BUTTON_WHEEL_UP) {
            if (first_ > 0) --first_;
            queue_redraw();
        } else if (button->get_button_index() == MOUSE_BUTTON_WHEEL_DOWN) {
            if (first_ + 1 < rows_.size()) ++first_;
            queue_redraw();
        } else if (button->get_button_index() == MOUSE_BUTTON_LEFT) {
            const float y = button->get_position().y - 4.0F;
            if (y < 0.0F) return;
            const std::size_t index = first_ + static_cast<std::size_t>(y / height);
            if (index >= rows_.size()) return;
            selected_ = static_cast<int>(index);
            queue_redraw();
            emit_signal("row_chosen", static_cast<int64_t>(index), button->is_double_click());
            accept_event();
        }
    }

protected:
    static void _bind_methods() {
        ADD_SIGNAL(MethodInfo("row_chosen", PropertyInfo(Variant::INT, "index"), PropertyInfo(Variant::BOOL, "activated")));
    }

private:
    [[nodiscard]] static float row_height(const KitTextStyle& style) {
        return std::max(12.0F, static_cast<float>(style.size) * 1.45F);
    }

    std::vector<Row> rows_;
    std::size_t first_{};
    int selected_{-1};
};

struct EawrLanLobby::Resources final {
    std::shared_ptr<const BattleContent> content;
    std::optional<data::DialogCatalog> dialogs;
    std::optional<assets::MegaTextureAtlas> atlas;
    std::unique_ptr<UiTextures> textures;
    std::unique_ptr<FontProvider> fonts;
    std::optional<vfs::Vfs> font_filesystem;
    std::optional<data::TextDatabase> text_database;
    std::optional<data::TextLookup> text;
    std::optional<model::ThemeModel> theme_model;
    Ref<Theme> theme;
    Vector2 theme_size;
    std::vector<skirmish::SetupMap> maps;
    std::shared_ptr<skirmish::SetupMapResolver> resolve_map; // #10946: decodes a pending land entry of `maps` when it is chosen.
    void decode_map(const std::size_t index) { if (resolve_map) resolve_map->resolve(maps[index]); }
    std::vector<battle::LobbyColour> palette;
    battle::MatchOptions defaults;
    std::optional<skirmish::CreditsBounds> credits_bounds; // MNU-22 / WSS-25: the options dialog's credits display
    std::vector<std::string> sfx_ids; // the effective SFX events, for the chat sounds
};

struct EawrLanLobby::PageState final {
    Control* root{};
    Control* canvas{};
    ColorRect* backdrop{};
    Vector2 connections_size;
    EawrUiCheck* port_mapping{};
    std::optional<BuiltDialog> dialog;
    std::map<std::string, Control*> controls;
    EawrLobbyGameList* game_list{};
    TextureRect* preview{};
    StagingPreview start_icons;
    // WGP-73: a Galactic Conquest room's campaign preview, built over the image slot once the galactic data is in. The data is
    // held here: the component reads it.
    std::shared_ptr<const eawr::data::galactic::GalacticData> galaxy_data;
    std::optional<GalaxyPreview> galaxy;
    Rect2 galaxy_rect;
    std::string galaxy_campaign; // what the component was last asked to draw, for the probe
    std::string preview_variation{"EawrUi"};
    std::string preview_role{"Global_Default"}; // the font role the dialog authors for the preview gadget
    std::map<std::string, ColorRect*> accept_icons;
    std::size_t chat_drawn{};
    // New chat lines were added: the list scrolls to the end once its layout has caught up.
    bool chat_scroll{};
    std::size_t dialog_rows{};
    // The host's advanced options dialog: a copy being edited until Accept (R-SETUP-05).
    std::optional<BuiltDialog> options_dialog;
    Control* options_panel{};
    std::optional<skirmish::SetupOptionsEdit> editing;
    std::optional<net::GalacticLobbyOptions> galactic_editing;
    EawrUiCheck* gc_custom{};
    bool gc_custom_shown{}; // the custom switch the credits and tech boxes were last filled for
    EawrUiCheck* gc_heroes{};
    EawrUiEdit *gc_credits{}, *gc_start_tech{}, *gc_max_tech{}, *gc_vote_timeout{};
    EawrUiCombo* gc_difficulty{};
    EawrUiCombo* gc_auto_resolve{};
    EawrUiCombo* gc_auto_rules{};      // #14110: Original or Modern
    EawrUiCheck* gc_auto_difficulty{}; // and whether the battle difficulty counts, with Modern only
    EawrUiLabel* gc_error{};
    EawrUiCheck *opt_heroes{}, *opt_units{}, *opt_super{};
    EawrUiCheck* opt_cheats{}; // DC-7 #8374: the "Allow cheats" row (the dialog's space-hidden pre-built-base check, relabelled)
    EawrUiCheck* gc_cheats{};
    EawrUiCheck* gc_joining{}; // hot join: the host's own setting, not one of the room's options
    EawrUiCheck* gc_pending_retreat{}; // DEV-43: the room's "Allow retreat at the battle prompt" rule
    EawrUiCombo* opt_win{};
    EawrUiButton *opt_accept{}, *opt_cancel{}, *opt_defaults{};
    bool opt_win_list_was_open{};
    double shown_credits{};
    std::uint64_t credits_revision{};
    // Set while a control is being filled: its signals must not edit the model.
    bool loading{};
};

struct EawrLanLobby::Impl final {
    std::shared_ptr<void> load_digest_wait, review_digest_wait;
    std::shared_ptr<model::LobbyGameSource> source;
    std::shared_ptr<net::OnlineRoomSource> online_rooms;
    std::size_t online_page{};
    std::size_t online_rooms_total{};
    model::OnlineMenuChat menu_chat{model::OnlineMenuChat::idle};
    std::optional<model::OnlinePasswordPrompt> prompt;
    model::OnlineHostingPhase hosting{model::OnlineHostingPhase::idle};
    std::string join_game, join_room; // the online room being joined: its name and id
    std::string host_password;        // the password of the room being hosted; never logged or shown
    std::string list_notice;
    std::string last_online_notice; // the last service notice shown, so a retrying call does not repeat it
    bool chat_open{};
    model::LobbyJoinSelection join_selection;
    std::string entered_code;
    std::vector<net::SeatOffer> faction_choices; // on the screen now (refresh_faction_choice)
    bool newcomer{}; // asks to enter a running game: no player rows, because nothing is known about them yet
    std::string joined_code; // the code this attempt used; a game that has started already is asked for a seat with it
    model::LobbyFilter filter;
    model::LobbySort sort{model::LobbySort::game_name};
    std::vector<model::LobbyGame> games; // as announced
    std::vector<model::LobbyGame> shown; // filtered and sorted
    std::string selected_key;            // name|address of the selected game
    std::vector<model::LobbyPlayer> players;
    model::ChatLog lobby_chat;
    model::ChatLog staging_chat;
    std::string name;
    std::uint32_t colour{};
    std::vector<std::string> direct_addresses;
    std::uint32_t last_list_ms{};
    bool dirty{true};

    // Staging
    bool host{};
    std::string game;
    std::string address;
    std::string host_name;
    std::string last_message;
    model::HostOptions host_options;
    std::vector<sim::tactical::PlayerId> human_owners{1, 2};
    std::uint32_t direct_seats{2};
    // A campaign room always opens at the seat limit, eight (human_owners), and starts with the humans present (#8130, #8820).
    // #8497: the campaign the host last picked in staging; a room opened again (also after leaving) opens on it, so it keeps its mode.
    std::string galactic_host_campaign;
    std::uint32_t listed_capacity{};    // the seat count the host last announced to the room list
    bool host_port_mapping{};           // the router mapping the host asked for, kept for a re-opened room
    skirmish::SetupSelection selection;
    bool custom_maps{};
    int map_index{-1};                  // into resources.maps
    std::vector<std::size_t> listed;    // map indexes in the list
    std::optional<skirmish::FixtureOptions> launch;
    std::optional<skirmish::FixtureOptions> offered;
    bool locked{};
    bool refused{};
    bool mod_review_box{};
    std::optional<mods::ModDescription> deferred_mod_review;
    viewer::ModReviewWaitLog mod_review_log; // #9009: what the review waits for, one line per change
    bool mod_review_admitted{};              // guest: the host's room arrived
    // Host: the room opened before this process's mod digests finished, so its description still has to be refreshed once.
    bool host_mod_refresh_due{};
    // Host (#8961): the wait for the digests was given up; the list still goes out if they finish while the room stages.
    bool host_mod_refresh_late{};
    // Host: a message for the host when its settled mod list could not be sent to the guests.
    std::string host_mod_notice;
    // Host: pacing and cap for a refused refresh (see HostModRefreshRetry).
    viewer::HostModRefreshRetry host_mod_refresh_retry;
    // Host (#8914): while Start waits for this process's mod digests the screen holds a wait lease (the hashing runs at normal priority,
    // not background I/O) and tracks the progress to say how far it is and to give the wait up when nothing moves.
    std::shared_ptr<void> host_digest_wait;
    viewer::HostModDigestWait host_mod_wait;
    // Guest: how many host refreshes were already taken from the match view.
    std::uint64_t seen_host_mod_refreshes{};
    EawrMessageBox* box{};
    // The rows as last shown, for the report and the start checks.
    std::vector<model::StagingRow> rows;
    std::vector<EawrLanLobby::RowState> row_states;
    std::string rows_signature;
    std::string preview_path;
    std::string status;
    model::StatusChatThrottle status_chat; // a counting status reaches chat once, not once per second
    std::string start_caption;
    std::string start_original_caption; // the host's Start caption while the button reads Cancel (#6045)
    std::string start_reason;
    bool start_enabled{};
    std::size_t visible_rows{};
    bool remote_colour_applied{};
    std::uint64_t room_chat_sequence{};
    std::uint64_t room_revision{};
    std::string room_notice;
    std::vector<std::string> online_connections;
    bool linked{}; // the transport's link to the other player is open
    // GCMP-07 (#4363): the Galactic Conquest mode of the staging (lan_lobby_screen_galactic.cpp).
    std::shared_ptr<GalacticLobbyBackend> galactic_backend;
    std::optional<net::GalacticLobbyOptions> galactic_options; // the room's agreed options as last read
    bool coop_campaign_tab{};
    bool tab_multiplayer_shown{true}, tab_coop_shown{true}; // a tab with no campaign behind it is left out
    std::string tab_room_campaign;
    bool tab_room_checkpoint{};
    std::vector<std::string> campaign_list;                    // the host's campaign list, in row order
    std::vector<std::size_t> galactic_row_order;               // dialog row -> campaign row, as the roster last drew it
    std::string galactic_campaign;
    std::set<std::string> campaign_text_logged;                // campaigns whose missing text was already named in the log
    bool galactic_seam_noted{};
    // #5512: the campaign content loads on its own thread. Host and Load Game wait for it here instead of on the UI thread.
    bool host_pending{};
    bool load_pending{};
    std::string host_button_caption;
    std::string pending_text;                                  // the waiting line last shown for the pending press, to draw it once per change
    std::optional<std::chrono::steady_clock::time_point> content_wait_since; // set while a press waits; logged once on each end
    EawrLoadGameScreen* checkpoint_list{};
    struct CheckpointRead {
        std::shared_ptr<const std::vector<std::uint8_t>> bytes;
        GalacticLobbyBackend::CheckpointCandidate candidate;
    };
    std::future<core::Result<CheckpointRead>> checkpoint_read;
    // The last restore was refused only because finished-battle records came from another build: the host may load the save
    // without them. checkpoint_recover is that conversion running, checkpoint_recover_request the request it belongs to.
    bool checkpoint_recoverable{};
    std::future<core::Result<checkpoint::RecoveredCheckpoint>> checkpoint_recover;
    std::uint64_t checkpoint_recover_request{};
    unsigned checkpoint_recover_fixture{}; // --eawr-lan-do recover_fixture:<battles>: a canned conversion, for the layout check
    viewer::CheckpointRestoreJob<core::Result<GalacticLobbyBackend::PreparedCheckpoint>, net::LobbySnapshot> checkpoint_prepare;
    std::future<std::shared_ptr<viewer::SnapshotSavedGameStore>> checkpoint_listing;
    std::shared_ptr<viewer::SnapshotSavedGameStore> checkpoint_store;
    std::uint64_t checkpoint_listing_request{};
    std::chrono::steady_clock::time_point checkpoint_listing_started{};
    // A listing that failed, expired or went stale says so here; unlike checkpoint_problem it never blocks Start.
    std::string checkpoint_list_note;
    std::string retreat_line_tooltip; // DEV-43: the tooltip of the joiner's retreat-rule line (report only)
    std::uint64_t checkpoint_list_instance{};
    // The list screen, or null once the engine freed it (instance ids are never reused).
    [[nodiscard]] EawrLoadGameScreen* list() const {
        return checkpoint_list != nullptr && godot::UtilityFunctions::is_instance_id_valid(static_cast<int64_t>(checkpoint_list_instance))
            ? checkpoint_list : nullptr;
    }
    std::shared_ptr<const std::vector<std::uint8_t>> checkpoint_bytes;
    std::optional<GalacticLobbyBackend::CheckpointCandidate> checkpoint_candidate;
    std::vector<net::SetupSeat> checkpoint_bindings;
    std::string logged_room_players; // the last per-player state line written to the log (ready, mod check), to log only changes
    std::string logged_start_reason; // last reason observed, so its explanation is logged only on change
    std::vector<net::PeerIndex> checkpoint_bound_peers; // the room's peers the bindings were fitted to (#6121)
    std::string checkpoint_description, checkpoint_date, checkpoint_problem;
    // #8952: the diagnostic code of the restore refusal that checkpoint_problem holds (valid while checkpoint_problem_code_for equals
    // checkpoint_problem; a seat or room-change sentence is not a restore refusal), and the refusal already shown as a popup and
    // a chat line, so a refusal is announced once.
    std::string checkpoint_problem_code, checkpoint_problem_code_for, checkpoint_refusal_announced;
    // #7858: what the host is busy with (reading the save, waiting for content, a cancelled restore), shown as a plain line: only
    // checkpoint_problem is a refusal. The restore's own elapsed-time line is derived each frame from the running job.
    std::string checkpoint_status;
    std::uint64_t checkpoint_restore_epoch{};   // the selection epoch the host's running restore was submitted for (#8950)
    std::chrono::steady_clock::time_point checkpoint_wait_started{};   // the host's wait for the guests' restore: set at the commit
    std::string checkpoint_signature, checkpoint_status_signature;
    bool checkpoint_applied{};
    std::uint64_t checkpoint_request{};
    std::uint64_t checkpoint_request_active{};
    // #7878: a restore that ended because the room really changed (a player joined or left, the settings moved) is applied again
    // by itself once the seat assignment is fitted to the new room, a few times at most; the request id tells an automatic run
    // from one the host started, and the sentence says what changed.
    std::uint64_t checkpoint_reapply_request{}, checkpoint_auto_request{};
    unsigned checkpoint_reapplies{};
    std::string checkpoint_room_change;
    std::string checkpoint_kept_problem; // the room-change sentence to show again after the lobby refit cleared the panel line
};

namespace lan_lobby_detail {

template <class T>
[[nodiscard]] inline T* cast(Control* control) {
    return Object::cast_to<T>(control);
}

[[nodiscard]] inline Rect2 local_rect(const BuiltDialog& dialog, const BuiltGadget& gadget) {
    return Rect2(static_cast<float>(gadget.rect.x - dialog.layout.frame.x),
                 static_cast<float>(gadget.rect.y - dialog.layout.frame.y), static_cast<float>(gadget.rect.width),
                 static_cast<float>(gadget.rect.height));
}

[[nodiscard]] inline const BuiltGadget* find_gadget(const BuiltDialog& dialog, const std::string& id) {
    for (const BuiltGadget& gadget : dialog.gadgets) {
        if (gadget.id == id) return &gadget;
    }
    return nullptr;
}

} // namespace lan_lobby_detail
using namespace lan_lobby_detail;

#define EAWR_CONTROL(Type, id) cast<Type>(state_->controls.count(id) != 0 ? state_->controls.at(id) : nullptr)

// The text a key or literal shows, through the text database when there is one.
inline String resolved(std::optional<data::TextLookup>& lookup, const std::string& value) {
    if (!lookup || value.empty()) return text(value);
    return text(data::to_utf8(lookup->text(value)));
}

namespace lan_lobby_detail {
inline void fit_control_caption(Control& control, const char* role, const Vector2 bounds) {
    const KitTextStyle style = kit_text_style(control, role);
    if (style.font.is_null() || style.size <= 0) return;
    for (int caption_size = style.size - 1; caption_size > 0; --caption_size) {
        const Vector2 minimum = control.get_combined_minimum_size();
        if (minimum.x <= bounds.x && minimum.y <= bounds.y) break;
        control.add_theme_font_size_override(role, caption_size);
        control.add_theme_constant_override(String(role) + "_cell_ascent", style.cell_ascent * caption_size / style.size);
        control.add_theme_constant_override(String(role) + "_cell_descent", style.cell_descent * caption_size / style.size);
        control.update_minimum_size();
    }
}
} // namespace lan_lobby_detail
} // namespace eawr::presentation::godot_backend
