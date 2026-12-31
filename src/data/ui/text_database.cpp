#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/ui/auto_resolve_text.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <sstream>

namespace eawr::data::ui {
namespace {
using assets::Source;

constexpr std::size_t record_bytes = 3U * sizeof(std::uint32_t);
constexpr std::size_t max_language_length = 32U;
constexpr std::size_t max_reported_odd_keys = 5U;
constexpr std::size_t max_reported_crc_mismatches = 5U;

struct RecordHeader final {
    std::uint32_t crc{};
    std::uint32_t value_units{};
    std::uint32_t key_bytes{};
};

core::Diagnostic error(const Source& source, const std::string_view code, std::string message,
                       const std::optional<std::uint64_t> offset = std::nullopt) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(code);
    diagnostic.severity = core::Severity::error;
    diagnostic.message = std::move(message);
    diagnostic.logical_path = source.logical_path;
    if (offset) diagnostic.column = *offset + 1U;
    diagnostic.source_id = source.source_id;
    return diagnostic;
}

template <typename T>
core::Result<T> fail(const Source& source, const std::string_view code,
                     std::string message,
                     const std::optional<std::uint64_t> offset = std::nullopt) {
    return core::Result<T>::failure(error(source, code, std::move(message), offset));
}

std::uint32_t read_u32(const std::span<const std::byte> bytes, const std::size_t offset) {
    std::uint32_t value{};
    for (std::size_t index = 0U; index < 4U; ++index) {
        value |= std::to_integer<std::uint32_t>(bytes[offset + index]) << (8U * index);
    }
    return value;
}

constexpr std::array<std::uint32_t, 256> crc_table() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t index = 0U; index < 256U; ++index) {
        std::uint32_t value = index;
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            value = (value >> 1U) ^ ((value & 1U) != 0U ? 0xedb88320U : 0U);
        }
        table[index] = value;
    }
    return table;
}
constexpr auto crc_lookup = crc_table();

bool printable_ascii(const std::byte value) {
    const auto character = std::to_integer<unsigned char>(value);
    return character >= 0x20U && character <= 0x7eU;
}

bool ascii_letter(const char value) {
    return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z');
}

std::u16string widen_key(const std::string_view key) {
    std::u16string result;
    result.reserve(key.size());
    for (const char character : key) {
        const auto byte = static_cast<unsigned char>(character);
        result.push_back(byte < 0x80U ? static_cast<char16_t>(byte) : char16_t{0xfffdU});
    }
    return result;
}

core::Diagnostic warning(const Source& source, const std::string_view code,
                         std::string message) {
    auto diagnostic = error(source, code, std::move(message));
    diagnostic.severity = core::Severity::warning;
    return diagnostic;
}

// Groups equal keys inside each equal-CRC run of the (crc, index) order.
void report_duplicates(TextDatabase& database) {
    const auto& entries = database.entries;
    const std::span<const std::uint32_t> order = database.crc_order;
    const auto by_first_record = [](const TextDuplicate& left, const TextDuplicate& right) {
        return left.records.front() < right.records.front();
    };
    std::vector<std::uint32_t> by_key;
    for (std::size_t begin = 0U; begin < order.size();) {
        std::size_t end = begin + 1U;
        while (end < order.size() && entries[order[end]].crc == entries[order[begin]].crc) ++end;
        const auto group = order.subspan(begin, end - begin);
        begin = end;
        if (group.size() == 1U) continue;

        // A stored CRC can cover the entire table. Keep the lookup order intact.
        by_key.assign(group.begin(), group.end());
        std::sort(by_key.begin(), by_key.end(), [&entries](auto left, auto right) {
            const int comparison = entries[left].key.compare(entries[right].key);
            return comparison != 0 ? comparison < 0 : left < right;
        });

        const auto previous = database.duplicates.size();
        for (auto first = by_key.begin(); first != by_key.end();) {
            const auto& entry = entries[*first];
            auto last = first + 1;
            while (last != by_key.end() && entries[*last].key == entry.key) ++last;
            if (last != first + 1) {
                TextDuplicate duplicate;
                duplicate.key = entry.key;
                duplicate.records.assign(first, last);
                duplicate.values_equal = std::all_of(first + 1, last, [&](auto record) {
                    return entries[record].value == entry.value;
                });
                database.duplicates.push_back(std::move(duplicate));
            }
            first = last;
        }

        // Warnings follow CRC order, then first record within this CRC.
        auto added = std::span(database.duplicates).subspan(previous);
        std::sort(added.begin(), added.end(), by_first_record);
        for (const auto& duplicate : added) {
            std::ostringstream message;
            message << "text key '" << duplicate.key << "' is stored "
                    << duplicate.records.size() << " times (records";
            for (const auto record : duplicate.records) message << ' ' << record;
            message << ", values " << (duplicate.values_equal ? "equal" : "differ")
                    << "); the first record wins";
            database.diagnostics.push_back(warning(
                database.source, diagnostic_codes::text_duplicate_key, message.str()));
        }
    }
    std::sort(database.duplicates.begin(), database.duplicates.end(), by_first_record);
}
} // namespace

std::uint32_t text_key_crc(const std::string_view key) noexcept {
    std::uint32_t crc = 0xffffffffU;
    for (const char character : key) {
        crc = (crc >> 8U) ^ crc_lookup[(crc ^ static_cast<unsigned char>(character)) & 0xffU];
    }
    return ~crc;
}

core::Result<std::string> text_database_path(const std::string_view language) {
    if (language.empty() || language.size() > max_language_length ||
        !std::all_of(language.begin(), language.end(), ascii_letter)) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::text_language);
        diagnostic.message = "text language must be 1 to 32 ASCII letters, got '" +
            std::string(language) + "'";
        return core::Result<std::string>::failure(std::move(diagnostic));
    }
    return core::Result<std::string>::success(
        "Data/Text/MasterTextFile_" + std::string(language) + ".dat");
}

std::string to_utf8(const std::u16string_view text) {
    std::string result;
    result.reserve(text.size());
    const auto put = [&result](const std::uint32_t code) {
        if (code < 0x80U) {
            result.push_back(static_cast<char>(code));
        } else if (code < 0x800U) {
            result.push_back(static_cast<char>(0xc0U | (code >> 6U)));
            result.push_back(static_cast<char>(0x80U | (code & 0x3fU)));
        } else if (code < 0x10000U) {
            result.push_back(static_cast<char>(0xe0U | (code >> 12U)));
            result.push_back(static_cast<char>(0x80U | ((code >> 6U) & 0x3fU)));
            result.push_back(static_cast<char>(0x80U | (code & 0x3fU)));
        } else {
            result.push_back(static_cast<char>(0xf0U | (code >> 18U)));
            result.push_back(static_cast<char>(0x80U | ((code >> 12U) & 0x3fU)));
            result.push_back(static_cast<char>(0x80U | ((code >> 6U) & 0x3fU)));
            result.push_back(static_cast<char>(0x80U | (code & 0x3fU)));
        }
    };
    for (std::size_t index = 0U; index < text.size(); ++index) {
        const std::uint32_t unit = text[index];
        if (unit >= 0xd800U && unit <= 0xdbffU && index + 1U < text.size() &&
            text[index + 1U] >= 0xdc00U && text[index + 1U] <= 0xdfffU) {
            put(0x10000U + ((unit - 0xd800U) << 10U) + (text[index + 1U] - 0xdc00U));
            ++index;
        } else if (unit >= 0xd800U && unit <= 0xdfffU) {
            put(0xfffdU);
        } else {
            put(unit);
        }
    }
    return result;
}

const TextEntry* TextDatabase::find(const std::string_view key) const noexcept {
    const auto crc = text_key_crc(key);
    const auto first = std::lower_bound(crc_order.begin(), crc_order.end(), crc,
                                        [this](const std::uint32_t record, const std::uint32_t value) {
                                            return entries[record].crc < value;
                                        });
    for (auto match = first; match != crc_order.end() && entries[*match].crc == crc; ++match) {
        if (entries[*match].key == key) return &entries[*match];
    }
    // UI-T5: a record whose key bytes do not hash to its stored CRC answers to the stored CRC alone.
    for (auto match = first; match != crc_order.end() && entries[*match].crc == crc; ++match) {
        if (text_key_crc(entries[*match].key) != crc) return &entries[*match];
    }
    return nullptr;
}

namespace {

// The Mods defaults follow the retail capture and debug-build evidence; the
// cooperative Gift caption is project-authored. Language databases override both.
struct BuiltinText final {
    std::string_view key;
    std::u16string_view value;
};
constexpr auto builtin_texts = std::to_array<BuiltinText>({
    {"TEXT_EAWR_CONSOLE_MONEY", u"money <amount> [faction]: add credits to any player in this battle, an opponent or AI included (a negative amount takes them away)."},
    {"TEXT_EAWR_CONSOLE_SPAWN", u"spawn <type> [count] [faction] [x y | cursor | camera]: create units at a point (up to 50)."},
    {"TEXT_EAWR_CONSOLE_KILL", u"kill [sel | id] [-silent]: destroy the selected or named unit; -silent removes it with no death."},
    {"TEXT_EAWR_CONSOLE_MOVEMENT", u"movement [part value] or movement reset. Run movement to list parts and values. * marks changes."},
    {"TEXT_EAWR_CONSOLE_MOVEMENT_HOST", u"Only the host can use movement in multiplayer."},
    {"TEXT_EAWR_CONSOLE_HEAL", u"heal [sel | id]: restore the selected or named unit to full hull and shields, with every destroyed hardpoint."},
    {"TEXT_EAWR_CONSOLE_REVEAL", u"reveal [on | off] [faction]: reveal the whole map to a faction; off puts its own fog back. In multiplayer: your screen only."},
    {"TEXT_EAWR_CONSOLE_DAMAGE", u"damage [on | off]: switch damage to every object on or off (no word: flip it)."},
    {"TEXT_EAWR_CONSOLE_CEASEFIRE", u"ceasefire [on | off]: hold every weapon of every unit (no word: flip it)."},
    {"TEXT_EAWR_CONSOLE_VICTORY", u"victory <faction>: remove every object hostile to the faction and end the battle in its favour."},
    {"TEXT_EAWR_CONSOLE_ENDBATTLE", u"endbattle [faction]: end the battle at once in favour of a faction (default: you); nothing is removed."},
    {"TEXT_EAWR_CONSOLE_REMOVE", u"remove <type>: remove the first object of that type, whoever owns it, with no death."},
    {"TEXT_EAWR_CONSOLE_COMPLETE", u"complete [player]: finish the first build in each of that player's queues and each structure it is building (default: you)."},
    {"TEXT_EAWR_CONSOLE_RECHARGE", u"recharge [on | off]: abilities of your own units recharge at once for as long as this is on (no word: flip it)."},
    {"TEXT_EAWR_CONSOLE_INSTANTBUILD", u"instantbuild [on | off]: your own units, upgrades and structures finish at once for as long as this is on (no word: flip it)."},
    {"TEXT_EAWR_CONSOLE_SPEED", u"speed <factor>: set the battle speed (0.33, 0.67, 1, 1.5, 2 or 4 times)."},
    {"TEXT_EAWR_CONSOLE_QUEUED", u"Sent to the battle:"},
    {"TEXT_EAWR_CONSOLE_NOT_APPLIED", u"Not applied by the battle:"},
    {"TEXT_EAWR_CONSOLE_ERROR_FACTION", u"No such faction in this battle. Factions here:"},
    {"TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE", u"That faction takes no orders in this battle, so it cannot be given anything."},
    {"TEXT_EAWR_CONSOLE_BALANCE", u"balance [faction]: list every player's credits (slot, name, human or AI, team); with a faction, only that one."},
    {"TEXT_EAWR_CONSOLE_ROLE_HUMAN", u"human"},
    {"TEXT_EAWR_CONSOLE_ROLE_AI", u"AI"},
    {"TEXT_EAWR_CONSOLE_ROLE_PASSIVE", u"passive"},
    {"TEXT_EAWR_CONSOLE_ROLE_TEAM", u"team"},
    {"TEXT_EAWR_CONSOLE_CREDITS_WORD", u"credits"},
    {"TEXT_EAWR_CONSOLE_UNITS_WORD", u"units"},
    {"TEXT_EAWR_CONSOLE_SLOT_UNUSED", u"Unused slot"},
    {"TEXT_EAWR_CONSOLE_SELECTED", u"selected: list the selected units (id, name, faction, health)."},
    {"TEXT_EAWR_CONSOLE_DEBUG_IDS", u"debug_ids [on | off]: show the id of a hovered unit, fleet or planet on this screen (off until switched on)."},
    {"TEXT_EAWR_CONSOLE_DEBUG_IDS_ON", u"Debug ids on: hover to read an id, Ctrl+Shift+C copies it."},
    {"TEXT_EAWR_CONSOLE_DEBUG_IDS_OFF", u"Debug ids off."},
    {"TEXT_EAWR_CONSOLE_COLLISION", u"collision [hull | route | parking] [on | off]: draw what shots hit, what route planning avoids and (space) the parking circle."},
    {"TEXT_EAWR_CONSOLE_COLLISION_ON", u"Collision shapes drawn (hull green, route blue, parking violet; structures orange):"},
    {"TEXT_EAWR_CONSOLE_COLLISION_OFF", u"Collision shapes off."},
    {"TEXT_EAWR_CONSOLE_NAVMESH", u"navmesh: switch the drawing of where the last selected unit can walk on or off; it follows your selection. navmesh on | off; navmesh sel: keep the last selected unit even when the selection changes; navmesh <class> [radius]: one movement class (a wrong name lists them)."},
    {"TEXT_EAWR_CONSOLE_NAVMESH_ON", u"Navmesh drawn (green open, yellow too tight, orange an object, red the map) for:"},
    {"TEXT_EAWR_CONSOLE_NAVMESH_FOLLOW", u"Navmesh on for the last selected unit (green open, yellow too tight, orange an object, red the map), movement class:"},
    {"TEXT_EAWR_CONSOLE_NAVMESH_SELECT", u"Navmesh on, but no unit has been selected yet: select a unit to see where it can walk."},
    {"TEXT_EAWR_CONSOLE_NAVMESH_OFF", u"Navmesh off."},
    {"TEXT_EAWR_CONSOLE_SELECTED_NONE", u"No units are selected."},
    {"TEXT_EAWR_CONSOLE_SPAWN_NO_MODEL", u"No model for this type in the loaded content, so nothing is created"},
    {"TEXT_EAWR_CONSOLE_SPAWN_NOT_DRAWN", u"This type is a variant of a type that is not in the loaded content, so it is simulated but not drawn:"},
    {"TEXT_EAWR_CONSOLE_SPEED_SET", u"Battle speed:"},
    {"TEXT_EAWR_CONSOLE_GC_MONEY", u"money <amount> [faction]: add credits to any faction, an opponent or AI included (a negative amount removes them)."},
    {"TEXT_EAWR_CONSOLE_GC_SPAWN", u"spawn <type> [count] [faction] [planet]: create up to 50 units at a planet (default: the selected one)."},
    {"TEXT_EAWR_CONSOLE_GC_KILL", u"kill [sel | id]: remove the selected or named fleets from the galaxy."},
    {"TEXT_EAWR_CONSOLE_GC_OWNER", u"owner <planet> [faction]: give a planet to a faction; conquer <planet> gives it to you."},
    {"TEXT_EAWR_CONSOLE_GC_TECH", u"tech [level] [faction]: set a faction's tech level (no level: one level up)."},
    {"TEXT_EAWR_CONSOLE_GC_TECH_LIMIT", u"That tech level is not supported. Highest supported level"},
    {"TEXT_EAWR_CONSOLE_GC_COMPLETE", u"complete <player>: finish the first build in each queue on that player's planets."},
    {"TEXT_EAWR_CONSOLE_GC_INSTANTBUILD", u"instantbuild [on | off]: everything you build or research on your planets finishes at once for as long as this is on (no word: flip it)."},
    {"TEXT_EAWR_CONSOLE_GC_VICTORY", u"victory <faction>: force a galactic victory for the faction."},
    {"TEXT_EAWR_CONSOLE_GC_VICTORY_PENDING", u"Victory is already pending."},
    {"TEXT_EAWR_CONSOLE_GC_BALANCE", u"balance [faction]: list every player's credits (slot, name, human or AI); with a faction, only that one."},
    {"TEXT_EAWR_CONSOLE_GC_SELECTED", u"selected: show the selected fleet (id, faction, planet, number of units)."},
    {"TEXT_EAWR_CONSOLE_GC_SELECTED_NONE", u"No fleet is selected."},
    {"TEXT_EAWR_CONSOLE_GC_SPEED", u"speed <factor>: set the galaxy speed (the same order as the speed buttons)."},
    {"TEXT_EAWR_CONSOLE_REVEAL_LOCAL_ON", u"Reveal on (this screen only)."},
    {"TEXT_EAWR_CONSOLE_REVEAL_LOCAL_OFF", u"Reveal off."},
    {"TEXT_EAWR_CONSOLE_GC_REVEAL", u"reveal [on | off]: show the whole galaxy on this screen only."},
    {"TEXT_EAWR_CONSOLE_GC_REVEAL_ON", u"Galaxy reveal on (this screen only)."},
    {"TEXT_EAWR_CONSOLE_GC_REVEAL_OFF", u"Galaxy reveal off."},
    {"TEXT_EAWR_CONSOLE_GC_QUEUED", u"Sent to the galaxy:"},
    {"TEXT_EAWR_CONSOLE_GC_SPEED_SET", u"Galaxy speed set."},
    {"TEXT_EAWR_CHEATS_MARKER", u"CHEATS"},
    {"TEXT_EAWR_THIS_PC_ONLY_MARKER", u"THIS PC ONLY"},
    {"TEXT_EAWR_CHEATS_RESULTS", u"Cheats were used in this battle."},
    {"TEXT_EAWR_CHEATS_RESULTS_ALLOWED", u"Cheats were allowed in this battle."}, // DC-7 #8374
    {"TEXT_EAWR_CONSOLE_NO_ACTIVE_GAME", u"No active game."},
    {"TEXT_EAWR_CONSOLE_ERROR_SYNTAX", u"Invalid console syntax."},
    {"TEXT_EAWR_CONSOLE_ERROR_ARGUMENT", u"Invalid console argument."},
    {"TEXT_EAWR_CONSOLE_ERROR_NO_SELECTION", u"Nothing is selected: select first, or give an id (type a few letters or digits to list the ids with their names)."},
    {"TEXT_EAWR_CONSOLE_ERROR_TARGET", u"Invalid target: use sel (the selection) or an id; type a few letters or digits to list the ids with their names."},
    {"TEXT_EAWR_CONSOLE_ERROR_CONTEXT", u"That command is not available here."},
    {"TEXT_EAWR_CONSOLE_ERROR_UNKNOWN", u"Unknown console command."},
    {"TEXT_EAWR_CHEATS_VICTORY", u"Cheats were used in this game."},
    {"TEXT_EAWR_CHEATS_VICTORY_ALLOWED", u"Cheats were allowed in this game."}, // DC-7 #8374
    {"TEXT_EAWR_CONSOLE_HELP", u"List commands or show help for one command."},
    {"TEXT_EAWR_CONSOLE_LIST", u"List known names."},
    {"TEXT_EAWR_CONSOLE_CLEAR", u"Clear console output."},
    {"TEXT_EAWR_CONSOLE_HISTORY", u"Show command history."},
    {"TEXT_EAWR_CONSOLE_FPS", u"Toggle the performance overlay."},
    {"TEXT_EAWR_CONSOLE_VERSION", u"Show version and mounted mods."},
    {"TEXT_EAWR_CONSOLE_CHEATS", u"Show cheat permission and use."},
    {"TEXT_EAWR_CONSOLE_WELCOME", u"Console. Type help for the commands. Tab completes, Up and Down recall, Esc closes."},
    {"TEXT_EAWR_CONSOLE_HELP_HEADER", u"Commands available here:"},
    {"TEXT_EAWR_CONSOLE_USAGE", u"Usage:"},
    {"TEXT_EAWR_CONSOLE_CLOSEST", u"Closest:"},
    {"TEXT_EAWR_CONSOLE_ERROR_MULTIPLAYER", u"Console commands are off in multiplayer unless the host allows cheats. "
        u"The host turns this on in the game room before Start: Advanced, then Allow cheats. A loaded game keeps the setting it was saved with."},
    {"TEXT_EAWR_CONSOLE_LIST_KINDS", u"Kinds:"},
    {"TEXT_EAWR_CONSOLE_LIST_NONE", u"Nothing to list here."},
    {"TEXT_EAWR_CONSOLE_LIST_MORE", u"more"},
    {"TEXT_EAWR_CONSOLE_LIST_VISIBLE_FLEETS", u"visible fleets"},
    {"TEXT_EAWR_CONSOLE_FACTION_EMPTY", u"Empty"},
    {"TEXT_EAWR_CONSOLE_HISTORY_EMPTY", u"No commands run yet."},
    {"TEXT_EAWR_CONSOLE_FPS_ON", u"Performance overlay on."},
    {"TEXT_EAWR_CONSOLE_FPS_OFF", u"Performance overlay off."},
    {"TEXT_EAWR_CONSOLE_FPS_NONE", u"There is no performance overlay on this screen."},
    {"TEXT_EAWR_CONSOLE_CHEATS_OFF", u"Cheats are not permitted in this game."},
    {"TEXT_EAWR_CONSOLE_CHEATS_PERMITTED", u"Cheats are permitted in this game. It is not marked as cheated."},
    {"TEXT_EAWR_CONSOLE_CHEATS_HOST_ALLOWED", u"The host allowed cheats: this game is marked as cheated."}, // DC-7 #8374
    {"TEXT_EAWR_CONSOLE_CHEATS_USED", u"Cheats were used: this game is marked as cheated."},
    {"TEXT_EAWR_CONSOLE_KEY", u"Console key"},
    {"TEXT_EAWR_IMPORT_FROM_GAME", u"Import from game"},
    {"TEXT_EAWR_HIDDEN_PLANET", u"Hidden planet"},
    // ADR-020 project caption; an authored language database overrides this default.
    {"TEXT_EAWR_GIFT_UNITS", u"Gift"},
    {"TEXT_EAWR_TWEAKS", u"Tweaks"},
    {"TEXT_EAWR_SHOW_ENERGY_BARS", u"Show energy bars"},
    {"TEXT_EAWR_GC_BATTLE_COLOURS", u"GC battle colours"},
    {"TEXT_EAWR_GC_FACTION_UNITS", u"Faction units, player icons"},
    {"TEXT_EAWR_GC_PLAYER_UNITS", u"Player-coloured units"},
    {"TEXT_EAWR_GC_COLOURS_TOOLTIP", u"This choice applies only to your view."},
    {"TEXT_EAWR_UNIT_ICON_COLOURS", u"Unit icons in battle"},
    {"TEXT_EAWR_CURSOR_SIZE", u"Cursor size"},
    {"TEXT_EAWR_CURSOR_SIZE_1", u"1 - Standard"},
    {"TEXT_EAWR_CURSOR_SIZE_2", u"2 - Large"},
    {"TEXT_EAWR_CURSOR_SIZE_3", u"3 - Largest"},
    {"TEXT_EAWR_CURSOR_SIZE_TOOLTIP", u"How big the mouse pointer is, in the menus, the galaxy and battles. 1 is the original game's size; larger levels grow the pointer with the window. This choice applies only to your view."},
    {"TEXT_EAWR_UNIT_ICON_COLOURS_RETAIL", u"Retail (icon tinted)"},
    {"TEXT_EAWR_UNIT_ICON_COLOURS_FRAME", u"Frame colour only"},
    {"TEXT_EAWR_UNIT_ICON_COLOURS_TOOLTIP", u"How the unit icons in battle show whose unit it is. This choice applies only to your view."},
    {"TEXT_EAWR_UNIT_ICON_COLOURS_RETAIL_HINT", u"As in the original game: the unit icons in battle are coloured with the owner's player colour."},
    {"TEXT_EAWR_UNIT_ICON_COLOURS_FRAME_HINT", u"Only the frame around the unit icons in battle shows the player colour; the icon keeps its own colours."},
    {"TEXT_EAWR_BATTLE_AUDIO_VOICES", u"Battle sound channels"},
    {"TEXT_EAWR_BATTLE_AUDIO_VOICES_ORIGINAL", u"32 (original)"},
    {"TEXT_EAWR_BATTLE_AUDIO_APPLIES", u"Applies next battle."},
    {"TEXT_EAWR_BATTLE_AUDIO_HINT_32", u"32 sounds at once (original). Applies next battle."},
    {"TEXT_EAWR_BATTLE_AUDIO_HINT_64", u"64 sounds at once. Applies next battle."},
    {"TEXT_EAWR_BATTLE_AUDIO_HINT_128", u"128 sounds at once. Applies next battle."},
    {"TEXT_EAWR_BATTLE_AUDIO_HINT_256", u"256 sounds at once. Applies next battle."},
    {"TEXT_EAWR_BATTLE_AUDIO_VOICES_TOOLTIP", u"How many sounds can play at once in a battle. The original games had 32; more channels cut fewer sounds in big battles. Applies when the next battle starts."},
    {"TEXT_EAWR_PERFORMANCE", u"Performance"},
    {"TEXT_EAWR_PARTICLE_THREADS", u"Particle threads"},
    {"TEXT_EAWR_SIMULATION_THREADS", u"Simulation threads"},
    {"TEXT_EAWR_DEPTH_PREPASS", u"Depth pre-pass"},
    {"TEXT_EAWR_SYSTEM_MEMORY_TEXTURES", u"Use system memory for textures"},
    {"TEXT_EAWR_AUTOMATIC", u"Automatic"},
    {"TEXT_EAWR_SELECTION_HOTKEYS", u"Selection hotkeys"},
    {"TEXT_EAWR_FIT_RADAR_TO_GALAXY", u"Fit radar to galaxy"},
    {"TEXT_EAWR_SPACE_PAUSES_GALACTIC", u"Space pauses the galactic game"},
    {"TEXT_EAWR_GALACTIC_BUILD_TRAY", u"Galactic build tray"},
    {"TEXT_EAWR_BUILD_TRAY_MODE_OFF", u"Off"},
    {"TEXT_EAWR_BUILD_TRAY_MODE_TRAY", u"Tray"},
    {"TEXT_EAWR_BUILD_TRAY_MODE_REPLACE", u"Replace bar"},
    {"TEXT_EAWR_BUILD_TRAY_MODE_TOOLTIP", u"Replace bar: the tray takes the build bar's place. Tray: the tray opens above the original bar. Off: the original bar only."},
    {"TEXT_EAWR_BUILD_TRAY_MORE", u"+"},
    {"TEXT_EAWR_ROSTER_HEADER", u"Players"},
    {"TEXT_EAWR_ROSTER_TEAM", u"Team"},
    {"TEXT_EAWR_ROSTER_SPECTATOR", u"[Spec]"},
    {"TEXT_EAWR_ROSTER_OUT", u"Out"},
    {"TEXT_EAWR_BUILD_TRAY_TOOLTIP", u"Show every build choice"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_FIGHTER", u"Fighters"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_BOMBER", u"Bombers"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_TRANSPORT", u"Transports"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_CORVETTE", u"Corvettes"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_FRIGATE", u"Frigates"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_CAPITAL", u"Capital ships"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_SUPER", u"Super capital ships"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_INFANTRY", u"Infantry"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_VEHICLE", u"Vehicles"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_AIR", u"Air units"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_LANDHERO", u"Land heroes"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_SPACEHERO", u"Space heroes"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_NONCOMBATHERO", u"Non-combat heroes"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_HERO", u"Heroes"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_BUILDINGS", u"Buildings"},
    {"TEXT_EAWR_BUILD_TRAY_GROUP_MISC", u"Other"},
    {"TEXT_EAWR_INCOME_BREAKDOWN_HEADER", u"Planetary income"},
    {"TEXT_EAWR_INCOME_BASE", u"Base income"},
    {"TEXT_EAWR_INCOME_BLACK_MARKET", u"Corruption and black market"},
    {"TEXT_EAWR_INCOME_OBJECT", u"%s"},
    {"TEXT_EAWR_INCOME_GAMBLING", u"%s"},
    {"TEXT_EAWR_INCOME_ALIGNMENT", u"Alignment"},
    {"TEXT_EAWR_INCOME_POLITICAL", u"Political control"},
    {"TEXT_EAWR_INCOME_TRADE", u"Trade routes"},
    {"TEXT_EAWR_INCOME_OTHER", u"Other (unattributed)"},
    {"TEXT_EAWR_INCOME_BLOCKED", u"Income blocked"},
    {"TEXT_EAWR_INCOME_TOTAL", u"Total"},
    {"TEXT_EAWR_INCOME_MULTIPLIER", u"Credit multiplier (on your positive net)"},
    {"TEXT_EAWR_INCOME_SIPHON", u"Siphoned by you"},
    {"TEXT_EAWR_INCOME_CORRUPTION", u"Corruption"},
    {"TEXT_EAWR_INCOME_ADJUSTMENT", u"Credit multiplier and cap"},
    {"TEXT_EAWR_SPACE_FLEET_GROUPING", u"Keep fleets together"},
    {"TEXT_EAWR_SPACE_FLEET_GROUPING_TIP", u"Ships in space battles park closer together. In multiplayer the host's setting applies."},
    {"TEXT_EAWR_ANIMATED_LOADING_BACKGROUND", u"Animated loading screen background"},
    {"TEXT_EAWR_HOVER_OWNER_NAMES", u"Show player names when hovering units"},
    {"TEXT_EAWR_REINFORCEMENT_AREAS", u"Reinforcement areas only while placing"},
    {"TEXT_EAWR_PLANET_SEARCH_OWNED_ONLY", u"My planets"},
    {"TEXT_EAWR_PLANET_FINDER_BUTTON", u"Planet finder (Ctrl+F)"},
    // #9181: the match chat window's project wording (the retail (All)/(Team) labels and "has left the game" are the retail keys).
    {"TEXT_EAWR_CHAT_SPECTATOR", u"[Spec]"},
    {"TEXT_EAWR_CHEAT_USED", u"used"}, // DC-7 #8374: "<player> used <cheat>" in the match chat
    {"TEXT_EAWR_ALLOW_CHEATS", u"Allow cheats"}, // DC-7 #8374: the skirmish lobby switch
    {"TEXT_EAWR_CHEATS_ALLOWED", u"Cheats allowed"}, // DC-7 #8374: the label in a battle and on the galaxy map
    {"TEXT_EAWR_CHAT_RATE_LIMITED", u"You are sending messages too quickly."},
    {"TEXT_EAWR_CHAT_TOO_LONG", u"That message is too long."},
    {"TEXT_EAWR_CHAT_NOT_SENT", u"The message could not be sent."},
    {"TEXT_EAWR_CHAT_SPECTATOR_ALL_ONLY", u"Spectators can only chat to everyone."},

    {"TEXT_EAWR_OFF", u"Off (default, retail)"},
    {"TEXT_EAWR_ON", u"On"},
    {"TEXT_EAWR_DEFAULTS", u"Defaults"},
    {"TEXT_EAWR_APPLY", u"Apply"},
    {"TEXT_EAWR_ACCEPT", u"Accept"},
    // #8157: the notices of a refused hero ability, one per cause; project wording (the original's text table has none).
    {"TEXT_EAWR_ABILITY_REFUSED", u"That order cannot be carried out."},
    {"TEXT_EAWR_ABILITY_SEAT_INACTIVE", u"You can no longer give orders."},
    {"TEXT_EAWR_ABILITY_TARGET_GONE", u"That hero or planet is no longer there."},
    {"TEXT_EAWR_ABILITY_NOT_YOURS", u"You do not control that hero."},
    {"TEXT_EAWR_ABILITY_LIMIT", u"Too many orders are waiting; try again in a moment."},
    {"TEXT_EAWR_ABILITY_UNAVAILABLE", u"This hero has no ability it can use."},
    {"TEXT_EAWR_ABILITY_DISABLED", u"That ability is switched off right now."},
    {"TEXT_EAWR_ABILITY_NOT_HERE", u"This hero has no ability it can use on that planet."},
    {"TEXT_EAWR_ABILITY_MUST_BE_IN_ORBIT", u"This hero must be in orbit of that planet to use its ability."},
    {"TEXT_EAWR_ABILITY_NO_ENEMY_HERO", u"There is no enemy hero on that planet to neutralize."},
    {"TEXT_EAWR_ABILITY_ALLIED_HERO", u"The only heroes on that planet belong to an ally."},
    {"TEXT_EAWR_ABILITY_NOT_TARGETABLE", u"The enemy heroes on that planet cannot be neutralized by this hero."},
    {"TEXT_EAWR_ABILITY_NEUTRALIZE_UNAVAILABLE", u"Neutralize Hero cannot be used on that planet right now."},
    {"TEXT_EAWR_ABILITY_UNEXPLORED", u"That planet has not been explored yet."},
    {"TEXT_EAWR_ABILITY_NO_CREDITS", u"You cannot afford that."},
    {"TEXT_EAWR_ABILITY_NO_ROUTE", u"There is no route for the hero to that planet."},
    {"TEXT_EAWR_ABILITY_CANNOT_DEPART", u"The hero cannot leave its planet right now."},
    {"TEXT_EAWR_ABILITY_PATH_BLOCKED", u"The hero's path to that planet is blocked."},
    {"TEXT_EAWR_ABILITY_CANNOT_TRAVEL", u"This fleet cannot travel there."},
    {"TEXT_EAWR_ABILITY_ORDER_UNAVAILABLE", u"That order is not available for this fleet."},
    {"TEXT_EAWR_ABILITY_MARKET_OWN_PLANET", u"You cannot open a black market on your own planet or an ally's."},
    {"TEXT_EAWR_ABILITY_MARKET_NO_TRADERS", u"Nobody on this planet trades on the black market."},
    {"TEXT_EAWR_ABILITY_MARKET_CANNOT_HOST", u"This planet cannot host a black market."},
    {"TEXT_EAWR_ABILITY_MARKET_OTHER_CORRUPTION", u"This planet already carries another corruption, so it cannot host a black market."},
    {"TEXT_EAWR_ABILITY_MARKET_NOT_ESTABLISHED", u"This planet has no black market yet: corrupt it with the Black Market option first."},
    {"TEXT_EAWR_ABILITY_MARKET_NOTHING_OFFERED", u"The black market on this planet has nothing to offer you."},
    {"TEXT_EAWR_ABILITY_MARKET_CANNOT_PRICE", u"The black market cannot price anything on this planet right now."},
    // D11 (legacy #8082): the join dialog of a player whose faction is not in the battle; project captions.
    {"TEXT_EAWR_BATTLE_JOIN_PENDING", u"Choose a side"},
    {"TEXT_EAWR_BATTLE_JOIN", u"Join"},
    // #9966 (owner 12-08): the notice of a join prompt whose side choice timed out; the two join buttons are disabled.
    {"TEXT_EAWR_BATTLE_JOIN_TIME_UP", u"Time is up: you can no longer join a side"},
    // #9635, #10375: the third button under the join pair keeps the seat on the galaxy. While the battle runs that seat's
    // galaxy shows "Battle in progress: <planet>" with "Watch battle" (and this tooltip), which makes it a spectator of the battle (DEV-42).
    {"TEXT_EAWR_STAY_OUT", u"Stay out"},
    {"TEXT_EAWR_STAY_OUT_TIP", u"You stay out of this battle and keep playing on the galaxy."},
    {"TEXT_EAWR_WATCH_BATTLE_TIP", u"Watch this battle as a spectator. You command nothing in it."},
    // #9634 (DEV-43): the retreat button of the pending-battle prompt and the reason its tooltip gives while it is disabled.
    {"TEXT_AR_RULE", u"Campaign auto-resolve"},
    {"TEXT_AR_ORIGINAL", u"Original"},
    {"TEXT_AR_MODERN", u"Modern"},
    {"TEXT_AR_DIFFICULTY", u"Battle difficulty in auto-resolve"},
    {"TEXT_AR_SOLO", u"Available in solo campaigns only."},
    {"TEXT_EAWR_PENDING_RETREAT", u"Retreat"},
    {"TEXT_EAWR_SET_BY_MOD", u"Set by the mod."},
    {"TEXT_EAWR_PENDING_RETREAT_SETTING", u"Retreat button on the battle prompt"},
    {"TEXT_EAWR_PENDING_RETREAT_SETTING_TIP", u"Lets a side withdraw from a pending battle without fighting it (on by default). Off: only Fight or Auto-Resolve, as in the original game. A multiplayer room uses the host's room rule instead."},
    {"TEXT_EAWR_PENDING_RETREAT_TIP", u"Retreat from this battle."},
    // #14112: the invader's second choice at a waiting land conflict, where the space prompt has Retreat.
    {"TEXT_EAWR_CALL_OFF_ATTACK", u"Call off the attack"},
    {"TEXT_EAWR_CALL_OFF_ATTACK_TIP", u"Your companies return to their fleet in orbit. Nobody is lost, and you can attack again."},
    {"TEXT_EAWR_PENDING_RETREAT_INTERDICT", u"Retreat is blocked by:"},
    {"TEXT_EAWR_PENDING_RETREAT_PREVENTION", u"Your forces cannot retreat right now."},
    {"TEXT_EAWR_PENDING_RETREAT_FACTION", u"This faction cannot retreat."},
    {"TEXT_EAWR_PENDING_RETREAT_TUTORIAL", u"Retreat is unavailable during this tutorial."},
    {"TEXT_EAWR_PENDING_RETREAT_SUPERWEAPON", u"Retreat is unavailable during a superweapon attack."},
    {"TEXT_EAWR_PENDING_RETREAT_EMPTY", u"There are no forces to retreat."},
    {"TEXT_EAWR_PENDING_RETREAT_CHOSEN", u"Your side has already chosen."},
    {"TEXT_EAWR_ALLOW_PENDING_RETREAT", u"Allow retreat at the battle prompt"},
    {"TEXT_EAWR_ALLOW_PENDING_RETREAT_TIP", u"Lets a side withdraw from a pending battle without fighting it (on by default in a new room). On, a Fight vote waits for the other side to choose, so it can still Retreat. Off: only Fight or Auto-Resolve, and the first Fight starts the battle, as in the original game. Every player in the room follows this rule."},
    {"TEXT_EAWR_PENDING_RETREAT_ROOM_OFF", u"This room's rules do not allow retreat at the battle prompt."},
    {"TEXT_EAWR_PENDING_RETREAT_NOT_PENDING", u"This battle is no longer pending."},
    {"TEXT_EAWR_PENDING_RETREAT_NOT_SIDE", u"You are not a side in this battle."},
    {"TEXT_EAWR_PENDING_RETREAT_UNAVAILABLE", u"Retreat is unavailable."},
    {"TEXT_EAWR_WATCH_BATTLE", u"Watch battle"},
    {"TEXT_EAWR_SPECTATING", u"Spectating"},
    {"TEXT_EAWR_BATTLE_IN_PROGRESS", u"Battle in progress: %s"}, // %s is the planet's displayed name
    {"TEXT_EAWR_GALACTIC_MAP", u"Galactic map"},
    // #8823 (owner rule 1): the tooltip of the disabled retreat button of a joiner who may not retreat the side it joined.
    {"TEXT_EAWR_RETREAT_JOINER_BARRED", u"Only the players of this side's own faction can order its retreat."},
    // #8821: what a seat with nothing to choose sees while another seat still chooses its side (nobody loads before then).
    {"TEXT_EAWR_BATTLE_JOIN_WAITING", u"Waiting for players to choose a side"},
    // #8396: the fleet encyclopedia names a faction that is not one of the three sides (or the Pirates) by its own display name;
    // `%s` is that name. A mod text table may override either line; the original text table has neither.
    {"TEXT_EAWR_FACTION_FLEET_FORMAT", u"%s Fleet"},
    {"TEXT_EAWR_FACTION_GARRISON_FORMAT", u"%s Garrison"},
    {"TEXT_EAWR_CKP_REFUSED_HEADLINE", u"The saved game was not restored."},
    {"TEXT_EAWR_CKP_REFUSED_DAMAGED", u"The saved game file is damaged or cannot be read."},
    {"TEXT_EAWR_CKP_REFUSED_VERSION", u"The saved game was written by an incompatible version of the game."},
    {"TEXT_EAWR_CKP_REFUSED_OTHER_BUILD", u"The saved game was written by another build of the game."},
    {"TEXT_EAWR_CKP_REFUSED_TOO_LARGE", u"The saved game is too large to restore on this computer."},
    {"TEXT_EAWR_CKP_REFUSED_UNKNOWN_PART", u"The saved game contains data this version of the game does not understand."},
    {"TEXT_EAWR_CKP_REFUSED_MISMATCH", u"The saved game could not be rebuilt exactly as it was saved."},
    {"TEXT_EAWR_CKP_REFUSED_FAILED", u"The saved game could not be restored."},
    {"TEXT_EAWR_CKP_REFUSED_OLD_BATTLES", u"The saved game has finished-battle records written by another build."},
    {"TEXT_EAWR_CKP_REFUSED_SETUP", u"The campaign setup in the saved game does not fit the loaded game data."},
    {"TEXT_EAWR_CKP_REFUSED_NEXT_PICK", u"Pick another saved game."},
    {"TEXT_EAWR_CKP_REFUSED_NEXT_REPORT", u"Pick another saved game, or report this one together with the viewer log."},
    {"TEXT_EAWR_CKP_REFUSED_NEXT_SAME_BUILD", u"Use the same game version as the player who saved it, or pick another saved game."},
    {"TEXT_EAWR_CKP_REFUSED_NEXT_OLD_BATTLES", u"Choose Load without old battle history, or pick another saved game."},
    {"TEXT_EAWR_CKP_REFUSED_NEXT_MODS", u"Make sure the same mods are loaded as when the game was saved, or pick another saved game."},
    {"TEXT_EAWR_CKP_REFUSED_WAIT", u"The saved game was not restored. Pick another saved game."},
    {"TEXT_EAWR_CKP_REFUSED_CODE", u"Error code:"},
    {"TEXT_EAWR_CKP_REFUSED_LOG", u"The full error is in the viewer log."},
    // #8802: why a click on the multiplayer battle prompt did nothing. The original text table has none of these lines;
    // a mod text table may override any of them.
    {"TEXT_EAWR_BATTLE_NOT_IN_FIGHT", u"You are not in this fight"},
    {"TEXT_EAWR_BATTLE_NOT_READY", u"The battle is not ready for a choice yet"},
    {"TEXT_EAWR_BATTLE_SIDE_CHOSE_BEGIN", u"Your side already chose Begin: the battle starts"},
    {"TEXT_EAWR_BATTLE_SIDE_CHOSE_AUTO", u"Your side chose Auto-Resolve; waiting for the other side (any Begin starts the battle)"},
    {"TEXT_EAWR_BATTLE_LAND_SIDE_CHOSE_AUTO", u"Your side chose Auto-Resolve; waiting for the other side"},
    {"TEXT_EAWR_BATTLE_TIME_UP", u"Time ran out: the battle starts"},
    {"TEXT_EAWR_BATTLE_FORCED_TACTICAL", u"Auto-Resolve is not available: this battle must be fought"},
    {"TEXT_EAWR_BATTLE_CHOICE_SENT", u"Your choice has been sent"},
    {"TEXT_EAWR_BATTLE_CHOICE_UNAVAILABLE", u"That choice is not available right now"},
    // #8803: the players list of a multiplayer galaxy map. The original has no such list (its name, faction and colour rows are
    // the lobby dialog's), so these words are the project's; a language or mod text table may override any of them.
    {"TEXT_EAWR_ROSTER_YOU", u"You"},
    {"TEXT_EAWR_ROSTER_HOST", u"Host"},
    {"TEXT_EAWR_ROSTER_WAITING", u"Waiting"},
    {"TEXT_EAWR_ROSTER_LEFT_QUIT", u"Left the game"},
    {"TEXT_EAWR_ROSTER_LEFT_LOST", u"Lost connection"},
    {"TEXT_EAWR_ROSTER_LEFT", u"Left"},
    {"TEXT_EAWR_ROSTER_AI", u"AI"},
    {"TEXT_EAWR_ROSTER_COMPUTER", u"Computer"},
    {"TEXT_EAWR_ROSTER_PLAYER", u"Player"},
    {"TEXT_EAWR_ROSTER_SEAT_FREE", u"Seat free"},
    {"TEXT_EAWR_ROSTER_LAST_PLAYED", u"last played by"},
    {"TEXT_EAWR_ROSTER_REMOVE", u"Remove %s"},
    // #11147: the disconnect dialog and the dropped player's own screen; the original table has no such lines. `%s` is a name
    // or a time.
    {"TEXT_EAWR_NET_WAITING_FOR", u"Waiting for %s"},
    {"TEXT_EAWR_NET_LOST_CONNECTION", u"%s lost connection (%s ago)"},
    {"TEXT_EAWR_NET_NOT_RESPONDING", u"%s is not responding (%s ago)"},
    {"TEXT_EAWR_NET_TIME_WAITED", u"Time waited: %s"},
    {"TEXT_EAWR_NET_GAME_CONTINUES", u"Game continues in %s"},
    {"TEXT_EAWR_NET_KEEPING_OPEN", u"Keeping the seat open: agreeing with the other players..."},
    {"TEXT_EAWR_NET_KEEP_OPEN", u"Keep the seat open"},
    {"TEXT_EAWR_NET_QUIT", u"Quit"},
    {"TEXT_EAWR_NET_CHAT", u"Chat"},
    {"TEXT_EAWR_NET_YOU_LOST", u"You lost connection"},
    {"TEXT_EAWR_NET_REJOIN", u"Rejoin"},
    {"TEXT_EAWR_NET_CONTINUE_ALONE", u"Continue alone"},
    {"TEXT_EAWR_NET_KICK", u"Kick"},
    {"TEXT_EAWR_NET_KICK_NAMED", u"Kick %s"},
    {"TEXT_EAWR_NET_REMOVING", u"Removing the player: agreeing with the others..."},
    {"TEXT_EAWR_NET_REMOVED", u"%s was removed"},
    {"TEXT_EAWR_NET_YOU_REMOVED", u"You were removed from this game"},
    {"TEXT_EAWR_ONLINE_LOBBY_TITLE", u"Online Lobby"},
    {"TEXT_EAWR_JOIN_UNSUPPORTED", u"This service does not support joining a running game."},
    {"TEXT_EAWR_JOIN_RETRY", u"Could not confirm the game listing. Retrying..."},
    {"TEXT_EAWR_JOIN_CLOSE_RETRY", u"Could not confirm that the listing closed. Retrying..."},
    {"TEXT_EAWR_JOIN_FULL", u"Game not listed. No seats are available right now."},
    {"TEXT_EAWR_ALLOW_JOINING", u"Players may join after Start"},
    {"TEXT_EAWR_ALLOW_JOINING_TIP", u"Somebody with the room code can ask for a seat that a player left, or to play a faction together with its players. You decide each time."},
    // Hot join: somebody asks for a free seat of the running game, and how their way in goes. `%s` is a name, a faction or a time.
    {"TEXT_EAWR_JOIN_ASKS", u"%s wants to play %s"},
    {"TEXT_EAWR_JOIN_PICK", u"Choose the faction you want to play:"},
    {"TEXT_EAWR_JOIN_PICK_TAKEN", u"That faction is taken now. Choose another one:"},
    {"TEXT_EAWR_JOIN_PICK_FREE", u"%s (a player left it)"},
    {"TEXT_EAWR_JOIN_PICK_BESIDE", u"%s (together with other players)"},
    {"TEXT_EAWR_JOIN_PICK_COMPUTER", u"%s (played by the computer now)"},
    {"TEXT_EAWR_JOIN_PLAYED", u"A player named %s played %s in this game."},
    {"TEXT_EAWR_JOIN_WAS_REMOVED", u"You removed a player named %s from this game."},
    {"TEXT_EAWR_JOIN_TIME", u"Refused automatically in %s"},
    {"TEXT_EAWR_JOIN_ACCEPT", u"Accept"},
    {"TEXT_EAWR_JOIN_REFUSE", u"Refuse"},
    {"TEXT_EAWR_JOIN_ASKING", u"%s is joining: agreeing with the other players"},
    {"TEXT_EAWR_JOIN_CONNECTING", u"%s is joining: connecting"},
    {"TEXT_EAWR_JOIN_LOADING", u"%s is joining: loading the game"},
    {"TEXT_EAWR_JOIN_BATTLE", u"%s is joining: waiting for the battle to end"},
    {"TEXT_EAWR_JOIN_RETURNING", u"%s is joining: receiving the current state"},
    {"TEXT_EAWR_JOIN_JOINED", u"%s joined the game"},
    {"TEXT_EAWR_JOIN_FAILED", u"%s could not join: %s"},
    // #8954: a multiplayer save that came to nothing, and the line under "saved" for a save written after the match ended.
    {"TEXT_EAWR_SAVE_NO_ANSWER", u"Save failed: the other players did not answer in time."},
    {"TEXT_EAWR_SAVE_THIS_PC_ONLY", u"The match ended, so this save is from this PC only. It loads as a single-player game."},
});

} // namespace

std::u16string TextLookup::text(const std::string_view key) {
    if (const auto* entry = database_->find(key)) return entry->value;
    for (const BuiltinText& builtin : builtin_texts) {
        if (builtin.key == key) return std::u16string(builtin.value);
    }
    for (const AutoResolveText& text : auto_resolve_texts) {
        if (text.key == key) return std::u16string(text.english);
    }
    if (missing_.insert(std::string(key)).second) {
        diagnostics_.push_back(warning(
            database_->source, diagnostic_codes::text_missing_key,
            "text key '" + std::string(key) + "' is not in the text database; rendering the key"));
    }
    return widen_key(key);
}

bool TextLookup::contains(const std::string_view key) const noexcept {
    if (database_->find(key) != nullptr) return true;
    for (const BuiltinText& builtin : builtin_texts) {
        if (builtin.key == key) return true;
    }
    for (const AutoResolveText& text : auto_resolve_texts) {
        if (text.key == key) return true;
    }
    return false;
}

namespace {
bool blank(const char value) { return value == ' ' || value == '\t' || value == '\r'; }
std::string_view trim(std::string_view text) {
    while (!text.empty() && blank(text.front())) text.remove_prefix(1U);
    while (!text.empty() && blank(text.back())) text.remove_suffix(1U);
    return text;
}

// Strict UTF-8: no overlong forms, surrogates or values past U+10FFFF.
std::optional<std::u16string> from_utf8(const std::string_view text) {
    std::u16string result;
    result.reserve(text.size());
    for (std::size_t at = 0U; at < text.size();) {
        const auto lead = static_cast<unsigned char>(text[at]);
        const std::size_t length = lead < 0x80U ? 1U : lead >= 0xc2U && lead < 0xe0U ? 2U : lead >= 0xe0U && lead < 0xf0U ? 3U
            : lead >= 0xf0U && lead < 0xf5U ? 4U : 0U;
        if (length == 0U || at + length > text.size()) return std::nullopt;
        std::uint32_t value = length == 1U ? lead : lead & (0x7fU >> length);
        for (std::size_t next = 1U; next < length; ++next) {
            const auto byte = static_cast<unsigned char>(text[at + next]);
            if ((byte & 0xc0U) != 0x80U) return std::nullopt;
            value = (value << 6U) | (byte & 0x3fU);
        }
        if ((length == 3U && value < 0x800U) || (length == 4U && value < 0x10000U) || value > 0x10ffffU
            || (value >= 0xd800U && value < 0xe000U)) return std::nullopt;
        if (value >= 0x10000U) {
            result.push_back(static_cast<char16_t>(0xd800U + ((value - 0x10000U) >> 10U)));
            result.push_back(static_cast<char16_t>(0xdc00U + ((value - 0x10000U) & 0x3ffU)));
        } else {
            result.push_back(static_cast<char16_t>(value));
        }
        at += length;
    }
    return result;
}

void order_by_crc(TextDatabase& database) {
    database.crc_order.resize(database.entries.size());
    for (std::uint32_t index = 0U; index < database.crc_order.size(); ++index) database.crc_order[index] = index;
    std::stable_sort(database.crc_order.begin(), database.crc_order.end(),
                     [&entries = database.entries](const std::uint32_t left, const std::uint32_t right) {
                         return entries[left].crc < entries[right].crc;
                     });
}
} // namespace

TextList read_text_list(std::string_view text, const assets::Source& source) {
    TextList list;
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3U);
    std::uint64_t number = 0U;
    const auto skip = [&](std::string why) {
        auto diagnostic = warning(source, diagnostic_codes::text_list_line,
                                  "line " + std::to_string(number) + " is skipped: " + std::move(why));
        diagnostic.line = number;
        list.diagnostics.push_back(std::move(diagnostic));
    };
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = trim(text.substr(0U, end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1U);
        ++number;
        if (line.empty() || line.front() == '#') continue;
        const auto equals = line.find('=');
        if (equals == std::string_view::npos) { skip("it has no '='"); continue; }
        const std::string key(trim(line.substr(0U, equals)));
        if (key.empty()) { skip("it has no name before the '='"); continue; }
        std::string value;
        const auto written = trim(line.substr(equals + 1U));
        for (std::size_t at = 0U; at < written.size(); ++at) {
            const char next = written[at] == '\\' && at + 1U < written.size() ? written[at + 1U] : '\0';
            if (next == 'n' || next == '\\') ++at;
            value.push_back(next == 'n' ? '\n' : written[at]);
        }
        auto wide = from_utf8(value);
        if (!wide || !from_utf8(key)) { skip("it is not UTF-8 text"); continue; }
        if (!list.texts.emplace(key, std::move(*wide)).second) skip("'" + key + "' is already in this list");
    }
    return list;
}

void apply_texts(TextDatabase& database, const std::map<std::string, std::u16string, std::less<>>& texts) {
    std::vector<TextEntry> added;
    for (const auto& [key, value] : texts) {
        const auto* found = database.find(key);
        if (!found) {
            added.push_back(TextEntry{text_key_crc(key), key, value});
            continue;
        }
        database.entries[static_cast<std::size_t>(found - database.entries.data())].value = value;
        for (auto& duplicate : database.duplicates) if (duplicate.key == key)
            for (const auto record : duplicate.records) database.entries[record].value = value;
    }
    if (added.empty()) return;
    std::move(added.begin(), added.end(), std::back_inserter(database.entries));
    order_by_crc(database);
}

core::Result<TextDatabase> load_text_database(const std::span<const std::byte> bytes,
                                              Source source) {
    const auto layout = diagnostic_codes::text_database_layout;
    if (bytes.size() > text_database_max_bytes) {
        return fail<TextDatabase>(source, layout, "text database exceeds 512 MiB safety limit", 0U);
    }
    if (source.stored_size != 0U && source.stored_size != bytes.size()) {
        return fail<TextDatabase>(source, layout,
                                  "provenance size does not match supplied text database bytes", 0U);
    }
    if (bytes.size() < sizeof(std::uint32_t)) {
        return fail<TextDatabase>(source, layout, "text database record-count header is truncated", 0U);
    }
    const std::uint32_t count = read_u32(bytes, 0U);
    const std::uint64_t table_end = sizeof(std::uint32_t) + std::uint64_t{count} * record_bytes;
    if (table_end > bytes.size()) {
        return fail<TextDatabase>(source, layout, "text database record table is truncated",
                                  sizeof(std::uint32_t));
    }

    std::vector<RecordHeader> headers(count);
    std::uint64_t payload{};
    for (std::uint32_t index = 0U; index < count; ++index) {
        const std::size_t offset = sizeof(std::uint32_t) + record_bytes * index;
        headers[index] = {read_u32(bytes, offset), read_u32(bytes, offset + 4U),
                          read_u32(bytes, offset + 8U)};
        payload += 2U * std::uint64_t{headers[index].value_units} + headers[index].key_bytes;
    }
    if (table_end + payload > bytes.size()) {
        return fail<TextDatabase>(source, layout, "text database value or key data is truncated",
                                  table_end);
    }
    if (table_end + payload != bytes.size()) {
        return fail<TextDatabase>(source, layout, "text database has unexplained trailing bytes",
                                  table_end + payload);
    }

    TextDatabase result;
    result.source = std::move(source);
    result.entries.resize(count);
    auto cursor = static_cast<std::size_t>(table_end);
    for (std::uint32_t index = 0U; index < count; ++index) {
        auto& value = result.entries[index].value;
        value.resize(headers[index].value_units);
        for (auto& unit : value) {
            unit = static_cast<char16_t>(std::to_integer<std::uint16_t>(bytes[cursor]) |
                                         (std::to_integer<std::uint16_t>(bytes[cursor + 1U]) << 8U));
            cursor += 2U;
        }
    }
    std::vector<std::uint32_t> odd_key_records;
    std::size_t odd_key_count = 0U;
    std::vector<std::uint32_t> mismatch_records;
    std::size_t mismatch_count = 0U;
    for (std::uint32_t index = 0U; index < count; ++index) {
        const auto raw = bytes.subspan(cursor, headers[index].key_bytes);
        const auto offset = cursor;
        cursor += raw.size();
        if (raw.empty()) {
            return fail<TextDatabase>(result.source, diagnostic_codes::text_database_record,
                                      "text database record " + std::to_string(index) +
                                          " has an empty key", offset);
        }
        // Mods ship keys that are free text (a description sentence used as its own key) with
        // single-byte punctuation outside printable ASCII. The lookup is by CRC-32 over the
        // raw bytes, so such a record is usable: keep it and only warn, never drop the file.
        if (!std::all_of(raw.begin(), raw.end(), printable_ascii)) {
            if (odd_key_records.size() < max_reported_odd_keys) odd_key_records.push_back(index);
            ++odd_key_count;
        }
        auto& entry = result.entries[index];
        entry.key.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
        entry.crc = headers[index].crc;
        // UI-T5: the stored CRC is the record's identity. A key that does not hash to it (mod tools write such
        // records) costs one warning, never the file.
        if (text_key_crc(entry.key) != entry.crc) {
            if (mismatch_records.size() < max_reported_crc_mismatches) mismatch_records.push_back(index);
            ++mismatch_count;
        }
    }

    if (odd_key_count != 0U) {
        std::ostringstream message;
        message << "text database has " << odd_key_count
                << " record key(s) with bytes outside printable ASCII; the records are kept (first records:";
        for (const auto record : odd_key_records) message << ' ' << record;
        message << ')';
        result.diagnostics.push_back(warning(
            result.source, diagnostic_codes::text_database_record, message.str()));
    }
    if (mismatch_count != 0U) {
        std::ostringstream message;
        message << "text database has " << mismatch_count
                << " record key(s) that do not match their stored CRC-32; the records are kept under the stored CRC"
                   " (first records:";
        for (const auto record : mismatch_records) message << ' ' << record << " '" << result.entries[record].key << '\'';
        message << ')';
        result.diagnostics.push_back(warning(
            result.source, diagnostic_codes::text_database_record, message.str()));
    }
    const auto over_limit = [](const RecordHeader& header) {
        return header.value_units >= text_original_length_limit || header.key_bytes >= text_original_length_limit;
    };
    if (const auto first = std::find_if(headers.begin(), headers.end(), over_limit); first != headers.end()) {
        const auto record = static_cast<std::size_t>(first - headers.begin());
        std::ostringstream message;
        message << "text database has " << std::count_if(first, headers.end(), over_limit)
                << " record(s) with a text or key of 4096 units or more, which the original game is not known to accept;"
                   " the records are kept (first record: " << record << ')';
        result.diagnostics.push_back(warning(
            result.source, diagnostic_codes::text_database_record, message.str()));
    }
    if (count == 0U) {
        result.diagnostics.push_back(warning(result.source, diagnostic_codes::text_database_record,
            "text database has no records, which the original game is not known to accept"));
    }
    result.sorted_by_crc = std::is_sorted(
        result.entries.begin(), result.entries.end(),
        [](const TextEntry& left, const TextEntry& right) { return left.crc < right.crc; });
    order_by_crc(result);
    report_duplicates(result);
    return core::Result<TextDatabase>::success(std::move(result));
}

} // namespace eawr::data::ui
