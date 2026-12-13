#pragma once

// The story campaign selection (MNU-33, WGP-72): the retail IDD_MAIN_CAMPAIGN_DIALOG, full screen, with its difficulty
// radios (normal on open), Start and Back. Start asks the host's campaign launcher to begin
// ui::primary_story_campaign at the chosen difficulty; when the campaign data has no such entry, Start does nothing.
// Back and Escape are the front end's Back.
//
// Not a Node: the front end owns it, shows and hides its frame and polls it once per frame, as it does for the
// campaign staging screen.

#include "ui/dialog_builder.hpp"

#include "eawr/presentation/ui/campaign_setup.hpp"
#include "eawr/presentation/ui/front_end.hpp"

#include <godot_cpp/classes/control.hpp>

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace eawr::data::ui { struct DialogCatalog; }

namespace eawr::presentation::godot_backend {

class StorySelectionScreen final {
public:
    struct Resources final {
        const data::ui::DialogCatalog* dialogs{};
        const presentation::ui::ThemeModel* theme_model{};
        data::ui::TextLookup* text{}; // null shows the keys as written
    };
    enum class Action : std::uint8_t { none, back, start };

    // Builds the dialog under `root`, hidden. `faction` is the primary story campaign's starting side, or nothing when the
    // campaign data has no such entry. A false return leaves the screen unusable with the reason in failure().
    [[nodiscard]] bool build(godot::Control& root, const Resources& resources, std::optional<std::string> faction);
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    // Opening selects normal difficulty again (MNU-33).
    void open();
    void close();
    [[nodiscard]] bool visible() const noexcept { return opened_ && built_; }
    // One frame: follows the radios and reports a pressed Back or Start (the request is then taken with take_start()).
    [[nodiscard]] Action poll();
    [[nodiscard]] std::optional<presentation::ui::CampaignStartRequest> take_start();

    // Test and report seams.
    [[nodiscard]] godot::Control* gadget(std::string_view id) const;
    [[nodiscard]] presentation::ui::CampaignDifficulty difficulty() const noexcept { return difficulty_; }
    [[nodiscard]] std::string summary() const;

private:
    void show_difficulty();

    Resources resources_;
    std::optional<BuiltDialog> built_;
    std::optional<std::string> faction_;
    std::array<godot::Control*, 3> radios_{};
    godot::Control* start_{};
    godot::Control* back_{};
    presentation::ui::CampaignDifficulty difficulty_{presentation::ui::CampaignDifficulty::normal};
    std::optional<presentation::ui::CampaignStartRequest> pending_;
    bool opened_{};
    std::string failure_;
};

} // namespace eawr::presentation::godot_backend
