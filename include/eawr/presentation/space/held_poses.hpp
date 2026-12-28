#pragma once

#include <utility>
#include <vector>

namespace eawr::presentation::space {

// Finished skin poses waiting to be handed to the renderer. A frame that has work to start first (the particles, which run
// on their own thread and read no renderer pose) holds its poses, starts that work and then sends them, in the same order.
template<class Entity, class Asset, class Palette>
class HeldPoses final {
public:
    void hold(const bool on) noexcept { holding_ = on; }

    // True when the pose was kept for send(); false: the caller hands it over now.
    [[nodiscard]] bool take(const Entity entity, const Asset asset, const Palette& palette) {
        if (!holding_) return false;
        waiting_.push_back({entity, asset, palette});
        return true;
    }

    // Hands the poses over in the order they came. Stops at the first one `give` refuses; none is left waiting either way.
    template<class Give>
    [[nodiscard]] bool send(const Give& give) {
        std::vector<Row> rows;
        rows.swap(waiting_);
        bool given = true;
        for (const Row& row : rows) {
            given = give(row.entity, row.asset, row.palette);
            if (!given) break;
        }
        rows.clear();
        if (waiting_.empty()) waiting_.swap(rows); // keeps the storage
        return given;
    }

    // Ends the hold; what still waits is never handed over.
    void drop() noexcept {
        holding_ = false;
        waiting_.clear();
    }

    [[nodiscard]] bool empty() const noexcept { return waiting_.empty(); }

private:
    struct Row final {
        Entity entity;
        Asset asset;
        Palette palette;
    };
    std::vector<Row> waiting_;
    bool holding_{};
};

} // namespace eawr::presentation::space
