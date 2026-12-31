// Compiled with the exchange, independent of the combat rules.
#include "eawr/campaign/auto_resolve_settings.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/ui/auto_resolve_text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <charconv>
#include <optional>
#include <span>
#include <type_traits>

namespace eawr::campaign {
namespace {
namespace tuning {

using Fixed = sim::math::Fixed;
constexpr std::string_view path = "data/xml/revisedautoresolve.xml";
constexpr Fixed factor_limit = Fixed::from_raw(100 * Fixed::scale);

// One traversal defines both the XML spelling and the fingerprint order.
void visit_rules(auto& settings, auto visit) {
    auto& r = settings.rules;
    visit("step_seconds", r.step_seconds);
    visit("default_population", r.default_population);
    visit("seconds", r.seconds);
    visit("recharge_seconds", r.recharge_seconds);
    visit("pyrrhic_units", r.pyrrhic_units);
    visit("focus", r.focus);
    visit("quit", r.quit);
    visit("retreat_fire", r.retreat_fire);
    visit("pursuit", r.pursuit);
    visit("minimum_fire", r.minimum_fire);
    visit("cripple", r.cripple);
    visit("equal", r.equal);
    visit("dominance", r.dominance);
    visit("trial_fire", r.trial_fire);
    visit("luck", r.luck);
    visit("one_sided_loss", r.one_sided_loss);
    visit("heroic_strength", r.heroic_strength);
    visit("heroic_loss", r.heroic_loss);
    visit("upset_strength", r.upset_strength);
    visit("upset_loss", r.upset_loss);
    visit("decisive_strength", r.decisive_strength);
    visit("decisive_loss", r.decisive_loss);
    visit("pyrrhic_loss", r.pyrrhic_loss);
    visit("low", r.low);
    visit("medium", r.medium);
    visit("even_low", r.even_low);
    visit("even_high", r.even_high);
    visit("catch_threshold", r.catch_threshold);
    visit("default_cell", r.default_cell);
    visit("empty_share", r.empty_share);
    visit("difficulty", r.difficulty);
    visit("half_width_share", settings.profile_rules.half_width_share);
    visit("minimum_half_width", settings.profile_rules.minimum_half_width);
    visit("default_half_width", settings.profile_rules.default_half_width);
}

// The land group is a separate element, so its names may repeat those of Rules.
void visit_land(auto& settings, auto visit) {
    auto& land = settings.land_rules;
    visit("half_width_share", land.half_width_share);
    visit("select_box_share", land.select_box_share);
    visit("minimum_half_width", land.minimum_half_width);
    visit("default_half_width", land.default_half_width);
    visit("blast_share", land.blast_share);
    auto& battle = settings.land_battle;
    visit("seconds", battle.seconds);
    visit("advance_seconds", battle.advance_seconds);
    visit("bombing_seconds", battle.bombing_seconds);
    visit("reserve_waves", battle.reserve_waves);
}

bool parse(std::string_view, std::string_view value, bool& out) {
    const auto flag = core::to_lower(value);
    if (flag == "true" || flag == "yes" || flag == "on" || flag == "1") out = true;
    else if (flag == "false" || flag == "no" || flag == "off" || flag == "0") out = false;
    else return false;
    return true;
}

bool parse(std::string_view name, std::string_view value, std::uint32_t& out) {
    std::uint32_t n{};
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end) return false;
    if (name.ends_with("seconds") && n > 86400) return false;
    if (name != "recharge_seconds" && name != "bombing_seconds" && name != "advance_seconds" && name != "reserve_waves" && n == 0)
        return false;
    out = n;
    return true;
}

bool parse(std::string_view name, std::string_view value, Fixed& out) {
    const auto parsed = Fixed::from_decimal(value);
    if (!parsed || parsed.value() < Fixed{}) return false;
    const bool factor = name == "factor" || name == "default_cell" || name == "catch_threshold";
    const bool ratio = name == "dominance" || name.ends_with("_strength") || factor;
    const auto limit = name.ends_with("_half_width") ? Fixed::from_raw(1000000 * Fixed::scale)
        : ratio ? factor_limit : auto_resolve_one;
    if (parsed.value() > limit) return false;
    if (name == "dominance" && parsed.value() <= auto_resolve_one) return false;
    if ((factor || name == "default_half_width" || name == "half_width_share") && parsed.value() == Fixed{})
        return false;
    out = parsed.value();
    return true;
}

std::string identifier(std::string_view value) {
    return core::to_lower(core::trim_view(value));
}

std::string attribute(const data::XmlNode& node, std::string_view key) {
    for (const auto& a : node.attributes)
        if (core::iequals(a.name, key)) return identifier(a.value);
    return {};
}

struct Factors {
    Fixed attack{auto_resolve_one}, durability{auto_resolve_one};
};

struct Overlay {
    AutoResolveSettings settings;
    using Group = std::vector<AutoResolveProfile*>;
    bool bind_profiles{};
    std::map<std::string, Group> types;
    std::map<std::size_t, Group> by_category;
    std::map<std::string, std::size_t> categories;
    std::map<std::string, Factors> units;
    std::map<std::pair<std::string, std::string>, Fixed> classes;
    std::string layer;
    std::map<std::string, const data::XmlAttribute*> overrides;

    // Validate after all Rules elements so a layer can move both bounds past an inherited cutoff.
    void reject_pair(const char* lower, const char* upper) {
        for (const auto* key : {lower, upper}) {
            if (const auto it = overrides.find(key); it != overrides.end()) {
                const auto& a = *it->second;
                skip("Rules." + a.name.str(), a.value, a.source.line);
                settings.notes.back().message += " (check " + std::string(lower) + " and " + upper + ")";
            }
        }
    }

    void validate(const AutoResolveTuning& old) {
        auto& r = settings.rules;
        if (r.low > r.medium) {
            reject_pair("low", "medium");
            r.low = old.low;
            r.medium = old.medium;
        }
        if (r.even_low > AutoResolveTuning::percent(50) || r.even_high < AutoResolveTuning::percent(50)) {
            reject_pair("even_low", "even_high");
            r.even_low = old.even_low;
            r.even_high = old.even_high;
        }
        if (r.seconds > std::uint64_t{r.step_seconds} * AutoResolveTuning::max_steps) {
            reject_pair("seconds", "step_seconds");
            r.seconds = old.seconds;
            r.step_seconds = old.step_seconds;
        }
        // Recheck the other path if restoring the inherited decisive cutoff tightens it.
        for (int pass = 0; pass < 2; ++pass) {
            if (r.heroic_strength >= r.decisive_strength) {
                reject_pair("heroic_strength", "decisive_strength");
                r.heroic_strength = old.heroic_strength;
                r.decisive_strength = old.decisive_strength;
            }
            if (r.upset_strength >= r.decisive_strength) {
                reject_pair("upset_strength", "decisive_strength");
                r.upset_strength = old.upset_strength;
                r.decisive_strength = old.decisive_strength;
            }
        }
    }

    void skip(std::string tag, std::string value, std::optional<std::uint64_t> line,
              std::string_view code = core::diagnostic_codes::invalid_argument) {
        auto& note = settings.notes.emplace_back();
        note.code = code;
        note.layer.mod_id = layer;
        note.file = path;
        note.line = line;
        note.tag = std::move(tag);
        note.authored_value = std::move(value);
        note.action = core::LoadAction::skipped_object;
        note.message = "Ignored auto-resolve entry " + note.tag + " (" + note.authored_value + ")";
    }

    // Check products against the unmodified profiles before replacing a lower layer.
    bool unit_factor(const std::string& unit, bool attack, std::string_view value) {
        Fixed factor, product;
        if (!parse("factor", value, factor)) return false;
        if (bind_profiles) for (const auto* p : types.at(unit))
            if (!sim::math::try_multiply(attack ? p->attack : p->durability, factor, product)) return false;
        auto& row = units[unit];
        (attack ? row.attack : row.durability) = factor;
        return true;
    }

    bool class_factor(const std::string& attacker, const std::string& target, std::string_view value) {
        Fixed factor, product;
        if (!parse("factor", value, factor)) return false;
        if (bind_profiles) for (const auto* p : by_category[categories.at(attacker)]) {
            const auto index = categories.at(target);
            for (const auto& w : p->weapons)
                if (index < w.hit_share.size() && !sim::math::try_multiply(w.hit_share[index], factor, product))
                    return false;
        }
        classes[{attacker, target}] = factor;
        return true;
    }

    void entry(const data::XmlNode& node) {
        const auto tag = node.name.str();
        const auto unit = attribute(node, "Name");
        const auto attacker = attribute(node, "Attacker");
        const auto target = attribute(node, "Target");
        const auto reject = [&](std::string value) { skip(tag, std::move(value), node.source.line); };
        if (!node.children.empty() || !core::trim_view(node.raw_text).empty()) return reject("expected attributes only");
        if (tag == "ForecastLayout" || tag == "ForecastMenu" || tag == "ForecastIntel" || tag == "ForecastPiece") {
            const auto faction = attribute(node, "Faction");
            std::vector<ForecastDisplayOverride> fields;
            for (const auto& a : node.attributes) {
                auto key = identifier(a.name);
                if (key == "faction" || (tag == "ForecastPiece" && key == "name")) continue;
                if (tag == "ForecastPiece" && key == "source") key = unit;
                const auto value = core::trim_view(a.value);
                if (!ForecastDisplay{}.assign(tag, key, value)) {
                    skip(tag + "." + key, a.value, a.source.line);
                    continue;
                }
                fields.push_back({faction, tag, key, std::string(value)});
            }
            // A global change must fit each already customized faction as well.
            // Try the whole element first, allowing related sizes in either order.
            std::map<std::string, ForecastDisplay> skins;
            skins.emplace(faction, settings.forecast_display(faction));
            if (faction.empty()) for (const auto& field : settings.display)
                if (!field.faction.empty() && !skins.contains(field.faction))
                    skins.emplace(field.faction, settings.forecast_display(field.faction));
            const auto admit = [&](const auto& batch) {
                auto trial = skins;
                for (auto& pair : trial) {
                    for (const auto& field : batch) pair.second.assign(field.tag, field.key, field.value);
                    if (!pair.second.fits()) return false;
                }
                skins = std::move(trial);
                settings.display.insert(settings.display.end(), batch.begin(), batch.end());
                return true;
            };
            while (!fields.empty() && !admit(fields)) {
                const auto before = fields.size();
                for (auto it = fields.begin(); it != fields.end();) {
                    if (admit(std::span{&*it, 1})) it = fields.erase(it);
                    else ++it;
                }
                if (fields.size() < before) continue;
                for (const auto& field : fields) skip(tag + "." + field.key, field.value, node.source.line);
                break;
            }
            return;
        }
        if (tag == "Unit") {
            if (unit.empty() || (bind_profiles && !types.contains(unit))) return reject(unit);
        } else if (tag == "Class") {
            if (attacker.empty() || target.empty() ||
                (bind_profiles && (!categories.contains(attacker) || !categories.contains(target))))
                return reject(attacker + "/" + target);
        } else if (tag != "Rules" && tag != "Land" && tag != "Texts") {
            return reject("unknown element");
        }

        const auto before = settings.notes.size();
        for (const auto& a : node.attributes) {
            const auto key = identifier(a.name);
            const auto value = core::trim_view(a.value);
            bool accepted = false;
            if (tag == "Rules") {
                visit_rules(settings, [&](std::string_view name, auto& field) {
                    if (name == key) {
                        accepted = parse(name, value, field);
                        if (accepted) overrides[key] = &a;
                    }
                });
            } else if (tag == "Land") {
                visit_land(settings, [&](std::string_view name, auto& field) {
                    if (name == key) accepted = parse(name, value, field);
                });
            } else if (tag == "Texts") {
                auto it = settings.text_keys.find(key);
                if (it != settings.text_keys.end() && !value.empty() && std::ranges::all_of(value, [](unsigned char ch) {
                        return core::ascii_alnum(ch) || ch == '_';
                    })) {
                    it->second = value;
                    accepted = true;
                }
            } else if (tag == "Unit") {
                if (key == "name") continue;
                if (key == "attack" || key == "durability") {
                    accepted = unit_factor(unit, key == "attack", value);
                }
            } else {
                if (key == "attacker" || key == "target") continue;
                if (key == "factor") {
                    accepted = class_factor(attacker, target, value);
                }
            }
            if (!accepted) skip(tag + "." + a.name.str(), a.value, a.source.line);
        }
        if (settings.notes.size() == before &&
            ((tag == "Unit" && node.attributes.size() == 1) || (tag == "Class" && node.attributes.size() == 2)))
            reject("missing correction factor");
    }

    // Retain only correction nodes until the lazy profile build supplies the names.
    std::vector<std::pair<std::string, data::XmlNode>> pending;

    void load(const vfs::Vfs& files) {
        for (const auto& text : data::ui::auto_resolve_texts) settings.text_keys.emplace(text.slot, text.key);
        const auto candidates = files.candidates(path);
        if (!candidates) return;
        // Same physical-candidate traversal as RevisedFeatures.xml, including the Revised base layer.
        for (bool mods : {false, true}) {
            for (auto it = candidates.value().rbegin(); it != candidates.value().rend(); ++it) {
                if ((it->layer_id != vfs::revised_layer_id) != mods) continue;
                layer = it->layer_id;
                const auto doc = data::load_document(files, *it);
                if (!doc) {
                    skip("XML", doc.error().message, doc.error().line, core::load_note_codes::skipped_xml_file);
                    continue;
                }
                const auto& root = doc.value().root;
                if (root.name != "RevisedAutoResolve") {
                    skip("root", root.name.str(), root.source.line);
                    continue;
                }
                for (const auto& a : root.attributes) skip(a.name.str(), a.value, a.source.line);
                auto& rules = settings.rules;
                const auto inherited = rules;
                for (const auto& node : root.children) {
                    if (node.name == "Unit" || node.name == "Class") pending.emplace_back(layer, node);
                    else entry(node);
                }
                validate(inherited);
                overrides.clear();
            }
        }
    }

    void apply() {
        for (const auto& [type, factors] : units) {
            for (auto* p : types.at(type)) {
                p->attack = sim::math::multiply(p->attack, factors.attack).value();
                p->durability = sim::math::multiply(p->durability, factors.durability).value();
            }
        }
        for (const auto& [pair, factor] : classes) {
            if (factor == auto_resolve_one) continue;
            const auto target = categories.at(pair.second);
            for (auto* p : by_category[categories.at(pair.first)]) {
                for (auto& weapon : p->weapons) {
                    auto& hits = weapon.hit_share;
                    if (hits.size() <= target) hits.resize(target + 1, auto_resolve_one);
                    hits[target] = sim::math::multiply(hits[target], factor).value();
                }
            }
        }
    }

    std::string fingerprint() const {
        // Length-prefixed strings and decimal integers, independent of ABI, indices and XML order.
        std::string bytes;
        const auto put = [&](std::string_view text) {
            bytes += std::to_string(text.size()) + ":";
            bytes += text;
        };
        visit_rules(settings, [&](std::string_view name, auto field) {
            put(name);
            if constexpr (std::is_same_v<decltype(field), Fixed>) put(std::to_string(field.raw()));
            else put(std::to_string(field));
        });
        // Only changed land values join, so a file written before the land group keeps its fingerprint.
        std::map<std::string_view, std::string> built_in;
        const AutoResolveSettings defaults;
        const auto digits = [](const auto& field) {
            if constexpr (std::is_same_v<std::decay_t<decltype(field)>, Fixed>) return std::to_string(field.raw());
            else return std::to_string(field);
        };
        visit_land(defaults, [&](std::string_view name, const auto& field) { built_in.emplace(name, digits(field)); });
        visit_land(settings, [&](std::string_view name, const auto& field) {
            const auto value = digits(field);
            if (value == built_in.at(name)) return;
            put("land");
            put(name);
            put(value);
        });
        for (const auto& [name, factors] : units) {
            if (factors.attack == auto_resolve_one && factors.durability == auto_resolve_one) continue;
            put("unit");
            put(name);
            put(std::to_string(factors.attack.raw()));
            put(std::to_string(factors.durability.raw()));
        }
        for (const auto& [pair, factor] : classes) {
            if (factor == auto_resolve_one) continue;
            put("class");
            put(pair.first);
            put(pair.second);
            put(std::to_string(factor.raw()));
        }
        return core::sha256_hex({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
    }
};

} // namespace tuning
} // namespace

struct AutoResolveOverrides {
    std::size_t rule_notes{};
    std::vector<std::pair<std::string, data::XmlNode>> entries;
};

ForecastPresentation load_forecast_presentation(const vfs::Vfs& files, std::string_view faction) {
    auto settings = read_auto_resolve_settings(files);
    return {settings.forecast_display(faction), std::move(settings.text_keys)};
}

ForecastDisplay AutoResolveSettings::forecast_display(std::string_view faction) const {
    ForecastDisplay result;
    for (const auto& field : display)
        if (field.faction.empty() || core::iequals(field.faction, faction))
            result.assign(field.tag, field.key, field.value);
    return result;
}

AutoResolveSettings read_auto_resolve_settings(const vfs::Vfs& files) {
    tuning::Overlay overlay;
    overlay.load(files);
    const auto rule_notes = overlay.settings.notes.size();
    // The lobby compares normalized factors before the lazy build supplies profile names.
    // Validate names and products against actual profiles when applying the corrections.
    for (const auto& [layer, node] : overlay.pending) {
        overlay.layer = layer;
        overlay.entry(node);
    }
    overlay.settings.fingerprint = overlay.fingerprint();
    if (overlay.pending.empty()) return std::move(overlay.settings);
    auto corrections = std::make_shared<AutoResolveOverrides>();
    corrections->rule_notes = rule_notes;
    corrections->entries = std::move(overlay.pending);
    overlay.settings.corrections = std::move(corrections);
    return std::move(overlay.settings);
}

AutoResolveProfileTuning load_auto_resolve_profile_tuning(const vfs::Vfs& files) {
    return read_auto_resolve_settings(files).profile_rules;
}

AutoResolveSettings apply_auto_resolve_settings(AutoResolveSettings settings, AutoResolveProfiles profiles,
                                               std::span<const std::string> categories, AutoResolveProfiles land) {
    tuning::Overlay overlay;
    overlay.bind_profiles = true;
    overlay.settings = std::move(settings);
    overlay.settings.profiles = std::move(profiles);
    overlay.settings.land_profiles = std::move(land);
    // Both sets index the classes of the same enum. A type can stand in each, and a correction reaches it in both.
    for (auto* set : {&overlay.settings.profiles, &overlay.settings.land_profiles})
        for (auto& p : set->types) {
            const auto name = tuning::identifier(p.type);
            if (!name.empty()) overlay.types[name].push_back(&p);
            overlay.by_category[p.category].push_back(&p);
        }
    for (std::size_t i = 0; i < categories.size(); ++i) {
        const auto name = tuning::identifier(categories[i]);
        if (!name.empty()) overlay.categories.emplace(name, i);
    }
    if (overlay.settings.corrections) {
        // The bound pass repeats syntax checks and adds name and product checks.
        overlay.settings.notes.resize(overlay.settings.corrections->rule_notes);
        for (const auto& [layer, node] : overlay.settings.corrections->entries) {
            overlay.layer = layer;
            overlay.entry(node);
        }
        overlay.settings.corrections.reset();
    }
    overlay.apply();
    overlay.settings.fingerprint = overlay.fingerprint();
    return std::move(overlay.settings);
}

AutoResolveSettings load_auto_resolve_settings(const vfs::Vfs& files, AutoResolveProfiles profiles,
                                              std::span<const std::string> categories) {
    return apply_auto_resolve_settings(read_auto_resolve_settings(files), std::move(profiles), categories);
}

std::uint64_t auto_resolve_file_fingerprint(const vfs::Vfs& files) {
    return auto_resolve_file_fingerprint(read_auto_resolve_settings(files));
}

std::uint64_t auto_resolve_file_fingerprint(const AutoResolveSettings& settings) {
    // A pre-tuning selection used zero for the built-in rules.
    static const auto defaults = [] {
        tuning::Overlay overlay;
        return overlay.fingerprint();
    }();
    const auto& digest = settings.fingerprint;
    if (digest.size() < 16 || digest == defaults) return 0;
    std::uint64_t value{};
    std::from_chars(digest.data(), digest.data() + 16, value, 16);
    return value;
}

} // namespace eawr::campaign
