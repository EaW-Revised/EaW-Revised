#include "eawr/presentation/ui/occlusion_gate.hpp"

#include <algorithm>
#include <cmath>

namespace eawr::presentation::ui {
namespace {

constexpr float cell_size = 128.0F; // of the search grid: half a segment

[[nodiscard]] bool finite(const Vec3f& value) noexcept {
    return std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]);
}

[[nodiscard]] std::uint32_t clamped_cell(const float value, const std::uint32_t count) noexcept {
    return static_cast<std::uint32_t>(std::clamp(std::floor(value / cell_size), 0.0F, static_cast<float>(count - 1U)));
}

} // namespace

void OcclusionGate::set_ground(Ground ground) {
    ground_ = std::move(ground);
    const std::size_t vertices = static_cast<std::size_t>(ground_.width) * ground_.height;
    if (vertices == 0 || vertices != ground_.heights.size() || !std::isfinite(ground_.spacing) || ground_.spacing <= 0.0F)
        ground_ = {};
    const auto cells = [this](const std::uint32_t count) {
        return count == 0 ? 0U : static_cast<std::uint32_t>(static_cast<float>(count) * ground_.spacing / cell_size) + 1U;
    };
    columns_ = cells(ground_.width);
    rows_ = cells(ground_.height);
    scenery_ = {};
    moving_ = {};
    scenery_.cells.resize(static_cast<std::size_t>(columns_) * rows_);
    moving_.cells.resize(scenery_.cells.size());
    answered_.assign(ground_.heights.size(), 0U);
    answers_.assign(ground_.heights.size(), 0U);
    eye_.reset();
    frame_ = segment_ = 0;
    segments_ = 0;
}

void OcclusionGate::set_scenery(std::vector<Blocker> scenery) {
    clear(scenery_);
    for (Blocker& blocker : scenery) insert(scenery_, std::move(blocker));
}

void OcclusionGate::begin_frame(const Vec3f& eye) {
    clear(moving_);
    eye_ = finite(eye) ? std::optional(eye) : std::nullopt;
    if (++frame_ == 0) { // the counter went round: no old answer may look like one of this frame
        std::fill(answered_.begin(), answered_.end(), 0U);
        frame_ = 1;
    }
}

void OcclusionGate::add(Blocker blocker) { insert(moving_, std::move(blocker)); }

OcclusionGate::CellRange OcclusionGate::cells_of(const Vec3f& low, const Vec3f& high) const noexcept {
    return {clamped_cell(low[0], columns_), clamped_cell(low[1], rows_), clamped_cell(high[0], columns_),
            clamped_cell(high[1], rows_)};
}

void OcclusionGate::insert(Field& field, Blocker blocker) {
    if (field.cells.empty() || !blocker.mesh || blocker.mesh->triangles.empty()) return;
    Volume volume;
    const auto& m = blocker.model_to_world;
    for (std::size_t row = 0; row < 3; ++row) {
        float centre = m[row * 4 + 3], half = 0.0F;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            centre += m[row * 4 + axis] * 0.5F * (blocker.mesh->low[axis] + blocker.mesh->high[axis]);
            half += std::abs(m[row * 4 + axis]) * 0.5F * (blocker.mesh->high[axis] - blocker.mesh->low[axis]);
        }
        half += 1.0e-4F * (std::abs(centre) + half); // room for the rounding of the exact test
        volume.low[row] = centre - half;
        volume.high[row] = centre + half;
    }
    if (!finite(volume.low) || !finite(volume.high)) return;
    volume.blocker = std::move(blocker);
    const auto index = static_cast<std::uint32_t>(field.volumes.size());
    const CellRange range = cells_of(volume.low, volume.high);
    field.volumes.push_back(std::move(volume));
    for (std::uint32_t y = range.y0; y <= range.y1; ++y) {
        for (std::uint32_t x = range.x0; x <= range.x1; ++x) {
            auto& cell = field.cells[static_cast<std::size_t>(y) * columns_ + x];
            if (cell.empty()) field.used.push_back(y * columns_ + x);
            cell.push_back(index);
        }
    }
}

void OcclusionGate::clear(Field& field) { // keeps the room of the lists: a frame allocates nothing once warm
    for (const std::uint32_t cell : field.used) field.cells[cell].clear();
    field.used.clear();
    field.volumes.clear();
}

bool OcclusionGate::meets(Field& field, const PickRay& segment, const Vec3f& low, const Vec3f& high) {
    const CellRange range = cells_of(low, high);
    for (std::uint32_t y = range.y0; y <= range.y1; ++y) {
        for (std::uint32_t x = range.x0; x <= range.x1; ++x) {
            for (const std::uint32_t index : field.cells[static_cast<std::size_t>(y) * columns_ + x]) {
                Volume& volume = field.volumes[index];
                if (volume.asked == segment_) continue;
                volume.asked = segment_;
                bool apart = false;
                for (std::size_t axis = 0; axis < 3; ++axis)
                    apart = apart || volume.low[axis] > high[axis] || volume.high[axis] < low[axis];
                if (apart) continue;
                const auto at = mesh_contact(segment, volume.blocker.model_to_world, *volume.blocker.mesh);
                if (at && *at <= 1.0) return true;
            }
        }
    }
    return false;
}

bool OcclusionGate::vertex_open(std::int64_t x, std::int64_t y) {
    x = std::clamp<std::int64_t>(x, 0, static_cast<std::int64_t>(ground_.width) - 1);
    y = std::clamp<std::int64_t>(y, 0, static_cast<std::int64_t>(ground_.height) - 1);
    const std::size_t vertex = static_cast<std::size_t>(y) * ground_.width + static_cast<std::size_t>(x);
    if (answered_[vertex] == frame_) return answers_[vertex] != 0;
    PickRay segment;
    segment.origin = {static_cast<float>(x) * ground_.spacing, static_cast<float>(y) * ground_.spacing,
                      ground_.heights[vertex] + lift};
    Vec3f towards{};
    float length = 0.0F;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        towards[axis] = (*eye_)[axis] - segment.origin[axis];
        length += towards[axis] * towards[axis];
    }
    length = std::sqrt(length);
    bool open = false;
    if (std::isfinite(length) && length > 0.0F) {
        Vec3f low{}, high{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            segment.direction[axis] = towards[axis] / length * ray_length; // so the ray parameter 1 is the far end
            const float end = segment.origin[axis] + segment.direction[axis];
            low[axis] = std::min(segment.origin[axis], end);
            high[axis] = std::max(segment.origin[axis], end);
        }
        if (++segment_ == 0) { // the counter went round
            for (Field* field : {&scenery_, &moving_}) for (Volume& volume : field->volumes) volume.asked = 0;
            segment_ = 1;
        }
        ++segments_;
        open = meets(scenery_, segment, low, high) || meets(moving_, segment, low, high);
    }
    answered_[vertex] = frame_;
    answers_[vertex] = open ? 1U : 0U;
    return open;
}

bool OcclusionGate::open(const Vec3f& position) {
    if (!eye_ || ground_.heights.empty() || !finite(position)) return false;
    const auto nearest = [this](const float value, const std::uint32_t count) {
        return static_cast<std::int64_t>(std::clamp(std::floor(value / ground_.spacing + 0.5F), 0.0F,
            static_cast<float>(count - 1U)));
    };
    const std::int64_t x = nearest(position[0], ground_.width), y = nearest(position[1], ground_.height);
    return vertex_open(x, y) || vertex_open(x + 1, y) || vertex_open(x, y + 1) || vertex_open(x - 1, y)
        || vertex_open(x, y - 1);
}

} // namespace eawr::presentation::ui
