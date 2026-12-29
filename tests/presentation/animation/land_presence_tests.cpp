#include "eawr/presentation/animation/land_presence.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

using namespace eawr::presentation::animation;

namespace {
std::size_t clip(const char* name) { return *clip_type_index(name); }
} // namespace

int main() {
    {
        // WLAN-14: the stock layout, a trailing comma and mixed case.
        std::vector<PresenceAnimation> groups;
        if (!append_presence_animations("\n\t\t\tAttention, \n\t\t\t\tEmperor_Palpatine,\n\t\t\t\tDarth_Vader,\n\t\t", groups))
            return 1;
        if (groups.size() != 1 || groups[0].clip_type != clip("ATTENTION")
            || groups[0].object_types != std::vector<std::string>{"Emperor_Palpatine", "Darth_Vader"}) return 2;
        if (presence_clip_type(groups, "darth_vader") != clip("ATTENTION")) return 3;
        // An exact type: a variant of a listed type is not listed.
        if (presence_clip_type(groups, "Darth_Vader_Expansion")) return 4;
        // A second group, a later occurrence that continues it, then a third group in the same text.
        if (!append_presence_animations("CELEBRATE, AT_AT_Walker_Death_Clone_00", groups)) return 5;
        if (!append_presence_animations("AT_AT_Walker_Death_Clone_01, Attention, Darth_Vader, Boba_Fett", groups)) return 6;
        if (groups.size() != 3 || groups[1].object_types.size() != 2) return 7;
        if (presence_clip_type(groups, "AT_AT_Walker_Death_Clone_01") != clip("CELEBRATE")) return 8;
        // The first group that lists a type decides.
        if (presence_clip_type(groups, "Darth_Vader") != clip("ATTENTION") || presence_clip_type(groups, "Boba_Fett") != clip("ATTENTION"))
            return 9;
        // A name before any group is refused and adds nothing.
        std::vector<PresenceAnimation> empty;
        if (append_presence_animations("Darth_Vader, Attention, Emperor_Palpatine", empty) || !empty.empty()) return 10;
        if (!append_presence_animations("", empty) || !empty.empty()) return 11;
    }
    {
        // WLAN-15
        if (presence_relaxation_ticks(5.0, 30) != 150) return 20;
        if (presence_relaxation_ticks(0.99, 30) != 29 || presence_relaxation_ticks(-1.0, 30) != 0) return 21;
        std::uint32_t due = 0;
        std::uint64_t first = 0;
        for (std::uint64_t tick = 1; tick <= 90; ++tick) {
            if (!presence_service_due(tick, 7)) continue;
            if (!due++) first = tick;
            else if ((tick - first) % presence_service_ticks != 0) return 22;
        }
        if (due != 3) return 23;
        // A box, not a sphere: a corner at sqrt(2) times the range is still reached.
        if (!presence_reaches({0, 0, 0}, 100, {99, 99, 0}) || !presence_reaches({0, 0, 0}, 100, {-100, 0, 0})) return 24;
        if (presence_reaches({0, 0, 0}, 100, {100.5, 0, 0}) || presence_reaches({0, 0, 0}, 100, {0, 0, 101})) return 25;
        if (presence_reaches({0, 0, 0}, 0, {0, 0, 0})) return 26;
    }
    {
        // WLAN-16: a moving or engaged unit takes no record and forgets the ones it has.
        PresenceMemory memory;
        memory.react(5, 150, true, false);
        memory.react(5, 150, false, true);
        if (!memory.records.empty()) return 30;
        memory.react(9, 150, false, false);
        memory.react(5, 150, false, false);
        if (memory.records != std::vector<PresenceRecord>{{5, 150}, {9, 150}}) return 31;
        for (int tick = 0; tick < 149; ++tick) memory.service(false, false);
        if (memory.records != std::vector<PresenceRecord>{{5, 1}, {9, 1}}) return 32;
        memory.react(9, 150, false, false); // refreshed by the source's next service
        memory.service(false, false);
        if (memory.records != std::vector<PresenceRecord>{{9, 149}}) return 33;
        memory.service(true, false);
        if (!memory.records.empty()) return 34;
        memory.react(9, 150, false, false);
        memory.service(false, true);
        if (!memory.records.empty()) return 35;
    }
    {
        // WLAN-15/16: a source serviced every 30 ticks keeps the record while in reach; out of reach it relaxes
        // 150 ticks after its last service.
        PresenceMemory memory;
        std::optional<std::uint64_t> last;
        std::uint64_t gone = 0;
        for (std::uint64_t tick = 1; tick <= 600; ++tick) {
            const bool near = tick <= 200;
            if (near && presence_service_due(tick, 3)) {
                memory.react(3, presence_relaxation_ticks(5.0, 30), false, false);
                last = tick;
            }
            memory.service(false, false);
            if (near && tick >= 30 && memory.records.empty()) return 40;
            if (!near && memory.records.empty() && !gone) gone = tick;
        }
        if (!last || gone != *last + 149) return 41;
    }
    {
        // WLAN-17: more ticks left replaces; on a tie or fewer, an allied source replaces one that is not allied.
        PresenceMemory memory;
        memory.records = {{1, 100}, {2, 120}, {3, 120}, {4, 90}};
        std::map<std::uint64_t, bool> allied{{1, false}, {2, false}, {3, false}, {4, true}};
        const auto lookup = [&](std::uint64_t id) -> std::optional<bool> {
            const auto found = allied.find(id);
            return found == allied.end() ? std::nullopt : std::optional<bool>(found->second);
        };
        if (presence_choice(memory, lookup) != 4) return 50;
        allied[4] = false;
        if (presence_choice(memory, lookup) != 2) return 51;
        allied[3] = true;
        if (presence_choice(memory, lookup) != 3) return 52;
        allied[2] = true; // the first allied of the strongest keeps it
        if (presence_choice(memory, lookup) != 2) return 53;
        allied.erase(2); // a source that no longer exists is skipped, its record kept
        if (presence_choice(memory, lookup) != 3 || memory.records.size() != 4) return 54;
        allied.clear();
        if (presence_choice(memory, lookup)) return 55;
    }
    {
        // WLAN-18: the idle clip changes only once the active one has ended.
        const auto attention = clip("ATTENTION");
        if (presence_idle_start(attention, clip_types::idle, false)) return 60;
        if (presence_idle_start(attention, clip_types::idle, true) != PresenceIdleStart{attention, 0.4F}) return 61;
        if (presence_idle_start(attention, attention, true) != PresenceIdleStart{attention, 0.0F}) return 62;
        if (presence_idle_start(clip_types::idle, attention, true) != PresenceIdleStart{clip_types::idle, 0.4F}) return 63;
        if (presence_idle_start(clip_types::idle, attention, false)) return 64;
    }
    return 0;
}
