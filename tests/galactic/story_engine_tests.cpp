#include <algorithm>
#include <array>
#include <tuple>
#include "../../apps/viewer/src/galactic/story_click_gate.hpp"
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "../../src/script/foc/galactic_ai_actions.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/galactic/story_order.hpp"
#include "eawr/units/unit_tables_galactic.hpp"
#include "eawr/vfs/vfs.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

// #683 part 1: the live story engine (WST-01..08, 10..28, 30, 33, 60..62) over synthetic plots, the plot
// loader over loose files, and the engine inside a GameSession (hash, checkpoint, worker equality).
namespace {
namespace st = eawr::sim::galactic::story;
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
using eawr::sim::math::Fixed;
using eawr::testing::take;
using galactic_test::expect;

Fixed sec(std::int64_t whole, std::int64_t twentieths = 0) {
    return Fixed::from_raw(whole * Fixed::scale + twentieths * (Fixed::scale / 20));
}
st::EventDef make(std::string name, std::string type, std::vector<std::string> p1 = {},
    std::vector<std::vector<std::string>> prereqs = {}) {
    st::EventDef e;
    e.name = std::move(name); e.type = std::move(type);
    e.params[0] = std::move(p1); e.prereqs = std::move(prereqs);
    return e;
}
st::EventDef trig(std::string name, std::vector<std::vector<std::string>> prereqs, std::string reward = {},
    std::vector<std::string> r1 = {}, std::vector<std::string> r2 = {}) {
    auto e = make(std::move(name), "STORY_TRIGGER", {}, std::move(prereqs));
    e.reward_type = std::move(reward); e.reward_params[0] = std::move(r1); e.reward_params[1] = std::move(r2);
    return e;
}
st::SubPlotDef sub(std::string name, st::Player owner, std::vector<st::EventDef> events, bool active = true) {
    st::SubPlotDef s;
    s.name = std::move(name); s.owner = owner; s.active = active; s.events = std::move(events);
    return s;
}
st::Engine engine(std::vector<st::SubPlotDef> subs, st::Config config = {}) {
    std::vector<st::PlotRecord> plots;
    for (const auto& s : subs) if (std::none_of(plots.begin(), plots.end(), [&](const auto& p) { return p.owner == s.owner; }))
        plots.push_back({s.owner, "plot.xml"});
    return take(st::Engine::create(config, std::move(plots), std::move(subs)));
}
std::vector<std::string> names(const std::vector<st::Triggered>& rows) {
    std::vector<std::string> out;
    for (const auto& row : rows) out.push_back(row.event);
    return out;
}
using Names = std::vector<std::string>;
st::EconomyNotice tech(std::int64_t level) {
    st::EconomyNotice n; n.kind = st::Economy::tech_level; n.value = level; return n;
}

void order_and_prerequisites() {
    // WST-06/20/21/22: AND inside a group, OR between groups, depth-first activation in the sub-plot's walk order
    // (WST-99/100). These names walk B, START, A, NEVER, C, D, E, F: START's dependants are B then A, A's are C then D.
    expect(st::event_order == st::EventOrder::table, "WST-99..101 table order");
    auto e = engine({sub("S.xml", 1, {
        make("START", "STORY_ELAPSED", {"0"}),
        trig("A", {{"START"}}, "SPAWN_HERO", {"X"}),
        trig("B", {{"START"}}, "SPAWN_HERO", {"Y"}),
        trig("C", {{"A", "B"}}, "CREDITS", {"5"}),
        trig("D", {{"NEVER"}, {"A"}}, "CREDITS", {"6"}),
        make("NEVER", "STORY_TECH_LEVEL", {"9"}),
        trig("E", {{"NEVER"}}, "CREDITS", {"7"}),
        trig("F", {}, "CREDITS", {"8"}),
    })});
    expect(e.state().subplots[0].events[7].active && !e.state().subplots[0].events[1].active, "WST-06 no prerequisite group starts active, any group starts inactive");
    take(e.service(sec(0), false));
    expect(names(e.take_triggered()) == Names{"B", "A", "C", "D"}, "WST-20/21/100 depth-first activation in walk order: B, then A and its dependants C (the AND event) and D");
    expect(e.triggered("S.xml", "START") && !e.triggered("S.xml", "E") && !e.triggered("S.xml", "F"), "events without a satisfied group or a game event wait");
    take(e.service(sec(1), false));
    expect(e.take_triggered().empty(), "WST-14 a triggered event is not evaluated again");
    expect(e.state().sequence == 4, "records are numbered in trigger order");
}

void elapsed_time() {
    auto e = engine({sub("S.xml", 1, {make("T5", "STORY_ELAPSED", {"5"}), trig("AFTER", {{"T5"}}, "CREDITS", {"1"})})});
    take(e.service(sec(0), false)); take(e.service(sec(4), false));
    expect(!e.triggered("S.xml", "T5"), "WST-30 elapsed fires only once the accumulated time reaches the parameter");
    take(e.service(sec(10), true));
    expect(!e.triggered("S.xml", "T5"), "WST-12 paused time does not accumulate");
    take(e.service(sec(10, 19), false));
    expect(!e.triggered("S.xml", "T5"), "just short of the threshold");
    take(e.service(sec(11), false));
    expect(e.triggered("S.xml", "T5") && names(e.take_triggered()) == Names{"AFTER"}, "WST-12 resumes after the pause and fires at 5 unpaused seconds");
    auto back = engine({sub("S.xml", 1, {make("T2", "STORY_ELAPSED", {"2"})})});
    take(back.service(sec(5), false)); // 5 s from a clock that started at zero already counts
    expect(back.triggered("S.xml", "T2"), "elapsed counts from activation, which here is the story start");
    auto late = engine({sub("S.xml", 1, {make("START", "STORY_ELAPSED", {"0"}), make("LATER", "STORY_ELAPSED", {"3"}, {{"START"}})})});
    take(late.service(sec(10), false));
    expect(!late.triggered("S.xml", "LATER"), "WST-21 an activated elapsed event starts its clock at activation");
    take(late.service(sec(13), false));
    expect(late.triggered("S.xml", "LATER"), "and fires three seconds later");
    auto rewind = engine({sub("S.xml", 1, {make("T4", "STORY_ELAPSED", {"4"})})});
    take(rewind.service(sec(2), false)); take(rewind.service(sec(1), false)); take(rewind.service(sec(2), false));
    expect(!rewind.triggered("S.xml", "T4"), "WST-12 backwards time resynchronises without adding");
    take(rewind.service(sec(3), false));
    expect(rewind.triggered("S.xml", "T4"), "and counts again from the new time");
}

void flags() {
    auto flagged = make("WATCH", "STORY_FLAG", {"MyFlag", "other"});
    flagged.params[1] = {"2"}; flagged.params[2] = {"GREATER_THAN_EQUAL_TO"}; flagged.reward_type = "CREDITS"; flagged.reward_params[0] = {"1"};
    auto equal = make("EQ", "STORY_FLAG", {"myflag"}); equal.params[1] = {"3"}; equal.params[2] = {"EQUAL_TO"};
    auto not_equal = make("NE", "STORY_FLAG", {"myflag"}); not_equal.params[1] = {"1"}; not_equal.params[2] = {"NOT_EQUAL_TO"};
    auto less = make("LT", "STORY_FLAG", {"myflag"}); less.params[1] = {"4"}; less.params[2] = {"LESS_THAN"};
    auto absent = make("MISSING", "STORY_FLAG", {"nosuch"}); absent.params[1] = {"0"};
    auto bare = make("GT", "STORY_FLAG", {"myflag"}); bare.params[1] = {"2"}; // no comparison: greater-than
    auto e = engine({sub("S.xml", 1, {
        make("START", "STORY_ELAPSED", {"0"}),
        trig("SET", {{"START"}}, "SET_FLAG", {"myFLAG"}, {"3"}),
        flagged, equal, not_equal, less, absent, bare,
        trig("BAD", {{"START"}}, "INCREMENT_FLAG", {"undefined"}, {"1"}),
        trig("INC", {{"SET"}}, "INCREMENT_FLAG", {"myflag"}, {"2"}),
    })});
    take(e.service(sec(0), false));
    expect(e.flag("MYFLAG") == 5 && e.flag("myflag") == 5, "WST-27 SET_FLAG then INCREMENT_FLAG on the upper-cased name");
    expect(!e.flag("undefined") && !e.diagnostics().empty(), "WST-27 incrementing an undefined flag is an error and creates nothing");
    expect(e.triggered("S.xml", "WATCH") && e.triggered("S.xml", "GT"), "flag events are polled in the same service (WST-15), unknown comparison reads greater-than");
    expect(!e.triggered("S.xml", "EQ") && !e.triggered("S.xml", "LT"), "the flag is 5 by the poll: equal-to 3 and less-than 4 are false");
    expect(!e.triggered("S.xml", "NE") && !e.triggered("S.xml", "MISSING"), "WST-27 NOT_EQUAL_TO never fires and undefined flags are skipped");
    const auto records = e.take_triggered();
    expect(!records.empty() && records[0].event == "SET" && records[0].engine_applied && records[0].reward_type == "SET_FLAG",
        "engine-run rewards are recorded as applied");
    bool credits{};
    for (const auto& row : records) if (row.event == "WATCH") credits = row.reward_type == "CREDITS" && !row.engine_applied && row.reward_params[0] == std::vector<std::string>{"1"};
    expect(credits, "other rewards are left to the owning service with their parameters");
}

void tech_levels() {
    auto up = engine({
        sub("P1.xml", 1, {make("T2", "STORY_TECH_LEVEL", {"2"}), trig("G1", {{"T2"}}, "SPAWN_HERO", {"H1"}),
            make("NEXT", "STORY_TECH_LEVEL", {"-1"}), trig("GN", {{"NEXT"}}, "SPAWN_HERO", {"HN"})}),
        sub("P2.xml", 2, {make("T2", "STORY_TECH_LEVEL", {"2"}), trig("G2", {{"T2"}}, "SPAWN_HERO", {"H2"})}),
    });
    take(up.notify(1, tech(1)));
    expect(up.take_triggered().empty(), "WST-33 below the level nothing fires; -1 only records its first value");
    take(up.notify(1, tech(1)));
    expect(up.take_triggered().empty() && !up.triggered("P1.xml", "NEXT"), "a same-level notice is not a change");
    take(up.notify(1, tech(3)));
    // P1 walks NEXT, T2, GN, G1 (WST-100).
    expect(names(up.take_triggered()) == Names{"GN", "G1"}, "WST-33 level >= parameter, and -1 fires on the first change after the first value");
    expect(!up.triggered("P2.xml", "T2"), "WST-14 a dispatch naming a player reaches only that player's sub-plots");
    take(up.notify(2, tech(2)));
    expect(names(up.take_triggered()) == Names{"G2"}, "the other player's plot answers its own tech");
    take(up.notify(std::nullopt, tech(5)));
    expect(up.take_triggered().empty(), "triggered events stay triggered");
}

void perpetual_and_branches() {
    auto src = make("SRC", "STORY_TECH_LEVEL", {"1"}); src.perpetual = true;
    auto perpetual = trig("EVERY", {{"SRC"}}, "CREDITS", {"1"}); perpetual.perpetual = true;
    auto e = engine({sub("S.xml", 1, {src, perpetual, trig("ONCE", {{"SRC"}}, "CREDITS", {"2"})})});
    take(e.notify(1, tech(1))); take(e.notify(1, tech(2)));
    // SRC's dependants are ONCE then EVERY (the sub-plot walks SRC, ONCE, EVERY; WST-100).
    expect(names(e.take_triggered()) == Names{"ONCE", "EVERY", "EVERY"}, "WST-22 a perpetual trigger fires once per activation, a plain one only once");

    auto first = trig("B1", {{"S0"}}, "CREDITS", {"1"}); first.branch = "BR";
    auto second = trig("B2", {{"B1"}}, "CREDITS", {"2"}); second.branch = "BR";
    auto other = trig("B3", {{"S0"}}, "CREDITS", {"3"}); other.branch = "br";
    auto reset = make("RESET", "STORY_TECH_LEVEL", {"1"}); reset.reward_type = "RESET_BRANCH"; reset.reward_params[0] = {"BR"};
    auto branches = engine({sub("S.xml", 1, {make("S0", "STORY_ELAPSED", {"0"}), first, second, other, reset})});
    take(branches.service(sec(0), false));
    expect(names(branches.take_triggered()) == Names{"B1", "B2", "B3"}, "branch events run once");
    take(branches.notify(1, tech(1)));
    // The members walk B2, B1: B2 waits for B1, which fires and releases B2. B3's branch differs in case (WST-105).
    expect(names(branches.take_triggered()) == Names{"RESET", "B1", "B2"}, "WST-24 RESET_BRANCH clears the branch and re-checks its prerequisites");
    expect(branches.triggered("S.xml", "B3"), "WST-105 a branch name matches exactly as written: br is another branch");

    auto disable = make("OFF", "STORY_TECH_LEVEL", {"1"}); disable.reward_type = "DISABLE_BRANCH"; disable.reward_params[0] = {"BR"}; disable.reward_params[1] = {"1"};
    auto hit = trig("HIT", {{"S0"}}, "CREDITS", {"1"}); hit.branch = "BR";
    auto lone = trig("LONE", {{"S0"}}, "CREDITS", {"1"});
    auto off_one = make("OFFONE", "STORY_TECH_LEVEL", {"1"}); off_one.reward_type = "DISABLE_STORY_EVENT"; off_one.reward_params[0] = {"lone"}; off_one.reward_params[1] = {"1"};
    auto cut = engine({sub("S.xml", 1, {make("S0", "STORY_ELAPSED", {"0"}), hit, lone, disable, off_one})});
    take(cut.notify(1, tech(1))); take(cut.service(sec(0), false));
    expect(names(cut.take_triggered()) == Names{"OFF", "OFFONE"}, "WST-24/25 disabled branch and event never trigger");

    // WST-24: nesting of resets is limited to three levels.
    std::vector<st::EventDef> chain;
    for (int i = 1; i <= 5; ++i) {
        auto link = make("E" + std::to_string(i), "STORY_TECH_LEVEL", {i == 1 ? "1" : "99"});
        link.reward_type = "RESET_BRANCH"; link.reward_params[0] = {"NOSUCH" + std::to_string(i)};
        if (i < 5) link.reward_params[1] = {"E" + std::to_string(i + 1)};
        chain.push_back(std::move(link));
    }
    auto nested = engine({sub("S.xml", 1, std::move(chain))});
    take(nested.notify(1, tech(1)));
    expect(names(nested.take_triggered()) == Names{"E1", "E2", "E3", "E4"} && !nested.triggered("S.xml", "E5"),
        "WST-24 the fourth nested reset is refused");
    expect(std::any_of(nested.diagnostics().begin(), nested.diagnostics().end(), [](const auto& d) { return d.reason.find("nesting") != std::string::npos; }),
        "the refusal is reported");
}

// WST-99: synthetic regression pins derived from the documented rule, not retail observations.
// They cover two growth boundaries and a repeated key.
// `table_order_model` then checks the implementation against a plain model written straight from the five clauses of the rule.
void table_order() {
    expect(st::name_key("123456789") == 0xCBF43926U, "WST-99 the key is the standard CRC-32 of the bytes");
    std::vector<std::uint32_t> keys;
    for (int i = 0; i < 70; ++i) keys.push_back(st::name_key((i < 10 ? "EVENT_0" : "EVENT_") + std::to_string(i)));
    const std::vector<std::size_t> seventy{0, 5, 9, 21, 7, 24, 6, 1, 63, 8, 60, 2, 50, 66, 3, 4, 23, 28, 10, 14, 44, 11, 13, 12,
        32, 15, 16, 26, 17, 18, 61, 19, 20, 53, 22, 25, 27, 55, 29, 30, 46, 31, 33, 34, 35, 39, 36, 37, 38, 59, 49, 40, 41, 62,
        42, 43, 45, 47, 48, 51, 52, 54, 56, 57, 58, 64, 65, 67, 68, 69};
    expect(st::table_walk_order(keys) == seventy, "WST-99 seventy names walk in table order across two growths");
    keys.resize(8);
    expect(st::table_walk_order(keys) == (std::vector<std::size_t>{0, 5, 7, 6, 1, 2, 3, 4}), "WST-99 eight names fill the first table");
    keys.clear();
    for (const char* name : {"ALPHA", "BRAVO", "CHARLIE", "DELTA", "ECHO", "FOXTROT", "GOLF", "HOTEL", "INDIA", "JULIET", "BRAVO", "KILO"})
        keys.push_back(st::name_key(name));
    expect(st::table_walk_order(keys) == (std::vector<std::size_t>{0, 1, 2, 4, 3, 5, 6, 7, 8, 9, 11}),
        "WST-99 a repeated key keeps its first place and adds no entry");
}

// The rule of WST-99 as a plain model: one vector in chain order, rescanned for every step. It shares no code with
// story_order.cpp, so a mismatch is a bug in one of them.
std::vector<std::size_t> table_order_model(const std::vector<std::uint32_t>& keys, std::size_t buckets = 8) {
    struct Entry { std::uint32_t key; std::size_t source; };
    const auto bucket_of = [](const std::uint32_t key, const std::size_t count) {
        const std::int64_t x = (key ^ 0xDEADBEEFU) & 0x7FFFFFFFU;
        std::int64_t spread = 16807 * (x % 127773) - 2836 * (x / 127773);
        if (spread < 0) spread += 0x7FFFFFFF;
        return static_cast<std::size_t>(spread) & (count - 1);
    };
    std::vector<Entry> chain;
    // The place a key takes among `run`, the chain positions of one bucket's entries (adjacent, ascending by key).
    // Only the entries `counted` accepts belong to the run: while regrouping, an entry not yet visited is not part of it.
    const auto place_in = [&](const std::vector<Entry>& line, const std::size_t bucket, const std::uint32_t key, const auto& counted) {
        std::size_t first = line.size(), last = line.size();
        for (std::size_t i = 0; i < line.size(); ++i)
            if (counted(line[i]) && bucket_of(line[i].key, buckets) == bucket) { if (first == line.size()) first = i; last = i; }
        if (first == line.size()) return line.size();
        for (std::size_t i = first; i <= last; ++i) if (line[i].key > key) return i;
        return last + 1;
    };
    for (std::size_t source = 0; source < keys.size(); ++source) {
        const auto key = keys[source];
        if (std::any_of(chain.begin(), chain.end(), [&](const Entry& e) { return e.key == key; })) continue;
        if (chain.size() + 1 > buckets) {
            buckets = buckets < 512 ? buckets * 8 : buckets * 2;
            // Regroup: visit the entries in the old chain order; the first of each bucket stays, later ones join its run.
            std::vector<Entry> line = chain;
            std::vector<bool> seen_bucket(buckets, false);
            std::set<std::uint32_t> visited;
            const std::vector<Entry> visiting = chain;
            for (const auto& entry : visiting) {
                const auto bucket = bucket_of(entry.key, buckets);
                const auto counted = [&](const Entry& e) { return visited.contains(e.key); };
                if (!seen_bucket[bucket]) { seen_bucket[bucket] = true; visited.insert(entry.key); continue; }
                const auto from = std::find_if(line.begin(), line.end(), [&](const Entry& e) { return e.key == entry.key; });
                line.erase(from);
                line.insert(line.begin() + static_cast<std::ptrdiff_t>(place_in(line, bucket, entry.key, counted)), entry);
                visited.insert(entry.key);
            }
            chain = std::move(line);
        }
        const auto at = place_in(chain, bucket_of(key, buckets), key, [](const Entry&) { return true; });
        chain.insert(chain.begin() + static_cast<std::ptrdiff_t>(at), Entry{key, source});
    }
    std::vector<std::size_t> order;
    for (const auto& entry : chain) order.push_back(entry.source);
    return order;
}

// WST-99 against the model: random key sequences that cross every growth (8, 64, 512, 1024, 2048 buckets), repeat keys, and
// crowd buckets; plus names. A load (WST-101) adds the saved entries in saved order, so the same sequence walks the same way.
void table_order_against_model() {
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    const auto next = [&] { state ^= state << 13U; state ^= state >> 7U; state ^= state << 17U; return static_cast<std::uint32_t>(state >> 16U); };
    for (const std::size_t count : {std::size_t{1}, std::size_t{7}, std::size_t{8}, std::size_t{9}, std::size_t{64}, std::size_t{65},
            std::size_t{300}, std::size_t{513}, std::size_t{1100}, std::size_t{2200}}) {
        std::vector<std::uint32_t> keys;
        for (std::size_t i = 0; i < count; ++i) keys.push_back(i % 11 == 10 && !keys.empty() ? keys[next() % keys.size()] : next());
        const auto order = st::table_walk_order(keys);
        expect(order == table_order_model(keys), "WST-99 the implementation follows the model for " + std::to_string(count) + " additions");
        std::vector<std::uint32_t> saved;
        for (const auto i : order) saved.push_back(keys[i]);
        std::size_t final_buckets = 8;
        while (order.size() > final_buckets) final_buckets *= final_buckets < 512 ? 8 : 2;
        const auto restored = table_order_model(saved, final_buckets);
        std::vector<std::uint32_t> restored_keys;
        for (const auto i : restored) restored_keys.push_back(saved[i]);
        expect(restored_keys == saved, "WST-101 saved chain rebuilds with retained bucket count");
    }
    std::vector<std::uint32_t> names;
    for (int i = 0; i < 700; ++i) names.push_back(st::name_key("SUB_PLOT_" + std::to_string(i % 650) + ".XML"));
    expect(st::table_walk_order(names) == table_order_model(names), "WST-99 file-name keys with repeats follow the model");
}

// WST-102..106: the graph rewards as the retail build runs them.
void graph_rewards() {
    auto set_bare = trig("SET_BARE", {{"S0"}}, "SET_FLAG", {"Bare"});
    auto set_two = trig("SET_TWO", {{"S0"}}, "SET_FLAG", {"Two"}, {"2x"});
    auto inc_bare = trig("INC_BARE", {{"SET_TWO"}}, "INCREMENT_FLAG", {"Two"});
    auto off_bare = trig("OFF_BARE", {{"S0"}}, "DISABLE_STORY_EVENT", {"KEEP"});
    auto branch_bare = trig("BRANCH_BARE", {{"S0"}}, "DISABLE_BRANCH", {"BR"});
    auto keep = make("KEEP", "STORY_TECH_LEVEL", {"1"}); keep.branch = "BR";
    auto e = engine({sub("S.xml", 1, {make("S0", "STORY_ELAPSED", {"0"}), set_bare, set_two, inc_bare, off_bare, branch_bare, keep})});
    take(e.service(sec(0), false));
    expect(!e.flag("BARE") && e.flag("TWO") == 2, "WST-102 SET_FLAG without a value sets nothing; the value reads like atoi (2x is 2)");
    take(e.notify(1, tech(1)));
    expect(e.triggered("S.xml", "KEEP"), "WST-102 a disable reward without its switch disables nothing, and INCREMENT_FLAG without a delta adds nothing");
    expect(e.flag("TWO") == 2 && e.diagnostics().size() == 4, "each incomplete reward is reported");

    // WST-103: TRIGGER_EVENT fires the named event in every sub-plot that holds it, in the story's walk order.
    auto shout = make("SHOUT", "STORY_TECH_LEVEL", {"1"}); shout.reward_type = "TRIGGER_EVENT"; shout.reward_params[0] = {"shared"};
    auto everyone = engine({
        sub("Caller.xml", 1, {shout}),
        sub("Act1.xml", 1, {trig("SHARED", {{"NEVER"}}, "CREDITS", {"1"}), make("NEVER", "STORY_TECH_LEVEL", {"9"})}),
        sub("Act2.xml", 2, {trig("SHARED", {{"NEVER"}}, "CREDITS", {"2"}), make("NEVER", "STORY_TECH_LEVEL", {"9"})}, false),
    });
    take(everyone.notify(1, tech(1)));
    const auto rows = everyone.take_triggered();
    std::vector<std::string> where;
    for (const auto& row : rows) where.push_back(row.subplot + ":" + row.event);
    expect(where == (Names{"Caller.xml:SHOUT", "Act1.xml:SHARED", "Act2.xml:SHARED"}),
        "WST-103 every sub-plot holding the event fires it, waiting or suspended, in walk order (Caller, Act1, Act2)");

    // WST-104: RESET_EVENT also resets each event of Reward_Param_List.
    auto again = make("AGAIN", "STORY_TECH_LEVEL", {"1"}); again.reward_type = "RESET_EVENT"; again.reward_list = {"ONE", "TWO"};
    auto resets = engine({sub("S.xml", 1, {make("S0", "STORY_ELAPSED", {"0"}), trig("ONE", {{"S0"}}), trig("TWO", {{"S0"}}), again})});
    take(resets.service(sec(0), false));
    take(resets.notify(1, tech(1)));
    expect(!resets.triggered("S.xml", "ONE") && !resets.triggered("S.xml", "TWO") && !resets.active("S.xml", "ONE"),
        "WST-104 the listed events are reset and wait for their prerequisites again");

    // WST-106: a prerequisite group whose names are all unknown counts as met when the event is checked; only a branch
    // reset checks such an event.
    auto orphan = trig("ORPHAN", {{"NOSUCH"}}, "CREDITS", {"1"}); orphan.branch = "LOST";
    auto check = make("CHECK", "STORY_TECH_LEVEL", {"1"}); check.reward_type = "RESET_BRANCH"; check.reward_params[0] = {"LOST"};
    auto lost = engine({sub("S.xml", 1, {orphan, check})});
    take(lost.service(sec(0), false));
    expect(!lost.triggered("S.xml", "ORPHAN"), "an event whose prerequisites never resolve waits");
    take(lost.notify(1, tech(1)));
    expect(names(lost.take_triggered()) == (Names{"CHECK", "ORPHAN"}), "WST-106 the branch reset finds its empty group met and fires it");
}

void sub_plots_and_elements() {
    auto open = trig("OPEN", {{"S0"}}, "STORY_ELEMENT", {"Act2"});
    auto act1 = sub("Act1.xml", 1, {make("S0", "STORY_ELAPSED", {"0"}), open});
    auto act2 = sub("Act2.xml", 1, {make("LATE", "STORY_ELAPSED", {"0"}), trig("GO", {{"LATE"}}, "CREDITS", {"9"})}, false);
    auto e = engine({act1, act2});
    take(e.service(sec(0), false));
    expect(names(e.take_triggered()) == Names{"OPEN", "GO"}, "WST-26 STORY_ELEMENT activates the named .xml sub-plot, which is evaluated in the same pass");
    auto closed = engine({sub("Act1.xml", 1, {make("S0", "STORY_ELAPSED", {"0"})}), act2});
    take(closed.service(sec(5), false));
    expect(closed.take_triggered().empty() && !closed.triggered("Act2.xml", "LATE"), "WST-16 a suspended sub-plot's events receive nothing");
}

st::TextNotice click(std::string name) { return {st::Text::click_gui, std::move(name), std::nullopt}; }

void click_gui() {
    // WST-37: a clicked component fires the events whose Event_Param1 list names it, case-insensitively, once.
    auto e = engine({
        sub("P1.xml", 1, {make("C1", "STORY_CLICK_GUI", {"B_Filter_Empire", "other"}), trig("G1", {{"C1"}}, "CREDITS", {"1"}),
            make("C2", "STORY_CLICK_GUI", {"b_filter_unit"}), make("GEN", "STORY_GENERIC", {"b_filter_empire"})}),
        sub("P2.xml", 2, {make("C1", "STORY_CLICK_GUI", {"b_filter_empire"})}),
    });
    for (const auto& row : e.unavailable()) expect(row.what != "STORY_CLICK_GUI", "WST-37 STORY_CLICK_GUI has an evaluator");
    take(e.notify(1, click("B_FILTER_EMPIRE")));
    expect(names(e.take_triggered()) == Names{"G1"} && e.triggered("P1.xml", "C1"), "the named component fires its event and dependants");
    expect(!e.triggered("P1.xml", "C2") && !e.triggered("P1.xml", "GEN") && !e.triggered("P2.xml", "C1"),
        "other components, other text events and other players' plots stay quiet (WST-14)");
    take(e.notify(1, click("b_filter_empire")));
    expect(e.take_triggered().empty(), "a spent one-shot event does not fire again");
    take(e.notify(2, click("b_filter_empire")));
    expect(e.triggered("P2.xml", "C1"), "the clicking player's own plot answers");
    take(e.notify(1, click("b_filter_unit")));
    expect(e.triggered("P1.xml", "C2"), "a second component in the same plot");
}

void open_corruption() {
    auto e = engine({
        sub("P1.xml", 1, {make("OPEN", "STORY_OPEN_CORRUPTION", {"PLANET_A", "PLANET_B"}),
            trig("GO", {{"OPEN"}}, "CREDITS", {"1"}), make("OTHER", "STORY_OPEN_CORRUPTION", {"PLANET_C"})}),
        sub("P2.xml", 2, {make("OPEN", "STORY_OPEN_CORRUPTION", {"PLANET_A"})}),
        sub("OFF.xml", 1, {make("OPEN", "STORY_OPEN_CORRUPTION", {"PLANET_A"})}, false)});
    take(e.notify(1, st::TextNotice{st::Text::open_corruption, "planet_a", std::nullopt}));
    expect(names(e.take_triggered()) == Names{"GO"} && e.triggered("P1.xml", "OPEN"), "dialog opening matches a planet type and triggers dependants");
    expect(!e.triggered("P1.xml", "OTHER") && !e.triggered("P2.xml", "OPEN") && !e.triggered("OFF.xml", "OPEN"),
        "dialog opening respects the planet list, owner and active subplot");
    take(e.notify(1, st::TextNotice{st::Text::open_corruption, "PLANET_A", std::nullopt}));
    expect(e.take_triggered().empty(), "one-shot open events stay spent");
    take(e.notify(2, st::TextNotice{st::Text::open_corruption, "PLANET_A", std::nullopt}));
    expect(e.triggered("P2.xml", "OPEN"), "each player's own opening reaches its plot");
}

void click_listeners() {
    // #5857: the HUD raises a click only for a component some STORY_CLICK_GUI event names. The list is definition-wide
    // (a suspended plot or a spent event still names it), upper-cased and sorted, and an Event_Param edit moves its revision.
    auto e = engine({
        sub("P1.xml", 1, {make("C1", "STORY_CLICK_GUI", {"b_zed", "Other_Name"}), make("GEN", "STORY_GENERIC", {"not_a_click"})}),
        sub("P2.xml", 2, {make("C2", "STORY_CLICK_GUI", {"b_alpha"}), make("C3", "STORY_CLICK_GUI", {"B_ZED"})}, false),
    });
    expect(e.click_listeners() == (Names{"B_ALPHA", "B_ZED", "OTHER_NAME"}), "listeners: every named component once, upper-case, sorted");
    const auto revision = e.click_listener_revision();
    take(e.notify(1, click("b_zed")));
    expect(e.click_listener_revision() == revision && e.click_listeners().size() == 3, "a click changes neither the list nor its revision");
    st::PlotCommand edit; edit.op = st::PlotCommand::Op::event_param; edit.subplot = "P1.xml"; edit.event = "c1"; edit.index = 0; edit.values = {"b_new"};
    take(e.apply(edit));
    expect(e.click_listener_revision() != revision && e.click_listeners() == (Names{"B_ALPHA", "B_NEW", "B_ZED"}), "an Event_Param1 edit moves the revision and the list");
    auto none = engine({sub("P.xml", 1, {make("GEN", "STORY_GENERIC", {"x"})})});
    expect(none.click_listeners().empty(), "a story without click events listens to nothing");
}

void click_command_codec() {
    // WST-37: the click command's bytes are a length byte and the printable-ASCII name; anything else is malformed.
    const gc::CommandPayload command = gc::GuiClick{"b_Filter_Empire"};
    expect(gc::layer_of(command) == gc::CommandLayer::session && gc::opcode_of(command) == gc::session_opcodes::gui_click,
        "GuiClick is a session command");
    const auto bytes = gc::encode_payload(command);
    expect(bytes.size() == 16 && bytes[0] == 15, "one length byte and the name");
    expect(gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::gui_click, bytes) == std::optional(command), "round trip");
    const auto encode = [](std::string name) { return gc::encode_payload(gc::GuiClick{std::move(name)}); };
    expect(encode("").empty() && encode(std::string(gc::max_gui_component_name + 1, 'a')).empty(), "encode rejects empty and oversized names");
    expect(encode("a b").empty() && encode(std::string(1, '\x7f')).empty() && encode(std::string(1, '\x80')).empty(),
        "encode rejects spaces and non-printable names");
    const auto decode = [](std::vector<std::uint8_t> raw) { return gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::gui_click, raw); };
    expect(!decode({}) && !decode({0}), "empty names are malformed");
    expect(!decode({3, 'a', 'b'}) && !decode({1, 'a', 'b'}), "a length that differs from the body is malformed");
    expect(!decode({3, 'a', ' ', 'b'}) && !decode({2, 'a', 0x7F}) && !decode({2, 'a', 0x80}), "spaces and non-ASCII bytes are malformed");
    std::vector<std::uint8_t> long_name{static_cast<std::uint8_t>(gc::max_gui_component_name + 1)};
    long_name.insert(long_name.end(), gc::max_gui_component_name + 1, 'a');
    expect(!decode(long_name), "a name longer than the limit is malformed");
}

// WST-56/26 (#5495): Lua Activate / Suspend / Reset and the event edits, as plain ordered commands.
void lua_plot_commands() {
    using Op = st::PlotCommand::Op;
    const auto command = [](Op op, std::string event = {}, std::uint32_t index = 0, std::vector<std::string> values = {}) {
        st::PlotCommand c; c.op = op; c.subplot = "Intervention.xml"; c.event = std::move(event); c.index = index; c.values = std::move(values);
        return c;
    };
    const auto build = [] {
        return engine({sub("Intervention.xml", 1, {make("START", "STORY_ELAPSED", {"0"}), trig("PAY", {{"START"}}, "CREDITS", {"1"})}, false)});
    };
    auto e = build();
    const auto pristine = e.digest();
    take(e.service(sec(5), false));
    expect(e.take_triggered().empty(), "a suspended intervention plot does nothing");
    take(e.apply(command(Op::event_param, "start", 0, {"2"})));
    take(e.apply(command(Op::reward_param, "pay", 0, {"750"})));
    take(e.apply(command(Op::add_dialog_text, "pay", 0, {"text:TEXT_X", "int:3"})));
    expect(e.digest() != pristine, "an edited plot changes the digest");
    take(e.apply(command(Op::activate)));
    expect(e.has_subplot("Intervention.xml") && e.has_event("Intervention.xml", "Pay") && !e.has_event("Intervention.xml", "NOPE"), "lookups");
    take(e.service(sec(6), false)); take(e.service(sec(8), false));
    auto rows = e.take_triggered();
    expect(names(rows) == Names{"PAY"} && rows[0].reward_params[0] == std::vector<std::string>{"750"}
        && rows[0].dialog_text == std::vector<std::string>{"text:TEXT_X", "int:3"}, "the edited reward and dialog text are used");
    // WST-68: the lines stay live after the event has fired: a goal shows what the script wrote last.
    const auto lines_revision = e.extra_text_revision();
    take(e.apply(command(Op::clear_dialog_text, "pay")));
    expect(e.extra_texts().empty(), "cleared lines are gone");
    take(e.apply(command(Op::add_dialog_text, "pay", 0, {"line:TEXT_Y", "int:4"})));
    expect(e.extra_texts() == std::vector<st::ExtraText>{{"Intervention.xml", "PAY", {"line:TEXT_Y", "int:4"}}}
        && e.extra_text_revision() == lines_revision + 2, "a script's later lines replace them although the event fired before");
    // Checkpoint: the state with edits restores into a fresh engine to the same digest and behaviour.
    const auto saved = e.state();
    auto again = build();
    take(again.restore(saved));
    expect(again.digest() == e.digest() && again.state().edits == saved.edits && again.extra_texts() == e.extra_texts(), "edits round-trip through the saved state");
    take(again.apply(command(Op::reset)));
    take(again.apply(command(Op::suspend)));
    expect(!again.active("Intervention.xml", "PAY") && again.state().subplots[0].active == false, "suspend");
    // Restoring an unedited state removes the edits from a used engine.
    auto clean = build();
    take(e.restore(clean.state()));
    expect(e.digest() == pristine && e.state().edits.empty(), "restoring an unedited state reverts the edits; the digest equals the old bytes");
    take(e.apply(command(Op::activate)));
    take(e.service(sec(0), false)); take(e.service(sec(2), false));
    auto reverted = e.take_triggered();
    expect(names(reverted) == Names{"PAY"} && reverted[0].reward_type == "CREDITS" && reverted[0].reward_params[0] == std::vector<std::string>{"1"}
        && reverted[0].dialog_text.empty(), "a reverted event fires its original reward (CREDITS 1) after the restore");
    // A restore that fails half way leaves the definitions and the state untouched (transactional).
    auto guarded = build();
    take(guarded.apply(command(Op::reward_param, "pay", 0, {"750"})));
    const auto edited_digest = guarded.digest();
    auto broken = build().state();
    st::EventEdit ghost; ghost.subplot = "Intervention.xml"; ghost.event = "GHOST";
    broken.edits.push_back(ghost);
    expect(!guarded.restore(broken), "a saved edit naming an event that is not loaded is refused");
    expect(guarded.digest() == edited_digest && guarded.state().edits.size() == 1, "a refused restore leaves the state as it was");
    take(guarded.apply(command(Op::activate)));
    take(guarded.service(sec(0), false)); take(guarded.service(sec(2), false));
    auto kept = guarded.take_triggered();
    expect(names(kept) == Names{"PAY"} && kept[0].reward_params[0] == std::vector<std::string>{"750"}, "a refused restore keeps the earlier edits live");
    expect(!e.apply(command(Op::event_param, "start", 7, {"1"})) && !e.apply(command(Op::reward_param, "nope", 0, {"1"})),
        "an index outside the slots and an unknown event are refused");
    st::PlotCommand unknown = command(Op::reset); unknown.subplot = "Missing.xml";
    expect(!e.apply(unknown), "an unknown sub-plot is refused");
}

void land_battle_seam() {
    // Tactical and land events and rewards are parsed but refused until land battles exist.
    expect(st::land_battle_refusal == "not available until land battles", "the refusal text");
    expect(st::known_event_type("STORY_LAND_TACTICAL") && !st::known_event_type("STORY_POLITICAL_CONTROL")
        && !st::known_event_type("STORY_BASE_DESTROYED") && !st::known_event_type("Story_Trigger"), "WST-04/08 name table is exact and omits the dropped names");
    auto link = make("LINK", "STORY_TECH_LEVEL", {"1"}); link.reward_type = "LINK_TACTICAL"; link.reward_params[0] = {"Naboo"};
    auto map = make("MAP", "STORY_TECH_LEVEL", {"1"}); map.reward_type = "SET_TACTICAL_MAP"; map.reward_params[0] = {"Naboo"};
    auto e = engine({sub("S.xml", 1, {make("LAND", "STORY_LAND_TACTICAL", {"x.xml"}), make("ENTER", "STORY_ZOOM_INTO_PLANET", {"Naboo"}), link,
        map, make("MYSTERY", "STORY_TRIGGER")})});
    int refusals{}, pending{};
    for (const auto& row : e.unavailable()) {
        if (row.reason == st::land_battle_refusal) ++refusals; else if (row.reason.find("no evaluator") != std::string::npos) ++pending;
    }
    expect(refusals == 2 && pending == 1, "the land event and the SET_TACTICAL_MAP reward are refused, STORY_ZOOM_INTO_PLANET waits for its evaluator");
    take(e.notify(1, tech(1)));
    const auto records = e.take_triggered();
    const auto record_of = [&](std::string_view type) {
        return std::find_if(records.begin(), records.end(), [&](const auto& row) { return row.reward_type == type; });
    };
    expect(records.size() == 2 && record_of("LINK_TACTICAL") != records.end() && record_of("LINK_TACTICAL")->refusal.empty()
            && record_of("SET_TACTICAL_MAP") != records.end() && record_of("SET_TACTICAL_MAP")->refusal == st::land_battle_refusal,
        "WST-44/116: a triggered LINK_TACTICAL goes to the session; SET_TACTICAL_MAP carries the refusal");
    st::TacticalNotice tactical; tactical.kind = st::Tactical::land_started;
    take(e.notify(1, tactical));
    expect(!e.triggered("S.xml", "LAND"), "land events never fire");
}

void cycles_and_tactical_triggers() {
    // A TRIGGER_EVENT cycle in mod data stops at the recursion limit with a named refusal, never at a stack overflow.
    auto self = make("SELF", "STORY_TECH_LEVEL", {"1"}); self.reward_type = "TRIGGER_EVENT"; self.reward_params[0] = {"self"};
    auto ping = make("PING", "STORY_TECH_LEVEL", {"1"}); ping.reward_type = "TRIGGER_EVENT"; ping.reward_params[0] = {"pong"};
    auto pong = make("PONG", "STORY_TECH_LEVEL", {"99"}); pong.reward_type = "TRIGGER_EVENT"; pong.reward_params[0] = {"ping"};
    auto loop = engine({sub("S.xml", 1, {self, ping, pong})});
    take(loop.notify(1, tech(1)));
    const auto records = loop.take_triggered();
    expect(!records.empty() && records.size() < 600, "the cycle's records are bounded");
    expect(std::count_if(loop.diagnostics().begin(), loop.diagnostics().end(), [](const auto& d) { return d.reason.find("recursion limit") != std::string::npos; }) >= 2,
        "each cycle stops at the recursion limit with a named refusal");
    // TRIGGER_EVENT and branch resets cannot reach a tactical event either (WST-35 events never fire here).
    auto go = make("GO", "STORY_TECH_LEVEL", {"1"}); go.reward_type = "TRIGGER_EVENT"; go.reward_params[0] = {"land"};
    auto land = make("LAND", "STORY_LAND_TACTICAL", {"x.xml"}); land.reward_type = "CREDITS"; land.reward_params[0] = {"5"};
    land.branch = "BR";
    auto reset = make("RESET", "STORY_TECH_LEVEL", {"1"}); reset.reward_type = "RESET_BRANCH"; reset.reward_params[0] = {"BR"}; reset.reward_params[1] = {"land"};
    auto tactical = engine({sub("S.xml", 1, {go, land, reset})});
    take(tactical.notify(1, tech(1)));
    expect(names(tactical.take_triggered()) == Names{"GO", "RESET"} && !tactical.triggered("S.xml", "LAND"),
        "a tactical event named by TRIGGER_EVENT or RESET_BRANCH never fires and queues no reward");
    expect(std::any_of(tactical.diagnostics().begin(), tactical.diagnostics().end(), [](const auto& d) { return d.reason == st::land_battle_refusal; }),
        "and is reported with the land-battle refusal");
}

void digest_covers_clocks() {
    const auto plots = [] { return std::vector<st::SubPlotDef>{sub("S.xml", 1, {make("T9", "STORY_ELAPSED", {"9"})})}; };
    auto a = engine(plots()), b = engine(plots()), c = engine(plots());
    take(a.service(sec(2), false)); take(b.service(sec(2), false)); take(c.service(sec(3), false));
    expect(a.digest() == b.digest(), "equal clocks, equal digests");
    expect(a.digest() != c.digest(), "diverging event clocks change the digest (desync detection)");
}

void multiplayer_gate() {
    auto mp = trig("MP", {}, "CREDITS", {"1"}); mp.multiplayer = true;
    mp.type = "STORY_ELAPSED"; mp.params[0] = {"0"};
    auto plain = make("PLAIN", "STORY_ELAPSED", {"0"});
    auto solo = engine({sub("S.xml", 1, {mp, plain})});
    take(solo.service(sec(0), false));
    expect(solo.triggered("S.xml", "MP") && solo.triggered("S.xml", "PLAIN"), "WST-14 solo games evaluate every event");
    st::Config online; online.solo = false;
    auto lan = engine({sub("S.xml", 1, {mp, plain})}, online);
    take(lan.service(sec(0), false));
    expect(lan.triggered("S.xml", "MP") && !lan.triggered("S.xml", "PLAIN"), "outside solo and skirmish only Multiplayer events are evaluated");
}

// WST-D1: with the opt-in on, untagged events run in a multiplayer game too; the flagged ones are unaffected.
void multiplayer_untagged_events() {
    auto mp = make("MP", "STORY_ELAPSED", {"0"}); mp.multiplayer = true;
    auto plain = make("PLAIN", "STORY_ELAPSED", {"0"});
    st::Config online; online.solo = false; online.untagged_events_fire = true;
    auto lan = engine({sub("S.xml", 1, {mp, plain})}, online);
    take(lan.service(sec(0), false));
    expect(lan.triggered("S.xml", "MP") && lan.triggered("S.xml", "PLAIN"), "WST-D1 the opt-in evaluates untagged events as well");
    st::Config off; off.solo = false;
    auto original = engine({sub("S.xml", 1, {plain})}, off);
    take(original.service(sec(0), false));
    expect(!original.triggered("S.xml", "PLAIN"), "WST-D1 without it an untagged event stays out of a multiplayer game");
}

// #4588 probe (test only): the same level raise in a solo and in a multiplayer-flavour setup. The
// available-hero set differs exactly by the hero-unlock events that lack the Multiplayer flag
// (WST-14); an event authored with the flag fires identically in both flavours.
std::vector<std::string> hero_unlocks_after_raise(bool solo, std::int64_t level) {
    const auto flagged = [](st::EventDef e) { e.multiplayer = true; return e; };
    st::Config config; config.solo = solo;
    auto e = engine({sub("P.xml", 1, {
        flagged(make("MP_T2", "STORY_TECH_LEVEL", {"2"})), flagged(trig("MP_G2", {{"MP_T2"}}, "SPAWN_HERO", {"HERO_FLAGGED"})),
        make("DATA_T3", "STORY_TECH_LEVEL", {"3"}), trig("DATA_G3", {{"DATA_T3"}}, "SPAWN_HERO", {"HERO_UNFLAGGED"}),
        flagged(make("HALF_T2", "STORY_TECH_LEVEL", {"2"})), trig("HALF_G2", {{"HALF_T2"}}, "SPAWN_HERO", {"HERO_HALF"})})}, config);
    take(e.notify(1, tech(1)));
    take(e.notify(1, tech(level)));
    return names(e.take_triggered());
}
void hero_unlock_flavour_probe() {
    const Names sp3{"MP_G2", "DATA_G3", "HALF_G2"};
    const auto solo = hero_unlocks_after_raise(true, 3), online = hero_unlocks_after_raise(false, 3);
    expect(solo.size() == 3 && std::is_permutation(solo.begin(), solo.end(), sp3.begin()), "solo flavour fires every hero unlock at level 3");
    // A trigger reached by activation fires without its own eligibility test (activate -> trigger), so only the
    // tech event's own Multiplayer flag decides whether the hero unlock is reachable.
    expect(online.size() == 2 && std::is_permutation(online.begin(), online.end(), Names{"MP_G2", "HALF_G2"}.begin()),
        "multiplayer flavour fires every hero unlock whose STORY_TECH_LEVEL event carries the Multiplayer flag");
    Names missing;
    for (const auto& n : solo) if (std::find(online.begin(), online.end(), n) == online.end()) missing.push_back(n);
    std::sort(missing.begin(), missing.end());
    expect(missing == Names{"DATA_G3"}, "the only missing hero comes from a tech event without a Multiplayer flag: a data property, not an engine skip");
    const auto sp2 = hero_unlocks_after_raise(true, 2), mp2 = hero_unlocks_after_raise(false, 2);
    expect(mp2.size() == 2 && sp2.size() == 2, "a raise to level 2 behaves the same way");
}

void construction_refusals() {
    auto bad = st::Engine::create({}, {}, {sub("S.xml", 1, {make("A", "STORY_TRIGGER"), make("A", "STORY_TRIGGER")})});
    expect(!bad, "duplicate event names are refused (the loader replaces them first)");
    auto lower = st::Engine::create({}, {}, {sub("S.xml", 1, {make("lower", "STORY_TRIGGER")})});
    expect(!lower, "event names must be upper-case");
    auto skipped = engine({sub("S.xml", 1, {make("A", "STORY_ELAPSED", {"0"}), trig("B", {{"A", "GHOST"}}, "CREDITS", {"1"})})});
    expect(!skipped.diagnostics().empty(), "WST-06 an unknown prerequisite name is reported and skipped");
    take(skipped.service(sec(0), false));
    expect(skipped.triggered("S.xml", "B"), "the remaining prerequisites still decide");
}

std::vector<st::SubPlotDef> save_plots() {
    auto src = make("SRC", "STORY_TECH_LEVEL", {"1"}); src.perpetual = true;
    return {sub("S.xml", 1, {make("START", "STORY_ELAPSED", {"0"}), make("LATE", "STORY_ELAPSED", {"4"}),
        trig("SET", {{"START"}}, "SET_FLAG", {"seen"}, {"7"}), src, trig("EVERY", {{"SRC"}}, "CREDITS", {"1"}),
        trig("AFTER", {{"LATE"}}, "CREDITS", {"2"})})};
}
void save_and_restore() {
    // WST-101: dispatch after restoring a saved state retains the order of the uninterrupted engine.
    std::vector<st::EventDef> ordered;
    for (int i = 0; i < 70; ++i) {
        auto event = make("EVENT_" + std::to_string(i), "STORY_TECH_LEVEL", {"1"});
        event.reward_type = "CREDITS"; event.reward_params[0] = {"1"};
        ordered.push_back(std::move(event));
    }
    auto control = engine({sub("ORDER.xml", 1, ordered)});
    auto restored_order = engine({sub("ORDER.xml", 1, ordered)});
    take(restored_order.restore(control.state()));
    take(control.notify(1, tech(1))); take(restored_order.notify(1, tech(1)));
    const auto control_order = names(control.take_triggered());
    expect(control_order.size() == 70 && names(restored_order.take_triggered()) == control_order,
        "WST-101 dispatch order survives restore");
    // Two distinct names with the same CRC exercise the engine's collision fallback.
    constexpr auto first = "COLLISION_7267266542751959127";
    constexpr auto second = "COLLISION_16820367325782569441";
    expect(st::name_key(first) == st::name_key(second), "collision fixture has equal keys");
    auto collision_first = make(first, "STORY_TECH_LEVEL", {"1"});
    auto collision_second = make(second, "STORY_TECH_LEVEL", {"1"});
    collision_first.reward_type = collision_second.reward_type = "CREDITS";
    collision_first.reward_params[0] = collision_second.reward_params[0] = {"1"};
    auto collided = engine({sub("COLLIDE.xml", 1, {collision_first, collision_second})});
    take(collided.notify(1, tech(1)));
    expect(names(collided.take_triggered()) == Names{first, second}, "both colliding events dispatch in fallback order");
    // WST-60..62: the triggered state and the flag table round trip; definitions come from data.
    auto a = engine(save_plots());
    take(a.service(sec(0), false)); take(a.service(sec(2), false)); take(a.notify(1, tech(1)));
    static_cast<void>(a.take_triggered());
    auto b = engine(save_plots());
    take(b.restore(a.state()));
    expect(a.digest() == b.digest() && a.digest().size() == 64, "the restored engine has the same state digest");
    for (const std::int64_t whole : {3, 4, 5}) {
        take(a.service(sec(whole), false)); take(b.service(sec(whole), false));
        take(a.notify(1, tech(2))); take(b.notify(1, tech(2)));
    }
    expect(names(a.take_triggered()) == names(b.take_triggered()) && a.digest() == b.digest(), "both continue identically");
    expect(b.triggered("S.xml", "AFTER") && b.flag("seen") == 7, "triggered events and flags survive");
    auto other = engine({sub("S.xml", 1, {make("START", "STORY_ELAPSED", {"0"})})});
    expect(!other.restore(a.state()), "a save of other plots is refused");
    auto renamed = a.state(); renamed.subplots[0].events[0].name = "OTHER";
    auto c = engine(save_plots());
    expect(!c.restore(renamed), "a renamed event is refused by name (WST-61)");
}

// ---- the plot loader over loose files -------------------------------------------------------------

void write(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
}
void loader(const std::filesystem::path& root) {
    namespace cpn = eawr::campaign;
    const auto data = root / "loose";
    std::filesystem::remove_all(root);
    write(data / "xml" / "plots.xml", R"(<?xml version="1.0" ?>
<Story_Mode_Plots>
  <Lua_Script> Act_One </Lua_Script>
  <Active_Plot>sub_one.xml</Active_Plot>
  <Suspended_Plot>sub_two.xml</Suspended_Plot>
  <Lua_Script>Act_Three</Lua_Script>
  <Active_Plot></Active_Plot>
  <Active_Plot>sub_missing.xml</Active_Plot>
  <Active_Plot>sub_three.xml</Active_Plot>
  <Strange_Key>x</Strange_Key>
</Story_Mode_Plots>)");
    write(data / "xml" / "sub_one.xml", R"(<?xml version="1.0" ?>
<Story>
  <Event Name="Start_It">
    <Event_Type>STORY_ELAPSED</Event_Type>
    <Event_Param1> 1.5 </Event_Param1>
  </Event>
  <Event Name="Give">
    <Reward_Param2>Hoth, Dantooine
       Bespin</Reward_Param2>
    <Reward_Type>SPAWN_HERO</Reward_Type>
    <Event_Type>STORY_TRIGGER</Event_Type>
    <Reward_Param1>Han_Solo_Team</Reward_Param1>
    <Prereq>Start_It</Prereq>
    <Prereq>a, b</Prereq>
    <Branch>Br</Branch>
    <Perpetual>Yes</Perpetual>
    <Multiplayer>False</Multiplayer>
    <Story_Dialog>Dialog_X</Story_Dialog>
    <Story_Chapter>3</Story_Chapter>
    <Story_Tag>old_tag</Story_Tag>
    <Story_Incoming>new_tag</Story_Incoming>
    <Story_Dialog_Popup>0</Story_Dialog_Popup>
    <Inactive_Delay>12</Inactive_Delay>
    <Timeout>TBD</Timeout>
  </Event>
  <Event Name="Bogus"><Event_Type>STORY_NO_SUCH_TYPE</Event_Type></Event>
  <Event Name="Other"><Event_Type>Story_Elapsed</Event_Type></Event>
  <Event Name="start_it"><Event_Type>STORY_TECH_LEVEL</Event_Type><Event_Param1>2</Event_Param1></Event>
</Story>)");
    write(data / "xml" / "sub_two.xml", "<Story><Event Name=\"Only\"><Event_Type>STORY_TRIGGER</Event_Type></Event></Story>");
    write(data / "xml" / "sub_three.xml", "<Story><Event Name=\"Third\"><Event_Type>STORY_ELAPSED</Event_Type>"
        "<Event_Param1>0</Event_Param1><Story_Dialog>Incoming_Dialog</Story_Dialog><Story_Incoming>incoming_only</Story_Incoming></Event></Story>");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-test"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    cpn::StoryPlots plots;
    take(cpn::load_story_plot(files, 7, "plots.xml", plots));
    expect(plots.plots.size() == 1 && plots.plots[0].owner == 7 && plots.plots[0].file == "plots.xml", "WST-01 the plot is recorded for its owning player");
    expect(plots.subplots.size() == 3, "WST-02 the missing sub-plot is skipped, the empty entry loads nothing");
    expect(plots.subplots[0].name == "sub_one.xml" && plots.subplots[0].active && plots.subplots[0].script == "Act_One",
        "WST-02/03 Active_Plot with the preceding script (trimmed)");
    expect(plots.subplots[1].name == "sub_two.xml" && !plots.subplots[1].active && plots.subplots[1].script.empty(),
        "WST-02 Suspended_Plot loads inactive; the script was consumed by the previous entry");
    expect(plots.subplots[2].name == "sub_three.xml" && plots.subplots[2].script.empty() && plots.subplots[2].owner == 7,
        "WST-02 a script before an empty entry is cleared by that entry");
    const auto& one = plots.subplots[0].events;
    expect(one.size() == 2, "unknown and mis-cased event types are dropped (WST-04/08), a repeated name replaces the earlier one");
    expect(one[0].name == "START_IT" && one[0].type == "STORY_TECH_LEVEL" && one[0].params[0] == std::vector<std::string>{"2"},
        "WST-04 names are upper-cased and the later duplicate replaces the earlier in its slot");
    const auto& give = one[1];
    expect(give.name == "GIVE" && give.type == "STORY_TRIGGER" && give.reward_type == "SPAWN_HERO", "WST-05 child order does not matter");
    expect(give.reward_params[1] == (std::vector<std::string>{"Hoth", "Dantooine", "Bespin"}) && give.reward_params[0].front() == "Han_Solo_Team",
        "WST-05 token lists split on spaces, commas and line breaks");
    expect(give.prereqs == (std::vector<std::vector<std::string>>{{"START_IT"}, {"A", "B"}}), "WST-06 each Prereq is one group of upper-cased names");
    expect(give.branch == "BR" && give.perpetual && !give.multiplayer && give.dialog == "Dialog_X" && give.chapter == 3
        && give.tag == "new_tag" && give.authored_tag_present == true && !give.popup && give.sound && give.inactive_delay == sec(12) && give.timeout == Fixed{},
        "WST-05/70 flags, dialog fields, Story_Incoming over Story_Tag, TBD ignored, defaults");
    const auto& incoming = plots.subplots[2].events.front();
    expect(incoming.tag == "incoming_only" && incoming.authored_tag_present == false, "WST-58/70 incoming is separate from authored tag presence");
    auto incoming_engine = engine({sub("incoming.xml", 7, {incoming})});
    take(incoming_engine.service(sec(0), false));
    const auto incoming_rows = incoming_engine.take_triggered();
    expect(incoming_rows.size() == 1 && incoming_rows.front().tag == "incoming_only" && incoming_rows.front().remove_after_viewed,
        "WST-58 the loader and engine retain removal-after-viewing for incoming-only dialogs");
    expect(std::any_of(plots.notes.begin(), plots.notes.end(), [](const auto& n) { return n.find("OTHER") != std::string::npos; })
        && plots.notes.size() >= 5, "dropped and skipped entries are reported");

    cpn::StoryPlots none;
    take(cpn::load_story_plot(files, 1, "  ", none));
    take(cpn::load_story_plot(files, 1, "absent.xml", none));
    expect(none.plots.empty() && none.subplots.empty(), "WST-01 an empty or missing plot name loads nothing and succeeds");
    expect(take(st::Engine::create({}, plots.plots, plots.subplots)).diagnostics().size() == 2, "loaded plots build an engine; the two unknown prerequisites are reported");

    // #10174: an event the engine never fires leaves one load note; an unknown reward on a running event leaves none.
    write(data / "xml" / "never.xml", "<Story><Event Name=\"Hoard\"><Event_Type>STORY_ZOOM_INTO_PLANET</Event_Type>"
        "<Reward_Type>NO_SUCH_REWARD</Reward_Type></Event>"
        "<Event Name=\"Ground\"><Event_Type>STORY_LAND_TACTICAL</Event_Type></Event>"
        "<Event Name=\"Runs\"><Event_Type>STORY_ELAPSED</Event_Type><Reward_Type>NO_SUCH_REWARD</Reward_Type></Event></Story>");
    write(data / "xml" / "never-plots.xml", "<Story_Mode_Plots><Active_Plot>never.xml</Active_Plot></Story_Mode_Plots>");
    const auto remounted = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    cpn::StoryPlots never;
    take(cpn::load_story_plot(remounted, 1, "never-plots.xml", never));
    const auto never_engine = take(st::Engine::create({}, never.plots, never.subplots));
    const auto notes = cpn::story_load_notes(remounted, never_engine.unavailable());
    expect(notes.size() == 2 && notes[0].object == "HOARD" && notes[0].authored_value == "STORY_ZOOM_INTO_PLANET"
        && notes[1].object == "GROUND" && notes[1].authored_value == "STORY_LAND_TACTICAL",
        "one note per event that never fires, in table order");
    for (const auto& note : notes)
        expect(note.code == "EAWR-LOAD-1500" && note.file == "Data/XML/never.xml" && note.tag == "Event_Type"
            && note.layer.mod_id == "story-test" && note.action == eawr::core::LoadAction::skipped_object
            && note.message.find("never.xml") != std::string::npos, "the note names the plot, the event, its type and layer");
    std::vector<st::Refusal> repeated(never_engine.unavailable().begin(), never_engine.unavailable().end());
    repeated.insert(repeated.end(), never_engine.unavailable().begin(), never_engine.unavailable().end());
    expect(cpn::story_load_notes(remounted, repeated).size() == 2, "a repeated row adds no second note");
}

void campaign_story_routes(const std::filesystem::path& root) {
    namespace cpn = eawr::campaign;
    namespace dg = eawr::data::galactic;
    const auto directory = root / "campaign-routes";
    for (const auto* name : {"good.xml", "evil.xml", "corrupt.xml", "repeat.xml"})
        write(directory / "xml" / name, "<Story_Mode_Plots/>");
    write(directory / "xml" / "fourth.xml", "<Story_Mode_Plots><Active_Plot>fourth-sub.xml</Active_Plot></Story_Mode_Plots>");
    write(directory / "xml" / "fourth-sub.xml", "<Story><Event Name=\"Ready\"><Event_Type>STORY_ELAPSED</Event_Type>"
        "<Event_Param1>0</Event_Param1></Event></Story>");
    eawr::vfs::MountSpec mount; mount.layer_id = "campaign-routes"; mount.data_root = directory;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    dg::GalacticData data;
    cpn::CampaignSetupOptions options;
    for (const auto* name : {"Copper", "Iron", "Amber", "Renamed_Fourth", "Dormant", "Neutral"}) {
        dg::Faction faction; faction.name = name; faction.is_neutral = faction.name == "Neutral";
        data.factions.push_back(faction);
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, name, id != 5});
    }
    options.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}};
    options.solo_reference_human = 1;
    dg::Planet planet; planet.name = "Home"; planet.behaviors = {"PLANET"};
    planet.galactic_position = dg::Position{}; data.planets.push_back(planet);
    data.constants = {{"MaximumFleetMovementDistance", "10", sec(10)}, {"Fiscal_Cycle_Time_In_Secs", "45", sec(45)},
        {"Good_Side_Name", "Copper", {}}, {"Evil_Side_Name", "Iron", {}}, {"Corrupt_Side_Name", "Amber", {}}};
    dg::Campaign campaign; campaign.name = "Renamed_Campaign"; campaign.starting_active_player = "Copper";
    campaign.locations = {"Home"}; campaign.planets = {"Home"};
    campaign.rebel_story_name = "good.xml"; campaign.empire_story_name = "evil.xml"; campaign.underworld_story_name = "corrupt.xml";
    campaign.story_names = {{"Renamed_Fourth", "fourth.xml"}, {"copper", "repeat.xml"},
        {"Renamed_Fourth", "missing.xml"}, {"Iron", "repeat.xml"}};
    data.campaigns.push_back(campaign);
    const auto plan = [&] { return take(cpn::plan_campaign_setup(data, {}, campaign.name, options)); };
    auto setup = plan();
    const auto plots = take(cpn::load_story_plots(files, data, setup));
    expect(plots.plots.size() == 6 && plots.plots[0].file == "good.xml" && plots.plots[1].file == "evil.xml"
        && plots.plots[2].file == "corrupt.xml" && plots.plots[3].owner == 4 && plots.plots[3].file == "fourth.xml"
        && plots.plots[4].owner == 1 && plots.plots[5].owner == 2,
        "WST-87 named routes precede additional renamed factions and repeated factions add loads");
    expect(plots.subplots.size() == 1 && plots.subplots[0].owner == 4, "the authored fourth faction owns its sub-plot");
    expect(std::any_of(plots.notes.begin(), plots.notes.end(), [](const auto& note) {
        return note.find("Renamed_Campaign") != std::string::npos && note.find("Renamed_Fourth") != std::string::npos
            && note.find("Data/XML/missing.xml") != std::string::npos;
    }), "WST-88 missing plots name the campaign/faction/path and later pairs still load");
    auto& routes = data.campaigns[0].story_names;
    const auto original = routes;
    for (const auto* faction : {"Unknown", "Dormant"}) {
        routes.insert(routes.begin() + 1, {faction, "repeat.xml"});
        const auto stopped = take(cpn::load_story_plots(files, data, plan()));
        expect(stopped.plots.size() == 4 && stopped.plots.back().owner == 4,
            "WST-88 unknown and inactive players stop additional pairs without undoing earlier or named routes");
        routes = original;
    }
    routes.push_back({"Iron", "fourth.xml"});
    const auto repeated = take(cpn::load_story_plots(files, data, plan()));
    expect(repeated.plots.size() == 7 && repeated.subplots.size() == 1 && repeated.subplots[0].owner == 2,
        "WST-89 repeating a plot retains both plot records and replaces the shared sub-plot owner");
    routes = original;
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(cpn::GameSession::create(setup.galaxy()));
        take(game.install_story({}, plots.plots, plots.subplots));
        take(game.step(executor));
        const auto ids = cp::game_identities(setup.galaxy());
        cp::GameLoadOptions load;
        load.configure_session = [&](auto& fresh) { return fresh.install_story({}, plots.plots, plots.subplots); };
        const auto bytes = take(cp::save_game_checkpoint(game, ids));
        const auto restored = take(cp::load_game_checkpoint(bytes, ids, load, executor));
        expect(restored.session.story_engine()->state().subplots[0].owner == 4,
            "authored fourth-faction plot ownership survives a checkpoint");
        if (reference.empty()) reference = game.state_sha256();
        else expect(reference == game.state_sha256(), "authored plot routing gives equal session hashes on 1/2/4/8 workers");
        routes[0].name = "other.xml";
        const auto changed = plan();
        expect(changed.galaxy().content_identity != setup.galaxy().content_identity,
            "authored associations reach the setup content identity");
        expect(!cp::load_game_checkpoint(bytes, cp::game_identities(changed.galaxy()), load, executor),
            "a checkpoint refuses changed authored associations");
        auto replay = game.record();
        expect(replay.setup.content_identity != changed.galaxy().content_identity,
            "the replay records the campaign association identity");
        routes = original;
    }
}

// #5916 batch 2 part B: the type names that STORY_CONSTRUCT and STORY_DESTROY events author must resolve to the campaign's
// type bindings (the table the session names built and lost objects from). Report-only on which names do not resolve; the
// test fails when no authored name resolves at all. `mod_chain` empty = the installed game alone.
void installed_type_names(const std::filesystem::path& game_root, const std::optional<std::filesystem::path>& mod_chain, const char* label) {
    namespace cpn = eawr::campaign;
    auto roots = decltype(eawr::vfs::mod_chain_roots(std::filesystem::path{})){};
    if (mod_chain) roots = eawr::vfs::mod_chain_roots(*mod_chain);
    roots.emplace_back("expansion", game_root / "corruption" / "Data");
    roots.emplace_back("base", game_root / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : take(eawr::vfs::resolve_manifest_chain(roots))) mounts.push_back(std::move(layer.mount));
    const auto files = take(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = take(eawr::data::load_catalog(files, mod_chain ? eawr::data::Profile::remake : eawr::data::Profile::foc));
    const auto data = take(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    cpn::CampaignSetupOptions options;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    auto routing_data = data;
    for (auto& row : routing_data.campaigns) row.starting_forces.clear();
    std::size_t campaigns{}, skipped{}, events{}, authored{}, resolved{}, hero_names{}, hero_flagged{};
    std::set<std::string> unresolved, not_heroes;
    for (const auto& campaign : data.campaigns) {
        // The stock campaigns reach their plots through the named side routes (WST-87), not `Story_Name` pairs.
        if (campaign.planets.empty() || campaigns >= 24) continue;
        const auto human = std::find_if(options.players.begin(), options.players.end(), [&](const auto& row) {
            return st::upper(row.faction) == st::upper(campaign.starting_active_player);
        });
        if (human == options.players.end()) continue;
        options.solo_reference_human = human->player.player_id;
        options.seats = {{{1}, human->player.player_id, gc::SeatKind::human, 0, true, 1}};
        try {
            const auto plan = take(cpn::plan_campaign_setup(routing_data, types, campaign.name, options));
            const auto plots = take(cpn::load_story_plots(files, data, plan));
            ++campaigns;
            for (const auto& sub : plots.subplots) for (const auto& event : sub.events) {
                const bool move = event.type == "STORY_MOVE" || event.type == "STORY_DEFEAT_HERO"; // parameter 1 lists heroes: each must be a named hero type
                if (event.type != "STORY_CONSTRUCT" && event.type != "STORY_DESTROY" && !move) continue;
                ++events;
                for (const auto& name : event.params[0]) {
                    ++authored;
                    const bool bound = std::any_of(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& binding) {
                        return st::upper(binding.original_type) == st::upper(name); });
                    if (bound) ++resolved; else unresolved.insert(name);
                    if (!move) continue;
                    ++hero_names;
                    const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& binding) {
                        return st::upper(binding.original_type) == st::upper(name); });
                    const auto* type = at == plan.type_bindings().end() ? nullptr : plan.original_type(at->id);
                    if (type && type->named_hero.value_or(false)) ++hero_flagged; else not_heroes.insert(name);
                }
            }
        } catch (const std::exception&) { ++skipped; }
    }
    std::cout << "installed type names (" << label << "): campaigns=" << campaigns << " skipped=" << skipped << " construct/destroy events=" << events
        << " authored type names=" << authored << " resolved=" << resolved << " unresolved distinct=" << unresolved.size()
        << " move hero names=" << hero_names << " flagged hero=" << hero_flagged << " not heroes distinct=" << not_heroes.size();
    std::size_t shown{};
    for (const auto& name : unresolved) { if (shown++ == 12) break; std::cout << (shown == 1 ? " [" : ", ") << name; }
    std::cout << (unresolved.empty() ? "" : "]") << '\n';
    expect(campaigns > 0, "installed chain has campaigns with story plots");
    expect(authored > 0, "the installed plots author construct or destroy type names");
    expect(resolved == authored && unresolved.empty(), "every authored construct, destroy and move type name resolves to the campaign's type bindings");
    expect(hero_flagged == hero_names && not_heroes.empty(), "every hero a move event names is a named hero type");
}

void installed_campaign_routes(const std::filesystem::path& game_root, const std::filesystem::path& mod_chain) {
    namespace cpn = eawr::campaign;
    auto roots = eawr::vfs::mod_chain_roots(mod_chain);
    roots.emplace_back("expansion", game_root / "corruption" / "Data");
    roots.emplace_back("base", game_root / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : take(eawr::vfs::resolve_manifest_chain(roots))) mounts.push_back(std::move(layer.mount));
    const auto files = take(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = take(eawr::data::load_catalog(files, eawr::data::Profile::remake));
    const auto data = take(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    cpn::CampaignSetupOptions options;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    // This opt-in case qualifies story routing independently of starting-force placement admission.
    // Keep every authored story association and the real faction/galaxy data unchanged.
    auto routing_data = data;
    for (auto& row : routing_data.campaigns) row.starting_forces.clear();
    std::size_t checked{};
    for (const auto& campaign : data.campaigns) {
        if (campaign.story_names.empty() || campaign.planets.empty()) continue;
        const auto human = std::find_if(options.players.begin(), options.players.end(), [&](const auto& row) {
            return eawr::sim::galactic::story::upper(row.faction) == eawr::sim::galactic::story::upper(campaign.starting_active_player);
        });
        if (human == options.players.end()) continue;
        options.solo_reference_human = human->player.player_id;
        options.seats = {{{1}, human->player.player_id, gc::SeatKind::human, 0, true, 1}};
        const auto plan = take(cpn::plan_campaign_setup(routing_data, types, campaign.name, options));
        const auto plots = take(cpn::load_story_plots(files, data, plan));
        for (const auto& route : campaign.story_names) {
            const auto owner = std::find_if(options.players.begin(), options.players.end(), [&](const auto& row) {
                return st::upper(row.faction) == st::upper(route.faction);
            });
            expect(owner != options.players.end(), "installed association names an existing faction");
            if (owner == options.players.end()) break;
            expect(std::any_of(plots.plots.begin(), plots.plots.end(), [&](const auto& plot) {
                return plot.owner == owner->player.player_id && plot.file == route.name;
            }), "installed authored association reaches its player's plot list");
        }
        expect(static_cast<bool>(st::Engine::create({}, plots.plots, plots.subplots)), "installed associations produce a valid story root");
        std::cout << "installed campaign=" << campaign.name << " associations=" << campaign.story_names.size()
            << " plots=" << plots.plots.size() << " subplots=" << plots.subplots.size() << '\n';
        ++checked;
        break; // One selected installed campaign qualifies this data path; it is not a whole-mod admission test.
    }
    expect(checked > 0, "installed chain contains a playable campaign with additional faction story associations");
}

// ---- the engine inside a GameSession --------------------------------------------------------------

gc::GalacticSetup session_setup(const std::uint32_t human_sides = 2) {
    gc::SyntheticGalaxyOptions options; options.players = 2; options.planets = 4; options.human_sides = human_sides;
    options.fleets_per_player = 1; options.members_per_fleet = 1;
    auto config = gc::synthetic_galaxy(options);
    config.rules.maximum_fleet_movement_distance = Fixed::from_raw(10000 * Fixed::scale);
    config.rules.fiscal_cycle_frames = 1000;
    config.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
    config.player_economy = gc::PlayerEconomySetup{{{1, Fixed::from_raw(250 * Fixed::scale), Fixed::from_raw(10000 * Fixed::scale), 2, 5},
        {2, Fixed::from_raw(250 * Fixed::scale), Fixed::from_raw(10000 * Fixed::scale), 0, 5}}};
    config.fiscal = gc::FiscalSetup{Fixed::from_raw(2500 * Fixed::scale), {{1, true, Fixed::from_raw(Fixed::scale)}, {2, true, Fixed::from_raw(Fixed::scale)}}, {}};
    config.production = gc::ProductionSetup{5, {}, {}};
    for (const auto& player : config.players) {
        const bool human = std::any_of(config.seats.begin(), config.seats.end(), [&](const auto& seat) {
            return seat.player == player.player_id && seat.kind == gc::SeatKind::human;
        });
        config.production->players.push_back({player.player_id, human, !human, human, {}, {}, {}, {}, {}, {}});
    }
    for (const auto& planet : config.planets) {
        config.fiscal->planets.push_back({planet.id, Fixed::from_raw(10 * Fixed::scale)});
        gc::PlanetProduction production; production.planet = planet.id; production.target_owner = planet.owner;
        config.production->planets.push_back(production);
    }
    return config;
}
std::vector<st::SubPlotDef> session_plots() {
    auto one_second = make("START", "STORY_ELAPSED", {"1"});
    return {sub("S.xml", 1, {one_second, trig("SPAWN", {{"START"}}, "SPAWN_HERO", {"Tarkin"}), make("ENTER", "STORY_ZOOM_INTO_PLANET", {"Naboo"}),
                make("TECH3", "STORY_TECH_LEVEL", {"3"}), trig("GIFT", {{"TECH3"}}, "UNIQUE_UNIT", {"Accuser"}),
                make("INITIAL", "STORY_TECH_LEVEL", {"2"}), trig("BOBA", {{"INITIAL"}}, "SPAWN_HERO", {"Boba"})}),
        sub("P2.xml", 2, {make("TECH1", "STORY_TECH_LEVEL", {"1"}), trig("P2GIFT", {{"TECH1"}}, "SPAWN_HERO", {"Vader"})})};
}
std::vector<st::PlotRecord> session_records() { return {{1, "p1.xml"}, {2, "p2.xml"}}; }
void install(eawr::campaign::GameSession& game) { take(game.install_story({}, session_records(), session_plots())); }

void session() {
    const auto setup = session_setup();
    const auto ids = cp::game_identities(setup);
    std::vector<std::string> baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto plain = take(eawr::campaign::GameSession::create(setup));
        auto game = take(eawr::campaign::GameSession::create(setup));
        expect(game.story_engine() == nullptr, "no plots, no engine");
        install(game);
        expect(game.story_engine() && !take(eawr::campaign::GameSession::create(setup)).story_engine(), "the engine belongs to the session it was installed into");
        expect(!game.install_story({}, session_records(), session_plots()), "plots install once");
        std::vector<std::string> trail;
        std::string first_hash, plain_hash;
        std::uint64_t spawn_tick{};
        for (int i = 0; i < 40; ++i) {
            const auto tick = take(game.step(executor));
            static_cast<void>(take(plain.step(executor)));
            for (const auto& row : tick.story_triggers) {
                trail.push_back(row.event);
                if (row.event == "SPAWN") spawn_tick = tick.completed_tick;
            }
            if (i == 0) {
                expect(std::any_of(tick.diagnostics.begin(), tick.diagnostics.end(), [](const auto& d) {
                    return d.code == "EAWR-STORY-0001" && d.message.find("STORY_ZOOM_INTO_PLANET") != std::string::npos; }),
                    "the engine's refusals are published once as diagnostics of the first step");
                expect(names(tick.story_triggers) == Names{"BOBA"}, "WGS-140 the tech set up before the first step reaches the plots at the first service");
                first_hash = game.state_sha256(); plain_hash = plain.state_sha256();
            }
        }
        expect(spawn_tick > 25 && spawn_tick < 40, "WST-12 the one-second elapsed event fires after about thirty galactic frames");
        expect(game.state_sha256() != plain.state_sha256() && first_hash != plain_hash, "the plot state joins the session digest");
        auto replay = take(eawr::campaign::GameSession::create(setup));
        install(replay);
        std::vector<std::string> hashes;
        for (int i = 0; i < 40; ++i) { static_cast<void>(take(replay.step(executor))); hashes.push_back(replay.state_sha256()); }
        expect(replay.state_sha256() == game.state_sha256(), "the same plots replay to the same digest");
        // WGEP-130/147: the assigned level reaches the story; the caller's own handler still runs.
        int caller{};
        game.set_technology_notice_handler([&](const auto&) { ++caller; return eawr::core::Result<void>::success(); });
        expect(take(game.set_technology({1, 3, true, true})) == 3 && caller >= 1, "the caller's technology handler still runs");
        const auto stepped = take(game.step(executor));
        expect(trail.size() == 2 && names(stepped.story_triggers) == Names{"GIFT"}, "a tech level assigned between steps fires its plot event in the next step");
        expect(take(game.set_technology({2, 1, true, true})) == 1, "the other player's tech");
        expect(names(take(game.step(executor)).story_triggers) == Names{"P2GIFT"}, "only the owner's sub-plot answers");

        // WST-60..62 through the game checkpoint.
        cp::GameLoadOptions options;
        options.configure_session = [](eawr::campaign::GameSession& fresh) { return fresh.install_story({}, session_records(), session_plots()); };
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto restored = take(cp::load_game_checkpoint(saved, ids, options, executor));
        expect(restored.session.story_engine() && restored.session.story_engine()->digest() == game.story_engine()->digest(),
            "the saved plot state is restored");
        expect(restored.session.story_engine()->triggered("S.xml", "SPAWN") && restored.session.story_engine()->triggered("P2.xml", "P2GIFT"),
            "triggered events survive a save and load");
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "the restored session saves the same bytes");
        for (int i = 0; i < 5; ++i) {
            const auto a = take(game.step(executor)); const auto b = take(restored.session.step(executor));
            expect(a.story_triggers.empty() && b.story_triggers.empty() && game.state_sha256() == restored.session.state_sha256(),
                "events do not fire a second time after a load, and the digests agree");
        }
        auto without = cp::load_game_checkpoint(saved, ids, {}, executor);
        expect(!without, "a save with plots needs its plots installed on load");
        if (workers == 1) baseline = {first_hash, game.state_sha256()};
        else expect(baseline == (std::vector<std::string>{first_hash, game.state_sha256()}), "1/2/4/8 workers give equal plot-state digests");
    }
}

// ---- WST-32/34/35: the battle, conquest and loss evaluators (#5916 batch 1) ------------------------------------

st::EventDef counting(std::string name, std::string type, std::vector<std::vector<std::string>> params, bool perpetual = false) {
    st::EventDef e;
    e.name = std::move(name); e.type = std::move(type); e.perpetual = perpetual;
    for (std::size_t i = 0; i < params.size(); ++i) e.params[i] = std::move(params[i]);
    e.reward_type = "CREDITS"; e.reward_params[0] = {"1"};
    return e;
}
st::BattleNotice battle(st::Battle kind, std::string planet, st::BaseKind base) {
    st::BattleNotice n; n.kind = kind; n.planet = std::move(planet); n.base = base; return n;
}
st::ConquestNotice conquest(std::string planet, st::Player new_owner, st::Player old_owner) {
    return st::ConquestNotice{std::move(planet), new_owner, old_owner, 0};
}
st::LossNotice loss(st::Loss kind, std::string type, std::string planet, st::Player owner, st::BaseKind base = st::BaseKind::either) {
    st::LossNotice n; n.kind = kind; n.type = std::move(type); n.planet = std::move(planet); n.object_owner = owner; n.base = base; return n;
}

void battle_events() {
    // WST-35: kind (space/ground), count, then planet; wins and losses are separate events; the notice reaches only its player.
    auto e = engine({sub("S.xml", 1, {
        counting("WIN2", "STORY_WIN_BATTLES", {{"2"}, {"SPACE"}}),
        counting("LOSE1", "STORY_LOSE_BATTLES", {{"1"}, {"SPACE"}}),
        counting("GROUND", "STORY_WIN_BATTLES", {{"1"}, {"Land"}}),
        counting("AT", "STORY_WIN_BATTLES", {{"2"}, {"EITHER"}, {}, {"beta"}}),
        counting("BAD", "STORY_LOSE_BATTLES", {{"1"}, {"BASE_SPACE"}}),
    }), sub("P2.xml", 2, {counting("OTHER", "STORY_WIN_BATTLES", {{"1"}, {"SPACE"}})})});
    take(e.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    expect(!e.triggered("S.xml", "WIN2") && e.take_triggered().empty(), "WST-35 one win of two does not fire");
    expect(!e.triggered("P2.xml", "OTHER"), "WST-14 a notice for player 1 never reaches the plot of player 2");
    take(e.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::ground)));
    expect(e.triggered("S.xml", "GROUND") && !e.triggered("S.xml", "WIN2"), "a ground win counts for the ground event only; `Land` reads as ground (WST-08)");
    expect(!e.triggered("S.xml", "AT"), "the second battle is counted but Alpha is not on the list (count, then planet)");
    take(e.notify(1, battle(st::Battle::won, "Beta", st::BaseKind::space)));
    expect(e.triggered("S.xml", "WIN2") && e.triggered("S.xml", "AT"), "the second space win fires the space event, and the third count at Beta the planet one");
    expect(!e.triggered("S.xml", "LOSE1"), "wins never feed a lose event");
    take(e.notify(1, battle(st::Battle::lost, "Alpha", st::BaseKind::space)));
    expect(e.triggered("S.xml", "LOSE1") && !e.triggered("S.xml", "BAD"), "a space loss fires the space lose event; BASE_SPACE is not in the table so it reads as ground (WST-08)");
    take(e.notify(1, battle(st::Battle::lost, "Alpha", st::BaseKind::ground)));
    expect(e.triggered("S.xml", "BAD"), "and that unknown spelling matches a ground battle");
    take(e.notify(2, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    expect(e.triggered("P2.xml", "OTHER"), "the notice for player 2 reaches the plot of player 2");
    expect(names(e.take_triggered()) == (Names{"GROUND", "WIN2", "AT", "LOSE1", "BAD", "OTHER"}), "events fire in notice order, then document order");
    take(e.notify(std::nullopt, battle(st::Battle::retreat, "Alpha", st::BaseKind::space)));
    expect(e.take_triggered().empty() && e.state().counters.empty(), "retreat and victory notices wait for the next batch and count nothing");
}

void battle_perpetual_and_classes() {
    auto repeat = counting("EVERY", "STORY_WIN_BATTLES", {{"2"}, {"EITHER"}}, true);
    auto classes = counting("CLASSY", "STORY_WIN_BATTLES", {{"1"}, {"SPACE"}, {"FRIENDLY_CONTAINS", "CLASS_CAPITAL"}});
    auto e = engine({sub("S.xml", 1, {repeat, classes})});
    for (int i = 0; i < 4; ++i) take(e.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    expect(names(e.take_triggered()) == (Names{"EVERY", "EVERY"}), "WST-22 a perpetual counting event starts again from zero after each trigger");
    expect(!e.triggered("S.xml", "CLASSY") && e.diagnostics().size() == 1 && e.diagnostics()[0].event == "CLASSY",
        "the fleet-content filter is refused with one diagnostic, never a wrong match");
    // No planet list on a count event and an absent count: one battle is enough (default 1).
    auto bare = engine({sub("S.xml", 1, {counting("BARE", "STORY_LOSE_BATTLES", {})})});
    take(bare.notify(1, battle(st::Battle::lost, "Anywhere", st::BaseKind::ground)));
    expect(bare.triggered("S.xml", "BARE"), "defaults: count one, either kind, any planet");
}

void conquest_events() {
    st::Config config;
    config.relations[{1, 3}] = st::Config::Relation::friendly;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    auto e = engine({sub("S.xml", 1, {
        counting("FRIENDLY", "STORY_CONQUER", {{}, {}, {"FILTER_FRIENDLY_ONLY"}}),
        counting("ENEMY", "STORY_CONQUER", {{}, {}, {"FILTER_ENEMY_ONLY"}}),
        counting("NEUTRAL", "STORY_CONQUER", {{}, {}, {"FILTER_NEUTRAL_ONLY"}}),
        counting("ANY_NONE", "STORY_CONQUER", {{"Gamma"}, {}, {"FILTER_NONE"}}),
        counting("TWICE", "STORY_CONQUER", {{"A", "B"}, {"2"}}),
        counting("THREE", "STORY_CONQUER_COUNT", {{"3"}}),
    })}, config);
    take(e.notify(std::nullopt, conquest("A", 1, 9)));
    take(e.notify(std::nullopt, st::ConquestCountNotice{"A", 0}));
    expect(names(e.take_triggered()) == (Names{"FRIENDLY"}), "WST-32 the owner's own conquest passes the friendly filter only (the first of two counted for TWICE)");
    take(e.notify(std::nullopt, conquest("B", 2, 9)));
    take(e.notify(std::nullopt, st::ConquestCountNotice{"B", 0}));
    expect(names(e.take_triggered()) == (Names{"ENEMY", "TWICE"}), "an enemy conquest fires the enemy filter; TWICE counts down to zero over its two listed planets");
    take(e.notify(std::nullopt, conquest("Gamma", 7, 9)));
    take(e.notify(std::nullopt, st::ConquestCountNotice{"Gamma", 0}));
    // The sub-plot walks THREE, FRIENDLY, ENEMY, ANY_NONE, NEUTRAL, TWICE (WST-100); the count notice comes second.
    expect(names(e.take_triggered()) == (Names{"ANY_NONE", "NEUTRAL", "THREE"}), "a stranger's conquest is neutral; FILTER_NONE with a listed planet; the third conquest fires the count");
    auto only = engine({sub("S.xml", 1, {counting("C", "STORY_CONQUER", {})}), sub("P2.xml", 2, {counting("C2", "STORY_CONQUER", {})})});
    take(only.notify(2, conquest("A", 2, 9)));
    expect(names(only.take_triggered()) == (Names{"C2"}), "a notice that names a player reaches only the plots of that player (WST-14)");
}

void loss_events() {
    st::Config config;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    auto e = engine({sub("S.xml", 1, {
        counting("TWO", "STORY_DESTROY", {{"Type_One", "Type_Two"}, {}, {"2", "1"}}),
        counting("HERE", "STORY_DESTROY", {{"Type_Two"}, {"Alpha"}, {}, {"FILTER_ENEMY_ONLY"}}),
        counting("BASE", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}, {"FILTER_ENEMY_ONLY"}}),
        counting("EMPTYLIST", "STORY_DESTROY", {{}, {}, {"1"}}),
    })}, config);
    expect(e.unavailable().empty(), "every loss event is announced");
    const auto ground = engine({sub("S.xml", 1, {counting("BASE", "STORY_DESTROY_BASE", {{"Alpha"}, {"GROUND"}})})}, config);
    expect(ground.unavailable().size() == 1 && ground.unavailable()[0].event == "BASE", "a ground base's loss is not announced: the event is listed");
    take(e.notify(std::nullopt, loss(st::Loss::destroy, "type_one", "Anywhere", 2)));
    expect(!e.triggered("S.xml", "TWO") && e.state().counters.size() == 1 && e.state().counters[0].values == (std::vector<std::int64_t>{1, 1}),
        "WST-34 the type matches case-insensitively and its own count (2) runs down");
    take(e.notify(std::nullopt, loss(st::Loss::destroy, "Type_Two", "Anywhere", 2)));
    expect(e.triggered("S.xml", "TWO") && !e.triggered("S.xml", "HERE"), "the second type has its own count of one; a loss elsewhere never matches the planet event");
    take(e.notify(std::nullopt, loss(st::Loss::destroy, "Type_Two", "Alpha", 1)));
    expect(!e.triggered("S.xml", "HERE"), "the owner of the destroyed object must pass the filter when planets are listed");
    take(e.notify(std::nullopt, loss(st::Loss::destroy, "Type_Two", "Alpha", 2)));
    expect(e.triggered("S.xml", "HERE") && !e.triggered("S.xml", "EMPTYLIST"), "an enemy loss at the listed planet fires; an empty type list matches nothing");
    take(e.notify(std::nullopt, loss(st::Loss::destroy_base, "", "Alpha", 2, st::BaseKind::ground)));
    expect(!e.triggered("S.xml", "BASE"), "a ground base is not a space base");
    take(e.notify(std::nullopt, loss(st::Loss::destroy_base, "", "Alpha", 2, st::BaseKind::space)));
    expect(e.triggered("S.xml", "BASE") && e.state().counters.empty(), "WST-34 the enemy space base at Alpha fires, and no counter outlives a fired event");
}

// WST-33: STORY_ACCUMULATE compares the owning player's whole balance under the flag comparisons (WST-27).
void accumulate_events() {
    const auto credits = [](const std::int64_t balance) { st::EconomyNotice n; n.kind = st::Economy::credits; n.value = balance; return n; };
    auto e = engine({sub("S.xml", 1, {
        counting("OVER", "STORY_ACCUMULATE", {{"1000"}}), counting("LEAST", "STORY_ACCUMULATE", {{"1000"}, {"GREATER_THAN_EQUAL_TO"}}),
        counting("UNDER", "STORY_ACCUMULATE", {{"100"}, {"LESS_THAN"}}), counting("NEVER", "STORY_ACCUMULATE", {{"100"}, {"NOT_EQUAL_TO"}}),
    }), sub("P2.xml", 2, {counting("OTHER", "STORY_ACCUMULATE", {{"10"}})})});
    expect(e.unavailable().empty(), "credit changes are announced");
    take(e.notify(1, credits(999)));
    expect(e.take_triggered().empty(), "no comparison is true yet");
    take(e.notify(1, credits(1000)));
    expect(names(e.take_triggered()) == Names{"LEAST"}, "a missing comparison is greater-than");
    take(e.notify(1, credits(1001)));
    expect(names(e.take_triggered()) == Names{"OVER"}, "the balance is compared, nothing is added up");
    take(e.notify(1, credits(99)));
    expect(names(e.take_triggered()) == Names{"UNDER"} && !e.triggered("P2.xml", "OTHER"), "spending counts too; only the owning player's plots hear it");
}

// WST-33/34 in a session: the credit change and the starbase loss of a reward reach the plots inside that reward (WST-20), so the
// armed events hear them and those the reward's own event wakes do not, on any worker count.
st::EventDef after(std::string prerequisite, st::EventDef event) {
    event.prereqs = {{std::move(prerequisite)}}; return event;
}
void credit_and_base_loss_in_the_session() {
    auto setup = session_setup();
    setup.debug_commands = true;
    setup.players.push_back({3, 3, 0}); // political control needs a neutral player
    setup.player_economy->players.push_back({3, {}, Fixed::from_raw(10000 * Fixed::scale), 0, 5});
    setup.fiscal->players.push_back({3, true, Fixed::from_raw(Fixed::scale)});
    setup.production->players.push_back({3, false, true, false, {}, {}, {}, {}, {}, {}});
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = Fixed::from_raw(7 * Fixed::scale); control.max_ground_forces = 10;
    for (const auto& player : setup.players) control.players.push_back({player.player_id, player.player_id == 3, player.player_id != 3, player.faction_id});
    for (const auto& a : setup.players) for (const auto& b : setup.players) control.relations.push_back({a.player_id, b.player_id, a.player_id == b.player_id});
    control.types = {{1000, 0, false, false}};
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100; row.retains_residual = true;
        if (planet.owner == 2) row.starbase = {2, 3};
        control.planets.push_back(row);
    }
    for (const auto& route : setup.routes) control.routes.push_back({route.id, Fixed::from_raw(Fixed::scale)});
    setup.player_economy->players[1].credits = Fixed::from_raw(5000 * Fixed::scale); // two planets hold them, one does not
    const auto theirs = std::find_if(setup.planets.begin(), setup.planets.end(), [](const auto& row) { return row.owner == 2; });
    expect(theirs != setup.planets.end(), "the second player owns a planet");
    if (theirs == setup.planets.end()) return;
    for (std::size_t i = 0; i < setup.planets.size(); ++i)
        if (setup.planets[i].owner == 2) { setup.production->planets[i].space_level = 3; setup.production->planets[i].starbase_owner = 2; }
    // A listener must not pay credits itself or it would wake the next balance listener.
    const auto listen = [](std::string name, std::string type, std::vector<std::vector<std::string>> params) {
        auto event = counting(std::move(name), std::move(type), std::move(params));
        event.reward_type = "SET_FLAG"; event.reward_params[0] = {event.name}; event.reward_params[1] = {"1"};
        return event;
    };
    const auto plots = [&] {
        return std::vector<st::SubPlotDef>{sub("S.xml", 1, {make("A", "STORY_ELAPSED", {"1"}), trig("PAY", {{"A"}}, "CREDITS", {"100"}),
                listen("RICH", "STORY_ACCUMULATE", {{"300"}}), after("PAY", listen("LATE_RICH", "STORY_ACCUMULATE", {{"300"}})), listen("POOR", "STORY_ACCUMULATE", {{"300"}, {"LESS_THAN"}}),
                make("B", "STORY_ELAPSED", {"2"}), trig("TAKE", {{"B"}}, "PLANET_FACTION", {"Alpha"}, {"Copper"}),
                listen("BASE", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}, {"FILTER_ENEMY_ONLY"}}),
                listen("CONQUEST", "STORY_CONQUER", {{"Alpha"}}),
                listen("COUNT", "STORY_CONQUER_COUNT", {{"1"}}),
                after("CONQUEST", listen("TOO_LATE", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}})),
                after("TAKE", listen("LATE_BASE", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}})), listen("ELSEWHERE", "STORY_DESTROY_BASE", {{"Beta"}})}),
            sub("P2.xml", 2, {listen("QUIET", "STORY_ACCUMULATE", {{"250"}}), listen("CUT", "STORY_ACCUMULATE", {{"5000"}, {"LESS_THAN"}})})};
    };
    // Use the live reward provider so a replay gets the same reward sequence for the ownership notices.
    namespace dg = eawr::data::galactic;
    dg::GalacticData data;
    eawr::campaign::CampaignSetupOptions options;
    for (const auto* name : {"Copper", "Iron", "Neutral"}) {
        dg::Faction faction; faction.name = name; faction.is_neutral = faction.name == "Neutral";
        data.factions.push_back(faction);
        options.players.push_back({setup.players[options.players.size()], name, true});
    }
    options.seats = setup.seats;
    options.solo_reference_human = 1;
    dg::Campaign campaign; campaign.name = "Transfer"; campaign.starting_active_player = "Copper";
    for (const auto* name : {"A", "Alpha", "B", "Beta"}) {
        dg::Planet planet; planet.name = name; planet.behaviors = {"PLANET"};
        planet.galactic_position = dg::Position{}; data.planets.push_back(planet);
        campaign.locations.push_back(name); campaign.planets.push_back(name);
    }
    data.constants = {{"MaximumFleetMovementDistance", "10", sec(10)}, {"Fiscal_Cycle_Time_In_Secs", "45", sec(45)}};
    data.campaigns.push_back(campaign);
    const auto plan = take(eawr::campaign::plan_campaign_setup(data, {}, campaign.name, options));
    const auto bind = [&](eawr::campaign::GameSession& game, bool transfer_only = false) {
        game.set_story_identities({{theirs->id, "Alpha"}}, {}, {}, {});
        st::Config config;
        config.relations[{1, 2}] = st::Config::Relation::enemy;
        auto listeners = plots();
        if (transfer_only) listeners.pop_back(); // the command also changes the second player's account
        take(game.install_story(config, {{1, "s.xml"}, {2, "p2.xml"}}, std::move(listeners)));
        take(eawr::campaign::bind_story_rewards(game, plan, data));
    };
    // Place the incoming owner's station between command processing and the control broadcasts.
    auto replacement = setup;
    replacement.fleets.clear();
    auto& movement = replacement.movement.emplace();
    movement.mode_modifier = sec(1);
    movement.types = {{1000, sec(2), sec(1), 0, true, false, false, false}};
    auto& census = replacement.census.emplace();
    census.types = {{1000, sec(1), 0}};
    for (const auto& player : replacement.players) {
        movement.players.push_back({player.player_id, sec(1), sec(1), false});
        census.players.push_back({player.player_id, 100, true, {}});
        for (const auto& planet : replacement.planets) movement.access.push_back({player.player_id, planet.id, true, false});
    }
    for (const auto& planet : replacement.planets) movement.planets.push_back({planet.id, sec(1), false});
    auto& nested = replacement.production->nested_creation.emplace();
    nested.fleet_type = 1000;
    gc::NestedCreationType type; type.type = 1000; type.combat_role = gc::ActorCombatRole::ordinary;
    nested.types.push_back(type);
    for (const auto& r : control.relations) nested.relations.push_back({r.player, r.other, !r.allied});
    const auto rebuild = [&](eawr::campaign::GameSession& game) {
        bind(game, true);
        take(game.configure_native_replay_owners([planet = theirs->id](gc::GalacticSession& world) {
            world.set_pre_mode_service([&world, planet](const auto&, const auto& publish) {
                publish();
                take(world.create_native_force({1, planet, 1000, {}}, [](const auto&, auto first) {
                    gc::GalacticSession::NativeForcePlacement placement;
                    placement.next_id = first; placement.starbase = gc::ControlBase{1, 2}; placement.starbase_type = 1000;
                    return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(placement));
                }));
                return eawr::core::Result<void>::success();
            });
            return eawr::core::Result<void>::success();
        }));
    };
    std::vector<std::string> digests;
    std::optional<std::string> script_digest, ordered_digest;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        // Compare both rewards on the same planet already owned by Iron.
        auto occupied = setup;
        const auto site = static_cast<std::size_t>(theirs - setup.planets.begin());
        // Site cleanup removes galactic structures and the live actors in the
        // owner's fleet. Tactical build records belong to a different layer.
        auto& yard = occupied.production->planets[site];
        yard.ground_slots = yard.ground_level = 1;
        yard.objects = {{40, 1001, 2, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure}};
        occupied.control->planets[site].ground_base = {2, 1};
        for (auto& fleet : occupied.fleets) if (fleet.owner == 2) fleet.orbit = theirs->id;
        occupied.census = census;
        occupied.census->types.push_back({1001, {}, 0});
        for (const auto& fleet : occupied.fleets) for (const auto& member : fleet.members)
            occupied.census->objects.push_back({member.id, member.type, fleet.owner, fleet.orbit, fleet.id,
                false, false, member.type, 0, gc::ActorCombatRole::ordinary});
        occupied.census->objects.push_back({40, 1001, 2, theirs->id, theirs->id, false, false, 1001, 0, gc::ActorCombatRole::ordinary});
        const auto bind_keep = [&](eawr::campaign::GameSession& session, const char* reward = "PLANET_FACTION", const char* faction = "Iron") {
            session.set_story_identities({{theirs->id, "Alpha"}}, {}, {}, {});
            take(session.install_story({}, {{1, "s.xml"}}, {sub("S.xml", 1, {
                make("START", "STORY_ELAPSED", {"1"}),
                trig("KEEP", {{"START"}}, reward, {"Alpha"}, {faction}),
                listen("LOSS", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}}),
                listen("GIFT", "STORY_CONQUER", {{"Alpha"}}),
                listen("TOTAL", "STORY_CONQUER_COUNT", {{"1"}})})}));
            take(eawr::campaign::bind_story_rewards(session, plan, data));
        };
        auto keep = take(eawr::campaign::GameSession::create(occupied));
        bind_keep(keep);
        for (int i = 0; i < 29; ++i) take(keep.step(executor));
        const auto before = keep.galaxy().snapshot();
        const auto kept = take(keep.step(executor));
        const auto& kept_site = kept.galaxy->control()->planets[site];
        expect(names(kept.story_triggers) == Names{"KEEP"} && kept.story_notices.empty()
            && kept_site.starbase == gc::ControlBase{2, 3}
            && kept.galaxy->production()->planets[site].objects == yard.objects
            && std::ranges::equal(kept.galaxy->fleets(), before->fleets()),
            "PLANET_FACTION for the present owner leaves the station, buildings and fleets alone without notices");
        auto keep_copy = take(eawr::campaign::GameSession::from_replay(keep.record()));
        bind_keep(keep_copy);
        for (int i = 0; i < 29; ++i) take(keep_copy.step(executor));
        expect(names(take(keep_copy.step(executor)).story_triggers) == Names{"KEEP"}
            && keep_copy.state_sha256() == keep.state_sha256(), "the same-owner reward replays without a loss");

        auto shared = occupied;
        shared.players[1].faction_id = shared.control->players[1].faction = shared.players.front().faction_id;
        auto allied = take(eawr::campaign::GameSession::create(shared));
        bind_keep(allied, "PLANET_FACTION", "Copper");
        for (int i = 0; i < 30; ++i) take(allied.step(executor));
        const auto unchanged = allied.galaxy().snapshot();
        expect(unchanged->planets()[site].owner == 2 && unchanged->control()->planets[site].starbase == gc::ControlBase{2, 3}
            && unchanged->production()->planets[site].objects == yard.objects,
            "PLANET_FACTION leaves a different player of the requested faction in possession");
        take(allied.configure_native_replay_owners([&](gc::GalacticSession& world) {
            auto batch = take(world.begin_native_actions(8));
            take(batch.stage_script_planet_owner(theirs->id, 1, gc::NativeEffectKind::story_reward,
                eawr::campaign::story_planet_site_journal(1, theirs->id), eawr::campaign::story_planet_departure_journal(2, theirs->id)));
            expect(!batch.script_planet_owner(theirs->id), "a script stages no transfer within the current faction");
            return eawr::core::Result<void>::success();
        }));

        std::vector<gc::PlanetId> bonuses;
        const auto watch_bonus = [&](eawr::campaign::GameSession& session, const char* first_count) {
            bonuses.clear();
            session.set_feedback_notice_handler([&, first_count](const gc::GalacticFeedbackNotice& notice) {
                if (notice.kind != gc::GalacticFeedbackNotice::Kind::capture_reward) return;
                expect(notice.player == 1 && session.story_engine()->triggered("S.xml", bonuses.empty() ? first_count : "TWICE"),
                    "the human recipient hears the bonus after the corresponding conquest count");
                bonuses.push_back(notice.planet);
            });
        };
        auto clear = take(eawr::campaign::GameSession::create(occupied));
        bind_keep(clear, "CHANGE_OWNER");
        for (int i = 0; i < 30; ++i) take(clear.step(executor));
        const auto cleared = clear.galaxy().snapshot();
        const auto& cleared_site = cleared->control()->planets[site];
        expect(cleared->planets()[site].owner == 2, "same-owner CHANGE_OWNER retains the owner");
        expect(cleared_site.starbase == gc::ControlBase{}, "same-owner CHANGE_OWNER clears the station");
        expect(cleared->production()->planets[site].objects.empty(), "same-owner CHANGE_OWNER clears the buildings");
        expect(std::ranges::none_of(cleared->fleets(), [&](const auto& fleet) {
            return fleet.owner == 2 && fleet.orbit == theirs->id;
        }), "same-owner CHANGE_OWNER removes the orbiting force");

        // Both gifts use the same capture history as control. Alpha and Beta share a type.
        for (const auto* reward : {"PLANET_FACTION", "CHANGE_OWNER"}) {
            auto prizes = setup;
            prizes.fleets.clear();
            ability_fixture::add_observer(prizes, 1, {1000});
            for (auto& row : prizes.control->planets) row.capture_reward = sec(75);
            const auto bind_prizes = [&](eawr::campaign::GameSession& session) {
                session.set_story_identities({{theirs->id, "Alpha"}, {prizes.planets.back().id, "Beta"}}, {}, {}, {});
                take(session.install_story({}, {{1, "s.xml"}}, {sub("S.xml", 1, {
                    make("START", "STORY_ELAPSED", {"1"}), trig("FIRST", {{"START"}}, reward, {"Alpha"}, {"Copper"}),
                    listen("LOSS", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}}),
                    listen("WON", "STORY_CONQUER", {{"Alpha"}}),
                    listen("ONE", "STORY_CONQUER_COUNT", {{"1"}}),
                    listen("PAID", "STORY_ACCUMULATE", {{"300"}}),
                    make("NEXT", "STORY_ELAPSED", {"2"}), trig("SECOND", {{"NEXT"}}, reward, {"Beta"}, {"Copper"}),
                    listen("AGAIN", "STORY_ACCUMULATE", {{"350"}})})}));
                return eawr::campaign::bind_story_rewards(session, plan, data);
            };
            auto gifts = take(eawr::campaign::GameSession::create(prizes));
            take(bind_prizes(gifts));
            watch_bonus(gifts, "ONE");
            const auto advance = [&](eawr::campaign::GameSession& session) {
                for (int i = 0; i < 29; ++i) take(session.step(executor));
                return names(take(session.step(executor)).story_triggers);
            };
            const Names first_gift{"LOSS", "WON", "ONE", "PAID", "FIRST"};
            expect(advance(gifts) == first_gift && gifts.galaxy().snapshot()->player_economy()->players[0].credits == sec(325),
                "the first gift pays after the count and tells the balance inside the reward");
            const auto ids = cp::game_identities(prizes);
            cp::GameLoadOptions load;
            load.configure_session = bind_prizes;
            auto loaded = take(cp::load_game_checkpoint(take(cp::save_game_checkpoint(gifts, ids)), ids, load, executor));
            for (auto* session : {&gifts, &loaded.session}) {
                expect(advance(*session) == Names{"SECOND"} && session->galaxy().snapshot()->planets().back().owner == 1
                    && session->galaxy().snapshot()->player_economy()->players[0].credits == sec(325),
                    "a second planet of the same type pays nothing, including across a save");
            }
            auto repeated = take(eawr::campaign::GameSession::from_replay(gifts.record()));
            expect(bonuses == std::vector<gc::PlanetId>{theirs->id}, "only the first gift of this type sends feedback");
            take(bind_prizes(repeated));
            watch_bonus(repeated, "ONE");
            expect(advance(repeated) == first_gift && advance(repeated) == Names{"SECOND"}
                && repeated.state_sha256() == gifts.state_sha256(), "replay credits only the recorded first gift");

            expect(bonuses == std::vector<gc::PlanetId>{theirs->id}, "the recorded reward repeats the first bonus once");

            // A space victory clears Beta's station. The surviving fleet takes control
            // before the second scripted gift and finds the type already captured.
            auto invasion = prizes;
            invasion.observer.reset();
            invasion.control->change_seconds = sec(0, 1);
            invasion.fleets.push_back(setup.fleets.front());
            invasion.fleets.back().orbit = invasion.planets.back().id;
            auto battle_game = take(eawr::campaign::GameSession::create(invasion));
            take(bind_prizes(battle_game));
            expect(advance(battle_game) == first_gift, "the story gives Alpha before the battle");
            take(battle_game.configure_native_replay_owners([&](gc::GalacticSession& world) {
                gc::ControlBattleReturn victory;
                victory.planet = invasion.planets.back().id;
                victory.invader = victory.winner = 1;
                victory.defender = 2;
                return world.apply_control_battle(victory);
            }));
            for (int i = 0; i < 15; ++i) take(battle_game.step(executor));
            const auto won = battle_game.galaxy().snapshot();
            expect(won->planets().back().owner == 1 && won->player_economy()->players[0].credits == sec(325),
                "a battle after the gift cannot earn a second award for that type");
        }

        // The script gives Beta first, opposite to planet id order. Alpha has no station.
        auto scripted = setup;
        scripted.fleets.clear();
        const auto alpha = theirs->id, beta = setup.planets.back().id;
        scripted.control->planets[site].starbase = {};
        scripted.production->planets[site].space_level = 0;
        scripted.production->planets[site].starbase_owner = 0;
        scripted.control->planets.back().type = 101;
        scripted.control->planets.back().capture_reward = sec(75);
        scripted.control->planets[site].capture_reward = sec(50);
        const auto bind_script = [&](eawr::campaign::GameSession& session) {
            session.set_story_identities({{alpha, "Alpha"}, {beta, "Beta"}}, {}, {}, {});
            auto loss = listen("LOST", "STORY_DESTROY_BASE", {{"Beta"}, {"SPACE"}});
            loss.perpetual = true;
            take(session.install_story({}, {{1, "s.xml"}}, {sub("S.xml", 1, {
                loss, listen("NO_BASE", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}}),
                listen("BETA", "STORY_CONQUER", {{"Beta"}}),
                after("BETA", listen("LATE", "STORY_DESTROY_BASE", {{"Beta"}, {"SPACE"}})),
                listen("ONCE", "STORY_CONQUER_COUNT", {{"1"}}),
                listen("PAID_B", "STORY_ACCUMULATE", {{"300"}}),
                listen("ALPHA", "STORY_CONQUER", {{"Alpha"}}),
                listen("TWICE", "STORY_CONQUER_COUNT", {{"2"}}),
                listen("PAID_A", "STORY_ACCUMULATE", {{"350"}}),
                listen("EXTRA", "STORY_CONQUER_COUNT", {{"3"}})})}));
            return eawr::campaign::bind_story_rewards(session, plan, data);
        };
        ability_fixture::add_observer(scripted, 1, {1000});
        const auto give_planets = [alpha, beta](gc::GalacticSession& world) {
            auto batch = take(world.begin_native_actions(8));
            const auto give = [&](gc::PlanetId planet, gc::PlayerId previous) {
                take(batch.stage_script_planet_owner(planet, 1, gc::NativeEffectKind::story_reward,
                    eawr::campaign::story_planet_site_journal(1, planet),
                    eawr::campaign::story_planet_departure_journal(previous, planet)));
            };
            give(beta, 2);
            give(beta, 1); // already ours in this batch
            give(alpha, 2);
            return world.commit_native_actions(batch, false, true);
        };
        auto script_game = take(eawr::campaign::GameSession::create(scripted));
        take(bind_script(script_game));
        watch_bonus(script_game, "ONCE");
        take(script_game.configure_native_replay_owners([&](gc::GalacticSession& world) {
            world.set_pre_mode_service([&world, give_planets](const auto&, const auto& publish) {
                if (world.completed_tick()) return eawr::core::Result<void>::success();
                publish();
                const gc::GalacticSession::NativeAuthorScope author(world, world.count_script_service());
                return give_planets(world);
            });
            return eawr::core::Result<void>::success();
        }));
        const Names given{"LOST", "BETA", "ONCE", "PAID_B", "ALPHA", "TWICE", "PAID_A"};
        const auto live = take(script_game.step(executor));
        expect(names(live.story_triggers) == given && live.story_notices.size() == 4
            && live.galaxy->player_economy()->players[0].credits == sec(375),
            "two script gifts each tell loss if present, conquest, count and the new balance in call order");
        expect(bonuses == std::vector<gc::PlanetId>{beta, alpha}, "each scripted gift sends one bonus in call order");
        const auto recorded = script_game.record();
        if (!script_digest) script_digest = script_game.state_sha256();
        expect(*script_digest == script_game.state_sha256(), "script transfers agree across worker counts");
        const auto& entries = recorded.native_effects;
        expect(entries.size() == 6 && entries[1].payload.size() == 14 && entries[1].payload.back() == 1
            && entries[4].payload.size() == 14 && entries[4].payload.back() == 1,
            "each script transfer writes its departure, marked site and first-capture credit together");
        auto replayed = take(eawr::campaign::GameSession::from_replay(take(gc::parse_replay(take(gc::write_replay(recorded))))));
        take(bind_script(replayed));
        watch_bonus(replayed, "ONCE");
        const auto repeated_tick = take(replayed.step(executor));
        expect(names(repeated_tick.story_triggers) == given && repeated_tick.story_notices.size() == 4
            && replayed.state_sha256() == script_game.state_sha256(), "marked transfers replay with both intermediate balances");
        expect(bonuses == std::vector<gc::PlanetId>{beta, alpha}, "marked script transfers repeat each bonus once");
        const auto script_ids = cp::game_identities(scripted);
        cp::GameLoadOptions script_load;
        script_load.configure_session = bind_script;
        const auto saved_gifts = take(cp::save_game_checkpoint(script_game, script_ids));
        auto restored_gifts = take(cp::load_game_checkpoint(saved_gifts, script_ids, script_load, executor));
        expect(restored_gifts.session.state_sha256() == script_game.state_sha256()
            && take(restored_gifts.session.step(executor)).story_triggers.empty()
            && restored_gifts.session.galaxy().snapshot()->player_economy()->players[0].credits == sec(375),
            "a save after both transfers has no pending telling or payment");

        // A count listener reads the account before the bonus. The feedback
        // handler reads it after payment. Both must see the same owner of Alpha.
        using Views = std::vector<std::tuple<gc::PlanetId, gc::PlayerId, Fixed, Fixed>>;
        Views views;
        const auto observe = [&](eawr::campaign::GameSession& session) {
            views.clear();
            const auto read = [&](gc::PlanetId id) {
                const auto snapshot = session.galaxy().snapshot();
                const auto& account = snapshot->player_economy()->players.front();
                views.emplace_back(id, snapshot->planets()[site].owner, account.credits, account.credit_cap);
            };
            session.set_story_notice_handler([read](const auto& notice) {
                if (const auto* count = std::get_if<st::ConquestCountNotice>(&notice.payload)) read(count->object);
                return eawr::core::Result<void>::success();
            });
            session.set_feedback_notice_handler([read](const gc::GalacticFeedbackNotice& notice) {
                if (notice.kind == gc::GalacticFeedbackNotice::Kind::capture_reward) read(notice.planet);
            });
        };

        // Older marked batches put both credits last. Preserve the final world
        // their listeners saw, including when a site had no starbase to lose.
        if (entries.size() == 6) {
            auto old = recorded;
            std::size_t next{};
            for (const auto from : {1U, 0U, 4U, 3U, 2U, 5U}) old.native_effects[next++].payload = entries[from].payload;
            auto batch = take(eawr::campaign::GameSession::from_replay(old));
            take(bind_script(batch));
            observe(batch);
            expect(names(take(batch.step(executor)).story_triggers) == given
                && views == Views{{beta, 1, sec(375), sec(10000)}, {beta, 1, sec(375), sec(10000)},
                                  {alpha, 1, sec(375), sec(10000)}, {alpha, 1, sec(375), sec(10000)}}
                && take(gc::write_replay(batch.record())) == take(gc::write_replay(old)),
                "older marked captures keep their shared final world, intermediate balance notices and bytes");
        }

        const auto install_host = [&](eawr::campaign::GameSession& session) {
            namespace auth = eawr::script::authoritative;
            take(bind_script(session));
            auth::SessionConfig config;
            config.seed = scripted.seed; config.galactic_clock = true; config.tick_duration = {1, 30};
            take(session.install_galactic_scripts(take(auth::ScriptScheduler::create(config, {})),
                take(auth::ScriptScheduler::create(config, {}))));
            return session.galactic_scripts();
        };

        // Publish through the real host after galactic mode. In replay, inspect the gap
        // between journal application and publication, before the end-of-step fallback.
        auto capped = scripted;
        capped.player_economy->players.front().credits = sec(4900);
        capped.control->planets.back().capture_reward = sec(3000);
        capped.control->planets[site].capture_reward = sec(2075);
        const auto publish_gifts = [&](gc::GalacticSession& world) {
            namespace auth = eawr::script::authoritative;
            namespace foc = eawr::script::foc;
            eawr::campaign::GalacticWorldImmediateRules rules;
            rules.credit_multipliers.emplace(1, sec(1));
            eawr::campaign::add_galactic_owner_rule(rules);
            auto host = eawr::campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
            auto batch = take(host->capture());
            const auth::Value player{auth::Handle{foc::handle_player, 1}};
            const auto give = [&](gc::PlanetId id) {
                take(batch->apply("galactic.story_change_owner", {auth::Value{auth::Handle{foc::handle_game_object, id}}, player}));
            };
            give(beta);
            take(batch->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(50))}));
            give(alpha);
            take(host->publish(std::move(batch)));
        };
        const Views capped_views{{beta, 2, sec(4900), sec(7500)}, {beta, 2, sec(7500), sec(7500)},
                                 {alpha, 1, sec(7500), sec(10000)}, {alpha, 1, sec(9575), sec(10000)}};
        const auto run_capped = [&](eawr::campaign::GameSession& session, bool replay) {
            namespace auth = eawr::script::authoritative;
            namespace foc = eawr::script::foc;
            auto* scripts = install_host(session);
            observe(session);
            if (replay) foc::galactic_ai::NativeActions::bind_economic_replay_owners(scripts->parent_world());
            scripts->set_story_command_committer([&, scripts, replay](auth::ServiceReport&) {
                auto& world = scripts->parent_world();
                if (replay) {
                    const auto save = session.save_checkpoint_state();
                    expect(world.script_conquests_pending() && !save
                        && save.error().message.find("replayed conquest") != std::string::npos,
                        "a replay cannot save while a transfer waits for the script host");
                }
                publish_gifts(world);
                const auto snapshot = world.snapshot();
                const auto& account = snapshot->player_economy()->players.front();
                expect(world.last_script_service().writer == gc::NativeWriter::script && !world.script_conquests_pending()
                    && views == capped_views && account.credit_cap == sec(10000) && account.credits == sec(9575),
                    "Beta's cap limits its bonus and the grant before Alpha raises the cap for its own bonus");
                return eawr::core::Result<void>::success();
            });
            take(session.step(executor));
        };
        auto late = take(eawr::campaign::GameSession::create(capped));
        run_capped(late, false);
        auto late_copy = take(eawr::campaign::GameSession::from_replay(late.record()));
        run_capped(late_copy, true);
        expect(late_copy.galaxy().canonical_state_bytes() == late.galaxy().canonical_state_bytes(),
            "the host replays a cash grant between planet gifts without paying twice");

        // A count can arm a later listener immediately. Its reward runs in the
        // normal reward drain after the ordered script commit has finished.
        auto partial = capped;
        partial.control->planets.back().capture_reward = sec(2575); // room for half the cash grant
        const auto bind_order = [&](eawr::campaign::GameSession& session) {
            session.set_story_identities({{alpha, "Alpha"}, {beta, "Beta"}}, {}, {}, {});
            auto arm = make("ARM", "STORY_CONQUER_COUNT", {"1"});
            arm.reward_type = "CREDITS";
            arm.reward_params[0] = {"11"};
            take(session.install_story({}, {{1, "s.xml"}}, {sub("S.xml", 1, {
                arm, after("ARM", listen("SAW_ALPHA", "STORY_CONQUER", {{"Alpha"}})),
                listen("PAID", "STORY_ACCUMULATE", {{"9586"}, {"EQUAL_TO"}})})}));
            return eawr::campaign::bind_story_rewards(session, plan, data);
        };
        const auto resident = [&](eawr::campaign::GameSession& session, bool replay) {
            take(bind_order(session));
            observe(session);
            take(session.configure_native_replay_owners([&](gc::GalacticSession& world) {
                if (replay) eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(world);
                world.set_pre_mode_service([&](const auto&, const auto& publish) {
                    if (!world.completed_tick()) {
                        publish();
                        publish_gifts(world);
                    }
                    return eawr::core::Result<void>::success();
                });
                return eawr::core::Result<void>::success();
            }));
            const auto tick = take(session.step(executor));
            expect(views == Views{{beta, 2, sec(4900), sec(7500)}, {beta, 2, sec(7475), sec(7500)},
                                  {alpha, 1, sec(7500), sec(10000)}, {alpha, 1, sec(9575), sec(10000)}},
                "the first count sees neither Alpha nor the grant, the second sees the capped grant before its own bonus");
            expect(session.story_engine()->triggered("S.xml", "SAW_ALPHA") && session.story_engine()->triggered("S.xml", "PAID")
                && tick.galaxy->player_economy()->players.front().credits == sec(9586),
                "the first count arms Alpha's listener and its queued reward follows both gifts");
            if (!ordered_digest) ordered_digest = session.state_sha256();
            expect(*ordered_digest == session.state_sha256(), "the ordered script and its replay agree across worker counts");
        };
        auto ordered_game = take(eawr::campaign::GameSession::create(partial));
        resident(ordered_game, false);
        const auto tape = take(gc::parse_replay(take(gc::write_replay(ordered_game.record()))));
        auto resident_copy = take(eawr::campaign::GameSession::from_replay(tape));
        resident(resident_copy, true);
        const auto ids = cp::game_identities(partial);
        cp::GameLoadOptions load_order;
        load_order.configure_session = bind_order;
        auto resumed = take(cp::load_game_checkpoint(take(cp::save_game_checkpoint(ordered_game, ids)), ids, load_order, executor));
        expect(resumed.session.state_sha256() == *ordered_digest && take(resumed.session.step(executor)).story_triggers.empty()
            && resumed.session.galaxy().snapshot()->player_economy()->players.front().credits == sec(9586),
            "saving after the script preserves the account and leaves no reward or telling pending");

        // A native listener can also write immediately, outside the plot reward
        // queue. A changed source owner invalidates the admitted departure.
        auto interrupted = take(eawr::campaign::GameSession::create(scripted));
        take(bind_script(interrupted));
        take(interrupted.configure_native_replay_owners([&](gc::GalacticSession& world) {
            interrupted.set_story_notice_handler([&](const auto& notice) {
                const auto* count = std::get_if<st::ConquestCountNotice>(&notice.payload);
                if (count && count->object == beta)
                    expect(take(world.set_planet_site_owner(alpha, 3)), "the count listener takes Alpha for another player");
                return eawr::core::Result<void>::success();
            });
            auto batch = take(world.begin_native_actions(8));
            for (auto id : {beta, alpha})
                take(batch.stage_script_planet_owner(id, 1, gc::NativeEffectKind::story_reward,
                    eawr::campaign::story_planet_site_journal(1, id), eawr::campaign::story_planet_departure_journal(2, id)));
            const auto outcome = world.commit_native_actions(batch, false, true);
            const auto state = world.snapshot();
            expect(!outcome && outcome.error().message.find("owner changed after admission") != std::string::npos
                && state->planets()[site].owner == 3 && state->planets().back().owner == 1
                && state->player_economy()->players.front().credits == sec(325),
                "a conflicting native write stops the stale transfer without rolling back Beta's payment");
            return eawr::core::Result<void>::success();
        }));

        // A single elapsed event wakes two single-planet rewards. The plot's
        // traversal decides which runs first. Both must finish independently.
        const auto two_rewards = [&](eawr::campaign::GameSession& session) {
            session.set_story_identities({{alpha, "Alpha"}, {beta, "Beta"}}, {}, {}, {});
            take(session.install_story({}, {{1, "s.xml"}}, {sub("S.xml", 1, {
                make("START", "STORY_ELAPSED", {"1"}),
                trig("A", {{"START"}}, "PLANET_FACTION", {"Beta"}, {"Copper"}),
                trig("B", {{"START"}}, "CHANGE_OWNER", {"Alpha"}, {"Copper"})})}));
            take(eawr::campaign::bind_story_rewards(session, plan, data));
            observe(session);
            for (int i = 0; i < 30; ++i) take(session.step(executor));
            const bool beta_first = !views.empty() && std::get<0>(views.front()) == beta;
            const auto first = beta_first ? beta : alpha, second = beta_first ? alpha : beta;
            const auto owner = beta_first ? 2U : 1U;
            const auto paid = sec(beta_first ? 325 : 300);
            expect(views == Views{{first, owner, sec(250), sec(7500)}, {first, owner, paid, sec(7500)},
                                  {second, 1, paid, sec(10000)}, {second, 1, sec(375), sec(10000)}},
                "one event's two rewards each tell their count and bonus against their own account and cap");
        };
        auto pair = take(eawr::campaign::GameSession::create(scripted));
        two_rewards(pair);
        const auto live_views = views;
        auto pair_copy = take(eawr::campaign::GameSession::from_replay(pair.record()));
        two_rewards(pair_copy);
        expect(views == live_views && pair.state_sha256() == pair_copy.state_sha256(),
            "the two rewards repeat the same listener views and leave the same world");

        auto computer = scripted;
        computer.observer.reset();
        computer.seats.front().kind = gc::SeatKind::ai;
        computer.seats.front().human_side_id = 0;
        computer.production->players.front() = {1, false, true, false, {}, {}, {}, {}, {}, {}};
        computer.fiscal->players.front().positive_credit_multiplier = sec(2);
        auto ai = take(eawr::campaign::GameSession::create(computer));
        take(bind_script(ai));
        take(ai.configure_native_replay_owners([&](gc::GalacticSession& world) {
            auto batch = take(world.begin_native_actions(8));
            take(batch.stage_script_planet_owner(alpha, 1, gc::NativeEffectKind::story_reward,
                eawr::campaign::story_planet_site_journal(1, alpha), eawr::campaign::story_planet_departure_journal(2, alpha)));
            return world.commit_native_actions(batch, false, true);
        }));
        expect(ai.galaxy().snapshot()->player_economy()->players.front().credits == sec(350),
            "the computer player's positive credit multiplier applies exactly once");

        // A non-resident story script commits after the world step. Let the session
        // advance both clocks so that this last barrier belongs to the recording.
        const auto host_script = [&](eawr::campaign::GameSession& session, bool playback) {
            namespace auth = eawr::script::authoritative;
            auto* host = install_host(session);
            host->set_story_command_committer([host, playback, give_planets](auth::ServiceReport&) {
                auto& world = host->parent_world();
                if (playback) return world.deliver_script_conquests(world.running_author());
                return give_planets(world);
            });
        };
        auto post_step = take(eawr::campaign::GameSession::create(scripted));
        host_script(post_step, false);
        const auto post_tick = take(post_step.step(executor));
        expect(names(post_tick.story_triggers) == given && post_tick.story_notices.size() == 4
            && post_tick.galaxy->player_economy()->players[0].credits == sec(375),
            "a hosted script tells and pays both transfers after the world step");
        const auto post_log = post_step.record();
        expect(post_log.final_tick_count == 1 && post_log.native_effects.size() == 6
            && std::ranges::all_of(post_log.native_effects, [&](const auto& entry) {
                return entry.phase == gc::NativeEffectPhase::barrier && entry.frontier == post_log.final_tick_count;
            }), "the last script service writes at the session's completed frontier");
        auto post_copy = take(eawr::campaign::GameSession::from_replay(take(gc::parse_replay(take(gc::write_replay(post_log))))));
        host_script(post_copy, true);
        const auto post_repeated = take(post_copy.step(executor));
        expect(names(post_repeated.story_triggers) == given && post_repeated.story_notices.size() == 4
            && post_copy.state_sha256() == post_step.state_sha256(),
            "the final script barrier replays once with the same order, balances and state");

        gc::GalacticReplay legacy{scripted, 1, {}};
        legacy.native_effects = {
            {0, 1, gc::NativeEffectPhase::barrier, gc::NativeEffectKind::story_reward,
                eawr::campaign::story_planet_site_journal(1, alpha)},
            {0, 2, gc::NativeEffectPhase::barrier, gc::NativeEffectKind::story_reward,
                eawr::campaign::story_planet_departure_journal(2, alpha)}};
        const auto bytes = take(gc::write_replay(legacy));
        auto silent = take(eawr::campaign::GameSession::from_replay(take(gc::parse_replay(bytes))));
        take(bind_script(silent));
        watch_bonus(silent, "ONCE");
        const auto old_tick = take(silent.step(executor));
        expect(bonuses.empty(), "an unmarked script transfer sends no bonus feedback");
        expect(old_tick.story_notices.empty() && old_tick.story_triggers.empty()
            && old_tick.galaxy->planets()[site].owner == 1 && old_tick.galaxy->player_economy()->players[0].credits == sec(250)
            && old_tick.galaxy->control()->captured_types.empty() && take(gc::write_replay(silent.record())) == bytes,
            "the original site entry changes ownership without notices, payment, history or byte changes");
        for (const auto size : {12U, 14U, 15U}) {
            auto invalid = legacy;
            invalid.native_effects.front().payload.resize(size, 2); // 14 is the right length with a wrong marker
            auto broken = take(eawr::campaign::GameSession::from_replay(invalid));
            take(bind_script(broken));
            const auto refused = broken.step(executor);
            expect(!refused && refused.error().message.find(size == 14 ? "marker" : "length") != std::string::npos,
                "a malformed script site entry fails with the reason");
        }

        // A transfer during the world step takes the same site, outside the reward service.
        auto ordered = take(eawr::campaign::GameSession::create(setup));
        bind(ordered, true);
        take(ordered.submit(gc::GameCommand{{0, {1}, 1}, gc::DebugSetPlanetOwner{theirs->id, 1}}));
        const auto first = take(ordered.step(executor));
        const Names transfer{"BASE", "CONQUEST", "COUNT"};
        if (names(first.story_triggers) != transfer) {
            std::cerr << "transfer:";
            for (const auto& event : first.story_triggers) std::cerr << ' ' << event.event;
            std::cerr << '\n';
        }
        expect(names(first.story_triggers) == transfer,
            "WST-32/34 a transfer in the step tells the loss before conquest and does not repeat it");
        auto ordered_copy = take(eawr::campaign::GameSession::from_replay(ordered.record()));
        bind(ordered_copy, true);
        expect(names(take(ordered_copy.step(executor)).story_triggers) == names(first.story_triggers)
            && ordered_copy.state_sha256() == ordered.state_sha256(), "the step transfer replays in the same order");
        // Older recordings put this loss in round zero, after both ownership notices. Perpetual
        // listeners on two plots expose a duplicate even when a one-shot event would hide it.
        auto older = ordered.recording();
        const auto round_zero = [](gc::PlanetId planet, gc::PlayerId owner) {
            gc::NativeEffect change{1, 1, gc::NativeEffectPhase::barrier, gc::NativeEffectKind::story_changes, {}};
            for (const auto word : std::array<std::uint64_t, 5>{0, 0, 1, planet, owner})
                for (unsigned shift = 0; shift < 64; shift += 8) change.payload.push_back(static_cast<std::uint8_t>(word >> shift));
            return change;
        };
        older.commands.native_effects = {round_zero(theirs->id, theirs->owner)};
        older.commands.native_authors.clear();
        for (const bool marked : {false, true}) {
            if (marked) older.commands.native_authors = {{1, 1, {gc::NativeWriter::story, 0}}};
            auto old = take(marked ? eawr::campaign::GameSession::from_recording(older, {}, {}, eawr::campaign::ScriptRequirement::none)
                                   : eawr::campaign::GameSession::from_replay(older.commands));
            auto base = listen("BASE", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}, {"FILTER_ENEMY_ONLY"}});
            base.perpetual = true;
            auto second = base; second.name = "OWN_BASE"; second.params[2] = {"FILTER_FRIENDLY_ONLY"};
            std::vector<st::SubPlotDef> listeners{
                sub("S.xml", 1, {base, listen("CONQUEST", "STORY_CONQUER", {{"Alpha"}}),
                    listen("COUNT", "STORY_CONQUER_COUNT", {{"1"}}),
                    after("CONQUEST", listen("TOO_LATE", "STORY_DESTROY_BASE", {{"Alpha"}, {"SPACE"}}))}),
                sub("P2.xml", 2, {second})};
            old.set_story_identities({{theirs->id, "Alpha"}}, {}, {}, {});
            st::Config config; config.relations[{1, 2}] = st::Config::Relation::enemy;
            take(old.install_story(config, {{1, "s.xml"}, {2, "p2.xml"}}, std::move(listeners)));
            auto heard = names(take(old.step(executor)).story_triggers);
            expect(heard.size() == 5 && heard[0] == "CONQUEST" && heard[1] == "COUNT"
                && std::count(heard.begin(), heard.end(), "BASE") == 1
                && std::count(heard.begin(), heard.end(), "OWN_BASE") == 1
                && std::count(heard.begin(), heard.end(), "TOO_LATE") == 1,
                "old round-zero recordings tell both plots once after conquest, including the listener it armed");
        }

        const auto& other = setup.planets.back();
        expect(other.id != theirs->id, "a second planet for an unrelated journal entry");
        older.commands.native_effects = {round_zero(other.id, other.owner)};
        auto unrelated = take(eawr::campaign::GameSession::from_replay(older.commands));
        bind(unrelated, true);
        expect(names(take(unrelated.step(executor)).story_triggers) == transfer,
            "a round-zero loss elsewhere leaves the transferred planet's early notice intact");

        auto twice = take(eawr::campaign::GameSession::create(setup));
        bind(twice, true);
        take(twice.submit(gc::GameCommand{{0, {1}, 1}, gc::DebugSetPlanetOwner{theirs->id, 1}}));
        take(twice.submit(gc::GameCommand{{0, {1}, 2}, gc::DebugSetPlanetOwner{theirs->id, 2}}));
        const auto both = take(twice.step(executor));
        expect(names(both.story_triggers) == transfer && both.story_notices.size() == 4,
            "two transfers of one planet broadcast twice but consume its starting base just once");
        auto twice_copy = take(eawr::campaign::GameSession::from_replay(twice.record()));
        bind(twice_copy, true);
        expect(names(take(twice_copy.step(executor)).story_triggers) == transfer && twice_copy.state_sha256() == twice.state_sha256(),
            "the two transfers replay with one loss");

        auto rebuilt = take(eawr::campaign::GameSession::create(replacement));
        rebuild(rebuilt);
        take(rebuilt.submit(gc::GameCommand{{0, {1}, 1}, gc::DebugSetPlanetOwner{theirs->id, 1}}));
        const auto replaced = take(rebuilt.step(executor));
        expect(names(replaced.story_triggers) == transfer
            && replaced.galaxy->control()->planets[theirs - setup.planets.begin()].starbase == gc::ControlBase{1, 2},
            "an immediate replacement by the new owner does not hide the old owner's starbase loss");
        auto rebuilt_copy = take(eawr::campaign::GameSession::from_replay(rebuilt.record()));
        rebuild(rebuilt_copy);
        expect(names(take(rebuilt_copy.step(executor)).story_triggers) == transfer && rebuilt_copy.state_sha256() == rebuilt.state_sha256(),
            "the replacement replays with the same loss before ownership");
        auto game = take(eawr::campaign::GameSession::create(setup));
        bind(game);
        std::vector<Names> steps; std::vector<std::string> told, hashes;
        for (int i = 0; i < 60; ++i) { // the last step takes the planet: a recording may end there
            const auto tick = take(game.step(executor));
            if (i == 29) expect(!game.story_engine()->triggered("S.xml", "LATE_RICH"),
                "WST-20 the listener armed by PAY misses that reward's own payment");
            if (!tick.story_triggers.empty()) steps.push_back(names(tick.story_triggers));
            std::string row; for (const auto& name : names(tick.story_triggers)) row += name + ' ';
            told.push_back(std::move(row)); hashes.push_back(game.state_sha256());
        }
        // Even a zero first-capture award credits the account and reports its current balance.
        const std::vector<Names> expected{{"RICH", "PAY"}, {"BASE", "CONQUEST", "COUNT", "LATE_RICH", "TAKE"}};
        expect(steps == expected,
            "WST-20/32/34 each reward tells its changes, with the old owner's base loss before both conquest notices");
        expect(!game.story_engine()->triggered("S.xml", "LATE_BASE"),
            "WST-20 the listener armed by TAKE misses the loss");
        expect(!game.story_engine()->triggered("S.xml", "TOO_LATE"),
            "a listener armed by conquest misses the loss that preceded it");
        if (steps != expected) for (std::size_t i = 0; i < told.size(); ++i)
            if (!told[i].empty()) std::cerr << "step " << i << ": " << told[i] << '\n';
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == Fixed::from_raw(2500 * Fixed::scale),
            "WGEP-126: the lost planet lowered the cap and cut the balance, which told no plot");
        auto copy = take(eawr::campaign::GameSession::from_replay(game.record()));
        bind(copy);
        bool same = true;
        for (std::size_t i = 0; i < told.size() && same; ++i) {
            const auto tick = take(copy.step(executor));
            std::string row; for (const auto& name : names(tick.story_triggers)) row += name + ' ';
            same = row == told[i] && copy.state_sha256() == hashes[i];
            if (!same) std::cerr << "replay step " << i << ": '" << row << "' for '" << told[i] << "'\n";
        }
        expect(same, "a replay tells the plots the same in the same order, with the same hash after every step");
        digests.push_back(game.state_sha256());
    }
    for (const auto& digest : digests) expect(digest == digests.front(), "1/2/4/8 workers keep equal digests");
}

void counters_save_and_digest() {
    const auto plots = [] {
        return std::vector<st::SubPlotDef>{sub("S.xml", 1, {counting("WIN3", "STORY_WIN_BATTLES", {{"3"}, {"SPACE"}}),
            counting("COUNT", "STORY_CONQUER_COUNT", {{"2"}}), counting("QUIET", "STORY_TECH_LEVEL", {{"9"}})})};
    };
    auto a = engine(plots());
    const auto untouched = a.digest();
    take(a.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::ground)));
    expect(a.digest() == untouched && a.state().counters.empty(), "a notice no event counts leaves the state, and so the digest, as it was");
    take(a.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    take(a.notify(std::nullopt, st::ConquestCountNotice{"A", 0}));
    expect(a.digest() != untouched && a.state().counters.size() == 2, "a counting event adds a sparse row and moves the digest");
    expect(a.state().counters[0].event == "COUNT" && a.state().counters[1].event == "WIN3", "rows are sorted by event name");
    auto b = engine(plots());
    take(b.restore(a.state()));
    expect(a.digest() == b.digest(), "a restored engine has the same digest with its counters");
    for (auto* each : {&a, &b}) {
        take(each->notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
        take(each->notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
        take(each->notify(std::nullopt, st::ConquestCountNotice{"B", 0}));
    }
    expect(names(a.take_triggered()) == names(b.take_triggered()) && a.triggered("S.xml", "WIN3") && b.triggered("S.xml", "COUNT")
        && a.digest() == b.digest() && a.state().counters.empty(), "both engines count on from the saved values and fire together");
    auto duplicate = a.state(); duplicate.counters = {{"S.xml", "COUNT", {1}}, {"S.xml", "COUNT", {2}}};
    auto d = engine(plots());
    expect(!d.restore(duplicate), "two counter rows for one event are refused (the key must be unique, not the whole row)");
    auto bad = a.state(); bad.counters = {{"S.xml", "QUIET", {1}}};
    auto c = engine(plots());
    expect(!c.restore(bad), "a counter row for an event that does not count is refused");
    bad.counters = {{"S.xml", "WIN3", {1}}, {"S.xml", "COUNT", {1}}};
    expect(!c.restore(bad), "unsorted counter rows are refused");
    bad.counters = {{"S.xml", "GHOST", {1}}};
    expect(!c.restore(bad), "a counter row for an unknown event is refused");
}

void counter_restart_after_lua_edit() {
    // WST-56: an Event_Param edit restarts the count of that event.
    auto e = engine({sub("S.xml", 1, {counting("WIN3", "STORY_WIN_BATTLES", {{"3"}, {"SPACE"}})})});
    take(e.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    take(e.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    expect(e.state().counters.size() == 1 && e.state().counters[0].values[0] == 2, "two of three counted");
    st::PlotCommand edit; edit.op = st::PlotCommand::Op::event_param; edit.subplot = "S.xml"; edit.event = "WIN3"; edit.index = 0; edit.values = {"2"};
    take(e.apply(edit));
    expect(e.state().counters.empty(), "the edit drops the running count");
    take(e.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    take(e.notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    expect(e.triggered("S.xml", "WIN3"), "and the event now fires at the edited count of two");
}

void counters_in_the_game_checkpoint() {
    // The counter tail follows the edit and flag tails: absent for a game that counts nothing (the old bytes), present
    // and restored for one that is part-way through a count. The engine is reached through the session's own pointer.
    const auto setup = session_setup();
    const auto ids = cp::game_identities(setup);
    const auto plots = [] {
        return std::vector<st::SubPlotDef>{sub("C.xml", 1, {counting("WIN3", "STORY_WIN_BATTLES", {{"3"}, {"SPACE"}})})};
    };
    const auto records = std::vector<st::PlotRecord>{{1, "p1.xml"}};
    eawr::platform::ThreadWorkerAdapter executor(1);
    cp::GameLoadOptions options;
    options.configure_session = [&](eawr::campaign::GameSession& fresh) { return fresh.install_story({}, records, plots()); };
    auto game = take(eawr::campaign::GameSession::create(setup));
    take(game.install_story({}, records, plots()));
    for (int i = 0; i < 3; ++i) static_cast<void>(take(game.step(executor)));
    const auto plain = take(cp::save_game_checkpoint(game, ids));
    auto* engine_of = const_cast<st::Engine*>(game.story_engine()); // test-only: the session has no public notice entry
    take(engine_of->notify(1, battle(st::Battle::won, "Alpha", st::BaseKind::space)));
    const auto counted = take(cp::save_game_checkpoint(game, ids));
    expect(counted.size() > plain.size(), "a part-way count adds the counter tail to the checkpoint");
    auto restored = take(cp::load_game_checkpoint(counted, ids, options, executor));
    expect(restored.session.story_engine()->state().counters == game.story_engine()->state().counters && !game.story_engine()->state().counters.empty(),
        "the counter rows come back");
    expect(restored.session.story_engine()->digest() == game.story_engine()->digest(), "with the same plot digest");
    expect(take(cp::save_game_checkpoint(restored.session, ids)) == counted, "and the restored session saves the same bytes");
    auto earlier = take(cp::load_game_checkpoint(plain, ids, options, executor));
    expect(earlier.session.story_engine()->state().counters.empty(), "a save without the tail loads with no counters");
}

// ---- WST-108..111: story speech ----------------------------------------------------------------------------------

st::Config speech_table() {
    st::Config config;
    config.speech = {{"LINE_A", "Line_A"}, {"LINE_B", "Line_B"}, {"LINE_C", "Line_C"}, {"LINE_D", "Line_D"}};
    return config;
}

// The engine's queue: unknown names queue nothing, a known one keeps the table's spelling, only the front line finishes, a kill
// takes every line and is counted, and STORY_SPEECH_DONE fires the events that list the finished name (case-insensitive).
void speech_queue() {
    const auto plots = [] {
        return std::vector<st::SubPlotDef>{sub("S.xml", 1, {make("DONE_A", "STORY_SPEECH_DONE", {"line_a"}), trig("AFTER_A", {{"DONE_A"}}, "CREDITS", {"1"}),
            make("DONE_B", "STORY_SPEECH_DONE", {"other", "LINE_B"})})};
    };
    auto e = engine(plots(), speech_table());
    for (const auto& row : e.unavailable()) expect(row.what != "STORY_SPEECH_DONE", "WST-109 STORY_SPEECH_DONE has an evaluator");
    const auto untouched = e.digest();
    expect(!e.queue_speech(1, "Line_X") && e.speech() == st::SpeechQueue{} && e.digest() == untouched,
        "WST-108 an unknown speech name queues nothing and changes nothing");
    const auto a = e.queue_speech(1, "line_a");
    const auto b = e.queue_speech(2, "LINE_B");
    expect(a && b && a->line == 1 && a->owner == 1 && a->name == "Line_A" && b->line == 2 && b->owner == 2 && b->name == "Line_B",
        "WST-108 a known name is queued as the table writes it, with increasing ids and the queuing owner");
    expect(e.digest() != untouched, "the queue joins the plot digest");
    expect(!e.finish_speech(2) && e.speech().lines.size() == 2, "WST-109 only the front line can finish");
    const auto finished = e.finish_speech(1);
    expect(finished && finished->name == "Line_A" && e.speech().lines.size() == 1 && !e.finish_speech(1), "the front line finishes once");
    take(e.notify(std::nullopt, st::TextNotice{st::Text::speech_done, finished->name, std::nullopt}));
    expect(names(e.take_triggered()) == Names{"AFTER_A"} && e.triggered("S.xml", "DONE_A") && !e.triggered("S.xml", "DONE_B"),
        "WST-109/111 the finished name fires the events that list it, case-insensitively, and no other");
    const auto killed = e.kill_speech();
    expect(killed.size() == 1 && killed.front().line == 2 && e.speech().lines.empty() && e.speech().kills == 1 && e.speech().issued == 2,
        "WST-74 a kill takes every queued line and is counted");
    expect(e.kill_speech().empty() && e.speech().kills == 2, "a kill of an empty queue takes nothing and is still counted");
    static_cast<void>(e.queue_speech(1, "Line_C"));
    auto other = engine(plots(), speech_table());
    take(other.restore(e.state()));
    expect(other.speech() == e.speech() && other.digest() == e.digest(), "WST-110 the queue comes back from a save");
    auto broken = e.state();
    broken.speech.lines = {{3, 1, "Line_C"}, {3, 1, "Line_D"}};
    expect(!other.restore(broken), "saved lines need increasing ids");
    broken.speech.lines = {{4, 1, "Line_C"}};
    expect(!other.restore(broken), "a saved line cannot be newer than the last id issued");
}

// WST-111/112: STORY_GENERIC, STORY_BUY_BLACK_MARKET and STORY_GALACTIC_SABOTAGE use the string evaluator; STORY_CORRUPTION_CHANGED
// needs a listed planet and the notice's kind, or CORRUPTION_ANY for any kind but none.
void text_and_corruption_events() {
    const auto corruption = [](const char* name, std::vector<std::string> planets, std::vector<std::string> kind = {}) {
        auto e = make(name, "STORY_CORRUPTION_CHANGED", std::move(planets));
        e.params[1] = std::move(kind);
        return e;
    };
    auto f = engine({sub("S.xml", 1, {make("GEN", "STORY_GENERIC", {"Open_Black_Market_Menu"}), make("BUY", "STORY_BUY_BLACK_MARKET", {"disruptor_tech"}),
        make("SAB", "STORY_GALACTIC_SABOTAGE", {"Hutt_Ground_Base_Shield"}), corruption("ANY", {"Kuat"}),
        corruption("PIR", {"Shola", "Mandalore"}, {"PIRACY"}), corruption("NONE", {"Kuat"}, {"CORRUPTION_NONE"}),
        corruption("ODD", {"Taris"}, {"piracy"}), // not in the table as spelled: reads as INTIMIDATION (WST-08)
        corruption("NOWHERE", {}), make("DONE", "STORY_CORRUPTION_TACTICAL_COMPLETE", {"Kuat"})})});
    for (const auto& row : f.unavailable())
        expect(row.what.rfind("STORY_CORRUPTION", 0) != 0 && row.what != "STORY_GENERIC" && row.what != "STORY_BUY_BLACK_MARKET"
            && row.what != "STORY_GALACTIC_SABOTAGE", "WST-111/112 these event types have evaluators");
    take(f.notify(std::nullopt, st::TextNotice{st::Text::generic, "open_black_market_menu", std::nullopt}));
    take(f.notify(std::nullopt, st::TextNotice{st::Text::black_market, "Disruptor_Tech", std::nullopt}));
    take(f.notify(std::nullopt, st::TextNotice{st::Text::sabotage, "Hutt_Ground_Base_Shield", std::nullopt}));
    expect(f.triggered("S.xml", "GEN") && f.triggered("S.xml", "BUY") && f.triggered("S.xml", "SAB"),
        "WST-111 a generic notice, a purchase and a sabotage fire the events that list their names");
    const auto corrupt = [&](std::string planet, std::string kind, st::Corruption what = st::Corruption::changed) {
        take(f.notify(std::nullopt, st::CorruptionNotice{what, std::move(planet), std::move(kind)}));
    };
    corrupt("Kuat", "CORRUPTION_NONE");
    expect(f.triggered("S.xml", "NONE") && !f.triggered("S.xml", "ANY"), "WST-112 a removed corruption fires CORRUPTION_NONE, not the default ANY");
    corrupt("Shola", "CORRUPTION_RACKETEERING");
    expect(!f.triggered("S.xml", "PIR"), "another kind does not fire");
    corrupt("mandalore", "CORRUPTION_PIRACY");
    expect(f.triggered("S.xml", "PIR"), "the listed kind on a listed planet fires");
    corrupt("Kuat", "CORRUPTION_BLACK_MARKET");
    expect(f.triggered("S.xml", "ANY") && !f.triggered("S.xml", "DONE"), "an absent kind is CORRUPTION_ANY; a change is not a mission completion");
    corrupt("Taris", "CORRUPTION_PIRACY");
    expect(!f.triggered("S.xml", "ODD"), "a keyword spelled outside the table reads as INTIMIDATION");
    corrupt("Taris", "CORRUPTION_INTIMIDATION");
    expect(f.triggered("S.xml", "ODD") && !f.triggered("S.xml", "NOWHERE"), "and fires for it; an empty planet list never fires");
    corrupt("Kuat", "CORRUPTION_PIRACY", st::Corruption::complete);
    expect(f.triggered("S.xml", "DONE"), "a corruption mission's completion uses the same test");
}

// WST-115/46/62: STORY_VICTORY fires for its own faction only; a forced trigger fires an event whatever its prerequisites and
// runs its dependants; set_flag writes the flag table. Together they are a skipped mission's winning path (WST-116).
void victory_and_forced_triggers() {
    st::Config config;
    config.factions = {{"UNDERWORLD", 1}, {"EMPIRE", 2}};
    auto e = engine({sub("M.xml", 1, {make("LUA_WIN", "STORY_AI_NOTIFICATION"), trig("WIN", {{"LUA_WIN"}}, "VICTORY", {"Underworld"}),
        trig("FLAG", {{"WIN"}}, "SET_FLAG", {"Mission_Win"}, {"1"}), make("VIC_U", "STORY_VICTORY", {"underworld"}),
        make("VIC_E", "STORY_VICTORY", {"Empire"}), make("VIC_X", "STORY_VICTORY", {"Nobody"})})}, config);
    for (const auto& row : e.unavailable()) expect(row.what != "STORY_VICTORY", "WST-115 STORY_VICTORY has an evaluator");
    expect(take(e.force_trigger("M.xml", "WIN")) && e.triggered("M.xml", "WIN") && e.flag("Mission_Win") == std::optional<std::int64_t>(1),
        "WST-46 a forced trigger ignores the prerequisites and runs the dependants (the win flag is set)");
    st::BattleNotice won; won.kind = st::Battle::victory; won.faction = "UNDERWORLD";
    take(e.notify(std::nullopt, won));
    expect(e.triggered("M.xml", "VIC_U") && !e.triggered("M.xml", "VIC_E") && !e.triggered("M.xml", "VIC_X"),
        "WST-115 the winner's STORY_VICTORY fires (case-insensitive), another faction's and an unknown faction's do not");
    e.set_flag("other", 5);
    expect(e.flag("OTHER") == std::optional<std::int64_t>(5), "WST-62 set_flag writes the table under the upper-cased name");
    expect(!e.force_trigger("M.xml", "NOPE"), "an unknown event cannot be forced");
}

// WGT-31: SET_SANDBOX_OBJECTIVES writes the battle's objective text and winner into the objectives plot before the objective
// events that follow it in the same chain read them; the plot's other STORY_VICTORY (no faction) never fires. Without that
// plot the reward is diagnosed and changes nothing.
void sandbox_objectives() {
    const auto plot = [] {
        auto complete = make("OBJ_1_COMPLETE", "STORY_VICTORY", {}, {{"OBJ_1"}});
        complete.reward_type = "OBJECTIVE_COMPLETE";
        auto failed = make("OBJ_1_FAILED", "STORY_VICTORY", {}, {{"OBJ_1"}});
        failed.reward_type = "OBJECTIVE_FAILED";
        auto display = make("DISPLAY", "STORY_ELAPSED", {"0"});
        display.reward_type = "ENABLE_OBJECTIVE_DISPLAY";
        auto set = make("SET", "STORY_ELAPSED", {"2"});
        set.reward_type = "SET_SANDBOX_OBJECTIVES";
        return sub("sandbox_standard.xml", 1, {display, set, trig("OBJ_1", {{"SET"}}, "ADD_OBJECTIVE"), complete, failed});
    };
    st::Config config;
    config.tactical_plot = true;
    config.factions = {{"EMPIRE", 2}, {"UNDERWORLD", 1}};
    using Op = st::PlotCommand::Op;
    config.sandbox_objectives = {{Op::reward_param, "sandbox_standard.xml", "OBJ_1", 0, {"TEXT_TACTICAL_PRIMARY_SPACE_DEFEND"}},
        {Op::reward_param, "sandbox_standard.xml", "OBJ_1_COMPLETE", 0, {"TEXT_TACTICAL_PRIMARY_SPACE_DEFEND"}},
        {Op::event_param, "sandbox_standard.xml", "OBJ_1_COMPLETE", 0, {"UNDERWORLD"}}};
    auto e = engine({plot()}, config);
    take(e.service(sec(0), false));
    expect(names(e.take_triggered()) == Names{"DISPLAY"}, "WGT-31: the objectives display is enabled at the battle's start");
    take(e.service(sec(1), false));
    expect(e.take_triggered().empty(), "WGT-31: no objective before two seconds");
    take(e.service(sec(2), false));
    const auto set = e.take_triggered();
    expect(names(set) == Names{"SET", "OBJ_1"} && set[0].engine_applied && !set[1].reward_params[0].empty()
            && set[1].reward_params[0].front() == "TEXT_TACTICAL_PRIMARY_SPACE_DEFEND",
        "WGT-31: at two seconds the objectives are set and the win objective, added in the same chain, carries its text");
    st::BattleNotice won; won.kind = st::Battle::victory; won.faction = "EMPIRE";
    take(e.notify(std::nullopt, won));
    expect(e.take_triggered().empty(), "WGT-31: another faction's win completes nothing, and the objective's failure never fires");
    won.faction = "UNDERWORLD";
    take(e.notify(std::nullopt, won));
    const auto done = e.take_triggered();
    expect(names(done) == Names{"OBJ_1_COMPLETE"} && !done[0].reward_params[0].empty()
            && done[0].reward_params[0].front() == "TEXT_TACTICAL_PRIMARY_SPACE_DEFEND",
        "WGT-31: the local faction's win completes the objective by its text");
    auto restored = engine({plot()}, config);
    take(restored.restore(e.state()));
    expect(restored.definitions()[0].events[3].params[0] == std::vector<std::string>{"UNDERWORLD"},
        "WGT-31: the objectives written into the plot are saved with it");
    auto bare = engine({plot()}, st::Config{});
    take(bare.service(sec(0), false)); take(bare.service(sec(2), false));
    const auto plain = bare.take_triggered();
    expect(names(plain) == Names{"DISPLAY", "SET", "OBJ_1"} && plain[2].reward_params[0].empty()
            && std::any_of(bare.diagnostics().begin(), bare.diagnostics().end(), [](const auto& row) { return row.what == "SET_SANDBOX_OBJECTIVES"; }),
        "WGT-31: without an objectives plot SET_SANDBOX_OBJECTIVES is diagnosed and fills nothing in");
}

// WST-118: which landings an armed STORY_DEPLOY or STORY_LAND_ON event with a LINK_TACTICAL reward takes over. A deploy event
// needs its planet (parameter 2) and, when an object is named, one of its heroes (parameter 1, case-insensitive); the planet
// alone (no object) is the refused-invasion question. STORY_LAND_ON is asked only with `land_on` and needs its planet. An
// event that is not armed, one with another reward, and one with an empty planet list never take a landing over.
void landing_takeover() {
    const auto linked = [](std::string name, std::string type, std::vector<std::string> p1, std::vector<std::string> p2,
                            std::vector<std::vector<std::string>> prereqs = {}, std::string reward = "LINK_TACTICAL") {
        auto event = make(std::move(name), std::move(type), std::move(p1), std::move(prereqs));
        event.params[1] = std::move(p2);
        event.reward_type = std::move(reward);
        return event;
    };
    auto e = engine({sub("S.xml", 1, {linked("DEPLOY", "STORY_DEPLOY", {"Tyber_Zann_Team"}, {"Saleucami"}),
        linked("LAND", "STORY_LAND_ON", {"Hypori"}, {}), linked("NO_PLANET", "STORY_DEPLOY", {"Urai_Fen"}, {}),
        linked("WAITING", "STORY_DEPLOY", {"Urai_Fen"}, {"Kessel"}, {{"NEVER"}}), make("NEVER", "STORY_CLICK_GUI", {"b_never"}),
        linked("OTHER_REWARD", "STORY_DEPLOY", {"Urai_Fen"}, {"Ryloth"}, {}, "CREDITS")})});
    expect(e.landing_blocked("Saleucami", "tyber_zann_team", false), "WST-118 a deploy event takes over its hero's landing (case-insensitive)");
    expect(!e.landing_blocked("Saleucami", "Urai_Fen", false), "WST-118 another hero's landing is not taken over");
    expect(e.landing_blocked("saleucami", std::nullopt, false), "WST-118 the planet alone matches a deploy event (the invasion bounce)");
    expect(e.landing_blocked("Hypori", std::nullopt, true) && !e.landing_blocked("Hypori", std::nullopt, false),
        "WST-118 STORY_LAND_ON is asked only when land-on events count");
    expect(!e.landing_blocked("Naboo", "Urai_Fen", true), "WST-118 an empty planet list never takes a landing over");
    expect(!e.landing_blocked("Kessel", "Urai_Fen", false), "WST-118 an event that is not armed does not take a landing over");
    expect(!e.landing_blocked("Ryloth", "Urai_Fen", false), "WST-118 only a LINK_TACTICAL reward takes a landing over");
}

// WST-116 (owner decision 2026-12-01): a land mission is played as won by the story owner's side, not always by its attacker.
// The Empire campaign's Carida mission has the Rebels attack and the Empire defend; its campaign waits for the win flag that only
// the Empire's STORY_VICTORY sets, so an attacker win would stall it. The plot owner here plays the Empire, first defending, then
// attacking; in both the Empire's winning path runs and the Rebels' does not.
void land_mission_owner_side() {
    const auto mission = [] {
        auto empire_flag = make("VIC_E", "STORY_VICTORY", {"Empire"});
        empire_flag.reward_type = "SET_FLAG"; empire_flag.reward_params[0] = {"Mission_Win"}; empire_flag.reward_params[1] = {"1"};
        auto rebel_flag = make("VIC_R", "STORY_VICTORY", {"Rebel"});
        rebel_flag.reward_type = "SET_FLAG"; rebel_flag.reward_params[0] = {"Rebel_Win"}; rebel_flag.reward_params[1] = {"1"};
        return std::vector<st::SubPlotDef>{sub("M.xml", 1, {make("LUA_WIN", "STORY_AI_NOTIFICATION"), make("LUA_LOSE", "STORY_AI_NOTIFICATION"),
            trig("WIN_E", {{"LUA_WIN"}}, "VICTORY", {"Empire"}), trig("LOSE_R", {{"LUA_LOSE"}}, "VICTORY", {"Rebel"}),
            trig("WIN_FLAG", {{"WIN_E"}}, "SET_FLAG", {"Empire_Path"}, {"1"}), trig("LOSE_FLAG", {{"LOSE_R"}}, "SET_FLAG", {"Rebel_Path"}, {"1"}),
            empire_flag, rebel_flag})};
    };
    const auto campaign = [](const char* attacker, const char* defender) {
        auto link = make("GO", "STORY_CLICK_GUI", {"b_go"});
        link.reward_type = "LINK_TACTICAL";
        link.reward_params[0] = {"Carida"}; link.reward_params[1] = {"LAND"}; link.reward_params[2] = {attacker};
        link.reward_params[3] = {"mission.ted"}; link.reward_params[4] = {defender}; link.reward_params[6] = {"M.xml"};
        return std::vector<st::SubPlotDef>{sub("C.xml", 1, {link})};
    };
    st::Config config;
    config.factions = {{"EMPIRE", 1}, {"REBEL", 2}};
    for (const auto& [attacker, defender, label] : {std::tuple{"Rebel", "Empire", "the plot owner defends"},
             std::tuple{"Empire", "Rebel", "the plot owner attacks"}}) {
        eawr::platform::ThreadWorkerAdapter executor(1);
        auto game = take(eawr::campaign::GameSession::create(session_setup()));
        game.set_story_identities({}, {{1, "Empire"}, {2, "Rebel"}}, {}, {});
        take(game.install_story(config, {{1, "c.xml"}}, campaign(attacker, defender)));
        game.set_story_missions({{"M.XML", mission()}});
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, 1}, gc::GuiClick{"b_go"}}));
        std::vector<std::string> notes;
        for (int i = 0; i < 2; ++i)
            for (const auto& row : take(game.step(executor)).diagnostics) notes.push_back(row.message);
        const auto& story = *game.story_engine();
        expect(story.triggered("C.xml", "GO"), std::string("WST-116 the land LINK_TACTICAL fires: ") + label);
        expect(story.flag("Empire_Path") == std::optional<std::int64_t>(1) && story.flag("Mission_Win") == std::optional<std::int64_t>(1),
            std::string("WST-116 the owner's side wins: its VICTORY path and its STORY_VICTORY set their flags; ") + label);
        expect(!story.flag("Rebel_Path") && !story.flag("Rebel_Win"),
            std::string("WST-116 the other side's VICTORY path and STORY_VICTORY do not run; ") + label);
        expect(std::any_of(notes.begin(), notes.end(), [](const auto& text) { return text.find("WST-116") != std::string::npos; }),
            std::string("WST-116 the skip is reported; ") + label);
    }
}

// The session: SPEECH and MULTIMEDIA queue story lines, the StorySpeechDone order finishes the front one at the agreed tick, and
// a kill reports every queued line done, running the rewards that triggers before the new line is queued (WST-74).
void speech_in_the_session() {
    const auto plots = [] {
        const auto said = [](const char* name, const char* type, std::vector<std::string> p1, const char* reward, const char* line) {
            auto e = make(name, type, std::move(p1));
            e.reward_type = reward;
            e.reward_params[reward == std::string_view("MULTIMEDIA") ? 7 : 0] = {line};
            return e;
        };
        auto multimedia = said("DONE_A", "STORY_SPEECH_DONE", {"Line_A"}, "MULTIMEDIA", "Line_B");
        multimedia.reward_params[0] = {"TEXT_X"};
        multimedia.reward_params[8] = {"Tyber_Loop"};
        multimedia.reward_params[9] = {"1"};
        return std::vector<st::SubPlotDef>{sub("S.xml", 1, {said("CLICK_A", "STORY_CLICK_GUI", {"b_a"}, "SPEECH", "Line_A"), multimedia,
            said("CLICK_C", "STORY_CLICK_GUI", {"b_c"}, "SPEECH", "Line_C"), said("DONE_B", "STORY_SPEECH_DONE", {"line_b"}, "SPEECH", "Line_D"),
            make("DONE_D", "STORY_SPEECH_DONE", {"LINE_D"}), make("DONE_C", "STORY_SPEECH_DONE", {"LINE_C"}),
            said("CLICK_X", "STORY_CLICK_GUI", {"b_x"}, "SPEECH", "Unknown_Line")})};
    };
    const gc::CommandPayload done = gc::StorySpeechDone{0x0102030405060708ULL};
    const auto bytes = gc::encode_payload(done);
    expect(gc::layer_of(done) == gc::CommandLayer::session && gc::opcode_of(done) == gc::session_opcodes::story_speech_done
        && bytes.size() == 8 && gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_speech_done, bytes) == std::optional(done),
        "StorySpeechDone is a session command carrying the line id");
    auto trailing = bytes; trailing.push_back(0);
    expect(!gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_speech_done, trailing)
        && !gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_speech_done, std::vector<std::uint8_t>(8)),
        "a trailing byte or line zero is malformed");
    const gc::CommandPayload battle_done = gc::StoryBattleSpeechDone{77, 3};
    const auto battle_bytes = gc::encode_payload(battle_done);
    expect(gc::layer_of(battle_done) == gc::CommandLayer::session && gc::opcode_of(battle_done) == gc::session_opcodes::story_battle_speech_done
        && battle_bytes.size() == 16
        && gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_battle_speech_done, battle_bytes) == std::optional(battle_done),
        "WST-121: StoryBattleSpeechDone is a session command carrying the battle and the line id");
    const gc::CommandPayload escape = gc::StoryEscape{77};
    const auto escape_bytes = gc::encode_payload(escape);
    expect(gc::layer_of(escape) == gc::CommandLayer::session && gc::opcode_of(escape) == gc::session_opcodes::story_escape
        && escape_bytes.size() == 8 && gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_escape, escape_bytes) == std::optional(escape)
        && !gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_escape, std::vector<std::uint8_t>(8)),
        "WST-122: StoryEscape is a session command carrying the battle; battle zero is malformed");
    const gc::CommandPayload begin = gc::StoryLandMissionBegin{9};
    const auto begin_bytes = gc::encode_payload(begin);
    expect(gc::layer_of(begin) == gc::CommandLayer::session && gc::opcode_of(begin) == gc::session_opcodes::story_land_mission_begin
        && begin_bytes.size() == 8
        && gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_land_mission_begin, begin_bytes) == std::optional(begin)
        && !gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_land_mission_begin, std::vector<std::uint8_t>(8)),
        "WST-123: StoryLandMissionBegin is a session command carrying the mission's request; request zero is malformed");
    const gc::CommandPayload movie_done = gc::StoryMovieDone{9};
    const auto movie_bytes = gc::encode_payload(movie_done);
    expect(gc::layer_of(movie_done) == gc::CommandLayer::session && gc::opcode_of(movie_done) == 71 && movie_bytes.size() == 8
        && gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_movie_done, movie_bytes) == std::optional(movie_done)
        && !gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::story_movie_done, std::vector<std::uint8_t>(8)),
        "WST-73: StoryMovieDone is a session command carrying the movie's number; number zero is malformed");
    const auto setup = session_setup();
    const auto ids = cp::game_identities(setup);
    const std::vector<st::PlotRecord> records{{1, "p1.xml"}};
    const auto ids_of = [](const st::Engine& engine) {
        std::vector<std::uint64_t> out;
        for (const auto& line : engine.speech().lines) out.push_back(line.line);
        return out;
    };
    const auto text = [](const std::vector<eawr::campaign::GameTick>& ticks, const std::string& id, bool removal) {
        for (const auto& tick : ticks)
            for (const auto& row : tick.story_presentation) {
                const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
                if (request && request->consumer == st::Consumer::text && request->reward_name == "SCREEN_TEXT" && row.owner == 1
                    && request->parameters.size() == 7 && request->parameters[0] == id && (request->parameters[3] == "Remove") == removal) return true;
            }
        return false;
    };
    const auto movie = [](const std::vector<eawr::campaign::GameTick>& ticks, const std::vector<std::string>& parameters) {
        for (const auto& tick : ticks)
            for (const auto& row : tick.story_presentation) {
                const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
                if (request && request->consumer == st::Consumer::movie && request->reward_name == "COMMANDBAR_MOVIE" && row.owner == 1
                    && request->parameters == parameters) return true;
            }
        return false;
    };
    std::vector<std::string> finals;
    for (const unsigned workers : {1U, 4U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(game.install_story(speech_table(), records, plots()));
        const auto& engine = *game.story_engine();
        std::uint64_t sequence{};
        const auto order = [&](gc::CommandPayload payload) {
            take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, std::move(payload)}));
            std::vector<eawr::campaign::GameTick> ticks;
            for (int i = 0; i < 2; ++i) ticks.push_back(take(game.step(executor)));
            return ticks;
        };
        order(gc::GuiClick{"b_a"});
        expect(ids_of(engine) == std::vector<std::uint64_t>{1} && engine.speech().lines.front().name == "Line_A" && engine.speech().kills == 1,
            "WST-108 SPEECH kills (nothing queued yet) and queues its line");
        const auto finished = order(gc::StorySpeechDone{1});
        expect(engine.triggered("S.xml", "DONE_A") && ids_of(engine) == std::vector<std::uint64_t>{2} && engine.speech().lines.front().name == "Line_B",
            "WST-109 the finished line fires STORY_SPEECH_DONE; MULTIMEDIA speaks parameter 8");
        expect(text(finished, "TEXT_X", false) && text(finished, "TEXT_SPEECH_Line_A", true),
            "MULTIMEDIA shows parameter 1's screen text, and the finished line's TEXT_SPEECH_ text is removed");
        expect(movie(finished, {"Tyber_Loop", "1"}), "WST-48: MULTIMEDIA requests parameter 9's command-bar movie, looping by parameter 10");
        order(gc::GuiClick{"b_c"});
        expect(engine.triggered("S.xml", "DONE_B") && ids_of(engine) == (std::vector<std::uint64_t>{3, 4})
            && engine.speech().lines[0].name == "Line_D" && engine.speech().lines[1].name == "Line_C",
            "WST-74 the killed line's completion runs its reward (Line_D) before the new line (Line_C) is queued");
        order(gc::StorySpeechDone{2});
        order(gc::StorySpeechDone{4});
        expect(ids_of(engine) == (std::vector<std::uint64_t>{3, 4}), "a killed line or one behind the front changes nothing");
        cp::GameLoadOptions options;
        options.configure_session = [&](eawr::campaign::GameSession& fresh) { return fresh.install_story(speech_table(), records, plots()); };
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto restored = take(cp::load_game_checkpoint(saved, ids, options, executor));
        expect(restored.session.story_engine()->speech() == engine.speech() && restored.session.story_engine()->digest() == engine.digest(),
            "WST-110 the queued lines come back from the game checkpoint");
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "and the restored session saves the same bytes");
        const auto unknown = order(gc::GuiClick{"b_x"});
        expect(engine.triggered("S.xml", "DONE_D") && engine.triggered("S.xml", "DONE_C") && engine.speech().lines.empty(),
            "a kill reports every queued line done, in order");
        expect(std::any_of(unknown.begin(), unknown.end(), [](const auto& tick) {
            return std::any_of(tick.diagnostics.begin(), tick.diagnostics.end(), [](const auto& row) {
                return row.message.find("Unknown_Line is not in the speech table") != std::string::npos; }); }),
            "WST-108 an unknown speech name is reported and queues nothing");
        finals.push_back(game.state_sha256());
    }
    expect(finals.size() == 2 && finals[0] == finals[1], "1 and 4 workers give equal digests");
}

// ---- WST-31: arrivals and bounces (#5916 batch 2, part A) ------------------------------------------------------

st::TravelNotice arrival(st::Travel kind, std::string planet, st::Player owner, std::vector<std::string> types,
    std::size_t direct = 0, bool stealth = false) {
    st::TravelNotice n; n.kind = kind; n.planet = std::move(planet);
    n.fleet.owner = owner; n.fleet.types = std::move(types); n.fleet.direct_members = direct; n.fleet.stealth = stealth;
    return n;
}

void travel_events() {
    st::Config config;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    auto e = engine({sub("S.xml", 1, {
        counting("ANY", "STORY_ENTER", {}),
        counting("HERE", "STORY_ENTER", {{"alpha"}}),
        counting("MINE", "STORY_ENTER", {{"alpha", "zeta"}, {"FILTER_FRIENDLY_ONLY"}}),
        counting("FOES", "STORY_ENTER", {{"alpha", "zeta"}, {"FILTER_ENEMY_ONLY"}}),
        counting("NEEDS", "STORY_ENTER", {{"beta"}, {}, {"Type_One", "Type_Two"}}),
        counting("ONLY", "STORY_ENTER", {{"gamma"}, {}, {"Type_One"}, {}, {}, {"1"}}),
        counting("SNEAK", "STORY_ENTER", {{"delta"}, {}, {}, {}, {"1"}}),
        counting("NOSNEAK", "STORY_ENTER", {{"delta"}}),
        counting("ORBIT", "STORY_ENTER", {{"epsilon"}, {}, {}, {"Type_One"}}),
        counting("RAID", "STORY_ENTER", {{"epsilon"}, {}, {}, {}, {}, {}, {"1"}}),
        counting("BOUNCE", "STORY_FLEET_BOUNCED", {{"alpha"}}),
        counting("BOUNCE_SNEAK", "STORY_FLEET_BOUNCED", {{"alpha"}, {}, {}, {}, {"1"}}),
        counting("REFUSED", "STORY_INVASION_BOUNCED", {}),
    })}, config);
    expect(e.unavailable().empty(), "WST-118: every arrival event, the invasion bounce included, has an emitter");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Alpha", 1, {"Type_One"}, 1)));
    // The sub-plot walks ANY, MINE, HERE, ... (WST-100).
    expect(names(e.take_triggered()) == (Names{"ANY", "MINE", "HERE"}), "WST-31 a planet list, case-insensitive, and the friendly filter relative to the plot's owner");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Zeta", 2, {"Type_One"}, 1)));
    expect(names(e.take_triggered()) == (Names{"FOES"}), "an enemy fleet fires only the enemy filter");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Beta", 1, {"Type_One"}, 1)));
    expect(!e.triggered("S.xml", "NEEDS"), "every required type must be inside the fleet");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Beta", 1, {"type_two", "TYPE_ONE", "Type_Three"}, 3)));
    expect(e.triggered("S.xml", "NEEDS"), "required types match case-insensitively among others");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Gamma", 1, {"Type_One", "Type_Two"}, 2)));
    expect(!e.triggered("S.xml", "ONLY"), "exclusive: the unflattened member count must equal the number of required types");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Gamma", 1, {"Type_One", "Type_Two"}, 1)));
    expect(e.triggered("S.xml", "ONLY"), "one direct member holding both flattened types passes the exclusive test for one required type");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Delta", 1, {"Type_One"}, 1, true)));
    expect(e.triggered("S.xml", "SNEAK") && !e.triggered("S.xml", "NOSNEAK"),
        "with no required types a stealth fleet passes only when stealth is allowed");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Delta", 1, {"Type_One"}, 1)));
    expect(e.triggered("S.xml", "NOSNEAK"), "an ordinary fleet passes");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Epsilon", 1, {"Type_One"}, 1)));
    expect(!e.triggered("S.xml", "ORBIT") && !e.triggered("S.xml", "RAID") && e.diagnostics().size() == 2,
        "the orbit-type list and the raid flag are refused with one diagnostic each, never a wrong match");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Epsilon", 1, {"Type_One"}, 1)));
    expect(e.diagnostics().size() == 2, "and not again");
    take(e.notify(std::nullopt, arrival(st::Travel::fleet_bounced, "Alpha", 1, {"Type_One"}, 1, true)));
    expect(!e.triggered("S.xml", "BOUNCE"), "a stealth fleet that bounces does not fire a bounce event that does not allow stealth");
    take(e.notify(std::nullopt, arrival(st::Travel::fleet_bounced, "Alpha", 1, {"Type_One"}, 1)));
    expect(e.triggered("S.xml", "BOUNCE") && !e.triggered("S.xml", "REFUSED"), "an ordinary bounce reaches only the bounce events");
    expect(names(e.take_triggered()) == (Names{"NEEDS", "ONLY", "SNEAK", "NOSNEAK", "BOUNCE_SNEAK", "BOUNCE"}), "every fired event left one record, in order");
    take(e.notify(std::nullopt, arrival(st::Travel::deploy_hero, "Alpha", 1, {"Type_One"}, 1)));
    expect(e.take_triggered().empty(), "hero deployment waits for a later batch");
}

// WST-31 (#12407): without a planet list the shared test reads only stealth. The owner filter, the required types, the orbit list,
// the exclusive flag and the raid flag are not read, so none of them can keep the event from firing or be reported as missing data.
void planetless_travel_events() {
    st::Config config;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    struct Case { const char* type; st::Travel kind; };
    for (const auto& row : {Case{"STORY_ENTER", st::Travel::enter}, Case{"STORY_LAND_ON", st::Travel::land},
             Case{"STORY_FLEET_BOUNCED", st::Travel::fleet_bounced}, Case{"STORY_INVASION_BOUNCED", st::Travel::invasion_bounced}}) {
        const auto* const type = row.type;
        const auto kind = row.kind;
        const auto plots = [&] {
            return std::vector<st::SubPlotDef>{sub("S.xml", 1, {
                counting("FILTER", type, {{}, {"FILTER_FRIENDLY_ONLY"}}),
                counting("TYPES", type, {{}, {}, {"Type_Two"}}),
                counting("ORBIT", type, {{}, {}, {}, {"Type_Two"}}),
                counting("EXCLUSIVE", type, {{}, {}, {"Type_One"}, {}, {}, {"1"}}),
                counting("RAID", type, {{}, {}, {}, {}, {}, {}, {"1"}}),
                counting("SPY", type, {{}, {}, {"Type_Two"}, {}, {"1"}}), // a mod's scouting event: a unit, stealth allowed
                counting("LISTED", type, {{"alpha"}, {}, {"Type_Two"}, {}, {"1"}}),
            })};
        };
        const auto fired = [](const st::Engine& e) {
            std::string out;
            for (const auto* name : {"FILTER", "TYPES", "ORBIT", "EXCLUSIVE", "RAID", "SPY", "LISTED"})
                if (e.triggered("S.xml", name)) out += std::string(name) + ";";
            return out;
        };
        auto e = engine(plots(), config);
        take(e.notify(std::nullopt, arrival(kind, "Alpha", 2, {"Type_One"}, 2, true)));
        expect(fired(e) == "SPY;", std::string(type) + ": a stealth fleet fires only the planet-less event that allows stealth");
        take(e.notify(std::nullopt, arrival(kind, "Alpha", 2, {"Type_One"}, 2)));
        if (fired(e) != "FILTER;TYPES;ORBIT;EXCLUSIVE;RAID;SPY;") std::cerr << type << ": " << fired(e) << '\n';
        expect(fired(e) == "FILTER;TYPES;ORBIT;EXCLUSIVE;RAID;SPY;" && e.diagnostics().empty(),
            std::string(type) + ": any other fleet fires every planet-less event, whatever its other parameters say");
        auto empty = engine(plots(), config);
        take(empty.notify(std::nullopt, arrival(kind, "Zeta", 2, {})));
        expect(fired(empty) == "FILTER;TYPES;ORBIT;EXCLUSIVE;RAID;SPY;", std::string(type) + ": an empty fleet is not stealthy");
    }
}

// WST-31: STORY_PLANET_DESTROYED tests the planet list only. The notice carries no fleet, so the fleet parameters it shares
// with STORY_ENTER keep no event from firing.
void planet_destroyed_events() {
    auto e = engine({sub("S.xml", 1, {
        counting("ANY", "STORY_PLANET_DESTROYED", {}),
        counting("HERE", "STORY_PLANET_DESTROYED", {{"beta", "alpha"}}),
        counting("ELSEWHERE", "STORY_PLANET_DESTROYED", {{"gamma"}}),
        counting("FLEET", "STORY_PLANET_DESTROYED", {{"alpha"}, {"FILTER_FRIENDLY_ONLY"}, {"Type_One"}, {"Type_Two"}, {}, {"1"}, {"1"}}),
        counting("ARRIVAL", "STORY_ENTER", {}),
    }), sub("T.xml", 2, {counting("OTHER_SIDE", "STORY_PLANET_DESTROYED", {{"Alpha"}})})});
    expect(e.unavailable().empty(), "WST-31: the destroyed-planet event has an evaluator and an emitter");
    st::TravelNotice notice; notice.kind = st::Travel::planet_destroyed; notice.planet = "Alpha";
    take(e.notify(std::nullopt, notice));
    expect(e.triggered("S.xml", "ANY") && e.triggered("S.xml", "HERE") && !e.triggered("S.xml", "ELSEWHERE"),
        "WST-31 an empty planet list takes any destroyed planet, a named one only its planets, case-insensitive");
    expect(e.triggered("T.xml", "OTHER_SIDE"), "the notice names no player, so every side's plot hears it");
    expect(e.triggered("S.xml", "FLEET") && e.diagnostics().empty(), "the fleet parameters are not tested");
    expect(!e.triggered("S.xml", "ARRIVAL"), "a destroyed planet is no arrival");
    expect(e.take_triggered().size() == 4, "each event fires once");
    take(e.notify(std::nullopt, notice));
    expect(e.take_triggered().empty(), "and stays fired");
}

// WST-35: STORY_DEFEAT_HERO counts the defeat of a listed hero type; the owner filter is relative to the plot's owner.
void hero_defeat_events() {
    st::Config config;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    auto e = engine({sub("S.xml", 1, {
        counting("ANYFOE", "STORY_DEFEAT_HERO", {{"Hero_One", "Hero_Two"}, {"2", "1"}, {"FILTER_ENEMY_ONLY"}}),
        counting("OURS", "STORY_DEFEAT_HERO", {{"Hero_One"}, {}, {"FILTER_FRIENDLY_ONLY"}}),
        counting("NOLIST", "STORY_DEFEAT_HERO", {}),
        counting("DESTROYED", "STORY_DESTROY", {{"Hero_One"}}),
    })}, config);
    expect(e.unavailable().empty(), "STORY_DEFEAT_HERO has an evaluator and an emitter");
    take(e.notify(std::nullopt, loss(st::Loss::hero_defeat, "hero_one", "Alpha", 1)));
    expect(names(e.take_triggered()) == (Names{"OURS"}), "a friendly hero fires the friendly filter only, case-insensitively");
    take(e.notify(std::nullopt, loss(st::Loss::hero_defeat, "Hero_One", "Alpha", 2)));
    expect(!e.triggered("S.xml", "ANYFOE") && e.state().counters.size() == 1 && e.state().counters[0].values == (std::vector<std::int64_t>{1, 1}),
        "an enemy hero counts down its own entry of the count list (2)");
    take(e.notify(std::nullopt, loss(st::Loss::hero_defeat, "Hero_Two", "Beta", 2)));
    expect(e.triggered("S.xml", "ANYFOE") && !e.triggered("S.xml", "NOLIST"),
        "the second type has its own count of one and fires the event; an empty type list matches nothing");
    take(e.notify(std::nullopt, loss(st::Loss::destroy, "Hero_One", "Alpha", 2)));
    expect(e.triggered("S.xml", "DESTROYED"), "an ordinary destroy notice stays a destroy event");
}

// WST-34 (legacy #10174): in a galactic plot STORY_TACTICAL_DESTROY counts removed types like STORY_DESTROY does, from a notice
// of its own that names no planet; in a battle's plot it keeps its tactical meaning.
// WST-39: STORY_CHECK_DESTROYED in a battle's own plot.
void check_destroyed_events() {
    const auto check = [](std::string name, std::string faction, std::string what, std::vector<std::vector<std::string>> prereqs = {}) {
        auto e = make(std::move(name), "STORY_CHECK_DESTROYED", {std::move(faction)}, std::move(prereqs));
        if (!what.empty()) e.params[1] = {std::move(what)};
        return e;
    };
    const auto plots = [&] {
        auto typed = check("SPAWNERS", "Rebel", "DESTROY_ALL_INDIGENOUS_SPAWNERS"); typed.params[2] = {"Hut"};
        return std::vector<st::SubPlotDef>{sub("S.xml", 1, {make("SSD", "STORY_AI_NOTIFICATION"), check("LATE", "EMPIRE", "DESTROY_ALL", {{"SSD"}}),
            trig("WIN", {{"LATE"}}, "VICTORY", {"Underworld"}), check("UNITS", "Rebel", "DESTROY_ALL_UNITS"), check("PLAIN", "Rebel", ""),
            check("STRUCTURES", "Rebel", "DESTROY_ALL_STRUCTURES"), typed, check("NOBODY", "Hutts", "DESTROY_ALL"),
            check("MISSPELT", "Rebel", "destroy_all")})};
    };
    st::Config config; config.tactical_plot = true; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
    using Asked = std::vector<std::tuple<st::Player, st::Destruction, std::string>>;
    struct Battle final : st::ForceQuery {
        mutable Asked asked;
        bool empire_gone{true};
        [[nodiscard]] bool gone(const st::Player player, const st::Destruction what, const std::string_view type) const override {
            asked.emplace_back(player, what, type);
            return player == 2 && empire_gone;
        }
    } battle;
    auto e = engine(plots(), config);
    expect(e.unavailable().empty(), "WST-39: a battle's own plot evaluates the event");
    take(e.service_destroyed(battle));
    std::sort(battle.asked.begin(), battle.asked.end());
    expect(battle.asked == Asked{{1, st::Destruction::all, ""}, {1, st::Destruction::all_units, ""}, {1, st::Destruction::all_structures, ""},
        {1, st::Destruction::all_spawners, "Hut"}}, "WST-39: the four kinds; an unknown faction, an unknown keyword and a waiting event are not asked");
    expect(e.take_triggered().empty(), "WST-39: nothing fires while the force stands or the prerequisites are open");
    take(e.force_trigger("S.xml", "SSD"));
    battle.empire_gone = false;
    take(e.service_destroyed(battle));
    expect(!e.triggered("S.xml", "LATE"), "WST-39: an active event waits while one counting unit is left");
    auto restored = engine(plots(), config);
    take(restored.restore(e.state()));
    battle.empire_gone = true;
    for (auto* each : {&e, &restored}) {
        static_cast<void>(each->take_triggered());
        take(each->service_destroyed(battle));
        expect(each->triggered("S.xml", "LATE") && names(each->take_triggered()) == Names{"WIN"}, "WST-39: it fires once the force is gone, also after a load");
        take(each->service_destroyed(battle));
        expect(each->take_triggered().empty(), "WST-39: it fires once");
    }
    expect(e.digest() == restored.digest(), "WST-39: the loaded plot goes on alike");
    const auto galaxy = engine(plots());
    expect(!galaxy.unavailable().empty(), "WST-39: a galactic plot has no battle to count and never fires the event");
}

void tactical_destroy_events() {
    const auto plots = [] {
        return std::vector<st::SubPlotDef>{sub("S.xml", 1, {
            counting("TYPE", "STORY_TACTICAL_DESTROY", {{"Hero_Ship"}}, true),
            counting("ORIGINAL", "STORY_TACTICAL_DESTROY", {{"Hero_Company"}}),
            counting("TWICE", "STORY_TACTICAL_DESTROY", {{"Hero_Ship"}, {}, {"2"}}),
            counting("PLACED", "STORY_TACTICAL_DESTROY", {{"Hero_Ship"}, {"Alpha"}}),
            counting("ORDINARY", "STORY_DESTROY", {{"Hero_Ship"}}, true),
        })};
    };
    const auto fired = [](st::Engine& engine) {
        auto rows = names(engine.take_triggered());
        std::sort(rows.begin(), rows.end());
        return rows;
    };
    const auto removed = st::tactical_destruction("hero_ship", "Hero_Company", 2);
    expect(removed.size() == 2 && removed[0].type == "hero_ship" && removed[1].type == "Hero_Company" && removed[1].planet.empty()
        && removed[1].actor == 2 && st::event_name(removed[0]) == "STORY_TACTICAL_DESTROY",
        "WST-34 the type, then the original type, with no planet");
    const auto plain = st::tactical_destruction("Hero_Ship", "HERO_SHIP", 2);
    expect(plain.size() == 1, "an unchanged type is announced once");
    auto e = engine(plots());
    expect(e.unavailable().empty() && e.has_event_type("STORY_TACTICAL_DESTROY"), "a galactic plot evaluates the tactical-destroy event");
    for (const auto& notice : removed) take(e.notify(std::nullopt, notice));
    expect(fired(e) == (Names{"ORIGINAL", "TYPE"}), "the type and the original type each reach their events");
    expect(e.state().counters.size() == 1 && e.state().counters[0].event == "TWICE", "a count of two keeps its row");
    auto restored = engine(plots());
    take(restored.restore(e.state()));
    for (auto* each : {&e, &restored}) {
        take(each->notify(std::nullopt, plain[0]));
        expect(fired(*each) == (Names{"TWICE", "TYPE"}), "a perpetual event fires again, and the saved count runs on");
    }
    take(e.notify(std::nullopt, plain[0]));
    expect(fired(e) == (Names{"TYPE"}) && e.state().counters.empty(), "an event with a planet list never matches this notice");
    take(e.notify(std::nullopt, loss(st::Loss::destroy, "Hero_Ship", "Alpha", 2)));
    expect(fired(e) == (Names{"ORDINARY"}) && !e.triggered("S.xml", "PLACED"), "the two destroy notices stay apart");

    st::Config battle_config; battle_config.tactical_plot = true;
    auto child = engine(plots(), battle_config);
    expect(child.unavailable().size() == 4, "a battle's plot keeps the tactical meaning: not run from galactic removals");
    for (const auto& row : child.unavailable())
        expect(row.what == "STORY_TACTICAL_DESTROY" && row.reason == st::land_battle_refusal, "refused by its tactical name");
    for (const auto& notice : removed) take(child.notify(std::nullopt, notice));
    static_cast<void>(take(child.force_trigger("S.xml", "TYPE")));
    expect(child.take_triggered().empty() && !child.triggered("S.xml", "TYPE") && child.state().counters.empty(),
        "nothing fires or counts there");
}

// The respawn chain mods hang on the event (legacy #10174): the hero's death adds a story goal and starts a timer, the timer
// spawns the hero at the named planet, then the goal goes and the branch resets.
std::vector<st::SubPlotDef> respawn_plots() {
    auto death = make("DEATH", "STORY_TACTICAL_DESTROY", {"Hero_Ship"});
    death.perpetual = true; death.branch = "Death_Branch";
    death.dialog = "Dialog_Respawn"; death.tag = "Respawn_Tag"; death.popup = false;
    auto spawn = make("SPAWN", "STORY_ELAPSED", {"2"}, {{"DEATH"}});
    spawn.branch = "Death_Branch"; spawn.reward_type = "SPAWN_HERO"; spawn.reward_params[0] = {"Hero_Ship"}; spawn.reward_params[1] = {"Home"};
    auto done = trig("DONE", {{"SPAWN"}}, "REMOVE_STORY_GOAL", {"Respawn_Tag"});
    done.perpetual = true;
    auto reset = trig("RESET", {{"DONE"}}, "RESET_BRANCH", {"Death_Branch"});
    reset.perpetual = true; reset.branch = "Death_Branch";
    return {sub("S.xml", 2, {death, spawn, done, reset})};
}

// The loss reaches the plot through the auto-resolve outcome's own casualty commit. A type that is neither a hero nor
// selectable raises no notice.
void hero_respawn_after_auto_resolve() {
    namespace cpn = eawr::campaign;
    auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    for (auto& fleet : setup.fleets) fleet.orbit = setup.planets[0].id;
    cpn::ConflictRecord conflict; conflict.id = 100; conflict.planet = setup.planets[0].id; conflict.invader = 1; conflict.defender = 2;
    conflict.tactical.first_free_entity_id = 101;
    conflict.tactical.content_identity = setup.content_identity;
    gc::TypeId hero{};
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) {
        conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        if (fleet.owner == 2) hero = member.type;
    }
    std::sort(conflict.forces.begin(), conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    for (const bool noticed : {true, false}) {
        std::optional<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = take(cpn::GameSession::create(setup));
            std::set<gc::TypeId> destroy_noticed;
            if (noticed) destroy_noticed.insert(hero);
            game.set_story_identities({{setup.planets[0].id, "Home"}}, {}, {{hero, "Hero_Ship"}}, {}, destroy_noticed);
            take(game.install_story({}, {{2, "p.xml"}}, respawn_plots()));
            std::vector<std::string> spawned;
            game.set_story_rewards([&](gc::GalacticSession&, const st::Triggered& record, const eawr::sim::PartitionExecutor&) {
                if (record.reward_type == "SPAWN_HERO" && !record.reward_params[0].empty() && !record.reward_params[1].empty())
                    spawned.push_back(record.reward_params[0].front() + "@" + record.reward_params[1].front());
                return eawr::core::Result<cpn::GameSession::StoryRewardOutcome>::success({true, {}});
            });
            game.set_conflict_service([](const auto&, const auto&, auto) {
                return eawr::core::Result<std::optional<cpn::RecordedAdmission>>::success({});
            }, [](const auto&) {
                eawr::core::Diagnostic error; error.message = "auto-resolve requests no tactical content";
                return eawr::core::Result<eawr::sim::tactical::TacticalContent>::failure(std::move(error));
            }, {}, cpn::ScriptRequirement::none);
            game.set_auto_resolver([](const auto& record, const auto&, const auto&, const auto&) {
                cpn::AutoResolveOutcomeApplication a; a.planet = record.planet; a.planet_type = "FixturePlanet"; a.invader = 1; a.defender = 2;
                a.result.conflict = record.id; a.result.winner = 1;
                for (const auto& force : record.forces) {
                    cpn::ForceResult row; row.id = force.id; row.final_blow_player = force.owner == 2 ? 1 : 0;
                    row.disposition = force.owner == 2 ? cpn::ForceDisposition::destroyed : cpn::ForceDisposition::survived;
                    a.result.forces.push_back(row);
                    if (force.owner == 2) a.destroyed.push_back(force.id);
                }
                return eawr::core::Result<std::optional<cpn::AutoResolveOutcomeApplication>>::success(std::move(a));
            });
            take(game.queue_conflict(conflict, {cpn::ConflictRoute::instant_auto}));
            std::uint64_t death_tick{}, spawn_tick{};
            std::vector<std::string> trail;
            for (int i = 0; i < 150; ++i) {
                const auto tick = take(game.step(executor));
                for (const auto& row : tick.story_triggers) {
                    trail.push_back(row.event);
                    if (row.event == "DEATH") {
                        death_tick = tick.completed_tick;
                        const auto* goals = game.story_goals(2);
                        expect(goals && goals->goals.size() == 1 && goals->goals[0].tag == "Respawn_Tag"
                            && goals->goals[0].dialog == "Dialog_Respawn", "the death adds the mod's story goal, its message");
                    }
                    if (row.event == "SPAWN") spawn_tick = tick.completed_tick;
                }
            }
            if (noticed) {
                // The reset event's own prerequisite is still marked, so it re-fires to the nesting limit (WST-24).
                expect(trail.size() >= 4 && Names(trail.begin(), trail.begin() + 3) == (Names{"DEATH", "SPAWN", "DONE"})
                    && std::all_of(trail.begin() + 3, trail.end(), [](const auto& event) { return event == "RESET"; }),
                    "the chain runs once, in order");
                expect(spawn_tick > death_tick + 55 && spawn_tick < death_tick + 70, "the two-second timer counts from the death");
                expect(spawned == (Names{"Hero_Ship@Home"}), "the hero is spawned once, at the named planet");
                const auto* goals = game.story_goals(2);
                expect(goals && goals->goals.empty(), "the goal goes with the respawn");
                const auto* plot = game.story_engine();
                expect(plot && plot->active("S.xml", "DEATH") && !plot->triggered("S.xml", "DEATH") && !plot->active("S.xml", "SPAWN"),
                    "the reset branch is ready for the next death");
            } else expect(trail.empty() && spawned.empty(), "a type that is neither hero nor selectable raises no tactical destroy");
            const auto hash = game.state_sha256();
            if (!reference) reference = hash; else expect(hash == *reference, "1/2/4/8 workers give equal sessions");
        }
    }
}

// WST-31: STORY_MOVE is sent once per named hero in an arriving fleet; hero list and planet list both match, and an event that
// leaves either list empty never fires.
st::TravelNotice hero_move(std::string hero, std::string planet, st::Player owner = 1) {
    auto n = arrival(st::Travel::move_hero, std::move(planet), owner, {}, 0);
    n.hero = std::move(hero);
    return n;
}

// WST-20: a reward that waits longer than the reward whose notice caused it (a deep nest) still tells its notices inside its own
// event: not to that event, nor to the events that this one or the outer reward's event wakes.
void waiting_reward_keeps_its_place() {
    st::Config config;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    struct Row { const char* type; std::vector<std::vector<std::string>> params; st::Payload notice; };
    const std::vector<Row> rows{
        {"STORY_ENTER", {{"alpha"}}, arrival(st::Travel::enter, "Alpha", 1, {"Type_One"}, 1)},
        {"STORY_MOVE", {{"Hero_One"}, {"alpha"}}, hero_move("Hero_One", "Alpha")},
    };
    for (const auto& row : rows) {
        const std::string what = std::string(row.type) + ": ";
        auto go = make("GO", "STORY_CLICK_GUI", {"GO"}); go.reward_type = "CREDITS"; go.reward_params[0] = {"1"};
        auto after = counting("AFTER", row.type, row.params); after.reward_type.clear(); after.prereqs = {{"GO"}};
        auto next = after; next.name = "NEXT"; next.prereqs = {{"AGAIN"}};
        auto e = engine({sub("S.xml", 1, {go, counting("AGAIN", row.type, row.params, true), after, next})}, config);
        take(e.notify(std::nullopt, click("GO")));
        const auto outer = e.take_triggered();
        expect(names(outer) == Names{"GO"}, what + "the click triggers its event"); if (outer.size() != 1) continue;
        e.begin_reward(outer[0].sequence);
        take(e.notify(std::nullopt, row.notice));
        const auto waiting = e.take_triggered();
        expect(names(waiting) == Names{"AGAIN"}, what + "the perpetual event hears the outer reward"); if (waiting.size() != 1) continue;
        e.end_reward(); // the outer reward ends here before the one it caused has run
        e.begin_reward(waiting[0].sequence);
        take(e.notify(std::nullopt, row.notice));
        expect(e.take_triggered().empty(), what + "a waiting reward's notice does not reach its own event");
        expect(!e.triggered("S.xml", "NEXT") && !e.triggered("S.xml", "AFTER"), what + "nor an event that waits for either event's end");
        e.end_reward();
        take(e.notify(std::nullopt, row.notice));
        expect(names(e.take_triggered()) == Names{"AGAIN"} && e.triggered("S.xml", "NEXT") && e.triggered("S.xml", "AFTER"),
            what + "the next notice reaches them all");
    }
}
// WST-20: a save between a trigger and its reward keeps the reward, its script call and its place in the original's order.
void waiting_reward_survives_a_save() {
    const auto notice = arrival(st::Travel::enter, "Alpha", 1, {"Type_One"}, 1);
    auto go = make("GO", "STORY_CLICK_GUI", {"GO"}); go.reward_type = "CREDITS"; go.reward_params[0] = {"1"};
    auto after = counting("AFTER", "STORY_ENTER", {{"alpha"}}); after.prereqs = {{"GO"}};
    auto plot = sub("S.xml", 1, {go, after, counting("BEFORE", "STORY_ENTER", {{"alpha"}})}); plot.script = "Example";
    auto e = engine({plot});
    expect(e.waiting().empty(), "nothing waits before the first trigger");
    take(e.notify(std::nullopt, click("GO")));
    const auto saved = e.waiting();
    expect(saved.rewards.size() == 1 && saved.calls.size() == 1 && saved.places.size() == 1 && saved.turns.size() == 1 && saved.turns[0].woke,
        "the reward, its script call, its place and the event it woke wait");
    auto loaded = engine({plot});
    take(loaded.restore(e.state(), saved));
    expect(loaded.waiting() == saved && loaded.digest() == e.digest(), "a load brings all of it back");
    for (auto* each : {&e, &loaded}) {
        expect(each->take_script_calls() == saved.calls, "the script call is still asked for");
        const auto rewards = each->take_triggered();
        expect(rewards == saved.rewards, "the reward is still handed over"); if (rewards.size() != 1) continue;
        each->begin_reward(rewards[0].sequence);
        take(each->notify(std::nullopt, notice));
        expect(names(each->take_triggered()) == Names{"BEFORE"}, "the woken event does not hear the waiting reward, also after a load");
        each->end_reward();
    }
    const auto refused = [&](const char* what, const auto& change) {
        auto broken = saved; change(broken);
        auto fresh = engine({plot});
        expect(!fresh.restore(e.state(), broken), std::string("a save is refused with ") + what);
    };
    refused("a waiting reward newer than its last trigger", [](st::Waiting& w) { w.rewards[0].sequence = w.places[0].sequence = 9; });
    refused("a waiting reward of an unknown event", [](st::Waiting& w) { w.rewards[0].event = "NOWHERE"; });
    refused("a waiting reward without a place", [](st::Waiting& w) { w.places.clear(); });
    refused("a place past the order", [](st::Waiting& w) { w.order = 0; });
    refused("a turn of an unknown event", [](st::Waiting& w) { w.turns[0].event = 7; });
    refused("a script call of an unknown sub-plot", [](st::Waiting& w) { w.calls[0].subplot = 1; });
}
void move_events() {
    st::Config config;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    auto e = engine({sub("S.xml", 1, {
        counting("ANY", "STORY_MOVE", {}),
        counting("HERO_ONLY", "STORY_MOVE", {{"Hero_One", "Hero_Two"}}),
        counting("HERE_ONLY", "STORY_MOVE", {{}, {"alpha"}}),
        counting("BOTH", "STORY_MOVE", {{"hero_one"}, {"Alpha", "Beta"}}),
        counting("ENTERS", "STORY_ENTER", {}),
    })}, config);
    expect(e.unavailable().empty(), "STORY_MOVE has an evaluator and an emitter");
    take(e.notify(std::nullopt, hero_move("Hero_Three", "Gamma")));
    expect(names(e.take_triggered()).empty(), "an event without a hero and planet list never fires");
    take(e.notify(std::nullopt, hero_move("HERO_TWO", "Gamma", 2)));
    expect(names(e.take_triggered()).empty(), "nor does one that lists the hero and no planet");
    take(e.notify(std::nullopt, hero_move("Hero_Three", "Alpha")));
    expect(names(e.take_triggered()).empty(), "nor one that lists the planet and no hero");
    take(e.notify(std::nullopt, hero_move("Hero_One", "Gamma")));
    expect(names(e.take_triggered()).empty(), "a listed hero at an unlisted planet does not fire");
    take(e.notify(std::nullopt, hero_move("HERO_ONE", "ALPHA", 2)));
    expect(names(e.take_triggered()) == (Names{"BOTH"}),
        "hero and planet must both match, case-insensitively, and an enemy hero counts: there is no owner filter");
    take(e.notify(std::nullopt, arrival(st::Travel::enter, "Alpha", 1, {"Hero_One"}, 1)));
    expect(names(e.take_triggered()) == (Names{"ENTERS"}), "a plain arrival does not fire a move event by itself");
}

// WST-31: the campaign layer expands one arrival into one move notice per hero (hero_moves), in the order given; two heroes
// arriving together fire two events in that order, and an arrival without heroes sends none.
void hero_moves_per_arrival() {
    auto e = engine({sub("S.xml", 1, {
        counting("FIRST", "STORY_MOVE", {{"Hero_One"}, {"Alpha"}}),
        counting("SECOND", "STORY_MOVE", {{"Hero_Two"}, {"Alpha"}}),
        counting("WRONG_PLACE", "STORY_MOVE", {{"Hero_One"}, {"Beta"}}),
    })});
    const auto together = arrival(st::Travel::enter, "Alpha", 1, {"Hero_One", "Hero_Two", "Type_One"}, 2);
    const std::vector<std::string> heroes{"Hero_One", "Hero_Two"};
    const auto moves = st::hero_moves(together, heroes);
    expect(moves.size() == 2 && moves[0].hero == "Hero_One" && moves[1].hero == "Hero_Two" && moves[0].kind == st::Travel::move_hero
        && moves[0].planet == "Alpha" && moves[1].fleet.owner == 1, "one move notice per hero, in the order given, carrying the arrival's planet and fleet");
    for (const auto& move : moves) take(e.notify(std::nullopt, move));
    expect(names(e.take_triggered()) == (Names{"FIRST", "SECOND"}), "two heroes in one arrival fire two events in a fixed order");
    expect(st::hero_moves(together, {}).empty(), "an arrival without heroes sends no move notice");
}

// ---- WST-33: builds and base levels (#5916 batch 2, part B) ----------------------------------------------------

st::EconomyNotice built(std::string type, st::Player owner, std::string planet = "alpha") {
    st::EconomyNotice n; n.kind = st::Economy::construct; n.type = std::move(type); n.planet = std::move(planet); n.object_owner = owner;
    n.base = st::BaseKind::ground; n.value = 1; return n;
}
st::EconomyNotice level(std::int64_t value, st::BaseKind base, st::Player owner, std::string planet = "alpha") {
    st::EconomyNotice n; n.kind = st::Economy::construct_level; n.value = value; n.base = base; n.planet = std::move(planet); n.object_owner = owner;
    return n;
}

void construct_events() {
    st::Config config;
    config.relations[{1, 2}] = st::Config::Relation::enemy;
    auto e = engine({sub("S.xml", 1, {
        counting("ONE", "STORY_CONSTRUCT", {{"Type_One"}}),
        counting("THREE", "STORY_CONSTRUCT", {{"Type_Two", "Type_Three"}, {"3", "1"}}),
        counting("MINE", "STORY_CONSTRUCT", {{"Type_Four"}, {}, {"FILTER_FRIENDLY_ONLY"}}),
        counting("FOES", "STORY_CONSTRUCT", {{"Type_Four"}, {}, {"FILTER_ENEMY_ONLY"}}),
        counting("BASE2", "STORY_CONSTRUCT_LEVEL", {{"alpha"}, {"2"}, {"SPACE"}}),
        counting("ANYBASE", "STORY_CONSTRUCT_LEVEL", {}),
        counting("GROUNDBASE", "STORY_CONSTRUCT_LEVEL", {{}, {"1"}, {"GROUND"}}),
    })}, config);
    expect(e.unavailable().size() == 1 && e.unavailable()[0].event == "GROUNDBASE" && e.unavailable()[0].reason.find("ground base level") != std::string::npos,
        "a construct-level event that names a ground base is listed as cannot-fire");
    take(e.notify(std::nullopt, built("type_one", 2)));
    expect(names(e.take_triggered()) == (Names{"ONE"}), "WST-33 a built type matches case-insensitively, whoever built it");
    take(e.notify(std::nullopt, built("Type_Two", 1))); take(e.notify(std::nullopt, built("Type_Two", 1)));
    expect(!e.triggered("S.xml", "THREE") && e.state().counters.size() == 1 && e.state().counters[0].values == (std::vector<std::int64_t>{1, 1}),
        "the count of the matched type runs down from its own entry");
    take(e.notify(std::nullopt, built("Type_Three", 2)));
    expect(names(e.take_triggered()) == (Names{"THREE"}), "the second type has a count of one and fires the event on its own");
    take(e.notify(std::nullopt, built("Type_Four", 2)));
    expect(names(e.take_triggered()) == (Names{"FOES"}), "the owner filter is relative to the plot's owner: the enemy build fires only the enemy filter");
    take(e.notify(std::nullopt, built("Type_Four", 1)));
    expect(names(e.take_triggered()) == (Names{"MINE"}), "and the own build the friendly one");
    take(e.notify(1, level(1, st::BaseKind::space, 1)));
    expect(names(e.take_triggered()) == (Names{"ANYBASE"}), "a base level below the event's level does not fire it; an event with no limits fires at any level");
    take(e.notify(1, level(2, st::BaseKind::ground, 1)));
    expect(names(e.take_triggered()) == (Names{"GROUNDBASE"}), "a ground base is not a space base: only the event that names a ground base fires (the session never sends one yet)");
    take(e.notify(1, level(3, st::BaseKind::space, 1, "beta")));
    expect(e.take_triggered().empty(), "the planet list is read");
    take(e.notify(2, level(2, st::BaseKind::space, 2)));
    expect(e.take_triggered().empty(), "a level notice that names a player never reaches another player's plots");
    take(e.notify(1, level(2, st::BaseKind::space, 1)));
    expect(names(e.take_triggered()) == (Names{"BASE2"}), "a level at or above the event's level at a listed planet fires it");
}

// WST-20 (#12408): the original gives a reward inside its event, before the event wakes its dependants or arms itself again. A
// notice of any kind that the reward raises reaches the events that were alive then, never those two; the next notice does.
void reward_notices_reach_only_live_events() {
    st::Config config;
    config.factions = {{"EMPIRE", 2}};
    auto won = battle(st::Battle::victory, "", st::BaseKind::either); won.faction = "Empire";
    st::EconomyNotice balance; balance.kind = st::Economy::credits; balance.value = 350;
    struct Case { const char* type; std::vector<std::vector<std::string>> params; st::Payload notice; };
    const std::vector<Case> cases{
        {"STORY_TECH_LEVEL", {{"2"}}, tech(3)},
        {"STORY_ACCUMULATE", {{"300"}}, balance},
        {"STORY_DESTROY_BASE", {{"alpha"}, {"SPACE"}}, loss(st::Loss::destroy_base, "", "Alpha", 1, st::BaseKind::space)},
        {"STORY_CONSTRUCT", {{"Type_One"}}, built("Type_One", 1)},
        {"STORY_CONSTRUCT_LEVEL", {{"alpha"}, {"1"}}, level(1, st::BaseKind::space, 1)},
        {"STORY_CONQUER", {{"alpha"}}, conquest("Alpha", 2, 1)},
        {"STORY_CONQUER_COUNT", {{"1"}}, st::ConquestCountNotice{"Alpha", 0}},
        {"STORY_DESTROY", {{"Type_One"}}, loss(st::Loss::destroy, "Type_One", "Alpha", 1)},
        {"STORY_DEFEAT_HERO", {{"Type_One"}}, loss(st::Loss::hero_defeat, "Type_One", "Alpha", 1)},
        {"STORY_TACTICAL_DESTROY", {{"Type_One"}}, st::tactical_destruction("Type_One", "Type_One", 1).front()},
        {"STORY_GALACTIC_SABOTAGE", {{"Type_One"}}, st::TextNotice{st::Text::sabotage, "Type_One", std::nullopt}},
        {"STORY_SPEECH_DONE", {{"Line"}}, st::TextNotice{st::Text::speech_done, "Line", std::nullopt}},
        {"STORY_SELECT_PLANET", {{"alpha"}}, st::ViewNotice{st::View::select_planet, "Alpha"}},
        {"STORY_VICTORY", {{"Empire"}}, won},
        {"STORY_ENTER", {{"alpha"}}, arrival(st::Travel::enter, "Alpha", 1, {"Type_One"}, 1)},
        {"STORY_MOVE", {{"Type_One"}, {"alpha"}}, hero_move("Type_One", "Alpha")},
    };
    for (const auto& row : cases) {
        const std::string what = std::string(row.type) + ": ";
        auto go = make("GO", "STORY_CLICK_GUI", {"GO"}); go.reward_type = "CREDITS"; go.reward_params[0] = {"1"};
        auto armed = counting("ARMED", row.type, row.params); armed.reward_type.clear();
        auto after = armed; after.name = "AFTER"; after.prereqs = {{"GO"}};
        auto e = engine({sub("S.xml", 1, {go, armed, after, counting("AGAIN", row.type, row.params, true)})}, config);
        take(e.notify(std::nullopt, click("GO")));
        auto queued = e.take_triggered();
        expect(names(queued) == Names{"GO"}, what + "the click triggers its event");
        if (queued.size() != 1) continue;
        e.begin_reward(queued[0].sequence);
        take(e.notify(std::nullopt, row.notice));
        expect(e.triggered("S.xml", "ARMED") && !e.triggered("S.xml", "AFTER"),
            what + "a reward's notice reaches the armed event, not the one the reward's own event wakes");
        queued = e.take_triggered();
        expect(names(queued) == Names{"AGAIN"}, what + "the armed perpetual event fires once");
        if (queued.size() == 1) { // its reward runs inside the first one
            e.begin_reward(queued[0].sequence);
            take(e.notify(std::nullopt, row.notice));
            e.end_reward();
            expect(!e.triggered("S.xml", "AFTER") && e.take_triggered().empty(),
                what + "a reward inside a reward reaches neither event that waits for its end");
        }
        e.end_reward();
        take(e.notify(std::nullopt, row.notice));
        expect(e.triggered("S.xml", "AFTER") && names(e.take_triggered()) == Names{"AGAIN"}, what + "the next notice reaches both");
        // One notice fires two perpetual events. The first one's reward finds the second still armed, and the second one's reward
        // finds the first armed again, although both have fired and armed themselves again before either reward runs here.
        auto pair = engine({sub("S.xml", 1, {counting("LEFT", row.type, row.params, true), counting("RIGHT", row.type, row.params, true)})}, config);
        take(pair.notify(std::nullopt, row.notice));
        const auto both = pair.take_triggered();
        expect(both.size() == 2, what + "one notice fires both perpetual events");
        if (both.size() != 2) continue;
        for (std::size_t i = 0; i < 2; ++i) {
            pair.begin_reward(both[i].sequence);
            take(pair.notify(std::nullopt, row.notice));
            expect(names(pair.take_triggered()) == Names{both[1 - i].event}, what + "a reward's notice reaches the perpetual neighbour, not its own event");
            pair.end_reward();
        }
        // The perpetual event's reward waits until the outer reward has ended, as past the depth limit.
        auto next = after; next.name = "NEXT"; next.prereqs = {{"AGAIN"}};
        auto late = engine({sub("S.xml", 1, {go, counting("AGAIN", row.type, row.params, true), after, next})}, config);
        take(late.notify(std::nullopt, click("GO")));
        const auto outer = late.take_triggered();
        expect(names(outer) == Names{"GO"}, what + "the outer reward waits"); if (outer.size() != 1) continue;
        late.begin_reward(outer[0].sequence);
        take(late.notify(std::nullopt, row.notice));
        const auto waiting = late.take_triggered();
        late.end_reward();
        expect(names(waiting) == Names{"AGAIN"}, what + "the perpetual event's reward waits"); if (waiting.size() != 1) continue;
        late.begin_reward(waiting[0].sequence);
        take(late.notify(std::nullopt, row.notice));
        expect(late.take_triggered().empty() && !late.triggered("S.xml", "NEXT") && !late.triggered("S.xml", "AFTER"),
            what + "a waiting reward's notice reaches neither its own event nor those that wait for its end or the outer one's");
        late.end_reward();
    }
}

// #2044 / WST-58: the story dialog of a triggered event becomes a holocron goal of the plot's owner, once. The summary
// request is the unhashed presentation output; the goal rows ride the checkpoint but not the state digest.
std::vector<st::SubPlotDef> holocron_plots() {
    auto intro = make("INTRO", "STORY_ELAPSED", {"1"});
    intro.dialog = "Dialog_Intro"; intro.chapter = 4; intro.tag = "Intro_Tag"; intro.variable = "Var";
    auto hint = make("HINT", "STORY_ELAPSED", {"2"}); // no tag, quiet: the button-flash path
    hint.dialog = "Dialog_Hint"; hint.chapter = 1; hint.popup = false;
    hint.tag = "Incoming_Hint"; hint.authored_tag_present = false; // incoming override, no authored Story_Tag
    return {sub("H.xml", 1, {intro, hint})};
}
void holocron_goals() {
    const auto setup = session_setup();
    const auto ids = cp::game_identities(setup);
    const auto install_holocron = [](eawr::campaign::GameSession& game) { return game.install_story({}, {{1, "h.xml"}}, holocron_plots()); };
    std::string baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(install_holocron(game));
        std::string signature;
        std::size_t opens{}, intro_rows{}, flashes{};
        std::uint64_t opened_at{};
        for (int i = 0; i < 100; ++i) {
            const auto tick = take(game.step(executor));
            for (const auto& event : tick.story_presentation) {
                expect(event.owner == 1, "WST-58 the goal belongs to the plot's owner");
                if (const auto* goal = std::get_if<st::GoalChanged>(&event.payload)) {
                    signature += "G:" + goal->tag + ";";
                    if (goal->tag == "Intro_Tag") ++intro_rows;
                } else if (const auto* summary = std::get_if<st::SummaryRequest>(&event.payload)) {
                    signature += "S:" + std::to_string(static_cast<int>(summary->action)) + ":" + summary->tag + ":" + std::to_string(summary->chapter) + ";";
                    if (summary->action == st::SummaryAction::open) { ++opens; opened_at = tick.completed_tick; }
                    if (summary->action == st::SummaryAction::refresh_or_flash) ++flashes;
                }
            }
        }
        expect(opens == 1 && intro_rows == 1, "WST-58 the intro goal appears once and opens its summary once (popup is the default)");
        expect(flashes == 1, "WST-70 a quiet plot defers refresh-or-flash to the actual local summary state");
        // WST-70 advisor/history and mission-sound admission is an unwired goals_policy_seam, not an absence contract.
        expect(opened_at > 25 && opened_at < 40, "the one-second elapsed event opens the summary after about thirty galactic frames");
        const auto* goals = game.story_goals(1);
        expect(goals && goals->goals.size() == 2 && goals->goals[1].tag == "Intro_Tag" && goals->goals[1].chapter == 4
            && !goals->goals[1].completed && !goals->goals[1].remove_after_viewed,
            "WST-58 the tagged intro goal is kept");
        expect(goals && goals->goals.size() == 2 && goals->goals[0].tag == "Incoming_Hint" && goals->goals[0].remove_after_viewed,
            "WST-58 the new incoming-only goal is first and goes once viewed");
        expect(!game.story_goals(2), "the other owner has no goals");
        auto copy = take(eawr::campaign::GameSession::create(setup));
        take(install_holocron(copy));
        for (int i = 0; i < 100; ++i) static_cast<void>(take(copy.step(executor)));
        expect(copy.state_sha256() == game.state_sha256() && copy.story_goals(1) && copy.story_goals(1)->goals == goals->goals,
            "the same plots and ticks give the same digest and goals");

        // WST-60..62 through the game checkpoint: the goals ride the save and a load shows nothing again.
        cp::GameLoadOptions options;
        options.configure_session = [&](eawr::campaign::GameSession& fresh) { return install_holocron(fresh); };
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto restored = take(cp::load_game_checkpoint(saved, ids, options, executor));
        const auto* back = restored.session.story_goals(1);
        expect(back && goals && back->goals == goals->goals && back->objectives_visible == goals->objectives_visible,
            "the goals are restored with the checkpoint");
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "the restored session saves the same bytes");
        std::size_t again{};
        std::vector<std::string> republished;
        for (int i = 0; i < 40; ++i)
            for (const auto& row : take(restored.session.step(executor)).story_presentation) {
                if (std::holds_alternative<st::SummaryRequest>(row.payload)) ++again;
                else if (const auto* goal = std::get_if<st::GoalChanged>(&row.payload); goal && goal->value) republished.push_back(goal->tag);
            }
        expect(again == 0, "WST-58 a loaded game does not show the intro again");
        expect(republished == (std::vector<std::string>{"Intro_Tag", "Incoming_Hint"}),
            "a loaded game republishes its goal rows to the HUD, oldest first so the head insertion restores the saved order (legacy #6681)");
        if (workers == 1) baseline = signature;
        else expect(baseline == signature, "1/2/4/8 workers publish the same presentation requests in the same order");
    }
}

// #236 PR B (WST-47/65/66/67): the objective rewards change the plot owner's list, an unreadable one is refused by name,
// the numbering counter and the list ride the checkpoint (owner format 7), and SCREEN_TEXT reaches the HUD as text.
std::vector<st::SubPlotDef> objective_plots() {
    const auto note = [](const char* name, const char* trigger, const char* reward, std::vector<std::string> first, std::vector<std::string> second = {}) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true;
        e.reward_type = reward; e.reward_params[0] = std::move(first); e.reward_params[1] = std::move(second);
        return e;
    };
    return {sub("O.xml", 1, {note("ADD1", "b_1", "ADD_OBJECTIVE", {"TEXT_ONE"}), note("ADD2", "b_2", "ADD_OBJECTIVE", {" TEXT_TWO "}),
        note("ADD1B", "b_3", "ADD_OBJECTIVE", {"TEXT_ONE"}), note("DONE", "b_4", "OBJECTIVE_COMPLETE", {"TEXT_ONE"}),
        note("FAIL", "b_5", "OBJECTIVE_FAILED", {"TEXT_TWO"}), note("UPD", "b_6", "UPDATE_OBJECTIVE", {"TEXT_TWO"}, {"TEXT_THREE"}),
        note("REM", "b_7", "REMOVE_OBJECTIVE", {"TEXT_ONE"}), note("HIDE", "b_8", "ENABLE_OBJECTIVE_DISPLAY", {"0"}),
        note("SHOW", "b_9", "ENABLE_OBJECTIVE_DISPLAY", {}), note("ADD_BAD", "b_a", "ADD_OBJECTIVE", {}),
        note("UPD_BAD", "b_b", "UPDATE_OBJECTIVE", {"TEXT_ONE"}), note("DISPLAY_BAD", "b_c", "ENABLE_OBJECTIVE_DISPLAY", {"x"}),
        note("MISS", "b_d", "OBJECTIVE_COMPLETE", {"TEXT_NONE"}), note("ALL", "b_e", "REMOVE_ALL_OBJECTIVES", {}),
        note("TEXT", "b_f", "SCREEN_TEXT", {"TEXT_HINT"}, {"7"}), note("TEXT_BAD", "b_g", "SCREEN_TEXT", {})})};
}
void story_objectives() {
    const auto setup = session_setup();
    const auto ids = cp::game_identities(setup);
    const auto install = [](eawr::campaign::GameSession& game) { return game.install_story({}, {{1, "o.xml"}}, objective_plots()); };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(install(game));
        std::uint64_t sequence{};
        std::map<std::string, std::string> outcome;
        std::vector<std::string> text;
        const auto click = [&](const char* control) {
            take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
            const auto tick = take(game.step(executor));
            for (const auto& row : tick.story_triggers) outcome[row.event] = row.outcome;
            for (const auto& row : tick.story_presentation) {
                const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
                if (request && request->consumer == st::Consumer::text && row.owner == 1) {
                    std::string line = request->reward_name;
                    for (const auto& p : request->parameters) line += ":" + p;
                    text.push_back(std::move(line));
                }
            }
        };
        const auto ids_now = [&] {
            std::string out;
            if (const auto* goals = game.story_goals(1)) for (const auto& o : goals->objectives)
                out += o.text_id + "#" + std::to_string(o.number) + (o.status == st::ObjectiveStatus::complete ? "+" : o.status == st::ObjectiveStatus::failed ? "-" : "") + ";";
            return out;
        };
        click("b_1"); click("b_2"); click("b_3");
        expect(ids_now() == "TEXT_ONE#1;TEXT_TWO#2;TEXT_ONE#3;", "ADD_OBJECTIVE appends in order with the counter's numbers, duplicates admitted, the name trimmed");
        click("b_4"); click("b_5");
        expect(ids_now() == "TEXT_ONE#1+;TEXT_TWO#2-;TEXT_ONE#3;", "complete and fail hit the first match only");
        click("b_6");
        expect(ids_now() == "TEXT_ONE#1+;TEXT_THREE#2;TEXT_ONE#3;", "UPDATE_OBJECTIVE renames in place and resets the status");
        click("b_7");
        expect(ids_now() == "TEXT_THREE#2;TEXT_ONE#3;", "REMOVE_OBJECTIVE removes the first match");
        click("b_8");
        expect(game.story_goals(1) && !game.story_goals(1)->objectives_visible, "ENABLE_OBJECTIVE_DISPLAY 0 hides the list");
        click("b_9");
        expect(game.story_goals(1)->objectives_visible, "an empty parameter shows it again");
        click("b_a"); click("b_b"); click("b_c"); click("b_d");
        expect(outcome["ADD_BAD"].starts_with("refused: ADD_OBJECTIVE needs a text identity")
            && outcome["UPD_BAD"].starts_with("refused: UPDATE_OBJECTIVE needs the new identity")
            && outcome["DISPLAY_BAD"].starts_with("refused: ENABLE_OBJECTIVE_DISPLAY needs an integer") && outcome["MISS"] == "applied: no objective matched",
            "an unreadable objective reward is refused by name; a missing match changes nothing");
        expect(ids_now() == "TEXT_THREE#2;TEXT_ONE#3;", "the refused rewards changed nothing");
        click("b_f"); click("b_g");
        expect(text == std::vector<std::string>{"SCREEN_TEXT:TEXT_HINT:7:::::"} && outcome["TEXT_BAD"].starts_with("refused: SCREEN_TEXT needs a text id"),
            "SCREEN_TEXT reaches the seat with its seven positional parameters; one without a text id is refused");
        // The list, the counter and the display flag ride the checkpoint (owner format 7), and a load shows nothing again.
        cp::GameLoadOptions options;
        options.configure_session = [&](eawr::campaign::GameSession& fresh) { return install(fresh); };
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto restored = take(cp::load_game_checkpoint(saved, ids, options, executor));
        const auto* back = restored.session.story_goals(1);
        expect(back && back->objectives == game.story_goals(1)->objectives && back->next_number == 4 && back->objectives_visible,
            "the objective list and the numbering counter are restored with the checkpoint");
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "the restored session saves the same bytes");
        {
            const auto first = take(restored.session.step(executor));
            std::vector<std::string> republished;
            for (const auto& row : first.story_presentation)
                if (const auto* changed = std::get_if<st::ObjectiveChanged>(&row.payload); changed && row.owner == 1 && changed->value)
                    republished.push_back(changed->value->text_id + "#" + std::to_string(changed->value->number));
            expect(republished == (std::vector<std::string>{"TEXT_THREE#2", "TEXT_ONE#3"}), "a loaded game republishes the restored objective list to the HUD");
        }
        click("b_e");
        expect(ids_now().empty() && game.story_goals(1)->next_number == 4, "REMOVE_ALL_OBJECTIVES clears the list and keeps the counter");
        baseline.push_back(game.state_sha256());
        expect(baseline.back() == baseline.front(), "1/2/4/8 workers keep equal digests across the objective rewards");
    }
}

// #683 part 2: the apply loop of the session. Rewards run once per step after the service, in trigger order; a reward
// that changes the tech level triggers a further event that runs in the same step; refusals are published once.
void published_story_fault() {
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool throws : {false, true}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(session_setup()));
        take(game.install_story({}, {{1, "fault.xml"}}, {sub("fault.xml", 1, {
            make("A", "STORY_ELAPSED", {"0"}), trig("FIRST", {{"A"}}, "SPAWN_HERO", {"First"}),
            trig("SECOND", {{"A"}}, "SPAWN_HERO", {"Second"})})}));
        Names order;
        game.set_story_rewards([&](gc::GalacticSession&, const st::Triggered& record, const eawr::sim::PartitionExecutor&)
            -> eawr::core::Result<eawr::campaign::GameSession::StoryRewardOutcome> {
            order.push_back(record.event);
            if (throws) throw std::runtime_error("injected published story reward exception");
            eawr::core::Diagnostic error; error.code = "INJECTED-PUBLISHED-STORY";
            return eawr::core::Result<eawr::campaign::GameSession::StoryRewardOutcome>::failure(std::move(error));
        });
        bool refused{};
        for (unsigned frame = 0; frame < 40 && !refused; ++frame) {
            try { refused = !game.step(executor); } catch (const std::runtime_error&) { refused = true; }
        }
        expect(refused && order == Names{"FIRST"} && game.galaxy().native_post_publication_faults() == 1,
            "published story reward fault preserves first-callback order and refusal without rollback/retry or a following reward");
    }
}

// #7826: a story's FORCE_CLICK_GUI on the pause control is the session's own clock change. Two peers fed the same click
// toggle at the same tick (paused and running, so both directions), end in the expected pause state and keep equal digests
// on 1/2/4/8 workers; the HUD is handed no press for it; a save taken right after the toggle loads back with the same
// pause depth (the load prologue carries the saved depth, a story-caused pause included).
void story_pause_toggle() {
    const auto plots = [] {
        auto a = make("PAUSE_TOGGLE", "STORY_CLICK_GUI", {"b_go"}); a.perpetual = true;
        a.reward_type = "FORCE_CLICK_GUI"; a.reward_params[0] = {"B_Play_Pause"}; // the control's name matches in any case
        return std::vector<st::SubPlotDef>{sub("P.xml", 1, {a})};
    };
    const auto depth = [](eawr::campaign::GameSession& game) { return game.galaxy().clock().pause_depth; };
    // Both transports: the multiplayer flag takes the shared human hold path (protected system pause), the other the nested counter.
    for (const bool multiplayer : {false, true}) {
    const auto setup = [multiplayer] { auto s = session_setup(); s.networked_transport = multiplayer; return s; };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::array<eawr::campaign::GameSession, 2> peers{take(eawr::campaign::GameSession::create(setup())),
                                                          take(eawr::campaign::GameSession::create(setup()))};
        for (auto& peer : peers) take(peer.install_story({}, {{1, "p.xml"}}, plots()));
        std::uint64_t sequence{};
        std::vector<std::string> digests;
        const auto click_both = [&](const std::string_view label, const std::uint32_t expected) {
            ++sequence;
            for (auto& peer : peers) take(peer.submit(gc::GameCommand{{peer.completed_tick(), {1}, sequence}, gc::GuiClick{"b_go"}}));
            std::array<eawr::campaign::GameTick, 2> ticks{take(peers[0].step(executor)), take(peers[1].step(executor))};
            for (std::size_t i = 0; i < 2; ++i) {
                expect(depth(peers[i]) == expected, std::string(label) + ": peer " + std::to_string(i) + " pause depth");
                const bool hud_press = std::any_of(ticks[i].story_presentation.begin(), ticks[i].story_presentation.end(), [](const auto& row) {
                    const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
                    return request && request->reward_name == "FORCE_CLICK_GUI";
                });
                expect(!hud_press, std::string(label) + ": the HUD is handed no press for the pause control");
                expect(ticks[i].story_triggers.size() == 1 && ticks[i].story_triggers.front().outcome == "applied", std::string(label) + ": an applied reward");
            }
            expect(peers[0].completed_tick() == peers[1].completed_tick() && peers[0].state_sha256() == peers[1].state_sha256(),
                std::string(label) + ": both peers at the same tick with equal digests");
            digests.push_back(peers[0].state_sha256());
        };
        click_both("running -> paused", 1);
        // The pause holds across plain ticks (no story, no command).
        for (auto& peer : peers) take(peer.step(executor));
        expect(depth(peers[0]) == 1 && depth(peers[1]) == 1, "paused stays paused");
        // A save right after the toggle (paused by the story) loads back paused.
        const auto saved = take(peers[0].save_checkpoint_state());
        auto loaded = take(eawr::campaign::GameSession::create(setup()));
        take(loaded.install_story({}, {{1, "p.xml"}}, plots())); // a checkpoint loads into a campaign with the same plots
        take(loaded.load_checkpoint_state(saved));
        expect(depth(loaded) == 1, "a save taken while a story's pause holds loads back with the same pause depth");
        click_both("paused -> running", 0);
        const auto saved_running = take(peers[0].save_checkpoint_state());
        auto loaded_running = take(eawr::campaign::GameSession::create(setup()));
        take(loaded_running.install_story({}, {{1, "p.xml"}}, plots())); // a checkpoint loads into a campaign with the same plots
        take(loaded_running.load_checkpoint_state(saved_running));
        expect(depth(loaded_running) == 0, "a save taken after the story's resume loads back running");
        if (baseline.empty()) baseline = digests;
        expect(digests == baseline, "the toggle digests are equal on " + std::to_string(workers) + " workers (multiplayer " + std::to_string(multiplayer) + ")");
    }
    }
}

// WST-136: DISABLE_EVENT and ENABLE_EVENT reach the plot owner's HUD, and the gate they drive refuses exactly the named click.
void click_gates() {
    const auto plots = [] {
        auto off = make("OFF", "STORY_CLICK_GUI", {"b_off"}); off.perpetual = true;
        off.reward_type = "DISABLE_EVENT"; off.reward_params[0] = {"TUTORIAL_CLICK_GUI"}; off.reward_params[1] = {"Start_GC"};
        auto on = make("ON", "STORY_CLICK_GUI", {"b_on"}); on.perpetual = true;
        on.reward_type = "ENABLE_EVENT"; on.reward_params[0] = {"TUTORIAL_CLICK_GUI"}; on.reward_params[1] = {"Start_GC"};
        return std::vector<st::SubPlotDef>{sub("G.xml", 1, {off, on})};
    };
    eawr::platform::ThreadWorkerAdapter executor(2);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    take(game.install_story({}, {{1, "g.xml"}}, plots()));
    eawr::viewer::galactic::StoryClickGate gate;
    std::uint64_t sequence{};
    const auto click = [&](const char* name) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{name}}));
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (request && request->consumer == st::Consumer::gui && request->parameters.size() == 2 && row.owner == 1)
                gate.apply(request->reward_name == "ENABLE_EVENT", request->parameters[0], request->parameters[1]);
        }
    };
    expect(gate.allows("Start_GC"), "a button is usable before any story switch");
    click("b_off");
    expect(!gate.allows("Start_GC") && gate.allows("Reset_All"), "DISABLE_EVENT switches off the named click only");
    click("b_off");
    click("b_on");
    expect(gate.allows("Start_GC"), "one ENABLE_EVENT switches it back on, however often it was switched off");
    gate.apply(false, "TUTORIAL_ALL", "");
    expect(!gate.allows("Reset_All") && gate.allows("b_option_g"), "switching everything off leaves the options buttons");
    gate.apply(true, "TUTORIAL_CLICK_GUI", "Reset_All");
    expect(gate.allows("Reset_All") && !gate.allows("Start_GC"), "then only what is switched on again is usable");
    gate.apply(true, "TUTORIAL_ALL", "");
    expect(gate.allows("Start_GC") && gate.allows("b_planet_tab"), "switching everything on restores the start state");
    gate.apply(false, "TUTORIAL_CLICK_GUI", "");
    expect(!gate.allows("Start_GC") && !gate.allows("b_option_g"), "a refusal without a component covers every component");
    gate.apply(true, "TUTORIAL_CLICK_GUI", "");
    expect(gate.allows("Start_GC"), "and the same form lifts it");
}

// #5857: FORCE_CLICK_GUI becomes a presentation request for the plot owner's seat, and the per-tick bound drops the
// clicks a self-forcing loop would pile up, deterministically and without ending the match.
void forced_clicks() {
    const auto plots = [] {
        auto a = make("A", "STORY_CLICK_GUI", {"b_first"}); a.perpetual = true;
        a.reward_type = "FORCE_CLICK_GUI"; a.reward_params[0] = {"b_second"};
        auto b = make("B", "STORY_CLICK_GUI", {"b_second"}); b.perpetual = true;
        b.reward_type = "FORCE_CLICK_GUI"; b.reward_params[0] = {"b_first", "ignored"};
        auto bad = make("BAD", "STORY_CLICK_GUI", {"b_bad"}); bad.perpetual = true;
        bad.reward_type = "FORCE_CLICK_GUI";
        return std::vector<st::SubPlotDef>{sub("F.xml", 1, {a, b, bad})};
    };
    const auto forced_names = [](const eawr::campaign::GameTick& tick) {
        Names out;
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (request && request->consumer == st::Consumer::gui && request->reward_name == "FORCE_CLICK_GUI" && row.owner == 1)
                out.push_back(request->parameters.front());
        }
        return out;
    };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(session_setup()));
        take(game.install_story({}, {{1, "f.xml"}}, plots()));
        std::uint64_t sequence{};
        const auto click_at = [&](std::uint64_t tick, const char* name) {
            take(game.submit(gc::GameCommand{{tick, {1}, ++sequence}, gc::GuiClick{name}}));
        };
        // Printed only when a check below fails, so a red run says what the step published.
        const auto trace = [&](const char* label, const eawr::campaign::GameTick& t, const bool failed) {
            if (!failed) return;
            std::cerr << "forced_clicks " << label << ": workers=" << workers << " tick=" << t.completed_tick << " triggers=" << t.story_triggers.size()
                << " presentation=" << t.story_presentation.size() << " notices=" << t.story_notices.size() << " diagnostics=" << t.diagnostics.size() << std::endl;
            for (const auto& d : t.diagnostics) std::cerr << "  diag " << d.code << ": " << d.message << std::endl;
            for (const auto& r : t.story_triggers) std::cerr << "  trigger " << r.event << " -> " << r.outcome << std::endl;
        };
        // One click, one forced request, outcome "applied", nothing hashed or recorded for the presentation.
        click_at(game.completed_tick(), "B_FIRST");
        auto tick = take(game.step(executor));
        trace("first", tick, forced_names(tick) != Names{"b_second"} || tick.story_triggers.size() != 1);
        expect(forced_names(tick) == Names{"b_second"}, "a click on a listened component forces the component its reward names");
        expect(tick.story_triggers.size() == 1 && tick.story_triggers.front().outcome == "applied", "the forced click is an applied reward");
        // A reward without a component is refused by name; the match goes on.
        click_at(game.completed_tick(), "b_bad");
        tick = take(game.step(executor));
        trace("bad", tick, !forced_names(tick).empty() || tick.story_triggers.size() != 1);
        expect(forced_names(tick).empty() && tick.story_triggers.size() == 1
            && tick.story_triggers.front().outcome.starts_with("refused: FORCE_CLICK_GUI needs one component name"), "a reward without a component is refused");
        // The bound: twelve clicks in one tick, eight reach the story, four are dropped with a diagnostic.
        const auto at = game.completed_tick();
        for (int i = 0; i < 12; ++i) click_at(at, "b_first");
        tick = take(game.step(executor));
        const auto dropped = std::count_if(tick.diagnostics.begin(), tick.diagnostics.end(),
            [](const auto& d) { return d.message.find("GUI click dropped") != std::string::npos; });
        expect(forced_names(tick).size() == static_cast<std::size_t>(gc::max_gui_clicks_per_tick) && dropped == static_cast<std::ptrdiff_t>(12 - gc::max_gui_clicks_per_tick),
            "the per-tick bound lets eight clicks through and drops the rest with a diagnostic");
        const auto after = take(game.step(executor));
        expect(forced_names(after).empty(), "the bound is per tick: the next tick starts clean");
        // The following tick admits clicks again (the counter restarts).
        click_at(game.completed_tick(), "b_second");
        expect(forced_names(take(game.step(executor))) == Names{"b_first"}, "a later tick admits clicks again");
        baseline.push_back(game.state_sha256());
        expect(baseline.back() == baseline.front(), "1/2/4/8 workers keep equal digests across the click loop");
    }
}

// #236 (WST-49/75): FLASH_GUI, LOCK_CONTROLS and SCROLL_LOCK become presentation requests for the plot owner's seat, a
// reward that cannot be read is refused by name without ending the match, and the digest is equal at 1/2/4/8 workers.
void story_hud_requests() {
    const auto plots = [](bool with_rewards) {
        // Each positional reward parameter is its own token list: parameter 1 in reward_params[0], parameter 2 in [1].
        const auto note = [&](const char* name, const char* trigger, const char* reward, std::vector<std::string> params, std::vector<std::string> second = {}) {
            auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true;
            if (with_rewards) { e.reward_type = reward; e.reward_params[0] = std::move(params); e.reward_params[1] = std::move(second); }
            return e;
        };
        return std::vector<st::SubPlotDef>{sub("H.xml", 1, {note("FLASH", "b_a", "FLASH_GUI", {" B_Target "}, {"aux"}), note("FLASH_BAD", "b_b", "FLASH_GUI", {}),
            note("LOCK", "b_c", "LOCK_CONTROLS", {"7"}), note("UNLOCK", "b_d", "LOCK_CONTROLS", {"0"}), note("LOCK_BAD", "b_e", "LOCK_CONTROLS", {"x"}),
            note("SCROLL", "b_f", "SCROLL_LOCK", {"1"}), note("SCROLL_BAD", "b_g", "SCROLL_LOCK", {})})};
    };
    const auto requests = [](const eawr::campaign::GameTick& tick) {
        std::vector<std::string> out;
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (!request || row.owner != 1) continue;
            std::string text = request->reward_name + (request->consumer == st::Consumer::gui ? "/gui" : "/control");
            for (const auto& p : request->parameters) text += ":" + p;
            out.push_back(std::move(text));
        }
        return out;
    };
    std::vector<std::string> digests, control_digests;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        for (const bool with_rewards : {true, false}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = take(eawr::campaign::GameSession::create(session_setup()));
            take(game.install_story({}, {{1, "h.xml"}}, plots(with_rewards)));
            std::uint64_t sequence{};
            std::vector<std::string> seen, outcomes;
            for (const char* control : {"b_a", "b_b", "b_c", "b_d", "b_e", "b_f", "b_g"}) {
                take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
                const auto tick = take(game.step(executor));
                for (auto& row : requests(tick)) seen.push_back(std::move(row));
                for (const auto& row : tick.story_triggers) outcomes.push_back(row.outcome);
            }
            if (with_rewards) {
                expect(seen == (std::vector<std::string>{"FLASH_GUI/gui:B_Target:aux", "LOCK_CONTROLS/control:1", "LOCK_CONTROLS/control:0", "SCROLL_LOCK/control:1"}),
                    "FLASH_GUI, LOCK_CONTROLS and SCROLL_LOCK reach the plot owner's seat with a trimmed name and a normalised lock flag");
                expect(outcomes.size() == 7 && outcomes[1].starts_with("refused: FLASH_GUI needs one component name")
                    && outcomes[4].starts_with("refused: LOCK_CONTROLS needs an integer") && outcomes[6].starts_with("refused: SCROLL_LOCK needs an integer"),
                    "an unreadable HUD reward is refused by name and the match goes on");
            } else {
                expect(seen.empty(), "the control run publishes no HUD request");
            }
            (with_rewards ? digests : control_digests).push_back(game.state_sha256());
        }
    }
    for (const auto& digest : digests) expect(digest == digests.front(), "1/2/4/8 workers keep equal digests across the HUD requests");
    for (const auto& digest : control_digests) expect(digest == control_digests.front(), "1/2/4/8 workers keep equal digests in the control run");
}

// WST-76: POSITION_CAMERA, SELECT_PLANET and ZOOM_OUT become camera requests; a POSITION_CAMERA without an object takes
// the event's Reward_Position, a SELECT_PLANET without its planet is refused.
void story_camera_requests() {
    const auto note = [](const char* name, const char* trigger, const char* reward, std::vector<std::vector<std::string>> params) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true; e.reward_type = reward;
        for (std::size_t slot = 0; slot < params.size(); ++slot) e.reward_params[slot] = std::move(params[slot]);
        return e;
    };
    auto point = note("CAMERA_POINT", "b_b", "POSITION_CAMERA", {{}, {"1", "2", "3"}});
    point.reward_position = {"10", "20", "30"};
    const std::vector<st::SubPlotDef> plots{sub("H.xml", 1, {
        note("CAMERA", "b_a", "POSITION_CAMERA", {{" Byss "}, {"0", "0", "0"}}),
        point,
        note("SELECT_BAD", "b_e", "SELECT_PLANET", {}),
        note("SELECT", "b_c", "SELECT_PLANET", {{"Ryloth"}}),
        note("OUT", "b_d", "ZOOM_OUT", {})})};
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    take(game.install_story({}, {{1, "h.xml"}}, plots));
    std::uint64_t sequence{};
    std::vector<std::string> seen, outcomes;
    for (const char* control : {"b_a", "b_b", "b_c", "b_d", "b_e"}) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (!request || row.owner != 1 || request->consumer != st::Consumer::camera) continue;
            std::string text = request->reward_name;
            for (const auto& p : request->parameters) text += ":" + p;
            seen.push_back(std::move(text));
        }
        for (const auto& row : tick.story_triggers) outcomes.push_back(row.outcome);
    }
    expect(seen == (std::vector<std::string>{"POSITION_CAMERA:Byss:0,0,0", "POSITION_CAMERA::1,2,3:10,20,30", "SELECT_PLANET:Ryloth", "ZOOM_OUT"}),
        "the camera rewards reach the plot owner's seat with their object or point and offset");
    expect(outcomes.size() == 5 && outcomes[4].starts_with("refused: SELECT_PLANET needs its object"),
        "a selection without its planet is refused by name");
}

// WST-142: ZOOM_IN is a camera request with no parameter; ENABLE_FLEET_COMBINE a control request whose missing
// parameter enables combining and whose non-integer one is refused.
void story_tutorial_hud_rewards() {
    const auto note = [](const char* name, const char* trigger, const char* reward, std::vector<std::string> param) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true; e.reward_type = reward;
        e.reward_params[0] = std::move(param);
        return e;
    };
    const std::vector<st::SubPlotDef> plots{sub("H.xml", 1, {
        note("IN", "b_a", "ZOOM_IN", {}), note("OFF", "b_b", "ENABLE_FLEET_COMBINE", {"0"}),
        note("ON", "b_c", "ENABLE_FLEET_COMBINE", {}), note("ON_SET", "b_d", "ENABLE_FLEET_COMBINE", {" 3 "}),
        note("BAD", "b_e", "ENABLE_FLEET_COMBINE", {"x"})})};
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    take(game.install_story({}, {{1, "h.xml"}}, plots));
    std::uint64_t sequence{};
    std::vector<std::string> seen, outcomes;
    for (const char* control : {"b_a", "b_b", "b_c", "b_d", "b_e"}) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (!request || row.owner != 1 || (request->consumer != st::Consumer::camera && request->consumer != st::Consumer::control)) continue;
            std::string text = request->reward_name + (request->consumer == st::Consumer::camera ? "/camera" : "/control");
            for (const auto& p : request->parameters) text += ":" + p;
            seen.push_back(std::move(text));
        }
        for (const auto& row : tick.story_triggers) outcomes.push_back(row.outcome);
    }
    expect(seen == (std::vector<std::string>{"ZOOM_IN/camera", "ENABLE_FLEET_COMBINE/control:0", "ENABLE_FLEET_COMBINE/control:1",
        "ENABLE_FLEET_COMBINE/control:1"}), "ZOOM_IN and ENABLE_FLEET_COMBINE reach the plot owner's seat as HUD requests");
    expect(outcomes.size() == 5 && outcomes[0] == "applied" && outcomes[2] == "applied"
        && outcomes[4].starts_with("refused: ENABLE_FLEET_COMBINE needs an integer"), "a non-integer combine flag is refused by name");
}

// WST-143: FORCE_RESPAWN makes the queued return of its type due now, and the next return service places the hero; a
// type nobody waits for changes nothing, and a missing or unknown type is refused. Equal on every worker count.
void story_force_respawn() {
    const auto note = [](const char* name, const char* trigger, std::vector<std::string> param) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true; e.reward_type = "FORCE_RESPAWN";
        e.reward_params[0] = std::move(param);
        return e;
    };
    const auto setup = session_setup();
    constexpr gc::TypeId team = 901, other = 902;
    const std::vector<st::SubPlotDef> plots{sub("H.xml", 1, {note("NONE", "b_a", {}), note("UNKNOWN", "b_b", {"Nobody_Team"}),
        note("OTHER", "b_c", {"Other_Team"}), note("URAI", "b_d", {" urai_fen_team "})})};
    std::optional<std::vector<std::string>> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(setup));
        game.set_story_identities({}, {}, {{team, "Urai_Fen_Team"}, {other, "Other_Team"}}, {}, {});
        take(game.install_story({}, {{1, "h.xml"}}, plots));
        std::vector<std::pair<gc::TypeId, gc::PlanetId>> placed;
        game.set_hero_placement([&](const gc::HeroReturnRecord& record, const gc::PlanetId planet) {
            placed.emplace_back(record.type, planet);
            return eawr::core::Result<bool>::success(true);
        });
        gc::HeroDefeat defeat; defeat.id = 9001; defeat.type = defeat.respawn_type = team; defeat.named = true;
        defeat.owner = 1; defeat.planet = setup.planets.front().id;
        defeat.default_seconds = Fixed::from_raw(500 * Fixed::scale);
        expect(take(game.schedule_hero_defeat(defeat, executor)).scheduled, "the defeat queues a return");
        const auto deadline = game.return_state().heroes.front().deadline;
        std::uint64_t sequence{};
        std::vector<std::string> outcomes;
        for (const char* control : {"b_a", "b_b", "b_c"}) {
            take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
            for (const auto& row : take(game.step(executor)).story_triggers) outcomes.push_back(row.outcome);
        }
        expect(outcomes.size() == 3 && outcomes[0].starts_with("refused: FORCE_RESPAWN needs a hero type")
            && outcomes[1].starts_with("refused: FORCE_RESPAWN names no type") && outcomes[2] == "applied: 0 queued return(s) due now",
            "a missing or unknown type is refused, a type nobody waits for changes nothing");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes.front().deadline == deadline && placed.empty(),
            "the return keeps its own time until its type is forced");
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{"b_d"}}));
        const auto forced = take(game.step(executor));
        expect(forced.story_triggers.size() == 1 && forced.story_triggers.front().outcome == "applied: 1 queued return(s) due now",
            "the hero's own type, in any case, makes its return due");
        for (int i = 0; i < 3 && placed.empty(); ++i) static_cast<void>(take(game.step(executor)));
        expect(placed.size() == 1 && placed.front().first == team && game.return_state().heroes.empty(),
            "the next return service places the hero long before its own deadline");
        expect(game.galaxy().clock().galactic_frame < deadline, "the forced return comes before the timer would have");
        std::vector<std::string> run{std::to_string(placed.front().second), std::to_string(game.completed_tick()), take(game.step(executor)).state_hash.get()};
        if (!reference) reference = run;
        else expect(run == *reference, "every worker count forces the same return at the same tick");
    }
}

// WST-147: LOCK_PLANET_SELECTION is a control request for the plot owner's seat (1 locks, 0 unlocks); without an integer
// it is refused, and the plot that set it releases it when it ends, as LOCK_CONTROLS does.
void story_planet_selection_lock() {
    const auto note = [](const char* name, const char* trigger, std::vector<std::string> param) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true; e.reward_type = "LOCK_PLANET_SELECTION";
        e.reward_params[0] = std::move(param);
        return e;
    };
    const std::vector<st::SubPlotDef> plots{sub("H.xml", 1, {note("LOCK", "b_a", {"1"}), note("UNLOCK", "b_b", {"0"}), note("BAD", "b_c", {})})};
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    take(game.install_story({}, {{1, "h.xml"}}, plots));
    std::uint64_t sequence{};
    std::vector<std::string> seen, outcomes;
    for (const char* control : {"b_a", "b_b", "b_c"}) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (request && row.owner == 1 && request->consumer == st::Consumer::control) seen.push_back(request->reward_name + ":" + request->parameters.front());
        }
        for (const auto& row : tick.story_triggers) outcomes.push_back(row.outcome);
    }
    expect(seen == (Names{"LOCK_PLANET_SELECTION:1", "LOCK_PLANET_SELECTION:0"}), "the lock and the unlock reach the plot owner's seat");
    expect(outcomes.size() == 3 && outcomes[2].starts_with("refused: LOCK_PLANET_SELECTION needs an integer"), "a lock without its flag is refused");
}

// WST-145: SHOW_SPECIAL_SLOT is a HUD request for the plot owner's seat with the planet, the slot keyword and a show flag;
// an empty third parameter shows, a zero or unreadable one clears; a missing planet or slot, an unknown planet and a
// keyword the original does not have are refused.
void story_special_slot() {
    const auto note = [](const char* name, const char* trigger, std::vector<std::vector<std::string>> params) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true; e.reward_type = "SHOW_SPECIAL_SLOT";
        for (std::size_t slot = 0; slot < params.size(); ++slot) e.reward_params[slot] = std::move(params[slot]);
        return e;
    };
    const std::vector<st::SubPlotDef> plots{sub("H.xml", 1, {note("SHOW", "b_a", {{"ryloth"}, {"CORRUPTION_SLOT"}, {}}),
        note("HIDE", "b_b", {{"Ryloth"}, {"CORRUPTION_SLOT"}, {"0"}}), note("WORD", "b_c", {{"Ryloth"}, {"RAID_SLOT"}, {"x"}}),
        note("SHOW_2", "b_d", {{"Ryloth"}, {"BLACK_MARKET_SLOT"}, {"2"}}), note("NO_SLOT", "b_e", {{"Ryloth"}}),
        note("NOWHERE", "b_f", {{"Nowhere"}, {"RAID_SLOT"}}), note("NEUTRALIZE", "b_g", {{"Ryloth"}, {"NEUTRALIZE_HERO_SLOT"}})})};
    eawr::platform::ThreadWorkerAdapter executor(1);
    const auto setup = session_setup();
    auto game = take(eawr::campaign::GameSession::create(setup));
    game.set_story_identities({{setup.planets.front().id, "Ryloth"}}, {}, {}, {}, {});
    take(game.install_story({}, {{1, "h.xml"}}, plots));
    std::uint64_t sequence{};
    std::vector<std::string> seen, outcomes;
    for (const char* control : {"b_a", "b_b", "b_c", "b_d", "b_e", "b_f", "b_g"}) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (!request || row.owner != 1 || request->reward_name != "SHOW_SPECIAL_SLOT") continue;
            std::string text = request->consumer == st::Consumer::gui ? "gui" : "other";
            for (const auto& p : request->parameters) text += ":" + p;
            seen.push_back(std::move(text));
        }
        for (const auto& row : tick.story_triggers) outcomes.push_back(row.outcome);
    }
    expect(seen == (Names{"gui:ryloth:CORRUPTION_SLOT:1", "gui:Ryloth:CORRUPTION_SLOT:0", "gui:Ryloth:RAID_SLOT:0",
        "gui:Ryloth:BLACK_MARKET_SLOT:1"}), "the slot requests reach the plot owner's seat with a normalised show flag");
    expect(outcomes.size() == 7 && outcomes[4].starts_with("refused: SHOW_SPECIAL_SLOT needs a planet and a slot type")
        && outcomes[5].starts_with("refused: SHOW_SPECIAL_SLOT names no planet") && outcomes[6].starts_with("refused: SHOW_SPECIAL_SLOT names no slot type"),
        "a missing slot, an unknown planet and a keyword without a slot are refused by name");
}

// WST-38/76: a SELECT_PLANET reward raises STORY_SELECT_PLANET itself, once for every plot however many human seats there
// are, with no viewer command; a name that is no planet raises nothing.
void story_scripted_selection() {
    auto select = make("SELECT", "STORY_CLICK_GUI", {"b_a"});
    select.reward_type = "SELECT_PLANET"; select.reward_params[0] = {"ryloth"};
    auto unknown = make("UNKNOWN", "STORY_CLICK_GUI", {"b_a"});
    unknown.reward_type = "SELECT_PLANET"; unknown.reward_params[0] = {"Nowhere"};
    auto heard = make("HEARD", "STORY_SELECT_PLANET", {"Ryloth"});
    heard.perpetual = true; heard.reward_type = "CREDITS"; heard.reward_params[0] = {"1"};
    auto any = heard;
    any.name = "ANY"; any.params[0].clear();
    const std::vector<st::SubPlotDef> plots{sub("P1.xml", 1, {select, unknown, heard}), sub("P2.xml", 2, {any})};
    std::vector<std::string> digests;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(session_setup()));
        take(game.install_story({}, {{1, "p1.xml"}, {2, "p2.xml"}}, plots));
        game.set_story_identities({{1, "Ryloth"}}, {}, {}, {});
        static_cast<void>(take(game.step(executor)));
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, 1}, gc::GuiClick{"b_a"}}));
        std::size_t own = 0, other = 0;
        for (int step = 0; step < 3; ++step) {
            const auto tick = take(game.step(executor));
            for (const auto& row : tick.story_triggers) { own += row.event == "HEARD"; other += row.event == "ANY"; }
        }
        expect(own == 1 && other == 1, "one scripted selection reaches every plot once with two human seats");
        digests.push_back(game.state_sha256());
    }
    for (const auto& digest : digests) expect(digest == digests.front(), "1/2/4/8 workers keep equal digests across a scripted selection");
}
// WST-20: each event's reward selects the next event's planet, so the rewards nest deeper than the session drains them. The last
// one selects its own planet: its reward waits for the enclosing drain and still does not reach its own event.
void story_selections_past_the_depth_limit() {
    constexpr unsigned chain = 12;
    const auto selects = [](st::EventDef event, const unsigned planet) {
        event.reward_type = "SELECT_PLANET"; event.reward_params[0] = {"P" + std::to_string(planet)}; return event;
    };
    std::vector<st::EventDef> events{selects(make("GO", "STORY_CLICK_GUI", {"b_a"}), 1)};
    std::map<gc::PlanetId, std::string> planets;
    Names expected{"GO"};
    for (unsigned i = 1; i <= chain; ++i) {
        const auto name = std::to_string(i);
        planets.emplace(i, "P" + name);
        events.push_back(selects(make("E" + name, "STORY_SELECT_PLANET", {"P" + name}), std::min(i + 1, chain)));
        events.back().perpetual = true;
        expected.push_back("E" + name);
    }
    std::sort(expected.begin(), expected.end());
    std::vector<std::string> digests;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(session_setup()));
        take(game.install_story({}, {{1, "p1.xml"}}, {sub("P1.xml", 1, events)}));
        game.set_story_identities(planets, {}, {}, {});
        static_cast<void>(take(game.step(executor)));
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, 1}, gc::GuiClick{"b_a"}}));
        auto fired = names(take(game.step(executor)).story_triggers);
        std::sort(fired.begin(), fired.end());
        expect(fired == expected, "every event of a chain past the depth limit fires once");
        expect(take(game.step(executor)).story_triggers.empty(), "and nothing is left for the next step");
        digests.push_back(game.state_sha256());
    }
    for (const auto& digest : digests) expect(digest == digests.front(), "1/2/4/8 workers keep equal digests across a deep chain");
}

// WST-124: FLASH_PLANET_GUI, FLASH_PRODUCTION_CHOICE and HIDE_TUTORIAL_CURSOR become cursor requests for the plot owner's
// seat with their positional parameters (trimmed, absent ones empty); one without its target is refused by name.
void story_tutorial_cursor_requests() {
    const auto note = [](const char* name, const char* trigger, const char* reward, std::vector<std::vector<std::string>> params) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true; e.reward_type = reward;
        for (std::size_t slot = 0; slot < params.size(); ++slot) e.reward_params[slot] = std::move(params[slot]);
        return e;
    };
    const std::vector<st::SubPlotDef> plots{sub("H.xml", 1, {
        note("PLANET", "b_a", "FLASH_PLANET_GUI", {{" Honoghr_Story "}, {"FLASH_TROOPS"}, {}, {"tag"}, {"1"}}),
        note("PLANET_BAD", "b_b", "FLASH_PLANET_GUI", {{"Honoghr_Story"}}),
        note("BUILD", "b_c", "FLASH_PRODUCTION_CHOICE", {{"Underworld_Saboteur_Team"}}),
        note("HIDE", "b_d", "HIDE_TUTORIAL_CURSOR", {}),
        note("HIDE_TAG", "b_e", "HIDE_TUTORIAL_CURSOR", {{"tag"}})})};
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    take(game.install_story({}, {{1, "h.xml"}}, plots));
    std::uint64_t sequence{};
    std::vector<std::string> seen, outcomes;
    for (const char* control : {"b_a", "b_b", "b_c", "b_d", "b_e"}) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (!request || row.owner != 1 || request->consumer != st::Consumer::gui) continue;
            std::string text = request->reward_name;
            for (const auto& p : request->parameters) text += ":" + p;
            seen.push_back(std::move(text));
        }
        for (const auto& row : tick.story_triggers) outcomes.push_back(row.outcome);
    }
    expect(seen == (std::vector<std::string>{"FLASH_PLANET_GUI:Honoghr_Story:FLASH_TROOPS::tag:1",
        "FLASH_PRODUCTION_CHOICE:Underworld_Saboteur_Team:", "HIDE_TUTORIAL_CURSOR:", "HIDE_TUTORIAL_CURSOR:tag"}),
        "the cursor rewards reach the plot owner's seat with every positional parameter");
    expect(outcomes.size() == 5 && outcomes[1].starts_with("refused: FLASH_PLANET_GUI needs its target"),
        "a planet flash without its region is refused by name and the match goes on");
}

// #236 review: a lock never outlives its plot. The plot that set LOCK_CONTROLS and SCROLL_LOCK is suspended; the seat gets
// both releases once. An explicit unlock clears the claim, so a later plot end publishes nothing for it.
void story_lock_release() {
    const auto lock_plot = [] {
        const auto note = [](const char* name, const char* trigger, const char* reward, const char* value) {
            auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true;
            e.reward_type = reward; e.reward_params[0] = {value};
            return e;
        };
        return std::vector<st::SubPlotDef>{sub("H.xml", 1, {note("LOCK", "b_a", "LOCK_CONTROLS", "1"), note("SCROLL", "b_b", "SCROLL_LOCK", "1"),
            note("UNLOCK", "b_c", "LOCK_CONTROLS", "0")})};
    };
    const auto releases = [](const eawr::campaign::GameTick& tick) {
        std::vector<std::string> out;
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (request && request->consumer == st::Consumer::control && row.owner == 1 && request->parameters == Names{"0"}) out.push_back(request->reward_name);
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    for (const bool unlock_first : {false, true}) {
        eawr::platform::ThreadWorkerAdapter executor(1);
        auto game = take(eawr::campaign::GameSession::create(session_setup()));
        take(game.install_story({}, {{1, "h.xml"}}, lock_plot()));
        std::uint64_t sequence{};
        const auto click_step = [&](const char* control) {
            take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
            return take(game.step(executor));
        };
        click_step("b_a"); click_step("b_b");
        if (unlock_first) expect(releases(click_step("b_c")) == Names{"LOCK_CONTROLS"}, "an explicit unlock publishes its release");
        st::PlotCommand suspend; suspend.op = st::PlotCommand::Op::suspend; suspend.subplot = "H.xml";
        take(game.apply_story_plot(suspend));
        const auto ended = take(game.step(executor));
        expect(releases(ended) == (unlock_first ? Names{"SCROLL_LOCK"} : Names{"LOCK_CONTROLS", "SCROLL_LOCK"}),
            "a suspended plot releases the locks it set, and only those still held");
        expect(releases(take(game.step(executor))).empty(), "the release is published once");
    }
}

// legacy #6681 / WST-47/58/68: STORY_GOAL_COMPLETED keeps a holocron goal and marks it completed, REMOVE_STORY_GOAL deletes it;
// a tag that matches nothing changes nothing and an empty tag is refused by name. Both ride the checkpoint (the goal rows are in the
// owner tail already) and a loaded game republishes the rows that are left, without a summary request.
std::vector<st::SubPlotDef> goal_reward_plots() {
    const auto note = [](const char* name, const char* trigger, const char* reward, std::vector<std::string> first) {
        auto e = make(name, "STORY_CLICK_GUI", {trigger}); e.perpetual = true;
        e.reward_type = reward; e.reward_params[0] = std::move(first);
        return e;
    };
    auto first = make("GOAL_A", "STORY_ELAPSED", {"1"});
    first.dialog = "Dialog_A"; first.chapter = 1; first.tag = "Tag_A"; first.popup = false;
    auto second = make("GOAL_B", "STORY_ELAPSED", {"1"});
    second.dialog = "Dialog_B"; second.chapter = 2; second.tag = "Tag_B"; second.popup = false;
    return {sub("G.xml", 1, {first, second, note("DONE_A", "b_done", "STORY_GOAL_COMPLETED", {" Tag_A "}),
        note("DROP_B", "b_drop", "REMOVE_STORY_GOAL", {"Tag_B"}), note("MISS", "b_miss", "STORY_GOAL_COMPLETED", {"Tag_None"}),
        note("MISS_DROP", "b_miss_drop", "REMOVE_STORY_GOAL", {"Tag_None"}), note("EMPTY", "b_empty", "STORY_GOAL_COMPLETED", {}),
        note("EMPTY_DROP", "b_empty_drop", "REMOVE_STORY_GOAL", {})})};
}
void story_goal_rewards() {
    const auto setup = session_setup();
    const auto ids = cp::game_identities(setup);
    const auto install = [](eawr::campaign::GameSession& game) { return game.install_story({}, {{1, "g.xml"}}, goal_reward_plots()); };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(install(game));
        for (int i = 0; i < 60; ++i) static_cast<void>(take(game.step(executor)));
        const auto* goals = game.story_goals(1);
        expect(goals && goals->goals.size() == 2 && !goals->goals[0].completed && !goals->goals[1].completed, "both story goals were added, neither completed");
        std::uint64_t sequence{};
        std::map<std::string, std::string> outcome;
        std::vector<std::string> published; // "tag+" completed, "tag-" removed
        const auto click = [&](const char* control) {
            take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
            const auto tick = take(game.step(executor));
            for (const auto& row : tick.story_triggers) outcome[row.event] = row.outcome;
            for (const auto& row : tick.story_presentation)
                if (const auto* goal = std::get_if<st::GoalChanged>(&row.payload); goal && row.owner == 1)
                    published.push_back(goal->tag + (goal->value ? (goal->value->completed ? "+" : "") : "-"));
        };
        const auto state = [&] {
            std::string out;
            if (const auto* now = game.story_goals(1)) for (const auto& goal : now->goals) out += goal.tag + (goal.completed ? "+" : "") + ";";
            return out;
        };
        click("b_done");
        expect(state() == "Tag_B;Tag_A+;" || state() == "Tag_A+;Tag_B;", "STORY_GOAL_COMPLETED keeps the goal and marks it completed (the name is trimmed)");
        expect(published == std::vector<std::string>{"Tag_A+"} && outcome["DONE_A"] == "applied", "the completion reaches the seat as the goal's new row");
        click("b_miss"); click("b_miss_drop"); click("b_empty"); click("b_empty_drop");
        expect(outcome["MISS"] == "applied: no goal matched" && outcome["MISS_DROP"] == "applied: no goal matched"
            && outcome["EMPTY"].starts_with("refused: STORY_GOAL_COMPLETED needs a goal tag") && outcome["EMPTY_DROP"].starts_with("refused: REMOVE_STORY_GOAL needs a goal tag"),
            "a tag that matches nothing changes nothing; an empty tag is refused by name");
        expect(published.size() == 1, "and none of them published a goal row");
        // The completed goal and its place ride the checkpoint (owner format 7: the goal rows were already in the owner tail).
        cp::GameLoadOptions options;
        options.configure_session = [&](eawr::campaign::GameSession& fresh) { return install(fresh); };
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto restored = take(cp::load_game_checkpoint(saved, ids, options, executor));
        const auto* back = restored.session.story_goals(1);
        expect(back && back->goals == game.story_goals(1)->goals, "the completed goal is restored with the checkpoint");
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "the restored session saves the same bytes");
        {
            const auto first = take(restored.session.step(executor));
            std::vector<std::string> rows;
            std::size_t requests{};
            for (const auto& row : first.story_presentation) {
                if (std::holds_alternative<st::SummaryRequest>(row.payload)) ++requests;
                else if (const auto* goal = std::get_if<st::GoalChanged>(&row.payload); goal && goal->value && row.owner == 1)
                    rows.push_back(goal->tag + (goal->value->completed ? "+" : ""));
            }
            expect(rows.size() == 2 && requests == 0, "a loaded game republishes both goal rows, completed one included, and opens no summary");
        }
        click("b_drop");
        expect(state() == "Tag_A+;" && published.back() == "Tag_B-" && outcome["DROP_B"] == "applied", "REMOVE_STORY_GOAL deletes the goal and publishes its removal");
        click("b_drop");
        expect(outcome["DROP_B"] == "applied: no goal matched" && state() == "Tag_A+;", "removing it again changes nothing");
        baseline.push_back(game.state_sha256());
        expect(baseline.back() == baseline.front(), "1/2/4/8 workers keep equal digests across the goal rewards");
    }
}

// #10359 / WST-84: the story summary closing is STORY_GENERIC CLOSE_STORY_DIALOG; Remake's intro goals complete on it and move
// to the Completed tab. The viewer raises it as the reserved GuiClick component; the listener list names it only when a plot
// has such an event, and a plain click of the same words is not the closing.
void story_summary_close_completes_goal() {
    auto intro = make("INTRO", "STORY_ELAPSED", {"1"});
    intro.dialog = "Dialog_A"; intro.chapter = 1; intro.tag = "Tag_A"; intro.popup = false;
    auto closed = make("CLOSED", "STORY_GENERIC", {"CLOSE_STORY_DIALOG"});
    closed.reward_type = "STORY_GOAL_COMPLETED"; closed.reward_params[0] = {"Tag_A"}; closed.prereqs = {{"INTRO"}};
    const std::vector<st::SubPlotDef> plots{sub("G.xml", 1, {intro, closed})};
    expect(engine(plots).click_listeners() == Names{"STORY_GENERIC:CLOSE_STORY_DIALOG"}, "a plot that hears the closing lists the reserved component");
    expect(engine({sub("P.xml", 1, {make("GEN", "STORY_GENERIC", {"x"})})}).click_listeners().empty(), "other generic names add no listener");
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    take(game.install_story({}, {{1, "g.xml"}}, plots));
    for (int i = 0; i < 60; ++i) static_cast<void>(take(game.step(executor)));
    const auto* goals = game.story_goals(1);
    expect(goals && goals->goals.size() == 1 && !goals->goals[0].completed, "the intro goal was added, not completed");
    std::uint64_t sequence{};
    const auto click = [&](const char* control) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
        static_cast<void>(take(game.step(executor)));
    };
    click("CLOSE_STORY_DIALOG");
    expect(!game.story_goals(1)->goals[0].completed, "a click on a control of that name is not the closing");
    click(std::string(st::close_story_dialog_click).c_str());
    expect(game.story_goals(1)->goals[0].completed, "the closing completes the goal: it moves to the Completed tab");
}

// WST-140: the command bar's mouse press and a planet fleet icon's drag are STORY_GENERIC CLICK and START_FLEET_DRAG, raised as
// reserved GuiClick components that the listener list names only for a plot with such an event; a plain click of those words
// is a STORY_CLICK_GUI, not the generic.
void hud_generic_clicks() {
    auto pressed = make("PRESSED", "STORY_GENERIC", {"click"});
    auto dragged = make("DRAGGED", "STORY_GENERIC", {"Start_Fleet_Drag"});
    pressed.reward_type = dragged.reward_type = "CREDITS"; pressed.reward_params[0] = dragged.reward_params[0] = {"1"};
    const std::vector<st::SubPlotDef> plots{sub("H.xml", 1, {pressed, dragged})};
    expect(engine(plots).click_listeners() == Names{"STORY_GENERIC:CLICK", "STORY_GENERIC:START_FLEET_DRAG"},
        "a plot that hears the press and the drag lists both reserved components");
    expect(st::generic_click_name(st::click_generic) == "CLICK" && st::generic_click_name("click").empty(),
        "only the reserved component names a generic");
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    take(game.install_story({}, {{1, "h.xml"}}, plots));
    static_cast<void>(take(game.step(executor)));
    std::uint64_t sequence{};
    const auto click = [&](std::string_view control) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{std::string(control)}}));
        static_cast<void>(take(game.step(executor)));
    };
    click("click"); click("START_FLEET_DRAG");
    const auto* story = game.story_engine();
    expect(!story->triggered("H.xml", "PRESSED") && !story->triggered("H.xml", "DRAGGED"), "a click on a control of that name is not the generic");
    click(st::click_generic);
    expect(story->triggered("H.xml", "PRESSED") && !story->triggered("H.xml", "DRAGGED"), "the reserved press is STORY_GENERIC click");
    click(st::start_fleet_drag_generic);
    expect(story->triggered("H.xml", "DRAGGED"), "the reserved drag is STORY_GENERIC start_fleet_drag");
}

// WST-38: a planet selection fires the events whose planet list names the planet (any case), an empty list every planet. The
// viewer sends it as a reserved GuiClick, listed only when a plot has such an event, and in a single-player session every
// plot hears it.
void planet_selection() {
    auto named = make("NAMED", "STORY_SELECT_PLANET", {"Naboo", "Kuat"});
    auto any = make("ANY", "STORY_SELECT_PLANET");
    named.perpetual = any.perpetual = true;
    named.reward_type = any.reward_type = "CREDITS"; // only a rewarded event leaves a record to check
    named.reward_params[0] = any.reward_params[0] = {"1"};
    auto own = any;
    own.name = "OWN";
    const std::vector<st::SubPlotDef> plots{sub("P1.xml", 1, {named, own}), sub("P2.xml", 2, {any})};
    auto e = engine(plots);
    expect(e.click_listeners() == Names{"STORY_SELECT_PLANET:"}, "a plot that hears a selection lists the reserved prefix");
    for (const auto& row : e.unavailable()) expect(row.what != "STORY_SELECT_PLANET", "WST-38 STORY_SELECT_PLANET has an evaluator");
    take(e.notify(std::nullopt, st::ViewNotice{st::View::select_planet, "NABOO"}));
    expect(names(e.take_triggered()).size() == 3, "a listed planet fires its event and the any-planet events of every owner");
    take(e.notify(std::nullopt, st::ViewNotice{st::View::select_planet, "Coruscant"}));
    const auto unlisted = names(e.take_triggered());
    expect(unlisted.size() == 2 && std::count(unlisted.begin(), unlisted.end(), "NAMED") == 0, "an unlisted planet fires only the any-planet events");

    eawr::platform::ThreadWorkerAdapter executor(1);
    for (const std::uint32_t humans : {1U, 2U}) {
        auto game = take(eawr::campaign::GameSession::create(session_setup(humans)));
        take(game.install_story({}, {{1, "p1.xml"}, {2, "p2.xml"}}, plots));
        static_cast<void>(take(game.step(executor)));
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, 1},
            gc::GuiClick{std::string(st::select_planet_click) + "1"}}));
        const auto tick = take(game.step(executor));
        const bool other = std::any_of(tick.story_triggers.begin(), tick.story_triggers.end(), [](const auto& row) { return row.event == "ANY"; });
        expect(std::any_of(tick.story_triggers.begin(), tick.story_triggers.end(), [](const auto& row) { return row.event == "OWN"; }),
            "the selecting seat's own plot hears its selection");
        expect(other == (humans == 1), humans == 1 ? "with one human seat another player's plot hears the selection"
            : "with two human seats only the selecting seat's plots hear the selection");
    }
}

// WST-37/75 (#11433): a mod keeps its button handling in the plot of a faction nobody plays. A human's click reaches it, once,
// and the press it forces is for the clicking seat. Another human's plot hears the click only when there is no other human.
void click_reaches_unseated_plots() {
    const auto forcing = [](const char* name, const char* target) {
        auto e = make(name, "STORY_CLICK_GUI", {"b_all"}); e.perpetual = true;
        e.reward_type = "FORCE_CLICK_GUI"; e.reward_params[0] = {target};
        return e;
    };
    const std::vector<st::SubPlotDef> plots{sub("P1.xml", 1, {forcing("OWN", "b_own")}), sub("P2.xml", 2, {forcing("OTHER", "b_other")}),
        sub("P3.xml", 3, {forcing("LAYER_0", "b_layer0"), forcing("LAYER_1", "b_layer1")}), sub("P3B.xml", 3, {forcing("LAYER_2", "b_layer2")})};
    for (const std::uint32_t humans : {1U, 2U}) {
        std::vector<std::string> digests;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = take(eawr::campaign::GameSession::create(session_setup(humans)));
            take(game.install_story({}, {{1, "p1.xml"}, {2, "p2.xml"}, {3, "p3.xml"}}, plots));
            take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, 1}, gc::GuiClick{"b_all"}}));
            const auto tick = take(game.step(executor));
            Names forced;
            for (const auto& row : tick.story_presentation) {
                const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
                if (!request || request->reward_name != "FORCE_CLICK_GUI") continue;
                forced.push_back(request->parameters.front());
                expect(request->parameters.size() == 2 && request->parameters[1] == "1", "the forced press is for the clicking seat, whoever owns the plot");
            }
            std::sort(forced.begin(), forced.end());
            expect(forced == (humans == 1 ? Names{"b_layer0", "b_layer1", "b_layer2", "b_other", "b_own"} : Names{"b_layer0", "b_layer1", "b_layer2", "b_own"}),
                humans == 1 ? "with one human seat every plot hears the click once"
                    : "with two human seats the clicking seat's plots and the plots nobody plays hear the click once, the other human's do not");
            digests.push_back(game.state_sha256());
        }
        for (const auto& digest : digests) expect(digest == digests.front(), "1/2/4/8 workers keep equal digests across a click on a script faction's plot");
    }
}

// WST-41: NEW_POWER_FOR_ALL unlocks and REMOVE_POWER_FROM_ALL locks a named ability of a type for the plot's owner. The list
// is story state: one row per (player, type, ability), the latest reward wins, and it survives a restore.
void ability_type_locks() {
    const auto power = [](std::string name, const char* reward, const char* type, const char* ability) {
        auto row = make(std::move(name), "STORY_TECH_LEVEL", {"1"});
        row.reward_type = reward; row.reward_params[0] = {type}; row.reward_params[1] = {ability};
        return row;
    };
    const std::vector<st::SubPlotDef> plots{sub("S.xml", 1, {power("A", "NEW_POWER_FOR_ALL", "Jedi", "Heal"),
        power("B", "NEW_POWER_FOR_ALL", "Jedi", "Slicer")}),
        sub("T.xml", 1, {power("C", "REMOVE_POWER_FROM_ALL", "JEDI", "heal"), power("D", "NEW_POWER_FOR_ALL", "", "Heal")})};
    auto e = engine(plots);
    take(e.notify(1, tech(1)));
    static_cast<void>(e.take_triggered());
    const auto& locks = e.state().ability_locks;
    expect(locks.size() == 2 && locks[0].type == "JEDI" && locks[0].player == 1,
        "one lock per type and ability whatever the case; a missing parameter adds none");
    expect(locks.size() == 2 && locks[0].ability == "HEAL" && locks[1].ability == "SLICER" && !locks[1].locked,
        "the rows are sorted and a new power is unlocked");
    auto restored = engine(plots);
    take(restored.restore(st::State(e.state())));
    expect(restored.state().ability_locks == locks && restored.digest() == e.digest(), "the locks survive a restore");
    // A battle plot's locks come back into the same list: an existing row flips, a new one sorts in.
    restored.set_ability_lock({1, "JEDI", "SLICER", true});
    restored.set_ability_lock({1, "ACE", "HEAL", false});
    const auto& merged = restored.state().ability_locks;
    expect(merged.size() == 3 && merged[0].type == "ACE" && merged[2].ability == "SLICER" && merged[2].locked,
        "a returned lock replaces its row or joins the sorted list");
}

// WST-43: a galactic plot's DISABLE_RETREAT lists the faction's player until it runs again with 0 or a battle loads; an unknown
// faction changes nothing.
void retreat_blocks() {
    const auto retreat = [](std::string name, const char* level, const char* faction, const char* flag) {
        auto row = make(std::move(name), "STORY_TECH_LEVEL", {level});
        row.reward_type = "DISABLE_RETREAT"; row.reward_params[0] = {faction}; row.reward_params[1] = {flag};
        return row;
    };
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
    auto e = engine({sub("S.xml", 1, {retreat("A", "1", "Empire", "1"), retreat("B", "1", "rebel", "1"),
        retreat("C", "1", "Nobody", "1"), retreat("D", "2", "Rebel", "0")})}, config);
    take(e.notify(1, tech(1)));
    expect(e.state().retreat_blocked == std::vector<st::Player>{1, 2}, "both factions are listed, ascending");
    take(e.notify(1, tech(2)));
    expect(e.state().retreat_blocked == std::vector<st::Player>{2}, "0 takes a faction off again");
    e.clear_retreat_blocks();
    expect(e.state().retreat_blocked.empty(), "a battle that loads empties the list");
}

// WST-42/43: DISABLE_REINFORCEMENTS and ENABLE_FOW stay in the story state, from a galactic or a battle plot, until a plot
// changes them; a battle hands back only what its own plot changed.
void battle_switches() {
    const auto act = [](std::string name, const char* level, const char* reward, const char* first, const char* second) {
        auto row = make(std::move(name), "STORY_TECH_LEVEL", {level});
        row.reward_type = reward; row.reward_params[0] = {first}; row.reward_params[1] = {second};
        return row;
    };
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
    const std::vector<st::SubPlotDef> plots{sub("S.xml", 1, {
        act("ALL", "1", "DISABLE_REINFORCEMENTS", "1", ""), act("ONE", "2", "DISABLE_REINFORCEMENTS", "0", "rebel"),
        act("REVERSED", "2", "DISABLE_REINFORCEMENTS", "EMPIRE", "0"), act("EMPTY", "2", "DISABLE_REINFORCEMENTS", "", "Empire"),
        act("DARK", "1", "ENABLE_FOW", "", ""), act("FREE", "3", "DISABLE_REINFORCEMENTS", "0", ""), act("LIT", "3", "ENABLE_FOW", "1", "")})};
    auto e = engine(plots, config);
    expect(!e.reinforcement_blocked(1) && !e.state().fog_off, "nothing is switched at the start");
    take(e.notify(1, tech(1)));
    expect(e.reinforcement_blocked(1) && e.reinforcement_blocked(2) && e.reinforcement_blocked(7),
        "WST-43: no faction blocks every player");
    expect(e.state().fog_off == std::optional<bool>(true), "WST-42: an empty flag switches the fog off");
    take(e.notify(1, tech(2)));
    expect(!e.reinforcement_blocked(1) && e.reinforcement_blocked(2) && e.reinforcement_blocked(7),
        "WST-43: 0 with a faction allows that player; reversed or missing parameters change nothing");
    auto restored = engine(plots, config);
    take(restored.restore(st::State(e.state())));
    expect(restored.state().reinforcement_blocks == e.state().reinforcement_blocks && restored.state().fog_off == e.state().fog_off
            && restored.digest() == e.digest(), "both survive a restore");
    auto unsorted = st::State(e.state());
    unsorted.reinforcement_blocks = {{2, true}, {1, true}};
    expect(!engine(plots, config).restore(std::move(unsorted)), "unsorted blocks are refused");

    st::State battle;
    restored.take_battle_switches(battle);
    expect(restored.digest() == e.digest(), "a battle plot that changed nothing leaves both as they were");
    battle.reinforcement_blocks = {{1, true}};
    restored.take_battle_switches(battle);
    expect(restored.reinforcement_blocked(1) && restored.reinforcement_blocked(7) && restored.state().fog_off == std::optional<bool>(true),
        "a battle's block joins the campaign's, and the fog it did not touch stays off");
    battle.reinforcement_blocks = {{0, false}, {2, true}}; battle.fog_off = false;
    restored.take_battle_switches(battle);
    expect(!restored.reinforcement_blocked(1) && restored.reinforcement_blocked(2) && !restored.reinforcement_blocked(7)
            && restored.state().fog_off == std::optional<bool>(false), "a battle's change for every player replaces the campaign's rows");

    e.turn_fog_on();
    expect(e.state().fog_off == std::optional<bool>(false) && e.reinforcement_blocked(2),
        "WST-42: a land battle that loads turns the fog on and leaves the reinforcement blocks");
    take(e.notify(1, tech(3)));
    expect(!e.reinforcement_blocked(2) && e.state().fog_off == std::optional<bool>(false), "a plot turns both back");
}

// WST-35: a starting space battle asks for the plots of the events whose planet list is empty or holds the planet.
void space_tactical_plots() {
    const auto event = [](std::string name, std::string plot, std::vector<std::string> planets) {
        auto row = make(std::move(name), "STORY_SPACE_TACTICAL", {std::move(plot)});
        row.params[1] = std::move(planets); row.perpetual = true;
        return row;
    };
    const std::vector<st::SubPlotDef> plots{sub("A.xml", 1, {event("ANY", " battle_a.xml ", {""})}),
        sub("B.xml", 2, {event("THERE", "Battle_B.xml", {"Kuat"}), event("ELSEWHERE", "battle_c.xml", {"Fondor"})})};
    auto e = engine(plots);
    const auto start = [&](const char* planet) {
        st::TacticalNotice notice; notice.kind = st::Tactical::space_started; notice.planet = planet;
        e.clear_battle_plots();
        take(e.notify(std::nullopt, notice));
        return e.state().battle_plots;
    };
    expect(start("KUAT") == std::vector<st::BattlePlot>{{1, "BATTLE_A.XML"}, {2, "BATTLE_B.XML"}},
        "an empty list matches any planet; a list matches its planets, each plot for the event's owner");
    expect(start("Fondor") == std::vector<st::BattlePlot>{{1, "BATTLE_A.XML"}, {2, "BATTLE_C.XML"}}, "a perpetual event asks again");
    auto restored = engine(plots);
    take(restored.restore(st::State(e.state())));
    expect(restored.state().battle_plots == e.state().battle_plots && restored.digest() == e.digest(),
        "the running battle's plots survive a restore");
    e.clear_battle_plots();
    expect(e.state().battle_plots.empty(), "the list is dropped after the battle");
}

// #5922: a click on any command-bar control reaches the plots that name it, including a production card such as BFC's
// b_Create_26: the listener list excludes no name and the click command triggers the event.
void click_every_control() {
    auto e = engine({sub("P.xml", 1, {make("BFC", "STORY_CLICK_GUI", {"b_Create_26"}), make("QUEUE", "STORY_CLICK_GUI", {"b_queue_space_03"}),
        make("HELP", "STORY_CLICK_GUI", {"b_droid_help"})})});
    expect(e.click_listeners() == (Names{"B_CREATE_26", "B_DROID_HELP", "B_QUEUE_SPACE_03"}), "a production card, a queue slot and the help button are all listened to");
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(eawr::campaign::GameSession::create(session_setup()));
    // An event with no reward and no dialog leaves no record, so each carries one (refused here: no provider is bound).
    const auto rewarded = [](const char* name, const char* control) {
        auto event = make(name, "STORY_CLICK_GUI", {control});
        event.reward_type = "CREDITS"; event.reward_params[0] = {"1"};
        return event;
    };
    take(game.install_story({}, {{1, "p.xml"}}, {sub("P.xml", 1, {rewarded("BFC", "b_Create_26"), rewarded("QUEUE", "b_queue_space_03")})}));
    std::uint64_t sequence{};
    Names fired;
    for (const char* control : {"B_CREATE_26", "b_queue_space_03", "b_create_01"}) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{control}}));
        for (const auto& row : take(game.step(executor)).story_triggers) fired.push_back(row.event);
    }
    expect(fired == (Names{"BFC", "QUEUE"}), "a BFC production-card click reaches the story engine as STORY_CLICK_GUI, whatever the case, and an unnamed control does nothing");
}

void session_rewards() {
    const auto setup = session_setup();
    const auto plots = [] {
        return std::vector<st::SubPlotDef>{sub("R.xml", 1, {make("A", "STORY_ELAPSED", {"1"}), trig("GRANT", {{"A"}}, "SPAWN_HERO", {"Raise"}),
            trig("CASH", {{"A"}}, "CREDITS", {"50"}), trig("CASH2", {{"A"}}, "CREDITS", {"60"}),
            make("T5", "STORY_TECH_LEVEL", {"5"}), trig("FINALE", {{"T5"}}, "SPAWN_HERO", {"Finale"})})};
    };
    const auto note_count = [](const std::vector<eawr::core::Diagnostic>& rows, std::string_view text) {
        return std::count_if(rows.begin(), rows.end(), [&](const auto& d) { return d.code == "EAWR-STORY-0001" && d.message.find(text) != std::string::npos; });
    };
    for (const bool bound : {false, true}) {
        eawr::platform::ThreadWorkerAdapter executor(1);
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(game.install_story({}, {{1, "r.xml"}}, plots()));
        Names order;
        if (bound) game.set_story_rewards([&](gc::GalacticSession& world, const st::Triggered& record, const eawr::sim::PartitionExecutor&) {
            using Result = eawr::core::Result<eawr::campaign::GameSession::StoryRewardOutcome>;
            order.push_back(record.event);
            if (record.event == "GRANT") take(world.set_technology({1, 5, true, true})); // notifies the engine inside the apply
            if (record.reward_type == "CREDITS") return Result::success({false, "no wallet"});
            return Result::success({true, {}});
        });
        std::vector<eawr::campaign::GameTick> fired;
        for (int i = 0; i < 40; ++i) {
            auto tick = take(game.step(executor));
            if (!tick.story_triggers.empty()) fired.push_back(std::move(tick));
        }
        expect(fired.size() == 1, "the elapsed event fires once");
        const auto& tick = fired.front();
        std::vector<std::string> outcomes;
        for (const auto& row : tick.story_triggers) outcomes.push_back(row.outcome);
        if (bound) {
            // WST-20: the level GRANT sets triggers T5 and its dependant FINALE inside GRANT's reward, before A wakes CASH.
            expect(order == (Names{"GRANT", "FINALE", "CASH", "CASH2"}), "what a reward's notice triggers is rewarded before the next reward");
            expect(names(tick.story_triggers) == (Names{"FINALE", "GRANT", "CASH", "CASH2"}), "a record is published when its reward and all it caused are done");
            expect(outcomes == (std::vector<std::string>{"applied", "applied", "refused: no wallet", "refused: no wallet"}), "each record carries its outcome");
            expect(note_count(tick.diagnostics, "CREDITS not applied: no wallet") == 1, "a refusal is published once per reward type and reason, not per event");
        } else {
            expect(names(tick.story_triggers) == Names{"GRANT", "CASH", "CASH2"}, "without a provider the records are still published");
            expect(std::all_of(outcomes.begin(), outcomes.end(), [](const auto& o) { return o == "refused: no reward provider is bound"; }), "and refused by name");
            expect(note_count(tick.diagnostics, "SPAWN_HERO not applied: no reward provider is bound") == 1
                && note_count(tick.diagnostics, "CREDITS not applied: no reward provider is bound") == 1, "one note per reward type");
        }
    }
}
} // namespace

int case_galactic_story_engine_tests(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed-type-names") {
            const auto game = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
            if (!game || game->empty()) { std::cout << "SKIP: set EAWR_EAW_GAME_ROOT\n"; return 77; }
            installed_type_names(*game, std::nullopt, "stock");
            const auto mod = eawr::testing::environment("EAWR_REMAKE_MOD_ROOT");
            if (mod && !mod->empty()) installed_type_names(*game, std::filesystem::path(*mod), "mod");
            return galactic_test::failures ? 1 : 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--installed-associations") {
            installed_campaign_routes(argv[2], argv[3]);
            return galactic_test::failures ? 1 : 0;
        }
        order_and_prerequisites(); elapsed_time(); flags(); tech_levels(); click_gui(); open_corruption(); click_listeners(); click_command_codec(); perpetual_and_branches(); table_order(); table_order_against_model(); graph_rewards(); sub_plots_and_elements(); lua_plot_commands();
        land_battle_seam(); cycles_and_tactical_triggers(); digest_covers_clocks(); multiplayer_gate(); multiplayer_untagged_events(); hero_unlock_flavour_probe(); construction_refusals(); save_and_restore();
        loader(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-engine"));
        campaign_story_routes(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-engine"));
        check_destroyed_events(); battle_events(); battle_perpetual_and_classes(); conquest_events(); loss_events(); accumulate_events(); credit_and_base_loss_in_the_session(); counters_save_and_digest(); counter_restart_after_lua_edit(); travel_events(); planet_destroyed_events(); planetless_travel_events(); reward_notices_reach_only_live_events(); waiting_reward_keeps_its_place(); waiting_reward_survives_a_save(); move_events(); hero_moves_per_arrival(); hero_defeat_events(); tactical_destroy_events(); construct_events();
        session(); counters_in_the_game_checkpoint(); speech_queue(); speech_in_the_session(); text_and_corruption_events(); victory_and_forced_triggers(); landing_takeover(); land_mission_owner_side(); holocron_goals(); forced_clicks(); click_reaches_unseated_plots(); click_gates(); story_pause_toggle(); story_hud_requests(); story_tutorial_cursor_requests(); story_camera_requests(); story_tutorial_hud_rewards(); story_force_respawn(); story_planet_selection_lock(); story_special_slot(); story_scripted_selection(); story_selections_past_the_depth_limit(); story_lock_release(); story_objectives(); story_goal_rewards(); story_summary_close_completes_goal(); hud_generic_clicks(); planet_selection(); ability_type_locks(); space_tactical_plots(); retreat_blocks(); battle_switches(); click_every_control(); session_rewards(); published_story_fault(); hero_respawn_after_auto_resolve();
        sandbox_objectives();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
