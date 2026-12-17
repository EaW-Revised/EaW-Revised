// Save, load and state hash of the authoritative script scheduler (#248); the
// format and its rules are in docs/lua-persistence.md. Everything here runs
// at the tick barrier; independent sandbox graphs can be encoded by workers.

#include "scheduler_internal.hpp"
#include "eawr/core/gc_profile.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/core/sync_digest.hpp"
#include "eawr/script/numeric/backend.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <limits>
#include <memory>
#include <new>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::script::authoritative {
namespace detail {
namespace {

using persist::ByteReader;
using persist::ByteWriter;

// Smallest encodings, used to bound counts by the remaining input.
constexpr std::size_t min_event_bytes = 54;
constexpr std::size_t min_instance_bytes = 90;

enum ValueTag : std::uint8_t {
    value_nil = 0,
    value_false = 1,
    value_true = 2,
    value_number = 3,
    value_string = 4,
    value_handle = 5,
    value_list = 6,
};

core::Result<void> reject(std::string message) {
    return core::Result<void>::failure(make_error(codes::load_rejected, std::move(message)));
}

const sf::CFunctionTable* function_table(std::string& error) {
    struct Built {
        sf::CFunctionTable table;
        std::string error;
        bool ok{};
    };
    static const Built built = [] {
        Built result;
        result.ok = sf::CFunctionTable::create(host_functions(), result.table, result.error);
        return result;
    }();
    if (!built.ok) error = built.error;
    return built.ok ? &built.table : nullptr;
}

// ---- Session identity ----

void write_identity(ByteWriter& out, const SessionConfig& config, const std::optional<ManagedHandlePolicy>& policy) {
    out.text(config.query_clock ? query_save_format_identity
        : config.galactic_clock ? galactic_save_format_identity : save_format_identity);
    out.text(sandbox_policy_identity);
    out.text(rng_identity);
    out.text(numeric::numeric_abi().name);
    out.u32(numeric::numeric_abi().version);
    if (policy) {
        out.text("managed-handles-wga-471"); out.u32(policy->kind); out.u64(policy->interval);
        out.text(policy->inventory_query); out.text(policy->release_action);
    }
}

void write_config(ByteWriter& out, const SessionConfig& config) {
    out.u64(config.seed);
    out.u32(config.tick_duration.numerator);
    out.u32(config.tick_duration.denominator);
    out.i64(config.quotas.instructions_per_service);
    out.u64(config.quotas.identities);
    out.u32(config.quotas.thread_slots);
    out.u32(config.quotas.queued_events);
    out.u32(config.quotas.pending_timers);
    out.u32(config.quotas.registrations);
    out.u64(config.quotas.memory_bytes);
    out.u32(static_cast<std::uint32_t>(config.script_directories.size()));
    for (const std::string& directory : config.script_directories) out.text(directory);
}

void write_bindings(ByteWriter& out, const std::vector<BindingEntry>& bindings) {
    out.u32(static_cast<std::uint32_t>(bindings.size()));
    for (const BindingEntry& binding : bindings) out.text(binding.name);
}

// ---- Host values and events ----

// A list nested deeper than max_value_list_depth fails the writer: the reader
// would reject it.
void write_value(ByteWriter& out, const Value& value, int depth = 0) {
    std::visit(
        [&](const auto& data) {
            using T = std::decay_t<decltype(data)>;
            if constexpr (std::is_same_v<T, std::monostate>) {
                out.u8(value_nil);
            } else if constexpr (std::is_same_v<T, bool>) {
                out.u8(data ? value_true : value_false);
            } else if constexpr (std::is_same_v<T, numeric::LuaNumber>) {
                out.u8(value_number);
                out.u64(data.repr);
            } else if constexpr (std::is_same_v<T, std::string>) {
                out.u8(value_string);
                out.text(data);
            } else if constexpr (std::is_same_v<T, Handle>) {
                out.u8(value_handle);
                out.u32(data.kind);
                out.u64(data.id);
                out.u32(data.aux);
            } else {
                if (depth >= max_value_list_depth) {
                    out.fail();
                    return;
                }
                out.u8(value_list);
                out.u32(static_cast<std::uint32_t>(data.size()));
                for (const Value& item : data) write_value(out, item, depth + 1);
            }
        },
        value.data
    );
}

bool read_value(ByteReader& in, Value& value, int depth) {
    const std::uint8_t tag = in.u8();
    switch (tag) {
    case value_nil:
        value.data = std::monostate{};
        break;
    case value_false:
    case value_true:
        value.data = tag == value_true;
        break;
    case value_number:
        value.data = numeric::LuaNumber::from_repr(in.u64());
        break;
    case value_string:
        value.data = in.text();
        break;
    case value_handle: {
        Handle handle;
        handle.kind = in.u32();
        handle.id = in.u64();
        handle.aux = in.u32();
        value.data = handle;
        break;
    }
    case value_list: {
        if (depth >= max_value_list_depth) return false;
        std::vector<Value> items;
        const std::uint32_t count = in.count(1);
        for (std::uint32_t index = 0; index < count; ++index) {
            Value* item = in.append(items);
            if (item == nullptr || !read_value(in, *item, depth + 1)) return false;
        }
        value.data = std::move(items);
        break;
    }
    default:
        return false;
    }
    return in.ok();
}

void write_values(ByteWriter& out, const ValueList& values) {
    out.u32(static_cast<std::uint32_t>(values.size()));
    for (const Value& value : values) write_value(out, value);
}

bool read_values(ByteReader& in, ValueList& values) {
    const std::uint32_t count = in.count(1);
    for (std::uint32_t index = 0; index < count; ++index) {
        Value* value = in.append(values);
        if (value == nullptr || !read_value(in, *value, 0)) return false;
    }
    return in.ok();
}

void write_event(ByteWriter& out, const ScriptEvent& event) {
    out.u64(event.key.tick);
    out.u32(event.key.producer);
    out.u64(event.key.entity);
    out.u64(event.key.sequence);
    out.u64(event.target);
    out.u8(static_cast<std::uint8_t>(event.kind));
    out.text(event.name);
    out.i64(event.thread);
    write_values(out, event.arguments);
    out.u8(event.parameter ? 1 : 0);
    if (event.parameter) write_value(out, *event.parameter);
}

bool read_event(ByteReader& in, ScriptEvent& event) {
    event.key.tick = in.u64();
    event.key.producer = in.u32();
    event.key.entity = in.u64();
    event.key.sequence = in.u64();
    event.target = in.u64();
    const std::uint8_t kind = in.u8();
    if (kind > static_cast<std::uint8_t>(ScriptEvent::Kind::start_thread)) return false;
    event.kind = static_cast<ScriptEvent::Kind>(kind);
    event.name = in.text();
    event.thread = in.i64();
    if (!read_values(in, event.arguments)) return false;
    const std::uint8_t has_parameter = in.u8();
    if (has_parameter > 1) return false;
    if (has_parameter == 1) {
        Value parameter;
        if (!read_value(in, parameter, 0)) return false;
        event.parameter = std::move(parameter);
    }
    return in.ok();
}

bool valid_producer(std::uint32_t producer) noexcept {
    return producer == producer_script_post || producer == producer_script_timer || producer >= first_simulation_producer;
}

// ---- Instances ----

void write_instance(ByteWriter& out, const Instance& instance) {
    out.u64(instance.id);
    out.u64(instance.tick);
    out.u64(instance.time_tick);
    out.u64(instance.random.draws());
    out.u64(instance.command_sequence);
    out.u64(instance.post_sequence);
    out.u64(instance.timer_sequence);
    out.u64(instance.next_handler_id);
    out.u64(instance.mutation_generation);
    out.u32(instance.registrations);
    out.u32(instance.queued_events);
    out.u32(instance.pending_timers);
    out.u32(static_cast<std::uint32_t>(instance.slots.size()));
    for (const ThreadSlot& slot : instance.slots) {
        out.u8(slot.live ? 1 : 0);
        out.u8(slot.started ? 1 : 0);
        out.i32(slot.thread_reference);
        out.i32(slot.function_reference);
        out.i32(slot.parameter_reference);
        out.i32(slot.values_reference);
        for (const std::deque<int>* queue : {&slot.callbacks, &slot.parameters}) {
            out.u32(static_cast<std::uint32_t>(queue->size()));
            for (const int reference : *queue) out.i32(reference);
        }
    }
    out.u32(static_cast<std::uint32_t>(instance.handlers.size()));
    for (const auto& [name, handlers] : instance.handlers) {
        out.text(name);
        out.u32(static_cast<std::uint32_t>(handlers.size()));
        for (const Handler& handler : handlers) {
            out.u64(handler.id);
            out.i32(handler.function_reference);
        }
    }
    out.u32(static_cast<std::uint32_t>(instance.proximities.size()));
    for (const auto& [object, list] : instance.proximities) {
        out.u32(object.first);
        out.u64(object.second);
        out.u64(list.generation);
        out.u32(static_cast<std::uint32_t>(list.handlers.size()));
        for (const ProximityHandler& row : list.handlers) {
            out.u64(row.handler.id);
            out.i32(row.handler.function_reference);
            out.u64(row.query.extent.repr);
            for (const auto* filter : {&row.query.player, &row.query.type}) {
                out.u8(filter->has_value() ? 1 : 0);
                if (*filter) { out.u32((*filter)->kind); out.u64((*filter)->id); }
            }
        }
    }
    const Staging& staging = instance.staging;
    out.u32(static_cast<std::uint32_t>(staging.commands.size()));
    for (const ScriptCommand& command : staging.commands) {
        out.u64(command.tick);
        out.u64(command.issuer);
        out.u64(command.sequence);
        out.text(command.verb);
        write_values(out, command.arguments);
    }
    for (const std::vector<ScriptEvent>* events : {&staging.posts, &staging.timers}) {
        out.u32(static_cast<std::uint32_t>(events->size()));
        for (const ScriptEvent& event : *events) write_event(out, event);
    }
    out.u32(static_cast<std::uint32_t>(staging.diagnostics.size()));
    for (const ScriptDiagnostic& diagnostic : staging.diagnostics) {
        out.text(diagnostic.code);
        out.text(diagnostic.message);
        out.u64(diagnostic.tick);
        out.u64(diagnostic.instance);
        out.i64(diagnostic.thread);
    }
}

// A registry reference the host holds: LUA_NOREF, LUA_REFNIL or a live entry.
bool reference_ok(sf::Sandbox& sandbox, int reference, sf::ReferenceKind kind, bool allow_none, bool allow_nil) {
    if (reference == LUA_NOREF) return allow_none;
    if (reference == LUA_REFNIL) return allow_nil;
    return sf::registry_holds(sandbox, reference, kind);
}

class InstanceReader {
public:
    InstanceReader(ByteReader& in, const Shared& shared, const sf::CFunctionTable& functions, std::uint64_t completed_tick,
        std::uint64_t galactic_frame, const ScriptBindingUpgrade* upgrade) noexcept
        : in_(in), shared_(shared), functions_(functions), completed_tick_(completed_tick), galactic_frame_(galactic_frame),
          upgrade_(upgrade) {}

    core::Result<std::unique_ptr<Instance>> read() {
        auto instance = std::make_unique<Instance>();
        instance->shared = &shared_;
        Instance& current = *instance;
        current.id = in_.u64();
        current.tick = in_.u64();
        current.time_tick = in_.u64();
        const std::uint64_t draws = in_.u64();
        current.command_sequence = in_.u64();
        current.post_sequence = in_.u64();
        current.timer_sequence = in_.u64();
        current.next_handler_id = in_.u64();
        current.mutation_generation = in_.u64();
        current.registrations = in_.u32();
        current.queued_events = in_.u32();
        current.pending_timers = in_.u32();
        const std::string prefix = "instance " + std::to_string(current.id) + ": ";
        if (!in_.ok()) return failure("truncated instance");
        if (current.id == 0) return failure("instance ID 0");
        const bool bad_clock = shared_.config.query_clock ? current.time_tick > galactic_frame_
            : shared_.config.galactic_clock
            ? current.time_tick > current.tick || current.time_tick > galactic_frame_
            : current.time_tick + 1 != current.tick;
        if (current.tick < 1 || (current.tick != completed_tick_ && current.tick != completed_tick_ + 1) || bad_clock) {
            return failure(prefix + "instance tick does not match the completed tick");
        }
        current.random = RandomStream(shared_.config.seed, current.tick, current.id, draws);

        // Every count is bounded by its quota and the input before anything is
        // decoded for it; items are appended as they decode.
        const Quotas& quotas = shared_.config.quotas;
        const std::uint32_t slot_count = in_.count(22);
        if (slot_count > quotas.thread_slots) return failure(prefix + "thread slot quota exceeded");
        std::uint64_t queued = 0;
        for (std::uint32_t slot_index = 0; slot_index < slot_count; ++slot_index) {
            ThreadSlot* appended = in_.append(current.slots);
            if (appended == nullptr) return failure(prefix + "truncated instance");
            ThreadSlot& slot = *appended;
            const std::uint8_t live = in_.u8();
            const std::uint8_t started = in_.u8();
            if (live > 1 || started > 1) return failure(prefix + "thread slot flags");
            slot.live = live == 1;
            slot.started = started == 1;
            slot.thread_reference = in_.i32();
            slot.function_reference = in_.i32();
            slot.parameter_reference = in_.i32();
            slot.values_reference = in_.i32();
            for (std::deque<int>* queue : {&slot.callbacks, &slot.parameters}) {
                const std::uint32_t size = in_.count(4);
                if (size > quotas.queued_events - queued) return failure(prefix + "event, registration or timer quota exceeded");
                for (std::uint32_t index = 0; index < size && in_.charge(sizeof(int)); ++index) queue->push_back(in_.i32());
                queued += size;
            }
        }
        const std::uint32_t name_count = in_.count(8);
        std::uint64_t registered = 0;
        std::set<std::uint64_t> handler_ids;
        for (std::uint32_t index = 0; index < name_count && in_.charge(sizeof(std::string) + sizeof(std::vector<Handler>)); ++index) {
            std::string name = in_.text();
            const std::uint32_t count = in_.count(12);
            if (count > quotas.registrations - registered) return failure(prefix + "event, registration or timer quota exceeded");
            std::vector<Handler> handlers;
            for (std::uint32_t handler_index = 0; handler_index < count; ++handler_index) {
                Handler* handler = in_.append(handlers);
                if (handler == nullptr) return failure(prefix + "truncated instance");
                handler->id = in_.u64();
                handler->function_reference = in_.i32();
                if (handler->id == 0 || handler->id >= current.next_handler_id || !handler_ids.insert(handler->id).second) {
                    return failure(prefix + "handler ID");
                }
            }
            registered += count;
            if (!current.handlers.emplace(std::move(name), std::move(handlers)).second) return failure(prefix + "duplicate event name");
        }
        const std::uint32_t proximity_count = in_.count(24);
        for (std::uint32_t index = 0; index < proximity_count && in_.charge(sizeof(ProximityList)); ++index) {
            const auto kind = in_.u32();
            const auto object = in_.u64();
            ProximityList list;
            list.generation = in_.u64();
            const auto count = in_.count(22);
            if (count > quotas.registrations - registered) return failure(prefix + "proximity quota exceeded");
            for (std::uint32_t row_index = 0; row_index < count; ++row_index) {
                auto* row = in_.append(list.handlers);
                if (row == nullptr) return failure(prefix + "truncated proximity");
                row->handler.id = in_.u64();
                row->handler.function_reference = in_.i32();
                row->query.object = {kind, object};
                row->query.extent = numeric::LuaNumber::from_repr(in_.u64());
                for (auto* filter : {&row->query.player, &row->query.type}) {
                    const auto present = in_.u8();
                    if (present > 1) return failure(prefix + "proximity filter");
                    if (present != 0) { const auto filter_kind = in_.u32(); *filter = Handle{filter_kind, in_.u64()}; }
                }
                if (row->handler.id == 0 || row->handler.id >= current.next_handler_id ||
                    !handler_ids.insert(row->handler.id).second) return failure(prefix + "proximity handler ID");
            }
            registered += count;
            if (!current.proximities.emplace(std::pair{kind, object}, std::move(list)).second)
                return failure(prefix + "duplicate proximity object");
        }
        Staging& staging = current.staging;
        const std::uint32_t command_count = in_.count(32);
        for (std::uint32_t index = 0; index < command_count; ++index) {
            ScriptCommand* command = in_.append(staging.commands);
            if (command == nullptr) return failure(prefix + "truncated instance");
            command->tick = in_.u64();
            command->issuer = in_.u64();
            command->sequence = in_.u64();
            command->verb = in_.text();
            if (!read_values(in_, command->arguments)) return failure(prefix + "staged command");
        }
        // Staged timers count towards the pending timer quota.
        for (std::vector<ScriptEvent>* events : {&staging.posts, &staging.timers}) {
            const std::uint32_t limit = events == &staging.timers ? quotas.pending_timers : UINT32_MAX;
            const std::uint32_t event_count = in_.count(min_event_bytes);
            if (event_count > limit) return failure(prefix + "event, registration or timer quota exceeded");
            for (std::uint32_t index = 0; index < event_count; ++index) {
                ScriptEvent* event = in_.append(*events);
                if (event == nullptr) return failure(prefix + "truncated instance");
                if (!read_event(in_, *event) || !valid_producer(event->key.producer)) return failure(prefix + "staged event");
            }
        }
        const std::uint32_t diagnostic_count = in_.count(32);
        for (std::uint32_t index = 0; index < diagnostic_count; ++index) {
            ScriptDiagnostic* diagnostic = in_.append(staging.diagnostics);
            if (diagnostic == nullptr) return failure(prefix + "truncated instance");
            diagnostic->code = in_.text();
            diagnostic->message = in_.text();
            diagnostic->tick = in_.u64();
            diagnostic->instance = in_.u64();
            diagnostic->thread = in_.i64();
        }
        if (!in_.ok()) return failure(prefix + "truncated instance");
        if (queued != current.queued_events || registered != current.registrations) {
            return failure(prefix + "event queue or registration counts do not match");
        }
        if (current.queued_events > quotas.queued_events || current.registrations > quotas.registrations ||
            current.pending_timers > quotas.pending_timers) {
            return failure(prefix + "event, registration or timer quota exceeded");
        }

        std::string error;
        sf::RestoreContext context;
        context.functions = &functions_;
        context.limits.identities = quotas.identities;
        context.limits.memory_bytes = quotas.memory_bytes;
        // A save of another binding list is checked against its own count and its indices are remapped (#8946).
        context.binding_count = upgrade_ ? static_cast<std::uint32_t>(upgrade_->remap.size())
                                         : static_cast<std::uint32_t>(shared_.bindings.size());
        context.binding_remap = upgrade_ ? &upgrade_->remap : nullptr;
        context.module_source = [&](std::string_view chunk_name) -> const std::string* {
            return chunk_name.size() > 1 && chunk_name.front() == '@' ? shared_.manifest.find(chunk_name.substr(1)) : nullptr;
        };
        current.sandbox = sf::restore_graph(in_, context, error);
        if (current.sandbox == nullptr) return failure(prefix + error);
        sf::lua_atpanic(current.sandbox->state(), abort_session);
        if (!check_references(current)) return failure(prefix + "a host reference does not match the Lua registry");
        return core::Result<std::unique_ptr<Instance>>::success(std::move(instance));
    }

private:
    static core::Result<std::unique_ptr<Instance>> failure(std::string message) {
        return core::Result<std::unique_ptr<Instance>>::failure(make_error(codes::load_rejected, std::move(message)));
    }

    static bool check_references(Instance& instance) {
        using sf::ReferenceKind;
        sf::Sandbox& sandbox = *instance.sandbox;
        for (ThreadSlot& slot : instance.slots) {
            if (!slot.live) {
                if (slot.thread_reference != LUA_NOREF || slot.function_reference != LUA_NOREF ||
                    slot.parameter_reference != LUA_NOREF || slot.values_reference != LUA_NOREF || !slot.callbacks.empty() ||
                    !slot.parameters.empty()) {
                    return false;
                }
                continue;
            }
            if (!reference_ok(sandbox, slot.thread_reference, ReferenceKind::thread, false, false) ||
                !reference_ok(sandbox, slot.function_reference, ReferenceKind::any, false, true) ||
                !reference_ok(sandbox, slot.parameter_reference, ReferenceKind::any, true, true) ||
                !reference_ok(sandbox, slot.values_reference, ReferenceKind::table, true, false)) {
                return false;
            }
            for (const std::deque<int>* queue : {&slot.callbacks, &slot.parameters}) {
                for (const int reference : *queue) {
                    if (!reference_ok(sandbox, reference, ReferenceKind::any, false, true)) return false;
                }
            }
            slot.thread = sf::registry_thread(sandbox, slot.thread_reference);
        }
        std::vector<int> held;
        const auto hold = [&](int reference) {
            if (reference > 0) held.push_back(reference);
        };
        for (const ThreadSlot& slot : instance.slots) {
            for (const int reference : {slot.thread_reference, slot.function_reference, slot.parameter_reference, slot.values_reference}) {
                hold(reference);
            }
            for (const int reference : slot.callbacks) hold(reference);
            for (const int reference : slot.parameters) hold(reference);
        }
        for (const auto& [object, list] : instance.proximities) {
            (void)object;
            for (const auto& row : list.handlers) {
                if (!reference_ok(sandbox, row.handler.function_reference, ReferenceKind::function, false, false)) return false;
                hold(row.handler.function_reference);
            }
        }
        for (const auto& [name, handlers] : instance.handlers) {
            for (const Handler& handler : handlers) {
                if (!reference_ok(sandbox, handler.function_reference, ReferenceKind::function, false, false)) return false;
                hold(handler.function_reference);
            }
        }
        return sf::registry_references_consistent(sandbox, held);
    }

    ByteReader& in_;
    const Shared& shared_;
    const sf::CFunctionTable& functions_;
    std::uint64_t completed_tick_;
    std::uint64_t galactic_frame_;
    const ScriptBindingUpgrade* upgrade_;
};

} // namespace
} // namespace detail

core::Result<std::string> ScriptScheduler::save() {
    const sim::InlineExecutor executor;
    return save(executor);
}

core::Result<std::string> ScriptScheduler::save(const sim::PartitionExecutor& executor) { return save_with(executor, nullptr); }

void ScriptScheduler::allow_binding_upgrade() noexcept { impl_->binding_upgrade_allowed = true; }
void ScriptScheduler::set_pre_upgrade_view(const bool on) noexcept { impl_->pre_upgrade_view = on; }
const std::optional<ScriptBindingUpgrade>& ScriptScheduler::binding_upgrade() const noexcept { return impl_->binding_upgrade; }
core::Result<std::string> ScriptScheduler::save_before_binding_upgrade() {
    if (!impl_->binding_upgrade)
        return core::Result<std::string>::failure(detail::make_error(codes::invalid_request, "the last load applied no binding upgrade"));
    const sim::InlineExecutor executor;
    return save_with(executor, &*impl_->binding_upgrade);
}

core::Result<std::string> ScriptScheduler::save_with(const sim::PartitionExecutor& executor, const ScriptBindingUpgrade* older) {
    if (!older) older = impl_->older_view();
    if (auto usable = impl_->check_usable(); !usable) return core::Result<std::string>::failure(usable.error());
    const auto refuse = [](std::string message) {
        return core::Result<std::string>::failure(detail::make_error(codes::save_refused, std::move(message)));
    };
    if (executor.worker_count() == 0) return refuse("executor reports no workers");
    if (impl_->shared->config.galactic_clock) {
        auto prepared = sync_hash(executor);
        if (!prepared) return prepared;
    }
    std::string error;
    const detail::sf::CFunctionTable* functions = detail::function_table(error);
    if (functions == nullptr) return refuse(error);
    detail::ByteWriter out;
    detail::write_identity(out, impl_->shared->config, impl_->managed_handles);
    detail::write_config(out, impl_->shared->config);
    out.text(impl_->shared->manifest_digest);
    if (older) {
        out.u32(static_cast<std::uint32_t>(older->saved_names.size()));
        for (const auto& name : older->saved_names) out.text(name);
    } else detail::write_bindings(out, impl_->shared->bindings);
    out.u64(impl_->completed_tick);
    if (impl_->shared->config.galactic_clock || impl_->shared->config.query_clock) out.u64(impl_->galactic_frame);
    if (impl_->shared->config.galactic_clock) {
        if (impl_->retired.size() > std::numeric_limits<std::uint32_t>::max()) return refuse("too many retired GC instances");
        out.u32(static_cast<std::uint32_t>(impl_->retired.size()));
        for (const auto id : impl_->retired) out.u64(id);
    }
    out.u32(static_cast<std::uint32_t>(impl_->objects.size()));
    for (const auto& [id, object] : impl_->objects) {
        out.u64(id);
        out.u32(object.object.kind);
        out.u64(object.object.id);
        out.u64(object.generation);
        out.text(object.module);
        if (impl_->shared->config.galactic_clock) out.u64(object.registration);
    }
    out.u32(static_cast<std::uint32_t>(impl_->pending.size()));
    for (const auto& [key, event] : impl_->pending) detail::write_event(out, event);
    out.u32(static_cast<std::uint32_t>(impl_->instances.size()));
    const auto encode = [&](const detail::Instance& instance, detail::ByteWriter& writer, std::string& reason) {
        if (!instance.inbox.empty() || instance.current_thread != -1 || instance.exit_requested ||
            instance.outcome != InstanceOutcome::running) {
            reason = "instance " + std::to_string(instance.id) + " is not at a tick barrier";
            return false;
        }
        detail::write_instance(writer, instance);
        if (!older && impl_->shared->config.galactic_clock && instance.sync_graph_bytes) {
            writer.raw(*instance.sync_graph_bytes);
        } else if (!detail::sf::save_graph(*instance.sandbox, *functions, writer, reason, older ? &older->inverse : nullptr)) {
            reason = "instance " + std::to_string(instance.id) + ": " + reason;
            return false;
        }
        return true;
    };
    if (executor.worker_count() == 1 || impl_->instances.size() < 2) {
        // Keep the direct writer path for one sandbox/worker.
        for (const auto& [id, instance] : impl_->instances) {
            static_cast<void>(id);
            if (!encode(*instance, out, error)) {
                return refuse(error);
            }
        }
    } else {
        struct Encoded {
            detail::Instance* instance{};
            detail::ByteWriter writer;
            std::string error;
            bool valid{};
        };
        std::vector<Encoded> encoded;
        encoded.reserve(impl_->instances.size());
        for (const auto& [id, instance] : impl_->instances) {
            static_cast<void>(id);
            encoded.push_back(Encoded{instance.get(), {}, {}, false});
        }
        // ADR-009: each Lua state and output writer belongs to one slot. The
        // function table and scheduler header are immutable during this phase.
        const auto prepared = executor.execute_phase("script-save", sim::tick_partition_count,
            [&](const std::size_t partition) {
                const auto range = sim::partition_range(partition, encoded.size());
                for (auto index = range.begin; index < range.end; ++index) {
                    auto& slot = encoded[index];
                    slot.valid = encode(*slot.instance, slot.writer, slot.error);
                }
            });
        if (!prepared) return core::Result<std::string>::failure(prepared.error());
        for (auto& slot : encoded) {
            if (!slot.valid) {
                return refuse(slot.error);
            }
            if (!slot.writer.ok()) out.fail();
            out.raw(slot.writer.bytes());
        }
    }
    // submit_event admits no deeper value; this guards the other writers.
    if (!out.ok()) return refuse("a host value nests lists deeper than " + std::to_string(max_value_list_depth));
    return core::Result<std::string>::success(std::move(out.bytes()));
}

// An allocation failure while decoding rejects the save like any other defect;
// the scheduler is only touched after the whole save decoded.
core::Result<void> ScriptScheduler::load(std::string_view bytes) try {
    impl_->invalidate_state();
    std::string error;
    const detail::sf::CFunctionTable* functions = detail::function_table(error);
    if (functions == nullptr) return detail::reject(error);
    detail::ByteReader in(bytes);
    const auto expect = [&](const auto& write, std::string_view what) {
        detail::ByteWriter expected;
        write(expected);
        in.expect(expected.bytes());
        return in.ok() ? core::Result<void>::success() : detail::reject(std::string(what));
    };
    const detail::Shared& shared = *impl_->shared;
    if (auto checked = expect([&](detail::ByteWriter& out) { detail::write_identity(out, shared.config, impl_->managed_handles); },
                              "not a script save of this format, policy, random stream or numeric ABI");
        !checked) {
        return checked;
    }
    if (auto checked = expect([&](detail::ByteWriter& out) { detail::write_config(out, shared.config); },
                              "the save belongs to a session with other settings or quotas");
        !checked) {
        return checked;
    }
    if (auto checked = expect([&](detail::ByteWriter& out) { out.text(shared.manifest_digest); },
                              "the save belongs to a session with other modules");
        !checked) {
        return checked;
    }
    // #8946: the saved binding list may be an older one. Unless the host allowed an upgrade, the lists must be equal as before.
    // An allowed upgrade identifies a binding by its NAME: every saved name must exist in this session (a binding the save used
    // and this session lacks refuses the load) and be unique, and the Lua graphs' binding numbers are rewritten to this session's.
    // The remap is indexed by the saved index, so it is the same on every peer (no hash-map iteration decides anything).
    std::optional<ScriptBindingUpgrade> upgrade;
    {
        const std::uint32_t saved_count = in.count(sizeof(std::uint32_t));
        std::vector<std::string> saved_names;
        for (std::uint32_t index = 0; in.ok() && index < saved_count; ++index) {
            if (!in.charge(sizeof(std::string))) return detail::reject("binding list");
            saved_names.push_back(in.text());
        }
        if (!in.ok()) return detail::reject("the save belongs to a session with other bindings");
        bool same = saved_names.size() == shared.bindings.size();
        for (std::size_t index = 0; same && index < saved_names.size(); ++index) same = saved_names[index] == shared.bindings[index].name;
        if (!same) {
            if (!impl_->binding_upgrade_allowed) return detail::reject("the save belongs to a session with other bindings");
            std::map<std::string, std::uint32_t> running;
            for (std::uint32_t index = 0; index < shared.bindings.size(); ++index) running.emplace(shared.bindings[index].name, index);
            ScriptBindingUpgrade built;
            built.inverse.assign(shared.bindings.size(), std::numeric_limits<std::uint32_t>::max());
            built.remap.reserve(saved_names.size());
            for (std::uint32_t index = 0; index < saved_names.size(); ++index) {
                const auto found = running.find(saved_names[index]);
                if (found == running.end())
                    return detail::reject("the save uses the script binding '" + saved_names[index] + "' that this session does not have");
                if (built.inverse[found->second] != std::numeric_limits<std::uint32_t>::max())
                    return detail::reject("the save lists the script binding '" + saved_names[index] + "' twice");
                built.inverse[found->second] = index;
                built.remap.push_back(found->second);
            }
            for (const auto& entry : shared.bindings) built.running_names.push_back(entry.name);
            built.saved_names = std::move(saved_names);
            upgrade = std::move(built);
        }
    }

    const std::uint64_t completed_tick = in.u64();
    const std::uint64_t galactic_frame = (shared.config.galactic_clock || shared.config.query_clock) ? in.u64() : 0;
    if (!in.ok() || galactic_frame >= max_script_tick
        || (!shared.config.query_clock && galactic_frame > completed_tick + 1))
        return detail::reject("invalid galactic mode clock");
    if (!in.ok() || completed_tick >= max_script_tick) return detail::reject("completed tick");
    std::set<std::uint64_t> retired;
    if (shared.config.galactic_clock) {
        const auto count = in.count(8);
        for (std::uint32_t index = 0; index < count; ++index) {
            if (!in.charge(sizeof(std::uint64_t) + 4 * sizeof(void*))) return detail::reject("retired GC instances");
            const auto id = in.u64();
            if (!in.ok() || !id || (!retired.empty() && id <= *retired.rbegin()))
                return detail::reject("retired GC instances must be nonzero and strictly increasing");
            retired.insert(id);
        }
    }
    std::map<std::uint64_t, ObjectScript> objects;
    std::set<std::pair<std::uint32_t, std::uint64_t>> identities;
    std::set<std::uint64_t> registrations;
    const std::uint32_t object_count = in.count(32);
    for (std::uint32_t index = 0; index < object_count; ++index) {
        if (!in.charge(sizeof(ObjectScript))) return detail::reject("object-script registry");
        ObjectScript object;
        object.instance = in.u64();
        object.object.kind = in.u32();
        object.object.id = in.u64();
        object.generation = in.u64();
        object.module = in.text();
        if (shared.config.galactic_clock) object.registration = in.u64();
        if (!in.ok() || object.instance == 0 || (!objects.empty() && object.instance <= objects.rbegin()->first) ||
            !detail::valid_object_handle(object.object.id) || object.generation == 0 ||
            object.module.empty() || !ModuleManifest::normalise(object.module) ||
            (shared.config.galactic_clock && (!object.registration || !registrations.insert(object.registration).second)) ||
            !identities.emplace(object.object.kind, object.object.id).second) return detail::reject("object-script registry");
        objects.emplace(object.instance, std::move(object));
    }
    std::map<EventKey, ScriptEvent> pending;
    const std::uint32_t pending_count = in.count(detail::min_event_bytes);
    for (std::uint32_t index = 0; index < pending_count; ++index) {
        if (!in.charge(sizeof(ScriptEvent) + sizeof(EventKey))) return detail::reject("pending event");
        ScriptEvent event;
        if (!detail::read_event(in, event) || !detail::valid_producer(event.key.producer) || event.key.tick == 0)
            return detail::reject("pending event");
        if (retired.contains(event.target)) return detail::reject("event targets a retired GC instance");
        const auto deadline = shared.config.query_clock && event.key.producer == producer_script_timer
            ? galactic_frame : completed_tick;
        // A default-profile object owner can defer callbacks until a later
        // subset turn. Keep their original ordering keys in the existing
        // pending encoding; other profiles and targets retain the old guard.
        const bool object_deferred = !shared.config.galactic_clock && !shared.config.query_clock
            && objects.contains(event.target);
        if (event.key.tick <= deadline && !object_deferred)
            return detail::reject("pending event");
        const EventKey key = event.key;
        if (!pending.emplace(key, std::move(event)).second) return detail::reject("duplicate pending event key");
    }
    std::map<std::uint64_t, std::unique_ptr<detail::Instance>> instances;
    const std::uint32_t instance_count = in.count(detail::min_instance_bytes);
    for (std::uint32_t index = 0; index < instance_count; ++index) {
        if (!in.charge(sizeof(detail::Instance))) return detail::reject("truncated save or trailing bytes");
        detail::InstanceReader reader(in, shared, *functions, completed_tick, galactic_frame, upgrade ? &*upgrade : nullptr);
        auto instance = reader.read();
        if (!instance) return core::Result<void>::failure(instance.error());
        const std::uint64_t id = instance.value()->id;
        if (retired.contains(id)) return detail::reject("retired GC instance is live");
        if (!instances.empty() && id <= instances.rbegin()->first) return detail::reject("instances out of order");
        instances.emplace(id, std::move(instance).value());
    }
    if (!in.ok() || !in.at_end()) return detail::reject("truncated save or trailing bytes");
    if (!shared.config.galactic_clock && !shared.config.query_clock) {
        for (const auto& [key, event] : pending)
            if (key.tick <= completed_tick && !instances.contains(event.target))
                return detail::reject("overdue object event has no live instance");
    }
    // Timer accounting: staged timers plus pending timer events per instance.
    for (const auto& [id, instance] : instances) {
        std::uint64_t timers = instance->staging.timers.size();
        for (const auto& [key, event] : pending) {
            if (key.producer == producer_script_timer && event.target == id) ++timers;
        }
        if (timers != instance->pending_timers) return detail::reject("instance " + std::to_string(id) + ": timer count");
    }

    // Publish: nothing above touched the scheduler.
    impl_->instances = std::move(instances);
    ++impl_->instance_revision;
    impl_->retired = std::move(retired);
    impl_->objects = std::move(objects);
    impl_->pending = std::move(pending);
    impl_->completed_tick = completed_tick;
    impl_->galactic_frame = galactic_frame;
    impl_->binding_upgrade = std::move(upgrade);
    impl_->aborted = false;
    return core::Result<void>::success();
} catch (const std::bad_alloc&) {
    return detail::reject("not enough memory to decode the save");
}

std::uint64_t ScriptScheduler::sync_graph_encodes() const noexcept {
    std::uint64_t count{};
    for (const auto& [id, instance] : impl_->instances) { static_cast<void>(id); count += instance->sync_graph_encodes; }
    return count;
}
core::Result<std::string> ScriptScheduler::sync_hash(bool verify_graphs) {
    const sim::InlineExecutor executor;
    return sync_hash(executor, verify_graphs);
}

core::Result<std::string> ScriptScheduler::sync_hash(const sim::PartitionExecutor& executor, bool verify_graphs) {
    gc_profile::Scope profile_scope(gc_profile::Phase::lua_sync);
    if (auto usable = impl_->check_usable(); !usable) return core::Result<std::string>::failure(usable.error());
    const auto refuse = [](std::string message) {
        return core::Result<std::string>::failure(detail::make_error(codes::save_refused, std::move(message)));
    };
    if (executor.worker_count() == 0) return refuse("executor reports no workers");
    std::string error;
    const auto* functions = detail::function_table(error);
    if (!functions) return refuse(error);
    const ScriptBindingUpgrade* const older = impl_->older_view();
    struct Graph {
        detail::Instance* instance{};
        std::array<std::uint64_t, 3> sandbox_key{};
        bool changed{};
        std::string digest;
        std::string error;
        std::shared_ptr<const std::string> bytes;
        bool valid{};
    };
    std::vector<Graph> graphs;
    for (const auto& [id, owned] : impl_->instances) {
        static_cast<void>(id);
        auto& instance = *owned;
        if (!instance.inbox.empty() || instance.current_thread != -1 || instance.exit_requested
            || instance.outcome != InstanceOutcome::running) return refuse("sync digest needs a completed script barrier");
        const std::array sandbox_key{instance.sandbox->identity_count(), instance.sandbox->memory_measured(), instance.sandbox->memory_charged()};
        const bool changed = older || instance.sync_graph_dirty || instance.sync_graph_digest.empty() || !instance.sync_graph_bytes
            || instance.sync_graph_sandbox_key != sandbox_key;
        if (changed || verify_graphs) {
            Graph graph;
            graph.instance = &instance;
            graph.sandbox_key = sandbox_key;
            graph.changed = changed;
            graphs.push_back(std::move(graph));
        }
    }
    const auto encode = [&](Graph& graph) {
        detail::ByteWriter writer;
        if (!detail::sf::save_graph(*graph.instance->sandbox, *functions, writer, graph.error, older ? &older->inverse : nullptr)) return;
        if (!writer.ok()) { graph.error = "sync graph exceeds its canonical value bounds"; return; }
        const auto& bytes = writer.bytes();
        graph.digest = core::sync_state_digest(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
        if (!graph.changed && graph.digest != graph.instance->sync_graph_digest) {
            graph.error = "cached Lua graph digest differs from full graph oracle";
            return;
        }
        graph.bytes = std::make_shared<const std::string>(std::move(writer.bytes()));
        graph.valid = true;
    };
    if (executor.worker_count() == 1 || graphs.size() < 2) {
        for (auto& graph : graphs) encode(graph);
    } else {
        // ADR-009: each sandbox and output slot has one owner; the function
        // table is frozen. execute_phase joins every tick, before metadata is
        // folded or any caller can mutate Lua, save, or publish the tick hash.
        const auto prepared = executor.execute_phase("script-sync-graphs", sim::tick_partition_count,
            [&](const std::size_t partition) {
                const auto range = sim::partition_range(partition, graphs.size());
                for (auto index = range.begin; index < range.end; ++index) encode(graphs[index]);
            });
        if (!prepared) return core::Result<std::string>::failure(prepared.error());
    }
    // Refusals and cache publication follow instance order, independent of the
    // worker schedule. A failed phase publishes no new cache entries.
    for (const auto& graph : graphs) if (!graph.valid) return refuse(graph.error);
    for (auto& graph : graphs) {
        if (older) continue; // the pre-upgrade digests below are used once and cached nowhere
        auto& instance = *graph.instance;
        instance.sync_graph_digest = std::move(graph.digest);
        instance.sync_graph_bytes = std::move(graph.bytes);
        ++instance.sync_graph_encodes;
        instance.sync_graph_sandbox_key = graph.sandbox_key;
        instance.sync_graph_dirty = false;
    }
    detail::ByteWriter out;
    out.text("eawr-script-sync-state-v1");
    detail::write_identity(out, impl_->shared->config, impl_->managed_handles); detail::write_config(out, impl_->shared->config);
    out.text(impl_->shared->manifest_digest);
    if (older) {
        out.u32(static_cast<std::uint32_t>(older->saved_names.size()));
        for (const auto& name : older->saved_names) out.text(name);
    } else detail::write_bindings(out, impl_->shared->bindings);
    out.u64(impl_->completed_tick);
    if (impl_->shared->config.galactic_clock || impl_->shared->config.query_clock) out.u64(impl_->galactic_frame);
    if (impl_->shared->config.galactic_clock) {
        if (impl_->retired.size() > std::numeric_limits<std::uint32_t>::max()) return refuse("too many retired GC instances");
        out.u32(static_cast<std::uint32_t>(impl_->retired.size()));
        for (const auto id : impl_->retired) out.u64(id);
    }
    out.u32(static_cast<std::uint32_t>(impl_->objects.size()));
    for (const auto& [id, object] : impl_->objects) {
        out.u64(id); out.u32(object.object.kind); out.u64(object.object.id); out.u64(object.generation); out.text(object.module);
        if (impl_->shared->config.galactic_clock) out.u64(object.registration);
    }
    out.u32(static_cast<std::uint32_t>(impl_->pending.size()));
    for (const auto& [key, event] : impl_->pending) { static_cast<void>(key); detail::write_event(out, event); }
    out.u32(static_cast<std::uint32_t>(impl_->instances.size()));
    std::size_t graph_index = 0;
    for (const auto& [id, owned] : impl_->instances) {
        static_cast<void>(id); auto& instance = *owned;
        detail::write_instance(out, instance);
        out.text(older ? graphs[graph_index++].digest : instance.sync_graph_digest);
    }
    if (!out.ok()) return refuse("sync metadata exceeds its canonical value bounds");
    const auto& bytes = out.bytes();
    return core::Result<std::string>::success(core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size())));
}
struct ScriptScheduler::PhaseSavepoint::Saved {
    struct InstanceBytes {
        std::string metadata;
        std::shared_ptr<const std::string> graph;
    };
    ScriptScheduler& owner;
    Impl* impl{};
    std::string prefix;
    std::vector<InstanceBytes> instances;
    Work work;
    bool settled{};
    explicit Saved(ScriptScheduler& value) : owner(value), impl(value.impl_.get()) {}
    bool usable() const noexcept { return !settled && owner.impl_.get() == impl && impl->phase_active && !impl->aborted; }
};
ScriptScheduler::PhaseSavepoint::PhaseSavepoint(std::unique_ptr<Saved> saved) : saved_(std::move(saved)) {}
ScriptScheduler::PhaseSavepoint::~PhaseSavepoint() {
    if (!saved_->settled) {
        saved_->impl->aborted = true;
        saved_->impl->phase_active = false;
    }
}
ScriptScheduler::PhaseSavepoint::Work ScriptScheduler::PhaseSavepoint::work() const noexcept { return saved_->work; }
core::Result<void> ScriptScheduler::PhaseSavepoint::commit() {
    if (!saved_->usable()) return core::Result<void>::failure(detail::make_error(codes::invalid_request, "script phase requires its open owner"));
    saved_->impl->phase_active = false;
    saved_->settled = true;
    return core::Result<void>::success();
}
core::Result<void> ScriptScheduler::PhaseSavepoint::rollback() {
    if (!saved_->usable()) return core::Result<void>::failure(detail::make_error(codes::invalid_request, "script rollback requires its open owner"));
    try {
        // Assemble the archive only on the fault path. During normal service
        // the savepoint shares graph bytes and retains small host metadata.
        detail::ByteWriter out;
        out.raw(saved_->prefix);
        for (const auto& instance : saved_->instances) { out.raw(instance.metadata); out.raw(*instance.graph); }
        auto restored = saved_->owner.load(out.bytes());
        saved_->impl->phase_active = false;
        saved_->settled = true;
        if (!restored) saved_->impl->aborted = true;
        return restored;
    } catch (const std::exception& error) {
        saved_->impl->aborted = true;
        saved_->impl->phase_active = false;
        saved_->settled = true;
        return core::Result<void>::failure(detail::make_error(codes::session_abort, error.what()));
    }
}
core::Result<std::unique_ptr<ScriptScheduler::PhaseSavepoint>> ScriptScheduler::begin_phase(const sim::PartitionExecutor& executor) {
    using Result = core::Result<std::unique_ptr<PhaseSavepoint>>;
    if ((!impl_->shared->config.galactic_clock && !impl_->shared->config.query_clock) || impl_->phase_active)
        return Result::failure(detail::make_error(codes::invalid_request, "script phase savepoint requires one GC or query-clock owner"));
    const auto before = sync_graph_encodes();
    auto prepared = sync_hash(executor);
    if (!prepared) return Result::failure(prepared.error());
    auto saved = std::make_unique<PhaseSavepoint::Saved>(*this);
    saved->work.graph_encodes = sync_graph_encodes() - before;
    detail::ByteWriter out;
    detail::write_identity(out, impl_->shared->config, impl_->managed_handles);
    detail::write_config(out, impl_->shared->config);
    out.text(impl_->shared->manifest_digest);
    detail::write_bindings(out, impl_->shared->bindings);
    out.u64(impl_->completed_tick);
    out.u64(impl_->galactic_frame);
    if (impl_->shared->config.galactic_clock) {
        out.u32(static_cast<std::uint32_t>(impl_->retired.size()));
        for (const auto id : impl_->retired) out.u64(id);
    }
    out.u32(static_cast<std::uint32_t>(impl_->objects.size()));
    for (const auto& [id, object] : impl_->objects) {
        out.u64(id); out.u32(object.object.kind); out.u64(object.object.id); out.u64(object.generation); out.text(object.module);
        if (impl_->shared->config.galactic_clock) out.u64(object.registration);
    }
    out.u32(static_cast<std::uint32_t>(impl_->pending.size()));
    for (const auto& [key, event] : impl_->pending) { static_cast<void>(key); detail::write_event(out, event); }
    out.u32(static_cast<std::uint32_t>(impl_->instances.size()));
    if (!out.ok()) return Result::failure(detail::make_error(codes::save_refused, "script phase metadata exceeds value bounds"));
    saved->prefix = std::move(out.bytes());
    saved->work.metadata_bytes = saved->prefix.size();
    for (const auto& [id, instance] : impl_->instances) {
        static_cast<void>(id);
        detail::ByteWriter metadata;
        detail::write_instance(metadata, *instance);
        if (!metadata.ok()) return Result::failure(detail::make_error(codes::save_refused, "script phase instance metadata exceeds value bounds"));
        saved->work.metadata_bytes += metadata.bytes().size();
        saved->instances.push_back({std::move(metadata.bytes()), instance->sync_graph_bytes});
    }
    saved->work.shared_graphs = saved->instances.size();
    auto result = std::unique_ptr<PhaseSavepoint>(new PhaseSavepoint(std::move(saved)));
    impl_->phase_active = true;
    return Result::success(std::move(result));
}
core::Result<std::string> ScriptScheduler::state_hash() {
    const sim::InlineExecutor executor;
    return state_hash(executor);
}

core::Result<std::string> ScriptScheduler::state_hash(const sim::PartitionExecutor& executor) {
    auto bytes = save(executor);
    if (!bytes) return core::Result<std::string>::failure(bytes.error());
    core::Sha256Hasher hasher;
    hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(state_hash_identity.data()), state_hash_identity.size()));
    const std::array<std::uint8_t, 1> separator{0};
    hasher.update(separator);
    hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size()));
    return core::Result<std::string>::success(hasher.hex_digest());
}

std::string authoritative_state_sha256(
    const std::uint64_t completed_tick,
    const std::string_view world_state_sha256,
    const std::string_view script_state_sha256
) {
    detail::ByteWriter out;
    out.text(authoritative_state_identity);
    out.u64(completed_tick);
    out.text(world_state_sha256);
    out.text(script_state_sha256);
    const std::string& bytes = out.bytes();
    return core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
}

std::optional<GlobalTable> encode_global_table(const ValueList& items) {
    detail::ByteWriter out;
    detail::write_value(out, Value{items});
    if (!out.ok()) return std::nullopt;
    return GlobalTable{std::move(out.bytes())};
}

std::optional<Value> decode_global_table(const GlobalTable& table) {
    detail::ByteReader in(table.encoded);
    Value value;
    if (!detail::read_value(in, value, 0) || !in.at_end() || !std::holds_alternative<ValueList>(value.data)) return std::nullopt;
    return value;
}

} // namespace eawr::script::authoritative
