#include "ui/font_provider.hpp"

#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/classes/text_server_manager.hpp>
#include <godot_cpp/classes/font_variation.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

#include <cstring>
#include <span>
#include <utility>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

namespace model = presentation::ui;

[[nodiscard]] std::string utf8(const String& value) {
    const CharString converted = value.utf8();
    return std::string(converted.get_data(), static_cast<std::size_t>(converted.length()));
}

} // namespace

FontProvider::FontProvider(model::FontCache cache) : cache_(std::move(cache)) {
    std::vector<model::CachedFace> readable;
    for (model::CachedFace& face : cache_.faces) {
        PackedByteArray bytes;
        bytes.resize(static_cast<int64_t>(face.bytes.size()));
        std::memcpy(bytes.ptrw(), face.bytes.data(), face.bytes.size());
        Ref<FontFile> file;
        file.instantiate();
        file->set_data(bytes);
        // The engine reads the face on first use; a face it cannot read has no name.
        if (file->get_font_name().is_empty()) {
            core::Diagnostic diagnostic;
            diagnostic.code = std::string(model::diagnostic_codes::font_cache_face);
            diagnostic.severity = core::Severity::warning;
            diagnostic.message = face.face + " cache file could not be loaded by the engine";
            diagnostic.logical_path = face.logical_path;
            cache_.diagnostics.push_back(std::move(diagnostic));
            continue;
        }
        files_.emplace(face.face, file);
        readable.push_back(std::move(face));
    }
    cache_.faces = std::move(readable);
    const PackedStringArray families = OS::get_singleton()->get_system_fonts();
    for (int64_t index = 0; index < families.size(); ++index) system_families_.push_back(utf8(families[index]));
}

model::ResolvedFont FontProvider::resolve(const model::FontRequest& request, const std::string_view language) const {
    const model::SystemFaceProbe probe = [this](const std::string_view face) {
        return model::match_system_face(face, system_families_).has_value();
    };
    return model::resolve_font(request, language, cache_, probe);
}

Ref<FontFile> FontProvider::cached_font(const std::string_view face) const {
    const model::CachedFace* cached = cache_.find(face);
    if (cached == nullptr) return {};
    const auto found = files_.find(cached->face);
    return found == files_.end() ? Ref<FontFile>() : found->second;
}

Ref<Font> FontProvider::font(const model::ResolvedFont& resolved, const bool bold) {
    if (resolved.source == model::FaceSource::cache) {
        // CARD-19 limitation: the cache supplies one authored face, with no
        // bold-variant mapping. Keep those glyphs even when bold is requested;
        // synthetic emboldening would invent a weight for bitmap/cache faces.
        // System faces below honour bold. A cached bold face must be requested
        // explicitly by its authored face name until variant metadata exists.
        if (Ref<FontFile> file = cached_font(resolved.face); file.is_valid()) return file;
    }
    if (resolved.source == model::FaceSource::system) {
        if (const auto match = model::match_system_face(resolved.face, system_families_)) {
            Ref<SystemFont>& font = system_fonts_[resolved.face + (bold ? ":bold" : "")];
            if (font.is_null()) {
                font.instantiate();
                PackedStringArray names;
                names.push_back(String::utf8(match->family.c_str()));
                font->set_font_names(names);
                font->set_font_weight(bold || match->bold ? 700 : 400);
            }
            return font;
        }
    }
    return ThemeDB::get_singleton()->get_fallback_font();
}

Ref<FontFile> FontProvider::command_file(const model::CachedFace& cached) const {
    PackedByteArray bytes;
    bytes.resize(static_cast<int64_t>(cached.bytes.size()));
    std::memcpy(bytes.ptrw(), cached.bytes.data(), cached.bytes.size());
    Ref<FontFile> file;
    file.instantiate();
    file->set_data(bytes);
    file->set_hinting(TextServer::HINTING_NORMAL);
    file->set_subpixel_positioning(TextServer::SUBPIXEL_POSITIONING_DISABLED);
    file->set_keep_rounding_remainders(false);
    return file;
}

Ref<Font> FontProvider::command_font(const model::ResolvedFont& resolved, const int pixels) {
    const auto key = resolved.face + ":command:" + std::to_string(pixels);
    if (const auto found = command_fonts_.find(key); found != command_fonts_.end()) return found->second;
    Ref<Font> base = font(resolved, true);
    float embolden = 0.0F;
    if (resolved.source == model::FaceSource::cache) {
        if (const auto* cached = cache_.find(resolved.face)) {
            Ref<FontFile> file = command_file(*cached);
            // GHUD-S66 approximation: retain an already heavy authored face;
            // add one device pixel for lighter faces. FreeType's variation
            // strength is size/16, so this does not grow with resolution.
            if (file->get_font_weight() < 600 && pixels > 0) embolden = 16.0F / static_cast<float>(pixels);
            base = file;
        }
    }
    Ref<FontVariation> variation;
    variation.instantiate();
    variation->set_base_font(base);
    variation->set_variation_embolden(embolden);
    // GHUD-S66: the measured lighter-face bold request also adds one pixel
    // to each character advance, including spaces; weight alone does not.
    if (embolden > 0.0F) variation->set_spacing(TextServer::SPACING_GLYPH, 1);
    Dictionary features;
    features["kern"] = 0;
    features["liga"] = 0;
    variation->set_opentype_features(features);
    command_fonts_.emplace(key, variation);
    return variation;
}

Ref<Font> FontProvider::gdi_font(const model::ResolvedFont& resolved, const int pixels) {
    if (resolved.source != model::FaceSource::system || pixels >= 18) return command_font(resolved, pixels);
    const auto match = model::match_system_face(resolved.face, system_families_);
    if (!match) return command_font(resolved, pixels);
    Ref<Font>& slot = gdi_fonts_[resolved.face];
    if (slot.is_null()) {
        Ref<SystemFont> font;
        font.instantiate();
        PackedStringArray names;
        names.push_back(String::utf8(match->family.c_str()));
        font->set_font_names(names);
        font->set_font_weight(700);
        font->set_antialiasing(TextServer::FONT_ANTIALIASING_NONE);
        font->set_hinting(TextServer::HINTING_NORMAL);
        font->set_subpixel_positioning(TextServer::SUBPIXEL_POSITIONING_DISABLED);
        slot = font;
    }
    return slot;
}

RetailText FontProvider::retail_text(const model::ResolvedFont& resolved, const int pixels) {
    const auto key = resolved.face + ":retail:" + std::to_string(pixels);
    if (const auto found = retail_texts_.find(key); found != retail_texts_.end()) return found->second;
    RetailText result;
    Ref<Font> base = font(resolved, true);
    if (resolved.source == model::FaceSource::cache) {
        if (const auto* cached = cache_.find(resolved.face)) {
            Ref<FontFile> file = command_file(*cached);
            // A lighter face is thickened by drawing it twice (the original's bold request smears the glyph one pixel
            // to the right and adds a pixel to the advance); a heavy authored face is kept as it is.
            result.smear = file->get_font_weight() < 600 && pixels > 0;
            base = file;
        }
    }
    Ref<FontVariation> variation;
    variation.instantiate();
    variation->set_base_font(base);
    if (result.smear) variation->set_spacing(TextServer::SPACING_GLYPH, 1);
    Dictionary features;
    features["kern"] = 0;
    features["liga"] = 0;
    variation->set_opentype_features(features);
    result.font = variation;
    retail_texts_.emplace(key, result);
    return result;
}

PackedByteArray FontProvider::bold_file(const model::ResolvedFont& resolved) const {
    const auto match = model::match_system_face(resolved.face, system_families_);
    if (!match) return {};
    const String path = OS::get_singleton()->get_system_font_path(String::utf8(match->family.c_str()), 700);
    return path.is_empty() ? PackedByteArray() : FileAccess::get_file_as_bytes(path);
}

std::optional<model::DeviceSize> FontProvider::device_size(
    const model::ResolvedFont& resolved, const int cell_height, const int average) const {
    if (resolved.source == model::FaceSource::cache) {
        const auto* cached = cache_.find(resolved.face);
        return cached ? model::device_size(cached->bytes, cell_height, average) : std::nullopt;
    }
    if (resolved.source != model::FaceSource::system) return std::nullopt;
    const PackedByteArray file = bold_file(resolved);
    return model::device_size(std::as_bytes(std::span(file.ptr(), static_cast<std::size_t>(file.size()))), cell_height, average);
}

std::shared_ptr<const std::vector<std::uint8_t>> FontProvider::device_widths(const model::ResolvedFont& resolved,
                                                                         const int pixels) {
    if (resolved.source != model::FaceSource::system) return nullptr;
    const auto key = resolved.face + ":" + std::to_string(pixels);
    if (const auto found = device_widths_.find(key); found != device_widths_.end()) return found->second;
    std::shared_ptr<const std::vector<std::uint8_t>> result;
    const PackedByteArray file = bold_file(resolved);
    auto widths = model::device_widths(std::as_bytes(std::span(file.ptr(), static_cast<std::size_t>(file.size()))), pixels);
    if (!widths.empty()) result = std::make_shared<const std::vector<std::uint8_t>>(std::move(widths));
    device_widths_.emplace(key, result);
    return result;
}

namespace {

// The device width of one character, or -1 when the line keeps the font's own advances.
[[nodiscard]] int device_advance(const RetailText& retail, const int pixels, const char32_t character) {
    const TypedArray<RID> faces = retail.font->get_rids();
    if (faces.is_empty()) return -1;
    const auto glyph = TextServerManager::get_singleton()->get_primary_interface()->font_get_glyph_index(
        faces[0], pixels, static_cast<std::int64_t>(character), 0);
    return glyph > 0 && static_cast<std::size_t>(glyph) < retail.widths->size()
        ? (*retail.widths)[static_cast<std::size_t>(glyph)] : -1;
}

// Every character has a device width: a line the table cannot place (a fallback face's glyph) is drawn as before.
[[nodiscard]] bool device_placed(const RetailText& retail, const int pixels, const String& text) {
    if (!retail.widths || retail.widths->empty()) return false;
    for (int index = 0; index < text.length(); ++index)
        if (device_advance(retail, pixels, text[index]) < 0) return false;
    return true;
}

} // namespace

double retail_text_width(const RetailText& retail, const int pixels, const String& text) {
    if (!device_placed(retail, pixels, text))
        return retail.font->get_string_size(text, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels).x;
    double width = 0;
    for (int index = 0; index < text.length(); ++index) width += device_advance(retail, pixels, text[index]);
    return width;
}

void draw_retail_text(CanvasItem& item, const RetailText& retail, const int pixels, const String& text,
                      const Vector2 baseline, const Color& ink, const bool outline, const Color& outline_colour) {
    if (retail.font.is_null() || pixels <= 0 || text.is_empty()) return;
    const bool placed = device_placed(retail, pixels, text);
    // Each pass covers the whole line, so a later glyph's outline never cuts into an earlier glyph's ink.
    for (const model::TextPass& pass : model::text_passes(outline, retail.smear)) {
        Vector2 at = baseline + Vector2(static_cast<float>(pass.dx), static_cast<float>(pass.dy));
        const Color& colour = pass.outline ? outline_colour : ink;
        if (!placed) {
            retail.font->draw_string(item.get_canvas_item(), at, text, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels, colour);
            continue;
        }
        for (int index = 0; index < text.length(); ++index) {
            retail.font->draw_char(item.get_canvas_item(), at, static_cast<std::int64_t>(text[index]), pixels, colour);
            at.x += static_cast<float>(device_advance(retail, pixels, text[index]));
        }
    }
}

} // namespace eawr::presentation::godot_backend
