#include "story_selection_screen.hpp"

#include "eawr/data/ui/dialog_catalog.hpp"

#include <godot_cpp/classes/base_button.hpp>

#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace model = presentation::ui;

namespace {
constexpr std::array<model::CampaignDifficulty, 3> levels{model::CampaignDifficulty::easy, model::CampaignDifficulty::normal,
    model::CampaignDifficulty::hard};
} // namespace

bool StorySelectionScreen::build(Control& root, const Resources& resources, std::optional<std::string> faction) {
    resources_ = resources;
    faction_ = std::move(faction);
    if (resources_.dialogs == nullptr || resources_.theme_model == nullptr) {
        failure_ = "the story campaign selection needs the front end's data load";
        return false;
    }
    const data::ui::Dialog* found = resources_.dialogs->script.find(std::string(model::story_selection_dialog));
    if (found == nullptr) {
        failure_ = std::string(model::story_selection_dialog) + " is not in the catalogue (rejected or removed by the data)";
        return false;
    }
    built_.emplace(build_dialog(*found, *resources_.theme_model, resources_.text, model::Placement::full_screen, true));
    root.add_child(built_->frame);
    built_->frame->hide();
    radios_ = {gadget("IDC_RADIO_EASY"), gadget("IDC_RADIO_MEDIUM"), gadget("IDC_RADIO_HARD")};
    start_ = gadget("IDC_MAIN_CAMPAIGN_START");
    back_ = gadget("IDC_CANCEL_BUTTON");
    if (Object::cast_to<BaseButton>(start_) == nullptr || Object::cast_to<BaseButton>(back_) == nullptr) {
        failure_ = "the story campaign selection dialog has no IDC_MAIN_CAMPAIGN_START or IDC_CANCEL_BUTTON button";
        return false;
    }
    // MNU-33: the close button and the loading bar are hidden when the dialog opens.
    for (const char* hidden : {"IDC_DIALOG_CLOSE_BUTTON", "IDC_LOAD_FACTION_A_PROGRESS"})
        if (Control* control = gadget(hidden)) control->hide();
    // Polled each frame: a click presses and releases within one input flush.
    for (Control* button : {start_, back_, radios_[0], radios_[1], radios_[2]})
        if (auto* base = Object::cast_to<BaseButton>(button)) base->set_toggle_mode(true);
    if (!faction_) {
        auto* start = Object::cast_to<BaseButton>(start_);
        start->set_tooltip_text(String::utf8(("The campaign data has no " + std::string(model::primary_story_campaign) + ".").c_str()));
    }
    return true;
}

void StorySelectionScreen::open() {
    if (!built_) return;
    difficulty_ = model::CampaignDifficulty::normal;
    pending_.reset();
    opened_ = true;
    built_->frame->show();
    show_difficulty();
}

void StorySelectionScreen::close() {
    opened_ = false;
    if (built_) built_->frame->hide();
}

void StorySelectionScreen::show_difficulty() {
    for (std::size_t i = 0; i < levels.size(); ++i)
        if (auto* radio = Object::cast_to<BaseButton>(radios_[i])) radio->set_pressed_no_signal(difficulty_ == levels[i]);
}

StorySelectionScreen::Action StorySelectionScreen::poll() {
    if (!visible()) return Action::none;
    // The three radios are one group: a press on another picks it, a press on the picked one keeps it on.
    for (std::size_t i = 0; i < levels.size(); ++i) {
        auto* radio = Object::cast_to<BaseButton>(radios_[i]);
        if (radio == nullptr || radio->is_pressed() == (difficulty_ == levels[i])) continue;
        if (radio->is_pressed()) difficulty_ = levels[i];
        show_difficulty();
    }
    if (auto* back = Object::cast_to<BaseButton>(back_); back->is_pressed()) {
        back->set_pressed_no_signal(false);
        return Action::back;
    }
    if (auto* start = Object::cast_to<BaseButton>(start_); start->is_pressed()) {
        start->set_pressed_no_signal(false);
        // WGP-72: Start begins the primary story campaign; without it in the data the press does nothing.
        if (!faction_) return Action::none;
        model::CampaignStartRequest request;
        request.kind = model::CampaignStartRequest::Kind::story;
        request.campaign = std::string(model::primary_story_campaign);
        request.faction = *faction_;
        request.difficulty = std::string(model::to_string(difficulty_));
        pending_ = std::move(request);
        return Action::start;
    }
    return Action::none;
}

std::optional<model::CampaignStartRequest> StorySelectionScreen::take_start() {
    auto request = std::move(pending_);
    pending_.reset();
    return request;
}

Control* StorySelectionScreen::gadget(const std::string_view id) const {
    if (!built_) return nullptr;
    for (const BuiltGadget& item : built_->gadgets)
        if (item.id == id) return item.control;
    return nullptr;
}

std::string StorySelectionScreen::summary() const {
    return std::string("campaign ") + std::string(model::primary_story_campaign) + (faction_ ? " as " + *faction_ : std::string(" (not in the data)"))
        + "; difficulty " + std::string(model::to_string(difficulty_));
}

} // namespace eawr::presentation::godot_backend
