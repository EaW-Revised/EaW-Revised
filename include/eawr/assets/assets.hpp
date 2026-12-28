#pragma once

#include "eawr/core/result.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace eawr::assets {

enum class ChainKind : std::uint8_t; // texture_chain.hpp

struct Source final {
    std::string logical_path;
    std::string source_id;
    std::string layer_id;
    vfs::AssetOrigin origin{vfs::AssetOrigin::loose};
    std::uint64_t stored_size{0};
    // Non-zero when the texture carries mip levels generated after loading (assets::extend_mip_chain): the number of levels
    // the file itself holds. A reader of `logical_path` gets those levels only.
    std::uint8_t authored_levels{0};
    // How those levels were generated; says nothing while authored_levels is 0 and no chain is wanted.
    ChainKind generated_chain{};
    // The texture holds the file's levels only, and the missing ones are still to be made that way (assets::want_mip_chain).
    bool chain_wanted{};
};

[[nodiscard]] Source source_from(const vfs::AssetRecord& record);

struct Vec2f final { float x{}, y{}; };
struct Vec3f final { float x{}, y{}, z{}; };
struct Vec4f final { float x{}, y{}, z{}, w{}; };

struct Notice final {
    std::uint32_t chunk_type{};
    std::uint64_t byte_offset{};
    std::uint64_t byte_size{};
    std::string message;
};

struct Bone final {
    std::string name;
    std::int32_t parent{-1};
    bool visible{true};
    std::uint32_t billboard{};
    // Twelve IEEE-754 values exactly as stored: three consecutive float4
    // source columns for vector-left float4x3 multiplication. Translation is
    // the fourth component of each column (elements 3, 7 and 11).
    std::array<float, 12> relative_transform{};
};

enum class ParameterKind : std::uint8_t { integer, scalar, vector3, vector4, texture };
using ParameterValue = std::variant<std::int32_t, float, Vec3f, Vec4f, std::string>;
struct MaterialParameter final { std::string name; ParameterKind kind{}; ParameterValue value{}; };

struct Vertex final {
    Vec3f position;
    Vec3f normal;
    std::array<Vec2f, 4> texcoord{};
    Vec3f tangent;
    Vec3f binormal;
    Vec4f color;
    std::array<std::uint32_t, 4> bone_indices{};
    std::array<float, 4> bone_weights{};
};

struct Submesh final {
    std::string shader;
    std::vector<MaterialParameter> parameters;
    std::string vertex_format;
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    std::vector<std::uint32_t> skin_bones;
};

struct Mesh final {
    std::string name;
    Vec3f bounds_min;
    Vec3f bounds_max;
    bool visible{true};
    bool collidable{false};
    std::int32_t bone{-1};
    std::vector<Submesh> submeshes;
};

struct Light final {
    std::string name;
    std::uint32_t type{};
    Vec3f color;
    float intensity{};
    float far_attenuation_end{};
    float far_attenuation_start{};
    float hotspot_size{};
    float falloff_size{};
    std::int32_t bone{-1};
};

struct Proxy final {
    std::string name;
    std::uint32_t bone{};
    bool visible{true};
    bool alternate_decrease_stays_hidden{false};
};

struct Dazzle final {
    Vec3f color;
    Vec3f position;
    float radius{};
    std::uint32_t texture_x{}, texture_y{}, texture_size{};
    std::string texture;
    float frequency{}, phase{}, bias{1.0F};
    bool night_only{}, visible{true};
    std::uint32_t bone{};
    std::string name;
};

struct Model final {
    Source source;
    std::vector<Bone> bones;
    std::vector<Mesh> meshes;
    std::vector<Light> lights;
    std::vector<Proxy> proxies;
    std::vector<Dazzle> dazzles;
    std::vector<Notice> notices;
};

enum class AnimationVersion : std::uint8_t { v1 = 1, v2 = 2 };
enum class Interpolation : std::uint8_t { step, linear, spherical };
struct AnimationSample final {
    Vec3f translation;
    Vec3f scale;
    Vec4f rotation;
    bool visible{true};
};
struct AnimationTrack final {
    std::string bone_name;
    std::uint32_t bone_index{};
    Interpolation translation_interpolation{Interpolation::linear};
    Interpolation scale_interpolation{Interpolation::linear};
    Interpolation rotation_interpolation{Interpolation::spherical};
    Interpolation visibility_interpolation{Interpolation::step};
    // UA-15: the exporter marked this bone as resting in its base pose for the whole clip. Playing the clip on its own
    // ignores the mark; a clip played as a layer leaves such a bone to the clip below. Version 2 clips only.
    bool rests_in_base_pose{};
    std::vector<AnimationSample> samples;
};
struct Animation final {
    Source source;
    AnimationVersion version{AnimationVersion::v1};
    std::uint32_t stored_frame_count{};
    std::uint32_t playable_frame_count{};
    float frames_per_second{};
    float duration_seconds{};
    std::vector<AnimationTrack> tracks;
    std::vector<Notice> notices;
};
// UA-14, the original's binding rule: a clip is kept only when the skeleton has one bone more than the clip has
// tracks, and then track i drives bone i + 1. Track names and stored indices are not compared.
[[nodiscard]] inline bool clip_fits_skeleton(const Model& model, const Animation& clip) noexcept {
    return model.bones.size() == clip.tracks.size() + 1U;
}

enum class PixelFormat : std::uint8_t {
    rgba8,
    bgra8,
    bgr8,
    l8,
    a8,
    bc1,
    bc2,
    bc3,
    bc4,
    bc5,
    bc7,
};
enum class ImageOrigin : std::uint8_t { top_left, bottom_left };
struct MipLevel final {
    std::uint32_t width{}, height{}, row_pitch{};
    std::vector<std::byte> bytes;
};
// The renderer's GPU-texture identity (see texture_digest.hpp): two independent digests of the format, size, level count and
// stored mip bytes.
struct TextureDigest final {
    std::uint64_t key{}, check{};

    friend bool operator==(const TextureDigest&, const TextureDigest&) = default;
};
struct Texture final {
    Source source;
    std::uint32_t width{}, height{};
    PixelFormat format{PixelFormat::rgba8};
    ImageOrigin source_origin{ImageOrigin::top_left};
    bool has_alpha{};
    std::vector<MipLevel> mips;
    std::vector<Notice> notices;
    // compute_texture_digest(*this), when a reader thread already took it after the final mip chain (the digest is a
    // pure function of the fields above, so this only saves the loader from hashing the pixels again). Anything that
    // changes format, size or mips afterwards must reset it; extend_mip_chain does.
    std::optional<TextureDigest> content_digest;
};

struct AtlasRectangle final {
    std::uint32_t x{}, y{}, width{}, height{};

    friend bool operator==(const AtlasRectangle&, const AtlasRectangle&) = default;
};

struct MegaTextureEntry final {
    std::string name;
    AtlasRectangle rectangle;
    bool has_alpha{};
    // MTD coordinates are top-left and are not stored with per-entry flips.
    // These explicit sampling flags are derived, not additional binary fields.
    bool flip_x{};
    bool flip_y{};
};

// Where a submod keeps its own interface icons, as a canonical path (docs/submod-patches.md).
inline constexpr std::string_view icon_folder = "data/eawr/icons/";

struct LooseIcon final {
    std::string path; // canonical path below icon_folder
    std::string layer_id;
    std::uint32_t width{}, height{};
    bool has_alpha{};
    vfs::AssetRecord record{}; // The selected copy can be hidden by an unreadable file at the same path.

    [[nodiscard]] core::Result<Texture> load(const vfs::Vfs& filesystem) const;
};

// The submods' own icons by name: a name replaces the icon of the sheet, a new name adds one.
struct LooseIcons final {
    std::map<std::string, LooseIcon, std::less<>> by_name;
    std::vector<std::string> notes; // files that are skipped or replaced by a stronger submod
    // Any case, with or without folder and image extension.
    [[nodiscard]] const LooseIcon* find(std::string_view name) const;
};

struct MegaTexture final {
    Source source;
    // Extension-free logical path shared by the .mtd and its .dds/.tga page.
    std::string backing_page_stem;
    std::vector<MegaTextureEntry> entries;
    // The icons that go before this sheet; null for a directory that was not loaded by its path in a mount.
    std::shared_ptr<const LooseIcons> loose{};

    [[nodiscard]] const LooseIcon* loose_icon(const std::string_view name) const { return loose ? loose->find(name) : nullptr; }
    // ASCII case-insensitive exact name; the final duplicate wins.
    [[nodiscard]] const MegaTextureEntry* find(std::string_view name) const noexcept;
    // Texture sibling tolerance deviation; excludes the authored name. May allocate.
    [[nodiscard]] const MegaTextureEntry* find_sibling(std::string_view name) const;
};

// A parsed MTD directory bound to the decoded backing page that supplied its
// validated pixel bounds. Both Source values are retained independently.
struct MegaTextureAtlas final {
    MegaTexture directory;
    Texture page;
};

// A parsed MTD directory and the stored bytes of its backing page file, read but not decoded (#8579): a caller that
// already holds the decoded page for this file (same source, layer and bytes) skips the decode, which for a 128 MiB page
// is a transient spike and tens of milliseconds. decode_page() + bind_mega_texture() give the same MegaTextureAtlas
// load_mega_texture_atlas() returns.
struct EncodedMegaTextureAtlas final {
    MegaTexture directory;
    Source page_source;
    std::vector<std::byte> page_bytes;
};

namespace diagnostic_codes {
inline constexpr std::string_view truncated = "EAWR-ASSET-0001";
inline constexpr std::string_view bounds = "EAWR-ASSET-0002";
inline constexpr std::string_view structure = "EAWR-ASSET-0003";
inline constexpr std::string_view limit = "EAWR-ASSET-0004";
inline constexpr std::string_view index = "EAWR-ASSET-0005";
inline constexpr std::string_view hierarchy_cycle = "EAWR-ASSET-0006";
inline constexpr std::string_view unsupported = "EAWR-ASSET-0007";
inline constexpr std::string_view texture_header = "EAWR-ASSET-0008";
inline constexpr std::string_view texture_format = "EAWR-ASSET-0009";
inline constexpr std::string_view source_mismatch = "EAWR-ASSET-0010";
inline constexpr std::string_view mega_texture_header = "EAWR-ASSET-0011";
inline constexpr std::string_view mega_texture_entry = "EAWR-ASSET-0012";
inline constexpr std::string_view mega_texture_page = "EAWR-ASSET-0013";
inline constexpr std::string_view mega_texture_rectangle = "EAWR-ASSET-0014";
inline constexpr std::string_view loose_icon = "EAWR-ASSET-0015";
} // namespace diagnostic_codes

[[nodiscard]] core::Result<Model> load_model(std::span<const std::byte> bytes, Source source);
[[nodiscard]] core::Result<Animation> load_animation(std::span<const std::byte> bytes, Source source);
[[nodiscard]] core::Result<Texture> load_texture(std::span<const std::byte> bytes, Source source);
[[nodiscard]] core::Result<MegaTexture> load_mega_texture(
    std::span<const std::byte> bytes, Source source);
[[nodiscard]] core::Result<MegaTextureAtlas> bind_mega_texture(
    MegaTexture directory, Texture page);

[[nodiscard]] core::Result<Model> load_model(const vfs::Vfs& filesystem, std::string_view logical_path);
[[nodiscard]] core::Result<Animation> load_animation(const vfs::Vfs& filesystem, std::string_view logical_path);
[[nodiscard]] core::Result<Texture> load_texture(const vfs::Vfs& filesystem, std::string_view logical_path);
[[nodiscard]] core::Result<MegaTexture> load_mega_texture(
    const vfs::Vfs& filesystem, std::string_view logical_path);
// Found and decoded once per mount. Display only: these files never enter a match's content agreement.
[[nodiscard]] std::shared_ptr<const LooseIcons> loose_icons(const vfs::Vfs& filesystem);
// Loose icons whose size is not the size of the sheet icon they replace.
[[nodiscard]] std::vector<std::string> loose_icon_size_notes(const MegaTexture& directory);
// Automatic lookup accepts exactly one sibling page named <stem>.dds or
// <stem>.tga. If both exist, callers must use the explicit page-path overload.
// Find an entry in shadowed directories, keeping each directory paired with its own page.
[[nodiscard]] core::Result<std::optional<MegaTextureAtlas>> load_shadowed_atlas_entry(
    const vfs::Vfs& filesystem, std::string_view mtd_path, std::string_view entry);
[[nodiscard]] core::Result<MegaTextureAtlas> load_mega_texture_atlas(
    const vfs::Vfs& filesystem, std::string_view mtd_path);
// Asked about an atlas's chosen page file; true: the caller already holds its decoded page.
using HavePage = bool (*)(const vfs::AssetRecord& page, void* context);
// The same MTD and sibling-page selection as load_mega_texture_atlas(filesystem, mtd_path), stopping before the decode.
// `have_page` (optional) is asked about the chosen page file before it is read; true leaves page_bytes empty, for a
// caller that already holds the decoded page of that file.
[[nodiscard]] core::Result<EncodedMegaTextureAtlas> read_mega_texture_atlas(
    const vfs::Vfs& filesystem, std::string_view mtd_path,
    HavePage have_page = nullptr, void* context = nullptr);
// Decodes the page file of read_mega_texture_atlas(); the bytes are not modified.
[[nodiscard]] core::Result<Texture> decode_page(const EncodedMegaTextureAtlas& atlas);
[[nodiscard]] core::Result<MegaTextureAtlas> load_mega_texture_atlas(
    const vfs::Vfs& filesystem, std::string_view mtd_path,
    std::string_view page_path);

[[nodiscard]] constexpr std::string_view to_string(PixelFormat format) noexcept {
    switch (format) {
    case PixelFormat::rgba8: return "rgba8";
    case PixelFormat::bgra8: return "bgra8";
    case PixelFormat::bgr8: return "bgr8";
    case PixelFormat::l8: return "l8";
    case PixelFormat::a8: return "a8";
    case PixelFormat::bc1: return "bc1";
    case PixelFormat::bc2: return "bc2";
    case PixelFormat::bc3: return "bc3";
    case PixelFormat::bc4: return "bc4";
    case PixelFormat::bc5: return "bc5";
    case PixelFormat::bc7: return "bc7";
    }
    return "unknown";
}

} // namespace eawr::assets
