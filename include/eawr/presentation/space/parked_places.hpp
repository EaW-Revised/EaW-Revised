#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace eawr::presentation::space {

// Where a drawn object is, and where the engine was last told it is, each as a bounding sphere (centre xyz, radius).
struct ParkedPlace final {
    std::array<float, 4> now{};
    // An endless radius reaches every view: an object the engine holds no known place for is always sent.
    std::array<float, 4> shown{0.0F, 0.0F, 0.0F, std::numeric_limits<float>::infinity()};
    std::uint32_t slot{}; // its index in the list below + 1; 0 when the engine is up to date
};

// Objects that moved while nobody can see them: the engine is not told until it matters. An object may only wait here
// while neither its real place nor the place the engine still draws it at reaches the view, so a late position can never
// show. `Object` carries a ParkedPlace member named `parking` and must not change its address while it is listed.
template<class Object>
class ParkedPlaces final {
public:
    // The object moved to `now`. True: send its position (it, or its old place, can be seen); false: it waits here.
    template<class Seen>
    [[nodiscard]] bool place(Object& object, const std::array<float, 4>& now, const Seen& seen) {
        object.parking.now = now;
        if (seen(object, now) || seen(object, object.parking.shown)) {
            object.parking.shown = now;
            forget(object);
            return true;
        }
        if (object.parking.slot == 0) {
            waiting_.push_back(&object);
            object.parking.slot = static_cast<std::uint32_t>(waiting_.size());
        }
        return false;
    }

    // The object is sent whatever the view is (its bounds are not known, or it got another mesh).
    void unbound(Object& object) {
        object.parking.shown[3] = std::numeric_limits<float>::infinity();
        forget(object);
    }

    // The view or the light changed: `send` every waiting object that can be seen now.
    template<class Seen, class Send>
    void recheck(const Seen& seen, const Send& send) {
        for (std::size_t index = 0; index < waiting_.size();) {
            Object& object = *waiting_[index];
            if (!seen(object, object.parking.now) && !seen(object, object.parking.shown)) { ++index; continue; }
            object.parking.shown = object.parking.now;
            forget(object); // the last one takes this index
            send(object);
        }
    }

    // The object is up to date, or is about to go.
    void forget(Object& object) {
        if (object.parking.slot == 0) return;
        Object* const last = waiting_.back();
        waiting_[object.parking.slot - 1] = last;
        last->parking.slot = object.parking.slot;
        waiting_.pop_back();
        object.parking.slot = 0;
    }

    [[nodiscard]] std::size_t size() const noexcept { return waiting_.size(); }

private:
    std::vector<Object*> waiting_;
};

} // namespace eawr::presentation::space
