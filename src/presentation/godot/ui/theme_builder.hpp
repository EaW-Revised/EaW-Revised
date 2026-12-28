#pragma once

// Godot theme builder for the UI kit (ticket UI-06 #229, docs/ui/ui-layer.md
// section 3.6). It turns a presentation::ui::ThemeModel into one Theme: the
// default style is the `EawrUi` type and every per-dialog, per-control and
// chained style a type variation, holding
//
// - one icon per skin slot, cut from the mega-texture page (or read from a
//   standalone texture file) at texel resolution and sized to the model's
//   UI-L3 scale, so a kit piece draws at its texture size;
// - per font role a font (the UI-F3 face as a FontVariation carrying the
//   Character_Padding and the UI-F2 height stretch), the size it is asked at
//   (UI-F1; the unstretched size for a stretched role), the
//   `<role>_top` and `<role>_bottom` colours and the `<role>_emboss`,
//   `<role>_outline`, `<role>_cell_ascent` and `<role>_cell_descent`
//   constants (kit.hpp).
//
// A slot written "none", or one whose texture resolves nowhere, gets an empty
// marker texture so it still overrides the base style.

#include "ui/font_provider.hpp"
#include "ui/kit.hpp"
#include "ui/shared_page_cache.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/ui/theme.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <godot_cpp/classes/font_variation.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/vector2i.hpp>
#include <godot_cpp/classes/theme.hpp>

#include <atomic>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <string>
#include <vector>
#include <utility>

namespace eawr::presentation::godot_backend {

// The (empty) base type the default `EawrUi` style is declared a variation of.
inline constexpr std::string_view kit_base_type = "EawrUiBase";

// The base mip of a decoded texture as an RGBA8, top-left-first image, or null
// with `failure` set.
[[nodiscard]] godot::Ref<godot::Image> texture_image(const assets::Texture& texture, std::string& failure);

// Slot textures for one atlas page and the VFS its standalone textures live in.
class UiTextures final {
public:
    // An atlas and the textures cut from it. The atlas keeps its directory and page metadata, never the decoded pixels.
    struct Loaded;
    struct SharedPage;

    // read_atlas(): the atlas's stored file, or the live shared page of that file (then atlas.page_bytes is empty).
    struct StoredAtlas final {
        assets::EncodedMegaTextureAtlas atlas;
        std::optional<detail::AtlasStampKey> stamp; // empty: a view with no source stamps
        std::shared_ptr<const SharedPage> held;     // pins the page until load_atlas takes it
    };

    // Reads the atlas (MTD and its backing page file), and takes the page into an engine image that is shared with every
    // other UiTextures built from the same atlas file (#8579): the page is only read (regions are cut from it), never
    // written. The stored page is looked up in the shared cache before it is decoded, so a page that is already held by
    // another screen is not decoded again; one whose source stamp matches is not even read (read_atlas).
    [[nodiscard]] static core::Result<Loaded> load_atlas(const vfs::Vfs& filesystem, std::string_view mtd_path);
    // The bytes may be read on a worker; engine image creation still runs on the caller's thread.
    [[nodiscard]] static core::Result<StoredAtlas> read_atlas(const vfs::Vfs& filesystem, std::string_view mtd_path);
    [[nodiscard]] static core::Result<Loaded> load_atlas(const vfs::Vfs& filesystem, std::string_view mtd_path,
                                                         StoredAtlas stored);

    // For an atlas that is already decoded (a shadowed lower-layer atlas, or an empty one after a failed load): takes the
    // page into an engine image of its own and frees the decoded copy. Not shared; prefer load_atlas.
    UiTextures(assets::MegaTextureAtlas& atlas, const vfs::Vfs& filesystem);

    // Why the page could not be read; empty when it was.
    [[nodiscard]] const std::string& page_failure() const noexcept { return page_failure_; }
    // The shared page: read only. Copy it (Image::duplicate) before changing a pixel.
    [[nodiscard]] godot::Ref<godot::Image> page() const { return page_ ? page_->image : godot::Ref<godot::Image>(); }
    // #8590: lets go of this screen's hold on the shared atlas page and drops the standalone pictures (the slot
    // textures already made stay). The page is freed once no screen holds it; the next slot that needs it reads it
    // again from the data (the same shared cache, so a page another screen still holds is not decoded twice). A
    // UiTextures that was not made by load_atlas keeps its page. Returns the bytes this call dropped from its own
    // hold (the page counts once, when this was the last holder).
    std::uint64_t release_images();
    // Drops the pixels of the standalone pictures only; a finished theme does it (ThemeBuildTask). The textures made of
    // them stay. A slot that later wants another size takes the pixels back from a texture of the same file.
    std::uint64_t release_pictures();
    // The slot's texture at texel resolution, sized to its texel size times
    // the scale; null for none, missing or unreadable slots (see problems()).
    [[nodiscard]] godot::Ref<godot::Texture2D> texture(const presentation::ui::ThemeTexture& slot, double scale_x,
                                                       double scale_y);
    // Optional cosmetic fallback; explicit none slots still stay empty.
    void set_missing_fallback(godot::Ref<godot::Texture2D> texture) { missing_fallback_ = std::move(texture); }
    // The empty marker texture.
    [[nodiscard]] godot::Ref<godot::Texture2D> empty();
    // Standalone textures that could not be read, one line each.
    [[nodiscard]] const std::vector<std::string>& problems() const noexcept { return problems_; }

    // UiTextures alive now and distinct atlas pages they hold (diagnostics, #8579).
    [[nodiscard]] static std::size_t live_instances() noexcept;
    [[nodiscard]] static std::size_t live_pages();

    // The engine page a UiTextures shares; `usable` is false when the page could not be read.
    struct SharedPage final {
        godot::Ref<godot::Image> image;
        std::string failure;                          // the engine image could not be made from the decoded page
        std::optional<core::Diagnostic> decode_error; // the stored page could not be decoded
        assets::Texture header;                       // the decoded page's metadata, without its pixels
        [[nodiscard]] bool usable() const noexcept {
            return image.is_valid() && failure.empty() && !decode_error.has_value();
        }
    };

private:
    UiTextures(std::shared_ptr<const SharedPage> page, const vfs::Vfs& filesystem, std::string_view page_path);

    // Counts the live UiTextures (copies and moves included).
    struct InstanceToken final {
        InstanceToken() noexcept;
        InstanceToken(const InstanceToken&) noexcept;
        InstanceToken& operator=(const InstanceToken&) noexcept { return *this; }
        ~InstanceToken();
    };
    // Reads the released page again (see release_images()); false when it cannot be.
    bool reload_page();
    const vfs::Vfs& filesystem_;
    std::shared_ptr<const SharedPage> page_;
    // The atlas file load_atlas() read, so release_images() can take the page back later; empty for a private page.
    std::string mtd_path_;
    std::string page_failure_;
    std::map<std::string, godot::Ref<godot::Image>> standalone_;
    // The size of each standalone picture that was read, kept when release_images() drops the pixels, so a slot
    // that is already in cache_ is answered without reading the picture again.
    std::map<std::string, godot::Vector2i> standalone_size_;
    std::map<std::string, godot::Ref<godot::ImageTexture>> cache_;
    godot::Ref<godot::ImageTexture> empty_;
    godot::Ref<godot::Texture2D> missing_fallback_;
    std::vector<std::string> problems_;
    InstanceToken token_;
};

struct UiTextures::Loaded final {
    assets::MegaTextureAtlas atlas;
    std::unique_ptr<UiTextures> textures;
};

struct ThemeBuildSummary final {
    std::size_t styles{};
    std::size_t icons{};
    std::size_t empty_icons{}; // none, missing or unreadable slots
    std::size_t fonts{};
    std::size_t font_variations{}; // distinct FontVariation resources
};

// Builds a theme resource per step, on the main thread. The inputs outlive this task.
class ThemeBuildTask final {
public:
    ThemeBuildTask(const presentation::ui::ThemeModel& model, UiTextures& textures, FontProvider& fonts);
    [[nodiscard]] bool step();
    [[nodiscard]] godot::Ref<godot::Theme> theme() const { return theme_; }
    [[nodiscard]] ThemeBuildSummary summary() const { return counts_; }
private:
    void add_texture(const presentation::ui::ThemeStyle& style, const presentation::ui::ThemeTexture& slot);
    void add_font(const presentation::ui::ThemeStyle& style, const presentation::ui::ThemeFont& font);
    const presentation::ui::ThemeModel& model_;
    UiTextures& textures_;
    FontProvider& fonts_;
    godot::Ref<godot::Theme> theme_;
    ThemeBuildSummary counts_;
    std::map<std::string, godot::Ref<godot::FontVariation>> variations_;
    std::size_t next_{};
    std::size_t texture_index_{};
    std::size_t font_index_{};
    bool style_started_{};
};

[[nodiscard]] godot::Ref<godot::Theme> build_theme(const presentation::ui::ThemeModel& model, UiTextures& textures,
                                                   FontProvider& fonts, ThemeBuildSummary* summary = nullptr);

} // namespace eawr::presentation::godot_backend
