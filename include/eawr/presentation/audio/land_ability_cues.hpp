#pragma once

#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <utility>

namespace eawr::presentation::audio {

// WLAB-85: the services a lifted or shaken target needs to come down, from the authored seconds.
[[nodiscard]] inline std::uint64_t land_transition_services(const double seconds) noexcept {
    constexpr double limit = 3600.0;
    return seconds > 0.0 ? static_cast<std::uint64_t>(std::ceil(std::min(seconds, limit) * sim::tactical::logical_frames_per_second)) : 0U;
}

// WLAB-85: hands each ability cue of a land battle out once, and turns the end of a hold into the slam of its target.
class LandAbilityCues final {
public:
    using Cue = sim::tactical::LandAbilityCue;
    enum class Sound : std::uint8_t { activate, succeed, refuse, contaminate, summon, lift, damage, slam };
    struct Transitions {
        std::uint64_t telekinesis{}, earthquake{};
    };

    // `play` takes the sound and its cue; a slam comes with the cue of the release. What happened before the first
    // snapshot this reader sees was heard before, or was never to be heard.
    template <class Play>
    void visit(const sim::tactical::TacticalSnapshot& snapshot, const Transitions& down, const Play& play) {
        visit(snapshot.completed_tick(), snapshot.land_cues(), snapshot.instances(), down, play);
    }

    // `cues` oldest first, `bodies` ascending by id, both of the snapshot with this completed tick.
    template <class Play>
    void visit(const std::uint64_t completed, const std::span<const Cue> cues,
        const std::span<const sim::tactical::TacticalInstance> bodies, const Transitions& down, const Play& play) {
        const auto from = std::exchange(through_, completed).value_or(completed);
        const auto lands = [&](const Cue& release) {
            return release.tick + (release.kind == sim::tactical::AbilityKind::none ? down.earthquake : down.telekinesis);
        };
        for (const auto& cue : cues) {
            if (cue.tick < from) continue;
            switch (cue.moment) {
            case Cue::Moment::activated: play(Sound::activate, cue); break;
            case Cue::Moment::succeeded: play(Sound::succeed, cue); break;
            case Cue::Moment::refused: play(Sound::refuse, cue); break;
            case Cue::Moment::contaminated: play(Sound::contaminate, cue); break;
            case Cue::Moment::summoned: play(Sound::summon, cue); break;
            case Cue::Moment::damaged: play(Sound::damage, cue); break;
            case Cue::Moment::released: falling_.insert_or_assign({cue.object, cue.kind}, cue); break;
            case Cue::Moment::lifted: {
                // Taken again on its way down: the first loop still runs, and the target does not slam.
                const auto falling = falling_.extract({cue.object, cue.kind});
                if (!falling.empty()) {
                    if (cue.tick < lands(falling.mapped())) break;
                    play(Sound::slam, falling.mapped());
                }
                play(Sound::lift, cue);
                break;
            }
            }
        }
        for (auto next = falling_.begin(); next != falling_.end();) {
            if (completed <= lands(next->second)) { ++next; continue; }
            const auto body = std::ranges::lower_bound(bodies, next->second.object, {}, &sim::tactical::TacticalInstance::entity_id);
            if (body != bodies.end() && body->entity_id == next->second.object) play(Sound::slam, next->second);
            next = falling_.erase(next);
        }
    }

private:
    std::optional<std::uint64_t> through_; // the completed tick read last
    std::map<std::pair<sim::EntityId, sim::tactical::AbilityKind>, Cue> falling_;
};

} // namespace eawr::presentation::audio
