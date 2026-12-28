#include "eawr/assets/assets.hpp"
#include "eawr/assets/asset_names.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <mutex>
#include <utility>

namespace eawr::assets {
namespace {
constexpr std::array<std::string_view, 3> image_types{".png", ".tga", ".dds"}; // the order within one submod

// The name an icon goes by: no folder, no image extension, lower case.
std::string icon_name(const std::string_view name) {
    std::string result = normalized_asset_name(name);
    if (const auto slash = result.find_last_of('/'); slash != std::string::npos) result.erase(0, slash + 1);
    for (const auto type : image_types) if (result.ends_with(type)) {
        result.resize(result.size() - type.size());
        break;
    }
    return result;
}

void report(const std::string_view layer_id, const std::string& icon, const std::string& problem) {
    core::degradation::record(diagnostic_codes::loose_icon, core::degradation::source_for_session_layer(layer_id), icon, problem);
}

core::Result<Texture> read_icon(const vfs::Vfs& filesystem, const vfs::AssetRecord& record) {
    auto bytes = filesystem.display_files().open(record);
    if (!bytes) return core::Result<Texture>::failure(bytes.error());
    return load_texture(bytes.value(), source_from(record));
}

std::shared_ptr<const LooseIcons> find_icons(const vfs::Vfs& filesystem) {
    auto result = std::make_shared<LooseIcons>();
    const auto records = filesystem.enumerate(icon_folder);
    if (!records) return result;
    const auto layers = filesystem.layer_ids();
    struct Candidate { vfs::AssetRecord record; std::ptrdiff_t layer; std::size_t type; };
    std::map<std::string, std::vector<Candidate>> by_name;
    for (const auto& record : records.value()) {
        const auto type = std::find_if(image_types.begin(), image_types.end(),
            [&](const std::string_view suffix) { return record.canonical_path.ends_with(suffix); });
        const std::string file = record.canonical_path.substr(icon_folder.size());
        if (type == image_types.end() || file.find('/') != std::string::npos) {
            result->notes.push_back(file + ": not an icon; Icons holds .png, .tga and .dds files, without folders");
            report(record.layer_id, file, "not a .png, .tga or .dds file directly in Icons");
            continue;
        }
        // Enumeration gives one path. Keep every copy so a bad image only rules out its own layer.
        auto copies = filesystem.candidates(record.canonical_path);
        if (!copies) continue;
        auto& candidates = by_name[icon_name(file)];
        for (auto& copy : copies.value()) {
            const auto layer = std::find(layers.begin(), layers.end(), copy.layer_id) - layers.begin();
            candidates.push_back({std::move(copy), layer, static_cast<std::size_t>(type - image_types.begin())});
        }
    }
    for (auto& [name, candidates] : by_name) {
        std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
            return std::pair(left.layer, left.type) < std::pair(right.layer, right.type);
        });
        const Candidate* used = nullptr;
        for (const auto& candidate : candidates) {
            const auto& path = candidate.record.canonical_path;
            if (used) {
                result->notes.push_back(path + " (" + candidate.record.layer_id + ") is not used: "
                    + used->record.canonical_path + " (" + used->record.layer_id + ") has the same name");
                continue;
            }
            auto texture = read_icon(filesystem, candidate.record);
            if (!texture) {
                result->notes.push_back(path + ": cannot be read, skipped: " + texture.error().message);
                report(candidate.record.layer_id, path.substr(icon_folder.size()), texture.error().message);
                continue;
            }
            used = &candidate;
            result->by_name.emplace(name, LooseIcon{path, candidate.record.layer_id, texture.value().width,
                                                    texture.value().height, texture.value().has_alpha, candidate.record});
        }
    }
    return result;
}

struct Slot {
    std::once_flag once;
    std::shared_ptr<const LooseIcons> icons;
};
} // namespace

core::Result<Texture> LooseIcon::load(const vfs::Vfs& filesystem) const {
    return read_icon(filesystem, record);
}

const LooseIcon* LooseIcons::find(const std::string_view name) const {
    if (by_name.empty()) return nullptr;
    const auto found = by_name.find(icon_name(name));
    return found == by_name.end() ? nullptr : &found->second;
}

std::shared_ptr<const LooseIcons> loose_icons(const vfs::Vfs& filesystem) {
    const auto slot = filesystem.attachment<Slot>();
    std::call_once(slot->once, [&] { slot->icons = find_icons(filesystem.display_files()); });
    return slot->icons;
}

std::vector<std::string> loose_icon_size_notes(const MegaTexture& directory) {
    std::vector<std::string> notes;
    if (!directory.loose || directory.loose->by_name.empty()) return notes;
    for (const auto& [name, icon] : directory.loose->by_name) {
        const auto entry = std::find_if(directory.entries.rbegin(), directory.entries.rend(),
            [&](const MegaTextureEntry& candidate) { return icon_name(candidate.name) == name; });
        if (entry == directory.entries.rend()
            || (entry->rectangle.width == icon.width && entry->rectangle.height == icon.height)) continue;
        const std::string difference = "is " + std::to_string(icon.width) + "x" + std::to_string(icon.height)
            + ", the icon it replaces is " + std::to_string(entry->rectangle.width) + "x" + std::to_string(entry->rectangle.height);
        notes.push_back(icon.path + ": " + difference);
        report(icon.layer_id, icon.path.substr(icon_folder.size()), difference);
    }
    return notes;
}
} // namespace eawr::assets
