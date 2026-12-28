#include "data_test_support.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/variant_loop.hpp"
#include "eawr/data/xml.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace eawr::tests::data_contracts {
void inheritance_contracts(const eawr::data::Catalog& catalog, const eawr::core::Result<eawr::vfs::Vfs>& mounted,
                           const eawr::data::LoadOptions& options) {
    // #8578: the two rarely used provenance slots of every resolved value live on the heap only while they hold a value.
    // They were inline optionals, which made one value (and every record of every resolved object) three XmlNodes wide.
    static_assert(sizeof(eawr::data::EffectiveValue) < 2 * sizeof(eawr::data::XmlNode),
                  "an empty provenance slot must not reserve a whole XmlNode in every resolved value");
    // Vector reallocation of the resolved values must move, not copy, the boxed slots (#8813).
    static_assert(std::is_nothrow_move_constructible_v<eawr::core::HeapOptional<eawr::data::XmlNode>>);
    static_assert(std::is_nothrow_move_constructible_v<eawr::data::EffectiveValue>);
    {
        eawr::data::EffectiveValue plain;
        expect(!plain.displaced_value && !plain.inherited_real, "a new value holds no displaced or inherited value");
        plain.displaced_value.emplace().raw_text = "first";
        eawr::data::EffectiveValue copy = plain;
        copy.displaced_value->raw_text = "second";
        expect(plain.displaced_value && plain.displaced_value->raw_text == "first" &&
                   copy.displaced_value && copy.displaced_value->raw_text == "second",
               "a copied value owns its own displaced value");
        copy.displaced_value = std::nullopt;
        eawr::data::EffectiveValue moved = std::move(plain);
        expect(!copy.displaced_value && moved.displaced_value && moved.displaced_value->raw_text == "first",
               "resetting one copy and moving another leave the right values");
        moved.inherited_real = eawr::data::InheritedValue{eawr::data::XmlNode{}, "PARENT"};
        expect(moved.inherited_real && moved.inherited_real->source_object_id == "PARENT",
               "an inherited value assigns and reads back");
    }
    auto effective = catalog.resolve("TOP");
    expect(static_cast<bool>(effective), "three-level inheritance resolves base-first");
    if (effective) {
        expect(effective.value().chain == std::vector<std::string>({"TOP", "MID", "BASE"}),
               "public chain is complete and derived-to-base");
        const auto* replaced = effective.value().value("ReplaceTag");
        expect(replaced && replaced->value.raw_text == "top" && replaced->displaced_value &&
                   replaced->displaced_value->raw_text == "mid" &&
                   replaced->provenance == eawr::data::ValueProvenance::overridden,
               "replace retains winning and immediately displaced provenance");
        const auto* merged = effective.value().value("MergeTag");
        expect(merged && merged->value.raw_text == "A, A, B, C" &&
                   merged->provenance == eawr::data::ValueProvenance::merged,
               "merge appends ordered tokens and keeps repeats");
        std::vector<const eawr::data::EffectiveValue*> tuples;
        for (const auto& value : effective.value().values) {
            if (value.value.name == "Tuple") tuples.push_back(&value);
        }
        struct TupleExpectation {
            const char* raw_text;
            const char* source_object_id;
            eawr::data::ValueProvenance provenance;
            const char* logical_path;
            std::uint64_t line;
        };
        const auto tuple_expectations = std::array<TupleExpectation, 4>{{
            {"one, 1", "BASE", eawr::data::ValueProvenance::inherited, "data/xml/objects-a.xml", 7},
            {"two, 2", "BASE", eawr::data::ValueProvenance::inherited, "data/xml/objects-a.xml", 7},
            {"one, 1", "BASE", eawr::data::ValueProvenance::inherited, "data/xml/objects-a.xml", 7},
            {"three, 3", "MID", eawr::data::ValueProvenance::inherited, "data/xml/objects-a.xml", 15},
        }};
        expect(tuples.size() == tuple_expectations.size(),
               "multiple merge tuples remain independent and ordered (exact count 4)");
        if (tuples.size() == tuple_expectations.size()) {
            bool tuples_ok = true;
            std::string detail;
            for (std::size_t i = 0; i < tuples.size(); ++i) {
                const auto& actual = *tuples[i];
                const auto& expected = tuple_expectations[i];
                const auto ok = actual.value.raw_text == expected.raw_text &&
                                actual.source_object_id == expected.source_object_id &&
                                actual.provenance == expected.provenance &&
                                actual.value.source.logical_path == expected.logical_path &&
                                actual.value.source.line == expected.line;
                if (!ok) {
                    tuples_ok = false;
                    detail += " tuple[" + std::to_string(i) + "] raw=" + actual.value.raw_text +
                              " src=" + actual.source_object_id +
                              " line=" + std::to_string(actual.value.source.line) +
                              " path=" + actual.value.source.logical_path +
                              " (expected raw=" + expected.raw_text + " src=" + expected.source_object_id +
                              " line=" + std::to_string(expected.line) + ")";
                }
            }
            expect(tuples_ok,
                   "merge tuples keep exact ordered EffectiveValue occurrences with provenance/source" + detail);
        }
        expect(effective.value().value("IgnoredNew") == nullptr,
               "ignored mode does not add a derived-only tag");
        const auto* empty = effective.value().value("Empty");
        expect(empty && empty->value.raw_text.empty(), "explicit empty derived value overrides the base");
        // ML-24 (#3631): single() skips blank and TBD occurrences, whichever layer they sit in.
        const auto select = effective.value().single("SFXEvent_Select");
        expect(select && select->value.raw_text == "Unit_Select_Base" && select->source_object_id == "BASE"
                   && select->provenance == eawr::data::ValueProvenance::inherited,
               "single: a TBD then blank variant value inherits the real base value with its source");
        const auto empty_single = effective.value().single("Empty");
        expect(empty_single && empty_single->value.raw_text == "base", "single: a blank variant value inherits the base");
        expect(!effective.value().single("SFXEvent_Lone") && !effective.value().single("Absent_Tag"),
               "single: a lone placeholder and an absent tag have no value");
        const auto own = effective.value().single("ReplaceTag");
        expect(own && own->value.raw_text == "top", "single: a real variant value wins");
        {
            // The trace marks the variant's placeholder element and the inherited real element it falls back to.
            std::vector<std::uint64_t> select_lines;
            for (const auto& item : effective.value().values)
                if (item.value.name == "SFXEvent_Select") select_lines.push_back(item.value.source.line);
            eawr::data::tag_trace::Recording recording;
            const auto traced = effective.value().single("SFXEvent_Select");
            const auto lone = effective.value().single("SFXEvent_Lone");
            const auto entries = recording.finish();
            const auto marked = [&](const std::uint64_t line, const std::string_view element) {
                return std::any_of(entries.begin(), entries.end(), [&](const eawr::data::tag_trace::Entry& entry) {
                    return entry.kind == eawr::data::tag_trace::Kind::used && entry.element == element && entry.line == line;
                });
            };
            expect(traced && !select_lines.empty() && marked(select_lines.back(), "SFXEvent_Select")
                       && marked(traced->value.source.line, "SFXEvent_Select") && traced->value.source.line != select_lines.back(),
                   "single: the trace marks the variant's blank element and the inherited element it reads");
            expect(!lone && std::any_of(entries.begin(), entries.end(), [](const eawr::data::tag_trace::Entry& entry) {
                       return entry.element == "SFXEvent_Lone";
                   }),
                   "single: a lone placeholder is still marked as read");
        }
        // The battle-audio tag() reader is single_text(): trimmed, inherited over blank/TBD, lowercase tbd is a value.
        expect(effective.value().single_text("SFXEvent_Select") == "Unit_Select_Base"
                   && effective.value().single_text("SFXEvent_Lone").empty()
                   && effective.value().single_text("Absent_Tag").empty()
                   && effective.value().single_text("SFXEvent_Lower") == "tbd",
               "single_text: placeholders inherit the real base text; a lone placeholder is empty; lowercase tbd stays a value");
        const auto* ignored = effective.value().value("Ignored");
        expect(ignored && ignored->value.raw_text == "base-only", "ignored mode refuses derived writes");
        const auto* nested = effective.value().value("Nested");
        expect(nested && nested->value.attributes[0].value == "top" &&
                   nested->value.children[0].children[0].raw_text == "top",
               "nested tags and attributes stay attached to the winning occurrence");
        const auto* death = effective.value().value("Death_Clone");
        expect(death && death->value.raw_text == "Damage_Fire, Mid_Clone",
               "pinned repeatable Death_Clone occurrences are independent, not token-unioned");
        expect(effective.value().catalog_generation == catalog.generation(),
               "effective result is scoped to catalog generation");
    }

    auto second_resolve = catalog.resolve("top");
    expect(second_resolve && effective && second_resolve.value().catalog_generation == effective.value().catalog_generation,
           "generation-scoped cache returns the same effective generation");
    auto second_load = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::eaw, options);
    expect(second_load && second_load.value().catalog.generation() != catalog.generation(),
           "new catalog has a distinct cache generation");

    auto plain = catalog.resolve("BASE");
    const auto* plain_death = plain ? plain.value().value("Death_Clone") : nullptr;
    expect(plain_death && plain_death->provenance == eawr::data::ValueProvenance::own,
           "repeatable merge occurrences on a non-variant object retain own provenance");

    auto missing = catalog.resolve("MISSING");
    expect(!missing && missing.error().code == eawr::data::diagnostic_codes::variant_missing_base &&
               missing.error().message.find("MISSING -> NO_BASE") != std::string::npos,
           "missing base diagnostic contains the full attempted chain");
    // RGC-74: a type that never gets a complete base keeps its own tags; the data tools still see the loop.
    const auto cycle = eawr::data::variant_loop(catalog, "CYCLE_A");
    expect(cycle && cycle->code == eawr::data::diagnostic_codes::variant_cycle &&
               cycle->message.find("CYCLE_A -> CYCLE_B -> CYCLE_A") != std::string::npos,
           "cycle diagnostic contains the complete repeated chain");
    expect(!eawr::data::variant_loop(catalog, "TOP") && !eawr::data::variant_loop(catalog, "MISSING") &&
               !eawr::data::variant_loop(catalog, "NOWHERE"),
           "only a looping chain is a loop");
    const auto own_values = [&](const eawr::data::Catalog& from, const char* id, const char* text) {
        const auto resolved = from.resolve(id);
        return resolved && resolved.value().chain == std::vector<std::string>{id} &&
               resolved.value().single_text("ReplaceTag") == text && !resolved.value().value("BaseOnly");
    };
    expect(own_values(catalog, "CYCLE_A", "cycle-a") && own_values(catalog, "CYCLE_B", ""),
           "RGC-74: the types of a closed loop resolve with their own tags");
    const auto rebased = [&](const char* id, const char* base) {
        return eawr::data::with_overrides(catalog, std::array{eawr::data::ValueOverride{id, "Variant_Of_Existing_Type", {base}}});
    };
    const auto self = rebased("MID", "mid");
    expect(self && own_values(self.value(), "MID", "mid") && own_values(self.value(), "TOP", "top"),
           "RGC-74: a type based on itself in any ASCII case, and a variant of it, resolve with their own tags");
    // Here DUP_LAYER's stronger definition would take the weaker one as its base (ML-20), which a chain of names cannot say.
    const auto earlier = rebased("DUP_LAYER", "DUP_LAYER");
    expect(earlier && !earlier.value().resolve("DUP_LAYER") &&
               earlier.value().resolve("DUP_LAYER").error().code == eawr::data::diagnostic_codes::variant_cycle,
           "a self-base over an earlier type of the same name is still refused");

    // read_texts() is value() without making the object: every tag of every object, nothing for a refused chain, and its own
    // tags for a type in a loop (RGC-74).
    std::size_t compared = 0;
    const auto same_texts = [&](const eawr::data::Catalog& from) {
        for (const auto& definition : from.definitions()) {
            const auto object = from.resolve_shared(definition.id, definition.category);
            std::vector<std::string> names{"No_Such_Tag", "Variant_Of_Existing_Type"};
            if (object) for (const auto& value : object.value()->values) names.emplace_back(value.value.name);
            const std::vector<std::string_view> tags(names.begin(), names.end());
            std::vector<std::optional<std::string>> texts(tags.size(), std::string("stale"));
            bool same = from.read_texts(definition.id, definition.category, tags, texts) == static_cast<bool>(object);
            for (std::size_t index = 0; index < tags.size(); ++index) {
                const auto* value = object ? object.value()->value(tags[index]) : nullptr;
                same = same && texts[index].has_value() == (value != nullptr)
                    && (value == nullptr || *texts[index] == value->value.raw_text);
                ++compared;
            }
            expect(same, "read_texts() gives the resolved object's texts: " + definition.id);
        }
    };
    same_texts(catalog);
    same_texts(self.value());
    same_texts(earlier.value());
    expect(compared > 20, "read_texts() was compared on real tags");
}
} // namespace eawr::tests::data_contracts
