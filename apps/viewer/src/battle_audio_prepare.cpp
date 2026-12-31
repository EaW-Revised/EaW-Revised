#include "ability_loop_audio.hpp"
#include "eawr/core/load_profile.hpp"
#include "battle_audio.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/presentation/ui/selection_config.hpp"
#include "audio_output.hpp"
#include "viewer_path.hpp"

#include "eawr/presentation/space/space.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"

#include <godot_cpp/classes/audio_effect_hard_limiter.hpp>
#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/audio_stream_mp3.hpp>
#include <godot_cpp/classes/audio_stream_wav.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <pugixml.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <span>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "battle_audio_internal.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/presentation/audio/audio_degradation.hpp"
#include "eawr/presentation/audio/galactic.hpp"
#include "eawr/presentation/audio/hardpoint_loss.hpp"
#include "eawr/presentation/audio/land_sfx.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_audio_detail;

namespace battle_audio_detail {

[[nodiscard]] std::string trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return std::string(text);
}

[[nodiscard]] bool same(const std::string_view a, const std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const char x, const char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}

[[nodiscard]] std::string tag(const data::EffectiveObject& object, const std::string_view name) {
    // ML-24 (#3631): a blank or TBD variant value inherits from its parent.
    return object.single_text(name);
}

ui::RetreatFactionPresentation read_retreat_faction(const data::Catalog& catalog, const std::string& faction) {
    ui::RetreatFactionPresentation out;
    if (const auto resolved = catalog.resolve(faction, data::Category::faction)) {
        const auto read = [&](const std::string_view key) {
            const auto* field = resolved.value().value(key);
            if (!field) return std::string{};
            data::tag_trace::used(field->value);
            return trim(field->value.raw_text);
        };
        out.begin = read("Space_Retreat_Begin_SFXEvent");
        out.enemy_begin = read("Space_Retreat_Enemy_Begin_SFXEvent");
        out.cancel = read("Space_Retreat_Cancel_SFXEvent");
        out.not_allowed = read("Space_Retreat_Not_Allowed_SFXEvent");
        out.reason = {read("Space_Retreat_Not_Allowed_Reason_1_SFXEvent"), read("Space_Retreat_Not_Allowed_Reason_2_SFXEvent"),
            read("Space_Retreat_Not_Allowed_Reason_3_SFXEvent")};
        out.countdown_text_id = read("Space_Retreat_Countdown_Text_ID");
        out.exit_hyperspace = read("SFXEvent_Exit_Into_Hyperspace"); // FC-R05
        // RP-08: four comma separated 0..255 channels; a malformed list keeps opaque white.
        const auto colour = read("Space_Retreat_Countdown_Color_RGBA");
        std::array<int, 4> channels{255, 255, 255, 255};
        std::size_t index = 0;
        bool valid = !colour.empty();
        for (std::size_t at = 0; at < colour.size() && valid;) {
            std::size_t used = 0;
            if (index == 4) { valid = false; break; }
            try { channels[index++] = std::stoi(colour.substr(at), &used); } catch (...) { valid = false; break; }
            at += used;
            while (at < colour.size() && (colour[at] == ',' || std::isspace(static_cast<unsigned char>(colour[at])) != 0)) ++at;
        }
        if (valid && index == 4)
            for (std::size_t i = 0; i < 4; ++i) out.colour[i] = static_cast<std::uint8_t>(std::clamp(channels[i], 0, 255));
    }
    return out;
}
} // namespace battle_audio_detail

namespace {

[[nodiscard]] std::string lower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(character == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

[[nodiscard]] std::string child(const data::XmlNode& node, const std::string_view name) {
    for (const data::XmlNode& item : node.children) {
        if (same(item.name, name)) return trim(item.raw_text);
    }
    return {};
}

[[nodiscard]] std::vector<audio::Field> fields_of(const data::XmlNode& node) {
    std::vector<audio::Field> fields;
    fields.reserve(node.children.size());
    for (const data::XmlNode& item : node.children) fields.emplace_back(item.name, trim(item.raw_text));
    return fields;
}

[[nodiscard]] std::string attribute(const data::XmlNode& node, const std::string_view name) {
    for (const data::XmlAttribute& item : node.attributes) {
        if (same(item.name, name)) return trim(item.value);
    }
    return {};
}

[[nodiscard]] std::optional<double> number(const std::string& text) {
    if (text.empty()) return std::nullopt;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(value)) return std::nullopt;
    return value;
}

// "Space, Space_Map_Rebel_Ambient_Music_Event": the event of a map environment entry.
[[nodiscard]] std::optional<std::string> environment_entry(const std::string& value, const std::string_view environment) {
    const auto items = audio::split_list(value);
    if (items.size() < 2 || !same(items[0], environment)) return std::nullopt;
    return items[1];
}
} // namespace

const audio::SfxEvent* BattleAudio::event(const std::string_view name, const std::string& where) {
    const std::string text = trim(name);
    if (text.empty()) return nullptr;
    const audio::SfxEvent* found = registry_.find(text);
    if (found == nullptr && missing_events_.insert(where + ": " + text).second) audio::record_undefined_event(text, where);
    return found;
}

void BattleAudio::expand_initial_audio_types(const units::UnitTables& tables, std::set<sim::tactical::TypeId>& first_types) {
    // Follow authored squadron, hangar reserve and ability-created object edges.
    bool changed = true;
    while (changed) {
        const auto count = first_types.size();
        const auto add_index = [&](const std::uint32_t index) {
            if (index < tables.units.size()) first_types.insert(battle::type_id(tables.units[index].id));
        };
        // LC-01: land starts and menus can name a company, while its
        // selectable members carry the response events and sample variants.
        if (options_.land) for (const auto& company : tables.land_companies) {
            if (!first_types.contains(battle::type_id(company.id))) continue;
            for (const auto& member : company.members) {
                first_types.insert(battle::type_id(member.type));
                if (!member.unique_ground_unit.empty()) first_types.insert(battle::type_id(member.unique_ground_unit));
            }
        }
        for (const auto& type : tables.units) {
            if (!first_types.contains(battle::type_id(type.id))) continue;
            for (const auto& member : type.members) add_index(member.craft_index);
            if (type.spawner) {
                for (const auto& entry : type.spawner->starting) if (entry.count > 0) add_index(entry.squadron_index);
                for (const auto& entry : type.spawner->reserves) if (entry.count > 0) add_index(entry.squadron_index);
                for (const auto& list : type.spawner->campaign_starting)
                    for (const auto& entry : list) if (entry.count > 0) add_index(entry.squadron_index);
                for (const auto& list : type.spawner->campaign_reserves)
                    for (const auto& entry : list) if (entry.count > 0) add_index(entry.squadron_index);
            }
            for (const auto* abilities : {&type.abilities, &type.team_abilities})
                for (const auto& ability : *abilities)
                    if (!ability.spawned_object.empty()) first_types.insert(battle::type_id(ability.spawned_object));
                    else if (ability.type == "PROXIMITY_MINES" && ability.land_payload) first_types.insert(ability.land_payload->object);
            for (const auto* buzz : {&type.buzz_droids, &type.team_buzz_droids})
                if (*buzz && !(*buzz)->object_type.empty()) first_types.insert(battle::type_id((*buzz)->object_type));
            if (type.cluster_bomb && !type.cluster_bomb->bomb_type.empty())
                first_types.insert(battle::type_id(type.cluster_bomb->bomb_type));
        }
        changed = first_types.size() != count;
    }
}

void BattleAudio::prepare_event_registry() {
    // BA-01: the SFXEvents in SFXEventFiles order (presets first), each definition in file order.
    const bool additions = std::any_of(catalog_->registry_roots().begin(), catalog_->registry_roots().end(),
        [](const auto& root) { return root.registry_path == "data/xml/sfxeventfilesadditions.xml" && root.outcome == "loaded"; });
    std::vector<const data::Definition*> definitions;
    for (const data::Definition& definition : catalog_->definitions()) {
        if (definition.category == data::Category::sfx && definition.active && (!additions || definition.namespace_winner)) definitions.push_back(&definition);
    }
    std::stable_sort(definitions.begin(), definitions.end(), [](const data::Definition* a, const data::Definition* b) {
        return std::pair(a->registry_order, a->definition_order) < std::pair(b->registry_order, b->definition_order);
    });
    for (const data::Definition* definition : definitions) {
        registry_.add(definition->id, fields_of(definition->root), problems_);
    }
}

template <typename Event>
void BattleAudio::prepare_music_and_faction_cues(const std::string_view local_faction, Event& event) {
    // BA-10, LC-69: the two modes have separate spatial factors and peace times.
    std::optional<double> peace_seconds;
    if (!options_.land) peace_seconds = 15.0; // existing space fallback
    std::array<std::string, 2> summary_names;
    if (auto document = data::load_document(*filesystem_, "data/xml/audio.xml")) {
        const data::XmlNode& root = document.value().root;
        command_cues_[static_cast<std::size_t>(audio::CommandCue::attack)] = event(child(root, "SFXEvent_Command_Bar_Attack"), "Audio");
        command_cues_[static_cast<std::size_t>(audio::CommandCue::attack_move)] = event(child(root, "SFXEvent_Command_Bar_Attack_Move"), "Audio");
        command_cues_[static_cast<std::size_t>(audio::CommandCue::guard)] = event(child(root, "SFXEvent_Command_Bar_Guard"), "Audio");
        command_cues_[static_cast<std::size_t>(audio::CommandCue::move)] = event(child(root, "SFXEvent_Command_Bar_Move"), "Audio");
        command_cues_[static_cast<std::size_t>(audio::CommandCue::stop)] = event(child(root, "SFXEvent_Command_Bar_Stop"), "Audio");
        command_cues_[static_cast<std::size_t>(audio::CommandCue::negative)] = event(child(root, "SFXEvent_GUI_Negative_Feedback"), "Audio");
        command_cues_[static_cast<std::size_t>(audio::CommandCue::waypoint)] = event(child(root, "SFXEvent_Command_Bar_Waypoint"), "Audio");
        if (options_.land) land_hold_sounds_ = {event(child(root, "Telekinesis_SFXEvent_Loop"), "Audio"),
            event(child(root, "Telekinesis_SFXEvent_Damage"), "Audio"), event(child(root, "Telekinesis_SFXEvent_Slam"), "Audio")};
        options_.admission.negative_feedback = command_cues_[static_cast<std::size_t>(audio::CommandCue::negative)];
        for (const auto& item : root.children) {
            const int side = same(item.name, "Music_Event_Battle_End_Summary_Screen_Win") ? 0
                : same(item.name, "Music_Event_Battle_End_Summary_Screen_Lose") ? 1 : -1;
            if (side < 0) continue;
            data::tag_trace::used(item);
            summary_names[static_cast<std::size_t>(side)] = trim(item.raw_text);
        }
        const auto spatial = options_.land ? audio::land_3d(fields_of(root), problems_)
                                           : audio::space_3d(fields_of(root), problems_);
        spatial_audio_available_ = spatial.has_value();
        if (spatial) space_ = *spatial;
        const auto peace_tag = options_.land ? "Music_Land_Battle_To_Ambient_Peace_Seconds"
                                             : "Music_Space_Battle_To_Ambient_Peace_Seconds";
        if (const auto value = number(child(root, peace_tag)); value && *value >= 0.0
            && *value < static_cast<double>(std::numeric_limits<long long>::max()) / tactical::logical_frames_per_second)
            peace_seconds = *value;
        else if (options_.land) problems_.push_back(std::string(peace_tag) + " missing or invalid; no timed return to ambient");
        for (const auto& item : root.children) {
            if (options_.land || !same(item.name, "Delay_Between_Space_Base_Attack_Announcement_Seconds")) continue;
            data::tag_trace::used(item);
            if (const auto value = number(trim(item.raw_text)); value && *value >= 0.0
                && *value <= static_cast<double>(std::numeric_limits<int>::max()) / 30.0) {
                base_warning_delay_frames_ = static_cast<std::uint64_t>(*value * 30.0);
            }
        }
    } else {
        problems_.push_back("data/xml/audio.xml: " + core::format_diagnostic(document.error()));
        problems_.push_back("EAWR-AUDIO-0301: audio.xml unavailable; spatial playback uses 2D");
    }
    // PA-01: the project-side audio rules. A missing or unreadable file only leaves the floor off.
    {
        const auto config = ViewerPath{project_audio_config_}.native();
        std::ifstream stream(config, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        pugi::xml_document document;
        if (!stream || text.size() > (1U << 20) || !document.load_buffer(text.data(), text.size(), pugi::parse_default)) {
            problems_.push_back("EAWR-AUDIO-0303: project-audio.xml missing or unreadable; no project distance-gain floor");
        } else {
            std::vector<audio::Field> fields;
            for (const pugi::xml_node node : document.document_element().children()) fields.emplace_back(node.name(), node.text().get());
            project_audio_ = audio::project_audio_rules(fields, problems_);
        }
    }
    // BA-20: the command rankings.
    if (auto document = data::load_document(*filesystem_, "data/xml/gameconstants.xml")) {
        rankings_ = audio::split_list(child(document.value().root, "Unit_Command_Rankings_By_Category"));
        // SND-33: both thresholds are authored; absent/invalid values silence warnings.
        for (const auto& item : document.value().root.children) {
            auto* threshold = same(item.name, "Health_Low_Percent_Threshold") ? &health_low_threshold_
                : same(item.name, "Health_Critical_Percent_Threshold") ? &health_critical_threshold_ : nullptr;
            if (!threshold) continue;
            data::tag_trace::used(item);
            *threshold = number(trim(item.raw_text));
        }
        if (!health_low_threshold_ || !health_critical_threshold_)
            problems_.push_back("health warnings disabled: missing or invalid Health_Low_Percent_Threshold / Health_Critical_Percent_Threshold");
        if (const auto value = number(child(document.value().root, "SpaceIdleMovementSpeed"))) engine_idle_speed_ = *value;
        if (options_.land) {
            // WLAB-85: an absent time lets the target land at once.
            const auto& constants = document.value().root;
            land_transitions_ = {
                audio::land_transition_services(number(child(constants, "Telekinesis_Transition_Time")).value_or(0.0)),
                audio::land_transition_services(number(child(constants, "Earthquake_Transition_Time")).value_or(0.0))};
        }
    } else {
        problems_.push_back("data/xml/gameconstants.xml: " + core::format_diagnostic(document.error()));
    }
    // BA-40: the music events and the local faction's tactical lists.
    if (auto document = data::load_document(*filesystem_, "data/xml/musicevents.xml")) {
        for (const data::XmlNode& node : document.value().root.children) {
            if (!same(node.name, "MusicEvent")) continue;
            music_events_.push_back(audio::parse_music_event(attribute(node, "Name"), fields_of(node)));
        }
    } else {
        problems_.push_back("data/xml/musicevents.xml: " + core::format_diagnostic(document.error()));
    }
    std::vector<const audio::MusicEvent*> ambient;
    for (std::size_t side = 0; side < summary_names.size(); ++side) {
        if (summary_names[side].empty()) continue;
        const auto found = std::find_if(music_events_.begin(), music_events_.end(),
            [&](const auto& music) { return same(music.name, summary_names[side]); });
        if (found != music_events_.end() && !found->files.empty()) summary_events_[side] = &*found;
        else problems_.push_back("summary music event " + summary_names[side] + " did not resolve to playable files");
    }
    std::vector<const audio::MusicEvent*> battle;
    // WBF-38: the local faction chooses the victory/defeat HUD sound.
    if (auto faction = catalog_->resolve(local_faction, data::Category::faction)) {
        constexpr std::array special_keys{"SFXEvent_HUD_Special_Weapon_Ready", "SFXEvent_HUD_Special_Weapon_Firing",
            "SFXEvent_HUD_Enemy_Special_Weapon_Ready", "SFXEvent_HUD_Enemy_Special_Weapon_Firing"};
        // WSW-33/34: derived lists replace their inherited list as a whole, including empty entries.
        for (auto layer = faction.value().chain.rbegin(); layer != faction.value().chain.rend(); ++layer) {
            const auto* definition = catalog_->find(*layer, data::Category::faction);
            if (!definition) continue;
            for (std::size_t index = 0; index < special_keys.size(); ++index) {
                std::vector<const audio::SfxEvent*> cues;
                for (const auto& item : definition->root.children) if (same(item.name, special_keys[index])) {
                    data::tag_trace::used(item);
                    cues.push_back(event(trim(item.raw_text), std::string(local_faction)));
                }
                if (!cues.empty()) special_speech_[index] = std::move(cues);
            }
        }
        // WGUI-66: a script's Game_Message plays the faction's urgent advisor cue.
        if (const auto* field = faction.value().value("SFXEvent_HUD_Advisor_Urgent")) {
            data::tag_trace::used(field->value);
            advisor_urgent_ = event(trim(field->value.raw_text), std::string(local_faction));
        }
        // SND-65: the local player of a campaign's network battle has overwhelming odds.
        if (const auto* field = faction.value().value("SFXEvent_HUD_Tactical_Victory_Near")) {
            data::tag_trace::used(field->value);
            victory_near_ = event(trim(field->value.raw_text), std::string(local_faction));
        }
        // BA-27: the local player ordered a hardpoint repair.
        if (const auto* field = faction.value().value("SFXEvent_HUD_Repairing")) {
            data::tag_trace::used(field->value);
            command_cues_[static_cast<std::size_t>(audio::CommandCue::repair)] = event(trim(field->value.raw_text), std::string(local_faction));
        }
        // WSL-29: the free garrison's countdown ran out.
        if (const auto* field = faction.value().value("Reinforcements_Ready_SFXEvent")) {
            data::tag_trace::used(field->value);
            reinforcements_ready_ = event(trim(field->value.raw_text), std::string(local_faction));
        }
        // LC-109: the sounds of a squad going into and coming out of a garrison host.
        if (const auto* field = faction.value().value("SFXEvent_Bunker_Garrisoned"); options_.land && field) {
            data::tag_trace::used(field->value);
            garrisoned_ = event(trim(field->value.raw_text), std::string(local_faction));
        }
        if (const auto* field = faction.value().value("SFXEvent_Bunker_Vacated"); options_.land && field) {
            data::tag_trace::used(field->value);
            vacated_ = event(trim(field->value.raw_text), std::string(local_faction));
        }
        // BA-L-04: the Domination countdown and the contested reinforcement point.
        if (options_.land) land_notice_cues_ = audio::bind_land_notice_cues([&](const std::string_view key) -> const audio::SfxEvent* {
            const auto* field = faction.value().value(key);
            if (!field) return nullptr;
            data::tag_trace::used(field->value);
            return event(trim(field->value.raw_text), std::string(local_faction));
        });
        // SND-40: a faction WAV request, independent of production speech streams.
        if (const auto* field = faction.value().value("SFXEvent_Space_Base_Under_Attack_Announcement"); !options_.land && field) {
            data::tag_trace::used(field->value);
            base_under_attack_ = event(trim(field->value.raw_text), std::string(local_faction));
        }
        constexpr std::array keys{"Reinforcements_Selection_SFXEvent", "Reinforcements_Pick_Landing_Zone_SFXEvent", "Reinforcements_Enroute_SFXEvent", "Reinforcements_Cancelled_SFXEvent"};
        for (std::size_t index = 0; index < keys.size(); ++index) {
            reinforcement_sounds_[index] = event(tag(faction.value(), keys[index]), std::string(local_faction));
        }
        for (std::size_t side = 0; side < outcome_events_.size(); ++side) {
            // WGP-206: a corruption mission takes the faction's own win/lose pair.
            const std::string_view key = audio::battle_outcome_hud_tag(side == 0, options_.land, options_.corruption_mission);
            if (const auto* value = faction.value().value(key)) {
                data::tag_trace::used(value->value);
                outcome_events_[side] = event(trim(value->value.raw_text), std::string(local_faction));
            }
        }
    }
    // The lists repeat their tag, which the effective object merges to one value: read the
    // faction's own definition.
    if (const data::Definition* faction = catalog_->find(local_faction, data::Category::faction); faction != nullptr) {
        // SND-54: retain repeated overrides in source order, including blank event entries.
        tactical_music_fields_ = fields_of(faction->root);
        const auto resolved = catalog_->resolve(local_faction, data::Category::faction);
        if (resolved) {
            for (const auto key : {"Music_Event_Tactical_Win", "Music_Event_Tactical_Lose"}) {
                tactical_music_fields_.emplace_back(key, tag(resolved.value(), key));
            }
        }
        const auto find_music = [this](const std::string& name) -> const audio::MusicEvent* {
            for (const audio::MusicEvent& music : music_events_) {
                if (same(music.name, name)) return &music;
            }
            problems_.push_back("music event " + name + " is not in musicevents.xml");
            return nullptr;
        };
        if (options_.land) {
            // Read each repeated list from the nearest faction definition that supplies it.
            std::vector<audio::Field> rows;
            if (resolved) {
                for (const auto key : {"Music_Event_List_Ambient", "Music_Event_List_Battle"}) {
                    for (const auto& layer : resolved.value().chain) {
                        const auto* definition = catalog_->find(layer, data::Category::faction);
                        if (!definition) continue;
                        const auto before = rows.size();
                        for (const auto& item : definition->root.children) if (same(item.name, key)) {
                            data::tag_trace::used(item);
                            rows.emplace_back(key, trim(item.raw_text));
                        }
                        if (rows.size() != before) break;
                    }
                }
            }
            const auto lists = audio::land_music_lists(rows, options_.land_environment);
            music_environment_ = lists.environment;
            if (lists.fallback) problems_.push_back("unmapped land music environment; using faction selector " + music_environment_);
            for (const auto& name : lists.ambient) if (const auto* cue = find_music(name)) ambient.push_back(cue);
            for (const auto& name : lists.battle) if (const auto* cue = find_music(name)) battle.push_back(cue);
            if (ambient.empty() || battle.empty()) problems_.push_back("incomplete land music lists for " + std::string(local_faction));
        } else {
            for (const data::XmlNode& item : faction->root.children) {
                std::vector<const audio::MusicEvent*>* list = same(item.name, "Music_Event_List_Ambient") ? &ambient
                    : same(item.name, "Music_Event_List_Battle") ? &battle : nullptr;
                if (list == nullptr) continue;
                if (const auto name = environment_entry(trim(item.raw_text), "Space")) {
                    if (const audio::MusicEvent* music = find_music(*name)) list->push_back(music);
                }
            }
            if (ambient.empty() || battle.empty()) problems_.push_back("faction " + std::string(local_faction) + " names no space music");
        }
    } else {
        problems_.push_back("faction '" + std::string(local_faction) + "' is not in the XML catalog");
    }
    // MAT-18, SND-71: the demo battle starts no tactical music; the menu's music is the front end's.
    if (!options_.attract_silent) {
        const auto collect = [this](const audio::MusicEvent* music) {
            if (music) battle_music_.insert(music);
        };
        for (const auto* music : ambient) collect(music);
        for (const auto* music : battle) collect(music);
        for (const auto* music : summary_events_) collect(music);
        // Include authored win/lose faction overrides without drawing music RNG.
        for (const auto& [key, value] : tactical_music_fields_) {
            if (!lower(key).starts_with("music_event_tactical_")) continue;
            const auto comma = value.find(',');
            const auto name = trim(comma == std::string::npos ? std::string_view(value)
                : std::string_view(value).substr(comma + 1));
            for (const auto& music : music_events_) if (same(music.name, name)) collect(&music);
        }
        music_ = std::make_unique<audio::MusicDirector>(
            std::move(ambient), std::move(battle),
            peace_seconds ? static_cast<std::uint64_t>(std::llround(*peace_seconds * tactical::logical_frames_per_second))
                          : std::numeric_limits<std::uint64_t>::max());
    }
}

void BattleAudio::prepare_speech_registry() {
    // SND-44: speech is a distinct registry, not a WAV event or a music playlist.
    if (auto document = data::load_document(*filesystem_, "data/xml/speechevents.xml")) {
        for (const data::XmlNode& node : document.value().root.children) {
            if (!same(node.name, "SpeechEvent")) continue;
            const auto parsed = audio::parse_music_event(attribute(node, "Name"), fields_of(node));
            SpeechEvent speech;
            speech.name = parsed.name;
            speech.files = parsed.files;
            speech.volume = parsed.volume;
            speech_events_.try_emplace(lower(speech.name), std::move(speech));
        }
    } else {
        problems_.push_back("speech registry: " + core::format_diagnostic(document.error()));
    }
}

template <typename Event>
void BattleAudio::prepare_unit_cues(const units::UnitTables& tables, const sim::tactical::CombatTable& combat, const std::set<sim::tactical::TypeId>& first_types, const std::map<sim::tactical::TypeId, const audio::SfxEvent*>& spotted, const audio::SfxEvent* generic_spotted, Event& event, bool& binding_unit, bool& first_type) {
    // The cues of one clip's AnimationSFXMaps.txt rows. Models share them. event() also notes a cue for the type being bound
    // (its look-ahead and its preload), so every type asks for its own once, also when another type has bound the key already.
    using AskedRows = std::set<std::pair<bool, std::string_view>>;
    const auto bind_clip_rows = [&](const std::vector<audio::AnimationSfxRow>& rows, AskedRows& asked, const std::string& where) {
        for (const auto& row : rows) {
            const auto& key = row.key;
            if (!asked.emplace(row.surface, key).second) continue;
            if (!row.surface) {
                animation_cues_.emplace(key, event(row.name, where));
                continue;
            }
            SurfaceCues cues;
            if (const auto found = surface_sounds_.find(key); found != surface_sounds_.end()) {
                for (std::size_t surface = 0; surface < cues.by_surface.size(); ++surface)
                    if (const auto* sound = audio::surface_sound_name(found->second, static_cast<std::int32_t>(surface)))
                        cues.by_surface[surface] = event(*sound, where);
            }
            surface_cues_.emplace(key, cues);
        }
    };
    std::map<std::string, std::map<tactical::TypeId, std::string>> lucky_projectiles;
    for (const auto& holder : tables.units) {
        const auto& abilities = holder.kind == units::UnitKind::squadron ? holder.team_abilities : holder.abilities;
        for (const auto& ability : abilities) {
            if (tactical::ability_kind(ability.type) != tactical::AbilityKind::lucky_shot || ability.projectile_override.empty()) continue;
            if (holder.kind != units::UnitKind::squadron) lucky_projectiles[holder.id].insert_or_assign(battle::type_id(holder.id), ability.projectile_override);
            else for (const auto& member : holder.members)
                if (member.craft_index < tables.units.size())
                    lucky_projectiles[tables.units[member.craft_index].id].insert_or_assign(battle::type_id(holder.id), ability.projectile_override);
        }
    }
    std::map<std::string, std::string> ability_projectiles;
    for (const units::UnitType& squadron : tables.units) {
        if (squadron.kind != units::UnitKind::squadron) continue;
        for (const units::Ability& ability : squadron.team_abilities) {
            if (ability.type != "ION_CANNON_SHOT" || ability.projectile_override.empty()) continue;
            for (const units::SquadronMember& member : squadron.members) {
                if (member.craft_index < tables.units.size())
                    ability_projectiles.emplace(tables.units[member.craft_index].id, ability.projectile_override);
            }
        }
    }
    // The build lines of a buildable object: a unit row, or on land the company object that is bought (BA-60, BA-61).
    const auto bind_build_speech = [&](TypeSounds& sounds, const data::EffectiveObject& value) {
        const auto production_speech = [&](const std::string_view key) {
            const auto field = value.single(key);
            if (!field) return static_cast<const SpeechEvent*>(nullptr);
            const auto* speech = speech_event(trim(field->value.raw_text));
            if (first_type && speech) preload_speech_events_.insert(lower(speech->name));
            return speech;
        };
        sounds.build_underway_speech = production_speech("Build_Speech_Underway");
        sounds.build_completed_speech = production_speech("Build_Speech_Completed");
        sounds.build_stopped_speech = production_speech("Build_Speech_Stopped");
    };
    const auto bind_build_cues = [&](TypeSounds& sounds, const data::EffectiveObject& value, const std::string& where) {
        // WBP-20: local tactical lines use the generic build line only as fallback.
        sounds.build_started = event(tag(value, "SFXEvent_Tactical_Build_Started"), where);
        if (sounds.build_started == nullptr) sounds.build_started = event(tag(value, "SFXEvent_Build_Started"), where);
        sounds.build_complete = event(tag(value, "SFXEvent_Tactical_Build_Complete"), where);
        if (sounds.build_complete == nullptr) sounds.build_complete = event(tag(value, "SFXEvent_Build_Complete"), where);
        // WPR-31: explicit tactical cancellation uses the same tactical/generic fallback.
        sounds.build_cancelled = event(tag(value, "SFXEvent_Tactical_Build_Cancelled"), where);
        if (sounds.build_cancelled == nullptr) sounds.build_cancelled = event(tag(value, "SFXEvent_Build_Cancelled"), where);
    };
    binding_unit = true;
    for (const units::UnitType& type : tables.units) {
        // BA-L-01: land setup seeds can be company IDs. Warm the effective
        // physical profiles that actually emit shots and attached loops.
        first_type = first_types.contains(battle::type_id(type.id))
            || (options_.preload && tables.domain == tactical::BattleDomain::land && combat.find(battle::type_id(type.id)));
        collect_ = &type_cues_[battle::type_id(type.id)];
        // WAB-75: the droid object's arming cue comes from the ability that creates it.
        for (const auto* buzz : {&type.buzz_droids, &type.team_buzz_droids}) {
            if (!*buzz || (*buzz)->object_type.empty()) continue;
            const auto seconds = (*buzz)->activation_seconds.value_or(sim::math::Fixed{});
            const auto frames = seconds.raw() > 0
                ? static_cast<std::uint64_t>(seconds.raw()) * tactical::logical_frames_per_second
                    / static_cast<std::uint64_t>(sim::math::Fixed::scale)
                : 0U;
            droid_arming_.try_emplace(battle::type_id((*buzz)->object_type),
                DroidArming{event((*buzz)->activate_sfx, type.id), frames});
        }
        TypeSounds sounds;
        sounds.name = type.id;
        sounds.squadron = type.kind == units::UnitKind::squadron;
        sounds.categories = type.category_mask;
        auto object = catalog_->resolve(type.id, data::Category::game_object);
        if (!object) {
            problems_.push_back("unit " + type.id + ": " + core::format_diagnostic(object.error()));
            types_.emplace(battle::type_id(type.id), std::move(sounds));
            continue;
        }
        const data::EffectiveObject& value = object.value();
        const std::string where = type.id;
        // SND-40: base eligibility follows behaviour, never category or station size.
        const auto base_behavior = [](const std::string& name) {
            return same(name, "DUMMY_STAR_BASE") || same(name, "DUMMY_ORBITAL_STRUCTURE");
        };
        const auto& behavior = type.footprint.hazard;
        const auto buzz_behavior = [](const std::string& name) { return same(name, "BUZZ_DROIDS"); };
        const auto ambient_behavior = [](const std::string& name) { return same(name, "AMBIENT_SFX"); };
        sounds.ambient_locomotor = type.locomotion;
        sounds.ambient_buzz_droids = std::any_of(behavior.behavior.begin(), behavior.behavior.end(), buzz_behavior)
            || std::any_of(behavior.space_behavior.begin(), behavior.space_behavior.end(), buzz_behavior);
        sounds.ambient_service = std::any_of(behavior.behavior.begin(), behavior.behavior.end(), ambient_behavior)
            || std::any_of(behavior.space_behavior.begin(), behavior.space_behavior.end(), ambient_behavior);
        // SND-46 (#10877): a land flyer lists AMBIENT_SFX and its locomotor under LandBehavior (the stock speeder's
        // flight sound is its ambient-moving fly-by; it authors no engine loop).
        if (options_.land) {
            const std::string land_behavior = tag(value, "LandBehavior");
            if (core::to_lower(land_behavior).find("flying_locomotor") != std::string::npos) {
                sounds.ambient_locomotor = true;
                // SND-46, LR6-18. An authored zero retains the physical origin.
                sounds.flyby_height = type.ranged_target_z_adjust
                    ? static_cast<double>(type.ranged_target_z_adjust->raw()) / sim::math::Fixed::scale : 6.0;
                sounds.ambient_service = sounds.ambient_service
                    || core::to_lower(land_behavior).find("ambient_sfx") != std::string::npos;
            }
        }
        sounds.base = std::any_of(behavior.behavior.begin(), behavior.behavior.end(), base_behavior)
            || std::any_of(behavior.space_behavior.begin(), behavior.space_behavior.end(), base_behavior);
        const auto selectable_behavior = [](const std::string& name) { return same(name, "SELECTABLE"); };
        sounds.selectable = std::any_of(behavior.behavior.begin(), behavior.behavior.end(), selectable_behavior)
            || std::any_of(behavior.space_behavior.begin(), behavior.space_behavior.end(), selectable_behavior);
        sounds.community_property = type.community_property || type.station_community_property;
        if (const auto sighting = value.single("Play_SFXEvent_On_Sighting")) {
            data::tag_trace::used(sighting->value);
            sounds.announce_sighting = same(trim(sighting->value.raw_text), "true")
                || same(trim(sighting->value.raw_text), "yes") || trim(sighting->value.raw_text) == "1";
        }
        const auto spotted_type = spotted.find(battle::type_id(type.id));
        sounds.spotted = spotted_type == spotted.end() ? generic_spotted : spotted_type->second;
        bind_build_speech(sounds, value);
        const audio::SfxEvent* unit_fire = event(tag(value, "SFXEvent_Fire"), where);
        sounds.special_ready = event(tag(value, "SFXEvent_Special_Weapon_Ready"), where);
        sounds.death = event(tag(value, "Death_SFXEvent_Start_Die"), where);
        {
            // UA-17: the end sound belongs to what the unit leaves behind: a Death_Clone type, else its own.
            const auto wreck_cue = [&](const std::string& wreck, const data::EffectiveObject& object) {
                if (!options_.land && !same(wreck, type.id)) {
                    const auto* start = event(tag(object, "Death_SFXEvent_Start_Die"), wreck);
                    wreck_start_cues_.insert_or_assign(core::to_lower(wreck), start);
                }
                const std::string name = tag(object, "Death_SFXEvent_End_Die");
                if (!name.empty()) wreck_end_cues_.insert_or_assign(audio::detail::animation_sfx_lower(wreck), event(name, wreck));
            };
            wreck_cue(type.id, value);
            for (const data::EffectiveValue& entry : value.values) {
                const auto comma = entry.value.raw_text.find(',');
                if (!same(entry.value.name, "Death_Clone") || comma == std::string::npos) continue;
                if (!options_.land) sounds.death_clones.push_back(entry.value.raw_text);
                const std::string wreck = trim(std::string_view(entry.value.raw_text).substr(comma + 1));
                if (const auto object = catalog_->resolve_shared(wreck, data::Category::game_object))
                    wreck_cue(wreck, *object.value());
            }
        }
        sounds.unit_lost = event(tag(value, "SFXEvent_Unit_Lost"), where);
        sounds.spin_death = event(tag(value, "Spin_Away_On_Death_SFXEvent_Start_Die"), where);
        sounds.asteroid_damage = event(tag(value, "SFXEvent_Damaged_By_Asteroid"), where);
        sounds.health_warning = audio::bind_health_warning_cues(
            [&](const std::string_view key) { return event(tag(value, key), where); });
        sounds.all_weapons_lost = event(tag(value, "SFXEvent_Hardpoint_All_Weapons_Destroyed"), where);
        sounds.ambient_moving = event(tag(value, "SFXEvent_Ambient_Moving"), where);
        sounds.engine_idle = event(tag(value, "SFXEvent_Engine_Idle_Loop"), where);
        sounds.engine_moving = event(tag(value, "SFXEvent_Engine_Moving_Loop"), where);
        sounds.turret_loop = event(tag(value, "SFXEvent_Turret_Rotating_Loop"), where); // BA-89
        if (sounds.turret_loop && sounds.turret_loop->play_count != -1) {
            problems_.push_back(where + ": turret rotating event must be a loop");
            sounds.turret_loop = nullptr;
        }
        if (sounds.turret_loop) has_turret_loops_ = true;
        sounds.cinematic_focus = event(tag(value, "SFXEvent_Engine_Cinematic_Focus_Loop"), where);
        if (sounds.cinematic_focus && sounds.cinematic_focus->play_count != -1) {
            problems_.push_back(where + ": cinematic focus event must be a loop");
            sounds.cinematic_focus = nullptr;
            sounds.cinematic_focus_invalid = true;
        }
        sounds.draw_weapon = event(tag(value, "SFXEvent_Draw_Weapon"), where);
        sounds.holster_weapon = event(tag(value, "SFXEvent_Holster_Weapon"), where);
        sounds.fleet_move = event(tag(value, "SFXEvent_Fleet_Move"), where);
        sounds.self_destruct_start = event(tag(value, "Selt_Destruct_SFXEvent_Start_Die"), where); // WSD-11
        // WR-44, RP-02/RP-03: the type cues that take precedence over the faction retreat cues.
        sounds.retreat_start = event(tag(value, "SFXEvent_Retreat_Start"), where);
        sounds.retreat_cancel = event(tag(value, "SFXEvent_Retreat_Cancel"), where);
        sounds.retreat_jump = event(tag(value, "SFXEvent_Retreat_Engines_Jump"), where); // FC-R05
        for (auto* sound : {&sounds.engine_idle, &sounds.engine_moving}) {
            if (*sound && (!(*sound)->is_3d || (*sound)->play_count != -1)) {
                problems_.push_back(where + ": engine event must be a spatial loop");
                *sound = nullptr;
            }
        }
        if (options_.land) {
            if (const std::string blast{audio::land_self_destruct_object(type)}; !blast.empty()) {
                if (const auto blown = catalog_->resolve(blast, data::Category::game_object))
                    sounds.self_destruct_blast = event(tag(blown.value(), "Projectile_SFXEvent_Detonate"), blast);
            }
            const auto* loop = event(tag(value, "SFXEvent_Ambient_Loop"), where);
            sounds.land_loop = audio::land_ambient_loop(loop, sounds.engine_idle, sounds.engine_moving);
        }
        if (options_.land && !animation_sfx_.empty()) {
            // The clips of this type's land model (or its animation override) name their sound rows.
            const auto base_of = [](std::string name) {
                name = lower(name);
                if (const auto slash = name.rfind('/'); slash != std::string::npos) name.erase(0, slash + 1);
                if (const auto dot = name.rfind('.'); dot != std::string::npos) name.erase(dot);
                return name;
            };
            const auto override_name = tag(value, "Land_Model_Anim_Override_Name");
            const auto model_base = base_of(override_name.empty() ? tag(value, "Land_Model_Name") : override_name);
            AskedRows asked;
            for (const auto& [clip, rows] : animation_sfx_)
                if (audio::animation_clip_of_model(clip, model_base)) bind_clip_rows(rows, asked, where);
        }
        // SND-46: integer seconds, positive and ordered; defaults are five and ten seconds.
        if (sounds.ambient_moving) {
            const auto delays = audio::ambient_moving_delays(tag(value, "SFXEvent_Ambient_Moving_Min_Delay_Seconds"),
                tag(value, "SFXEvent_Ambient_Moving_Max_Delay_Seconds"), where, problems_);
            if (delays) {
                sounds.ambient_min_delay = (*delays)[0];
                sounds.ambient_max_delay = (*delays)[1];
            } else sounds.ambient_moving = nullptr;
        }
        bind_build_cues(sounds, value, where);
        sounds.sold = event(tag(value, "SFXEvent_Sold_Tactical"), where);
        sounds.select = event(tag(value, "SFXEvent_Select"), where);
        sounds.move = event(tag(value, "SFXEvent_Move"), where);
        sounds.attack = event(tag(value, "SFXEvent_Attack"), where);
        sounds.group_move = event(tag(value, "SFXEvent_Group_Move"), where);
        sounds.group_attack = event(tag(value, "SFXEvent_Group_Attack"), where);
        sounds.select_ability = event(tag(value, "SFXEvent_Select_With_Non_Hero_Ability"), where);
        sounds.move_ability = event(tag(value, "SFXEvent_Move_With_Non_Hero_Ability"), where);
        sounds.attack_ability = event(tag(value, "SFXEvent_Attack_With_Non_Hero_Ability"), where);
        sounds.assist_move = event(tag(value, "SFXEvent_Assist_Move"), where);
        sounds.assist_attack = event(tag(value, "SFXEvent_Assist_Attack"), where);
        sounds.move_asteroid = event(tag(value, "SFXEvent_Move_Into_Asteroid_Field"), where);
        sounds.move_nebula = event(tag(value, "SFXEvent_Move_Into_Nebula"), where);
        sounds.stop = event(tag(value, "SFXEvent_Stop"), where);
        sounds.guard = event(tag(value, "SFXEvent_Guard"), where);
        // BA-25: repeated hardpoint-kind/event pairs, with derived entries replacing that kind.
        for (auto layer = value.chain.rbegin(); layer != value.chain.rend(); ++layer) {
            const data::Definition* definition = catalog_->find(*layer, data::Category::game_object);
            if (definition == nullptr) continue;
            for (const data::XmlNode& item : definition->root.children) {
                if (same(item.name, "SFXEvent_Hardpoint_Destroyed")) {
                    data::tag_trace::used(item);
                    audio::read_hardpoint_loss(item.raw_text, sounds.hardpoint_loss,
                        [&event, &where](const std::string& name) { return event(name, where); });
                }
                if (!same(item.name, "SFXEvent_Attack_Hardpoint")) continue;
                data::tag_trace::used(item);
                const auto pair = audio::split_list(item.raw_text);
                if (pair.size() == 2) sounds.attack_hardpoint[lower(pair[0])] = event(pair[1], where);
            }
        }
        if (const auto ranking = audio::leading_integer(tag(value, "Ranking_In_Category"))) sounds.ranking = *ranking;
        // BA-52: each modelled ability's voice lines, ION_CANNON_SHOT (#561) included. The ability kinds
        // the simulation does not have play nothing.
        if (const data::EffectiveValue* abilities = value.value("Unit_Abilities_Data")) {
            for (const data::XmlNode& ability : abilities->value.children) {
                if (!same(ability.name, "Unit_Ability")) continue;
                const auto ability_name = child(ability, "Type");
                if (same(ability_name, "EJECT_VEHICLE_THIEF")) sounds.vehicle_thief = true;
                // WLAB-01: the two domains have different ability vocabularies.
                const auto kind = options_.land ? tactical::land_ability_kind(ability_name) : tactical::ability_kind(ability_name);
                if (kind == tactical::AbilityKind::none) continue;
                sounds.ability_voices[kind] = {event(child(ability, "SFXEvent_GUI_Unit_Ability_Activated"), where),
                                               event(child(ability, "SFXEvent_GUI_Unit_Ability_Deactivated"), where)};
                // BA-53/54: targeting acknowledgement and successful spawn use the source object.
                sounds.ability_targets[kind] = event(child(ability, "SFXEvent_Target_Ability"), where);
                if (ability_loop_audio::supported(kind)) {
                    for (const auto& field : ability.children)
                        if (same(field.name, "SFXEvent_Special_Ability_Loop")) data::tag_trace::used(field);
                    sounds.ability_loops[kind] = ability_loop_audio::bind(kind,
                        [&] { return child(ability, "SFXEvent_Special_Ability_Loop"); },
                        [&](const auto& name) { return event(name, where); });
                    if (kind == tactical::AbilityKind::super_laser) {
                        for (const auto& nested : type.special_abilities) {
                            if (nested.kind == tactical::SpecialAbilityKind::super_laser
                                && same(nested.name, child(ability, "GUI_Activated_Ability_Name"))) {
                                sounds.super_laser_fire_delay = nested.fire_delay_frames;
                                break;
                            }
                        }
                    }
                }
            }
        }
        // WLAB-85: the nested handlers' own sounds.
        if (options_.land) for (const auto& row : type.land_ability_sounds) {
            const auto cue = [&](const std::string& name) { return name.empty() ? nullptr : event(name, where); };
            sounds.land_abilities[row.kind] = {cue(row.look.activate_sfx), cue(row.look.target_sfx), cue(row.look.success_sfx),
                cue(row.look.fail_sfx), cue(row.look.object_sfx), row.loop_frames};
        }
        // WLK-01/06: the runtime team's Lucky cue belongs to its authored container.
        if (type.kind == units::UnitKind::squadron && !type.team_type.empty()) {
            const auto team = catalog_->resolve(type.team_type, data::Category::game_object);
            const auto* abilities = team ? team.value().value("Unit_Abilities_Data") : nullptr;
            if (abilities) for (const auto& ability : abilities->value.children) {
                if (!same(ability.name, "Unit_Ability")
                    || tactical::ability_kind(child(ability, "Type")) != tactical::AbilityKind::lucky_shot) continue;
                sounds.ability_targets[tactical::AbilityKind::lucky_shot] =
                    event(child(ability, "SFXEvent_Target_Ability"), type.team_type);
            }
        }
        // WCB-02: the named handler's launch cue is distinct from the button voice.
        if (type.cluster_bomb) {
            if (const auto* handlers = value.value("Abilities")) for (const auto& handler : handlers->value.children) {
                if (!same(handler.name, "Cluster_Bomb_Ability")
                    || !same(attribute(handler, "Name"), type.cluster_bomb->name)) continue;
                for (const auto& field : handler.children)
                    if (same(field.name, "SFXEvent_Activate")) data::tag_trace::used(field);
                sounds.ability_targets[tactical::AbilityKind::cluster_bomb] = event(child(handler, "SFXEvent_Activate"), where);
            }
        }
        if (!type.under_construction && !type.damage_stages.empty()) {
            sounds.damage_stages = type.damage_stages;
            for (const auto& name : type.damage_stage_sfx)
                sounds.damage_stage.push_back(same(name, "null") ? nullptr : event(name, where));
        }
        const auto& healing = type.kind == units::UnitKind::squadron ? type.team_special_abilities : type.special_abilities;
        for (const auto& nested : healing)
            sounds.heal_pulses.push_back(nested.kind == tactical::SpecialAbilityKind::force_healing
                ? event(nested.heal_sfx, where) : nullptr);
        for (const auto& nested : type.special_abilities) {
            if (nested.kind == tactical::SpecialAbilityKind::blast && nested.charged_blast)
                sounds.blast_activate = event(nested.charged_blast->activate_sfx, where);
            if (nested.kind == tactical::SpecialAbilityKind::corrupt_systems && !nested.corrupt_activate_sfx.empty())
                sounds.corrupt_activate = event(nested.corrupt_activate_sfx, where);
            if (nested.kind == tactical::SpecialAbilityKind::laser_defense && !nested.defence_zap_sfx.empty())
                sounds.point_defence_zap = event(nested.defence_zap_sfx, where);
            if (nested.kind == tactical::SpecialAbilityKind::redirect_blaster && !nested.redirect_activate_sfx.empty()
                && sounds.redirect_block == nullptr)
                sounds.redirect_block = event(nested.redirect_activate_sfx, where);
            if (nested.kind == tactical::SpecialAbilityKind::absorb_blaster && !nested.absorb_activate_sfx.empty()
                && sounds.absorb == nullptr)
                sounds.absorb = event(nested.absorb_activate_sfx, where);
        }
        const auto projectile_events = [&](const std::string& projectile, const std::uint32_t slot,
                                            const tactical::ProjectileProfileKind kind = tactical::ProjectileProfileKind::ordinary,
                                            const tactical::TypeId holder = 0) {
            auto shot = catalog_->resolve(projectile, data::Category::game_object);
            if (!shot) {
                problems_.push_back("projectile " + projectile + ": " + core::format_diagnostic(shot.error()));
                return;
            }
            auto& plain = kind == tactical::ProjectileProfileKind::lucky_shot ? sounds.lucky_detonate[holder]
                : kind == tactical::ProjectileProfileKind::ability ? sounds.ability_detonate
                : kind == tactical::ProjectileProfileKind::barrage ? sounds.barrage_detonate
                : kind == tactical::ProjectileProfileKind::maximum_firepower ? sounds.maximum_firepower_detonate
                : kind == tactical::ProjectileProfileKind::charged_blast ? sounds.charged_detonate : sounds.detonate;
            auto& armor = kind == tactical::ProjectileProfileKind::lucky_shot ? sounds.lucky_detonate_armor[holder]
                : kind == tactical::ProjectileProfileKind::ability ? sounds.ability_detonate_armor
                : kind == tactical::ProjectileProfileKind::barrage ? sounds.barrage_detonate_armor
                : kind == tactical::ProjectileProfileKind::maximum_firepower ? sounds.maximum_firepower_detonate_armor
                : kind == tactical::ProjectileProfileKind::charged_blast ? sounds.charged_detonate_armor : sounds.detonate_armor;
            if (tables.domain == tactical::BattleDomain::land && kind == tactical::ProjectileProfileKind::ordinary)
                sounds.land_projectiles.emplace(slot, battle::type_id(projectile));
            plain[slot] = event(tag(shot.value(), "Projectile_SFXEvent_Detonate"), projectile);
            armor[slot] = event(tag(shot.value(), "Projectile_SFXEvent_Detonate_Reduced_By_Armor"), projectile);
        };
        for (std::size_t index = 0; index < type.hardpoints.size(); ++index) {
            const units::Hardpoint& hardpoint = type.hardpoints[index];
            sounds.hardpoint_types.push_back(lower(hardpoint.type_name));
            const auto slot = static_cast<std::uint32_t>(index);
            auto point = catalog_->resolve(hardpoint.id, data::Category::hardpoint);
            const audio::SfxEvent* death = nullptr;
            if (point) {
                // BA-14: the hardpoint's Fire_SFXEvent, else its parent's SFXEvent_Fire.
                if (hardpoint.weapon && !hardpoint.weapon->projectile.empty()) {
                    const audio::SfxEvent* own = event(tag(point.value(), "Fire_SFXEvent"), hardpoint.id);
                    if (tables.domain != tactical::BattleDomain::land || !hardpoint.weapon->appearance_delay_frames.value_or(0))
                        sounds.fire[slot] = audio::hardpoint_fire_sound(own, unit_fire);
                    projectile_events(hardpoint.weapon->projectile, slot);
                    if (!hardpoint.weapon->charged_projectile.empty())
                        projectile_events(hardpoint.weapon->charged_projectile, slot, tactical::ProjectileProfileKind::charged_blast);
                }
                // BA-17: Death_Explosion_SFXEvent, else the breakoff prop's Death_SFXEvent_Start_Die.
                const audio::SfxEvent* const own_death = event(tag(point.value(), "Death_Explosion_SFXEvent"), hardpoint.id);
                const audio::SfxEvent* prop_death = nullptr;
                const std::string prop = tag(point.value(), "Death_Breakoff_Prop");
                if (own_death == nullptr && !prop.empty()) {
                    if (auto prop_object = catalog_->resolve(prop, data::Category::game_object)) {
                        prop_death = event(tag(prop_object.value(), "Death_SFXEvent_Start_Die"), prop);
                    }
                }
                death = audio::hardpoint_death_sound(own_death, prop_death);
            } else {
                problems_.push_back("hardpoint " + hardpoint.id + ": " + core::format_diagnostic(point.error()));
            }
            sounds.hardpoint_deaths.push_back(death);
        }
        if (type.weapon && !type.weapon->projectile.empty()) {
            sounds.fire[tactical::object_weapon] = unit_fire;
            projectile_events(type.weapon->projectile, tactical::object_weapon);
        }
        for (std::size_t index = 0; index < type.death_projectiles.size(); ++index)
            projectile_events(type.death_projectiles[index],
                tactical::death_projectile_slot_flag | static_cast<std::uint32_t>(index));
        if (!type.retreat_self_destruct.empty()) projectile_events(type.retreat_self_destruct, tactical::retreat_explosion_slot_flag);
        sounds.hardpoint_points.assign(type.hardpoints.size(), sim::math::Vec3{});
        if (const tactical::CombatProfile* profile = combat.find(battle::type_id(type.id))) {
            for (const tactical::WeaponProfile& weapon : profile->weapons) {
                if (const auto lucky = lucky_projectiles.find(type.id); lucky != lucky_projectiles.end())
                    for (const auto& [holder, projectile] : lucky->second)
                        if (tactical::lucky_shot(weapon, holder))
                            projectile_events(projectile, weapon.hardpoint, tactical::ProjectileProfileKind::lucky_shot, holder);
                if (weapon.ability_shot) {
                    if (const auto override = ability_projectiles.find(type.id); override != ability_projectiles.end())
                        projectile_events(override->second, weapon.hardpoint, tactical::ProjectileProfileKind::ability);
                }
                if (weapon.maximum_firepower_shot) for (const units::Ability& ability : type.abilities) {
                    if (tactical::ability_kind(ability.type) == tactical::AbilityKind::maximum_firepower && !ability.projectile_override.empty())
                        projectile_events(ability.projectile_override, weapon.hardpoint, tactical::ProjectileProfileKind::maximum_firepower);
                }
                if (weapon.barrage_shot) for (const units::Ability& ability : type.abilities) {
                    if (tactical::ability_kind(ability.type) == tactical::AbilityKind::barrage && !ability.projectile_override.empty())
                        projectile_events(ability.projectile_override, weapon.hardpoint, tactical::ProjectileProfileKind::barrage);
                }
            }
            for (const tactical::TargetHardpoint& point : profile->hardpoints) {
                if (point.hardpoint < sounds.hardpoint_points.size()) sounds.hardpoint_points[point.hardpoint] = point.position;
            }
        }
        types_.emplace(battle::type_id(type.id), std::move(sounds));
    }
    // BA-24: the selected land team is a company key in the snapshot, separate
    // from tables.units. Only a selectable container can supply a missing line.
    if (!options_.land) return;
    // WHZ-61, WLAB-70: a mine sounds once, on the frame it arms, for whoever sees it. The team's own row lays it.
    const auto bind_mines = [&](const std::vector<units::Ability>& abilities, const std::string& owner) {
        for (const auto& ability : abilities) {
            if (ability.type != "PROXIMITY_MINES" || !ability.land_payload || ability.mine_activate_sfx.empty()) continue;
            const auto mine = ability.land_payload->object;
            first_type = first_types.contains(mine);
            collect_ = &type_cues_[mine];
            droid_arming_.try_emplace(mine, DroidArming{event(ability.mine_activate_sfx, owner),
                std::uint64_t{1} + ability.land_payload->delay, true});
        }
    };
    for (const auto& company : tables.land_companies) bind_mines(company.team_abilities, company.id);
    for (const auto& type : tables.units) bind_mines(type.abilities, type.id);
    // LR5-08/18: a landing transport is no unit type. Its landing and takeoff sounds are rows of the two clips it is drawn with,
    // asked for with the company it brings.
    transport_stems_.clear();
    if (!animation_sfx_.empty()) for (const auto& company : tables.land_companies) {
        const auto& transport = company.landing;
        if (!transport.present || transport.type.empty() || transport.model.empty()) continue;
        const auto [stems, added] = transport_stems_.try_emplace(transport.type);
        if (added) {
            const auto object = catalog_->resolve(transport.type, data::Category::game_object);
            const auto override_name = object ? tag(object.value(), "Land_Model_Anim_Override_Name") : std::string{};
            const auto stem = [&](const std::string_view kind) {
                const auto paths = presentation::animation::model_clip_paths(transport.model,
                    *presentation::animation::clip_type_index(kind),
                    [&](const std::string& path) { return static_cast<bool>(filesystem_->stat(path)); }, override_name);
                std::string name = paths.empty() ? std::string{} : lower(paths.front());
                if (const auto slash = name.rfind('/'); slash != std::string::npos) name.erase(0, slash + 1);
                if (const auto dot = name.rfind('.'); dot != std::string::npos) name.erase(dot);
                return name;
            };
            stems->second = {stem("LAND"), stem("TAKEOFF")};
        }
        first_type = first_types.contains(battle::type_id(company.id));
        collect_ = &type_cues_[battle::type_id(company.id)];
        AskedRows asked;
        for (const auto* stem : {&stems->second.landing, &stems->second.takeoff})
            if (const auto rows = animation_sfx_.find(*stem); rows != animation_sfx_.end())
                bind_clip_rows(rows->second, asked, transport.type);
    }
    for (const auto& company : tables.land_companies) {
        const auto id = battle::type_id(company.id);
        if (types_.contains(id)) continue;
        if (const auto bought = catalog_->resolve(company.id, data::Category::game_object)) {
            first_type = first_types.contains(id);
            collect_ = &type_cues_[id];
            TypeSounds production;
            bind_build_speech(production, bought.value());
            bind_build_cues(production, bought.value(), company.id);
            company_production_.try_emplace(id, std::move(production));
        }
        if (company.direct_object) continue;
        const auto& name = company.team_type_authored ? company.team_type : company.id;
        const auto object = catalog_->resolve(name, data::Category::game_object);
        if (!object) continue;
        const auto& value = object.value();
        const auto selectable = [&](const std::string_view key) {
            const auto behaviors = audio::split_list(tag(value, key));
            return std::any_of(behaviors.begin(), behaviors.end(), [](const auto& entry) { return same(entry, "SELECTABLE"); });
        };
        if (!selectable("Behavior") && !selectable("LandBehavior")) continue;
        first_type = first_types.contains(id);
        collect_ = &type_cues_[id];
        TypeSounds sounds;
        sounds.name = company.id;
        sounds.selectable = true;
        sounds.select = event(tag(value, "SFXEvent_Select"), name);
        sounds.move = event(tag(value, "SFXEvent_Move"), name);
        sounds.attack = event(tag(value, "SFXEvent_Attack"), name);
        if (sounds.select || sounds.move || sounds.attack) types_.emplace(id, std::move(sounds));
    }
}

// TSW-15: the tactical super weapon's own sounds, speech and music (only a battle that has the setup prepares them).
template <typename Event>
void BattleAudio::prepare_tsw_cues(const units::UnitTables& tables, const tactical::TswSetup& tsw,
                                   const std::string_view local_faction, Event& event) {
    const auto find_music = [this](const std::string& name) -> const audio::MusicEvent* {
        if (name.empty()) return nullptr;
        for (const audio::MusicEvent& music : music_events_) if (same(music.name, name)) return &music;
        problems_.push_back("music event " + name + " is not in musicevents.xml");
        return nullptr;
    };
    const auto keep_music = [this](const audio::MusicEvent* music) {
        if (music != nullptr && music_ && !options_.attract_silent) battle_music_.insert(music);
    };
    // The power-up voice and sound and the activation music of every type with the behaviour (mods rename the unit).
    for (const auto& type : tables.units) {
        if (!type.tactical_super_weapon) continue;
        auto object = catalog_->resolve(type.id, data::Category::game_object);
        if (!object) continue;
        TswCues cues;
        cues.voice = event(tag(object.value(), "TSW_SFXEvent_Activate_Voice"), type.id);
        cues.power_up = event(tag(object.value(), "TSW_SFXEvent_Weapon_Power_Up"), type.id);
        cues.fire = event(tag(object.value(), "SFXEvent_Fire"), type.id);
        cues.activation = find_music(tag(object.value(), "TSW_MusicEvent_Activation_Start"));
        keep_music(cues.activation);
        tsw_cues_.insert_or_assign(battle::type_id(type.id), cues);
    }
    for (const auto& type : tables.units) {
        auto object = catalog_->resolve(type.id, data::Category::game_object);
        if (!object) continue;
        if (data::retail::boolean(tag(object.value(), "Is_Super_Weapon_Killer")).value_or(false)) tsw_killer_types_.insert(battle::type_id(type.id));
    }
    // The local faction's six speech lines, own and enemy phrasing, and its super weapon battle music.
    if (auto faction = catalog_->resolve(local_faction, data::Category::faction)) {
        for (const bool own : {true, false}) {
            for (std::size_t line = 0; line < space::tsw_speech_count; ++line) {
                const std::string key = space::tsw_speech_tag(static_cast<space::TswSpeech>(line), own);
                const auto* field = faction.value().value(key);
                if (field == nullptr) continue;
                data::tag_trace::used(field->value);
                const auto* speech = speech_event(trim(field->value.raw_text));
                if (speech != nullptr) preload_speech_events_.insert(lower(speech->name));
                tsw_speech_[(own ? 0U : space::tsw_speech_count) + line] = speech;
            }
        }
        for (std::size_t index = 0; index < tsw_outcome_events_.size(); ++index) {
            const auto key = audio::battle_outcome_hud_tag(index != 2, options_.land, options_.corruption_mission, {true, index == 0});
            if (const auto* field = faction.value().value(key)) {
                data::tag_trace::used(field->value);
                tsw_outcome_events_[index] = event(trim(field->value.raw_text), std::string(local_faction));
            }
        }
        tsw_battle_music_ = find_music(tag(faction.value(), "Music_Event_Space_Battle_Super_Weapon"));
        keep_music(tsw_battle_music_);
    }
    // Each target prop type's death sound, named by the prop's own Death_SFXEvent_Start_Die.
    std::map<tactical::TypeId, std::string> names;
    for (const data::Definition& definition : catalog_->definitions()) {
        if (definition.category == data::Category::game_object) names.emplace(battle::type_id(definition.id), definition.id);
    }
    for (const tactical::TswTargetSetup& target : tsw.targets) {
        tsw_target_types_.push_back(target.type);
        if (tsw_target_death_.contains(target.type)) continue;
        const audio::SfxEvent* death = nullptr;
        if (const auto name = names.find(target.type); name != names.end()) {
            if (auto object = catalog_->resolve(name->second, data::Category::game_object)) {
                death = event(tag(object.value(), "Death_SFXEvent_Start_Die"), name->second);
            }
        }
        tsw_target_death_.emplace(target.type, death);
    }
}

void BattleAudio::prepare(const units::UnitTables& tables, const tactical::CombatTable& combat,
                          const std::string_view local_faction, std::set<tactical::TypeId> first_types,
                          const EnqueueLoadStep* queue, const tactical::TswSetup* tsw) {
    core::load_profile::Scope load_scope(core::load_profile::Phase::audio);
    project_audio_config_ = std::string(godot::ProjectSettings::get_singleton()->globalize_path("res://config/project-audio.xml").utf8().get_data());
    const auto scheduled = scan(tables, combat, local_faction, std::move(first_types), tsw);
    start_preload(scheduled, queue);
}

void BattleAudio::prepare_async(const units::UnitTables& tables, const tactical::CombatTable& combat,
                                const std::string_view local_faction, std::set<tactical::TypeId> first_types,
                                const EnqueueLoadStep& queue, const tactical::TswSetup* tsw,
                                std::function<bool(const std::string&)> fail) {
    project_audio_config_ = std::string(godot::ProjectSettings::get_singleton()->globalize_path("res://config/project-audio.xml").utf8().get_data());
    scan_job_ = std::async(std::launch::async, [this, &tables, &combat, faction = std::string(local_faction),
                                                types = std::move(first_types), tsw]() mutable {
        return scan(tables, combat, faction, std::move(types), tsw);
    });
    struct Poll final {
        BattleAudio* audio;
        EnqueueLoadStep queue;
        std::function<bool(const std::string&)> fail;
        bool operator()() const {
            if (audio->scan_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                queue(*this);
                wait_load_worker();
                return true;
            }
            std::set<LoadKey> scheduled;
            try { scheduled = audio->scan_job_.get(); }
            catch (const std::exception& error) { return fail(std::string("battle audio preparation failed: ") + error.what()); }
            core::load_profile::Scope scope(core::load_profile::Phase::audio);
            audio->start_preload(scheduled, &queue);
            return true;
        }
    };
    queue(Poll{this, queue, std::move(fail)});
}

std::set<BattleAudio::LoadKey> BattleAudio::scan(const units::UnitTables& tables, const tactical::CombatTable& combat,
                                                 const std::string_view local_faction, std::set<tactical::TypeId> first_types,
                                                 const tactical::TswSetup* tsw) {
    local_faction_ = std::string(local_faction);
    if (options_.preload) expand_initial_audio_types(tables, first_types);
    std::set<std::string> immediate_roots;
    bool binding_unit = false, first_type = true;
    const auto event = [this, &immediate_roots, &binding_unit, &first_type](
            const std::string_view name, const std::string& where) {
        const audio::SfxEvent* cue = this->event(name, where);
        if (cue && demand() && binding_unit && collect_) collect_->push_back(cue);
        else if (cue && (!binding_unit || (first_type && (options_.preload || cue->is_3d))))
            immediate_roots.insert(cue->name);
        return cue;
    };
    prepare_event_registry();
    prepare_music_and_faction_cues(local_faction, event);
    for (const std::string& faction : options_.seat_factions)
        if (const auto object = catalog_->resolve(faction, data::Category::faction))
            event(tag(object.value(), "SFXEvent_Arrive_From_Hyperspace"), faction);
    surface_sounds_.clear();
    if (options_.land) {
        // Walker footsteps, hydraulics and vehicle motors come from animation rows, not from unit tags.
        if (const auto bytes = filesystem_->open("data/xml/animationsfxmaps.txt")) {
            const auto& data = bytes.value();
            std::size_t skipped = 0;
            animation_sfx_ = audio::parse_animation_sfx_maps(
                std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), &skipped);
            if (skipped) problems_.push_back("AnimationSFXMaps.txt: " + std::to_string(skipped) + " malformed rows skipped");
        }
        if (auto document = data::load_document(*filesystem_, "data/xml/surfacefx.xml")) {
            for (const data::XmlNode& node : document.value().root.children) {
                if (!same(node.name, "SurfaceFX")) continue;
                std::string fx_name;
                for (const auto& attribute : node.attributes) if (same(attribute.name, "Name")) fx_name = trim(attribute.value);
                if (fx_name.empty()) continue;
                auto& entry = surface_sounds_[audio::detail::animation_sfx_lower(fx_name)];
                for (const data::XmlNode& row : node.children) {
                    if (!same(row.name, "Surface_Settings")) continue;
                    std::string surface;
                    for (const auto& attribute : row.attributes) if (same(attribute.name, "Name")) surface = trim(attribute.value);
                    auto sound = child(row, "SoundFX_Name");
                    if (surface.empty() || sound.empty()) continue;
                    if (same(sound, "NONE")) sound.clear(); // authored silence, not a missing row
                    entry.by_surface.try_emplace(audio::detail::animation_sfx_lower(surface), sound);
                }
            }
        }
    }
    if (options_.land) {
        // BA-LA-01. Map markers are static world audio. All gameplay objects
        // need a visible snapshot body, even if they also occur in the TED.
        for (const auto& [name, points] : options_.land_markers) {
            const auto object = catalog_->resolve(name, data::Category::game_object);
            if (!object || !same(object.value().type_name, "Marker")) continue;
            const auto* loop = event(tag(object.value(), "SFXEvent_Ambient_Loop"), name);
            if (!audio::land_ambient_loop(loop)) continue;
            for (const auto& point : points) marker_loops_.push_back({loop, point, {}});
        }
        options_.land_markers.clear();
        auto lights = options_.land_lights;
        land_light_ = options_.land_light;
        if (land_light_ >= lights.size()) {
            lights = {{options_.land_environment, options_.land_scenario}};
            land_light_ = 0;
        }
        const bool scenarios_named = std::any_of(lights.begin(), lights.end(), [](const auto& light) { return !light.scenario.empty(); });
        std::optional<data::XmlDocument> scenarios;
        if (scenarios_named) {
            if (auto read = data::load_document(*filesystem_, "data/xml/weatherscenarios.xml")) scenarios.emplace(std::move(read).value());
        }
        if (auto document = data::load_document(*filesystem_, "data/xml/weatheraudio.xml")) {
            const auto rows = fields_of(document.value().root);
            land_beds_.clear();
            for (const auto& light : lights) {
                std::optional<audio::LandWeather> opening;
                if (!light.scenario.empty()) {
                    if (scenarios) opening = audio::opening_weather(scenarios->root, light.scenario);
                    if (!opening) problems_.push_back("unresolved land weather scenario " + light.scenario);
                }
                land_beds_.push_back(audio::land_bed(opening, light.environment, rows, registry_));
            }
            // Only the light the battle starts in is read ahead; a change by script reads its sounds when they first play.
            const auto& bed = land_beds_[land_light_];
            if (bed.loop) immediate_roots.insert(bed.loop->name);
            if (bed.intermittent) immediate_roots.insert(bed.intermittent->name);
        } else problems_.push_back("land weather audio table unavailable");
    }
    prepare_speech_registry();
    duel_win_speech_.clear();
    for (const auto& duel : tables.land_duels) for (std::size_t side = 0; side < 2; ++side) {
        const auto* speech = speech_event(duel.win_speech[side]);
        if (!speech) continue;
        duel_win_speech_.try_emplace({battle::type_id(duel.heroes[side]), battle::type_id(duel.heroes[1 - side])}, speech);
        preload_speech_events_.insert(lower(speech->name));
    }
    const auto selection_config = ui::load_selection_config(*filesystem_);
    std::vector<std::string> advisors;
    if (auto faction = catalog_->resolve(local_faction, data::Category::faction))
        advisors = ui::selection_faction_advisors(faction.value());
    for (std::size_t index = 0; index < selection_events_.size(); ++index) {
        const auto cue = ui::selection_advisor_event(selection_config.actions[index], local_faction, advisors);
        if (!cue.empty()) selection_events_[index] = event(cue, std::string(local_faction));
    }
    const auto gift_cue = ui::selection_advisor_event(selection_config.gift, local_faction, advisors);
    if (!gift_cue.empty()) gift_event_ = event(gift_cue, std::string(local_faction));
    std::map<tactical::TypeId, const audio::SfxEvent*> spotted;
    const audio::SfxEvent* generic_spotted = nullptr;
    if (auto faction = catalog_->resolve(local_faction, data::Category::faction)) {
        if (const auto* value = faction.value().value("SFXEvent_Generic_Unit_Spotted")) {
            data::tag_trace::used(value->value);
            generic_spotted = event(trim(value->value.raw_text), std::string(local_faction));
        }
        if (const auto* value = faction.value().value("SFXEvent_Enemy_Spotted")) {
            data::tag_trace::used(value->value);
            enemy_spotted_ = event(trim(value->value.raw_text), std::string(local_faction));
        }
        for (const auto& layer : faction.value().chain) {
            const auto* definition = catalog_->find(layer, data::Category::faction);
            if (!definition) continue;
            for (const auto& item : definition->root.children) {
                if (!same(item.name, "SFXEvent_Unit_Type_Spotted")) continue;
                data::tag_trace::used(item);
                const auto comma = item.raw_text.find(',');
                if (comma != std::string::npos) {
                    // BA-70: retain a matching blank override; it must not turn
                    // into the generic fallback by dropping an empty token.
                    const auto name = trim(std::string_view(item.raw_text).substr(0, comma));
                    if (!name.empty()) spotted.try_emplace(battle::type_id(name),
                        event(trim(std::string_view(item.raw_text).substr(comma + 1)), std::string(local_faction)));
                } else {
                    const auto pair = audio::split_list(item.raw_text);
                    if (pair.size() == 2) spotted.try_emplace(battle::type_id(pair[0]), event(pair[1], std::string(local_faction)));
                }
            }
        }
    }

    // WHZ-48: repeated type/event pairs, first exact type match; no generic fallback.
    if (const auto faction = catalog_->resolve(local_faction, data::Category::faction)) {
        for (const auto& layer : faction.value().chain) {
            const auto* definition = catalog_->find(layer, data::Category::faction);
            if (!definition) continue;
            for (const auto& item : definition->root.children) {
                auto* cues = same(item.name, "SFXEvent_Tactical_Gain_Friendly_Control") ? &gain_control_
                    : same(item.name, "SFXEvent_Tactical_Lose_Friendly_Control") ? &lose_control_ : nullptr;
                if (!cues) continue;
                data::tag_trace::used(item);
                const auto comma = item.raw_text.find(',');
                if (comma != std::string::npos) {
                    const auto type = trim(std::string_view(item.raw_text).substr(0, comma));
                    if (!type.empty()) cues->try_emplace(battle::type_id(type),
                        event(trim(std::string_view(item.raw_text).substr(comma + 1)), std::string(local_faction)));
                } else {
                    const auto pair = audio::split_list(item.raw_text);
                    if (pair.size() == 2) cues->try_emplace(battle::type_id(pair[0]), event(pair[1], std::string(local_faction)));
                }
            }
        }
    }

    for (const units::Projectile& projectile : tables.projectiles) {
        if (auto object = catalog_->resolve(projectile.id, data::Category::game_object)) {
            projectile_detonations_.emplace(battle::type_id(projectile.id),
                event(tag(object.value(), "Death_SFXEvent_Start_Die"), projectile.id));
            terminal_detonations_.emplace(battle::type_id(projectile.id),
                event(tag(object.value(), "Projectile_SFXEvent_Detonate"), projectile.id));
        }
    }
    // WCB-01: real bomb terminals use their authored object death cue.
    for (const units::UnitType& type : tables.units) {
        if (!type.cluster_bomb) continue;
        const auto id = battle::type_id(type.cluster_bomb->bomb_type);
        const auto cue = projectile_detonations_.find(id);
        if (cue == projectile_detonations_.end()) continue;
        if (terminal_detonations_[id] == nullptr) terminal_detonations_[id] = cue->second;
        TypeSounds sounds;
        sounds.name = type.cluster_bomb->bomb_type;
        sounds.detonate[tactical::object_weapon] = cue->second;
        types_.try_emplace(id, std::move(sounds));
    }
    prepare_unit_cues(tables, combat, first_types, spotted, generic_spotted, event, binding_unit, first_type);
    for (const auto& [key, look] : live::land_cast_looks(tables)) {
        const auto cue = [&](const std::string& name) { return name.empty() ? nullptr : event(name, "land cast"); };
        land_cast_cues_[key] = {cue(look->activate_sfx), cue(look->target_sfx)};
    }
    // WHZ-14 / SND-33: field damage retains the field type as its source.
    for (const units::ObstacleType& type : tables.obstacles) {
        const auto id = battle::type_id(type.id);
        if (types_.contains(id)) continue;
        const auto object = catalog_->resolve(type.id, data::Category::game_object);
        if (!object) continue;
        first_type = first_types.contains(id);
        collect_ = &type_cues_[id];
        TypeSounds sounds;
        sounds.name = type.id;
        sounds.health_warning = audio::bind_health_warning_cues([&](const std::string_view key) {
            return event(tag(object.value(), key), type.id);
        });
        types_.emplace(id, std::move(sounds));
    }
    collect_ = nullptr;
    // HCB-47: the Death Star switch's own press sound, named by the object's TSW_SFXEvent_GUI_Bttton_Press (sic) tag, for
    // every type with the behaviour. A missing or unknown event leaves the press silent (the refusal cue is the generic one).
    for (const auto& type : tables.units) {
        if (!type.tactical_super_weapon) continue;
        auto object = catalog_->resolve(type.id, data::Category::game_object);
        if (!object) continue;
        const auto name = tag(object.value(), "TSW_SFXEvent_GUI_Bttton_Press");
        if (!name.empty()) tsw_press_events_.insert_or_assign(battle::type_id(type.id), event(name, type.id));
    }
    if (tsw != nullptr) prepare_tsw_cues(tables, *tsw, local_faction, event);
    start_rows_.reserve(256);
    binding_unit = false;
    // WST-14: the debug build's stealth service starts this event by name.
    stealth_reveal_ = event("SFX_Stealth_Reveal", "stealth reveal");
    static_cast<void>(event("GUI_Text_Hint_SFX", "local Begin"));
    std::set<std::string> visited;
    std::set<LoadKey> scheduled;
    const auto warm = [&](std::set<std::string> roots) {
        while (!roots.empty()) {
            const std::string name = *roots.begin();
            roots.erase(roots.begin());
            const audio::SfxEvent* cue = registry_.find(name);
            if (!cue || !visited.insert(audio::upper(cue->name)).second) continue;
            for (const auto* stage : {&cue->pre_samples, &cue->samples, &cue->post_samples}) {
                for (const auto& file : *stage) {
                    scheduled.emplace(LoadKind::sfx, file);
                }
            }
            if (!cue->chained.empty()) roots.insert(cue->chained);
        }
    };
    if (demand()) link_type_sounds(tables);
    // All stages/variants of reachable 2D and 3D cues finish before Begin.
    warm(std::move(immediate_roots));
    for (const auto& [name, speech] : speech_events_) {
        // The diagnostic keeps the former eager speech registry behavior.
        if (options_.preload && !preload_speech_events_.contains(name)) continue;
        for (const auto& file : speech.files) scheduled.emplace(LoadKind::speech, file);
    }
    if (options_.preload) {
        if (demand()) for (const auto& file : next_music()) scheduled.emplace(LoadKind::music, file);
        else for (const auto* music : battle_music_) for (const auto& file : music->files) scheduled.emplace(LoadKind::music, file);
    }
    return scheduled;
}

void BattleAudio::start_preload(const std::set<LoadKey>& scheduled, const EnqueueLoadStep* queue) {
    // MAT-18: keep the cue bindings from scan() so the demo can count refused events.
    // None can reach playback. Skip sample reads, stream creation and the runtime loader
    // for this battle only. The front end owns its music and UI samples separately.
    if (!admits_battle_audio()) {
        samples_prepared_ = true;
        return;
    }
    if (options_.preload) {
        if (queue) {
            enqueue_audio_batches(scheduled, *queue);
            return;
        }
        // The reads wait on the disk, not the CPU: they run beside the rest of the load and finish_loading() ends them.
        start_audio_readers(scheduled);
        return;
    } else {
        // Diagnostic control: legacy global/initial spatial warmup, no music
        // preload, then synchronous first-use reads. Never a settings option.
        const auto begin = std::chrono::steady_clock::now();
        for (const auto& key : scheduled) commit_audio(key, prepare_audio(filesystem_, key), false);
        audio_prepare_wall_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }
    finish_prepare();
}

void BattleAudio::finish_prepare() {
    for (const auto& [name, cached] : samples_) {
        static_cast<void>(cached);
        preloaded_samples_.insert(name);
    }
    samples_prepared_ = true;
    if (!options_.preload) return;
    try {
        audio_loader_ = std::make_unique<BattleAudioLoadQueue<LoadKey, PreparedAudio>>(
            [filesystem = filesystem_](const LoadKey& key) {
                return read_ahead(filesystem, key);
            });
        if (demand()) audio_prefetcher_ = std::make_unique<BattleAudioLoadQueue<LoadKey, PreparedAudio>>(
            [filesystem = filesystem_](const LoadKey& key) {
                return read_ahead(filesystem, key);
            });
    } catch (const std::system_error& error) {
        // Thread exhaustion must never turn a gameplay miss into a blocking read.
        problems_.push_back("audio worker unavailable; unanticipated cues remain deferred: " + std::string(error.what()));
    }
}

namespace {

[[nodiscard]] godot::Ref<godot::AudioStreamWAV> wav_stream(const audio::WavPcm& pcm) {
    godot::PackedByteArray data;
    data.resize(static_cast<std::int64_t>(pcm.data.size()));
    std::memcpy(data.ptrw(), pcm.data.data(), pcm.data.size());
    godot::Ref<godot::AudioStreamWAV> stream;
    stream.instantiate();
    stream->set_format(godot::AudioStreamWAV::FORMAT_16_BITS);
    stream->set_mix_rate(static_cast<std::int32_t>(pcm.sample_rate));
    stream->set_stereo(pcm.channels == 2);
    stream->set_data(data);
    return stream;
}

[[nodiscard]] godot::Ref<godot::AudioStreamMP3> mp3_stream(const std::span<const std::byte> bytes) {
    godot::PackedByteArray data;
    data.resize(static_cast<std::int64_t>(bytes.size()));
    std::memcpy(data.ptrw(), bytes.data(), bytes.size());
    godot::Ref<godot::AudioStreamMP3> stream;
    stream.instantiate();
    stream->set_data(data);
    stream->set_loop(false);
    return stream;
}

} // namespace

BattleAudio::PreparedAudio BattleAudio::read_ahead(const std::shared_ptr<const vfs::Vfs>& filesystem, const LoadKey& key) {
    PreparedAudio prepared = prepare_audio(filesystem, key);
    if (key.first != LoadKind::music || !prepared.cause.empty() || prepared.pcm) return prepared;
    // A stream resource is plain memory: it belongs to this thread alone until the owner thread takes it.
    const auto begin = std::chrono::steady_clock::now();
    const auto track = mp3_stream(prepared.bytes);
    if (track->get_length() > 0.0) prepared.track = track;
    else prepared.cause = "undecodable: Godot's MP3 decoder read no audio";
    prepared.bytes = {};
    prepared.decode_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    return prepared;
}

std::set<std::string> BattleAudio::next_music() const {
    std::set<std::string> files;
    for (const auto* music : battle_music_) {
        if (music->files.empty()) continue;
        if (music_) files.insert(music_->next_file(*music));
        // The summary screen counts through its event's files itself.
        if (music == summary_event_) files.insert(music->files[summary_next_file_ % music->files.size()]);
        else if (std::find(summary_events_.begin(), summary_events_.end(), music) != summary_events_.end()) files.insert(music->files.front());
    }
    return files;
}

// A track started: drop the tracks that are not next any more and read the one that is, long before it is due. The look-ahead
// worker does it, so a sound that is due never waits behind a track.
void BattleAudio::keep_next_music() {
    if (!music_moved_ || !demand() || !audio_prefetcher_) return;
    const auto next = next_music();
    for (auto held = music_streams_.begin(); held != music_streams_.end();) {
        const bool keep = next.contains(held->first) || pending_music_.waits_for([&](const auto& waiting) { return waiting.file == held->first; });
        held = keep ? std::next(held) : music_streams_.erase(held);
    }
    for (const auto& file : next) {
        const LoadKey key{LoadKind::music, file};
        if (music_streams_.contains(file) || pending_audio_.contains(key)) continue;
        if (!audio_prefetcher_->prefetch(key)) return; // busy: again next frame
    }
    music_moved_ = false;
}

// Speech and music streams: the original adds a fixed directory to the event's file name and
// lets its decoder tell WAVE from MP3 by content (#1708), so a WAVE named `.mp3` plays too.
godot::Ref<godot::AudioStream> BattleAudio::open_stream(const std::string& path, const std::string& key,
                                                        const std::string_view kind) {
    static_cast<void>(path); // kind retains the existing authored directory policy.
    const auto load_kind = kind == "speech" ? LoadKind::speech : LoadKind::music;
    auto& cache = load_kind == LoadKind::speech ? speech_streams_ : music_streams_;
    if (const auto found = cache.find(key); found != cache.end()) return found->second;
    const LoadKey request{load_kind, key};
    if (async_prepare_) return {};
    if (samples_prepared_) {
        if (audio_ready(request)) return cache.at(key);
        return {};
    }
    commit_audio(request, prepare_audio(filesystem_, request), false);
    return cache.at(key);
}

const BattleAudio::SpeechEvent* BattleAudio::speech_event(const std::string_view name) {
    if (name.empty()) return nullptr;
    const auto found = speech_events_.find(lower(name));
    if (found == speech_events_.end()) {
        if (missing_events_.insert("speech: " + std::string(name)).second) audio::record_undefined_event(name, "speech");
        return nullptr;
    }
    if (samples_prepared_) for (const auto& file : found->second.files)
        static_cast<void>(audio_ready({LoadKind::speech, file}));
    return &found->second;
}

BattleAudio::PreparedAudio BattleAudio::prepare_audio(const std::shared_ptr<const vfs::Vfs>& filesystem,
                                                     const LoadKey& key) {
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    PreparedAudio prepared;
    prepared.reader_thread = std::this_thread::get_id();
    auto bytes = key.first == LoadKind::sfx ? audio::open_sfx_sample(*filesystem, key.second)
        : filesystem->open(key.first == LoadKind::speech ? audio::speech_sample_path("english", key.second)
                                                        : audio::music_sample_path(key.second));
    const auto opened = Clock::now();
    prepared.open_ms = std::chrono::duration<double, std::milli>(opened - begin).count();
    if (!bytes) {
        prepared.cause = "missing: " + core::format_diagnostic(bytes.error());
        return prepared;
    }
    prepared.encoded_bytes = bytes.value().size();
    prepared.bytes = std::move(bytes.value());
    std::string error;
    // Workers own native buffers only. A malformed RIFF stays a WAV failure;
    // other speech/music bytes remain encoded until main-thread publication.
    const auto& data = prepared.bytes;
    const bool wave = data.size() >= 4 && data[0] == std::byte{'R'} && data[1] == std::byte{'I'}
        && data[2] == std::byte{'F'} && data[3] == std::byte{'F'};
    if (key.first == LoadKind::sfx || wave) {
        prepared.pcm = audio::parse_wav(data, error);
        if (prepared.pcm) prepared.pcm_bytes = prepared.pcm->data.size();
        else prepared.cause = "undecodable: " + error;
    }
    prepared.decode_ms = std::chrono::duration<double, std::milli>(Clock::now() - opened).count();
    return prepared;
}

const BattleAudio::Sample& BattleAudio::sample(const std::string& name) {
    core::load_profile::Scope sample_scope(core::load_profile::Phase::audio);
    const auto found = samples_.find(name);
    if (found != samples_.end()) {
        found->second.used = frames_;
        return found->second;
    }
    const LoadKey key{LoadKind::sfx, name};
    if (async_prepare_) return pending_sample_;
    if (samples_prepared_) {
        if (audio_ready(key)) return samples_.at(name);
        return pending_sample_;
    }
    commit_audio(key, prepare_audio(filesystem_, key), false);
    return samples_.at(name);
}

godot::Ref<godot::AudioStream> BattleAudio::music_stream(const std::string& file) {
    core::load_profile::Scope music_scope(core::load_profile::Phase::audio);
    return open_stream(audio::music_sample_path(file), file, "music");
}

void BattleAudio::prepare_audio_chunk(platform::ThreadWorkerAdapter& pool, const std::vector<LoadKey>& ordered,
                                      const std::size_t at, const std::size_t batch_size) {
    const auto count = std::min(batch_size, ordered.size() - at);
    std::vector<PreparedAudio> prepared(count);
    const auto phase = pool.execute_phase("audio_prepare", count, [&](const std::size_t index) {
        prepared[index] = prepare_audio(filesystem_, ordered[at + index]);
    });
    if (!phase) {
        // This fallback is confined to the loading barrier, never gameplay.
        problems_.push_back("audio loading pool: " + core::format_diagnostic(phase.error()));
        for (std::size_t index = 0; index < count; ++index)
            prepared[index] = prepare_audio(filesystem_, ordered[at + index]);
    }
    for (std::size_t index = 0; index < count; ++index)
        commit_audio(ordered[at + index], std::move(prepared[index]), false);
}

// The preload reads every file once and publishes the same bytes whatever the order, so the order is free: put it in
// disk position (file, then offset). A spinning disk then sees a near-sequential sweep from the eight readers instead of
// 2,600 name-ordered seeks (stock HDD: audio 19 s for 195 MB = 10 MB/s). Files without a location (missing) go last.
void BattleAudio::order_by_disk_position(const vfs::Vfs& filesystem, std::vector<LoadKey>& keys) {
    struct Placed { std::string source; std::uint64_t offset{}; bool known{}; LoadKey key; };
    std::vector<Placed> placed;
    placed.reserve(keys.size());
    for (auto& key : keys) {
        std::optional<vfs::ReadLocation> where;
        if (key.first == LoadKind::sfx) where = audio::sfx_sample_location(filesystem, key.second);
        else if (const auto record = filesystem.stat(key.first == LoadKind::speech
                     ? audio::speech_sample_path("english", key.second) : audio::music_sample_path(key.second)))
            where = filesystem.read_location(record.value());
        if (where) placed.push_back({std::move(where->source), where->offset, true, std::move(key)});
        else placed.push_back({{}, 0, false, std::move(key)});
    }
    std::stable_sort(placed.begin(), placed.end(), [](const Placed& a, const Placed& b) {
        if (a.known != b.known) return a.known;
        if (a.source != b.source) return a.source < b.source;
        return a.offset < b.offset;
    });
    for (std::size_t index = 0; index < placed.size(); ++index) keys[index] = std::move(placed[index].key);
}

// The preload without a load queue (skirmish and saved battles). The files, their disk order and their publication
// order are the same as the stepped path's; only the reads' place in time changes: reader threads take the files in
// that order while the main thread goes on with the rest of the load, and publish_audio() hands the finished buffers
// to the owner thread in that same order. Buffers waiting to be published are bounded (a reader past the bound waits,
// except for the file the publisher needs next, so the order cannot deadlock).
struct BattleAudio::AsyncPrepare final {
    static constexpr std::size_t max_waiting_bytes = 96U * 1024U * 1024U;
    // What a waiting buffer holds: the file bytes and, for 8-bit and ADPCM files, the decoded copy.
    [[nodiscard]] static std::size_t held_bytes(const PreparedAudio& prepared) {
        return prepared.bytes.size() + (prepared.pcm ? prepared.pcm->converted.size() : 0U);
    }
    std::vector<LoadKey> ordered;
    std::vector<std::optional<PreparedAudio>> slots;
    std::mutex mutex;
    std::condition_variable readers_wake, owner_wake;
    std::size_t next{}, published{}, waiting_bytes{};
    bool stop{};
    std::chrono::steady_clock::time_point begin;
    std::vector<std::thread> threads;

    ~AsyncPrepare() {
        {
            const std::lock_guard lock(mutex);
            stop = true;
        }
        readers_wake.notify_all();
        for (auto& thread : threads) if (thread.joinable()) thread.join();
    }

    void read_loop(const std::shared_ptr<const vfs::Vfs>& filesystem) {
        for (;;) {
            std::size_t index = 0;
            {
                std::unique_lock lock(mutex);
                readers_wake.wait(lock, [&] {
                    return stop || next >= ordered.size() || waiting_bytes < max_waiting_bytes || next == published;
                });
                if (stop || next >= ordered.size()) return;
                index = next++;
            }
            PreparedAudio prepared;
            try { prepared = prepare_audio(filesystem, ordered[index]); }
            catch (const std::exception& error) { prepared.cause = std::string("undecodable: audio reader ") + error.what(); }
            {
                const std::lock_guard lock(mutex);
                waiting_bytes += held_bytes(prepared);
                slots[index].emplace(std::move(prepared));
            }
            owner_wake.notify_all();
        }
    }
};

void BattleAudio::start_audio_readers(const std::set<LoadKey>& keys) {
    auto state = std::make_shared<AsyncPrepare>();
    state->begin = std::chrono::steady_clock::now();
    state->ordered.assign(keys.begin(), keys.end());
    order_by_disk_position(*filesystem_, state->ordered);
    state->slots.resize(state->ordered.size());
    const auto workers = std::min<std::size_t>({8, platform::ThreadWorkerAdapter::hardware_worker_count(),
                                                std::max<std::size_t>(1, state->ordered.size())});
    audio_worker_count_ = workers;
    try {
        for (std::size_t index = 0; index < workers; ++index)
            state->threads.emplace_back([raw = state.get(), filesystem = filesystem_] { raw->read_loop(filesystem); });
    } catch (const std::system_error& error) {
        // Fewer readers still read everything; with none the owner reads the files itself at finish_loading().
        problems_.push_back("audio loading threads: " + std::string(error.what()));
        audio_worker_count_ = state->threads.size();
    }
    async_prepare_ = std::move(state);
}

// Owner thread. Publishes the buffers the readers finished, in request order: until `budget` is spent, or (wait_for_all)
// until every file is published, waiting for the readers where needed.
void BattleAudio::publish_audio(const std::chrono::steady_clock::duration budget, const bool wait_for_all) {
    AsyncPrepare& state = *async_prepare_;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        std::optional<PreparedAudio> ready;
        std::size_t index = 0;
        {
            std::unique_lock lock(state.mutex, std::defer_lock);
            if (wait_for_all) lock.lock(); else if (!lock.try_lock()) return;
            if (state.published >= state.ordered.size()) return;
            index = state.published;
            if (!state.slots[index]) {
                if (!wait_for_all) return;
                if (state.threads.empty()) {
                    // No reader could start: read this file here (the stepped path's own fallback).
                    lock.unlock();
                    commit_audio(state.ordered[index], prepare_audio(filesystem_, state.ordered[index]), false);
                    lock.lock();
                    ++state.published;
                    continue;
                }
                const auto wait_begin = std::chrono::steady_clock::now();
                state.owner_wake.wait(lock, [&] { return static_cast<bool>(state.slots[index]); });
                audio_blocked_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wait_begin).count();
            }
            ready = std::move(state.slots[index]);
            state.slots[index].reset();
            state.waiting_bytes -= std::min(state.waiting_bytes, AsyncPrepare::held_bytes(*ready));
        }
        if (ready->cause.starts_with("undecodable: audio reader"))
            problems_.push_back("audio loading thread: " + ready->cause);
        commit_audio(state.ordered[index], std::move(*ready), false);
        {
            const std::lock_guard lock(state.mutex);
            ++state.published;
        }
        state.readers_wake.notify_all();
        if (!wait_for_all && std::chrono::steady_clock::now() - start >= budget) return;
    }
}

void BattleAudio::pump_loading() {
    if (!async_prepare_) return;
    core::load_profile::Scope scope(core::load_profile::Phase::audio);
    const auto begin = std::chrono::steady_clock::now();
    publish_audio(std::chrono::milliseconds(2), false);
    audio_publish_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
}

void BattleAudio::cancel_loading() {
    if (scan_job_.valid()) scan_job_.wait(); // the scan writes this object: it ends before anything is dropped
    // The destructor sets `stop`, wakes the readers and joins them; the unpublished buffers go with the state.
    async_prepare_.reset();
}

void BattleAudio::finish_loading() {
    if (!async_prepare_) return;
    core::load_profile::Scope scope(core::load_profile::Phase::audio);
    const auto begin = std::chrono::steady_clock::now();
    publish_audio({}, true);
    audio_publish_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    audio_prepare_wall_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - async_prepare_->begin).count();
    async_prepare_.reset(); // joins the readers (all have run out of files)
    // The report lists the loads in key order, as before the reads were put in disk order.
    std::stable_sort(audio_load_rows_.begin(), audio_load_rows_.end(),
                     [](const AudioLoadRow& a, const AudioLoadRow& b) { return a.key < b.key; });
    finish_prepare();
}

// The same batches as the preload's reads, one load step each (same order, same sizes, same publication), then the
// closing step. The wall figure is the sum of the steps' own times.
void BattleAudio::enqueue_audio_batches(const std::set<LoadKey>& keys, const EnqueueLoadStep& queue) {
    struct Batches final {
        std::vector<LoadKey> ordered;
        std::unique_ptr<platform::ThreadWorkerAdapter> pool;
        std::size_t batch_size{1};
    };
    auto batches = std::make_shared<Batches>();
    batches->ordered.assign(keys.begin(), keys.end());
    order_by_disk_position(*filesystem_, batches->ordered);
    const auto workers = std::min<std::size_t>(8, platform::ThreadWorkerAdapter::hardware_worker_count());
    batches->pool = std::make_unique<platform::ThreadWorkerAdapter>(workers);
    audio_worker_count_ = workers;
    // One file per worker in each load step (the synchronous preload takes two per worker): the step's own main-thread share is
    // the stream creation and the MP3 metadata read of every file in it, and a step of sixteen of those was 160 ms.
    batches->batch_size = std::max<std::size_t>(1, workers);
    audio_prepare_wall_ms_ = 0.0;
    for (std::size_t at = 0; at < batches->ordered.size(); at += batches->batch_size) {
        queue([this, batches, at] {
            const auto begin = std::chrono::steady_clock::now();
            prepare_audio_chunk(*batches->pool, batches->ordered, at, batches->batch_size);
            audio_prepare_wall_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
            return true;
        });
    }
    queue([this, batches] {
        batches->pool.reset();
        std::stable_sort(audio_load_rows_.begin(), audio_load_rows_.end(),
                         [](const AudioLoadRow& x, const AudioLoadRow& y) { return x.key < y.key; });
        finish_prepare();
        return true;
    });
}

void BattleAudio::commit_audio(const LoadKey& key, PreparedAudio prepared, const bool runtime) {
    const auto begin = std::chrono::steady_clock::now();
    // All Godot calls, including resource creation and MP3 metadata decoding,
    // belong to the owner thread. Runtime publication handles one file/frame.
    godot::Ref<godot::AudioStream> stream;
    if (prepared.cause.empty()) {
        if (prepared.track.is_valid()) stream = prepared.track;
        else if (prepared.pcm) stream = wav_stream(*prepared.pcm);
        else {
            const auto mp3 = mp3_stream(prepared.bytes);
            if (mp3->get_length() > 0.0) stream = mp3;
            else prepared.cause = "undecodable: Godot's MP3 decoder read no audio";
        }
    }
    auto requested = std::pair<std::uint64_t, double>{frames_, presented_tick_};
    if (const auto pending = pending_audio_.find(key); pending != pending_audio_.end()) {
        requested = pending->second;
        pending_audio_.erase(pending);
    }
    if (const auto miss = miss_since_.find(key); miss != miss_since_.end()) {
        miss_delays_ms_.push_back(std::chrono::duration<double, std::milli>(begin - miss->second).count());
        miss_rows_.push_back({key.second, miss_delays_ms_.back(), prefetched_names_.contains(key.second)});
        miss_since_.erase(miss);
    }
    if (!stream.is_valid()) {
        audio::record_unusable_file(key.second, prepared.cause);
        missing_samples_[key.second] = prepared.cause;
    }
    if (key.first == LoadKind::sfx) {
        const std::size_t held = stream.is_valid() ? prepared.pcm_bytes : 0U;
        if (samples_.emplace(key.second, Sample{stream, prepared.cause, {}, held, frames_}).second) {
            if (runtime) ++runtime_sample_loads_;
            // The cap covers what came in during play; the load-time set stays.
            if (runtime && demand()) {
                sample_bytes_ += held;
                trim_sample_cache(key.second);
                sample_bytes_peak_ = std::max(sample_bytes_peak_, sample_bytes_);
            }
        }
    }
    else if (key.first == LoadKind::speech) speech_streams_.emplace(key.second, stream);
    else music_streams_.emplace(key.second, stream);
    const auto commit_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    const bool reader_on_main = prepared.reader_thread == audio_owner_thread_;
    if (runtime && reader_on_main) ++synchronous_runtime_loads_;
    std::ostringstream reader;
    if (prepared.reader_thread == std::thread::id{}) reader << "not-run";
    else reader << prepared.reader_thread;
    audio_load_rows_.push_back({key, requested.first, frames_, requested.second, presented_tick_, runtime,
        prepared.encoded_bytes, prepared.pcm_bytes, prepared.open_ms, prepared.decode_ms, commit_ms,
        std::move(prepared.cause), reader.str(), reader_on_main});
}

bool BattleAudio::audio_ready(const LoadKey& key) {
    const bool cached = key.first == LoadKind::sfx ? samples_.contains(key.second)
        : key.first == LoadKind::speech ? speech_streams_.contains(key.second) : music_streams_.contains(key.second);
    if (cached) return true; // A cached failure takes the ordinary no-sample path.
    if (async_prepare_) return false; // The preload is still being published: not loaded yet, not missing.
    if (!options_.preload) {
        // Deliberate diagnostic control only; production defaults to preload.
        commit_audio(key, prepare_audio(filesystem_, key), samples_prepared_);
        return true;
    }
    if (pending_audio_.contains(key)) return false;
    if (demand() && key.first == LoadKind::sfx) miss_since_.try_emplace(key, std::chrono::steady_clock::now());
    if (!audio_loader_) {
        PreparedAudio failed;
        failed.cause = "missing: audio worker unavailable (no synchronous fallback)";
        commit_audio(key, std::move(failed), true);
        return true;
    }
    if (audio_loader_->request(key)) {
        pending_audio_.emplace(key, std::pair{frames_, presented_tick_});
        ++deferred_audio_requests_;
    } else ++audio_queue_retries_;
    return false;
}

void BattleAudio::commit_ready_audio() {
    if (!audio_loader_) return;
    // With demand loading: every file a sound is waiting for is taken at once (up to 3 ms), then the look-ahead as many as
    // fit half a millisecond. Otherwise one file a frame.
    const auto begin = std::chrono::steady_clock::now();
    const auto take = [this](auto& queue) {
        auto batch = queue.take_ready(1);
        if (batch.empty()) return false;
        auto& ready = batch.front();
        if (ready.value) commit_audio(ready.key, std::move(*ready.value), true);
        else {
            PreparedAudio failed;
            failed.cause = "undecodable: audio worker " + ready.error;
            commit_audio(ready.key, std::move(failed), true);
        }
        return true;
    };
    const auto since = [&begin] { return std::chrono::steady_clock::now() - begin; };
    while (take(*audio_loader_)) {
        if (!demand()) return;
        if (since() >= std::chrono::milliseconds(3)) return;
    }
    while (audio_prefetcher_ && since() < std::chrono::microseconds(500) && take(*audio_prefetcher_)) {}
}

void BattleAudio::trim_sample_cache(const std::string& keep) {
    while (sample_bytes_ > options_.cache_bytes) {
        auto oldest = samples_.end();
        for (auto entry = samples_.begin(); entry != samples_.end(); ++entry) {
            if (entry->second.bytes == 0 || entry->first == keep || entry->second.used >= frames_
                || preloaded_samples_.contains(entry->first)) continue;
            if (oldest == samples_.end() || entry->second.used < oldest->second.used) oldest = entry;
        }
        if (oldest == samples_.end()) return;
        sample_bytes_ -= oldest->second.bytes;
        ++sample_evictions_;
        samples_.erase(oldest); // a voice still playing it holds its own reference
    }
}

// The same edges as expand_initial_audio_types, kept per type: what a unit on the field or in a queue brings with it.
void BattleAudio::link_type_sounds(const units::UnitTables& tables) {
    const auto link = [this](const sim::tactical::TypeId from, const std::string& name) {
        if (!name.empty()) type_related_[from].push_back(battle::type_id(name));
    };
    for (const auto& company : tables.land_companies) {
        const auto id = battle::type_id(company.id);
        for (const auto& member : company.members) {
            link(id, member.type);
            link(id, member.unique_ground_unit);
        }
    }
    for (const auto& type : tables.units) {
        const auto id = battle::type_id(type.id);
        const auto index = [&](const std::uint32_t at) { if (at < tables.units.size()) link(id, tables.units[at].id); };
        for (const auto& member : type.members) index(member.craft_index);
        if (type.spawner) {
            for (const auto& entry : type.spawner->starting) if (entry.count > 0) index(entry.squadron_index);
            for (const auto& entry : type.spawner->reserves) if (entry.count > 0) index(entry.squadron_index);
            for (const auto& list : type.spawner->campaign_starting)
                for (const auto& entry : list) if (entry.count > 0) index(entry.squadron_index);
            for (const auto& list : type.spawner->campaign_reserves)
                for (const auto& entry : list) if (entry.count > 0) index(entry.squadron_index);
        }
        for (const auto* abilities : {&type.abilities, &type.team_abilities})
            for (const auto& ability : *abilities) link(id, ability.spawned_object);
        for (const auto* buzz : {&type.buzz_droids, &type.team_buzz_droids})
            if (*buzz) link(id, (*buzz)->object_type);
        if (type.cluster_bomb) link(id, type.cluster_bomb->bomb_type);
    }
}

// Every file of a cue and of its chain, to the look-ahead queue.
void BattleAudio::prefetch_cue(const audio::SfxEvent* cue) {
    // A chain is short; the bound also ends a mod's loop of chained events.
    for (int depth = 0; cue && depth < 8; ++depth, cue = registry_.find(cue->chained))
        for (const auto* stage : {&cue->pre_samples, &cue->samples, &cue->post_samples})
            for (const auto& file : *stage)
                if (!samples_.contains(file)) { if (prefetch_front_) prefetch_front_->push_back(file); else prefetch_files_.push_back(file); }
}

const audio::SfxEvent* BattleAudio::arrival_sound(const std::string& faction) {
    auto sound = arrival_sounds_.find(faction);
    if (sound == arrival_sounds_.end()) {
        const auto object = catalog_->resolve(faction, data::Category::faction);
        sound = arrival_sounds_.emplace(faction, object
            ? event(tag(object.value(), "SFXEvent_Arrive_From_Hyperspace"), faction) : nullptr).first;
    }
    return sound->second;
}

// The cues a seat's faction plays whatever units are out: hyperspace arrival and exit, structure building, ability
// toggles, caps and starbase upgrades. They are looked up by name when they happen, so they are asked for ahead here.
void BattleAudio::prefetch_faction(const std::string& faction) {
    if (faction.empty() || !prefetched_factions_.insert(faction).second) return;
    // These play in the first seconds of a battle: ahead of the unit types' files, the arrivals first.
    struct Back final { std::vector<std::string>*& at; ~Back() { at = nullptr; } } back{prefetch_front_};
    prefetch_front_ = &front_first_;
    prefetch_cue(arrival_sound(faction));
    prefetch_front_ = &front_rest_;
    prefetch_cue(event(retreat_faction(faction).exit_hyperspace, faction));
    const auto& build = build_sounds(faction);
    for (const auto* cue : {build.started, build.loop, build.complete, build.captured, build.lost, build.sold}) prefetch_cue(cue);
    for (const auto& [kind, toggle] : toggles_of(faction))
        for (const auto* cue : {toggle.on, toggle.off, toggle.enemy_on, toggle.enemy_off}) prefetch_cue(cue);
    if (const auto object = catalog_->resolve(faction, data::Category::faction))
        for (const char* name : {"SFXEvent_Tactical_Unit_Cap_Reached", "SFXEvent_Tactical_Pop_Cap_Reached",
                                 "SFXEvent_Starbase_Upgraded", "SFXEvent_Starbase_Ally_Upgraded", "SFXEvent_Starbase_Enemy_Upgraded"})
            prefetch_cue(event(tag(object.value(), name), faction));
}

void BattleAudio::prefetch_audio(const sim::tactical::TacticalSnapshot& snapshot, const LiveSessionView& live) {
    if (!demand() || !audio_loader_ || !audio_prefetcher_) return;
    const sim::tactical::PlayerId local = live.local_player();
    if (snapshot.completed_tick() != prefetch_tick_) {
        prefetch_tick_ = snapshot.completed_tick();
        for (const auto& player : snapshot.players()) prefetch_faction(live.player_faction(player.player_id));
        prefetch_files_.insert(prefetch_files_.begin(), front_rest_.begin(), front_rest_.end());
        prefetch_files_.insert(prefetch_files_.begin(), front_first_.begin(), front_first_.end());
        front_first_.clear();
        front_rest_.clear();
        std::vector<sim::tactical::TypeId> open;
        // Another player's units are heard only in the world: their 2D responses are never asked for here.
        const auto note = [&](const sim::tactical::TypeId type, const bool own) {
            if (!prefetched_types_.emplace(type, own).second) return;
            open.assign(1, type);
            for (std::size_t at = 0; at < open.size(); ++at) {
                if (const auto related = type_related_.find(open[at]); related != type_related_.end())
                    for (const auto next : related->second)
                        if (std::find(open.begin(), open.end(), next) == open.end()) open.push_back(next);
                const auto cues = type_cues_.find(open[at]);
                if (cues == type_cues_.end()) continue;
                for (const audio::SfxEvent* cue : cues->second)
                    if (own || cue->is_3d) prefetch_cue(cue);
            }
        };
        for (const auto& instance : snapshot.instances()) note(instance.type_id, instance.owner == local);
        for (const auto& economy : snapshot.economy()) {
            const bool own = economy.player == local;
            for (const auto& entry : economy.queues[0]) note(entry.type, own);
            for (const auto type : economy.pool) note(type, own);
            for (const auto& reserve : economy.reserves) if (!reserve.restricted) note(reserve.type, own);
        }
    }
    // A bounded hand-over per frame; a busy queue is tried again next frame.
    for (int handed = 0; handed < 64 && !prefetch_files_.empty(); ++handed) {
        const std::string& file = prefetch_files_.front();
        if (!samples_.contains(file)) {
            if (!audio_prefetcher_->prefetch({LoadKind::sfx, file})) return;
            prefetched_names_.insert(file);
            ++prefetch_requests_;
        }
        prefetch_files_.pop_front();
    }
}

} // namespace eawr::presentation::godot_backend
