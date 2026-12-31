#pragma once

// The perceptual equations of the FoC tactical AI (#449, docs/behaviour/foc-tactical-ai.md
// "Perceptual equations", rules PE-xx): parsing the equation XML and evaluating an equation
// against the host's perception. All arithmetic uses the authoritative soft binary64 numbers;
// retail single-precision steps round through to_single().

#include "eawr/core/result.hpp"
#include "eawr/script/numeric/lua_number.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::script::foc::ai {

using Real = numeric::LuaNumber;

// Round a binary64 value to the nearest binary32 value (ties to even), kept as binary64.
// Single-precision + - * / of single operands equal to_single() of the binary64 result.
[[nodiscard]] Real to_single(Real value) noexcept;
[[nodiscard]] Real real(std::int64_t value) noexcept;
[[nodiscard]] inline Real game_age(std::uint64_t frame, std::uint32_t logical_fps) noexcept {
    return logical_fps ? to_single(real(static_cast<std::int64_t>(frame)) / real(logical_fps)) : Real{};
}
// GGL-02, WGA-513/518: the time since a planet's event, a very large value when it never happened. The inverse rate is binary32.
[[nodiscard]] inline Real planet_event_age(const std::optional<std::uint64_t> frame, const std::uint64_t now, const std::uint32_t logical_fps) noexcept {
    if (!frame) return to_single(real(1000000000000000000LL));
    return (real(static_cast<std::int64_t>(now)) - real(static_cast<std::int64_t>(*frame))) * to_single(real(1) / real(logical_fps));
}
// WGA-517: the same for a player's own conflicts, divided by the rate in binary64.
[[nodiscard]] inline Real player_event_age(const std::optional<std::uint64_t> frame, const std::uint64_t now, const std::uint32_t logical_fps) noexcept {
    if (!frame) return to_single(real(1000000000000000000LL));
    return (real(static_cast<std::int64_t>(now)) - real(static_cast<std::int64_t>(*frame))) / real(logical_fps);
}
// The binary32 encoding of to_single(value), and its exact binary64 value back.
[[nodiscard]] std::uint32_t binary32_bits(Real value) noexcept;
[[nodiscard]] Real binary32_value(std::uint32_t bits) noexcept;
// A decimal literal of the data (the C runtime's atof); nullopt when it is not one.
[[nodiscard]] std::optional<Real> parse_real(std::string_view text) noexcept;
[[nodiscard]] Real square_root(Real value) noexcept;
// C's (int)x truncation toward zero (values in range).
[[nodiscard]] std::int64_t truncate(Real value) noexcept;
// Retail CRC-32 of the raw bytes (PE-12).
[[nodiscard]] std::uint32_t crc32(std::string_view text) noexcept;

// The engine's 15-bit linear congruential random generator (PE-11, GR-xx).
class AiRandom {
public:
    void set_seed(std::uint32_t seed) noexcept { seed_ = seed; }
    [[nodiscard]] std::uint32_t seed() const noexcept { return seed_; }
    // Next 15-bit value, 0..32767.
    [[nodiscard]] std::uint32_t next() noexcept;
    // Whole number in [low, high] (either order), by masked rejection.
    [[nodiscard]] std::int32_t range(std::int32_t low, std::int32_t high) noexcept;
    // Single-precision uniform value in [low, high] (either order): low + (next / 32767) * (high - low).
    [[nodiscard]] Real uniform(Real low, Real high) noexcept;

private:
    std::uint32_t seed_{};
};

// PL-01: the order in which a goal's plan draw walks the plan definitions, given their upper-case names in load order
// (indices into that list).
[[nodiscard]] std::vector<std::size_t> plan_walk_order(const std::vector<std::string>& names);
// PL-01: walk both tables before filtering. Both lists use upper-case names, the result indexes loaded.
[[nodiscard]] std::vector<std::size_t> loaded_plan_walk(const std::vector<std::string>& registered,
    const std::vector<std::string>& loaded);
// PL-01: the entry a draw in [0, total] picks from cumulative weights (each the running total so far).
[[nodiscard]] std::size_t weighted_choice(const std::vector<Real>& cumulative, Real draw) noexcept;

// A parameter value of a token lookup: a number (numbers, converter constants) or an
// upper-case string (quoted names).
using ParameterValue = std::variant<Real, std::string>;

struct Binding {
    std::string parameter; // upper case, e.g. PARAMETER_CATEGORY
    ParameterValue value;
};

// WGA-511: Type.IsType accepts a list of names, matching any entry.
[[nodiscard]] inline std::optional<bool> type_is_one_of(std::string_view type, const std::vector<Binding>& bindings) {
    bool supplied = false;
    for (const auto& binding : bindings) if (binding.parameter == "PARAMETER_TYPE") {
        const auto* name = std::get_if<std::string>(&binding.value);
        if (!name) continue;
        supplied = true;
        if (*name == type) return true;
    }
    return supplied ? std::optional<bool>{false} : std::nullopt;
}

// Process-local identities never enter decisions or native archives. The full
// authored spelling remains available to the canonical perception encoder.
struct PerceptionToken {
    enum class Root : std::uint8_t { other, game, self, enemy, human, target };
    std::uint64_t id{};
    Root root{Root::other};
    std::vector<std::string> tokens;
    std::string chain;
};
[[nodiscard]] std::shared_ptr<const PerceptionToken> compile_perception_token(const std::vector<std::string>&);

// One token chain of an equation, e.g. Variable_Target.Location.EnemyForce, in upper case.
struct Lookup {
    std::vector<std::string> tokens;
    std::vector<std::string> parameters; // bound in order; values come from the program
    std::shared_ptr<const PerceptionToken> compiled{};
};

struct Node {
    enum class Kind : std::uint8_t {
        constant, text, lookup, negate, add, subtract, multiply, divide, random, equal, not_equal,
        less, less_equal, greater, greater_equal, clamp,
    };
    Kind kind{Kind::constant};
    Real value{};
    std::string text;
    std::size_t lookup{};
};

struct Equation {
    std::string name;               // as written in the XML (its key)
    std::vector<Node> program;      // postfix
    std::vector<Lookup> lookups;
    std::vector<std::string> unknown_hard_point_types{}; // PE-38: authored names that read 0
};

// Converter constants `Converter[Name | Name]`: the number the named converter gives.
using ConverterFunction = std::function<std::optional<Real>(std::string_view converter, std::string_view value)>;

// Parses one equation body (PE-01 grammar).
[[nodiscard]] core::Result<Equation> parse_equation(
    std::string name, std::string_view body, const ConverterFunction& converters);

// The equations of the equation XML files: the first definition of a name wins (PE-02).
class EquationSet {
public:
    // `files` in load order: (logical path, XML text).
    [[nodiscard]] static core::Result<EquationSet> parse(
        const std::vector<std::pair<std::string, std::string>>& files, const ConverterFunction& converters,
        std::vector<std::string>* rejected = nullptr);
    // First-wins addition; a failed batch leaves the existing equations unchanged.
    // With `rejected` (here and in parse), an equation that does not parse is left out and named there, and the others
    // stay (RGC-46). Without it, it fails the batch. A file whose elements cannot be told apart always fails.
    [[nodiscard]] core::Result<void> append(
        const std::vector<std::pair<std::string, std::string>>& files, const ConverterFunction& converters,
        std::vector<std::string>* rejected = nullptr);
    [[nodiscard]] const Equation* find(std::string_view name) const; // case-insensitive
    [[nodiscard]] bool uses_lookup(const std::vector<std::string>& tokens) const;
    [[nodiscard]] std::size_t size() const noexcept { return equations_.size(); }
    // PE-38: one line per file and unknown HardPointType name; the files load and the name reads 0.
    [[nodiscard]] const std::vector<std::string>& warnings() const noexcept { return warnings_; }

private:
    [[nodiscard]] static core::Result<EquationSet> parse_new(
        const std::vector<std::pair<std::string, std::string>>&, const ConverterFunction&, const EquationSet* prior,
        std::vector<std::string>* rejected);
    std::map<std::string, Equation, std::less<>> equations_; // key upper case
    std::vector<std::string> warnings_;
};

// What the evaluator asks its host: the value of one lookup with its bound parameters, or
// nullopt when the lookup fails (PE-05).
class LookupResolver {
public:
    virtual ~LookupResolver() = default;
    [[nodiscard]] virtual std::optional<Real> resolve(const Lookup& lookup, const std::vector<Binding>& bindings) = 0;
};

// Runs the program on a value stack (PE-03, PE-04). nullopt when a step fails or the stack
// does not end with exactly one value. `random` draws the # operator.
[[nodiscard]] std::optional<Real> run(const Equation& equation, LookupResolver& resolver, AiRandom& random);

} // namespace eawr::script::foc::ai
