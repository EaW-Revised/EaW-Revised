#include "eawr/core/from_chars.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/tag_trace.hpp"

#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace eawr::presentation::ui {
namespace {

constexpr std::string_view constants_path = "data/xml/gameconstants.xml";

[[nodiscard]] std::string_view trim(std::string_view text) noexcept {
    return core::trim_view(text, core::xml_whitespace);
}

// The last child of that name wins, as later GameConstants entries do.
[[nodiscard]] const data::XmlNode* last_child(const data::XmlNode& root, const std::string_view name) noexcept {
    const data::XmlNode* found = nullptr;
    for (const data::XmlNode& child : root.children) {
        if (child.name == name) found = &child;
    }
    data::tag_trace::used(found);
    return found;
}

[[nodiscard]] std::optional<std::int32_t> integer(const std::string_view text) noexcept {
    const std::string_view value = trim(text);
    std::int32_t result{};
    const auto [end, error] = eawr::core::from_chars(value.data(), value.data() + value.size(), result);
    if (error != std::errc{} || end != value.data() + value.size()) return std::nullopt;
    return result;
}

// "r, g, b, a" with 0 to 255 each.
[[nodiscard]] std::optional<data::ui::Rgba8> colour(const std::string_view text) noexcept {
    std::array<std::uint8_t, 4> parts{};
    std::size_t start = 0;
    for (std::size_t index = 0; index < parts.size(); ++index) {
        const std::size_t comma = text.find(',', start);
        if ((comma == std::string_view::npos) != (index + 1 == parts.size())) return std::nullopt;
        const auto value = integer(text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
        if (!value || *value < 0 || *value > 255) return std::nullopt;
        parts[index] = static_cast<std::uint8_t>(*value);
        start = comma + 1;
    }
    return data::ui::Rgba8{parts[0], parts[1], parts[2], parts[3]};
}

} // namespace

BattleMessageLooks battle_message_looks(const data::XmlNode& root) {
    BattleMessageLooks looks;
    const auto fallback = [&](const std::string_view tag, const std::string_view why) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::battle_message_constant);
        diagnostic.severity = core::Severity::warning;
        diagnostic.message = std::string(tag) + " " + std::string(why) + "; the FoC value is used";
        diagnostic.logical_path = std::string(constants_path);
        looks.diagnostics.push_back(std::move(diagnostic));
    };
    if (const data::XmlNode* node = last_child(root, "Win_Lose_Message_Font"); node && !trim(node->raw_text).empty()) {
        looks.font = std::string(trim(node->raw_text));
    } else {
        fallback("Win_Lose_Message_Font", "is absent");
    }
    if (const data::XmlNode* node = last_child(root, "Win_Lose_Message_Font_Size")) {
        if (const auto size = integer(node->raw_text); size && *size > 0 && *size <= 200) looks.point_size = *size;
        else fallback("Win_Lose_Message_Font_Size", "is not a point size");
    } else {
        fallback("Win_Lose_Message_Font_Size", "is absent");
    }
    const std::array<std::pair<std::string_view, data::ui::Rgba8*>, 3> colours{
        {{"Win_Message_Color", &looks.win}, {"Lose_Message_Color", &looks.lose},
         {"Battle_Pending_Message_Color", &looks.pending}}};
    for (const auto& [tag, target] : colours) {
        const data::XmlNode* node = last_child(root, tag);
        if (node == nullptr) {
            fallback(tag, "is absent");
        } else if (const auto parsed = colour(node->raw_text)) {
            *target = *parsed;
        } else {
            fallback(tag, "is not r, g, b, a");
        }
    }
    // RP-06: where the retreat countdown line starts, as shares of the screen.
    const std::array<std::pair<std::string_view, double*>, 5> shares{
        {{"GUI_Tactical_Countdown_Timers_Screen_X", &looks.countdown_x}, {"GUI_Tactical_Countdown_Timers_Screen_Y", &looks.countdown_y},
         {"GUI_Strategic_Countdown_Timers_Screen_X", &looks.strategic_countdown_x},
         {"GUI_Strategic_Countdown_Timers_Screen_Y", &looks.strategic_countdown_y},
         {"GUI_Strategic_Countdown_Timers_Screen_Spacing", &looks.strategic_countdown_spacing}}};
    for (const auto& [tag, target] : shares) {
        const data::XmlNode* node = last_child(root, tag);
        if (node == nullptr) {
            fallback(tag, "is absent");
            continue;
        }
        const std::string text(trim(node->raw_text));
        double value = 0.0;
        const auto parsed = eawr::core::from_chars(text.data(), text.data() + text.size(), value);
        if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !(value >= 0.0 && value <= 1.0)) fallback(tag, "is not a screen share");
        else *target = value;
    }
    // #9082 (HCB-78): the command bar's default font.
    if (const data::XmlNode* node = last_child(root, "Command_Bar_Default_Font_Name")) {
        if (!trim(node->raw_text).empty()) looks.command_bar_font = std::string(trim(node->raw_text));
        else fallback("Command_Bar_Default_Font_Name", "is absent");
    } else {
        fallback("Command_Bar_Default_Font_Name", "is absent");
    }
    if (const data::XmlNode* node = last_child(root, "Command_Bar_Default_Font_Size")) {
        if (const auto size = integer(node->raw_text); size && *size > 0 && *size <= 200) looks.command_bar_font_size = *size;
        else fallback("Command_Bar_Default_Font_Size", "is not a point size");
    } else {
        fallback("Command_Bar_Default_Font_Size", "is absent");
    }
    if (const data::XmlNode* node = last_child(root, "Text_Button_Default_Font_Name")) {
        if (!trim(node->raw_text).empty()) looks.text_button_font = std::string(trim(node->raw_text));
        else fallback("Text_Button_Default_Font_Name", "is absent");
    } else {
        fallback("Text_Button_Default_Font_Name", "is absent");
    }
    if (const data::XmlNode* node = last_child(root, "Text_Button_Default_Font_Size")) {
        if (const auto size = integer(node->raw_text); size && *size > 0 && *size <= 200) looks.text_button_font_size = *size;
        else fallback("Text_Button_Default_Font_Size", "is not a point size");
    } else {
        fallback("Text_Button_Default_Font_Size", "is absent");
    }
    // RP-06, WGEP-173 (#9082): stock leaves both unauthored, so only a malformed size is reported.
    if (const data::XmlNode* node = last_child(root, "Game_Play_UI_Countdown_Font_Name"))
        looks.countdown_font = std::string(trim(node->raw_text));
    if (const data::XmlNode* node = last_child(root, "Game_Play_UI_Countdown_Font_Size")) {
        if (const auto size = integer(node->raw_text); size && *size > 0 && *size <= 200) looks.countdown_font_size = *size;
        else fallback("Game_Play_UI_Countdown_Font_Size", "is not a point size");
    }
    return looks;
}

ComponentFont countdown_font(const BattleMessageLooks& looks, const ComponentFont& banner) {
    return {looks.countdown_font.empty() ? banner.face : looks.countdown_font,
        looks.countdown_font_size > 0 ? looks.countdown_font_size : banner.point_size};
}

ComponentFont command_component_font(const data::ui::CommandBarComponent* component, const BattleMessageLooks& looks) {
    if (component == nullptr) return {looks.command_bar_font, looks.command_bar_font_size};
    // Font_Name is a text field (one face), not a list.
    const std::string_view face = component->text(data::ui::Field::font_name);
    if (face.empty()) {
        if (component->type == data::ui::ComponentType::text_button) return {looks.text_button_font, looks.text_button_font_size};
        return {looks.command_bar_font, looks.command_bar_font_size};
    }
    return {std::string(face), component->integer(data::ui::Field::font_point_size).value_or(looks.command_bar_font_size)};
}

std::optional<data::ui::Rgba8> parse_countdown_colour(const std::string_view text) noexcept { return colour(text); }

std::string production_countdown_line(const std::string_view label, const float remaining_seconds) {
    const int whole = remaining_seconds > 0.0F ? static_cast<int>(remaining_seconds) : 0;
    char digits[16];
    std::snprintf(digits, sizeof digits, "%02d:%02d", whole / 60, whole % 60);
    return std::string(label) + " " + digits;
}

BattleMessageLooks battle_message_looks(const vfs::Vfs& filesystem) {
    auto document = data::load_document(filesystem, constants_path);
    if (!document) {
        BattleMessageLooks looks;
        core::Diagnostic diagnostic = document.error();
        diagnostic.code = std::string(diagnostic_codes::battle_message_constant);
        diagnostic.severity = core::Severity::warning;
        diagnostic.message = std::string(constants_path) + " cannot be read (" + document.error().message
            + "); the FoC values are used";
        looks.diagnostics.push_back(std::move(diagnostic));
        return looks;
    }
    return battle_message_looks(document.value().root);
}

std::string_view battle_message_key(const BattleResult result) noexcept {
    return result == BattleResult::victory ? "TEXT_WIN_TACTICAL" : "TEXT_LOSE_TACTICAL";
}

std::string_view battle_end_title_key(const BattleResult result) noexcept {
    return result == BattleResult::victory ? "TEXT_VICTORY" : "TEXT_DEFEAT";
}

MessagePlacement battle_message_placement(const double screen_width, const double screen_height,
                                          const double text_width) noexcept {
    return {screen_width * 0.5 - text_width * 0.5, screen_height * 0.4};
}

} // namespace eawr::presentation::ui
