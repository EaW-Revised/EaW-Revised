// Infrastructure bindings of the authoritative scheduler and the generic host
// binding trampoline (docs/lua-sandbox.md). Thread, event and loading rules
// follow the L-rules in docs/behaviour/lua-script-model.md.
//
// Lua raises errors with longjmp. Each lua_CFunction here does its C++ work in
// a body function whose objects are destroyed before the wrapper raises.

#include "eawr/core/script_profile.hpp"
#include "scheduler_internal.hpp"

#include "eawr/script/authoritative/tray_api.hpp"
#include "eawr/script/numeric/decimal.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::script::authoritative::detail {
namespace {

using namespace ::eawr::script::sflua;

constexpr char binding_metatable_guard[] = "EAWR binding";
constexpr int max_value_depth = 16;
constexpr const char* sort_write_message = "table write inside a table.sort comparator";
constexpr int error_raised = -1;
constexpr int quota_raised = -2;
// #9731: the body asks its wrapper to suspend the calling thread (see generic_call_with). It is a result code like the two above, so
// it can only be returned once every C++ object of the body is gone; lua_yield itself is issued by the wrapper.
constexpr int serial_pending = -3;

thread_local Instance* running_instance = nullptr;

Instance& instance_of(lua_State* state) {
    Instance* instance = running_instance;
    if (instance == nullptr) luaL_error(state, "EAWR-SCRIPT-0203: binding called outside its script instance");
    return *instance;
}

// #9050: the Lua call site of a binding that fails: the first Lua frame above the binding (its chunk, the logical module path,
// and the line). A resume error unwinds the coroutine, so the position has to be taken here, while the caller is still on the
// stack. Deterministic text: no pointers, no clock. Empty when no Lua frame has a line.
::std::string call_site(lua_State* state) {
    lua_Debug frame{};
    for (int level = 1; level < 64 && lua_getstack(state, level, &frame) != 0; ++level) {
        if (lua_getinfo(state, "Sl", &frame) == 0 || frame.currentline <= 0 || frame.short_src[0] == 0) continue;
        return " (at " + ::std::string(frame.short_src) + ":" + ::std::to_string(frame.currentline) + ")";
    }
    return {};
}

int finish(lua_State* state, Instance& instance, int result) {
    if (result == quota_raised) {
        instance.serial_candidate.reset();
        instance.sandbox->raise_fault(state, sf::SandboxFault::logical_quota);
    }
    // A memory quota fault the body recorded without raising.
    if (instance.sandbox->fault() != sf::SandboxFault::none) {
        instance.serial_candidate.reset();
        instance.sandbox->raise_fault(state, instance.sandbox->fault());
    }
    if (result == error_raised) return lua_error(state);
    return result;
}

// Host-side work of a value that crosses the binding boundary, in deterministic units charged to the instance's
// budget: one per value plus one per byte of a string, lists adding their entries'. The same on every target.
::std::uint64_t list_units(const ValueList& values) noexcept;
::std::uint64_t value_units(const Value& value) noexcept {
    if (const auto* text = ::std::get_if<::std::string>(&value.data)) return 1 + text->size();
    if (const auto* list = ::std::get_if<ValueList>(&value.data)) return 1 + list_units(*list);
    return 1;
}
::std::uint64_t list_units(const ValueList& values) noexcept {
    ::std::uint64_t total = 0;
    for (const Value& value : values) total += value_units(value);
    return total;
}

bool read_value(Instance& instance, lua_State* state, int index, int depth, Value& out, ::std::string& error) {
    switch (lua_type(state, index)) {
    case LUA_TNIL:
        out.data = ::std::monostate{};
        return true;
    case LUA_TBOOLEAN:
        out.data = lua_toboolean(state, index) != 0;
        return true;
    case LUA_TNUMBER:
        out.data = lua_tonumber(state, index);
        return true;
    case LUA_TSTRING:
        out.data = ::std::string(lua_tostring(state, index), lua_strlen(state, index));
        return true;
    case LUA_TUSERDATA: {
        sf::HostHandle handle;
        if (!instance.sandbox->to_handle(state, index, handle)) break;
        out.data = Handle{handle.kind, handle.id, handle.aux};
        return true;
    }
    case LUA_TTABLE: {
        if (depth >= max_value_depth) {
            error = "table nesting too deep";
            return false;
        }
        if (index < 0) index = lua_gettop(state) + index + 1;
        // A list is exactly the keys 1..n; counting is independent of traversal order.
        int count = 0;
        lua_pushnil(state);
        while (lua_next(state, index) != 0) {
            ++count;
            lua_pop(state, 1);
        }
        bool sequential = true;
        for (int position = 1; position <= count && sequential; ++position) {
            lua_rawgeti(state, index, position);
            sequential = !lua_isnil(state, -1);
            lua_pop(state, 1);
        }
        if (!sequential) {
            // SOS-17/WHE-68: an engine call receives a table's values; a set of host
            // handles (keyed by anything, e.g. an object-keyed sample) crosses as its
            // handle values in ascending (kind, id) order, independent of traversal.
            ::std::vector<Handle> handles;
            lua_pushnil(state);
            while (lua_next(state, index) != 0) {
                sf::HostHandle handle;
                const bool read = instance.sandbox->to_handle(state, -1, handle);
                lua_pop(state, 1);
                if (!read) {
                    lua_pop(state, 1);
                    error = "only sequential tables or sets of handles cross the binding boundary";
                    return false;
                }
                handles.push_back(Handle{handle.kind, handle.id, handle.aux});
            }
            ::std::sort(handles.begin(), handles.end(), [](const Handle& left, const Handle& right) {
                return ::std::tuple{left.kind, left.id, left.aux} < ::std::tuple{right.kind, right.id, right.aux};
            });
            ::std::vector<Value> list;
            for (const Handle& handle : handles) list.push_back(Value{handle});
            out.data = ::std::move(list);
            return true;
        }
        ::std::vector<Value> list(static_cast<::std::size_t>(count));
        for (int position = 1; position <= count; ++position) {
            lua_rawgeti(state, index, position);
            const bool present = !lua_isnil(state, -1);
            const bool read = present && read_value(instance, state, -1, depth + 1, list[position - 1], error);
            lua_pop(state, 1);
            if (!present) {
                error = "only sequential tables cross the binding boundary";
                return false;
            }
            if (!read) return false;
        }
        out.data = ::std::move(list);
        return true;
    }
    default:
        break;
    }
    error = ::std::string(lua_typename(state, lua_type(state, index))) + " values do not cross the binding boundary";
    return false;
}

// L-55: GlobalValue.Set keeps a table as its values alone, keys dropped, nested tables likewise; a table met a second time
// inside one argument (shared or cyclic) comes back empty. Values are taken in canonical key order, which for a list is 1..n.
bool read_global_table(Instance& instance, lua_State* state, int index, int depth, ::std::set<const void*>& seen, Value& out,
    ::std::string& error) {
    if (depth >= max_value_depth) {
        error = "table nesting too deep";
        return false;
    }
    if (index < 0) index = lua_gettop(state) + index + 1;
    ValueList values;
    if (seen.insert(lua_topointer(state, index)).second) {
        if (!lua_checkstack(state, 4) || !instance.sandbox->push_canonical_keys(state, index)) {
            error = "a table key has no canonical order";
            return false;
        }
        const int keys = lua_gettop(state);
        for (int position = 1;; ++position) {
            lua_rawgeti(state, keys, position);
            if (lua_isnil(state, -1)) {
                lua_pop(state, 1);
                break;
            }
            lua_rawget(state, index);
            Value value;
            const bool read = lua_istable(state, -1)
                ? read_global_table(instance, state, -1, depth + 1, seen, value, error)
                : read_value(instance, state, -1, depth + 1, value, error);
            lua_pop(state, 1);
            if (!read) {
                lua_pop(state, 1);
                return false;
            }
            values.push_back(::std::move(value));
        }
        lua_pop(state, 1);
    }
    out.data = ::std::move(values);
    return true;
}

bool holds_engine_object(const Value& value) noexcept {
    if (::std::holds_alternative<Handle>(value.data)) return true;
    const auto* list = ::std::get_if<ValueList>(&value.data);
    return list != nullptr && ::std::any_of(list->begin(), list->end(), holds_engine_object);
}

class InstanceContext final : public BindingContext {
public:
    explicit InstanceContext(Instance& instance, lua_State* state, bool local_handler, bool serial_eligible = false) noexcept
        : instance_(instance), state_(state), local_handler_(local_handler), serial_eligible_(serial_eligible) {}

    [[nodiscard]] bool serial_continuation_eligible() const noexcept override { return serial_eligible_; }
    void request_serial() noexcept override { serial_requested = true; }

    [[nodiscard]] ::std::uint64_t instance() const noexcept override { return instance_.id; }
    [[nodiscard]] ::std::uint64_t tick() const noexcept override { return instance_.tick; }
    [[nodiscard]] ::std::int64_t thread() const noexcept override { return instance_.current_thread; }
    [[nodiscard]] RandomStream& random() noexcept override { return instance_.random; }
    void request_exit() noexcept override { instance_.exit_requested = true; }
    [[nodiscard]] ::std::uint64_t command_sequence() const noexcept override { return instance_.command_sequence; }

    [[nodiscard]] const Value* call_facts() const noexcept override { return instance_.call_facts; }

    void charge_host_work(const ::std::uint64_t units) noexcept override { instance_.sandbox->charge_host_work(units); }

    void issue_command(::std::string verb, ValueList arguments) override {
        if (instance_.staging.commands.size() >= instance_.shared->config.quotas.staged_commands) {
            instance_.quota_kind = "staged commands";
            quota_exhausted = true;
            return;
        }
        instance_.sandbox->charge_host_work(1 + verb.size() + list_units(arguments));
        instance_.staging.commands.push_back(ScriptCommand{
            instance_.tick, instance_.id, instance_.command_sequence++, ::std::move(verb), ::std::move(arguments)});
    }

    bool extend_command(const ::std::size_t index, Value item) override {
        auto& staging = instance_.staging;
        if (index >= staging.commands.size() || staging.commands[index].arguments.empty()) return false;
        auto* list = ::std::get_if<::std::vector<Value>>(&staging.commands[index].arguments.back().data);
        if (list == nullptr) return false;
        instance_.sandbox->charge_host_work(1);
        list->push_back(::std::move(item));
        staging.command_extensions.push_back(index);
        return true;
    }

    void issue_presentation(::std::string verb, ValueList arguments) override {
        issue_presentation_coalesced(::std::move(verb), ::std::move(arguments), {});
    }

    void issue_presentation_coalesced(::std::string verb, ValueList arguments, ::std::string key) override {
        auto& staging = instance_.staging;
        ++staging.presentation_requests;
        // A coalescing request is charged like a command, so a loop of them meets the instruction budget (a plain one never was).
        if (!key.empty()) instance_.sandbox->charge_host_work(1 + verb.size() + list_units(arguments));
        if (!key.empty()) {
            if (const auto found = staging.presentation_keys.find(key); found != staging.presentation_keys.end()) {
                // The last value wins and the first appearance keeps its place and sequence. The value it held is saved once per
                // epoch (bounded by the quota) for the rollback of a pump that fails after this replacement.
                const auto index = found->second;
                auto& slot = staging.presentation_slots[index];
                if (slot.saved_epoch != instance_.presentation_epoch
                    && staging.presentation_undo.size() < instance_.shared->config.quotas.staged_commands) {
                    staging.presentation_undo.push_back(PresentationUndo{index, staging.presentation[index]});
                    slot.saved_epoch = instance_.presentation_epoch;
                }
                auto& command = staging.presentation[index];
                command.verb = ::std::move(verb);
                command.arguments = ::std::move(arguments);
                return;
            }
        }
        // Order beside authoritative commands without consuming their saved sequence. Stable sorting preserves
        // the order of presentation requests that share a sequence, including across turn and barrier services.
        // Past the bound a request is dropped, the script goes on (the original posts without a cap), and the service reports it once.
        if (staging.presentation.size() >= instance_.shared->config.quotas.staged_commands) {
            if (staging.presentation_dropped++ == 0)
                add_diagnostic(instance_, codes::script_warning, "presentation requests beyond " +
                    ::std::to_string(instance_.shared->config.quotas.staged_commands) + " were dropped this service");
            return;
        }
        const auto sequence = instance_.command_sequence;
        if (!key.empty()) staging.presentation_keys.emplace(key, staging.presentation.size());
        staging.presentation_slots.push_back(PresentationSlot{::std::move(key), instance_.presentation_epoch});
        staging.presentation.push_back(ScriptCommand{
            instance_.tick, instance_.id, sequence, ::std::move(verb), ::std::move(arguments)});
    }

    [[nodiscard]] ::std::span<const ScriptCommand> staged_commands() const noexcept override {
        return instance_.staging.commands;
    }

    [[nodiscard]] ::std::optional<::std::optional<Value>> staged_global_value(const ::std::string_view name) const override {
        for (auto at = instance_.staging.commands.rbegin(); at != instance_.staging.commands.rend(); ++at) {
            if (at->verb != global_value_command || at->arguments.empty()) continue;
            const auto* key = ::std::get_if<::std::string>(&at->arguments[0].data);
            if (!key || *key != name) continue;
            if (at->arguments.size() != 2) continue; // a refused table write stages the name alone: the registry stays as it was
            if (::std::holds_alternative<::std::monostate>(at->arguments[1].data)) return ::std::optional<Value>{};
            return ::std::optional<Value>{at->arguments[1]};
        }
        return ::std::nullopt;
    }

    core::Result<ValueList> apply_immediate(::std::string_view action, const ValueList& arguments) override {
        if (!instance_.immediate) return core::Result<ValueList>::failure(
            make_error(codes::missing_api, "immediate effects require an ordered native shadow"));
        // The first action takes this service's one private copy of the shadow; later actions apply in place. A
        // refused action may have changed several native dependencies before it failed (and a pcall can catch it),
        // so the working state is then rebuilt from the logged actions before it; each copy is charged by what it
        // copies and each replay by one unit (Instance::rebuild_immediate).
        if (instance_.immediate == instance_.immediate_base) {
            instance_.sandbox->charge_host_work(instance_.immediate->clone_units());
            auto own = instance_.immediate->clone();
            if (!own) throw ::std::runtime_error("immediate effect clone is null");
            instance_.immediate = ::std::move(own);
        }
        auto result = instance_.immediate->apply(action, arguments);
        if (result) {
            instance_.immediate_log.push_back({::std::string(action), arguments});
            instance_.immediate_changed = true;
        } else {
            instance_.rebuild_immediate(instance_.immediate_log.size());
        }
        return result;
    }

    core::Result<ValueList> query_immediate(::std::string_view name, const ValueList& arguments) const override {
        if (!instance_.immediate) return core::Result<ValueList>::failure(
            make_error(codes::missing_api, "immediate queries require an ordered native shadow"));
        auto result = instance_.immediate->query(name, arguments);
        // A query that scans host state pays for what it scanned, beside what it returns.
        if (const auto scanned = instance_.immediate->take_query_work(); scanned != 0) instance_.sandbox->charge_host_work(scanned);
        return result;
    }

    core::Result<void> post_event(ScriptEvent event) override {
        if (event.kind == ScriptEvent::Kind::thread_signal && event.thread < 0) {
            return core::Result<void>::failure(make_error(codes::invalid_request, "thread signal needs a thread slot"));
        }
        if (instance_.staging.posts.size() >= instance_.shared->config.quotas.staged_posts) {
            instance_.quota_kind = "staged posts";
            quota_exhausted = true;
            return core::Result<void>::success();
        }
        {
            ::std::uint64_t units = 1 + event.name.size() + list_units(event.arguments);
            if (event.parameter) units += value_units(*event.parameter);
            instance_.sandbox->charge_host_work(units);
        }
        event.key = EventKey{instance_.tick + 1, producer_script_post, instance_.id, instance_.post_sequence++};
        instance_.staging.posts.push_back(::std::move(event));
        return core::Result<void>::success();
    }

    core::Result<void> start_timer(const numeric::LuaNumber seconds, ScriptEvent event) override {
        const auto ticks = ticks_until(seconds, instance_.shared->config.tick_duration);
        if (!ticks) {
            return core::Result<void>::failure(
                make_error(codes::invalid_request, "timer duration must be finite and not negative"));
        }
        if (instance_.pending_timers >= instance_.shared->config.quotas.pending_timers) {
            instance_.quota_kind = "pending timers";
            quota_exhausted = true;
            return core::Result<void>::success();
        }
        const auto query_clock = instance_.shared->config.query_clock;
        const auto origin = query_clock ? instance_.time_tick : instance_.tick;
        if (query_clock && *ticks >= max_script_tick - origin) {
            return core::Result<void>::failure(make_error(codes::invalid_request, "query timer deadline exceeds clock format"));
        }
        event.target = instance_.id;
        event.key = EventKey{origin + *ticks, producer_script_timer, instance_.id, instance_.timer_sequence++};
        instance_.staging.timers.push_back(::std::move(event));
        ++instance_.pending_timers;
        return core::Result<void>::success();
    }

    void report(::std::string_view code, ::std::string message) override {
        instance_.sandbox->charge_host_work(1 + code.size() + message.size());
        // The original writes such a line to its log and the script goes on, however many there are. Past the bound a line is
        // dropped, one line says so, and the script keeps its work. The first line of each code is always kept: a later reader
        // that asks which codes a service reported gets the answer the full list would give.
        auto& staging = instance_.staging;
        const ::std::size_t limit = instance_.shared->config.quotas.staged_diagnostics;
        if (staging.diagnostics.size() >= limit) {
            if (staging.overflow_codes.empty()) {
                add_diagnostic(instance_, codes::script_warning,
                    "diagnostics beyond " + ::std::to_string(limit) + " were dropped this service");
                for (const auto& row : staging.diagnostics) staging.overflow_codes.insert(row.code);
            }
            if (!staging.overflow_codes.emplace(code).second) return;
        }
        add_diagnostic(instance_, code, ::std::move(message));
    }

    core::Result<void> register_proximity(ProximityQuery query) override {
        if (!local_handler_) return bad_handler();
        if (!lua_isfunction(state_, 2)) return core::Result<void>::failure(
            make_error(codes::invalid_request, "proximity handler must be a function"));
        // A handler reference is a table write (the registry).
        if (instance_.sandbox->sorting()) return core::Result<void>::failure(
            make_error(codes::impure_comparator, sort_write_message));
        if (instance_.registrations >= instance_.shared->config.quotas.registrations) {
            instance_.quota_kind = "registrations";
            quota_exhausted = true;
            return core::Result<void>::success();
        }
        lua_pushvalue(state_, 2);
        const int reference = luaL_ref(state_, LUA_REGISTRYINDEX);
        auto& list = instance_.proximities[{query.object.kind, query.object.id}];
        list.handlers.push_back({{instance_.next_handler_id++, reference}, ::std::move(query)});
        ++list.generation;
        ++instance_.registrations;
        return core::Result<void>::success();
    }

    core::Result<void> cancel_proximity(Handle object) override {
        if (!local_handler_) return bad_handler();
        if (!lua_isfunction(state_, 2)) return core::Result<void>::failure(
            make_error(codes::invalid_request, "proximity handler must be a function"));
        const auto found = instance_.proximities.find({object.kind, object.id});
        if (found == instance_.proximities.end()) return core::Result<void>::success();
        auto& list = found->second;
        for (auto it = list.handlers.begin(); it != list.handlers.end();) {
            lua_rawgeti(state_, LUA_REGISTRYINDEX, it->handler.function_reference);
            const bool matches = lua_rawequal(state_, 2, -1) != 0;
            lua_pop(state_, 1);
            if (matches) {
                if (instance_.sandbox->sorting()) return core::Result<void>::failure(
                    make_error(codes::impure_comparator, sort_write_message));
                luaL_unref(state_, LUA_REGISTRYINDEX, it->handler.function_reference);
                it = list.handlers.erase(it);
                --instance_.registrations;
                ++list.generation;
            } else ++it;
        }
        return core::Result<void>::success();
    }

    core::Result<void> service_proximities(Handle object, const ProximityCandidates& candidates) override {
        const auto found = instance_.proximities.find({object.kind, object.id});
        if (found == instance_.proximities.end()) return core::Result<void>::success();
        auto& list = found->second;
        ::std::vector<::std::uint64_t> completed;
        ::std::uint64_t invoked = 0;
        while (!instance_.exit_requested) {
            const auto it = ::std::find_if(list.handlers.begin(), list.handlers.end(), [&](const ProximityHandler& row) {
                return ::std::find(completed.begin(), completed.end(), row.handler.id) == completed.end();
            });
            if (it == list.handlers.end()) break;
            // Copy before calling Lua: cancellation/registration may invalidate the row.
            const ProximityHandler row = *it;
            const auto generation = list.generation;
            for (const Handle candidate : candidates(row.query)) {
                if (++invoked > instance_.shared->config.quotas.queued_events) {
                    instance_.quota_kind = "queued events";
                    quota_exhausted = true;
                    return core::Result<void>::success();
                }
                const Mark mark = instance_.pump_mark();
                const int top = lua_gettop(state_);
                lua_rawgeti(state_, LUA_REGISTRYINDEX, row.handler.function_reference);
                push_value(state_, Value{object});
                push_value(state_, Value{candidate});
                // L-32: direct call at Service_Wrapper, including from a coroutine.
                const int status = lua_pcall(state_, 2, 0, 0);
                if (status != 0) {
                    const char* message = lua_tostring(state_, -1);
                    const ::std::string text = message != nullptr ? message : "proximity callback failed";
                    add_lua_error(instance_, text.find(codes::missing_api) != ::std::string::npos ? codes::missing_api : codes::script_error,
                        instance_.sandbox->located_error(state_, text), instance_.sandbox->error_place(state_));
                    if (!instance_.shared->config.preserve_output_on_lua_error) instance_.rollback(mark);
                }
                lua_settop(state_, top);
                if (instance_.outcome == InstanceOutcome::faulted) return core::Result<void>::success();
                if (instance_.sandbox->fault() != sf::SandboxFault::none) return core::Result<void>::success();
                if (generation != list.generation || instance_.exit_requested) break;
            }
            if (generation == list.generation) completed.push_back(row.handler.id);
        }
        return core::Result<void>::success();
    }

    bool quota_exhausted{};
    bool serial_requested{};

private:
    static core::Result<void> bad_handler() {
        return core::Result<void>::failure(make_error(codes::invalid_request,
            "proximity handler must be a function in the same script instance; cross-instance functions are unsupported"));
    }
    Instance& instance_;
    lua_State* state_;
    bool local_handler_;
    bool serial_eligible_;
};

int generic_body(lua_State* state, bool drop_self, bool bound = false) {
    Instance& instance = *running_instance;
    const auto index = static_cast<::std::size_t>(static_cast<int>(lua_tonumber(state, lua_upvalueindex(1))));
    if (drop_self) lua_remove(state, 1);
    // A bound method receives its handle as the first argument.
    if (bound) {
        lua_pushvalue(state, lua_upvalueindex(2));
        lua_insert(state, 1);
    }
    const BindingEntry& entry = instance.shared->bindings[index];
    if (bound && entry.object_only) lua_settop(state, 1);
    // #10939 script profile (off unless EAWR_SCRIPT_PROFILE is set): argument conversion, the binding and result conversion of this call.
    struct ApiProfile final {
        const bool on;
        const Instance& instance;
        const BindingEntry& entry;
        ::std::uint64_t start{}, call_begin{}, call_end{}, arg_units{}, result_units{};
        ApiProfile(const Instance& owner, const BindingEntry& binding) noexcept
            : on(::eawr::core::script_profile::enabled()), instance(owner), entry(binding) {
            if (on) start = ::eawr::core::script_profile::now_ns();
        }
        ~ApiProfile() {
            if (!on) return;
            namespace sp = ::eawr::core::script_profile;
            const auto end = sp::now_ns();
            if (entry.profile_name == nullptr) entry.profile_name = sp::intern(entry.name);
            const auto script = instance.profile_script ? instance.profile_script : sp::current();
            const auto args_end = call_begin ? call_begin : end;
            sp::record_api(script, entry.profile_name, args_end - start, call_begin ? call_end - call_begin : 0,
                call_end ? end - call_end : 0, arg_units, result_units);
        }
        ApiProfile(const ApiProfile&) = delete;
        ApiProfile& operator=(const ApiProfile&) = delete;
    } api_profile(instance, entry);
    const bool local_handler = bound && (entry.name.ends_with(".Event_Object_In_Range") ||
        entry.name.ends_with(".Cancel_Event_Object_In_Range"));
    ValueList arguments(static_cast<::std::size_t>(lua_gettop(state)));
    ::std::string error;
    for (int position = 1; position <= lua_gettop(state); ++position) {
        // The handler never enters Value: the context retains/compares it in
        // this Lua state only. Every other binding still rejects functions.
        if (local_handler && position == 2 && lua_isfunction(state, position)) continue;
        // L-54: these numeric APIs diagnose non-numbers but still draw. Do not
        // reject or traverse an arbitrary Lua graph before the binding sees it.
        if ((entry.name == "GameRandom" || entry.name == "GameRandom.Get_Float" || entry.name == "GameRandom.Free_Random") &&
            lua_type(state, position) != LUA_TNUMBER) continue;
        ::std::set<const void*> seen_tables;
        const bool global_table = position == 2 && entry.name == "GlobalValue.Set" && lua_istable(state, position);
        if (global_table ? !read_global_table(instance, state, position, 0, seen_tables, arguments[position - 1], error)
                         : !read_value(instance, state, position, 0, arguments[position - 1], error)) {
            // docs/ui/tray-lua-api.md: EawrTray never faults a mod. A value that cannot cross reaches it as an unusable
            // one (a handle of no kind), which it names in a warning and ignores.
            if (entry.name.starts_with(tray_binding_prefix)) {
                arguments[position - 1] = Value{Handle{}};
                continue;
            }
            const ::std::string message = ::std::string(codes::invalid_request) + ": " + entry.name + " argument " +
                ::std::to_string(position) + ": " + error + call_site(state);
            lua_pushlstring(state, message.data(), message.size());
            return error_raised;
        }
    }
    // The copy just made is host work too: charged before the binding runs, so a stream of large calls ends at the
    // budget, and so do the results a binding hands back.
    instance.sandbox->charge_host_work(list_units(arguments));
    // #9731 GC hot path: the flag of the instance is tested first, so an instance that never enabled the continuation (every GC
    // instance) pays one bool load here and never reaches can_yield or the work mark.
    const bool eligible = instance.serial_enabled && !instance.in_serial_round && instance.current_thread >= 0
        && static_cast<::std::size_t>(instance.current_thread) < instance.slots.size()
        && state == instance.slots[static_cast<::std::size_t>(instance.current_thread)].thread
        && instance.sandbox->can_yield(state);
    sf::Sandbox::WorkMark work_after_arguments{};
    if (eligible) work_after_arguments = instance.sandbox->work_mark();
    InstanceContext context(instance, state, local_handler, eligible);
    const Mark mark = instance.mark();
    if (api_profile.on) { api_profile.arg_units = list_units(arguments); api_profile.call_begin = ::eawr::core::script_profile::now_ns(); }
    auto results = entry.binding(context, arguments);
    if (api_profile.on) { api_profile.call_end = ::eawr::core::script_profile::now_ns(); if (results) api_profile.result_units = list_units(results.value()); }
    if (context.serial_requested && instance.sandbox->fault() == sf::SandboxFault::none) {
        // A fault the attempt or the argument charge recorded wins over the request (the ordinary run would have faulted too):
        // the call raises as today. Otherwise the attempt must have staged and drawn nothing: it is aborted and run again in the
        // serial round, which would double what it left.
        if (instance.mark() != mark) {
            instance.outcome = InstanceOutcome::faulted;
            if (instance.shared->config.preserve_output_on_lua_error) instance.rollback(mark);
            const ::std::string message = ::std::string(fatal_binding_failure) + ": " + entry.name +
                ": a serial request came after the binding staged output" + call_site(state);
            lua_pushlstring(state, message.data(), message.size());
            return error_raised;
        }
        // The aborted attempt's host work is discarded: the round charges the binding and its result once (argument charge kept).
        instance.sandbox->restore_work(work_after_arguments);
        SerialContinuation call;
        call.binding = index;
        call.arguments = ::std::move(arguments);
        call.call_site = call_site(state);
        call.host_site = instance.sandbox->call_site(state);
        call.slot = static_cast<::std::size_t>(instance.current_thread);
        instance.serial_candidate = ::std::move(call);
        return serial_pending;
    }
    if (context.quota_exhausted) return quota_raised;
    if (results) instance.sandbox->charge_host_work(list_units(results.value()));
    if (!results) {
        if (results.error().code == fatal_binding_failure) instance.outcome = InstanceOutcome::faulted;
        if (instance.shared->config.preserve_output_on_lua_error) instance.rollback(mark);
        const ::std::string message = results.error().code + ": " + entry.name + ": " + results.error().message + call_site(state);
        lua_pushlstring(state, message.data(), message.size());
        return error_raised;
    }
    // A list result is built as a table. While a comparator runs, that write would raise from inside this body and leave
    // the host call open, so every later save and hash would be refused (#6498): the call fails here with the same error.
    const auto writes_table = [](const Value& value) {
        const auto* list = ::std::get_if<ValueList>(&value.data);
        return list != nullptr && !list->empty();
    };
    if (instance.sandbox->sorting() && ::std::any_of(results.value().begin(), results.value().end(), writes_table)) {
        if (instance.shared->config.preserve_output_on_lua_error) instance.rollback(mark);
        const ::std::string message = ::std::string(codes::impure_comparator) + ": " + sort_write_message;
        lua_pushlstring(state, message.data(), message.size());
        return error_raised;
    }
    lua_settop(state, 0);
    for (const Value& value : results.value()) push_value(state, value);
    return static_cast<int>(results.value().size());
}

// The body keeps C++ objects alive across Lua API calls, so a memory quota
// fault inside it is only recorded; finish raises it.
int generic_call_with(lua_State* state, bool drop_self, bool bound = false) {
    Instance& instance = instance_of(state);
    instance.sandbox->begin_host_call();
    const int result = generic_body(state, drop_self, bound);
    instance.sandbox->end_host_call();
    const int status = finish(state, instance, result);
    if (status == serial_pending) {
        // #9731: every C++ object of the body is gone and the call survived finish (no fault, no error). The continuation is
        // published only now, so a raise can never leave a stale one. The C function returns lua_yield's -1 directly, which is
        // what the VM takes for a yield (ldo.c luaD_precall / lvm.c OP_CALL); eligibility was decided before the binding ran,
        // so lua_yield cannot raise here.
        instance.serial = ::std::move(instance.serial_candidate);
        instance.serial_candidate.reset();
        return lua_yield(state, 0);
    }
    return status;
}

int generic_call(lua_State* state) { return generic_call_with(state, false); }

int generic_call_object(lua_State* state) { return generic_call_with(state, true); }

// A handle method: upvalues are the binding index and the handle.
int bound_method(lua_State* state) { return generic_call_with(state, false, true); }

// An audit lookup returns a callable, but records only actual calls, not probes.
int audit_missing_call(lua_State* state) {
    Instance& instance = instance_of(state);
    instance.shared->config.missing_call_sink->called(instance.id,
        ::std::string_view(lua_tostring(state, lua_upvalueindex(1)), lua_strlen(state, lua_upvalueindex(1))));
    lua_pushnil(state);
    return 1;
}

int audit_missing_index(lua_State* state) {
    if (lua_type(state, 2) != LUA_TSTRING) { lua_pushnil(state); return 1; }
    const auto name = ::std::string_view(lua_tostring(state, 2), lua_strlen(state, 2));
    if (!instance_of(state).shared->config.missing_call_sink->stub_global(name)) {
        lua_pushnil(state); return 1;
    }
    lua_pushvalue(state, 2);
    lua_pushcclosure(state, audit_missing_call, 1);
    return 1;
}

// `__index` of every handle: a method of the handle's kind, bound to it, or nil.
int handle_index_body(lua_State* state) {
    Instance& instance = *running_instance;
    sf::HostHandle handle;
    if (!instance.sandbox->to_handle(state, 1, handle) || lua_type(state, 2) != LUA_TSTRING) return 0;
    const auto kind = instance.shared->methods.find(handle.kind);
    if (kind == instance.shared->methods.end()) return 0;
    const auto method = kind->second.find(::std::string_view(lua_tostring(state, 2), lua_strlen(state, 2)));
    if (method == kind->second.end()) return 0;
    lua_pushnumber(state, lua_Number(method->second));
    lua_pushvalue(state, 1);
    lua_pushcclosure(state, bound_method, 2);
    return 1;
}

int handle_index(lua_State* state) {
    instance_of(state);
    const int results = handle_index_body(state);
    if (results == 0) {
        if (running_instance->shared->config.missing_call_sink && lua_type(state, 2) == LUA_TSTRING) {
            sf::HostHandle handle;
            if (running_instance->sandbox->to_handle(state, 1, handle)) {
                lua_pushfstring(state, "handle[%d].%s", static_cast<int>(handle.kind), lua_tostring(state, 2));
                lua_pushcclosure(state, audit_missing_call, 1);
                return 1;
            }
        }
        lua_pushnil(state);
    }
    return 1;
}

int object_not_callable(lua_State* state) {
    return luaL_error(state, "attempt to call binding object `%s'", lua_tostring(state, lua_upvalueindex(1)));
}

int audit_object_index(lua_State* state) {
    lua_pushvalue(state, 2);
    lua_rawget(state, lua_upvalueindex(1));
    if (!lua_isnil(state, -1)) return 1;
    lua_pop(state, 1);
    if (lua_type(state, 2) != LUA_TSTRING) { lua_pushnil(state); return 1; }
    lua_pushfstring(state, "%s.%s", lua_tostring(state, lua_upvalueindex(2)), lua_tostring(state, 2));
    lua_pushcclosure(state, audit_missing_call, 1);
    return 1;
}

// ---- Threads (L-20 to L-26) ----

// Arguments start at index 1: the name, then the optional parameter. Create_Thread(...) drops its object first;
// Thread.Create(...) is a plain member call (L-50: Thread is a second name for the same object).
int create_thread_arguments(lua_State* state) {
    Instance& instance = instance_of(state);
    if (lua_type(state, 1) != LUA_TSTRING) return luaL_error(state, "Create_Thread expects a global function name");
    if (instance.slots.size() >= instance.shared->config.quotas.thread_slots) {
        instance.quota_kind = "thread slots";
        instance.sandbox->raise_fault(state, sf::SandboxFault::logical_quota);
    }
    const bool has_parameter = lua_gettop(state) >= 2;
    lua_settop(state, 2);
    lua_pushvalue(state, 1);
    lua_gettable(state, LUA_GLOBALSINDEX);
    const int function_reference = luaL_ref(state, LUA_REGISTRYINDEX);
    int parameter_reference = LUA_NOREF;
    if (has_parameter) {
        lua_pushvalue(state, 2);
        parameter_reference = luaL_ref(state, LUA_REGISTRYINDEX);
    }
    lua_State* thread = lua_newthread(state);
    const int thread_reference = luaL_ref(state, LUA_REGISTRYINDEX);
    ThreadSlot slot;
    slot.live = true;
    slot.thread = thread;
    slot.thread_reference = thread_reference;
    slot.function_reference = function_reference;
    slot.parameter_reference = parameter_reference;
    slot.values_reference = LUA_NOREF;
    instance.slots.push_back(::std::move(slot));
    lua_pushnumber(state, static_cast<lua_Number>(static_cast<int>(instance.slots.size() - 1)));
    return 1;
}

int create_thread(lua_State* state) {
    lua_remove(state, 1); // the Create_Thread object
    return create_thread_arguments(state);
}

bool slot_argument(lua_State* state, const Instance& instance, ::std::size_t& slot) {
    if (lua_type(state, 1) != LUA_TNUMBER) return false;
    const lua_Number raw = lua_tonumber(state, 1);
    if (raw < lua_Number(0) || !(raw < lua_Number(static_cast<int>(instance.slots.size())))) return false;
    const int whole = static_cast<int>(raw);
    if (!(lua_Number(whole) == raw)) return false;
    slot = static_cast<::std::size_t>(whole);
    return true;
}

int kill_thread(lua_State* state) {
    Instance& instance = instance_of(state);
    ::std::size_t slot = 0;
    if (!slot_argument(state, instance, slot)) return 0;
    if (instance.current_thread == static_cast<::std::int64_t>(slot) || !instance.slots[slot].live) return 0;
    end_slot(instance, slot);
    return 0;
}

int kill_all_threads(lua_State* state) {
    Instance& instance = instance_of(state);
    for (::std::size_t slot = 0; slot < instance.slots.size(); ++slot) {
        if (instance.current_thread != static_cast<::std::int64_t>(slot) && instance.slots[slot].live) end_slot(instance, slot);
    }
    return 0;
}

// L-50: `Create_Thread.Is_Thread_Active(id)` takes exactly one number. It answers false for an id below zero or at or beyond the number of
// slots ever created, and true for every id in range, an ended slot included (unverified at runtime, see the note in L-50).
int is_thread_active(lua_State* state) {
    Instance& instance = instance_of(state);
    if (lua_gettop(state) != 1 || lua_type(state, 1) != LUA_TNUMBER)
        return luaL_error(state, "Is_Thread_Active expects one thread id");
    // The id is truncated toward zero like the debug build's integer conversion (so -0.5 names slot 0, which must exist); NaN and values no slot can have are out of range.
    const lua_Number raw = lua_tonumber(state, 1);
    bool active = false;
    if (lua_Number(-1) < raw && raw < lua_Number(static_cast<int>(instance.slots.size()))) active = raw < lua_Number(0) ? !instance.slots.empty() : true;
    lua_pushboolean(state, active ? 1 : 0);
    return 1;
}

int get_thread_id(lua_State* state) {
    Instance& instance = instance_of(state);
    lua_pushnumber(state, static_cast<lua_Number>(static_cast<int>(instance.current_thread)));
    return 1;
}

// The Thread members are separate C functions: the persistence table keys on the address, so one function never serves two
// names. Each passes its own selector to one non-inlined body, so the linker cannot fold the aliases into their originals.
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int thread_alias(lua_State* state, int which) {
    switch (which) {
    case 0: return kill_thread(state);
    case 1: return kill_all_threads(state);
    default: return get_thread_id(state);
    }
}
int thread_kill(lua_State* state) { return thread_alias(state, 0); }
int thread_kill_all(lua_State* state) { return thread_alias(state, 1); }
int thread_get_current_id(lua_State* state) { return thread_alias(state, 2); }

int script_exit(lua_State* state) {
    Instance& instance = instance_of(state);
    instance.exit_requested = instance.exit_called = true;
    return 0;
}

// ---- Events (L-30 to L-32) ----

ThreadSlot* current_slot(Instance& instance) {
    if (instance.current_thread < 0) return nullptr;
    ThreadSlot& slot = instance.slots[static_cast<::std::size_t>(instance.current_thread)];
    return slot.live ? &slot : nullptr;
}

int pop_event(lua_State* state, bool callback) {
    Instance& instance = instance_of(state);
    ThreadSlot* slot = current_slot(instance);
    if (slot == nullptr) return 0;
    ::std::deque<int>& queue = callback ? slot->callbacks : slot->parameters;
    if (queue.empty()) return 0;
    const int reference = queue.front();
    queue.pop_front();
    --instance.queued_events;
    if (reference == LUA_REFNIL) return 0;
    lua_rawgeti(state, LUA_REGISTRYINDEX, reference);
    luaL_unref(state, LUA_REGISTRYINDEX, reference);
    if (lua_isnil(state, -1)) return 0;
    return 1;
}

int get_event(lua_State* state) { return pop_event(state, true); }
int get_event_params(lua_State* state) { return pop_event(state, false); }

int get_event_reset(lua_State* state) {
    Instance& instance = instance_of(state);
    for (ThreadSlot& slot : instance.slots) {
        for (::std::deque<int>* queue : {&slot.callbacks, &slot.parameters}) {
            for (const int reference : *queue) luaL_unref(state, LUA_REGISTRYINDEX, reference);
            instance.queued_events -= static_cast<::std::uint32_t>(queue->size());
            queue->clear();
        }
    }
    return 0;
}

int register_event(lua_State* state) {
    Instance& instance = instance_of(state);
    if (lua_type(state, 1) != LUA_TSTRING || !lua_isfunction(state, 2)) {
        return luaL_error(state, "Register_Event expects event name and function");
    }
    if (instance.registrations >= instance.shared->config.quotas.registrations) {
        instance.quota_kind = "registrations";
        instance.sandbox->raise_fault(state, sf::SandboxFault::logical_quota);
    }
    lua_pushvalue(state, 2);
    const int reference = luaL_ref(state, LUA_REGISTRYINDEX);
    const ::std::string name(lua_tostring(state, 1), lua_strlen(state, 1));
    instance.handlers[name].push_back(Handler{instance.next_handler_id++, reference});
    ++instance.registrations;
    ++instance.mutation_generation;
    return 0;
}

int cancel_event(lua_State* state) {
    Instance& instance = instance_of(state);
    if (lua_type(state, 1) != LUA_TSTRING || !lua_isfunction(state, 2)) return 0;
    const auto found = instance.handlers.find(::std::string_view(lua_tostring(state, 1), lua_strlen(state, 1)));
    if (found == instance.handlers.end()) return 0;
    bool changed = false;
    auto& handlers = found->second;
    for (auto iterator = handlers.begin(); iterator != handlers.end();) {
        lua_rawgeti(state, LUA_REGISTRYINDEX, iterator->function_reference);
        const bool equal = lua_rawequal(state, -1, 2) != 0;
        lua_pop(state, 1);
        if (equal) {
            luaL_unref(state, LUA_REGISTRYINDEX, iterator->function_reference);
            iterator = handlers.erase(iterator);
            --instance.registrations;
            changed = true;
        } else {
            ++iterator;
        }
    }
    if (changed) ++instance.mutation_generation;
    return 0;
}

// ---- Thread values ----

// L-28: the read behind ThreadValue(key) and ThreadValue.Get(key).
int thread_value_body(lua_State* state, Instance& instance) {
    if (lua_gettop(state) != 1 || lua_type(state, 1) != LUA_TSTRING) {
        add_diagnostic(instance, codes::invalid_request, "ThreadValue expects one string");
        return 0;
    }
    ThreadSlot* slot = current_slot(instance);
    if (slot == nullptr || slot->values_reference == LUA_NOREF) return 0;
    lua_rawgeti(state, LUA_REGISTRYINDEX, slot->values_reference);
    lua_pushvalue(state, 1);
    lua_rawget(state, -2);
    return lua_isnil(state, -1) ? 0 : 1;
}

int thread_value(lua_State* state) { return thread_value_body(state, instance_of(state)); }

int thread_value_set_body(lua_State* state, Instance& instance) {
    if (lua_gettop(state) != 2 || lua_type(state, 1) != LUA_TSTRING) {
        add_diagnostic(instance, codes::invalid_request, "ThreadValue.Set expects a string and a value");
        return 0;
    }
    ThreadSlot* slot = current_slot(instance);
    if (slot == nullptr) return 0;
    if (slot->values_reference == LUA_NOREF) {
        lua_newtable(state);
        slot->values_reference = luaL_ref(state, LUA_REGISTRYINDEX);
    }
    lua_rawgeti(state, LUA_REGISTRYINDEX, slot->values_reference);
    lua_pushvalue(state, 1);
    lua_pushvalue(state, 2);
    lua_rawset(state, -3);
    return 0;
}

int thread_value_set(lua_State* state) { return thread_value_set_body(state, instance_of(state)); }

int thread_value_reset(lua_State* state) {
    Instance& instance = instance_of(state);
    for (ThreadSlot& slot : instance.slots) {
        if (slot.values_reference != LUA_NOREF) luaL_unref(state, LUA_REGISTRYINDEX, slot.values_reference);
        slot.values_reference = LUA_NOREF;
    }
    return 0;
}

// ---- print (policy v4) ----

// print(...): the arguments' text goes to the script log (ServiceReport::log) and nowhere else. It never calls
// `tostring' (that would assign object identities), never creates a Lua value (so it moves neither the logical memory
// account nor any saved state), and never faults: past the per-service cap or the flood guard the line is dropped.
// References print as their type name. The text costs one budget unit per byte, and a call is staged with the
// service, so a rolled-back call drops its output.
constexpr ::std::size_t max_print_line = 512;
constexpr ::std::size_t max_print_sites = 256;

void append_print_text(::std::string& line, ::std::uint64_t& bytes, const char* text, ::std::size_t length) {
    bytes += length;
    if (line.size() < max_print_line) line.append(text, ::std::min(length, max_print_line - line.size()));
}

void log_print(Instance& instance, ::std::string line) {
    if (instance.staging.log.size() >= instance.shared->config.quotas.staged_diagnostics) return;
    ::std::string key = line;
    const bool overflow = instance.print_sites.size() >= max_print_sites && !instance.print_sites.contains(key);
    if (overflow) key = "\x01overflow"; // a control-character prefix: no printed line can take this key
    const auto count = ++instance.print_sites[key];
    if (count > 3 && (count & (count - 1)) != 0) return;
    // The overflow bucket counts distinct lines together, so its count says nothing about this line.
    if (count > 1 && !overflow) line += " (occurrence " + ::std::to_string(count) + ")";
    instance.staging.log.push_back(
        ScriptDiagnostic{::std::string(codes::script_log), ::std::move(line), instance.tick, instance.id, instance.current_thread});
}

// Builds the line; no Lua call that can raise runs while its objects are alive.
void print_body(Instance& instance, lua_State* state) {
    const int count = lua_gettop(state);
    ::std::string line;
    ::std::uint64_t bytes = 1;
    for (int index = 1; index <= count; ++index) {
        if (index > 1) append_print_text(line, bytes, "\t", 1);
        switch (lua_type(state, index)) {
        case LUA_TNIL:
            append_print_text(line, bytes, "nil", 3);
            break;
        case LUA_TBOOLEAN:
            if (lua_toboolean(state, index) != 0) append_print_text(line, bytes, "true", 4);
            else append_print_text(line, bytes, "false", 5);
            break;
        case LUA_TNUMBER: {
            const ::std::string number = numeric::decimal::format_lua_number(lua_tonumber(state, index).repr);
            append_print_text(line, bytes, number.data(), number.size());
            break;
        }
        case LUA_TSTRING:
            append_print_text(line, bytes, lua_tostring(state, index), lua_strlen(state, index));
            break;
        default: {
            const char* type = lua_typename(state, lua_type(state, index));
            append_print_text(line, bytes, type, ::std::char_traits<char>::length(type));
            break;
        }
        }
    }
    if (bytes - 1 > line.size()) line += "...";
    instance.sandbox->charge_host_work(bytes);
    log_print(instance, ::std::move(line));
}

int print_to_log(lua_State* state) {
    Instance& instance = instance_of(state);
    print_body(instance, state);
    // Only the budget can fault here: raised once the line's objects are gone.
    return finish(state, instance, 0);
}

// ---- Time ----

int get_current_time(lua_State* state) {
    Instance& instance = instance_of(state);
    lua_pushnumber(state, time_at_tick(instance.time_tick, instance.shared->config.tick_duration));
    return 1;
}

int get_current_frame(lua_State* state) {
    Instance& instance = instance_of(state);
    lua_pushnumber(state, lua_Number(instance.time_tick));
    return 1;
}

// GA-03: the galactic mode's frame count times the logical frame length. A GC scheduler's time_tick is that frame, so
// the answer is GetCurrentTime(); a scheduler with no galactic mode (a skirmish) faults.
int get_galactic_time(lua_State* state) {
    Instance& instance = instance_of(state);
    const auto& config = instance.shared->config;
    if (!config.galactic_clock && !config.query_clock) {
        return luaL_error(state, "GetCurrentTime.Galactic_Time needs a galactic mode");
    }
    return get_current_time(state);
}

// ---- Modules (L-03, L-03a) ----

// The chunk name of the module whose code calls the running binding (the first Lua frame above it); empty when there is none.
::std::string_view calling_chunk(lua_State* state, lua_Debug& frame) {
    for (int level = 1; level < 64 && lua_getstack(state, level, &frame) != 0; ++level) {
        if (lua_getinfo(state, "S", &frame) != 0 && frame.source != nullptr && frame.source[0] == '@') return frame.source;
    }
    return {};
}

// Finds the first manifest module for the request; fills the chunk name.
const ScriptText* find_module(const Instance& instance, ::std::string_view request, ::std::string_view caller, char* chunk_name,
    ::std::size_t capacity) {
    ::std::vector<::std::string> patterns{"./?.lua", "./?.lc"};
    for (const ::std::string& directory : instance.shared->config.script_directories) {
        patterns.push_back(directory + "?.lua");
        patterns.push_back(directory + "?.lc");
    }
    for (const ::std::string& pattern : patterns) {
        ::std::string candidate;
        for (const char character : pattern) {
            if (character == '?') {
                candidate.append(request);
            } else {
                candidate.push_back(character);
            }
        }
        const bool climbs = candidate.find("..") != ::std::string::npos;
        if (climbs) {
            auto folded = ModuleManifest::fold_parent_steps(candidate);
            if (!folded) continue;
            candidate = ::std::move(*folded);
        }
        const ScriptText* script = instance.shared->manifest.find(candidate);
        if (script == nullptr) continue;
        const ::std::string name = "@" + *ModuleManifest::normalise(candidate);
        // A ".." name that folds back onto the requiring module would load it again under a second _LOADED key, without end.
        if (climbs && name == caller) continue;
        const ::std::size_t length = ::std::min(name.size(), capacity - 1);
        name.copy(chunk_name, length);
        chunk_name[length] = '\0';
        return script;
    }
    return nullptr;
}

int require_module(lua_State* state) {
    Instance& instance = instance_of(state);
    luaL_checktype(state, 1, LUA_TSTRING);
    lua_settop(state, 1);
    lua_pushliteral(state, "_LOADED");
    lua_rawget(state, LUA_GLOBALSINDEX);
    if (!lua_istable(state, 2)) return luaL_error(state, "`_LOADED' is not a table");
    lua_pushvalue(state, 1);
    lua_rawget(state, 2);
    if (lua_toboolean(state, -1)) return 1;
    lua_pop(state, 1);
    char chunk_name[512];
    lua_Debug frame{};
    const ScriptText* script = find_module(instance, ::std::string_view(lua_tostring(state, 1), lua_strlen(state, 1)),
        calling_chunk(state, frame), chunk_name, sizeof(chunk_name));
    if (script == nullptr) {
        return luaL_error(state, "EAWR-SCRIPT-0207: module `%s' is not in the session manifest", lua_tostring(state, 1));
    }
    const int status = instance.sandbox->load_script(*script, chunk_name);
    if (status == LUA_ERRSYNTAX && instance.tracking_initial_syntax && !script->compiled()) {
        const char* message = lua_tostring(instance.sandbox->state(), -1);
        if (message) instance.initial_syntax_message = message;
    }
    // Compilation records prototypes on the sandbox's main stack. A lazy
    // require may run inside a coroutine: transfer its chunk (or error) before
    // using the caller's stack, which currently ends with the module cache.
    lua_State* main = instance.sandbox->state();
    if (state != main) lua_xmove(main, state, 1);
    if (status != 0) return lua_error(state);
    // _REQUIREDNAME holds the module name while it runs (L-03a), as upstream.
    lua_pushliteral(state, "_REQUIREDNAME");
    lua_gettable(state, LUA_GLOBALSINDEX);
    lua_insert(state, -2);
    lua_pushliteral(state, "_REQUIREDNAME");
    lua_pushvalue(state, 1);
    lua_settable(state, LUA_GLOBALSINDEX);
    lua_call(state, 0, 1);
    lua_pushliteral(state, "_REQUIREDNAME");
    lua_pushvalue(state, -3);
    lua_settable(state, LUA_GLOBALSINDEX);
    lua_remove(state, -2);
    if (lua_isnil(state, -1)) {
        lua_pop(state, 1);
        lua_pushboolean(state, 1);
    }
    lua_pushvalue(state, 1);
    lua_pushvalue(state, -2);
    lua_rawset(state, 2);
    return 1;
}

// ---- Installation ----

struct Member {
    ::std::string name;
    lua_CFunction function{};
    int generic{-1};
};

struct ObjectSpec {
    ::std::string name;
    lua_CFunction call{};   // receives the object first
    int generic_call{-1};
    ::std::vector<Member> members;
};

void push_member_function(lua_State* state, lua_CFunction function, int generic, bool drop_self) {
    if (generic >= 0) {
        lua_pushnumber(state, lua_Number(generic));
        lua_pushcclosure(state, drop_self ? generic_call_object : generic_call, 1);
    } else {
        lua_pushcfunction(state, function);
    }
}

void install_object(Instance& instance, lua_State* state, const ObjectSpec& spec) {
    lua_pushlstring(state, spec.name.data(), spec.name.size());
    if (spec.members.empty()) {
        push_member_function(state, spec.call, spec.generic_call, false);
        lua_rawset(state, LUA_GLOBALSINDEX);
        return;
    }
    static_cast<void>(lua_newuserdata(state, 0));
    lua_newtable(state); // metatable
    lua_pushliteral(state, "__call");
    if (spec.call != nullptr || spec.generic_call >= 0) {
        push_member_function(state, spec.call, spec.generic_call, true);
    } else {
        lua_pushlstring(state, spec.name.data(), spec.name.size());
        lua_pushcclosure(state, object_not_callable, 1);
    }
    lua_rawset(state, -3);
    lua_pushliteral(state, "__metatable");
    lua_pushstring(state, binding_metatable_guard);
    lua_rawset(state, -3);
    lua_pushliteral(state, "__index");
    lua_newtable(state);
    for (const Member& member : spec.members) {
        lua_pushlstring(state, member.name.data(), member.name.size());
        push_member_function(state, member.function, member.generic, false);
        lua_rawset(state, -3);
    }
    instance.sandbox->freeze_table(-1);
    if (instance.shared->config.missing_call_sink) {
        lua_pushlstring(state, spec.name.data(), spec.name.size());
        lua_pushcclosure(state, audit_object_index, 2);
    }
    lua_rawset(state, -3);
    instance.sandbox->freeze_table(-1);
    lua_setmetatable(state, -2);
    lua_rawset(state, LUA_GLOBALSINDEX);
}

int thread_value_call(lua_State* state) {
    lua_remove(state, 1); // the ThreadValue object
    return thread_value(state);
}

int get_event_call(lua_State* state) {
    lua_remove(state, 1);
    return get_event(state);
}

int get_current_time_call(lua_State* state) {
    lua_remove(state, 1);
    return get_current_time(state);
}

::std::vector<ObjectSpec> infrastructure_objects() {
    return {
        ObjectSpec{"Create_Thread", create_thread, -1, {{"Kill", kill_thread}, {"Kill_All", kill_all_threads}, {"Is_Thread_Active", is_thread_active}}},
        // L-50: the global Thread is a second name for the Create_Thread object, with Create and Get_Current_ID.
        ObjectSpec{"Thread", nullptr, -1, {{"Create", create_thread_arguments}, {"Kill", thread_kill},
            {"Kill_All", thread_kill_all}, {"Get_Current_ID", thread_get_current_id}}},
        ObjectSpec{"GetThreadID", get_thread_id, -1, {}},
        ObjectSpec{"GetEvent", get_event_call, -1, {{"Params", get_event_params}, {"Reset", get_event_reset}}},
        ObjectSpec{"ThreadValue", thread_value_call, -1, {{"Get", thread_value}, {"Set", thread_value_set}, {"Reset", thread_value_reset}}},
        ObjectSpec{"_ScriptExit", script_exit, -1, {}},
        ObjectSpec{"GetCurrentTime", get_current_time_call, -1, {{"Frame", get_current_frame}, {"Galactic_Time", get_galactic_time}}},
        ObjectSpec{"Register_Event", register_event, -1, {}},
        ObjectSpec{"Cancel_Event", cancel_event, -1, {}},
        ObjectSpec{"require", require_module, -1, {}},
        ObjectSpec{"print", print_to_log, -1, {}},
    };
}

} // namespace

bool is_infrastructure_name(::std::string_view name) {
    const ::std::string_view base = name.substr(0, name.find('.'));
    for (const ObjectSpec& spec : infrastructure_objects()) {
        if (spec.name == base) return true;
    }
    return false;
}

bool can_extend_infrastructure(::std::string_view name) {
    const auto dot = name.find('.');
    if (dot == ::std::string_view::npos) return false;
    for (const ObjectSpec& spec : infrastructure_objects()) {
        if (spec.name != name.substr(0, dot)) continue;
        return ::std::none_of(spec.members.begin(), spec.members.end(), [&](const Member& member) {
            return member.name == name.substr(dot + 1);
        });
    }
    return false;
}

::std::vector<sf::CFunctionEntry> host_functions() {
    using sf::UpvalueShape;
    return {
        {"host.Create_Thread", create_thread, UpvalueShape::none},
        {"host.Create_Thread.Kill", kill_thread, UpvalueShape::none},
        {"host.Create_Thread.Kill_All", kill_all_threads, UpvalueShape::none},
        {"host.Create_Thread.Is_Thread_Active", is_thread_active, UpvalueShape::none},
        {"host.Thread.Create", create_thread_arguments, UpvalueShape::none},
        {"host.Thread.Kill", thread_kill, UpvalueShape::none},
        {"host.Thread.Kill_All", thread_kill_all, UpvalueShape::none},
        {"host.Thread.Get_Current_ID", thread_get_current_id, UpvalueShape::none},
        {"host.GetThreadID", get_thread_id, UpvalueShape::none},
        {"host.GetEvent", get_event_call, UpvalueShape::none},
        {"host.GetEvent.Params", get_event_params, UpvalueShape::none},
        {"host.GetEvent.Reset", get_event_reset, UpvalueShape::none},
        {"host.ThreadValue", thread_value_call, UpvalueShape::none},
        {"host.ThreadValue.Get", thread_value, UpvalueShape::none},
        {"host.ThreadValue.Set", thread_value_set, UpvalueShape::none},
        {"host.ThreadValue.Reset", thread_value_reset, UpvalueShape::none},
        {"host._ScriptExit", script_exit, UpvalueShape::none},
        {"host.GetCurrentTime", get_current_time_call, UpvalueShape::none},
        {"host.GetCurrentTime.Frame", get_current_frame, UpvalueShape::none},
        {"host.GetCurrentTime.Galactic_Time", get_galactic_time, UpvalueShape::none},
        {"host.Register_Event", register_event, UpvalueShape::none},
        {"host.Cancel_Event", cancel_event, UpvalueShape::none},
        {"host.require", require_module, UpvalueShape::none},
        {"host.print", print_to_log, UpvalueShape::none},
        {"host.binding", generic_call, UpvalueShape::binding_index},
        {"host.binding_object", generic_call_object, UpvalueShape::binding_index},
        {"host.object_not_callable", object_not_callable, UpvalueShape::name},
        {"host.handle_index", handle_index, UpvalueShape::none},
        {"host.bound_method", bound_method, UpvalueShape::bound_method},
    };
}

Instance* current_instance() noexcept { return running_instance; }

InstanceScope::InstanceScope(Instance& instance) noexcept
    : previous_(running_instance), sandbox_scope_(*instance.sandbox) {
    running_instance = &instance;
}

InstanceScope::~InstanceScope() { running_instance = previous_; }

void install_bindings(Instance& instance) {
    lua_State* state = instance.sandbox->state();
    ::std::vector<ObjectSpec> objects = infrastructure_objects();
    const auto& bindings = instance.shared->bindings;
    ::std::map<::std::string, ObjectSpec> generic;
    for (::std::size_t index = 0; index < bindings.size(); ++index) {
        const ::std::string& name = bindings[index].name;
        if (!name.empty() && name.front() == method_binding_prefix) continue;
        const auto dot = name.find('.');
        ObjectSpec& spec = generic[name.substr(0, dot)];
        spec.name = name.substr(0, dot);
        if (dot == ::std::string::npos) {
            spec.generic_call = static_cast<int>(index);
        } else {
            spec.members.push_back(Member{name.substr(dot + 1), nullptr, static_cast<int>(index)});
        }
    }
    // GC-only registered extensions retain the protected object's call and
    // existing members. Registration rejects replacing any built-in member.
    if (instance.shared->config.galactic_clock) {
        for (ObjectSpec& spec : objects) {
            const auto found = generic.find(spec.name);
            if (found == generic.end()) continue;
            spec.members.insert(spec.members.end(), found->second.members.begin(), found->second.members.end());
            generic.erase(found);
        }
    }
    for (const ObjectSpec& spec : objects) install_object(instance, state, spec);
    for (const auto& [name, spec] : generic) install_object(instance, state, spec);
    if (!instance.shared->methods.empty() || instance.shared->config.missing_call_sink)
        instance.sandbox->set_handle_index(handle_index);
    if (instance.shared->config.missing_call_sink) {
        lua_newtable(state);
        lua_pushliteral(state, "__index");
        lua_pushcfunction(state, audit_missing_index);
        lua_rawset(state, -3);
        instance.sandbox->freeze_table(-1);
        lua_setmetatable(state, LUA_GLOBALSINDEX);
    }
    lua_settop(state, 0);
}

void push_value(lua_State* state, const Value& value) {
    ::std::visit(
        [&](const auto& data) {
            using T = ::std::decay_t<decltype(data)>;
            if constexpr (::std::is_same_v<T, ::std::monostate>) {
                lua_pushnil(state);
            } else if constexpr (::std::is_same_v<T, bool>) {
                lua_pushboolean(state, data ? 1 : 0);
            } else if constexpr (::std::is_same_v<T, numeric::LuaNumber>) {
                lua_pushnumber(state, data);
            } else if constexpr (::std::is_same_v<T, ::std::string>) {
                lua_pushlstring(state, data.data(), data.size());
            } else if constexpr (::std::is_same_v<T, Handle>) {
                const auto& canonical = running_instance->shared->canonical_handle;
                const Handle handle = canonical ? canonical(data) : data;
                running_instance->sandbox->push_handle(state, sf::HostHandle{handle.kind, handle.id, handle.aux});
            } else {
                lua_newtable(state);
                for (::std::size_t index = 0; index < data.size(); ++index) {
                    push_value(state, data[index]);
                    lua_rawseti(state, -2, static_cast<int>(index + 1));
                }
            }
        },
        value.data
    );
}

void add_diagnostic(Instance& instance, ::std::string_view code, ::std::string message) {
    instance.staging.diagnostics.push_back(
        ScriptDiagnostic{::std::string(code), ::std::move(message), instance.tick, instance.id, instance.current_thread});
    if (instance.outcome == InstanceOutcome::faulted && !instance.fault_diagnostic)
        instance.fault_diagnostic = instance.staging.diagnostics.size() - 1;
}

void add_lua_error(Instance& instance, ::std::string_view code, ::std::string message, const sf::ScriptPlace* place) {
    // Owner policy: only an uncaught Lua failure retires the GC provider.
    // BindingContext::report can diagnose a sourced fallback and continue.
    // Story and object scripts do not retire: the failing thread or call has ended and rolled back.
    const auto& config = instance.shared->config;
    const bool keeps_instance = config.galactic_clock && !config.retire_on_lua_error;
    if (config.galactic_clock && config.retire_on_lua_error) instance.outcome = InstanceOutcome::faulted;
    if (instance.current_thread >= 0) instance.thread_failed = true;
    if (keeps_instance) {
        // Flood guard: a failing call that repeats (an event or timer every tick) reports its first three occurrences,
        // then each power-of-two occurrence with its count, instead of one diagnostic per call.
        constexpr ::std::size_t max_sites = 256;
        auto key = ::std::string(code) + '\n' + message;
        if (instance.failure_sites.size() >= max_sites && !instance.failure_sites.contains(key)) key = "other";
        const auto count = ++instance.failure_sites[key];
        if (count > 3 && (count & (count - 1)) != 0) return;
        if (count > 1) message += " (occurrence " + ::std::to_string(count) + ")";
    }
    add_diagnostic(instance, code, ::std::move(message));
    if (place == nullptr) return;
    ScriptDiagnostic& diagnostic = instance.staging.diagnostics.back();
    diagnostic.script = place->script;
    diagnostic.line = place->line;
    diagnostic.traceback = place->traceback;
}

SerialCompletion complete_serial_call(Instance& instance, const SerialContinuation& call, lua_State* thread) {
    SerialCompletion out;
    const BindingEntry& entry = instance.shared->bindings[call.binding];
    // The ordinary wrapper's begin_host_call/end_host_call: a memory fault is recorded, never raised (this runs outside any
    // protected call, where a raise would reach the panic function).
    struct HostCall {
        sf::Sandbox& sandbox;
        explicit HostCall(sf::Sandbox& value) noexcept : sandbox(value) { sandbox.begin_host_call(); }
        ~HostCall() { sandbox.end_host_call(); }
        HostCall(const HostCall&) = delete;
        HostCall& operator=(const HostCall&) = delete;
    } host_call(*instance.sandbox);
    InstanceContext context(instance, thread, false, false);
    const Mark mark = instance.mark();
    auto results = entry.binding(context, call.arguments);
    bool failed = false;
    if (!context.quota_exhausted) {
        if (results) {
            instance.sandbox->charge_host_work(list_units(results.value()));
        } else {
            failed = true;
            if (results.error().code == fatal_binding_failure) instance.outcome = InstanceOutcome::faulted;
            if (instance.shared->config.preserve_output_on_lua_error) instance.rollback(mark);
            out.text = results.error().code + ": " + entry.name + ": " + results.error().message + call.call_site;
        }
    }
    // finish()'s precedence: the logical quota replaces whatever fault was recorded, then any recorded fault, then the error.
    if (context.quota_exhausted) {
        instance.sandbox->record_fault(thread, sf::SandboxFault::logical_quota);
        out.status = SerialStatus::instance_fault;
        return out;
    }
    if (instance.sandbox->fault() != sf::SandboxFault::none) {
        instance.sandbox->record_fault(thread, instance.sandbox->fault());
        out.status = SerialStatus::instance_fault;
        return out;
    }
    if (failed) {
        out.status = SerialStatus::thread_error;
        return out;
    }
    lua_settop(thread, 0);
    for (const Value& value : results.value()) push_value(thread, value);
    out.pushed = static_cast<int>(results.value().size());
    if (instance.sandbox->fault() != sf::SandboxFault::none) {
        instance.sandbox->record_fault(thread, instance.sandbox->fault());
        out.status = SerialStatus::instance_fault;
    }
    return out;
}

void end_slot(Instance& instance, ::std::size_t index) {
    lua_State* state = instance.sandbox->state();
    ThreadSlot& slot = instance.slots[index];
    slot.live = false;
    slot.thread = nullptr;
    for (int* reference : {&slot.thread_reference, &slot.function_reference, &slot.parameter_reference, &slot.values_reference}) {
        if (*reference != LUA_NOREF && *reference != LUA_REFNIL) luaL_unref(state, LUA_REGISTRYINDEX, *reference);
        *reference = LUA_NOREF;
    }
    for (::std::deque<int>* queue : {&slot.callbacks, &slot.parameters}) {
        for (const int reference : *queue) luaL_unref(state, LUA_REGISTRYINDEX, reference);
        instance.queued_events -= static_cast<::std::uint32_t>(queue->size());
        queue->clear();
    }
}

} // namespace eawr::script::authoritative::detail

namespace eawr::script::authoritative {
namespace {
core::Diagnostic global_value_error(::std::string message) {
    core::Diagnostic out; out.code = ::std::string(codes::invalid_request); out.message = ::std::move(message); return out;
}
}
core::Result<void> register_shared_global_values(ScriptScheduler& scripts, GlobalValueReader reader, GlobalValueInstanceReader scoped_reader) {
    if (auto added = scripts.register_binding("GlobalValue.Get", [reader = ::std::move(reader), scoped_reader = ::std::move(scoped_reader)](
            BindingContext& context, const ValueList& args) {
        const auto* key = args.empty() ? nullptr : ::std::get_if<::std::string>(&args[0].data);
        // The instance's own staged write wins over the committed registry (#7188: the stock attack-continuation check
        // sets its baseline and reads it back in one call).
        if (key) if (const auto own = context.staged_global_value(*key))
            return core::Result<ValueList>::success(*own ? ValueList{**own} : ValueList{});
        ::std::optional<Value> found;
        if (key) {
            if (scoped_reader) found = scoped_reader(context.instance(), *key);
            else if (reader) found = reader(*key);
        }
        return core::Result<ValueList>::success(found ? ValueList{*found} : ValueList{});
    }); !added) return added;
    return scripts.register_binding("GlobalValue.Set", [](BindingContext& context, const ValueList& args) {
        if (args.size() != 2 || !::std::holds_alternative<::std::string>(args[0].data))
            return core::Result<ValueList>::failure(global_value_error("GlobalValue.Set expects a name and a value"));
        if (::std::holds_alternative<Handle>(args[1].data))
            return core::Result<ValueList>::failure(global_value_error("GlobalValue.Set rejects engine objects (L-55)"));
        if (detail::holds_engine_object(args[1])) {
            context.report(codes::unsupported_api,
                "GlobalValue.Set: a table holding engine objects is unsupported; registry unchanged (L-55)");
            context.issue_command(::std::string(global_value_command), {args[0]});
        } else context.issue_command(::std::string(global_value_command), args);
        return core::Result<ValueList>::success({});
    });
}

// SC-01: StringCompare(a, b) is true when both of the first two arguments are strings that match ignoring ASCII case
// (a C-locale case-insensitive compare); fewer than two arguments, or a non-string among the first two, answer false and
// never raise. Extra arguments are ignored. The answer is always a boolean.
core::Result<void> register_string_compare(ScriptScheduler& scripts) {
    return scripts.register_binding("StringCompare", [](BindingContext&, const ValueList& args) {
        bool equal = false;
        if (args.size() >= 2) {
            const auto* left = ::std::get_if<::std::string>(&args[0].data);
            const auto* right = ::std::get_if<::std::string>(&args[1].data);
            if (left != nullptr && right != nullptr && left->size() == right->size()) {
                equal = true;
                for (::std::size_t index = 0; index < left->size() && equal; ++index) {
                    const auto fold = [](const char character) {
                        return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
                    };
                    equal = fold((*left)[index]) == fold((*right)[index]);
                }
            }
        }
        return core::Result<ValueList>::success({Value{equal}});
    });
}

// GOL-20: `ScriptError` sends its message through `_ScriptMessage`, then concatenates what `DumpCallStack()` answers, so that
// call answers a string (empty here: the original's text is not captured). Instances of one scheduler may run on several
// workers, so the store is locked; each instance only ever reads its own row.
ScriptErrorSinks script_error_sinks(::std::function<void(::std::string)> reported) {
    struct Held { ::std::mutex lock; ::std::map<::std::uint64_t, ::std::string> last; };
    const auto held = ::std::make_shared<Held>();
    ScriptErrorSinks sinks;
    sinks.script_message = [held](BindingContext& context, const ValueList& arguments) {
        if (const auto* text = arguments.empty() ? nullptr : ::std::get_if<::std::string>(&arguments.front().data)) {
            const ::std::scoped_lock lock(held->lock);
            held->last[context.instance()] = text->substr(0, 400);
        }
        return core::Result<ValueList>::success({});
    };
    sinks.dump_call_stack = [held, reported = ::std::move(reported)](BindingContext& context, const ValueList&) {
        ::std::string message;
        {
            const ::std::scoped_lock lock(held->lock);
            if (const auto found = held->last.find(context.instance()); found != held->last.end()) {
                message = ::std::move(found->second);
                held->last.erase(found);
            }
        }
        if (!message.empty()) {
            message.insert(0, "ScriptError: ");
            if (reported) reported(::std::move(message));
            else context.report(codes::script_error, ::std::move(message));
        }
        return core::Result<ValueList>::success({Value::text("")});
    };
    return sinks;
}

} // namespace eawr::script::authoritative
