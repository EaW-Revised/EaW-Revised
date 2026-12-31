#include "eawr/presentation/ui/build_tray_queue.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace eawr::presentation::ui::build_tray {
namespace {

// GBT-23, project presentation values (shell units): half a queue slot, the deepest a light cell reaches and the least
// worth drawing.
constexpr float half_slot = 27.0F;
constexpr float light_depth = 32.0F;
constexpr float least_light_depth = 4.0F;

// Shadow shaping, pixels: how far the art grows, the blur's sigma, the soft edge of the "something behind" mask and the
// strongest alpha.
constexpr int shadow_grow = 3;
constexpr float shadow_sigma = 2.0F;
constexpr float mask_sigma = 4.0F;
constexpr float shadow_strength = 0.95F;

using Plane = std::vector<float>;

// A separable Gaussian blur of a width x height plane; samples outside the plane are zero.
Plane blur(const Plane& input, const int width, const int height, const float sigma) {
    const int radius = static_cast<int>(std::ceil(3.0F * sigma));
    std::vector<float> kernel(static_cast<std::size_t>(2 * radius + 1));
    float sum{};
    for (int offset = -radius; offset <= radius; ++offset) {
        const float weight = std::exp(-static_cast<float>(offset * offset) / (2.0F * sigma * sigma));
        kernel[static_cast<std::size_t>(offset + radius)] = weight;
        sum += weight;
    }
    for (float& weight : kernel) weight /= sum;
    const auto pass = [&](const Plane& from, const bool across) {
        Plane to(from.size(), 0.0F);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                float value{};
                for (int offset = -radius; offset <= radius; ++offset) {
                    const int sx = across ? x + offset : x;
                    const int sy = across ? y : y + offset;
                    if (sx < 0 || sx >= width || sy < 0 || sy >= height) continue;
                    value += kernel[static_cast<std::size_t>(offset + radius)] * from[static_cast<std::size_t>(sy * width + sx)];
                }
                to[static_cast<std::size_t>(y * width + x)] = value;
            }
        }
        return to;
    };
    return pass(pass(input, true), false);
}

} // namespace

std::vector<QueueRun> queue_runs(const std::span<const QueueKey> queue, const bool stacked) {
    std::vector<QueueRun> runs;
    for (std::size_t index = 0; index < queue.size(); ++index) {
        if (stacked && !runs.empty()) {
            const auto& previous = queue[index - 1];
            if (previous.type == queue[index].type && previous.builder == queue[index].builder
                && previous.station == queue[index].station) {
                ++runs.back().count;
                continue;
            }
        }
        runs.push_back({index, 1});
    }
    return runs;
}

std::vector<QueueItem> queue_items(const std::span<const QueueRun> runs, const std::size_t slots) {
    std::vector<QueueItem> items;
    if (slots == 0) return items;
    const bool overflow = runs.size() > slots;
    const std::size_t shown = overflow ? slots - 1 : runs.size();
    for (std::size_t index = 0; index < shown; ++index) items.push_back({runs[index], 0});
    if (overflow) {
        QueueItem more;
        for (std::size_t index = shown; index < runs.size(); ++index) more.hidden += runs[index].count;
        items.push_back(more);
    }
    return items;
}

std::optional<std::size_t> queue_stack_entry(const std::span<const QueueKey> now,
    const std::span<const std::uint64_t> shown_build_ids, const bool stacked) {
    for (const auto& run : queue_runs(now, stacked)) {
        for (std::size_t index = run.first; index < run.first + run.count; ++index) {
            if (std::find(shown_build_ids.begin(), shown_build_ids.end(), now[index].build_id) != shown_build_ids.end())
                return run.first + run.count - 1;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> queue_cancel_target(const std::span<const QueueKey> now,
    const std::span<const std::uint64_t> shown_build_ids, const std::uint64_t player, const bool stacked) {
    const auto entry = queue_stack_entry(now, shown_build_ids, stacked);
    if (!entry || now[*entry].builder != player) return std::nullopt;
    return entry;
}

std::optional<std::size_t> queue_overflow_first(const std::span<const QueueKey> now, const std::size_t slots) {
    if (slots == 0) return std::nullopt;
    const auto runs = queue_runs(now);
    if (runs.size() <= slots) return std::nullopt;
    return runs[slots - 1].first;
}

std::vector<QueueOverflowCount> queue_overflow_counts(const std::span<const QueueKey> now, const std::size_t slots) {
    std::vector<QueueOverflowCount> counts;
    const auto first = queue_overflow_first(now, slots);
    if (!first) return counts;
    for (std::size_t index = *first; index < now.size(); ++index) {
        const auto found = std::find_if(counts.begin(), counts.end(),
            [&](const QueueOverflowCount& row) { return row.type == now[index].type; });
        if (found != counts.end()) ++found->count;
        else counts.push_back({now[index].type, 1});
    }
    return counts;
}

std::optional<std::size_t> queue_overflow_cancel_target(const std::span<const QueueKey> now, const std::uint64_t player,
    const std::size_t slots) {
    if (!queue_overflow_first(now, slots) || now.back().builder != player) return std::nullopt;
    return now.size() - 1;
}

std::optional<QueueStripRow> queue_strip_row(const float left, const float right, const float centre_gap,
    const float side_pad, const float slot_gap, const float native, const bool stacked) {
    const auto slots = static_cast<float>(strip_slots(stacked));
    QueueStripRow row;
    row.pitch = (right - left - 2.0F * side_pad - centre_gap) / (2.0F * slots);
    row.size = std::min(row.pitch - slot_gap, native);
    if (!(row.size > 0.0F) || !(native > 0.0F)) return std::nullopt;
    row.scale = row.size / native;
    const float space = left + side_pad;
    const float ground = space + slots * row.pitch + centre_gap;
    for (std::size_t index = 0; index < strip_slots(stacked); ++index) {
        const float offset = (static_cast<float>(index) + 0.5F) * row.pitch;
        row.centre_x[0][index] = space + offset;
        row.centre_x[1][index] = ground + offset;
    }
    row.lane[0] = {left, space + slots * row.pitch};
    row.lane[1] = {ground, right};
    return row;
}

std::vector<presentation::ui::ShellRect> queue_authored_light_cells(const std::span<const QueuePlace> centres, const float card_top) {
    std::vector<presentation::ui::ShellRect> cells;
    if (centres.empty()) return cells;
    const auto [low, high] = std::minmax_element(centres.begin(), centres.end(),
        [](const QueuePlace& a, const QueuePlace& b) { return a.y < b.y; });
    if (high->y - low->y > 1.0F) return cells;
    const float top = centres.front().y - half_slot;
    const float depth = std::min(light_depth, top - card_top);
    if (!(depth >= least_light_depth)) return cells;
    const std::size_t count = centres.size();
    // One queue place alone has no pitch: its own slot is the cell.
    const float pitch = count > 1 ? (centres.back().x - centres.front().x) / static_cast<float>(count - 1) : 2.0F * half_slot;
    if (!(pitch > 0.0F)) return cells;
    for (const auto& centre : centres) cells.push_back({centre.x - 0.5F * pitch, top - depth, centre.x + 0.5F * pitch, top});
    return cells;
}

bool light_cells_hold_controls(const std::span<const presentation::ui::ShellRect> cells,
    const std::span<const presentation::ui::ShellRect> controls) noexcept {
    return std::any_of(cells.begin(), cells.end(), [&](const auto& cell) {
        return std::any_of(controls.begin(), controls.end(), [&](const auto& control) {
            return control.x0 < cell.x1 && cell.x0 < control.x1 && control.y0 < cell.y1 && cell.y0 < control.y1;
        });
    });
}

QueueLightFit queue_light_fit(const std::span<const float> rgb, const int width, const int height) {
    if (width < 5 || height < 1 || rgb.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3U)
        return {1.0e9F, 1.0F};
    const int low = static_cast<int>(static_cast<float>(width) * 0.2F), high = static_cast<int>(static_cast<float>(width) * 0.8F);
    const int reach = static_cast<int>(std::lround(static_cast<float>(width) * 0.18F));
    const auto at = [&](const int row, const int column, const int channel) {
        return rgb[(static_cast<std::size_t>(row) * static_cast<std::size_t>(width) + static_cast<std::size_t>(column)) * 3U
            + static_cast<std::size_t>(channel)];
    };
    double sum{};
    for (int row = 0; row < height; ++row)
        for (int column = low; column < high; ++column)
            for (int channel = 0; channel < 3; ++channel) sum += at(row, column, channel);
    const double count = static_cast<double>(height) * static_cast<double>(high - low) * 3.0;
    const double scale = std::max(sum / count, 0.1);
    QueueLightFit best{1.0e9F, 1.0F};
    for (int shift = -reach; shift <= reach; ++shift) {
        if (low + shift < 0 || high + shift > width) continue;
        double difference{};
        for (int row = 0; row < height; ++row)
            for (int column = low; column < high; ++column)
                for (int channel = 0; channel < 3; ++channel)
                    difference += std::fabs(static_cast<double>(at(row, column, channel))
                        - static_cast<double>(at(row, width - 1 - (column + shift), channel)));
        const QueueLightFit fit{static_cast<float>(difference / count / scale),
            static_cast<float>(std::abs(shift)) / static_cast<float>(width)};
        if (fit.shape < best.shape || (fit.shape == best.shape && fit.shift < best.shift)) best = fit;
    }
    return best;
}

std::vector<QueueLightCell> queue_light_sequence(const std::span<const presentation::ui::ShellRect> authored,
    const std::span<const QueueLightFit> fits, const bool stacked) {
    std::vector<QueueLightCell> cells;
    const std::size_t count = authored.size();
    if (count == 0) return cells;
    if (stacked && count == 5 && fits.size() == 5) {
        const auto passes = [&](const std::size_t index) {
            return fits[index].shape <= queue_light_shape_limit && fits[index].shift <= queue_light_shift_limit;
        };
        const auto score = [&](const std::size_t index) { return fits[index].shape + fits[index].shift; };
        std::size_t chosen = 0;
        bool found = false;
        bool any_pass = false;
        for (std::size_t index = 1; index <= 3; ++index) any_pass = any_pass || passes(index);
        for (std::size_t index = 1; index <= 3; ++index) {
            if (any_pass && !passes(index)) continue;
            if (!found || score(index) < score(chosen)) chosen = index;
            found = true;
        }
        for (std::size_t index = 0; index <= chosen; ++index) cells.push_back({authored[index], false});
        cells.push_back({authored[chosen], any_pass});
        cells.push_back({authored[chosen], false});
        for (std::size_t index = chosen + 1; index < count; ++index) cells.push_back({authored[index], false});
        return cells;
    }
    // The first, the middle ones in order and again from the second, then the last.
    cells.push_back({authored.front(), false});
    for (std::size_t next = 1; cells.size() + 1 < strip_slots(stacked); ++next)
        cells.push_back({authored[count <= 2 ? 0 : 1 + (next - 1) % (count - 2)], false});
    cells.push_back({authored.back(), false});
    return cells;
}

std::optional<std::pair<float, float>> shell_point_at_uv(const std::span<const data::ui::ShellTriangle> triangles,
    const float u, const float v) noexcept {
    for (const auto& triangle : triangles) {
        const auto& a = triangle.vertices[0];
        const auto& b = triangle.vertices[1];
        const auto& c = triangle.vertices[2];
        const float det = (b.uv.y - c.uv.y) * (a.uv.x - c.uv.x) + (c.uv.x - b.uv.x) * (a.uv.y - c.uv.y);
        if (std::fabs(det) < 1e-9F) continue;
        const float first = ((b.uv.y - c.uv.y) * (u - c.uv.x) + (c.uv.x - b.uv.x) * (v - c.uv.y)) / det;
        const float second = ((c.uv.y - a.uv.y) * (u - c.uv.x) + (a.uv.x - c.uv.x) * (v - c.uv.y)) / det;
        const float third = 1.0F - first - second;
        constexpr float edge = -1e-4F;
        if (first < edge || second < edge || third < edge) continue;
        return std::pair{first * a.position.x + second * b.position.x + third * c.position.x,
            first * a.position.y + second * b.position.y + third * c.position.y};
    }
    return std::nullopt;
}

std::vector<std::uint8_t> queue_shadow(const std::span<const std::uint8_t> art, const int width, const int height,
    const std::span<const Box> behind) {
    if (width <= 0 || height <= 0 || art.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height))
        return {};
    const int out_width = width + 2 * queue_shadow_pad;
    const int out_height = height + 2 * queue_shadow_pad;
    const auto size = static_cast<std::size_t>(out_width) * static_cast<std::size_t>(out_height);
    std::vector<std::uint8_t> result(size, 0);
    // Where something lies behind the item.
    Plane mask(size, 0.0F);
    bool any{};
    for (const auto& box : behind) {
        const int x0 = std::max(0, static_cast<int>(std::floor(box.x)));
        const int y0 = std::max(0, static_cast<int>(std::floor(box.y)));
        const int x1 = std::min(out_width, static_cast<int>(std::ceil(box.right())));
        const int y1 = std::min(out_height, static_cast<int>(std::ceil(box.bottom())));
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) { mask[static_cast<std::size_t>(y * out_width + x)] = 1.0F; any = true; }
    }
    if (!any) return result;
    // The art, grown by `shadow_grow` pixels (the largest alpha in a square around each pixel).
    Plane grown(size, 0.0F);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float value = static_cast<float>(art[static_cast<std::size_t>(y * width + x)]) / 255.0F;
            if (value <= 0.0F) continue;
            for (int dy = -shadow_grow; dy <= shadow_grow; ++dy) {
                for (int dx = -shadow_grow; dx <= shadow_grow; ++dx) {
                    auto& at = grown[static_cast<std::size_t>((y + queue_shadow_pad + dy) * out_width + x + queue_shadow_pad + dx)];
                    at = std::max(at, value);
                }
            }
        }
    }
    const Plane soft = blur(grown, out_width, out_height, shadow_sigma);
    const Plane where = blur(mask, out_width, out_height, mask_sigma);
    for (std::size_t index = 0; index < size; ++index)
        result[index] = static_cast<std::uint8_t>(std::lround(std::clamp(soft[index] * where[index] * shadow_strength, 0.0F, 1.0F) * 255.0F));
    return result;
}

} // namespace eawr::presentation::ui::build_tray
