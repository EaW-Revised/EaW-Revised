#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/tactical_bridge.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <map>
#include <span>
#include <string>

namespace sim_headless::cli {

// --replay-check-out: a battle run with its scripts against a headless run of its own recording, tick by tick on the world
// hash. On a difference it runs both again to the first differing tick and names what differs there; the second scripted run
// also says whether the scripted battle repeats itself, which separates a gap in the recording from a battle that is not
// deterministic.
class ReplayCheckSessions {
public:
    virtual ~ReplayCheckSessions() = default;
    [[nodiscard]] virtual eawr::core::Result<eawr::sim::tactical::TacticalSession> replay() const = 0; // of the recording
    [[nodiscard]] virtual eawr::core::Result<eawr::script::authoritative::ScriptedTacticalSession> live() const = 0;
};

struct ReplayCheckInput {
    std::span<const std::string> live_hashes; // tick 1 first
    const eawr::sim::tactical::TacticalReplay& recording;
    const ReplayCheckSessions& sessions;
    const eawr::sim::PartitionExecutor& executor;
    const std::map<eawr::sim::tactical::TypeId, std::string>& type_names;
};

struct ReplayCheckResult {
    bool equal{};
    std::string json;
};

[[nodiscard]] eawr::core::Result<ReplayCheckResult> check_replay(const ReplayCheckInput& input);

} // namespace sim_headless::cli
