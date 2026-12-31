#pragma once

#include "eawr/core/result.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstddef>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <typeindex>
#include <vector>
#include <utility>

namespace eawr::core { struct ContentInputReceipt; }

namespace eawr::vfs {

struct PatchDraft;   // eawr/vfs/patches.hpp
struct PatchFeature; // eawr/vfs/patches.hpp

struct ArchiveSpec {
    std::filesystem::path path;
    std::string source_id;
    std::string logical_prefix;
    // Place in the shared archive order of the layers whose search_order is not `layer`; the higher rank wins.
    std::uint32_t rank{0};
    // Not empty: only the entries below this canonical folder are mounted.
    std::string only_under{};
};

// How a layer takes part in the search order.
enum class SearchOrder : std::uint8_t {
    layer,         // by itself, at its place in the mount list: its loose files, then its archives
    game,          // one order with the other non-`layer` mounts: every such layer's loose files, then all their archives by rank
    fallback_game, // as `game`, but its loose files come after every archive (the base game under the expansion)
};

// Mounts are supplied highest-precedence first (MODPATH leaf, its dependencies,
// expansion, then base). active_archives are supplied lowest-precedence first.
struct MountSpec {
    std::string layer_id;
    std::filesystem::path data_root;
    std::string loose_logical_prefix{"data"};
    std::vector<ArchiveSpec> active_archives;
    SearchOrder search_order{SearchOrder::layer};
};

// Where a mounted asset's bytes sit on disk: the file (archive or loose) and the byte offset in it. Only for ordering
// reads; the bytes are read through open().
struct ReadLocation {
    std::string source;
    std::uint64_t offset{0};
    std::filesystem::path native{}; // `source` as the platform's own path, whatever the code page
};

// Where a mounted asset's bytes come from, as a cache key for facts derived from them: the container file (the archive, or
// the loose file itself) by native path, size and modification time, and the entry's byte offset inside it. No byte of
// the asset is read (docs/mod-content-digest.md has the trust model of path/size/time stamps).
struct SourceStamp {
    std::string container;
    std::uint64_t container_size{0};
    std::int64_t container_mtime{0}; // the filesystem's own tick count, compared for equality only
    std::uint64_t entry_offset{0};
};

// One file inside a .meg that is read without mounting it.
struct ArchiveEntry {
    std::string canonical_path;
    std::string original_path;
    std::uint64_t offset{0};
    std::uint64_t size{0};
};

struct ArchiveProbe {
    std::string source_id;
    std::uint64_t archive_size{0};
    std::uint64_t entry_count{0};
    std::uint64_t filename_count{0};
    std::string format{"MEG-v1"};
};

struct ManifestResolution {
    MountSpec mount;
    std::string manifest_source_id;
    std::vector<std::string> declared_archives;
    std::vector<std::string> missing_archives;
};

namespace diagnostic_codes {
inline constexpr std::string_view invalid_path = "EAWR-VFS-0001";
inline constexpr std::string_view not_found = "EAWR-VFS-0002";
inline constexpr std::string_view native_io = "EAWR-VFS-0003";
inline constexpr std::string_view loose_case_collision = "EAWR-VFS-0004";
inline constexpr std::string_view truncated_archive = "EAWR-VFS-0005";
inline constexpr std::string_view archive_bounds = "EAWR-VFS-0006";
inline constexpr std::string_view archive_index = "EAWR-VFS-0007";
inline constexpr std::string_view archive_limit = "EAWR-VFS-0008";
inline constexpr std::string_view archive_path_collision = "EAWR-VFS-0009";
inline constexpr std::string_view manifest_invalid = "EAWR-VFS-0010";
inline constexpr std::string_view mount_invalid = "EAWR-VFS-0011";
inline constexpr std::string_view manifest_absent = "EAWR-VFS-0012";
inline constexpr std::string_view content_unagreed = "EAWR-VFS-0013";
inline constexpr std::string_view patch_unfit = "EAWR-VFS-0014";
inline constexpr std::string_view archive_format = "EAWR-VFS-0015";
inline constexpr std::string_view patch_present = "EAWR-VFS-0016";
} // namespace diagnostic_codes

[[nodiscard]] core::Result<std::string> canonicalize(std::string_view logical_path);

// One folder's own manifest-declared archives plus the engine's exact conventional
// SFX and patch slots, as a `layer` mount. It never mounts an arbitrary discovered *.meg file.
// Base/expansion require a manifest; other layers without one yield no archives,
// log manifest_absent, and leave manifest_source_id empty. A game with mod roots
// uses resolve_manifest_chain, which applies the order across folders.
[[nodiscard]] core::Result<ManifestResolution> resolve_manifest_mount(
    std::string layer_id,
    const std::filesystem::path& data_root
);

using LayerRoot = std::pair<std::string, std::filesystem::path>;

inline constexpr std::string_view revised_layer_id = "builtin:revised";
inline constexpr std::string_view revised_layer_folder = "Revised";
inline constexpr std::array<std::string_view, 9> revised_presentation_xml{
    "data/xml/revisedbuildtray.xml", "data/xml/revisedbuildtraygroups.xml",
    "data/xml/revisedgiftsfx.xml", "data/xml/revisedincomebreakdown.xml", "data/xml/revisedlightscale.xml", "data/xml/revisedplanetsearch.xml",
    "data/xml/revisedselectionsfx.xml", "data/xml/selectioncontrols.xml",
    "data/xml/sfxeventfilesadditions.xml"};

// Inserts the built-in layer before expansion, below all user layers.
// Returns false only when enabled and the configured/package directory is absent.
[[nodiscard]] bool insert_revised_layer(std::vector<LayerRoot>& roots, bool enabled,
    const std::filesystem::path& player_folder, const std::filesystem::path& override_root = {});

// A mod may name its containing folder or the data root itself. Its Data folder is found in any upper or lower case.
[[nodiscard]] std::filesystem::path mod_data_root(const std::filesystem::path& root);

// The folders of the quoted leaf;parent;... CLI value, one per ';' segment (an empty segment stays an empty path), without
// losing native path encoding. A directory whose own name contains ';' is one folder. mod_chain_roots names these.
[[nodiscard]] std::vector<std::filesystem::path> mod_chain_folders(const std::filesystem::path& chain);

// Split the quoted leaf;parent;... CLI value without losing native path encoding.
[[nodiscard]] std::vector<LayerRoot> mod_chain_roots(const std::filesystem::path& chain);

// Loose files of one layer by logical path, found WITHOUT a mount (the layer's logical prefix, case-insensitive
// components, no symbolic links), for start-up work that has to run beside the mount. They read no file the mount's own
// reads would not and never decide which asset wins; a result is a hint. nullopt/0: the layer holds no such loose file.
[[nodiscard]] std::optional<std::uint64_t> loose_file_size(const MountSpec& layer, std::string_view logical_path);
[[nodiscard]] std::optional<std::string> read_loose_text(const MountSpec& layer, std::string_view logical_path,
    std::size_t max_bytes);
// Reads the file front to back and drops the bytes (its pages stay in the OS file cache); returns the bytes read.
std::uint64_t prefetch_loose_file(const MountSpec& layer, std::string_view logical_path);

// The game's search order over roots given leaf > parent > expansion > base (ML-05/07/08/09, docs/vfs.md):
// loose files of every current root, then the current game's archives, then the base game's archives and loose
// files. The current game has one manifest (the first root's that has one) followed by Patch.meg, Patch2.meg and
// 64Patch.meg; each of those names is mounted once, from the first root that holds it. Archives a root holds that
// no name reaches are not mounted. One result per root, in order; a manifest that does not take part is not read.
[[nodiscard]] core::Result<std::vector<ManifestResolution>> resolve_manifest_chain(
    std::span<const LayerRoot> ordered_roots);

// SPA-01..03 (docs/vfs.md): the Data folders of the player's own Steam installation. From then on a base or expansion root
// without Patch2.meg or 64Patch.meg is mounted with Steam's, read where they are. Fails, and sets nothing, unless both
// folders have both archives. A program calls it once, before it mounts anything; two empty paths clear it.
[[nodiscard]] core::Result<void> use_steam_patches(
    const std::filesystem::path& expansion_data, const std::filesystem::path& base_data);

// SHF-01..03 (docs/vfs.md): plays with the files every edition has. From then on a base or expansion root is mounted as if
// it had no Patch2.meg and no 64Patch.meg; a mod's own are mounted as ever. Fails while use_steam_patches is set, and the
// other way round. A program calls it once, before it mounts anything.
[[nodiscard]] core::Result<void> use_shared_files(bool on);

[[nodiscard]] core::Result<ArchiveProbe> probe_meg_archive(
    const std::filesystem::path& archive_path,
    std::string source_id
);

// The entries of one archive in its own order, under `logical_prefix`, validated as at a mount. For tools that look at
// an archive the game does not mount.
[[nodiscard]] core::Result<std::vector<ArchiveEntry>> list_meg_entries(
    const std::filesystem::path& archive_path,
    const std::string& source_id,
    const std::string& logical_prefix = {}
);

// The .meg files under a data root, mounted or not, as (path below the root with '/', native path), sorted. Links are
// not followed and a folder that cannot be listed is left out.
[[nodiscard]] std::vector<std::pair<std::string, std::filesystem::path>> find_meg_files(
    const std::filesystem::path& data_root);

// Streams `size` bytes at `offset` of one native file into a caller-owned, nonempty buffer: the bytes of an entry of an
// archive that is not mounted (a mounted asset is read through its Vfs). False when the range cannot be read whole.
[[nodiscard]] bool read_file_range(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t size,
    std::span<std::byte> buffer, const std::function<void(std::span<const std::byte>)>& consume);

// The text of every <File> element under an XML include list's root, in order; nullopt when the bytes are no XML.
[[nodiscard]] std::optional<std::vector<std::string>> include_list_entries(std::span<const std::byte> bytes);

// Positional reads inside one mounted asset's bytes (a loose file or an archive entry), for a caller that needs a few
// header words of a large asset and not the whole of it. Offsets are relative to the asset's first byte.
class RangeReader final {
public:
    RangeReader(RangeReader&&) noexcept;
    RangeReader& operator=(RangeReader&&) noexcept;
    ~RangeReader();
    // Fills `out` with the bytes at `offset`; false when the range lies outside the asset or cannot be read.
    [[nodiscard]] bool read(std::uint64_t offset, std::span<std::byte> out);

private:
    friend class Vfs;
    struct State;
    explicit RangeReader(std::unique_ptr<State> state) noexcept;
    std::unique_ptr<State> state_;
};

class Vfs final {
public:
    Vfs();
    ~Vfs();
    Vfs(Vfs&&) noexcept;
    Vfs& operator=(Vfs&&) noexcept;
    Vfs(const Vfs&) = delete;
    Vfs& operator=(const Vfs&) = delete;

    // `merge_patches` false: every file as it is on disk, for views of the files themselves (docs/submod-patches.md).
    [[nodiscard]] static core::Result<Vfs> mount(std::span<const MountSpec> ordered_layers, bool merge_patches = true);

    // Private MP preparation view: shares mount indices/cache ownership, records consumed bytes, then freezes its
    // complete read set. The source remains unrestricted. Sealed reads verify bytes before exposing any to callers;
    // metadata only exposes agreed records, so an unknown path cannot bypass the contract through a decoded cache.
    [[nodiscard]] static core::Result<Vfs> preparation_view(std::shared_ptr<const Vfs> source,
        std::span<const core::ContentInputReceipt> known_inputs);
    // Cached immutable inputs supply their original consumed-byte hash, never a hash of a later file version.
    // Unrestricted VFS instances ignore these receipts; after seal, this only verifies already-agreed receipts.
    [[nodiscard]] core::Result<void> remember_content_inputs(std::span<const core::ContentInputReceipt> inputs) const;
    [[nodiscard]] core::Result<std::vector<core::ContentInputReceipt>> seal_content() const;
    [[nodiscard]] bool has_content_contract() const noexcept;
    // Diagnostic work only: never included in the agreement or simulation state.
    struct ModelRefreshCost { std::uint64_t entries{}, elapsed_ns{}; };
    void record_model_refresh(std::uint64_t elapsed_ns) const;
    [[nodiscard]] ModelRefreshCost model_refresh_cost() const;
    // Decode-ahead bytes are not simulation inputs until an ordered consumer supplies their receipt. Before seal
    // this does not grow the closure; after seal it verifies/refuses exactly like open(). Never a late-read bypass.
    [[nodiscard]] core::Result<std::vector<std::byte>> open_for_prefetch(std::string_view logical_path) const;

    [[nodiscard]] core::Result<std::vector<std::byte>> open(std::string_view logical_path) const;
    // The first min(size, max_bytes) bytes of the effective winner, read without the rest of the asset (#5197: a picker
    // that needs only a header does not read every file whole).
    [[nodiscard]] core::Result<std::vector<std::byte>> open_prefix(std::string_view logical_path,
                                                                   std::uint64_t max_bytes) const;
    // Read one exact candidate returned by this mounted VFS. This lets callers
    // qualify archive entry names independently of their logical mount prefix.
    // When archive_name is supplied, an archive candidate must bear that exact
    // canonical raw entry name, excluding its logical mount prefix.
    [[nodiscard]] core::Result<std::vector<std::byte>> open(const AssetRecord& candidate,
                                                          std::string_view archive_name = {}) const;
    // Streams one exact mounted candidate into a caller-owned, nonempty buffer.
    // Each callback span is valid only during the call and never exceeds buffer.size().
    // Empty assets succeed without callbacks; failures may follow partial delivery.
    [[nodiscard]] core::Result<void> read_chunks(const AssetRecord& candidate, std::span<std::byte> buffer,
        const std::function<void(std::span<const std::byte>)>& consume) const;
    // A positional reader over one exact mounted candidate; nullopt where read_location is (no native bytes to seek in,
    // or the candidate is not in the mounted view). The caller then reads the asset through open().
    [[nodiscard]] std::optional<RangeReader> open_range(const AssetRecord& candidate) const;
    // The same, keeping the open file of `previous` when the candidate lies in that file (thousands of entries of one archive).
    [[nodiscard]] std::optional<RangeReader> open_range(const AssetRecord& candidate, std::optional<RangeReader> previous) const;
    // The disk location of one exact mounted candidate; nullopt when it is not in the mounted view.
    [[nodiscard]] std::optional<ReadLocation> read_location(const AssetRecord& candidate) const;
    // The stamp of one exact mounted candidate's source (one stat per container, remembered for the life of the mount);
    // nullopt when the candidate is not in the mounted view, its container cannot be read, or this is a preparation view
    // (like read_location, a view with a content contract never exposes native locations).
    [[nodiscard]] std::optional<SourceStamp> source_stamp(const AssetRecord& candidate) const;
    // A hex SHA-256 of the mounted view: every asset's path, layer, origin, source, size and offset in mount order, and the size
    // and time of every archive container (one stat per archive, remembered like source_stamp). A loose file counts by path and
    // size only. Computed once per mount. It identifies "the same files in the same layers" for facts derived from many
    // files at once (the setup map list); a per-file source_stamp or content hash is still the key of a fact about one file.
    // nullopt for a preparation view (it never exposes native locations).
    [[nodiscard]] std::optional<std::string> view_identity() const;
    [[nodiscard]] core::Result<AssetRecord> stat(std::string_view logical_path) const;
    [[nodiscard]] core::Result<std::vector<AssetRecord>> enumerate(
        std::string_view prefix = {},
        std::string_view extension = {}
    ) const;
    [[nodiscard]] core::Result<std::vector<AssetRecord>> enumerate_raw(
        std::string_view prefix = {},
        std::string_view extension = {}
    ) const;
    [[nodiscard]] core::Result<std::vector<AssetRecord>> candidates(std::string_view logical_path) const;
    // Mounted layer IDs in descending precedence, including layers with no assets.
    [[nodiscard]] std::span<const std::string> layer_ids() const noexcept;
    // The submod patches the mount found, in the order it merged them (docs/submod-patches.md). A merged file keeps its
    // record's path, layer and source with the merged size, and every read gives its merged bytes. It has no read_location,
    // range reader or source_stamp, because the file on disk holds other bytes.
    [[nodiscard]] std::span<const PatchFeature> patch_features() const noexcept;

    // The patch file that says what the full copy of `logical_path` in this layer changes against the layers below it, proven
    // by merging it (docs/submod-patches.md). It writes nothing; the copy has to go before the patch can take its place.
    [[nodiscard]] PatchDraft draft_patch(std::string_view logical_path, const std::string& layer_id) const;

    // The mount behind a preparation view, else this one. For files that only change what a player sees (text strings and
    // icons of a submod): read from here they never enter a match's content agreement.
    [[nodiscard]] const Vfs& display_files() const noexcept { return source_ ? *source_ : *this; }

    // Immutable decoded resources belong to this mounted content set. The VFS
    // owns their lifetime without depending on the libraries that decode them.
    template<class T> [[nodiscard]] std::shared_ptr<T> attachment() const {
        return std::static_pointer_cast<T>(attachment(typeid(T), []() -> std::shared_ptr<void> {
            return std::make_shared<T>();
        }));
    }

private:
    [[nodiscard]] std::shared_ptr<void> attachment(std::type_index type,
        std::shared_ptr<void> (*create)()) const;
    struct Impl;
    explicit Vfs(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    struct ContentReads;
    std::shared_ptr<const Vfs> source_;
    std::shared_ptr<ContentReads> content_reads_;
};

} // namespace eawr::vfs
