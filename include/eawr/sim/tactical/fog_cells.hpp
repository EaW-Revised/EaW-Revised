#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/world.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <set>
#include <utility>
#include <vector>

// Retail space fog cells (#274; docs/behaviour/space-visibility.md V-11 to V-17): the logical
// fog that targeting reads when a session is bound to a map's fog grid.
namespace eawr::sim::tactical {
namespace checkpoint_detail { struct Access; }

// A map's space fog grid and its regrow constants: content the setup's content identity names,
// like the sensor table, and neither replay data nor state. Column c covers world X from
// map_left + c * cell_size; row r covers world Y down from map_top - r * cell_size.
struct DenseFogCircle {
    math::Vec3 centre{};
    math::Fixed radius{};
    friend constexpr bool operator==(const DenseFogCircle&, const DenseFogCircle&) noexcept = default;
};

struct FogRules {
    math::Fixed map_left{};  // MapLeft
    math::Fixed map_top{};   // MapTop
    math::Fixed cell_size{}; // DesiredSpaceFOWCellSize (100)
    std::uint32_t cells_wide{};
    std::uint32_t cells_tall{};
    // A player's grid is serviced on the ticks t with t % service_period == player ID %
    // service_period. Each service lowers every cell no revealer holds by ramp_down_step.
    std::uint32_t service_period{16};
    std::uint32_t ramp_down_step{21};
    std::vector<DenseFogCircle> dense_circles{}; // V-22 / WHZ-09: map-initialized boolean union
    // WGT-30: in a campaign's network battle the invader or the defender whose combat power is more than the other's times
    // `overrun_multiple` gets the whole map once, from frame `overrun_first_frame` on. Zero or less switches the rule off.
    math::Fixed overrun_multiple{};
    std::uint64_t overrun_first_frame{};
    friend constexpr bool operator==(const FogRules&, const FogRules&) noexcept = default;
};

// WGT-30: the battle samples the odds on the frames this divides (code of the original, not data).
inline constexpr std::uint64_t overrun_sample_frames = 15;
// WGT-30: the first frame at or after `seconds` (30 frames a second); 0 for a time that is not positive.
[[nodiscard]] std::uint64_t overrun_first_frame(math::Fixed seconds) noexcept;
// WGT-30, SND-65: whether `stronger` is more than `weaker` times `multiple`. The product is exact, so a very large multiple
// only switches the rule off in effect. Any power is more than none.
[[nodiscard]] bool overwhelms(math::Fixed stronger, math::Fixed weaker, math::Fixed multiple) noexcept;

// V-16/WR-21: the same point query for simulation cells and immutable presentation rows.
[[nodiscard]] bool fog_point_revealed(const FogRules& rules,
    std::span<const std::shared_ptr<const std::vector<std::uint8_t>>> rows,
    const math::Vec3& position) noexcept;

// Retail's ramp-down step for a regrow time (SpaceFOWRegrowTime): floor(238 * 16 / (seconds *
// 30)), exact. 6 s gives 21. Fails with EAWR-SIM-0305 for a time <= 0 or a step of 0.
[[nodiscard]] core::Result<std::uint32_t> fog_ramp_down_step(math::Fixed regrow_seconds);

// Fails with EAWR-SIM-0305 unless the cell size is positive, each side has 1 to 4,096 cells,
// the grid's far edges fit in Q24, the service period is 1 to 65,536 and the step 1 to 238.
[[nodiscard]] core::Result<void> validate_fog_rules(const FogRules& rules);

// One tick's revealer: a live unit with a sensor profile.
struct FogRevealer {
    EntityId id{};
    PlayerId owner{};
    math::Vec3 position{};
    math::Fixed range{};
    math::Fixed dense_multiplier{math::Fixed::from_raw(math::Fixed::scale / 2)};
    bool switched_off{}; // V-24, TL-29: keeps the circle it has; only a first mark or a new owner marks
};

// V-19: a unit that fired this tick while it reveals shows itself to the player it fired at: the
// cell of its position, clamped into the grid, takes the held value in that player's grid alone
// without being held, so it regrows like a released cell (V-15).
struct FogFlash {
    PlayerId to{};
    math::Vec3 position{};
    math::Fixed radius{};
    bool whole_grid{}; // WLAB-57: a Force Sight pulse touches every cell for its owner.
};

// One reveal command of the tick: a whole-map reveal or its restore (V-20), or, when `handle` is nonzero, a script's local
// reveal or its undo (V-25).
struct FogRevealChange {
    PlayerId player{};
    bool restore{};
    std::uint64_t handle{}; // V-25: the script's reveal handle; 0 for a whole-map change
    bool undo{};            // V-25: release the handle's cells
    math::Fixed x{}, y{};   // V-25: the reveal centre
    math::Fixed inner{}, outer{}; // V-25: open cells within the larger radius, dense cells within `outer`
};

// Everything of FogCells but its row tables: copied member by member. A new member belongs here.
struct FogCellState {
protected:
    struct Anchor {
        std::int32_t column{};
        std::int32_t row{};
        std::int32_t radius{};
        math::Fixed x{};
        math::Fixed y{};
        PlayerId owner{};
        std::int32_t dense_radius{};
        friend constexpr bool operator==(const Anchor&, const Anchor&) noexcept = default;
    };

    // V-25: a script reveal's circle in one player's grid, from which its held cells are found again at its undo.
    struct LocalReveal {
        PlayerId player{};
        std::int32_t column{};
        std::int32_t row{};
        std::int32_t radius{};       // open cells
        std::int32_t dense_radius{}; // dense cells
        friend constexpr bool operator==(const LocalReveal&, const LocalReveal&) noexcept = default;
    };

    FogRules rules_{};
    std::vector<Player> players_;
    std::shared_ptr<const std::map<EntityId, Anchor>> anchors_ = std::make_shared<const std::map<EntityId, Anchor>>();
    mutable std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> flat_values_;
    std::size_t copied_grid_bytes_{};
    std::set<PlayerId> full_reveals_; // V-20, and the WGT-30 marks (FogCells::overrun_mark); canonical only when nonempty
    bool switched_off_{};
    std::map<std::uint64_t, LocalReveal> local_reveals_; // V-25, by handle; canonical only when nonempty
    std::shared_ptr<const std::vector<std::uint8_t>> dense_;
    std::shared_ptr<const std::vector<std::uint8_t>> lit_row_; // presented_rows while switched off
};

// Per-player cell grids, the value copy retail keeps per player, plus each revealer's
// last marked circle. Copies share immutable row buffers; advance stages only rows that
// change, then commits them after every partition succeeds.
class FogCells final : private FogCellState {
    friend struct checkpoint_detail::Access;
public:
    FogCells() = default;
    FogCells(const FogCells&) = default;
    FogCells(FogCells&&) = default;
    // The same result as a new copy; between grids that share most rows it writes the row pointers that differ only.
    FogCells& operator=(const FogCells& from);
    FogCells& operator=(FogCells&&) = default;
    ~FogCells() = default;
    // players in strictly increasing ID order (validated by the session setup).
    FogCells(const FogRules& rules, std::span<const Player> players);

    // One tick, in retail order: services the grids whose phase is `tick` (when `service`),
    // then releases the circles of revealers that are gone and re-marks every revealer that
    // has no circle yet, has changed owner, or has moved at least one cell width since its last mark, then applies
    // the tick's flashes (V-19). WGT-50 force_players refreshes stationary revealers
    // owned by those players after a range modifier event; player IDs are sorted and unique.
    // revealers are in strictly increasing ID. Per-row work is
    // partitioned; the result does not depend on the executor.
    // V-04: `teams`, when given, are the players with their current teams (a story battle's Make_Ally and Make_Enemy move a
    // player to another team, TL-24). A circle reveals for every player on its owner's team; when a player's team differs
    // from the one the grids were last marked with, every circle is first released from the grids of its owner's former
    // allies and marked again for its current ones.
    [[nodiscard]] core::Result<void> advance(std::uint64_t tick, bool service,
        std::span<const FogRevealer> revealers, const PartitionExecutor& executor,
        std::span<const FogFlash> flashes = {},
        std::span<const PlayerId> force_players = {},
        std::span<const Player> teams = {});
    // V-04: the teams the grids are marked with, without marking (a checkpoint restores the grids and the story teams that
    // marked them). Players not listed keep their team.
    void set_teams(std::span<const Player> teams) noexcept;

    // V-20: holds the entire grid for this player across ordinary refresh. Transactional,
    // with row assignments partitioned; retained snapshots keep their previous rows.
    [[nodiscard]] core::Result<void> reveal_all(PlayerId player, const PartitionExecutor& executor);
    // The undo of reveal_all: the player's grid goes back to what its own revealers hold (a held cell shows, every other cell is
    // fogged; the holds were kept up to date while the map was revealed), and ordinary refresh resumes. A player with no whole-map
    // reveal is left as it is. Same transaction rules as reveal_all.
    [[nodiscard]] core::Result<void> restore_fog(PlayerId player, const PartitionExecutor& executor);
    // V-25: a script's local reveal: holds the cells of its circle in that player's grid (each cell held once more, its value
    // 255) and keeps them under `handle` until undo_reveal releases them. A repeated handle fails.
    [[nodiscard]] core::Result<void> local_reveal(const FogRevealChange& change);
    // V-25: releases the cells `handle` holds (they regrow, V-15) and forgets it; an unknown handle changes nothing.
    void undo_reveal(std::uint64_t handle);
    // One reveal command, in command order: a local reveal or its undo when `change.handle` is set, otherwise reveal_all,
    // or restore_fog when `change.restore`.
    [[nodiscard]] core::Result<void> apply_reveal(const FogRevealChange& change, const PartitionExecutor& executor);

    // Whether a unit at `position` is unfogged for the player_index-th player: its cell is in
    // the grid and its value is above zero, or the player's whole map is revealed (V-20: then nothing is
    // fogged for it, outside the grid included).
    [[nodiscard]] bool revealed(std::size_t player_index, const math::Vec3& position) const noexcept;
    [[nodiscard]] bool revealed(std::size_t player_index, std::span<const math::Vec3> samples) const noexcept;
    // The player_index-th player's cell values, row by row (255 held, 0 fogged).
    [[nodiscard]] std::span<const std::uint8_t> values(std::size_t player_index) const;
    // Immutable presentation rows: retaining them never copies cell bytes.
    [[nodiscard]] std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> value_rows(std::size_t player_index) const;
    // Brings `rows`, an earlier value_rows() of this player, up to date: changed(row, before, now) for each row that was
    // replaced since, in ascending order, then takes the new row; the others are not touched. False, with nothing done, when
    // `rows` is no full set of rows.
    template <typename Changed>
    [[nodiscard]] bool follow_rows(const std::size_t player_index, std::vector<std::shared_ptr<const std::vector<std::uint8_t>>>& rows,
        const Changed& changed) const {
        const auto& present = values_[player_index];
        if (rows.size() != present.size()) return false;
        for (std::size_t row = 0; row < present.size(); ++row) {
            if (rows[row] == present[row]) continue;
            std::shared_ptr<const std::vector<std::uint8_t>> now = present[row];
            changed(row, rows[row], now);
            rows[row] = std::move(now);
        }
        return true;
    }
    // The rows a screen draws (world fog, minimap, deploy overlay, point queries): value_rows, or every cell lit while
    // the fog is switched off (WST-42), with the same buffers from tick to tick.
    [[nodiscard]] std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> presented_rows(std::size_t player_index) const;
    // Deterministic work counter, excluding pointer metadata and canonical serialization.
    [[nodiscard]] std::size_t copied_grid_bytes() const noexcept { return copied_grid_bytes_; }
    [[nodiscard]] const FogRules& rules() const noexcept { return rules_; }
    // V-20: whether the player's whole map is revealed (reveal_all, until restore_fog).
    [[nodiscard]] bool fully_revealed(PlayerId player) const noexcept { return switched_off_ || full_reveals_.contains(player); }
    // WGT-30: the player got its one overwhelming-odds reveal. The mark lives in the full-reveal set, under the player's ID
    // with this bit, so the hash and a save carry it, and restore_fog leaves it alone.
    static constexpr PlayerId overrun_mark = PlayerId{1} << 31U;
    [[nodiscard]] bool overrun_marked(PlayerId player) const noexcept { return full_reveals_.contains(player | overrun_mark); }
    void mark_overrun(PlayerId player) { full_reveals_.insert(player | overrun_mark); }
    // WST-42 (story ENABLE_FOW 0): while off, nothing is fogged for any player; the grids are still marked underneath and
    // show again as they then stand. Not part of the grid state: the story world saves and hashes the switch.
    void set_switched_off(bool off) noexcept { switched_off_ = off; }
    // V-25: the script reveals that hold cells, by handle.
    [[nodiscard]] std::size_t local_reveal_count() const noexcept { return local_reveals_.size(); }
    // Hashed state: every anchor in ascending ID, then every player's values.
    void append_state(std::vector<std::uint8_t>& bytes) const;

private:
    // Adds (`hold`) or removes one hold on each cell of the circle in that player's grid; a new hold also shows the cell.
    void hold_circle(std::size_t player_index, const LocalReveal& reveal, bool hold);

    using ValueRow = std::shared_ptr<std::vector<std::uint8_t>>;
    using HoldRow = std::shared_ptr<std::vector<std::uint32_t>>;
    std::vector<std::vector<ValueRow>> values_; // player, row, column
    std::vector<std::vector<HoldRow>> holds_; // revealers holding each cell
};

} // namespace eawr::sim::tactical
