#include "economy_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace economy_test_support {

void test_credit_adjustments() {
    for (const auto text : {"0.5", "1.0", "1.2"}) {
        const auto multiplier = Fixed::from_decimal(text).value();
        auto content = rules();
        for (auto& player : content.players) player.credit_multiplier = multiplier;
        const auto adjusted = [&](const Fixed amount) { return math::multiply(amount, multiplier).value(); };
        auto player = content.players[1];
        tactical::PlayerEconomy account;
        account.credits = units(10);
        expect(static_cast<bool>(tactical::change_credits(account, player, units(-11))) && account.credits == Fixed{},
            "WPR-12: excessive debit floors at zero without difficulty scaling");
        expect(static_cast<bool>(tactical::change_credits(account, player, units(20000)))
            && account.credits == adjusted(units(20000)), "WPR-12: skirmish balance exceeds lobby and campaign caps");
        const auto before = account.credits;
        expect(static_cast<bool>(tactical::change_credits(account, player, units(-100)))
            && account.credits.raw() == before.raw() - units(100).raw(), "WPR-12: AI debits are unscaled");
        expect(static_cast<bool>(tactical::change_credits(account, player, Fixed{})), "WPR-12: zero change is allowed");

        // Invalid production refunds use the same adjustment; human validity removal remains unpaid.
        for (const bool computer : {false, true}) {
            player.ai = computer;
            account.credits = units(1000);
            account.queues[0] = {{ship_type, ai_station, units(500), 100, 100}};
            // Half built at the last service (frame 50).
            const auto removed = tactical::service_production(account, player, 51,
                [](const auto&) { return false; }, [](const auto&) { return tactical::BuildKind::unit; });
            expect(removed && account.queues[0].empty() && account.credits.raw() == units(1000).raw()
                + (computer ? adjusted(units(250)).raw() : 0), "WPR-20/12: only AI validity removal refunds, at difficulty");
        }
        std::vector<std::string> expected;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto world = session(content);
            if (!world) return;
            for (const auto id : {human, ai}) {
                const auto station = id == human ? human_station : ai_station;
                expect(static_cast<bool>(world->submit(buy(0, id, 0, station, ship_type))), "WPR-12 buy records");
                expect(static_cast<bool>(world->submit(cancel(1, id, 1, 0))), "WPR-12 refund records");
                expect(static_cast<bool>(world->submit({{2, id, 2}, {}, tactical::CreditGrantPayload{units(20000)}})),
                    "WPR-12 bonus records");
            }
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto rate = Fixed::from_raw(content.income[0].per_frame.raw() + content.income[0].bonuses[0].per_frame.raw());
            for (std::uint64_t tick = 0; tick < 3; ++tick) {
                const auto stepped = world->step(executor);
                expect(static_cast<bool>(stepped), "WPR-12 credit tick succeeds");
                if (!stepped) return;
                hashes.push_back(stepped.value().state_sha256);
                // PU-17: the AI cancels before anything is built, so it gets nothing back.
                const auto ai_expected = units(5500).raw() + (tick >= 2 ? adjusted(units(20000)).raw() : 0) + static_cast<std::int64_t>(tick + 1) * adjusted(rate).raw();
                const auto human_expected = units(tick >= 2 ? 26000 : tick >= 1 ? 6000 : 5500).raw()
                    + static_cast<std::int64_t>(tick + 1) * rate.raw();
                expect(ledger(*world, ai)->credits.raw() == ai_expected && ledger(*world, human)->credits.raw() == human_expected,
                    "WPR-12: income, explicit refund and bonus scale for AI only; starting cash and debit stay exact");
            }
            if (expected.empty()) expected = hashes;
            expect(expected == hashes, "WPR-12: all difficulties agree on 1/2/4/8 workers");
            auto replay = tactical::TacticalSession::from_replay(world->record(), sensors, {}, motion(), std::nullopt, {}, {}, {}, content);
            expect(static_cast<bool>(replay), "WPR-12 difficulty replay binds");
            if (replay) for (const auto& hash : hashes) {
                const auto stepped = replay.value().step(executor);
                expect(stepped && stepped.value().state_sha256 == hash, "WPR-12 credit adjustments replay exactly");
            }
        }
    }
    auto invalid = rules();
    invalid.players[1].credit_multiplier = units(-1);
    expect(!tactical::validate_economy(invalid, setup().players), "WPR-12 negative multiplier is rejected");
    tactical::PlayerEconomy overflowing;
    overflowing.credits = Fixed::from_raw(std::numeric_limits<std::int64_t>::max() - 1);
    overflowing.queues[0] = {{ship_type, human_station, units(500), 100, 100}};
    const auto before = overflowing;
    const auto cancelled = tactical::cancel_build(overflowing, rules().players[0], tactical::BuildQueue::units, 0, 1);
    expect(!cancelled && overflowing == before, "WPR-12: overflowing refund preserves balance and queue for transactional failure");
}


// PU-35: the lane table and its sum.
void test_roster_gate() {
    tactical::TypeFlags flags(std::vector<tactical::TypeId>{0U, 0x01020304U, 0x010203ffU, 0xffffffffU, 0x1234567801020304ULL});
    const auto copied = flags;
    flags.clear();
    expect(copied.contains(0U) && copied.contains(0x01020304U) && copied.contains(0x010203ffU)
        && copied.contains(0xffffffffU) && copied.contains(0x1234567801020304ULL)
        && !copied.contains(0x1234567901020304ULL) && !copied.contains(0x01020404U) && !copied.contains(0xfffffffeU)
        && !flags.contains(0U), "indexed gate distinguishes all ID bytes and copies retain immutable flags");
    std::vector<tactical::TypeId> many;
    for (tactical::TypeId id = 0; id < 4096; ++id) many.push_back(id * 0x01010101010101ULL);
    const tactical::TypeFlags large(std::move(many));
    for (const auto id : {0ULL, 0x1234567801020304ULL, 0xffffffffffffffffULL}) {
        std::size_t small_work{}, large_work{};
        static_cast<void>(copied.contains(id, &small_work));
        static_cast<void>(large.contains(id, &large_work));
        expect(small_work <= 8 && large_work <= 8, "RG-04: gate query performs at most eight indexed reads regardless of roster size");
    }
    auto economy = rules();
    economy.disabled_types = {ship_type};
    // Intentionally leave the menu available: the authoritative content gate
    // rejects a stale/alternate station menu as well as a disabled UI button.
    auto world = session(economy);
    if (!world) return;
    expect(!world->build_allowed(ai, ai_station, ship_type), "RG-04: AI production discovery rejects a gated type");
    expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "gated human buy submitted");
    expect(static_cast<bool>(world->submit(buy(0, ai, 0, ai_station, ship_type))), "gated AI buy submitted");
    expect(static_cast<bool>(world->submit(reinforce(0, human, 1, ship_type, at(0, 0)))), "gated reinforcement submitted");
    const auto events = step_to(*world, 1);
    expect(events.size() == 3 && std::all_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == tactical::EventKind::order_rejected && event.reason == tactical::RejectReason::cannot_produce;
    }), "disabled ship cannot be human bought, AI built or reinforced");
    for (const auto& entry : world->ledgers()) {
        expect(entry.queues[0].empty() && entry.pool.empty(), "no gated production or pool entry");
    }
    const auto point = world->reinforcement_point(human, ship_type, at(0, 0));
    expect(point && !point.value(), "gated ship never offers a reinforcement preview");
    tactical::PlayerEconomy state;
    state.credits = units(6000);
    auto option = economy.menus[0].options[0];
    expect(tactical::queue_build(state, economy.players[0], economy, option, human_station, 0)
        == tactical::RejectReason::cannot_produce, "direct production also enforces the gate");
    economy.disabled_types.clear();
    option.available = false;
    expect(tactical::queue_build(state, economy.players[0], economy, option, human_station, 0)
        == tactical::RejectReason::cannot_produce, "unavailable options cannot bypass session admission");
    economy.disabled_types = {ship_type, ship_type};
    expect(!tactical::validate_economy(economy, setup().players), "duplicate gate IDs are rejected");
}


// WPR-15/16 (#6863): a queue-created income upgrade registers its own stream after that frame's income,
// pays from the next pass, replaces the lower level it removes, and ends with its station.
void test_upgrade_income() {
    constexpr tactical::TypeId level_two_type = 91;
    const auto make_rules = [&] {
        auto economy = rules();
        for (auto& menu : economy.menus) {
            for (auto& option : menu.options) {
                if (option.type != upgrade_type) continue;
                option.price = units(100);
                option.build_frames = 20;
                option.ai_build_frames = 20;
                option.available = true;
            }
            auto second = menu.options.back();
            second.type = level_two_type;
            menu.options.push_back(second);
        }
        tactical::UpgradeProfile first;
        first.type = upgrade_type;
        tactical::UpgradeProfile second;
        second.type = level_two_type;
        second.removes_previous = upgrade_type;
        economy.upgrades = {first, second};
        tactical::IncomeProfile stream;
        stream.base_value = units(50); stream.interval_seconds = units(10); stream.per_frame = Fixed::from_raw(one / 10);
        tactical::IncomeProfile better = stream;
        better.per_frame = Fixed::from_raw(one / 5);
        stream.source = upgrade_type;
        better.source = level_two_type;
        economy.income.push_back(stream);
        economy.income.push_back(better);
        return economy;
    };
    const auto station_rate = rules().income.front().per_frame.raw() + rules().income.front().bonuses.front().per_frame.raw();
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(setup(), sensors, {}, motion(), std::nullopt, {}, {}, {}, make_rules());
        expect(static_cast<bool>(created), "WPR-15: the income upgrade session is created");
        if (!created) continue;
        auto& world = created.value();
        eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(world.submit(buy(1, human, 0, human_station, upgrade_type))), "WPR-15: the upgrade buy is submitted");
        std::vector<std::int64_t> deltas;
        std::vector<bool> owned;
        auto previous = ledger(world, human)->credits;
        const auto advance = [&](const unsigned frames) {
            for (unsigned frame = 0; frame < frames; ++frame) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "WPR-15: an income upgrade step succeeds");
                if (!stepped) return;
                const auto& account = *ledger(world, human);
                deltas.push_back(account.credits.raw() - previous.raw());
                owned.push_back(!account.completed.empty());
                previous = account.credits;
            }
        };
        advance(40);
        const auto done = std::find(owned.begin(), owned.end(), true);
        expect(done != owned.end(), "WPR-15: the upgrade completes");
        if (done == owned.end()) continue;
        const auto completed = static_cast<std::size_t>(done - owned.begin());
        // The completion frame pays only the station (the stream appears after that frame's income); the
        // price is charged at the purchase frame, before this.
        expect(deltas[completed] == station_rate, "WPR-16: the completion frame pays no upgrade income");
        expect(deltas[completed + 1] == station_rate + Fixed::from_raw(one / 10).raw()
            && deltas.back() == deltas[completed + 1], "WPR-16: the next pass and every later one pay the stream");
        // WPR-22: the next level removes the lower one; the stream of the higher level replaces it.
        expect(static_cast<bool>(world.submit(buy(world.completed_tick() + 1, human, 1, human_station, level_two_type))),
            "WPR-22: the level-two buy is submitted");
        deltas.clear(); owned.clear();
        advance(40);
        expect(ledger(world, human)->completed.size() == 1 && ledger(world, human)->completed.front().type == level_two_type,
            "WPR-22: level two replaces level one");
        expect(deltas.back() == station_rate + Fixed::from_raw(one / 5).raw(), "WPR-22: only the higher stream pays");
        // PU-05 (#6863): the stream ends with its station.
        expect(static_cast<bool>(world.stage_remove(human_station)), "PU-05: the station is removed");
        advance(3);
        expect(deltas.back() == 0, "PU-05: a station lost takes its upgrade stream with it");
    }
}

// PU-09, WPR-16 (legacy #6997): a held upgrade's stream follows its authored sharing policy, as a station's stream does.
// The station pays nothing here, so every credit comes from the upgrade.
void test_upgrade_income_sharing() {
    constexpr std::int64_t rate = one / 10;
    const auto percent60 = Fixed::from_decimal("0.6").value();
    const auto reserved = math::multiply(Fixed::from_raw(rate), percent60).value().raw();
    struct Policy {
        std::string_view name;
        bool split, full, favors_owner;
        std::int64_t owner, teammate; // what each gets per frame
    };
    const std::vector<Policy> policies{
        {"no split pays the holder alone", false, false, false, rate, 0},
        {"split and full pays each teammate the whole stream", true, true, false, rate, rate},
        {"split alone divides the stream equally", true, false, false, rate / 2, rate / 2},
        {"owner favour reserves 60% and wins over full", true, true, true, reserved, (rate - reserved) / 2}};
    for (const auto& policy : policies) {
        const auto check = [&](const bool condition, const std::string_view what) {
            expect(condition, "PU-09 held upgrade, " + std::string(policy.name) + ": " + std::string(what));
        };
        auto start = setup();
        start.players.push_back({3, 0, rebel, tactical::player_flag_commandable});
        start.players.push_back({4, 1, empire, tactical::player_flag_commandable});
        auto economy = rules();
        economy.players.push_back({3, units(1000), 2, false, Fixed{}});
        economy.players.push_back({4, units(2000), 2, true, Fixed{}});
        economy.income.clear();
        tactical::IncomeProfile stream;
        stream.source = upgrade_type;
        stream.per_frame = Fixed::from_raw(rate);
        stream.split_with_allies = policy.split;
        stream.full_amount_to_everyone = policy.full;
        stream.split_favors_owner = policy.favors_owner;
        if (policy.favors_owner) stream.owner_income_percentage = percent60;
        economy.income.push_back(stream);
        tactical::UpgradeProfile upgrade;
        upgrade.type = upgrade_type;
        economy.upgrades = {upgrade};
        for (auto& menu : economy.menus) {
            auto& option = menu.options.back();
            option.price = units(100);
            option.build_frames = option.ai_build_frames = 5;
            option.available = true;
        }
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto created = tactical::TacticalSession::create(start, sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
            check(static_cast<bool>(created), "the session is created");
            if (!created) return;
            auto& world = created.value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            check(static_cast<bool>(world.submit(buy(0, human, 0, human_station, upgrade_type))), "the buy is submitted");
            std::vector<std::string> hashes;
            const auto advance = [&](const unsigned frames) {
                for (unsigned frame = 0; frame < frames; ++frame) {
                    const auto stepped = world.step(executor);
                    check(static_cast<bool>(stepped), "a step succeeds");
                    if (!stepped) return;
                    hashes.push_back(stepped.value().state_sha256);
                }
            };
            advance(20);
            check(ledger(world, human)->completed.size() == 1, "the upgrade is held");
            std::vector<std::int64_t> before;
            for (const auto player : {1U, 2U, 3U, 4U}) before.push_back(ledger(world, player)->credits.raw());
            advance(10);
            const auto gained = [&](const tactical::PlayerId player) {
                return ledger(world, player)->credits.raw() - before[player - 1];
            };
            check(gained(human) == 10 * policy.owner, "the holder's share");
            check(gained(3) == 10 * policy.teammate, "the teammate's share");
            check(gained(ai) == 0 && gained(4) == 0, "the other team gets nothing");
            if (reference.empty()) reference = hashes;
            else check(hashes == reference, "hashes equal on 1/2/4/8 workers");
        }
    }
}

// PU-08, WST-41 (legacy #6997): named locks reach a held upgrade's stream and its bonuses, per player, and a session saved
// with the upgrade held and the locks changed resumes with the same income.
void test_upgrade_income_locks() {
    constexpr std::int64_t base = one / 10;
    constexpr std::int64_t extra = one / 20;
    auto start = setup();
    start.story = tactical::StoryBattleSetup{}; // the battle's plot is the lock writer
    auto economy = rules();
    tactical::IncomeProfile stream;
    stream.source = upgrade_type;
    stream.per_frame = Fixed::from_raw(base);
    stream.name = "trade_route";
    stream.initially_enabled = false;
    // The second bonus stands for an event style: no trigger reaches it, so being enabled is not enough.
    stream.bonuses = {{Fixed::from_raw(extra), tactical::always_on, "trade_bonus", false, true},
        {units(1), tactical::always_on, "trade_event", true, false}};
    economy.income = {stream};
    tactical::UpgradeProfile upgrade;
    upgrade.type = upgrade_type;
    economy.upgrades = {upgrade};
    for (auto& menu : economy.menus) {
        auto& option = menu.options.back();
        option.price = units(100);
        option.build_frames = option.ai_build_frames = 5;
        option.available = true;
    }
    tactical::UnitAbilityProfile handler;
    handler.type_id = upgrade_type;
    handler.income_defaults = {{"Trade_Route", false}, {"Trade_Bonus", false}, {"Trade_Event", true}};
    tactical::AbilityTable abilities;
    abilities.profiles.push_back(handler);
    const auto create = [&] {
        return tactical::TacticalSession::create(start, sensors, {}, motion(), std::nullopt, {}, {}, abilities, economy);
    };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto created = create();
        expect(static_cast<bool>(created), "PU-08 held upgrade: the session is created");
        if (!created) return;
        auto& world = created.value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        std::uint64_t sequence = 0;
        const auto advance = [&](const unsigned frames) {
            for (unsigned frame = 0; frame < frames; ++frame) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "PU-08 held upgrade: a step succeeds");
                if (!stepped) return;
                hashes.push_back(stepped.value().state_sha256);
            }
        };
        const auto set_lock = [&](const char* name, const bool locked) {
            expect(static_cast<bool>(world.submit({{world.completed_tick() + 1, human, ++sequence}, {},
                tactical::ScriptStoryPayload{tactical::StoryCommand::ability_lock, human, locked, upgrade_type, name}})),
                "WST-41: the lock change is submitted");
            advance(3); // the change is in force before the measured frame
        };
        const auto income = [&](tactical::TacticalSession& session, const tactical::PlayerId player) {
            const auto before = ledger(session, player)->credits.raw();
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "PU-08 held upgrade: a measured step succeeds");
            if (stepped && &session == &world) hashes.push_back(stepped.value().state_sha256);
            return ledger(session, player)->credits.raw() - before;
        };
        expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, upgrade_type)))
            && static_cast<bool>(world.submit(buy(0, ai, 0, ai_station, upgrade_type))), "PU-08 held upgrade: both players buy");
        advance(20);
        expect(ledger(world, human)->completed.size() == 1 && ledger(world, ai)->completed.size() == 1,
            "PU-08 held upgrade: both players hold it");
        expect(income(world, human) == 0, "PU-08: a held stream that starts disabled pays nothing");
        set_lock("TRADE_ROUTE", false);
        expect(income(world, human) == base, "PU-08: the unlocked stream pays its base; neither the locked nor the event bonus counts");
        set_lock("TRADE_BONUS", false);
        expect(income(world, human) == base + extra, "PU-08: the unlocked bonus pays on top");
        expect(income(world, ai) == 0, "PU-08: another player's upgrade of the same type stays locked");

        const auto saved = world.save_checkpoint_state();
        auto fresh = create();
        expect(saved && fresh, "a held upgrade is saved and a fresh session created");
        if (!saved || !fresh) return;
        auto& restored = fresh.value();
        const bool loaded = static_cast<bool>(restored.load_checkpoint_state(saved.value()));
        expect(loaded, "a session with a held upgrade loads");
        if (!loaded) return;
        expect(ledger(restored, human)->completed == ledger(world, human)->completed
            && restored.state_sha256() == world.state_sha256(), "the restored session holds the same upgrade in the same state");
        expect(income(restored, human) == base + extra && income(world, human) == base + extra,
            "the restored upgrade goes on paying with its locks");
        expect(restored.state_sha256() == world.state_sha256(), "the restored session and the live one stay equal");

        set_lock("TRADE_ROUTE", true);
        expect(income(world, human) == 0, "PU-08: locking the stream stops the bonus with it");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "PU-08 held upgrade: hashes equal on 1/2/4/8 workers");
    }
}

// WPR-22 step 4 and WPR-33 (legacy #10523): a mod's faction choice replaces a hidden token that every choice
// requires. Buying one removes the token, so the others are refused.
void test_upgrade_replacement() {
    constexpr tactical::TypeId join_type = 91;
    constexpr tactical::TypeId other_type = 92;
    auto economy = rules();
    for (auto& menu : economy.menus) {
        const auto add = [&](const tactical::TypeId type) {
            tactical::BuildOption option{type, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades,
                units(100), 20, 20, 0, true};
            option.requirements.prerequisites = {upgrade_type};
            menu.options.push_back(option);
        };
        std::erase_if(menu.options, [](const auto& option) { return option.type == upgrade_type; });
        menu.options.push_back({upgrade_type, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades,
            units(100), 20, 20, 0, true});
        add(join_type);
        add(other_type);
    }
    tactical::UpgradeProfile token;
    token.type = upgrade_type;
    tactical::UpgradeProfile join;
    join.type = join_type;
    join.removes_previous = upgrade_type;
    auto other = join;
    other.type = other_type;
    economy.upgrades = {token, join, other};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(setup(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(created), "WPR-22: the replacement session is created");
        if (!created) continue;
        auto& world = created.value();
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto advance = [&](const unsigned frames) {
            for (unsigned frame = 0; frame < frames; ++frame) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "WPR-22: a replacement step succeeds");
                if (!stepped) return;
                hashes.push_back(stepped.value().state_sha256);
            }
        };
        expect(!world.build_allowed(human, human_station, join_type), "WPR-33: a choice needs the token");
        expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, upgrade_type))), "WPR-22: token buy");
        advance(25);
        expect(world.build_allowed(human, human_station, join_type) && world.build_allowed(human, human_station, other_type),
            "WPR-33: the held token admits every choice");
        expect(static_cast<bool>(world.submit(buy(world.completed_tick() + 1, human, 1, human_station, join_type))),
            "WPR-22: choice buy");
        advance(30);
        const auto& completed = ledger(world, human)->completed;
        expect(completed.size() == 1 && completed.front().type == join_type, "WPR-22: the choice replaces the token");
        expect(!world.build_allowed(human, human_station, other_type), "WPR-33: the other choices are closed");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "WPR-22: replacement hashes equal at 1/2/4/8 workers");
    }
}

// PC-01, PU-02 to PU-04: 5 credits a second each.
void test_income() {
    auto world = session();
    if (!world) return;
    step_to(*world, 300);
    const auto* mine = ledger(*world, human);
    const auto* theirs = ledger(*world, ai);
    expect(mine != nullptr && std::abs(real(mine->credits) - 6050) < 1e-3, "PC-01: 6000 + 300 frames x 1/6 = 6050");
    expect(theirs != nullptr && mine != nullptr && theirs->credits == mine->credits, "PC-01: each player earns its own station's");
    const auto views = world->snapshot()->economy();
    expect(views.size() == 2 && mine != nullptr && views[0].credits == mine->credits && views[0].population_cap == 25,
        "the snapshot carries the ledger");
    // PU-05: the stream ends with its station.
    expect(static_cast<bool>(world->stage_remove(human_station)), "the human station is removed");
    const auto before = ledger(*world, human)->credits;
    step_to(*world, 310);
    expect(ledger(*world, human)->credits == before, "PU-05: no station, no income");
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto economy = rules(); economy.income.front().bonuses.front().hardpoint = 0;
        tactical::DurabilityProfile station; station.type_id = station_type; station.max_hull = units(1000);
        station.hardpoints = {{tactical::HardpointRole::other, true, units(50)},
            {tactical::HardpointRole::other, true, units(500)}};
        tactical::DurabilityTable health; health.profiles = {station};
        auto created = tactical::TacticalSession::create(setup(), sensors, health, motion(), std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(created), "WHD-05: dock income fixture creates"); if (!created) continue;
        auto& dock = created.value();
        expect(static_cast<bool>(dock.submit({{2, human, 0}, {human_station}, tactical::DamagePayload{units(50), 0}})),
            "WHD-05: supply dock loss submits");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        auto previous = ledger(dock, human)->credits;
        for (unsigned frame = 0; frame < 7; ++frame) {
            const auto stepped = dock.step(executor);
            expect(static_cast<bool>(stepped), "WHD-05: dock income tick succeeds"); if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
            const auto current = ledger(dock, human)->credits;
            if (frame == 1) expect(current.raw() - previous.raw() == economy.income.front().per_frame.raw()
                + economy.income.front().bonuses.front().per_frame.raw(), "WHD-05: standing dock adds its bonus");
            if (frame >= 5) expect(current.raw() - previous.raw() == economy.income.front().per_frame.raw(),
                "WHD-05: destroyed dock ends only its bonus, base station income continues");
            previous = current;
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WHD-05: supply dock hashes equal at 1/2/4/8 workers");
    }
    // PU-08/WHD-05: the latest dock notification controls every same-owner/type
    // source, remains after its writer is removed, and stays isolated by owner.
    reference.clear();
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto start = setup();
        start.units.push_back({3, station_type, human, at(0, 0), math::identity_quat(), {}});
        auto economy = rules();
        economy.income.front().per_frame = {};
        auto& bonus = economy.income.front().bonuses.front();
        bonus.per_frame = units(1);
        bonus.name = "income_dock";
        bonus.initially_enabled = false;
        tactical::AbilityTable abilities;
        tactical::UnitAbilityProfile handler;
        handler.type_id = station_type;
        handler.income_defaults.emplace("Income_Dock", false);
        abilities.profiles.push_back(handler);
        tactical::DurabilityProfile station;
        station.type_id = station_type;
        station.max_hull = units(1000);
        station.hardpoints = {{tactical::HardpointRole::other, true, units(50)},
            {tactical::HardpointRole::other, true, units(500)}};
        station.hardpoints.front().special_ability_name = "INCOME_DOCK";
        tactical::DurabilityTable health;
        health.profiles = {station};
        auto created = tactical::TacticalSession::create(start, sensors, health, motion(), {}, {}, {}, abilities, economy);
        expect(static_cast<bool>(created), "PU-08 named dock session creates");
        if (!created) continue;
        auto& live = created.value();
        expect(static_cast<bool>(live.submit({{2, human, 0}, {human_station},
            tactical::DamagePayload{units(100), 0}})), "PU-08 named dock loss submits");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        Fixed previous = ledger(live, human)->credits;
        const auto advance = [&] {
            const auto result = live.step(executor);
            expect(static_cast<bool>(result), "PU-08 named dock lifecycle steps");
            if (result) hashes.push_back(result.value().state_sha256);
            return static_cast<bool>(result);
        };
        for (unsigned frame = 1; frame <= 5; ++frame) {
            if (!advance()) break;
            const auto current = ledger(live, human)->credits;
            if (frame == 1) expect(current.raw() - previous.raw() == units(2).raw(),
                "PU-08 creation unlock enables both same-owner income sources");
            if (frame == 5) expect(current == previous,
                "PU-08 losing one dock locks both same-owner sources despite the second dock");
            previous = current;
        }
        expect(ledger(live, ai)->credits == units(6005), "PU-08 named dock lock is isolated by owner");
        const auto checkpoint = live.save_checkpoint_state();
        auto restored = tactical::TacticalSession::create(start, sensors, health, motion(), {}, {}, {}, abilities, economy);
        expect(checkpoint && restored, "PU-08 locked income checkpoint and fresh session create");
        bool restored_ok = false;
        if (checkpoint && restored) {
            restored_ok = static_cast<bool>(restored.value().load_checkpoint_state(checkpoint.value()));
            expect(restored_ok && restored.value().state_sha256() == live.state_sha256(),
                "PU-08 checkpoint restores the retained owner/type income locks exactly");
            const auto recaptured = restored.value().save_checkpoint_state();
            expect(recaptured && recaptured.value() == checkpoint.value(), "PU-08 named-lock checkpoint bytes round trip");
        }
        expect(static_cast<bool>(live.stage_remove(human_station)), "PU-08 dock writer removal succeeds");
        if (restored_ok) expect(static_cast<bool>(restored.value().stage_remove(human_station)), "PU-08 restored dock writer removal succeeds");
        advance();
        expect(ledger(live, human)->credits == previous, "PU-08 removing the lock writer does not unlock the remaining source");
        if (restored_ok) {
            const auto resumed = restored.value().step(executor);
            expect(resumed && resumed.value().state_sha256 == live.state_sha256(), "PU-08 restored lock survives writer removal identically");
        }
        expect(static_cast<bool>(live.stage_spawn({4, station_type, human, at(-1000, 0), math::identity_quat(), {}})),
            "PU-08 new dock source spawns");
        if (restored_ok) expect(static_cast<bool>(restored.value().stage_spawn({4, station_type, human, at(-1000, 0), math::identity_quat(), {}})),
            "PU-08 restored new dock source spawns");
        advance();
        if (restored_ok) {
            const auto resumed = restored.value().step(executor);
            expect(resumed && resumed.value().state_sha256 == live.state_sha256(), "PU-08 restored lock re-enables income identically");
        }
        expect(ledger(live, human)->credits.raw() - previous.raw() == units(2).raw(),
            "PU-08 fresh dock unlock restores both same-owner sources");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "PU-08 named dock lifecycle hashes equal on 1/2/4/8 workers");
    }
}

// PU-06, WBF-23 (legacy #11881): between exactly three groups of allies, the two that earn less than the leading one each get
// their difference to it times the authored percentage, every frame.
void test_losing_team_bonus() {
    constexpr tactical::PlayerId third = 3;
    constexpr tactical::PlayerId fourth = 4;
    const auto rate = Fixed::from_decimal("0.25").value();
    using Gains = std::map<tactical::PlayerId, std::int64_t>;
    // The rule itself. `space`: the star base condition applies.
    {
        using Row = tactical::TeamIncome;
        const auto row = [](const tactical::PlayerId player, const tactical::TeamId team, const std::int64_t income,
                             const bool beaten = false, const bool starbase = false) {
            return Row{player, team, units(income), beaten, starbase, {}};
        };
        const auto paid = [&](std::vector<Row> rows, const bool space = false) {
            const auto done = tactical::share_losing_team_bonus(rows, rate, space);
            expect(static_cast<bool>(done), "PU-06: the bonus is worked out");
            Gains result;
            for (const auto& account : rows) result.emplace(account.player, account.bonus.raw());
            return result;
        };
        const std::vector<Row> rows{row(1, 5, 12), row(2, 7, 8), row(3, 9, 4), row(4, 9, 0)};
        const Gains expected{{1, 0}, {2, one}, {3, 0}, {4, 2 * one}};
        expect(paid(rows) == expected, "PU-06: incomes 12, 8, (4, 0) at 25% pay 0, 1, (0, 2)");
        expect(paid({rows[3], rows[1], rows[2], rows[0]}) == expected, "PU-06: the order of the accounts does not matter");
        expect(paid({rows[0], rows[1]}) == Gains{{1, 0}, {2, 0}}, "PU-06: two groups never get a bonus");
        expect(paid({row(1, 5, 12), row(2, 7, 8), row(3, 9, 4), row(4, 11, 0)}) == Gains{{1, 0}, {2, 0}, {3, 0}, {4, 0}},
            "PU-06: with four independent sides nobody gets anything");
        expect(paid({row(1, 5, 12), row(2, 7, 4), row(3, 9, 4)}) == Gains{{1, 0}, {2, 2 * one}, {3, 2 * one}},
            "PU-06: two lower groups at the same income each get their full bonus");
        expect(paid({row(1, 5, 12), row(2, 7, 12), row(3, 9, 4)}) == Gains{{1, 0}, {2, 0}, {3, 2 * one}},
            "PU-06: a group level with the leader has no difference to make up");
        expect(paid({row(1, 5, 12), row(2, 7, 8), row(3, 9, 0), row(4, 9, 0)}) == Gains{{1, 0}, {2, one}, {3, 3 * one / 2}, {4, 3 * one / 2}},
            "PU-06: a group without income shares in equal parts");
        expect(paid({row(1, 5, 24), row(2, 7, 24), row(3, 9, 4), row(4, 9, 2), row(5, 9, 2)})
                == Gains{{1, 0}, {2, 0}, {3, 2 * one}, {4, 3 * one}, {5, 3 * one}},
            "PU-06: three members get 1/2, 3/4 and 3/4 of a bonus of 4, more than the bonus together");
        expect(paid({rows[0], rows[1], rows[2], row(4, 9, 0, true)}) == Gains{{1, 0}, {2, one}, {3, 0}, {4, 0}},
            "PU-06: the part of a beaten member goes to nobody");
        expect(paid({rows[0], rows[1], row(3, 9, 0, true), row(4, 9, 0)}) == Gains{{1, 0}, {2, one}, {3, 0}, {4, 3 * one / 2}},
            "PU-06: a beaten member still counts in the shares of the others");
        expect(paid({rows[0], rows[1], row(3, 9, 0, true), row(4, 9, 0, true)}) == Gains{{1, 0}, {2, one}, {3, 0}, {4, 0}},
            "PU-06: a wholly beaten group is still the third group, but is not paid");
        expect(paid(rows, true) == Gains{{1, 0}, {2, 0}, {3, 0}, {4, 0}}, "PU-06: in space a group without a star base gets nothing");
        expect(paid({rows[0], row(2, 7, 8, false, true), row(3, 9, 4, false, true), row(4, 9, 0, false, true)}, true) == expected,
            "PU-06: in space a group with a star base is paid like on land");
        auto free = rows;
        expect(static_cast<bool>(tactical::share_losing_team_bonus(free, Fixed{}, false))
                && std::all_of(free.begin(), free.end(), [](const Row& account) { return account.bonus == Fixed{}; }),
            "PU-06: a zero percentage pays nothing");
    }
    // Group 1 has two stations, group 2 one, group 3 (two players) none, but it may hold a star base without income.
    enum class Sides { two, three, four };
    struct Case {
        Sides sides{Sides::three};
        Fixed rate{};
        std::optional<tactical::PlayerId> base_owner{};
        bool leaves{}; // the fourth player leaves the battle in the first frame
        bool base_falls{}; // the extra star base is destroyed in the third frame
        bool structures{}; // the star base's type also has the ground-structure role
    };
    const auto battle = [&](const Case& test) {
        auto start = setup();
        const auto team = test.sides == Sides::two ? 1U : 2U;
        start.players.push_back({third, team, rebel, tactical::player_flag_commandable});
        start.players.push_back({fourth, test.sides == Sides::four ? 3U : team, empire, tactical::player_flag_commandable});
        start.units.push_back({3, station_type, human, at(-3000, 1000), math::identity_quat(), {}});
        if (test.base_owner) start.units.push_back({4, ship_type, *test.base_owner, at(0, 4000), math::identity_quat(), {}});
        start.departure_policy = tactical::MultiplayerDeparturePolicy{{human, ai, third, fourth}};
        return start;
    };
    tactical::CombatTable bases; // the station and, as a base without a stream, the ship type
    for (const auto type : {ship_type, station_type}) {
        tactical::CombatProfile profile;
        profile.type_id = type;
        profile.star_base = true;
        bases.profiles.push_back(profile);
    }
    tactical::DurabilityTable health;
    tactical::DurabilityProfile base_health;
    base_health.type_id = ship_type;
    base_health.max_hull = units(10);
    health.profiles = {base_health};
    const auto content = [&](const Fixed share, const bool structures) {
        auto economy = rules();
        economy.players.push_back({third, units(1000), 2, false, Fixed{}});
        economy.players.push_back({fourth, units(2000), 2, true, Fixed{}});
        economy.losing_team_bonus = share;
        if (structures) economy.ground_structures = {ship_type};
        return economy;
    };
    struct Run {
        std::vector<std::string> hashes;
        Gains gained;
    };
    constexpr std::int64_t frames = 10;
    const auto run = [&](const Case& test, const unsigned workers) {
        Run result;
        const auto economy = content(test.rate, test.structures);
        const auto create = [&] {
            return tactical::TacticalSession::create(battle(test), sensors, health, motion(), std::nullopt, bases, {}, {}, economy);
        };
        auto created = create();
        expect(static_cast<bool>(created), "PU-06: the battle is created");
        if (!created) return result;
        auto& world = created.value();
        if (test.leaves)
            expect(static_cast<bool>(world.submit({{0, fourth, 0}, {}, tactical::QuitPayload{}})), "PU-06: the player leaves");
        if (test.base_falls)
            expect(static_cast<bool>(world.submit({{2, *test.base_owner, 1}, {4}, tactical::DamagePayload{units(100)}})),
                "PU-06: the star base is hit");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::optional<tactical::TacticalSession> loaded; // saved and loaded half-way, then stepped beside the live one
        for (std::int64_t frame = 0; frame < frames; ++frame) {
            const auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "PU-06: a step succeeds");
            if (!stepped) return result;
            result.hashes.push_back(stepped.value().state_sha256);
            if (loaded) {
                const auto resumed = loaded->step(executor);
                expect(resumed && resumed.value().state_sha256 == result.hashes.back(), "PU-06: a loaded battle goes on the same");
            }
            if (frame != frames / 2) continue;
            const auto saved = world.save_checkpoint_state();
            auto fresh = create();
            const bool restored = saved && fresh && fresh.value().load_checkpoint_state(saved.value());
            expect(restored, "PU-06: the battle saves and loads");
            if (restored) loaded.emplace(std::move(fresh).value());
        }
        for (const auto& account : economy.players)
            result.gained[account.player] = ledger(world, account.player)->credits.raw() - account.credits.raw();
        auto replay = tactical::TacticalSession::from_replay(world.record(), sensors, health, motion(), std::nullopt, bases, {}, {}, economy);
        expect(static_cast<bool>(replay), "PU-06: the recording binds");
        if (!replay) return result;
        for (const auto& hash : result.hashes) {
            const auto stepped = replay.value().step(executor);
            expect(stepped && stepped.value().state_sha256 == hash, "PU-06: the recording plays back exactly");
        }
        return result;
    };
    const auto base = rules();
    const auto station = base.income.front().per_frame.raw() + base.income.front().bonuses.front().per_frame.raw();
    const auto middle = math::multiply(Fixed::from_raw(station), rate).value().raw();
    const auto each = math::multiply(Fixed::from_raw(2 * station), rate).value().raw() / 2;
    const auto reference = run({Sides::three, rate, fourth}, 1);
    expect(each > 0 && reference.gained == Gains{{human, frames * 2 * station}, {ai, frames * (station + middle)},
            {third, frames * each}, {fourth, frames * each}},
        "PU-06: each lower group gets a quarter of its own difference; an ally's star base is enough");
    for (const auto workers : {2U, 4U, 8U})
        expect(run({Sides::three, rate, fourth}, workers).hashes == reference.hashes, "PU-06: hashes equal on 1/2/4/8 workers");
    expect(run({Sides::three, rate, third}, 1).gained == reference.gained, "PU-06: its own star base is enough too");
    const Gains third_group_unpaid{{human, frames * 2 * station}, {ai, frames * (station + middle)}, {third, 0}, {fourth, 0}};
    expect(run({Sides::three, rate, std::nullopt}, 1).gained == third_group_unpaid, "PU-06: a group without a star base gets nothing in space");
    expect(run({Sides::three, rate, human}, 1).gained == third_group_unpaid, "PU-06: an enemy's star base does not count");
    const auto left = run({Sides::three, rate, third, true}, 1);
    expect(left.gained.at(third) == frames * each && left.gained.at(fourth) == frames * each,
        "PU-06: a player that left is still paid while its alliance has a star base");
    const auto fallen = run({Sides::three, rate, third, false, true, true}, 1);
    expect(fallen.gained.at(third) > 0 && fallen.gained.at(third) < frames * each && fallen.gained.at(ai) == frames * (station + middle),
        "PU-06: the bonus ends with the star base");
    expect(!fallen.hashes.empty() && fallen.hashes == run({Sides::three, rate, third, false, true, false}, 1).hashes,
        "PU-06: in space the loss of a ground structure marks nobody");
    const Gains streams_only{{human, frames * 2 * station}, {ai, frames * station}, {third, 0}, {fourth, 0}};
    expect(run({Sides::four, rate, fourth}, 1).gained == streams_only, "PU-06: four independent sides get no bonus");
    expect(run({Sides::three, Fixed{}, fourth}, 1).gained == streams_only, "PU-06: zero turns the bonus off");
    expect(run({Sides::two, rate, fourth}, 1).hashes == run({Sides::two, Fixed{}, fourth}, 1).hashes,
        "PU-06: a battle of two teams is the same with and without it");
}

// PC-02, PU-15, PU-16.
void test_team_production() {
    std::vector<std::string> expected_hashes;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto start = setup();
        start.players.push_back({3, 0, rebel, tactical::player_flag_commandable});
        start.players.push_back({4, 1, empire, tactical::player_flag_commandable});
        auto economy = rules();
        economy.players.push_back({3, units(1000), 2, false, Fixed{}});
        economy.players.push_back({4, units(2000), 2, true, Fixed{}});
        economy.max_queue = 1;
        economy.income.front().split_with_allies = true;
        economy.income.front().full_amount_to_everyone = true;
        for (auto& menu : economy.menus) {
            auto& option = menu.options.front();
            option.build_frames = option.ai_build_frames = 2;
            option.requirements.prerequisites = {station_type};
            option.requirements.current_player = 1;
        }
        auto created = tactical::TacticalSession::create(start, sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(created), "WPR-33: create four players with two shared producers");
        if (!created) return;
        auto& world = created.value();
        eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const auto player : {1U, 2U, 3U, 4U}) {
            const auto station = player % 2 == 1 ? human_station : ai_station;
            expect(world.build_allowed(player, station, ship_type), "WPR-33: shared station prerequisite qualifies for each teammate");
            expect(static_cast<bool>(world.submit(buy(0, player, 0, station, ship_type))), "WPR-30: each teammate buys independently");
        }
        expect(static_cast<bool>(world.submit(buy(0, 3, 1, ai_station, ship_type))), "WPR-33: enemy station request records");
        expect(static_cast<bool>(world.submit(buy(1, 3, 2, human_station, ship_type))), "WPR-33: duplicate local purchase records");
        std::vector<std::string> hashes;
        const auto advance = [&] {
            const auto result = world.step(executor);
            expect(static_cast<bool>(result), "WPR-30: team production tick succeeds");
            if (result) hashes.push_back(result.value().state_sha256);
        };
        advance();
        for (const auto player : {1U, 2U, 3U, 4U}) {
            const auto* account = ledger(world, player);
            expect(account && account->queues[0].size() == 1, "WPR-30: queue belongs to buyer, not station owner");
        }
        const auto* owner = ledger(world, 1);
        const auto* teammate = ledger(world, 3);
        expect(owner && teammate && owner->credits.raw() - teammate->credits.raw() == units(5000).raw(),
            "WPR-11/30: both pay their own price and receive the full shared income");
        // PU-03: the owner and the ally each get the full amount, neither a share of it.
        const std::array<std::int64_t, 2> before{owner ? owner->credits.raw() : 0, teammate ? teammate->credits.raw() : 0};
        advance();
        const auto full = economy.income.front().per_frame.raw() + economy.income.front().bonuses.front().per_frame.raw();
        expect(full > 0 && ledger(world, 1)->credits.raw() - before[0] == full && ledger(world, 3)->credits.raw() - before[1] == full,
            "PU-03: a frame pays the station's full income to its owner and to the ally");
        advance();
        for (const auto player : {1U, 2U, 3U, 4U})
            expect(ledger(world, player)->pool == std::vector<tactical::TypeId>{ship_type},
                "WPR-22: same-station queues complete independently into each buyer's pool");
        expect(ledger(world, 3)->credits.raw() - units(500).raw() == ledger(world, 1)->credits.raw() - units(5500).raw(),
            "WPR-33: enemy and duplicate requests do not debit the second human");
        expect(static_cast<bool>(world.submit(reinforce(3, 3, 3, ship_type, at(-1000, 500)))),
            "WPR-32: second human deploys its own pooled purchase");
        expect(static_cast<bool>(world.submit(reinforce(3, 4, 1, ship_type, at(1000, -500)))),
            "WPR-32: opposing second AI deploys its own pooled purchase");
        advance();
        const auto deployed = world.units();
        for (const auto player : {3U, 4U}) {
            expect(ledger(world, player)->pool.empty(), "WPR-32: deployment consumes the buyer's pool");
            expect(std::any_of(deployed.begin(), deployed.end(), [&](const auto& unit) {
                return unit.owner == player && unit.type_id == ship_type;
            }), "WPR-32: deployed ship retains the second teammate's ownership/colour key");
            const auto views = world.snapshot()->economy();
            const auto view = std::find_if(views.begin(), views.end(), [player](const auto& value) { return value.player == player; });
            expect(view != views.end() && view->population == 2 && view->population_cap == 2,
                "WPR-41: population is charged to the deploying teammate's cap");
        }
        expect(ledger(world, 1)->pool.size() == 1 && ledger(world, 2)->pool.size() == 1,
            "WPR-32: teammates' deployment leaves both station owners' purchases pooled");
        if (expected_hashes.empty()) expected_hashes = hashes;
        expect(hashes == expected_hashes, "team production/reinforcement hashes agree on 1/2/4/8 workers");
        auto replay = tactical::TacticalSession::from_replay(world.record(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(replay), "shared producer replay binds four accounts");
        if (!replay) continue;
        for (const auto& hash : hashes) {
            const auto result = replay.value().step(executor);
            expect(result && result.value().state_sha256 == hash, "shared production and deployment replay exactly");
        }
    }
}

// PU-22: neither the forces a battle starts with nor the squadrons a station launches count toward the
// population; a bought ship does (PU-21).
void test_free_forces_population() {
    auto start = setup();
    start.units.push_back({3, ship_type, human, at(-2000, 0), math::identity_quat(), {}});
    start.units.push_back({4, craft_type, human, at(-2000, 500), math::identity_quat(), {}});
    start.units.push_back({5, craft_type, human, at(-2020, 520), math::identity_quat(), {}});
    start.units.push_back({6, craft_type, human, at(-2020, 480), math::identity_quat(), {}});
    start.units.push_back({7, squadron_type, human, at(-2000, 500), math::identity_quat(), {}});
    start.squadrons = {{7, {4, 5, 6}}};
    auto table = motion();
    tactical::SpawnerProfile hangar;
    hangar.type_id = station_type;
    hangar.entries = {{squadron_type, 1, 0}};
    hangar.delay_frames = 150;
    hangar.bays = {{0, at(20, 0, -10), at(1, 0, -1)}};
    table.squadrons.spawners = {hangar};
    const auto population = [](const tactical::TacticalSession& world) {
        std::uint32_t result = 1000;
        const auto snapshot = world.snapshot();
        for (const auto& view : snapshot->economy()) {
            if (view.player == human) result = view.population;
        }
        return result;
    };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(start, sensors, {}, table, std::nullopt, {}, {}, {}, rules());
        expect(static_cast<bool>(created), "PU-22: the session with starting forces is created");
        if (!created) return;
        auto& world = created.value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        expect(population(world) == 0, "PU-22: the starting ship and squadron do not count");
        const auto advance = [&](const std::uint64_t tick) {
            while (world.completed_tick() < tick) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "PU-22: a step succeeds");
                if (!stepped) return;
                hashes.push_back(stepped.value().state_sha256);
            }
        };
        advance(60);
        const auto owned = world.units();
        expect(std::count_if(owned.begin(), owned.end(), [](const auto& unit) {
            return unit.owner == human && unit.type_id == squadron_type;
        }) == 2, "PU-22: the station has launched its squadron");
        expect(population(world) == 0, "PU-22: a launched squadron does not count");
        expect(static_cast<bool>(world.submit(buy(60, human, 0, human_station, ship_type))), "PU-22: the purchase submits");
        advance(520);
        expect(static_cast<bool>(world.submit(reinforce(520, human, 1, ship_type, at(0, 0)))), "PU-22: the arrival submits");
        advance(522);
        expect(population(world) == 2, "PU-21: the bought ship counts its 2, alone");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "PU-22: the free forces hash alike on 1/2/4/8 workers");
    }
}

void test_credit_grant() {
    auto world = session();
    auto baseline = session();
    if (!world || !baseline) return;
    expect(static_cast<bool>(world->submit({{0, ai, 0}, {}, tactical::CreditGrantPayload{units(6000)}})),
        "SAE-07: positive credit grant submits without a unit");
    const auto events = step_to(*world, 1);
    step_to(*baseline, 1);
    expect(ledger(*world, ai)->credits.raw() - ledger(*baseline, ai)->credits.raw() == units(6000).raw(),
        "SAE-07: grant adds exactly 6000 beyond ordinary income");
    expect(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == tactical::EventKind::order_accepted && event.order == tactical::OrderKind::credit_grant;
    }), "SAE-07: grant publishes the ordinary command receipt");
    expect(!world->submit({{1, ai, 1}, {}, tactical::CreditGrantPayload{Fixed{}}}), "SAE-07: zero grant is malformed");
    expect(!world->submit({{1, ai, 1}, {}, tactical::CreditGrantPayload{units(-1)}}), "SAE-07: negative grant is malformed");
    expect(!world->submit({{1, ai, 1}, {ai_station}, tactical::CreditGrantPayload{units(1)}}), "SAE-07: grant lists no unit");
}

void test_buy() {
    auto world = session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(10, human, 0, human_station, ship_type))), "the buy is submitted");
    auto events = step_to(*world, 11);
    expect(!events.empty() && events.back().kind == tactical::EventKind::order_accepted
            && events.back().order == tactical::OrderKind::buy && events.back().unit == human_station,
        "PC-02: the buy is accepted");
    const auto after_buy = real(ledger(*world, human)->credits);
    expect(std::abs(after_buy - (6000 + 11.0 / 6 - 500)) < 1e-3, "PU-15: the price is paid when queued");
    step_to(*world, 460);
    expect(ledger(*world, human)->pool.empty(), "PU-16: not done before 450 frames");
    step_to(*world, 461);
    expect(ledger(*world, human)->pool == std::vector<tactical::TypeId>{ship_type}, "PC-02: done 450 frames after the buy");
    expect(ledger(*world, human)->queues[0].empty(), "the queue is empty again");
}

// PC-04, PU-11, PU-14, PU-15.
void test_refusals() {
    auto world = session();
    if (!world) return;
    for (std::uint64_t index = 0; index < 6; ++index) {
        expect(static_cast<bool>(world->submit(buy(0, human, index, human_station, ship_type))), "a human buy is submitted");
        expect(static_cast<bool>(world->submit(buy(0, ai, index, ai_station, ship_type))), "an AI buy is submitted");
    }
    expect(static_cast<bool>(world->submit(buy(1, human, 0, ai_station, ship_type))), "a buy at the enemy station");
    expect(static_cast<bool>(world->submit(buy(1, human, 1, human_station, upgrade_type))), "an upgrade buy");
    const auto events = step_to(*world, 2);
    std::size_t human_accepted = 0;
    std::size_t ai_accepted = 0;
    std::vector<tactical::RejectReason> reasons;
    for (const auto& event : events) {
        if (event.kind == tactical::EventKind::order_accepted) (event.player == human ? human_accepted : ai_accepted) += 1;
        if (event.kind == tactical::EventKind::order_rejected) reasons.push_back(event.reason);
    }
    expect(human_accepted == 5 && ai_accepted == 6, "PC-04: a human queues five, the AI more");
    expect(reasons == std::vector<tactical::RejectReason>{tactical::RejectReason::queue_full,
                          tactical::RejectReason::cannot_produce, tactical::RejectReason::cannot_produce},
        "PU-14, PU-11, PU-20: a full queue, an enemy station and an unavailable upgrade are refused");
    auto poor = session(rules(400));
    if (!poor) return;
    expect(static_cast<bool>(poor->submit(buy(0, human, 0, human_station, ship_type))), "a buy too dear is submitted");
    const auto refused = step_to(*poor, 1);
    expect(!refused.empty() && refused.back().reason == tactical::RejectReason::insufficient_credits
            && std::abs(real(ledger(*poor, human)->credits) - (400 + 1.0 / 6)) < 1e-3,
        "PU-15: too few credits: refused and nothing paid");
}

// PC-03, PU-17.
void test_cancel() {
    auto world = session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "buy a ship");
    expect(static_cast<bool>(world->submit(buy(0, human, 1, human_station, squadron_type))), "buy a squadron");
    expect(static_cast<bool>(world->submit(cancel(100, human, 0, 0))), "cancel the ship");
    expect(static_cast<bool>(world->submit(cancel(100, human, 1, 5))), "cancel a missing entry");
    const auto events = step_to(*world, 101);
    const auto retained = world->snapshot();
    const auto cues = retained->economy_cues();
    expect(cues.size() == 3 && cues[0].type == ship_type && cues[1].type == squadron_type
        && cues[2].type == ship_type && cues[2].tick == 100
        && cues[2].kind == tactical::BattleEconomyCue::Kind::cancelled,
        "WPR-30/31: accepted buys and cancel retain their type; refused cancel is silent");
    const tactical::TacticalSnapshot silent(0, {}, {}, {}, {});
    const tactical::TacticalSnapshot annotated(0, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {},
        std::make_shared<const std::vector<tactical::BattleEconomyCue>>(cues.begin(), cues.end()));
    expect(silent.canonical_bytes() == annotated.canonical_bytes() && silent.sha256() == annotated.sha256(),
        "WPR-30/31: presentation notifications never change canonical snapshot bytes or hashes");
    expect(events.size() >= 2 && events[events.size() - 2].kind == tactical::EventKind::order_accepted
            && events.back().reason == tactical::RejectReason::no_queue_entry,
        "PU-17: the cancel is accepted, a missing entry refused");
    expect(std::abs(real(ledger(*world, human)->credits) - (6000 + 101.0 / 6 - 550)) < 1e-3, "PC-03: the ship's 500 is refunded");
    step_to(*world, 610);
    expect(ledger(*world, human)->pool.empty(), "PC-03: the squadron is not done 509 frames after the cancel");
    step_to(*world, 611);
    expect(retained->economy_cues().size() == 3 && world->snapshot()->economy_cues().size() == 3,
        "WPR-31: immutable retained cue history is stable after completion");
    expect(ledger(*world, human)->pool == std::vector<tactical::TypeId>{squadron_type},
        "PC-03: the squadron completes 510 frames after the cancel made it the front");
}

// PU-17/63, WPR-31: the clicked identity survives completion and duplicate commands.
void test_cancel_entry() {
    auto content = rules();
    content.income.clear();
    for (auto& menu : content.menus) menu.options[0].build_frames = 1;
    tactical::TacticalReplay replay;
    replay.setup = setup();
    replay.setup.queue_identities = true;
    replay.final_tick_count = 3;
    replay.commands = {buy(0, human, 0, human_station, ship_type),
        buy(0, human, 1, human_station, squadron_type), buy(0, human, 2, human_station, squadron_type),
        {{2, human, 3}, {}, tactical::CancelPayload{0, 0, 2}},
        {{2, human, 4}, {}, tactical::CancelPayload{0, 0, 2}}};
    const auto written = tactical::write_replay(replay);
    expect(static_cast<bool>(written), "QIDS: cancel-by-entry replay writes");
    if (!written) return;
    const auto parsed = tactical::parse_replay(written.value());
    expect(parsed && parsed.value() == replay, "QIDS: header and opcode 22 round-trip");
    if (!parsed) return;
    auto bad_version = written.value();
    bad_version[112] = 2; // Only QIDS is present: its version follows the tag/length at offset 108.
    expect(!tactical::parse_replay(bad_version), "QIDS: unsupported extension version is rejected");
    auto bad_identity = written.value();
    const auto last_record = bad_identity.size() - 52;
    expect(bad_identity[last_record + 24] == 22, "QIDS: identity command uses reserved opcode 22");
    std::fill_n(bad_identity.begin() + static_cast<std::ptrdiff_t>(last_record + 36), 8, std::uint8_t{});
    expect(!tactical::parse_replay(bad_identity), "opcode 22 rejects zero identity without legacy fallback");
    auto bad_reserved = written.value();
    bad_reserved[last_record + 32] = 1;
    expect(!tactical::parse_replay(bad_reserved), "opcode 22 rejects nonzero reserved word");
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(parsed.value().setup, sensors, {}, motion(),
            std::nullopt, {}, {}, {}, content);
        expect(static_cast<bool>(created), "QIDS: session creates");
        if (!created) return;
        auto world = std::move(created).value();
        for (const auto& command : parsed.value().commands)
            expect(static_cast<bool>(world.submit(command)), "QIDS: command submitted");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < 3; ++tick) {
            const auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "QIDS: tick succeeds");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_sha256);
            hashes.push_back(stepped.value().snapshot->sha256());
            if (tick == 0) {
                const auto& queue = ledger(world, human)->queues[0];
                expect(queue.size() == 3 && queue[1].entry_id == 2 && queue[2].entry_id == 3,
                    "PU-17: identical B/C purchases have distinct snapshot identities");
            }
            if (tick == 1) expect(ledger(world, human)->queues[0].front().entry_id == 2,
                "PU-17: A completes between the clicked snapshot and cancellation");
            if (tick == 2) {
                const auto events = stepped.value().snapshot->events();
                expect(events.size() == 2 && events[0].kind == tactical::EventKind::order_accepted
                    && events[1].reason == tactical::RejectReason::no_queue_entry,
                    "PU-17: second click is refused instead of cancelling C");
            }
        }
        const auto* account = ledger(world, human);
        expect(account->queues[0].size() == 1 && account->queues[0].front().entry_id == 3
            && account->queues[0].front().complete_frame == 512 && account->credits == units(4950),
            "PU-17: B is cancelled/refunded once, C retains identity and starts at the cancel frame");
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "QIDS: replay state and snapshots match at 1/2/4/8 workers");
    }
    auto legacy = replay;
    legacy.setup.queue_identities = false;
    legacy.commands.resize(4);
    legacy.commands.back().payload = tactical::CancelPayload{0, 1};
    const auto old_bytes = tactical::write_replay(legacy);
    expect(static_cast<bool>(old_bytes), "legacy index cancellation still writes opcode 10");
    if (old_bytes) {
        const auto old_parsed = tactical::parse_replay(old_bytes.value());
        const auto reencoded = old_parsed ? tactical::write_replay(old_parsed.value())
            : tactical::write_replay(tactical::TacticalReplay{});
        expect(old_parsed && old_parsed.value() == legacy && reencoded && reencoded.value() == old_bytes.value(),
            "legacy opcode 10 round-trips byte for byte without QIDS");
        auto old_world = session(content);
        if (old_world) {
            for (const auto& command : legacy.commands) expect(static_cast<bool>(old_world->submit(command)), "legacy command submitted");
            step_to(*old_world, 3);
            expect(ledger(*old_world, human)->queues[0].front().entry_id == 2,
                "legacy shifted index still cancels C, preserving historical replay behavior");
            expect(!old_world->submit({{3, human, 5}, {}, tactical::CancelPayload{0, 0, 2}}),
                "identity command cannot enter a legacy session with unhashed identities");
        }
    }
    auto missing_extension = replay;
    missing_extension.setup.queue_identities = false;
    expect(!tactical::write_replay(missing_extension), "opcode 22 requires QIDS header");
    auto noncanonical = replay;
    std::get<tactical::CancelPayload>(noncanonical.commands.back().payload).index = 1;
    expect(!tactical::write_replay(noncanonical), "opcode 22 reserved index must be zero");
}

// PU-18: a lost station's entries go; only an AI is refunded, the share already built.
void test_station_lost() {
    auto world = session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "the human buys");
    expect(static_cast<bool>(world->submit(buy(0, ai, 0, ai_station, ship_type))), "the AI buys");
    step_to(*world, 226); // 225 of the 450 frames are built
    const auto human_before = ledger(*world, human)->credits;
    const auto ai_before = ledger(*world, ai)->credits;
    expect(static_cast<bool>(world->stage_remove(human_station)) && static_cast<bool>(world->stage_remove(ai_station)),
        "both stations are removed");
    step_to(*world, 227);
    expect(ledger(*world, human)->queues[0].empty() && ledger(*world, human)->credits == human_before,
        "PU-18: the human's entry goes without refund");
    expect(ledger(*world, ai)->queues[0].empty() && ledger(*world, ai)->credits.raw() == ai_before.raw() + units(250).raw(),
        "PU-18: the AI gets the built half of its price back");
    const auto cues = world->snapshot()->economy_cues();
    expect(cues.size() == 4 && cues[2].kind == tactical::BattleEconomyCue::Kind::cancelled
        && cues[2].owner == human && cues[3].owner == ai,
        "WPR-20/31: validity removal retains cancellation feedback for each owner");
}

// PU-15, PU-17, PU-18 under Pay_As_You_Go: a human pays for the front entry as it builds.
void test_pay_as_you_go() {
    auto content = rules();
    content.income.clear();
    content.pay_as_you_go = true;
    const auto queue_two = [](tactical::TacticalSession& world) {
        expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type)))
            && static_cast<bool>(world.submit(buy(0, human, 1, human_station, squadron_type))), "PAYG: two entries queued");
    };
    {
        auto world = session(content);
        if (!world) return;
        queue_two(*world);
        expect(static_cast<bool>(world->submit(cancel(226, human, 2, 0))), "PAYG: cancel the half-built ship");
        step_to(*world, 1);
        expect(ledger(*world, human)->credits == units(6000) && ledger(*world, human)->queues[0].size() == 2,
            "PAYG: queueing takes nothing");
        step_to(*world, 226);
        expect(ledger(*world, human)->credits == units(5750) && ledger(*world, human)->queues[0][0].paid == units(250)
                && ledger(*world, human)->queues[0][1].paid == Fixed{},
            "PAYG: the front has paid its built half and the queued entry nothing");
        step_to(*world, 227);
        expect(ledger(*world, human)->credits == units(6000) && ledger(*world, human)->queues[0].size() == 1,
            "PAYG: cancelling returns what was paid");
        step_to(*world, 737);
        expect(ledger(*world, human)->credits == units(5450)
                && ledger(*world, human)->pool == std::vector<tactical::TypeId>{squadron_type},
            "PAYG: the next front pays its whole price by the frame it completes");
    }
    // The producer is destroyed: only the front's paid share is lost. Equal on every worker count.
    std::vector<std::string> expected;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto world = session(content);
        if (!world) return;
        queue_two(*world);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < 230; ++tick) {
            if (tick == 226) expect(static_cast<bool>(world->stage_remove(human_station)), "PAYG: the station is removed");
            const auto stepped = world->step(executor);
            expect(static_cast<bool>(stepped), "PAYG: the tick steps");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_sha256);
        }
        expect(ledger(*world, human)->queues[0].empty() && ledger(*world, human)->credits == units(5750),
            "PAYG: the destroyed producer loses the paid share and never charged the queued entry");
        if (expected.empty()) expected = hashes;
        expect(expected == hashes, "PAYG: billing agrees on 1/2/4/8 workers");
    }
    // Too few credits: the buy is accepted, the front pays what it can and waits for more.
    auto poor_content = rules(400);
    poor_content.income.clear();
    poor_content.pay_as_you_go = true;
    auto poor = session(poor_content);
    if (!poor) return;
    expect(static_cast<bool>(poor->submit(buy(0, human, 0, human_station, ship_type)))
        && static_cast<bool>(poor->submit({{600, human, 1}, {}, tactical::CreditGrantPayload{units(100)}})),
        "PAYG: a poor buy and a later grant");
    step_to(*poor, 600);
    expect(ledger(*poor, human)->credits == Fixed{} && ledger(*poor, human)->queues[0].size() == 1
            && ledger(*poor, human)->queues[0].front().paid == units(400)
            && ledger(*poor, human)->queues[0].front().complete_frame == 689,
        "PAYG: without credits the front stands still at 360 of 450 frames");
    step_to(*poor, 689);
    expect(ledger(*poor, human)->pool.empty(), "PAYG: the stalled frames are not built");
    step_to(*poor, 690);
    expect(ledger(*poor, human)->pool == std::vector<tactical::TypeId>{ship_type} && ledger(*poor, human)->credits == Fixed{},
        "PAYG: the grant finishes the remaining 90 frames");
}

// PC-05, PU-30 to PU-39: a ship.

} // namespace economy_test_support
