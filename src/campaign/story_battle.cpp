#include "story_battle.hpp"

#include "checkpoint_fields_internal.hpp"
#include "../script/foc/mode_time.hpp"
#include "../script/foc/story_plot_bindings.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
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
constexpr std::string_view save_tag = "story-battle-v2";
constexpr std::int64_t max_changed_owners = std::int64_t{1} << 20; // CHANGE_OWNER of all: more than a battle holds, exact as a Lua number

core::Diagnostic problem(std::string message) {
    core::Diagnostic d; d.code = "EAWR-STORY-BATTLE"; d.message = "story battle: " + std::move(message); return d;
}
std::string_view trimmed(std::string_view text) { return core::trim_view(text); }
std::string token(const st::Triggered& record, std::size_t slot) {
    return record.reward_params[slot].empty() ? std::string{} : std::string(trimmed(record.reward_params[slot].front()));
}
// The flags of the battle rewards are the whole number their text starts with, 0 without one (WST-45).
bool flag_set(std::string_view text) { return data::retail::integer_constant(text) != 0; }
auth::Value number(std::int64_t value) { return auth::Value::number(script::numeric::LuaNumber(value)); }
} // namespace

struct StoryBattleRuntime::State {
    Spec spec;
    std::optional<st::Engine> engine;
    std::shared_ptr<foc::StoryPlotLink> link;
    std::string module;     // the story script's logical path; empty when no sub-plot names one
    bool victory_noticed{}; // WST-115: the decided battle was told to the plot (saved)
    bool escape_pending{};  // WST-122: the player's Escape, delivered to the script at the next story service (saved)
    std::vector<std::pair<tt::PlayerId, std::string>> clicks; // WST-37: not yet told to the plot (saved)
    // This tick's battle commands and presentation, appended after the service. WST-55: each stands at its place in the scripts'
    // command order: ahead of the story script's own for what the story service made, right after the script's call otherwise.
    // Script command n of a tick with such commands moves to script_place(n), which leaves the numbers up to the next one free.
    std::vector<auth::ScriptCommand> commands;
    std::uint64_t issuer{foc::story_battle_instance};
    std::uint64_t place{};
    struct PendingSwitch {
        tt::PlayerId player;
        std::string type;
        std::uint64_t issuer, sequence;
    };
    std::vector<PendingSwitch> switching;
    std::vector<std::pair<tt::PlayerId, std::string>> switched;  // and the ones it took (saved)
    std::vector<std::string> notes;
    std::set<std::string> noted;
    std::map<tt::PlayerId, std::string> faction_of; // the first faction name of each player, for STORY_VICTORY
    std::shared_ptr<const std::vector<std::pair<std::string, tt::TypeId>>> types;
    const tt::TacticalSession* battle{}; // the battle being served; set from before_service to after_service

    static constexpr std::uint64_t script_place(std::uint64_t sequence) { return (sequence + 1) << 32U; }
    void before_scripts() { issuer = foc::story_battle_instance; place = 0; }
    void after_call(const auth::ScriptCommand& call) { issuer = call.issuer; place = script_place(call.sequence); }

    void note(std::string text) { if (noted.insert(text).second) notes.push_back(std::move(text)); }
    std::optional<tt::PlayerId> player_of(std::string_view faction) const {
        const auto at = spec.config.factions.find(st::upper(trimmed(faction)));
        return at == spec.config.factions.end() ? std::nullopt : std::optional<tt::PlayerId>(at->second);
    }
    void command(std::string_view verb, auth::ValueList arguments) {
        auth::ScriptCommand out;
        out.issuer = issuer;
        out.sequence = ++place;
        out.verb = std::string(verb);
        out.arguments = std::move(arguments);
        commands.push_back(std::move(out));
    }
    void world(tt::StoryCommand action, tt::PlayerId player, bool flag) {
        command(foc::verb_story_world, {number(spec.owner), number(static_cast<std::int64_t>(action)), number(player), number(flag ? 1 : 0)});
    }
    // WST-40 CHANGE_OWNER in a battle: the objects of the named type change owner as a script's Change_Owner moves them (TL-12:
    // a squadron moves whole), in ascending identity order. The battle picks them when it runs the command, so what the scripts
    // and the plot did before it counts and what they do after it does not (WST-55).
    void change_owner(const st::Triggered& record) {
        const auto name = st::upper(token(record, 0));
        const auto player = player_of(token(record, 1));
        if (name.empty() || !player) { note("CHANGE_OWNER needs a type and a faction of this battle: " + name + " " + token(record, 1)); return; }
        if (!types) { note("CHANGE_OWNER: the battle's types are not known"); return; }
        const auto type = std::lower_bound(types->begin(), types->end(), name,
            [](const auto& entry, const std::string& value) { return entry.first < value; });
        if (type == types->end() || type->first != name) { note("CHANGE_OWNER names no type of this battle: " + name); return; }
        const auto count = change_owner_count(token(record, 2), max_changed_owners);
        if (count == 0) return;
        command(foc::verb_story_world, {number(spec.owner), number(static_cast<std::int64_t>(tt::StoryCommand::change_owner)),
            number(*player), number(0), auth::Value{auth::Handle{foc::handle_type, type->second}}, number(static_cast<std::int64_t>(count))});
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
        // WST-42/43: the engine keeps the switch for the battles after this one; the running battle takes the same change.
        if (record.reward_type == "DISABLE_REINFORCEMENTS") { // 1 flag (0 allows, else blocks), 2 faction, none = every player
            const auto flag = token(record, 0);
            if (flag.empty() || !state.battle) continue;
            const bool blocked = std::atoi(flag.c_str()) != 0;
            const auto faction = token(record, 1);
            const auto named = faction.empty() ? std::nullopt : state.player_of(faction);
            if (!faction.empty() && !named) { state.note("DISABLE_REINFORCEMENTS names no faction of this game: " + faction); continue; }
            for (const auto& player : state.battle->players()) // a faction outside the battle has nothing to change here
                if (!named || player.player_id == *named) state.world(tt::StoryCommand::reinforcements, player.player_id, blocked);
            continue;
        }
        if (record.reward_type == "ENABLE_FOW") { // empty or 0 switches the battle's fog off for everyone
            state.world(tt::StoryCommand::fog, 0, std::atoi(token(record, 0).c_str()) == 0);
            continue;
        }
        if (record.engine_applied) continue;
        if (!record.refusal.empty()) { state.note(record.reward_type + ": " + record.refusal); continue; }
        const auto& type = record.reward_type;
        if (type.empty()) continue;
        if (type == "VICTORY") { // WGS-130
            const auto winner = state.player_of(token(record, 0));
            if (!winner) { state.note("VICTORY names no faction of this battle: " + token(record, 0)); continue; }
            state.world(tt::StoryCommand::victory, *winner, flag_set(token(record, 1)));
        } else if (type == "ENABLE_VICTORY") { // WGS-18/32
            if (token(record, 0).empty()) continue;
            state.world(flag_set(token(record, 0)) ? tt::StoryCommand::victory_release : tt::StoryCommand::victory_wait, 0, false);
        } else if (type == "SWITCH_CONTROL") { // WGS-136
            const auto player = state.player_of(token(record, 0));
            if (!player || token(record, 1).empty()) { state.note("SWITCH_CONTROL needs a faction of this battle and an AI player type"); continue; }
            state.switching.push_back({*player, token(record, 1), state.issuer, ++state.place});
        } else if (type == "CHANGE_OWNER") {
            state.change_owner(record);
        } else if (type == "DISABLE_RETREAT") {
            const auto player = state.player_of(token(record, 0));
            if (!player || token(record, 1).empty()) continue;
            state.world(tt::StoryCommand::retreat, *player, flag_set(token(record, 1)));
        } else if (type == "MULTIMEDIA" || type == "SPEECH" || type == "SCREEN_TEXT" || type == "ADD_OBJECTIVE"
            || type == "REMOVE_OBJECTIVE" || type == "OBJECTIVE_COMPLETE" || type == "OBJECTIVE_FAILED" || type == "ENABLE_OBJECTIVE_DISPLAY"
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
            const bool escape = state_->escape_pending, clicks = escape || !state_->clicks.empty();
            if (clicks || !state_->switched.empty()) out(state_->switched);
            if (clicks) out(state_->clicks);
            if (escape) out(state_->escape_pending);
            return Result::success(std::move(out.bytes));
        } catch (const std::exception& error) { return Result::failure(problem(error.what())); }
    }
    core::Result<void> restore_native(std::span<const std::uint8_t> bytes, const tt::TacticalSession& world,
        auth::ScriptScheduler& scripts) override {
        std::optional<std::vector<std::uint8_t>> inner;
        st::State story;
        bool noticed{}, escape{};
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
            if (in.remaining()) in(escape);
            if (in.remaining()) return core::Result<void>::failure(problem("trailing bytes in the saved story battle"));
        } catch (const std::exception& error) { return core::Result<void>::failure(problem(error.what())); }
        // Recreate the side configuration before the native record checks its players. The scheduler already
        // holds the exact instances, pending first calls and timers, so this must not restart any scripts.
        for (const auto& [player, type] : switched)
            if (!inner_->admit_battle_ai(player, type)) return core::Result<void>::failure(problem("the saved AI control switch cannot be applied"));
        if (inner) if (auto restored = inner_->restore_native(*inner, world, scripts); !restored) return restored;
        if (auto restored = state_->engine->restore(std::move(story)); !restored) return restored;
        state_->victory_noticed = noticed;
        state_->switched = std::move(switched);
        state_->clicks = std::move(clicks);
        state_->escape_pending = escape;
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
        state_->battle = &world;
        state_->before_scripts();
        scripts_ = &scripts;
        if (auto served = serve(world, tick, scripts); !served) return Result::failure(served.error());
        admit_switches();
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
    // battle commands and presentation a notice's rewards make take the place of its Story_Event. WST-13/20: a notice runs its
    // rewards at once. The trigger calls it asks for wait in the scheduler, which saves them, for the next script service.
    core::Result<void> after_service(auth::ServiceReport& report) override {
        inner_->gather_report(report); // the object scripts' turn too: their notices and plot edits are the plot's as well
        std::stable_sort(report.commands.begin(), report.commands.end(), [](const auto& left, const auto& right) {
            return std::tie(left.issuer, left.sequence) < std::tie(right.issuer, right.sequence);
        });
        std::vector<auth::ScriptCommand> kept;
        kept.reserve(report.commands.size());
        for (auto& command : report.commands) {
            state_->after_call(command);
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
                    if (auto rewarded = apply_rewards(*state_); !rewarded) return rewarded;
                }
                continue;
            }
            kept.push_back(std::move(command));
        }
        report.commands = std::move(kept);
        std::uint64_t sequence = std::exchange(first_tick_calls_, 0);
        if (scripts_ != nullptr) if (auto delivered = deliver_calls(*scripts_, sequence); !delivered) return delivered;
        admit_switches(&report);
        state_->battle = nullptr;
        scripts_ = nullptr;
        if (auto done = inner_->after_service(report); !done) return done;
        if (state_->commands.empty()) return core::Result<void>::success();
        for (auto* list : {&report.commands, &report.presentation})
            for (auto& command : *list) command.sequence = RuntimeState::script_place(command.sequence);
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

    // WGS-136: hands the sides the plot switched to their AI players.
    void admit_switches(auth::ServiceReport* report = nullptr) {
        for (auto& [player, type, issuer, sequence] : std::exchange(state_->switching, {})) {
            std::optional<tt::StoryDifficulty> change;
            if (!inner_->admit_battle_ai(player, type, report, &change)) {
                state_->note("SWITCH_CONTROL to " + type + " is not applied in this battle: unknown or unavailable AI player type");
                continue;
            }
            // The recording has no type names. Only the live host can distinguish a repeat from
            // two different AI types with equal multipliers.
            if (!change) continue;
            const auto& d = *change;
            // Keep the reward's position even though the engine admits the controller at the service barrier.
            auth::ScriptCommand out;
            out.issuer = issuer;
            out.sequence = sequence;
            out.verb = foc::verb_story_world;
            out.arguments = {number(state_->spec.owner), number(static_cast<std::int64_t>(tt::StoryCommand::switch_control)),
                number(player), number(st::upper(type) != "HUMAN")};
            // Raw economy factors can exceed the exact integer range of Lua numbers.
            for (const auto value : {d.hull, d.shields, d.damage, d.credits, d.build_time})
                out.arguments.push_back(auth::Value::text(std::to_string(value.raw())));
            state_->commands.push_back(std::move(out));
            state_->switched.emplace_back(player, std::move(type));
        }
    }

    bool script_runs(const auth::ScriptScheduler& scripts) const {
        if (state_->module.empty()) return false;
        const auto running = scripts.instances();
        return std::binary_search(running.begin(), running.end(), foc::story_battle_instance);
    }

    // WST-20/55: posts the trigger calls the plot asked for, in trigger order, for the next script service.
    core::Result<void> deliver_calls(auth::ScriptScheduler& scripts, std::uint64_t& sequence, const std::uint64_t ticks_ahead = 1) {
        const auto calls = state_->engine->take_script_calls();
        if (calls.empty() || !script_runs(scripts)) return core::Result<void>::success();
        for (const auto& call : calls)
            if (auto posted = post_call(scripts, sequence, "Story_Event_Trigger", call.event, ticks_ahead); !posted) return posted;
        return core::Result<void>::success();
    }

    static core::Result<void> post_call(auth::ScriptScheduler& scripts, std::uint64_t& sequence, std::string name,
        std::optional<std::string> argument = std::nullopt, const std::uint64_t ticks_ahead = 1) {
        auth::ScriptEvent event;
        event.key = {scripts.completed_tick() + ticks_ahead, foc::producer_foc_story, foc::story_battle_instance, sequence++};
        event.target = foc::story_battle_instance;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = std::move(name);
        if (argument) event.arguments.push_back(auth::Value::text(std::move(*argument)));
        return scripts.submit_event(std::move(event));
    }

    // L-29: the battle's story script is paced like the other engine-serviced scripts. Its threads run on a pump when it has a
    // numeric `ServiceRate` (0.2 in the story library) and either no numeric `LastService` (its first service) or the elapsed
    // seconds of the battle's mode frame `frame` minus `LastService` strictly greater than the rate; the pump stamps `LastService`.
    core::Result<void> pump_story(const std::uint64_t frame, auth::ScriptScheduler& scripts, std::uint64_t& sequence) {
        auto rate = scripts.read_global(foc::story_battle_instance, "ServiceRate");
        if (!rate) return core::Result<void>::failure(rate.error());
        auto last = scripts.read_global(foc::story_battle_instance, "LastService");
        if (!last) return core::Result<void>::failure(last.error());
        const auto* seconds = rate.value() ? std::get_if<script::numeric::LuaNumber>(&rate.value()->data) : nullptr;
        if (seconds == nullptr) return core::Result<void>::success();
        const auto* since = last.value() ? std::get_if<script::numeric::LuaNumber>(&last.value()->data) : nullptr;
        const script::numeric::LuaNumber now = foc::tactical_ai_detail::mode_seconds(frame);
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

    // One story service per battle tick, in the original's order: Escape (WST-122) and the calls the battle's events asked for
    // since the last service (the decided battle, WST-115, among them; after_service already posted those of a Story_Event),
    // then the script's pump (L-29), then the plot's own service at the mode time, its rewards and the trigger calls it asked
    // for (WST-20). All reach the script in this tick's script service.
    // WST-11/53: the plot's first service is on the battle's first tick. The original starts the script when the plot loads and
    // pumps it in the battle's first story service, before any trigger reaches it. Ours starts it (Base_Definitions, then main)
    // in the first tick's script service, so the calls of the first tick (its story service's, then those of its Story_Event
    // notices) wait for the second tick, behind the script's first pump there, and Escape waits with them. That pump stands for
    // the original's at mode frame 0: it is tested and stamped at that frame's time, so the pumps after it come on the
    // original's frames.
    core::Result<void> serve(const tt::TacticalSession& world, const tt::TacticalTick& tick, auth::ScriptScheduler& scripts) {
        auto& state = *state_;
        auto& engine = *state.engine;
        const bool starting = scripts.completed_tick() == 0;
        const bool second = scripts.completed_tick() == 1;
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
        const bool scripted = script_runs(scripts);
        std::uint64_t sequence = std::uint64_t{1} << 32; // after the calls after_service posted for this tick
        // The second tick's pump takes its sequences 0 and 1, the first tick's calls follow from 2.
        std::uint64_t held = 2;
        auto& calls = starting ? held : sequence;
        const std::uint64_t ahead = starting ? 2 : 1;
        if (scripted && second) {
            std::uint64_t first = 0;
            if (auto pumped = pump_story(0, scripts, first); !pumped) return pumped;
        }
        const bool escape = !starting && std::exchange(state.escape_pending, false);
        if (scripted && escape)
            if (auto posted = post_call(scripts, sequence, "Story_Handle_Esc"); !posted) return posted;
        for (auto& [player, component] : std::exchange(state.clicks, {})) // WST-37
            if (auto told = engine.notify(player, st::TextNotice{st::Text::click_gui, std::move(component), std::nullopt}); !told)
                return told;
        if (auto delivered = deliver_calls(scripts, calls, ahead); !delivered) return delivered;
        if (scripted && !starting && !second)
            if (auto pumped = pump_story(world.completed_tick(), scripts, sequence); !pumped) return pumped;
        auto time = Fixed::from_ratio(static_cast<std::int64_t>(world.completed_tick()), 30);
        if (!time) return core::Result<void>::failure(time.error());
        if (auto served = engine.service(time.value(), false); !served) return served;
        if (auto served = engine.service_destroyed(Forces(world)); !served) return served;
        if (auto rewarded = apply_rewards(state); !rewarded) return rewarded;
        if (auto delivered = deliver_calls(scripts, calls, ahead); !delivered) return delivered;
        if (starting) first_tick_calls_ = held;
        return core::Result<void>::success();
    }

    std::shared_ptr<RuntimeState> state_;
    std::shared_ptr<auth::ScriptEngine> inner_;
    auth::ScriptScheduler* scripts_{}; // the running tick's scheduler; set from before_service to after_service
    std::uint64_t first_tick_calls_{}; // on the battle's first tick: where its Story_Event notices' calls start on the second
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
        if (!core::to_lower(path).ends_with(".lua")) path += ".lua";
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
    // TL-S3: the scripts read this plot's TRIGGER_AI flags. A read sees them as they stand during the script service.
    state->link->flag = [weak](const st::Player player, const std::string_view name) {
        const auto alive = weak.lock();
        return alive && alive->engine->ai_flag(player, 0, name);
    };
    state->link->clear_flag = [weak](const st::Player player, const std::string_view name) {
        if (const auto alive = weak.lock()) alive->engine->clear_ai_flag(player, 0, name);
    };
    state->spec = std::move(spec);
    return Result::success(std::shared_ptr<StoryBattleRuntime>(new StoryBattleRuntime(std::move(state))));
}

std::shared_ptr<const foc::StoryPlotLink> StoryBattleRuntime::link() const { return state_->link; }
const st::Engine& StoryBattleRuntime::engine() const { return *state_->engine; }
const std::string& StoryBattleRuntime::plot() const { return state_->spec.plot; }
std::map<tt::PlayerId, std::string> StoryBattleRuntime::final_controllers() const {
    // Only admitted rewards enter this history, including those restored from a battle save.
    std::map<tt::PlayerId, std::string> controllers;
    for (const auto& [player, type] : state_->switched) controllers.insert_or_assign(player, st::upper(type));
    return controllers;
}

bool StoryBattleRuntime::switches_control() const {
    for (const auto& subplot : state_->spec.subplots)
        for (const auto& event : subplot.events)
            if (event.reward_type == "SWITCH_CONTROL") return true;
    return false;
}
void StoryBattleRuntime::set_types(std::shared_ptr<const std::vector<std::pair<std::string, tt::TypeId>>> types) { state_->types = std::move(types); }
std::vector<std::string> StoryBattleRuntime::take_notes() { return std::exchange(state_->notes, {}); }

core::Result<void> StoryBattleRuntime::speech_finished(const std::uint64_t line) {
    const auto finished = state_->engine->finish_speech(line);
    if (!finished) return core::Result<void>::success();
    return speech_done(*state_, *finished);
}

void StoryBattleRuntime::escape() { state_->escape_pending = true; }
void StoryBattleRuntime::turn_fog_on() { state_->engine->turn_fog_on(); }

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
        if (!issuer || !action || !player || !flag || *issuer <= 0 || *action < 1 || *action > static_cast<std::int64_t>(tt::StoryCommand::switch_control) || *player < 0)
            return core::Result<auth::TacticalOrder>::failure(problem("invalid story world command"));
        tt::ScriptStoryPayload story{static_cast<tt::StoryCommand>(*action), static_cast<tt::PlayerId>(*player), *flag != 0, 0, {}};
        story.placed = true; // WST-55: after everything the scripts did before it, whoever owns the units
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
        } else if (story.action == tt::StoryCommand::change_owner) {
            const auto* type = command.arguments.size() > 4 ? std::get_if<auth::Handle>(&command.arguments[4].data) : nullptr;
            const auto count = value(5);
            if (!type || type->kind != foc::handle_type || !count || *count < 1 || *count > max_changed_owners)
                return core::Result<auth::TacticalOrder>::failure(problem("invalid story owner change command"));
            story.type = type->id;
            story.count = static_cast<std::uint32_t>(*count);
        } else if (story.action == tt::StoryCommand::switch_control) {
            if (command.arguments.size() != 9 || (*flag != 0 && *flag != 1))
                return core::Result<auth::TacticalOrder>::failure(problem("invalid control switch arguments"));
            auto& d = story.difficulty;
            std::size_t index = 4;
            for (auto* field : {&d.hull, &d.shields, &d.damage, &d.credits, &d.build_time}) {
                const auto* raw = std::get_if<std::string>(&command.arguments[index++].data);
                std::int64_t fixed{};
                if (!raw) return core::Result<auth::TacticalOrder>::failure(problem("missing control switch multiplier"));
                const auto end = raw->data() + raw->size();
                const auto parsed = std::from_chars(raw->data(), end, fixed);
                if (parsed.ec != std::errc{} || parsed.ptr != end)
                    return core::Result<auth::TacticalOrder>::failure(problem("invalid control switch multiplier"));
                *field = Fixed::from_raw(fixed);
            }
        }
        return core::Result<auth::TacticalOrder>::success({static_cast<tt::PlayerId>(*issuer), {}, std::move(story)});
    };
    if (auto added = session.register_verb(foc::verb_story_world, std::move(translate)); !added) return Result::failure(added.error());
    if (auto added = session.register_presentation_verb(verb_story_presentation); !added) return Result::failure(added.error());
    return Result::success(std::make_shared<StoryBattleEngine>(state_, std::move(inner)));
}

} // namespace eawr::campaign
