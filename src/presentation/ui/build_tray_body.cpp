#include "eawr/presentation/ui/build_tray_body.hpp"

#include "eawr/presentation/ui/build_tray_queue.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace eawr::presentation::ui::build_tray {
namespace {

constexpr float kBandWideShare = 0.6F;
// The part of a band, from its top, searched for the art's ends: below it the bar body's own rim runs on.
constexpr float kArtEndRows = 0.3F;
// GBT-29: a plate that moves whole is followed to its end in all of the band's rows (a bevelled end reaches furthest in
// the lower ones), over this many band heights past the controls and the tray.
constexpr float kWholePlateReach = 3.0F;

// How far past `edge` (towards `step`) the picture goes on without a gap in the band's upper part; the edge itself when
// it goes on for as long as the band is tall (a continuous plate, not an end).
float art_end(const BarPicture& art, const Box& band, const float edge, const float step, const bool whole = false) {
    const float limit = band.height * (whole ? kWholePlateReach : 1.0F);
    const float bottom = band.y + band.height * (whole ? 1.0F : kArtEndRows);
    for (float out = 0.0F; out < limit; out += 1.0F) {
        bool any = false;
        for (float y = band.y; y <= bottom && !any; y += 1.0F) any = art.solid(edge + step * (out + 0.5F), y);
        if (!any) return edge + step * out;
    }
    return edge;
}

// `box` with `margin` around it and, with a picture, out to the ends of the art it stands on.
Box art_around(const Box& box, const float margin, const BarPicture* art) {
    const Box band{box.x - margin, box.y - margin, box.width + 2.0F * margin, box.height + 2.0F * margin};
    if (!art) return band;
    const float from = art_end(*art, band, band.x, -1.0F), to = art_end(*art, band, band.right(), 1.0F);
    return {from, band.y, to - from, band.height};
}

std::size_t choice_count(const std::vector<Group>& groups) noexcept {
    std::size_t total{};
    for (const auto& group : groups) total += group.choices.size();
    return total;
}

// The rows of `groups` with no row budget and no misc fold.
Packed pack_all(std::vector<Group> groups, const Metrics& metrics) {
    PackOptions options;
    options.max_rows = choice_count(groups) + 2U;
    return pack(std::move(groups), metrics, options);
}

bool meets(const Box& a, const Box& b) noexcept {
    return a.width > 0.0F && a.height > 0.0F && b.width > 0.0F && b.height > 0.0F
        && a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

Box unite(const Box& a, const Box& b) noexcept {
    const float x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.right(), b.right()) - x, std::max(a.bottom(), b.bottom()) - y};
}

// `broad` with the `chosen` groups of `fine` (flags by index) taken out of it. With `pin` (flags by index of `broad`), the
// broken-out groups are pinned (kept out of Other while the rows allow) and so is each pinned broad group's rest.
std::vector<Group> with_broken_out(const std::vector<Group>& broad, const std::vector<Group>& fine,
    const std::vector<bool>& chosen, const std::vector<bool>* pin = nullptr) {
    const auto holds = [](const Group& group, const std::size_t choice) {
        return std::find(group.choices.begin(), group.choices.end(), choice) != group.choices.end();
    };
    std::vector<Group> result;
    std::vector<bool> placed(fine.size(), false);
    for (std::size_t at = 0; at < broad.size(); ++at) {
        auto rest = broad[at];
        for (std::size_t index = 0; index < fine.size(); ++index) {
            if (!chosen[index]) continue;
            const auto& narrow = fine[index];
            const auto taken = std::erase_if(rest.choices,
                [&](const std::size_t choice) { return holds(narrow, choice); });
            if (taken != 0 && !placed[index]) {
                placed[index] = true;
                result.push_back(narrow);
                result.back().pinned = pin != nullptr;
            }
        }
        rest.pinned = pin != nullptr && (*pin)[at];
        if (!rest.choices.empty()) result.push_back(std::move(rest));
    }
    return result;
}

template <class Fits>
std::vector<Group> break_out(const std::vector<Group>& broad, const std::vector<Group>& fine, const Fits& fits) {
    std::vector<std::size_t> narrow;
    for (std::size_t index = 0; index < fine.size(); ++index)
        if (!fine[index].label.empty() && !fine[index].choices.empty()) narrow.push_back(index);
    std::stable_sort(narrow.begin(), narrow.end(), [&](const std::size_t left, const std::size_t right) {
        return fine[left].choices.size() > fine[right].choices.size();
    });
    std::vector<bool> chosen(fine.size(), false);
    auto result = broad;
    for (const auto index : narrow) {
        chosen[index] = true;
        auto trial = with_broken_out(broad, fine, chosen);
        if (fits(trial)) result = std::move(trial);
        else chosen[index] = false;
    }
    return result;
}

} // namespace

bool headers_read_alike(std::string_view left, std::string_view right) noexcept {
    const auto lower = [](const char value) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
    };
    for (auto* text : {&left, &right})
        if (!text->empty() && lower(text->back()) == 's') text->remove_suffix(1);
    return std::equal(left.begin(), left.end(), right.begin(), right.end(),
        [&](const char a, const char b) { return lower(a) == lower(b); });
}

std::vector<Group> break_out_collapsed(const std::vector<Group>& broad, const std::vector<Group>& fine,
    const Metrics& metrics) {
    const auto hidden = pack_collapsed(broad, metrics).hidden;
    return break_out(broad, fine,
        [&](const std::vector<Group>& trial) { return pack_collapsed(trial, metrics).hidden <= hidden; });
}

std::vector<Group> break_out_expanded(const std::vector<Group>& broad, const std::vector<Group>& fine,
    const Metrics& full, const Metrics& compact, const PackOptions& options, const float available_height) {
    const auto base = fit_to_height(broad, full, compact, options, available_height);
    const auto base_other = other_entries(base.packed);
    // What the layout may not get worse than: no more omitted, no smaller size step, and within the height when `broad` is.
    const auto holds_up = [&](const FitResult& fit) {
        return fit.packed.omitted <= base.packed.omitted && (!fit.compact || base.compact)
            && (fit.packed.height <= available_height || base.packed.height > available_height);
    };
    // Owner rule (legacy #10296): keep as many categories as possible, the fine ones first (the largest first, the ties in the
    // mod's order), then the coarse ones with what is left of them; only what does not fit even as coarse goes to Other.
    // A group is kept when every group kept before it still is and Other does not grow past what the layout before it had
    // (the broad headings to begin with); a tie keeps the group.
    std::size_t best_other = base_other;
    const auto keeps_all = [&](const std::vector<Group>& trial) {
        const auto fit = fit_to_height(trial, full, compact, options, available_height);
        const auto other = other_entries(fit.packed);
        if (!holds_up(fit) || other > best_other) return false;
        const auto pinned = [](const std::vector<Group>& groups) {
            return std::count_if(groups.begin(), groups.end(), [](const Group& group) { return group.pinned; });
        };
        if (pinned(fit.packed.groups) != pinned(trial)) return false;
        best_other = other;
        return true;
    };
    std::vector<std::size_t> narrow;
    for (std::size_t index = 0; index < fine.size(); ++index)
        if (!fine[index].label.empty() && !fine[index].choices.empty()) narrow.push_back(index);
    std::stable_sort(narrow.begin(), narrow.end(), [&](const std::size_t left, const std::size_t right) {
        return fine[left].choices.size() > fine[right].choices.size();
    });
    std::vector<bool> chosen(fine.size(), false), none(broad.size(), false);
    for (const auto index : narrow) {
        chosen[index] = true;
        if (!keeps_all(with_broken_out(broad, fine, chosen, &none))) chosen[index] = false;
    }
    // What is left of each coarse group after the fine ones kept.
    std::vector<std::size_t> left(broad.size(), 0), coarse(broad.size());
    for (std::size_t at = 0; at < broad.size(); ++at) {
        coarse[at] = at;
        for (const auto choice : broad[at].choices) {
            const bool taken = std::any_of(narrow.begin(), narrow.end(), [&](const std::size_t index) {
                return chosen[index] && std::find(fine[index].choices.begin(), fine[index].choices.end(), choice)
                    != fine[index].choices.end();
            });
            if (!taken) ++left[at];
        }
    }
    std::stable_sort(coarse.begin(), coarse.end(), [&](const std::size_t a, const std::size_t b) { return left[a] > left[b]; });
    std::vector<bool> pin(broad.size(), false);
    for (const auto at : coarse) {
        if (left[at] == 0 || (options.fold_single_choice_groups && left[at] < 2 && broad[at].choices.size() < 2)) continue;
        pin[at] = true;
        if (!keeps_all(with_broken_out(broad, fine, chosen, &pin))) pin[at] = false;
    }
    auto result = with_broken_out(broad, fine, chosen, &pin);
    // Never more in Other than with the broad headings: else the older rule (a fine group only while Other does not grow).
    if (const auto fit = fit_to_height(result, full, compact, options, available_height);
        other_entries(fit.packed) <= base_other && holds_up(fit))
        return result;
    return break_out(broad, fine, [&](const std::vector<Group>& trial) {
        const auto fit = fit_to_height(trial, full, compact, options, available_height);
        return other_entries(fit.packed) <= base_other && holds_up(fit);
    });
}

Collapsed pack_collapsed(const std::vector<Group>& groups, const Metrics& metrics) {
    Collapsed result;
    std::vector<Group> units, buildings;
    for (const auto& group : groups) {
        if (group.choices.empty()) continue;
        (group.kind == GroupKind::buildings ? buildings : units).push_back(group);
    }
    const auto unit_pack = pack_all(units, metrics);
    const auto building_pack = pack_all(buildings, metrics);
    // Two rows: one each when both kinds are there, else both rows to the one kind.
    const std::size_t building_rows = std::min(building_pack.rows.size(), units.empty() ? std::size_t{2} : std::size_t{1});
    const std::size_t unit_rows = std::min(unit_pack.rows.size(), 2U - building_rows);

    auto& packed = result.packed;
    packed.groups = unit_pack.groups;
    const auto offset = packed.groups.size();
    packed.groups.insert(packed.groups.end(), building_pack.groups.begin(), building_pack.groups.end());
    packed.rows.assign(unit_pack.rows.begin(), unit_pack.rows.begin() + static_cast<std::ptrdiff_t>(unit_rows));
    for (std::size_t index = 0; index < building_rows; ++index) {
        auto row = building_pack.rows[index];
        for (auto& run : row.runs) run.group += offset;
        packed.rows.push_back(std::move(row));
    }
    packed.unit_rows = unit_rows;
    packed.building_rows = building_rows;

    const auto total = choice_count(groups);
    std::size_t shown{};
    for (const auto& row : packed.rows)
        for (const auto& run : row.runs) shown += run.count;
    result.hidden = total - shown;

    if (!packed.rows.empty()) {
        const float category_gap = category_gap_of(metrics, packed.rows);
        std::size_t headed{};
        for (std::size_t index = 1; index < packed.rows.size(); ++index) headed += has_header(packed.rows[index]);
        packed.height = 2.0F * metrics.padding + static_cast<float>(packed.rows.size()) * metrics.row_height()
            + static_cast<float>(packed.rows.size() - 1) * metrics.row_gap + static_cast<float>(headed) * category_gap;
    }
    return result;
}

std::string handle_count(const bool open, const std::size_t hidden) {
    return open || hidden == 0 ? std::string() : "+" + std::to_string(hidden);
}

float empty_collapsed_height(const Metrics& metrics) noexcept {
    return 2.0F * metrics.padding + 2.0F * metrics.row_height() + metrics.row_gap + std::max(0.0F, metrics.category_gap);
}

float content_width(const std::vector<Group>& groups, Metrics metrics, float normal, const float full) {
    normal = std::min(normal, full);
    const auto fits = [&](const float width) {
        metrics.panel_width = width;
        return pack_collapsed(groups, metrics).hidden == 0;
    };
    if (fits(normal)) return normal;
    if (!fits(full)) return full;
    // The rows are filled greedily, so a wider panel never hides more: bisect on whole pixels above `normal`.
    float low = 0.0F, high = std::ceil(full - normal);
    while (high - low > 1.0F) {
        const float middle = std::floor((low + high) * 0.5F);
        if (fits(std::min(full, normal + middle))) high = middle;
        else low = middle;
    }
    return std::min(full, normal + high);
}

float width_beside_card(const float left, const float width, const float card_left, const float card_middle,
    const float gap) noexcept {
    const float beside = card_left - gap - left;
    if (left + width <= card_middle || !(beside > 0.0F)) return width;
    return std::min(width, beside);
}

std::optional<Box> slot_grid(const std::span<const Box> slots, const float width, const float height, const float tolerance) {
    std::optional<Box> grid;
    for (const auto& slot : slots) {
        if (std::abs(slot.width - width) > width * tolerance || std::abs(slot.height - height) > height * tolerance) continue;
        grid = grid ? unite(*grid, slot) : slot;
    }
    return grid;
}

RidingPlan plan_riding(const std::span<const Box> candidates, const Box& grid, const Box& covered, const float margin,
    const float view_top, const BarPicture* art, const float beside_reach) {
    RidingPlan plan;
    std::vector<bool> eligible(candidates.size(), false), member(candidates.size(), false);
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& box = candidates[index];
        const float centre_x = box.x + box.width * 0.5F, centre_y = box.y + box.height * 0.5F;
        eligible[index] = box.width > 0.0F && box.height > 0.0F && centre_y < grid.y
            && centre_x >= covered.x && centre_x <= covered.right();
        member[index] = eligible[index] && meets(box, covered);
    }
    // GBT-29: a row that moves whole takes every control of it inside the tray's width, also one too short to be in the way.
    if (beside_reach > 0.0F && std::find(member.begin(), member.end(), true) != member.end()) member = eligible;
    // Rigid group: every member moves by the same amount, so its lowest member sits on the tray; a control the moved
    // group would then run into joins it (and can only move the group further).
    for (bool grew = true; grew;) {
        grew = false;
        float lowest = 0.0F, highest = 0.0F;
        bool any = false;
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            if (!member[index]) continue;
            lowest = any ? std::max(lowest, candidates[index].bottom()) : candidates[index].bottom();
            highest = any ? std::min(highest, candidates[index].y) : candidates[index].y;
            any = true;
        }
        if (!any) return plan;
        plan.dy = std::min(0.0F, std::max(covered.y - lowest, view_top - highest));
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            if (member[index] || !eligible[index]) continue;
            for (std::size_t other = 0; other < candidates.size(); ++other) {
                if (!member[other]) continue;
                auto moved = candidates[other];
                moved.y += plan.dy;
                if (!meets(moved, candidates[index])) continue;
                member[index] = true;
                grew = true;
                break;
            }
        }
    }
    // GBT-29: the rest of the row beside the tray, one neighbour after the other. It moves by the same amount.
    for (bool grew = beside_reach > 0.0F; grew;) {
        grew = false;
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const auto& box = candidates[index];
            const float centre_y = box.y + box.height * 0.5F;
            if (member[index] || eligible[index] || !(box.width > 0.0F) || !(box.height > 0.0F) || centre_y >= grid.y) continue;
            for (std::size_t other = 0; other < candidates.size(); ++other) {
                const auto& next = candidates[other];
                if (!member[other] || centre_y < next.y || centre_y > next.bottom()) continue;
                if (std::max(box.x - next.right(), next.x - box.right()) > beside_reach) continue;
                member[index] = grew = true;
                break;
            }
        }
    }
    std::vector<Box> bands;
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        if (!member[index]) continue;
        plan.members.push_back(index);
        bands.push_back(candidates[index]);
    }
    std::sort(bands.begin(), bands.end(), [](const Box& a, const Box& b) { return a.y < b.y; });
    for (const auto& box : bands) {
        if (!plan.art.empty() && box.y <= plan.art.back().bottom()) plan.art.back() = unite(plan.art.back(), box);
        else plan.art.push_back(box);
    }
    for (auto& band : plan.art) {
        if (band.width < covered.width * kBandWideShare) {
            band = art_around(band, margin, art);
            continue;
        }
        const float left = std::min(band.x, covered.x), right = std::max(band.right(), covered.right());
        band = {left, band.y - margin, right - left, band.height + 2.0F * margin};
        if (!art || !(beside_reach > 0.0F)) continue;
        const float from = art_end(*art, band, band.x, -1.0F, true);
        const float to = art_end(*art, band, band.right(), 1.0F, true);
        band.x = from;
        band.width = to - from;
    }
    return plan;
}

std::optional<Box> row_under_queues(const std::span<const Box> candidates, const Box& tray, const std::span<const Box> queues) {
    if (queues.empty()) return std::nullopt;
    float queue_bottom = queues.front().bottom();
    for (const auto& queue : queues) queue_bottom = std::max(queue_bottom, queue.bottom());
    std::optional<Box> row;
    for (const auto& box : candidates) {
        const float centre_x = box.x + box.width * 0.5F, centre_y = box.y + box.height * 0.5F;
        if (!(box.width > 0.0F) || !(box.height > 0.0F) || centre_y >= tray.y || centre_x < tray.x || centre_x > tray.right()) continue;
        if (box.y < queue_bottom) return std::nullopt;
        row = row ? unite(*row, box) : box;
    }
    return row;
}

float row_rise(const Box& row, const float panel_top, const float handle_top, const float margin) noexcept {
    if (row.bottom() <= std::min(panel_top, handle_top + margin)) return 0.0F;
    return std::min(0.0F, std::min(panel_top, handle_top) - row.bottom());
}

std::optional<RowBetweenQueues> row_between_queues(const std::span<const Box> candidates, const Box& tray,
    const std::span<const Box> space, const std::span<const Box> ground, const float margin, const float least_pitch,
    const BarPicture* art, const bool stacked) {
    if (space.empty() || ground.empty()) return std::nullopt;
    const auto around = [](const std::span<const Box> boxes) {
        Box all = boxes.front();
        for (const auto& box : boxes.subspan(1)) all = unite(all, box);
        return all;
    };
    const Box left = around(space), right = around(ground);
    const float queue_top = std::min(left.y, right.y);
    std::optional<Box> row;
    for (const auto& box : candidates) {
        const float centre_x = box.x + box.width * 0.5F, centre_y = box.y + box.height * 0.5F;
        if (!(box.width > 0.0F) || !(box.height > 0.0F) || centre_y >= tray.y || box.bottom() <= queue_top
            || centre_x < tray.x || centre_x > tray.right()) continue;
        row = row ? unite(*row, box) : box;
    }
    if (!row || row->x < left.right() || row->right() > right.x) return std::nullopt;
    const float middle = tray.x + tray.width * 0.5F;
    const Box plate = art_around(*row, margin, art);
    const float gap = 2.0F * std::max(middle - plate.x, plate.right() - middle);
    if (!((tray.width - gap) / static_cast<float>(2U * strip_slots(stacked)) >= least_pitch)) return std::nullopt;
    return RowBetweenQueues{*row, gap};
}

float lift_clear(const Box& control, const std::span<const Box> obstacles, const float gap, const float view_top) {
    Box at = control;
    // Each pass lifts above everything met; an obstacle higher up can be met only after a lift.
    for (std::size_t pass = 0; pass <= obstacles.size(); ++pass) {
        std::optional<float> top;
        for (const auto& obstacle : obstacles)
            if (meets(at, obstacle)) top = top ? std::min(*top, obstacle.y) : obstacle.y;
        if (!top) break;
        const float y = std::max(view_top, *top - gap - at.height);
        if (y >= at.y) break;
        at.y = y;
    }
    return std::max(0.0F, control.y - at.y);
}

} // namespace eawr::presentation::ui::build_tray
