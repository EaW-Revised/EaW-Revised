#include "eawr/presentation/space/lens_flare.hpp"

#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cmath>

namespace eawr::presentation::space {
namespace {
constexpr double lens_flare_cutoff = 0.5; // the cosine of 60 degrees
// Project policy against a broken file, far beyond any real list.
constexpr double largest_value = 1.0e6;
constexpr std::size_t most_flares = 1024, most_parts = 4096;

// The leading number of the text; 0 without one.
[[nodiscard]] float number(std::string_view text) noexcept {
    text = core::trim_view(text, core::ascii_whitespace);
    bool negative = false;
    if (!text.empty() && (text.front() == '+' || text.front() == '-')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }
    double value = 0.0;
    if (core::from_chars(text.data(), text.data() + text.size(), value).ec != std::errc{} || !std::isfinite(value)) return 0.0F;
    value = std::clamp(value, -largest_value, largest_value); // a second sign is the number's own
    return static_cast<float>(negative ? -value : value);
}
[[nodiscard]] std::int32_t whole(const std::string_view text) noexcept {
    return static_cast<std::int32_t>(std::clamp(number(text), -4096.0F, 4096.0F));
}
[[nodiscard]] LensFlarePart read_part(const data::XmlNode& node) {
    LensFlarePart part;
    for (const auto& field : node.children) {
        const std::string_view tag = field.name;
        const std::string_view text = field.raw_text;
        if (core::iequals(tag, "Diffuse")) {
            std::string_view rest = text;
            for (auto& channel : part.colour) {
                const auto comma = rest.find(',');
                channel = number(rest.substr(0U, comma));
                rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1U);
            }
        } else if (core::iequals(tag, "Radius")) part.radius = number(text);
        else if (core::iequals(tag, "Fraction")) part.fraction = number(text);
        else if (core::iequals(tag, "Slot_X")) part.slot_x = whole(text);
        else if (core::iequals(tag, "Slot_Y")) part.slot_y = whole(text);
        else if (core::iequals(tag, "Num_Slots")) part.slots = whole(text);
        else continue;
        data::tag_trace::used(field);
    }
    return part;
}
} // namespace

const LensFlare* LensFlares::find(const std::string_view name) const noexcept {
    const auto found = std::find_if(flares.begin(), flares.end(), [&](const LensFlare& flare) { return core::iequals(flare.name, name); });
    return found == flares.end() ? nullptr : &*found;
}

LensFlares read_lens_flares(const data::XmlNode& root) {
    LensFlares result;
    std::size_t parts{}, cells{}, over{};
    for (const auto& node : root.children) {
        if (!core::iequals(node.name, "LensFlare")) continue;
        std::string name;
        for (const auto& attribute : node.attributes) if (core::iequals(attribute.name, "Name")) {
            name = attribute.value;
            data::tag_trace::used_attribute(node, attribute.name);
        }
        // LFL-01: a second list of the same name adds its parts to the first.
        auto flare = std::find_if(result.flares.begin(), result.flares.end(), [&](const LensFlare& item) { return core::iequals(item.name, name); });
        if (flare == result.flares.end() && result.flares.size() >= most_flares) {
            ++over;
            continue;
        }
        if (flare == result.flares.end()) flare = result.flares.insert(flare, LensFlare{name, {}});
        for (const auto& child : node.children) {
            if (!core::iequals(child.name, "Flare")) continue;
            auto part = read_part(child);
            if (part.slot_x < 0 || part.slot_y < 0 || part.slot_x >= part.slots || part.slot_y >= part.slots) ++cells;
            else if (parts >= most_parts) ++over;
            else {
                flare->parts.push_back(part);
                ++parts;
            }
        }
    }
    const auto note = [&](const std::size_t count, const std::string_view what) {
        if (count != 0U) result.notes.push_back(std::string(lens_flare_list) + ": " + std::to_string(count) + std::string(what));
    };
    note(cells, " parts without a cell of the texture are left out");
    note(over, " flares or parts beyond the limit are left out");
    return result;
}

LensFlares load_lens_flares(const vfs::Vfs& filesystem) {
    auto document = data::load_document(filesystem, lens_flare_list);
    if (!document) return {.flares = {}, .notes = {std::string(lens_flare_list) + ": " + document.error().message}};
    data::tag_trace::document(document.value().root);
    return read_lens_flares(document.value().root);
}

float lens_flare_strength(const double cosine) noexcept {
    const double part = (cosine - lens_flare_cutoff) / (1.0 - lens_flare_cutoff);
    if (!(part > 0.0)) return 0.0F;
    const double t = std::min(part, 1.0);
    return static_cast<float>(t * t * (3.0 - 2.0 * t));
}

float lens_flare_follow(const float shown, const float target, const double seconds) noexcept {
    if (target >= shown || target <= 0.0F) return target;
    const double step = std::clamp(seconds * 2.0, 0.001, 1.0);
    return static_cast<float>(std::max(static_cast<double>(target), static_cast<double>(shown) - step));
}

} // namespace eawr::presentation::space
