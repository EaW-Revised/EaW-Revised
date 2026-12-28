#pragma once

#include "eawr/data/xml.hpp"
#include "eawr/sim/galactic/snapshot.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::vfs { class Vfs; }

// #6680: the planet income breakdown tooltip of the galactic command bar (docs/ui/income-breakdown.md, GIB-01..07).
// `Data/XML/RevisedIncomeBreakdown.xml` in the Revised layer defines its rows, labels and number format; a mod
// replaces it whole by shipping the file higher in the load order (the GBT-11 layer rule). Engine-free: parse a
// document, pick the winning layer, and format the published rows. Nothing here reads game objects or the session.
namespace eawr::presentation::ui::income_breakdown {

inline constexpr std::string_view path = "Data/XML/RevisedIncomeBreakdown.xml";

// #9399: what the retail income panels print for an income source whose text key is absent or unresolved.
inline constexpr std::string_view missing_text = "[MISSING]";

using Kind = sim::galactic::PlanetIncomeForecast::Line::Kind;

// GIB-05: `Line Source="..."` names, one per published row kind.
[[nodiscard]] std::optional<Kind> source_kind(std::string_view name) noexcept;
[[nodiscard]] std::string_view source_name(Kind kind) noexcept;

struct LineLabel final {
    Kind kind{};
    std::string text_key;
    friend bool operator==(const LineLabel&, const LineLabel&) = default;
};

struct ObjectLabel final {
    std::string type;      // object type name, case-insensitive
    std::string text_key;
    friend bool operator==(const ObjectLabel&, const ObjectLabel&) = default;
};

// GIB-05. An omitted element takes the built-in default named here.
struct Definition final {
    bool enabled{true};
    std::string header;                  // empty: the income readout's own authored Tooltip_Text
    std::vector<LineLabel> lines;        // document order is row order; a kind not listed counts in the Other row (GIB-06)
    std::string total{"TEXT_EAWR_INCOME_TOTAL"};
    std::string multiplier{"TEXT_EAWR_INCOME_MULTIPLIER"};
    std::string siphon{"TEXT_EAWR_INCOME_SIPHON"};
    std::string corruption{"TEXT_EAWR_INCOME_CORRUPTION"};   // #9399: the faction panel's corruption row
    std::string adjustment{"TEXT_EAWR_INCOME_ADJUSTMENT"};   // #9399: the faction panel's credit multiplier / cap row
    std::vector<ObjectLabel> object_labels;
    bool hide_zero_rows{true};
    bool merge_same_type{true};
    std::uint32_t decimals{0};
    friend bool operator==(const Definition&, const Definition&) = default;
};

// The shipped default rows, in order (also the rows of a file that lists no Line).
[[nodiscard]] std::vector<LineLabel> default_lines();

struct Parsed final {
    std::optional<Definition> value;
    std::string error;  // the first reason the document was rejected
};
[[nodiscard]] Parsed parse(const data::XmlDocument& document);

struct Loaded final {
    std::optional<Definition> value;
    bool invalid{};     // some layer's file was rejected: report one diagnostic
    std::string first_error;
};
// GIB-05: layers lowest first; a valid file replaces what is below it whole, an invalid one is skipped.
[[nodiscard]] Loaded load(const vfs::Vfs& files);

struct Row final {
    std::string label;
    std::string amount;
    bool faction_colour{};
    friend bool operator==(const Row&, const Row&) = default;
};

struct Tooltip final {
    std::string header;
    std::vector<Row> rows;     // the planet's income rows (GIB-06)
    Row total;
    std::vector<Row> footer;   // view-player facts outside the planet sum (GIB-07)
    friend bool operator==(const Tooltip&, const Tooltip&) = default;
};

// The block position that asks for the object's own Text_ID. A gambling row always takes it (WGEP-178): the gambling ability has
// no source text of its own, whatever the object's income blocks author.
inline constexpr std::uint32_t own_text = 0xFFFFFFFFU;

// The caller's text database and object names.
class Labels {
public:
    virtual ~Labels() = default;
    // The text of a text key; empty when the key is unknown.
    [[nodiscard]] virtual std::string text(std::string_view key) const = 0;
    // An income object's type name and display name; nullopt when the type is unknown.
    [[nodiscard]] virtual std::optional<std::pair<std::string, std::string>> object(sim::galactic::TypeId type) const = 0;
    // The source's authored text key, for grouping even when different keys translate to the same words.
    [[nodiscard]] virtual std::string object_key(sim::galactic::TypeId) const { return {}; }
    // WGEP-168: the same for one of the object's income blocks (its authored position); a caller without per-block texts
    // keeps the object-level answer.
    [[nodiscard]] virtual std::optional<std::pair<std::string, std::string>> object(sim::galactic::TypeId type, std::uint32_t) const {
        return object(type);
    }
    [[nodiscard]] virtual std::string object_key(sim::galactic::TypeId type, std::uint32_t) const { return object_key(type); }
};

struct Inputs final {
    const sim::galactic::PlanetIncomeForecast* planet{};
    std::optional<sim::math::Fixed> credit_multiplier;  // only for the view player's own planet
    const Labels* labels{};
    std::string fallback_header;
    // #9399: the faction-wide panel adds rows of the same label together (the planet panel lists every row).
    bool sum_same_label{};
    // Income hover panels preserve the published row order, not the definition's category order.
    bool preserve_row_order{};
    struct RetailExtras {
        bool benefits_from_corruption{};
        sim::math::Fixed piracy{}, siphon_income{}, siphon_expense{};
    };
    std::optional<RetailExtras> retail_extras;
    // #9399: the faction-wide panel's applied income. `corruption` is what the corruption rules add to the planets' own
    // rows (EconomyForecast::corruption); `applied` is the credits the economy pays per month after the positive
    // multiplier and the credit cap (EconomyForecast::adjusted_payment, else the gross total). The total row shows
    // `applied`; the rows then explain the planets, the corruption row and an adjustment row for the rest.
    std::optional<sim::math::Fixed> corruption;
    std::optional<sim::math::Fixed> applied;
    // WGUI-191: what an active smuggler siphon takes from the planet (planet panel). Set: the smuggler row is listed
    // before the total, the total is the income after it, and no siphon footer is added.
    std::optional<sim::math::Fixed> siphon_loss;
};

// WGUI-192: the rows under the header of a planet whose income breakdown the player does not know: the player's own
// corruption share and, for a faction that benefits from corruption, the planet's piracy income. Zero rows are left out.
[[nodiscard]] std::vector<Row> unpermitted_rows(const Labels& labels, std::optional<sim::math::Fixed> corruption_cut,
    std::optional<sim::math::Fixed> piracy);

// #9399: the view player's planets as one: every published row kept in planet order, the totals added. Only the planets
// `owned` lists (the economy pays a player's own planets; a planet known through intelligence is not income); a null
// `owned` admits every row. Nullopt when no admitted planet publishes a breakdown or an addition overflows.
[[nodiscard]] std::optional<sim::galactic::PlanetIncomeForecast> aggregate_planets(
    std::span<const sim::galactic::PlanetIncomeForecast> planets,
    const std::vector<sim::galactic::PlanetId>* owned = nullptr);

// The planets that carry an income ability themselves, by the type of their rows. A planet's type is not in the roster of
// buildable types, so the caller names such a row by its planet.
[[nodiscard]] std::map<sim::galactic::TypeId, sim::galactic::PlanetId> planet_source_types(
    std::span<const sim::galactic::PlanetIncomeForecast> planets);

// GIB-06/07: nullopt when the definition is disabled or the planet has no published breakdown.
[[nodiscard]] std::optional<Tooltip> build_tooltip(const Definition& definition, const Inputs& inputs);
// The tooltip as plain multi-line text: header, one `label: amount` line per row, total, then the footer.
[[nodiscard]] std::string tooltip_text(const Tooltip& tooltip);
// GIB-06: a signed amount with the definition's decimals (`+12`, `-3.5`, `0`).
[[nodiscard]] std::string format_amount(sim::math::Fixed value, std::uint32_t decimals, bool sign);

} // namespace eawr::presentation::ui::income_breakdown
