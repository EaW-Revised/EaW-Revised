#pragma once

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace sim_headless::cli {

// One line per stage on stdout and one row in the JSON report, including the
// diagnostic that stopped the run and any script faults collected before it.
// WST-53, #10120: the script faults of a live run, story and object scripts apart, each distinct fault once with its count
// (the tick and the object are dropped from the text, so a fault that repeats across steps stays one row).
struct LiveScriptFaults {
    std::map<std::string, std::size_t> story, object;

    void add(const std::span<const eawr::core::Diagnostic> rows) {
        for (const auto& row : rows) {
            auto text = row.code + ": " + row.message;
            if (row.message.starts_with("story script ")) {
                const auto at = text.find(" at tick ");
                const auto colon = at == std::string::npos ? std::string::npos : text.find(": ", at);
                if (colon != std::string::npos) text.erase(at, colon - at);
                ++story[text];
            } else if (row.message.starts_with("object script: ")) {
                // publish_object_script_diagnostics ends a row with "(object #7 tick 2)" or
                // "(6 instances, first object #7 tick 2)": those instances are the step's count of this fault.
                std::size_t count = 1;
                const auto open = text.rfind(" (");
                if (open != std::string::npos && text.ends_with(')') && text.find(" tick ", open) != std::string::npos) {
                    const auto instances = text.find(" instances", open);
                    if (instances != std::string::npos) {
                        std::size_t value = 0;
                        for (std::size_t i = open + 2; i < instances && text[i] >= '0' && text[i] <= '9'; ++i)
                            value = value * 10 + static_cast<std::size_t>(text[i] - '0');
                        if (value) count = value;
                    }
                    text.erase(open);
                }
                object[text] += count;
            }
        }
    }
};

class InstalledCampaignReport {
public:
    explicit InstalledCampaignReport(std::ostream& output = std::cout) : output_(output) {}

    void note(const std::string& stage, const bool ok, const std::string& detail) {
        output_ << (ok ? "[ok]   " : "[FAIL] ") << stage << ": " << detail << '\n';
        rows_.push_back({stage, ok, detail});
    }
    void fact(const std::string& key, const std::string& value) { facts_.emplace_back(key, value); }

    void victory(const std::string& stage, const std::uint64_t tick,
        const std::optional<eawr::sim::galactic::VictoryState>& state) {
        using Kind = eawr::sim::galactic::VictoryKind;
        const auto kind_name = [](Kind kind) {
            switch (kind) {
            case Kind::all_planets: return "all_planets";
            case Kind::no_enemy_planets: return "no_enemy_planets";
            case Kind::credits: return "credits";
            case Kind::control_fraction: return "control_fraction";
            case Kind::homeworld_and_leader: return "homeworld_and_leader";
            case Kind::kill_leader: return "kill_leader";
            case Kind::named_planets: return "named_planets";
            case Kind::cycles: return "cycles";
            case Kind::destroy_superweapon: return "destroy_superweapon";
            case Kind::superweapon_last_planet: return "superweapon_last_planet";
            case Kind::superweapon_kill_leader: return "superweapon_kill_leader";
            case Kind::story_forced: return "story_forced";
            }
            return "unknown";
        };
        std::ostringstream json, detail;
        json << "{\"tick\":" << tick << ",\"installed\":" << (state ? "true" : "false")
             << ",\"pending\":" << (state && state->pending ? "true" : "false");
        detail << "tick " << tick << ": ";
        if (state && state->pending) {
            const auto& condition = *state->pending;
            std::string faction;
            for (const auto& row : state->context.players)
                if (row.player == condition.player) faction = row.faction;
            const bool mature = !state->waits && state->remaining <= 0;
            json << ",\"kind\":" << eawr::core::json_quote(kind_name(condition.kind))
                 << ",\"winner\":" << condition.player << ",\"faction\":" << eawr::core::json_quote(faction)
                 << ",\"remaining\":" << state->remaining << ",\"waits\":" << state->waits
                 << ",\"mature\":" << (mature ? "true" : "false");
            detail << kind_name(condition.kind) << ", winner " << condition.player << " (" << faction
                   << "), remaining " << state->remaining << ", waits " << state->waits
                   << (mature ? ", result available" : ", result held");
        } else detail << (state ? "no pending victory" : "no victory monitor");
        json << '}';
        fact(stage, json.str());
        note(stage, true, detail.str());
    }

    void live_failure(const std::optional<eawr::core::Diagnostic>& failure, const bool reached,
        const bool timed_out, const std::uint64_t requested, const std::uint64_t completed, const std::string& awaiting = {}) {
        const auto progress = "tick " + std::to_string(requested) + " (at " + std::to_string(completed) + ")";
        if (failure) note("live-run", false, "the live session failed before " + progress + ": "
            + eawr::core::format_diagnostic(*failure));
        else if (!awaiting.empty()) note("live-run", false, "the live session waits for input no headless run can give before "
            + progress + ": " + awaiting);
        else if (!reached) note("live-run", false, (timed_out ? "timed out waiting for live session "
            : "the live session ended before ") + progress);
        else note("live-run", false, "the live session reached " + progress + " without a published snapshot");
    }

    // What each owner holds, from the published world: one row per player and one line for the run's output. `planets_with_ships`
    // and `planets_with_ground` count the player's own planets only.
    void holdings(const eawr::sim::galactic::GalacticSnapshot& world) {
        namespace gc = eawr::sim::galactic;
        struct Row {
            std::size_t planets{}, stations{}, fleets{}, ships{}, landed{}, ground_structures{}, space_structures{};
            std::set<gc::PlanetId> with_ships, with_ground;
        };
        std::map<gc::PlayerId, Row> rows;
        std::map<gc::PlanetId, gc::PlayerId> owners;
        for (const auto& planet : world.planets()) {
            owners.emplace(planet.id, planet.owner);
            if (planet.owner) ++rows[planet.owner].planets;
        }
        const auto own = [&](gc::PlanetId planet, gc::PlayerId player) {
            const auto found = owners.find(planet);
            return found != owners.end() && found->second == player;
        };
        for (const auto& fleet : world.fleets()) {
            auto& row = rows[fleet.owner];
            ++row.fleets;
            row.ships += fleet.members.size();
            if (!fleet.members.empty() && own(fleet.orbit, fleet.owner)) row.with_ships.insert(fleet.orbit);
        }
        if (const auto& control = world.control())
            for (const auto& planet : control->planets) {
                if (planet.starbase.owner) ++rows[planet.starbase.owner].stations;
                for (const auto& force : planet.landed) {
                    ++rows[force.owner].landed;
                    if (own(planet.planet, force.owner)) rows[force.owner].with_ground.insert(planet.planet);
                }
            }
        if (const auto& production = world.production())
            for (const auto& planet : production->planets)
                for (const auto& object : planet.objects)
                    if (object.kind == gc::ProductionKind::structure)
                        ++(object.domain == gc::ProductionDomain::ground ? rows[object.owner].ground_structures : rows[object.owner].space_structures);
        std::ostringstream json, line;
        json << '{';
        bool first = true;
        for (const auto& [player, row] : rows) {
            json << (first ? "" : ",") << "\n      \"" << player << "\": {\"planets\": " << row.planets << ", \"stations\": " << row.stations
                 << ", \"fleets\": " << row.fleets << ", \"ships\": " << row.ships << ", \"landed\": " << row.landed
                 << ", \"ground_structures\": " << row.ground_structures << ", \"space_structures\": " << row.space_structures
                 << ", \"planets_with_ships\": " << row.with_ships.size() << ", \"planets_with_ground\": " << row.with_ground.size() << '}';
            line << (first ? "" : "; ") << "player " << player << ": " << row.planets << " planets, " << row.stations << " stations, "
                 << row.fleets << " fleets (" << row.ships << " ships), " << row.landed << " landed, " << row.ground_structures << '/'
                 << row.space_structures << " ground/space structures";
            first = false;
        }
        json << "\n    }";
        fact("live_holdings", json.str());
        note("live-holdings", true, line.str());
    }

    void story_scripts(const std::map<std::string, std::size_t>& faults) {
        script_faults("story_script_faults", "story-scripts", "sub-plot script", faults);
    }

    void object_scripts(const std::map<std::string, std::size_t>& faults) {
        script_faults("object_script_faults", "object-scripts", "object script", faults);
    }

    void script_faults(const std::string& name, const std::string& stage, const std::string& kind,
        const std::map<std::string, std::size_t>& faults) {
        std::ostringstream rows;
        rows << '[';
        std::size_t index = 0;
        for (const auto& [text, count] : faults)
            rows << (index++ ? ",\n      " : "\n      ")
                 << eawr::core::json_quote(text + " (x" + std::to_string(count) + ")");
        rows << "\n    ]";
        fact(name, rows.str());
        note(stage, true, std::to_string(faults.size()) + " distinct " + kind + " faults");
        for (const auto& [text, count] : faults) output_ << "       " << text << " (x" << count << ")\n";
    }

    [[nodiscard]] bool write(const std::string& path) const {
        std::ostringstream json;
        json << "{\n  \"stages\": [";
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            json << (i ? "," : "") << "\n    {\"stage\": " << eawr::core::json_quote(rows_[i].stage) << ", \"ok\": "
                 << (rows_[i].ok ? "true" : "false") << ", \"detail\": " << eawr::core::json_quote(rows_[i].detail) << '}';
        }
        json << "\n  ],\n  \"facts\": {";
        for (std::size_t i = 0; i < facts_.size(); ++i) {
            json << (i ? "," : "") << "\n    " << eawr::core::json_quote(facts_[i].first) << ": " << facts_[i].second;
        }
        json << "\n  }\n}\n";
        std::ofstream out(path, std::ios::binary);
        out << json.str();
        return static_cast<bool>(out);
    }

private:
    struct Row {
        std::string stage;
        bool ok;
        std::string detail;
    };
    std::ostream& output_;
    std::vector<Row> rows_;
    std::vector<std::pair<std::string, std::string>> facts_;
};

} // namespace sim_headless::cli
