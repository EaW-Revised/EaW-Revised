#include "galactic_save.hpp"
#include "saved_games.hpp"
#include "galactic_mode_internal.hpp"
#include "eawr/campaign/auto_resolve_fingerprint.hpp"
#include "ui/battle_overlay.hpp"
#include "ui/theme_builder.hpp"
#include "ui/kit.hpp"
#include "options_screen.hpp"
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/property_tweener.hpp>
#include <godot_cpp/classes/v_scroll_bar.hpp>
#include <godot_cpp/classes/rich_text_label.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <algorithm>
#include <ctime>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace godot;
namespace eawr::presentation::godot_backend {
namespace {
void selected_slot(int64_t index, int64_t address) {
    reinterpret_cast<GalacticSaveControls*>(address)->select_slot(index);
}
void activated_slot(int64_t index, int64_t address) {
    reinterpret_cast<GalacticSaveControls*>(address)->activate_slot(index);
}
void options_closed_thunk(int64_t address) {
    reinterpret_cast<GalacticSaveControls*>(address)->options_closed();
}
void caption(Control* control, const std::string& text) {
    if (auto* label = Object::cast_to<EawrUiLabel>(control)) label->set_text(String::utf8(text.c_str()));
    if (auto* button = Object::cast_to<EawrUiButton>(control)) button->set_text(String::utf8(text.c_str()));
}
void action(Control* control, std::function<void()> callback) {
    auto* button = Object::cast_to<BaseButton>(control);
    if (!button) return;
    auto* relay = memnew(EawrOverlayButton); button->add_child(relay); relay->hide();
    relay->set_action(std::move(callback));
    button->connect("pressed", callable_mp(relay, &EawrOverlayButton::activate));
}
std::tm local_time(std::int64_t seconds) {
    const auto time = static_cast<std::time_t>(seconds); std::tm result{};
#ifdef _WIN32
    localtime_s(&result, &time);
#else
    localtime_r(&time, &result);
#endif
    return result;
}
std::string local_timestamp(const std::tm& time) {
    // WGS-155/161, FMN-E02/04: user-locale date + " - " + user-locale
    // time (GetDateFormat/GetTimeFormat with no explicit format).
#ifdef _WIN32
    SYSTEMTIME value{};
    value.wYear = static_cast<WORD>(time.tm_year + 1900);
    value.wMonth = static_cast<WORD>(time.tm_mon + 1);
    value.wDay = static_cast<WORD>(time.tm_mday);
    value.wHour = static_cast<WORD>(time.tm_hour);
    value.wMinute = static_cast<WORD>(time.tm_min);
    value.wSecond = static_cast<WORD>(time.tm_sec);
    wchar_t date[128]{};
    wchar_t clock[128]{};
    if (GetDateFormatW(LOCALE_USER_DEFAULT, 0, &value, nullptr, date, 128) &&
        GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &value, nullptr, clock, 128)) {
        const auto text = String::utf16(reinterpret_cast<const char16_t*>(date)) + " - " +
            String::utf16(reinterpret_cast<const char16_t*>(clock));
        return text.utf8().get_data();
    }
#endif
    std::ostringstream result;
    try { result.imbue(std::locale("")); }
    catch (const std::runtime_error&) { /* Unavailable locale uses the classic fallback. */ }
    result << std::put_time(&time, "%x - %X");
    return result.str();
}
}
std::string GalacticSaveControls::localized(std::string_view key) const {
    return lookup_ ? lookup_(key) : std::string(key);
}
viewer::galactic::SaveMenuEnabled GalacticSaveControls::admission() const {
    viewer::galactic::SaveMenuAdmission facts;
    if (state_.game) {
        const auto publication = state_.game->save_menu_facts();
        facts.pending_battle = publication.pending_battle;
        facts.tactical = publication.tactical;
    }
    // GC coop preview is an explicit multiplayer campaign route. Tutorial-player,
    // movie/letterbox and synchronized network admission need the save-owner view
    // (WGS-U04, legacy #1954); the generic tutorial control lock is not that fact.
    facts.multiplayer_campaign = state_.options.coop_preview;
    return viewer::galactic::save_menu_enabled(facts);
}
bool GalacticSaveControls::build_widgets() {
    if (root_) return true;
    if (!state_.filesystem || !state_.hud_fonts) return false;
    auto loaded = data::ui::load_dialog_catalog(*state_.filesystem);
    auto database = data::ui::load_language_text_database(*state_.filesystem, "english");
    if (!loaded || !database) { widget_failure_ = "Save dialog resources unavailable."; return false; }
    auto catalog = std::make_shared<data::ui::DialogCatalog>(std::move(loaded).value());
    auto text = std::make_shared<data::ui::TextDatabase>(std::move(database).value());
    auto loaded_atlas = UiTextures::load_atlas(*state_.filesystem,
        "data/art/textures/" + catalog->skin.texture_file + ".mtd");
    if (!loaded_atlas) { widget_failure_ = "Save dialog skin unavailable."; return false; }
    auto atlas = std::make_shared<assets::MegaTextureAtlas>(std::move(loaded_atlas.value().atlas));
    std::shared_ptr<UiTextures> textures = std::move(loaded_atlas.value().textures);
    // The lookup, not the bare table: the project's own lines (TEXT_EAWR_*) are not in the game's text file (#8954).
    lookup_ = [text](std::string_view key) { return data::ui::to_utf8(data::ui::TextLookup(*text).text(key)); };
    build_ = [this, catalog, text, atlas, textures](std::string_view id) {
        const auto* definition = catalog->script.find(id);
        if (!definition) return BuiltDialog{};
        const auto size = state_.host->get_viewport()->get_visible_rect().size;
        presentation::ui::ThemeSources sources;
        sources.catalog = catalog.get(); sources.atlas = &atlas->directory;
        sources.standalone = presentation::ui::vfs_standalone_textures(*state_.filesystem);
        sources.fonts = &state_.hud_fonts->cache(); sources.language = "english";
        const auto& families = state_.hud_fonts->system_families();
        sources.system = [&families](std::string_view face) {
            return presentation::ui::match_system_face(face, families).has_value();
        };
        auto theme = presentation::ui::build_theme_model(sources,
            presentation::ui::reference_space({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)}));
        data::ui::TextLookup lookup(*text);
        auto built = build_dialog(*definition, theme, &lookup, presentation::ui::Placement::centre, false,
            [this](std::string_view cue) { if (state_.audio) state_.audio->ui_sound(cue); });
        built.frame->set_theme(build_theme(theme, *textures, *state_.hud_fonts));
        return built;
    };
    layer_ = memnew(CanvasLayer); layer_->set_name("GalacticSaveLayer"); layer_->set_layer(50);
    state_.host->add_child(layer_);
    root_ = memnew(Control); layer_->add_child(root_); root_->set_name("GalacticSaveMenu");
    root_->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    root_->set_mouse_filter(Control::MOUSE_FILTER_STOP); root_->set_process_mode(Node::PROCESS_MODE_ALWAYS);
    root_->set_meta("save_world_leaks", world_leaks_);
    escape_dialog_ = build_("IDD_GAME_OPTIONS_DIALOG");
    save_dialog_ = build_("IDD_SAVE_GAME_DIALOG"); load_dialog_ = build_("IDD_LOAD_GAME_DIALOG");
    if (!escape_dialog_->frame || !save_dialog_->frame || !load_dialog_->frame) {
        widget_failure_ = "Save/load dialog definition unavailable.";
        for (auto* dialog : {&*escape_dialog_, &*save_dialog_, &*load_dialog_})
            if (dialog->frame) memdelete(dialog->frame);
        escape_dialog_.reset(); save_dialog_.reset(); load_dialog_.reset();
        memdelete(layer_); layer_ = nullptr; root_ = nullptr; return false;
    }
    for (auto* dialog : {&*escape_dialog_, &*save_dialog_, &*load_dialog_}) {
        root_->add_child(dialog->frame);
        for (auto& gadget : dialog->gadgets) {
            if (!gadget.control) continue;
            const auto& id = gadget.id; auto* control = gadget.control;
            controls_.push_back({id, control});
            if (id == "IDC_CLOSE_BUTTON" || id == "IDC_CHECK_RECORDINGS") { control->hide(); continue; }
            if (auto* button = Object::cast_to<BaseButton>(control)) buttons_.push_back(button);
            if (id == "IDC_SAVE_GAME") action(control, [this] { if (admission().save) show_screen(Screen::save); });
            else if (id == "IDC_LOAD_GAME") action(control, [this] { if (admission().load) show_screen(Screen::load); });
            else if (id == "IDC_GAME_OPTIONS_RESUME") action(control, [this] { close(); });
            else if (id == "IDC_SAVE_CANCEL_BUTTON" || id == "IDC_LOAD_CANCEL_BUTTON")
                action(control, [this] { show_screen(Screen::escape); });
            else if (id == "IDC_SAVE_GAME_BUTTON") action(control, [this] { save(); });
            else if (id == "IDC_LOAD_GAME_BUTTON") action(control, [this] { load(); });
            else if (id == "IDC_DELETE_GAME_BUTTON") action(control, [this] { erase(); });
            else if (id == "IDC_INGAME_OPTIONS") action(control, [this] { open_options(); });
            // WGS-165: Quit Game asks TEXT_QUIT_SURE first; Yes ends the campaign for the main menu.
            else if (id == "IDC_GAME_OPTIONS_QUIT") action(control, [this] { show_modal(Modal::quit, localized("TEXT_QUIT_SURE")); });
            else if (id == "IDC_SAVE_GAME_NAME_EDIT") {
                name_ = Object::cast_to<LineEdit>(control); name_->set_name("SaveName");
                name_->set_max_length(63); // Toolkit scrolling remains the filename-control seam (WGS-154).
            } else if (id == "IDC_SAVE_GAME_LIST") {
                auto* list = Object::cast_to<ItemList>(control);
                list->connect("item_selected", callable_mp_static(&selected_slot).bind(reinterpret_cast<int64_t>(this)));
                if (dialog == &*save_dialog_) save_slots_ = list;
                else {
                    load_slots_ = list;
                    list->connect("item_activated", callable_mp_static(&activated_slot).bind(reinterpret_cast<int64_t>(this)));
                }
            }
        }
    }
    // Only the host owns a door. Keep the setting with the Escape menu, under its authored buttons.
    if (const auto& door = state_.options.lan_door) {
        auto* frame = escape_dialog_->frame;
        auto* joining = memnew(EawrUiCheck);
        frame->add_child(joining);
        joining->set_name("EAWR_GAME_JOINING");
        joining->set_text(String::utf8(localized("TEXT_EAWR_ALLOW_JOINING").c_str()));
        joining->set_tooltip_text(String::utf8(localized("TEXT_EAWR_ALLOW_JOINING_TIP").c_str()));
        joining->set_pressed_no_signal(door->open());
        const auto box = joining->get_combined_minimum_size();
        // Keep the new row inside the frame with padding on all sides. Long translations may also need a wider frame.
        const auto size = frame->get_size();
        const float gap = box.y * 0.5F;
        const float width = std::max(size.x, box.x + 2.0F * box.y);
        frame->set_size(Vector2(width, size.y + box.y + gap));
        if (width > size.x) {
            for (const auto& gadget : escape_dialog_->gadgets)
                if (auto* control = gadget.control)
                    control->set_position(control->get_position() + Vector2((width - size.x) * 0.5F, 0));
        }
        // The caption renderer rounds each glyph. Let it use the spare right padding beyond the measured advance.
        joining->set_size(Vector2(box.x + gap, box.y));
        joining->set_position(Vector2((width - box.x) * 0.5F, size.y - gap));
        action(joining, [this, joining] { state_.options.lan_door->set_open(joining->is_pressed()); });
        buttons_.push_back(joining);
    }
    modal_root_ = memnew(Control); root_->add_child(modal_root_);
    modal_root_->set_name("SaveModal"); modal_root_->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    modal_root_->set_mouse_filter(Control::MOUSE_FILTER_STOP); modal_root_->hide();
    root_->hide(); return true;
}
// MNU-19: the menu's Options button shows the in-game options hub; its Back returns to the menu.
bool GalacticSaveControls::prepare_options(const bool finish) {
    if (options_ != nullptr && !UtilityFunctions::is_instance_id_valid(options_id_)) options_ = nullptr;
    if (options_ == nullptr) {
        auto* screen = memnew(EawrOptionsScreen);
        EawrOptionsScreen::Options screen_options;
        screen_options.filesystem = state_.filesystem;
        screen_options.game_root = state_.options.game_root;
        screen_options.mod_root = state_.options.mod_root;
        screen_options.context = EawrOptionsScreen::Context::in_game;
        screen_options.multiplayer = state_.options.lan_start != nullptr;
        if (!screen_options.multiplayer) screen_options.campaign_rules = [this](presentation::ui::PlayerSettings& settings) {
            if (!state_.game || !state_.galaxy) return;
            const auto rule = state_.game->frame(sim::galactic::SeatId{state_.galaxy->local.seat}).auto_resolve_selection;
            settings.gameplay.modern_auto_resolve = rule.solver == sim::galactic::AutoResolveSolverId::modern;
            settings.gameplay.auto_resolve_difficulty = rule.difficulty_modifiers;
            settings.chosen_tweaks.insert("modern_auto_resolve");
            settings.chosen_tweaks.insert("auto_resolve_difficulty");
        };
        screen_options.apply_window = state_.options.capture_path.empty();
        // #9031: Accept with a changed galactic speed step sets this game's speed now.
        screen_options.gameplay_committed = [this](const presentation::ui::GameplaySettings& before,
                                                   const presentation::ui::GameplaySettings& after) {
            state_.apply_options_galactic_speed(before.strategic_speed, after.strategic_speed);
            if (!state_.options.lan_start && state_.game && state_.galaxy
                && (before.modern_auto_resolve != after.modern_auto_resolve
                    || before.auto_resolve_difficulty != after.auto_resolve_difficulty)) {
                sim::galactic::AutoResolveSelection rule;
                if (after.modern_auto_resolve) rule.solver = sim::galactic::AutoResolveSolverId::modern;
                rule.difficulty_modifiers = after.auto_resolve_difficulty;
                if (after.modern_auto_resolve && state_.filesystem)
                    rule.fingerprint = campaign::auto_resolve_file_fingerprint(*state_.filesystem);
                state_.game->submit(platform::LiveGameOrder{sim::galactic::SeatId{state_.galaxy->local.seat}, sim::galactic::SetAutoResolve{rule}, {}});
            }
            if (before.simplified_faction_colours != after.simplified_faction_colours)
                state_.apply_options_faction_colours();
        };
        screen->begin_build(std::move(screen_options));
        options_ = screen; options_id_ = static_cast<int64_t>(screen->get_instance_id());
        options_warm_done_ = false;
        options_->connect("closed", callable_mp_static(&options_closed_thunk)
            .bind(reinterpret_cast<int64_t>(this)));
    }
    if (!options_->built()) {
        auto progress = options_->advance_build();
        while (finish && progress == EawrOptionsScreen::BuildProgress::pending) progress = options_->advance_build();
        if (progress == EawrOptionsScreen::BuildProgress::failed) {
            widget_failure_ = options_->failure();
            memdelete(options_);
            options_ = nullptr;
            return false;
        }
        if (!finish) return false;
    }
    if (!options_warm_done_) {
        if (!options_->prewarm_theme(*state_.host, finish)) return false;
        options_warm_done_ = true;
    }
    return true;
}
void GalacticSaveControls::open_options() {
    if (options_ != nullptr && !UtilityFunctions::is_instance_id_valid(options_id_)) options_ = nullptr;
    if (options_ != nullptr && options_->shown()) return;
    if (!prepare_options(true)) return;
    escape_dialog_->frame->hide();
    options_->show(*state_.host, EawrOptionsScreen::Page::hub);
}
void GalacticSaveControls::options_closed() {
    centre_dialogs();
    if (escape_dialog_ && screen_ == Screen::escape) escape_dialog_->frame->show();
}
void GalacticSaveControls::centre_dialogs() {
    const auto size = state_.host->get_viewport()->get_visible_rect().size;
    for (auto* dialog : {&escape_dialog_, &save_dialog_, &load_dialog_, &modal_dialog_}) {
        if (*dialog && (*dialog)->frame) {
            auto* frame = (*dialog)->frame;
            frame->set_position((size - frame->get_size()) * 0.5F);
        }
    }
}
void GalacticSaveControls::show_screen(Screen screen) {
    if (modal_ != Modal::none) return;
    if (screen == Screen::escape) listing_.reset();
    screen_ = screen; selected_index_ = -1;
    escape_dialog_->frame->set_visible(screen != Screen::load);
    save_dialog_->frame->set_visible(screen == Screen::save);
    load_dialog_->frame->set_visible(screen == Screen::load);
    slots_ = screen == Screen::load ? load_slots_ : save_slots_;
    if (screen != Screen::escape) { populate_slots(); list(); }
}
void GalacticSaveControls::select_slot(std::int64_t index) {
    if (modal_ != Modal::none) return;
    selected_index_ = index;
    if (listing_ && index >= 0 && static_cast<std::size_t>(index) < rows_.size()) {
        const auto row = rows_[static_cast<std::size_t>(index)];
        if (row < listed_.size()) listing_->prioritize(listed_[row].name);
    }
    if (screen_ != Screen::save) return;
    if (index < 0 || static_cast<std::size_t>(index) >= rows_.size() || rows_[static_cast<std::size_t>(index)] == listed_.size())
        name_->clear();
    else name_->set_text(String::utf8(listed_[rows_[static_cast<std::size_t>(index)]].description.c_str()));
}
void GalacticSaveControls::activate_slot(std::int64_t index) {
    select_slot(index);
    if (screen_ == Screen::load) load();
}
void GalacticSaveControls::populate_slots() {
    if (!slots_ || screen_ == Screen::escape) return;
    for (auto& [index, label] : dates_) { static_cast<void>(index); memdelete(label); }
    dates_.clear();
    slots_->clear(); rows_.clear(); selected_index_ = -1;
    if (screen_ == Screen::save) {
        rows_.push_back(listed_.size()); slots_->add_item(String::utf8(localized("TEXT_EMPTY_SLOT").c_str()));
    }
    struct Row { std::size_t index; std::int64_t key; std::string date; };
    std::vector<Row> ordered;
    for (std::size_t i = 0; i < listed_.size() && (screen_ == Screen::save || i < 100); ++i) {
        const auto& slot = listed_[i];
        const auto time = local_time(slot.last_write_seconds.value_or(0));
        const auto date = slot.last_write_seconds ? local_timestamp(time) : std::string{};
        ordered.push_back({i, viewer::galactic::save_list_key(slot.description, time.tm_year + 1900,
            time.tm_mon + 1, time.tm_mday, time.tm_hour, time.tm_min, time.tm_sec), date});
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const Row& a, const Row& b) { return a.key < b.key; });
    for (const auto& row : ordered) {
        const auto& slot = listed_[row.index];
        const auto label = slot.description == "[AutoSave]" ? localized("TEXT_GUI_AUTO_SAVE")
            : slot.description == "[QuickSave]" ? localized("TEXT_GUI_QUICK_SAVE") : slot.name;
        rows_.push_back(row.index);
        // Name/date only: no fabricated campaign/difficulty/preview metadata.
        const auto index = slots_->add_item(String::utf8(label.c_str()));
        auto* date = memnew(EawrUiLabel); slots_->add_child(date);
        date->set_text(String::utf8(row.date.c_str())); date->set_wrap(false); date->set_role("List_Box");
        date->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        date->set_theme_type_variation(slots_->get_theme_type_variation());
        dates_.push_back({index, date});
    }
    if (screen_ == Screen::save) { slots_->select(0); select_slot(0); name_->grab_focus(); }
}
void GalacticSaveControls::position_dates() {
    if (!slots_ || screen_ == Screen::escape) return;
    const auto width = slots_->get_size().x;
    const auto scroll = static_cast<float>(slots_->get_v_scroll_bar()->get_value());
    bool selected_pending = false;
    if (selected_index_ >= 0 && static_cast<std::size_t>(selected_index_) < rows_.size()) {
        const auto row = rows_[static_cast<std::size_t>(selected_index_)];
        selected_pending = row < listing_pending_.size() && listing_pending_[row];
    }
    bool prioritized = selected_pending;
    for (auto& [index, date] : dates_) {
        const auto rect = slots_->get_item_rect(index);
        const auto y = rect.position.y - scroll;
        date->set_position(Vector2(width * 0.68F, y));
        date->set_size(Vector2(width * 0.30F, rect.size.y));
        date->set_visible(y >= 0 && y + rect.size.y <= slots_->get_size().y);
        if (!prioritized && listing_ && y + rect.size.y > 0 && y < slots_->get_size().y
            && index >= 0 && static_cast<std::size_t>(index) < rows_.size()) {
            const auto row = rows_[static_cast<std::size_t>(index)];
            if (row < listing_pending_.size() && listing_pending_[row]) {
                listing_->prioritize(listed_[row].name); prioritized = true;
            }
        }
    }
}
void GalacticSaveControls::observe_world_selection() {
    if (!visible() || state_.map_input.selected == menu_selection_) return;
    ++world_leaks_; menu_selection_ = state_.map_input.selected;
    root_->set_meta("save_world_leaks", world_leaks_);
}
void GalacticSaveControls::show_modal(Modal modal, std::string text) {
    if (modal_dialog_) { modal_dialog_->frame->hide(); modal_dialog_->frame->queue_free(); }
    modal_ = modal; ++modal_admissions_; message(std::move(text));
    const bool checking = modal == Modal::checking_mods;
    const bool progress = modal == Modal::progress_save || modal == Modal::progress_load || checking;
    const bool confirmation = modal == Modal::overwrite || modal == Modal::erase || modal == Modal::quit || modal == Modal::mod_confirmation;
    modal_dialog_ = build_(progress && !checking ? "IDD_DIALOG_BOX_SMALL" : confirmation ? "IDD_DIALOG_BOX2" : "IDD_DIALOG_BOX1");
    if (!modal_dialog_->frame) { widget_failure_ = "Save result dialog unavailable."; modal_ = Modal::none; return; }
    modal_root_->add_child(modal_dialog_->frame); modal_root_->show();
    for (auto& gadget : modal_dialog_->gadgets) {
        if (!gadget.control) continue;
        if (gadget.id == "IDC_CAPTION") { caption(gadget.control, text_); gadget.control->set_meta("save_caption", String::utf8(text_.c_str())); }
        else if (gadget.id == "IDC_DIALOG_BOX_BUTTON_LEFT") {
            caption(gadget.control, localized(checking ? "TEXT_BUTTON_CANCEL" : confirmation ? "TEXT_BUTTON_YES" : "TEXT_BUTTON_OK"));
            action(gadget.control, [this, confirmation] { dismiss_modal(confirmation); });
        } else if (gadget.id == "IDC_DIALOG_BOX_BUTTON_RIGHT") {
            caption(gadget.control, localized("TEXT_BUTTON_NO")); action(gadget.control, [this] { dismiss_modal(); });
        } else gadget.control->hide();
    }
    if (modal == Modal::mod_confirmation) {
        Control* first{}; Control* left{};
        for (auto& gadget : modal_dialog_->gadgets) {
            if (gadget.id == "IDC_USER_TEXT_STRING_1") first = gadget.control;
            if (gadget.id == "IDC_DIALOG_BOX_BUTTON_LEFT") left = gadget.control;
            if (gadget.id == "IDC_CAPTION" && gadget.control) caption(gadget.control, localized("TEXT_BUTTON_LOAD_GAME"));
        }
        if (left) {
            auto* content = memnew(RichTextLabel);
            const auto size = modal_dialog_->frame->get_size();
            const auto position = first ? first->get_position() : Vector2(size.x * 0.05F, size.y * 0.28F);
            content->set_position(position);
            content->set_size(Vector2(first ? first->get_size().x : size.x * 0.9F,
                std::max(0.0F, left->get_position().y - position.y)));
            content->set_text(String::utf8(text_.c_str()));
            modal_dialog_->frame->add_child(content);
            const auto style = kit_text_style(first ? *first : *modal_dialog_->frame, "Global_Default");
            if (style.font.is_valid()) content->add_theme_font_override("normal_font", style.font);
            if (style.size > 0) content->add_theme_font_size_override("normal_font_size", style.size);
            content->add_theme_color_override("default_color", style.top);
        }
    }
    if (progress) {
        // Project fade duration; WGS-158/162 source ordering, not milliseconds.
        modal_dialog_->frame->set_modulate(Color(1, 1, 1, 0));
        fade_ = modal_dialog_->frame->create_tween();
        fade_->tween_property(modal_dialog_->frame, "modulate:a", 1.0, 0.15);
    }
}
void GalacticSaveControls::dismiss_modal(bool yes) {
    if (modal_ == Modal::progress_save || modal_ == Modal::progress_load) return;
    const auto previous = modal_; modal_ = Modal::none; modal_root_->hide();
    if (previous == Modal::checking_mods) {
        if (fade_.is_valid()) { fade_->kill(); fade_.unref(); }
        static_cast<void>(mod_review_.answer(false));
        quick_route_ = false; queued_quick_load_ = false; pending_quick_load_ = false;
        show_screen(Screen::load); message("Load cancelled."); return;
    }
    if (previous == Modal::mod_confirmation) {
        if (auto request = mod_review_.answer(yes)) prepare_reviewed_load(std::move(*request));
        else { quick_route_ = false; queued_quick_load_ = false; pending_quick_load_ = false; show_screen(Screen::load); message("Load cancelled."); }
        return;
    }
    if (previous == Modal::quit && yes) { begin_quit(); return; }
    if (previous == Modal::overwrite && yes) { begin_progress(true, pending_name_, true); return; }
    if (previous == Modal::erase && yes) {
        // WGS-160 has no success acknowledgement. The file operation runs off the UI thread.
        begin_erase(); return;
    }
    if (previous == Modal::acknowledgement && quick_route_) { quick_route_ = false; close(); }
}
// WGS-165: Yes on a single-player galactic game writes the reserved autosave, then leaves; the tactical
// branch and multiplayer (WGS-143) leave without one. The leave waits for the publication so the file is
// complete when the host tears the session down; the autosave result never holds the quit back (WGS-145).
void GalacticSaveControls::begin_quit() {
    const bool tactical = state_.game && state_.game->save_menu_facts().tactical;
    // #8807: a network match leaves without a save, like the co-op preview: the autosave would wait for a barrier with
    // every other peer, and with a peer gone it never settles.
    if (!state_.game || !viewer::galactic::quit_writes_autosave(state_.options.coop_preview, state_.options.lan_match != nullptr, tactical)
        || token_ || loading_.valid()) {
        state_.leave_requested = true; return;
    }
    pending_name_ = "Auto Save"; pending_overwrite_ = true; pending_quick_ = false; pending_autosave_quit_ = true;
    publish_save();
    if (!token_) { pending_autosave_quit_ = false; state_.leave_requested = true; }
}
void GalacticSaveControls::begin_progress(bool saving, std::string name, bool overwrite, bool quick) {
    pending_name_ = std::move(name); pending_overwrite_ = overwrite; pending_quick_ = quick;
    if (!saving) mod_review_.wait({save_directory(state_.options), pending_name_});
    show_modal(saving ? Modal::progress_save : Modal::checking_mods,
        saving ? localized("TEXT_SAVELOAD_SAVING_MSG") : "Checking saved mods. A large mod can take a while the first time.");
}
} // namespace eawr::presentation::godot_backend
