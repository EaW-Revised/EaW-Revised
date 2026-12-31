#include "eawr/presentation/ui/match_chat_window.hpp"

#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <system_error>

namespace eawr::presentation::ui::match_chat {
namespace {

using data::XmlNode;

const XmlNode* child(const XmlNode& node, const std::string_view tag) noexcept {
    for (const auto& item : node.children) if (core::iequals(item.name, tag)) return &item;
    return nullptr;
}
std::string text_of_node(const XmlNode& node) { return core::trim(node.raw_text, core::xml_whitespace); }

bool parse_number(const std::string_view text, double& value) noexcept {
    const auto trimmed = core::trim_view(text, core::xml_whitespace);
    if (trimmed.empty()) return false;
    double parsed{};
    const auto result = core::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != trimmed.data() + trimmed.size() || !std::isfinite(parsed)) return false;
    value = parsed;
    return true;
}
bool parse_integer(const std::string_view text, std::int64_t& value) noexcept {
    const auto trimmed = core::trim_view(text, core::xml_whitespace);
    if (trimmed.empty()) return false;
    std::int64_t parsed{};
    const auto result = core::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != trimmed.data() + trimmed.size()) return false;
    value = parsed;
    return true;
}
std::optional<bool> parse_flag(const std::string_view text) noexcept {
    const auto value = core::trim_view(text, core::xml_whitespace);
    if (core::iequals(value, "yes") || core::iequals(value, "true") || value == "1") return true;
    if (core::iequals(value, "no") || core::iequals(value, "false") || value == "0") return false;
    return std::nullopt;
}
// "a b" or "a b c d": whitespace separated numbers.
bool parse_numbers(const std::string_view text, std::size_t count, std::vector<double>& out) {
    out.clear();
    std::size_t position{};
    while (position < text.size()) {
        const auto start = text.find_first_not_of(core::xml_whitespace, position);
        if (start == std::string_view::npos) break;
        auto end = text.find_first_of(core::xml_whitespace, start);
        if (end == std::string_view::npos) end = text.size();
        double value{};
        if (!parse_number(text.substr(start, end - start), value)) return false;
        out.push_back(value);
        position = end;
    }
    return out.size() == count;
}
bool is_name(const std::string_view name) noexcept {
    return !name.empty() && std::all_of(name.begin(), name.end(), [](const char value) {
        return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') || value == '_';
    });
}

std::size_t utf8_length(const unsigned char lead) noexcept {
    if (lead < 0x80U) return 1;
    if ((lead & 0xE0U) == 0xC0U) return 2;
    if ((lead & 0xF0U) == 0xE0U) return 3;
    if ((lead & 0xF8U) == 0xF0U) return 4;
    return 1;
}

} // namespace

Parsed<WindowStyle> parse_window_style(const data::XmlDocument& document) {
    Parsed<WindowStyle> result;
    const auto fail = [&](std::string message) {
        result.value.reset();
        result.error = std::move(message);
        return result;
    };
    if (!core::iequals(document.root.name, "Revised_Mp_Chat")) return fail("the root element is not Revised_Mp_Chat");
    const auto& root = document.root;
    const auto* window = child(root, "Message_Window");
    const auto* dialog = child(root, "Input_Dialog");
    const auto* text = child(root, "Text");
    if (!window || !dialog || !text) return fail("Message_Window, Input_Dialog and Text are all required: the file carries every value");
    WindowStyle style;
    const auto required = [&](const XmlNode& parent, const std::string_view tag) -> const XmlNode* { return child(parent, tag); };
    std::vector<double> numbers;
    {
        const auto* node = required(*window, "Position");
        if (!node || !parse_numbers(text_of_node(*node), 2, numbers) || numbers[0] < 0 || numbers[0] >= 1 || numbers[1] < 0 || numbers[1] >= 1)
            return fail("Message_Window/Position is not two shares of the screen (0 up to 1)");
        style.x = numbers[0]; style.y = numbers[1];
    }
    {
        const auto* node = required(*window, "Font_Name");
        if (!node || text_of_node(*node).empty()) return fail("Message_Window/Font_Name is missing");
        style.font_name = text_of_node(*node);
    }
    {
        const auto* node = required(*window, "Font_Bold");
        const auto flag = node ? parse_flag(text_of_node(*node)) : std::nullopt;
        if (!flag) return fail("Message_Window/Font_Bold is not Yes or No");
        style.font_bold = *flag;
    }
    {
        const auto* node = required(*window, "Font_Size");
        double size{};
        if (!node || !parse_number(text_of_node(*node), size) || size <= 0) return fail("Message_Window/Font_Size is not a positive number");
        style.font_size = size;
    }
    {
        const auto* fade = required(*window, "Fade");
        const auto* order = required(*window, "Oldest_At_Top");
        const auto fade_flag = fade ? parse_flag(text_of_node(*fade)) : std::nullopt;
        const auto order_flag = order ? parse_flag(text_of_node(*order)) : std::nullopt;
        if (!fade_flag) return fail("Message_Window/Fade is not Yes or No");
        if (!order_flag) return fail("Message_Window/Oldest_At_Top is not Yes or No");
        style.fade = *fade_flag; style.oldest_at_top = *order_flag;
    }
    {
        const auto* node = required(*window, "Wrap_Width");
        double share{};
        if (!node || !parse_number(text_of_node(*node), share) || share < 0.1 || share > 1.0) return fail("Message_Window/Wrap_Width is not a share from 0.1 to 1");
        style.wrap_width = share;
    }
    {
        const auto* node = required(*window, "Expiry_Ms");
        std::int64_t ms{};
        if (!node || !parse_integer(text_of_node(*node), ms) || ms < 1000 || ms > 600000) return fail("Message_Window/Expiry_Ms is not a whole number of milliseconds from 1000 to 600000");
        style.expiry_ms = static_cast<std::uint64_t>(ms);
    }
    {
        const auto* node = required(*window, "Max_Lines");
        std::int64_t lines{};
        if (!node || !parse_integer(text_of_node(*node), lines) || lines < 3 || lines > 64) return fail("Message_Window/Max_Lines is not a whole number from 3 to 64");
        style.max_lines = static_cast<std::uint32_t>(lines);
    }
    {
        const auto* node = required(*window, "Notice_Colour");
        if (!node || !parse_numbers(text_of_node(*node), 4, numbers)
            || std::any_of(numbers.begin(), numbers.end(), [](double v) { return v < 0 || v > 255 || v != std::floor(v); }))
            return fail("Message_Window/Notice_Colour is not four whole numbers from 0 to 255");
        for (std::size_t i = 0; i < 4; ++i) style.notice_rgba[i] = static_cast<std::uint8_t>(numbers[i]);
    }
    const auto name_of = [&](const XmlNode& parent, std::string_view tag, std::string& out, bool identifier) {
        const auto* node = required(parent, tag);
        if (!node) return false;
        out = text_of_node(*node);
        return !out.empty() && (!identifier || is_name(out));
    };
    if (!name_of(*dialog, "Name", style.dialog_name, true) || !name_of(*dialog, "Edit_Control", style.edit_control, true)
        || !name_of(*dialog, "Team_Control", style.team_control, true))
        return fail("Input_Dialog needs a Name, an Edit_Control and a Team_Control (plain names)");
    if (!name_of(*text, "All", style.all_key, true) || !name_of(*text, "Team", style.team_key, true)
        || !name_of(*text, "Left_Game", style.left_key, true) || !name_of(*text, "Spectator", style.spectator_key, true)
        || !name_of(*text, "Rate_Limited", style.rate_limited_key, true) || !name_of(*text, "Too_Long", style.too_long_key, true)
        || !name_of(*text, "Not_Sent", style.not_sent_key, true) || !name_of(*text, "Spectator_Allies", style.spectator_allies_key, true))
        return fail("Text is missing a text key (All, Team, Left_Game, Spectator, Rate_Limited, Too_Long, Not_Sent, Spectator_Allies)");
    result.value = std::move(style);
    return result;
}

Loaded<WindowStyle> load_window_style(const vfs::Vfs& files) {
    Loaded<WindowStyle> result;
    auto candidates = files.candidates(style_path);
    if (!candidates) return result;
    // Highest layer first in the list; one file per layer, applied lowest first.
    std::vector<vfs::AssetRecord> layers;
    for (const auto& candidate : candidates.value()) {
        if (std::none_of(layers.begin(), layers.end(), [&](const auto& row) { return row.layer_id == candidate.layer_id; }))
            layers.push_back(candidate);
    }
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        const auto document = data::load_document(files, *it);
        auto parsed = document ? parse_window_style(document.value()) : Parsed<WindowStyle>{std::nullopt, "the file is not readable XML"};
        if (parsed.value) {
            result.value = std::move(parsed.value);
        } else {
            result.invalid = true;
            if (result.first_error.empty()) result.first_error = it->canonical_path + ": " + parsed.error;
        }
    }
    return result;
}

std::string format_line(const LineIn& line, const SnapshotIn& snapshot, const WindowStyle& style, const TextOf& text_of) {
    const auto* seat = line.former ? &*line.former : line.sender < snapshot.seats.size() ? &snapshot.seats[line.sender] : nullptr;
    const std::string name = seat && !seat->name.empty() ? seat->name : "Player " + std::to_string(line.sender + 1);
    if (line.system && line.cheat) return name + " " + text_of("TEXT_EAWR_CHEAT_USED") + " " + line.text; // "<name> used <cheat>"
    if (line.system) return name + " " + text_of(style.left_key);
    std::string out;
    if (line.spectator) out += text_of(style.spectator_key) + " ";
    out += name + " " + text_of(line.allies ? style.team_key : style.all_key) + ": " + line.text;
    return out;
}

std::vector<std::string> wrap(const std::string_view text, const double max_width, const Measure& measure) {
    std::vector<std::string> lines;
    std::string current;
    const auto flush = [&] { if (!current.empty()) { lines.push_back(std::move(current)); current.clear(); } };
    std::size_t position{};
    while (position < text.size()) {
        const auto end = text.find(' ', position);
        const auto word = text.substr(position, end == std::string_view::npos ? std::string_view::npos : end - position);
        position = end == std::string_view::npos ? text.size() : end + 1;
        if (word.empty()) continue;
        const std::string candidate = current.empty() ? std::string(word) : current + " " + std::string(word);
        if (measure(candidate) <= max_width) { current = candidate; continue; }
        flush();
        if (measure(word) <= max_width) { current = std::string(word); continue; }
        // A word wider than the window: cut it at code point boundaries, each piece as wide as fits.
        std::string piece;
        for (std::size_t at = 0; at < word.size();) {
            const auto length = std::min(utf8_length(static_cast<unsigned char>(word[at])), word.size() - at);
            const std::string next = piece + std::string(word.substr(at, length));
            if (!piece.empty() && measure(next) > max_width) { lines.push_back(std::move(piece)); piece.clear(); continue; }
            piece = next;
            at += length;
        }
        current = std::move(piece);
    }
    flush();
    if (lines.empty() && !text.empty()) lines.emplace_back(text);
    return lines;
}

void Window::append(Row row, const std::uint64_t) {
    // WGUI-83: before an append, the oldest go while the count is at least max - 1.
    while (!rows_.empty() && rows_.size() + 1 >= style_.max_lines) rows_.pop_front();
    rows_.push_back(std::move(row));
    dirty_ = true;
}

void Window::expire(const std::uint64_t now_ms) {
    // WGUI-85: from the oldest end, while the expiry is not after the wall clock.
    while (!rows_.empty() && rows_.front().expires_ms <= now_ms) { rows_.pop_front(); dirty_ = true; }
}

void Window::update(const SnapshotIn& snapshot, const std::uint64_t now_ms, const double wrap_pixels, const Measure& measure, const TextOf& text_of) {
    expire(now_ms);
    // Forget sequences the snapshot no longer holds (older than its history), so the list stays bounded.
    if (!snapshot.lines.empty()) {
        std::uint64_t lowest = std::numeric_limits<std::uint64_t>::max();
        for (const auto& line : snapshot.lines) if (line.sequence != 0) lowest = std::min(lowest, line.sequence);
        shown_.erase(std::remove_if(shown_.begin(), shown_.end(), [&](std::uint64_t sequence) { return sequence < lowest; }), shown_.end());
    }
    for (const auto& line : snapshot.lines) {
        if (line.system && line.cheat) {
            if (std::find(shown_cheats_.begin(), shown_cheats_.end(), line.announcement) != shown_cheats_.end()) continue;
            shown_cheats_.push_back(line.announcement);
            if (shown_cheats_.size() > 256) shown_cheats_.erase(shown_cheats_.begin());
        } else if (line.system) {
            const std::pair departure{line.sender, line.announcement};
            if (std::find(shown_system_.begin(), shown_system_.end(), departure) != shown_system_.end()) continue;
            shown_system_.push_back(departure);
        } else {
            if (std::find(shown_.begin(), shown_.end(), line.sequence) != shown_.end()) continue;
            shown_.push_back(line.sequence);
        }
        const auto colour = line.former ? line.former->colour_index : line.sender < snapshot.seats.size() ? snapshot.seats[line.sender].colour_index : line.sender;
        for (auto& piece : wrap(format_line(line, snapshot, style_, text_of), wrap_pixels, measure))
            append(Row{std::move(piece), colour, false, now_ms + style_.expiry_ms, line.sender}, now_ms);
    }
}

void Window::notice(std::string text, const std::uint64_t now_ms, const double wrap_pixels, const Measure& measure) {
    for (auto& piece : wrap(text, wrap_pixels, measure)) append(Row{std::move(piece), 0, true, now_ms + style_.expiry_ms, 0}, now_ms);
}

std::string notice_key(const SendResult result, const WindowStyle& style) {
    switch (result) {
    case SendResult::rate_limited: return style.rate_limited_key;
    case SendResult::too_long: return style.too_long_key;
    case SendResult::not_allowed: return style.spectator_allies_key;
    case SendResult::send_failed: return style.not_sent_key;
    case SendResult::sent:
    case SendResult::empty: break;
    }
    return {};
}

void Input::open(const bool spectator) {
    open_ = true;
    spectator_ = spectator;
    text_.clear(); // WGUI-148: the text is cleared; the team-only choice is the retained one
}

Input::Result Input::submit(Submission& out) {
    if (!open_) return Result::none;
    const auto first = text_.find_first_not_of(' ');
    if (first == std::string::npos) return Result::none; // WGUI-149: empty text does nothing
    out.text = text_;
    out.team_only = team_only();
    text_.clear(); // WGUI-149: the box stays open, empty, the choice stored
    return Result::submitted;
}

} // namespace eawr::presentation::ui::match_chat
