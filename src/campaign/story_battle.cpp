#include "story_battle.hpp"

#include "checkpoint_fields_internal.hpp"
#include "../script/foc/mode_time.hpp"
#include "../script/foc/story_plot_bindings.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <utility>

namespace eawr::campaign {
namespace {
namespace auth = script::authoritative;
namespace foc = script::foc;
namespace st = sim::galactic::story;
namespace tt = sim::tactical;
using Fixed = sim::math::Fixed;

constexpr std::string_view story_directory = "Data/Scripts/Story/";
constexpr std::string_view save_tag = "story-battle-v1";

core::Diagnostic problem(std::string message) {
    core::Diagnostic d; d.code = "EAWR-STORY-BATTLE"; d.message = "story battle: " + std::move(message); return d;
}
std::string_view trimmed(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}
std::string token(const st::Triggered& record, std::size_t slot) {
    return record.reward_params[slot].empty() ? std::string{} : std::string(trimmed(record.reward_params[slot].front()));
}
std::optional<std::int64_t> integer(std::string_view text) {
    text = trimmed(text);
    std::int64_t value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return value;
}
auth::Value number(std::int64_t value) { return auth::Value::number(script::numeric::LuaNumber(value)); }
} // namespace

struct StoryBattleRuntime::State {
    Spec spec;
    std::optional<st::Engine> engine;
    std::shared_ptr<foc::StoryPlotLink> link;
    std::string module;     // the story script's logical path; empty when no sub-plot names one
    bool victory_noticed{}; // WST-115: the decided battle was told to the plot (saved)
    bool escape_pending{};  // WST-122: the player's Escape, delivered to the script at the next story service
    std::vector<std::pair<tt::PlayerId, std::string>> clicks; // WST-37: not yet told to the plot (saved)
    // This tick's battle commands and presentation, made before the service and appended after it.
    std::vector<auth::ScriptCommand> commands;
    std::vector<std::pair<tt::PlayerId, std::string>> switching; // WGS-136: SWITCH_CONTROL rewards not handed to the AI yet
    std::vector<std::pair<tt::PlayerId, std::string>> switched;  // and the ones it took (saved)
    std::vector<std::string> notes;
    std::set<std::string> noted;
    std::map<tt::PlayerId, std::string> faction_of; // the first faction name of each player, for STORY_VICTORY
    std::shared_ptr<const std::vector<std::pair<std::string, tt::TypeId>>> types;
    const tt::TacticalSession* battle{}; // the battle being served; set only while the plot's rewards run

    void note(std::string text) { if (noted.insert(text).second) notes.push_back(std::move(text)); }
    std::optional<tt::PlayerId> player_of(std::string_view faction) const {
        const auto at = spec.config.factions.find(st::upper(trimmed(faction)));
        return at == spec.config.factions.end() ? std::nullopt : std::optional<tt::PlayerId>(at->second);
    }
    void command(std::string_view verb, auth::ValueList arguments) {
        auth::ScriptCommand out;
        out.issuer = foc::story_battle_instance;
        out.sequence = commands.size();
        out.verb = std::string(verb);
        out.arguments = std::move(arguments);
        commands.push_back(std::move(out));
    }
    void world(tt::StoryCommand action, tt::PlayerId player, bool flag) {
        command(foc::verb_story_world, {number(spec.owner), number(static_cast<std::int64_t>(action)), number(player), number(flag ? 1 : 0)});
    }
    // WST-40 CHANGE_OWNER in a battle: the objects of the named type change owner through the order a script's Change_Owner
    // sends (TL-12: a squadron moves whole), in ascending identity order.
    void change_owner(const st::Triggered& record) {
        const auto name = st::upper(token(record, 0));
        const auto player = player_of(token(record, 1));
        if (name.empty() || !player) { note("CHANGE_OWNER needs a type and a faction of this battle: " + name + " " + token(record, 1)); return; }
        if (!battle || !types) { note("CHANGE_OWNER: the battle's types are not known"); return; }
        const auto type = std::lower_bound(types->begin(), types->end(), name,
            [](const auto& entry, const std::string& value) { return entry.first < value; });
        if (type == types->end() || type->first != name) { note("CHANGE_OWNER names no type of this battle: " + name); return; }
        std::vector<sim::EntityId> matches;
        for (const auto& unit : battle->units()) if (unit.type_id == type->second) matches.push_back(unit.entity_id);
        std::sort(matches.begin(), matches.end());
        matches.resize(change_owner_count(token(record, 2), matches.size()));
        for (const auto id : matches)
            command(foc::verb_change_owner, {number(spec.owner), auth::Value{auth::Handle{foc::handle_game_object, id}},
                auth::Value{auth::Handle{foc::handle_player, *player}}});
    }
    void ability_lock(std::string unit, std::string ability, tt::PlayerId player, bool locked) {
        command(foc::verb_story_world, {number(spec.owner), number(static_cast<std::int64_t>(tt::StoryCommand::ability_lock)),
            number(player), number(locked ? 1 : 0), auth::Value::text(std::move(unit)), auth::Value::text(std::move(ability))});
    }
    void presentation(const st::Triggered& record) {
        auth::ValueList arguments{auth::Value::text(record.reward_type)};
        for (const auto& slot : record.reward_params) arguments.push_back(auth::Value::text(slot.empty() ? std::string{} : slot.front()));
        command(verb_story_presentation, std::move(arguments));
    }
};

namespace {
using RuntimeState = StoryBattleRuntime::State;

// WST-45/48/49: the battle rewards of a story plot. The world ones become story commands for the next tick; text, speech
// and objectives go to the battle presentation. WST-121: a speech line joins the battle's own speech queue, which the
// presentation plays and reports finished (StoryBattleSpeechDone); a new line first ends the queued ones, each reported done
// at once with the rewards it triggers run before the new line is queued, as on the galaxy map (WST-109).
constexpr unsigned max_speech_kill_depth = 16;
core::Result<void> apply_rewards(RuntimeState& state, unsigned depth = 0);
core::Result<void> speech_done(RuntimeState& state, const st::SpeechLine& line) {
    return state.engine->notify(line.owner, st::TextNotice{st::Text::speech_done, line.name, std::nullopt});
}
core::Result<void> apply_rewards(RuntimeState& state, const unsigned depth) {
    auto& engine = *state.engine;
    for (auto& record : engine.take_triggered()) {
        // WST-41: the engine keeps the plot owner's lock list; the running battle takes the same change.
        if ((record.reward_type == "NEW_POWER_FOR_ALL" || record.reward_type == "REMOVE_POWER_FROM_ALL") && record.refusal.empty()) {
            const auto unit = token(record, 0);
            const auto ability = token(record, 1);
            if (!unit.empty() && !ability.empty())
                state.ability_lock(st::upper(unit), st::upper(ability), record.owner, record.reward_type == "REMOVE_POWER_FROM_ALL");
            continue;
        }
        if (record.engine_applied) continue;
        if (!record.refusal.empty()) { state.note(record.reward_type + ": " + record.refusal); continue; }
        const auto& type = record.reward_type;
        if (type.empty()) continue;
        if (type == "VICTORY") { // WGS-130
            const auto winner = state.player_of(token(record, 0));
            if (!winner) { state.note("VICTORY names no faction of this battle: " + token(record, 0)); continue; }
            const auto quiet = integer(token(record, 1));
            state.world(tt::StoryCommand::victory, *winner, quiet && *quiet != 0);
        } else if (type == "ENABLE_VICTORY") { // WGS-18/32
            const auto flag = integer(token(record, 0));
            if (!flag) continue;
            state.world(*flag == 0 ? tt::StoryCommand::victory_wait : tt::StoryCommand::victory_release, 0, false);
        } else if (type == "SWITCH_CONTROL") { // WGS-136
            const auto player = state.player_of(token(record, 0));
            if (!player || token(record, 1).empty()) { state.note("SWITCH_CONTROL needs a faction of this battle and an AI player type"); continue; }
            state.switching.emplace_back(*player, token(record, 1));
        } else if (type == "CHANGE_OWNER") {
            state.change_owner(record);
        } else if (type == "DISABLE_RETREAT") {
            const auto player = state.player_of(token(record, 0));
            const auto flag = integer(token(record, 1));
            if (!player || !flag) continue;
            state.world(tt::StoryCommand::retreat, *player, *flag != 0);
        } else if (type == "DISABLE_REINFORCEMENTS") { // WST-43: 1 flag (0 allows, else blocks), 2 faction, none = every player
            const auto flag = token(record, 0);
            if (flag.empty()) continue;
            const bool blocked = std::atoi(flag.c_str()) != 0;
            const auto faction = token(record, 1);
            if (faction.empty()) {
                if (state.battle) for (const auto& player : state.battle->players())
                    state.world(tt::StoryCommand::reinforcements, player.player_id, blocked);
            } else if (const auto player = state.player_of(faction)) {
                state.world(tt::StoryCommand::reinforcements, *player, blocked);
            } else {
                state.note("DISABLE_REINFORCEMENTS names no faction of this battle: " + faction);
            }
        } else if (type == "ENABLE_FOW") { // WST-42: empty or 0 switches the battle's fog off for everyone
            state.world(tt::StoryCommand::fog, 0, std::atoi(token(record, 0).c_str()) == 0);
        } else if (type == "MULTIMEDIA" || type == "SPEECH" || type == "SCREEN_TEXT" || type == "ADD_OBJECTIVE"
            || type == "REMOVE_OBJECTIVE" || type == "OBJECTIVE_COMPLETE" || type == "OBJECTIVE_FAILED"
            || type == "COMMANDBAR_MOVIE" || type == "STOP_COMMANDBAR_MOVIE" || type == "HIDE_AUTORESOLVE" || type == "SET_ADVISOR") {
            state.presentation(record);
            const auto speech = type == "SPEECH" ? token(record, 0) : type == "MULTIMEDIA" ? token(record, 7) : std::string{};
            if (!speech.empty()) {
                for (const auto& line : engine.kill_speech()) {
                    if (auto told = speech_done(state, line); !told) return told;
                    if (depth < max_speech_kill_depth) if (auto applied = apply_rewards(state, depth + 1); !applied) return applied;
                }
                if (!engine.queue_speech(record.owner, speech))
                    state.note(type + ": speech event " + speech + " is not in the speech table; it never plays or completes (WST-108)");
            }
        } else {
            state.note(type + " is not applied in a battle yet");
        }
    }
    return core::Result<void>::success();
}

class StoryBattleEngine final : public auth::ScriptEngine {
public:
    StoryBattleEngine(std::shared_ptr<RuntimeState> state, std::shared_ptr<auth::ScriptEngine> inner)
        : state_(std::move(state)), inner_(std::move(inner)) {}

    bool supports_battle_ai(const tt::PlayerId player) const noexcept override { return inner_->supports_battle_ai(player); }
    core::Result<std::shared_ptr<tt::ObjectTurnService>> object_turn_service(const tt::TacticalSession& world,
        auth::ScriptScheduler& scripts) override { return inner_->object_turn_service(world, scripts); }
    core::Result<void> before_world(const sim::PartitionExecutor& executor, const tt::TacticalSession& world) override {
        return inner_->before_world(executor, world);
    }

    // WST-53: the story script starts with the battle, after the object attachments: Base_Definitions, then main.
    core::Result<void> initialize_fresh(const tt::TacticalSession& world, auth::ScriptScheduler& scripts) override {
        if (auto done = inner_->initialize_fresh(world, scripts); !done) return done;
        if (state_->module.empty()) return core::Result<void>::success();
        if (auto created = scripts.create_instance(foc::story_battle_instance, state_->module); !created) {
            state_->note("the story script " + state_->module + " did not start: " + created.error().message);
            return core::Result<void>::success();
        }
        const std::uint64_t tick = scripts.completed_tick() + 1;
        for (std::uint64_t step = 0; step < 2; ++step) {
            auth::ScriptEvent event;
            event.key = {tick, foc::producer_foc_story, foc::story_battle_instance, step};
            event.target = foc::story_battle_instance;
            event.kind = step == 0 ? auth::ScriptEvent::Kind::call : auth::ScriptEvent::Kind::start_thread;
            event.name = step == 0 ? "Base_Definitions" : "main";
            if (auto posted = scripts.submit_event(std::move(event)); !posted) return posted;
        }
        return core::Result<void>::success();
    }

    core::Result<std::optional<std::vector<std::uint8_t>>> save_native(const tt::TacticalSession& world,
        auth::ScriptScheduler& scripts) override {
        using Result = core::Result<std::optional<std::vector<std::uint8_t>>>;
        auto inner = inner_->save_native(world, scripts);
        if (!inner) return inner;
        try {
            using namespace sim::galactic::checkpoint_detail;
            Writer out;
            const auto& story = state_->engine->state();
            out(std::string(save_tag), inner.value(), story, story.edits, story.ai_flags, story.counters, story.speech,
                story.ability_locks, story.retreat_blocked, state_->victory_noticed);
            // Optional tails, in this order: a later one writes the earlier ones too.
            if (!state_->switched.empty() || !state_->clicks.empty()) out(state_->switched);
            if (!state_->clicks.empty()) out(state_->clicks);
            return Result::success(std::move(out.bytes));
        } catch (const std::exception& error) { return Result::failure(problem(error.what())); }
    }
    core::Result<void> restore_native(std::span<const std::uint8_t> bytes, const tt::TacticalSession& world,
        auth::ScriptScheduler& scripts) override {
        std::optional<std::vector<std::uint8_t>> inner;
        st::State story;
        bool noticed{};
        std::vector<std::pair<tt::PlayerId, std::string>> switched, clicks;
        try {
            using namespace sim::galactic::checkpoint_detail;
            Reader in(bytes);
            std::string tag;
            in(tag);
            if (tag != save_tag) return core::Result<void>::failure(problem("the saved battle is not a story battle of this build"));
            in(inner, story, story.edits, story.ai_flags, story.counters, story.speech, story.ability_locks, story.retreat_blocked, noticed);
            if (in.remaining()) in(switched);
            if (in.remaining()) in(clicks);
            if (in.remaining()) return core::Result<void>::failure(problem("trailing bytes in the saved story battle"));
        } catch (const std::exception& error) { return core::Result<void>::failure(problem(error.what())); }
        if (inner) if (auto restored = inner_->restore_native(*inner, world, scripts); !restored) return restored;
        if (auto restored = state_->engine->restore(std::move(story)); !restored) return restored;
        state_->victory_noticed = noticed;
        for (const auto& [player, type] : switched)
            if (!inner_->admit_battle_ai(player, type)) return core::Result<void>::failure(problem("the saved AI control switch cannot be applied"));
        state_->switched = std::move(switched);
        state_->clicks = std::move(clicks);
        return core::Result<void>::success();
    }

    core::Result<auth::ServiceOptions> before_service(const tt::TacticalSession& world, const tt::TacticalTick& tick,
        auth::ScriptScheduler& scripts) override {
        return before_service(executor_, world, tick, scripts);
    }
    core::Result<auth::ServiceOptions> before_service(const sim::PartitionExecutor& executor, const tt::TacticalSession& world,
        const tt::TacticalTick& tick, auth::ScriptScheduler& scripts) override {
        using Result = core::Result<auth::ServiceOptions>;
        auto options = inner_->before_service(executor, world, tick, scripts);
        if (!options) return options;
        if (auto served = serve(world, tick, scripts); !served) return Result::failure(served.error());
        for (auto& [player, type] : std::exchange(state_->switching, {})) {
            if (inner_->admit_battle_ai(player, type)) state_->switched.emplace_back(player, std::move(type));
            // "Human", a runtime-filled type, and a side that already runs another AI player are not built.
            else state_->note("SWITCH_CONTROL to " + type + " is not applied in this battle: no AI player of that type was prepared");
        }
        // L-29: the story script's threads run only on its pumps (serve); its calls still arrive every tick (WST-16).
        options.value().host_paced = [paced = std::move(options.value().host_paced)](std::uint64_t instance) {
            return instance == foc::story_battle_instance || (paced && paced(instance));
        };
        if (auto deferred = std::move(options.value().defer_instance))
            options.value().defer_instance = [deferred = std::move(deferred)](std::uint64_t instance) {
                return instance != foc::story_battle_instance && deferred(instance);
            };
        return options;
    }

    // WST-55: Lua plot edits and Story_Event notices reach the plot in the scripts' command order, after the service; the
    // battle commands and presentation the rewards made this tick follow the host's own commands.
    core::Result<void> after_service(auth::ServiceReport& report) override {
        std::stable_sort(report.commands.begin(), report.commands.end(), [](const auto& left, const auto& right) {
            return std::tie(left.issuer, left.sequence) < std::tie(right.issuer, right.sequence);
        });
        std::vector<auth::ScriptCommand> kept;
        kept.reserve(report.commands.size());
        for (auto& command : report.commands) {
            if (command.verb == foc::verb_resume_arrival) { // OA-05
                state_->world(tt::StoryCommand::resume_arrival, 0, false);
                continue;
            }
            if (command.verb == foc::verb_story_plot) {
                if (auto why = foc::detail::commit_story_plot(state_->link.get(), command); !why.empty())
                    state_->note("story plot request not applied: " + why);
                continue;
            }
            if (command.verb == foc::verb_story_event) {
                const auto* name = command.arguments.empty() ? nullptr : std::get_if<std::string>(&command.arguments[0].data);
                const auto* object = command.arguments.size() > 1 ? std::get_if<std::string>(&command.arguments[1].data) : nullptr;
                if (name) {
                    st::TextNotice notice{st::Text::ai_notification, *name, object ? std::optional<std::string>(*object) : std::nullopt};
                    // WST-55: Story_Event names no player, so the plot of whichever player holds the event hears it.
                    if (auto told = state_->engine->notify(std::nullopt, notice); !told) return told;
                }
                continue;
            }
            kept.push_back(std::move(command));
        }
        report.commands = std::move(kept);
        if (auto done = inner_->after_service(report); !done) return done;
        for (auto& command : state_->commands) { command.tick = report.tick; report.commands.push_back(std::move(command)); }
        state_->commands.clear();
        return core::Result<void>::success();
    }

private:
    // WST-39: whether `player` has no object left that counts. A ship still flying in or out counts, one in the reinforcement
    // pool does not. A space battle has no base structures and no indigenous spawners, so those two are gone from the start.
    class Forces final : public st::ForceQuery {
    public:
        explicit Forces(const tt::TacticalSession& world) : world_(world) {}
        [[nodiscard]] bool gone(const tt::PlayerId player, const st::Destruction what, std::string_view) const override {
            if (what == st::Destruction::all_structures || what == st::Destruction::all_spawners) return true;
            return tt::story_force_gone(world_.victory(), world_.units(), player);
        }
    private:
        const tt::TacticalSession& world_;
    };

    static core::Result<void> post_call(auth::ScriptScheduler& scripts, std::uint64_t& sequence, std::string name,
        std::optional<std::string> argument = std::nullopt) {
        auth::ScriptEvent event;
        event.key = {scripts.completed_tick() + 1, foc::producer_foc_story, foc::story_battle_instance, sequence++};
        event.target = foc::story_battle_instance;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = std::move(name);
        if (argument) event.arguments.push_back(auth::Value::text(std::move(*argument)));
        return scripts.submit_event(std::move(event));
    }

    // L-29: the battle's story script is paced like the other engine-serviced scripts. Its threads run on a pump when it has a
    // numeric `ServiceRate` (0.2 in the story library) and either no numeric `LastService` (its first service) or the battle's
    // elapsed seconds minus `LastService` strictly greater than the rate; the pump stamps `LastService`.
    core::Result<void> pump_story(const tt::TacticalSession& world, auth::ScriptScheduler& scripts, std::uint64_t& sequence) {
        auto rate = scripts.read_global(foc::story_battle_instance, "ServiceRate");
        if (!rate) return core::Result<void>::failure(rate.error());
        auto last = scripts.read_global(foc::story_battle_instance, "LastService");
        if (!last) return core::Result<void>::failure(last.error());
        const auto* seconds = rate.value() ? std::get_if<script::numeric::LuaNumber>(&rate.value()->data) : nullptr;
        if (seconds == nullptr) return core::Result<void>::success();
        const auto* since = last.value() ? std::get_if<script::numeric::LuaNumber>(&last.value()->data) : nullptr;
        const script::numeric::LuaNumber now = foc::tactical_ai_detail::mode_seconds(world.completed_tick());
        if (since != nullptr && !(*seconds < now - *since)) return core::Result<void>::success();
        auth::ScriptEvent pump;
        pump.key = {scripts.completed_tick() + 1, foc::producer_foc_story, foc::story_battle_instance, sequence++};
        pump.target = foc::story_battle_instance;
        pump.kind = auth::ScriptEvent::Kind::pump;
        if (auto posted = scripts.submit_event(std::move(pump)); !posted) return posted;
        auth::ScriptEvent stamp;
        stamp.key = {scripts.completed_tick() + 1, foc::producer_foc_story, foc::story_battle_instance, sequence++};
        stamp.target = foc::story_battle_instance;
        stamp.kind = auth::ScriptEvent::Kind::assign;
        stamp.name = "LastService";
        stamp.parameter = auth::Value::number(now);
        return scripts.submit_event(std::move(stamp));
    }

    // One story service per battle tick, in the original's order: the calls the battle's events asked for since the last
    // service (the decided battle, WST-115, among them) and Escape (WST-122), then the script's pump (L-29), then the plot's
    // own service at the mode time, its rewards and the trigger calls it asked for (WST-20). All reach the script in this
    // tick's script service.
    core::Result<void> serve(const tt::TacticalSession& world, const tt::TacticalTick& tick, auth::ScriptScheduler& scripts) {
        auto& state = *state_;
        auto& engine = *state.engine;
        // WST-53: the plot's first service follows the script's start (Base_Definitions and the creation of main, in the
        // battle's first script service), so the script's first pump, which comes first in that service, has entered the
        // state machine's first state when the first trigger arrives.
        if (scripts.completed_tick() == 0) return core::Result<void>::success();
        // OA-05: a held arrival whose story script is not running (none named, or it failed) is released, so the attacker's
        // fleet cannot stay hidden for a gap of ours.
        if (const auto& opening = world.initial_setup().opening_arrival;
            opening && opening->held && !world.story_world().opening_released) {
            const auto active = scripts.instances();
            if (!std::binary_search(active.begin(), active.end(), foc::story_battle_instance))
                state.world(tt::StoryCommand::resume_arrival, 0, false);
        }
        if (!state.victory_noticed && tick.snapshot && tick.snapshot->outcome()) {
            state.victory_noticed = true;
            const auto faction = state.faction_of.find(tick.snapshot->outcome()->winner);
            if (faction != state.faction_of.end()) {
                st::BattleNotice won; won.kind = st::Battle::victory; won.faction = faction->second;
                if (auto told = engine.notify(std::nullopt, won); !told) return told;
            }
        }
        const auto running = scripts.instances();
        const bool scripted = !state.module.empty()
            && std::binary_search(running.begin(), running.end(), foc::story_battle_instance);
        std::uint64_t sequence = 2;
        const auto deliver = [&](const std::vector<st::ScriptCall>& calls) -> core::Result<void> {
            if (!scripted) return core::Result<void>::success();
            for (const auto& call : calls)
                if (auto posted = post_call(scripts, sequence, "Story_Event_Trigger", call.event); !posted) return posted;
            return core::Result<void>::success();
        };
        const bool escape = std::exchange(state.escape_pending, false);
        if (scripted && escape)
            if (auto posted = post_call(scripts, sequence, "Story_Handle_Esc"); !posted) return posted;
        for (auto& [player, component] : std::exchange(state.clicks, {})) // WST-37
            if (auto told = engine.notify(player, st::TextNotice{st::Text::click_gui, std::move(component), std::nullopt}); !told)
                return told;
        if (auto delivered = deliver(engine.take_script_calls()); !delivered) return delivered;
        if (scripted) if (auto pumped = pump_story(world, scripts, sequence); !pumped) return pumped;
        auto time = Fixed::from_ratio(static_cast<std::int64_t>(world.completed_tick()), 30);
        if (!time) return core::Result<void>::failure(time.error());
        if (auto served = engine.service(time.value(), false); !served) return served;
        if (auto served = engine.service_destroyed(Forces(world)); !served) return served;
        state.battle = &world;
        const auto rewarded = apply_rewards(state);
        state.battle = nullptr;
        if (!rewarded) return rewarded;
        return deliver(engine.take_script_calls());
    }

    std::shared_ptr<RuntimeState> state_;
    std::shared_ptr<auth::ScriptEngine> inner_;
    sim::InlineExecutor executor_;
};
} // namespace

StoryBattleRuntime::StoryBattleRuntime(std::shared_ptr<State> state) noexcept : state_(std::move(state)) {}
StoryBattleRuntime::~StoryBattleRuntime() = default;

core::Result<std::shared_ptr<StoryBattleRuntime>> StoryBattleRuntime::create(Spec spec) {
    using Result = core::Result<std::shared_ptr<StoryBattleRuntime>>;
    auto state = std::make_shared<State>();
    // WST-35: a plot a STORY_SPACE_TACTICAL event asked for keeps its asking player; a mission's plot, loaded without an
    // owner, is the local player's (WST-50).
    std::vector<st::PlotRecord> plots{{spec.owner, spec.plot}};
    for (auto& sub : spec.subplots) {
        if (sub.owner == 0) sub.owner = spec.owner;
        if (std::none_of(plots.begin(), plots.end(), [&](const auto& plot) { return plot.owner == sub.owner; }))
            plots.push_back({sub.owner, spec.plot});
    }
    for (const auto& sub : spec.subplots) {
        if (sub.script.empty()) continue;
        std::string path = std::string(story_directory) + std::string(trimmed(sub.script));
        std::string lower = path;
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (!lower.ends_with(".lua")) path += ".lua";
        if (state->module.empty()) state->module = std::move(path);
        else state->note(sub.name + ": a second story script in one battle is not run");
    }
    spec.config.tactical_plot = true; // WST-34
    auto created = st::Engine::create(spec.config, std::move(plots), spec.subplots);
    if (!created) return Result::failure(created.error());
    state->engine.emplace(std::move(created).value());
    for (const auto& [name, value] : spec.flags) state->engine->set_flag(name, value);
    for (const auto& [faction, player] : spec.config.factions) state->faction_of.try_emplace(player, faction);
    std::weak_ptr<State> weak = state;
    state->link = foc::StoryPlotLink::from(state->engine->definitions(), [weak](const st::PlotCommand& command) -> core::Result<void> {
        const auto alive = weak.lock();
        if (!alive) return core::Result<void>::failure(problem("the battle's plot is gone"));
        return alive->engine->apply(command);
    });
    state->spec = std::move(spec);
    return Result::success(std::shared_ptr<StoryBattleRuntime>(new StoryBattleRuntime(std::move(state))));
}

std::shared_ptr<const foc::StoryPlotLink> StoryBattleRuntime::link() const { return state_->link; }
const st::Engine& StoryBattleRuntime::engine() const { return *state_->engine; }
const std::string& StoryBattleRuntime::plot() const { return state_->spec.plot; }
std::vector<std::pair<std::string, std::string>> StoryBattleRuntime::control_switches() const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& subplot : state_->spec.subplots)
        for (const auto& event : subplot.events) {
            if (event.reward_type != "SWITCH_CONTROL") continue;
            const auto slot = [&](std::size_t at) {
                return event.reward_params[at].empty() ? std::string{} : std::string(trimmed(event.reward_params[at].front()));
            };
            if (const auto faction = slot(0), type = slot(1); !faction.empty() && !type.empty()) out.emplace_back(faction, type);
        }
    return out;
}
void StoryBattleRuntime::set_types(std::shared_ptr<const std::vector<std::pair<std::string, tt::TypeId>>> types) { state_->types = std::move(types); }
std::vector<std::string> StoryBattleRuntime::take_notes() { return std::exchange(state_->notes, {}); }

core::Result<void> StoryBattleRuntime::speech_finished(const std::uint64_t line) {
    const auto finished = state_->engine->finish_speech(line);
    if (!finished) return core::Result<void>::success();
    return speech_done(*state_, *finished);
}

void StoryBattleRuntime::escape() { state_->escape_pending = true; }

void StoryBattleRuntime::click(const tt::PlayerId player, const std::string_view component) {
    state_->clicks.emplace_back(player, std::string(component));
}

core::Result<std::shared_ptr<auth::ScriptEngine>> StoryBattleRuntime::wrap(auth::ScriptedTacticalSession& session,
    std::shared_ptr<auth::ScriptEngine> inner) {
    using Result = core::Result<std::shared_ptr<auth::ScriptEngine>>;
    auto translate = [](const auth::ScriptCommand& command) -> core::Result<auth::TacticalOrder> {
        const auto value = [&](std::size_t index) -> std::optional<std::int64_t> {
            if (index >= command.arguments.size()) return std::nullopt;
            const auto* number = std::get_if<script::numeric::LuaNumber>(&command.arguments[index].data);
            if (!number) return std::nullopt;
            auto exact = script::numeric::to_exact_integer(*number);
            return exact ? std::optional<std::int64_t>(exact.value()) : std::nullopt;
        };
        const auto issuer = value(0), action = value(1), player = value(2), flag = value(3);
        if (!issuer || !action || !player || !flag || *issuer <= 0 || *action < 1 || *action > static_cast<std::int64_t>(tt::StoryCommand::fog) || *player < 0)
            return core::Result<auth::TacticalOrder>::failure(problem("invalid story world command"));
        tt::ScriptStoryPayload story{static_cast<tt::StoryCommand>(*action), static_cast<tt::PlayerId>(*player), *flag != 0, 0, {}};
        if (story.action == tt::StoryCommand::ability_lock) {
            const auto text = [&](std::size_t index) {
                const auto* found = index < command.arguments.size() ? std::get_if<std::string>(&command.arguments[index].data) : nullptr;
                return found ? *found : std::string{};
            };
            const auto unit = text(4);
            story.ability = text(5);
            if (unit.empty() || story.ability.empty())
                return core::Result<auth::TacticalOrder>::failure(problem("invalid story ability lock command"));
            story.type = battle::type_id(unit);
        }
        return core::Result<auth::TacticalOrder>::success({static_cast<tt::PlayerId>(*issuer), {}, std::move(story)});
    };
    if (auto added = session.register_verb(foc::verb_story_world, std::move(translate)); !added) return Result::failure(added.error());
    if (auto added = session.register_presentation_verb(verb_story_presentation); !added) return Result::failure(added.error());
    return Result::success(std::make_shared<StoryBattleEngine>(state_, std::move(inner)));
}

} // namespace eawr::campaign
