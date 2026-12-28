// One SHA-256 over everything a loaded catalog holds: every definition tree (names, text, attributes, source locations),
// every resolved object (values, provenance, chain, class) and the load notes and diagnostics. Run on two builds, equal
// lines mean a representation change left the content alone. Uses only string reads, so it compiles against either.
// Argument: stock, remake (EAWR_REMAKE_MOD_ROOT) or a workshop id (EAWR_MOD_ROOT_<id>). Exit 77 (skip) without data.

#include "../support/env.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

void field(std::string& out, const std::string_view value) {
    out += std::to_string(value.size());
    out += ':';
    out += value;
}
void number(std::string& out, const std::uint64_t value) { field(out, std::to_string(value)); }

// A tag the schema does not name: no value in the older form, empty text in the newer one.
template <class Reference> void reference(std::string& out, const Reference& value) {
    if constexpr (requires { value.has_value(); }) field(out, value ? std::string_view(*value) : std::string_view("-"));
    else field(out, value.empty() ? std::string_view("-") : std::string_view(value));
}

void location(std::string& out, const eawr::data::SourceLocation& source) {
    field(out, source.logical_path);
    field(out, source.source_id);
    field(out, source.layer_id);
    number(out, source.line);
    number(out, source.column);
}

void node(std::string& out, const eawr::data::XmlNode& value) {
    field(out, value.name);
    field(out, value.raw_text);
    location(out, value.source);
    number(out, static_cast<std::uint64_t>(value.schema_status));
    reference(out, value.schema_ref);
    number(out, static_cast<std::uint64_t>(value.merge_mode));
    number(out, value.multiple_allowed ? 1U : 0U);
    number(out, value.attributes.size());
    for (const auto& attribute : value.attributes) {
        field(out, attribute.name);
        field(out, attribute.value);
        location(out, attribute.source);
        number(out, static_cast<std::uint64_t>(attribute.schema_status));
        reference(out, attribute.schema_ref);
    }
    number(out, value.children.size());
    for (const auto& child : value.children) node(out, child);
}

std::string digest(const std::string& text) {
    return eawr::core::sha256_hex({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}

} // namespace

int main(const int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "stock";
    const auto game = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!game) { std::cout << "skipped: EAWR_EAW_GAME_ROOT is not set\n"; return 77; }
    std::vector<std::pair<std::string, std::filesystem::path>> roots;
    if (mode != "stock") {
        const std::string variable = mode == "remake" ? std::string("EAWR_REMAKE_MOD_ROOT") : "EAWR_MOD_ROOT_" + mode;
        const auto mod = eawr::testing::environment(variable.c_str());
        if (!mod) { std::cout << "skipped: " << variable << " is not set\n"; return 77; }
        for (const auto& layer : eawr::vfs::mod_chain_roots(std::filesystem::path(*mod))) roots.push_back(layer);
    }
    roots.emplace_back("expansion", std::filesystem::path(*game) / "corruption" / "Data");
    roots.emplace_back("base", std::filesystem::path(*game) / "GameData" / "Data");
    auto chain = eawr::vfs::resolve_manifest_chain(roots);
    if (!chain) { std::cerr << "FAIL: manifest chain\n"; return 1; }
    std::vector<eawr::vfs::MountSpec> specs;
    for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
    auto mounted = eawr::vfs::Vfs::mount(specs);
    if (!mounted) { std::cerr << "FAIL: mount\n"; return 1; }
    auto loaded = eawr::data::load_catalog(mounted.value(),
        mode == "stock" ? eawr::data::Profile::foc : eawr::data::Profile::remake);
    if (!loaded) { std::cerr << "FAIL: load\n"; return 1; }
    const auto& catalog = loaded.value().catalog;

    std::set<std::pair<std::string, eawr::data::Category>> keys;
    const auto read_trees = [&] {
        std::string trees;
        for (const auto& definition : catalog.definitions()) {
            std::string one;
            field(one, definition.id);
            field(one, definition.type_name);
            field(one, definition.schema_type_name);
            number(one, static_cast<std::uint64_t>(definition.category));
            number(one, definition.registry_order);
            number(one, definition.definition_order);
            number(one, (definition.active ? 1U : 0U) + (definition.winner ? 2U : 0U) + (definition.namespace_winner ? 4U : 0U));
            node(one, definition.root);
            trees += digest(one);
            keys.emplace(std::string(definition.id), definition.category);
        }
        return trees;
    };
    std::size_t failed = 0;
    const auto read_resolved = [&](std::string& resolved) {
        failed = 0;
        for (const auto& [id, category] : keys) {
            std::string one;
            field(one, id);
            number(one, static_cast<std::uint64_t>(category));
            const auto object = catalog.resolve_shared(id, category);
            if (!object) {
                ++failed;
                field(one, object.error().message);
            } else {
                const auto& value = *object.value();
                // The map loader's model names are read without the object: they must be the object's own.
                constexpr std::array<std::string_view, 3> tags{"Model_Name", "Land_Model_Name", "Space_Model_Name"};
                std::array<std::optional<std::string>, 3> texts;
                bool same = catalog.read_texts(id, category, tags, texts);
                for (std::size_t index = 0; index < tags.size(); ++index) {
                    const auto* held = value.value(tags[index]);
                    same = same && texts[index].has_value() == (held != nullptr) && (held == nullptr || *texts[index] == held->value.raw_text);
                }
                if (!same) { std::cerr << "FAIL: read_texts differs from the resolved object: " << id << "\n"; return false; }
                field(one, value.object_id);
                field(one, value.type_name);
                field(one, value.class_origin);
                for (const auto& name : value.chain) field(one, name);
                number(one, value.values.size());
                for (const auto& entry : value.values) {
                    node(one, entry.value);
                    number(one, static_cast<std::uint64_t>(entry.provenance));
                    field(one, entry.source_object_id);
                    number(one, entry.displaced_value ? 1U : 0U);
                    if (entry.displaced_value) node(one, *entry.displaced_value);
                    number(one, entry.inherited_real ? 1U : 0U);
                    if (entry.inherited_real) {
                        node(one, entry.inherited_real->value);
                        field(one, entry.inherited_real->source_object_id);
                    }
                }
            }
            resolved += digest(one);
        }
        return true;
    };
    const std::string trees = read_trees();
    std::string resolved;
    if (!read_resolved(resolved)) return 1;

    // Given back and made again, the catalog holds the same lookups (checked before anything reads it) with the same content.
    std::vector<eawr::data::ResolvedId> held, again;
    const std::atomic<bool> stop{false};
    const auto lookups = [](const std::vector<eawr::data::ResolvedId>& ids) {
        std::set<std::pair<std::string, std::optional<eawr::data::Category>>> result;
        for (const auto& id : ids) result.emplace(id.object_id, id.category);
        return result;
    };
    catalog.release_resolved_objects(&held);
    catalog.remake_resolved_objects(held, catalog.resolved_trims(), stop);
    catalog.release_resolved_objects(&again);
    if (held.empty() || again.size() != held.size() || lookups(again) != lookups(held)) {
        std::cerr << "FAIL: a rebuild holds " << again.size() << " lookups, given back were " << held.size() << " of " << keys.size() << "\n";
        return 1;
    }
    catalog.remake_resolved_objects(again, catalog.resolved_trims(), stop);
    std::string rebuilt;
    if (!read_resolved(rebuilt)) return 1;
    if (rebuilt != resolved || read_trees() != trees) { std::cerr << "FAIL: a rebuild changed the digest\n"; return 1; }

    std::string notes;
    for (const auto& note : loaded.value().notes) {
        field(notes, note.code);
        number(notes, static_cast<std::uint64_t>(note.classification));
        field(notes, note.layer.mod_id);
        number(notes, note.layer.chain_position.value_or(0U));
        field(notes, note.file);
        number(notes, note.line.value_or(0U));
        field(notes, note.object);
        field(notes, note.tag);
        field(notes, note.authored_value);
        number(notes, static_cast<std::uint64_t>(note.action));
        field(notes, note.effective_value);
        field(notes, note.retail);
        field(notes, note.diagnostic_code);
        field(notes, note.message);
    }
    for (const auto& diagnostic : loaded.value().diagnostics) {
        field(notes, diagnostic.code);
        field(notes, diagnostic.message);
    }

    std::cout << "xml-digest mode=" << mode << " definitions=" << catalog.definitions().size() << " resolved=" << keys.size()
              << " failed=" << failed << " notes=" << loaded.value().notes.size()
              << " diagnostics=" << loaded.value().diagnostics.size() << " trees=" << digest(trees)
              << " values=" << digest(resolved) << " notes_sha=" << digest(notes) << '\n';
    return 0;
}
