#pragma once

// GameRandom, GameRandom.Get_Float and GameRandom.Free_Random by the original's rules (docs/behaviour/lua-script-model.md
// L-54, docs/research/remake-gc-retail-rules.md RGC-195..198). One definition for the galactic story-script host and the two
// scoring hosts; the tactical AI host keeps its own forms (GR-01).

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eawr::script::foc::game_random {

namespace auth = script::authoritative;
using Number = script::numeric::LuaNumber;

inline core::Diagnostic fault(std::string message) {
    core::Diagnostic out;
    out.code = std::string(auth::codes::invalid_request);
    out.message = std::move(message);
    return out;
}

inline const Number* number_at(const auth::ValueList& arguments, std::size_t index) {
    return index < arguments.size() ? std::get_if<Number>(&arguments[index].data) : nullptr;
}

inline core::Result<auth::ValueList> one_number(Number value) {
    return core::Result<auth::ValueList>::success(auth::ValueList{auth::Value::number(value)});
}

// RGC-195/198: one 15-bit step. `free` selects the free stream (RGC-197), otherwise the synchronised game stream.
inline std::uint32_t step(auth::BindingContext& context, bool free) {
    const std::uint64_t word = free ? context.random().next_free_word() : context.random().next_word();
    return static_cast<std::uint32_t>(word >> 49U);
}

// RGC-198: bounds swapped when reversed, equal bounds return the bound with no draw, a span above 32766 is cut to 32766,
// the draw is rejection sampling on the smallest covering bit mask (each rejected word one step).
inline std::int64_t integer_draw(auth::BindingContext& context, std::int64_t low, std::int64_t high, bool free, std::string_view name) {
    if (high < low) std::swap(low, high);
    if (low == high) return low;
    std::int64_t span = high - low;
    if (span > 32766) {
        context.report(auth::codes::invalid_request, std::string(name) + " range exceeds 32766 steps; clamped");
        span = 32766;
    }
    std::uint32_t mask = 1;
    while (mask < static_cast<std::uint64_t>(span)) mask = (mask << 1U) | 1U;
    while (true) {
        const std::uint32_t candidate = step(context, free) & mask;
        if (candidate <= static_cast<std::uint64_t>(span)) return low + candidate;
    }
}

// RGC-195: GameRandom and GameRandom.Free_Random take the same forms; arguments after the second are not read. No argument: one 15-bit draw of the game stream
// (also for Free_Random). One number n: 0..n. Two numbers: a..b. Numbers truncate to integers. A non-number first
// argument is a script error that still draws over the default range; a non-number second argument one over 0..first.
inline core::Result<auth::ValueList> random_call(
    auth::BindingContext& context, const auth::ValueList& arguments, bool free, std::string_view name) {
    const auto truncated = [](const Number& value) { return static_cast<std::int64_t>(static_cast<std::int32_t>(value)); };
    const auto default_draw = [&] { return one_number(Number(static_cast<std::int64_t>(step(context, false)))); };
    if (arguments.empty()) return default_draw();
    const Number* first = number_at(arguments, 0);
    if (first == nullptr) {
        context.report(auth::codes::invalid_request, std::string(name) + " expects numbers; the first argument is not a number");
        return default_draw();
    }
    const Number* second = number_at(arguments, 1);
    if (arguments.size() >= 2 && second == nullptr)
        context.report(auth::codes::invalid_request, std::string(name) + " expects numbers; the second argument is not a number");
    const std::int64_t low = second != nullptr ? truncated(*first) : 0;
    const std::int64_t high = second != nullptr ? truncated(*second) : truncated(*first);
    return one_number(Number(integer_draw(context, low, high, free, name)));
}

// L-54: GameRandom.Get_Float. One 15-bit draw of the game stream spread over [0, 1], [0, n] or [a, b] (both ends
// included); a reversed pair is swapped and equal bounds return the bound without drawing. A non-number is a script error
// that still draws, with zero in its place.
inline core::Result<auth::ValueList> random_float(auth::BindingContext& context, const auth::ValueList& arguments) {
    if (arguments.size() > 2)
        return core::Result<auth::ValueList>::failure(fault("GameRandom.Get_Float expects zero, one or two numbers"));
    Number low(0), high(1);
    bool invalid = false;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const Number* value = number_at(arguments, index);
        if (value == nullptr) {
            context.report(auth::codes::invalid_request, "GameRandom.Get_Float expects numbers");
            invalid = true;
        }
        const Number bound = value == nullptr ? Number(0) : *value;
        if (arguments.size() == 2 && index == 0) low = bound;
        else high = bound;
    }
    if (high < low) std::swap(low, high);
    if (low == high && !invalid) return one_number(low);
    return one_number(low + (high - low) * Number(static_cast<std::int64_t>(step(context, false))) / Number(32767));
}

} // namespace eawr::script::foc::game_random
