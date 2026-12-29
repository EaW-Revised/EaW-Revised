#pragma once

#include "eawr/sim/tactical/economy.hpp"

#include <cstddef>

namespace eawr::sim::tactical::economy_load {

// Identify the value while its row still exists, before normalization removes it or merges equal notes.
// Only the content builder knows where those rows came from. Nothing is retained in simulation state.
struct Origin {
    std::size_t row{};
    std::size_t stat{}; // component of a combat bonus
    BuildKind kind{}; // the price route for a purchase
};
// `context` is passed through to `stamp` unchanged; without a stamp the notes keep no source.
using Stamp = void (*)(const void* context, core::LoadNote& note, Origin origin);
void normalize(EconomyRules& rules, core::LoadNoteBuffer& notes, Stamp stamp, const void* context);

[[nodiscard]] core::LoadNote make_note(const char* code, const std::string& object, const std::string& tag,
    std::string authored, std::string effective, const std::string& message,
    core::LoadAction action, bool retail_default, std::string_view diagnostic_code);

} // namespace eawr::sim::tactical::economy_load
