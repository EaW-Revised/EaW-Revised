#pragma once

#include "eawr/core/heap_optional.hpp"
#include "eawr/core/interned_string.hpp"
#include "eawr/core/result.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::diagnostics { class OwnerCensus; }
namespace eawr::data {

enum class Profile : std::uint8_t { eaw, foc, remake };
enum class Category : std::uint8_t { game_object, hardpoint, ability, faction, campaign, sfx };
enum class SchemaStatus : std::uint8_t { known, deprecated, unknown };
enum class MergeMode : std::uint8_t { replace, merge, ignored };
enum class ValueProvenance : std::uint8_t { own, inherited, added, overridden, merged };

// The three strings repeat on every node and attribute of a file, so they are shared handles (one pool entry per
// distinct value); they read as const std::string.
struct SourceLocation {
    core::InternedString logical_path;
    core::InternedString source_id;
    core::InternedString layer_id;
    std::uint64_t line{1};
    std::uint64_t column{1};
};

// `schema_ref` points into the built-in schema table (static text), empty when the schema does not name the tag.
struct XmlAttribute {
    core::InternedString name;
    std::string value;
    SourceLocation source;
    SchemaStatus schema_status{SchemaStatus::unknown};
    std::string_view schema_ref;
};

struct XmlNode {
    core::InternedString name;
    std::string raw_text;
    std::vector<XmlAttribute> attributes;
    std::vector<XmlNode> children;
    SourceLocation source;
    SchemaStatus schema_status{SchemaStatus::unknown};
    std::string_view schema_ref;
    MergeMode merge_mode{MergeMode::replace};
    bool multiple_allowed{false};
};

struct Definition {
    std::string id;
    std::string type_name;
    std::string schema_type_name;
    Category category{Category::game_object};
    XmlNode root;
    std::size_t registry_order{0};
    std::size_t definition_order{0};
    bool active{true};
    bool winner{false};
    bool namespace_winner{false}; // strongest definition within category

    // ML-27: only repeated base lists need a derived value. The root keeps every
    // authored occurrence for inspection, source diagnostics and later edits.
    struct JoinedBehaviorList {
        std::size_t last_child;
        XmlNode value;
    };
    std::vector<JoinedBehaviorList> joined_behavior_lists{};
    [[nodiscard]] const JoinedBehaviorList* joined_behavior_list(std::string_view tag) const noexcept;
};

// ML-24: the real value a blank or `TBD` occurrence leaves in place.
struct InheritedValue {
    XmlNode value;
    std::string source_object_id;
};

struct EffectiveValue {
    XmlNode value;
    ValueProvenance provenance{ValueProvenance::own};
    std::string source_object_id;
    // HeapOptional, not std::optional: most values displace nothing and inherit no placeholder value, and an inline
    // optional reserved a whole XmlNode and a whole InheritedValue in every record of every resolved object.
    core::HeapOptional<XmlNode> displaced_value;
    // Set when `value` is a placeholder over an earlier real occurrence in the chain.
    core::HeapOptional<InheritedValue> inherited_real;
};

// WGA-363/364: derived state at the end of the XML parse timeline.
struct TypeMemberFlags {
    bool ground_company_member{};
    bool squadron_member{};
    friend bool operator==(const TypeMemberFlags&, const TypeMemberFlags&) = default;
};

// A Company_Units / Squadron_Units slot whose name resolves to no game object. The member-marking pass skips that slot and
// goes on (EAWR recovery policy under RGC-154: the debug build's behaviour for it is undefined, not a retail claim).
struct MemberRosterNote {
    std::string owner;
    std::string tag; // Company_Units or Squadron_Units
    std::size_t slot{};
    std::string name;
    std::string logical_path;
    std::uint64_t line{1};
    friend bool operator==(const MemberRosterNote&, const MemberRosterNote&) = default;
};

// SG-CLS-01: whether an element name is one FoC's game-object files use (ASCII case-insensitive).
[[nodiscard]] bool is_foc_object_class(std::string_view name);

struct EffectiveObject {
    std::string object_id;
    // The object's class. FoC reads no class from the element name (one type class for every element), so an
    // element name that is not a FoC class is replaced by the nearest class named along the variant chain, then by
    // the class the effective tags imply (SG-CLS-01). An object that lists squadron units (and no company units)
    // is a Squadron whatever its element is called (`tags:Squadron`).
    std::string type_name;
    // Empty when the element name was already a class; else how `type_name` was settled: `ancestor:<Name>`,
    // `tags:<Class>` or `unclassed` (the element name stays).
    std::string class_origin;
    Category category{Category::game_object};
    std::vector<std::string> chain; // derived to root base
    std::vector<EffectiveValue> values;
    std::uint64_t catalog_generation{0};

    [[nodiscard]] const EffectiveValue* value(std::string_view tag_name) const noexcept;
    // ML-24: the retail single value of a tag. A blank or `TBD` occurrence leaves the inherited real value
    // in place (nested records stay values); nullopt when no layer authors a real value.
    [[nodiscard]] std::optional<EffectiveValue> single(std::string_view tag_name) const;
    // ML-24: the whitespace-trimmed raw text of single(), empty when the tag has no real value.
    [[nodiscard]] std::string single_text(std::string_view tag_name) const;
};

struct InventoryFile {
    vfs::AssetRecord record;
    bool active_registry_file{false};
    bool parsed{false};
    std::optional<std::string> outcome;
};

struct RegistryFile {
    Category category{Category::game_object};
    std::string registry_path;
    std::string included_path;
    std::size_t include_order{0};
    bool loaded{false};
    std::optional<SourceLocation> source;
    std::string outcome{"missing"};
    std::optional<std::string> input_sha256;
};

struct RegistryRoot {
    Category category{Category::game_object};
    std::string registry_path;
    std::string outcome{"missing"};
    std::optional<SourceLocation> source;
    std::optional<std::string> input_sha256;
};

struct MergeRule {
    std::string object_type;
    std::string tag_name;
    MergeMode mode{MergeMode::replace};
    bool multiple_allowed{false};
};

struct LoadOptions {
    std::vector<MergeRule> merge_rules;
    // The physical inventory (Catalog::physical_inventory) also records whether every effective XML outside the
    // registries parses. That second pass reads and parses all of them again; tools and tests want it, a player's
    // start does not (#5197). Off: those records keep parsed=false and say so in their outcome; registry files, the
    // definitions and every load health count are unchanged.
    bool parse_unregistered_xml{true};
    // Threads that read, hash and parse the registry includes, the calling one included; 0 = by processor count, 1 = no
    // helper threads. The result does not depend on it: definitions are merged on the calling thread in registry order.
    unsigned xml_threads{0};
    // Also read several files at the same time. Only for game data on a solid-state disk; a spinning disk loses with it.
    bool parallel_reads{false};
};

// One changed value for with_overrides (the tag perturbation check, docs/tag-applied-check.md).
// `tag` is a tag of the object's root element, or a path below one (`Abilities/Some_Ability/Tag`).
// The object's own definition then authors exactly `values` for that tag, one element each, in
// order; an empty list removes the tag from its own definition (an inherited value then shows
// through). A value the object inherits is overridden by its own copy, as a variant's own tag is.
struct ValueOverride {
    std::string object_id;
    std::string tag;
    std::vector<std::string> values;
};

// One object the catalog held resolved, as it was asked for: without a category, by name alone.
struct ResolvedId {
    std::string object_id;
    std::optional<Category> category;
};

class Catalog final {
public:
    struct Impl;

    Catalog();
    ~Catalog();
    Catalog(Catalog&&) noexcept;
    Catalog& operator=(Catalog&&) noexcept;
    Catalog(const Catalog&);
    Catalog& operator=(const Catalog&);

    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] Profile profile() const noexcept;
    [[nodiscard]] const Definition* find(std::string_view object_id) const noexcept;
    // Select within one registry namespace; game objects cannot be shadowed by abilities.
    [[nodiscard]] const Definition* find(std::string_view object_id, Category category) const noexcept;
    [[nodiscard]] std::vector<const Definition*> find_all(std::string_view object_id) const;
    [[nodiscard]] core::Result<EffectiveObject> resolve(std::string_view object_id) const;
    [[nodiscard]] core::Result<EffectiveObject> resolve(std::string_view object_id, Category category) const;
    // The memoized object itself, not a copy of it: for readers that only look at a few tags. A catalog-wide pass pays
    // a deep copy of every object with resolve(). The object stays valid after release_resolved_objects().
    [[nodiscard]] core::Result<std::shared_ptr<const EffectiveObject>> resolve_shared(
        std::string_view object_id, Category category) const;
    // For each of `tags` the raw text that value(tag) of the resolved object holds, nullopt where the object lacks the tag,
    // read along the variant chain without making and keeping the object: for passes over the whole catalog that look at a
    // few tags. False when the object does not resolve. Records nothing for the tag trace.
    [[nodiscard]] bool read_texts(std::string_view object_id, Category category, std::span<const std::string_view> tags,
        std::span<std::optional<std::string>> texts) const;
    // Drop memoized resolve() results shared by this catalog's copies. Neither
    // definitions nor already returned values depend on this storage.
    // `dropped` receives what was held, for remake_resolved_objects().
    void release_resolved_objects(std::vector<ResolvedId>* dropped = nullptr) const;
    // How often the memoized results were dropped: what a rebuild is valid for.
    [[nodiscard]] std::uint64_t resolved_trims() const;
    // Resolves and keeps these objects again, on the caller's thread. For a worker that runs before the next load asks for
    // them; records nothing for the tag trace. Ends early once `stop` is set, without memory, and at the next drop: `trims`
    // is resolved_trims() of the moment the rebuild was decided on, and nothing is kept after a later one. `before_keep` is
    // for tests: it runs between making an object and keeping it.
    void remake_resolved_objects(std::span<const ResolvedId> objects, std::uint64_t trims, const std::atomic<bool>& stop,
        void (*before_keep)() = nullptr) const;
    [[nodiscard]] core::Result<TypeMemberFlags> member_flags(std::string_view object_id) const;
    // Roster slots the member-marking pass skipped because their name resolves to no object, in discovery order.
    [[nodiscard]] const std::vector<MemberRosterNote>& member_roster_notes() const noexcept;
    [[nodiscard]] const std::vector<Definition>& definitions() const noexcept;
    [[nodiscard]] const std::vector<InventoryFile>& physical_inventory() const noexcept;
    [[nodiscard]] const std::vector<RegistryFile>& registry_files() const noexcept;
    [[nodiscard]] const std::vector<RegistryRoot>& registry_roots() const noexcept;
    // Read-only opt-in diagnostic; output storage must be allocated before entry.
    void owner_census(diagnostics::OwnerCensus& output) const;

private:
    struct Overlay;
    explicit Catalog(std::shared_ptr<Impl> impl);
    [[nodiscard]] const Definition& definition_at(std::size_t index) const noexcept;
    // The definitions an object is made of and their names, derived to root base: what resolve_in() merges and read_texts()
    // reads. The error when the object does not resolve.
    [[nodiscard]] std::optional<core::Diagnostic> object_chain(std::string_view object_id, std::optional<Category> category,
        std::vector<const Definition*>& chain, std::vector<std::string>& chain_names) const;
    struct Rebuild {
        std::uint64_t trims;
        void (*before_keep)();
    };
    [[nodiscard]] core::Result<std::shared_ptr<const EffectiveObject>> resolve_in(std::string_view object_id,
        std::optional<Category> category, const Rebuild* rebuild = nullptr) const;
    std::shared_ptr<Impl> impl_;
    std::shared_ptr<const Overlay> overlay_; // with_overrides: replaced definitions over a shared load
    friend struct LoadResult;
    friend core::Result<Catalog> with_overrides(const Catalog&, std::span<const ValueOverride>);
    friend core::Result<struct LoadResult> load_catalog(const vfs::Vfs&, Profile);
    friend core::Result<struct LoadResult> load_catalog(const vfs::Vfs&, Profile, const LoadOptions&);
};

// What load_catalog found wrong with the ACTIVE registries (R-10, R-13, C-06; docs/xml-model.md),
// counted apart from the physical-XML noise in `diagnostics` (an unreferenced malformed file is a
// diagnostic and not a health problem). FoC fails a load on a registry root that cannot be read or
// is the wrong root, and on an admitted hardpoint include that cannot be read or parsed. Our loader
// skips unparseable XML files with a load note; other health failures retain their existing handling.
struct LoadHealth {
    std::size_t registry_invalid{};            // a registry root missing, unreadable, malformed or the wrong root
    std::size_t include_failed{};              // an admitted include (any registry) that exists but cannot be read or parsed
    std::size_t hardpoint_include_failed{};    // the hardpoint share of include_failed
    std::size_t include_missing{};             // an admitted include that is not found (warning only)
    std::optional<core::Diagnostic> fatal;     // the first still-fatal load failure
    [[nodiscard]] bool failed() const noexcept { return fatal.has_value(); }
    [[nodiscard]] bool clean() const noexcept {
        return registry_invalid == 0 && include_failed == 0 && hardpoint_include_failed == 0 && include_missing == 0;
    }
};

struct LoadResult {
    Catalog catalog;
    std::vector<core::Diagnostic> diagnostics;
    LoadHealth health;
    std::vector<core::LoadNote> notes;
};

// One line naming every non-zero health count ("registry_invalid=1 include_failed=2"), empty when
// the load is clean. Production callers print it after a load that succeeded.
[[nodiscard]] std::string describe_load_health(const LoadHealth& health);

[[nodiscard]] core::Result<LoadResult> load_catalog(const vfs::Vfs& vfs, Profile profile);
[[nodiscard]] core::Result<LoadResult> load_catalog(
    const vfs::Vfs& vfs, Profile profile, const LoadOptions& options);
// load_catalog for production callers: the same load, but a failure FoC also fails on (LoadHealth::fatal)
// is returned as the error; unparseable files are reported and skipped.
[[nodiscard]] core::Result<LoadResult> load_catalog_strict(const vfs::Vfs& vfs, Profile profile);
[[nodiscard]] core::Result<LoadResult> load_catalog_strict(
    const vfs::Vfs& vfs, Profile profile, const LoadOptions& options);

// Diagnostic definitions from shadowed candidates of the active include paths.
// These never participate in catalog winner selection or variant resolution.
struct ShadowedDefinitions {
    std::vector<Definition> definitions;
    std::vector<core::Diagnostic> diagnostics;
};
[[nodiscard]] core::Result<ShadowedDefinitions> load_shadowed_definitions(
    const vfs::Vfs& vfs, const Catalog& catalog, const LoadOptions& options = {});
[[nodiscard]] core::Result<sim::math::Fixed> fixed_value(const XmlNode& node);

// A catalog whose objects read as `catalog`'s, except for the overridden values. It shares the
// parsed load (only the changed definitions are copied) and never touches a file. find, find_all
// and resolve see the changes; definitions() and the file receipts stay the load's. Fails when an
// object is not in the catalog, or a path's container is neither authored nor inherited.
[[nodiscard]] core::Result<Catalog> with_overrides(const Catalog& catalog, std::span<const ValueOverride> overrides);

// One XML file outside the five catalog registries (for example
// gameconstants.xml or a TargetingPrioritySetFiles include), read through the
// VFS winner and parsed like a registry include. Nodes carry source locations
// but no schema classification. `input_sha256` is taken from the bytes the
// parser received, as for RegistryFile.
struct XmlDocument {
    XmlNode root;
    SourceLocation source;
    std::string input_sha256;
};

[[nodiscard]] core::Result<XmlDocument> load_document(const vfs::Vfs& vfs, std::string_view logical_path);
// Parse one exact candidate from this VFS with the same parser and provenance.
[[nodiscard]] core::Result<XmlDocument> load_document(const vfs::Vfs& vfs, const vfs::AssetRecord& candidate);

// The perturbation check's change to a document (docs/tag-applied-check.md). While a
// DocumentOverrides is alive, load_document on the same thread returns `logical_path` with
// `tag` (a path below the root element, `MaxRotationsSpace` or `A/B`) authoring exactly
// `values`, as ValueOverride does for an object; the file and other threads are untouched. A
// path below an absent element changes nothing.
struct DocumentOverride {
    std::string logical_path;
    std::string tag;
    std::vector<std::string> values;
    // Optional Name selector for the first path container (e.g. a TradeRoute).
    std::string object_id{};
};

class DocumentOverrides final {
public:
    explicit DocumentOverrides(std::vector<DocumentOverride> overrides);
    ~DocumentOverrides();
    DocumentOverrides(const DocumentOverrides&) = delete;
    DocumentOverrides& operator=(const DocumentOverrides&) = delete;

private:
    std::vector<DocumentOverride> overrides_;
    const std::vector<DocumentOverride>* previous_{};
};
// The logical path a registry's `<File>` entry names: the registry's own
// folder unless the entry already starts with `Data/`, as load_catalog uses.
[[nodiscard]] std::string registry_include_path(std::string_view registry_path, std::string_view entry);

[[nodiscard]] constexpr std::string_view to_string(Profile value) noexcept {
    switch (value) {
    case Profile::eaw: return "eaw";
    case Profile::foc: return "foc";
    case Profile::remake: return "remake";
    }
    return "eaw";
}

[[nodiscard]] constexpr std::string_view to_string(Category value) noexcept {
    switch (value) {
    case Category::game_object: return "game_objects";
    case Category::hardpoint: return "hardpoints";
    case Category::ability: return "abilities";
    case Category::faction: return "factions";
    case Category::campaign: return "campaigns";
    case Category::sfx: return "sfx";
    }
    return "game_objects";
}

namespace diagnostic_codes {
inline constexpr std::string_view malformed_xml = "EAWR-XML-0001";
inline constexpr std::string_view forbidden_doctype = "EAWR-XML-0002";
inline constexpr std::string_view registry_invalid = "EAWR-XML-0003";
inline constexpr std::string_view registry_include_missing = "EAWR-XML-0004";
inline constexpr std::string_view definition_missing_id = "EAWR-XML-0005";
inline constexpr std::string_view duplicate_id = "EAWR-XML-0006";
inline constexpr std::string_view object_not_found = "EAWR-XML-0007";
inline constexpr std::string_view variant_missing_base = "EAWR-XML-0008";
inline constexpr std::string_view variant_cycle = "EAWR-XML-0009";
inline constexpr std::string_view unknown_field = "EAWR-XML-0010";
inline constexpr std::string_view deprecated_field = "EAWR-XML-0011";
inline constexpr std::string_view physical_unreadable = "EAWR-XML-0012";
inline constexpr std::string_view member_timeline_unavailable = "EAWR-XML-0013";
} // namespace diagnostic_codes

} // namespace eawr::data
