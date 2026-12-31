#include "collection.hpp"
#include "entity_lookup.hpp"

#include "../replay_internal.hpp"
#include "../math/wide.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace eawr::sim::tactical::detail {
namespace {

using math::Fixed;

constexpr std::size_t node_rebuild_links = 16;    // CO-04: a node holding more asks for a rebuild
constexpr std::uint32_t max_split_depth = 17;     // CO-09: no split at this depth or deeper
constexpr std::size_t min_split_links = 4;        // CO-09: fewer links stay in one node
constexpr std::size_t bucket_links = 16;          // CO-09: from this many links, buckets split
constexpr std::int64_t big_extent_raw = 1000 * Fixed::scale; // CO-08: twice the 500-unit radius
constexpr std::uint64_t service_interval_frames = 30;       // CO-07: more than one second

[[nodiscard]] std::int64_t axis_of(const math::Vec3& value, const int axis) noexcept {
    return axis == 0 ? value.x.raw() : axis == 1 ? value.y.raw() : value.z.raw();
}

// CO-02: `inner` lies strictly inside `outer` on every axis.
[[nodiscard]] bool inside(const CullBox& outer, const CullBox& inner) noexcept {
    for (int axis = 0; axis < 3; ++axis) {
        if (!(axis_of(inner.min, axis) > axis_of(outer.min, axis) && axis_of(inner.max, axis) < axis_of(outer.max, axis))) {
            return false;
        }
    }
    return true;
}

// CO-02: the boxes are apart on some axis (touching boxes are not).
[[nodiscard]] bool apart(const CullBox& a, const CullBox& b) noexcept {
    for (int axis = 0; axis < 3; ++axis) {
        if (axis_of(b.min, axis) > axis_of(a.max, axis) || axis_of(b.max, axis) < axis_of(a.min, axis)) return true;
    }
    return false;
}

[[nodiscard]] CullBox merged(const CullBox& a, const CullBox& b) noexcept {
    const auto low = [](const Fixed l, const Fixed r) { return l < r ? l : r; };
    const auto high = [](const Fixed l, const Fixed r) { return l < r ? r : l; };
    return CullBox{{low(a.min.x, b.min.x), low(a.min.y, b.min.y), low(a.min.z, b.min.z)},
        {high(a.max.x, b.max.x), high(a.max.y, b.max.y), high(a.max.z, b.max.z)}};
}

// CO-08: the box grown to 1.1 times its extent about its centre.
[[nodiscard]] CullBox expanded(const CullBox& box) noexcept {
    CullBox result = box;
    const auto grow = [](Fixed& low, Fixed& high) {
        const auto margin = (high.raw() - low.raw()) / 20;
        low = Fixed::from_raw(low.raw() - margin);
        high = Fixed::from_raw(high.raw() + margin);
    };
    grow(result.min.x, result.max.x);
    grow(result.min.y, result.max.y);
    grow(result.min.z, result.max.z);
    return result;
}

void append_box(std::vector<std::uint8_t>& bytes, const CullBox& box) {
    for (const auto& corner : {box.min, box.max}) {
        sim::detail::append_i64(bytes, corner.x.raw());
        sim::detail::append_i64(bytes, corner.y.raw());
        sim::detail::append_i64(bytes, corner.z.raw());
    }
}

// Closed slab intersection in Q24, without division or a model-space transform. Clip to the
// segment before multiplying: every retained numerator is between zero and its denominator.
// Unsigned subtraction also covers coordinates on opposite sides of the signed range.
[[nodiscard]] bool ray_meets(const CullBox& box, const math::Vec3& from, const math::Vec3& to) noexcept {
    // Fast 3-axis AABB reject before any 128-bit slab arithmetic.
    if ((from.x.raw() < to.x.raw() ? to.x.raw() : from.x.raw()) < box.min.x.raw()
        || (from.x.raw() < to.x.raw() ? from.x.raw() : to.x.raw()) > box.max.x.raw()
        || (from.y.raw() < to.y.raw() ? to.y.raw() : from.y.raw()) < box.min.y.raw()
        || (from.y.raw() < to.y.raw() ? from.y.raw() : to.y.raw()) > box.max.y.raw()
        || (from.z.raw() < to.z.raw() ? to.z.raw() : from.z.raw()) < box.min.z.raw()
        || (from.z.raw() < to.z.raw() ? from.z.raw() : to.z.raw()) > box.max.z.raw()) {
        return false;
    }
    struct Fraction { std::uint64_t numerator; std::uint64_t denominator; };
    const auto less = [](const Fraction a, const Fraction b) {
        std::uint64_t lh{}, ll{}, rh{}, rl{};
        math::detail::multiply_64(a.numerator, b.denominator, lh, ll);
        math::detail::multiply_64(b.numerator, a.denominator, rh, rl);
        return lh < rh || (lh == rh && ll < rl);
    };
    const auto distance = [](const std::int64_t high, const std::int64_t low) {
        return static_cast<std::uint64_t>(high) - static_cast<std::uint64_t>(low);
    };
    Fraction enter{0, 1}, leave{1, 1};
    for (int axis = 0; axis < 3; ++axis) {
        const auto start = axis_of(from, axis), end = axis_of(to, axis);
        const auto low = axis_of(box.min, axis), high = axis_of(box.max, axis);
        if (std::max(start, end) < low || std::min(start, end) > high) return false;
        if (start == end) continue;
        Fraction near{0, 1}, far{1, 1};
        if (start < end) {
            const auto denominator = distance(end, start);
            if (start < low) near = {distance(low, start), denominator};
            if (end > high) far = {distance(high, start), denominator};
        } else {
            const auto denominator = distance(start, end);
            if (start > high) near = {distance(start, high), denominator};
            if (end < low) far = {distance(start, low), denominator};
        }
        if (less(enter, near)) enter = near;
        if (less(far, leave)) leave = far;
        if (less(leave, enter)) return false;
    }
    return true;
}

} // namespace

CollectionTree::Link* CollectionTree::Links::find(const EntityId id) noexcept {
    auto* entry = find_entity(entries_, id, [](const Entry& item) { return item.id; });
    return entry != nullptr ? &entry->link : nullptr;
}

CollectionTree::Link* CollectionTree::Links::find_ordered(const EntityId id, std::size_t& cursor) noexcept {
    const auto count = entries_.size();
    auto* data = entries_.data();
    if (cursor < count && data[cursor].id <= id) {
        while (cursor < count && data[cursor].id < id) ++cursor;
        if (cursor < count && data[cursor].id == id) return &data[cursor++].link;
    }
    auto* entry = find_entity(entries_, id, [](const Entry& item) { return item.id; });
    if (entry != nullptr) {
        cursor = static_cast<std::size_t>(entry - data) + 1;
        return &entry->link;
    }
    return nullptr;
}

const CollectionTree::Link* CollectionTree::Links::find(const EntityId id) const noexcept {
    const auto* entry = find_entity(entries_, id, [](const Entry& item) { return item.id; });
    return entry != nullptr ? &entry->link : nullptr;
}

const CollectionTree::Link& CollectionTree::Links::at(const EntityId id) const {
    const auto* link = find(id);
    if (link == nullptr) throw std::out_of_range("collection tree link");
    return *link;
}

CollectionTree::Link& CollectionTree::Links::at(const EntityId id) {
    auto* link = find(id);
    if (link == nullptr) throw std::out_of_range("collection tree link");
    return *link;
}

void CollectionTree::Links::insert_or_assign(const EntityId id, const Link& link) {
    const auto place = entries_.empty() || entries_.back().id < id ? entries_.end()
        : std::lower_bound(entries_.begin(), entries_.end(), id,
            [](const Entry& entry, const EntityId value) { return entry.id < value; });
    if (place != entries_.end() && place->id == id) place->link = link;
    else entries_.insert(place, Entry{id, link});
}

void CollectionTree::Links::erase(const EntityId id) {
    const auto found = std::lower_bound(entries_.begin(), entries_.end(), id,
        [](const Entry& entry, const EntityId value) { return entry.id < value; });
    if (found != entries_.end() && found->id == id) entries_.erase(found);
}

CollectionTree::CollectionTree() : nodes_(1) {}

const CullBox* CollectionTree::bounds(const EntityId id) const noexcept {
    const auto* link = links_.find(id);
    return link != nullptr ? &link->bounds : nullptr;
}

void CollectionTree::attach_link(const std::int32_t node, const EntityId id, Link& link) {
    auto& target = nodes_[static_cast<std::size_t>(node)];
    target.box = merged(target.box, link.bounds);
    link.slot = static_cast<std::uint32_t>(target.links.size());
    target.links.push_back(id);
    target.link_boxes.push_back(link.bounds);
    link.node = node;
}

void CollectionTree::attach(const std::int32_t node, const EntityId id) {
    attach_link(node, id, links_.at(id));
}

// CO-06: the last link takes the leaving link's slot.
void CollectionTree::detach_link(const std::int32_t node, const EntityId id, const Link& link) {
    auto& target = nodes_[static_cast<std::size_t>(node)];
    auto& links = target.links;
    auto& boxes = target.link_boxes;
    std::size_t index = links.size();
    if (link.slot < links.size() && links[link.slot] == id) {
        index = link.slot;
    } else {
        const auto found = std::find(links.begin(), links.end(), id);
        if (found == links.end()) return;
        index = static_cast<std::size_t>(found - links.begin());
    }
    const auto last = links.size() - 1;
    if (index != last) {
        const EntityId swapped = links[last];
        links[index] = swapped;
        boxes[index] = boxes[last];
        if (auto* swapped_link = links_.find(swapped)) swapped_link->slot = static_cast<std::uint32_t>(index);
    }
    links.pop_back();
    boxes.pop_back();
}

void CollectionTree::detach(const std::int32_t node, const EntityId id) {
    const auto* link = links_.find(id);
    if (link != nullptr) {
        detach_link(node, id, *link);
        return;
    }
    auto& target = nodes_[static_cast<std::size_t>(node)];
    auto& links = target.links;
    auto& boxes = target.link_boxes;
    const auto found = std::find(links.begin(), links.end(), id);
    if (found == links.end()) return;
    const auto index = static_cast<std::size_t>(found - links.begin());
    const auto last = links.size() - 1;
    if (index != last) {
        const EntityId swapped = links[last];
        links[index] = swapped;
        boxes[index] = boxes[last];
        if (auto* swapped_link = links_.find(swapped)) swapped_link->slot = static_cast<std::uint32_t>(index);
    }
    links.pop_back();
    boxes.pop_back();
}

// CO-04: the first node, searching the first child's subtree, then the second's, then the node
// itself, whose box holds `bounds` strictly inside; -1 for none.
std::int32_t CollectionTree::containing(const std::int32_t node, const CullBox& bounds) const {
    const auto& current = nodes_[static_cast<std::size_t>(node)];
    std::int32_t found = -1;
    if (current.child[0] >= 0) found = containing(current.child[0], bounds);
    if (found < 0 && current.child[1] >= 0) found = containing(current.child[1], bounds);
    if (found < 0 && inside(current.box, bounds)) found = node;
    return found;
}

void CollectionTree::add(const EntityId id, const CullBox& bounds) {
    links_.insert_or_assign(id, Link{bounds, 0});
    auto node = containing(0, bounds);
    if (node < 0) node = 0;
    attach(node, id);
    if (nodes_[static_cast<std::size_t>(node)].links.size() > node_rebuild_links) need_rebuild_ = true;
}

void CollectionTree::remove(const EntityId id) {
    const auto* link = links_.find(id);
    if (link == nullptr) return;
    detach(link->node, id);
    links_.erase(id);
}

// CO-05: a box that leaves its node's box climbs to the first ancestor holding it (or the root)
// and joins the end of that node's links.
void CollectionTree::moved_link(const EntityId id, Link& link, const CullBox& bounds) {
    link.bounds = bounds;
    auto node = link.node;
    auto& current = nodes_[static_cast<std::size_t>(node)];
    if (inside(current.box, bounds)) {
        current.link_boxes[link.slot] = bounds;
        return;
    }
    ++moved_;
    if (links_.size() < moved_ * 5) need_rebuild_ = true;
    detach_link(node, id, link);
    while (nodes_[static_cast<std::size_t>(node)].parent >= 0) {
        node = nodes_[static_cast<std::size_t>(node)].parent;
        if (inside(nodes_[static_cast<std::size_t>(node)].box, bounds)) break;
    }
    attach_link(node, id, link);
}

void CollectionTree::moved(const EntityId id, const CullBox& bounds) {
    moved_link(id, links_.at(id), bounds);
}

void CollectionTree::moved_ordered(const EntityId id, const CullBox& bounds, std::size_t& cursor) {
    auto* link = links_.find_ordered(id, cursor);
    if (link == nullptr) throw std::out_of_range("collection tree link");
    moved_link(id, *link, bounds);
}

void CollectionTree::service(const std::uint64_t frame) {
    if (!service_due(frame)) return;
    last_service_frame_ = frame;
    rebuild();
}

bool CollectionTree::service_due(const std::uint64_t frame) const noexcept {
    return need_rebuild_ && frame >= last_service_frame_ && frame - last_service_frame_ > service_interval_frames;
}

// CO-08: every link in tree order into the root, the small ones split again (CO-09), the big ones
// after them in the root, every box grown by a tenth.
void CollectionTree::rebuild() {
    std::vector<EntityId> order;
    order.reserve(links_.size());
    const auto gather = [&](const auto& self, const std::int32_t node) -> void {
        const auto& current = nodes_[static_cast<std::size_t>(node)];
        order.insert(order.end(), current.links.begin(), current.links.end());
        for (const auto child : current.child) {
            if (child >= 0) self(self, child);
        }
    };
    gather(gather, 0);
    Node root;
    root.box = nodes_[0].box;
    if (!order.empty()) {
        root.box = links_.at(order.front()).bounds;
        for (const auto id : order) root.box = merged(root.box, links_.at(id).bounds);
    }
    std::vector<EntityId> big;
    for (const auto id : order) {
        const auto& box = links_.at(id).bounds;
        const auto span = std::max({box.max.x.raw() - box.min.x.raw(), box.max.y.raw() - box.min.y.raw(),
            box.max.z.raw() - box.min.z.raw()});
        (span <= big_extent_raw ? root.links : big).push_back(id);
    }
    nodes_.assign(1, std::move(root));
    for (auto& entry : links_) entry.link.node = 0;
    if (!nodes_[0].links.empty()) subdivide(0, nodes_[0].box, 0);
    nodes_[0].links.insert(nodes_[0].links.end(), big.begin(), big.end());
    auto& root_node = nodes_[0];
    root_node.link_boxes.clear();
    root_node.link_boxes.reserve(root_node.links.size());
    for (std::size_t slot = 0; slot < root_node.links.size(); ++slot) {
        auto& link = links_.at(root_node.links[slot]);
        link.node = 0;
        link.slot = static_cast<std::uint32_t>(slot);
        root_node.link_boxes.push_back(link.bounds);
    }
    for (auto& node : nodes_) node.box = expanded(node.box);
    moved_ = 0;
    need_rebuild_ = false;
}

// CO-09: split along the longest axis of `split_box` (the parent's box for a child), the lower
// half of the links by box centre to the first child.
void CollectionTree::subdivide(const std::int32_t node, const CullBox& split_box, const std::uint32_t depth) {
    if (depth >= max_split_depth || nodes_[static_cast<std::size_t>(node)].links.size() < min_split_links) return;
    const auto ex = split_box.max.x.raw() - split_box.min.x.raw();
    const auto ey = split_box.max.y.raw() - split_box.min.y.raw();
    const auto ez = split_box.max.z.raw() - split_box.min.z.raw();
    int axis = 2;
    if (ex > ey && ex > ez) {
        axis = 0;
    } else if (ey > ez) {
        axis = 1;
    }
    auto links = std::move(nodes_[static_cast<std::size_t>(node)].links);
    nodes_[static_cast<std::size_t>(node)].links.clear();
    nodes_[static_cast<std::size_t>(node)].link_boxes.clear();
    const auto key = [&](const EntityId id) {
        const auto& box = links_.at(id).bounds;
        return axis_of(box.min, axis) + axis_of(box.max, axis); // twice the centre
    };
    const auto count = links.size();
    std::array<std::vector<EntityId>, 2> halves;
    if (count < bucket_links) {
        std::stable_sort(links.begin(), links.end(), [&](const EntityId l, const EntityId r) { return key(l) < key(r); });
        for (std::size_t index = 0; index < count; ++index) halves[index < count / 2 ? 0 : 1].push_back(links[index]);
    } else {
        auto low = key(links.front());
        auto high = low;
        for (const auto id : links) {
            low = std::min(low, key(id));
            high = std::max(high, key(id));
        }
        if (high <= low) high = low + 2 * Fixed::scale;
        std::array<std::vector<EntityId>, 16> buckets;
        for (const auto id : links) {
            const auto slot = std::clamp<std::int64_t>((key(id) - low) * 16 / (high - low), 0, 15);
            buckets[static_cast<std::size_t>(slot)].push_back(id);
        }
        std::size_t placed = 0;
        for (const auto& bucket : buckets) {
            for (const auto id : bucket) halves[placed++ < count / 2 ? 0 : 1].push_back(id);
        }
    }
    for (int side = 0; side < 2; ++side) {
        Node child;
        child.parent = node;
        child.box = links_.at(halves[static_cast<std::size_t>(side)].front()).bounds;
        const auto index = static_cast<std::int32_t>(nodes_.size());
        nodes_.push_back(std::move(child));
        nodes_[static_cast<std::size_t>(node)].child[side] = index;
        for (const auto id : halves[static_cast<std::size_t>(side)]) attach(index, id);
        const auto parent_box = nodes_[static_cast<std::size_t>(node)].box;
        subdivide(index, parent_box, depth + 1);
    }
}

void CollectionTree::collect_node(
    const std::int32_t node, const CullBox& query, const bool whole, std::vector<EntityId>& out) const {
    const auto& current = nodes_[static_cast<std::size_t>(node)];
    if (current.links.empty() && current.child[0] < 0 && current.child[1] < 0) return;
    bool all = whole;
    if (!all) {
        if (inside(query, current.box)) {
            all = true;
        } else if (apart(query, current.box)) {
            return;
        }
    }
    if (all) {
        out.insert(out.end(), current.links.begin(), current.links.end());
    } else {
        const auto count = current.links.size();
        const auto* ids = current.links.data();
        const auto* boxes = current.link_boxes.data();
        for (std::size_t i = 0; i < count; ++i) {
            if (!apart(query, boxes[i])) out.push_back(ids[i]);
        }
    }
    for (const auto child : current.child) {
        if (child >= 0) collect_node(child, query, all, out);
    }
}

// CO-03: the tree walk's matches, last found first.
std::vector<EntityId> CollectionTree::collect(const CullBox& query) const {
    std::vector<EntityId> out;
    collect(query, out);
    return out;
}

void CollectionTree::collect(const CullBox& query, std::vector<EntityId>& out) const {
    out.clear();
    collect_node(0, query, false, out);
    std::reverse(out.begin(), out.end());
}

void CollectionTree::ray_node(const std::int32_t node, const math::Vec3& from, const math::Vec3& to,
    std::vector<EntityId>& out) const {
    const auto& current = nodes_[static_cast<std::size_t>(node)];
    if (!ray_meets(current.box, from, to)) return;
    const auto count = current.links.size();
    const auto* ids = current.links.data();
    const auto* boxes = current.link_boxes.data();
    for (std::size_t i = 0; i < count; ++i) {
        if (ray_meets(boxes[i], from, to)) out.push_back(ids[i]);
    }
    for (const auto child : current.child) {
        if (child >= 0) ray_node(child, from, to, out);
    }
}

void CollectionTree::ray_collect(const math::Vec3& from, const math::Vec3& to, std::vector<EntityId>& out) const {
    out.clear();
    ray_node(0, from, to, out);
    std::reverse(out.begin(), out.end());
}

void CollectionTree::append_state(std::vector<std::uint8_t>& bytes) const {
    sim::detail::append_u64(bytes, moved_);
    sim::detail::append_u64(bytes, last_service_frame_);
    sim::detail::append_u32(bytes, need_rebuild_ ? 1U : 0U);
    sim::detail::append_u64(bytes, nodes_.size());
    for (const auto& node : nodes_) {
        append_box(bytes, node.box);
        sim::detail::append_i64(bytes, node.parent);
        sim::detail::append_i64(bytes, node.child[0]);
        sim::detail::append_i64(bytes, node.child[1]);
        sim::detail::append_u64(bytes, node.links.size());
        for (std::size_t i = 0; i < node.links.size(); ++i) {
            sim::detail::append_u64(bytes, node.links[i]);
            append_box(bytes, node.link_boxes[i]);
        }
    }
}

CollectionTree& CollectionTrees::edit(const PlayerId owner, CollectionTrees* const spare) {
    auto& tree = trees_[owner];
    if (!tree) {
        tree = std::make_shared<CollectionTree>();
    } else if (tree.use_count() != 1) {
        std::shared_ptr<CollectionTree> copy;
        if (spare != nullptr) {
            if (const auto kept = spare->trees_.find(owner); kept != spare->trees_.end() && kept->second.use_count() == 1)
                copy = std::move(kept->second);
        }
        if (copy) *copy = *tree; // the nodes, their link lists and the link block keep their memory
        else copy = std::make_shared<CollectionTree>(*tree);
        tree = std::move(copy);
    }
    return *tree;
}

void CollectionTrees::update(const std::vector<Member>& members, const std::uint64_t frame) {
    // Units gone, or now owned by another player, leave their tree first, in ascending ID.
    std::vector<EntityId> gone;
    auto next = members.begin();
    for (const auto& [id, owner] : *owners_) {
        while (next != members.end() && next->id < id) ++next;
        if (next == members.end() || next->id != id || next->owner != owner) gone.push_back(id);
    }
    const auto edit_owners = [&]() -> std::map<EntityId, PlayerId>& {
        if (owners_.use_count() != 1) owners_ = std::make_shared<std::map<EntityId, PlayerId>>(*owners_);
        return *owners_;
    };
    for (const auto id : gone) {
        const auto owner = owners_->at(id);
        edit(owner).remove(id);
        edit_owners().erase(id);
    }
    for (const auto& member : members) {
        if (!owners_->contains(member.id)) {
            edit_owners().emplace(member.id, member.owner);
            edit(member.owner).add(member.id, member.bounds);
        } else if (*trees_.at(member.owner)->bounds(member.id) != member.bounds) {
            edit(member.owner).moved(member.id, member.bounds);
        }
    }
    for (auto& [owner, tree] : trees_) {
        static_cast<void>(owner);
        if (tree->service_due(frame)) edit(owner).service(frame);
    }
}

CollectionTrees::Change CollectionTrees::classify(const Member& member) const {
    const auto owner = owners_->find(member.id);
    if (owner == owners_->end() || owner->second != member.owner) return Change::enter;
    return *trees_.at(member.owner)->bounds(member.id) != member.bounds ? Change::moved : Change::none;
}

void CollectionTrees::update(const std::vector<Member>& members, const std::span<const Change> changes,
    const std::uint64_t frame, CollectionTrees* const spare) {
    // A list that does not pair up with the members is never trusted: the serial update classifies them itself.
    if (changes.size() != members.size()) return update(members, frame);
    // Steady-tick fast path: if every member has unique ascending IDs, none entered (every member
    // already exists in *owners_ with the exact same owner), and counts match, then *owners_ and
    // members are identical sets and no unit left — skip the O(N) std::map scan.
    bool steady_roster = members.size() == owners_->size();
    if (steady_roster) {
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (changes[i] == Change::enter || (i > 0 && members[i].id <= members[i - 1].id)) {
                steady_roster = false;
                break;
            }
        }
    }
    const auto edit_owners = [&]() -> std::map<EntityId, PlayerId>& {
        if (owners_.use_count() != 1) owners_ = std::make_shared<std::map<EntityId, PlayerId>>(*owners_);
        return *owners_;
    };
    if (!steady_roster) {
        // Units gone, or now owned by another player, leave their tree first, in ascending ID.
        std::vector<EntityId> gone;
        auto next = members.begin();
        for (const auto& [id, owner] : *owners_) {
            while (next != members.end() && next->id < id) ++next;
            if (next == members.end() || next->id != id || next->owner != owner) gone.push_back(id);
        }
        for (const auto id : gone) {
            const auto owner = owners_->at(id);
            edit(owner, spare).remove(id);
            edit_owners().erase(id);
        }
    }
    struct OwnerCursor {
        PlayerId owner{};
        CollectionTree* tree{};
        std::size_t cursor{};
    };
    std::array<OwnerCursor, 8> owner_cache{};
    std::size_t owner_cache_size = 0;
    std::size_t last_slot = 0;
    const auto cursor_for = [&](const PlayerId owner) -> OwnerCursor& {
        if (owner_cache_size != 0 && owner_cache[last_slot].owner == owner) return owner_cache[last_slot];
        for (std::size_t i = 0; i < owner_cache_size; ++i) {
            if (owner_cache[i].owner == owner) {
                last_slot = i;
                return owner_cache[i];
            }
        }
        if (owner_cache_size < owner_cache.size()) {
            const auto slot = owner_cache_size++;
            owner_cache[slot] = OwnerCursor{owner, &edit(owner, spare), 0};
            last_slot = slot;
            return owner_cache[slot];
        }
        // More than 8 distinct players: evict slot 0 (cursor resets safely, find_ordered falls back).
        owner_cache[0] = OwnerCursor{owner, &edit(owner, spare), 0};
        last_slot = 0;
        return owner_cache[0];
    };
    for (std::size_t index = 0; index < members.size(); ++index) {
        const auto change = changes[index];
        if (change == Change::none) continue;
        const auto& member = members[index];
        auto& entry = cursor_for(member.owner);
        if (change == Change::enter) {
            edit_owners().emplace(member.id, member.owner);
            entry.tree->add(member.id, member.bounds);
        } else {
            entry.tree->moved_ordered(member.id, member.bounds, entry.cursor);
        }
    }
    for (auto& [owner, tree] : trees_) {
        static_cast<void>(owner);
        if (tree->service_due(frame)) edit(owner, spare).service(frame);
    }
    if (spare != nullptr) spare->trees_.clear();
}

std::vector<EntityId> CollectionTrees::collect(const PlayerId owner, const CullBox& query) const {
    std::vector<EntityId> out;
    collect(owner, query, out);
    return out;
}

void CollectionTrees::collect(const PlayerId owner, const CullBox& query, std::vector<EntityId>& out) const {
    const auto found = trees_.find(owner);
    out.clear();
    if (found != trees_.end()) found->second->collect(query, out);
}

void CollectionTrees::ray_collect(const PlayerId owner, const math::Vec3& from, const math::Vec3& to,
    std::vector<EntityId>& out) const {
    const auto found = trees_.find(owner);
    out.clear();
    if (found != trees_.end()) found->second->ray_collect(from, to, out);
}

bool CollectionTrees::empty() const noexcept { return owners_->empty(); }

void CollectionTrees::append_state(std::vector<std::uint8_t>& bytes) const {
    sim::detail::append_u64(bytes, trees_.size());
    for (const auto& [owner, tree] : trees_) {
        sim::detail::append_u64(bytes, owner);
        tree->append_state(bytes);
    }
}

} // namespace eawr::sim::tactical::detail
