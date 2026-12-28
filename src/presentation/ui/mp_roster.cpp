#include "eawr/presentation/ui/mp_roster.hpp"

#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <system_error>
#include <utility>

namespace eawr::presentation::ui::mp_roster {
namespace {

using data::XmlNode;

const XmlNode* child(const XmlNode& node, const std::string_view tag) noexcept {
    for (const auto& item : node.children) if (core::iequals(item.name, tag)) return &item;
    return nullptr;
}

std::string text_of(const XmlNode& node) { return core::trim(node.raw_text, core::xml_whitespace); }

bool parse_number(const std::string_view text, double& value) noexcept {
    const auto trimmed = core::trim_view(text, core::xml_whitespace);
    if (trimmed.empty()) return false;
    double parsed{};
    const auto result = eawr::core::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != trimmed.data() + trimmed.size() || !std::isfinite(parsed)) return false;
    value = parsed;
    return true;
}

bool parse_pair(const std::string_view text, double& x, double& y) noexcept {
    const auto trimmed = core::trim_view(text, core::xml_whitespace);
    const auto split = trimmed.find_first_of(core::xml_whitespace);
    if (split == std::string_view::npos) return false;
    return parse_number(trimmed.substr(0, split), x) && parse_number(trimmed.substr(split), y);
}

std::optional<bool> parse_flag(const std::string_view text) noexcept {
    const auto value = core::trim_view(text, core::xml_whitespace);
    if (core::iequals(value, "yes") || core::iequals(value, "true") || value == "1") return true;
    if (core::iequals(value, "no") || core::iequals(value, "false") || value == "0") return false;
    return std::nullopt;
}

bool is_name(const std::string_view name) noexcept {
    return !name.empty() && std::all_of(name.begin(), name.end(), [](const char value) {
        return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9')
            || value == '_';
    });
}

bool known_side(const std::string_view side) noexcept {
    constexpr std::array sides{"above", "below", "left", "right", "inside_top_left", "inside_top_right",
        "inside_bottom_left", "inside_bottom_right"};
    return std::any_of(sides.begin(), sides.end(), [&](const char* name) { return core::iequals(side, name); });
}

// Every `Candidate` child of `parent`, in order; false when one lacks an Anchor, a known Side or a two-number Offset.
bool parse_candidates(const XmlNode& parent, std::vector<Candidate>& out) {
    out.clear();
    for (const auto& item : parent.children) {
        if (!core::iequals(item.name, "Candidate")) continue;
        Candidate candidate;
        if (const auto* node = child(item, "Anchor")) candidate.anchor = text_of(*node);
        if (const auto* node = child(item, "Side")) candidate.side = core::to_lower(text_of(*node));
        const auto* offset = child(item, "Offset");
        if (!is_name(candidate.anchor) || !known_side(candidate.side) || !offset
            || !parse_pair(text_of(*offset), candidate.x, candidate.y))
            return false;
        out.push_back(std::move(candidate));
    }
    return !out.empty();
}

} // namespace

Parsed parse_layout(const data::XmlDocument& document) {
    Parsed result;
    const auto fail = [&](std::string message) {
        result.value.reset();
        result.error = std::move(message);
        return result;
    };
    if (!core::iequals(document.root.name, "Revised_Mp_Roster")) return fail("the root element is not Revised_Mp_Roster");
    Layout layout;
    const auto& root = document.root;
    if (const auto* node = child(root, "Enabled_By_Default")) {
        const auto flag = parse_flag(text_of(*node));
        if (!flag) return fail("Enabled_By_Default is not Yes or No");
        layout.enabled_by_default = *flag;
    }
    const auto name_of = [&](const char* tag, std::string& out) {
        if (const auto* node = child(root, tag)) {
            const auto value = text_of(*node);
            if (!is_name(value)) return false;
            out = value;
        }
        return true;
    };
    if (!name_of("Entry_Template", layout.entry_template)) return fail("Entry_Template is not a component name");
    if (!name_of("Header_Template", layout.header_template)) return fail("Header_Template is not a component name");
    if (!name_of("Back_Component", layout.back_component)) return fail("Back_Component is not a component name");
    struct Number { const char* tag; double* target; double minimum; };
    const std::array<Number, 7> numbers{{{"Entry_Scale", &layout.entry_scale, 0.1}, {"Header_Scale", &layout.header_scale, 0.1},
        {"Row_Gap", &layout.row_gap, 0.0}, {"Panel_Padding", &layout.panel_padding, 0.0}, {"Frame_Width", &layout.frame_width, 0.0},
        {"Strip_Width", &layout.strip_width, 1.0}, {"Panel_Width", &layout.panel_width, 1.0}}};
    for (const auto& number : numbers)
        if (const auto* node = child(root, number.tag)) {
            double value{};
            if (!parse_number(text_of(*node), value) || value < number.minimum)
                return fail(std::string(number.tag) + " is not a number of at least " + std::to_string(number.minimum));
            *number.target = value;
        }
    const auto row_limit = [&](const char* tag, std::size_t& out) {
        if (const auto* node = child(root, tag)) {
            double value{};
            if (!parse_number(text_of(*node), value) || value < 1.0 || value > 64.0 || value != std::floor(value)) return false;
            out = static_cast<std::size_t>(value);
        }
        return true;
    };
    if (!row_limit("Max_Rows", layout.max_rows)) return fail("Max_Rows is not a whole number from 1 to 64");
    if (!row_limit("Galaxy_Max_Rows", layout.galaxy_max_rows)) return fail("Galaxy_Max_Rows is not a whole number from 1 to 64");
    const auto columns = [&](const char* tag, std::size_t count, std::vector<double>& out) {
        const auto* node = child(root, tag);
        if (!node) return true;
        std::vector<double> values;
        const std::string text = text_of(*node); // owns the characters `rest` views
        std::string_view rest = core::trim_view(text, core::xml_whitespace);
        while (!rest.empty()) {
            const auto end = rest.find_first_of(core::xml_whitespace);
            double value{};
            if (!parse_number(rest.substr(0, end), value) || value <= 0.0 || value > 1.0) return false;
            values.push_back(value);
            if (end == std::string_view::npos) break;
            rest = core::trim_view(rest.substr(end), core::xml_whitespace);
        }
        double sum{};
        for (const double value : values) sum += value;
        if (values.size() != count || sum > 1.0001) return false;
        out = std::move(values);
        return true;
    };
    if (!columns("Strip_Columns", 2, layout.strip_columns)) return fail("Strip_Columns needs 2 shares above 0 that add up to at most 1");
    if (!columns("Panel_Columns", 5, layout.panel_columns)) return fail("Panel_Columns needs 5 shares above 0 that add up to at most 1");
    if (const auto* strip = child(root, "Strip"))
        if (!parse_candidates(*strip, layout.strip)) return fail("a Strip Candidate needs an Anchor, a known Side and a two-number Offset");
    if (const auto* panel = child(root, "Panel"))
        if (!parse_candidates(*panel, layout.panel)) return fail("a Panel Candidate needs an Anchor, a known Side and a two-number Offset");
    if (const auto* galaxy = child(root, "Galaxy"))
        if (!parse_candidates(*galaxy, layout.galaxy)) return fail("a Galaxy Candidate needs an Anchor, a known Side and a two-number Offset");
    result.value = std::move(layout);
    return result;
}

std::optional<Placement> place_list(const std::span<const Candidate> candidates, const PlacementInputs& inputs,
    const double width, const double height, const double scale) {
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& candidate = candidates[index];
        Box anchor{0, 0, inputs.viewport_width, inputs.viewport_height};
        if (candidate.anchor != "viewport") {
            if (index >= inputs.anchors.size() || !inputs.anchors[index]) continue;
            anchor = *inputs.anchors[index];
        }
        const double right = anchor.x + anchor.width - width, bottom = anchor.y + anchor.height - height;
        const auto& side = candidate.side;
        double x{}, y{};
        if (side == "left") { x = anchor.x - width; y = anchor.y; }
        else if (side == "right") { x = anchor.x + anchor.width; y = anchor.y; }
        else if (side == "above") { x = right; y = anchor.y - height; }
        else if (side == "below") { x = right; y = anchor.y + anchor.height; }
        else if (side == "inside_top_left") { x = anchor.x; y = anchor.y; }
        else if (side == "inside_top_right") { x = right; y = anchor.y; }
        else if (side == "inside_bottom_left") { x = anchor.x; y = bottom; }
        else { x = right; y = bottom; }
        x += candidate.x * scale;
        y += candidate.y * scale;
        if (x < 0 || y < 0 || x + width > inputs.viewport_width || y + height > inputs.viewport_height) continue;
        return Placement{x, y, index};
    }
    return std::nullopt;
}

std::string cut_rows_warning(const std::size_t lines, const std::size_t max_rows) {
    if (lines <= max_rows) return {};
    return "The Players list draws " + std::to_string(max_rows) + " of " + std::to_string(lines) + " rows: "
        + std::to_string(lines - max_rows) + " left out by Galaxy_Max_Rows";
}

Loaded load_layout(const vfs::Vfs& files) {
    Loaded result;
    auto candidates = files.candidates(layout_path);
    if (!candidates) return result;
    // The candidates run from the highest layer down; one file per layer, applied lowest first.
    std::vector<vfs::AssetRecord> layers;
    for (const auto& candidate : candidates.value()) {
        if (std::none_of(layers.begin(), layers.end(), [&](const auto& row) { return row.layer_id == candidate.layer_id; }))
            layers.push_back(candidate);
    }
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        const auto document = data::load_document(files, *it);
        auto parsed = document ? parse_layout(document.value()) : Parsed{std::nullopt, "the file is not readable XML"};
        if (parsed.value) {
            result.value = std::move(parsed.value);
        } else {
            result.invalid = true;
            if (result.first_error.empty()) result.first_error = it->canonical_path + ": " + parsed.error;
        }
    }
    return result;
}

std::vector<Row> build_rows(const Input& input) {
    const auto find_player = [&](const sim::tactical::PlayerId id) -> const sim::tactical::SnapshotPlayer* {
        for (const auto& player : input.players) if (player.player_id == id) return &player;
        return nullptr;
    };
    const auto* local_player = find_player(input.local);
    std::vector<Row> rows;
    rows.reserve(input.seats.size());
    for (std::size_t index = 0; index < input.seats.size(); ++index) {
        const auto& seat = input.seats[index];
        Row row;
        row.player = seat.player;
        row.name = seat.name; // empty when the room gave none: the HUD words it with the project text key
        row.faction = seat.faction;
        row.local = seat.local;
        row.spectator = seat.spectator;
        row.link = seat.departed ? Link::departed : Link::connected;
        // An unknown ping stays unknown, and a departed seat has no live link to measure.
        if (!seat.departed && !seat.local) row.ping_ms = seat.rtt_ms;
        if (!seat.spectator) {
            if (const auto* player = find_player(seat.player)) {
                row.team = player->team_id;
                row.has_team = !player->neutral;
            } else if (seat.team != 0) {
                row.team = seat.team;
                row.has_team = true;
            }
            row.ally = seat.local || (local_player != nullptr && sim::tactical::players_allied(input.players, input.local, seat.player));
            row.eliminated = std::binary_search(input.eliminated.begin(), input.eliminated.end(), seat.player);
            if (input.show_allied_credits && row.ally)
                for (const auto& ledger : input.economy)
                    if (ledger.player == seat.player) row.credits = ledger.credits.trunc_to_integer();
        }
        rows.push_back(std::move(row));
    }
    std::optional<sim::tactical::TeamId> local_team;
    if (local_player != nullptr) local_team = local_player->team_id;
    const auto group = [&](const Row& row) -> std::uint64_t {
        if (row.spectator) return std::uint64_t{1} << 40U;
        if (!row.has_team) return (std::uint64_t{1} << 39U);
        if (local_team && row.team == *local_team) return 0;
        return 1U + static_cast<std::uint64_t>(row.team);
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const Row& left, const Row& right) {
        if (group(left) != group(right)) return group(left) < group(right);
        if (left.local != right.local) return left.local;
        return left.player < right.player;
    });
    return rows;
}

std::vector<Row> limit_rows(std::vector<Row> rows, const std::size_t max_rows) {
    if (rows.size() > max_rows) rows.resize(max_rows);
    return rows;
}

std::string fit_text(const std::string_view text, const double width, const TextMeasure& measure) {
    if (measure.width(text) <= width) return std::string(text);
    // Character boundaries: a UTF-8 continuation byte is 10xxxxxx.
    std::vector<std::size_t> ends;
    for (std::size_t i = 0; i < text.size(); ++i)
        if (i + 1 == text.size() || (static_cast<unsigned char>(text[i + 1]) & 0xC0U) != 0x80U) ends.push_back(i + 1);
    for (const std::string_view tail : {std::string_view("..."), std::string_view()}) {
        for (std::size_t n = ends.size(); n-- > 0;) {
            const std::string candidate = std::string(text.substr(0, ends[n])) + std::string(tail);
            if (measure.width(candidate) <= width) return candidate;
        }
    }
    return {};
}

std::vector<sim::tactical::PlayerId> eliminated_players(const sim::tactical::TacticalSnapshot& snapshot) {
    std::vector<sim::tactical::PlayerId> result;
    const auto instances = snapshot.instances();
    if (instances.empty()) return result;
    for (const auto& player : snapshot.players()) {
        if (player.neutral) continue;
        const bool standing = std::any_of(instances.begin(), instances.end(),
            [&](const auto& instance) { return instance.owner == player.player_id; });
        const auto quits = snapshot.quits();
        const bool quit = std::any_of(quits.begin(), quits.end(), [&](const auto& row) { return row.player == player.player_id; });
        if (!standing || quit) result.push_back(player.player_id);
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace eawr::presentation::ui::mp_roster
