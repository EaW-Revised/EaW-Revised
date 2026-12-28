// #7456: which menu buttons keep a press in progress when their menu is laid out again.
#include "galactic/menu_slots.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main() {
    using eawr::viewer::galactic::MenuOffer;
    using eawr::viewer::galactic::MenuSlots;
    const MenuOffer first{7, 0, 100, 500}, second{7, 1, 101, 900};
    MenuSlots slots;
    assert(!slots.show(0, first) && !slots.show(1, second)); // the menu opens: nothing was pressed yet
    assert(slots.show(0, first) && slots.show(1, second));   // a republish with the same offers keeps both
    // The first option left the list: slot 0 now sells the second one, which the held press did not choose.
    assert(!slots.show(0, second) && !slots.show(1, {}));
    assert(!slots.show(1, {}) && !slots.show(1, second));    // an unused slot never keeps a press
    auto dearer = second;
    dearer.price += 1;
    assert(!slots.show(1, dearer));                          // the price shown at the press is part of the offer
    auto reopened = dearer;
    reopened.menu = 8;
    assert(!slots.show(1, reopened));                        // so is the menu it was prepared for
    assert(slots.show(1, reopened));
}
