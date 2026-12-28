#include "eawr/mods/window_icon.hpp"
#include "eawr/mods/steam/library_folders.hpp"
#include "eawr/mods/steam/paths.hpp"

#include <algorithm>
#include <cstddef>
#include <system_error>
#include <utility>

namespace eawr::mods::window_icon {
namespace fs = steam::fs;

namespace {

using Bytes = std::span<const std::uint8_t>;

constexpr std::uint32_t max_ico_side = 256;      // the format's own maximum
constexpr std::size_t bmp_file_header = 14;
constexpr std::size_t bmp_info_header = 40;

struct Size {
    std::uint32_t width{};
    std::uint32_t height{};
};

// Little- and big-endian reads; every caller has checked that the bytes are there.
std::uint32_t le16(const Bytes bytes, const std::size_t at) {
    return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8U);
}
std::uint32_t le32(const Bytes bytes, const std::size_t at) { return le16(bytes, at) | (le16(bytes, at + 2) << 16U); }
std::uint32_t be16(const Bytes bytes, const std::size_t at) {
    return (static_cast<std::uint32_t>(bytes[at]) << 8U) | static_cast<std::uint32_t>(bytes[at + 1]);
}
std::uint32_t be32(const Bytes bytes, const std::size_t at) { return (be16(bytes, at) << 16U) | be16(bytes, at + 2); }

bool has_at(const Bytes bytes, const std::size_t at, const std::string_view magic) {
    if (bytes.size() < at + magic.size()) return false;
    for (std::size_t index = 0; index < magic.size(); ++index)
        if (bytes[at + index] != static_cast<std::uint8_t>(magic[index])) return false;
    return true;
}

std::optional<Format> sniff(const Bytes bytes) {
    if (has_at(bytes, 0, "\x89PNG\r\n\x1a\n")) return Format::png;
    if (has_at(bytes, 0, "\xff\xd8\xff")) return Format::jpeg;
    if (has_at(bytes, 0, "BM")) return Format::bmp;
    if (has_at(bytes, 0, "RIFF") && has_at(bytes, 8, "WEBP")) return Format::webp;
    return std::nullopt;
}

std::optional<Size> png_size(const Bytes bytes) {
    if (bytes.size() < 24 || !has_at(bytes, 12, "IHDR")) return std::nullopt;
    return Size{be32(bytes, 16), be32(bytes, 20)};
}

std::optional<Size> jpeg_size(const Bytes bytes) {
    std::size_t at = 2;
    while (at + 4 <= bytes.size()) {
        if (bytes[at] != 0xFF) return std::nullopt;
        const auto marker = bytes[at + 1];
        if (marker == 0xFF) { ++at; continue; }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD9)) { at += 2; continue; }
        const auto length = be16(bytes, at + 2);
        // The start-of-frame markers carry the size; C4, C8 and CC share the range but are other segments.
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            if (at + 9 > bytes.size()) return std::nullopt;
            return Size{be16(bytes, at + 7), be16(bytes, at + 5)};
        }
        if (length < 2) return std::nullopt;
        at += 2U + length;
    }
    return std::nullopt;
}

std::optional<Size> webp_size(const Bytes bytes) {
    if (bytes.size() < 30) return std::nullopt;
    if (has_at(bytes, 12, "VP8 ")) {
        if (!has_at(bytes, 23, "\x9d\x01\x2a")) return std::nullopt;
        return Size{le16(bytes, 26) & 0x3FFFU, le16(bytes, 28) & 0x3FFFU};
    }
    if (has_at(bytes, 12, "VP8L")) {
        if (bytes[20] != 0x2F) return std::nullopt;
        const auto packed = le32(bytes, 21);
        return Size{(packed & 0x3FFFU) + 1U, ((packed >> 14U) & 0x3FFFU) + 1U};
    }
    if (has_at(bytes, 12, "VP8X"))
        return Size{(le32(bytes, 24) & 0xFFFFFFU) + 1U, (le32(bytes, 26) >> 8U) + 1U};
    return std::nullopt;
}

bool within(const std::optional<Size>& size, const std::uint32_t limit) {
    return size && size->width > 0 && size->height > 0 && size->width <= limit && size->height <= limit;
}

// One colour channel of a 32-bit bitmap, scaled to 8 bits.
std::uint8_t channel(const std::uint32_t pixel, const std::uint32_t mask) {
    if (mask == 0) return 0;
    std::uint32_t shift = 0;
    while (((mask >> shift) & 1U) == 0) ++shift;
    const std::uint64_t top = mask >> shift;
    return static_cast<std::uint8_t>((static_cast<std::uint64_t>((pixel & mask) >> shift) * 255U) / top);
}

// A bitmap from its info header on: 1, 4, 8, 24 or 32 bits, uncompressed (32 bit also with channel masks).
// `pixel_at` is where the rows start, or 0 for "right after the header, masks and palette". An ICO bitmap
// (`icon_entry`) declares twice its height: the colour rows are followed by a 1-bit transparency mask.
bool decode_bitmap(const Bytes dib, std::size_t pixel_at, const bool icon_entry, const std::uint32_t limit, Icon& out) {
    if (dib.size() < bmp_info_header) return false;
    const std::size_t header = le32(dib, 0);
    if (header < bmp_info_header || header > dib.size()) return false;
    const std::uint32_t width = le32(dib, 4);
    const std::uint32_t declared = le32(dib, 8);
    const bool top_down = (declared & 0x80000000U) != 0;
    std::uint32_t height = top_down ? ~declared + 1U : declared;
    if (icon_entry) height /= 2U;
    const std::uint32_t bits = le16(dib, 14);
    const std::uint32_t compression = le32(dib, 16);
    if (le16(dib, 12) != 1 || width == 0 || height == 0 || width > limit || height > limit) return false;
    if (bits != 1 && bits != 4 && bits != 8 && bits != 24 && bits != 32) return false;
    if (compression != 0 && !(compression == 3 && bits == 32)) return false;

    std::uint32_t red = 0x00FF0000U, green = 0x0000FF00U, blue = 0x000000FFU, alpha = 0xFF000000U;
    std::size_t palette_at = header;
    if (compression == 3) {
        // The masks sit at byte 40, inside a larger header or right after the plain one.
        if (dib.size() < bmp_info_header + 12) return false;
        red = le32(dib, 40);
        green = le32(dib, 44);
        blue = le32(dib, 48);
        alpha = header >= 56 ? le32(dib, 52) : 0U;
        if (header == bmp_info_header) palette_at += 12;
    }
    std::uint32_t colors = le32(dib, 32);
    if (bits <= 8) {
        if (colors == 0 || colors > (1U << bits)) colors = 1U << bits;
        if (palette_at + colors * 4U > dib.size()) return false;
    }
    if (pixel_at == 0) pixel_at = palette_at + (bits <= 8 ? colors * 4U : 0U);
    const std::size_t stride = ((static_cast<std::size_t>(width) * bits + 31U) / 32U) * 4U;
    if (pixel_at > dib.size() || (dib.size() - pixel_at) / stride < height) return false;
    const std::size_t mask_at = pixel_at + stride * height;
    const std::size_t mask_stride = ((static_cast<std::size_t>(width) + 31U) / 32U) * 4U;
    const bool has_mask = icon_entry && (dib.size() - mask_at) / mask_stride >= height;

    out.width = width;
    out.height = height;
    out.rgba.assign(static_cast<std::size_t>(width) * height * 4U, 0xFF);
    bool any_alpha = false;
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::size_t row = pixel_at + stride * (top_down ? y : height - 1U - y);
        for (std::uint32_t x = 0; x < width; ++x) {
            auto* target = &out.rgba[(static_cast<std::size_t>(y) * width + x) * 4U];
            if (bits == 32) {
                const std::uint32_t pixel = le32(dib, row + x * 4U);
                target[0] = channel(pixel, red);
                target[1] = channel(pixel, green);
                target[2] = channel(pixel, blue);
                target[3] = channel(pixel, alpha);
                any_alpha = any_alpha || target[3] != 0;
                continue;
            }
            std::size_t source = row + x * 3U;
            if (bits != 24) {
                std::uint32_t index = 0;
                if (bits == 8) {
                    index = dib[row + x];
                } else if (bits == 4) {
                    const std::uint32_t pair = dib[row + x / 2U];
                    index = x % 2U == 0 ? pair >> 4U : pair & 15U;
                } else {
                    index = (static_cast<std::uint32_t>(dib[row + x / 8U]) >> (7U - x % 8U)) & 1U;
                }
                if (index >= colors) return false;
                source = palette_at + index * 4U;
            }
            target[0] = dib[source + 2];
            target[1] = dib[source + 1];
            target[2] = dib[source];
        }
    }
    // A 32-bit bitmap whose fourth byte is never set carries no alpha at all: it is opaque, not invisible.
    if (bits == 32 && !any_alpha)
        for (std::size_t at = 3; at < out.rgba.size(); at += 4) out.rgba[at] = 0xFF;
    if (has_mask && (bits != 32 || !any_alpha)) {
        for (std::uint32_t y = 0; y < height; ++y) {
            const std::size_t row = mask_at + mask_stride * (height - 1U - y);
            for (std::uint32_t x = 0; x < width; ++x)
                if (((dib[row + x / 8U] >> (7U - x % 8U)) & 1U) != 0)
                    out.rgba[(static_cast<std::size_t>(y) * width + x) * 4U + 3U] = 0;
        }
    }
    return true;
}

bool is_ico(const Bytes bytes) { return bytes.size() >= 6 && le16(bytes, 0) == 0 && le16(bytes, 2) == 1; }

// Reads every entry of an ICO file and keeps the largest (then deepest) readable one. `native` is set only when all
// entries are sound and one is at least 16 px wide, which the engine's own icon-file call needs.
bool read_ico(const Bytes bytes, Icon& out) {
    const std::size_t count = le16(bytes, 4);
    const std::size_t table_end = 6U + count * 16U;
    if (count == 0 || count > max_ico_entries || table_end > bytes.size()) return false;
    bool sound = true;
    bool wide_enough = false;
    std::uint64_t best_score = 0;
    for (std::size_t index = 0; index < count; ++index) {
        const std::size_t at = 6U + index * 16U;
        const std::size_t size = le32(bytes, at + 8);
        const std::size_t offset = le32(bytes, at + 12);
        if (size == 0 || offset < table_end || offset > bytes.size() || size > bytes.size() - offset) {
            sound = false;
            continue;
        }
        const Bytes entry = bytes.subspan(offset, size);
        Icon picture;
        if (sniff(entry) == Format::png) {
            const auto dimensions = png_size(entry);
            if (!within(dimensions, max_ico_side)) { sound = false; continue; }
            picture.encoded.assign(entry.begin(), entry.end());
            picture.width = dimensions->width;
            picture.height = dimensions->height;
        } else if (!decode_bitmap(entry, 0, true, max_ico_side, picture)) {
            sound = false;
            continue;
        }
        wide_enough = wide_enough || (bytes[at] == 0 ? 256U : bytes[at]) >= 16U;
        const std::uint64_t score = static_cast<std::uint64_t>(std::min(picture.width, picture.height)) * 256U
            + std::min<std::uint32_t>(le16(bytes, at + 6), 255U);
        if (best_score != 0 && score <= best_score) continue;
        best_score = score;
        out.encoded = std::move(picture.encoded);
        out.width = picture.width;
        out.height = picture.height;
        out.rgba = std::move(picture.rgba);
    }
    out.native = sound && wide_enough;
    return best_score != 0;
}

} // namespace

std::vector<std::string> files_in_folder(const std::string_view folder) {
    std::error_code error;
    if (folder.empty()) return {};
    const auto root = steam::path_from_utf8(folder);
    if (!fs::is_directory(root, error)) return {};
    struct Candidate { std::string lowered; std::string exact; };
    std::vector<Candidate> found;
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        std::error_code entry_error;
        if (!it->is_regular_file(entry_error)) continue;
        auto exact = steam::path_to_utf8(it->path().filename());
        auto lowered = steam::lower_ascii(exact);
        if (lowered.size() > 4 && lowered.compare(lowered.size() - 4, 4, ".ico") == 0)
            found.push_back({std::move(lowered), std::move(exact)});
    }
    // icon.ico first; directory order is not stable between hosts, so the rest sorts by lowered, then exact name.
    std::sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) {
        const bool first = a.lowered == "icon.ico", second = b.lowered == "icon.ico";
        if (first != second) return first;
        return a.lowered != b.lowered ? a.lowered < b.lowered : a.exact < b.exact;
    });
    std::vector<std::string> files;
    files.reserve(found.size());
    for (const auto& candidate : found)
        files.push_back(steam::path_to_utf8(root / steam::path_from_utf8(candidate.exact)));
    return files;
}

std::vector<std::string> files_in_mod(const std::string_view mod_folder) {
    if (mod_folder.empty()) return {};
    auto files = files_in_folder(mod_folder);
    auto data = files_in_folder(steam::path_to_utf8(steam::path_from_utf8(mod_folder) / "Data"));
    files.insert(files.end(), data.begin(), data.end());
    return files;
}

std::optional<Icon> read_icon(const std::string_view path) {
    if (path.empty()) return std::nullopt;
    // The mod core's bounded reader (binary, so any file's bytes come through).
    const auto content = steam::read_text_file(steam::path_from_utf8(path), max_file_bytes);
    if (!content || content->size() < 8) return std::nullopt;
    std::vector<std::uint8_t> bytes(content->begin(), content->end());

    Icon icon;
    icon.path = std::string(path);
    const Bytes view(bytes);
    if (is_ico(view)) {
        if (!read_ico(view, icon)) return std::nullopt;
        return icon;
    }
    const auto format = sniff(view);
    if (!format) return std::nullopt;
    icon.format = *format;
    if (*format == Format::bmp) {
        if (view.size() < bmp_file_header + bmp_info_header) return std::nullopt;
        const std::size_t pixel_at = le32(view, 10);
        if (pixel_at < bmp_file_header + bmp_info_header) return std::nullopt;
        if (!decode_bitmap(view.subspan(bmp_file_header), pixel_at - bmp_file_header, false, max_side, icon))
            return std::nullopt;
        return icon;
    }
    const auto dimensions = *format == Format::png ? png_size(view)
        : *format == Format::jpeg ? jpeg_size(view) : webp_size(view);
    if (!within(dimensions, max_side)) return std::nullopt;
    icon.width = dimensions->width;
    icon.height = dimensions->height;
    icon.encoded = std::move(bytes);
    return icon;
}

std::optional<Icon> choose(const std::span<const std::string> mod_folders, const std::span<const std::string> fallbacks,
                           const Accept accept, void* const context, std::vector<std::string>* const skipped) {
    const auto attempt = [&](const std::string& path, const bool from_mod) -> std::optional<Icon> {
        auto icon = read_icon(path);
        if (icon) {
            icon->from_mod = from_mod;
            if (accept == nullptr || accept(*icon, context)) return icon;
        }
        if (skipped) skipped->push_back(path);
        return std::nullopt;
    };
    for (const auto& folder : mod_folders)
        for (const auto& path : files_in_mod(folder))
            if (auto icon = attempt(path, true)) return icon;
    for (const auto& path : fallbacks) {
        if (path.empty()) continue;
        if (auto icon = attempt(path, false)) return icon;
    }
    return std::nullopt;
}

} // namespace eawr::mods::window_icon
