#pragma once

#include "eawr/sim/commands.hpp"

#include <map>
#include <set>

namespace eawr::presentation::godot_backend {

// TL-14, TL-17, WR-37: which units' attached sounds a battle script's Hide calls have silenced. A call silences (or un-silences)
// at once, before the sim applies it. The original shows the model and un-silences the attached sound in one step at an arrival's
// show (or its cancel). The sim clears its script hide there, so a silence the script set ends once the sim's hide was seen and
// has ended; a newer Hide(true) the sim has not applied yet keeps its silence. Viewer state only: the sim never reads it.
class ScriptSoundSilence final {
public:
    // The script's Hide(hidden) call. A new Hide(true) waits for its own hide in the sim: one seen for an earlier call and ending
    // in this same frame does not end it (legacy #9056).
    void request(const sim::EntityId entity, const bool hidden) {
        silent_.insert_or_assign(entity, hidden);
        if (hidden) hidden_seen_.erase(entity);
    }
    // One frame, after its requests: `present(entity)` and `script_hidden(entity)` read the frame's snapshot.
    template <typename Present, typename ScriptHidden>
    void observe(const Present& present, const ScriptHidden& script_hidden) {
        std::erase_if(silent_, [&](const auto& entry) {
            if (!present(entry.first)) return true;
            if (script_hidden(entry.first)) {
                hidden_seen_.insert(entry.first);
                return false;
            }
            return hidden_seen_.erase(entry.first) != 0 && entry.second;
        });
        std::erase_if(hidden_seen_, [&](const sim::EntityId entity) { return !silent_.contains(entity); });
    }
    // `fallback` answers for a unit without a script call of its own (the sim's published hide).
    [[nodiscard]] bool silent(const sim::EntityId entity, const bool fallback) const {
        const auto found = silent_.find(entity);
        return found == silent_.end() ? fallback : found->second;
    }

private:
    std::map<sim::EntityId, bool> silent_;
    std::set<sim::EntityId> hidden_seen_; // the units the sim has published as script hidden since their last Hide(true)
};

} // namespace eawr::presentation::godot_backend
