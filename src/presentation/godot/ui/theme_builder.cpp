#include "ui/theme_builder.hpp"
#include "eawr/vfs/vfs.hpp"

#include "eawr/core/diagnostic.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/transform2d.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sstream>
#include <utility>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

namespace model = presentation::ui;

[[nodiscard]] String text(const std::string_view value) {
    return String::utf8(value.data(), static_cast<int64_t>(value.size()));
}

[[nodiscard]] Color colour(const data::ui::Rgba& value) {
    return {static_cast<float>(value.red) / 255.0F, static_cast<float>(value.green) / 255.0F,
            static_cast<float>(value.blue) / 255.0F, static_cast<float>(value.alpha) / 255.0F};
}

[[nodiscard]] std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return value;
}

[[nodiscard]] Vector2i scaled(const std::uint32_t width, const std::uint32_t height, const double scale_x,
                              const double scale_y) {
    return {std::max(1, static_cast<int>(std::lround(width * scale_x))),
            std::max(1, static_cast<int>(std::lround(height * scale_y)))};
}

// The cache_ key of a slot cut at texel size `texels` and drawn at scale_x, scale_y.
[[nodiscard]] std::string sized_key(const std::string& key, const Vector2i texels, const double scale_x, const double scale_y) {
    const Vector2i size = scaled(static_cast<std::uint32_t>(texels.x), static_cast<std::uint32_t>(texels.y), scale_x, scale_y);
    return key + "__" + std::to_string(size.x) + "x" + std::to_string(size.y);
}

} // namespace

Ref<Image> texture_image(const assets::Texture& texture, std::string& failure) {
    if (texture.mips.empty()) {
        failure = "decoded without a base mip level";
        return {};
    }
    const assets::MipLevel& mip = texture.mips.front();
    Image::Format format = Image::FORMAT_MAX;
    std::uint32_t bytes_per_pixel{};
    switch (texture.format) {
    case assets::PixelFormat::rgba8:
    case assets::PixelFormat::bgra8: format = Image::FORMAT_RGBA8; bytes_per_pixel = 4; break;
    case assets::PixelFormat::bgr8: format = Image::FORMAT_RGB8; bytes_per_pixel = 3; break;
    case assets::PixelFormat::l8: format = Image::FORMAT_L8; bytes_per_pixel = 1; break;
    case assets::PixelFormat::a8: format = Image::FORMAT_LA8; bytes_per_pixel = 1; break;
    case assets::PixelFormat::bc1: format = Image::FORMAT_DXT1; break;
    case assets::PixelFormat::bc2: format = Image::FORMAT_DXT3; break;
    case assets::PixelFormat::bc3: format = Image::FORMAT_DXT5; break;
    case assets::PixelFormat::bc4: format = Image::FORMAT_RGTC_R; break;
    case assets::PixelFormat::bc5: format = Image::FORMAT_RGTC_RG; break;
    case assets::PixelFormat::bc7: format = Image::FORMAT_BPTC_RGBA; break;
    }
    if (bytes_per_pixel != 0 && mip.row_pitch != texture.width * bytes_per_pixel) {
        failure = "base mip is not tightly packed";
        return {};
    }
    // One pass from the decoded bytes into the engine buffer: no intermediate
    // full-page vector, and the swizzle runs in place on that buffer.
    PackedByteArray packed;
    if (texture.format == assets::PixelFormat::a8) {
        // One stored alpha byte per pixel becomes a white luminance/alpha pair.
        packed.resize(static_cast<int64_t>(mip.bytes.size() * 2U));
        uint8_t* out = packed.ptrw();
        for (std::size_t index = 0; index < mip.bytes.size(); ++index) {
            out[index * 2U] = 0xFF;
            out[index * 2U + 1U] = static_cast<uint8_t>(mip.bytes[index]);
        }
    } else {
        packed.resize(static_cast<int64_t>(mip.bytes.size()));
        if (!mip.bytes.empty()) std::memcpy(packed.ptrw(), mip.bytes.data(), mip.bytes.size());
        uint8_t* out = packed.ptrw();
        const std::size_t size = mip.bytes.size();
        if (texture.format == assets::PixelFormat::bgra8) {
            for (std::size_t at = 0; at + 3U < size; at += 4U) std::swap(out[at], out[at + 2U]);
        } else if (texture.format == assets::PixelFormat::bgr8) {
            for (std::size_t at = 0; at + 2U < size; at += 3U) std::swap(out[at], out[at + 2U]);
        }
    }
    Ref<Image> image = Image::create_from_data(static_cast<int32_t>(texture.width), static_cast<int32_t>(texture.height),
                                               false, format, packed);
    packed = PackedByteArray(); // the image is now the only owner: flip_y below works in place
    if (image.is_null() || image->is_empty()) {
        failure = "could not be adopted as an engine image";
        return {};
    }
    if (image->is_compressed() && image->decompress() != OK) {
        failure = "block-compressed payload could not be decompressed";
        return {};
    }
    image->convert(Image::FORMAT_RGBA8);
    if (texture.source_origin == assets::ImageOrigin::bottom_left) image->flip_y();
    return image;
}

namespace {

std::atomic<std::size_t> live_ui_textures{0};

[[nodiscard]] detail::SharedPageCache<UiTextures::SharedPage>& page_cache() {
    static detail::SharedPageCache<UiTextures::SharedPage> cache;
    return cache;
}

// One engine texture per picture file and drawn size, for every screen.
[[nodiscard]] detail::PictureIndex& picture_index() {
    static detail::PictureIndex index;
    return index;
}

[[nodiscard]] Ref<ImageTexture> living_picture(const std::uint64_t id) {
    return id == 0 ? Ref<ImageTexture>() : Ref<ImageTexture>(Object::cast_to<ImageTexture>(ObjectDB::get_instance(id)));
}

// The picture file as it sits on disk; empty when the view cannot say (a patched file, a preparation view): not shared.
[[nodiscard]] std::optional<detail::AtlasStampKey> picture_stamp(const vfs::Vfs& files, const std::string& path,
                                                                const assets::LooseIcon* icon) {
    const auto record = icon ? core::Result<vfs::AssetRecord>::success(icon->record) : files.stat(path);
    if (!record) return std::nullopt;
    const auto source = files.source_stamp(record.value());
    if (!source) return std::nullopt;
    return detail::AtlasStampKey{record.value().canonical_path, record.value().source_id, record.value().layer_id,
        source->container, source->container_size, source->container_mtime, source->entry_offset, record.value().size};
}

// --eawr-memory-attribution (the same switch as the other memory diagnostics): one line per UiTextures.
[[nodiscard]] bool memory_attribution_enabled() {
    static const bool enabled = [] {
        OS* os = OS::get_singleton();
        return os != nullptr && os->get_cmdline_user_args().has("--eawr-memory-attribution");
    }();
    return enabled;
}

} // namespace

UiTextures::InstanceToken::InstanceToken() noexcept { live_ui_textures.fetch_add(1, std::memory_order_relaxed); }
UiTextures::InstanceToken::InstanceToken(const InstanceToken&) noexcept { live_ui_textures.fetch_add(1, std::memory_order_relaxed); }
UiTextures::InstanceToken::~InstanceToken() { live_ui_textures.fetch_sub(1, std::memory_order_relaxed); }

std::size_t UiTextures::live_instances() noexcept { return live_ui_textures.load(std::memory_order_relaxed); }
std::size_t UiTextures::live_pages() { return page_cache().live_pages(); }

UiTextures::UiTextures(std::shared_ptr<const SharedPage> page, const vfs::Vfs& filesystem, const std::string_view page_path)
    : filesystem_(filesystem), page_(std::move(page)), page_failure_(page_->failure) {
    if (!page_failure_.empty()) page_failure_ = std::string(page_path) + ": " + page_failure_;
}

namespace {

[[nodiscard]] std::shared_ptr<const UiTextures::SharedPage> private_page(assets::MegaTextureAtlas& atlas) {
    auto page = std::make_shared<UiTextures::SharedPage>();
    page->image = texture_image(atlas.page, page->failure);
    // The engine image owns the page pixels; the decoded copy is never read again.
    atlas.page.mips = std::vector<assets::MipLevel>();
    return page;
}

} // namespace

UiTextures::UiTextures(assets::MegaTextureAtlas& atlas, const vfs::Vfs& filesystem)
    : UiTextures(private_page(atlas), filesystem, atlas.page.source.logical_path) {}

namespace {

// One engine image per atlas file (#8579): the first screen decodes it, later screens of the same file (same
// source, layer and stored bytes, so another mod's page never matches) share it without decoding it again.
[[nodiscard]] std::shared_ptr<const UiTextures::SharedPage> decoded_page(const assets::EncodedMegaTextureAtlas& stored,
                                                                         bool& built) {
    const detail::AtlasPageKey key = detail::atlas_page_key(stored.page_source, stored.page_bytes);
    return page_cache().acquire(key, [&] {
        built = true;
        UiTextures::SharedPage decoded;
        auto texture = assets::decode_page(stored);
        if (!texture) {
            decoded.decode_error = texture.error();
            return decoded;
        }
        decoded.image = texture_image(texture.value(), decoded.failure);
        // The engine image owns the page pixels; the decoded copy is never read again.
        texture.value().mips = std::vector<assets::MipLevel>();
        decoded.header = std::move(texture.value());
        return decoded;
    });
}

// The page `read_atlas` found already held, else the decode (or byte-key hit) of the bytes it read.
[[nodiscard]] std::shared_ptr<const UiTextures::SharedPage> shared_page(const UiTextures::StoredAtlas& stored,
                                                                        bool& built) {
    if (stored.held) return stored.held;
    auto page = decoded_page(stored.atlas, built);
    if (stored.stamp) page_cache().remember(*stored.stamp, page);
    return page;
}

} // namespace

core::Result<UiTextures::StoredAtlas> UiTextures::read_atlas(const vfs::Vfs& filesystem, const std::string_view mtd_path) {
    struct Lookup final {
        const vfs::Vfs& filesystem;
        std::optional<detail::AtlasStampKey> stamp;
        std::shared_ptr<const SharedPage> held;
    } lookup{filesystem, {}, {}};
    auto atlas = assets::read_mega_texture_atlas(filesystem, mtd_path, [](const vfs::AssetRecord& record, void* context) {
        Lookup& found = *static_cast<Lookup*>(context);
        const auto source = found.filesystem.source_stamp(record);
        if (!source) return false; // a preparation view: read and hash as ever
        found.stamp = detail::AtlasStampKey{record.canonical_path, record.source_id, record.layer_id, source->container,
            source->container_size, source->container_mtime, source->entry_offset, record.size};
        found.held = page_cache().find(*found.stamp);
        return found.held != nullptr;
    }, &lookup);
    if (!atlas) return core::Result<StoredAtlas>::failure(atlas.error());
    return core::Result<StoredAtlas>::success(
        StoredAtlas{std::move(atlas.value()), std::move(lookup.stamp), std::move(lookup.held)});
}

core::Result<UiTextures::Loaded> UiTextures::load_atlas(const vfs::Vfs& filesystem, const std::string_view mtd_path) {
    auto stored = read_atlas(filesystem, mtd_path);
    if (!stored) return core::Result<Loaded>::failure(stored.error());
    return load_atlas(filesystem, mtd_path, std::move(stored.value()));
}

core::Result<UiTextures::Loaded> UiTextures::load_atlas(const vfs::Vfs& filesystem, const std::string_view mtd_path,
                                                       StoredAtlas stored) {
    bool built = false;
    std::shared_ptr<const SharedPage> page = shared_page(stored, built);
    if (page->decode_error) return core::Result<Loaded>::failure(*page->decode_error);
    const std::string page_path = stored.atlas.page_source.logical_path;
    // The stored bytes are no longer needed: the page is decoded or shared.
    stored.atlas.page_bytes = std::vector<std::byte>();
    auto bound = assets::bind_mega_texture(std::move(stored.atlas.directory), page->header);
    if (!bound) return core::Result<Loaded>::failure(bound.error());
    std::unique_ptr<UiTextures> textures(new UiTextures(page, filesystem, page_path));
    textures->mtd_path_ = std::string(mtd_path);
    if (memory_attribution_enabled()) {
        const Ref<Image> image = page->image;
        const int64_t wide = image.is_valid() ? image->get_width() : 0;
        const int64_t tall = image.is_valid() ? image->get_height() : 0;
        UtilityFunctions::print("EAWR ui_page path=", text(page_path),
            " size=", wide, "x", tall, " bytes=", wide * tall * 4, // RGBA8
            " shared=", built ? "new" : "reused",
            " holders=", static_cast<int64_t>(page.use_count()),
            " live_instances=", static_cast<int64_t>(live_instances()),
            " live_pages=", static_cast<int64_t>(live_pages()));
    }
    return core::Result<Loaded>::success(Loaded{std::move(bound.value()), std::move(textures)});
}

namespace {

// Every image here is RGBA8 (texture_image converts), so its size is width * height * 4.
[[nodiscard]] std::uint64_t image_bytes(const Ref<Image>& image) {
    return static_cast<std::uint64_t>(image->get_width()) * static_cast<std::uint64_t>(image->get_height()) * 4U;
}

} // namespace

std::uint64_t UiTextures::release_images() {
    std::uint64_t bytes = 0;
    // A private page (no atlas file to read it back from) stays.
    if (page_ && !mtd_path_.empty()) {
        if (page_.use_count() == 1 && page_->image.is_valid()) bytes += image_bytes(page_->image);
        page_.reset();
    }
    return bytes + release_pictures();
}

std::uint64_t UiTextures::release_pictures() {
    std::uint64_t bytes = 0;
    for (auto entry = standalone_.begin(); entry != standalone_.end();) {
        // A picture that failed stays recorded as failed, so it is not asked for again.
        if (entry->second.is_null()) { ++entry; continue; }
        bytes += image_bytes(entry->second);
        entry = standalone_.erase(entry);
    }
    return bytes;
}

bool UiTextures::reload_page() {
    // #8590: the page was released for a running campaign; read it again (from the shared cache when another screen
    // holds it, else from the data).
    const auto began = std::chrono::steady_clock::now();
    auto stored = read_atlas(filesystem_, mtd_path_);
    if (!stored) {
        problems_.push_back(mtd_path_ + ": " + core::format_diagnostic(stored.error()));
        page_failure_ = problems_.back(); // not asked for again
        return false;
    }
    bool built = false;
    page_ = shared_page(stored.value(), built);
    if (!page_->usable()) {
        page_failure_ = mtd_path_ + ": " + (page_->decode_error ? core::format_diagnostic(*page_->decode_error) : page_->failure);
        problems_.push_back(page_failure_);
        return false;
    }
    UtilityFunctions::print("EAWR ui textures page reloaded in ",
        static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()),
        " ms (", built ? "decoded" : "shared", ")");
    return true;
}

Ref<Texture2D> UiTextures::empty() {
    if (empty_.is_null()) {
        const Ref<Image> image = Image::create_empty(1, 1, false, Image::FORMAT_RGBA8);
        image->fill(Color(0, 0, 0, 0));
        empty_ = ImageTexture::create_from_image(image);
        empty_->set_meta(empty_piece_meta, true);
    }
    return empty_;
}

Ref<Texture2D> UiTextures::texture(const model::ThemeTexture& slot, const double scale_x, const double scale_y) {
    if (slot.origin == model::TextureOrigin::none) return {};
    Ref<Image> source;
    Rect2i region;
    std::string key;
    // A submod's own icon is read outside its merged view; the engine reads a mod's JPEG from the plain one.
    const std::string file = lower(slot.logical_path);
    const bool jpeg = file.ends_with(".jpg") || file.ends_with(".jpeg");
    const bool icon_path = !jpeg && slot.logical_path.starts_with(assets::icon_folder);
    const auto& files = icon_path ? filesystem_.display_files() : filesystem_;
    const auto* icon = icon_path ? assets::loose_icons(files)->find(slot.logical_path) : nullptr;
    if (slot.origin == model::TextureOrigin::atlas) {
        const assets::AtlasRectangle& rect = slot.rectangle;
        if (rect.width == 0 || rect.height == 0) return missing_fallback_;
        region = Rect2i(static_cast<int32_t>(rect.x), static_cast<int32_t>(rect.y), static_cast<int32_t>(rect.width),
                        static_cast<int32_t>(rect.height));
        key = "atlas:" + lower(slot.texture);
        // #8590: a slot that was cut before is answered from cache_ without touching the page, so a page released for a
        // campaign is not read again for it.
        if (const auto cached = cache_.find(sized_key(key, region.size, scale_x, scale_y)); cached != cache_.end())
            return cached->second;
        if (!page_ && !mtd_path_.empty() && page_failure_.empty()) reload_page();
        const Ref<Image> atlas_page = page();
        if (atlas_page.is_null()) return missing_fallback_;
        if (region.get_end().x > atlas_page->get_width() || region.get_end().y > atlas_page->get_height())
            return missing_fallback_;
        source = atlas_page;
    } else if (slot.origin == model::TextureOrigin::standalone) {
        auto found = standalone_.find(slot.logical_path);
        if (found == standalone_.end()) {
            // Released picture whose slot was cut before: answered from cache_ (its size was kept).
            if (const auto known = standalone_size_.find(slot.logical_path); known != standalone_size_.end()) {
                if (const auto cached = cache_.find(sized_key("file:" + file, known->second, scale_x, scale_y));
                    cached != cache_.end())
                    return cached->second;
            }
            Ref<Image> image;
            // Another screen may show this file already: share its texture of this size, else take the pixels from it.
            if (const auto stamp = picture_stamp(files, slot.logical_path, icon)) {
                const auto shared = picture_index().find(*stamp, [](const std::uint64_t id) { return living_picture(id).is_valid(); });
                const Vector2i texels(shared.texel_width, shared.texel_height);
                const Vector2i wanted = scaled(static_cast<std::uint32_t>(texels.x), static_cast<std::uint32_t>(texels.y), scale_x, scale_y);
                if (const Ref<ImageTexture> same = living_picture(shared.sized(wanted.x, wanted.y)); same.is_valid()) {
                    standalone_size_[slot.logical_path] = texels;
                    cache_.emplace(sized_key("file:" + file, texels, scale_x, scale_y), same);
                    return same;
                }
                if (!shared.made.empty()) {
                    // RGBA8 without mips: the card gives back exactly the pixels it was given.
                    if (const Ref<ImageTexture> other = living_picture(shared.made.front().id); other.is_valid()) image = other->get_image();
                    if (image.is_valid() && (image->get_format() != Image::FORMAT_RGBA8 || image->get_size() != texels)) image.unref();
                }
            }
            std::string failure;
            if (image.is_valid()) {
                // no file is read
            } else if (jpeg) {
                // A mod's JPEG (the asset loader reads TGA and DDS): the engine decodes it.
                auto bytes = filesystem_.open(slot.logical_path);
                if (bytes && !model::jpeg_refusal(bytes.value()).empty()) {
                    failure = model::jpeg_refusal(bytes.value());  // never hand an unbounded JPEG to the decoder
                } else if (bytes) {
                    PackedByteArray packed;
                    packed.resize(static_cast<int64_t>(bytes.value().size()));
                    if (!bytes.value().empty()) std::memcpy(packed.ptrw(), bytes.value().data(), bytes.value().size());
                    image.instantiate();
                    if (image->load_jpg_from_buffer(packed) != OK) {
                        image.unref();
                        failure = "JPEG could not be decoded";
                    } else {
                        image->convert(Image::FORMAT_RGBA8);
                    }
                } else {
                    failure = core::format_diagnostic(bytes.error());
                }
            } else if (auto loaded = icon ? icon->load(files) : assets::load_texture(files, slot.logical_path)) {
                image = texture_image(loaded.value(), failure);
            } else {
                failure = core::format_diagnostic(loaded.error());
            }
            if (image.is_null()) problems_.push_back(slot.logical_path + ": " + failure);
            else standalone_size_[slot.logical_path] = Vector2i(image->get_width(), image->get_height());
            found = standalone_.emplace(slot.logical_path, image).first;
        }
        if (found->second.is_null()) return missing_fallback_;
        source = found->second;
        region = Rect2i(0, 0, source->get_width(), source->get_height());
        key = "file:" + file;
    } else {
        return missing_fallback_;
    }
    const Vector2i size = scaled(static_cast<std::uint32_t>(region.size.x), static_cast<std::uint32_t>(region.size.y),
                                 scale_x, scale_y);
    key = sized_key(key, region.size, scale_x, scale_y);
    if (const auto cached = cache_.find(key); cached != cache_.end()) return cached->second;
    // Texel resolution; the size override scales it at draw time, so a piece
    // is resampled once, by the GPU.
    Ref<ImageTexture> texture = ImageTexture::create_from_image(source->get_region(region));
    texture->set_size_override(size);
    cache_.emplace(key, texture);
    if (slot.origin == model::TextureOrigin::standalone) {
        if (const auto stamp = picture_stamp(files, slot.logical_path, icon))
            picture_index().add(*stamp, region.size.x, region.size.y, {size.x, size.y, texture->get_instance_id()});
    }
    return texture;
}

ThemeBuildTask::ThemeBuildTask(const model::ThemeModel& model, UiTextures& textures, FontProvider& fonts)
    : model_(model), textures_(textures), fonts_(fonts) {
    theme_.instantiate();
}

void ThemeBuildTask::add_texture(const model::ThemeStyle& style, const model::ThemeTexture& slot) {
    const StringName type(text(style.name));
    static const bool timing = OS::get_singleton() && OS::get_singleton()->has_environment("EAWR_OPTIONS_TIMING");
    const auto started = timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    Ref<Texture2D> texture = textures_.texture(slot, model_.scale_x, model_.scale_y);
    if (timing) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count();
        if (elapsed >= 10000) UtilityFunctions::print("EAWR options slow theme texture: style ", text(style.name),
            "; slot ", text(slot.slot), "; texture ", text(slot.texture), "; path ", text(slot.logical_path), "; us ", elapsed);
    }
    if (texture.is_null()) {
        texture = textures_.empty();
        ++counts_.empty_icons;
    }
    theme_->set_icon(StringName(text(slot.slot)), type, texture);
    ++counts_.icons;
}

void ThemeBuildTask::add_font(const model::ThemeStyle& style, const model::ThemeFont& font) {
    const StringName type(text(style.name));
    // UI-F2: glyph_height high at the unstretched average width, so the advances are the unstretched face's. The engine's
    // variation transform moves outlines only, never advances: ask for the unstretched size and stretch the outlines up.
    const bool stretched = font.pixels.width_em > 0 && font.pixels.glyph_height > 0
        && font.pixels.glyph_height != font.pixels.width_em;
    const int size = stretched ? font.pixels.width_em : font.pixels.glyph_height;
    std::ostringstream key;
    key << font.resolved.face << '|' << static_cast<int>(font.resolved.source) << '|'
        << font.character_padding << '|' << size << '|' << (stretched ? font.pixels.glyph_height : 0);
    Ref<FontVariation>& variation = variations_[key.str()];
    if (variation.is_null()) {
        variation.instantiate();
        const Ref<Font> base = fonts_.font(font.resolved);
        variation->set_base_font(base);
        if (font.character_padding != 0) variation->set_spacing(TextServer::SPACING_GLYPH, font.character_padding);
        if (stretched) {
            const float height_scale = static_cast<float>(font.pixels.glyph_height) / static_cast<float>(size);
            variation->set_variation_transform(Transform2D(1, 0, 0, height_scale, 0, 0));
            // The line metrics stay those of the stretched glyph height (the transform does not move them either).
            variation->set_spacing(TextServer::SPACING_TOP,
                static_cast<int>(std::lround(base->get_ascent(font.pixels.glyph_height) - base->get_ascent(size))));
            variation->set_spacing(TextServer::SPACING_BOTTOM,
                static_cast<int>(std::lround(base->get_descent(font.pixels.glyph_height) - base->get_descent(size))));
        }
    }
    const String role = text(data::ui::to_string(font.role));
    theme_->set_font(StringName(role), type, variation);
    theme_->set_font_size(StringName(role), type, size);
    theme_->set_color(StringName(role + String("_top")), type, colour(font.top_color));
    theme_->set_color(StringName(role + String("_bottom")), type, colour(font.bottom_color));
    theme_->set_constant(StringName(role + String("_emboss")), type, font.emboss ? 1 : 0);
    theme_->set_constant(StringName(role + String("_outline")), type, font.outline ? 1 : 0);
    theme_->set_constant(StringName(role + String("_cell_ascent")), type, font.cell_ascent);
    theme_->set_constant(StringName(role + String("_cell_descent")), type, font.cell_descent);
    ++counts_.fonts;
}

bool ThemeBuildTask::step() {
    if (next_ > model_.variations.size()) return true;
    const auto& style = next_ == 0 ? model_.defaults : model_.variations[next_ - 1];
    if (!style_started_) {
        if (!style.base.empty()) theme_->set_type_variation(StringName(text(style.name)), StringName(text(style.base)));
        ++counts_.styles;
        style_started_ = true;
    }
    if (texture_index_ < style.textures.size()) {
        add_texture(style, style.textures[texture_index_++]);
        return false;
    }
    if (font_index_ < style.fonts.size()) {
        add_font(style, style.fonts[font_index_++]);
        return false;
    }
    if (next_ == 0) {
        theme_->set_type_variation(StringName(text(model::theme_type)), StringName(text(kit_base_type)));
        theme_->set_constant("scale_permille", text(model::theme_type),
                             static_cast<int32_t>(std::lround(std::min(model_.scale_x, model_.scale_y) * 1000.0)));
    }
    ++next_;
    texture_index_ = font_index_ = 0;
    style_started_ = false;
    counts_.font_variations = variations_.size();
    if (next_ <= model_.variations.size()) return false;
    textures_.release_pictures(); // every slot of this theme has its texture
    return true;
}

Ref<Theme> build_theme(const model::ThemeModel& theme_model, UiTextures& textures, FontProvider& fonts,
                       ThemeBuildSummary* summary) {
    ThemeBuildTask task(theme_model, textures, fonts);
    while (!task.step()) {}
    if (summary != nullptr) *summary = task.summary();
    return task.theme();
}

} // namespace eawr::presentation::godot_backend
