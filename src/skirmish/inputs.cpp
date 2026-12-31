#include "eawr/skirmish/start.hpp"
#include "eawr/core/text.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/setup.hpp"
#include "eawr/skirmish/roster_gate.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/units/content_selection.hpp"
#include "eawr/units/revised_fixes.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/space_population.hpp"
#include "eawr/sim/math/math.hpp"
#include "eawr/sim/seat.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/numeric/backend.hpp"
#include "eawr/script/numeric/lua_number.hpp"
#include "skirmish_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::skirmish {

std::array<std::uint8_t, 32> tables_identity(const StartInputs& inputs) {
    if (inputs.tables && inputs.identity_tables == inputs.tables) return inputs.identity_digest;
    return units::content_identity(*inputs.tables);
}
void remember_tables_identity(StartInputs& inputs, const std::array<std::uint8_t, 32>& digest) {
    inputs.identity_tables = inputs.tables;
    inputs.identity_digest = digest;
}
sim::MatchIdentity match_identity(const StartInputs& inputs, const std::span<const std::string> skipped_types) {
    return match_identity(inputs, skipped_types, tables_identity(inputs));
}
sim::MatchIdentity match_identity(const StartInputs& inputs, const std::span<const std::string> skipped_types,
    const std::array<std::uint8_t, 32>& content) {
    sim::MatchIdentity identity;
    const auto rules = "tactical:" + std::to_string(sim::tactical::tactical_rules_version)
        + ";math:1;Q" + std::to_string(sim::math::Fixed::fractional_bits) + ";tick:"
        + std::to_string(sim::tactical::tick_numerator) + "/" + std::to_string(sim::tactical::tick_denominator);
    const auto abi = script::numeric::numeric_abi();
    auto path = vfs::canonicalize(inputs.map);
    const auto scripts = inputs.script_manifest_digest.empty()
        ? script::authoritative::ModuleManifest{}.digest() : inputs.script_manifest_digest;
    const auto ai = inputs.ai_data_digest.empty() ? core::sha256_hex({}) : inputs.ai_data_digest;
    identity.domains = {
        sim::identity_domain("rules", rules),
        sim::identity_domain("numeric-abi", std::string(abi.name) + ":" + std::to_string(abi.version)),
        sim::identity_domain("sandbox", inputs.sandbox_policy.empty() ? script::authoritative::sandbox_policy_identity
                                                                       : std::string_view(inputs.sandbox_policy)),
        sim::IdentityDomain{"units", 1, content},
        sim::identity_domain("map-path", path ? path.value() : inputs.map),
        sim::identity_domain("map-digest", inputs.map_sha256),
        sim::identity_domain("script-manifest", scripts),
        sim::identity_domain("ai-data", ai),
    };
    if (!skipped_types.empty()) { // #4589: only a lenient load that skipped something, so stock bytes stay
        std::string joined;
        for (const auto& type : skipped_types) joined += type + "\n";
        identity.domains.push_back(sim::identity_domain("skipped-types", joined));
    }
    return sim::compute_match_identity(std::move(identity));
}

static core::Result<DataIdentity> read_data_identity_impl(const vfs::Vfs& filesystem, const bool hash_content,
    std::vector<units::InputFile>* consumed_inputs = nullptr) {
    using Result = core::Result<DataIdentity>;
    core::load_profile::Scope identity_scope(core::load_profile::Phase::data_identity);
    DataIdentity identity;
    // Conservative effective closure: all mounted Lua and XML, including future
    // require() dependencies and AI references. Paths, never mount provenance.
    script::authoritative::ModuleManifest manifest;
    auto scripts = filesystem.enumerate("data/scripts/", ".lua");
    if (!scripts) return Result::failure(scripts.error());
    // Owner rule 2026-12-08 (retail reason unverified): a script problem is never stricter than retail, which only
    // touches a script it is asked to load. One file that cannot be read or named is left out of the manifest and
    // reported; it never fails the read. Its path and reason (fixed words, no OS text) enter the digest below, so two
    // peers that skipped different files, or one that skipped and one that read, never agree.
    std::vector<std::pair<std::string, std::string_view>> skipped_scripts;
    for (const auto& script : scripts.value()) {
        const auto skip = [&](const std::string_view reason) {
            skipped_scripts.emplace_back(script.canonical_path, reason);
            core::LoadNote note;
            note.code = std::string(core::load_note_codes::skipped_script_file);
            note.classification = core::LoadCategory::unknown_degrade;
            note.layer.mod_id = script.layer_id;
            note.file = script.canonical_path;
            note.action = core::LoadAction::skipped_object;
            note.effective_value = "script left out of the data identity";
            note.retail = "unverified; owner rule 2026-12-08: never stricter than retail, which loads a script only when asked";
            note.diagnostic_code = note.code;
            note.message = "script file left out of the data identity (" + std::string(reason) + "); the game goes on";
            identity.notes.push_back(std::move(note));
        };
        if (!script::authoritative::ModuleManifest::normalise(script.canonical_path)) { skip("invalid-path"); continue; }
        auto source = eawr::script::read_script(filesystem, script.canonical_path);
        if (!source) {
            // Only a real open error leaves the file out. A sealed-content failure (the bytes or the path differ from
            // what the room agreed) is our own multiplayer safety check: it still fails the read, as before.
            const auto& code = source.error().code;
            namespace codes = vfs::diagnostic_codes;
            const bool open_error = code == codes::not_found || code == codes::native_io || code == codes::archive_limit
                || code == codes::truncated_archive || code == codes::archive_bounds || code == codes::archive_index;
            if (!open_error) return Result::failure(source.error());
            skip("unreadable");
            continue;
        }
        const std::string& text = source.value().bytes();
        if (auto added = manifest.add(script.canonical_path, source.value()); !added) { skip("duplicate-module"); continue; }
        if (consumed_inputs) consumed_inputs->push_back({script.canonical_path, script.source_id, script.layer_id,
            core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()))});
    }
    if (hash_content) {
        identity.script_manifest_digest = manifest.digest();
        if (!skipped_scripts.empty()) { // only a read that left something out, so stock bytes stay
            std::sort(skipped_scripts.begin(), skipped_scripts.end());
            // Same framing as the manifest digest: every field is a u64 little-endian length, then its bytes, so no
            // path can alias another list. The block follows the untouched manifest digest.
            const auto append = [](std::string& out, const std::string_view bytes) {
                for (unsigned shift = 0; shift < 64; shift += 8)
                    out.push_back(static_cast<char>((static_cast<std::uint64_t>(bytes.size()) >> shift) & 0xFFU));
                out.append(bytes);
            };
            std::string listing;
            append(listing, identity.script_manifest_digest);
            append(listing, "skipped-scripts");
            for (const auto& [path, reason] : skipped_scripts) { append(listing, path); append(listing, reason); }
            identity.script_manifest_digest = core::sha256_hex(
                std::span(reinterpret_cast<const std::uint8_t*>(listing.data()), listing.size()));
        }
    }
    auto xml = filesystem.enumerate("data/xml/", ".xml");
    if (!xml) return Result::failure(xml.error());
    std::sort(xml.value().begin(), xml.value().end(), [](const auto& a, const auto& b) {
        return a.canonical_path < b.canonical_path;
    });
    std::vector<std::uint8_t> listing;
    for (const auto& record : xml.value()) {
        // Only modern galactic battles consume this overlay. Their lobby compares all layers by name.
        if (record.canonical_path == "data/xml/revisedautoresolve.xml") continue;
        auto selected = record;
        if (record.layer_id == vfs::revised_layer_id && std::find(vfs::revised_presentation_xml.begin(),
            vfs::revised_presentation_xml.end(), record.canonical_path) != vfs::revised_presentation_xml.end()) {
            auto candidates = filesystem.candidates(record.canonical_path);
            if (!candidates) return Result::failure(candidates.error());
            const auto lower = std::find_if(candidates.value().begin(), candidates.value().end(), [](const auto& candidate) {
                return candidate.layer_id != vfs::revised_layer_id;
            });
            if (lower == candidates.value().end()) continue;
            selected = *lower;
        }
        core::Sha256Hasher hasher;
        if (record.canonical_path == units::revised_fixes_path) {
            if (!hash_content) continue;
            const auto settings = units::read_revised_fixes(filesystem, nullptr, consumed_inputs).canonical();
            if (settings.empty()) continue;
            hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(settings.data()), settings.size()));
            identity.revised_fixes_digest = hasher.hex_digest();
        } else {
            auto source = filesystem.open(selected);
            if (!source) return Result::failure(source.error());
            if (!hash_content) continue;
            hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(source.value().data()), source.value().size()));
            if (consumed_inputs)
                consumed_inputs->push_back({selected.canonical_path, selected.source_id, selected.layer_id, hasher.hex_digest()});
        }
        const auto size = static_cast<std::uint32_t>(record.canonical_path.size());
        for (unsigned shift = 0; shift < 32; shift += 8) listing.push_back(static_cast<std::uint8_t>(size >> shift));
        listing.insert(listing.end(), record.canonical_path.begin(), record.canonical_path.end());
        const auto digest = hasher.digest();
        listing.insert(listing.end(), digest.begin(), digest.end());
    }
    if (hash_content) identity.ai_data_digest = core::sha256_hex(listing);

    return Result::success(std::move(identity));
}

core::Result<DataIdentity> read_data_identity(const vfs::Vfs& filesystem) {
    return read_data_identity_impl(filesystem, true);
}
core::Result<DataIdentity> read_data_identity(const vfs::Vfs& filesystem, std::vector<units::InputFile>* consumed_inputs) {
    return read_data_identity_impl(filesystem, true, consumed_inputs);
}

std::vector<battle::MapSpawnChoice> map_load_spawns(const data::EffectiveObject& object) {
    using namespace script::numeric;
    std::vector<battle::MapSpawnChoice> choices;
    const auto fields = detail::tokens(object.single_text("Map_Load_Spawn_Table"));
    LuaNumber total{};
    for (std::size_t n = 1; n < fields.size(); n += 2) {
        std::size_t consumed{};
        const auto weight = round_to_single(LuaNumber::from_repr(ActiveBackend::parse_prefix(fields[n], consumed)));
        if (!consumed || !(weight > 0)) continue;
        total = round_to_single(total + weight);
        choices.push_back({fields[n - 1], total.repr});
    }
    return choices;
}

namespace {

constexpr std::string_view constants_path = "data/xml/gameconstants.xml";
constexpr std::string_view colour_prefix = "MP_Color_";

// The first active definition of a faction, as scene::faction_order and the
// team-colour table read it (a faction id may also name a game object).
[[nodiscard]] const data::Definition* faction_definition(const data::Catalog& catalog, const std::string_view id) {
    const data::Definition* source = nullptr;
    for (const data::Definition* definition : catalog.find_all(id)) {
        if (definition->category != data::Category::faction || !definition->active) continue;
        if (source == nullptr) source = definition; // find_all lists the strongest layer's first registration first
    }
    if (source != nullptr) data::tag_trace::object(source->root, source->id);
    return source;
}

[[nodiscard]] std::string text_of(const data::EffectiveObject& object, const std::string_view tag) {
    const auto* value = object.value(tag);
    return value == nullptr ? std::string{} : detail::trim(value->value.raw_text);
}

// A nonrepresentable position cannot safely participate in fixed-point geometry.
// Preserve the diagnostic and omit only this authored placement (class C).
[[nodiscard]] bool skip_bad_position(const assets::Placement& source, const std::string& path,
    std::vector<core::LoadNote>* notes) {
    if (!source.position) return false;
    if (scene::fixed_from_binary32(source.position->x) && scene::fixed_from_binary32(source.position->y)
        && scene::fixed_from_binary32(source.position->z)) return false;
    if (notes) {
        core::LoadNote note;
        note.code = "EAWR-LOAD-0452";
        note.file = path;
        note.layer.mod_id = source.key.map.layer_id;
        note.object = "TED record " + std::to_string(source.key.record_ordinal);
        note.tag = "position";
        note.authored_value = assets::describe_source_vec3(*source.position);
        note.action = core::LoadAction::skipped_placement;
        note.effective_value = "omitted";
        note.diagnostic_code = std::string(diagnostic_codes::input);
        note.message = note.object + " position does not convert to Q24";
        notes->push_back(std::move(note));
    }
    return true;
}

[[nodiscard]] bool skip_bad_orientation(const assets::Placement& source, const std::string& path,
    std::vector<core::LoadNote>* notes) {
    if (!source.orientation_degrees || (source.orientation_status != assets::OrientationStatus::yaw_only
            && source.orientation_status != assets::OrientationStatus::three_axis)) return false;
    const auto& value = *source.orientation_degrees;
    if (scene::fixed_from_binary32(value.x) && scene::fixed_from_binary32(value.y)
        && scene::fixed_from_binary32(value.z)) return false;
    if (notes) {
        core::LoadNote note;
        note.code = "EAWR-LOAD-0453";
        note.file = path;
        note.layer.mod_id = source.key.map.layer_id;
        note.object = "TED record " + std::to_string(source.key.record_ordinal);
        note.tag = "orientation";
        note.authored_value = assets::describe_source_vec3(value);
        note.action = core::LoadAction::skipped_placement;
        note.effective_value = "omitted";
        note.diagnostic_code = std::string(diagnostic_codes::input);
        note.message = note.object + " orientation does not convert to Q24";
        notes->push_back(std::move(note));
    }
    return true;
}

[[nodiscard]] core::Result<MapPlacement> placement_facts(
    const assets::Placement& source,
    const data::Catalog& catalog,
    const std::vector<StartFaction>& factions,
    const bool land_map = false) {
    MapPlacement placement;
    placement.record = source.key.record_ordinal;
    if (source.hint) placement.hint = *source.hint;
    for (const auto& field : source.fields) {
        // WGT-121: the authored signed byte is independent of type branch retention.
        if (field.id == 11 && field.bytes.size() == 1) {
            const auto value = std::to_integer<std::uint8_t>(field.bytes.front());
            placement.enable_at_level = static_cast<std::int8_t>(value < 128U ? value : static_cast<int>(value) - 256);
        }
        if (field.id == 41 && field.bytes.size() == 1) placement.garrison_spawn = std::to_integer<std::uint8_t>(field.bytes.front()) != 0U;
        if (field.id != 2 || field.bytes.size() != 4) continue;
        std::uint32_t value{};
        for (std::size_t index = 0; index < 4; ++index) {
            value |= static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(field.bytes[index])) << (8U * index);
        }
        placement.owner_index = static_cast<std::int32_t>(value);
    }
    if (placement.owner_index && *placement.owner_index >= 0
        && static_cast<std::size_t>(*placement.owner_index) < factions.size()) {
        placement.owner_faction = factions[static_cast<std::size_t>(*placement.owner_index)].name;
    }
    if (source.position) {
        auto x = scene::fixed_from_binary32(source.position->x);
        auto y = scene::fixed_from_binary32(source.position->y);
        auto z = scene::fixed_from_binary32(source.position->z);
        if (!x || !y || !z) {
            return core::Result<MapPlacement>::failure(detail::error(diagnostic_codes::input,
                "TED record " + std::to_string(placement.record) + " position does not convert to Q24"));
        }
        placement.position = Vec3{x.value(), y.value(), z.value()};
    }
    if (source.orientation_degrees && (source.orientation_status == assets::OrientationStatus::yaw_only
            || source.orientation_status == assets::OrientationStatus::three_axis)) {
        auto roll = scene::fixed_from_binary32(source.orientation_degrees->x);
        auto pitch = scene::fixed_from_binary32(source.orientation_degrees->y);
        auto yaw = scene::fixed_from_binary32(source.orientation_degrees->z);
        if (!roll || !pitch || !yaw) {
            return core::Result<MapPlacement>::failure(detail::error(diagnostic_codes::input,
                "TED record " + std::to_string(placement.record) + " orientation does not convert to Q24"));
        }
        placement.orientation_degrees = Vec3{roll.value(), pitch.value(), yaw.value()};
    }
    if (source.type_candidates.empty()) {
        return core::Result<MapPlacement>::success(std::move(placement));
    }
    placement.type = source.type_candidates.front().logical_name;
    auto effective = catalog.resolve(placement.type, data::Category::game_object);
    if (!effective) {
        return core::Result<MapPlacement>::failure(effective.error());
    }
    const auto& object = effective.value();
    placement.element = object.type_name;
    if (!land_map) placement.map_load_spawns = map_load_spawns(object);
    placement.marker = scene::space_object_tags(object).marker;
    placement.lua_script = text_of(object, "Lua_Script");
    for (const auto tag : {"Behavior", "SpaceBehavior"}) for (const auto& behavior : detail::tokens(text_of(object, tag))) {
        if (land_map && detail::iequals(tag, "Behavior") && detail::iequals(behavior, "REINFORCEMENT_POINT")) placement.reinforcement_point = true;
        if (detail::iequals(behavior, "DUMMY_SPECIAL_WEAPON_SOURCE")) placement.special_weapon_source = true;
        if (detail::iequals(behavior, "DUMMY_TACTICAL_SUPER_WEAPON_TARGET")) placement.tactical_super_weapon_target = true;
        if (detail::iequals(tag, "Behavior") && detail::iequals(behavior, "MARKER")) placement.marker_behavior = true;
        if (detail::iequals(tag, "Behavior") && detail::iequals(behavior, "HINT")) placement.hint_behavior = true;
    }
    placement.ability_source = !land_map && (placement.marker || placement.marker_behavior)
        && units::authors_automatic_ability(object, sim::tactical::BattleDomain::space);
    placement.victory_relevant = detail::boolean(text_of(object, "Victory_Relevant")).value_or(false);
    if (placement.tactical_super_weapon_target) placement.death_by_tsw_replacements = detail::tokens(text_of(object, "Death_By_TSW_Replacements"));
    placement.hull = detail::number(text_of(object, "Tactical_Health"));
    placement.decoration = detail::retail_flag(text_of(object, "Is_Decoration"), false);
    placement.discardable = detail::retail_flag(text_of(object, "Is_Discardable"), true);
    placement.branched_discardable = detail::retail_flag(text_of(object, "Is_Branched_Map_Discardable"), true);
    placement.loads_when_faction_present = detail::retail_flag(text_of(object, "Loads_When_Faction_Present"), false);
    for (const auto& candidate : detail::tokens(text_of(object, "Marker_For_Specific_Object_Type"))) {
        MarkerCandidate entry;
        entry.type = candidate;
        if (auto resolved = catalog.resolve(candidate, data::Category::game_object)) {
            entry.affiliation = text_of(resolved.value(), "Affiliation");
        }
        placement.marker_for.push_back(std::move(entry));
    }
    return core::Result<MapPlacement>::success(std::move(placement));
}

core::Result<std::vector<LobbyColour>> palette_from_constants(const data::XmlNode& root) {
    using Result = core::Result<std::vector<LobbyColour>>;
    std::vector<LobbyColour> colours;
    // WSS-20: selector order is stable even when a mod reorders XML fields.
    constexpr std::array<std::string_view, multiplayer_colour_count> names{
        "Blue", "Red", "Green", "Orange", "Cyan", "Purple", "Yellow", "Gray", "Eight"};
    for (const auto suffix : names) {
        const auto name = std::string(colour_prefix) + std::string(suffix);
        const auto child = std::find_if(root.children.begin(), root.children.end(),
            [&](const auto& value) { return detail::iequals(value.name, name); });
        if (child == root.children.end()) return Result::failure(detail::error(diagnostic_codes::input, std::string(name) + " is missing"));
        data::tag_trace::used(*child);
        const auto rgb = detail::colour(child->raw_text);
        if (!rgb) return Result::failure(detail::error(diagnostic_codes::input, child->name + " is not an RGB colour"));
        colours.push_back({std::string(name), *rgb});
    }
    return Result::success(std::move(colours));
}

core::Result<MatchOptions> defaults_from_constants(const data::XmlNode& root) {
    using Result = core::Result<MatchOptions>;
    // #10518: an omitted constant keeps the code default (WGC-02): every flag on, every number zero.
    MatchOptions options;
    options.allow_random_events = true;
    options.win_condition = "0";
    std::string invalid;
    const auto read = [&](const std::string_view tag) -> std::optional<std::string> {
        const auto child = std::find_if(root.children.begin(), root.children.end(),
            [&](const auto& node) { return detail::iequals(node.name, tag); });
        if (child == root.children.end()) return std::nullopt;
        data::tag_trace::used(*child);
        return std::string(detail::trim(child->raw_text));
    };
    // AU-80..82, LSL-P1/P2: a default is read as the original reads any constant and never refuses the start:
    // empty or TBD keeps the code default, a number counts up to its first other character (text is 0).
    const auto flag = [&](const std::string_view tag, bool& value) {
        if (const auto text = read(tag)) value = data::retail::boolean(*text).value_or(value);
    };
    const auto integer = [&](const std::string_view tag, std::int32_t& value) {
        if (const auto text = read(tag))
            if (const auto parsed = data::retail::integer_value(*text)) value = parsed->value;
    };
    const auto number = [&](const std::string_view tag, Fixed& value) {
        if (const auto text = read(tag))
            if (const auto parsed = data::retail::float_value(*text)) value = parsed->value;
    };
    flag("MP_Default_Allow_Heroes", options.allow_heroes);
    flag("MP_Default_Allow_SuperWeapons", options.allow_superweapons);
    flag("MP_Default_Free_Starting_Units", options.free_starting_units);
    flag("MP_Default_Pre_Built_Base", options.pre_built_base);
    flag("MP_Default_Allow_Random_Events", options.allow_random_events);
    number("MP_Default_Credits", options.credits);
    integer("MP_Default_Start_Tech_Level", options.start_tech);
    integer("MP_Default_Max_Tech_Level", options.max_tech);
    integer("MP_Default_Game_Timer", options.game_timer);
    integer("MP_Default_Win_Condition_Int_Param", options.win_integer);
    integer("MP_Default_Allow_Auto_Resolve", options.auto_resolve);
    number("MP_Default_Win_Condition_Float_Param", options.win_float);
    if (const auto text = read("MP_Default_Win_Condition"); text && !data::retail::is_placeholder(*text))
        options.win_condition = *text;
    // Still required: the name behind the code's numeric default is not established.
    const auto tactical = read("MP_Default_Space_Tactical_Win_Condition");
    if (!tactical) invalid = "MP_Default_Space_Tactical_Win_Condition is missing";
    options.tactical_win_condition = tactical.value_or(std::string{});
    if (options.win_condition.empty() || options.tactical_win_condition.empty()) invalid = "Default victory condition is empty";
    if (!invalid.empty()) return Result::failure(detail::error(diagnostic_codes::input, invalid));
    return Result::success(std::move(options));
}

// GA-20: a type's effective Tech_Level, by the loaders' own rule for a single tag along the variant chain; 0 without the tag.
// Only this tag is read: the pass must not depend on the catalog's resolved objects, which a campaign load may have released.
// A chain whose base is missing ends there (CGS-13); a cycle has no answer. `layers` is the caller's buffer.
std::optional<std::int32_t> effective_tech_level(const data::Catalog& catalog, const std::string_view id,
    std::vector<const data::Definition*>& layers) {
    layers.clear();
    for (const auto* layer = catalog.find(id, data::Category::game_object); layer != nullptr;) {
        if (std::find(layers.begin(), layers.end(), layer) != layers.end()) return std::nullopt;
        layers.push_back(layer);
        const auto base = std::find_if(layer->root.children.begin(), layer->root.children.end(),
            [](const auto& child) { return detail::iequals(child.name, "Variant_Of_Existing_Type"); });
        if (base == layer->root.children.end()) break;
        const auto name = detail::trim(base->raw_text);
        if (name.empty()) break;
        layer = catalog.find(name, data::Category::game_object);
    }
    const auto* node = data::retail::single(layers, "Tech_Level");
    const auto level = node != nullptr ? data::retail::integer_value(node->raw_text) : std::nullopt;
    return level ? level->value : 0;
}

void catalog_type_names(StartInputs& inputs, const data::Catalog& catalog) {
    using Names = std::vector<std::pair<std::string, sim::tactical::TypeId>>;
    using Levels = std::vector<std::pair<sim::tactical::TypeId, std::int32_t>>;
    struct Row final { sim::tactical::TypeId id; std::optional<std::int32_t> level; const std::string* name; };
    const auto upper = [](std::string name) {
        for (auto& ch : name) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
        return name;
    };
    const auto admitted = [](const data::Definition& definition) {
        return definition.active && definition.namespace_winner && !definition.id.empty()
            && definition.category == data::Category::game_object;
    };
    auto names = std::make_shared<Names>();
    names->reserve(static_cast<std::size_t>(std::count_if(catalog.definitions().begin(), catalog.definitions().end(), admitted)));
    std::vector<Row> rows;
    rows.reserve(names->capacity());
    std::vector<const data::Definition*> layers;
    const data::tag_trace::Unrecorded index_read; // a catalog-wide index is no tag use of the types it lists
    for (const auto& definition : catalog.definitions()) {
        if (!admitted(definition)) continue;
        names->emplace_back(upper(definition.id), type_id(definition.id));
        rows.push_back({names->back().second, effective_tech_level(catalog, definition.id, layers), &definition.id});
    }
    std::sort(names->begin(), names->end(), [](const auto& left, const auto& right) { return left.first < right.first; });
    inputs.catalog_types = std::move(names);
    // Names that share a type id: the first definition in catalog order answers, as a placement takes the first candidate of
    // its CRC. The levels of all of them are kept by name, for the unit a battle's tables select instead (AG-12, ai_setup).
    std::stable_sort(rows.begin(), rows.end(), [](const Row& left, const Row& right) { return left.id < right.id; });
    auto levels = std::make_shared<Levels>();
    levels->reserve(rows.size());
    auto shared = std::make_shared<SharedIdTechLevels>();
    for (auto first = rows.begin(); first != rows.end();) {
        const auto last = std::find_if(first, rows.end(), [&](const Row& row) { return row.id != first->id; });
        if (first->level) levels->emplace_back(first->id, *first->level);
        if (last - first > 1)
            for (auto row = first; row != last; ++row) shared->emplace(upper(*row->name), row->level);
        first = last;
    }
    inputs.catalog_tech_levels = std::move(levels);
    inputs.shared_id_tech_levels = std::move(shared);
}

void purchase_policy_facts(StartInputs& inputs, const data::Catalog& catalog) {
    // WSS-29/30: resolved flags include inheritance; listing and AI use the same menu.
    for (const auto& definition : catalog.definitions()) {
        if (!definition.namespace_winner || definition.category != data::Category::game_object) continue;
        // SG-CLS-01: a mod's own element name takes the class its chain or tags give it, so it is resolved first.
        const bool own_label = !data::is_foc_object_class(definition.type_name);
        const auto class_is = [&](const std::string_view type_name, const auto&... names) {
            return (detail::iequals(type_name, names) || ...);
        };
        const auto fast_class = [&](const std::string_view type_name) {
            return std::pair{
                class_is(type_name, "Container", "HeroUnit", "Squadron", "HeroCompany", "UniqueUnit"),
                class_is(type_name, "UpgradeObject")};
        };
        auto classes = fast_class(definition.type_name);
        auto& [hero_type, upgrade_type] = classes;
        if (!own_label && !hero_type && !upgrade_type) continue;
        auto object = [&] {
            // This catalog index does not load each candidate's profile into the M2 scene.
            // Only the resolve is unrecorded; the policy flag reads below remain traced.
            const data::tag_trace::Unrecorded index_resolve;
            return catalog.resolve_shared(definition.id, data::Category::game_object);
        }();
        if (!object) continue;
        if (own_label) classes = fast_class(object.value()->type_name);
        if (!hero_type && !upgrade_type) continue;
        const auto enabled = [&](const std::string_view tag) {
            const auto* field = object.value()->value(tag);
            if (!field) return false;
            data::tag_trace::used(field->value);
            return detail::retail_flag(field->value.raw_text, false);
        };
        if (hero_type && enabled("Is_Named_Hero")) inputs.named_heroes.push_back(type_id(definition.id));
        if (upgrade_type && enabled("Is_Skirmish_Tactical_Super_Weapon")) inputs.superweapons.push_back(type_id(definition.id));
    }
    for (auto* types : {&inputs.named_heroes, &inputs.superweapons}) {
        std::sort(types->begin(), types->end());
        types->erase(std::unique(types->begin(), types->end()), types->end());
    }
}

} // namespace

namespace {

// The record the data-identity digest hashes for a path: a Revised presentation file is replaced by its lower layer,
// or omitted when none exists. The sound-name set reads exactly these bytes, registries and their includes alike.
[[nodiscard]] std::optional<vfs::AssetRecord> digest_selected_record(const vfs::Vfs& filesystem, const std::string_view path) {
    auto selected = filesystem.stat(path);
    if (!selected) return std::nullopt;
    if (selected.value().layer_id == vfs::revised_layer_id
        && std::find(vfs::revised_presentation_xml.begin(), vfs::revised_presentation_xml.end(), selected.value().canonical_path)
            != vfs::revised_presentation_xml.end()) {
        auto candidates = filesystem.candidates(selected.value().canonical_path);
        if (!candidates) return std::nullopt;
        const auto lower = std::find_if(candidates.value().begin(), candidates.value().end(), [](const auto& item) {
            return item.layer_id != vfs::revised_layer_id;
        });
        if (lower == candidates.value().end()) return std::nullopt;
        return *lower;
    }
    return selected.value();
}

} // namespace

std::set<std::string> identity_sfx_event_names(const vfs::Vfs& filesystem) {
    std::set<std::string> names;
    for (const std::string_view path : {"data/xml/sfxeventfiles.xml", "data/xml/sfxeventfilesadditions.xml"}) {
        const auto selected = digest_selected_record(filesystem, path);
        if (!selected) continue;
        auto registry = data::load_document(filesystem, *selected);
        if (!registry || !core::iequals(registry.value().root.name, "SFXEvent_Files")) continue;
        for (const auto& entry : registry.value().root.children) {
            if (!core::iequals(entry.name, "File")) continue;
            const auto include = data::registry_include_path(path, entry.raw_text);
            const auto included = digest_selected_record(filesystem, include);
            if (!included) continue;
            auto document = data::load_document(filesystem, *included);
            if (!document) continue;
            for (const auto& event : document.value().root.children) {
                for (const auto& attribute : event.attributes) {
                    if (core::iequals(attribute.name, "Name") && !core::trim_view(attribute.value).empty())
                        names.insert(core::to_upper(core::trim_view(attribute.value)));
                }
            }
        }
    }
    return names;
}


core::Result<MatchOptions> read_match_defaults(const vfs::Vfs& filesystem) {
    auto constants = data::load_document(filesystem, constants_path);
    if (!constants) return core::Result<MatchOptions>::failure(constants.error());
    return read_match_defaults(constants.value().root);
}

core::Result<MatchOptions> read_match_defaults(const data::XmlNode& constants) {
    data::tag_trace::document(constants);
    return defaults_from_constants(constants);
}

core::Result<CreditsBounds> read_credits_bounds(const vfs::Vfs& filesystem) {
    using Result = core::Result<CreditsBounds>;
    auto constants = data::load_document(filesystem, constants_path);
    if (!constants) return Result::failure(constants.error());
    return read_credits_bounds(constants.value().root);
}

core::Result<CreditsBounds> read_credits_bounds(const data::XmlNode& root) {
    using Result = core::Result<CreditsBounds>;
    data::tag_trace::document(root);
    CreditsBounds bounds;
    std::string invalid;
    const auto read = [&](const std::string_view tag, std::int64_t& value) {
        const auto child = std::find_if(root.children.begin(), root.children.end(),
            [&](const auto& node) { return detail::iequals(node.name, tag); });
        if (child == root.children.end()) { invalid = std::string(tag) + " is missing"; return; }
        data::tag_trace::used(*child);
        const auto parsed = detail::number(detail::trim(child->raw_text));
        if (!parsed) { invalid = std::string(tag) + " is not a number"; return; }
        value = parsed->trunc_to_integer();
    };
    read("Min_Skirmish_Credits", bounds.minimum);
    read("Max_Skirmish_Credits", bounds.maximum);
    if (invalid.empty() && (bounds.minimum < 0 || bounds.maximum < bounds.minimum))
        invalid = "Min_Skirmish_Credits and Max_Skirmish_Credits do not form a range";
    if (!invalid.empty()) return Result::failure(detail::error(diagnostic_codes::input, invalid));
    return Result::success(bounds);
}

core::Result<std::vector<LobbyColour>> read_lobby_colours(const vfs::Vfs& filesystem) {
    using Result = core::Result<std::vector<LobbyColour>>;
    auto constants = data::load_document(filesystem, constants_path);
    if (!constants) return Result::failure(constants.error());
    return read_lobby_colours(constants.value().root);
}

core::Result<std::vector<LobbyColour>> read_lobby_colours(const data::XmlNode& constants) {
    data::tag_trace::document(constants);
    return palette_from_constants(constants);
}

std::optional<std::pair<std::uint32_t, std::uint32_t>> declared_extent_bits(
    const std::span<const std::uint8_t> ted, const assets::Map& map) {
    const auto& extents = map.declared_extents;
    if (!extents) return std::nullopt;
    // Each extent is a mini: its id byte, its size byte (4), then the binary32 payload, read as a
    // little-endian bit pattern (the simulation boundary keeps floating types out of the setup).
    const auto bits = [&](const std::uint64_t offset, const std::uint8_t id) -> std::optional<std::uint32_t> {
        if (offset + 6 > ted.size() || ted[offset] != id || ted[offset + 1] != 4U) return std::nullopt;
        const auto payload = offset + 2;
        return static_cast<std::uint32_t>(ted[payload]) | (static_cast<std::uint32_t>(ted[payload + 1]) << 8)
            | (static_cast<std::uint32_t>(ted[payload + 2]) << 16) | (static_cast<std::uint32_t>(ted[payload + 3]) << 24);
    };
    const auto first = bits(extents->first_byte_offset, extents->first_field_id);
    const auto second = bits(extents->second_byte_offset, extents->second_field_id);
    if (!first || !second) return std::nullopt;
    return std::pair{*first, *second};
}

MapBoundsBits map_bounds_bits(const assets::Map& map) {
    const assets::RawChunk* record = nullptr;
    for (const auto& root : map.chunks) {
        if (root.id != 1U) continue;
        for (const auto& child : root.children) {
            if (child.id == 259U && !child.group) record = &child;
        }
    }
    MapBoundsBits result;
    if (record == nullptr) return result;
    const auto corner = [&](const std::uint8_t id) -> std::optional<std::array<std::uint32_t, 3>> {
        const auto mini = detail::mini_of(record->payload, id);
        if (!mini || mini->size() != 12U) return std::nullopt;
        std::array<std::uint32_t, 3> values{};
        for (std::size_t axis = 0; axis < values.size(); ++axis) {
            const auto bits = detail::binary32_bits(*mini, axis);
            if (!bits) return std::nullopt;
            values[axis] = *bits;
        }
        return values;
    };
    const auto box = [&](const std::uint8_t low, const std::uint8_t high) -> std::optional<std::array<std::uint32_t, 4>> {
        const auto minimum = corner(low);
        const auto maximum = corner(high);
        if (!minimum || !maximum) return std::nullopt;
        return std::array<std::uint32_t, 4>{(*minimum)[0], (*minimum)[1], (*maximum)[0], (*maximum)[1]};
    };
    result.map_box = box(4, 5);
    // GS-10a: a camera box of six zeros (either sign) is no camera box.
    const auto camera_low = corner(7);
    const auto camera_high = corner(8);
    const auto zero = [](const std::array<std::uint32_t, 3>& values) {
        return std::all_of(values.begin(), values.end(), [](const std::uint32_t bits) { return (bits & 0x7FFFFFFFU) == 0U; });
    };
    if (camera_low && camera_high && !(zero(*camera_low) && zero(*camera_high))) result.camera_box = box(7, 8);
    const auto land_low = corner(5);
    const auto land_high = corner(6);
    if (land_low && land_high && !zero(*land_low) && !zero(*land_high))
        result.land_camera_box = std::array<std::uint32_t, 6>{(*land_low)[0], (*land_low)[1], (*land_low)[2],
            (*land_high)[0], (*land_high)[1], (*land_high)[2]};
    return result;
}

std::optional<CameraBoxBits> camera_box_bits(const MapBoundsBits& bounds) noexcept {
    if (bounds.camera_box) return CameraBoxBits{*bounds.camera_box, false};
    if (bounds.map_box) return CameraBoxBits{*bounds.map_box, true};
    return std::nullopt;
}

namespace {
bool valid_map_path(const std::string_view path) {
    const auto prefix = path.starts_with("data/art/maps/") ? std::string_view("data/art/maps/")
        : std::string_view("data/custommaps/");
    return path.starts_with(prefix) && path.ends_with(".ted")
        && path.find_first_of("/\\", prefix.size()) == std::string_view::npos
        && path.find("..") == std::string_view::npos;
}

core::Result<void> validate_map_path(const std::string& map_path) {
    if (valid_map_path(map_path)) return core::Result<void>::success();
    return core::Result<void>::failure(detail::error(diagnostic_codes::fixture,
        "skirmish map must be a logical data/art/maps/*.ted or data/custommaps/*.ted path"));
}

core::Result<void> validate_fixture_lobby(const std::string& map_path,
    const std::span<const LobbySlot> slots, const data::Catalog& catalog) {
    using Result = core::Result<void>;
    if (auto valid = validate_map_path(map_path); !valid) return valid;
    // ADR-023: fixture handoff also serves network matches. The local dialog
    // keeps its eight-row limit; the loaded map capacity is checked below.
    if (slots.size() < 2 || slots.size() > sim::max_match_seats) {
        return Result::failure(detail::error(diagnostic_codes::fixture,
            "space skirmish requires two to nine players within the authored map capacity"));
    }
    const auto playable_factions = setup_factions(catalog);
    for (const auto& slot : slots) {
        if (slot.slot == 0 || slot.slot > sim::tactical::max_players || slot.team >= sim::tactical::max_players) {
            return Result::failure(detail::error(diagnostic_codes::fixture, "skirmish slot or team is out of range"));
        }
        const auto* faction = faction_definition(catalog, slot.faction);
        if (!faction) return Result::failure(detail::error(diagnostic_codes::fixture,
            "skirmish faction is not defined: " + slot.faction));
        const bool playable = std::any_of(playable_factions.begin(), playable_factions.end(), [&](const auto& entry) {
            return detail::iequals(entry.name, slot.faction);
        });
        if (!playable) return Result::failure(detail::error(diagnostic_codes::fixture,
            "skirmish slot faction must be playable: " + slot.faction));
    }
    return Result::success();
}

core::Result<void> read_start_factions(StartInputs& inputs, const data::Catalog& catalog) {
    using Result = core::Result<void>;
    const auto playable_factions = setup_factions(catalog);
    for (const std::string& name : scene::faction_order(catalog)) {
        StartFaction faction;
        faction.name = name;
        if (const auto* definition = faction_definition(catalog, name)) {
            const auto flag = [&](const std::string_view tag) {
                bool value = false;
                for (const auto& child : definition->root.children) {
                    if (!detail::iequals(child.name, tag)) continue;
                    data::tag_trace::used(child);
                    value = detail::retail_flag(child.raw_text, value);
                }
                return value;
            };
            faction.playable = std::any_of(playable_factions.begin(), playable_factions.end(), [&](const auto& entry) {
                return detail::iequals(entry.name, name);
            });
            faction.multiplayer_player = flag("Create_Player_In_Multiplayer_Games");
            faction.neutral = flag("Is_Neutral");
            faction.can_control_planets = flag("Can_Control_Planets");
            for (const auto& child : definition->root.children) {
                for (std::size_t index = 0; index < 2; ++index) {
                    const auto tag = index == 0 ? "Standalone_Space_Maps_Special_Weapon_A" : "Standalone_Space_Maps_Special_Weapon_B";
                    if (detail::iequals(child.name, tag)) {
                        data::tag_trace::used(child);
                        faction.standalone_special_weapons[index] = detail::trim(child.raw_text);
                    }
                }
                if (detail::iequals(child.name, "Basic_AI")) {
                    data::tag_trace::used(child);
                    faction.basic_ai = detail::trim(child.raw_text);
                }
                if (detail::iequals(child.name, "Space_Retreat_Flight_Move_Increment")) {
                    data::tag_trace::used(child);
                    if (const auto value = data::retail::float_value(child.raw_text); value && value->value.raw() >= 0)
                        faction.flight_step = value->value;
                }
                if (!detail::iequals(child.name, "Space_Tactical_Unit_Cap")) continue;
                if (const auto value = data::retail::integer_value(child.raw_text); value && value->value >= 0)
                    faction.space_unit_cap = static_cast<std::uint32_t>(value->value);
            }
        }
        const auto resolved = catalog.resolve(name, data::Category::faction);
        if (resolved) {
            auto& relations = faction.relations.emplace();
            for (const auto& [tag, list] : {std::pair{"Allies", &relations.allies}, std::pair{"Enemies", &relations.enemies}}) {
                const auto* field = resolved.value().value(tag);
                if (!field || data::retail::is_placeholder(field->value.raw_text)) continue;
                data::tag_trace::used(field->value);
                *list = detail::tokens(field->value.raw_text);
            }
            const auto read_pair = [&](const char* tag, StartFaction::CorruptionPair& pair) -> Result {
                const auto* field = resolved.value().value(tag);
                if (!field || data::retail::is_placeholder(field->value.raw_text)) return Result::success(); // AU-80
                data::tag_trace::used(field->value);
                const auto values = detail::tokens(field->value.raw_text);
                if (values.size() != pair.size()) return Result::failure(detail::error(diagnostic_codes::input,
                    "faction corruption multiplier needs two numbers: " + name + "/" + tag));
                for (std::size_t i = 0; i < pair.size(); ++i) {
                    pair[i] = data::retail::float_value(values[i]).value_or(data::retail::FloatValue{}).value; // LSL-P1
                }
                return Result::success();
            };
            for (const auto& [tag, pair] : std::array{
                    std::pair{"Corruption_Tactical_Production_Price_Multipliers", &faction.corruption_production_price},
                    std::pair{"Corruption_Tactical_Production_Time_Multipliers", &faction.corruption_production_time},
                    std::pair{"Corruption_Tactical_Build_Pad_Price_Multipliers", &faction.corruption_pad_price}}) {
                if (auto read = read_pair(tag, *pair); !read) return read;
            }
        }
        const auto* mapping = resolved ? resolved.value().value("Multiplayer_Beacon_Type") : nullptr;
        if (mapping) {
            data::tag_trace::used(mapping->value);
            const auto beacon_name = detail::trim(mapping->value.raw_text);
            auto beacon = catalog.resolve(beacon_name, data::Category::game_object);
            const auto* lifetime = beacon ? beacon.value().value("Beacon_Lifetime_In_Secs") : nullptr;
            if (!lifetime) return Result::failure(detail::error(diagnostic_codes::input,
                "faction beacon has no resolved lifetime: " + beacon_name));
            data::tag_trace::used(lifetime->value);
            const auto seconds = detail::number(lifetime->value.raw_text);
            const auto frames = seconds ? sim::math::multiply(*seconds,
                sim::math::Fixed::from_raw(sim::tactical::logical_frames_per_second * sim::math::Fixed::scale))
                : core::Result<sim::math::Fixed>::failure(detail::error(diagnostic_codes::input, "invalid beacon lifetime"));
            if (!frames || frames.value().raw() < 0 || frames.value().raw()
                > static_cast<std::int64_t>(sim::tactical::max_ticks) * sim::math::Fixed::scale)
                return Result::failure(detail::error(diagnostic_codes::input, "invalid faction beacon lifetime"));
            const auto rounded = (frames.value().raw() + sim::math::Fixed::scale / 2) / sim::math::Fixed::scale;
            if (rounded == 0) return Result::failure(detail::error(diagnostic_codes::input, "beacon lifetime rounds to zero"));
            faction.beacon = sim::tactical::TacticalSetup::BeaconRule{0, type_id(beacon_name), static_cast<std::uint32_t>(rounded)};
        }
        inputs.factions.push_back(std::move(faction));
    }
    return Result::success();
}

core::Result<void> read_start_rules(StartInputs& inputs, const std::span<const LobbySlot> slots,
    const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    using Result = core::Result<void>;
    for (const auto& slot : slots) {
        bool known = false;
        for (const auto& entry : inputs.faction_forces) known = known || detail::iequals(entry.faction, slot.faction);
        if (known) continue;
        const auto* definition = faction_definition(catalog, slot.faction);
        if (definition == nullptr) {
            return Result::failure(detail::error(diagnostic_codes::input, "faction " + slot.faction + " is not defined"));
        }
        FactionForces forces;
        forces.faction = definition->id;
        for (const auto& child : definition->root.children) {
            if (detail::iequals(child.name, "Space_Skirmish_AI_Default_Forces")) {
                data::tag_trace::used(child);
                forces.space_skirmish_default_forces = detail::tokens(child.raw_text);
            }
            if (detail::iequals(child.name, "Garrison_Reinforcement_Delay_Seconds")
                && !data::retail::is_placeholder(child.raw_text)) { // AU-80
                data::tag_trace::used(child);
                const auto seconds = data::retail::float_value(child.raw_text);
                const auto frames = seconds ? sim::math::multiply(seconds->value,
                    sim::math::Fixed::from_raw(30 * sim::math::Fixed::scale))
                    : core::Result<sim::math::Fixed>::failure(detail::error(diagnostic_codes::input, "invalid garrison delay"));
                if (!frames || frames.value().raw() < 0
                    || frames.value().raw() / sim::math::Fixed::scale > std::numeric_limits<std::uint32_t>::max()) {
                    return Result::failure(detail::error(diagnostic_codes::input, "invalid faction garrison reinforcement delay"));
                }
                forces.garrison_delay_frames = static_cast<std::uint32_t>(frames.value().raw() / sim::math::Fixed::scale);
            }
        }
        inputs.faction_forces.push_back(std::move(forces));
    }

    auto constants = data::load_document(filesystem, constants_path);
    if (!constants) return Result::failure(constants.error());
    data::tag_trace::document(constants.value().root);
    auto palette = palette_from_constants(constants.value().root);
    if (!palette) return Result::failure(palette.error());
    inputs.lobby_colours = std::move(palette).value();
    auto defaults = defaults_from_constants(constants.value().root);
    if (!defaults) return Result::failure(defaults.error());
    inputs.match_defaults = std::move(defaults).value();
    catalog_type_names(inputs, catalog);
    inputs.sfx_event_names = std::make_shared<const std::set<std::string>>(identity_sfx_event_names(filesystem));
    purchase_policy_facts(inputs, catalog);
    // #10518: an omitted land fog constant keeps the code default (WGC-02).
    inputs.land_fog_cell_size = sim::math::Fixed::from_raw(20 * sim::math::Fixed::scale);
    inputs.land_fog_regrow_seconds = sim::math::Fixed::from_raw(5 * sim::math::Fixed::scale);
    for (const auto& child : constants.value().root.children) {
        if (detail::iequals(child.name, "MP_Default_Land_Tactical_Win_Condition")) {
            if (inputs.tables && inputs.tables->domain == sim::tactical::BattleDomain::land) {
                data::tag_trace::used(child);
                const auto selected = sim::tactical::parse_land_victory_condition(detail::trim(child.raw_text));
                if (selected) inputs.land_victory_condition = selected.value();
            }
            continue;
        }
        // WBF-08: the authored space default selects the installed condition.
        if (detail::iequals(child.name, "MP_Default_Space_Tactical_Win_Condition")) {
            data::tag_trace::used(child);
            const auto selected = sim::tactical::parse_victory_condition(detail::trim(child.raw_text));
            if (!selected) return Result::failure(selected.error());
            inputs.space_victory_condition = selected.value();
            continue;
        }
        // #495: the fog grid's constants; the last entry wins, as the game reads them.
        if (detail::iequals(child.name, "DesiredSpaceFOWCellSize") || detail::iequals(child.name, "SpaceFOWRegrowTime")) {
            data::tag_trace::used(child);
            if (data::retail::is_placeholder(child.raw_text)) continue; // AU-80
            const auto value = data::retail::float_value(child.raw_text);
            if (!value || value->value.raw() <= 0) {
                return Result::failure(detail::error(diagnostic_codes::input, child.name + " is not a positive number"));
            }
            (detail::iequals(child.name, "DesiredSpaceFOWCellSize") ? inputs.fog_cell_size : inputs.fog_regrow_seconds) =
                value->value;
            continue;
        }
        // LC-85: the land twins, last entry wins. Only a land start uses them, so a value that is not a positive
        // number is kept as zero here and refused by land_fog_rules; a space start never fails on it.
        if (detail::iequals(child.name, "DesiredLandFOWCellSize") || detail::iequals(child.name, "LandFOWRegrowTime")) {
            data::tag_trace::used(child);
            if (data::retail::is_placeholder(child.raw_text)) continue; // AU-80
            const auto value = data::retail::float_value(child.raw_text);
            (detail::iequals(child.name, "DesiredLandFOWCellSize") ? inputs.land_fog_cell_size : inputs.land_fog_regrow_seconds) =
                value && value->value.raw() > 0 ? value->value : sim::math::Fixed{};
            continue;
        }
    }
    return Result::success();
}
} // namespace

// Setup retains the same admission diagnostics, but validates content-wide
// facts once. Full fixtures, data identities and start inputs remain per launch.
detail::SetupContentChecks detail::inspect_setup_content(const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    SetupContentChecks checks;
    StartInputs common;
    // Validate the same effective reads and module names once; launch alone
    // hashes the full script/XML closure. No identity is needed by a map picker.
    auto identity = read_data_identity_impl(filesystem, false);
    if (!identity) checks.before_placements = identity.error();
    else if (auto factions = read_start_factions(common, catalog); !factions) checks.before_placements = factions.error();
    if (!checks.before_placements) {
        // K-02 (#1705): no faction is picked yet, so only the shared rules are read here. The chosen factions' own
        // forces are read, and refused by name, at Start.
        if (auto rules = read_start_rules(common, {}, filesystem, catalog); !rules)
            checks.after_placements = rules.error();
    }
    return checks;
}

core::Result<std::vector<MapPlacement>> detail::inspect_setup_placements(const assets::Map& map,
    const std::string& path, const data::Catalog& catalog, const SetupContentChecks& checks) {
    using Result = core::Result<std::vector<MapPlacement>>;
    if (auto valid = validate_map_path(path); !valid) return Result::failure(valid.error());
    // K-02 (#1705): the list asks what the map can hold, not whether the stock Rebel and Empire exist. Any two
    // seats on two teams ask it; the factions of the selected rows are checked at Start (validate_fixture_lobby).
    if (setup_factions(catalog).empty()) return Result::failure(error(diagnostic_codes::fixture,
        "no faction is marked playable (Is_Playable)"));
    if (map.kind != assets::MapKind::space) return Result::failure(error(diagnostic_codes::fixture,
        "skirmish map must be a space map"));
    std::array<LobbySlot, 2> seats;
    for (std::uint32_t index = 0; index < seats.size(); ++index) {
        seats[index].slot = index + 1U;
        seats[index].team = index;
    }
    if (auto valid = validate_setup_slots(seats, map.lobby, false); !valid) return Result::failure(valid.error());
    if (checks.before_placements) return Result::failure(*checks.before_placements);
    std::vector<MapPlacement> placements;
    // The picker consumes marker facts, never owner-faction or combat state.
    const std::vector<StartFaction> factions;
    for (const auto& source : map.placements) {
        if (skip_bad_position(source, path, nullptr) || skip_bad_orientation(source, path, nullptr)) continue;
        auto placement = placement_facts(source, catalog, factions);
        if (!placement && placement.error().code == data::diagnostic_codes::variant_missing_base) continue;
        if (!placement) return Result::failure(placement.error());
        placements.push_back(std::move(placement).value());
    }
    if (checks.after_placements) return Result::failure(*checks.after_placements);
    return Result::success(std::move(placements));
}

core::Result<Fixture> fixture_from_options(
    const FixtureOptions& options, const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    using Result = core::Result<Fixture>;
    // #3776 L3: a land setup starts through build_land_start; the space and network paths refuse it by name.
    if (options.domain == sim::tactical::BattleDomain::land)
        return Result::failure(detail::error(diagnostic_codes::fixture,
            "Land battles are not supported here yet; network play for land battles comes later."));
    Fixture fixture = m2_fixture();
    if (options.map) {
        fixture.map = *options.map;
        std::transform(fixture.map.begin(), fixture.map.end(), fixture.map.begin(), [](const char c) {
            if (c == '\\') return '/';
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        });
    }
    if (options.slots) fixture.slots = *options.slots;
    if (options.seed) fixture.seed = *options.seed;
    if (options.victory_condition) {
        if (*options.victory_condition != sim::tactical::VictoryCondition::enemy_starbase_destroyed
            && *options.victory_condition != sim::tactical::VictoryCondition::all_enemy_units_destroyed) {
            return Result::failure(detail::error(diagnostic_codes::fixture, "unsupported space victory condition"));
        }
        fixture.victory_condition = options.victory_condition;
    }
    fixture.match = options.match;
    fixture.cheats_permitted = options.cheats_permitted;
    fixture.space_fleet_grouping = options.space_fleet_grouping;
    if (auto valid = validate_fixture_lobby(fixture.map, fixture.slots, catalog); !valid)
        return Result::failure(valid.error());
    auto record = filesystem.stat(fixture.map);
    if (!record) return Result::failure(record.error());
    auto bytes = filesystem.open(fixture.map);
    if (!bytes) return Result::failure(bytes.error());
    auto map = assets::load_map(bytes.value(), assets::source_from(record.value()), assets::object_type_catalog(catalog));
    if (!map) return Result::failure(map.error());
    if (map.value().kind != assets::MapKind::space) return Result::failure(detail::error(diagnostic_codes::fixture,
        "skirmish map must be a space map"));
    if (auto valid = validate_setup_slots(fixture.slots, map.value().lobby, false); !valid)
        return Result::failure(detail::error(diagnostic_codes::fixture, fixture.map + ": " + valid.error().message));
    if (map.value().lobby.new_markers != true) {
        if (auto valid = detail::validate_legacy_setup(fixture.slots, scene::faction_order(catalog), fixture.map); !valid)
            return Result::failure(valid.error());
    }
    const auto hash = core::sha256_hex(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size()));
    // K-03 (#1705): only the default fixture is pinned to the stock bytes. A start that names its map takes the
    // effective file, a mod's override included; its hash goes into the fixture and the match identity below.
    if (!options.map && hash != m2_fixture().map_sha256) {
        return Result::failure(detail::error(diagnostic_codes::fixture, "pinned M2 map SHA-256 differs"));
    }
    fixture.map_sha256 = hash;
    return Result::success(std::move(fixture));
}

core::Result<Fixture> placed_fixture(const std::string_view map, PlacedForces forces, const std::uint64_t seed,
    const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    using Result = core::Result<Fixture>;
    Fixture fixture;
    fixture.map = std::string(map);
    if (!valid_map_path(fixture.map)) {
        return Result::failure(detail::error(diagnostic_codes::fixture,
            "demo map must be a logical data/art/maps/*.ted or data/custommaps/*.ted path"));
    }
    auto record = filesystem.stat(fixture.map);
    if (!record) return Result::failure(record.error());
    auto bytes = filesystem.open(fixture.map);
    if (!bytes) return Result::failure(bytes.error());
    auto parsed = assets::load_map(bytes.value(), assets::source_from(record.value()), assets::object_type_catalog(catalog));
    if (!parsed) return Result::failure(parsed.error());
    if (parsed.value().kind != assets::MapKind::space) {
        return Result::failure(detail::error(diagnostic_codes::fixture, "demo map must be a space map"));
    }
    fixture.map_sha256 = core::sha256_hex(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size()));
    fixture.seed = seed;
    fixture.pre_built_base = false;
    fixture.free_starting_units = false;
    fixture.victory_condition = sim::tactical::VictoryCondition::none; // MAT-17
    fixture.placed = std::move(forces);
    return Result::success(std::move(fixture));
}

core::Result<sim::tactical::MapBox> map_box_of(
    const vfs::Vfs& filesystem, const data::Catalog& catalog, const std::string_view map_path) {
    using Result = core::Result<sim::tactical::MapBox>;
    const std::string path(map_path);
    auto record = filesystem.stat(path);
    if (!record) return Result::failure(record.error());
    auto bytes = filesystem.open(path);
    if (!bytes) return Result::failure(bytes.error());
    auto map = assets::load_map(bytes.value(), assets::source_from(record.value()), assets::object_type_catalog(catalog));
    if (!map) return Result::failure(map.error());
    const std::span<const std::uint8_t> octets(
        reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size());
    auto box = map_box_of_extents(declared_extent_bits(octets, map.value()));
    box.move_bounds = detail::move_bounds_of(map_bounds_bits(map.value()));
    return Result::success(box);
}

core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture,
    const vfs::Vfs& filesystem,
    const data::Catalog& catalog,
    const units::UnitTables& tables) {
    std::optional<DataIdentity> identity;
    return read_start_inputs(fixture, filesystem, catalog, tables, identity);
}

core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture,
    const vfs::Vfs& filesystem,
    const data::Catalog& catalog,
    const units::UnitTables& tables,
    std::optional<DataIdentity>& identity) {
    if (!identity) {
        auto read = read_data_identity(filesystem);
        if (!read) return core::Result<StartInputs>::failure(read.error());
        identity = std::move(read).value();
    }
    return read_start_inputs(fixture, filesystem, catalog, tables, *identity);
}

core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture,
    const vfs::Vfs& filesystem,
    const data::Catalog& catalog,
    const units::UnitTables& tables,
    const DataIdentity& identity) {
    CampaignStartInputsCache cache;
    return read_start_inputs(fixture, filesystem, catalog, tables, identity, cache);
}

core::Result<StartInputs> read_start_inputs(
    const Fixture& fixture,
    const vfs::Vfs& filesystem,
    const data::Catalog& catalog,
    const units::UnitTables& tables,
    const DataIdentity& identity,
    CampaignStartInputsCache& cache) {
    using Result = core::Result<StartInputs>;
    // Recording retains all loader visits even when the caller reuses a cache.
    const bool reuse = cache.common.has_value() && !data::tag_trace::enabled();
    StartInputs inputs = reuse ? *cache.common : StartInputs{};
    inputs.map = fixture.map;
    inputs.fitted_space_fog = fixture.fitted_space_fog;
    inputs.tables = &tables;

    inputs.script_manifest_digest = identity.script_manifest_digest;
    inputs.ai_data_digest = identity.ai_data_digest;
    if (!reuse) inputs.difficulty = load_difficulty_table(filesystem);

    auto record = filesystem.stat(fixture.map);
    if (!record) return Result::failure(record.error());
    auto bytes = filesystem.open(fixture.map);
    if (!bytes) return Result::failure(bytes.error());
    const std::span<const std::uint8_t> octets(
        reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size());
    inputs.map_sha256 = core::sha256_hex(octets);
    auto types = cache.object_types ? assets::ObjectTypeCatalog{} : assets::object_type_catalog(catalog);
    const auto& object_types = cache.object_types ? *cache.object_types : types;
    std::optional<assets::Map> own_map;
    if (!cache.decoded_map) {
        auto decoded = assets::load_map(bytes.value(), assets::source_from(record.value()), object_types);
        if (!decoded) return Result::failure(decoded.error());
        own_map = std::move(decoded).value();
    }
    const assets::Map& map = cache.decoded_map ? *cache.decoded_map : *own_map;
    inputs.map_extents = declared_extent_bits(octets, map);
    inputs.map_bounds = map_bounds_bits(map);
    inputs.new_markers = map.lobby.new_markers == true;

    if (!reuse) {
        if (auto factions = read_start_factions(inputs, catalog); !factions)
            return Result::failure(factions.error());
    }
    const units::FootprintTypeSelection selection(tables);
    for (const auto& source : map.placements) {
        if (skip_bad_position(source, fixture.map, &inputs.placement_load_notes)
            || skip_bad_orientation(source, fixture.map, &inputs.placement_load_notes)) continue;
        if (source.type_resolution == assets::TypeResolution::collision && !source.type_candidates.empty()) {
            core::LoadNote note;
            note.code = "EAWR-LOAD-0455";
            note.file = fixture.map;
            note.layer.mod_id = source.key.map.layer_id;
            note.object = "TED record " + std::to_string(source.key.record_ordinal);
            note.tag = "type_crc";
            note.authored_value = std::to_string(*source.type_crc);
            note.action = core::LoadAction::accepted;
            note.effective_value = source.type_candidates.front().logical_name;
            note.diagnostic_code = std::string(diagnostic_codes::input);
            note.message = "colliding placement type CRC uses the first catalog definition";
            inputs.placement_load_notes.push_back(std::move(note));
        }
        auto placement = placement_facts(source, catalog, inputs.factions, map.kind == assets::MapKind::land);
        if (!placement && placement.error().code == data::diagnostic_codes::variant_missing_base) {
            core::LoadNote note;
            note.code = placement.error().code;
            note.file = placement.error().logical_path.value_or(fixture.map);
            note.line = placement.error().line;
            note.object = source.type_candidates.front().logical_name;
            if (const auto* definition = catalog.find(note.object, data::Category::game_object))
                note.layer.mod_id = definition->root.source.layer_id;
            note.tag = "Variant_Of_Existing_Type";
            note.authored_value = note.object;
            note.action = core::LoadAction::skipped_placement;
            note.effective_value = "left out";
            note.diagnostic_code = placement.error().code;
            note.message = placement.error().message;
            inputs.placement_load_notes.push_back(std::move(note));
            continue;
        }
        if (!placement) return Result::failure(placement.error());
        // WHZ-01a: a field that is also a live row (it carries weapons or an automatic ability) has no obstacle row; the
        // hazard it authors is the same.
        if (const auto* winner = selection.find(placement.value().type)) {
            const auto& footprint = winner->unit ? winner->unit->footprint : winner->obstacle->footprint;
            const auto& layer = winner->unit ? winner->unit->movement.space_layer : winner->obstacle->space_layer;
            const auto& hazard = footprint.hazard;
            placement.value().space_hazard = footprint.space_obstacle && !layer.empty()
                && (hazard.asteroid_field || hazard.ion_storm || hazard.nebula || hazard.impassable_asteroid);
        }
        inputs.placements.push_back(std::move(placement).value());
    }

    if (!reuse) {
        if (auto rules = read_start_rules(inputs, fixture.slots, filesystem, catalog); !rules)
            return Result::failure(rules.error());
        if (!data::tag_trace::enabled() && cache.object_types) {
            cache.common = inputs;
            cache.common->map.clear();
            cache.common->map_sha256.clear();
            cache.common->placements.clear();
            cache.common->placement_load_notes.clear();
            cache.common->map_extents.reset();
        }
    }
    // V-18: the fog cell size is known only after the start rules.
    if (map.kind != assets::MapKind::land && inputs.fitted_space_fog && inputs.map_extents) {
        const auto width = detail::q24_from_binary32_bits(inputs.map_extents->first);
        const auto height = detail::q24_from_binary32_bits(inputs.map_extents->second);
        const auto cell = inputs.fog_cell_size.raw();
        if (width && height && *width > 0 && *height > 0 && cell > 0) {
            const auto fitted = detail::fitted_fog_spacing(*width, *height, cell);
            if (fitted.width != fitted.height) {
                core::LoadNote note;
                note.code = "EAWR-LOAD-0461";
                note.file = fixture.map;
                note.tag = "DesiredSpaceFOWCellSize";
                note.authored_value = "Q24 raw " + std::to_string(cell);
                note.action = core::LoadAction::default_used;
                note.effective_value = note.authored_value;
                note.diagnostic_code = std::string(diagnostic_codes::input);
                note.message = "space fog cells fitted to this map would differ in width and height (Q24 raw "
                    + std::to_string(fitted.width) + " and " + std::to_string(fitted.height)
                    + "); the authored square size is kept";
                inputs.placement_load_notes.push_back(std::move(note));
            }
        }
    }
    return Result::success(std::move(inputs));
}

std::set<std::string> missing_start_types(const Fixture& fixture, const StartInputs& inputs,
                                        const units::UnitTables& tables) {
    std::set<std::string> missing;
    const auto need = [&](const std::string& type) {
        // RG-04: skip gated starting types before their unsupported data is loaded.
        if (!roster_disabled_types().contains(type_id(type)) && !tables.find(type)) missing.insert(type);
    };
    // WSS-50: authored legacy forces need the same dependency closure as selected fleets.
    if (!inputs.new_markers) for (const auto& type : placed_force_types(inputs.placements)) need(type);
    for (const auto& slot : fixture.slots) {
        for (const auto& type : slot.fleet) need(type);
        for (const auto& forces : inputs.faction_forces) {
            if (!detail::iequals(forces.faction, slot.faction)) continue;
            for (const auto& type : forces.space_skirmish_default_forces) need(type);
        }
        const std::string station = "team_" + std::string(slot.team < 10 ? "0" : "")
            + std::to_string(slot.team) + "_space_station";
        for (const auto& placement : inputs.placements) {
            if (!placement.marker || !detail::iequals(placement.type, station)) continue;
            for (const auto& candidate : placement.marker_for) {
                for (const auto& faction : detail::tokens(candidate.affiliation)) {
                    if (detail::iequals(faction, slot.faction)) need(candidate.type);
                }
            }
        }
        // SK-20b: the team's other structure markers (research and defence station positions) name types too. Like
        // the Space_Station marker's, every candidate of the slot's faction must load, or the start is refused.
        const auto team_prefix = station.substr(0, station.size() - std::string("space_station").size());
        for (const auto& placement : inputs.placements) {
            if (!detail::is_other_station_marker(placement, team_prefix)) continue;
            for (const auto& candidate : placement.marker_for) {
                for (const auto& faction : detail::tokens(candidate.affiliation)) {
                    if (detail::iequals(faction, slot.faction)) need(candidate.type);
                }
            }
        }
    }
    return missing;
}

} // namespace eawr::skirmish
