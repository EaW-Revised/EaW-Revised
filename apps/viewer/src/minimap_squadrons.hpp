#pragma once

#include "eawr/presentation/ui/minimap.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <vector>

namespace eawr::presentation::godot_backend {

// Radar poses only. Selection, colours, type lookups and all HUD writes stay in
// sync_minimap, after this frame's ownership events and camera changes.
template <typename Entity, typename Type>
class MinimapSquadrons final {
public:
    struct Row final {
        Entity entity{};
        std::size_t first_type{}, end_type{};
        std::optional<ui::MinimapSquadronPose> pose;
        bool hostile{};
    };

    // Invalidated at process entry even if a prior frame never reached sync.
    void invalidate() noexcept { prepared_.reset(); }

    template <typename Live, typename Convert>
    void prepare(const Live& live, Convert convert) {
        invalidate();
        rows.clear();
        types.clear();
        // bind_frame_units emits in snapshot order. Keep the original sorted
        // lookup for any other order, without retaining pointers to live units.
        const auto& visible = live.visible_units();
        const auto by_entity = [](const auto& a, const auto& b) { return a.entity < b.entity; };
        order_.clear();
        if (!std::is_sorted(visible.begin(), visible.end(), by_entity)) {
            order_.resize(visible.size());
            std::iota(order_.begin(), order_.end(), std::size_t{0});
            std::sort(order_.begin(), order_.end(), [&](auto a, auto b) { return by_entity(visible[a], visible[b]); });
        }
        for (const auto& [squadron, ids] : live.squadron_members()) {
            if (!live.snapshot_index().instance(squadron)) continue;
            Row& row = rows.emplace_back();
            row.entity = squadron;
            row.first_type = types.size();
            members_.clear();
            for (const auto id : ids) {
                const auto* instance = live.snapshot_index().instance(id);
                if (!instance) continue; // dead or docked
                types.push_back(instance->type_id);
                // MM-15: only the first surviving member determines visibility,
                // yaw and hostility. Hidden members still contribute to the mean.
                bool seen = false;
                if (members_.empty()) {
                    if (const auto* leader = shown(visible, id)) {
                        seen = true;
                        row.hostile = leader->hostile;
                    }
                }
                const auto pose = live.unit_frame(id);
                members_.push_back({pose ? pose->position[0] : convert(instance->fixed_transform.rows[0][3]),
                    pose ? pose->position[1] : convert(instance->fixed_transform.rows[1][3]),
                    pose ? pose->yaw_degrees : 0.0, seen});
            }
            row.end_type = types.size();
            row.pose = ui::minimap_squadron_pose(members_);
        }
        prepared_ = key(live);
    }

    template <typename Live, typename Convert>
    void consume(const Live& live, Convert convert) {
        if (prepared_ != key(live)) prepare(live, convert);
        invalidate();
    }

    template <typename Visible>
    [[nodiscard]] const typename Visible::value_type* shown(const Visible& visible, const Entity id) const {
        if (order_.empty()) {
            const auto it = std::lower_bound(visible.begin(), visible.end(), id,
                [](const auto& unit, const Entity target) { return unit.entity < target; });
            return it != visible.end() && it->entity == id ? &*it : nullptr;
        }
        const auto it = std::lower_bound(order_.begin(), order_.end(), id,
            [&](const auto index, const Entity target) { return visible[index].entity < target; });
        return it != order_.end() && visible[*it].entity == id ? &visible[*it] : nullptr;
    }

    std::vector<Row> rows;
    std::vector<Type> types;

private:
    struct Key final {
        const void* live{};
        const void* snapshot{};
        std::uint64_t frame{};
        bool operator==(const Key&) const = default;
    };
    template <typename Live>
    [[nodiscard]] static Key key(const Live& live) noexcept {
        return {&live, live.battle_frame().latest.get(), live.live_frames()};
    }
    std::optional<Key> prepared_;
    std::vector<std::size_t> order_;
    std::vector<ui::MinimapSquadronMember> members_;
};

} // namespace eawr::presentation::godot_backend
