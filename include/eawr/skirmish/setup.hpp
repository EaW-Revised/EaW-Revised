#pragma once

#include "eawr/skirmish/land_flag.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/sim/seat.hpp"

#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace eawr::skirmish {

class SetupMapFactsStore; // setup_facts.hpp

// Presentation-independent setup contract (SC-01, R-SETUP-01). Team numbers
// refer to authored start markers; the displayed number is team + 1.
struct SetupTeam final {
    std::uint32_t team{};
    std::vector<std::string> factions;
    // WSS-54: authored count for the project LAN AI-add preference, never a lobby limit.
    std::optional<std::uint32_t> spawn_capacity{};
};

struct SetupMap final {
    std::string path;
    std::string name;
    std::vector<SetupTeam> teams;
    std::string unavailable;
    std::string preview_path;
    std::vector<std::byte> embedded_preview;
    assets::MapLobbyMetadata metadata;
    // The map's authored display name without the capacity prefix, and the planet its root
    // names (assets::Map::context_name): the battle loading screen's title (BLD-02, BLD-09).
    std::string display_name;
    std::optional<std::string> context_name;
    // #3776 L3: land_setup_maps lists land maps; setup_maps lists space maps.
    sim::tactical::BattleDomain domain{sim::tactical::BattleDomain::space};
    std::vector<std::string> legacy_factions{}; // WSS-19: complete authored faction order.
    // #10946: listed from the map's header alone (a land map of setup_domain_maps). Teams and `unavailable`
    // are not read yet (provisional_land_teams shows teams meanwhile): a SetupMapResolver fills them before the map is played.
    bool pending{};
};

// WSS-10: the map's preview picture, in the order retail prefers: a texture file named after the map, else the map's
// embedded preview. `take_embedded_preview` keeps the latter from a decoded map; `attach_preview_file` asks the view
// for the former (never stored with the entry) and drops the embedded bytes when it finds one.
void take_embedded_preview(SetupMap& entry, const assets::Map& map);
void attach_preview_file(const vfs::Vfs& filesystem, SetupMap& entry);

// Decodes one pending entry in place; an entry that is not pending is left as it is. Caller thread only.
class SetupMapResolver {
public:
    virtual ~SetupMapResolver() = default;
    virtual void resolve(SetupMap&) = 0;
};

// WSS-03/04: ordinary space staging leaves owner/terrain/game type unrestricted.
struct SetupMapQuery final {
    assets::MapKind kind{assets::MapKind::space};
    std::uint32_t minimum_capacity{2};
    std::uint32_t minimum_levels{};
    std::optional<bool> custom{false};
    std::optional<std::uint32_t> owner, terrain;
    bool new_markers_only{};
    std::string game_type;
    // Diagnostic: read every TED whole to check its header, as before the header-prefix read (#5197).
    bool read_whole_headers{};

    friend bool operator==(const SetupMapQuery&, const SetupMapQuery&) = default;
};

// WSS-12/13: one dropdown entry per effective catalog faction whose resolved Is_Playable is true, in
// registry/definition order. The map, the AI and the debug switch play no part; the caption key is the
// faction's Text_ID (empty when it has none). The index is the catalog ordinal the LAN lobby shares.
struct SetupFaction final {
    std::string name;
    std::string text_id;
    std::string preview_icon; // WSS-63: resolved Multiplayer_Map_Preview_Icon atlas name.
    bool neutral{};           // #7842: Is_Neutral; only the drop-down list reads it (setup_factions_for_map).
};
[[nodiscard]] std::vector<SetupFaction> setup_factions(const data::Catalog& catalog);
// What a pending land entry (SetupMap::pending) shows until it is read: its header authors one start per team, and every
// playable faction can take any of them. The read itself decides; setup_options refuses the entry until then.
void provisional_land_teams(SetupMap& entry, std::span<const SetupFaction> factions);
// #7842 (owner-approved deviation from the original's unfiltered WSS-13 list): the factions a skirmish setup offers
// for one map. `factions` is setup_factions() (Is_Playable); a neutral one is dropped here, only from the list: start,
// admission and removal still go by Is_Playable alone. A faction stays when the map can start
// it, that is when any team of the map lists it as a station candidate (SetupTeam::factions); a legacy map offers every
// faction to both teams (WSS-19), so it lists them all. Catalog order is kept. With no map, or when the map lists none
// (a map the setup refuses anyway), the whole list is returned so a combo is never empty. Player, AI, team and LAN rows
// share this one helper; a row keeps its faction when it is still listed (see keep_listed_faction).
[[nodiscard]] std::vector<SetupFaction> setup_factions_for_map(std::span<const SetupFaction> factions, const SetupMap* map);
// The index to show in a faction combo after its list changed from `previous` (the combo's old selection by name, may be
// empty) to `listed`: the same faction when still listed, else `fallback` clamped into the list, -1 for an empty list.
[[nodiscard]] int keep_listed_faction(std::span<const SetupFaction> listed, std::string_view previous, std::size_t fallback);

// Map headers and battle setups use different enum encodings; never cast between them.
[[nodiscard]] constexpr assets::MapKind setup_map_kind(const sim::tactical::BattleDomain domain) noexcept {
    return domain == sim::tactical::BattleDomain::land ? assets::MapKind::land : assets::MapKind::space;
}

[[nodiscard]] bool setup_map_eligible(const assets::Map& map, const SetupMapQuery& query = {});

struct SetupSelection final {
    std::string map;
    // Only occupied rows have a record; slot = one-based UI row.
    std::vector<LobbySlot> slots{{1, "Rebel", 0, true, {}}, {2, "Empire", 1, false, {}}};
    std::optional<MatchOptions> match{};
    bool custom_options{};
    // Network staging distinguishes an Open vacancy from a Closed absent row.
    std::vector<std::uint32_t> open_slots{};
    // DC-7 #8374: the multiplayer lobby host's "Allow cheats" switch (off by default); staging_options carries it to every peer.
    bool cheats_permitted{};
};

struct SetupOptionsEdit final {
    MatchOptions value;
    bool custom{};
    bool cheats_permitted{}; // DC-7 #8374: the draft of SetupSelection::cheats_permitted (Accept / Cancel / Defaults like the rest)
};
[[nodiscard]] SetupOptionsEdit begin_setup_options(const SetupSelection& selection, const MatchOptions& defaults);
void reset_setup_options(SetupOptionsEdit& edit, const MatchOptions& defaults);
void accept_setup_options(SetupSelection& selection, const SetupOptionsEdit& edit);

// R-SETUP-01: local and network setup share the engine's seat limit.
inline constexpr std::uint32_t local_setup_rows = static_cast<std::uint32_t>(sim::max_match_seats);

[[nodiscard]] std::uint32_t setup_row_count(const SetupMap& map, bool local_controls = true) noexcept;
// WSS-08/09: remove excess records, relocate invalid rows and clamp teams on map change.
void repair_setup_selection(SetupSelection& selection, const SetupMap& map, bool local_controls = true);

// WSS-21: repair the edited occupied row with the first unused palette entry.
[[nodiscard]] core::Result<void> select_setup_colour(SetupSelection& selection,
    std::uint32_t slot, std::uint32_t colour, std::size_t palette_size = multiplayer_colour_count);

// Editable network staging defers WSS-17/18 until Ready/Start; row checks always apply.
[[nodiscard]] core::Result<void> validate_setup_slots(std::span<const LobbySlot> slots,
    const assets::MapLobbyMetadata& metadata, bool local_controls = true, bool complete_teams = true);

// Enumerates the effective VFS winners, including mod overrides and additions.
// A decoded, eligible map with unsupported start content remains visible with
// its diagnostic. Ineligible maps and maps that fail decoding are excluded.
[[nodiscard]] core::Result<std::vector<SetupMap>> setup_maps(
    const vfs::Vfs& filesystem, const data::Catalog& catalog, const SetupMapQuery& query = {});
// Explicit worker count for deterministic comparisons; output order is unchanged.
[[nodiscard]] core::Result<std::vector<SetupMap>> setup_maps(
    const vfs::Vfs& filesystem, const data::Catalog& catalog, const SetupMapQuery& query, unsigned workers);
// With a facts store (setup_facts.hpp): a map whose header facts and finished entry are in the store, under this view's
// fingerprint, is listed without opening or decoding its file. The list is the same either way. nullptr: no store.
[[nodiscard]] core::Result<std::vector<SetupMap>> setup_maps(
    const vfs::Vfs& filesystem, const data::Catalog& catalog, const SetupMapQuery& query, unsigned workers,
    SetupMapFactsStore* facts);
// #3776 L3: the setup screens' list. With `land` false (the release default of land_skirmish_enabled) this is
// exactly setup_maps(query). With it true and a space query, the land maps (land_setup_maps with the same
// filters) follow the space maps. Any other query kind is passed through unchanged. A failed land list keeps the
// space maps; its diagnostic goes to `land_failure` for the caller to report (the sim side has no console).
[[nodiscard]] core::Result<std::vector<SetupMap>> setup_domain_maps(
    const vfs::Vfs& filesystem, const data::Catalog& catalog, const SetupMapQuery& query, bool land,
    std::string* land_failure = nullptr, SetupMapFactsStore* facts = nullptr);


// Owned by a loaded-content snapshot, shared by its setup and lobby screens.
// Remounting content or replacing/overriding its catalog invalidates the list;
// it never keys content by a machine path or a stock map name.
// Caller/UI thread only; do not overlap load() and find(). Returned map pointers
// remain valid until the next successful load() for different content/query.
class SetupMapCache final {
public:
    [[nodiscard]] core::Result<void> load(std::shared_ptr<const vfs::Vfs> filesystem,
        std::shared_ptr<const data::Catalog> catalog, const SetupMapQuery& query);
    [[nodiscard]] const std::vector<SetupMap>* find(const vfs::Vfs& filesystem,
        const data::Catalog& catalog, const SetupMapQuery& query) const;
    [[nodiscard]] auto begin() const { return maps_.begin(); }
    [[nodiscard]] auto end() const { return maps_.end(); }
    // The last load's land-list diagnostic (empty when none); see setup_domain_maps.
    [[nodiscard]] const std::string& land_failure() const noexcept { return land_failure_; }
    // #10946: the listed map at `path`, decoded if it was still pending; null when the list has no such path.
    const SetupMap* resolve(std::string_view path);
    // An entry read elsewhere (a read-ahead on another thread, handed over on the caller's): takes the pending entry's place.
    void adopt(SetupMap entry);
    [[nodiscard]] const std::vector<SetupMap>& maps() const noexcept { return maps_; }
    [[nodiscard]] const std::shared_ptr<SetupMapFactsStore>& facts_store() const noexcept { return facts_; }
    // The resolver resolve() uses, for a screen that keeps its own copy of the list (empty before a load()).
    [[nodiscard]] const std::shared_ptr<SetupMapResolver>& resolver() const noexcept { return resolver_; }
    // The persistent facts store the next load() uses (nullptr: none). It is not part of what a list is keyed by: a list
    // built with and without a store is the same list.
    void set_facts_store(std::shared_ptr<SetupMapFactsStore> facts) { facts_ = std::move(facts); }
private:
    std::shared_ptr<SetupMapFactsStore> facts_;
    std::shared_ptr<const vfs::Vfs> filesystem_;
    std::shared_ptr<const data::Catalog> catalog_;
    std::uint64_t generation_{};
    SetupMapQuery query_;
    std::vector<SetupMap> maps_;
    std::string land_failure_;
    std::shared_ptr<SetupMapResolver> resolver_;
};

// Local controls have one fixed human host and AI nonhost rows (WSS-14/16–19).
// Network controls allow distinct human owners, up to the match seat bound.
// Both require homogeneous authored teams. Open rows have no record.
[[nodiscard]] core::Result<FixtureOptions> setup_options(
    const SetupSelection& selection, std::span<const SetupMap> maps, bool local_controls = true);

} // namespace eawr::skirmish
