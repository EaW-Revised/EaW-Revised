#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace eawr::presentation::ui {

// The grouping of a player roster by faction (owner 12-03): the humans (and allied computers) of ONE faction are listed under a
// single faction line, so the faction's name and colour chip are shown once. Pure and engine-free: it only orders and groups
// rows, it reads no text, colour or state. The galaxy map's Players list uses it; the battle roster strip can reuse it.
//
// Rules (RG-01..RG-04, project rules, no retail equivalent):
//  - RG-01 groups appear in the order of their first row; the rows of a group keep their given order. Nothing else is reordered.
//  - RG-02 a faction with one row is one `single` line, exactly as an ungrouped list draws it.
//  - RG-03 a faction with two or more rows is a `header` line (its `row` is the group's first row: the faction's name and colour
//    are read from it) followed by one `member` line per row, in order. `count` on the header is the number of its members.
//  - RG-04 membership is by row, never by state: a member who left or is out stays in its group (the lines do not reflow when
//    a player leaves); the caller dims it.
enum class RosterLineKind : std::uint8_t { single, header, member };

struct RosterLine {
    RosterLineKind kind{RosterLineKind::single};
    std::size_t row{};    // index of the roster row this line draws (a header: the group's first row)
    std::size_t count{1}; // a header: the number of member lines that follow it; otherwise 1
    friend bool operator==(const RosterLine&, const RosterLine&) = default;
};

// `keys[i]` is the faction key of roster row i (anything equality-comparable: a player id, a faction name).
template <class Key>
[[nodiscard]] inline std::vector<RosterLine> roster_group_lines(const std::span<const Key> keys) {
    struct Group { const Key* key; std::vector<std::size_t> rows; };
    std::vector<Group> groups;
    for (std::size_t row = 0; row < keys.size(); ++row) {
        Group* found = nullptr;
        for (auto& group : groups)
            if (*group.key == keys[row]) { found = &group; break; }
        if (!found) { groups.push_back({&keys[row], {}}); found = &groups.back(); }
        found->rows.push_back(row);
    }
    std::vector<RosterLine> lines;
    lines.reserve(keys.size() + groups.size());
    for (const auto& group : groups) {
        if (group.rows.size() == 1) { lines.push_back({RosterLineKind::single, group.rows.front(), 1}); continue; }
        lines.push_back({RosterLineKind::header, group.rows.front(), group.rows.size()});
        for (const auto row : group.rows) lines.push_back({RosterLineKind::member, row, 1});
    }
    return lines;
}

template <class Key>
[[nodiscard]] inline std::vector<RosterLine> roster_group_lines(const std::vector<Key>& keys) {
    return roster_group_lines(std::span<const Key>(keys.data(), keys.size()));
}

} // namespace eawr::presentation::ui
