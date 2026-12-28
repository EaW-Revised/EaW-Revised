#pragma once

#include "eawr/campaign/setup.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The name record of a galaxy save (optional section 0x8005, docs/checkpoint-format.md). A save stores types, planets, routes,
// factions and some abilities as numbers that depend on the installed files. The record says which name each number had when the
// save was written. No loader reads it: it is outside the state hash and the capture commitment, a save without it loads as
// before, and a damaged one never refuses a load.
namespace eawr::checkpoint {

enum class NamedTypeUse : std::uint8_t {
    placed = 1, // bound by the campaign: objects, offers and queues use it
    planet = 2, // a campaign planet's type
    unused = 3, // only a script can name it
};
using TypeFingerprint = std::array<std::uint8_t, 8>;
struct NamedType {
    sim::galactic::TypeId type{};
    NamedTypeUse use{NamedTypeUse::placed};
    std::string name, object_class; // the class is empty when the type did not resolve
    TypeFingerprint fingerprint{};  // of the effective values; all zero when the type did not resolve
    friend bool operator==(const NamedType&, const NamedType&) = default;
};
struct NamedObject {
    sim::EntityId id{};
    std::string name;
    friend bool operator==(const NamedObject&, const NamedObject&) = default;
};
struct NamedFaction {
    sim::galactic::PlayerId player{};
    sim::galactic::FactionId faction{};
    std::string name;
    friend bool operator==(const NamedFaction&, const NamedFaction&) = default;
};
using NamedAbility = campaign::NumberedAbility;

inline constexpr std::uint8_t script_host_ai = 1U << 0U, script_host_story = 1U << 1U, script_host_object = 1U << 2U;
struct NamedScript {
    std::string path;
    std::uint8_t hosts{}; // script_host_* bits: who loaded the file
    Digest program{};     // script::program_digest
    friend bool operator==(const NamedScript&, const NamedScript&) = default;
};

struct NameRecord {
    std::vector<NamedType> types;        // ascending type
    std::vector<NamedObject> planets;    // ascending id
    std::vector<NamedObject> routes;     // ascending id
    std::vector<NamedFaction> factions;  // ascending player
    std::vector<NamedAbility> abilities; // ascending (type name, kind, number)
    std::vector<NamedScript> scripts;    // ascending path
    friend bool operator==(const NameRecord&, const NameRecord&) = default;
};

inline constexpr std::uint16_t name_record_version = 1;

// Fails on rows out of order, a repeated number, a zero number or a missing name: a record that is wrong is worse than none.
[[nodiscard]] core::Result<Section> encode_name_record(const NameRecord&);
// Null when the save has none. A damaged record or an unknown version fails; only a caller that asked for the names sees it.
[[nodiscard]] core::Result<std::optional<NameRecord>> inspect_name_record(const Checkpoint&);

} // namespace eawr::checkpoint
