#pragma once

// BHR-04..06: the radar blips that battle scripts keep on the battle minimap (the Add_Radar_Blip and Remove_Radar_Blip
// presentation calls), in a space or a land battle. Engine free: the minimap draws the marks answered here.

#include "eawr/platform/live_session.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/instance.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace eawr::viewer {

class ScriptRadarBlips {
public:
    struct Mark { double x{}, y{}, age{}; }; // age: seconds since it was added, for the pulse

    void advance(const double seconds) { clock_ += seconds; }

    // Applies an Add_Radar_Blip (OPC-11 words: name, x, y, z as raw fixed point, object or "-") or a Remove_Radar_Blip (the
    // name). False for any other call.
    bool take(const platform::LivePresentationCall& call) {
        const bool add = call.name == "Add_Radar_Blip";
        if (!add && call.name != "Remove_Radar_Blip") return false;
        const auto& words = call.arguments;
        if (!add) {
            if (!words.empty()) blips_.erase(words[0]);
        } else if (words.size() >= 5) {
            blips_[words[0]] = {raw(words[1]), raw(words[2]),
                words[4] == "-" ? sim::EntityId{} : sim::EntityId{std::strtoull(words[4].c_str(), nullptr, 10)}, clock_};
        }
        return true;
    }

    // Every kept blip: on its object while that is in the snapshot (rows by ascending entity id), else at its own point.
    [[nodiscard]] std::vector<Mark> marks(const std::span<const sim::tactical::TacticalInstance> instances) const {
        std::vector<Mark> result;
        result.reserve(blips_.size());
        for (const auto& [name, blip] : blips_) {
            Mark mark{blip.x, blip.y, clock_ - blip.added};
            if (blip.object != 0) {
                const auto at = std::lower_bound(instances.begin(), instances.end(), blip.object,
                    [](const sim::tactical::TacticalInstance& row, const sim::EntityId id) { return row.entity_id < id; });
                if (at != instances.end() && at->entity_id == blip.object) {
                    mark.x = units(at->fixed_transform.rows[0][3].raw());
                    mark.y = units(at->fixed_transform.rows[1][3].raw());
                }
            }
            result.push_back(mark);
        }
        return result;
    }

private:
    struct Blip { double x{}, y{}; sim::EntityId object{}; double added{}; };

    static double units(const std::int64_t value) { return static_cast<double>(value) / static_cast<double>(sim::math::Fixed::scale); }
    static double raw(const std::string& word) { return units(std::strtoll(word.c_str(), nullptr, 10)); }

    std::map<std::string, Blip> blips_;
    double clock_{};
};

} // namespace eawr::viewer
