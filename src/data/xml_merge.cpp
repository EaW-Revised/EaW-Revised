#include "xml_internal.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/variant_loop.hpp"
#include "eawr/data/retail_values.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace eawr::data {

core::Result<TypeMemberFlags> Catalog::member_flags(const std::string_view object_id) const {
    using Result = core::Result<TypeMemberFlags>;
    const auto* definition = find(object_id, Category::game_object);
    if (definition == nullptr) return Result::failure(diagnostic(
        diagnostic_codes::object_not_found, "member flags: unknown game object " + std::string(object_id)));
    const auto& flags = overlay_ ? overlay_->member_flags : impl_->member_flags;
    const auto& indexes = impl_->by_id.at(ascii_lower(object_id));
    for (const auto index : indexes) {
        if (definition_at(index).category == Category::game_object) return Result::success(flags[index]);
    }
    return Result::failure(diagnostic(diagnostic_codes::member_timeline_unavailable,
        "member-parse-timeline: game object has no timeline slot"));
}

const std::vector<MemberRosterNote>& Catalog::member_roster_notes() const noexcept {
    return overlay_ ? overlay_->member_roster_notes : impl_->member_roster_notes;
}

// WGA-363/364, WAR-84: load-only state machine. Preserve copy-time flags and
// rosters rather than closing the final variant ancestry over the final roster.
// Never a refusal (owner rule 12-08: as strict as retail, never stricter): retail's loader finishes with success after at
// most ten passes and an incomplete type keeps its own state (RGC-74), and member marking never installs a catalog-wide
// unavailable state (RGC-154). `incomplete` lists the definitions the ten passes left incomplete (the caller notes them).
// A definition with no Name (a stray element of a broken mod file, #9998) can be neither a base nor a roster member: it is
// left out of the timeline and keeps the initial false bits (WGA-363); the caller notes it. Unverified in the debug build.
void derive_member_flags(const std::span<const Definition* const> definitions,
    std::vector<TypeMemberFlags>& flags, std::vector<std::size_t>& incomplete, std::vector<MemberRosterNote>& notes) {
    struct Roster {
        std::vector<std::size_t> members;
        std::vector<std::pair<std::size_t, std::string_view>> unknown;
        std::optional<std::size_t> marked_pass;
    };
    struct State {
        bool complete{};
        std::string base;
        std::array<Roster, 2> authored;
        std::array<std::size_t, 2> roster_source{};
    };
    flags.assign(definitions.size(), {});
    incomplete.clear();
    notes.clear();
    std::vector<State> states(definitions.size());
    std::vector<std::size_t> order;
    std::unordered_map<std::string, std::size_t> available;
    constexpr std::array<std::string_view, 2> tags{"Company_Units", "Squadron_Units"};
    // The winner map is complete before parsing. Resolve each authored list once, retaining
    // unknown spellings as views into the definitions for the duration of this call.
    const auto read_rosters = [&](const std::size_t index) {
        states[index].roster_source.fill(index);
        for (std::size_t roster = 0; roster < tags.size(); ++roster) {
            auto& list = states[index].authored[roster];
            std::size_t slot = 0;
            for (const auto& node : definitions[index]->root.children) {
                if (!ascii_iequals(node.name, tags[roster]) || retail::is_placeholder(node.raw_text)) continue;
                tag_trace::used(node);
                constexpr std::string_view separators = " \t\r\n,\f\v";
                const std::string_view text = node.raw_text;
                auto start = text.find_first_not_of(separators);
                while (start != text.npos) {
                    const auto end = text.find_first_of(separators, start);
                    const auto member = text.substr(start, end - start);
                    const auto found = available.find(ascii_lower(member));
                    if (found == available.end()) list.unknown.emplace_back(slot, member);
                    else list.members.push_back(found->second);
                    ++slot;
                    start = text.find_first_not_of(separators, end);
                }
            }
        }
    };
    // The entry a variant overlays: the catalog's winner for the base name (the first registered one, as Catalog lookups
    // answer; RGC-180..187, PL-20), except that an entry naming ITSELF as its base overlays the nearest earlier entry of that
    // name, and none when there is no earlier one.
    std::unordered_map<std::string, std::vector<std::size_t>> entries;
    const auto base_of = [&](const std::size_t index) -> std::optional<std::size_t> {
        const auto name = ascii_lower(states[index].base);
        if (name == ascii_lower(definitions[index]->id)) {
            std::optional<std::size_t> earlier;
            if (const auto list = entries.find(name); list != entries.end())
                for (const auto candidate : list->second) if (candidate < index) earlier = candidate;
            return earlier;
        }
        const auto found = available.find(name);
        if (found == available.end()) return std::nullopt;
        return found->second;
    };
    // An entry a stronger layer redefines is shadowed: it still serves as the base of a same-named variant, but its roster no
    // longer marks anything. Duplicates inside one layer are not shadowed; each keeps its own roster marks.
    const auto shadowed = [&](const std::size_t index) {
        const auto winner = available.find(ascii_lower(definitions[index]->id));
        return winner != available.end()
            && definitions[winner->second]->root.source.layer_id != definitions[index]->root.source.layer_id;
    };
    const auto overlay = [&](const std::size_t index) {
        const auto base = base_of(index);
        if (!base || !states[*base].complete) return;
        flags[index] = flags[*base];
        // Snapshot the base's source per tag. Only a nonempty authored list replaces it.
        for (std::size_t roster = 0; roster < tags.size(); ++roster) {
            const auto& own = states[index].authored[roster];
            if (own.members.empty() && own.unknown.empty())
                states[index].roster_source[roster] = states[*base].roster_source[roster];
        }
        states[index].complete = true;
    };
    // A variant whose base chain ends at a name no game object carries can never finish: its overlay returns false and the
    // object keeps its own authored tags (CGS-13). Such a variant is not a reason to refuse the whole timeline.
    const auto blocked = [&](std::size_t index) {
        for (std::size_t steps = 0; steps <= definitions.size(); ++steps) {
            if (states[index].base.empty()) return false;
            const auto base = base_of(index);
            // A type that names only itself has its base; it just never completes (RGC-74).
            if (!base) return ascii_lower(states[index].base) != ascii_lower(definitions[index]->id);
            index = *base;
        }
        return false; // a longer cycle stays incomplete too
    };
    // Roster references and base names resolve to the catalog winner of each name: a cross-layer override (the base layer
    // defines X, a stronger layer redefines it in another file) answers with the stronger layer's entry.
    for (std::size_t index = 0; index < definitions.size(); ++index) {
        const auto& definition = *definitions[index];
        if (!definition.active || definition.category != Category::game_object) continue;
        if (definition.id.empty()) continue;
        const auto name = ascii_lower(definition.id);
        entries[name].push_back(index);
        if (definition.namespace_winner) available.insert_or_assign(name, index);
        else available.emplace(name, index);
    }
    for (std::size_t index = 0; index < definitions.size(); ++index) {
        const auto& definition = *definitions[index];
        if (!definition.active || definition.category != Category::game_object || definition.id.empty()) continue;
        // A later definition of the same name is a separate entry with its own state, flags and roster marks.
        order.push_back(index);
        if (const auto* base = child_named(definition.root, "Variant_Of_Existing_Type");
            base && !retail::is_placeholder(base->raw_text)) {
            tag_trace::used(*base);
            states[index].base = trim(base->raw_text);
        }
        read_rosters(index);
        states[index].complete = states[index].base.empty();
        if (!states[index].complete) overlay(index);
    }
    // Match all fields of MemberRosterNote even for duplicate definitions on the same line.
    // The set only tests membership; the traversal below determines output order.
    using NoteKey = std::tuple<std::size_t, std::size_t, std::string_view, std::string_view,
        std::string_view, std::uint64_t>;
    std::set<NoteKey> reported;
    // Pass zero created types in registry/document order. Later passes replay
    // an entire file for each still-incomplete type from that file, including
    // already-complete variants in it. Copying may overwrite earlier marks.
    for (std::size_t pass = 0; pass < 10; ++pass) {
        if (pass != 0) {
            for (std::size_t start = 0; start < order.size();) {
                std::size_t end = start + 1;
                const auto file = definitions[order[start]]->registry_order;
                while (end < order.size() && definitions[order[end]]->registry_order == file) ++end;
                for (std::size_t candidate = start; candidate < end; ++candidate) {
                    if (states[order[candidate]].complete) continue;
                    for (std::size_t entry = start; entry < end; ++entry)
                        if (!states[order[entry]].base.empty()) overlay(order[entry]);
                }
                start = end;
            }
        }
        // All current rosters participate, including an incomplete variant's
        // authored roster. Writes only set true; the fix-up never clears bits.
        for (const auto index : order) {
            if (shadowed(index)) continue;
            for (std::size_t roster = 0; roster < tags.size(); ++roster) {
                const auto origin = states[index].roster_source[roster];
                auto& list = states[origin].authored[roster];
                // Shared members need marking only once per pass, but notes belong to each owner.
                if (list.marked_pass != pass) {
                    for (const auto member : list.members) {
                        auto& target = flags[member];
                        (roster == 0 ? target.ground_company_member : target.squadron_member) = true;
                    }
                    list.marked_pass = pass;
                }
                const auto& owner = *definitions[index];
                const auto& source = owner.root.source;
                for (const auto& [slot, name] : list.unknown) {
                    if (!reported.emplace(slot, roster, owner.id, name, source.logical_path, source.line).second) continue;
                    notes.push_back({owner.id, std::string(tags[roster]), slot, std::string(name),
                        source.logical_path, source.line});
                }
            }
        }
        if (std::all_of(order.begin(), order.end(), [&](const auto index) { return states[index].complete; })) return;
    }
    if (std::all_of(order.begin(), order.end(), [&](const auto index) { return states[index].complete || blocked(index); })) return;
    for (const auto index : order)
        if (!states[index].complete && !blocked(index)) incomplete.push_back(index);
}

const EffectiveValue* EffectiveObject::value(const std::string_view tag_name) const noexcept {
    const EffectiveValue* result = nullptr;
    for (const auto& item : values) if (ascii_iequals(item.value.name, tag_name)) result = &item;
    if (result != nullptr) tag_trace::used(result->value);
    return result;
}

std::optional<EffectiveValue> EffectiveObject::single(const std::string_view tag_name) const {
    const EffectiveValue* last = nullptr;
    for (const auto& item : values) if (ascii_iequals(item.value.name, tag_name)) last = &item;
    if (last == nullptr) return std::nullopt;
    if (!last->value.children.empty() || !retail::is_placeholder(last->value.raw_text)) {
        tag_trace::used(last->value);
        return *last;
    }
    // The loader read this occurrence to learn it is a placeholder; value() would mark it too.
    tag_trace::used(last->value);
    if (!last->inherited_real) return std::nullopt;
    EffectiveValue result{last->inherited_real->value, ValueProvenance::inherited, last->inherited_real->source_object_id, std::nullopt, std::nullopt};
    tag_trace::used(result.value);
    return result;
}

std::string EffectiveObject::single_text(const std::string_view tag_name) const {
    const auto result = single(tag_name);
    return result ? trim(result->value.raw_text) : std::string{};
}

namespace {

// #628: every definition of a resolved object's variant chain is part of what the loaders touch,
// and its variant link is read, on every resolve (a cached one too).
void trace_chain(const Catalog& catalog, const EffectiveObject& object, const std::optional<Category> category) {
    if (!tag_trace::enabled()) return;
    for (const auto& name : object.chain) {
        const auto* definition = category ? catalog.find(name, *category) : catalog.find(name);
        if (definition == nullptr) continue;
        tag_trace::object(definition->root, object.object_id);
        tag_trace::used(child_named(definition->root, "Variant_Of_Existing_Type"));
    }
}

} // namespace

namespace {

// SG-CLS-01: the element names FoC's game-object files use (lower case, sorted). The retail loader reads no class
// from an element name, so a name outside this list is a mod's own label, not a class.
constexpr std::array<std::string_view, 165> foc_object_classes{
    "absorb_blaster_ability", "ambient_map_sound", "ambientmapsound", "arc_sweep_attack_ability", "attack_action",
    "base_power_ability", "battlefield_modifier_ability", "berserker_ability", "black_market_ability",
    "blast_ability", "bounty_on_faction_ability", "buzz_droids_ability", "cable_ability", "campaign",
    "cin_groundinfantry", "cin_groundprop", "cin_groundstructure", "cin_groundvehicle", "cin_projectile",
    "cin_spaceprop", "cin_spaceunit", "cin_transportunit", "cluster_bomb_ability", "combat_bonus_ability",
    "commandbarcomponent", "concentrate_fire_attack_ability", "container", "corrupt_systems_ability",
    "corruption_ability", "decal", "difficulty_adjustment", "drain_life_ability", "earthquake_attack_ability",
    "eat_attack_ability", "enable_ability", "enable_radar_ability", "energy_weapon_attack_ability",
    "enhance_defense_ability", "event", "faction", "find_weakness_ability", "force_cloak_ability",
    "force_confuse_ability", "force_healing_ability", "force_lightning_ability", "force_sight_ability",
    "force_telekinesis_ability", "force_whirlwind_ability", "galactic_sabotage_ability", "galactic_stealth_ability",
    "galaxy_wide_upgrade_ability", "garrison_upgrade_ability", "generic_attack_ability", "genericherounit",
    "grenade_attack_ability", "groundbase", "groundbuildable", "groundcompany", "groundinfantry", "groundstructure",
    "groundvehicle", "hack_ability", "hack_super_weapon_ability", "hardpoint", "hero_clash",
    "hero_protection_ability", "herocompany", "herounit", "income_stream_ability", "income_stream_mod_ability",
    "indigenous_unit", "infection_ability", "ion_cannon_shot_attack_ability", "item", "landbombingunit",
    "landprimaryskydome", "landsecondaryskydome", "laser_defense_ability", "leech_shields_ability", "lensflare",
    "lightsource", "lucky_shot_attack_ability", "marker", "maximum_firepower_attack_ability", "miscobject",
    "mobile_defense_unit", "mousepointer", "mov_cinematic", "move_action", "movie", "multiplayerstructuremarker",
    "musicevent", "neutralize_hero_ability", "particle", "permanent_weapon_swap_ability",
    "personal_flame_thrower_ability", "planet", "planet_destruction_ability", "planet_income_bonus_ability",
    "planet_income_gambling_ability", "political_control_protection_ability", "political_transition_bonus_ability",
    "priority_set", "projectile", "prop_desert", "prop_felucia", "prop_forest", "props_generic", "props_snow",
    "props_story", "props_swamp", "props_temperate", "props_urban", "props_volcanic", "proximity_mines_ability",
    "radioactive_contaminate_ability", "redirect_blaster_ability", "reduce_production_price_ability",
    "reduce_production_time_ability", "reduce_technology_price_ability", "remote_bomb_ability",
    "remove_corruption_ability", "repair_ability", "retreat_prevention_ability", "saber_throw_ability",
    "scriptmarker", "secondarystructure", "sensor_jamming_ability", "settings_for_faction", "sfxevent",
    "shield_flare_ability", "siphon_credits_ability", "slave_unit", "slavecompany", "slicer_ability",
    "spacebuildable", "spaceprimaryskydome", "spaceprop", "spacesecondaryskydome", "spacestructure", "spaceunit",
    "spawn_ability", "special_ability_action", "specialeffect", "specialstructure", "speechevent", "squadron",
    "starbase", "starbase_upgrade_ability", "stealth_ability", "stun_ability", "summon_ability",
    "super_laser_ability", "system_spy_ability", "tactical_bribe_ability", "tacticalcamera", "techbuilding",
    "tractor_beam_attack_ability", "traderoute", "traderouteline", "transportunit", "uniqueunit", "upgradeobject",
    "vehicle_thief_ability", "weatherproof_ability",
};

// SG-CLS-01: tokens of a flag list tag (`A | B`, `A, B`, `A B`), lower case.
std::vector<std::string> class_tokens(const std::string_view text) {
    std::vector<std::string> result;
    std::string current;
    for (const char c : text) {
        if (c == '|' || c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!current.empty()) result.push_back(std::move(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) result.push_back(std::move(current));
    for (auto& token : result) token = ascii_lower(token);
    return result;
}

bool has_class_token(const EffectiveObject& object, const std::string_view tag, const std::string_view token) {
    const auto tokens = class_tokens(object.single_text(tag));
    return std::find(tokens.begin(), tokens.end(), std::string(token)) != tokens.end();
}

bool class_flag(const EffectiveObject& object, const std::string_view tag) {
    const auto text = ascii_lower(object.single_text(tag));
    return text == "yes" || text == "true" || text == "1";
}

// The class the effective tags imply for an object with no class named along its chain: the same tags the FoC
// objects of that class carry (a squad lists units, a company lists units, a dummy starbase behavior, an upgrade
// category, a hero flag). Empty when no tag implies one.
std::string class_from_tags(const EffectiveObject& object) {
    const bool hero = class_flag(object, "Is_Named_Hero") || class_flag(object, "Is_Generic_Hero");
    if (object.single("Company_Units")) return hero ? "HeroCompany" : "GroundCompany";
    if (object.single("Squadron_Units")) return "Squadron";
    if (has_class_token(object, "Behavior", "dummy_star_base")) return "StarBase";
    if (has_class_token(object, "CategoryMask", "upgrade")) return "UpgradeObject";
    if (hero) return "HeroUnit";
    return {};
}

} // namespace

bool is_foc_object_class(const std::string_view name) {
    const auto key = ascii_lower(name);
    return std::binary_search(foc_object_classes.begin(), foc_object_classes.end(), std::string_view(key));
}

namespace {

// ML-27: the node a child of `definition` gives the object: itself, or a joined list once, at its last real occurrence (null
// for the ones before it). Placeholders stay in the raw value stream for ML-24.
const XmlNode* given_node(const Definition& definition, const XmlNode& authored) {
    const auto* joined = definition.joined_behavior_list(authored.name);
    if (joined == nullptr || retail::is_placeholder(authored.raw_text)) return &authored;
    return &authored == &definition.root.children[joined->last_child] ? &joined->value : nullptr;
}

// The variant chain of `current`, derived to root base. `loop`: it came back to a definition it already holds (the last name).
struct VariantChain {
    std::vector<const Definition*> definitions;
    std::vector<std::string> names;
    const Definition* loop{};
    const XmlNode* missing_base{};
};

VariantChain variant_chain(const Catalog& catalog, const Definition* current, const std::optional<Category> category) {
    VariantChain result;
    std::unordered_set<std::string> visited;
    while (current != nullptr) {
        result.names.push_back(current->id);
        if (!visited.insert(ascii_lower(current->id)).second) {
            result.loop = current;
            break;
        }
        result.definitions.push_back(current);
        const auto* parent = child_named(current->root, "Variant_Of_Existing_Type");
        if (parent == nullptr || trim(parent->raw_text).empty()) break;
        const auto parent_id = trim(parent->raw_text);
        current = category ? catalog.find(parent_id, *category) : catalog.find(parent_id);
        if (current == nullptr) {
            result.names.push_back(parent_id);
            result.missing_base = parent;
        }
    }
    return result;
}

core::Diagnostic loop_diagnostic(const VariantChain& chain) {
    return diagnostic(diagnostic_codes::variant_cycle, "variant cycle: " + join_chain(chain.names), &chain.loop->root.source);
}

core::Result<EffectiveObject> copied(const core::Result<std::shared_ptr<const EffectiveObject>>& resolved) {
    if (!resolved) return core::Result<EffectiveObject>::failure(resolved.error());
    core::load_profile::count(core::load_profile::Counter::resolve_copies);
    return core::Result<EffectiveObject>::success(*resolved.value());
}

} // namespace

std::optional<core::Diagnostic> variant_loop(const Catalog& catalog, const std::string_view object_id,
    const std::optional<Category> category) {
    const auto chain = variant_chain(catalog, category ? catalog.find(object_id, *category) : catalog.find(object_id), category);
    if (chain.loop == nullptr) return std::nullopt;
    return loop_diagnostic(chain);
}

core::Result<EffectiveObject> Catalog::resolve(const std::string_view object_id) const {
    return copied(resolve_in(object_id, std::nullopt));
}

core::Result<EffectiveObject> Catalog::resolve(const std::string_view object_id, const Category category) const {
    return copied(resolve_in(object_id, category));
}

core::Result<std::shared_ptr<const EffectiveObject>> Catalog::resolve_shared(
    const std::string_view object_id, const Category category) const {
    return resolve_in(object_id, category);
}

std::optional<core::Diagnostic> Catalog::object_chain(const std::string_view object_id, const std::optional<Category> category,
    std::vector<const Definition*>& chain, std::vector<std::string>& chain_names) const {
    const Definition* current = category ? find(object_id, *category) : find(object_id);
    if (current == nullptr) return diagnostic(
        diagnostic_codes::object_not_found, "object not found: " + std::string(object_id));

    auto walked = variant_chain(*this, current, category);
    if (walked.missing_base != nullptr) {
        return diagnostic(diagnostic_codes::variant_missing_base,
            "missing variant base: " + join_chain(walked.names), &walked.missing_base->source);
    }
    // RGC-74: the loader overlays only a base that is complete. A game object whose chain loops, or that the ten passes leave
    // incomplete (EAWR-LOAD-0007), never gets one: it stays registered with its own authored tags.
    bool own_values = false;
    if (current->category == Category::game_object) {
        const auto& indexes = impl_->by_id.at(ascii_lower(current->id));
        const auto index = *std::find_if(indexes.begin(), indexes.end(), [&](const auto at) { return &definition_at(at) == current; });
        const auto& incomplete = overlay_ ? overlay_->member_incomplete : impl_->member_incomplete;
        own_values = walked.loop != nullptr || std::find(incomplete.begin(), incomplete.end(), index) != incomplete.end();
        // ML-20: a type that names itself takes an earlier type of the same name as its base, when there is one. A chain names
        // its bases and cannot tell the two apart, so that case is still refused.
        if (walked.loop != nullptr) {
            const auto& last = *walked.definitions.back();
            const auto& named = impl_->by_id.at(ascii_lower(last.id));
            const auto self = ascii_iequals(last.id, walked.loop->id);
            const auto at = *std::find_if(named.begin(), named.end(), [&](const auto entry) { return &definition_at(entry) == &last; });
            if (self && std::any_of(named.begin(), named.end(), [&](const auto entry) {
                    return entry < at && definition_at(entry).category == Category::game_object;
                })) own_values = false;
        }
    }
    if (walked.loop != nullptr && !own_values) return loop_diagnostic(walked);
    chain = std::move(walked.definitions);
    chain_names = std::move(walked.names);
    if (own_values) {
        chain.resize(1);
        chain_names.resize(1);
    }
    return std::nullopt;
}

bool Catalog::read_texts(const std::string_view object_id, const Category category,
    const std::span<const std::string_view> tags, const std::span<std::optional<std::string>> texts) const {
    for (auto& text : texts) text.reset();
    std::vector<const Definition*> chain;
    std::vector<std::string> chain_names;
    if (object_chain(object_id, category, chain, chain_names)) return false;
    // The text of the last occurrence resolve_in() leaves for a tag, layer by layer from the root base.
    for (auto layer = chain.rbegin(); layer != chain.rend(); ++layer) {
        for (const auto& authored : (*layer)->root.children) {
            for (std::size_t index = 0; index < tags.size() && index < texts.size(); ++index) {
                if (!ascii_iequals(authored.name, tags[index]) || ascii_iequals(authored.name, "Variant_Of_Existing_Type")) continue;
                const auto* given = given_node(**layer, authored);
                if (given == nullptr) continue;
                const auto& node = *given;
                if (node.merge_mode == MergeMode::ignored && *layer != chain.back()) continue;
                auto& text = texts[index];
                if (node.merge_mode == MergeMode::merge && !node.multiple_allowed && text) text = token_merge(*text, node.raw_text);
                else text = node.raw_text;
            }
        }
    }
    return true;
}

core::Result<std::shared_ptr<const EffectiveObject>> Catalog::resolve_in(const std::string_view object_id,
    const std::optional<Category> category, const Rebuild* const rebuild) const {
    // One check per call without a recording; with one, the calls, total and slowest call of the load-check report.
    core::load_profile::Scope resolve_scope(core::load_profile::Phase::catalog_resolve);
    if (!impl_) return core::Result<std::shared_ptr<const EffectiveObject>>::failure(diagnostic(
        diagnostic_codes::object_not_found, "catalog is empty"));
    const auto key = (category ? std::string(to_string(*category)) + ":" : std::string(untyped_cache_prefix)) + ascii_lower(object_id);
    // An overlay (with_overrides) caches apart from the load it shares.
    auto& cache_mutex = overlay_ ? overlay_->cache_mutex : impl_->cache_mutex;
    auto& resolve_cache = overlay_ ? overlay_->resolve_cache : impl_->resolve_cache;
    std::shared_ptr<const EffectiveObject> cached;
    {
        const std::scoped_lock lock(cache_mutex);
        const auto found = resolve_cache.find(key);
        if (found != resolve_cache.end()) cached = found->second;
    }
    if (cached) {
        trace_chain(*this, *cached, category);
        return core::Result<std::shared_ptr<const EffectiveObject>>::success(std::move(cached));
    }
    core::load_profile::Scope build_scope(core::load_profile::Phase::catalog_resolve_build);
    core::load_profile::ResolveDepthScope depth_scope;
    std::vector<const Definition*> chain;
    std::vector<std::string> chain_names;
    if (auto broken = object_chain(object_id, category, chain, chain_names))
        return core::Result<std::shared_ptr<const EffectiveObject>>::failure(std::move(*broken));

    depth_scope.depth(chain.size());

    struct Group {
        std::string key;
        std::vector<EffectiveValue> occurrences;
    };
    std::vector<Group> groups;
    std::unordered_map<std::string, std::size_t> group_index;
    const auto& top = *chain.front();
    for (auto layer = chain.rbegin(); layer != chain.rend(); ++layer) {
        const auto& definition = **layer;
        for (const auto& authored : definition.root.children) {
            const auto* given = given_node(definition, authored);
            if (given == nullptr) continue;
            const auto& tag = *given;
            if (ascii_iequals(tag.name, "Variant_Of_Existing_Type")) continue;
            const auto tag_key = ascii_lower(tag.name);
            auto found = group_index.find(tag_key);
            const bool existed = found != group_index.end() && !groups[found->second].occurrences.empty();
            if (tag.merge_mode == MergeMode::ignored && &definition != chain.back()) continue;
            if (found == group_index.end()) {
                found = group_index.emplace(tag_key, groups.size()).first;
                groups.push_back(Group{tag_key, {}});
            }
            auto& occurrences = groups[found->second].occurrences;
            if (tag.merge_mode == MergeMode::merge && tag.multiple_allowed) {
                EffectiveValue value{tag, ValueProvenance::inherited, definition.id, std::nullopt, std::nullopt};
                if (chain.size() == 1) {
                    value.provenance = ValueProvenance::own;
                } else if (&definition == &top) {
                    value.provenance = existed ? ValueProvenance::merged : ValueProvenance::added;
                    if (existed) value.displaced_value = occurrences.front().value;
                }
                occurrences.push_back(std::move(value));
                continue;
            }
            XmlNode effective = tag;
            std::optional<XmlNode> displaced;
            core::HeapOptional<InheritedValue> inherited_real;
            if (existed) displaced = occurrences.back().value;
            if (existed && tag.merge_mode != MergeMode::merge && tag.children.empty() && retail::is_placeholder(tag.raw_text)) {
                const auto& previous = occurrences.back();
                if (!previous.value.children.empty() || !retail::is_placeholder(previous.value.raw_text)) {
                    inherited_real = InheritedValue{previous.value, previous.source_object_id};
                } else {
                    inherited_real = previous.inherited_real;
                }
            }
            if (tag.merge_mode == MergeMode::merge && existed) {
                effective.raw_text = token_merge(occurrences.back().value.raw_text, tag.raw_text);
            }
            ValueProvenance provenance = ValueProvenance::inherited;
            if (chain.size() == 1) provenance = ValueProvenance::own;
            else if (&definition == &top) {
                provenance = !existed ? ValueProvenance::added
                    : tag.merge_mode == MergeMode::merge ? ValueProvenance::merged
                    : ValueProvenance::overridden;
            }
            occurrences.assign(1, EffectiveValue{
                std::move(effective), provenance, definition.id,
                provenance == ValueProvenance::overridden || provenance == ValueProvenance::merged
                    ? std::move(displaced) : std::nullopt, std::move(inherited_real)});
        }
    }

    EffectiveObject result{
        .object_id = top.id,
        .type_name = top.type_name,
        .class_origin = {},
        .category = top.category,
        .chain = std::move(chain_names),
        .values = {},
        .catalog_generation = generation(),
    };
    for (auto& group : groups) {
        for (auto& occurrence : group.occurrences) result.values.push_back(std::move(occurrence));
    }
    if (top.category == Category::game_object && !is_foc_object_class(result.type_name)) {
        for (const auto* ancestor : chain) {
            if (!is_foc_object_class(ancestor->type_name)) continue;
            result.type_name = ancestor->type_name;
            result.class_origin = "ancestor:" + ancestor->type_name;
            break;
        }
        if (result.class_origin.empty()) {
            if (auto implied = class_from_tags(result); !implied.empty()) {
                result.class_origin = "tags:" + implied;
                result.type_name = std::move(implied);
            } else {
                result.class_origin = "unclassed";
            }
        }
    }
    // SG-CLS-01: whatever the element is called, the object creator places a squadron from the effective Squadron_Units
    // alone (debug build): no element name and no ancestor is read. A list-bearing object is a Squadron, except a company
    // (a type with both lists uses one per mode, and a company keeps its land path).
    if (top.category == Category::game_object && ascii_lower(result.type_name) != "squadron"
        && result.single("Squadron_Units") && !result.single("Company_Units")) {
        result.type_name = "Squadron";
        result.class_origin = "tags:Squadron";
    }
    auto shared = std::make_shared<const EffectiveObject>(std::move(result));
    if (rebuild && rebuild->before_keep) rebuild->before_keep();
    {
        const std::scoped_lock lock(cache_mutex);
        // A rebuild never refills a cache that was dropped after it was decided on, nor replaces what a reader made.
        if (!rebuild) resolve_cache.insert_or_assign(key, shared);
        else if (rebuild->trims == (overlay_ ? overlay_->cache_trims : impl_->cache_trims)) resolve_cache.try_emplace(key, shared);
    }
    trace_chain(*this, *shared, category);
    return core::Result<std::shared_ptr<const EffectiveObject>>::success(std::move(shared));
}


} // namespace eawr::data
