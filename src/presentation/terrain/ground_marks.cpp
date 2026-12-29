#include "eawr/presentation/terrain/ground_marks.hpp"

#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <utility>

namespace eawr::presentation::terrain {
namespace {

constexpr std::array<std::string_view, 15> surface_names{"DEFAULT", "GRASS", "DIRT", "SNOW", "WATER", "CONCRETE",
    "MUD", "ICE", "LAVA", "GOOD_GROUND", "HIGH_GROUND", "SLOW_GROUND", "DAMAGE_GROUND", "INFANTRY_GROUND", "SPACE"};
constexpr std::array<std::int32_t, 15> surface_numbers{0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 13, 14, 15, 16, 18};

constexpr std::array<std::string_view, 10> render_mode_names{"OPAQUE", "ADDITIVE", "ALPHA", "MODULATE",
    "DEPTHSPRITE_ADDITIVE", "DEPTHSPRITE_ALPHA", "DEPTHSPRITE_MODULATE", "DIFFUSE_ALPHA", "STENCIL_DARKEN",
    "DECAL_BUMP_ALPHA"};
constexpr std::array<std::int32_t, 10> render_mode_numbers{0, 1, 2, 3, 4, 5, 6, 7, 8, 12};

// LGM-02: values are read in upper case; empty or TBD changes nothing.
[[nodiscard]] std::optional<std::string> value_text(const data::XmlNode& node) {
    std::string text = core::to_upper(core::trim_view(node.raw_text));
    if (text.empty() || text == "TBD") return std::nullopt;
    return text;
}

// LGM-03: the C runtime's decimal parse, as a float: the leading number counts, 0 without one.
[[nodiscard]] float c_float(std::string_view text) noexcept {
    text = core::trim_view(text, core::ascii_whitespace);
    bool negative = false;
    if (!text.empty() && (text.front() == '+' || text.front() == '-')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }
    double value = 0.0;
    const auto parsed = core::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{}) return 0.0F;
    return static_cast<float>(negative ? -value : value);
}

[[nodiscard]] std::string upper_name(const data::XmlNode& node) {
    for (const auto& attribute : node.attributes) {
        if (!core::iequals(attribute.name, "Name")) continue;
        data::tag_trace::used_attribute(node, attribute.name);
        return core::to_upper(attribute.value);
    }
    return {};
}

// LGM-02: nested elements are read as if they were direct children, in document order.
template<typename Visit>
void each_field(const data::XmlNode& node, Visit&& visit) {
    for (const auto& child : node.children) {
        visit(child);
        each_field(child, visit);
    }
}

[[nodiscard]] bool has(const data::XmlNode& node, const std::string_view tag) {
    bool found = false;
    each_field(node, [&](const data::XmlNode& field) {
        found = found || (core::iequals(field.name, tag) && value_text(field).has_value());
    });
    return found;
}

[[nodiscard]] const data::XmlNode* child(const data::XmlNode& node, const std::string_view tag) {
    const data::XmlNode* found = nullptr;
    for (const auto& field : node.children)
        if (core::iequals(field.name, tag) && value_text(field)) found = &field;
    return found;
}

// LGM-04, LGM-07: a missing field keeps the engine default; our loader says so.
void note_default(GroundMarkData& data, const std::string_view owner, const std::string_view tag) {
    data.notes.push_back(std::string(owner) + ": no " + std::string(tag) + ", the engine default applies");
}

// LGM-03: the strtok splits of the original: separators blanks and commas; UV_Slot reads its first column up to a
// comma only.
[[nodiscard]] std::vector<std::string_view> split(std::string_view text, std::string_view separators) {
    std::vector<std::string_view> tokens;
    std::size_t at = 0;
    while (at < text.size()) {
        at = text.find_first_not_of(separators, at);
        if (at == std::string_view::npos) break;
        const auto end = std::min(text.find_first_of(separators, at), text.size());
        tokens.push_back(text.substr(at, end - at));
        at = end;
    }
    return tokens;
}

void append_uv_slots(std::string_view text, std::vector<std::array<float, 2>>& slots) {
    constexpr std::string_view comma = ",";
    constexpr std::string_view any = " ,\t\n\r";
    std::size_t at = 0;
    const auto token = [&](std::string_view separators) -> std::optional<std::string_view> {
        at = text.find_first_not_of(separators, at);
        if (at == std::string_view::npos) return std::nullopt;
        const auto end = std::min(text.find_first_of(separators, at), text.size());
        const auto found = text.substr(at, end - at);
        at = end;
        return found;
    };
    auto column = token(comma);
    while (column) {
        const auto row = token(comma);
        if (!row) break;
        slots.push_back({c_float(*column), c_float(*row)});
        column = token(any);
    }
}

[[nodiscard]] bool yes(std::string_view text) noexcept {
    return data::retail::boolean(text).value_or(false);
}

// LGM-02: an enum value, decimal or 0x hexadecimal, the whole text.
[[nodiscard]] std::optional<std::uint64_t> enum_value(const std::string_view text) {
    const auto value = core::trim_view(text);
    const bool hex = value.size() > 2 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X');
    const auto* begin = value.data() + (hex ? 2 : 0);
    const auto* end = value.data() + value.size();
    std::uint64_t result{};
    const auto [next, error] = std::from_chars(begin, end, result, hex ? 16 : 10);
    if (error != std::errc{} || next != end || begin == end) return std::nullopt;
    return result;
}

[[nodiscard]] std::int32_t c_int(std::string_view text) noexcept {
    const auto parsed = data::retail::integer_value(text);
    return parsed ? parsed->value : 0;
}

void set_settings(SurfaceMarkEffect& effect, const std::int32_t surface, const std::string_view tag, const std::string& value) {
    const auto apply = [&](SurfaceMarkSettings& settings) {
        if (core::iequals(tag, "Decal_Name")) settings.decal = value;
        else if (core::iequals(tag, "Dynamic_Track_Name")) settings.track = value;
        else if (core::iequals(tag, "Dynamic_Track_Left_Bone")) settings.left_bone = value;
        else if (core::iequals(tag, "Dynamic_Track_Right_Bone")) settings.right_bone = value;
    };
    if (surface != 0) {
        apply(effect.surfaces[static_cast<std::size_t>(surface)]);
        return;
    }
    // LGM-05: the DEFAULT block sets every surface but the hidden one.
    for (std::int32_t index = 0; index < mark_surface_count; ++index)
        if (index != mark_surface_hidden) apply(effect.surfaces[static_cast<std::size_t>(index)]);
}

[[nodiscard]] bool mark_tag(std::string_view tag) noexcept {
    return core::iequals(tag, "Decal_Name") || core::iequals(tag, "Dynamic_Track_Name")
        || core::iequals(tag, "Dynamic_Track_Left_Bone") || core::iequals(tag, "Dynamic_Track_Right_Bone");
}

} // namespace

std::optional<std::int32_t> mark_surface_from_name(const std::string_view name) noexcept {
    for (std::size_t index = 0; index < surface_names.size(); ++index)
        if (core::iequals(name, surface_names[index])) return surface_numbers[index];
    return std::nullopt;
}

std::int32_t mark_render_mode(const std::string_view name) noexcept {
    for (std::size_t index = 0; index < render_mode_names.size(); ++index)
        if (core::iequals(name, render_mode_names[index])) return render_mode_numbers[index];
    return 0;
}

const DecalKind* GroundMarkData::decal(const std::string_view name) const {
    const auto found = decals.find(core::to_upper(name));
    return found == decals.end() ? nullptr : &found->second;
}

const TrackKind* GroundMarkData::track(const std::string_view name) const {
    if (name.empty()) return nullptr;
    const auto found = tracks.find(core::to_upper(name));
    return found == tracks.end() ? nullptr : &found->second;
}

const SurfaceMarkEffect* GroundMarkData::effect(const std::string_view trigger) const {
    const auto value = triggers.find(core::to_upper(trigger));
    if (value == triggers.end()) return nullptr;
    const auto found = effects.find(value->second);
    return found == effects.end() ? nullptr : &found->second;
}

void read_decal_kinds(const data::XmlNode& root, GroundMarkData& data) {
    for (const auto& node : root.children) {
        DecalKind kind;
        kind.name = upper_name(node);
        each_field(node, [&](const data::XmlNode& field) {
            const auto text = value_text(field);
            if (!text) return;
            const std::string_view tag = field.name;
            if (core::iequals(tag, "Render_Mode")) kind.render_mode = mark_render_mode(*text);
            else if (core::iequals(tag, "Intensity")) kind.intensity = c_float(*text);
            else if (core::iequals(tag, "Scale")) {
                const auto parts = split(*text, " ,\t\n\r");
                if (!parts.empty()) kind.width = c_float(parts[0]);
                if (parts.size() > 1) kind.height = c_float(parts[1]);
            } else if (core::iequals(tag, "Fadeout_Time")) kind.fadeout_seconds = c_float(*text);
            else if (core::iequals(tag, "Permanent")) kind.permanent = yes(*text);
            else if (core::iequals(tag, "Random_Rotate")) kind.random_rotate = yes(*text);
            else if (core::iequals(tag, "UV_Slot")) append_uv_slots(*text, kind.uv_slots);
            else if (core::iequals(tag, "Slot_Scale")) kind.slot_scale = c_int(*text);
            // LGM-03: a yes/no value whose byte is then read as the size variation.
            else if (core::iequals(tag, "Random_Size_Offset")) kind.size_variation = yes(*text) ? std::bit_cast<float>(1U) : 0.0F;
            else if (!core::iequals(tag, "Category") && !core::iequals(tag, "Z_Angle")) return;
            data::tag_trace::used(field);
        });
        if (!data.decals.contains(kind.name)) data.decals.emplace(kind.name, std::move(kind));
        else data.notes.push_back("TerrainDecalFX: second decal " + kind.name + " ignored");
    }
}

void read_track_kinds(const data::XmlNode& root, GroundMarkData& data) {
    for (const auto& node : root.children) {
        TrackKind kind;
        kind.name = upper_name(node);
        std::string render_mode = "ALPHA";
        each_field(node, [&](const data::XmlNode& field) {
            const auto text = value_text(field);
            if (!text) return;
            const std::string_view tag = field.name;
            if (core::iequals(tag, "width")) kind.half_width = c_float(*text);
            else if (core::iequals(tag, "texture_name")) kind.texture = *text;
            else if (core::iequals(tag, "opacity")) kind.opacity = c_float(*text);
            else if (core::iequals(tag, "segment_length")) kind.segment_length = c_float(*text);
            else if (core::iequals(tag, "Render_Mode")) render_mode = *text;
            else if (core::iequals(tag, "min_geometry_lod")) kind.min_geometry_lod = c_float(*text);
            else if (core::iequals(tag, "fade_begin_distance")) kind.fade_begin_distance = c_float(*text);
            else if (core::iequals(tag, "fade_end_distance")) kind.fade_end_distance = c_float(*text);
            else if (core::iequals(tag, "fade_distance_per_second")) kind.fade_distance_per_second = c_float(*text);
            else return;
            data::tag_trace::used(field);
        });
        kind.render_mode = mark_render_mode(render_mode);
        if (!has(node, "segment_length")) note_default(data, "DynamicTrack " + kind.name, "segment_length");
        if (!has(node, "fade_begin_distance")) note_default(data, "DynamicTrack " + kind.name, "fade_begin_distance");
        if (!has(node, "fade_end_distance")) note_default(data, "DynamicTrack " + kind.name, "fade_end_distance");
        if (!has(node, "fade_distance_per_second"))
            note_default(data, "DynamicTrack " + kind.name, "fade_distance_per_second");
        if (!data.tracks.contains(kind.name)) data.tracks.emplace(kind.name, std::move(kind));
        else data.notes.push_back("DynamicTrackFX: second track " + kind.name + " ignored");
    }
}

void read_surface_triggers(const data::XmlNode& root, GroundMarkData& data) {
    for (const auto& node : root.children) {
        const auto parsed = enum_value(node.raw_text);
        if (!parsed || !node.children.empty()) {
            data.notes.push_back("SurfaceFXTriggerType: " + std::string(std::string_view(node.name)) + " has no value");
            continue;
        }
        data::tag_trace::used(node);
        data.triggers.try_emplace(core::to_upper(node.name), *parsed);
    }
}

void read_surface_mark_effects(const data::XmlNode& root, GroundMarkData& data) {
    for (const auto& node : root.children) {
        SurfaceMarkEffect effect;
        effect.name = upper_name(node);
        std::optional<std::int32_t> current;
        each_field(node, [&](const data::XmlNode& field) {
            if (core::iequals(field.name, "Surface_Settings")) {
                const auto surface = mark_surface_from_name(upper_name(field));
                current = surface && *surface < mark_surface_count ? surface : std::nullopt;
                if (!current) data.notes.push_back("SurfaceFX " + effect.name + ": unsupported surface " + upper_name(field));
                return;
            }
            if (!current || !mark_tag(field.name)) return;
            auto text = value_text(field);
            if (!text) return;
            if (*text == "NONE") text->clear();
            set_settings(effect, *current, field.name, *text);
            data::tag_trace::used(field);
        });
        const auto trigger = data.triggers.find(effect.name);
        if (trigger == data.triggers.end()) {
            data.notes.push_back("SurfaceFX " + effect.name + ": no such trigger");
            continue;
        }
        data.effects.insert_or_assign(trigger->second, std::move(effect));
    }
}

void read_decal_slot_count(const data::XmlNode& game_constants, GroundMarkData& data) {
    if (!child(game_constants, "Master_Decal_Slot_Count")) note_default(data, "GameConstants", "Master_Decal_Slot_Count");
    for (const auto& node : game_constants.children) {
        if (!core::iequals(node.name, "Master_Decal_Slot_Count")) continue;
        const auto text = value_text(node);
        if (!text) continue;
        data.decal_slot_count = c_int(*text);
        data::tag_trace::used(node);
    }
}

GroundMarkData load_ground_marks(const vfs::Vfs& filesystem) {
    GroundMarkData data;
    const auto read = [&](const std::string_view path, auto&& reader) {
        auto document = data::load_document(filesystem, path);
        if (!document) {
            data.notes.push_back(std::string(path) + ": " + document.error().message);
            return;
        }
        data::tag_trace::document(document.value().root);
        reader(document.value().root, data);
    };
    read("data/xml/terraindecalfx.xml", read_decal_kinds);
    read("data/xml/dynamictrackfx.xml", read_track_kinds);
    read("data/xml/enum/surfacefxtriggertype.xml", read_surface_triggers);
    read("data/xml/surfacefx.xml", read_surface_mark_effects);
    read("data/xml/gameconstants.xml", read_decal_slot_count);
    return data;
}

std::optional<std::string> scorch_mark_trigger(const data::EffectiveObject& object) {
    const auto value = object.single("Explosion_Scorch_Mark");
    if (!value) return std::nullopt;
    auto text = value_text(value->value);
    if (!text) return std::nullopt;
    data::tag_trace::used(value->value);
    return text;
}

std::uint64_t MarkRandom::next() noexcept {
    state_ += 0x9E3779B97F4A7C15ULL;
    std::uint64_t mixed = state_;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D049BB133111EBULL;
    return mixed ^ (mixed >> 31U);
}

std::int32_t MarkRandom::between(std::int32_t low, std::int32_t high) noexcept {
    if (low > high) std::swap(low, high);
    const auto span = static_cast<std::uint64_t>(static_cast<std::int64_t>(high) - low) + 1U;
    return static_cast<std::int32_t>(static_cast<std::int64_t>(low) + static_cast<std::int64_t>(next() % span));
}

float MarkRandom::between(const float low, const float high) noexcept {
    const double unit = static_cast<double>(next() >> 11U) * 0x1.0p-53;
    return static_cast<float>(static_cast<double>(low) + unit * (static_cast<double>(high) - low));
}

bool GroundDecal::expired(const double clock) const noexcept {
    return fadeout_seconds > 0.0F && clock - created > fadeout_seconds;
}

float GroundDecal::opacity(const double clock) const noexcept {
    if (expired(clock)) return 0.0F;
    if (!(fadeout_seconds > 0.0F)) return intensity;
    const double age = clock - created;
    return static_cast<float>((fadeout_seconds - age) / fadeout_seconds * intensity);
}

bool GroundDecal::contains(const double clock, const float x, const float y) const noexcept {
    if (expired(clock)) return false;
    const float dx = x - center[0], dy = y - center[1];
    const float radius = std::sqrt(width * width + height * height) * 0.5F;
    if (std::sqrt(dx * dx + dy * dy) >= radius) return false;
    const float along = dx * std::cos(angle) + dy * std::sin(angle);
    const float across = -dx * std::sin(angle) + dy * std::cos(angle);
    return std::abs(along) <= width * 0.5F && std::abs(across) <= height * 0.5F;
}

void GroundTrack::add_point(const std::array<float, 3>& point) {
    if (!(segment_length > 0.0F)) return;
    const auto push = [&](const std::array<float, 3>& at) {
        if (!points.empty()) {
            const auto& last = points.back();
            const float dx = at[0] - last[0], dy = at[1] - last[1], dz = at[2] - last[2];
            distance += std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        points.push_back(at);
        distances.push_back(distance);
        mitred.push_back(0);
        // LGM-17: each new point lays out the corner before it again; a corner once mitred keeps its mark.
        const std::size_t count = points.size();
        if (count > 2 && track_corner_mitred(points[count - 3], points[count - 2], points[count - 1])) mitred[count - 2] = 1;
    };
    if (points.size() < 2) {
        push(point);
        return;
    }
    // LGM-12: a last segment shorter than the segment length is replaced by the new point.
    const auto& last = points[points.size() - 1];
    const auto& before = points[points.size() - 2];
    const float lx = last[0] - before[0], ly = last[1] - before[1];
    const float last_length = std::sqrt(lx * lx + ly * ly);
    if (last_length < segment_length) {
        points.pop_back();
        distances.pop_back();
        mitred.pop_back();
        distance -= last_length;
    }
    std::array<float, 3> direction{point[0] - points.back()[0], point[1] - points.back()[1], point[2] - points.back()[2]};
    const float flat = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1]);
    const float length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
    if (length > 0.0F)
        for (auto& axis : direction) axis *= 1.0F / length;
    if (flat >= segment_length) {
        float rest = 0.0F;
        do {
            const auto& from = points.back();
            push({direction[0] * segment_length + from[0], direction[1] * segment_length + from[1],
                  direction[2] * segment_length + from[2]});
            const auto& at = points.back();
            const float rx = point[0] - at[0], ry = point[1] - at[1], rz = point[2] - at[2];
            rest = std::sqrt(rx * rx + ry * ry + rz * rz);
        } while (rest >= segment_length);
    }
    push(point);
}

bool track_corner_mitred(const std::array<float, 3>& before, const std::array<float, 3>& point,
                         const std::array<float, 3>& after) noexcept {
    const auto unit = [](std::array<float, 3> vector) {
        const float length = std::sqrt(vector[0] * vector[0] + vector[1] * vector[1] + vector[2] * vector[2]);
        if (length > 0.0F)
            for (auto& axis : vector) axis *= 1.0F / length;
        return vector;
    };
    const auto from = unit({point[0] - before[0], point[1] - before[1], point[2] - before[2]});
    const auto to = unit({point[0] - after[0], point[1] - after[1], point[2] - after[2]});
    const float cosine = std::clamp(from[0] * to[0] + from[1] * to[1] + from[2] * to[2], -1.0F, 1.0F);
    return !(std::acos(cosine) * 57.295776F > 90.0F);
}

float GroundTrack::point_opacity(const std::size_t index) const noexcept {
    if (index + 1 >= points.size()) return 0.0F;
    if (index < mitred.size() && mitred[index] != 0) return 0.0F;
    const float behind = distance - distances[index];
    float fade = 0.0F;
    if (behind <= fade_begin_distance) fade = 0.0F;
    else if (behind >= fade_end_distance) fade = 1.0F;
    else {
        fade = (behind - fade_begin_distance) / (fade_end_distance - fade_begin_distance);
        fade = (3.0F - (fade + fade)) * (fade * fade);
    }
    return (1.0F - fade) * opacity;
}

std::int32_t unit_effect_surface(const std::int32_t surface, const bool model_hidden) noexcept {
    return model_hidden && surface != mark_surface_good_ground ? mark_surface_hidden : surface;
}

bool unit_off_ground(const UnitMarkFrame& frame) noexcept {
    return frame.position[2] - frame.cull_half_height - frame.ground_height > 2.0F;
}

const GroundTrack* GroundMarks::track(const std::uint64_t id) const noexcept {
    for (const auto& track : tracks_)
        if (track.id == id) return &track;
    return nullptr;
}

GroundTrack* GroundMarks::find(const std::uint64_t id) noexcept {
    for (auto& track : tracks_)
        if (track.id == id) return &track;
    return nullptr;
}

void GroundMarks::advance(double seconds) {
    if (!(seconds > 0.0)) return;
    seconds = std::min(seconds, 1.0);
    clock_ += seconds;
    for (auto& track : tracks_) {
        track.distance += static_cast<float>(seconds) * track.fade_distance_per_second;
        std::size_t drop = 0;
        while (drop < track.distances.size() && track.distance - track.distances[drop] > track.fade_end_distance) ++drop;
        track.points.erase(track.points.begin(), track.points.begin() + static_cast<std::ptrdiff_t>(drop));
        track.distances.erase(track.distances.begin(), track.distances.begin() + static_cast<std::ptrdiff_t>(drop));
        track.mitred.erase(track.mitred.begin(), track.mitred.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    std::erase_if(tracks_, [](const GroundTrack& track) { return track.released && track.points.empty(); });
    std::erase_if(decals_, [&](const GroundDecal& decal) { return decal.expired(clock_); });
}

bool GroundMarks::play(const GroundMarkData& data, const SurfaceMarkEffect& effect, const MarkPlacement& at,
                       const MarkView& view) {
    if (!view.on_screen || view.fogged || view.graphics_detail == 0) return false;
    if (at.surface < 0 || at.surface >= mark_surface_count) return false;
    const auto& name = effect.surfaces[static_cast<std::size_t>(at.surface)].decal;
    if (name.empty()) return false;
    const auto* kind = data.decal(name);
    return kind && place_decal(data, *kind, at);
}

bool GroundMarks::place_decal(const GroundMarkData& data, const DecalKind& kind, const MarkPlacement& at) {
    if (kind.uv_slots.empty()) return false;
    const float size = std::max(kind.width, kind.height);
    if (std::abs(at.position[2] - at.ground_height) > size * 0.53F) return false;
    int covered = 0;
    for (const auto& decal : decals_) {
        if (decal.opacity(clock_) >= 0.3F && decal.contains(clock_, at.position[0], at.position[1]) && ++covered > 1)
            return false;
    }
    float angle = 0.0F;
    if (kind.random_rotate) {
        angle = random_.between(-6.2831855F, 6.2831855F);
    } else {
        float x = at.x_axis[0], y = at.x_axis[1];
        const float length = std::sqrt(x * x + y * y + at.x_axis[2] * at.x_axis[2]);
        if (length > 0.0F) {
            x *= 1.0F / length;
            y *= 1.0F / length;
        }
        angle = std::acos(std::clamp(x, -1.0F, 1.0F));
        if (y < 0.0F) angle = -angle;
    }
    const auto slot = kind.uv_slots[static_cast<std::size_t>(random_.between(0, static_cast<std::int32_t>(kind.uv_slots.size()) - 1))];
    const float scale = random_.between(1.0F - kind.size_variation, kind.size_variation + 1.0F);
    GroundDecal decal;
    decal.kind = kind.name;
    decal.center = {at.position[0], at.position[1], at.ground_height};
    decal.angle = angle;
    decal.width = scale * kind.width;
    decal.height = scale * kind.height;
    decal.intensity = kind.intensity;
    decal.slot_column = static_cast<std::int32_t>(slot[0]);
    decal.slot_row = static_cast<std::int32_t>(slot[1]);
    decal.slot_count = data.decal_slot_count;
    decal.slot_scale = kind.slot_scale;
    decal.fadeout_seconds = kind.fadeout_seconds;
    decal.permanent = kind.permanent;
    decal.render_mode = kind.render_mode;
    decal.created = clock_;
    decals_.push_back(std::move(decal));
    return true;
}

void GroundMarks::follow(const GroundMarkData& data, const SurfaceMarkEffect& effect, std::optional<std::uint64_t>& slot,
                         const std::array<float, 3>& point, const std::int32_t surface, const std::int32_t previous,
                         const bool fogged, const float environment_detail) {
    if (slot) {
        auto* track = find(*slot);
        if (track && !fogged && previous == surface) {
            track->add_point(point);
            return;
        }
        if (track) {
            track->add_point(point);
            track->released = true;
        }
        slot.reset();
    }
    if (fogged) return;
    const auto* kind = data.track(effect.surfaces[static_cast<std::size_t>(surface)].track);
    if (!kind || !(kind->min_geometry_lod <= environment_detail)) return;
    GroundTrack track;
    track.id = next_track_++;
    track.kind = kind->name;
    track.half_width = kind->half_width;
    track.texture = kind->texture;
    track.opacity = kind->opacity;
    track.segment_length = kind->segment_length;
    track.render_mode = kind->render_mode;
    track.fade_begin_distance = kind->fade_begin_distance;
    track.fade_end_distance = kind->fade_end_distance;
    track.fade_distance_per_second = kind->fade_distance_per_second;
    track.add_point(point);
    slot = track.id;
    tracks_.push_back(std::move(track));
}

void GroundMarks::release_unit(UnitTrackState& state) noexcept {
    for (auto* slot : {&state.left, &state.right}) {
        if (!*slot) continue;
        if (auto* track = find(**slot)) track->released = true;
        slot->reset();
    }
}

} // namespace eawr::presentation::terrain
