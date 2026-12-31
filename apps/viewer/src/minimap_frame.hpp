#pragma once

#include "eawr/presentation/ui/minimap.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace eawr::presentation::godot_backend {

// Local to one radar sync. Names and HUD looks are stable map values, and
// the unit table is immutable during the pass. Resolve optional fields on
// their first use only. No selection, visibility or colour is cached here.
template <class Hud, class Tables, std::size_t Slots = 256>
class MinimapFrameTypes final {
    static_assert(Slots != 0 && (Slots & (Slots - 1)) == 0);
    using Names = std::map<std::uint64_t, std::string>;
    using UnitPtr = decltype(std::declval<const Tables&>().find(std::string_view{}));

    struct Entry final {
        std::uint64_t id{};
        const std::string* name{};
        const ui::MinimapTypeLooks* looks{};
        UnitPtr unit{};
        bool occupied{}, unit_checked{};

        // An unknown ID still produces a blip with the default empty type.
        [[nodiscard]] std::string_view label() const noexcept {
            return name ? std::string_view(*name) : std::string_view{""};
        }
    };

public:
    MinimapFrameTypes(const Names& names, Hud& hud, const Tables* tables)
        : names_(names), hud_(hud), tables_(tables) {}

    [[nodiscard]] const std::string* name(const std::uint64_t id) { return entry(id).name; }

    [[nodiscard]] const ui::MinimapTypeLooks& looks(const std::uint64_t id) {
        Entry& row = entry(id);
        if (!row.looks) row.looks = &hud_.minimap_looks(row.label());
        return *row.looks;
    }

    [[nodiscard]] UnitPtr unit(const std::uint64_t id) {
        Entry& row = entry(id);
        if (!row.unit_checked) {
            row.unit = tables_ ? tables_->find(row.label()) : nullptr;
            row.unit_checked = true;
        }
        return row.unit;
    }

private:
    Entry& entry(const std::uint64_t id) {
        Entry& row = slots_[static_cast<std::size_t>((id ^ (id >> 8)) & (Slots - 1))];
        if (!row.occupied || row.id != id) {
            const auto found = names_.find(id);
            row = {};
            row.id = id;
            row.name = found == names_.end() ? nullptr : &found->second;
            row.occupied = true;
        }
        return row;
    }

    const Names& names_;
    Hud& hud_;
    const Tables* tables_;
    std::array<Entry, Slots> slots_{};
};

// Snapshot entities and the two squadron maps normally use ascending IDs.
// Keep the cursor at the first key >= the largest query so far. A backwards
// query uses the exact map lookup without disturbing the ordered walk.
template <class Map>
class MinimapOrderedKeys final {
public:
    explicit MinimapOrderedKeys(const Map& rows) : rows_(rows), next_(rows.begin()) {}

    [[nodiscard]] bool contains(const typename Map::key_type id) {
        if (id < largest_) return rows_.contains(id);
        largest_ = id;
        while (next_ != rows_.end() && next_->first < id) ++next_;
        return next_ != rows_.end() && next_->first == id;
    }

private:
    const Map& rows_;
    typename Map::const_iterator next_;
    typename Map::key_type largest_{};
};

} // namespace eawr::presentation::godot_backend
