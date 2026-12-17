#include "tactical_ai_internal.hpp"

#include "eawr/script/foc/tactical_ai.hpp"

#include <istream>
#include <iterator>
#include <limits>
#include <ostream>

namespace eawr::script::foc::tactical_ai_detail {
namespace tactical = sim::tactical;
using namespace detail;
using numeric::LuaNumber;
namespace {

// TL-28: whether the object's order is over in the completed tick. An order the battle refused or dropped is.
bool order_over(const Host& host, OrderBlock& block, const std::uint64_t tick) {
    const ViewUnit* unit = host.view->find(block.object);
    if (unit == nullptr || unit->owner != block.owner) return true;
    if (block.issued == 0) {
        if (unit->order_issued == block.before) return true;
        block.issued = unit->order_issued;
    }
    if (unit->order_issued != block.issued) return true;
    const bool travels = unit->moving || unit->formation_moving || tick < block.tick + 2;
    if (block.target == 0) return !travels;
    const ViewUnit* target = host.view->find(block.target);
    return target == nullptr || target->owner != block.target_owner
        || (!travels && object_fogged(*host.view, *target, block.owner, never_fogged(host.type(target->type))));
}

} // namespace

// TL-28: the scripts' object orders of this service, one block each. Of several orders in one service the last one counts;
// an older order's block ends with the order itself, so one the battle refuses leaves it alone.
void take_order_blocks(Host& host, const authoritative::ServiceReport& report) {
    for (const auto& command : report.commands) {
        const bool targeted = command.verb == verb_attack || command.verb == verb_attack_move || command.verb == verb_guard;
        if ((!targeted && command.verb != verb_move && command.verb != verb_face) || command.arguments.size() < 2) continue;
        const auto* object = as_handle(command.arguments[1], handle_game_object);
        if (object == nullptr) continue;
        const ViewUnit* unit = host.view->find(object->id);
        for (auto& [id, older] : host.order_blocks)
            if (older.ended == 0 && older.object == object->id && older.tick == report.tick) older.ended = report.tick;
        OrderBlock block;
        block.object = object->id;
        if (const auto* owner = std::get_if<LuaNumber>(&command.arguments[0].data))
            if (const auto player = numeric::to_exact_integer(*owner)) block.owner = static_cast<tactical::PlayerId>(player.value());
        const auto* target = targeted && command.arguments.size() > 2 ? as_handle(command.arguments[2], handle_game_object) : nullptr;
        if (target != nullptr) {
            block.target = target->id;
            if (const ViewUnit* aimed = host.view->find(target->id)) block.target_owner = aimed->owner;
        }
        block.tick = report.tick;
        block.before = unit != nullptr ? unit->order_issued : 0;
        const AiType* type = unit != nullptr ? host.type(unit->type) : nullptr;
        if (unit == nullptr || unit->order_locked || (type != nullptr && !type->moves && !type->locomotor)) block.ended = report.tick;
        host.order_blocks.insert_or_assign(ai::block_id(command.issuer, command.sequence), block);
    }
}

void service_order_blocks(Host& host) {
    const auto tick = host.view->tick;
    for (auto at = host.order_blocks.begin(); at != host.order_blocks.end();) {
        auto& block = at->second;
        if (block.ended == 0 && tick > block.tick && order_over(host, block, tick)) block.ended = tick;
        at = block.ended != 0 && tick > block.ended + order_block_result_ticks ? host.order_blocks.erase(at) : std::next(at);
    }
}

bool read_order_blocks(std::istream& in, const std::uint64_t tick, std::map<std::uint64_t, OrderBlock>& blocks) {
    std::uint64_t count{};
    if (!(in >> count)) return false;
    for (; count > 0; --count) {
        std::uint64_t id{}, owner{}, target_owner{};
        OrderBlock block;
        if (!(in >> id >> block.object >> owner >> block.target >> target_owner >> block.tick >> block.before >> block.issued >> block.ended)
            || block.object == 0 || block.tick > tick || block.ended > tick || block.issued > tick + 1
            || owner > std::numeric_limits<tactical::PlayerId>::max() || target_owner > std::numeric_limits<tactical::PlayerId>::max()
            || (!blocks.empty() && blocks.rbegin()->first >= id)) return false;
        block.owner = static_cast<tactical::PlayerId>(owner);
        block.target_owner = static_cast<tactical::PlayerId>(target_owner);
        blocks.emplace(id, block);
    }
    return true;
}

void write_order_blocks(std::ostream& out, const std::map<std::uint64_t, OrderBlock>& blocks) {
    out << ' ' << blocks.size();
    for (const auto& [id, block] : blocks)
        out << ' ' << id << ' ' << block.object << ' ' << std::uint64_t{block.owner} << ' ' << block.target << ' '
            << std::uint64_t{block.target_owner} << ' ' << block.tick << ' ' << block.before << ' ' << block.issued << ' ' << block.ended;
}

} // namespace eawr::script::foc::tactical_ai_detail
