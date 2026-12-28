#pragma once

#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <set>
#include <string>
#include <string_view>

namespace eawr::presentation::live {

// What a console spawn of a type puts in a space battle (RCC-031).
struct SpaceConsoleBody {
    bool creatable{}; // it names a space model the loaded content holds; the original creates nothing without one
    bool drawable{};  // its definition is also whole; ours cannot draw a variant whose base type is missing
};

// The space model an object names, as authored; empty when it names none.
[[nodiscard]] inline std::string_view space_model_name(const data::EffectiveObject& object) {
    for (const std::string_view tag : {"Space_Model_Name", "Model_Name"}) {
        const auto* value = object.value(tag);
        const auto name = value ? core::trim_view(value->value.raw_text, core::xml_whitespace) : std::string_view{};
        if (!name.empty()) return name;
    }
    return {};
}

// Whether the content holds the model file of an authored name, found as a drawn ship finds it (ANR-02). Not reported as a
// miss: this asks about every type a battle lists.
[[nodiscard]] inline bool holds_space_model(const vfs::Vfs& filesystem, const std::string_view name) {
    return !assets::probe_model(filesystem, name).empty();
}

// A hero company arrives as the ship it deploys as (WHE-49) and a squadron as its craft, so those are asked for a model.
// A variant whose base no loaded file defines keeps only its own tags. `held` answers whether the content holds the file
// of an authored model name.
template <typename Held>
[[nodiscard]] SpaceConsoleBody space_console_body(const data::Catalog& catalog, const units::UnitTables& tables,
    const units::UnitType& type, const Held& held) {
    constexpr auto category = data::Category::game_object;
    // The definitions that do exist, from the type towards its missing base: the nearest one that carries the tag decides.
    const auto own_model = [&](const std::string_view id, const std::string_view tag) -> std::string_view {
        const auto trimmed = [](const std::string_view text) { return core::trim_view(text, core::xml_whitespace); };
        std::set<const data::Definition*> seen;
        for (const auto* layer = catalog.find(id, category); layer != nullptr && seen.insert(layer).second;) {
            std::string_view base;
            for (const auto& child : layer->root.children) {
                if (core::iequals(child.name, tag)) return trimmed(child.raw_text);
                if (core::iequals(child.name, "Variant_Of_Existing_Type")) base = trimmed(child.raw_text);
            }
            layer = base.empty() ? nullptr : catalog.find(base, category);
        }
        return {};
    };
    SpaceConsoleBody body;
    const auto add = [&](const std::string_view id) {
        const auto object = catalog.resolve_shared(id, category);
        auto name = object ? space_model_name(*object.value()) : own_model(id, "Space_Model_Name");
        if (!object && name.empty()) name = own_model(id, "Model_Name");
        if (name.empty() || !held(name)) return;
        body.creatable = true;
        body.drawable = body.drawable || static_cast<bool>(object);
    };
    const bool deploys = !type.deployed_space_type.empty();
    const auto* arriving = deploys ? tables.find(type.deployed_space_type) : &type;
    add(deploys ? type.deployed_space_type : type.id);
    if (arriving != nullptr) for (const auto& member : arriving->members) add(member.craft);
    return body;
}

} // namespace eawr::presentation::live
