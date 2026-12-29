#pragma once
#include "eawr/core/diagnostic.hpp"
#include "eawr/sim/match_identity.hpp"
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::loadcheck {
struct Group {
    std::size_t count{};
    core::Severity severity{core::Severity::info};
    std::vector<std::string> examples;
    std::map<std::pair<std::string, std::string>, std::size_t> sources; // (layer, logical file) -> rows; rows without a file are in none
};
using Groups = std::map<std::string, Group>;
void add(Groups&, std::string code, std::string example, core::Severity);
// Same, but the example also names the logical file (and line/column when known), e.g. malformed XML.
// Its row also counts for its file, in the layer of `layers` that owns the diagnostic's source ("" when none does).
void add(Groups&, const core::Diagnostic&, std::span<const std::string> layers = {});
// The rows about text lists among the diagnostics of a loaded text database: skipped lines and replaced texts, each with
// the list's path in front.
void add_text_lists(Groups&, std::span<const core::Diagnostic>);
std::size_t count(const Groups&, core::Severity);
// A group with sources lists every layer's total and its `max_group_sources` largest files.
inline constexpr std::size_t max_group_sources = 20;
std::string groups_json(const Groups&);
// Existing match domains, excluding only the map-specific pair; no wire identity changes.
std::string content_code(sim::MatchIdentity);
}
