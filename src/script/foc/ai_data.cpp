#include "ai_data.hpp"
#include "ai_mode.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/script/foc/tactical_ai.hpp"

#include <algorithm>
#include <utility>
#include <unordered_map>
#include <map>

namespace eawr::script::foc::ai {
namespace {

constexpr std::string_view data_error = "EAWR-AI-0102";

core::Diagnostic error(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(data_error);
    diagnostic.message = std::move(message);
    return diagnostic;
}

bool space(char character) { return character == ' ' || character == '\t' || character == '\r' || character == '\n'; }

bool iequal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t index = 0; index < a.size(); ++index) {
        char left = a[index];
        char right = b[index];
        if (left >= 'a' && left <= 'z') left = static_cast<char>(left - ('a' - 'A'));
        if (right >= 'a' && right <= 'z') right = static_cast<char>(right - ('a' - 'A'));
        if (left != right) return false;
    }
    return true;
}

// GS-02: the place of a goal function set's entry before the table mask: FNV-1a (64-bit) of its upper-case name, then
// one Park-Miller step (multiplier 16807, in Schrage's form with 127773 and 2836) over the low 31 bits.
std::uint64_t set_entry_hash(const std::string_view name) {
    std::uint64_t hashed = 0xcbf29ce484222325ULL;
    for (const char character : name) hashed = (hashed ^ static_cast<unsigned char>(character)) * 0x100000001b3ULL;
    const auto value = static_cast<std::int64_t>(hashed & 0x7fffffffULL);
    auto mixed = 16807 * (value % 127773) - 2836 * (value / 127773);
    if (mixed < 0) mixed += 0x7fffffff;
    return static_cast<std::uint64_t>(mixed);
}

// GS-02: a goal function set is walked in the order of the original's hash table of its entry names, not in file order:
// 8 buckets, eight times as many (twice from 512) before the entries would outnumber them; an entry whose bucket is empty
// goes to the end of the list, any other joins its bucket, which stays in ascending name order.
using SetEntry = std::pair<std::string, GoalFunction>;
std::vector<SetEntry> table_order(std::vector<SetEntry> entries) {
    std::vector<SetEntry> walk;
    std::uint64_t buckets = 8;
    const auto place = [&](std::vector<SetEntry>& list, SetEntry entry) {
        const auto bucket = set_entry_hash(entry.first) & (buckets - 1);
        const auto in_bucket = [&](const SetEntry& other) { return (set_entry_hash(other.first) & (buckets - 1)) == bucket; };
        auto at = std::find_if(list.begin(), list.end(), in_bucket);
        while (at != list.end() && in_bucket(*at) && at->first < entry.first) ++at;
        list.insert(at, std::move(entry));
    };
    for (SetEntry& entry : entries) {
        if (walk.size() + 1 > buckets) {
            buckets = buckets < 512 ? buckets * 8 : buckets * 2;
            std::vector<SetEntry> regrouped;
            for (SetEntry& kept : walk) place(regrouped, std::move(kept));
            walk = std::move(regrouped);
        }
        place(walk, std::move(entry));
    }
    return walk;
}

class XmlReader {
public:
    XmlReader(std::string_view path, std::string_view text) : path_(path), text_(text) {}

    core::Result<XmlElement> document() {
        skip_misc();
        auto root = element();
        if (!root) return root;
        return root;
    }

private:
    core::Diagnostic fail(std::string message) const {
        return error(std::string(path_) + ": " + message + " at byte " + std::to_string(cursor_));
    }

    // Comments, declarations and white space between elements.
    void skip_misc() {
        for (;;) {
            while (cursor_ < text_.size() && space(text_[cursor_])) ++cursor_;
            if (text_.compare(cursor_, 4, "<!--") == 0) {
                const std::size_t end = text_.find("-->", cursor_ + 4);
                cursor_ = end == std::string_view::npos ? text_.size() : end + 3;
                continue;
            }
            if (text_.compare(cursor_, 2, "<?") == 0 || text_.compare(cursor_, 2, "<!") == 0) {
                const std::size_t end = text_.find('>', cursor_ + 2);
                cursor_ = end == std::string_view::npos ? text_.size() : end + 1;
                continue;
            }
            return;
        }
    }

    core::Result<XmlElement> element() {
        using ElementResult = core::Result<XmlElement>;
        if (cursor_ >= text_.size() || text_[cursor_] != '<') return ElementResult::failure(fail("expected an element"));
        ++cursor_;
        XmlElement out;
        while (cursor_ < text_.size() && !space(text_[cursor_]) && text_[cursor_] != '>' && text_[cursor_] != '/') {
            out.name.push_back(text_[cursor_++]);
        }
        // Attributes: only Name is kept.
        for (;;) {
            while (cursor_ < text_.size() && space(text_[cursor_])) ++cursor_;
            if (cursor_ >= text_.size()) return ElementResult::failure(fail("unterminated tag"));
            if (text_[cursor_] == '/') {
                if (text_.compare(cursor_, 2, "/>") != 0) return ElementResult::failure(fail("bad empty tag"));
                cursor_ += 2;
                return ElementResult::success(std::move(out));
            }
            if (text_[cursor_] == '>') {
                ++cursor_;
                break;
            }
            std::string attribute;
            while (cursor_ < text_.size() && text_[cursor_] != '=' && !space(text_[cursor_])) attribute.push_back(text_[cursor_++]);
            while (cursor_ < text_.size() && (space(text_[cursor_]) || text_[cursor_] == '=')) ++cursor_;
            if (cursor_ >= text_.size() || (text_[cursor_] != '"' && text_[cursor_] != '\'')) {
                return ElementResult::failure(fail("attribute without a quoted value"));
            }
            const char quote = text_[cursor_++];
            const std::size_t end = text_.find(quote, cursor_);
            if (end == std::string_view::npos) return ElementResult::failure(fail("unterminated attribute"));
            if (iequal(attribute, "Name")) out.name_attribute = std::string(text_.substr(cursor_, end - cursor_));
            cursor_ = end + 1;
        }
        for (;;) {
            if (cursor_ >= text_.size()) return ElementResult::failure(fail("element " + out.name + " is not closed"));
            if (text_.compare(cursor_, 4, "<!--") == 0) {
                const std::size_t end = text_.find("-->", cursor_ + 4);
                cursor_ = end == std::string_view::npos ? text_.size() : end + 3;
                continue;
            }
            if (text_.compare(cursor_, 2, "</") == 0) {
                const std::size_t end = text_.find('>', cursor_);
                if (end == std::string_view::npos) return ElementResult::failure(fail("unterminated end tag"));
                cursor_ = end + 1;
                return ElementResult::success(std::move(out));
            }
            if (text_[cursor_] == '<') {
                auto child = element();
                if (!child) return child;
                out.children.push_back(std::move(child).value());
                continue;
            }
            out.text.push_back(text_[cursor_++]);
        }
    }

    std::string_view path_;
    std::string_view text_;
    std::size_t cursor_{};
};

std::optional<Real> number(std::string_view text) { return parse_real(trimmed(text)); }

// The scalars of gameconstants.xml by upper-case tag. A scan over the root's children, not a full parse: most mistakes
// elsewhere in this large file must not cost the AI its constants (a tag left open still hides the ones after it). As the unit tables read the same file: tag
// names in any case, comments are not values, an empty or `TBD` value changes nothing and the last occurrence wins (ML-23, ML-24).
std::map<std::string, std::string, std::less<>> constant_tags(const std::string_view text) {
    std::map<std::string, std::string, std::less<>> values;
    std::string name;  // the open child of the root
    std::string value;
    int depth = 0;
    const auto close = [&] {
        if (depth == 2 && !data::retail::is_placeholder(value)) values.insert_or_assign(name, trimmed(value));
        --depth;
    };
    const auto after = [&](const std::string_view token, const std::size_t from) {
        const auto end = text.find(token, from);
        return end == std::string_view::npos ? text.size() : end + token.size();
    };
    for (std::size_t at = 0; at < text.size();) {
        if (text[at] != '<') {
            if (depth == 2) value.push_back(text[at]);
            ++at;
            continue;
        }
        const auto rest = text.substr(at);
        if (rest.starts_with("<!--")) {
            at = after("-->", at + 4);
        } else if (rest.starts_with("<![CDATA[")) {
            const auto end = std::min(text.find("]]>", at), text.size());
            if (depth == 2) value += text.substr(at + 9, end - at - 9);
            at = after("]]>", at);
        } else if (rest.starts_with("<?") || rest.starts_with("<!")) {
            at = after(">", at);
        } else if (rest.starts_with("</")) {
            close();
            at = after(">", at);
        } else {
            std::size_t end = at + 1;
            for (char quote = '\0'; end < text.size() && (quote != '\0' || text[end] != '>'); ++end) {
                if (quote != '\0') quote = text[end] == quote ? '\0' : quote;
                else if (text[end] == '"' || text[end] == '\'') quote = text[end];
            }
            const auto tag = text.substr(at + 1, end - at - 1);
            if (++depth == 2) {
                name = upper_case(tag.substr(0, tag.find_first_of(" \t\r\n/")));
                value.clear();
            }
            if (tag.ends_with('/')) close();
            at = std::min(end + 1, text.size());
        }
    }
    return values;
}

GoalType goal_type(const XmlElement& element) {
    GoalType goal;
    goal.name = element.name;
    for (const std::string& flag : split_names(element.child_text("AIGoalApplicationFlags"), "|")) {
        goal.application.insert(upper_case(flag));
    }
    goal.mode = upper_case(element.child_text("GameMode"));
    goal.category = upper_case(element.child_text("Category"));
    goal.reachability = upper_case(element.child_text("Reachability"));
    for (const auto& name : split_names(element.child_text("Global_Exclusions"), ", \t\r\n")) goal.global_exclusions.insert(upper_case(name));
    const auto set = [&](std::string_view tag, Real& field) {
        if (const auto value = number(element.child_text(tag))) field = *value;
    };
    set("Time_Limit", goal.time_limit);
    set("Build_Time_Delay_Tolerance", goal.build_time_delay_tolerance);
    set("Tracking_Duration", goal.tracking_duration);
    set("Per_Failure_Desire_Adjust", goal.per_failure_desire_adjust);
    set("Activation_Tracking_Duration", goal.activation_tracking_duration);
    set("Per_Activation_Failure_Desire_Adjust", goal.per_activation_failure_desire_adjust);
    for (const XmlElement& child : element.children) {
        if (iequal(child.name, "Is_Like")) {
            for (const std::string& like : split_names(child.text, ", \t\r\n")) goal.is_like.push_back(upper_case(like));
        }
    }
    return goal;
}

// LSA-47: an unchecked float: the leading number counts, a value without one is 0.
Real leading_number(const std::string_view text) {
    if (const auto whole = number(text)) return *whole;
    const auto value = data::retail::float_value(text);
    return value ? numeric::from_fixed(value->value) : Real{};
}

std::set<std::string> categories(const XmlElement* section, std::string_view tag) {
    std::set<std::string> out;
    if (section == nullptr) return out;
    for (const XmlElement& child : section->children) {
        if (iequal(child.name, tag)) out.insert(upper_case(trimmed(child.text)));
    }
    return out;
}

} // namespace

const XmlElement* XmlElement::child(std::string_view wanted) const {
    for (const XmlElement& element : children) {
        if (iequal(element.name, wanted)) return &element;
    }
    return nullptr;
}

std::string XmlElement::child_text(std::string_view wanted) const {
    const XmlElement* found = child(wanted);
    return found == nullptr ? std::string() : trimmed(found->text);
}

core::Result<XmlElement> parse_xml(std::string_view path, std::string_view text) {
    return XmlReader(path, text).document();
}

std::string upper_case(std::string_view text) {
    std::string out(text);
    for (char& character : out) {
        if (character >= 'a' && character <= 'z') character = static_cast<char>(character - ('a' - 'A'));
    }
    return out;
}

std::string trimmed(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && space(text[begin])) ++begin;
    while (end > begin && space(text[end - 1])) --end;
    return std::string(text.substr(begin, end - begin));
}

std::vector<std::string> split_names(std::string_view text, std::string_view separators) {
    std::vector<std::string> out;
    std::size_t begin = 0;
    for (std::size_t index = 0; index <= text.size(); ++index) {
        if (index == text.size() || separators.find(text[index]) != std::string_view::npos) {
            std::string name = trimmed(text.substr(begin, index - begin));
            if (!name.empty()) out.push_back(std::move(name));
            begin = index + 1;
        }
    }
    return out;
}

std::vector<std::string> ai_xml_files() { return ai_xml_files(sim::tactical::BattleDomain::space); }

std::vector<std::string> ai_xml_files(const sim::tactical::BattleDomain domain) {
    const auto& paths = ai_mode(domain).required_xml;
    return {paths.begin(), paths.end()};
}

const std::vector<std::string>& mode_templates(const PlayerType& type, const sim::tactical::BattleDomain domain) {
    return domain == sim::tactical::BattleDomain::land ? type.land_templates : type.space_templates;
}

Difficulty resolve_difficulty(const AiData& data, const PlayerType* type, std::string_view level) {
    // The engine's dummy adjustment: every multiplier 1. (The engine's sleep default for an absent tag is 1 s; this
    // loader reads an absent sleep tag as 0 everywhere, so the dummy sleeps 0 too.)
    const Difficulty dummy;
    if (type == nullptr) return dummy;
    // An empty level is the Normal entry (the engine's default level); a level the type does not author plays the dummy.
    const auto named = type->difficulty.find(level.empty() ? std::string("NORMAL") : upper_case(level));
    if (named == type->difficulty.end()) return dummy;
    const auto found = data.difficulties.find(named->second);
    return found == data.difficulties.end() ? dummy : found->second;
}

core::Result<AiData> load_ai_data(
    const std::map<std::string, std::string, std::less<>>& xml, const ConverterFunction& converters) {
    // AI-16: the host freezes the mounted directory inventory. Do not reduce it
    // back to the historical stock fixture filenames here.
    std::vector<std::string> paths;
    for (const auto& [path, text] : xml) {
        static_cast<void>(text);
        std::string normal = path;
        std::transform(normal.begin(), normal.end(), normal.begin(), [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
        });
        if (normal.starts_with("data/xml/ai/") || normal == "data/xml/difficultyadjustments.xml"
            || normal == "data/xml/gameconstants.xml") paths.push_back(std::move(normal));
    }
    return load_ai_data_files(xml, converters, paths);
}

core::Result<AiData> load_ai_data_files(
    const std::map<std::string, std::string, std::less<>>& xml, const ConverterFunction& converters,
    const std::vector<std::string>& paths, const BadRecord bad_record) {
    using DataResult = core::Result<AiData>;
    AiData data;
    std::unordered_map<std::string, const std::string*> files;
    files.reserve(xml.size());
    // Keep the previous case-insensitive first entry in XML-map order, without scanning every file per path.
    for (const auto& [name, text] : xml) files.emplace(upper_case(name), &text);
    std::vector<std::pair<std::string, std::string>> equation_files;
    for (const std::string& path : paths) {
        const auto at = files.find(upper_case(path));
        const std::string* text = at == files.end() ? nullptr : at->second;
        if (text == nullptr) return DataResult::failure(error(path + ": AI XML file missing"));
        if (path.find("/perceptualequations/") != std::string::npos) {
            equation_files.emplace_back(path, *text);
            continue;
        }
        if (path.ends_with("gameconstants.xml")) {
            Constants& constants = data.constants;
            const auto authored = constant_tags(*text);
            const auto constant = [&](const std::string_view tag) {
                const auto found = authored.find(upper_case(tag));
                return found == authored.end() ? nullptr : &found->second;
            };
            if (const auto* value = constant("AIUsesFogOfWarSpace")) {
                if (const auto flag = data::retail::boolean(*value)) constants.uses_fog_space = *flag;
            }
            if (const auto* value = constant("AIUsesFogOfWarLand")) {
                if (const auto flag = data::retail::boolean(*value)) constants.uses_fog_land = *flag;
            }
            const auto set = [&](std::string_view tag, Real& field) {
                if (const auto* value = constant(tag)) {
                    if (const auto parsed = number(*value)) field = *parsed;
                }
            };
            set("AI_SpaceEvaluatorRegionSize", constants.region_size);
            set("AI_LandEvaluatorRegionSize", constants.land_region_size);
            set("DesiredSpaceFOWCellSize", constants.fog_cell_size);
            set("AI_SpaceThreatLookAheadTime", constants.threat_look_ahead);
            set("AI_SpaceThreatRangeCap", constants.threat_range_cap);
            set("AI_SpaceAreaThreatScaleFactor", constants.area_threat_scale);
            set("AI_SpaceThreatDecayStep", constants.threat_decay_step);
            set("Health_Low_Percent_Threshold", constants.health_low_threshold);
            set("Low_Threat_Reachability_Tolerance", constants.low_threat_tolerance);
            set("Medium_Threat_Reachability_Tolerance", constants.medium_threat_tolerance);
            set("High_Threat_Reachability_Tolerance", constants.high_threat_tolerance);
            set("AI_BuildTaskReservationSeconds", constants.build_reservation_seconds);
            Real cells = real(constants.fog_cells_per_threat_cell);
            set("AI_FogCellsPerThreatCell", cells);
            constants.fog_cells_per_threat_cell = std::max<std::int64_t>(1, truncate(cells));
            continue;
        }
        auto document = parse_xml(path, *text);
        if (!document) return DataResult::failure(document.error());
        const XmlElement& root = document.value();
        if (path.find("/players/") != std::string::npos) {
            PlayerType player;
            player.name = root.child_text("Name");
            // LSA-46: read as LSA-P1 reads an integer; an empty value keeps the engine default.
            if (const auto extension = data::retail::integer_value(root.child_text("GoalSetExtensionSize")))
                player.goal_set_extension = extension->value;
            for (const std::string& set : split_names(root.child_text("GoalProposalFunctionSets"), ", \t\r\n")) {
                player.function_sets.push_back(upper_case(set));
            }
            if (const XmlElement* templates = root.child("Templates")) {
                for (const std::string& name : split_names(templates->child_text("Space"), ", \t\r\n")) {
                    player.space_templates.push_back(upper_case(name));
                }
                for (const std::string& name : split_names(templates->child_text("Galactic"), ", \t\r\n")) {
                    player.galactic_templates.push_back(upper_case(name));
                }
                for (const std::string& name : split_names(templates->child_text(ai_mode(sim::tactical::BattleDomain::land).template_tag), ", \t\r\n")) {
                    player.land_templates.push_back(upper_case(name));
                }
            }
            for (const auto mode : {"Galactic", "Space", "Land"}) {
                const auto script = root.child_text(std::string(mode) + "FreeStoreScript");
                if (!script.empty()) player.freestore.emplace(upper_case(mode), script);
            }
            if (const XmlElement* adjustments = root.child("Difficulty_Adjustments")) {
                for (const XmlElement& child : adjustments->children) {
                    player.difficulty.emplace(upper_case(child.name), upper_case(trimmed(child.text)));
                }
            }
            data.players.emplace(upper_case(player.name), std::move(player));
        } else if (path.find("/templates/") != std::string::npos) {
            for (const XmlElement& element : root.children) {
                Template entry;
                entry.name = element.name;
                if (const auto value = number(element.child_text("Priority"))) entry.priority = static_cast<int>(truncate(*value));
                entry.trigger = element.child_text("Trigger");
                entry.untrigger = element.child_text("Un_Trigger");
                if (const XmlElement* budget = element.child("Budget")) {
                    for (const XmlElement& child : budget->children) {
                        entry.budget.insert_or_assign(upper_case(child.name), trimmed(child.text));
                    }
                }
                if (const XmlElement* allowances = element.child("Tactical_Budget_Allowance")) {
                    for (const XmlElement& child : allowances->children) {
                        entry.tactical_allowances.insert_or_assign(upper_case(child.name), leading_number(child.text));
                    }
                }
                if (const XmlElement* on = element.child("Turn_On")) {
                    entry.goals_on = categories(on->child("Goals"), "Category");
                    entry.plans_on = categories(on->child("Plans"), "Goal_Category");
                    entry.goal_types_on = categories(on->child("Goals"), "Goal_Type");
                    entry.plan_types_on = categories(on->child("Plans"), "Goal_Type");
                    entry.plan_names_on = categories(on->child("Plans"), "Name");
                }
                if (const XmlElement* off = element.child("Turn_Off")) {
                    entry.goals_off = categories(off->child("Goals"), "Category");
                    entry.plans_off = categories(off->child("Plans"), "Goal_Category");
                    entry.goal_types_off = categories(off->child("Goals"), "Goal_Type");
                    entry.plan_types_off = categories(off->child("Plans"), "Goal_Type");
                    entry.plan_names_off = categories(off->child("Plans"), "Name");
                }
                data.templates.emplace(upper_case(entry.name), std::move(entry));
            }
        } else if (path.find("/goalfunctions/") != std::string::npos) {
            // The set is named by its file (basicoffensivespaceset.xml -> BASICOFFENSIVESPACESET).
            std::string name = path.substr(path.rfind('/') + 1);
            name = upper_case(name.substr(0, name.size() - 4));
            std::vector<SetEntry> entries;
            for (const XmlElement& element : root.children) {
                // GS-02: entries are keyed by element name; a repeated name keeps the first.
                std::string key = upper_case(element.name);
                if (std::any_of(entries.begin(), entries.end(), [&](const SetEntry& entry) { return entry.first == key; })) continue;
                // WGA-93: a later Function within one entry replaces its earlier binding.
                std::string function;
                for (const auto& child : element.children) if (iequal(child.name, "Function")) function = trimmed(child.text);
                entries.emplace_back(std::move(key), GoalFunction{upper_case(element.child_text("Goal")), std::move(function)});
            }
            std::vector<GoalFunction> functions;
            for (SetEntry& entry : table_order(std::move(entries))) functions.push_back(std::move(entry.second));
            data.function_sets.emplace(std::move(name), std::move(functions));
        } else if (path.find("/goals/") != std::string::npos) {
            for (const XmlElement& element : root.children) {
                GoalType goal = goal_type(element);
                const std::string key = upper_case(goal.name);
                data.goals.emplace(key, std::move(goal));
            }
        } else if (path.ends_with("difficultyadjustments.xml")) {
            for (const XmlElement& element : root.children) {
                Difficulty difficulty;
                if (const auto value = number(element.child_text("Space_AI_Contrast_Multiplier"))) {
                    difficulty.space_contrast_multiplier = *value;
                }
                if (const auto value = number(element.child_text("Space_AI_Goal_Cycle_Sleep_Duration"))) {
                    difficulty.space_goal_cycle_sleep = *value;
                }
                if (const auto value = number(element.child_text("Land_AI_Contrast_Multiplier"))) difficulty.land_contrast_multiplier = *value;
                if (const auto value = number(element.child_text("Land_AI_Goal_Cycle_Sleep_Duration"))) difficulty.land_goal_cycle_sleep = *value;
                if (const auto value = number(element.child_text("Land_Build_Time_Multiplier"))) difficulty.land_build_time_multiplier = *value;
                if (const auto value = number(element.child_text("Galactic_AI_Contrast_Multiplier"))) difficulty.galactic_contrast_multiplier = *value;
                if (const auto value = number(element.child_text("Galactic_Build_Time_Multiplier"))) difficulty.galactic_build_time_multiplier = *value;
                if (const auto value = number(element.child_text("Galactic_AI_Goal_Cycle_Sleep_Duration"))) difficulty.galactic_goal_cycle_sleep = *value;
                if (const auto value = number(element.child_text("Credit_Multiplier"))) difficulty.credit_multiplier = *value;
                if (const auto value = number(element.child_text("Health_Multiplier"))) difficulty.health_multiplier = *value;
                if (const auto value = number(element.child_text("Shield_Multiplier"))) difficulty.shield_multiplier = *value;
                if (const auto value = number(element.child_text("Damage_Multiplier"))) difficulty.damage_multiplier = *value;
                if (const auto value = number(element.child_text("Space_Build_Time_Multiplier"))) difficulty.space_build_time_multiplier = *value;
                difficulty.name = element.name_attribute;
                data.difficulties.emplace(upper_case(element.name_attribute), difficulty);
            }
        }
    }
    auto equations = EquationSet::parse(equation_files, converters,
        bad_record == BadRecord::skip ? &data.rejected_records : nullptr);
    if (!equations) return DataResult::failure(equations.error());
    data.equations = std::move(equations).value();
    return DataResult::success(std::move(data));
}

} // namespace eawr::script::foc::ai

namespace eawr::script::foc {

struct AiDifficultyTable::Data {
    ai::AiData data;
};

core::Result<AiDifficultyTable> AiDifficultyTable::load(const std::map<std::string, std::string, std::less<>>& xml) {
    std::vector<std::string> paths;
    for (const auto& [path, text] : xml) {
        static_cast<void>(text);
        std::string normal = path;
        std::transform(normal.begin(), normal.end(), normal.begin(), [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
        });
        if (normal.starts_with("data/xml/ai/players/") || normal == "data/xml/difficultyadjustments.xml") {
            paths.push_back(std::move(normal));
        }
    }
    const ai::ConverterFunction none = [](std::string_view, std::string_view) { return std::optional<ai::Real>{}; };
    auto loaded = ai::load_ai_data_files(xml, none, paths);
    if (!loaded) return core::Result<AiDifficultyTable>::failure(loaded.error());
    AiDifficultyTable table;
    auto data = std::make_shared<Data>();
    data->data = std::move(loaded).value();
    table.data_ = std::move(data);
    return core::Result<AiDifficultyTable>::success(std::move(table));
}

std::array<std::string, 3> AiDifficultyTable::level_entries(std::string_view player_type) const {
    std::array<std::string, 3> out;
    if (!data_) return out;
    const auto type = data_->data.players.find(ai::upper_case(player_type));
    if (type == data_->data.players.end()) return out;
    std::size_t slot = 0;
    for (const char* level : {"EASY", "NORMAL", "HARD"}) {
        const auto named = type->second.difficulty.find(level);
        const auto entry = named == type->second.difficulty.end() ? data_->data.difficulties.end() : data_->data.difficulties.find(named->second);
        if (entry != data_->data.difficulties.end()) out[slot] = entry->second.name;
        ++slot;
    }
    return out;
}

AiDifficultyAdjustment AiDifficultyTable::resolve(std::string_view player_type, sim::tactical::AiLevel level) const {
    if (!data_) return {};
    const auto type = data_->data.players.find(ai::upper_case(player_type));
    const ai::Difficulty entry = ai::resolve_difficulty(
        data_->data, type == data_->data.players.end() ? nullptr : &type->second, sim::tactical::to_string(level));
    AiDifficultyAdjustment out;
    out.health = entry.health_multiplier;
    out.shield = entry.shield_multiplier;
    out.damage = entry.damage_multiplier;
    out.space_build_time = entry.space_build_time_multiplier;
    out.credit = entry.credit_multiplier;
    out.space_contrast = entry.space_contrast_multiplier;
    out.space_goal_cycle_sleep = entry.space_goal_cycle_sleep;
    out.land_build_time = entry.land_build_time_multiplier;
    out.land_contrast = entry.land_contrast_multiplier;
    out.land_goal_cycle_sleep = entry.land_goal_cycle_sleep;
    return out;
}

} // namespace eawr::script::foc
