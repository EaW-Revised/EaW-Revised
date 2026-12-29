#pragma once

#include "eawr/script/numeric/lua_number.hpp"

#include <optional>

namespace eawr::script::foc {

// WGA-80: what the parent galaxy answers a battle's Evaluate_In_Galactic_Context: a number, or why there is none.
struct GalacticContextAnswer {
    enum class Refusal {
        no_parent,        // no campaign child, manager, galaxy or conflict planet behind the query
        unknown_equation, // the data does not define the equation
        no_profile,       // the campaign assigns the player no AI player type
        no_manager,       // the player has a type, but its galactic manager is not there
        failed,           // the evaluation failed
    };
    std::optional<numeric::LuaNumber> value;
    Refusal refusal{Refusal::failed}; // read only without a value

    GalacticContextAnswer(const Refusal why) : refusal(why) {}
    GalacticContextAnswer(const numeric::LuaNumber number) : value(number) {}
    GalacticContextAnswer(const std::optional<numeric::LuaNumber> number) : value(number) {}
    explicit operator bool() const noexcept { return value.has_value(); }
    friend bool operator==(const GalacticContextAnswer& answer, const numeric::LuaNumber number) { return answer.value && *answer.value == number; }
};

} // namespace eawr::script::foc
