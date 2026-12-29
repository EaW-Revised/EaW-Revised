#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/text.hpp"

#include "eawr/core/sha256.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace eawr::presentation::ui {
namespace {

constexpr std::uint64_t max_cache_file_bytes = 4U * 1024U * 1024U;

[[nodiscard]] bool ieq(const std::string_view left, const std::string_view right) noexcept {
    return core::iequals(left, right);
}

core::Diagnostic cache_warning(const std::string& path, std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(diagnostic_codes::font_cache_face);
    diagnostic.severity = core::Severity::warning;
    diagnostic.message = std::move(message);
    diagnostic.logical_path = path;
    return diagnostic;
}

} // namespace

const CachedFace* FontCache::find(const std::string_view face) const noexcept {
    for (const CachedFace& cached : faces) {
        if (ieq(cached.face, face)) return &cached;
    }
    return nullptr;
}

std::string font_cache_path(const std::string_view face) {
    return std::string(font_cache_prefix) + "/" + std::string(face) + ".ttf";
}

FontCache load_font_cache(const vfs::Vfs& filesystem, std::string directory) {
    FontCache cache;
    cache.directory = std::move(directory);
    for (const std::string_view face : embedded_faces) {
        const std::string path = font_cache_path(face);
        const auto record = filesystem.stat(path);
        if (!record) {
            cache.diagnostics.push_back(cache_warning(path, std::string(face) + " is not in the font cache; run "
                                                                "tools/fonts/extract_eaw_fonts.py"));
            continue;
        }
        if (record.value().size > max_cache_file_bytes) {
            cache.diagnostics.push_back(cache_warning(path, std::string(face) + " cache file is too large"));
            continue;
        }
        auto bytes = filesystem.open(path);
        if (!bytes) {
            // The underlying read error can include the player's full cache path.
            cache.diagnostics.push_back(cache_warning(path, "Could not read " + path));
            continue;
        }
        CachedFace cached;
        cached.face = std::string(face);
        cached.logical_path = path;
        cached.bytes = std::move(bytes.value());
        auto names = data::ui::read_sfnt_face(cached.bytes);
        if (!names) {
            cache.diagnostics.push_back(cache_warning(path, std::string(face) + " cache file is not a valid "
                                                                "TrueType font: " + names.error().message));
            continue;
        }
        if (!ieq(names.value().full_name, face) && !ieq(names.value().postscript_name, face)) {
            cache.diagnostics.push_back(cache_warning(path, std::string(face) + " cache file holds "
                                                                + names.value().full_name));
            continue;
        }
        cached.names = std::move(names.value());
        cached.sha256 = core::sha256_hex(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(cached.bytes.data()), cached.bytes.size()));
        cache.faces.push_back(std::move(cached));
    }
    return cache;
}

bool is_embedded_face(const std::string_view face) noexcept {
    return std::any_of(embedded_faces.begin(), embedded_faces.end(),
                       [&](const std::string_view embedded) { return ieq(embedded, face); });
}

std::optional<SystemFace> match_system_face(const std::string_view face, const std::span<const std::string> families) {
    const auto family = [&](const std::string_view name) -> const std::string* {
        for (const std::string& candidate : families) {
            if (ieq(candidate, name)) return &candidate;
        }
        return nullptr;
    };
    if (const std::string* whole = family(face)) return SystemFace{*whole, false};
    constexpr std::string_view bold = " Bold";
    if (face.size() > bold.size() && ieq(face.substr(face.size() - bold.size()), bold)) {
        if (const std::string* stem = family(face.substr(0, face.size() - bold.size()))) return SystemFace{*stem, true};
    }
    // A host that lists only the base family (Windows folds Arial Black into Arial) still has the face as that family's
    // heaviest weight: the authored list face of the story summary, among others (legacy #6681). A whole family name,
    // when the host does list it, was taken above.
    constexpr std::string_view black = " Black";
    if (face.size() > black.size() && ieq(face.substr(face.size() - black.size()), black)) {
        if (const std::string* stem = family(face.substr(0, face.size() - black.size()))) return SystemFace{*stem, true};
    }
    // UI-F6: a host with no Arial family draws Arial, Arial Bold and Arial Black with an installed face made to Arial's
    // metrics, in the weight asked (Black as the substitute's bold). The Unicode face and other Arial styles are not covered.
    const std::string arial(mapper_pick_face);
    const bool regular = ieq(face, arial);
    const bool heavy = ieq(face, arial + std::string(bold)) || ieq(face, arial + std::string(black));
    if ((regular || heavy) && family(arial) == nullptr)
        for (const std::string_view substitute : arial_metric_faces)
            if (const std::string* found = family(substitute)) return SystemFace{*found, heavy};
    return std::nullopt;
}

std::string_view to_string(const FaceSource source) noexcept {
    switch (source) {
    case FaceSource::cache: return "cache";
    case FaceSource::system: return "system";
    case FaceSource::engine_default: return "engine_default";
    }
    return "engine_default";
}

ResolvedFont resolve_font(const FontRequest& request, const std::string_view language, const FontCache& cache,
                          const SystemFaceProbe& system) {
    ResolvedFont resolved;
    const bool russian = ieq(language, "russian");
    const bool unicode_only = russian || ieq(language, "japanese");
    resolved.point_size = russian ? std::max(request.point_size, russian_minimum_point_size) : request.point_size;
    std::vector<std::string_view> chain;
    if (!unicode_only) chain.push_back(request.face);
    chain.push_back(unicode_face);
    // UI-F5 (legacy #6721): the original asks the OS font mapper for a face by name, and for a Latin request the mapper's
    // usual pick when the face is not installed is Arial, in the weight asked. So an installed system face that is absent is
    // replaced by Arial (Arial Bold for a bold or black request) before the last resort, not by the all-caps title face. Only
    // when the authored face is absent: a host that has the face, or the Unicode face (tried first), resolves as before. Not for
    // an embedded face (its substitute is the cache), nor for the Russian and Japanese requests (the Unicode face or nothing).
    std::string mapper_pick;
    if (!unicode_only && !request.face.empty() && !is_embedded_face(request.face)) {
        const auto ends_with = [&](const std::string_view suffix) {
            return request.face.size() > suffix.size() && ieq(request.face.substr(request.face.size() - suffix.size()), suffix);
        };
        mapper_pick = ends_with(" Bold") || ends_with(" Black") ? std::string(mapper_pick_face) + " Bold" : std::string(mapper_pick_face);
        chain.push_back(mapper_pick);
    }
    chain.push_back(last_resort_face);
    for (std::size_t index = 0; index < chain.size(); ++index) {
        const std::string_view face = chain[index];
        const bool repeated = std::any_of(chain.begin(), chain.begin() + static_cast<std::ptrdiff_t>(index),
                                          [&](const std::string_view earlier) { return ieq(earlier, face); });
        if (repeated || face.empty()) continue;
        const bool embedded = is_embedded_face(face);
        const CachedFace* cached = embedded ? cache.find(face) : nullptr;
        if (cached != nullptr || (!embedded && system && system(face))) {
            resolved.face = cached != nullptr ? cached->face : std::string(face);
            resolved.source = cached != nullptr ? FaceSource::cache : FaceSource::system;
            resolved.substituted = !ieq(face, request.face);
            return resolved;
        }
        resolved.unavailable.emplace_back(face);
    }
    resolved.substituted = true;
    return resolved;
}

namespace {

std::uint32_t big_endian(const std::span<const std::byte> bytes, const std::size_t at, const std::size_t count) {
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < count; ++index) value = (value << 8U) | std::to_integer<std::uint32_t>(bytes[at + index]);
    return value;
}

std::int32_t signed_word(const std::span<const std::byte> bytes, const std::size_t at) {
    return static_cast<std::int16_t>(big_endian(bytes, at, 2U));
}

// A table of a TrueType file, empty when the file has none of that tag or is malformed.
std::span<const std::byte> font_table(const std::span<const std::byte> file, const std::uint32_t tag) {
    if (file.size() < 12U) return {};
    const std::size_t tables = big_endian(file, 4U, 2U);
    if (file.size() < 12U + tables * 16U) return {};
    for (std::size_t table = 0; table < tables; ++table) {
        const std::size_t record = 12U + table * 16U;
        if (big_endian(file, record, 4U) != tag) continue;
        const std::size_t offset = big_endian(file, record + 8U, 4U), length = big_endian(file, record + 12U, 4U);
        return offset > file.size() || length > file.size() - offset ? std::span<const std::byte>{} : file.subspan(offset, length);
    }
    return {};
}

} // namespace

std::vector<std::uint8_t> device_widths(const std::span<const std::byte> font_file, const std::int32_t pixels) {
    const auto table = font_table(font_file, 0x68646D78U); // 'hdmx'
    if (pixels <= 0 || pixels > 255 || table.size() < 8U) return {};
    const std::size_t records = big_endian(table, 2U, 2U), size = big_endian(table, 4U, 4U);
    if (size < 3U || records > (table.size() - 8U) / size) return {};
    for (std::size_t index = 0; index < records; ++index) {
        const std::size_t row = 8U + index * size;
        if (big_endian(table, row, 1U) != static_cast<std::uint32_t>(pixels)) continue;
        std::vector<std::uint8_t> widths(size - 2U); // one per glyph, then padding to four bytes
        for (std::size_t glyph = 0; glyph < widths.size(); ++glyph)
            widths[glyph] = static_cast<std::uint8_t>(big_endian(table, row + 2U + glyph, 1U));
        return widths;
    }
    return {};
}

std::optional<DeviceSize> device_size(const std::span<const std::byte> font_file, const std::int32_t cell_height, const std::int32_t average) {
    const auto head = font_table(font_file, 0x68656164U), os2 = font_table(font_file, 0x4F532F32U); // 'head', 'OS/2'
    if (cell_height <= 0 || average < 0 || head.size() < 20U || os2.size() < 78U) return std::nullopt;
    const double em = big_endian(head, 18U, 2U), letter = signed_word(os2, 2U);
    const double ascent = big_endian(os2, 74U, 2U), descent = big_endian(os2, 76U, 2U);
    if (em <= 0 || letter <= 0 || ascent + descent <= 0) return std::nullopt;
    const double proportion = cell_height * em / (ascent + descent);
    DeviceSize out;
    // The rows for square pixels: one per size in ascending order, with the cell's top and bottom in pixels.
    const auto table = font_table(font_file, 0x56444D58U); // 'VDMX'
    const std::size_t ratios = table.size() < 6U ? 0U : big_endian(table, 4U, 2U);
    for (std::size_t index = 0; index < ratios && 6U + ratios * 6U <= table.size(); ++index) {
        const std::size_t ratio = 6U + index * 4U;
        const auto x = big_endian(table, ratio + 1U, 1U);
        if (x != 0U && (big_endian(table, ratio + 2U, 1U) > x || x > big_endian(table, ratio + 3U, 1U))) continue;
        const std::size_t group = big_endian(table, 6U + ratios * 4U + index * 2U, 2U);
        if (group + 4U > table.size()) break;
        const std::size_t rows = big_endian(table, group, 2U);
        if (rows > (table.size() - group - 4U) / 6U) break;
        for (std::size_t row = 0; row < rows; ++row) {
            const std::size_t at = group + 4U + row * 6U;
            const TextCell cell{signed_word(table, at + 2U), -signed_word(table, at + 4U)};
            if (cell.ascent + cell.descent > cell_height) break;
            // Higher than the whole table: its last row decides nothing.
            if (row + 1U == rows && cell.ascent + cell.descent < cell_height) { out = {}; break; }
            out.pixels = static_cast<std::int32_t>(big_endian(table, at, 2U));
            out.cell = cell;
            if (cell.ascent + cell.descent == cell_height) break; // several sizes can share this cell: the first one counts
        }
        break;
    }
    if (out.pixels <= 0 || out.cell.ascent + out.cell.descent <= 0) {
        out.pixels = std::max(1, static_cast<std::int32_t>(std::lround(proportion)));
        out.cell = {static_cast<std::int32_t>(std::lround(ascent * out.pixels / em)),
                    static_cast<std::int32_t>(std::lround(descent * out.pixels / em))};
    }
    // An asked width counts against the letters of the plain proportion, so it shrinks or grows with the size picked.
    out.across = average == 0 ? out.pixels : average * em / letter * out.pixels / proportion;
    out.average = static_cast<std::int32_t>(std::lround(letter * out.across / em));
    return out;
}

TextCell gdi_text_cell(const FontCache& cache, const ResolvedFont& resolved, const std::int32_t glyph_height) noexcept {
    if (resolved.source != FaceSource::cache) return {};
    const CachedFace* cached = cache.find(resolved.face);
    if (cached == nullptr || cached->names.units_per_em == 0U || cached->names.win_ascent == 0U) return {};
    const double pixels_per_unit = static_cast<double>(glyph_height) / cached->names.units_per_em;
    return {static_cast<std::int32_t>(std::lround(cached->names.win_ascent * pixels_per_unit)),
            static_cast<std::int32_t>(std::lround(cached->names.win_descent * pixels_per_unit))};
}

double centred_cell_baseline(const double box_top, const double box_height, const TextCell cell) noexcept {
    const double block = static_cast<double>(cell.ascent) + static_cast<double>(cell.descent);
    return std::round(box_top + (box_height - block) / 2.0 + static_cast<double>(cell.ascent));
}

std::vector<TextPass> text_passes(const bool outline, const bool smear) {
    std::vector<TextPass> passes;
    const std::int32_t ink_last = smear ? 1 : 0;
    if (outline) {
        for (std::int32_t dy = -1; dy <= 1; ++dy)
            for (std::int32_t dx = -1; dx <= ink_last + 1; ++dx)
                if (dy != 0 || dx < 0 || dx > ink_last) passes.push_back({dx, dy, true});
    }
    for (std::int32_t dx = 0; dx <= ink_last; ++dx) passes.push_back({dx, 0, false});
    return passes;
}

} // namespace eawr::presentation::ui
