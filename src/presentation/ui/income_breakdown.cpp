#include "eawr/presentation/ui/income_breakdown.hpp"

#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <system_error>

namespace eawr::presentation::ui::income_breakdown {
namespace {

using data::XmlNode;
using sim::math::Fixed;

constexpr std::array<std::pair<Kind, std::string_view>, 9> kinds{{
    {Kind::base, "Base"}, {Kind::black_market, "Black_Market"}, {Kind::source, "Object"}, {Kind::gambling, "Gambling"},
    {Kind::alignment, "Alignment"}, {Kind::political, "Political"}, {Kind::trade, "Trade"}, {Kind::other, "Other"},
    {Kind::blocked, "Blocked"}}};

constexpr std::array<std::pair<Kind, std::string_view>, 9> default_keys{{
    {Kind::base, "TEXT_EAWR_INCOME_BASE"}, {Kind::black_market, "TEXT_EAWR_INCOME_BLACK_MARKET"},
    {Kind::source, "TEXT_EAWR_INCOME_OBJECT"}, {Kind::gambling, "TEXT_EAWR_INCOME_GAMBLING"},
    {Kind::alignment, "TEXT_EAWR_INCOME_ALIGNMENT"}, {Kind::political, "TEXT_EAWR_INCOME_POLITICAL"},
    {Kind::trade, "TEXT_EAWR_INCOME_TRADE"}, {Kind::other, "TEXT_EAWR_INCOME_OTHER"},
    {Kind::blocked, "TEXT_EAWR_INCOME_BLOCKED"}}};

constexpr std::uint32_t max_decimals = 3;

std::string text_of(const XmlNode& node) { return core::trim(node.raw_text, core::xml_whitespace); }

std::string attribute_of(const XmlNode& node, const std::string_view name) {
    for (const auto& attribute : node.attributes)
        if (core::iequals(attribute.name, name)) return core::trim(attribute.value, core::xml_whitespace);
    return {};
}

std::optional<bool> parse_flag(const std::string_view text) noexcept {
    const auto value = core::trim_view(text, core::xml_whitespace);
    if (core::iequals(value, "yes") || core::iequals(value, "true") || value == "1") return true;
    if (core::iequals(value, "no") || core::iequals(value, "false") || value == "0") return false;
    return std::nullopt;
}

bool is_key(const std::string_view key) noexcept {
    return !key.empty() && std::none_of(key.begin(), key.end(), [](const char value) {
        return core::xml_whitespace.find(value) != std::string_view::npos;
    });
}

std::string_view default_key(const Kind kind) noexcept {
    for (const auto& [row, key] : default_keys) if (row == kind) return key;
    return {};
}

// GIB-06: the income of the kinds the definition does not list goes to the Other row, so the rows keep adding up to the
// planet's income (GIB-02). Nothing to fold: the published lines, unchanged.
std::vector<sim::galactic::PlanetIncomeForecast::Line> listed_lines(const Definition& definition,
    const std::vector<sim::galactic::PlanetIncomeForecast::Line>& published) {
    const auto listed = [&](const Kind kind) {
        return kind == Kind::other || kind == Kind::blocked
            || std::any_of(definition.lines.begin(), definition.lines.end(), [&](const auto& row) { return row.kind == kind; });
    };
    std::vector<sim::galactic::PlanetIncomeForecast::Line> lines;
    for (const auto& line : published) if (listed(line.kind)) lines.push_back(line);
    for (const auto& line : published) {
        if (listed(line.kind) || line.income.raw() == 0) continue;
        const auto other = std::find_if(lines.begin(), lines.end(), [](const auto& row) { return row.kind == Kind::other; });
        Fixed sum;
        if (other != lines.end() && sim::math::try_add(other->income, line.income, sum)) other->income = sum;
        else lines.push_back({Kind::other, 0, line.income});
    }
    return lines;
}

// `%s` in a label takes the object's display name.
std::string substitute(std::string label, const std::string_view name) {
    if (const auto at = label.find("%s"); at != std::string::npos) label.replace(at, 2, name);
    return label;
}

} // namespace

std::optional<Kind> source_kind(const std::string_view name) noexcept {
    for (const auto& [kind, spelled] : kinds) if (core::iequals(spelled, name)) return kind;
    return std::nullopt;
}

std::string_view source_name(const Kind kind) noexcept {
    for (const auto& [row, spelled] : kinds) if (row == kind) return spelled;
    return {};
}

std::vector<LineLabel> default_lines() {
    std::vector<LineLabel> out;
    for (const auto& [kind, key] : default_keys) out.push_back({kind, std::string(key)});
    return out;
}

Parsed parse(const data::XmlDocument& document) {
    Parsed result;
    const auto fail = [&](std::string message) {
        result.value.reset();
        result.error = std::move(message);
        return result;
    };
    if (!core::iequals(document.root.name, "Revised_Income_Breakdown"))
        return fail("the root element is not Revised_Income_Breakdown");
    Definition definition;
    bool listed = false;
    for (const auto& node : document.root.children) {
        const auto& tag = node.name;
        if (core::iequals(tag, "Enabled") || core::iequals(tag, "Hide_Zero_Rows") || core::iequals(tag, "Merge_Same_Type")) {
            const auto flag = parse_flag(text_of(node));
            if (!flag) return fail(tag + " is not a boolean");
            (core::iequals(tag, "Enabled") ? definition.enabled
                : core::iequals(tag, "Hide_Zero_Rows") ? definition.hide_zero_rows : definition.merge_same_type) = *flag;
        } else if (core::iequals(tag, "Header") || core::iequals(tag, "Total") || core::iequals(tag, "Multiplier")
            || core::iequals(tag, "Siphon") || core::iequals(tag, "Corruption") || core::iequals(tag, "Adjustment")) {
            auto key = text_of(node);
            if (!is_key(key)) return fail(tag + " needs one text key");
            (core::iequals(tag, "Header") ? definition.header : core::iequals(tag, "Total") ? definition.total
                : core::iequals(tag, "Multiplier") ? definition.multiplier : core::iequals(tag, "Siphon") ? definition.siphon
                : core::iequals(tag, "Corruption") ? definition.corruption : definition.adjustment) = std::move(key);
        } else if (core::iequals(tag, "Decimals")) {
            const auto value = core::trim_view(node.raw_text, core::xml_whitespace);
            std::uint32_t parsed{};
            const auto read = eawr::core::from_chars(value.data(), value.data() + value.size(), parsed);
            if (value.empty() || read.ec != std::errc{} || read.ptr != value.data() + value.size() || parsed > max_decimals)
                return fail("Decimals is not a whole number from 0 to 3");
            definition.decimals = parsed;
        } else if (core::iequals(tag, "Line")) {
            const auto kind = source_kind(attribute_of(node, "Source"));
            if (!kind) return fail("Line/@Source is not a known source");
            auto key = text_of(node);
            if (!is_key(key)) return fail("Line needs one text key");
            if (!listed) definition.lines.clear();
            listed = true;
            if (std::any_of(definition.lines.begin(), definition.lines.end(), [&](const auto& row) { return row.kind == *kind; }))
                return fail("Line/@Source repeats " + std::string(source_name(*kind)));
            definition.lines.push_back({*kind, std::move(key)});
        } else if (core::iequals(tag, "Object_Label")) {
            auto name = attribute_of(node, "Name");
            auto key = text_of(node);
            if (name.empty() || !is_key(key)) return fail("Object_Label needs a Name and one text key");
            if (std::any_of(definition.object_labels.begin(), definition.object_labels.end(),
                    [&](const auto& row) { return core::iequals(row.type, name); }))
                return fail("Object_Label repeats " + name);
            definition.object_labels.push_back({std::move(name), std::move(key)});
        } else {
            return fail("unknown element " + tag);
        }
    }
    if (!listed) definition.lines = default_lines();
    result.value = std::move(definition);
    return result;
}

Loaded load(const vfs::Vfs& files) {
    Loaded result;
    auto candidates = files.candidates(path);
    if (!candidates) return result;
    // The candidates run from the highest layer down; one file per layer, applied lowest first.
    std::vector<vfs::AssetRecord> layers;
    for (const auto& candidate : candidates.value())
        if (std::none_of(layers.begin(), layers.end(), [&](const auto& row) { return row.layer_id == candidate.layer_id; }))
            layers.push_back(candidate);
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        const auto document = data::load_document(files, *it);
        auto parsed = document ? parse(document.value()) : Parsed{std::nullopt, "the file is not readable XML"};
        if (parsed.value) result.value = std::move(parsed.value);
        else {
            result.invalid = true;
            if (result.first_error.empty()) result.first_error = it->canonical_path + ": " + parsed.error;
        }
    }
    return result;
}

std::string format_amount(const Fixed value, const std::uint32_t decimals, const bool sign) {
    // Round half away from zero at the requested decimals, in exact integer arithmetic.
    std::uint64_t power = 1;
    for (std::uint32_t i = 0; i < std::min(decimals, max_decimals); ++i) power *= 10;
    const bool negative = value.raw() < 0;
    const auto magnitude = negative ? static_cast<std::uint64_t>(0) - static_cast<std::uint64_t>(value.raw())
                                    : static_cast<std::uint64_t>(value.raw());
    const auto scale = static_cast<std::uint64_t>(Fixed::scale);
    const auto whole = magnitude / scale;
    const auto fraction = magnitude % scale;
    // Overflow-safe: fraction * power < 2^24 * 1000.
    const auto scaled_fraction = (fraction * power * 2 + scale) / (scale * 2);
    auto units = whole * power + scaled_fraction;
    std::string digits = std::to_string(units / power);
    if (decimals) {
        auto rest = std::to_string(units % power);
        rest.insert(rest.begin(), static_cast<std::size_t>(std::min(decimals, max_decimals)) - rest.size(), '0');
        digits += "." + rest;
    }
    if (units == 0) return digits;
    if (negative) return "-" + digits;
    return sign ? "+" + digits : digits;
}

std::map<sim::galactic::TypeId, sim::galactic::PlanetId> planet_source_types(
    const std::span<const sim::galactic::PlanetIncomeForecast> planets) {
    std::map<sim::galactic::TypeId, sim::galactic::PlanetId> types;
    for (const auto& planet : planets) if (planet.breakdown) for (const auto& line : *planet.breakdown)
        if ((line.kind == Kind::source || line.kind == Kind::gambling) && line.source == planet.planet)
            types.try_emplace(line.source_type, planet.planet);
    return types;
}

std::vector<Row> unpermitted_rows(const Labels& labels, const std::optional<Fixed> corruption_cut, const std::optional<Fixed> piracy) {
    std::vector<Row> rows;
    const auto add = [&](const std::string_view key, const std::optional<Fixed> value, const std::string_view suffix) {
        if (!value || value->raw() <= 0) return;
        const auto text = labels.text(key);
        rows.push_back({(text.empty() ? std::string(key) : text) + std::string(suffix), format_amount(*value, 0, true), true});
    };
    add("TEXT_ENCYCLOPEDIA_PLANET_CORRUPTION_INCOME", corruption_cut, {});
    add("TEXT_INCOME_PIRACY", piracy, ":");
    return rows;
}

std::optional<Tooltip> build_tooltip(const Definition& definition, const Inputs& inputs) {
    if (!definition.enabled || !inputs.planet || !inputs.planet->breakdown) return std::nullopt;
    const auto lines = listed_lines(definition, *inputs.planet->breakdown);
    const auto label = [&](const std::string_view key) {
        auto value = inputs.labels ? inputs.labels->text(key) : std::string{};
        return value.empty() ? std::string(key) : value;
    };
    const auto kind_key = [&](const Kind kind) -> std::optional<std::string_view> {
        for (const auto& row : definition.lines) if (row.kind == kind) return std::string_view(row.text_key);
        // GIB-06: rows the named mechanisms do not explain, and a blocked planet, always show.
        if (kind == Kind::other || kind == Kind::blocked) return default_key(kind);
        return std::nullopt;
    };
    Tooltip out;
    out.header = definition.header.empty() ? inputs.fallback_header : label(definition.header);
    if (inputs.preserve_row_order) {
        struct Merged { std::string caption, group; Fixed income; };
        std::vector<Merged> merged;
        for (const auto& line : lines) {
            // The forecast contains zero-valued synthetic mechanisms even when no modifier exists.
            if (line.income.raw() == 0) continue;
            const auto key = kind_key(line.kind);
            if (!key) continue;
            const bool per_object = line.kind == Kind::source || line.kind == Kind::gambling;
            std::string caption = label(*key);
            std::string group(*key);
            if (per_object) {
                const auto block = line.kind == Kind::gambling ? own_text : line.ability;
                const auto object = inputs.labels ? inputs.labels->object(line.source_type, block)
                                                  : std::optional<std::pair<std::string, std::string>>{};
                std::string name = object ? object->second : std::string{};
                group = inputs.labels ? inputs.labels->object_key(line.source_type, block) : std::string{};
                if (object) {
                    const auto custom = std::find_if(definition.object_labels.begin(), definition.object_labels.end(),
                        [&](const auto& item) { return core::iequals(item.type, object->first); });
                    if (custom != definition.object_labels.end()) { name = label(custom->text_key); group = custom->text_key; }
                }
                if (name.empty()) name = object ? object->first : "#" + std::to_string(line.source_type);
                if (group.empty()) group = object ? object->first : "#" + std::to_string(line.source_type);
                caption = substitute(caption, name);
            }
            auto at = inputs.sum_same_label
                ? std::find_if(merged.begin(), merged.end(), [&](const auto& row) { return core::iequals(row.group, group); })
                : merged.end();
            Fixed sum;
            if (at == merged.end() || !sim::math::try_add(at->income, line.income, sum))
                merged.push_back({std::move(caption), std::move(group), line.income});
            else at->income = sum;
        }
        for (auto& row : merged) {
            if (!inputs.sum_same_label && row.income.raw() == 0) continue;
            const auto amount = inputs.sum_same_label && row.income.raw() == 0
                ? "+" + format_amount(row.income, definition.decimals, false)
                : format_amount(row.income, definition.decimals, true);
            out.rows.push_back({std::move(row.caption), amount});
        }
    } else {
    // Rows keep the definition's order; per-object rows keep the summing order within their kind.
    std::vector<Kind> order;
    for (const auto& row : definition.lines) order.push_back(row.kind);
    for (const auto forced : {Kind::other, Kind::blocked})
        if (std::find(order.begin(), order.end(), forced) == order.end()) order.push_back(forced);
    for (const auto kind : order) {
        const auto key = kind_key(kind);
        if (!key) continue;
        const bool per_object = kind == Kind::source || kind == Kind::gambling;
        const auto caption_of = [&](const sim::galactic::TypeId type, const std::uint32_t ability) {
            if (!per_object) return label(*key);
            const auto object = inputs.labels ? inputs.labels->object(type, ability)
                                              : std::optional<std::pair<std::string, std::string>>{};
            std::string name = object ? object->second : std::string{};
            if (object) {
                const auto custom = std::find_if(definition.object_labels.begin(), definition.object_labels.end(),
                    [&](const auto& item) { return core::iequals(item.type, object->first); });
                if (custom != definition.object_labels.end()) name = label(custom->text_key);
            }
            if (name.empty()) name = object ? object->first : "#" + std::to_string(type);
            return substitute(label(*key), name);
        };
        // GIB-06: Merge_Same_Type folds objects shown under the same label (mods often give variants one name).
        struct Merged { std::string caption; Fixed income; std::size_t count{}; };
        std::vector<Merged> merged;
        for (const auto& line : lines) {
            if (line.kind != kind) continue;
            auto caption = caption_of(line.source_type, kind == Kind::gambling ? own_text : line.ability);
            auto at = (per_object && definition.merge_same_type) || inputs.sum_same_label
                ? std::find_if(merged.begin(), merged.end(), [&](const auto& row) { return row.caption == caption; })
                : merged.end();
            Fixed sum;
            if (at == merged.end() || !sim::math::try_add(at->income, line.income, sum)) {
                merged.push_back({std::move(caption), line.income, 1});
                continue;
            }
            at->income = sum; ++at->count;
        }
        for (auto& row : merged) {
            if (definition.hide_zero_rows && row.income.raw() == 0 && kind != Kind::blocked) continue;
            if (row.count > 1 && !inputs.sum_same_label) row.caption += " x" + std::to_string(row.count);
            out.rows.push_back({std::move(row.caption), format_amount(row.income, definition.decimals, true)});
        }
    }
    }
    // The faction panel's total is what the economy pays; the planets' rows, the corruption row and the adjustment row
    // (the positive multiplier and the credit cap) add up to it.
    Fixed explained = inputs.planet->actual.value_or(Fixed{});
    if (inputs.corruption && inputs.retail_extras) {
        const auto& extras = *inputs.retail_extras;
        Fixed corruption, remaining, expense;
        const auto piracy = extras.benefits_from_corruption ? extras.piracy : Fixed{};
        if (sim::math::try_subtract(*inputs.corruption, piracy, remaining)
            && sim::math::try_subtract(remaining, extras.siphon_income, remaining)
            && sim::math::try_add(remaining, extras.siphon_expense, corruption)
            && sim::math::try_subtract(Fixed{}, extras.siphon_expense, expense)) {
            if (expense.raw()) out.rows.push_back({label("TEXT_INCOME_SMUGGLER"), format_amount(expense, definition.decimals, true)});
            if (extras.siphon_income.raw()) out.rows.push_back({label("TEXT_ECONOMY_SMUGGLING"), format_amount(extras.siphon_income, definition.decimals, true)});
            if (extras.benefits_from_corruption)
                out.rows.push_back({label("TEXT_ENCYCLOPEDIA_PLANET_CORRUPTION_INCOME"), corruption.raw() == 0
                    ? "+" + format_amount(corruption, definition.decimals, false) : format_amount(corruption, definition.decimals, true), true});
            else if (corruption.raw())
                out.rows.push_back({label(definition.adjustment), format_amount(corruption, definition.decimals, true)});
            if (piracy.raw() > 0)
                out.rows.push_back({label("TEXT_INCOME_PIRACY") + ":", format_amount(piracy, definition.decimals, true), true});
            if (!sim::math::try_add(explained, *inputs.corruption, explained)) return std::nullopt;
        }
    } else if (inputs.corruption && inputs.corruption->raw() != 0 && sim::math::try_add(explained, *inputs.corruption, explained))
        out.rows.push_back({label(definition.corruption), format_amount(*inputs.corruption, definition.decimals, true)});
    Fixed total = explained;
    if (inputs.applied) {
        total = *inputs.applied;
        Fixed rest;
        if (total.raw() != explained.raw() && sim::math::try_subtract(total, explained, rest))
            out.rows.push_back({label(definition.adjustment), format_amount(rest, definition.decimals, true)});
    }
    if (inputs.siphon_loss) {
        Fixed rest, loss;
        if (!sim::math::try_subtract(total, *inputs.siphon_loss, rest) || !sim::math::try_subtract(Fixed{}, *inputs.siphon_loss, loss))
            return std::nullopt;
        total = rest;
        out.rows.push_back({label("TEXT_INCOME_SMUGGLER"), format_amount(loss, definition.decimals, true)});
    }
    out.total = {label(definition.total), format_amount(total, definition.decimals, !inputs.preserve_row_order || inputs.sum_same_label)};
    // GIB-07: the view player's multiplier applies to the faction's positive net, not to this planet alone.
    if (inputs.credit_multiplier && inputs.credit_multiplier->raw() != Fixed::scale)
        out.footer.push_back({label(definition.multiplier), "x" + format_amount(*inputs.credit_multiplier, 2, false)});
    if (!inputs.siphon_loss && inputs.planet->siphoned && inputs.planet->siphoned->raw())
        out.footer.push_back({label(definition.siphon), format_amount(*inputs.planet->siphoned, definition.decimals, false)});
    return out;
}

std::optional<sim::galactic::PlanetIncomeForecast> aggregate_planets(
    const std::span<const sim::galactic::PlanetIncomeForecast> planets,
    const std::vector<sim::galactic::PlanetId>* owned) {
    sim::galactic::PlanetIncomeForecast sum;
    sum.breakdown.emplace();
    Fixed total;
    bool any = false;
    for (const auto& planet : planets) {
        if (!planet.breakdown || (owned && std::find(owned->begin(), owned->end(), planet.planet) == owned->end())) continue;
        any = true;
        sum.breakdown->insert(sum.breakdown->end(), planet.breakdown->begin(), planet.breakdown->end());
        if (!sim::math::try_add(total, planet.actual.value_or(Fixed{}), total)) return std::nullopt;
    }
    if (!any) return std::nullopt;
    sum.actual = total;
    return sum;
}

std::string tooltip_text(const Tooltip& tooltip) {
    std::string out = tooltip.header;
    const auto line = [&](const Row& row) {
        if (!out.empty()) out += '\n';
        out += row.label + ": " + row.amount;
    };
    for (const auto& row : tooltip.rows) line(row);
    line(tooltip.total);
    for (const auto& row : tooltip.footer) line(row);
    return out;
}

} // namespace eawr::presentation::ui::income_breakdown
