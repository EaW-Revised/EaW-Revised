#include "eawr/skirmish/setup.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/skirmish/setup_facts.hpp"
#include "eawr/vfs/vfs.hpp"
#include "skirmish_internal.hpp"
#include "setup_workers.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/sim/seat.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/scene/scene.hpp"

#include <algorithm>
#include <charconv>
#include <mutex>
#include <optional>
#include <thread>
#include <set>

namespace eawr::skirmish {
namespace {

std::optional<std::uint32_t> marker_team(std::string_view name, std::string_view suffix) {
    if (!name.starts_with("Team_") || !name.ends_with(suffix)) return std::nullopt;
    const auto number = name.substr(5, name.size() - 5 - suffix.size());
    std::uint32_t team{};
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), team);
    if (number.empty() || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()
        || team >= sim::tactical::max_players) return std::nullopt;
    return team;
}

std::string fallback_name(const std::string& path) {
    const auto begin = path.rfind('/') + 1;
    return path.substr(begin, path.size() - begin - 4);
}

} // namespace

// WSS-19: ordinary legacy staging requires the first two authored factions.
core::Result<void> detail::validate_legacy_setup(const std::span<const LobbySlot> slots,
    const std::span<const std::string> factions, const std::string& path) {
    for (std::size_t index = 0; index < 2; ++index) {
        if (index < factions.size() && std::any_of(slots.begin(), slots.end(), [&](const auto& slot) {
                return detail::iequals(slot.faction, factions[index]); })) continue;
        auto diagnostic = detail::error(diagnostic_codes::fixture,
            "Legacy start requires players of authored faction indices 0 and 1.");
        diagnostic.logical_path = path;
        return core::Result<void>::failure(std::move(diagnostic));
    }
    return core::Result<void>::success();
}

void take_embedded_preview(SetupMap& entry, const assets::Map& map) {
    for (const auto& chunk : map.chunks) {
        if (chunk.id == 19 && !chunk.group) { entry.embedded_preview = chunk.payload; break; }
    }
}

void attach_preview_file(const vfs::Vfs& filesystem, SetupMap& entry) {
    const auto slash = entry.path.rfind('/');
    const std::string stem = entry.path.substr(slash + 1, entry.path.size() - slash - 5);
    for (const auto suffix : {".tga", ".dds"}) {
        const auto path = "data/art/textures/" + stem + suffix;
        if (filesystem.stat(path)) { entry.preview_path = path; break; }
    }
    if (!entry.preview_path.empty()) entry.embedded_preview.clear();
}

std::vector<SetupFaction> setup_factions(const data::Catalog& catalog) {
    std::vector<SetupFaction> result;
    for (const std::string& name : scene::faction_order(catalog)) {
        const auto resolved = catalog.resolve(name, data::Category::faction);
        if (!resolved) continue;
        const auto* playable = resolved.value().value("Is_Playable");
        if (playable) data::tag_trace::used(playable->value);
        if (!playable || !detail::retail_flag(playable->value.raw_text, false)) continue;
        SetupFaction faction;
        faction.name = name;
        // #7842: recorded for the drop-down list only; start, admission and removal still go by Is_Playable alone.
        const auto* neutral = resolved.value().value("Is_Neutral");
        if (neutral) data::tag_trace::used(neutral->value);
        faction.neutral = neutral && detail::retail_flag(neutral->value.raw_text, false);
        if (const auto* id = resolved.value().value("Text_ID")) faction.text_id = detail::trim(id->value.raw_text);
        if (const auto* icon = resolved.value().value("Multiplayer_Map_Preview_Icon")) {
            data::tag_trace::used(icon->value);
            faction.preview_icon = detail::trim(icon->value.raw_text);
        }
        result.push_back(std::move(faction));
    }
    return result;
}

void provisional_land_teams(SetupMap& entry, const std::span<const SetupFaction> factions) {
    entry.teams.clear();
    std::vector<std::string> names;
    for (const auto& faction : factions) names.push_back(faction.name);
    const auto starts = entry.metadata.start_positions ? entry.metadata.start_positions->size() : std::size_t{2};
    for (std::size_t team = 0; team < starts; ++team) entry.teams.push_back({static_cast<std::uint32_t>(team), names});
}

std::vector<SetupFaction> setup_factions_for_map(const std::span<const SetupFaction> factions, const SetupMap* const map) {
    // A neutral faction (pirates, minor powers) holds no player seat, whatever its Is_Playable says.
    std::vector<SetupFaction> listable;
    for (const auto& faction : factions) if (!faction.neutral) listable.push_back(faction);
    if (map == nullptr) return listable;
    std::vector<SetupFaction> result;
    for (const auto& faction : listable) {
        const bool startable = std::any_of(map->teams.begin(), map->teams.end(), [&](const SetupTeam& team) {
            return std::any_of(team.factions.begin(), team.factions.end(), [&](const std::string& name) {
                return detail::iequals(name, faction.name);
            });
        });
        if (startable) result.push_back(faction);
    }
    if (result.empty()) return listable;
    return result;
}

int keep_listed_faction(const std::span<const SetupFaction> listed, const std::string_view previous, const std::size_t fallback) {
    if (listed.empty()) return -1;
    for (std::size_t index = 0; index < listed.size(); ++index) {
        if (!previous.empty() && detail::iequals(listed[index].name, previous)) return static_cast<int>(index);
    }
    return static_cast<int>(std::min(fallback, listed.size() - 1));
}

bool setup_map_eligible(const assets::Map& map, const SetupMapQuery& query) {
    const auto& metadata = map.lobby;
    const auto folded = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(), [](char c) {
            return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
        });
        return value;
    };
    return map.kind == query.kind && metadata.capacity && *metadata.capacity >= query.minimum_capacity
        && metadata.levels && *metadata.levels >= query.minimum_levels
        && metadata.custom && (!query.custom || metadata.custom == query.custom)
        && (!query.owner || metadata.owner == query.owner)
        && (!query.terrain || metadata.terrain == query.terrain)
        && (!query.new_markers_only || metadata.new_markers == true)
        && (query.game_type.empty() || (metadata.game_types
            && folded(*metadata.game_types).find(folded(query.game_type)) != std::string::npos));
}

core::Result<std::vector<SetupMap>> setup_maps(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const SetupMapQuery& query, const unsigned requested_workers) {
    return setup_maps(filesystem, catalog, query, requested_workers, nullptr);
}

core::Result<std::vector<SetupMap>> setup_maps(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const SetupMapQuery& query, const unsigned requested_workers, SetupMapFactsStore* const facts) {
    using Result = core::Result<std::vector<SetupMap>>;
    auto records = filesystem.enumerate("data/art/maps/", ".ted");
    if (!records) return Result::failure(records.error());
    auto custom_records = filesystem.enumerate("data/custommaps/", ".ted");
    if (!custom_records) return Result::failure(custom_records.error());
    // The FoC Steam debug build scans a root *.TED
    // filespec without descending into directories (WSS-07).
    const auto nested = [](const vfs::AssetRecord& record, const std::string_view root) {
        return record.canonical_path.find('/', root.size()) != std::string::npos;
    };
    std::erase_if(records.value(), [&](const auto& record) { return nested(record, "data/art/maps/"); });
    std::erase_if(custom_records.value(), [&](const auto& record) { return nested(record, "data/custommaps/"); });
    // WSS-07: discovery does not classify a map; its authored header does.
    // Both directories use the VFS's effective loose/archive winners.
    records.value().insert(records.value().end(), custom_records.value().begin(), custom_records.value().end());
    std::vector<SetupMap> maps;
    // What building an entry needs (the object-type index, the playable factions, the text database and the content checks)
    // is built on the first map that has no stored entry: a list served from the facts store builds none of it.
    struct ListInputs final {
        assets::ObjectTypeCatalog types;
        std::vector<SetupFaction> playable_factions;
        core::Result<data::ui::TextDatabase> texts;
        detail::SetupContentChecks checks;
    };
    std::once_flag inputs_once;
    std::optional<ListInputs> inputs_storage;
    const auto list_inputs = [&]() -> const ListInputs& {
        std::call_once(inputs_once, [&] {
            inputs_storage.emplace(ListInputs{assets::object_type_catalog(catalog), setup_factions(catalog),
                data::ui::load_language_text_database(filesystem, "ENGLISH"), detail::inspect_setup_content(filesystem, catalog)});
        });
        return *inputs_storage;
    };
    const auto build_entry = [&](const vfs::AssetRecord& record, const assets::Map& map) {
        const auto& inputs = list_inputs();
        const auto& texts = inputs.texts;
        const auto& playable_factions = inputs.playable_factions;
        const auto& checks = inputs.checks;
        SetupMap entry;
        entry.path = record.canonical_path;
        entry.name = fallback_name(entry.path);
        entry.metadata = map.lobby;
        entry.context_name = map.context_name;
        {
            // WSS-06: capacity prefixes the authored display name (including an
            // untranslated key); an absent display name keeps the bare map stem.
            if (map.display_name_key && !map.display_name_key->empty()) {
                const auto* text = texts ? texts.value().find(*map.display_name_key) : nullptr;
                entry.name = text ? data::ui::to_utf8(text->value) : *map.display_name_key;
                entry.display_name = entry.name;
                entry.name = "(" + std::to_string(*entry.metadata.capacity) + ") " + entry.name;
            }
            // The embedded preview is kept here whatever the view holds; attach_preview_file drops it when a texture
            // file of the map's name exists (so a stored entry is complete and the view is asked every time).
            take_embedded_preview(entry, map);
        }
        auto placements = detail::inspect_setup_placements(map, entry.path, catalog, checks);
        if (!placements) entry.unavailable = placements.error().message;
        else {
            std::map<std::uint32_t, std::uint32_t> spawns;
            for (const auto& placement : placements.value()) {
                // A tilted marker still serves its team (SK-20, start.cpp pose).
                if (!placement.marker || !placement.position || !placement.orientation_degrees) continue;
                if (const auto team = marker_team(placement.type, "_Spawn_Point_Marker")) ++spawns[*team];
            }
            // SK-11: the first marker in reverse record order serves the first player on a team.
            std::set<std::uint32_t> seen;
            for (auto p = placements.value().rbegin(); p != placements.value().rend(); ++p) {
                const auto team = marker_team(p->type, "_Space_Station");
                if (!p->marker || !team || !seen.insert(*team).second
                    || !p->position || !p->orientation_degrees) continue;
                SetupTeam side{*team, {}, spawns[*team]};
                for (const auto& candidate : p->marker_for) {
                    for (const auto& faction : detail::tokens(candidate.affiliation)) {
                        // Both setup and LAN validate against this playable, non-neutral, canonical list. A faction no
                        // team of the map names is left out of the dropdown by setup_factions_for_map (#7842, DEV-27).
                        const auto playable = std::find_if(playable_factions.begin(), playable_factions.end(),
                            [&](const auto& playable_entry) { return detail::iequals(playable_entry.name, faction); });
                        if (playable != playable_factions.end()
                            && std::find(side.factions.begin(), side.factions.end(), playable->name) == side.factions.end())
                            side.factions.push_back(playable->name);
                    }
                }
                if (!side.factions.empty() && entry.metadata.start_positions
                    && side.team < entry.metadata.start_positions->size()) entry.teams.push_back(std::move(side));
            }
            std::sort(entry.teams.begin(), entry.teams.end(), [](const auto& a, const auto& b) { return a.team < b.team; });
            if (entry.teams.size() < 2) entry.unavailable = "This map has fewer than two supported station teams.";
            if (entry.metadata.new_markers != true) {
                entry.legacy_factions = scene::faction_order(catalog);
                entry.teams.clear();
                std::vector<std::string> names;
                for (const auto& faction : playable_factions) names.push_back(faction.name);
                for (std::uint32_t team = 0; team < 2; ++team) entry.teams.push_back({team, names, std::nullopt});
                entry.unavailable.clear();
                if (entry.legacy_factions.size() < 2)
                    entry.unavailable = "Legacy map requires at least two authored factions.";
            } else if (!entry.metadata.start_positions || entry.metadata.start_positions->size() < 2)
                entry.unavailable = "This map has missing or malformed authored start positions.";
        }
        return entry;
    };
    // Header and finished-entry facts persist between launches when a store is given (setup_facts.hpp); the context
    // fingerprint is computed once, here, so a list served from the store pays one pass over the view and no decode.
    const std::string facts_context = facts ? setup_facts_context(filesystem, catalog, setup_facts_space_kind) : std::string{};
    // Retain only picker records. Full decoded maps and source bytes live on
    // their worker, bounding memory by concurrency even for large mod corpora.
    std::vector<std::optional<SetupMap>> candidates(records.value().size());
    const auto errors = [&] {
        // The load-profile map line reports elapsed parallel-batch time on the
        // recording's owning thread, rather than summing worker CPU times.
        core::load_profile::Scope map_scope(core::load_profile::Phase::map);
        return detail::run_setup_map_workers(candidates.size(), requested_workers, [&](const std::size_t index) {
            const auto& record = records.value()[index];
            // Keep load_map's allocation guard before opening a TED. Metadata
            // and body are read from the same effective winner and same bytes.
            if (record.size > 512U * 1024U * 1024U) return;
            // The picker's eligibility is the authored root header at the file's start: read a prefix first, so a map
            // the picker rejects costs one small read instead of the whole TED (#5197). A header that does not fit
            // the prefix, or any prefix failure, takes the whole-file path, which decides exactly as before.
            constexpr std::uint64_t header_prefix_bytes = 64U * 1024U;
            const auto stamp = facts ? setup_facts_stamp(filesystem, record) : std::nullopt;
            const auto remember_header = [&](const assets::Map& header) {
                if (stamp) facts->put(setup_facts_header_kind, {}, record.canonical_path, *stamp, encode_setup_header_facts(header));
            };
            // The map's authored header: from the store, or read (prefix first) and stored.
            std::optional<assets::Map> stored_header;
            if (stamp) {
                if (const auto body = facts->lookup(setup_facts_header_kind, {}, record.canonical_path, *stamp))
                    stored_header = decode_setup_header_facts(*body);
            }
            std::optional<core::Result<std::vector<std::byte>>> bytes;
            std::optional<assets::Map> read_header;
            if (stored_header) {
                if (!setup_map_eligible(*stored_header, query)) return;
            } else {
                if (!query.read_whole_headers && record.size > header_prefix_bytes) {
                    if (auto prefix = filesystem.open_prefix(record.canonical_path, header_prefix_bytes)) {
                        auto prefix_source = assets::source_from(record);
                        prefix_source.stored_size = 0;
                        auto prefix_header = assets::load_map_header(prefix.value(), std::move(prefix_source));
                        if (prefix_header && !setup_map_eligible(prefix_header.value(), query)) {
                            remember_header(prefix_header.value());
                            return;
                        }
                    }
                }
                bytes = filesystem.open(record.canonical_path);
                if (!*bytes) return;
                auto header = assets::load_map_header(bytes->value(), assets::source_from(record));
                if (!header) return;
                remember_header(header.value());
                if (!setup_map_eligible(header.value(), query)) return;
                read_header = std::move(header).value();
            }
            // Custom-directory discovery admits only authored custom maps.
            // An official header here must not change the stock picker list.
            const auto& authored = stored_header ? *stored_header : *read_header;
            if (record.canonical_path.starts_with("data/custommaps/") && authored.lobby.custom != true) return;
            // A finished entry from the store: nothing of the map is opened or decoded.
            if (stamp && !facts_context.empty()) {
                if (const auto body = facts->lookup(setup_facts_space_kind, facts_context, record.canonical_path, *stamp)) {
                    if (auto stored = decode_setup_entry(*body); stored && stored->path == record.canonical_path
                        && stored->domain == sim::tactical::BattleDomain::space) {
                        attach_preview_file(filesystem, *stored);
                        candidates[index] = std::move(*stored);
                        return;
                    }
                }
            }
            if (!bytes) {
                bytes = filesystem.open(record.canonical_path);
                if (!*bytes) return;
            }
            auto map = assets::load_map(bytes->value(), assets::source_from(record), list_inputs().types);
            // A header match still requires a completely valid body.
            if (!map) return;
            auto entry = build_entry(record, map.value());
            if (stamp && !facts_context.empty())
                facts->put(setup_facts_space_kind, facts_context, record.canonical_path, *stamp, encode_setup_entry(entry));
            attach_preview_file(filesystem, entry);
            candidates[index] = std::move(entry);
        });
    }();
    for (std::size_t index = 0; index < errors.size(); ++index) {
        if (!errors[index]) continue;
        try { std::rethrow_exception(errors[index]); }
        catch (const std::exception& error) {
            return Result::failure(detail::error(diagnostic_codes::fixture,
                "Could not prepare map " + records.value()[index].canonical_path + ": " + error.what()));
        } catch (...) {
            return Result::failure(detail::error(diagnostic_codes::fixture,
                "Could not prepare map " + records.value()[index].canonical_path + ": unknown worker exception"));
        }
    }
    if (facts) facts->flush();
    // Worker scheduling never chooses list order or a marker's reverse-record priority.
    for (auto& candidate : candidates) if (candidate) maps.push_back(std::move(*candidate));
    // Picker collision policy: original-directory custom maps win same-stem
    // collisions within the custom tab. Official maps in the other tab must
    // not hide a mod's custom map. VFS paths are already case-folded.
    std::set<std::string> original_custom_names;
    for (const auto& map : maps) {
        if (map.metadata.custom == true && map.path.starts_with("data/art/maps/"))
            original_custom_names.insert(map.path.substr(map.path.rfind('/') + 1));
    }
    std::erase_if(maps, [&](const auto& map) {
        return map.path.starts_with("data/custommaps/")
            && original_custom_names.contains(map.path.substr(map.path.rfind('/') + 1));
    });
    std::sort(maps.begin(), maps.end(), [](const auto& a, const auto& b) {
        return a.name != b.name ? a.name < b.name : a.path < b.path;
    });
    return Result::success(std::move(maps));
}

core::Result<std::vector<SetupMap>> setup_maps(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const SetupMapQuery& query) {
    return setup_maps(filesystem, catalog, query, std::thread::hardware_concurrency());
}

const std::vector<SetupMap>* SetupMapCache::find(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const SetupMapQuery& query) const {
    return filesystem_.get() == &filesystem && catalog_.get() == &catalog
        && generation_ == catalog.generation() && query_ == query ? &maps_ : nullptr;
}

core::Result<void> SetupMapCache::load(std::shared_ptr<const vfs::Vfs> filesystem,
    std::shared_ptr<const data::Catalog> catalog, const SetupMapQuery& query) {
    if (find(*filesystem, *catalog, query)) return core::Result<void>::success();
    land_failure_.clear();
    auto maps = setup_domain_maps(*filesystem, *catalog, query, land_skirmish_enabled, &land_failure_, facts_.get());
    if (!maps) return core::Result<void>::failure(maps.error());
    maps_ = std::move(maps).value();
    filesystem_ = std::move(filesystem);
    catalog_ = std::move(catalog);
    generation_ = catalog_->generation();
    query_ = query;
    resolver_ = land_setup_resolver(filesystem_, catalog_, facts_);
    return core::Result<void>::success();
}

const SetupMap* SetupMapCache::resolve(const std::string_view path) {
    for (auto& map : maps_) {
        if (map.path != path) continue;
        if (resolver_) resolver_->resolve(map);
        return &map;
    }
    return nullptr;
}

void SetupMapCache::adopt(SetupMap entry) {
    for (auto& map : maps_) {
        if (map.path != entry.path) continue;
        if (map.pending && !entry.pending) map = std::move(entry);
        return;
    }
}

std::uint32_t setup_row_count(const SetupMap& map, const bool local_controls) noexcept {
    return std::min(map.metadata.capacity.value_or(0), local_controls ? local_setup_rows
        : static_cast<std::uint32_t>(sim::max_match_seats));
}

void repair_setup_selection(SetupSelection& selection, const SetupMap& map, const bool local_controls) {
    selection.map = map.path;
    const auto rows = setup_row_count(map, local_controls);
    if (selection.slots.size() > rows) selection.slots.resize(rows);
    std::set<std::uint32_t> occupied;
    for (auto& slot : selection.slots) {
        if (slot.slot == 0 || slot.slot > rows || !occupied.insert(slot.slot).second) slot.slot = 0;
        if (map.metadata.new_markers == true && map.metadata.start_positions && !map.metadata.start_positions->empty())
            slot.team = std::min(slot.team, static_cast<std::uint32_t>(map.metadata.start_positions->size() - 1));
    }
    for (auto& slot : selection.slots) {
        if (slot.slot != 0) continue;
        for (std::uint32_t row = 1; row <= rows; ++row) {
            if (occupied.insert(row).second) { slot.slot = row; break; }
        }
    }
    std::sort(selection.slots.begin(), selection.slots.end(), [](const auto& a, const auto& b) { return a.slot < b.slot; });
}

core::Result<void> validate_setup_slots(const std::span<const LobbySlot> slots,
    const assets::MapLobbyMetadata& metadata, const bool local_controls, const bool complete_teams) {
    using Result = core::Result<void>;
    const auto fail = [](std::string message) {
        return Result::failure(detail::error(diagnostic_codes::fixture, std::move(message)));
    };
    if (!metadata.capacity) return fail("This map has no valid authored player capacity.");
    const auto rows = std::min(*metadata.capacity, local_controls ? local_setup_rows
        : static_cast<std::uint32_t>(sim::max_match_seats));
    const std::size_t minimum = complete_teams ? 2U : 1U;
    // #6737: a campaign-battle map authors capacity 1 (mods replace stock multiplayer names with such maps);
    // say which value refused the start instead of a generic capacity message.
    if (rows < minimum)
        return fail("This map's authored player capacity is " + std::to_string(*metadata.capacity)
                    + "; a skirmish needs at least " + std::to_string(minimum) + " players.");
    if (slots.size() < minimum) return fail("Choose at least " + std::to_string(minimum) + " players.");
    if (slots.size() > rows)
        return fail("This map allows at most " + std::to_string(rows) + " players here (authored capacity "
                    + std::to_string(*metadata.capacity) + "); " + std::to_string(slots.size()) + " were selected.");
    if (metadata.new_markers == true && (!metadata.start_positions || metadata.start_positions->size() < 2))
        return fail("This map has missing or malformed authored start positions.");
    if (local_controls && (slots.front().slot != 1 || !slots.front().human))
        return fail("The local host must occupy player row 1.");
    std::map<std::uint32_t, std::string> factions;
    std::uint32_t previous{};
    for (const auto& slot : slots) {
        if (slot.slot <= previous || slot.slot > (local_controls ? rows : sim::tactical::max_players))
            return fail("Occupied player rows must be distinct, ordered and within range.");
        previous = slot.slot;
        if (local_controls && slot.slot != 1 && slot.human) return fail("Other local rows support AI or Open only.");
        if (static_cast<unsigned>(slot.difficulty) > static_cast<unsigned>(sim::tactical::AiLevel::hard)) return fail("Choose a valid AI difficulty level.");
        if (slot.human && slot.difficulty != sim::tactical::AiLevel::normal) return fail("A human row has no AI difficulty level.");
        if (metadata.new_markers == true && slot.team >= metadata.start_positions->size()) return fail("The selected team has no authored start on this map.");
        const auto [team, inserted] = factions.emplace(slot.team, slot.faction);
        if (metadata.new_markers == true && complete_teams && !inserted && !detail::iequals(team->second, slot.faction))
            return fail("Players sharing a team must choose the same faction.");
    }
    if (metadata.new_markers == true && complete_teams && factions.size() < 2) return fail("Choose at least two different teams.");
    return Result::success();
}

core::Result<void> select_setup_colour(SetupSelection& selection, const std::uint32_t slot,
    const std::uint32_t colour, const std::size_t palette_size) {
    using Result = core::Result<void>;
    const auto fail = [](std::string message) {
        return Result::failure(detail::error(diagnostic_codes::fixture, std::move(message)));
    };
    const auto edited = std::find_if(selection.slots.begin(), selection.slots.end(),
        [&](const auto& record) { return record.slot == slot; });
    if (edited == selection.slots.end()) return fail("An Open row has no selected colour.");
    if (colour >= palette_size) return fail("The selected multiplayer colour is outside the authored palette.");
    std::set<std::uint32_t> used;
    for (const auto& record : selection.slots) {
        if (record.slot != slot) used.insert(record.colour_index.value_or(record.slot - 1));
    }
    auto chosen = colour;
    if (used.contains(chosen)) {
        chosen = 0;
        while (chosen < palette_size && used.contains(chosen)) ++chosen;
        if (chosen == palette_size) return fail("There is no unused multiplayer colour for this row.");
    }
    edited->colour_index = chosen;
    return Result::success();
}

core::Result<FixtureOptions> setup_options(const SetupSelection& selection, std::span<const SetupMap> maps,
    const bool local_controls) {
    using Result = core::Result<FixtureOptions>;
    const auto fail = [](std::string message) {
        return Result::failure(detail::error(diagnostic_codes::fixture, std::move(message)));
    };
    const auto map = std::find_if(maps.begin(), maps.end(), [&](const auto& entry) { return entry.path == selection.map; });
    if (map == maps.end()) return fail("Select an installed space skirmish map.");
    if (!map->unavailable.empty()) return fail(map->unavailable);
    if (map->pending) return fail("Reading this map...");
    if (auto valid = validate_setup_slots(selection.slots, map->metadata, local_controls); !valid) return Result::failure(valid.error());
    if (map->metadata.new_markers != true) {
        if (auto valid = detail::validate_legacy_setup(selection.slots, map->legacy_factions, map->path); !valid)
            return Result::failure(valid.error());
    }
    std::set<std::uint32_t> colours;
    for (const auto& slot : selection.slots) {
        const auto colour = slot.colour_index.value_or(slot.slot - 1);
        if (colour >= multiplayer_colour_count || !colours.insert(colour).second)
            return fail("Choose distinct colours from the authored multiplayer palette.");
        const auto team = std::find_if(map->teams.begin(), map->teams.end(), [&](const auto& entry) { return entry.team == slot.team; });
        if (map->metadata.new_markers == true && team == map->teams.end()) return fail("The selected team has no start on this map.");
        // WSS-54: retail validates total capacity and teams, not per-team spawn counts.
        // Project limit, not retail parity: only a faction the map's station candidates name can start here.
        if (map->metadata.new_markers == true && std::none_of(team->factions.begin(), team->factions.end(),
                [&](const auto& name) { return detail::iequals(name, slot.faction); }))
            return fail("Project limit: this map has no starting station for " + slot.faction + " on the selected team.");
        if (!slot.fleet.empty()) return fail("Starting fleets are not configurable in this screen.");
    }
    FixtureOptions options;
    options.map = selection.map;
    options.slots = std::vector<LobbySlot>(selection.slots.begin(), selection.slots.end());
    options.match = selection.match;
    options.domain = map->domain;
    // Land has no AI seats yet (the land start admits human lobby slots only): every occupied row starts as an
    // unattended human seat, so the opponent rows of the setup screen still start a battle.
    if (options.domain == sim::tactical::BattleDomain::land)
        for (auto& slot : *options.slots) { slot.human = true; slot.difficulty = sim::tactical::AiLevel{}; }
    // WSS-31: the copied record's space victory choice, when it names one of the two evidenced conditions;
    // any other text leaves the data's own default (the start reads it, WBF-08).
    if (selection.match) {
        if (auto condition = sim::tactical::parse_victory_condition(selection.match->tactical_win_condition))
            options.victory_condition = condition.value();
    }
    return Result::success(std::move(options));
}

SetupOptionsEdit begin_setup_options(const SetupSelection& selection, const MatchOptions& defaults) {
    return {selection.match.value_or(defaults), selection.custom_options, selection.cheats_permitted};
}

void reset_setup_options(SetupOptionsEdit& edit, const MatchOptions& defaults) {
    edit = {defaults, false, false};
}

void accept_setup_options(SetupSelection& selection, const SetupOptionsEdit& edit) {
    selection.match = edit.value;
    selection.custom_options = edit.custom;
    selection.cheats_permitted = edit.cheats_permitted;
}

} // namespace eawr::skirmish
