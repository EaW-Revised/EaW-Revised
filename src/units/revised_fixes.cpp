#include "eawr/units/revised_fixes.hpp"

#include "unit_internal.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>

namespace eawr::units {

RouteBoxMode RevisedFixes::resolve(const std::span<const std::string> chain, const UnitType& type,
    const sim::tactical::BattleDomain domain) const {
    const auto& box = type.footprint;
    if (domain != sim::tactical::BattleDomain::space || type.kind == UnitKind::station || type.kind == UnitKind::squadron)
        return RouteBoxMode::off;
    if (box.space_obstacle || !box.collision_x || !box.collision_y || detail::iequals(detail::trim(type.movement.space_layer), "StaticObject"))
        return RouteBoxMode::off;
    if (!objects.empty()) {
        for (const auto& id : chain) {
            const auto found = objects.find(core::to_lower(id));
            if (found != objects.end()) return found->second;
        }
    }
    return global;
}

std::string RevisedFixes::canonical() const {
    if (global == RouteBoxMode::off && objects.empty()) return {};
    std::string bytes = "space-route-box-v1";
    bytes.push_back(static_cast<char>(global));
    for (const auto& [id, mode] : objects) {
        bytes += std::to_string(id.size()) + ":" + id;
        bytes.push_back(static_cast<char>(mode));
    }
    return bytes;
}

RevisedFixes read_revised_fixes(const vfs::Vfs& filesystem, const data::Catalog* catalog,
    std::vector<InputFile>* consumed) {
    RevisedFixes result;
    const auto files = filesystem.candidates(revised_fixes_path);
    if (!files) return result;
    const auto attribute = [](const data::XmlNode& node, const std::string_view name) -> std::optional<std::string> {
        for (const auto& item : node.attributes)
            if (detail::iequals(item.name, name)) return core::to_lower(detail::trim(item.value));
        return std::nullopt;
    };
    for (auto file = files.value().rbegin(); file != files.value().rend(); ++file) {
        const auto document = data::load_document(filesystem, *file);
        if (consumed) {
            std::string digest;
            if (document) digest = document.value().input_sha256;
            else if (const auto raw = filesystem.open(*file))
                digest = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(raw.value().data()), raw.value().size()));
            consumed->push_back({file->canonical_path, file->source_id, file->layer_id, digest});
        }
        const auto warn = [&](const std::string& issue) { result.notes.push_back(file->layer_id + ": " + issue); };
        if (!document || !detail::iequals(document.value().root.name, "Revised_Fixes")) {
            warn(document ? "wrong root" : document.error().message);
            continue;
        }
        const auto read_mode = [&](const data::XmlNode& node) -> std::optional<RouteBoxMode> {
            const auto mode = attribute(node, "Mode");
            if (!mode) return std::nullopt;
            if (*mode == "off") return RouteBoxMode::off;
            if (*mode == "missing_only") return RouteBoxMode::missing_only;
            if (*mode == "always") return RouteBoxMode::always;
            warn("unknown mode " + *mode);
            return std::nullopt;
        };
        for (const auto& fix : document.value().root.children) {
            if (!detail::iequals(fix.name, "Space_Route_Box")) {
                warn("unknown fix " + fix.name.str());
                continue;
            }
            if (const auto mode = read_mode(fix)) result.global = *mode;
            for (const auto& entry : fix.children) {
                if (!detail::iequals(entry.name, "Object")) {
                    warn("unknown element " + entry.name.str());
                    continue;
                }
                const auto name = attribute(entry, "Name").value_or("");
                if (const auto mode = read_mode(entry)) result.objects[name] = *mode;
            }
        }
    }
    // Identity reads hash every merged entry. Only the table loader can validate names.
    if (!catalog) return result;
    std::erase_if(result.objects, [&](const auto& entry) {
        if (catalog->find(entry.first, data::Category::game_object)) return false;
        result.notes.push_back("unknown unit " + entry.first);
        return true;
    });
    return result;
}

} // namespace eawr::units
