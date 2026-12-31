#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/damage.hpp"

#include "../math/wide.hpp"
#include "tactical_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <numeric>
#include <string>
#include <utility>
#include <type_traits>

// Projectile collision with a type's meshes (#536, docs/behaviour/space-damage.md DG-36): a tree
// of boxes over each mesh's triangles, and an exact segment test in the unit's frame.
namespace eawr::sim::tactical {
namespace {

using math::Fixed;

constexpr std::uint32_t leaf_size = 4;

[[nodiscard]] std::int64_t component(const math::Vec3& point, const std::size_t axis) noexcept {
    return axis == 0 ? point.x.raw() : axis == 1 ? point.y.raw() : point.z.raw();
}

struct Build {
    std::vector<CollisionTriangle> source;
    std::vector<std::uint32_t> order;
    std::vector<CollisionNode> nodes;

    // The box around triangles order[first, first + count).
    void bound(CollisionNode& node, const std::uint32_t first, const std::uint32_t count) const {
        std::array<std::int64_t, 3> low{};
        std::array<std::int64_t, 3> high{};
        low.fill(std::numeric_limits<std::int64_t>::max());
        high.fill(std::numeric_limits<std::int64_t>::min());
        for (std::uint32_t index = first; index < first + count; ++index) {
            const auto& triangle = source[order[index]];
            for (const auto* corner : {&triangle.a, &triangle.b, &triangle.c}) {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    low[axis] = std::min(low[axis], component(*corner, axis));
                    high[axis] = std::max(high[axis], component(*corner, axis));
                }
            }
        }
        node.min = {Fixed::from_raw(low[0]), Fixed::from_raw(low[1]), Fixed::from_raw(low[2])};
        node.max = {Fixed::from_raw(high[0]), Fixed::from_raw(high[1]), Fixed::from_raw(high[2])};
    }

    [[nodiscard]] std::int64_t centre(const std::uint32_t triangle, const std::size_t axis) const noexcept {
        const auto& t = source[triangle];
        return component(t.a, axis) + component(t.b, axis) + component(t.c, axis); // three times the centre
    }

    // Builds the node for order[first, first + count) at `slot`; its children follow it.
    void split(const std::uint32_t slot, const std::uint32_t first, const std::uint32_t count) {
        bound(nodes[slot], first, count);
        if (count <= leaf_size) {
            nodes[slot].first = first;
            nodes[slot].count = count;
            return;
        }
        std::size_t axis = 0;
        std::int64_t longest = -1;
        for (std::size_t candidate = 0; candidate < 3; ++candidate) {
            const auto extent = component(nodes[slot].max, candidate) - component(nodes[slot].min, candidate);
            if (extent > longest) {
                longest = extent;
                axis = candidate;
            }
        }
        const auto begin = order.begin() + first;
        std::stable_sort(begin, begin + count, [&](const std::uint32_t left, const std::uint32_t right) {
            return centre(left, axis) < centre(right, axis);
        });
        const auto half = count / 2;
        const auto left = static_cast<std::uint32_t>(nodes.size());
        nodes.emplace_back();
        split(left, first, half);
        const auto right = static_cast<std::uint32_t>(nodes.size());
        nodes.emplace_back();
        split(right, first + half, count - half);
        nodes[slot].first = left;
        nodes[slot].second = right;
        nodes[slot].count = 0;
    }
};

// DG-36: mesh coordinates normalize to <= 2^17, endpoints to <= 2^18.
// Edges are <= 2^18, delta <= 2^19, and (start-a) <= 3*2^17.
// Each determinant is a sum of six triple products, bounded by
// 6*(3*2^17)*2^19*2^18 < 2^59. Box fraction products are < 2^40.
// The adaptive quantum preserves these bounds through exponent 6 (2^18 units).
constexpr int grid_shift = math::Fixed::fractional_bits - 5;
constexpr std::int64_t max_local = std::int64_t{2 * max_mesh_extent} << 5;

[[nodiscard]] std::int64_t grid(const std::int64_t raw) noexcept {
    constexpr std::int64_t half = std::int64_t{1} << (grid_shift - 1);
    return raw >= 0 ? (raw + half) >> grid_shift : -((-raw + half) >> grid_shift);
}

struct Point {
    std::int64_t x{};
    std::int64_t y{};
    std::int64_t z{};
};

[[nodiscard]] Point grid(const math::Vec3& value) noexcept {
    return {grid(value.x.raw()), grid(value.y.raw()), grid(value.z.raw())};
}
template <bool Base>
[[nodiscard]] Point mesh_grid(const math::Vec3& value, const std::uint8_t exponent) noexcept {
    if constexpr (Base) {
        return grid(value);
    } else {
        const auto shift = grid_shift + exponent;
        const auto half = std::uint64_t{1} << (shift - 1);
        const auto rounded = [=](const Fixed coordinate) {
            const auto raw = coordinate.raw();
            const auto magnitude = raw >= 0 ? static_cast<std::uint64_t>(raw) : std::uint64_t{0} - static_cast<std::uint64_t>(raw);
            const auto result = static_cast<std::int64_t>((magnitude + half) >> shift);
            return raw >= 0 ? result : -result;
        };
        return {rounded(value.x), rounded(value.y), rounded(value.z)};
    }
}
[[nodiscard]] Point minus(const Point& a, const Point& b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
[[nodiscard]] Point cross(const Point& a, const Point& b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
[[nodiscard]] std::int64_t dot(const Point& a, const Point& b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
[[nodiscard]] std::int64_t get(const Point& p, const std::size_t axis) noexcept {
    return axis == 0 ? p.x : axis == 1 ? p.y : p.z;
}

// A fraction numerator / denominator with 0 <= numerator and 0 < denominator.
struct Fraction {
    std::int64_t numerator{};
    std::int64_t denominator{1};
};

// Exact: a < b.
[[nodiscard]] bool less(const Fraction& a, const Fraction& b) noexcept {
    namespace wide = math::detail;
    const auto left = wide::multiply_u64(static_cast<std::uint64_t>(a.numerator), static_cast<std::uint64_t>(b.denominator));
    const auto right = wide::multiply_u64(static_cast<std::uint64_t>(b.numerator), static_cast<std::uint64_t>(a.denominator));
    return wide::compare(left, right) < 0;
}

// Whether the segment p + s d, s in [0, 1], meets the box; exact on the grid.
[[nodiscard]] bool meets_box(const Point& p, const Point& d, const Point& low, const Point& high) noexcept {
    // enter and leave as fractions with positive denominators; the numerators may be negative.
    std::int64_t enter_n = 0;
    std::int64_t enter_d = 1;
    std::int64_t leave_n = 1;
    std::int64_t leave_d = 1;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto start = get(p, axis);
        const auto delta = get(d, axis);
        const auto lo = get(low, axis);
        const auto hi = get(high, axis);
        if (delta == 0) {
            if (start < lo || start > hi) return false;
            continue;
        }
        std::int64_t near_n = delta > 0 ? lo - start : start - hi;
        std::int64_t far_n = delta > 0 ? hi - start : start - lo;
        const auto den = delta > 0 ? delta : -delta;
        // enter = max(enter, near), leave = min(leave, far): |numerators| and denominators < 2^20.
        if (near_n * enter_d > enter_n * den) {
            enter_n = near_n;
            enter_d = den;
        }
        if (far_n * leave_d < leave_n * den) {
            leave_n = far_n;
            leave_d = den;
        }
        if (enter_n * leave_d > leave_n * enter_d) return false;
    }
    return true;
}

// The segment's entry into the triangle, both faces; nothing when it misses or runs parallel.
[[nodiscard]] std::optional<Fraction> meets_triangle(const Point& p, const Point& d, const Point& a, const Point& b,
    const Point& c) noexcept {
    const auto e1 = minus(b, a);
    const auto e2 = minus(c, a);
    const auto pvec = cross(d, e2);
    auto det = dot(e1, pvec);
    if (det == 0) return std::nullopt;
    const auto s = minus(p, a);
    auto u = dot(s, pvec);
    const auto qvec = cross(s, e1);
    auto v = dot(d, qvec);
    auto t = dot(e2, qvec);
    if (det < 0) {
        det = -det;
        u = -u;
        v = -v;
        t = -t;
    }
    if (u < 0 || v < 0 || u > det - v || t < 0 || t > det) return std::nullopt;
    return Fraction{t, det};
}

// floor(fraction x 2^24) for 0 <= numerator <= denominator < 2^62.
[[nodiscard]] Fixed to_fixed(const Fraction& fraction) noexcept {
    if (fraction.numerator >= fraction.denominator) return Fixed::from_raw(Fixed::scale);
    std::uint64_t remainder = static_cast<std::uint64_t>(fraction.numerator);
    const auto denominator = static_cast<std::uint64_t>(fraction.denominator);
    std::int64_t result = 0;
    for (int bit = 0; bit < Fixed::fractional_bits; ++bit) {
        remainder <<= 1;
        result <<= 1;
        if (remainder >= denominator) {
            remainder -= denominator;
            result |= 1;
        }
    }
    return Fixed::from_raw(result);
}

} // namespace

std::uint8_t collision_grid_exponent(const CollisionBox& bounds) noexcept {
    std::int64_t limit = max_mesh_extent * Fixed::scale;
    for (std::uint8_t exponent = 0; exponent <= 6; ++exponent, limit *= 2) {
        bool fits = true;
        for (const auto* point : {&bounds.min, &bounds.max})
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const auto raw = component(*point, axis);
                fits = fits && raw >= -limit && raw <= limit;
            }
        if (fits) return exponent;
    }
    return 7; // outside the checked domain; validate_combat supplies the diagnostic
}

CollisionMesh collision_mesh(std::vector<CollisionTriangle> triangles, const std::uint32_t hardpoint,
    const std::uint32_t source_hardpoint, const bool shield) {
    CollisionMesh mesh;
    mesh.hardpoint = hardpoint;
    mesh.source_hardpoint = source_hardpoint;
    mesh.shield = shield;
    if (triangles.empty()) return mesh;
    Build build;
    build.source = std::move(triangles);
    build.order.resize(build.source.size());
    std::iota(build.order.begin(), build.order.end(), 0U);
    build.nodes.emplace_back();
    build.split(0, 0, static_cast<std::uint32_t>(build.source.size()));
    build.nodes.shrink_to_fit(); // the tree never grows again
    mesh.nodes = std::move(build.nodes);
    mesh.grid_exponent = collision_grid_exponent({mesh.nodes[0].min, mesh.nodes[0].max});
    std::vector<CollisionTriangle> ordered;
    ordered.reserve(build.order.size());
    for (const auto index : build.order) ordered.push_back(build.source[index]);
    mesh.triangles = std::move(ordered);
    return mesh;
}

namespace {

// FD-10 look-aheads can be much longer than projectile steps. Clip only those queries
// to a cube strictly outside the admitted mesh before grid determinants are evaluated.
// Its faces cannot be model surfaces, so clipping preserves the open-endpoint policy.
core::Result<std::optional<std::pair<math::Vec3, math::Vec3>>> clip_model_look(
    const math::Vec3& from, const math::Vec3& to, const std::uint8_t exponent) {
    using Out = core::Result<std::optional<std::pair<math::Vec3, math::Vec3>>>;
    const auto extent = (max_mesh_extent * 3 / 2) * (std::int64_t{1} << exponent) * Fixed::scale;
    const Fixed low = Fixed::from_raw(-extent), high = Fixed::from_raw(extent);
    const CollisionBox guard{{low, low, low}, {high, high, high}};
    const auto identity = math::identity_matrix();
    auto entry = segment_enters_box(guard, identity, from, to);
    if (!entry) return Out::failure(entry.error());
    if (!entry.value()) return Out::success(std::nullopt);
    auto reverse = segment_enters_box(guard, identity, to, from);
    if (!reverse) return Out::failure(reverse.error());
    if (!reverse.value()) return Out::success(std::nullopt);
    const auto point = [&](const math::Vec3& start, const math::Vec3& end, const Fixed share) -> core::Result<math::Vec3> {
        const std::array<Fixed, 3> a{start.x, start.y, start.z}, b{end.x, end.y, end.z};
        std::array<Fixed, 3> result{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            auto delta = math::subtract(b[axis], a[axis]);
            if (!delta) return core::Result<math::Vec3>::failure(delta.error());
            auto part = math::multiply(delta.value(), share);
            if (!part) return core::Result<math::Vec3>::failure(part.error());
            auto placed = math::add(a[axis], part.value());
            if (!placed) return core::Result<math::Vec3>::failure(placed.error());
            result[axis] = placed.value();
        }
        return core::Result<math::Vec3>::success({result[0], result[1], result[2]});
    };
    auto start = point(from, to, *entry.value());
    auto end = point(to, from, *reverse.value());
    if (!start) return Out::failure(start.error());
    if (!end) return Out::failure(end.error());
    return Out::success(std::pair{start.value(), end.value()});
}

// Trees built by collision_mesh halve a uint32 triangle count at every split, so
// at most 32 sibling nodes are pending. Use inline storage with a rare heap overflow fallback.
class ModelStack final {
public:
    void assign(std::size_t, std::uint32_t root) {
        overflow_.clear();
        size_ = 1;
        values_[0] = root;
    }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0 && overflow_.empty(); }
    [[nodiscard]] std::uint32_t back() const {
        return !overflow_.empty() ? overflow_.back() : values_[size_ - 1];
    }
    void pop_back() {
        if (!overflow_.empty()) overflow_.pop_back();
        else --size_;
    }
    void push_back(std::uint32_t value) {
        if (overflow_.empty() && size_ < capacity) values_[size_++] = value;
        else overflow_.push_back(value);
    }
private:
    // One pending sibling per halving split, plus the current node (collision_mesh).
    static constexpr std::size_t capacity = 64;
    static_assert(capacity >= std::numeric_limits<std::uint32_t>::digits + 1);
    std::array<std::uint32_t, capacity> values_; // written by assign/push before it is read
    std::size_t size_{};
    std::vector<std::uint32_t> overflow_;
};

// DG-36: preserve the complete original query kernel for all existing admitted content.
template <bool Model, typename Enabled>
core::Result<std::optional<MeshHit>> constant_grid_segment_hits(std::span<const CollisionMesh> meshes,
    const Enabled& enabled, const math::Mat3x4& transform, const math::Vec3& from,
    const math::Vec3& to, MeshCollisionWork* work) {
    constexpr bool open_segment = Model;
    using Out = core::Result<std::optional<MeshHit>>;
    const auto& m = transform.rows;
    const math::Vec3 origin{m[0][3], m[1][3], m[2][3]};
    std::optional<core::Diagnostic> error;
    // Model-space coordinates: the rotation's columns are the model axes in the world.
    const auto local = [&](const math::Vec3& point) {
        const auto sub = [&](const Fixed a, const Fixed b) {
            auto value = math::subtract(a, b);
            if (!value) {
                if (!error) error = value.error();
                return Fixed{};
            }
            return value.value();
        };
        const math::Vec3 delta{sub(point.x, origin.x), sub(point.y, origin.y), sub(point.z, origin.z)};
        std::array<Fixed, 3> result{};
        for (std::size_t column = 0; column < 3; ++column) {
            auto value = math::dot(math::Vec3{m[0][column], m[1][column], m[2][column]}, delta);
            if (!value) {
                if (!error) error = value.error();
            } else {
                result[column] = value.value();
            }
        }
        return math::Vec3{result[0], result[1], result[2]};
    };
    const auto local_start = local(from), local_end = local(to);
    auto start = grid(local_start);
    auto end = grid(local_end);
    if (error) return Out::failure(*error);
    bool within = true;
    for (const auto value : {start.x, start.y, start.z, end.x, end.y, end.z}) {
        within = within && value >= -max_local && value <= max_local;
    }
    if (!within) {
        if (!open_segment) return Out::success(std::nullopt); // unchanged projectile step domain
        auto clipped = clip_model_look(local_start, local_end, 0);
        if (!clipped) return Out::failure(clipped.error());
        if (!clipped.value()) return Out::success(std::nullopt);
        start = grid(clipped.value()->first); end = grid(clipped.value()->second);
    }
    const auto delta = minus(end, start);
    std::optional<Fraction> best;
    std::size_t best_mesh = 0;
    ModelStack stack;
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        const auto& mesh = meshes[index];
        if (mesh.nodes.empty() || !enabled(index)) continue;
        const auto* const nodes = mesh.nodes.data();
        const auto* const triangles = mesh.triangles.data();
        if (work != nullptr) ++work->meshes;
        stack.assign(1, 0);
        while (!stack.empty()) {
            const auto& node = nodes[stack.back()];
            stack.pop_back();
            if (work != nullptr) ++work->boxes;
            if (!meets_box(start, delta, grid(node.min), grid(node.max))) continue;
            if (node.count == 0) {
                stack.push_back(node.second);
                stack.push_back(node.first);
                continue;
            }
            for (std::uint32_t t = node.first; t < node.first + node.count; ++t) {
                const auto& triangle = triangles[t];
                if (work != nullptr) ++work->triangles;
                const auto hit = meets_triangle(start, delta, grid(triangle.a), grid(triangle.b), grid(triangle.c));
                if (open_segment && hit && hit->numerator > 0 && hit->numerator < hit->denominator)
                    return Out::success(MeshHit{to_fixed(*hit), index}); // FD-10 needs presence only
                // The first along the segment; on a tie the earlier mesh, then the triangle met first.
                if (hit && (!open_segment || (hit->numerator > 0 && hit->numerator < hit->denominator))
                    && (!best || less(*hit, *best))) {
                    best = hit;
                    best_mesh = index;
                }
            }
        }
    }
    if (!best) return Out::success(std::nullopt);
    return Out::success(MeshHit{to_fixed(*best), best_mesh});
}

template <bool Model, typename Enabled>
core::Result<std::optional<MeshHit>> adaptive_grid_segment_hits(std::span<const CollisionMesh> meshes,
    const Enabled& enabled, const math::Mat3x4& transform, const math::Vec3& from,
    const math::Vec3& to, MeshCollisionWork* work) {
    constexpr bool open_segment = Model;
    using Out = core::Result<std::optional<MeshHit>>;
    const auto& m = transform.rows;
    const math::Vec3 origin{m[0][3], m[1][3], m[2][3]};
    std::optional<core::Diagnostic> error;
    // Model-space coordinates: the rotation's columns are the model axes in the world.
    const auto local = [&](const math::Vec3& point) {
        const auto sub = [&](const Fixed a, const Fixed b) {
            auto value = math::subtract(a, b);
            if (!value) {
                if (!error) error = value.error();
                return Fixed{};
            }
            return value.value();
        };
        const math::Vec3 delta{sub(point.x, origin.x), sub(point.y, origin.y), sub(point.z, origin.z)};
        std::array<Fixed, 3> result{};
        for (std::size_t column = 0; column < 3; ++column) {
            auto value = math::dot(math::Vec3{m[0][column], m[1][column], m[2][column]}, delta);
            if (!value) {
                if (!error) error = value.error();
            } else {
                result[column] = value.value();
            }
        }
        return math::Vec3{result[0], result[1], result[2]};
    };
    const auto local_start = local(from);
    const auto local_end = local(to);
    if (error) return Out::failure(*error);
    Point start, end, delta;
    std::uint8_t cached_exponent = 255;
    bool within = false;
    std::optional<Fraction> best;
    std::size_t best_mesh = 0;
    ModelStack stack;
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        const auto& mesh = meshes[index];
        if (mesh.nodes.empty() || !enabled(index)) continue;
        // A malformed cache must never reach an unchecked shift.
        if (mesh.grid_exponent > 6) continue;
        const auto* const nodes = mesh.nodes.data();
        const auto* const triangles = mesh.triangles.data();
        const auto visit = [&]<bool Base>() {
            const auto quantize = [&](const math::Vec3& point) { return mesh_grid<Base>(point, mesh.grid_exponent); };
            if (cached_exponent != mesh.grid_exponent) {
                // Reuse endpoint rounding while consecutive admitted meshes share a grid.
                start = quantize(local_start);
                end = quantize(local_end);
                delta = minus(end, start);
                within = true;
                for (const auto value : {start.x, start.y, start.z, end.x, end.y, end.z})
                    within = within && value >= -max_local && value <= max_local;
                if (!within && open_segment) {
                    auto clipped = clip_model_look(local_start, local_end, mesh.grid_exponent);
                    if (!clipped) { error = clipped.error(); return; }
                    if (clipped.value()) {
                        start = quantize(clipped.value()->first); end = quantize(clipped.value()->second);
                        delta = minus(end, start); within = true;
                    }
                }
                cached_exponent = mesh.grid_exponent;
            }
            if (!within) return;
            if (work != nullptr) ++work->meshes;
            stack.assign(1, 0);
            while (!stack.empty()) {
                const auto& node = nodes[stack.back()];
                stack.pop_back();
                if (work != nullptr) ++work->boxes;
                if (!meets_box(start, delta, quantize(node.min), quantize(node.max))) continue;
                if (node.count == 0) {
                    stack.push_back(node.second);
                    stack.push_back(node.first);
                    continue;
                }
                for (std::uint32_t t = node.first; t < node.first + node.count; ++t) {
                    const auto& triangle = triangles[t];
                    if (work != nullptr) ++work->triangles;
                    const auto hit = meets_triangle(start, delta, quantize(triangle.a), quantize(triangle.b), quantize(triangle.c));
                    // The first along the segment; on a tie the earlier mesh, then the triangle met first.
                    if (hit && (!open_segment || (hit->numerator > 0 && hit->numerator < hit->denominator))
                        && (!best || less(*hit, *best))) {
                        best = hit;
                        best_mesh = index;
                    }
                }
            }
        };
        if (mesh.grid_exponent == 0) visit.template operator()<true>();
        else visit.template operator()<false>();
        if (error) return Out::failure(*error);
        if (open_segment && best) return Out::success(MeshHit{to_fixed(*best), best_mesh});
    }
    if (!best) return Out::success(std::nullopt);
    return Out::success(MeshHit{to_fixed(*best), best_mesh});
}

} // namespace

core::Result<std::optional<MeshHit>> segment_hits_meshes(std::span<const CollisionMesh> meshes,
    const std::function<bool(std::size_t)>& enabled, const math::Mat3x4& transform, const math::Vec3& from,
    const math::Vec3& to, MeshCollisionWork* work) {
    // One exponent comparison per mesh; the old kernel has no adaptive traversal branches.
    if (std::all_of(meshes.begin(), meshes.end(), [](const CollisionMesh& mesh) { return mesh.grid_exponent == 0; }))
        return constant_grid_segment_hits<false>(meshes, enabled, transform, from, to, work);
    return adaptive_grid_segment_hits<false>(meshes, enabled, transform, from, to, work);
}


core::Result<std::optional<ModelCollisionHit>> segment_hits_model(const CollisionBox* box,
    std::span<const CollisionMesh> meshes, const ModelCollisionFilter enabled,
    const math::Mat3x4& transform, const math::Vec3& from, const math::Vec3& to, MeshCollisionWork* work) {
    using Out = core::Result<std::optional<ModelCollisionHit>>;
    if (box != nullptr) {
        // A point query distinguishes containment from an outside entry rounded to zero.
        auto inside = segment_enters_box(*box, transform, from, from);
        if (!inside) return Out::failure(inside.error());
        if (inside.value()) return Out::success(ModelCollisionHit{true});
        auto hit = segment_enters_box(*box, transform, from, to);
        if (!hit) return Out::failure(hit.error());
        if (!hit.value() || hit.value()->raw() >= math::Fixed::scale) return Out::success(std::nullopt);
        return Out::success(ModelCollisionHit{false});
    }
    const bool base = std::all_of(meshes.begin(), meshes.end(),
        [](const CollisionMesh& mesh) { return mesh.grid_exponent == 0; });
    auto hit = base ? constant_grid_segment_hits<true>(meshes, enabled, transform, from, to, work)
                    : adaptive_grid_segment_hits<true>(meshes, enabled, transform, from, to, work);
    if (!hit) return Out::failure(hit.error());
    if (!hit.value()) return Out::success(std::nullopt);
    return Out::success(ModelCollisionHit{false});
}

} // namespace eawr::sim::tactical
