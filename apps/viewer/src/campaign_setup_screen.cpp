#include "eawr/core/from_chars.hpp"
#include "campaign_setup_screen.hpp"
#include "eawr/core/text.hpp"

#include "settings_store.hpp"
#include "ui/kit.hpp"
#include "ui/theme_builder.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/data/ui/dialog_catalog.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/ui/faction_display.hpp"

#include <godot_cpp/classes/item_list.hpp>
#include <godot_cpp/classes/option_button.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cctype>
#include <string_view>
#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace model = presentation::ui;
namespace {

String text(const std::string_view value) { return String::utf8(value.data(), static_cast<int64_t>(value.size())); }

std::string trim(std::string_view value) {
    return core::trim(value, core::xml_whitespace);
}

// The text database writes a line break inside a description as the two characters backslash and n.
std::string with_line_breaks(std::string value) {
    for (std::size_t at = 0; (at = value.find("\\n", at)) != std::string::npos; ++at) value.replace(at, 2, "\n");
    return value;
}

} // namespace

CampaignSetupScreen::CampaignSetupScreen() = default;
CampaignSetupScreen::~CampaignSetupScreen() = default;

std::string CampaignSetupScreen::caption(const std::string_view key) const {
    if (key.empty()) return {};
    return resources_.text != nullptr ? data::ui::to_utf8(resources_.text->text(key)) : std::string(key);
}

std::string CampaignSetupScreen::auto_resolve_caption(const std::string_view key, const std::string_view fallback) const {
    return resources_.text != nullptr && resources_.text->contains(key) ? caption(key) : std::string(fallback);
}

bool CampaignSetupScreen::build(Control& root, const Resources& resources, const model::CampaignHostSupport support,
                                const model::CampaignListKind kind) {
    resources_ = resources;
    const bool tutorial = kind == model::CampaignListKind::tutorial;
    if (resources_.filesystem == nullptr || resources_.catalog == nullptr || resources_.dialogs == nullptr
        || resources_.theme_model == nullptr) {
        failure_ = "the campaign staging screen needs the front end's data load";
        return false;
    }
    auto loaded = data::galactic::shared_galactic_data(*resources_.filesystem, *resources_.catalog);
    if (!loaded) {
        failure_ = core::format_diagnostic(loaded.error());
        return false;
    }
    tables_ = std::move(loaded).value();

    // WGP-65/66/40: the facts of every authored entry and playable faction; titles are localized
    // here so the model's sort sees the display names.
    std::vector<model::CampaignFacts> campaigns;
    for (const data::galactic::Campaign& campaign : tables_->campaigns) {
        model::CampaignFacts facts;
        facts.name = campaign.name;
        facts.campaign_set = campaign.campaign_set;
        facts.faction = campaign.starting_active_player;
        facts.title = campaign.text_id.empty() ? campaign.name : caption(trim(campaign.text_id));
        facts.description = campaign.description_text.empty()
            ? std::string{} : with_line_breaks(caption(trim(campaign.description_text)));
        facts.sort_order = campaign.sort_order.value_or(1000);
        facts.listed = campaign.is_listed.value_or(true);
        facts.multiplayer = campaign.is_multiplayer.value_or(false);
        facts.tutorial = campaign.tutorial.value_or(false);
        facts.supports_custom_settings = campaign.supports_custom_settings.value_or(true);
        const auto authored = [&](const auto& records, const std::int64_t fallback) {
            for (const auto& row : records)
                if (row.faction.size() == campaign.starting_active_player.size()
                    && std::equal(row.faction.begin(), row.faction.end(), campaign.starting_active_player.begin(),
                        [](const char a, const char b) { return std::tolower(static_cast<unsigned char>(a))
                            == std::tolower(static_cast<unsigned char>(b)); })) return row.value;
            return fallback;
        };
        facts.starting_credits = authored(campaign.starting_credits, 0);
        facts.starting_tech = authored(campaign.starting_tech_levels, 0);
        facts.maximum_tech = authored(campaign.max_tech_levels, 5);
        facts.minimum_custom_tech = campaign.minimum_custom_tech.value_or(1);
        facts.maximum_custom_tech = campaign.maximum_custom_tech.value_or(5);
        facts.minimum_custom_credits = campaign.minimum_custom_credits.value_or(facts.minimum_custom_credits);
        facts.maximum_custom_credits = campaign.maximum_custom_credits.value_or(facts.maximum_custom_credits);
        campaigns.push_back(std::move(facts));
    }
    std::vector<model::FactionFacts> factions;
    for (const data::galactic::Faction& faction : tables_->factions) {
        model::FactionFacts facts;
        facts.name = faction.name;
        facts.playable = faction.is_playable.value_or(false);
        facts.displayed_tech_adjustment = faction.displayed_tech_level_adjustment.value_or(0);
        // WGP-40a: a faction without display text is a row without a caption, as in retail.
        facts.title = resources_.text
            ? model::faction_caption_or_blank(*resources_.catalog, resources_.text, faction.name) : faction.name;
        factions.push_back(std::move(facts));
    }
    model_ = std::make_unique<model::CampaignSetupModel>(std::move(campaigns), std::move(factions), support, kind);

    const std::string_view dialog_name = tutorial ? model::tutorial_picker_dialog : model::campaign_staging_dialog;
    const data::ui::Dialog* found = resources_.dialogs->script.find(std::string(dialog_name));
    if (found == nullptr) {
        failure_ = std::string(dialog_name) + " is not in the catalogue (rejected or removed by the data)";
        return false;
    }
    for (const data::ui::DialogControl& control : found->controls) {
        if (control.id_name == "IDC_INTERNET_DIALOG_HEADER" && control.text) title_key_ = trim(*control.text);
    }
    built_.emplace(build_dialog(*found, *resources_.theme_model, resources_.text, model::Placement::centre, true));
    // The skin's tooltips go through the database like the captions.
    for (std::size_t i = 0; i < found->controls.size() && i < built_->gadgets.size(); ++i) {
        const auto* tip = resources_.dialogs->tooltip(found->controls[i]);
        if (tip != nullptr && built_->gadgets[i].control != nullptr)
            built_->gadgets[i].control->set_tooltip_text(text(caption(tip->text_id)));
    }
    // A group box draws its border only: the builder's frame has an interior fill, so it goes behind
    // the controls it surrounds (the resource lists it last).
    for (const BuiltGadget& item : built_->gadgets) {
        if (item.kind == "group" && item.control != nullptr) built_->frame->move_child(item.control, 0);
    }
    root.add_child(built_->frame);
    built_->frame->hide();

    // WGP-190: reuse the retail resource, controls and localized captions. A tutorial has no custom options.
    if (const auto* advanced = tutorial ? nullptr : resources_.dialogs->script.find("IDD_CAMPAIGN_ADVANCED_OPTIONS_DIALOG")) {
        advanced_.emplace(build_dialog(*advanced, *resources_.theme_model, resources_.text, model::Placement::centre));
        for (auto& item : advanced_->gadgets) {
            if (item.kind == "group" && item.control) advanced_->frame->move_child(item.control, 0);
            if (auto* button = Object::cast_to<BaseButton>(item.control)) button->set_toggle_mode(true);
            if (item.id == "IDC_ALLOW_RANDOM_EVENTS" && item.control) item.control->hide();
            if (item.id == "IDC_ALLOW_AUTORESOLVE_COMBO") {
                if (auto* combo = Object::cast_to<OptionButton>(item.control)) {
                    combo->clear();
                    combo->add_item(text(auto_resolve_caption("TEXT_ALLOW_AUTORESOLVE_ALWAYS", "Always")));
                    combo->add_item(text(auto_resolve_caption("TEXT_ALLOW_AUTORESOLVE_ASK", "Ask")));
                }
            }
        }
        root.add_child(advanced_->frame);
        advanced_->frame->hide();
    }

    list_ = gadget("IDC_STAGING_MAP_LIST");
    faction_combo_ = gadget("IDC_FACTION_COMBO");
    description_ = gadget("IDC_CAMPAIGN_DESCRIPTION");
    // The retail list reserves its linked scrollbar track outside the list frame, even when the track is hidden.
    // The Godot list owns its scrollbar internally, so reserve that authored skin width before laying out its frame.
    if (list_ && list_->has_theme_icon("Scroll_Middle")) {
        const Ref<Texture2D> track = list_->get_theme_icon("Scroll_Middle");
        if (track.is_valid()) {
            const Vector2 size = list_->get_size();
            list_->set_size(Vector2(std::max(0.0F, size.x - track->get_size().x), size.y));
        }
    }
    start_ = gadget("IDC_PLAY_BUTTON");
    options_ = gadget("IDC_SELECT_OPTIONS");
    cancel_ = gadget("IDC_CANCEL_BUTTON");
    official_ = gadget("IDC_SELECT_OFFICIAL_MAPS");
    custom_ = gadget("IDC_SELECT_CUSTOM_MAPS");
    radios_[0] = gadget("IDC_RADIO_CUSTOM_EASY");
    radios_[1] = gadget("IDC_RADIO_CUSTOM_MEDIUM");
    radios_[2] = gadget("IDC_RADIO_CUSTOM_HARD");
    // The tutorial picker's dialog has no faction drop-down: the set is played as its entry's own side.
    for (const char* needed : {"IDC_STAGING_MAP_LIST", "IDC_PLAY_BUTTON", "IDC_CANCEL_BUTTON"}) {
        if (gadget(needed) == nullptr) {
            failure_ = std::string(tutorial ? "the tutorial picker dialog has no " : "the campaign staging dialog has no ") + needed;
            return false;
        }
    }
    if (!tutorial && faction_combo_ == nullptr) {
        failure_ = "the campaign staging dialog has no IDC_FACTION_COMBO";
        return false;
    }
    if (Object::cast_to<ItemList>(list_) == nullptr || (faction_combo_ != nullptr && Object::cast_to<OptionButton>(faction_combo_) == nullptr)
        || Object::cast_to<BaseButton>(start_) == nullptr || Object::cast_to<BaseButton>(cancel_) == nullptr) {
        failure_ = "the campaign staging dialog's list, faction drop-down or buttons are not the kinds the screen drives";
        return false;
    }
    // Polled each frame: a click presses and releases within one input flush.
    for (Control* button : {start_, options_, cancel_, official_, custom_}) {
        if (auto* base = Object::cast_to<BaseButton>(button)) base->set_toggle_mode(true);
    }
    for (Control* radio : radios_) {
        if (auto* base = Object::cast_to<BaseButton>(radio)) base->set_toggle_mode(true);
    }
    // WGP-40: the official maps button is the shown choice and the custom maps button is off.
    if (auto* base = Object::cast_to<BaseButton>(official_)) base->set_pressed_no_signal(true);
    if (auto* base = Object::cast_to<BaseButton>(custom_)) {
        base->set_disabled(true);
        base->set_tooltip_text("Custom maps do not apply to galactic conquest campaigns.");
    }

    // The preview fills the dialog's image slot (the builder leaves the slot's rectangle).
    for (const BuiltGadget& item : built_->gadgets) {
        if (item.id != "IDC_IMAGE") continue;
        preview_.build(root,
            Rect2(static_cast<float>(item.rect.x), static_cast<float>(item.rect.y),
                  static_cast<float>(item.rect.width), static_cast<float>(item.rect.height)),
            GalaxyPreview::Resources{resources_.filesystem, resources_.catalog, tables_.get()});
        break;
    }

    rebuild_model_rows();
    return true;
}

Control* CampaignSetupScreen::gadget(const std::string_view id) const {
    if (model_ && model_->options_open() && advanced_) {
        for (const auto& item : advanced_->gadgets) if (item.id == id) return item.control;
        return nullptr;
    }
    if (!built_) return nullptr;
    for (const BuiltGadget& item : built_->gadgets) {
        if (item.id == id) return item.control;
    }
    return nullptr;
}

std::size_t CampaignSetupScreen::listed_rows() const noexcept { return model_ ? model_->rows().size() : 0; }

// The list and the drop-down hold the model's rows.
void CampaignSetupScreen::rebuild_model_rows() {
    auto* list = Object::cast_to<ItemList>(list_);
    list->clear();
    for (const model::CampaignRow& row : model_->rows()) list->add_item(text(row.title));
    if (auto* combo = Object::cast_to<OptionButton>(faction_combo_)) {
        combo->clear();
        for (const model::FactionChoice& faction : model_->factions()) combo->add_item(text(faction.title));
    }
    shown_row_ = -2;
    shown_faction_ = -2;
}

void CampaignSetupScreen::open(const std::string_view last_campaign) {
    if (!model_) return;
    // WGP-40/66: the last campaign or nothing selected, normal difficulty; the first faction (DEV-52).
    model_->reset(last_campaign);
    pending_.reset();
    chosen_campaign_.reset();
    preview_.show_campaign({});
    rebuild_model_rows();
    opened_ = true;
    if (built_) built_->frame->show();
    preview_.set_visible(true);
    refresh();
}

void CampaignSetupScreen::close() {
    opened_ = false;
    if (built_) built_->frame->hide();
    preview_.set_visible(false);
    if (advanced_) advanced_->frame->hide();
    if (model_) model_->close_options(false);
}

bool CampaignSetupScreen::visible() const noexcept { return opened_ && built_; }

void CampaignSetupScreen::refresh() {
    auto* list = Object::cast_to<ItemList>(list_);
    auto* combo = Object::cast_to<OptionButton>(faction_combo_);
    // DEV-26: campaign changes replace the choices; their indices belong to this list only.
    const int model_row = model_->selected_row() ? static_cast<int>(*model_->selected_row()) : -1;
    if (model_row != shown_row_ && combo != nullptr) {
        combo->clear();
        for (const auto& faction : model_->factions()) combo->add_item(text(faction.title));
    }
    if (model_->selected_row()) list->select(static_cast<int32_t>(*model_->selected_row()));
    else list->deselect_all();
    if (model_->selected_faction() && combo != nullptr) combo->select(static_cast<int32_t>(*model_->selected_faction()));
    shown_row_ = model_->selected_row() ? static_cast<int>(*model_->selected_row()) : -1;
    shown_faction_ = model_->selected_faction() ? static_cast<int>(*model_->selected_faction()) : -1;
    if (auto* label = Object::cast_to<EawrUiLabel>(description_)) label->set_text(text(std::string(model_->description())));

    // WGP-67: the difficulty radios, the start and options buttons follow the choices.
    constexpr std::array<model::CampaignDifficulty, 3> levels{model::CampaignDifficulty::easy,
        model::CampaignDifficulty::normal, model::CampaignDifficulty::hard};
    for (std::size_t i = 0; i < levels.size(); ++i) {
        auto* radio = Object::cast_to<BaseButton>(radios_[i]);
        if (radio == nullptr) continue;
        const bool available = model_->difficulty_available(levels[i]);
        radio->set_disabled(!available);
        radio->set_tooltip_text(text(model_->difficulty_reason(levels[i])));
        radio_shown_[i] = model_->difficulty() == levels[i];
        radio->set_pressed_no_signal(radio_shown_[i]);
    }
    if (auto* start = Object::cast_to<BaseButton>(start_)) {
        start->set_disabled(!model_->can_start());
        start->set_tooltip_text(text(model_->start_disabled_reason()));
        start_shown_ = model_->can_start();
    }
    if (auto* options = Object::cast_to<BaseButton>(options_)) {
        options->set_disabled(!model_->options_available() || !advanced_);
        options->set_visible(model_->options_visible());
        options->set_tooltip_text(text(model_->options_disabled_reason()));
    }
    refresh_preview();
}

// WGP-73: the galaxy of the selected campaign.
void CampaignSetupScreen::refresh_preview() {
    const auto* row = model_->selected();
    if (!row) {
        preview_campaign_.clear();
        preview_.show_campaign({});
        return;
    }
    std::string_view faction;
    if (const auto at = model_->selected_faction(); at && *at < model_->factions().size()) faction = model_->factions()[*at].name;
    const auto* saved = ActiveSettings::get();
    // The entry Start would play for the chosen side; the listed row's own entry until a side fits (WGP-29).
    const auto* played = model_->variant();
    preview_campaign_ = played ? played->name : model_->campaigns()[row->campaign].name;
    preview_.show_campaign(preview_campaign_, faction,
        saved && saved->gameplay.simplified_faction_colours);
}

CampaignSetupScreen::Action CampaignSetupScreen::poll() {
    if (!visible() || !model_) return Action::none;
    if (model_->options_open()) {
        auto* starting = Object::cast_to<EawrUiSlider>(gadget("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER"));
        auto* maximum = Object::cast_to<EawrUiSlider>(gadget("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER"));
        bool changed = false;
        if (starting && (starting->edit_revision() != shown_starting_revision_ || starting->get_value() != shown_starting_tech_)) {
            changed = model_->select_starting_tech(static_cast<std::int64_t>(std::llround(starting->get_value())));
        }
        if (maximum && (maximum->edit_revision() != shown_maximum_revision_ || maximum->get_value() != shown_maximum_tech_)) {
            changed = model_->select_maximum_tech(static_cast<std::int64_t>(std::llround(maximum->get_value()))) || changed;
        }
        auto* credits = Object::cast_to<EawrUiSlider>(gadget("IDC_SKIRMISH_CREDITS_SLIDER"));
        if (credits && (credits->edit_revision() != shown_credits_revision_ || credits->get_value() != shown_credits_)) {
            changed = model_->select_credits(credits->get_value()) || changed;
        }
        // WGP-71: Always, then Ask.
        if (const auto* combo = Object::cast_to<OptionButton>(gadget("IDC_ALLOW_AUTORESOLVE_COMBO"));
            combo && combo->get_selected() >= 0 && (combo->get_selected() == 0) != model_->tech_options().always_auto_resolve) {
            changed = model_->select_always_auto_resolve(combo->get_selected() == 0) || changed;
        }
        const auto pressed = [&](const char* id) {
            auto* button = Object::cast_to<BaseButton>(gadget(id));
            if (!button || !button->is_pressed()) return false;
            button->set_pressed_no_signal(false); return true;
        };
        if (pressed("IDC_DEFAULTS_BUTTON")) { model_->default_options(); changed = true; }
        if (changed) refresh_options();
        if (pressed("IDC_BUTTON_ACCEPT")) finish_options(true);
        else if (pressed("IDC_CANCEL_BUTTON")) finish_options(false);
        return Action::none;
    }
    auto* list = Object::cast_to<ItemList>(list_);
    auto* combo = Object::cast_to<OptionButton>(faction_combo_);
    bool changed = false;

    const PackedInt32Array selected = list->get_selected_items();
    const int row = selected.is_empty() ? -1 : static_cast<int>(selected[0]);
    if (row != shown_row_) {
        model_->select_row(row >= 0 ? std::optional<std::size_t>(static_cast<std::size_t>(row)) : std::nullopt);
        if (model_->selected_row()) chosen_campaign_ = std::string(model_->selected_name());
        changed = true;
    }
    const int faction = combo != nullptr ? static_cast<int>(combo->get_selected()) : -1;
    if (row == shown_row_ && faction != shown_faction_ && faction >= 0) {
        model_->select_faction(static_cast<std::size_t>(faction));
        changed = true;
    }
    constexpr std::array<model::CampaignDifficulty, 3> levels{model::CampaignDifficulty::easy,
        model::CampaignDifficulty::normal, model::CampaignDifficulty::hard};
    for (std::size_t i = 0; i < levels.size(); ++i) {
        auto* radio = Object::cast_to<BaseButton>(radios_[i]);
        if (radio == nullptr) continue;
        // A press on an unpressed radio picks it; one on the pressed radio keeps it on.
        if (radio->is_pressed() != radio_shown_[i]) {
            if (!radio_shown_[i]) static_cast<void>(model_->select_difficulty(levels[i]));
            changed = true;
        }
    }
    if (changed) refresh();

    if (auto* options = Object::cast_to<BaseButton>(options_); options && options->is_pressed()) {
        options->set_pressed_no_signal(false);
        if (advanced_ && model_->open_options()) {
            built_->frame->hide();
            preview_.set_visible(false);
            advanced_->frame->show(); refresh_options();
            return Action::none;
        }
    }
    for (Control* button : {official_, custom_}) {
        if (auto* base = Object::cast_to<BaseButton>(button); base != nullptr && button == official_)
            base->set_pressed_no_signal(true);
    }
    if (auto* cancel = Object::cast_to<BaseButton>(cancel_); cancel != nullptr && cancel->is_pressed()) {
        cancel->set_pressed_no_signal(false);
        return Action::back;
    }
    if (auto* start = Object::cast_to<BaseButton>(start_); start != nullptr && start->is_pressed()) {
        start->set_pressed_no_signal(false);
        if (!start->is_disabled()) {
            pending_ = model_->start_request();
            if (pending_) return Action::start;
        }
    }
    return Action::none;
}

std::optional<model::CampaignStartRequest> CampaignSetupScreen::take_start() {
    auto request = std::move(pending_);
    pending_.reset();
    return request;
}

std::optional<std::string> CampaignSetupScreen::take_chosen_campaign() { return std::exchange(chosen_campaign_, std::nullopt); }

std::optional<model::CampaignStartRequest> CampaignSetupScreen::selected_request() const {
    if (!model_ || !visible() || !model_->can_start()) return std::nullopt;
    return model_->start_request();
}

std::string CampaignSetupScreen::summary() const {
    if (!model_) return "unavailable";
    std::string out = "rows " + std::to_string(model_->rows().size()) + "; factions "
        + std::to_string(model_->factions().size());
    out += "; row " + (model_->selected_row() ? std::to_string(*model_->selected_row()) : std::string("none"));
    out += "; faction " + (model_->selected_faction() ? model_->factions()[*model_->selected_faction()].name
                                                       : std::string("none"));
    out += "; difficulty " + std::string(model::to_string(model_->difficulty()));
    out += std::string("; start ") + (model_->can_start() ? "enabled" : "disabled");
    out += std::string("; options ") + (model_->options_available() ? "enabled" : "disabled");
    out += "; preview " + (preview_campaign_.empty() ? std::string("none") : preview_campaign_);
    return out;
}

void CampaignSetupScreen::refresh_options() {
    const auto values = model_->tech_options();
    const auto set_slider = [&](const char* id, const std::int64_t value) {
        auto* slider = Object::cast_to<EawrUiSlider>(gadget(id));
        if (!slider) return 0.0;
        slider->set_min(static_cast<double>(model_->minimum_tech()));
        slider->set_max(static_cast<double>(model_->maximum_tech()));
        slider->set_step(1.0);
        slider->set_value_no_signal(static_cast<double>(value));
        return slider->get_value();
    };
    shown_maximum_tech_ = set_slider("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER", values.maximum);
    shown_starting_tech_ = set_slider("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER",
        std::min(values.starting, static_cast<std::int64_t>(shown_maximum_tech_)));
    if (const auto* slider = Object::cast_to<EawrUiSlider>(gadget("IDC_SKIRMISH_STARTING_TECH_LEVEL_SLIDER")))
        shown_starting_revision_ = slider->edit_revision();
    if (const auto* slider = Object::cast_to<EawrUiSlider>(gadget("IDC_SKIRMISH_MAX_TECH_LEVEL_SLIDER")))
        shown_maximum_revision_ = slider->edit_revision();
    const auto label = [&](const char* id, const std::int64_t value) {
        if (auto* control = Object::cast_to<EawrUiLabel>(gadget(id))) control->set_text(text(std::to_string(value)));
    };
    label("IDC_SKIRMISH_STARTING_TECH_LEVEL_VALUE", static_cast<std::int64_t>(shown_starting_tech_));
    label("IDC_SKIRMISH_MAX_TECH_LEVEL_VALUE", static_cast<std::int64_t>(shown_maximum_tech_));
    // WGP-68/70: the thumb stays inside the slider's limits; the caption is what Start would use.
    if (auto* slider = Object::cast_to<EawrUiSlider>(gadget("IDC_SKIRMISH_CREDITS_SLIDER"))) {
        slider->set_min(static_cast<double>(model_->minimum_credits()));
        slider->set_max(static_cast<double>(model_->maximum_credits()));
        slider->set_step(0.0);
        slider->set_button_step(model_->credits_button_step());
        slider->set_value_no_signal(static_cast<double>(model_->shown_credits()));
        shown_credits_ = slider->get_value();
        shown_credits_revision_ = slider->edit_revision();
    }
    label("IDC_SKIRMISH_CREDITS_VALUE", values.credits);
    if (auto* combo = Object::cast_to<OptionButton>(gadget("IDC_ALLOW_AUTORESOLVE_COMBO")))
        combo->select(values.always_auto_resolve ? 0 : 1);
}
void CampaignSetupScreen::finish_options(const bool accept) {
    model_->close_options(accept);
    if (advanced_) advanced_->frame->hide();
    built_->frame->show();
    preview_.set_visible(true);
    refresh();
}
bool CampaignSetupScreen::cancel_options() {
    if (!model_ || !model_->options_open()) return false;
    finish_options(false); return true;
}

} // namespace eawr::presentation::godot_backend
