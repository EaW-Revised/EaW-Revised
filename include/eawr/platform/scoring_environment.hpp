#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"

#include <cstdint>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace eawr::platform {

// The names every scoring host (the battle one and the campaign one) answers for the mounted scoring module.
// The original runs the scoring script in its normal game Lua environment, so a mod's Base_Definitions may
// find a declared object type by a variable name, keep GlobalValues and look a player up before any battle or
// campaign exists. The host supplies what differs (its handle kinds and id spaces); the environment owns the
// scoring-local GlobalValue registry, which never reaches battle, AI or campaign state.
//
// Bound: Find_Object_Type, Find_Player, Get_Game_Mode, GlobalValue.Get, GlobalValue.Set.
// Inert (nil, never an error; presentation only): GUI_Component_Enable, GUI_Component_Visibility.
// Refused with a message that names the call (they return data the scoring phase has no host for): Find_First_Object,
// Find_All_Objects_Of_Type. The scan does not count the refusals as bound.
// What a host knows that the environment does not: its declared types and its players.
class ScoringLookups {
public:
    virtual ~ScoringLookups() = default;
    // A declared object type by its upper-case name: the id its type handle carries, nullopt when undeclared.
    [[nodiscard]] virtual std::optional<std::uint64_t> object_type(const std::string& upper) const = 0;
    // A player by its upper-case faction name.
    [[nodiscard]] virtual std::optional<std::uint64_t> player_by_faction(const std::string& upper) const = 0;
};

class ScoringEnvironment final {
public:
    using Globals = std::map<std::string, script::authoritative::Value>;
    struct Handles {
        std::uint32_t type_kind{};
        std::uint32_t player_kind{};
        const ScoringLookups* lookups{}; // must outlive the scheduler
        // Find_Player("local"); nil when absent. A per-peer value: never part of a copy that feeds hashed sim state.
        std::optional<std::uint64_t> local_player;
        std::string mode;                          // Get_Game_Mode
    };

    ScoringEnvironment() = default;
    ScoringEnvironment(const ScoringEnvironment&) = delete;
    ScoringEnvironment& operator=(const ScoringEnvironment&) = delete;

    // Registers the bindings. The environment must outlive the scheduler (the bindings point at it).
    [[nodiscard]] core::Result<void> bind(script::authoritative::ScriptScheduler& scheduler, Handles handles);
    // GlobalValue.Set arrives as a staged command; the host hands it here after each service. Any other verb is false.
    [[nodiscard]] bool owns(const script::authoritative::ScriptCommand& command) const noexcept;
    [[nodiscard]] core::Result<void> apply(const script::authoritative::ScriptCommand& command);

    [[nodiscard]] const Globals& globals() const noexcept { return globals_; }
    [[nodiscard]] script::numeric::LuaNumber allow_ai_fog_reveal() const noexcept { return allow_ai_fog_reveal_; }

    // The registry in the host's continuation text, and its checked read (nothing changes until replace()).
    void write(std::ostream& out) const;
    [[nodiscard]] static core::Result<Globals> read(std::istream& in, std::uint64_t byte_bound);
    void replace(Globals globals) { globals_ = std::move(globals); }

private:
    Globals globals_;
    script::numeric::LuaNumber allow_ai_fog_reveal_{1}; // never an AI decision input
};

[[nodiscard]] std::string scoring_upper(std::string text);

} // namespace eawr::platform
