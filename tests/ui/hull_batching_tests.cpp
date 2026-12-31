#include "eawr/presentation/hull_batching.hpp"
#include "ui_test_support.hpp"

#include <bit>
#include <cstdint>
#include <vector>
#include <string_view>

#include <algorithm>

namespace {
using namespace eawr::presentation::hull_batching;
using Change = Registry::Change;

Key key(std::uint64_t asset, float colour = -1.0F) {
    Key k;
    k.asset = asset;
    if (colour >= 0.0F) {
        k.has_colour = true;
        const auto bits = std::bit_cast<std::uint32_t>(colour);
        k.colour = {bits, bits, bits};
    }
    return k;
}
std::size_t count(const std::vector<Change>& changes, Change::Kind kind) {
    return static_cast<std::size_t>(std::count_if(changes.begin(), changes.end(), [kind](const Change& c) { return c.kind == kind; }));
}
} // namespace

int main() {
    using eawr::test::ui::expect;
    expect(enabled && launch_state(false) && !launch_state(true),
        "hull batching is on by default and the launch argument turns it off");
    expect(std::string_view(state_name(true)) == "on" && std::string_view(state_name(false)) == "off"
            && std::string_view(off_argument) == "--eawr-no-instanced-hulls",
        "the startup log names the actual state and the documented argument");
    {
        Registry registry;
        registry.observe(1, key(7), 0);
        registry.observe(2, key(7), 0);
        registry.observe(3, key(8), 0);
        expect(registry.reconcile(1).empty(), "pieces join only after they stayed eligible for join_after submits");
        const auto changes = registry.reconcile(2);
        expect(count(changes, Change::Kind::create) == 1 && count(changes, Change::Kind::join) == 2,
            "two matured identical pieces open one group; the lone key opens none");
        expect(registry.group_of(3) == 0 && registry.group_of(1) != 0 && registry.group_of(1) == registry.group_of(2),
            "same key shares a group, a different key stays single");
        expect(registry.slot_of(1) != registry.slot_of(2), "members get distinct slots");
        registry.observe(4, key(7), 2);
        expect(registry.reconcile(3).empty() && registry.group_of(4) == 0, "a late joiner waits its own hysteresis");
        const auto joined = registry.reconcile(4);
        expect(count(joined, Change::Kind::create) == 0 && count(joined, Change::Kind::join) == 1 && registry.members(registry.group_of(1)) == 3,
            "a matured piece joins the existing group without a second one");
    }
    {
        // Two types share a model and only one of them is mirrored in water: the group's layer holds for all its members.
        Registry registry;
        Key mirrored = key(7);
        mirrored.mirrored = true;
        for (std::uint64_t e = 1; e <= 4; ++e) registry.observe(e, e % 2 == 0 ? mirrored : key(7), 0);
        expect(count(registry.reconcile(2), Change::Kind::create) == 2 && registry.group_of(1) == registry.group_of(3)
                && registry.group_of(2) == registry.group_of(4) && registry.group_of(1) != registry.group_of(2),
            "mirrored and other pieces of one model never share a group");
    }
    {
        Registry registry;
        for (std::uint64_t e = 1; e <= 3; ++e) registry.observe(e, key(5), 0);
        static_cast<void>(registry.reconcile(2));
        const auto group = registry.group_of(1);
        registry.observe(1, key(5, 0.25F), 3);  // colour changed: leaves at once, swap-remove moves the last member
        const auto changes = registry.reconcile(3);
        expect(count(changes, Change::Kind::leave) == 1 && registry.group_of(1) == 0 && registry.members(group) == 2,
            "a state change leaves the group immediately");
        const auto leave = std::find_if(changes.begin(), changes.end(), [](const Change& c) { return c.kind == Change::Kind::leave; });
        expect(leave != changes.end() && leave->moved && registry.slot_of(*leave->moved) == leave->slot,
            "swap-remove reports the member moved into the freed slot");
        std::vector<std::uint32_t> slots{registry.slot_of(2), registry.slot_of(3)};
        std::sort(slots.begin(), slots.end());
        expect(slots == std::vector<std::uint32_t>{0, 1}, "slots stay dense after a leave");
    }
    {
        Registry registry;
        registry.observe(1, key(9), 0);
        registry.observe(2, key(9), 0);
        static_cast<void>(registry.reconcile(2));
        registry.observe(1, std::nullopt, 5, true);  // pose-driven exit: sticky
        static_cast<void>(registry.reconcile(5));
        registry.observe(1, key(9), 6);
        expect(registry.reconcile(8).empty() && registry.group_of(1) == 0, "a churn exit stays single for the sticky window");
        expect(registry.stats().sticky_blocks == 1, "sticky exits are counted");
        const auto later = registry.reconcile(5 + Config{}.sticky + 1);
        expect(count(later, Change::Kind::join) == 1 && registry.group_of(1) != 0, "the piece rejoins once the window passed");
    }
    {
        Registry registry;
        registry.observe(1, key(2), 0);
        registry.observe(2, key(2), 0);
        static_cast<void>(registry.reconcile(2));
        const auto group = registry.group_of(1);
        registry.forget(1);
        auto changes = registry.reconcile(3);
        expect(count(changes, Change::Kind::leave) == 1 && changes.front().forgotten && registry.members(group) == 1,
            "a retired piece leaves without restoring anything");
        registry.forget(2);
        changes = registry.reconcile(4);
        expect(count(changes, Change::Kind::drop) == 1 && registry.group_count() == 0 && registry.stats().groups_dropped == 1,
            "the last member leaving drops the group");
    }
    {
        Registry registry(Config{.join_after = 1, .min_members = 2, .sticky = 10, .max_joins = 3});
        for (std::uint64_t e = 1; e <= 8; ++e) registry.observe(e, key(4), 0);
        expect(count(registry.reconcile(1), Change::Kind::join) == 3, "joins per reconcile are capped");
        expect(count(registry.reconcile(2), Change::Kind::join) == 3 && count(registry.reconcile(3), Change::Kind::join) == 2 &&
            registry.members(registry.group_of(1)) == 8, "the remainder joins on later submits");
    }
    {
        Registry registry;
        registry.observe(1, key(3), 0);
        registry.observe(1, key(3), 1);  // unchanged key must not restart the hysteresis clock
        registry.observe(2, key(3), 0);
        expect(count(registry.reconcile(2), Change::Kind::join) == 2, "re-observing an unchanged key keeps its age");
    }
    {
        Registry registry;
        for (std::uint64_t tick = 0; tick < 10000; ++tick) {
            registry.observe(1, key(1 + tick % 2), tick);
            static_cast<void>(registry.reconcile(tick));
            expect(registry.maturing_count() <= 1, "key churn retains at most one maturing entry");
        }
        registry.forget(1);
        static_cast<void>(registry.reconcile(10001));
        expect(registry.maturing_count() == 0, "forgotten entity is pruned");
    }
    {
        // Census state: why a piece is not in a group (read-only view of the same bookkeeping).
        using State = Registry::State;
        Registry registry;
        expect(registry.state_of(1, 0) == State::absent, "an unobserved piece is absent");
        registry.observe(1, std::nullopt, 0);
        expect(registry.state_of(1, 0) == State::no_key, "an observed ineligible piece has no key");
        registry.observe(1, key(9), 0);
        expect(registry.state_of(1, 0) == State::maturing && registry.state_of(1, 1) == State::maturing,
            "an eligible piece matures for join_after submits");
        expect(registry.state_of(1, 2) == State::alone, "a matured piece with no partner is alone");
        registry.observe(2, key(9), 0);
        static_cast<void>(registry.reconcile(2));
        expect(registry.state_of(1, 2) == State::grouped && registry.state_of(2, 2) == State::grouped,
            "matured identical pieces are grouped");
        registry.observe(2, std::nullopt, 3, true);  // pose exit: sticky block
        expect(registry.state_of(2, 4) == State::no_key, "after leaving, an ineligible piece has no key");
        registry.observe(2, key(9), 4);
        expect(registry.state_of(2, 5) == State::blocked && registry.state_of(2, 3 + 90) == State::alone,
            "a piece that left by pose stays blocked for the sticky window, then is alone or joins");
    }
    {
        // Offscreen joins can grow CPU storage without invalidating a still-current compact buffer.
        const auto hidden = plan_buffer(0, 0, 0, false);
        expect(hidden.capacity == 0 && hidden.flush == Flush::nothing && !hidden.count_changed,
            "an unseen group needs no MultiMesh storage");
        const auto pair = plan_buffer(0, 0, 2, false);
        expect(pair.capacity == 2 && pair.flush == Flush::upload && pair.count_changed,
            "a visible pair uses two buffer rows");
        const auto unchanged = plan_buffer(pair.capacity, 2, 2, true);
        expect(unchanged.capacity == 2 && unchanged.flush == Flush::nothing && !unchanged.count_changed,
            "joining offscreen keeps the uploaded pair");
        const auto more = plan_buffer(pair.capacity, 2, 17, false);
        expect(more.capacity == 32 && more.flush == Flush::upload && more.count_changed,
            "a single submit grows directly to fit the newly visible group");
        const auto fewer = plan_buffer(more.capacity, 17, 1, false);
        expect(fewer.capacity == 32 && fewer.flush == Flush::upload && fewer.count_changed,
            "panning back does not shrink and reallocate storage");
    }
    {
        // What a flush sends, against a stand-in of the engine's group: a buffer that keeps its rows, and a drawn count.
        // After every flush the engine must draw exactly the members in view with their current transforms.
        expect(flush_of(0, 0, true) == Flush::nothing && flush_of(0, 0, false) == Flush::nothing, "a group that stays out of view sends nothing");
        expect(flush_of(3, 0, false) == Flush::hide && flush_of(3, 0, true) == Flush::hide, "a group that leaves the view is only told to draw nothing");
        expect(flush_of(3, 3, true) == Flush::nothing, "a group whose drawn rows did not change sends nothing");
        expect(flush_of(3, 3, false) == Flush::upload && flush_of(3, 2, false) == Flush::upload && flush_of(3, 2, true) == Flush::upload
                && flush_of(0, 3, true) == Flush::upload && flush_of(0, 3, false) == Flush::upload,
            "a moved member, another drawn set and a return into view are uploaded");
        struct Engine final { std::vector<float> rows; std::uint32_t drawn{}; } engine;
        std::vector<float> uploaded;
        std::uint32_t before = 0, uploads = 0, hides = 0, silent = 0, count_changes = 0, buffer_rows = 0;
        const auto flush = [&](const std::vector<float>& members, const std::vector<bool>& in_view) {
            std::vector<float> rows;
            for (std::size_t i = 0; i < members.size(); ++i) if (in_view[i]) rows.push_back(members[i]);
            const auto now = static_cast<std::uint32_t>(rows.size());
            const auto plan = plan_buffer(static_cast<std::uint32_t>(engine.rows.size()), before, now, rows == uploaded);
            before = now;
            if (plan.flush == Flush::upload) {
                if (plan.capacity < now) return false;
                if (plan.capacity != engine.rows.size()) engine.rows.assign(plan.capacity, 0.0F);
                std::copy(rows.begin(), rows.end(), engine.rows.begin());
                uploaded = rows;
                buffer_rows += plan.capacity;
                ++uploads;
            }
            if (plan.count_changed) { engine.drawn = now; ++count_changes; }
            if (plan.flush == Flush::nothing) ++silent;
            if (plan.flush == Flush::hide) ++hides;
            return engine.drawn == now && std::equal(rows.begin(), rows.end(), engine.rows.begin());
        };
        const std::vector<bool> all{true, true, true}, none{false, false, false}, first{true, false, false}, last{false, false, true};
        std::vector<float> members{1.0F, 2.0F, 3.0F};
        bool right = flush(members, none) && flush(members, all) && flush(members, all);
        for (int frame = 0; frame < 6; ++frame) { members[1] += 0.5F; right = right && flush(members, all); }  // an animated member
        for (int frame = 0; frame < 6; ++frame) right = right && flush(members, frame % 2 == 0 ? first : last);  // one drawn, another each frame
        for (int frame = 0; frame < 6; ++frame) right = right && flush(members, frame % 2 == 0 ? none : all);  // in and out of view
        members[0] = 9.0F;
        right = right && flush(members, last) && flush(members, none);
        members[2] = 8.0F;  // moved while out of view
        right = right && flush(members, none) && flush(members, last);
        expect(right, "the engine draws the members in view with their current transforms after every flush");
        expect(uploads == 18 && hides == 4 && silent == 3, "only frames that change the drawn rows upload");
        expect(buffer_rows == 72 && count_changes == 11, "18 four-row buffers and only 11 visible count changes");
    }
    return eawr::test::ui::failures() == 0 ? 0 : 1;
}
