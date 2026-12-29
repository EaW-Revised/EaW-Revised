#include "scene_content.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/assets/asset_names.hpp"
#include "eawr/core/text.hpp"

#include "eawr/data/retail_values.hpp"
#include "eawr/presentation/ui/faction_colour.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/data/ui/text_database.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <numbers>
#include <set>
#include <limits>
#include <mutex>
#include <sstream>

namespace eawr::viewer::galactic {
namespace {

[[nodiscard]] std::string folded(std::string_view value) {
    return core::to_lower(value);
}

[[nodiscard]] std::string trimmed(std::string_view value) {
    return core::trim(value, core::xml_whitespace);
}

// Names separated by `|`, commas or white space (CategoryMask, Behavior, member lists).
[[nodiscard]] std::vector<std::string> split_names(const std::string_view text) {
    std::vector<std::string> names;
    std::string current;
    for (const char value : text) {
        if (value == '|' || value == ',' || core::xml_whitespace.find(value) != std::string_view::npos) {
            if (!current.empty()) names.push_back(std::move(current));
            current.clear();
        } else {
            current += value;
        }
    }
    if (!current.empty()) names.push_back(std::move(current));
    return names;
}

[[nodiscard]] float scalar(sim::math::Fixed value) {
    return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale));
}

constexpr std::size_t rgba_components = 4;
constexpr std::size_t xyz_components = 3;

class Fields final {
public:
    Fields(const data::Catalog& catalog, std::string_view name, data::Category category) {
        auto effective = catalog.resolve(name, category);
        if (!effective) return;
        for (const std::string& layer : effective.value().chain) {
            if (const auto* definition = catalog.find(layer, category)) layers_.push_back(definition);
        }
        effective_ = std::move(effective).value();
    }
    explicit Fields(const data::XmlNode& node) {
        own_.root = node;
        layers_.push_back(&own_);
    }
    // The merged object this reader was built from; null for a plain node and for a name that does not resolve.
    [[nodiscard]] const data::EffectiveObject* effective() const { return effective_ ? &*effective_ : nullptr; }
    [[nodiscard]] const data::XmlNode* node(std::string_view tag) const { return data::retail::single(layers_, tag); }
    [[nodiscard]] std::vector<const data::XmlNode*> list(std::string_view tag, data::retail::ListRule rule) const {
        return data::retail::list(layers_, tag, rule);
    }
    [[nodiscard]] std::string text(std::string_view tag) const {
        const auto* value = node(tag);
        return value ? trimmed(value->raw_text) : std::string();
    }
    [[nodiscard]] bool flag(std::string_view tag) const {
        return data::retail::boolean(text(tag)).value_or(false);
    }
    [[nodiscard]] std::optional<float> number(std::string_view tag) const {
        const auto value = data::retail::leading_number(text(tag));
        return value ? std::optional(scalar(value->value)) : std::nullopt;
    }
    [[nodiscard]] std::optional<std::vector<float>> components(std::string_view tag, std::size_t count) const {
        std::string raw = text(tag);
        std::replace(raw.begin(), raw.end(), ',', ' ');
        std::istringstream input(raw);
        std::vector<float> values;
        std::string token;
        while (input >> token) {
            const auto value = data::retail::leading_number(token);
            if (!value || value->trailing_text) return std::nullopt;
            values.push_back(scalar(value->value));
        }
        return count == 0 || values.size() == count ? std::optional(values) : std::nullopt;
    }
private:
    data::Definition own_;
    std::vector<const data::Definition*> layers_;
    std::optional<data::EffectiveObject> effective_;
};

[[nodiscard]] std::string model_path(const std::string& name) {
    const std::string path = assets::normalized_model_name(name);
    if (path.empty()) return {};
    return path.starts_with("data/") ? path : "data/art/models/" + path;
}

[[nodiscard]] core::Diagnostic failure(std::string message) {
    core::Diagnostic result;
    result.code = "EAWR-GALACTIC-ART-0001";
    result.message = std::move(message);
    return result;
}

} // namespace

const ProductionArt* find_production_art(const std::map<std::string, ProductionArt>& art, const std::string_view name) {
    if (name.empty()) return nullptr;
    if (const auto exact = art.find(std::string(name)); exact != art.end()) return &exact->second;
    const auto found = std::find_if(art.begin(), art.end(), [&](const auto& row) { return core::iequals(row.first, name); });
    return found == art.end() ? nullptr : &found->second;
}

std::map<std::string, ProductionArt> load_production_art(
    const data::Catalog& catalog, const data::ui::TextDatabase* text) {
    std::map<std::string, ProductionArt> result;
    std::size_t order{};
    for (const auto& definition : catalog.definitions()) {
        if (!definition.active || !definition.namespace_winner
            || definition.category != data::Category::game_object) continue;
        const Fields fields(catalog, definition.id, data::Category::game_object);
        auto looks = presentation::ui::unit_card_looks(definition.id, &catalog, text, false);
        ProductionArt art;
        art.galactic_model = model_path(fields.text("Galactic_Model_Name"));
        art.fleet_override_model = model_path(fields.text("Galactic_Fleet_Override_Model_Name"));
        art.base_position = fields.text("Base_Position");
        art.every_marker_type = fields.text("Place_Other_Type_At_Every_Specific_Marker_Position");
        art.additional_structure = fields.text("Tactical_Additional_Structure_Type");
        art.base_shield_radius = fields.number("Base_Shield_Radius").value_or(0.0F);
        // GHUD-S78: non-buildable bases (including neutral bases) still have display art.
        art.station = fields.flag("Build_Tab_Space_Station") || fields.number("Base_Level").value_or(0.0F) > 0.0F;
        art.sold_sound = fields.text("SFXEvent_Sold_Tactical");
        // GHUD-S90: category flags admit choices; they do not select the row.
        const bool unit_filter = fields.flag("Build_Tab_Land_Units") || fields.flag("Build_Tab_Space_Units")
            || fields.flag("Build_Tab_Special_Structures") || fields.flag("Build_Tab_Heroes");
        const bool outpost = fields.flag("Build_Tab_Outpost");
        const bool station_tab = fields.flag("Build_Tab_Space_Station");
        art.build_tab = unit_filter || outpost || station_tab;
        art.base_filter = !unit_filter && (outpost || station_tab);
        art.name = definition.id; art.icon = looks.icon;
        art.text = looks.name; art.text_id = fields.text("Text_ID"); art.type_order = order++;
        art.encyclopedia = looks.description;
        std::vector<std::string> income_block_names;
        if (const auto* abilities = fields.node("Abilities")) for (const auto& ability : abilities->children) {
            if (ability.name != "Planet_Income_Bonus_Ability") continue;
            std::string source_text, block_name;
            for (const auto& value : ability.children)
                if (value.name == "Specific_Mod_Source_Text") source_text = trimmed(value.raw_text);
            for (const auto& attribute : ability.attributes)
                if (core::iequals(attribute.name, "Name")) block_name = attribute.value;
            if (art.income_source_text_id.empty()) art.income_source_text_id = source_text;
            // The same position rule as the loader's income blocks: a repeated name rewrites its block in place.
            const auto same = std::find_if(income_block_names.begin(), income_block_names.end(),
                [&](const auto& name) { return !block_name.empty() && core::iequals(name, block_name); });
            if (same != income_block_names.end()) art.income_source_texts[static_cast<std::size_t>(same - income_block_names.begin())] = source_text;
            else { income_block_names.push_back(block_name); art.income_source_texts.push_back(source_text); }
        }
        art.max_health = fields.number("Tactical_Health");
        art.damage = fields.number("Damage");
        art.named_hero = fields.flag("Is_Named_Hero");
        if (const auto* rank = fields.node("Ranking_In_Category"))
            if (const auto value = data::retail::leading_number(rank->raw_text))
                art.hero_rank = value->value.trunc_to_integer();
        art.generic_hero = fields.flag("Is_Generic_Hero");
        // GBT-04, GBT-05: the facts the build tray groups by. A squadron's craft and a company's members count (PL-13).
        art.category_names = split_names(fields.text("CategoryMask"));
        art.behaviors = split_names(fields.text("Behavior"));
        art.encyclopedia_class = fields.text("Encyclopedia_Unit_Class");
        for (const auto* member : fields.list("Squadron_Units", data::retail::ListRule::replace_by_variant_all))
            for (auto& name : split_names(member->raw_text)) art.members.push_back(std::move(name));
        for (const auto* member : fields.list("Company_Units", data::retail::ListRule::append))
            for (auto& name : split_names(member->raw_text)) art.members.push_back(std::move(name));
        art.hero = art.named_hero || art.generic_hero || fields.flag("Is_Special_Weapon_In_Space");
        art.force_sensitive = fields.flag("Is_Force_Sensitive");
        // Shared object content (CARD-17): negative Population_Value usage.
        art.population = looks.population;
        art.encyclopedia_looks = std::move(looks);
        if (const auto* row = fields.node("GUI_Row"))
            if (const auto value = data::retail::leading_number(row->raw_text))
                art.gui_row = value->value.trunc_to_integer();
        if (const auto* effective = fields.effective()) {
            auto& tags = art.kept_tags.emplace();
            if (const auto* value = effective->value("Score_Cost_Credits")) tags.score_cost = value->value.raw_text;
            if (const auto* value = effective->value("Is_Named_Hero")) tags.named_hero = value->value.raw_text;
            if (const auto* value = effective->value("Hyperspace_Fleet_Reveal_Range"))
                tags.fleet_reveal_range = std::make_shared<const data::XmlNode>(value->value);
        }
        result.emplace(definition.id, std::move(art));
    }
    return result;
}

ProductionArtTable shared_production_art(const vfs::Vfs& filesystem, const data::Catalog& catalog) {
    struct Last {
        std::uint64_t catalog{};
        std::string view;
        std::optional<ProductionArtTable> art;
    };
    static std::mutex mutex;
    static Last last;
    const auto view = data::tag_trace::enabled() ? std::nullopt : filesystem.view_identity();
    // Held across the load: a second asker of the same pair waits for this one instead of loading it again.
    const std::lock_guard lock(mutex);
    if (view && last.art && last.catalog == catalog.generation() && last.view == *view) return *last.art;
    const auto text = data::ui::shared_language_text_database(filesystem, "english");
    ProductionArtTable art(std::make_shared<const ProductionArtTable::Map>(
        load_production_art(catalog, text ? text.value().get() : nullptr)));
    if (view) last = {catalog.generation(), *view, art};
    return art;
}

presentation::ui::build_tray::TypeIndex build_tray_types(const std::map<std::string, ProductionArt>& art) {
    presentation::ui::build_tray::TypeIndex index;
    for (const auto& [name, type] : art) {
        presentation::ui::build_tray::TypeFacts facts;
        facts.name = name;
        facts.categories = type.category_names;
        facts.members = type.members;
        facts.building_role = presentation::ui::build_tray::has_building_behavior(type.behaviors);
        // GBT-05: the class key and the mod's own text for it (the card's class line), the header of a split group.
        facts.encyclopedia_class = type.encyclopedia_class;
        facts.class_text = type.encyclopedia_looks.unit_class;
        index.add(std::move(facts));
    }
    return index;
}

PlanetInfoMetadata planet_info_metadata(const data::galactic::Planet& planet, const data::ui::TextDatabase* text) {
    const auto localized = [&](const std::string& key) {
        const auto* entry = !text || key.empty() ? nullptr : text->find(key);
        return entry ? data::ui::to_utf8(entry->value) : std::string{};
    };
    PlanetInfoMetadata result;
    result.tactical = localized(planet.describe_tactical);
    result.advantage = localized(planet.describe_advantage);
    result.history = localized(planet.describe_history);
    result.weather = localized(planet.describe_weather);
    result.terrain = localized(planet.describe_terrain);
    result.population = localized(planet.describe_population);
    result.wildlife = localized(planet.describe_wildlife);
    // GPI-08: every authored entry, in order; an unresolved key draws nothing.
    for (const auto& key : planet.encyclopedia_text)
        if (auto line = localized(key); !line.empty()) result.encyclopedia.push_back(std::move(line));
    return result;
}

PlanetAbilityMetadata planet_ability_metadata(const data::galactic::Planet& planet,
    const data::ui::TextDatabase* text, std::vector<std::string>& diagnostics) {
    PlanetAbilityMetadata result;
    result.name_key = planet.planet_ability_name;
    result.description_key = planet.planet_ability_description;
    result.icon = planet.planet_ability_icon;
    const auto resolve = [&](const std::string& key, std::string_view tag) {
        if (key.empty()) return std::string{};
        if (text) if (const auto* entry = text->find(key)) return data::ui::to_utf8(entry->value);
        diagnostics.push_back("planet " + planet.name + " unresolved " + std::string(tag) + ": " + key);
        return std::string{};
    };
    result.authored_name = resolve(result.name_key, "Planet_Ability_Name");
    result.authored_description = resolve(result.description_key, "Planet_Ability_Description");
    // GHUD-S95: the debug-build popup reads these distinct fields, even when
    // a mod authors different Planet_Ability_Name/Description values.
    result.title = resolve(planet.describe_advantage, "Describe_Advantage");
    if (!planet.encyclopedia_text.empty())
        result.description = resolve(planet.encyclopedia_text.front(), "Encyclopedia_Text");
    if (!result.icon.empty()) {
        if (planet.describe_advantage.empty()) diagnostics.push_back("planet " + planet.name + " missing Describe_Advantage");
        if (planet.encyclopedia_text.empty()) diagnostics.push_back("planet " + planet.name + " missing Encyclopedia_Text");
    }
    return result;
}

std::string_view to_string(SceneLayer layer) noexcept {
    switch (layer) {
    case SceneLayer::world: return "world";
    case SceneLayer::background: return "background";
    case SceneLayer::midground: return "midground";
    case SceneLayer::midforeground: return "midforeground";
    }
    return "world";
}

void update_affiliation(Affiliation& current, const Affiliation* apparent, bool plain) {
    if (apparent == nullptr) return; // WGP-06: null changes nothing.
    current = *apparent;
    if (plain) current.secondary = {1.0F, 1.0F, 1.0F}; // WGP-05.
    current.present = true;
}

presentation::lighting::Environment galaxy_lighting(Vec3 angles) {
    presentation::lighting::Environment result;
    constexpr float radians = std::numbers::pi_v<float> / 180.0F;
    // WGP-01: ignore X; use the same Y/Z source-angle conversion as the camera
    // flights (R-LIT-01). Matrices are converted once at the renderer boundary.
    result.lights[0] = {presentation::lighting::retail_light_direction(angles.y * radians, angles.z * radians),
                        {1.0F, 1.0F, 1.0F, 0.5F}};
    result.lights[1].color.a = 0.0F;
    result.lights[2].color.a = 0.0F;
    result.ambient = {0.05F, 0.05F, 0.05F, 1.0F};
    result.specular = {0.0F, 0.0F, 0.0F, 1.0F};
    return result;
}

double animation_elapsed(double elapsed, bool paused, bool animate_during_pause) noexcept {
    return paused && !animate_during_pause ? 0.0 : (std::isfinite(elapsed) ? std::max(0.0, elapsed) : 0.0);
}

const Affiliation* affiliation_for_owner(const SceneContent& content, std::optional<PlayerId> owner) {
    if (owner) {
        const auto found = content.factions.find(*owner);
        return found == content.factions.end() ? nullptr : &found->second;
    }
    for (const auto& [id, faction] : content.factions) {
        static_cast<void>(id);
        if (folded(faction.faction) == "neutral") return &faction;
    }
    return nullptr;
}

Rgb resolved_faction_colour(const SceneContent& content, const Affiliation& faction,
    const Affiliation* local, bool simplified) {
    // WGUI-187: one rule for every faction colour surface (presentation/ui/faction_colour.hpp).
    switch (presentation::ui::faction_colour_role(faction.faction, local ? std::string_view(local->faction) : std::string_view{},
                faction.playable, simplified || content.tutorial)) {
    case presentation::ui::FactionColourRole::player: return content.player_colour.value_or(faction.primary);
    case presentation::ui::FactionColourRole::enemy: return content.enemy_colour.value_or(faction.primary);
    case presentation::ui::FactionColourRole::ordinary: break;
    }
    return faction.primary;
}

std::optional<Rgb> resolved_owner_colour(const SceneContent& content, const PlayerId owner, const PlayerId seat_player,
    const bool simplified) {
    const auto faction = content.factions.find(owner);
    if (faction == content.factions.end() || !faction->second.present) return std::nullopt;
    const auto* local = seat_player ? affiliation_for_owner(content, seat_player) : nullptr;
    return resolved_faction_colour(content, faction->second, local, simplified);
}

std::optional<presentation::particles::SystemDefinition> load_galactic_particle(
    const vfs::Vfs& filesystem, const data::Catalog& catalog, const std::string_view type) {
    const Fields particle(catalog, type, data::Category::game_object);
    const auto path = model_path(particle.text("Galactic_Model_Name"));
    if (path.empty()) return {};
    const auto bytes = filesystem.open(path);
    if (!bytes) return {};
    auto system = presentation::particles::load_alo(bytes.value(), path);
    if (!system || system.value().emitters.empty()) return {};
    return std::move(system.value());
}

SceneLayer galactic_particle_layer(const data::Catalog& catalog, const std::string_view type) {
    const Fields fields(catalog, type, data::Category::game_object);
    if (fields.flag("In_Background")) return SceneLayer::background;
    if (fields.flag("In_Midground")) return SceneLayer::midground;
    if (fields.flag("In_Midforeground")) return SceneLayer::midforeground;
    return SceneLayer::world;
}
namespace {
// The type's first (or `last`) effective ability block of one of these element names and that Name attribute; null when it authors
// none. The node is the catalog's.
[[nodiscard]] const data::XmlNode* authored_ability(const data::Catalog& catalog, const std::string_view type,
    const std::initializer_list<std::string_view> elements, const std::string_view ability_name,
    const bool last = false) {
    const auto effective = catalog.resolve(type, data::Category::game_object);
    if (!effective) return nullptr;
    std::vector<const data::Definition*> layers;
    for (const auto& name : effective.value().chain)
        if (const auto* definition = catalog.find(name, data::Category::game_object)) layers.push_back(definition);
    const data::XmlNode* found = nullptr;
    for (const auto* block : data::retail::list(layers, "Abilities", data::retail::ListRule::replace_in_variant))
        for (const auto& ability : block->children) {
            if (std::none_of(elements.begin(), elements.end(), [&](const auto element) { return folded(ability.name) == folded(element); })) continue;
            for (const auto& attribute : ability.attributes)
                if (folded(attribute.name) == "name" && folded(attribute.value) == folded(ability_name)) {
                    if (!last) return &ability;
                    found = &ability;
                }
        }
    return found;
}
} // namespace

std::string load_type_sound(const data::Catalog& catalog, const presentation::audio::GalacticTypeSound& sound,
    const std::string_view type_name, const sim::galactic::GalacticAbilityProfile* profile) {
    using Source = presentation::audio::GalacticTypeSound::Source;
    if (sound.source == Source::death) {
        const Fields type(catalog, type_name, data::Category::game_object);
        data::tag_trace::used(type.node("Death_SFXEvent_Start_Die"));
        return type.text("Death_SFXEvent_Start_Die");
    }
    const data::XmlNode* ability = nullptr;
    if (sound.ability == sim::galactic::AbilityKind::hero_neutralization && profile && profile->neutralize)
        ability = authored_ability(catalog, type_name, {"Neutralize_Hero_Ability"}, profile->neutralize->name);
    else if (sound.ability == sim::galactic::AbilityKind::credit_siphon && profile && profile->siphon)
        ability = authored_ability(catalog, type_name, {"Siphon_Credits_Ability"}, profile->siphon->name);
    else if (sound.ability == sim::galactic::AbilityKind::corruption && profile && profile->corruption) {
        // The block our campaign setup took (live_setup.cpp): the last of either form with the routed name. Only the older form has
        // a sound.
        ability = authored_ability(catalog, type_name, {"Corrupt_Planet_Ability", "Corruption_Ability"}, profile->corruption->name, true);
        if (ability && folded(ability->name) != "corrupt_planet_ability") ability = nullptr;
    }
    if (!ability) return {};
    for (const auto& value : ability->children)
        if (folded(value.name) == "sfxevent_activate") data::tag_trace::used(value);
    return Fields(*ability).text("SFXEvent_Activate");
}

DestructionEffectArt load_destruction_effect_art(const data::Catalog& catalog,
    const std::string_view source_type, const std::string_view ability_name) {
    DestructionEffectArt result;
    const auto* selected = authored_ability(catalog, source_type, {"Planet_Destruction_Ability"}, ability_name);
    if (!selected) return result;
    const Fields ability(*selected);
    result.target_sfx = ability.text("SFXEvent_Target_Affected");
    const std::string target = ability.text("Target_Particle_Effect");
    if (target.empty()) return result;
    auto art = load_particle_object_art(catalog, target);
    art.target_sfx = std::move(result.target_sfx);
    return art;
}
DestructionEffectArt load_particle_object_art(const data::Catalog& catalog, const std::string_view type) {
    DestructionEffectArt result;
    result.target_particle = type;
    result.layer = galactic_particle_layer(catalog, type);
    const Fields particle(catalog, type, data::Category::game_object);
    if (const auto frames = particle.number("Particle_Lifetime_Frames"); frames && *frames > 0)
        result.lifetime_seconds = *frames / sim::galactic::galactic_frames_per_second;
    if (const auto scale = particle.number("Scale_Factor"); scale && *scale > 0) result.scale = *scale;
    return result;
}

core::Result<SceneContent> load_scene_content(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const data::galactic::GalacticData& tables, std::string_view campaign_name,
    std::optional<std::string_view> multiplayer_observer_faction) {
    const auto* campaign = tables.campaign(campaign_name);
    if (!campaign) return core::Result<SceneContent>::failure(failure("unknown campaign " + std::string(campaign_name)));
    SceneContent result;
    auto constants = data::load_document(filesystem, "data/xml/gameconstants.xml");
    if (!constants) return core::Result<SceneContent>::failure(constants.error());
    const Fields settings(constants.value().root);
    result.tutorial = campaign->tutorial.value_or(false);
    const auto read_colour = [&](const char* tag) -> std::optional<Rgb> {
        const auto value = settings.components(tag, rgba_components);
        if (!value) return std::nullopt;
        return Rgb{(*value)[0] / 255.0F, (*value)[1] / 255.0F, (*value)[2] / 255.0F};
    };
    result.player_colour = read_colour("Player_Color");
    result.enemy_colour = read_colour("Enemy_Color");
    if (const auto angles = settings.components("Galactic_Zoom_Out_Light_Angle", xyz_components)) {
        result.light_angles = Vec3{(*angles)[0], (*angles)[1], (*angles)[2]};
        result.lighting = galaxy_lighting(*result.light_angles);
    } else {
        return core::Result<SceneContent>::failure(failure("missing or invalid Galactic_Zoom_Out_Light_Angle"));
    }
    result.animate_during_pause = settings.flag("Animate_During_Galactic_Mode_Pause");
    result.side_names = {settings.text("Good_Side_Name"), settings.text("Evil_Side_Name"),
        settings.text("Corrupt_Side_Name")};
    // WGP-22/50: the one-shot particle types of a sabotage and a super weapon hack.
    result.ability_effects = {settings.text("Sabotage_Particle_Effect"), settings.text("Hack_Super_Weapon_Particle_Effect")};
    // WGP-19: use the effective authored type and its galactic particle model.
    result.corruption_particle = settings.text("Corruption_Particle_Name");
    if (!result.corruption_particle.empty()) {
        const Fields particle(catalog, result.corruption_particle, data::Category::game_object);
        const auto path = model_path(particle.text("Galactic_Model_Name"));
        if (!path.empty()) {
            const auto bytes = filesystem.open(path);
            if (bytes) {
                auto system = presentation::particles::load_alo(bytes.value(), path);
                if (system && !system.value().emitters.empty()) result.corruption_system = std::move(system.value());
                else result.diagnostics.push_back("corruption particle model could not be decoded");
            } else result.diagnostics.push_back("corruption particle model unavailable");
        } else result.diagnostics.push_back("corruption particle has no galactic model");
    }
    // WGP-47..49: all settings follow the mounted data, including mod values.
    const auto pair = [&](std::string_view tag, std::array<float, 2>& target) {
        if (const auto values = settings.components(tag, 0); values && values->size() >= 2) {
            if ((*values)[0] >= 0 && (*values)[1] >= 0) target = {(*values)[0], (*values)[1]};
            else result.diagnostics.push_back("negative corruption parameter: " + std::string(tag));
        }
    };
    pair("Particle_Brightness_Per_Corruption_Level", result.corruption_parameters.brightness);
    pair("Particle_Scale_Per_Corruption_Level", result.corruption_parameters.scale);
    pair("Particle_Energy_Per_Corruption_Level", result.corruption_parameters.energy);
    auto& style = result.corruption_style;
    style.line_particle = settings.text("Corruption_Particle_Line_Name");
    style.radius = settings.number("Corruption_Line_Radius").value_or(0);
    style.endpoint_offset = settings.number("Corruption_Line_Start_End_Offset").value_or(0);
    style.grow_seconds = settings.number("Corruption_Line_Grow_Seconds").value_or(0);
    style.path_width = settings.number("Corruption_Path_Width").value_or(0);
    // WGP-20: corruption links join the planets the galactic path graph joins; its proximity limit is this constant (WGM-16).
    if (const auto distance = settings.number("MaximumFleetMovementDistance"); distance && *distance >= 0)
        style.link_distance = static_cast<double>(*distance);
    style.path_texture = settings.text("Fleet_Hyperspace_Band_Texture_Name");
    if (const auto colour = settings.components("Corruption_Path_Color", 4))
        std::copy(colour->begin(), colour->end(), style.path_colour.begin());
    if (const auto offset = settings.components("Corruption_Path_Offset", 3))
        style.path_offset = {(*offset)[0], (*offset)[1], (*offset)[2]};
    if (!style.line_particle.empty()) {
        const Fields particle(catalog, style.line_particle, data::Category::game_object);
        const auto path = model_path(particle.text("Galactic_Model_Name"));
        if (!path.empty()) if (const auto bytes = filesystem.open(path)) {
            auto system = presentation::particles::load_alo(bytes.value(), path);
            if (system && !system.value().emitters.empty()) result.corruption_line_system = std::move(system.value());
        }
    }
    const Fields fleet(catalog, "Galactic_Fleet", data::Category::game_object);
    result.fleet_model = model_path(fleet.text("Galactic_Model_Name"));
    result.fleet_scale = fleet.number("Scale_Factor").value_or(1.0F);
    result.fleet_layer_z = fleet.number("Layer_Z_Adjust").value_or(0.0F);
    result.fleet_pre_lit = fleet.flag("Pre_Lit");

    PlayerId next_player = 1;
    std::map<std::string, PlayerId> players;
    for (const auto& faction : tables.factions) {
        const Fields fields(catalog, faction.name, data::Category::faction);
        const auto colour = fields.components("Color", rgba_components);
        if (!colour) continue;
        StubPlayer player;
        player.id = next_player++;
        player.faction = faction.name;
        for (std::size_t i = 0; i < 4; ++i) player.colour[i] = static_cast<std::uint8_t>(std::clamp((*colour)[i], 0.0F, 255.0F));
        Affiliation appearance;
        appearance.faction = faction.name;
        appearance.playable = faction.is_playable.value_or(false);
        appearance.primary = {(*colour)[0] / 255.0F, (*colour)[1] / 255.0F, (*colour)[2] / 255.0F};
        if (const auto font = fields.components("Display_Font_Color", rgba_components)) {
            appearance.secondary = {(*font)[0] / 255.0F, (*font)[1] / 255.0F, (*font)[2] / 255.0F};
        }
        appearance.icon = fields.text("Icon_Name");
        appearance.tech_tree_dialog = faction.tech_tree_dialog_name;
        appearance.present = true;
        players.emplace(folded(faction.name), player.id);
        result.factions.emplace(player.id, std::move(appearance));
        result.leader_types.emplace(player.id, faction.faction_leader);
        result.snapshot.players.push_back(std::move(player));
    }
    // WGUI-38/96: unknown overview owners require authored Neutral Color.
    // Reject incomplete content instead of inventing a tint or retaining one.
    if (!affiliation_for_owner(result, std::nullopt)) {
        return core::Result<SceneContent>::failure(failure("campaign has no drawable Neutral faction Color"));
    }
    if (campaign->is_multiplayer.value_or(false)
        && (!multiplayer_observer_faction || multiplayer_observer_faction->empty()))
        return core::Result<SceneContent>::failure(failure("multiplayer scene requires a local observer faction"));
    // An observer faction override belongs to a networked session: a multiplayer entry, or a single-player entry
    // played in co-op (listed, no tutorial or story flag, with an authored human faction).
    if (multiplayer_observer_faction && !campaign->is_multiplayer.value_or(false)
        && (!campaign->is_listed.value_or(true) || campaign->tutorial.value_or(false)
            || campaign->is_story_campaign.value_or(false) || campaign->starting_active_player.empty()))
        return core::Result<SceneContent>::failure(failure("observer faction override requires a multiplayer or co-op campaign"));
    auto active = players.find(folded(multiplayer_observer_faction.value_or(campaign->starting_active_player)));
    if (active == players.end()) return core::Result<SceneContent>::failure(failure("campaign has no drawable active faction"));
    result.snapshot.seats = {{1, active->second, true, true}, {2, active->second, true, true}};
    // WGP-42: retain the first case-insensitive home for each faction even
    // when its object is absent; a later home or owned planet is no fallback.
    for (const auto& home : campaign->home_locations) {
        const auto player = players.find(folded(home.faction));
        if (player != players.end()) result.home_types.try_emplace(player->second, home.name);
    }
    std::map<std::string, ObjectId> ids;
    ObjectId next_object = 1;
    const auto language = data::ui::shared_language_text_database(filesystem, "English");
    for (const std::string& location : campaign->locations) {
        const auto* planet = tables.planet(location);
        // WGS-01a: IDLE-only galaxy art is separate from conquerable locations.
        if (!planet) planet = tables.galaxy_art_object(location);
        if (!planet || !planet->galactic_position) {
            result.diagnostics.push_back("location " + location + " has no planet presentation");
            continue;
        }
        if (ids.contains(folded(location))) continue;
        const Fields fields(catalog, location, data::Category::game_object);
        // An absent Scale_Factor is the object type default, 1.0 (debug build object type defaults, LSL-02): the planet is
        // drawn at scale 1, never dropped. A live planet the scene dropped left the whole campaign refused (AOTCW Big
        // layouts: Scarif_Big and Murkhana_Big author none). One ledger note per planet.
        auto scale = fields.number("Scale_Factor");
        if (!scale) {
            result.diagnostics.push_back("location " + location + " has no Scale_Factor; drawn at the type default 1.0");
            scale = 1.0F;
        } else if (*scale <= 0.0F) {
            result.diagnostics.push_back("location " + location + " has a non-positive Scale_Factor; drawn at 1.0");
            scale = 1.0F;
        }
        StubPlanet item;
        item.id = next_object++;
        item.name = location;
        item.ability = planet_ability_metadata(*planet, language ? language.value().get() : nullptr, result.diagnostics);
        item.weather.icon = planet->planet_weather_icon;
        item.info = planet_info_metadata(*planet, language ? language.value().get() : nullptr);
        if (language) {
            const auto localized = [&](const std::string& key) {
                const auto* entry = key.empty() ? nullptr : language.value()->find(key);
                return entry ? data::ui::to_utf8(entry->value) : std::string{};
            };
            item.weather.name = localized(planet->planet_weather_name);
            item.weather.info = localized(planet->planet_weather_info);
        }
        // GPI-07: the planet type's header contribution (a nonzero value draws the badge).
        if (const auto capacity = fields.number("Additional_Population_Capacity"))
            item.info.population_capacity = static_cast<std::int64_t>(std::llround(*capacity));
        item.model = model_path(planet->galactic_model_name);
        item.destroyed_model = model_path(planet->destroyed_galactic_model_name);
        item.position = {planet->galactic_position->x, planet->galactic_position->y, planet->galactic_position->z};
        item.scale = sim::math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(*scale * static_cast<double>(sim::math::Fixed::scale))));
        // Static owner adapter pending the ownership snapshot: use authored
        // home locations only; do not infer ownership from unit placements.
        for (const auto& home : campaign->home_locations) {
            const auto owner = players.find(folded(home.faction));
            if (folded(home.name) == folded(location) && owner != players.end()) item.owner = owner->second;
        }
        PlanetArt art;
        art.ground_capacity = planet->special_structures_land;
        art.space_capacity = planet->max_space_base;
        art.land_tactical_map = planet->land_tactical_map;
        art.corruption_success_speech = planet->corruption_success_speech_event;
        art.corruption_success_hologram = planet->corruption_success_hologram_name;
        art.corruption_failure_speech = planet->corruption_failure_speech_event;
        art.corruption_failure_hologram = planet->corruption_failure_hologram_name;
        art.corruption_commencing_speech = planet->corruption_commencing_speech_event;
        // WGP-01b: first true layer flag wins.
        if (fields.flag("In_Background")) art.layer = SceneLayer::background;
        else if (fields.flag("In_Midground")) art.layer = SceneLayer::midground;
        else if (fields.flag("In_Midforeground")) art.layer = SceneLayer::midforeground;
        art.loop_idle = fields.flag("Loop_Idle_Anim_00");
        art.exclude_distance_fade = fields.flag("Exclude_From_Distance_Fade");
        if (const auto authored = fields.text("Idle_Anim_00_Rate_Mod"); !authored.empty()) {
            if (const auto rate = presentation::animation::parse_rate_mod(authored)) art.idle_rate = *rate;
            else result.diagnostics.push_back("location " + location + " has Idle_Anim_00_Rate_Mod \"" + authored
                + "\", which is not a decimal number; its idle clip plays at rate 1");
        }
        art.show_name = fields.flag("Show_Name");
        art.label = fields.text("Text_ID");
        if (language) {
            if (const auto* entry = language.value()->find(art.label)) art.label = data::ui::to_utf8(entry->value);
        }
        art.pick_radius = fields.number("Mouse_Collide_Override_Sphere_Radius").value_or(0.0F);
        if (const auto index = fields.number("Zoomed_Terrain_Index"); index && *index >= 0.0F)
            art.terrain_index = static_cast<std::uint32_t>(*index);
        if (art.layer == SceneLayer::world && art.pick_radius <= 0.0F) {
            result.diagnostics.push_back("location " + location
                + " has no positive Mouse_Collide_Override_Sphere_Radius; picking unavailable");
        }
        if (!item.model.empty()) {
            const std::string idle = item.model.substr(0, item.model.find_last_of('.')) + "_idle_00.ala";
            if (filesystem.stat(idle)) art.idle_animation = idle;
        }
        ids.emplace(folded(location), item.id);
        result.art.emplace(item.id, std::move(art));
        result.snapshot.planets.push_back(std::move(item));
    }
    for (const std::string& name : campaign->trade_routes) {
        const auto* route = tables.trade_route(name);
        if (!route) continue;
        const auto a = ids.find(folded(route->point_a));
        const auto b = ids.find(folded(route->point_b));
        if (a != ids.end() && b != ids.end() && a != b) {
            result.route_styles.emplace(next_object, route->visible_line_name.empty() ? "DEFAULT" : route->visible_line_name);
            result.snapshot.routes.push_back({next_object++, a->second, b->second});
        }
    }
    return core::Result<SceneContent>::success(std::move(result));
}

void rebind_players(SceneContent& content, const std::vector<std::pair<PlayerId, std::string>>& roster) {
    std::map<std::string, const StubPlayer*> by_faction;
    for (const auto& player : content.snapshot.players) by_faction.emplace(folded(player.faction), &player);
    std::map<PlayerId, PlayerId> moved; // scene id -> roster id
    std::set<PlayerId> taken;
    std::vector<StubPlayer> players;
    std::map<PlayerId, Affiliation> factions;
    std::map<PlayerId, std::string> homes, leaders;
    for (const auto& [id, faction] : roster) {
        const auto source = by_faction.find(folded(faction));
        if (source == by_faction.end() || !taken.insert(id).second) continue;
        const PlayerId old = source->second->id;
        moved.emplace(old, id);
        StubPlayer player = *source->second;
        player.id = id;
        players.push_back(std::move(player));
        if (const auto found = content.factions.find(old); found != content.factions.end()) factions.emplace(id, found->second);
        if (const auto found = content.home_types.find(old); found != content.home_types.end()) homes.emplace(id, found->second);
        if (const auto found = content.leader_types.find(old); found != content.leader_types.end()) leaders.emplace(id, found->second);
    }
    const auto owner_of = [&](const PlayerId old) -> std::optional<PlayerId> {
        const auto found = moved.find(old);
        return found == moved.end() ? std::nullopt : std::optional(found->second);
    };
    for (auto& planet : content.snapshot.planets) if (planet.owner) planet.owner = owner_of(*planet.owner);
    std::erase_if(content.snapshot.fleets, [&](const auto& fleet) { return !owner_of(fleet.owner); });
    for (auto& fleet : content.snapshot.fleets) fleet.owner = *owner_of(fleet.owner);
    std::erase_if(content.snapshot.seats, [&](const auto& seat) { return !owner_of(seat.player); });
    for (auto& seat : content.snapshot.seats) seat.player = *owner_of(seat.player);
    content.snapshot.players = std::move(players);
    content.factions = std::move(factions);
    content.home_types = std::move(homes);
    content.leader_types = std::move(leaders);
}

const StubPlanet* initial_home(const SceneContent& content, const PlayerId player) {
    const auto home = content.home_types.find(player);
    if (home == content.home_types.end()) return nullptr;
    const auto object = std::find_if(content.snapshot.planets.begin(), content.snapshot.planets.end(),
        [&](const auto& planet) { return folded(planet.name) == folded(home->second); });
    return object == content.snapshot.planets.end() ? nullptr : &*object;
}

sim::galactic::TypeId home_leader_type(const SceneContent& content, const PlayerId player,
    const std::map<sim::galactic::TypeId, std::string>& type_names) {
    const auto leader = content.leader_types.find(player);
    if (leader == content.leader_types.end() || leader->second.empty()) return 0;
    const auto wanted = folded(leader->second);
    const auto type = std::find_if(type_names.begin(), type_names.end(), [&](const auto& row) {
        return folded(row.second) == wanted;
    });
    return type == type_names.end() ? 0 : type->first;
}

} // namespace eawr::viewer::galactic
