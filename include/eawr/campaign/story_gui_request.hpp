#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::campaign {

// Retail GUI calls resolve a live component before applying an update. The host
// supplies a case-insensitive active-component lookup. Its answer must agree
// across peers because errors affect Lua.
struct StoryGuiLookup {
    virtual ~StoryGuiLookup() = default;
    [[nodiscard]] virtual bool component(std::string_view name) const = 0;
};

// Immutable vocabulary shared by every peer after preparation. Names are
// canonicalized and sorted so construction order cannot change its digest.
class StoryGuiRegistry final : public StoryGuiLookup {
public:
    explicit StoryGuiRegistry(std::vector<std::string> linked_names);
    [[nodiscard]] bool component(std::string_view name) const override;
    [[nodiscard]] const std::string& digest() const noexcept { return digest_; }
    [[nodiscard]] std::size_t size() const noexcept { return names_.size(); }
private:
    std::vector<std::string> names_;
    std::string digest_;
};

struct StoryGuiRequest {
    enum class Kind { visibility, enable, text, icon } kind{};
    std::string component, value;
    bool flag{};
    std::array<script::numeric::LuaNumber, 4> color{};
};

// One request kind for one component supersedes an earlier one: the viewer applies each kind (visibility, enable, text, icon) as
// a state, so only the last value of a call for a component (names compared case-insensitively, as the lookup does) can be seen.
// The story host coalesces its requests on this key per script instance and service, and the session per instance and tick;
// the last value wins and the first appearance keeps its place.
[[nodiscard]] std::string story_gui_coalesce_key(std::string_view call, std::string_view component);

// Validates the retail call contract without touching the presentation or sim.
[[nodiscard]] core::Result<StoryGuiRequest> parse_story_gui_request(std::string_view name,
    const script::authoritative::ValueList& arguments, const StoryGuiLookup& lookup);

} // namespace eawr::campaign
