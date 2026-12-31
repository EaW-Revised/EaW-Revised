#include "cli_internal.hpp"

#include <algorithm>

namespace sim_headless::cli {

[[nodiscard]] std::optional<Options> parse_options(const int argc, const char* const argv[]) {
    Options options;
    bool saw_replay = false;
    bool saw_hash = false;
    bool saw_trace = false;
    bool saw_workers = false;
    bool saw_events = false;
    bool saw_snapshot = false;
    bool saw_census = false;
    bool saw_skirmish = false;
    bool saw_game_root = false;
    bool saw_replay_out = false;
    bool saw_ticks = false;
    bool saw_scenario = false;
    bool saw_combat = false;
    bool saw_tag_trace = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--eawr-mod-mount-report") {
            options.report_mod_mounts = true;
            continue;
        }
        if ((argument == "--replay" || argument == "--hash-out" || argument == "--trace-out"
             || argument == "--workers" || argument == "--events-out"
             || argument == "--snapshot-out" || argument == "--census-out" || argument == "--skirmish"
             || argument == "--game-root" || argument == "--mod-root" || argument == "--map" || argument == "--replay-out" || argument == "--ticks"
             || argument == "--scenario" || argument == "--combat-out" || argument == "--tag-trace-out" || argument == "--ai-report-out" || argument == "--ai-trace-out"
             || argument == "--seat1-faction" || argument == "--seat2-faction" || argument == "--setup-inventory-out"
             || argument == "--seat1-team" || argument == "--seat2-team" || argument == "--slot" || argument == "--seed"
             || argument == "--commands-out" || argument == "--probe-carrier"
             || argument == "--replay-check-out" || argument == "--credits")
            && index + 1 >= argc) {
            return std::nullopt;
        }
        if ((argument == "--seat1-team" && !options.seat1_team) || (argument == "--seat2-team" && !options.seat2_team)) {
            const std::string_view value(argv[++index]);
            std::uint32_t team{};
            const auto result = std::from_chars(value.data(), value.data() + value.size(), team);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) return std::nullopt;
            (argument == "--seat1-team" ? options.seat1_team : options.seat2_team) = team;
        } else if (argument == "--slot") {
            // <player>:<FACTION>:<team>:<human|ai>[:<difficulty>]
            const std::string value(argv[++index]);
            std::vector<std::string> parts;
            for (std::size_t begin = 0;;) {
                const auto end = value.find(':', begin);
                parts.push_back(value.substr(begin, end == std::string::npos ? end : end - begin));
                if (end == std::string::npos) break;
                begin = end + 1;
            }
            if (parts.size() < 4 || parts.size() > 5 || parts[1].empty() || (parts[3] != "human" && parts[3] != "ai")) return std::nullopt;
            const auto number = [](const std::string& text, std::uint32_t& out) {
                const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
                return result.ec == std::errc{} && result.ptr == text.data() + text.size();
            };
            eawr::skirmish::LobbySlot slot;
            std::uint32_t difficulty{};
            if (!number(parts[0], slot.slot) || !number(parts[2], slot.team) || (parts.size() == 5 && !number(parts[4], difficulty))) return std::nullopt;
            slot.faction = parts[1];
            slot.human = parts[3] == "human";
            slot.difficulty = static_cast<eawr::sim::tactical::AiLevel>(difficulty);
            options.slots.push_back(std::move(slot));
        } else if (argument == "--seed" && !options.seed) {
            const std::string_view value(argv[++index]);
            std::uint64_t seed{};
            const auto result = std::from_chars(value.data(), value.data() + value.size(), seed);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) return std::nullopt;
            options.seed = seed;
        } else if (argument == "--commands-out" && options.commands_path.empty()) {
            options.commands_path = argv[++index];
            if (options.commands_path.empty()) return std::nullopt;
        } else if (argument == "--setup-inventory-out" && options.setup_inventory_path.empty()) {
            options.setup_inventory_path = argv[++index];
            if (std::filesystem::path(options.setup_inventory_path).extension() != ".json") return std::nullopt;
        } else if (argument == "--both-ai" && !options.both_ai) {
            options.both_ai = true;
        } else if (argument == "--seat1-faction" && options.seat1_faction.empty()) {
            options.seat1_faction = argv[++index];
            if (options.seat1_faction.empty()) return std::nullopt;
        } else if (argument == "--seat2-faction" && options.seat2_faction.empty()) {
            options.seat2_faction = argv[++index];
            if (options.seat2_faction.empty()) return std::nullopt;
        } else if (argument == "--replay" && !saw_replay) {
            saw_replay = true;
            options.replay_path = argv[++index];
        } else if (argument == "--hash-out" && !saw_hash) {
            saw_hash = true;
            options.hash_path = argv[++index];
        } else if (argument == "--trace-out" && !saw_trace) {
            saw_trace = true;
            options.trace_path = argv[++index];
            if (std::filesystem::path(options.trace_path).extension() != ".csv") {
                return std::nullopt;
            }
        } else if (argument == "--workers" && !saw_workers) {
            saw_workers = true;
            const std::string_view value(argv[++index]);
            std::size_t parsed{};
            if (value == "hardware") {
                parsed = eawr::platform::ThreadWorkerAdapter::hardware_worker_count();
            } else {
                const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
                if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || parsed == 0
                    || parsed > eawr::platform::ThreadWorkerAdapter::max_worker_count) {
                    return std::nullopt;
                }
            }
            options.workers = parsed;
        } else if (argument == "--events-out" && !saw_events) {
            saw_events = true;
            options.events_path = argv[++index];
            if (options.events_path.empty()) {
                return std::nullopt;
            }
        } else if (argument == "--snapshot-out" && !saw_snapshot) {
            saw_snapshot = true;
            options.snapshot_path = argv[++index];
            if (options.snapshot_path.empty()) {
                return std::nullopt;
            }
        } else if (argument == "--census-out" && !saw_census) {
            saw_census = true;
            options.census_path = argv[++index];
            if (std::filesystem::path(options.census_path).extension() != ".json") {
                return std::nullopt;
            }
        } else if (argument == "--skirmish" && !saw_skirmish) {
            saw_skirmish = true;
            options.skirmish = argv[++index];
            if (options.skirmish != "m2" && options.skirmish != "parking" && options.skirmish != "about-face") {
                return std::nullopt;
            }
        } else if (argument == "--game-root" && !saw_game_root) {
            saw_game_root = true;
            options.game_root = argv[++index];
            if (options.game_root.empty()) {
                return std::nullopt;
            }
        } else if (argument == "--mod-root" && options.mod_root.empty()) {
            options.mod_root = argv[++index];
            if (options.mod_root.empty()) return std::nullopt;
        } else if (argument == "--map" && options.map_path.empty()) {
            options.map_path = argv[++index];
            if (options.map_path.empty()) return std::nullopt;
        } else if (argument == "--replay-out" && !saw_replay_out) {
            saw_replay_out = true;
            options.replay_out_path = argv[++index];
            if (options.replay_out_path.empty()) {
                return std::nullopt;
            }
        } else if (argument == "--scenario" && !saw_scenario) {
            saw_scenario = true;
            options.scenario_path = argv[++index];
            if (options.scenario_path.empty()) {
                return std::nullopt;
            }
        } else if (argument == "--combat-out" && !saw_combat) {
            saw_combat = true;
            options.combat_path = argv[++index];
            if (options.combat_path.empty()) {
                return std::nullopt;
            }
        } else if (argument == "--tag-trace-out" && !saw_tag_trace) {
            saw_tag_trace = true;
            options.tag_trace_path = argv[++index];
            if (std::filesystem::path(options.tag_trace_path).extension() != ".json") {
                return std::nullopt;
            }
        } else if (argument == "--ai-report-out" && options.ai_report_path.empty()) {
            options.ai_report_path = argv[++index];
            if (options.ai_report_path.empty()) return std::nullopt;
        } else if (argument == "--ai-trace-out" && options.ai_trace_path.empty()) {
            options.ai_trace_path = argv[++index];
            if (options.ai_trace_path.empty()) return std::nullopt;
        } else if (argument == "--replay-check-out" && options.replay_check_path.empty()) {
            options.replay_check_path = argv[++index];
            if (options.replay_check_path.empty()) return std::nullopt;
        } else if (argument == "--credits" && !options.credits) {
            const std::string_view value(argv[++index]);
            std::uint32_t credits{};
            const auto result = std::from_chars(value.data(), value.data() + value.size(), credits);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) return std::nullopt;
            options.credits = credits;
        } else if (argument == "--probe-carrier") {
            options.probe_carriers.emplace_back(argv[++index]);
            if (options.probe_carriers.back().empty()) return std::nullopt;
        } else if (argument == "--ticks" && !saw_ticks) {
            saw_ticks = true;
            const std::string_view value(argv[++index]);
            const auto result = std::from_chars(value.data(), value.data() + value.size(), options.ticks);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size()
                || options.ticks > eawr::sim::tactical::max_ticks) {
                return std::nullopt;
            }
        } else {
            return std::nullopt;
        }
    }
    if ((!options.seat1_faction.empty() || !options.seat2_faction.empty() || options.both_ai || options.seat1_team || options.seat2_team)
            && (!saw_skirmish || options.seat1_faction.empty() || options.seat2_faction.empty())) return std::nullopt;
    if (!options.slots.empty() && (!options.seat1_faction.empty() || !options.seat2_faction.empty() || options.both_ai
            || options.seat1_team || options.seat2_team || !saw_skirmish)) return std::nullopt;
    if (!options.probe_carriers.empty() && (!saw_skirmish || options.ai_report_path.empty() || options.mod_root.empty())) return std::nullopt;
    if ((options.seed || options.credits || !options.commands_path.empty() || !options.replay_check_path.empty()) && (!saw_skirmish || options.ai_report_path.empty())) return std::nullopt;
    if (!options.setup_inventory_path.empty()) {
        if (!saw_skirmish || !saw_game_root || saw_replay || saw_hash || saw_trace || saw_workers || saw_events
            || saw_snapshot || saw_census || saw_replay_out || saw_ticks || saw_tag_trace || saw_scenario || saw_combat
            || !options.ai_report_path.empty() || !options.ai_trace_path.empty() || !options.map_path.empty()
            || !options.seat1_faction.empty() || options.both_ai) return std::nullopt;
        return options;
    }
    if ((saw_combat && !saw_scenario) || (saw_tag_trace && !saw_skirmish)
        || (!options.ai_report_path.empty() && (!saw_skirmish || !saw_ticks || options.ticks == 0))
        || (!options.ai_trace_path.empty() && options.ai_report_path.empty())) {
        return std::nullopt;
    }
    if (!options.map_path.empty() && (!saw_skirmish || (options.mod_root.empty() && options.ai_report_path.empty()))) {
        return std::nullopt; // a tick-zero start on a map other than the pinned M2 map is a mod start; an AI battle takes any
    }
    if (saw_scenario) {
        // A scenario run writes a trace, and optionally its tick hashes, replay and combat log.
        if (saw_skirmish || saw_replay || saw_events || saw_snapshot || saw_census || saw_ticks
            || !options.mod_root.empty() || !saw_game_root || !saw_trace) {
            return std::nullopt;
        }
        return options;
    }
    if (saw_skirmish) {
        if ((options.skirmish == "parking" || options.skirmish == "about-face") && (!saw_census || !options.ai_report_path.empty() || saw_replay_out || saw_tag_trace))
            return std::nullopt;
        if (!options.ai_report_path.empty()) {
            if (saw_replay || saw_trace || saw_events || saw_snapshot || saw_tag_trace || !saw_game_root) return std::nullopt;
            return options;
        }
        // The skirmish start writes a census and/or a replay; it runs no ticks itself.
        if (saw_replay || saw_hash || saw_trace || saw_workers || saw_events || saw_snapshot
            || !saw_game_root || (!saw_census && !saw_replay_out && !saw_tag_trace) || (saw_ticks && !saw_replay_out)) {
            return std::nullopt;
        }
        return options;
    }
    if (saw_replay_out || saw_ticks || (!options.mod_root.empty() && !saw_game_root)) {
        return std::nullopt;
    }
    if (!saw_replay || !saw_hash || options.replay_path.empty() || options.hash_path.empty()) {
        return std::nullopt;
    }
    return options;
}

[[nodiscard]] std::filesystem::path trace_header_path(const std::string& trace_path) {
    return std::filesystem::path(trace_path).replace_extension(".json");
}

// A path resolved through the directories that exist, with ASCII case folded: two outputs
// whose names differ only in case are one file on Windows, so they are refused everywhere.
[[nodiscard]] std::filesystem::path::string_type file_key(const std::filesystem::path& path) {
    using Character = std::filesystem::path::value_type;
    std::error_code error;
    auto resolved = std::filesystem::absolute(path, error);
    if (!error) {
        auto canonical = std::filesystem::weakly_canonical(resolved, error);
        if (!error) {
            resolved = std::move(canonical);
        }
    }
    auto key = resolved.lexically_normal().native();
    std::transform(key.begin(), key.end(), key.begin(), [](const Character character) {
        return character >= Character{'A'} && character <= Character{'Z'}
                   ? static_cast<Character>(character - Character{'A'} + Character{'a'})
                   : character;
    });
    return key;
}

[[nodiscard]] bool same_file(const std::filesystem::path& left, const std::filesystem::path& right) {
    std::error_code error;
    const bool equivalent = std::filesystem::equivalent(left, right, error);
    return (!error && equivalent) || file_key(left) == file_key(right);
}

// The replay and every output (hash, event, snapshot and trace CSV, the trace's header, the
// census and the written replay) are read or written whole, so no two of them may be one file.
[[nodiscard]] bool paths_are_distinct(const Options& options) {
    std::vector<std::filesystem::path> paths;
    for (const auto* path : {&options.replay_path, &options.hash_path, &options.scenario_path}) {
        if (!path->empty()) {
            paths.emplace_back(*path);
        }
    }
    for (const auto* output : {&options.events_path, &options.snapshot_path, &options.census_path,
             &options.replay_out_path, &options.combat_path, &options.tag_trace_path, &options.ai_report_path, &options.ai_trace_path,
             &options.setup_inventory_path, &options.replay_check_path}) {
        if (!output->empty()) {
            paths.emplace_back(*output);
        }
    }
    if (!options.trace_path.empty()) {
        paths.emplace_back(options.trace_path);
        paths.push_back(trace_header_path(options.trace_path));
    }
    for (std::size_t left = 0; left < paths.size(); ++left) {
        for (std::size_t right = left + 1; right < paths.size(); ++right) {
            if (same_file(paths[left], paths[right])) {
                return false;
            }
        }
    }
    return true;
}

// docs/traces.md: a replay has no scenario, so each stable ID is labelled entity.<id>.

} // namespace sim_headless::cli
