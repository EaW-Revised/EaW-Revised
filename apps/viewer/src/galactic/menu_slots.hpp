#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace eawr::viewer::galactic {

// What one button of a prepared menu buys: the preparation it belongs to, the option's own index, the item and its price.
struct MenuOffer final {
    std::uint64_t menu{}, index{}, item{};
    std::int64_t price{};
    friend bool operator==(const MenuOffer&, const MenuOffer&) = default;
};

// #7456: a menu is laid out again whenever its facts change (a balance crossing a price is enough). Godot drops a press in
// progress when its button is hidden or disabled, so a button that still sells the same offer must not pass through
// either state. One that now sells another offer must: the held press was made on the old one.
class MenuSlots final {
public:
    // Records what `slot` shows now (nothing: the slot is unused); true when it showed the same offer before.
    [[nodiscard]] bool show(const std::size_t slot, const std::optional<MenuOffer>& offer) {
        if (slot >= shown_.size()) shown_.resize(slot + 1);
        const bool same = offer && shown_[slot] == offer;
        shown_[slot] = offer;
        return same;
    }
private:
    std::vector<std::optional<MenuOffer>> shown_;
};

} // namespace eawr::viewer::galactic
