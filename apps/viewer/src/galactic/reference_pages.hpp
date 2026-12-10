#pragma once

#include "advisor_hints.hpp"
#include "planet_hud.hpp"

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

namespace eawr::viewer::galactic {
enum class ReferenceTab { log, history, tree, summary };
enum class HistoryMetric { economy, military, planets };
enum class SummaryKind { production, economy, fleets };
enum class SummarySort { name, fronts, upgrades, capacity, total, basic, trade, mining };
struct ReferenceIcon {
    std::string icon, name, description;
    std::uint64_t type{}, count{1};
};
struct HistorySample {
    std::uint64_t frame{}, planets{}, technology{};
    double economy{}, military{};
};
struct HistoryFaction {
    std::uint32_t player{};
    std::string name;
    Rgb colour;
    std::vector<HistorySample> samples;
};
struct HistoryFacts {
    std::vector<HistoryFaction> factions;
    std::uint64_t fiscal_frames{}, planetary_objects{};
    std::uint32_t local_player{};
    bool multiplayer{};
    std::optional<sim::galactic::HistorySnapshot> published;
};
struct ChartLine { std::string name; Rgb colour; std::vector<std::array<double, 2>> points; };
struct HistoryView {
    bool available{};
    double maximum{1};
    std::uint64_t end_cycle{}, middle_cycle{};
    std::vector<ChartLine> lines;
};
[[nodiscard]] HistoryView history_view(const HistoryFacts&, HistoryMetric);
[[nodiscard]] std::optional<HistoryFacts> published_history(const sim::galactic::GalacticSnapshot&,
    const GalaxySnapshotStub&);
void resolve_history_colours(HistoryFacts&, const std::function<std::optional<Rgb>(std::uint32_t)>&);
// WGUI-187: preserve published metadata unless a local player and the option or tutorial enable resolution.
inline void apply_history_colours(std::optional<HistoryFacts>& facts, bool has_content, std::uint32_t local_player,
    bool simplified, bool tutorial, const std::function<std::optional<Rgb>(std::uint32_t)>& resolve) {
    if (facts && has_content && local_player && (simplified || tutorial) && resolve)
        resolve_history_colours(*facts, resolve);
}
struct TreeSlot {
    std::string control;
    ReferenceIcon type;
    std::int64_t required_tech{};
    bool affiliated{}, initially_locked{}, unlocked{};
};
struct TreeFacts {
    std::string land_dialog, space_dialog;
    bool combined{};
    std::optional<std::int64_t> technology;
    std::vector<TreeSlot> land, space;
};
// WGP-147/GREF-04: the dialogs a faction's Tech Tree mounts. `authored` is the faction's own dialog name; a name that is
// empty or names no dialog falls back to the Rebel dialog. The Space dialog appends `_SPACE`. A dialog without its own
// Land/Space radio gadgets is a combined diagram: Land and Space share it.
struct TreeDialogChoice { std::string land, space; bool combined{}; };
[[nodiscard]] TreeDialogChoice choose_tree_dialogs(std::string_view authored,
    const std::function<bool(std::string_view)>& exists, const std::function<bool(std::string_view)>& has_domain_switch);
struct TreeViewSlot { std::string control; ReferenceIcon type; bool dimmed{}; };
[[nodiscard]] std::vector<TreeViewSlot> tree_view(const TreeFacts&, bool space);
// GREF-04: the atlas image an authored arrow gadget takes; empty when the id is not an arrow slot.
[[nodiscard]] std::string_view tree_arrow_texture(std::string_view gadget_id);
// source_index: modifiers of one income source object (one per authored block, WGEP-168) share an index, so the page counts facilities, not blocks.
struct MiningModifier { double income{}; bool mining_facility{}; ReferenceIcon source; std::uint32_t source_index{}; };
struct SummaryPlanet {
    std::uint64_t planet{};
    std::string name, icon;
    std::uint32_t owner{};
    bool authorized{};
    std::optional<double> basic, trade, capacity;
    std::optional<std::vector<MiningModifier>> modifiers;
    std::array<std::optional<ProductionItem>, 2> fronts; // space, ground
    std::optional<std::vector<ReferenceIcon>> upgrades;
    // GREF-15: provider has already admitted immediate allied contents.
    // Heroes precede type-key groups; these vectors retain provider order.
    std::optional<std::vector<ReferenceIcon>> ground;
    std::array<std::optional<std::vector<ReferenceIcon>>, 3> orbit;
};
struct EconomyRow {
    std::optional<std::int64_t> basic, trade, mining, total;
    std::size_t mines{};
    ReferenceIcon mine;
};
[[nodiscard]] EconomyRow economy_row(const SummaryPlanet&);
struct FleetRow { std::size_t planet_index{}; bool first{}; std::vector<ReferenceIcon> icons; };
struct SummaryView {
    std::vector<SummaryPlanet> planets;
    std::vector<FleetRow> fleet_rows;
    EconomyRow totals;
    std::optional<double> capacity;
};
struct LegendEntry { ReferenceIcon icon; std::string text; Rgb colour; };
// GREF-19: pair the authored icon, text and RGB lists in authored order; the shortest list wins
// (RGB is three components per entry). Text ids are resolved by the caller through `text`.
[[nodiscard]] std::vector<LegendEntry> legend_entries(const std::vector<std::string>& icons,
    const std::vector<std::string>& text_ids, const std::vector<int>& rgb,
    const std::function<std::string(std::string_view)>& text);
struct ReferenceFacts {
    std::uint32_t local_player{};
    std::optional<HistoryFacts> history;
    TreeFacts tree;
    std::vector<SummaryPlanet> planets;
    std::vector<LegendEntry> legend, weather;
    std::string droid_icon; // WGP-124: the local faction's Helper_Icon_Name
    std::vector<ArchiveEntry> log; // WGP-123: the archive as copied at the page's last activation
    std::optional<std::array<bool, 3>> hints;
};
struct ReferenceType {
    ReferenceIcon icon;
    bool hero{}, hidden{}, container{}, mining_facility{};
    std::int64_t capacity{};
    bool gui_visibility_known{};
};
[[nodiscard]] std::vector<SummaryPlanet> published_summary_planets(
    const sim::galactic::GalacticSnapshot&, std::uint32_t local_player,
    const std::map<ObjectId, PlanetHudFacts>& admitted,
    const std::map<std::uint64_t, ReferenceType>& types,
    const std::map<ObjectId, ReferenceType>& planet_types);
// All inputs are copied presentation facts; absence never becomes a known zero.
class ReferencePagesModel final {
public:
    ReferenceTab tab{ReferenceTab::log};
    HistoryMetric metric{HistoryMetric::economy};
    SummaryKind kind{SummaryKind::production};
    bool visible{}, space{};
    std::size_t offset{};
    SummarySort sort{SummarySort::name};
    bool ascending{true};
    ReferenceFacts facts;
    SummaryView summary;
    void publish(ReferenceFacts);
    void open();
    void choose(ReferenceTab);
    void category(SummaryKind);
    void order(SummarySort);
    void scroll(std::size_t);
    void step(bool forward);
    [[nodiscard]] std::size_t maximum_offset() const;
    [[nodiscard]] std::optional<std::uint64_t> target(std::size_t visible_row, bool locked) const;
private:
    void rebuild();
};
} // namespace eawr::viewer::galactic
