#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend::perf_movers {

// --eawr-perf-movers N (report path only, no engine types). N is clamped to max_movers: every followed entity costs a
// few lookups per frame inside the frame being measured.
inline constexpr std::size_t max_movers = 64;

[[nodiscard]] constexpr std::size_t clamp_count(const long long requested) noexcept {
    return requested <= 0 ? 0U : requested > static_cast<long long>(max_movers) ? max_movers : static_cast<std::size_t>(requested);
}

// Keeps the earlier choice's entries that are still eligible (drawn this frame and present in both snapshots), then
// tops the choice up to `want` from `preferred` (fighter squadron members) and then `others`, skipping entities that
// are not eligible (docked, not launched yet, dead). Picking squadron members without that check left the trace empty on
// a restored battle whose first members were docked.
template <typename Id, typename Eligible>
[[nodiscard]] std::vector<Id> select(const std::vector<Id>& current, const std::vector<Id>& preferred,
    const std::vector<Id>& others, const std::size_t want, Eligible&& eligible) {
    std::vector<Id> kept;
    kept.reserve(want);
    for (const Id& id : current) {
        if (kept.size() < want && eligible(id)) kept.push_back(id);
    }
    for (const auto* list : {&preferred, &others}) {
        for (const Id& id : *list) {
            if (kept.size() >= want) return kept;
            if (eligible(id) && std::find(kept.begin(), kept.end(), id) == kept.end()) kept.push_back(id);
        }
    }
    return kept;
}

// When the candidate lists are worth rebuilding: below half at once, below `want` every 15th frame, so a run does not
// sit at 11 of 20 movers and the lists are not walked every frame.
[[nodiscard]] constexpr bool should_refill(const std::size_t kept, const std::size_t want, const std::uint64_t frame) noexcept {
    return kept < (want + 1U) / 2U || (kept < want && frame % 15U == 0U);
}

// Which frames get movers rows. The caller forgets its followed set and caches when `new_session` is set.
class RowGate final {
public:
    struct Answer final {
        bool new_session{};
        bool write{};
    };
    // `serial` names the live session, `number` the last frame that filled its battle frame (it stands still when a step
    // fails), `ended` that a frame reached the battle's end tick. Several frames may show the same latest tick: the rows
    // measure the interpolation between ticks. Once the battle ended only a frame that still moves the presented tick counts.
    [[nodiscard]] constexpr Answer step(const std::uint64_t serial, const std::uint64_t number, const double presented_tick,
        const bool ended) noexcept {
        Answer answer{.new_session = !last_ || last_->serial != serial, .write = false};
        if (answer.new_session) last_.reset();
        if (number == 0U || (last_ && (last_->number == number || (ended && presented_tick <= last_->presented_tick)))) {
            if (!last_) last_ = Last{serial, number, presented_tick};
            return answer;
        }
        last_ = Last{serial, number, presented_tick};
        answer.write = true;
        return answer;
    }

private:
    struct Last final {
        std::uint64_t serial{}, number{};
        double presented_tick{};
    };
    std::optional<Last> last_;
};

// --eawr-perf-screenshot-frames a,b,c (report path only): trace frame numbers (the `frame` column) whose rendered picture is
// written to <trace>.frame-<N>.png. At most max_screenshot_frames; a bad list is refused whole so a typo cannot silently
// capture nothing.
inline constexpr std::size_t max_screenshot_frames = 16;

[[nodiscard]] inline std::optional<std::vector<std::uint64_t>> parse_screenshot_frames(const std::string_view text, std::string& error) {
    std::vector<std::uint64_t> frames;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        std::size_t end = text.find(',', begin);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view item = text.substr(begin, end - begin);
        std::uint64_t value{};
        const auto parsed = std::from_chars(item.data(), item.data() + item.size(), value);
        if (item.empty() || parsed.ec != std::errc{} || parsed.ptr != item.data() + item.size()) {
            error = "--eawr-perf-screenshot-frames expects trace frame numbers a,b,c";
            return std::nullopt;
        }
        if (std::find(frames.begin(), frames.end(), value) == frames.end()) frames.push_back(value);
        if (frames.size() > max_screenshot_frames) {
            error = "--eawr-perf-screenshot-frames takes at most 16 frames";
            return std::nullopt;
        }
        begin = end + 1;
    }
    return frames;
}

// How the drawn camera is driven this frame. c_key_preview is the C-key orbit around one ship; battlecam the automatic
// cinematic shots; follow is --eawr-live-follow; free is the player's own tactical camera.
enum class CameraMode { free, follow, battlecam, c_key_preview };

[[nodiscard]] constexpr std::string_view camera_mode_name(const CameraMode mode) noexcept {
    switch (mode) {
    case CameraMode::free: return "free";
    case CameraMode::follow: return "follow";
    case CameraMode::battlecam: return "battlecam";
    case CameraMode::c_key_preview: return "c_key_preview";
    }
    return "free";
}

using Vec3d = std::array<double, 3>;
using Mat3d = std::array<Vec3d, 3>;

// The visual centre of a ship's model bounds in SOURCE coordinates: the unit's pivot position plus the model-to-world
// rotation applied to the middle of the model-space box. A camera that aims at the pivot (the position) is not aimed at
// this point; the offset is the distance between the two.
[[nodiscard]] constexpr Vec3d bounds_centre_source(const Vec3d& pivot, const Mat3d& rotation, const Vec3d& low, const Vec3d& high) noexcept {
    Vec3d result = pivot;
    for (std::size_t row = 0; row < 3; ++row)
        for (std::size_t col = 0; col < 3; ++col) result[row] += rotation[row][col] * (low[col] + high[col]) * 0.5;
    return result;
}

// Source (x, y, z) is render (x, z, -y): the same mapping as the focus call and the camera columns.
[[nodiscard]] constexpr Vec3d render_from_source(const Vec3d& source) noexcept { return {source[0], source[2], -source[1]}; }


// #9831 clipping diagnostics (report path only). Every drawn hull is an oriented box; the camera "clips" a hull when the near
// plane cuts it (the picture shows the inside of the model) or the eye is inside it. A box is the model-space bounds of the
// hull pieces (the shield bubble is not geometry), placed by the unit's model-to-world rotation (columns may be scaled).
struct ClipBox final {
    std::uint64_t entity{};
    Vec3d centre{};                   // RENDER space
    std::array<Vec3d, 3> axis{};      // unit box axes, RENDER space
    Vec3d half{};                     // half extents along each axis (world units)
};

[[nodiscard]] inline double dot3(const Vec3d& a, const Vec3d& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
[[nodiscard]] inline Vec3d sub3(const Vec3d& a, const Vec3d& b) noexcept { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
[[nodiscard]] inline Vec3d cross3(const Vec3d& a, const Vec3d& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
[[nodiscard]] inline Vec3d normalized3(const Vec3d& a) noexcept {
    const double length = std::sqrt(dot3(a, a));
    return length > 1e-12 ? Vec3d{a[0] / length, a[1] / length, a[2] / length} : Vec3d{0.0, 0.0, 0.0};
}

// The box of a unit in SOURCE inputs: the pivot, the model-to-world rotation (rows) and the model-space low/high corners.
[[nodiscard]] inline ClipBox make_clip_box(const std::uint64_t entity, const Vec3d& pivot, const Mat3d& rotation, const Vec3d& low, const Vec3d& high) {
    ClipBox box;
    box.entity = entity;
    box.centre = render_from_source(bounds_centre_source(pivot, rotation, low, high));
    for (std::size_t col = 0; col < 3; ++col) {
        const Vec3d column{rotation[0][col], rotation[1][col], rotation[2][col]};
        const double scale = std::sqrt(dot3(column, column));
        box.axis[col] = normalized3(render_from_source(column));
        box.half[col] = std::abs(high[col] - low[col]) * 0.5 * scale;
    }
    return box;
}

// Distance from a point to the box surface; 0 inside (or on) it.
[[nodiscard]] inline double distance_to_box(const Vec3d& point, const ClipBox& box) noexcept {
    const Vec3d rel = sub3(point, box.centre);
    double squared = 0.0;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double outside = std::abs(dot3(rel, box.axis[axis])) - box.half[axis];
        if (outside > 0.0) squared += outside * outside;
    }
    return std::sqrt(squared);
}

[[nodiscard]] inline bool inside_box(const Vec3d& point, const ClipBox& box) noexcept { return distance_to_box(point, box) <= 0.0; }

struct ClipMetrics final {
    double near_plane{};
    std::size_t boxes{};              // hulls measured this frame
    std::uint64_t nearest_entity{};   // the hull closest to the eye (0: none)
    double nearest_dist{std::numeric_limits<double>::quiet_NaN()};     // eye to its surface, 0 = the eye is inside
    std::size_t eye_inside{};         // hulls the eye is inside
    std::size_t near_hits{};          // hulls the near plane's rectangle cuts (any of nine plane points inside the box)
    double subject_dist{std::numeric_limits<double>::quiet_NaN()};     // eye to the camera subject's surface
    bool subject_eye_inside{};
    bool subject_near_hit{};
    Vec3d subject_half{std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
};

// `eye`, `target`, `up` are the drawn camera (RENDER space); the near rectangle is the slab's far face at `near_plane` for
// the vertical field of view `fov_deg` and `aspect` (width / height). A box counts as cut when one of the nine points of that
// rectangle (corners, edge middles, centre) or the eye is inside it: hulls are far larger than the rectangle, so a hull that
// reaches the near plane contains at least one of them or its corner is cut by an edge (the eye-to-surface distance column
// shows the near misses).
[[nodiscard]] inline ClipMetrics measure_clip(const Vec3d& eye, const Vec3d& target, const Vec3d& up, const double fov_deg,
    const double aspect, const double near_plane, const std::vector<ClipBox>& boxes, const std::uint64_t subject) {
    ClipMetrics out;
    out.near_plane = near_plane;
    out.boxes = boxes.size();
    const Vec3d forward = normalized3(sub3(target, eye));
    const Vec3d right = normalized3(cross3(forward, up));
    const Vec3d true_up = cross3(right, forward);
    const double half_h = near_plane * std::tan(fov_deg * 3.14159265358979323846 / 360.0);
    const double half_w = half_h * aspect;
    std::array<Vec3d, 10> samples{};
    std::size_t count = 0;
    samples[count++] = eye;
    for (const double sx : {-1.0, 0.0, 1.0})
        for (const double sy : {-1.0, 0.0, 1.0}) {
            Vec3d point = eye;
            for (std::size_t axis = 0; axis < 3; ++axis)
                point[axis] += forward[axis] * near_plane + right[axis] * (sx * half_w) + true_up[axis] * (sy * half_h);
            samples[count++] = point;
        }
    for (const auto& box : boxes) {
        const double distance = distance_to_box(eye, box);
        if (out.nearest_entity == 0U || distance < out.nearest_dist) {
            out.nearest_entity = box.entity;
            out.nearest_dist = distance;
        }
        const bool eye_in = distance <= 0.0;
        bool hit = eye_in;
        for (std::size_t i = 1; !hit && i < count; ++i) hit = inside_box(samples[i], box);
        if (eye_in) ++out.eye_inside;
        if (hit) ++out.near_hits;
        if (box.entity == subject && subject != 0U) {
            out.subject_dist = distance;
            out.subject_eye_inside = eye_in;
            out.subject_near_hit = hit;
            out.subject_half = box.half;
        }
    }
    return out;
}

// The per-frame diagnostic columns that end every movers row (repeated on each row of a frame). Header, row writer and
// the test share this one definition so the counts cannot drift apart.
// The columns that came first (PR #6507): positions are SOURCE (sim) coordinates, the camera is RENDER space (source
// (x, y) is render (x, -y)). arrival_* are the arrival frames flown (-1: not arriving); visible_* the local player's bit in
// visible_to for the two snapshots (-1: the local player is not a snapshot player); camera_valid 0 means every camera field
// is nan. The camera fields are the camera the frame is drawn with, read after the view's process step.
inline constexpr std::string_view base_columns =
    "frame,clock_frame_us,entity,type_id,owner,squadron_member,previous_tick,latest_tick,alpha,"
    "arrival_previous,arrival_latest,visible_previous,visible_latest,"
    "presented_src_x,presented_src_y,presented_src_z,previous_src_x,previous_src_y,previous_src_z,"
    "latest_src_x,latest_src_y,latest_src_z,camera_valid,eye_render_x,eye_render_y,eye_render_z,"
    "target_render_x,target_render_y,target_render_z,up_render_x,up_render_y,up_render_z,fov_deg";
// Per mover row: the unit type's content name and the previous/latest per-sim-frame craft velocity (SOURCE; nan for a unit
// without one).
inline constexpr std::string_view row_columns =
    "type_name,craft_velocity_previous_x,craft_velocity_previous_y,craft_velocity_previous_z,"
    "craft_velocity_latest_x,craft_velocity_latest_y,craft_velocity_latest_z";
inline constexpr std::string_view frame_columns =
    "viewport_w,viewport_h,camera_mode,shot_id,shot_type,shot_elapsed_s,shot_cut,paused,tick_step,"
    "camera_subject_entity,camera_subject_type_name,camera_input_src_x,camera_input_src_y,camera_input_src_z,"
    "subject_pivot_src_x,subject_pivot_src_y,subject_pivot_src_z,subject_centre_src_x,subject_centre_src_y,subject_centre_src_z,"
    "subject_pivot_render_x,subject_pivot_render_y,subject_pivot_render_z,subject_centre_render_x,subject_centre_render_y,subject_centre_render_z,"
    "preview_input_dx,preview_input_dy,preview_azimuth,preview_elevation,preview_distance,subject_up_render_x,subject_up_render_y,subject_up_render_z,"
    "clip_near,clip_boxes,clip_nearest_entity,clip_nearest_dist,clip_eye_inside,clip_near_hits,"
    "clip_subject_dist,clip_subject_eye_inside,clip_subject_near_hit,clip_subject_half_x,clip_subject_half_y,clip_subject_half_z";

struct FrameDiagnostics final {
    int viewport_w{}, viewport_h{};
    CameraMode mode{CameraMode::free};
    std::uint64_t shot_id{};          // counts shots/previews started this session; 0 before the first
    std::string shot_type;            // chase/circle/flyby/belly/floating/frigate, tec, hardpoint, preview, follow or empty
    double shot_elapsed_s{};          // the cinematic shot's clock; 0 outside a shot
    bool shot_cut{};                  // 1 on the first row written after a shot or preview starts (a paused battle writes none)
    bool paused{};                    // the battle clock is paused
    long long tick_step{};            // latest_tick minus the latest_tick of the previously written frame (0 on the first)
    std::uint64_t subject_entity{};   // the entity the camera follows; 0 when none
    std::string subject_type_name;
    std::optional<Vec3d> camera_input_src;  // the subject position the camera pose was built from (SOURCE)
    std::optional<Vec3d> pivot_src;         // the subject's presented position this frame (SOURCE)
    std::optional<Vec3d> centre_src;        // pivot plus the rotated model-box middle (SOURCE)
    // #9895: the C preview's pointer input and orbit since the previous written frame (relative pointer motion in pixels,
    // summed over the frame's events; screen-right and screen-down positive) and the orbit it produced (degrees); the
    // subject's own up axis in RENDER space (the model-to-world column the preview's elevation turns about). nan outside the preview.
    std::optional<std::array<double, 2>> preview_input;
    std::optional<std::array<double, 3>> preview_orbit; // azimuth, elevation, distance
    std::optional<Vec3d> subject_up_src;                // model-to-world z column (SOURCE)
    std::optional<ClipMetrics> clip;        // #9831: the drawn camera against every hull box (nan columns when not measured)

    void write(std::ostream& out) const {
        out << viewport_w << ',' << viewport_h << ',' << camera_mode_name(mode) << ',' << shot_id << ',' << shot_type << ','
            << shot_elapsed_s << ',' << (shot_cut ? 1 : 0) << ',' << (paused ? 1 : 0) << ',' << tick_step << ','
            << subject_entity << ',' << subject_type_name;
        const auto three = [&out](const std::optional<Vec3d>& value) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (value) out << ',' << (*value)[axis];
                else out << ",nan";
            }
        };
        three(camera_input_src);
        three(pivot_src);
        three(centre_src);
        three(pivot_src ? std::optional<Vec3d>{render_from_source(*pivot_src)} : std::nullopt);
        three(centre_src ? std::optional<Vec3d>{render_from_source(*centre_src)} : std::nullopt);
        if (preview_input) out << ',' << (*preview_input)[0] << ',' << (*preview_input)[1];
        else out << ",nan,nan";
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (preview_orbit) out << ',' << (*preview_orbit)[axis];
            else out << ",nan";
        }
        three(subject_up_src ? std::optional<Vec3d>{render_from_source(*subject_up_src)} : std::nullopt);
        if (clip) {
            const auto number = [&out](const double value) {
                if (std::isfinite(value)) out << ',' << value;
                else out << ",nan";
            };
            number(clip->near_plane);
            out << ',' << clip->boxes << ',' << clip->nearest_entity;
            number(clip->nearest_dist);
            out << ',' << clip->eye_inside << ',' << clip->near_hits;
            number(clip->subject_dist);
            out << ',' << (clip->subject_eye_inside ? 1 : 0) << ',' << (clip->subject_near_hit ? 1 : 0);
            for (const double half : clip->subject_half) number(half);
        } else {
            out << ",nan,nan,nan,nan,nan,nan,nan,nan,nan,nan,nan,nan";
        }
    }
};

} // namespace eawr::presentation::godot_backend::perf_movers
