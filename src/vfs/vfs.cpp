#include "eawr/core/load_profile.hpp"
#include "vfs_internal.hpp"
#include "patch_merge.hpp"
#include "eawr/vfs/patches.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/vfs/binary_file.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/prepared_content.hpp"
#include "eawr/core/sha256.hpp"

#include <pugixml.hpp>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>

namespace eawr::vfs {
namespace {

constexpr std::uint64_t max_asset_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;

bool valid_utf8(const std::string_view bytes) {
    for (std::size_t index = 0; index < bytes.size();) {
        const auto lead = static_cast<unsigned char>(bytes[index]);
        std::size_t count = 0;
        std::uint32_t value = 0;
        if (lead <= 0x7fU) {
            count = 1;
            value = lead;
        } else if (lead >= 0xc2U && lead <= 0xdfU) {
            count = 2;
            value = lead & 0x1fU;
        } else if (lead >= 0xe0U && lead <= 0xefU) {
            count = 3;
            value = lead & 0x0fU;
        } else if (lead >= 0xf0U && lead <= 0xf4U) {
            count = 4;
            value = lead & 0x07U;
        } else {
            return false;
        }
        if (index + count > bytes.size()) return false;
        for (std::size_t offset = 1; offset < count; ++offset) {
            const auto continuation = static_cast<unsigned char>(bytes[index + offset]);
            if ((continuation & 0xc0U) != 0x80U) return false;
            value = (value << 6U) | (continuation & 0x3fU);
        }
        if ((count == 3 && value < 0x800U) || (count == 4 && value < 0x10000U) ||
            value > 0x10ffffU || (value >= 0xd800U && value <= 0xdfffU)) {
            return false;
        }
        index += count;
    }
    return true;
}

bool valid_utf16(const std::string_view bytes, const bool little_endian) {
    if (bytes.size() % 2U != 0U) return false;
    auto unit = [&](const std::size_t offset) {
        const auto first = static_cast<unsigned char>(bytes[offset]);
        const auto second = static_cast<unsigned char>(bytes[offset + 1]);
        return static_cast<std::uint16_t>(little_endian ? first | (second << 8U) : (first << 8U) | second);
    };
    for (std::size_t offset = 0; offset < bytes.size(); offset += 2) {
        const auto value = unit(offset);
        if (value >= 0xd800U && value <= 0xdbffU) {
            if (offset + 3 >= bytes.size()) return false;
            const auto low = unit(offset + 2);
            if (low < 0xdc00U || low > 0xdfffU) return false;
            offset += 2;
        } else if (value >= 0xdc00U && value <= 0xdfffU) {
            return false;
        }
    }
    return true;
}

bool valid_utf32(const std::string_view bytes, const bool little_endian) {
    if (bytes.size() % 4U != 0U) return false;
    for (std::size_t offset = 0; offset < bytes.size(); offset += 4) {
        std::uint32_t value = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            const auto source = little_endian ? offset + 3U - index : offset + index;
            value = (value << 8U) | static_cast<unsigned char>(bytes[source]);
        }
        if (value > 0x10ffffU || (value >= 0xd800U && value <= 0xdfffU)) return false;
    }
    return true;
}

bool valid_xml_encoding(const std::string_view bytes, const pugi::xml_encoding encoding) {
    switch (encoding) {
    case pugi::encoding_utf8: return valid_utf8(bytes);
    case pugi::encoding_utf16_le: return valid_utf16(bytes, true);
    case pugi::encoding_utf16_be: return valid_utf16(bytes, false);
    case pugi::encoding_utf32_le: return valid_utf32(bytes, true);
    case pugi::encoding_utf32_be: return valid_utf32(bytes, false);
    default: return false;
    }
}

std::string path_utf8(const std::filesystem::path& path) {
    const auto value = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}

std::string ascii_lower(std::string value) {
    for (char& ch : value) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte >= static_cast<unsigned char>('A') && byte <= static_cast<unsigned char>('Z')) {
            ch = static_cast<char>(byte + ('a' - 'A'));
        }
    }
    return value;
}

bool ascii_iequals(const std::string_view left, const std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(left[i]);
        unsigned char b = static_cast<unsigned char>(right[i]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b + ('a' - 'A'));
        if (a != b) return false;
    }
    return true;
}

core::Result<std::filesystem::path> find_case_insensitive(
    const std::filesystem::path& root,
    const std::filesystem::path& relative,
    const std::string& source_id
) {
    auto current = root;
    for (const auto& component : relative) {
        const auto wanted = path_utf8(component);
        if (wanted.empty() || wanted == ".") continue;
        if (wanted == "..") {
            return core::Result<std::filesystem::path>::failure(error(
                diagnostic_codes::invalid_path, "relative native path contains traversal", wanted, source_id));
        }
        std::error_code ec;
        std::vector<std::filesystem::path> matches;
        for (std::filesystem::directory_iterator it(current, ec), end; !ec && it != end; it.increment(ec)) {
            if (ascii_iequals(path_utf8(it->path().filename()), wanted)) matches.push_back(it->path());
        }
        if (ec) {
            return core::Result<std::filesystem::path>::failure(native_io_error(
                current, "cannot read directory", std::nullopt, source_id));
        }
        if (matches.empty()) {
            return core::Result<std::filesystem::path>::failure(error(
                diagnostic_codes::not_found, "case-insensitive native path was not found", wanted, source_id));
        }
        if (matches.size() != 1) {
            return core::Result<std::filesystem::path>::failure(error(
                diagnostic_codes::loose_case_collision, "native path component has a case-insensitive collision", wanted, source_id));
        }
        std::error_code status_error;
        const auto status = std::filesystem::symlink_status(matches.front(), status_error);
        if (status_error) return core::Result<std::filesystem::path>::failure(native_io_error(
            matches.front(), "cannot inspect game path", std::nullopt, source_id));
        if (std::filesystem::is_symlink(status)) {
            return core::Result<std::filesystem::path>::failure(error(
                diagnostic_codes::invalid_path,
                "mounted paths may not traverse a symbolic link",
                wanted,
                source_id
            ));
        }
        current = std::move(matches.front());
    }
    return core::Result<std::filesystem::path>::success(std::move(current));
}

std::string trim(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::string normalize_declared_archive(std::string text) {
    text = trim(std::move(text));
    std::replace(text.begin(), text.end(), '\\', '/');
    while (text.starts_with("./")) text.erase(0, 2);
    if (ascii_lower(text).starts_with("data/")) text.erase(0, 5);
    return text;
}

bool has_extension(const std::string& path, std::string_view extension) {
    if (extension.empty()) return true;
    std::string normalized(extension);
    if (!normalized.empty() && normalized.front() != '.') normalized.insert(normalized.begin(), '.');
    normalized = ascii_lower(std::move(normalized));
    if (path.size() < normalized.size()) return false;
    return path.compare(path.size() - normalized.size(), normalized.size(), normalized) == 0;
}

bool has_prefix(const std::string& path, const std::string& prefix) {
    if (prefix.empty()) return true;
    if (!path.starts_with(prefix)) return false;
    return path.size() == prefix.size() || prefix.back() == '/' || path[prefix.size()] == '/';
}

constexpr std::string_view sfx_prefix = "data/audio/sfx";
constexpr std::array<std::string_view, 3> patch_slots{"Patch.meg", "Patch2.meg", "64Patch.meg"};
// The two that only Steam's installations have (SPA-01, docs/vfs.md).
constexpr std::array<std::string_view, 2> steam_patches{patch_slots[1], patch_slots[2]};
// The game's own scripts: 64Patch.meg has them as text, this one compiled (SHF-02).
constexpr std::string_view script_slot = patch_slots[2];
constexpr std::string_view script_archive = "Config.meg";
constexpr std::string_view script_folder = "data/scripts";

bool is_steam_patch(const std::string_view relative) {
    return std::any_of(steam_patches.begin(), steam_patches.end(),
        [&](const std::string_view name) { return ascii_iequals(relative, name); });
}

// Set by use_shared_files.
bool& shared_files() {
    static bool on = false;
    return on;
}

// Data folder by layer id, set by use_steam_patches.
std::map<std::string, std::filesystem::path, std::less<>>& steam_patch_folders() {
    static std::map<std::string, std::filesystem::path, std::less<>> folders;
    return folders;
}

// An archive of one root by its declared name. Steam's two patch archives may come from the folder use_steam_patches
// named, when the game folder itself has none.
core::Result<std::filesystem::path> find_archive(const std::string& layer_id, const std::filesystem::path& data_root,
    const std::string& relative, const std::string& source_id) {
    if (shared_files() && is_steam_patch(relative) && (layer_id == "expansion" || layer_id == "base"))
        return core::Result<std::filesystem::path>::failure(error(diagnostic_codes::not_found,
            relative + " is left out: the game plays with the files every edition has", std::nullopt, source_id));
    auto own = find_case_insensitive(data_root, std::filesystem::path(relative), source_id);
    if (own || own.error().code != diagnostic_codes::not_found) return own;
    const auto folder = steam_patch_folders().find(layer_id);
    if (folder == steam_patch_folders().end() || !is_steam_patch(relative)) return own;
    return find_case_insensitive(folder->second, std::filesystem::path(relative), source_id);
}

core::Result<void> require_data_root(const std::string& layer_id, const std::filesystem::path& data_root) {
    std::error_code root_error;
    const bool directory = std::filesystem::is_directory(data_root, root_error);
    if (root_error) return core::Result<void>::failure(native_io_error(
        data_root, "cannot inspect game directory", std::nullopt, layer_id));
    if (layer_id.empty() || !directory) {
        return core::Result<void>::failure(error(
            diagnostic_codes::mount_invalid, "mount layer id must be non-empty and data root must be a directory", std::nullopt, layer_id));
    }
    return core::Result<void>::success();
}

// One entry of the search order: a layer's loose tree (archive == nullptr) or one of its archives.
struct SearchStep {
    const MountSpec* layer;
    const ArchiveSpec* archive;
};

// Strongest first. A `layer` mount keeps its own place. The others form one block where the first of them stands:
// the `game` loose trees, every ranked archive, then the `fallback_game` loose trees.
std::vector<SearchStep> search_steps(const std::span<const MountSpec> layers) {
    std::vector<SearchStep> steps;
    const auto add_archives = [](std::vector<SearchStep>& out, const MountSpec& layer) {
        for (auto archive = layer.active_archives.rbegin(); archive != layer.active_archives.rend(); ++archive)
            out.push_back({&layer, &*archive});
    };
    bool ranked_done = false;
    for (const auto& layer : layers) {
        if (layer.search_order == SearchOrder::layer) {
            steps.push_back({&layer, nullptr});
            add_archives(steps, layer);
            continue;
        }
        if (ranked_done) continue;
        ranked_done = true;
        std::vector<SearchStep> archives;
        for (const auto& other : layers) {
            if (other.search_order == SearchOrder::game) steps.push_back({&other, nullptr});
            if (other.search_order != SearchOrder::layer) add_archives(archives, other);
        }
        std::stable_sort(archives.begin(), archives.end(), [](const SearchStep& left, const SearchStep& right) {
            return left.archive->rank > right.archive->rank;
        });
        steps.insert(steps.end(), archives.begin(), archives.end());
        for (const auto& other : layers)
            if (other.search_order == SearchOrder::fallback_game) steps.push_back({&other, nullptr});
    }
    return steps;
}

} // namespace

core::Result<std::string> canonicalize(const std::string_view logical_path) {
    if (logical_path.empty()) {
        return core::Result<std::string>::failure(error(diagnostic_codes::invalid_path, "logical path is empty"));
    }
    std::string value(logical_path);
    std::replace(value.begin(), value.end(), '\\', '/');
    if (value.starts_with('/') || value.starts_with("//") ||
        (value.size() >= 2 && ((value[0] >= 'A' && value[0] <= 'Z') || (value[0] >= 'a' && value[0] <= 'z')) && value[1] == ':')) {
        return core::Result<std::string>::failure(error(
            diagnostic_codes::invalid_path, "absolute and drive-qualified logical paths are forbidden", value));
    }
    std::vector<std::string> components;
    std::size_t begin = 0;
    while (begin <= value.size()) {
        const auto end = value.find('/', begin);
        const auto component = value.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        if (!component.empty() && component != ".") {
            if (component == "..") {
                if (components.empty()) {
                    return core::Result<std::string>::failure(error(
                        diagnostic_codes::invalid_path, "logical path traverses above the mounted root", value));
                }
                components.pop_back();
            } else {
                if (component.find('\0') != std::string::npos) {
                    return core::Result<std::string>::failure(error(
                        diagnostic_codes::invalid_path, "logical path contains an embedded NUL", value));
                }
                components.push_back(ascii_lower(component));
            }
        }
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    if (components.empty()) {
        return core::Result<std::string>::failure(error(diagnostic_codes::invalid_path, "logical path has no components", value));
    }
    std::string result;
    for (const auto& component : components) {
        if (!result.empty()) result.push_back('/');
        result += component;
    }
    return core::Result<std::string>::success(std::move(result));
}

core::Result<ManifestResolution> resolve_manifest_mount(
    std::string layer_id,
    const std::filesystem::path& data_root
) {
    auto usable = require_data_root(layer_id, data_root);
    if (!usable) return core::Result<ManifestResolution>::failure(usable.error());
    auto manifest_path = find_case_insensitive(data_root, "megafiles.xml", layer_id + ":manifest");
    if (!manifest_path) {
        if (manifest_path.error().code != diagnostic_codes::not_found)
            return core::Result<ManifestResolution>::failure(manifest_path.error());
        // ML-09: a registered mod root need not have a manifest of its own.
        // Installation layers still require theirs; present manifests are
        // validated below.
        if (layer_id != "base" && layer_id != "expansion") {
            auto diagnostic = manifest_path.error();
            diagnostic.code = std::string(diagnostic_codes::manifest_absent);
            diagnostic.severity = core::Severity::info;
            diagnostic.message = "mod layer has no Data/MegaFiles.xml of its own";
            std::clog << core::format_diagnostic(diagnostic) << '\n';
            ManifestResolution result;
            result.mount.layer_id = std::move(layer_id);
            result.mount.data_root = data_root;
            result.mount.loose_logical_prefix = "data";
            return core::Result<ManifestResolution>::success(std::move(result));
        }
        auto diagnostic = manifest_path.error();
        diagnostic.code = std::string(diagnostic_codes::manifest_invalid);
        diagnostic.message = "MegaFiles.xml is required under '" + path_utf8(data_root) +
            "' to establish active archive ordering. Verify or repair the FoC installation.";
        return core::Result<ManifestResolution>::failure(std::move(diagnostic));
    }
    std::ifstream manifest(manifest_path.value(), std::ios::binary);
    if (!manifest) return core::Result<ManifestResolution>::failure(native_io_error(
        manifest_path.value(), "cannot read manifest", std::nullopt, layer_id + ":manifest"));
    std::ostringstream buffer;
    buffer << manifest.rdbuf();
    if (!manifest || buffer.str().size() > 4ULL * 1024ULL * 1024ULL) {
        return core::Result<ManifestResolution>::failure(error(
            diagnostic_codes::manifest_invalid, "cannot read a bounded MegaFiles.xml", std::nullopt, layer_id + ":manifest"));
    }
    const std::string xml = buffer.str();
    ManifestResolution result;
    result.mount.layer_id = std::move(layer_id);
    result.mount.data_root = data_root;
    result.mount.loose_logical_prefix = "data";
    result.manifest_source_id = result.mount.layer_id + ":Data/MegaFiles.xml";
    std::set<std::string> already;

    auto add_archive = [&](const std::string& declared, const std::string& prefix, const bool record_missing) -> core::Result<void> {
        const auto relative = normalize_declared_archive(declared);
        if (relative.empty()) return core::Result<void>::success();
        auto canonical_relative = canonicalize(relative);
        if (!canonical_relative) {
            auto diagnostic = canonical_relative.error();
            // The launcher logs this diagnostic. Keep a short UTF-8 prefix of a rejected declaration.
            constexpr std::size_t preview_bytes = 256;
            if (diagnostic.logical_path && diagnostic.logical_path->size() > preview_bytes) {
                auto& path = *diagnostic.logical_path;
                std::size_t cut = preview_bytes;
                while (cut > 0 && (static_cast<unsigned char>(path[cut]) & 0xC0u) == 0x80u) --cut;
                path.resize(cut);
                path += "...";
            }
            diagnostic.code = std::string(diagnostic_codes::manifest_invalid);
            diagnostic.source_id = result.manifest_source_id;
            return core::Result<void>::failure(std::move(diagnostic));
        }
        if (!already.insert(canonical_relative.value()).second) return core::Result<void>::success();
        auto actual = find_archive(result.mount.layer_id, data_root, relative, result.manifest_source_id);
        if (!actual) {
            if (actual.error().code != diagnostic_codes::not_found) {
                return core::Result<void>::failure(actual.error());
            }
            if (record_missing) result.missing_archives.push_back("Data/" + relative);
            return core::Result<void>::success();
        }
        const std::string source = result.mount.layer_id + ":Data/" + relative;
        result.mount.active_archives.push_back(ArchiveSpec{actual.value(), source, prefix});
        return core::Result<void>::success();
    };

    pugi::xml_document document;
    constexpr unsigned int parse_options =
        pugi::parse_default | pugi::parse_comments | pugi::parse_pi |
        pugi::parse_declaration | pugi::parse_doctype;
    const auto parsed = document.load_buffer(xml.data(), xml.size(), parse_options, pugi::encoding_auto);
    if (!parsed) {
        return core::Result<ManifestResolution>::failure(error(
            diagnostic_codes::manifest_invalid,
            "invalid MegaFiles.xml: " + std::string(parsed.description()) +
                " at byte offset " + std::to_string(parsed.offset),
            std::nullopt,
            result.manifest_source_id));
    }
    if (!valid_xml_encoding(xml, parsed.encoding)) {
        return core::Result<ManifestResolution>::failure(error(
            diagnostic_codes::manifest_invalid,
            "MegaFiles.xml contains an invalid or unsupported character encoding",
            std::nullopt,
            result.manifest_source_id));
    }
    const auto declaration = document.first_child();
    if (declaration.type() == pugi::node_declaration) {
        const std::string_view label = declaration.attribute("encoding").value();
        const bool matches = label.empty() ||
            (ascii_iequals(label, "UTF-8") && parsed.encoding == pugi::encoding_utf8) ||
            (ascii_iequals(label, "UTF-16") &&
             (parsed.encoding == pugi::encoding_utf16_le || parsed.encoding == pugi::encoding_utf16_be)) ||
            (ascii_iequals(label, "UTF-32") &&
             (parsed.encoding == pugi::encoding_utf32_le || parsed.encoding == pugi::encoding_utf32_be));
        if (!matches) {
            return core::Result<ManifestResolution>::failure(error(
                diagnostic_codes::manifest_invalid,
                "MegaFiles.xml declares an unsupported or mismatched character encoding",
                std::nullopt,
                result.manifest_source_id));
        }
    }
    std::size_t document_element_count = 0;
    for (const auto child : document.children()) {
        if (child.type() == pugi::node_doctype) {
            return core::Result<ManifestResolution>::failure(error(
                diagnostic_codes::manifest_invalid,
                "MegaFiles.xml document type declarations are not supported",
                std::nullopt,
                result.manifest_source_id));
        }
        if (child.type() == pugi::node_element) {
            ++document_element_count;
        }
    }
    if (document_element_count != 1) {
        return core::Result<ManifestResolution>::failure(error(
            diagnostic_codes::manifest_invalid,
            "MegaFiles.xml must contain exactly one document element",
            std::nullopt,
            result.manifest_source_id));
    }
    const auto root = document.document_element();
    if (!root || std::string_view(root.name()) != "Mega_Files") {
        return core::Result<ManifestResolution>::failure(error(
            diagnostic_codes::manifest_invalid,
            "MegaFiles.xml root element must be Mega_Files",
            std::nullopt,
            result.manifest_source_id));
    }

    for (const auto file : root.children("File")) {
        std::string declared_text;
        for (const auto child : file.children()) {
            if (child.type() == pugi::node_pcdata || child.type() == pugi::node_cdata) {
                declared_text += child.value();
            } else if (child.type() != pugi::node_comment && child.type() != pugi::node_pi) {
                return core::Result<ManifestResolution>::failure(error(
                    diagnostic_codes::manifest_invalid,
                    "MegaFiles.xml File entries must contain text only",
                    std::nullopt,
                    result.manifest_source_id));
            }
        }
        const auto declared = normalize_declared_archive(declared_text);
        if (declared.empty()) {
            return core::Result<ManifestResolution>::failure(error(
                diagnostic_codes::manifest_invalid,
                "MegaFiles.xml File entries must not be empty",
                std::nullopt,
                result.manifest_source_id));
        }
        result.declared_archives.push_back("Data/" + declared);
        auto added = add_archive(declared, {}, true);
        if (!added) return core::Result<ManifestResolution>::failure(added.error());
    }
    if (result.declared_archives.empty()) {
        return core::Result<ManifestResolution>::failure(error(
            diagnostic_codes::manifest_invalid, "MegaFiles.xml contains no File entries", std::nullopt, result.manifest_source_id));
    }

    constexpr std::array<std::string_view, 3> sfx{
        "Audio/SFX/SFX2D_English.meg",
        "Audio/SFX/SFX2D_Non_Localized.meg",
        "Audio/SFX/SFX3D_Non_Localized.meg",
    };
    for (const auto path : sfx) {
        auto added = add_archive(std::string(path), std::string(sfx_prefix), false);
        if (!added) return core::Result<ManifestResolution>::failure(added.error());
    }
    for (const auto path : patch_slots) {
        auto added = add_archive(std::string(path), {}, false);
        if (!added) return core::Result<ManifestResolution>::failure(added.error());
    }
    return core::Result<ManifestResolution>::success(std::move(result));
}

std::filesystem::path mod_data_root(const std::filesystem::path& root) {
    if (root.empty()) return root;
    // The non-throwing overloads: a folder on a drive the host does not have is not a directory, never an exception.
    std::error_code error;
    if (auto exact = root / "Data"; std::filesystem::is_directory(exact, error)) return exact;
    // Any other spelling counts too, as in mod discovery. Native characters: converting a name can throw on Windows.
    const auto named_data = [](const std::filesystem::path& name) {
        constexpr std::string_view wanted = "data";
        const auto& text = name.native();
        return std::equal(text.begin(), text.end(), wanted.begin(), wanted.end(), [](const auto have, const char want) {
            return have == want || (have >= 'A' && have <= 'Z' && have + ('a' - 'A') == want);
        });
    };
    // With several spellings the first in name order, because the disk lists them in no fixed order.
    std::filesystem::path found;
    error.clear();
    for (std::filesystem::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        std::error_code type_error;
        if (named_data(it->path().filename()) && it->is_directory(type_error) && (found.empty() || it->path() < found))
            found = it->path();
    }
    return found.empty() ? root : found;
}

bool insert_revised_layer(std::vector<LayerRoot>& roots, const bool enabled,
    const std::filesystem::path& player_folder, const std::filesystem::path& override_root) {
    if (!enabled) return true;
    const auto root = override_root.empty() || !override_root.is_absolute()
        ? player_folder / revised_layer_folder : override_root;
    const auto data = root / "Data";
    std::error_code error;
    if (!std::filesystem::is_directory(data, error)) return false;
    const auto position = std::find_if(roots.begin(), roots.end(), [](const auto& layer) {
        return layer.first == "expansion" || layer.first == "base";
    });
    roots.insert(position, LayerRoot{std::string(revised_layer_id), data});
    return true;
}

std::vector<std::filesystem::path> mod_chain_folders(const std::filesystem::path& chain) {
    std::vector<std::filesystem::path> folders;
    // A directory whose own name contains ';' (legal on Windows) is one folder, not a chain.
    std::error_code error;
    if (!chain.empty() && std::filesystem::is_directory(chain, error)) {
        folders.push_back(chain);
        return folders;
    }
    const auto text = chain.native();
    std::size_t begin = 0;
    while (!text.empty() && begin <= text.size()) {
        const auto end = text.find(static_cast<std::filesystem::path::value_type>(';'), begin);
        folders.emplace_back(text.substr(begin, end == text.npos ? text.npos : end - begin));
        if (end == text.npos) break;
        begin = end + 1;
    }
    return folders;
}

std::vector<LayerRoot> mod_chain_roots(const std::filesystem::path& chain) {
    std::vector<LayerRoot> roots;
    for (const auto& folder : mod_chain_folders(chain))
        roots.emplace_back(roots.empty() ? "mod" : "mod-parent-" + std::to_string(roots.size()), mod_data_root(folder));
    return roots;
}

core::Result<void> use_steam_patches(const std::filesystem::path& expansion_data, const std::filesystem::path& base_data) {
    steam_patch_folders().clear();
    if (expansion_data.empty() && base_data.empty()) return core::Result<void>::success();
    if (shared_files()) return core::Result<void>::failure(error(diagnostic_codes::mount_invalid,
        "Steam's patch archives cannot be used together with the shared files, which leave them out"));
    for (const auto& folder : {expansion_data, base_data}) {
        for (const auto name : steam_patches) {
            auto found = find_case_insensitive(folder, std::filesystem::path(name), "steam-patches");
            if (!found) return core::Result<void>::failure(found.error());
        }
    }
    steam_patch_folders() = {{"expansion", expansion_data}, {"base", base_data}};
    return core::Result<void>::success();
}

core::Result<void> use_shared_files(const bool on) {
    if (on && !steam_patch_folders().empty()) return core::Result<void>::failure(error(diagnostic_codes::mount_invalid,
        "the shared files leave out Steam's patch archives, so they cannot be used together"));
    shared_files() = on;
    return core::Result<void>::success();
}

core::Result<std::vector<ManifestResolution>> resolve_manifest_chain(
    const std::span<const LayerRoot> ordered_roots) {
    using Result = core::Result<std::vector<ManifestResolution>>;
    // With an expansion, `base` is the fallback game: its own archives, all ranked below the current game's.
    const bool has_expansion = std::any_of(ordered_roots.begin(), ordered_roots.end(),
        [](const LayerRoot& root) { return root.first == "expansion"; });
    const auto fallback = [has_expansion](const std::string& id) { return has_expansion && id == "base"; };

    std::vector<ManifestResolution> results;
    std::optional<std::size_t> selected; // ML-09: the current game has one manifest, the first current root's.
    for (std::size_t index = 0; index < ordered_roots.size(); ++index) {
        const auto& [id, root] = ordered_roots[index];
        const bool selecting = !fallback(id) && !selected;
        if (selecting || id == "base" || id == "expansion") {
            auto resolved = resolve_manifest_mount(id, root);
            if (!resolved) return Result::failure(resolved.error());
            results.push_back(std::move(resolved.value()));
            if (selecting && !results.back().manifest_source_id.empty()) selected = index;
        } else {
            auto usable = require_data_root(id, root);
            if (!usable) return Result::failure(usable.error());
            ManifestResolution later;
            later.mount.layer_id = id;
            later.mount.data_root = root;
            later.mount.loose_logical_prefix = "data";
            results.push_back(std::move(later));
        }
    }

    // ML-08: one archive list; a later registration wins. Ranks count up in registration order.
    std::vector<std::vector<ArchiveSpec>> mounted(results.size());
    std::uint32_t rank = 0;
    // ML-07: the fallback game's manifest and patch slots are registered first.
    for (std::size_t index = 0; index < results.size(); ++index) {
        if (!fallback(results[index].mount.layer_id)) continue;
        for (const auto& archive : results[index].mount.active_archives) {
            if (!archive.logical_prefix.empty()) continue;
            mounted[index].push_back(archive);
            mounted[index].back().rank = ++rank;
        }
    }

    // A current-game archive name is filled by the first current root that holds it (ML-04). Registering a name
    // again does not move it, except for a patch slot: that ranks at its own place even when the manifest lists
    // it too. False: no root holds it.
    std::map<std::string, std::pair<std::size_t, std::size_t>> registered; // name -> layer, position in `mounted`
    const auto add_current = [&](const std::string& relative, const std::string_view prefix,
                                 const bool slot = false) -> core::Result<bool> {
        auto name = canonicalize(relative);
        if (!name) return core::Result<bool>::failure(name.error());
        if (const auto known = registered.find(name.value()); known != registered.end()) {
            if (slot) mounted[known->second.first][known->second.second].rank = ++rank;
            return core::Result<bool>::success(true);
        }
        for (std::size_t index = 0; index < results.size(); ++index) {
            const auto& mount = results[index].mount;
            if (fallback(mount.layer_id)) continue;
            auto actual = find_archive(mount.layer_id, mount.data_root, relative, mount.layer_id);
            if (!actual) {
                if (actual.error().code != diagnostic_codes::not_found && actual.error().code != diagnostic_codes::native_io)
                    return core::Result<bool>::failure(actual.error());
                continue;
            }
            mounted[index].push_back(ArchiveSpec{actual.value(), mount.layer_id + ":Data/" + relative,
                std::string(prefix), ++rank});
            registered.emplace(name.value(), std::pair{index, mounted[index].size() - 1});
            return core::Result<bool>::success(true);
        }
        return core::Result<bool>::success(false);
    };
    if (selected) {
        auto& manifest = results[*selected];
        manifest.missing_archives.clear();
        for (const auto& declared : manifest.declared_archives) {
            auto added = add_current(normalize_declared_archive(declared), {});
            if (!added) return Result::failure(added.error());
            if (!added.value()) manifest.missing_archives.push_back(declared);
        }
    }
    // SHF-02: without a script patch the game's own scripts take its place, so a mod's archives rank against them
    // the same in every edition. Without a mod they win at their usual place already.
    const auto add_scripts = [&]() -> core::Result<void> {
        if (std::count_if(results.begin(), results.end(), [&](const auto& item) { return !fallback(item.mount.layer_id); }) < 2)
            return core::Result<void>::success();
        for (std::size_t index = 0; index < results.size(); ++index) {
            const auto& mount = results[index].mount;
            if (mount.layer_id != "expansion") continue;
            auto actual = find_archive(mount.layer_id, mount.data_root, std::string(script_archive), mount.layer_id);
            if (!actual) return actual.error().code == diagnostic_codes::not_found ? core::Result<void>::success()
                : core::Result<void>::failure(actual.error());
            mounted[index].push_back(ArchiveSpec{actual.value(), mount.layer_id + ":Data/" + std::string(script_archive),
                {}, ++rank, std::string(script_folder)});
        }
        return core::Result<void>::success();
    };
    for (const auto path : patch_slots) {
        auto added = add_current(std::string(path), {}, true);
        if (!added) return Result::failure(added.error());
        if (added.value() || path != script_slot) continue;
        auto scripts = add_scripts();
        if (!scripts) return Result::failure(scripts.error());
    }
    // ML-48: audio start-up registers its archives after the patch slots, the fallback game's before the current one's.
    constexpr std::array<std::string_view, 3> audio{
        "Audio/SFX/SFX2D_Non_Localized.meg",
        "Audio/SFX/SFX2D_English.meg",
        "Audio/SFX/SFX3D_Non_Localized.meg",
    };
    for (const auto path : audio) {
        for (std::size_t index = 0; index < results.size(); ++index) {
            const auto& mount = results[index].mount;
            if (!fallback(mount.layer_id)) continue;
            const auto source = mount.layer_id + ":Data/" + std::string(path);
            for (const auto& archive : mount.active_archives) {
                if (archive.source_id != source || archive.logical_prefix.empty()) continue;
                mounted[index].push_back(archive);
                mounted[index].back().rank = ++rank;
            }
        }
        auto added = add_current(std::string(path), sfx_prefix);
        if (!added) return Result::failure(added.error());
    }

    for (std::size_t index = 0; index < results.size(); ++index) {
        auto& manifest = results[index];
        manifest.mount.active_archives = std::move(mounted[index]);
        manifest.mount.search_order = fallback(manifest.mount.layer_id) ? SearchOrder::fallback_game : SearchOrder::game;
        if (!fallback(manifest.mount.layer_id) && selected != index) {
            // Checked for the installation, but it does not take part in this game.
            manifest.manifest_source_id.clear();
            manifest.declared_archives.clear();
            manifest.missing_archives.clear();
        }
    }
    return Result::success(std::move(results));
}

core::Result<ArchiveProbe> probe_meg_archive(
    const std::filesystem::path& archive_path,
    std::string source_id
) {
    auto parsed = parse_meg(archive_path, source_id, {});
    if (!parsed) return core::Result<ArchiveProbe>::failure(parsed.error());
    return core::Result<ArchiveProbe>::success(std::move(parsed.value().probe));
}

core::Result<std::vector<ArchiveEntry>> list_meg_entries(
    const std::filesystem::path& archive_path,
    const std::string& source_id,
    const std::string& logical_prefix
) {
    using Result = core::Result<std::vector<ArchiveEntry>>;
    auto parsed = parse_meg(archive_path, source_id, logical_prefix);
    if (!parsed) return Result::failure(parsed.error());
    std::vector<ArchiveEntry> entries;
    entries.reserve(parsed.value().entries.size());
    for (auto& entry : parsed.value().entries)
        entries.push_back({std::move(entry.canonical_path), std::move(entry.original_path), entry.offset, entry.size});
    return Result::success(std::move(entries));
}

std::vector<std::pair<std::string, std::filesystem::path>> find_meg_files(const std::filesystem::path& data_root) {
    std::vector<std::pair<std::string, std::filesystem::path>> found;
    std::error_code walk;
    for (std::filesystem::recursive_directory_iterator
             it(data_root, std::filesystem::directory_options::skip_permission_denied, walk), end;
         !walk && it != end; it.increment(walk)) {
        std::error_code status_error;
        const auto status = it->symlink_status(status_error);
        if (status_error || !std::filesystem::is_regular_file(status)) continue;
        if (!ascii_iequals(path_utf8(it->path().extension()), ".meg")) continue;
        auto relative = path_utf8(it->path().lexically_relative(data_root));
        std::replace(relative.begin(), relative.end(), '\\', '/');
        found.emplace_back(std::move(relative), it->path());
    }
    std::sort(found.begin(), found.end());
    return found;
}

bool read_file_range(const std::filesystem::path& file, const std::uint64_t offset, std::uint64_t size,
    const std::span<std::byte> buffer, const std::function<void(std::span<const std::byte>)>& consume) {
    if (buffer.empty() || !consume) return false;
    BinaryFile input(file.c_str());
    if (!input || !input.seek(offset)) return false;
    while (size) {
        const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(size, buffer.size()));
        if (!input.read_exact(buffer.data(), want)) return false;
        consume(buffer.first(want));
        size -= want;
    }
    return true;
}

std::optional<std::vector<std::string>> include_list_entries(const std::span<const std::byte> bytes) {
    pugi::xml_document document;
    if (!document.load_buffer(bytes.data(), bytes.size())) return std::nullopt;
    std::vector<std::string> entries;
    for (const auto file : document.document_element().children()) {
        if (file.type() == pugi::node_element && ascii_iequals(file.name(), "File")) entries.emplace_back(file.child_value());
    }
    return entries;
}

struct Vfs::Impl {
    struct StoredAsset {
        AssetRecord record;
        std::filesystem::path native_path;
        std::uint64_t offset{0};
        std::shared_ptr<const std::string> merged{}; // the text after the submod patches; record.size is its size
        std::uint64_t shipped_size{0};               // the size of its file, once merged

        // The first `size` bytes.
        [[nodiscard]] core::Result<std::vector<std::byte>> read(const std::uint64_t size) const {
            using Bytes = core::Result<std::vector<std::byte>>;
            if (record.size > max_asset_bytes || record.size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
                return Bytes::failure(error(diagnostic_codes::archive_limit, "asset exceeds the bounded read limit",
                    record.canonical_path, record.source_id));
            std::vector<std::byte> bytes(static_cast<std::size_t>(size));
            if (merged) {
                std::copy_n(reinterpret_cast<const std::byte*>(merged->data()), bytes.size(), bytes.data());
                return Bytes::success(std::move(bytes));
            }
            BinaryFile input(native_path.c_str());
            if (!input) return Bytes::failure(native_io_error(native_path, "cannot read asset source", record.canonical_path, record.source_id));
            if (!input.seek(offset)) return Bytes::failure(error(diagnostic_codes::native_io, "cannot seek asset source",
                record.canonical_path, record.source_id));
            if (!input.read_exact(bytes.data(), bytes.size())) return Bytes::failure(error(diagnostic_codes::native_io,
                "short read from asset source", record.canonical_path, record.source_id));
            return Bytes::success(std::move(bytes));
        }
    };
    struct PatchSources;
    void merge_patches();
    std::vector<PatchFeature> features;
    std::vector<StoredAsset> assets;
    std::vector<std::string> layer_ids;
    std::unordered_map<std::string, std::vector<std::size_t>> by_path;
    mutable std::mutex attachments_mutex;
    mutable std::map<std::type_index, std::shared_ptr<void>> attachments;
    // The size and time of each container file, read once per mount (source_stamp); nullopt = unreadable.
    mutable std::mutex stamps_mutex;
    mutable std::map<std::filesystem::path, std::optional<std::pair<std::uint64_t, std::int64_t>>> container_stamps;
    // view_identity(): computed once.
    mutable std::mutex identity_mutex;
    mutable std::optional<std::string> identity;
    // Used only by exact-candidate audio reads, never by open(logical_path).
    mutable std::mutex archive_names_mutex;
    mutable std::map<std::filesystem::path, std::map<std::pair<std::uint64_t, std::uint64_t>, std::set<std::string>>> archive_names;
};

namespace {
std::vector<std::string>& skipped_features() {
    static std::vector<std::string> names;
    return names;
}
ScriptCheck& script_check() {
    static ScriptCheck check = nullptr;
    return check;
}
bool& refuses_unfit() {
    static bool refuses = false;
    return refuses;
}
} // namespace

void refuse_unfit_patches(const ScriptCheck check) {
    script_check() = check;
    refuses_unfit() = check != nullptr;
}

void check_patched_scripts(const ScriptCheck check) {
    script_check() = check;
    refuses_unfit() = false;
}

namespace {
struct RefusedFeatures {
    std::mutex mutex;
    std::vector<PatchFeature> features;
};
RefusedFeatures& refused_features() {
    static RefusedFeatures refused;
    return refused;
}
} // namespace

std::vector<PatchFeature> refused_patch_features() {
    auto& refused = refused_features();
    const std::lock_guard lock(refused.mutex);
    return refused.features;
}

void skip_patch_features(std::vector<std::string> names) {
    for (auto& name : names) name = ascii_lower(name);
    skipped_features() = std::move(names);
}

// What one layer's patches see: its own files and those of the layers below it.
struct Vfs::Impl::PatchSources final : patch::Sources {
    Impl& files;
    std::map<std::string, std::size_t> rank; // layer -> place in the mount list, 0 the strongest
    std::string layer;
    bool below{}; // without the files of `layer` itself
    std::optional<std::map<std::string, std::vector<std::string>>> by_script; // file name without extension -> paths
    std::map<const StoredAsset*, std::vector<std::size_t>> changed; // asset -> the features that changed it, in merge order
    std::map<const StoredAsset*, std::vector<patch::Mark>> written; // asset -> which of them wrote what in it

    explicit PatchSources(Impl& owner) : files(owner) {
        for (std::size_t at = 0; at < owner.layer_ids.size(); ++at) rank.emplace(owner.layer_ids[at], at);
    }
    [[nodiscard]] StoredAsset* target(const std::string& path) const {
        const auto found = files.by_path.find(path);
        if (found == files.by_path.end()) return nullptr;
        for (const auto index : found->second)
            if (rank.at(files.assets[index].record.layer_id) >= rank.at(layer) + (below ? 1U : 0U)) return &files.assets[index];
        return nullptr;
    }
    [[nodiscard]] static std::optional<std::string> shipped(const StoredAsset& asset) {
        StoredAsset raw = asset;
        raw.merged.reset();
        if (asset.merged) raw.record.size = asset.shipped_size;
        const auto bytes = raw.read(raw.record.size);
        if (!bytes) return std::nullopt;
        return std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    }
    std::optional<std::string> current(const std::string& path) override {
        const auto* asset = target(path);
        if (!asset) return std::nullopt;
        return asset->merged ? std::optional(*asset->merged) : shipped(*asset);
    }
    std::optional<std::string> original(const std::string& path) override {
        const auto* asset = target(path);
        return asset ? shipped(*asset) : std::nullopt;
    }
    std::optional<std::string> side(const std::string& name) override {
        const auto path = canonicalize(patch_folder + name);
        if (!path || !path.value().starts_with(patch_folder)) return std::nullopt;
        const auto found = files.by_path.find(path.value());
        if (found == files.by_path.end()) return std::nullopt;
        for (const auto index : found->second)
            if (files.assets[index].record.layer_id == layer && files.assets[index].record.origin == AssetOrigin::loose)
                return shipped(files.assets[index]);
        return std::nullopt;
    }
    std::vector<patch::Earlier> earlier(const std::string& path) override {
        std::vector<patch::Earlier> out;
        const auto found = changed.find(target(path));
        if (found == changed.end()) return out;
        for (const auto at : found->second)
            for (const auto& edit : files.features[at].edits) if (edit.path == path) out.push_back({files.features[at].id(), &edit});
        return out;
    }
    std::vector<patch::Mark> marks(const std::string& path) override {
        const auto found = written.find(target(path));
        return found == written.end() ? std::vector<patch::Mark>{} : found->second;
    }
    std::string feature(const std::size_t writer) override { return files.features[writer].id(); }
    std::vector<std::string> scripts(const std::string& name, const bool mounted) override {
        if (!by_script) {
            by_script.emplace();
            for (const auto& [path, unused] : files.by_path) {
                static_cast<void>(unused);
                if (!path.starts_with("data/scripts/") || !path.ends_with(".lua")) continue;
                const auto begin = path.rfind('/') + 1;
                (*by_script)[path.substr(begin, path.size() - begin - 4)].push_back(path);
            }
        }
        std::vector<std::string> texts;
        if (const auto found = by_script->find(name); found != by_script->end())
            for (const auto& path : found->second) {
                // A stronger full copy can hide the library visible to the patch under SMP-04.
                const auto* asset = mounted ? &files.assets[files.by_path.at(path).front()] : target(path);
                if (!asset) continue;
                if (asset->merged) texts.push_back(*asset->merged);
                else if (auto text = shipped(*asset)) texts.push_back(std::move(*text));
            }
        return texts;
    }
};

// Weakest layer first, then by file name, so that a stronger submod sees and overrides the changes of a weaker one.
void Vfs::Impl::merge_patches() {
    std::vector<std::size_t> patches;
    for (std::size_t at = 0; at < assets.size(); ++at) {
        const auto& record = assets[at].record;
        if (record.origin == AssetOrigin::loose && record.canonical_path.starts_with(patch_folder)
            && record.canonical_path.ends_with(".eawpatch")) patches.push_back(at);
    }
    if (patches.empty()) return;
    PatchSources sources(*this);
    std::sort(patches.begin(), patches.end(), [&](const std::size_t a, const std::size_t b) {
        const auto left = sources.rank.at(assets[a].record.layer_id), right = sources.rank.at(assets[b].record.layer_id);
        return left != right ? left > right : assets[a].record.canonical_path < assets[b].record.canonical_path;
    });
    constexpr std::size_t prefix = std::string_view(patch_folder).size(), suffix = std::string_view(".eawpatch").size();
    for (const auto at : patches) {
        const auto& record = assets[at].record;
        PatchFeature feature;
        feature.name = record.canonical_path.substr(prefix, record.canonical_path.size() - prefix - suffix);
        feature.layer_id = sources.layer = record.layer_id;
        const auto& skipped = skipped_features();
        if (std::any_of(skipped.begin(), skipped.end(), [&](const std::string& name) { return name == feature.name || name == ascii_lower(feature.id()); })) {
            feature.state = PatchState::skipped;
            features.push_back(std::move(feature));
            continue;
        }
        const auto text = PatchSources::shipped(assets[at]);
        patch::Outcome outcome;
        if (text) outcome = patch::apply(*text, sources);
        else outcome.problem = "the patch file cannot be read";
        if (const auto check = script_check()) for (const auto& [path, merged] : outcome.files) {
            if (!path.ends_with(".lua")) continue;
            const auto wrong = check(path, merged);
            if (wrong.empty()) continue;
            patch::Outcome refused;
            refused.problem = path.substr(5) + ": the merged script does not compile: " + wrong;
            outcome = std::move(refused); // ends the life of `path`
            break;
        }
        if (!outcome.problem.empty()) {
            feature.state = PatchState::failed;
            feature.problem = std::move(outcome.problem);
        }
        feature.identical_append = outcome.identical_append;
        feature.notes = std::move(outcome.notes);
        feature.edits = std::move(outcome.edits);
        for (auto& [path, merged] : outcome.files) {
            auto* asset = sources.target(path);
            if (&assets[by_path.at(path).front()] != asset)
                feature.notes.push_back(path.substr(5) + ": not used, a stronger mod has its own copy of this file");
            if (!asset->merged) asset->shipped_size = asset->record.size;
            asset->record.size = merged.size();
            asset->merged = std::make_shared<const std::string>(std::move(merged));
            auto& changed = sources.changed[asset];
            for (const auto before : changed)
                if (features[before].layer_id == feature.layer_id) features[before].merged.erase(path);
            changed.push_back(features.size());
            auto& marks = sources.written[asset] = std::move(outcome.marks.at(path));
            for (auto& mark : marks) if (mark.writer == patch::this_feature) mark.writer = features.size();
            feature.merged.emplace(path, asset->merged);
            feature.files.push_back(path);
        }
        features.push_back(std::move(feature));
    }
}

struct Vfs::ContentReads {
    mutable std::mutex mutex;
    bool sealed{}, closing{};
    std::size_t active_prefetch{};
    std::condition_variable prefetch_done;
    std::map<std::pair<std::string, std::string>, core::ContentInputReceipt> inputs;
    std::optional<core::Diagnostic> failed;
    ModelRefreshCost model_refresh;

    core::Result<void> remember(std::span<const core::ContentInputReceipt> receipts) {
        const std::lock_guard lock(mutex);
        for (const auto& receipt : receipts) {
            auto path = canonicalize(receipt.logical_path);
            const bool valid_hash = receipt.sha256.size() == 64 && std::all_of(receipt.sha256.begin(), receipt.sha256.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            });
            auto refuse = [&](std::string message) {
                auto diagnostic = error(diagnostic_codes::content_unagreed, std::move(message), receipt.logical_path, receipt.layer_id);
                if (!sealed && !failed) failed = diagnostic;
                return core::Result<void>::failure(std::move(diagnostic));
            };
            if (!path || receipt.layer_id.empty() || !valid_hash) return refuse("invalid consumed-content receipt");
            const auto key = std::pair{path.value(), receipt.layer_id};
            const auto found = inputs.find(key);
            if (found == inputs.end()) {
                if (sealed) return refuse("read outside the agreed content closure: " + path.value());
                inputs.emplace(key, core::ContentInputReceipt{path.value(), receipt.layer_id, receipt.sha256});
            } else if (found->second.sha256 != receipt.sha256) {
                return refuse("content differs from the agreed bytes: " + path.value());
            }
        }
        return core::Result<void>::success();
    }
    bool allows(const AssetRecord& record) const {
        const std::lock_guard lock(mutex);
        return !sealed || inputs.contains({record.canonical_path, record.layer_id});
    }
    bool allows_path(std::string_view path) const {
        const auto canonical = canonicalize(path);
        if (!canonical) return false;
        const std::lock_guard lock(mutex);
        const auto found = inputs.lower_bound({canonical.value(), {}});
        return !sealed || (found != inputs.end() && found->first.first == canonical.value());
    }
    bool is_sealed() const { const std::lock_guard lock(mutex); return sealed; }
};

Vfs::Vfs() = default;
Vfs::~Vfs() = default;
Vfs::Vfs(Vfs&&) noexcept = default;
Vfs& Vfs::operator=(Vfs&&) noexcept = default;
Vfs::Vfs(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

core::Result<Vfs> Vfs::preparation_view(std::shared_ptr<const Vfs> source,
    std::span<const core::ContentInputReceipt> known_inputs) {
    using Result = core::Result<Vfs>;
    if (!source || !source->impl_ || source->source_)
        return Result::failure(error(diagnostic_codes::mount_invalid, "content preparation requires an unrestricted mounted VFS"));
    Vfs view;
    view.source_ = std::move(source);
    view.content_reads_ = std::make_shared<ContentReads>();
    auto known = view.remember_content_inputs(known_inputs);
    if (!known) return Result::failure(known.error());
    return Result::success(std::move(view));
}

bool Vfs::has_content_contract() const noexcept { return static_cast<bool>(content_reads_); }

void Vfs::record_model_refresh(const std::uint64_t elapsed_ns) const {
    if (!content_reads_) return;
    const std::lock_guard lock(content_reads_->mutex);
    ++content_reads_->model_refresh.entries;
    content_reads_->model_refresh.elapsed_ns += elapsed_ns;
}

Vfs::ModelRefreshCost Vfs::model_refresh_cost() const {
    if (!content_reads_) return {};
    const std::lock_guard lock(content_reads_->mutex);
    return content_reads_->model_refresh;
}

core::Result<void> Vfs::remember_content_inputs(std::span<const core::ContentInputReceipt> inputs) const {
    if (!content_reads_) return core::Result<void>::success();
    for (const auto& input : inputs) {
        const auto records = source_->candidates(input.logical_path);
        if (!records || std::none_of(records.value().begin(), records.value().end(), [&](const auto& record) { return record.layer_id == input.layer_id; }))
            return core::Result<void>::failure(error(diagnostic_codes::content_unagreed, "consumed input is outside this mount set: " + input.logical_path));
    }
    return content_reads_->remember(inputs);
}

core::Result<std::vector<core::ContentInputReceipt>> Vfs::seal_content() const {
    using Result = core::Result<std::vector<core::ContentInputReceipt>>;
    if (!content_reads_) return Result::failure(error(diagnostic_codes::mount_invalid, "no preparation content contract"));
    std::unique_lock lock(content_reads_->mutex);
    content_reads_->closing = true;
    content_reads_->prefetch_done.wait(lock, [&] { return content_reads_->active_prefetch == 0; });
    if (content_reads_->failed) return Result::failure(*content_reads_->failed);
    content_reads_->sealed = true;
    std::vector<core::ContentInputReceipt> result;
    for (const auto& [key, receipt] : content_reads_->inputs) { static_cast<void>(key); result.push_back(receipt); }
    return Result::success(std::move(result));
}

core::Result<std::vector<std::byte>> Vfs::open_for_prefetch(std::string_view logical_path) const {
    if (!content_reads_) return open(logical_path);
    {
        std::unique_lock lock(content_reads_->mutex);
        if (content_reads_->sealed) { lock.unlock(); return open(logical_path); }
        if (content_reads_->closing) return core::Result<std::vector<std::byte>>::failure(error(
            diagnostic_codes::content_unagreed, "speculative read after preparation was closed: " + std::string(logical_path)));
        ++content_reads_->active_prefetch;
    }
    // Seal waits for admitted speculative I/O without serializing independent reads. An ordered consumer still has
    // to supply its original-byte receipt before using a decoded result; an unused hint never enters the agreement.
    struct PendingRead {
        ContentReads& target;
        ~PendingRead() {
            const std::lock_guard lock(target.mutex);
            --target.active_prefetch; target.prefetch_done.notify_all();
        }
    } pending{*content_reads_};
    return source_->open(logical_path);
}

std::shared_ptr<void> Vfs::attachment(const std::type_index type,
    std::shared_ptr<void> (*create)()) const {
    if (source_) return source_->attachment(type, create);
    if (!impl_) return create();
    std::lock_guard lock(impl_->attachments_mutex);
    auto& slot = impl_->attachments[type];
    if (!slot) slot = create();
    return slot;
}

std::span<const std::string> Vfs::layer_ids() const noexcept {
    if (source_) return source_->layer_ids();
    return impl_ ? std::span<const std::string>(impl_->layer_ids) : std::span<const std::string>{};
}

std::span<const PatchFeature> Vfs::patch_features() const noexcept {
    if (source_) return source_->patch_features();
    return impl_ ? std::span<const PatchFeature>(impl_->features) : std::span<const PatchFeature>{};
}

PatchDraft Vfs::draft_patch(const std::string_view logical_path, const std::string& layer_id) const {
    if (source_) return source_->draft_patch(logical_path, layer_id);
    PatchDraft result;
    const auto path = canonicalize(logical_path);
    const auto refuse = [&](std::string why) { result.problem = std::move(why); return result; };
    if (!impl_ || !path || !path.value().starts_with("data/") || path.value().starts_with("data/eawr/")) return refuse("not a path of a game file below Data");
    Impl::PatchSources sources(*impl_);
    if (!sources.rank.contains(layer_id)) return refuse("this submod is not mounted");
    sources.layer = layer_id;
    const auto* copy = sources.target(path.value());
    if (!copy || copy->record.layer_id != layer_id) return refuse("the submod has no copy of this file");
    for (const auto& feature : impl_->features)
        if (feature.layer_id == layer_id && std::find(feature.files.begin(), feature.files.end(), path.value()) != feature.files.end())
            return refuse("the submod already patches this file in \"" + feature.name + "\"");
    const auto edited = Impl::PatchSources::shipped(*copy);
    if (!edited) return refuse("the edited copy cannot be read");
    const std::string shown = copy->record.original_path.size() == path.value().size() ? copy->record.original_path.substr(5) : path.value().substr(5);
    sources.below = true;
    const auto* base = sources.target(path.value());
    if (base) result.base_layer = base->record.layer_id;
    auto draft = patch::draft(path.value(), shown, *edited, sources);
    result.problem = std::move(draft.problem);
    result.text = std::move(draft.patch);
    result.changes = draft.changes;
    result.notes = std::move(draft.notes);
    return result;
}

core::Result<Vfs> Vfs::mount(const std::span<const MountSpec> ordered_layers, const bool merge_patches) {
    core::load_profile::Scope load_scope(core::load_profile::Phase::vfs);
    if (ordered_layers.empty()) {
        return core::Result<Vfs>::failure(error(diagnostic_codes::mount_invalid, "at least one layer is required"));
    }
    auto impl = std::make_unique<Impl>();
    std::set<std::string> layer_ids;
    for (const auto& layer : ordered_layers) {
        std::error_code root_error;
        const bool directory = std::filesystem::is_directory(layer.data_root, root_error);
        if (root_error) return core::Result<Vfs>::failure(native_io_error(
            layer.data_root, "cannot inspect game directory", std::nullopt, layer.layer_id));
        if (layer.layer_id.empty() || !layer_ids.insert(ascii_lower(layer.layer_id)).second ||
            !directory) {
            return core::Result<Vfs>::failure(error(
                diagnostic_codes::mount_invalid,
                "layer ids must be unique and non-empty and each data root must be a directory",
                std::nullopt,
                layer.layer_id
            ));
        }

        impl->layer_ids.push_back(layer.layer_id);
    }

    // Assets are indexed strongest first, so the first record of a path is the winner.
    const auto index_loose = [&impl](const MountSpec& layer) -> core::Result<void> {
        std::unordered_map<std::string, std::string> loose_seen;
        std::error_code walk_error;
        std::optional<core::load_profile::Scope> walk_scope;
        walk_scope.emplace(core::load_profile::Phase::vfs_loose_walk);
        const auto walk_start = core::load_profile::active ? core::load_profile::Clock::now() : core::load_profile::Clock::time_point{};
        for (std::filesystem::recursive_directory_iterator it(
                 layer.data_root, std::filesystem::directory_options::none, walk_error), end;
             !walk_error && it != end; it.increment(walk_error)) {
            std::error_code link_error;
            const auto status = it->symlink_status(link_error);
            if (link_error) return core::Result<void>::failure(native_io_error(
                it->path(), "cannot inspect game path", std::nullopt, layer.layer_id));
            if (std::filesystem::is_symlink(status)) {
                return core::Result<void>::failure(error(
                    diagnostic_codes::invalid_path,
                    "mounted loose trees may not contain symbolic links",
                    path_utf8(it->path().lexically_relative(layer.data_root)),
                    layer.layer_id
                ));
            }
            std::error_code type_error;
            const bool regular = it->is_regular_file(type_error);
            if (type_error) return core::Result<void>::failure(native_io_error(
                it->path(), "cannot inspect game file", std::nullopt, layer.layer_id));
            if (!regular) continue;
            if (ascii_iequals(path_utf8(it->path().extension()), ".meg")) continue;
            const auto relative = it->path().lexically_relative(layer.data_root);
            std::string original = path_utf8(relative);
            if (!layer.loose_logical_prefix.empty()) original = layer.loose_logical_prefix + "/" + original;
            auto canonical = canonicalize(original);
            if (!canonical) return core::Result<void>::failure(canonical.error());
            const auto previous = loose_seen.find(canonical.value());
            if (previous != loose_seen.end()) {
                return core::Result<void>::failure(error(
                    diagnostic_codes::loose_case_collision,
                    "same-layer loose files collide case-insensitively: " + previous->second + " and " + original,
                    canonical.value(),
                    layer.layer_id
                ));
            }
            loose_seen.emplace(canonical.value(), original);
            const auto size = std::filesystem::file_size(it->path(), type_error);
            if (type_error) {
                return core::Result<void>::failure(native_io_error(
                    it->path(), "cannot determine loose file size", canonical.value(), layer.layer_id));
            }
            Impl::StoredAsset stored{
                .record = AssetRecord{
                    .canonical_path = canonical.value(),
                    .original_path = original,
                    .layer_id = layer.layer_id,
                    .origin = AssetOrigin::loose,
                    .size = size,
                    .source_id = layer.layer_id + ":loose:" + original,
                },
                .native_path = it->path(),
                .offset = 0,
            };
            impl->by_path[stored.record.canonical_path].push_back(impl->assets.size());
            impl->assets.push_back(std::move(stored));
        }
        walk_scope.reset();
        core::load_profile::layer_cost(layer.layer_id, [&](core::load_profile::LayerCost& cost) {
            cost.loose_ms += core::load_profile::since_ms(walk_start);
            cost.loose_files += loose_seen.size();
        });
        if (walk_error) {
            return core::Result<void>::failure(native_io_error(
                layer.data_root, "cannot read loose layer", std::nullopt, layer.layer_id));
        }
        return core::Result<void>::success();
    };
    std::set<std::filesystem::path> partly_mounted;
    const auto index_archive = [&impl, &partly_mounted](const MountSpec& layer, const ArchiveSpec& archive) -> core::Result<void> {
        if (archive.source_id.empty()) {
            return core::Result<void>::failure(error(
                diagnostic_codes::mount_invalid,
                "each active archive requires a stable source id",
                std::nullopt,
                layer.layer_id
            ));
        }
        core::load_profile::Scope meg_scope(core::load_profile::Phase::vfs_meg_parse);
        const auto meg_start = core::load_profile::active ? core::load_profile::Clock::now() : core::load_profile::Clock::time_point{};
        auto parsed = parse_meg(archive.path, archive.source_id, archive.logical_prefix);
        if (!parsed) return core::Result<void>::failure(parsed.error());
        core::load_profile::layer_cost(layer.layer_id, [&](core::load_profile::LayerCost& cost) {
            cost.meg_ms += core::load_profile::since_ms(meg_start);
            cost.meg_entries += parsed.value().entries.size();
        });
        if (!archive.only_under.empty()) partly_mounted.insert(archive.path);
        for (const auto& entry : parsed.value().entries) {
            if (!archive.only_under.empty() && !has_prefix(entry.canonical_path, archive.only_under)) continue;
            // The whole archive may be mounted as well, below: an entry counts once.
            if (archive.only_under.empty() && partly_mounted.contains(archive.path)) {
                const auto known = impl->by_path.find(entry.canonical_path);
                if (known != impl->by_path.end() && std::any_of(known->second.begin(), known->second.end(), [&](const std::size_t at) {
                        return impl->assets[at].native_path == archive.path && impl->assets[at].offset == entry.offset;
                    })) continue;
            }
            Impl::StoredAsset stored{
                .record = AssetRecord{
                    .canonical_path = entry.canonical_path,
                    .original_path = entry.original_path,
                    .layer_id = layer.layer_id,
                    .origin = AssetOrigin::archive,
                    .size = entry.size,
                    .source_id = archive.source_id,
                },
                .native_path = archive.path,
                .offset = entry.offset,
            };
            impl->by_path[stored.record.canonical_path].push_back(impl->assets.size());
            impl->assets.push_back(std::move(stored));
        }
        return core::Result<void>::success();
    };
    for (const auto& step : search_steps(ordered_layers)) {
        auto indexed = step.archive ? index_archive(*step.layer, *step.archive) : index_loose(*step.layer);
        if (!indexed) return core::Result<Vfs>::failure(indexed.error());
    }
    if (merge_patches) impl->merge_patches();
    if (merge_patches && refuses_unfit()) {
        std::string problems;
        std::vector<PatchFeature> unfit;
        for (const auto& feature : impl->features) if (feature.state == PatchState::failed) {
            problems += "\n- \"" + feature.name + "\" of " + feature.layer_id + ": " + feature.problem;
            unfit.push_back(feature);
        }
        {
            auto& refused = refused_features();
            const std::lock_guard lock(refused.mutex);
            refused.features = std::move(unfit);
        }
        if (!problems.empty()) return core::Result<Vfs>::failure(error(diagnostic_codes::patch_unfit,
            "these submod features do not fit the installed mods; switch them off by name or update the submod:" + problems));
    }
    return core::Result<Vfs>::success(Vfs(std::move(impl)));
}

core::Result<std::vector<AssetRecord>> Vfs::candidates(const std::string_view logical_path) const {
    if (source_) {
        if (!content_reads_->allows_path(logical_path)) return core::Result<std::vector<AssetRecord>>::failure(error(
            diagnostic_codes::content_unagreed, "path is outside the agreed content closure: " + std::string(logical_path)));
        auto records = source_->candidates(logical_path);
        if (!records) return records;
        auto& rows = records.value();
        std::erase_if(rows, [&](const auto& record) { return !content_reads_->allows(record); });
        if (rows.empty()) return core::Result<std::vector<AssetRecord>>::failure(error(
            diagnostic_codes::content_unagreed, "path is outside the agreed content closure: " + std::string(logical_path)));
        return records;
    }
    auto canonical = canonicalize(logical_path);
    if (!canonical) return core::Result<std::vector<AssetRecord>>::failure(canonical.error());
    if (!impl_) return core::Result<std::vector<AssetRecord>>::failure(error(
        diagnostic_codes::mount_invalid, "VFS is not mounted", canonical.value()));
    const auto found = impl_->by_path.find(canonical.value());
    if (found == impl_->by_path.end()) {
        return core::Result<std::vector<AssetRecord>>::failure(error(
            diagnostic_codes::not_found, "asset is not present in the mounted view", canonical.value()));
    }
    std::vector<AssetRecord> result;
    result.reserve(found->second.size());
    for (const auto index : found->second) result.push_back(impl_->assets[index].record);
    return core::Result<std::vector<AssetRecord>>::success(std::move(result));
}

std::optional<ReadLocation> Vfs::read_location(const AssetRecord& candidate) const {
    // A native location would let a caller reopen changed bytes without verification. Presentation streaming keeps
    // using the unrestricted source; simulation consumers must use this view's checked byte-reading APIs.
    if (source_) return std::nullopt;
    if (!impl_) return std::nullopt;
    const auto found = impl_->by_path.find(candidate.canonical_path);
    if (found == impl_->by_path.end()) return std::nullopt;
    for (const auto index : found->second) {
        const auto& asset = impl_->assets[index];
        if (asset.record == candidate && !asset.merged) return ReadLocation{asset.native_path.generic_string(), asset.offset, asset.native_path};
    }
    return std::nullopt;
}

struct RangeReader::State {
    BinaryFile stream;
    std::string path; // the open file
    std::uint64_t base{0};
    std::uint64_t size{0};
};

RangeReader::RangeReader(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
RangeReader::RangeReader(RangeReader&&) noexcept = default;
RangeReader& RangeReader::operator=(RangeReader&&) noexcept = default;
RangeReader::~RangeReader() = default;

bool RangeReader::read(const std::uint64_t offset, const std::span<std::byte> out) {
    if (!state_ || offset > state_->size || out.size() > state_->size - offset) return false;
    return state_->stream.seek(state_->base + offset) && state_->stream.read_exact(out.data(), out.size());
}

std::optional<RangeReader> Vfs::open_range(const AssetRecord& candidate) const { return open_range(candidate, std::nullopt); }

std::optional<RangeReader> Vfs::open_range(const AssetRecord& candidate, std::optional<RangeReader> previous) const {
    const auto where = read_location(candidate); // the same restriction: a view with a content contract has no native bytes
    if (!where) return std::nullopt;
    std::unique_ptr<RangeReader::State> state;
    if (previous && previous->state_ && previous->state_->path == where->source) state = std::move(previous->state_);
    else {
        state = std::make_unique<RangeReader::State>();
        state->stream.open(std::filesystem::path(where->source).c_str());
        if (!state->stream) return std::nullopt;
        state->path = where->source;
    }
    state->base = where->offset;
    state->size = candidate.size;
    return RangeReader(std::move(state));
}

std::optional<SourceStamp> Vfs::source_stamp(const AssetRecord& candidate) const {
    if (source_ || !impl_) return std::nullopt;
    const auto found = impl_->by_path.find(candidate.canonical_path);
    if (found == impl_->by_path.end()) return std::nullopt;
    for (const auto index : found->second) {
        const auto& asset = impl_->assets[index];
        if (!(asset.record == candidate) || asset.merged) continue;
        std::optional<std::pair<std::uint64_t, std::int64_t>> container;
        {
            const std::lock_guard lock(impl_->stamps_mutex);
            const auto known = impl_->container_stamps.find(asset.native_path);
            if (known != impl_->container_stamps.end()) container = known->second;
            else {
                std::error_code error;
                const auto size = std::filesystem::file_size(asset.native_path, error);
                if (!error) {
                    const auto time = std::filesystem::last_write_time(asset.native_path, error);
                    if (!error) container = std::pair{static_cast<std::uint64_t>(size), static_cast<std::int64_t>(time.time_since_epoch().count())};
                }
                impl_->container_stamps.emplace(asset.native_path, container);
            }
        }
        if (!container) return std::nullopt;
        return SourceStamp{asset.native_path.generic_string(), container->first, container->second, asset.offset};
    }
    return std::nullopt;
}

std::optional<std::string> Vfs::view_identity() const {
    if (source_ || !impl_) return std::nullopt;
    const std::lock_guard identity_lock(impl_->identity_mutex);
    if (impl_->identity) return impl_->identity;
    core::Sha256Hasher hasher;
    const auto text = [&](const std::string_view value) {
        const std::uint64_t length = value.size();
        hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(&length), sizeof(length)));
        hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
    };
    const auto number = [&](const std::uint64_t value) {
        hasher.update(std::span(reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)));
    };
    text("eawr-vfs-view/v1");
    number(impl_->layer_ids.size());
    for (const auto& layer : impl_->layer_ids) text(layer);
    number(impl_->assets.size());
    std::set<std::filesystem::path> archives;
    for (const auto& asset : impl_->assets) {
        text(asset.record.canonical_path);
        text(asset.record.layer_id);
        text(asset.record.source_id);
        number(static_cast<std::uint64_t>(asset.record.origin));
        number(asset.record.size);
        number(asset.offset);
        if (asset.record.origin == AssetOrigin::archive) archives.insert(asset.native_path);
        if (asset.merged) {
            text("merged");
            text(*asset.merged);
        }
    }
    for (const auto& archive : archives) {
        text(archive.generic_string());
        std::optional<std::pair<std::uint64_t, std::int64_t>> container;
        {
            const std::lock_guard lock(impl_->stamps_mutex);
            const auto known = impl_->container_stamps.find(archive);
            if (known != impl_->container_stamps.end()) container = known->second;
            else {
                std::error_code error;
                const auto size = std::filesystem::file_size(archive, error);
                if (!error) {
                    const auto time = std::filesystem::last_write_time(archive, error);
                    if (!error) container = std::pair{static_cast<std::uint64_t>(size), static_cast<std::int64_t>(time.time_since_epoch().count())};
                }
                impl_->container_stamps.emplace(archive, container);
            }
        }
        number(container ? 1U : 0U);
        number(container ? container->first : 0U);
        number(container ? static_cast<std::uint64_t>(container->second) : 0U);
    }
    impl_->identity = hasher.hex_digest();
    return impl_->identity;
}

core::Result<AssetRecord> Vfs::stat(const std::string_view logical_path) const {
    auto found = candidates(logical_path);
    if (!found) return core::Result<AssetRecord>::failure(found.error());
    return core::Result<AssetRecord>::success(std::move(found.value().front()));
}

core::Result<std::vector<std::byte>> Vfs::open(const std::string_view logical_path) const {
    if (source_) {
        auto record = stat(logical_path);
        if (!record) return core::Result<std::vector<std::byte>>::failure(record.error());
        return open(record.value());
    }
    auto canonical = canonicalize(logical_path);
    if (!canonical) return core::Result<std::vector<std::byte>>::failure(canonical.error());
    if (!impl_) return core::Result<std::vector<std::byte>>::failure(error(
        diagnostic_codes::mount_invalid, "VFS is not mounted", canonical.value()));
    const auto found = impl_->by_path.find(canonical.value());
    if (found == impl_->by_path.end()) {
        return core::Result<std::vector<std::byte>>::failure(error(
            diagnostic_codes::not_found, "asset is not present in the mounted view", canonical.value()));
    }
    const auto& asset = impl_->assets[found->second.front()];
    return asset.read(asset.record.size);
}

core::Result<std::vector<std::byte>> Vfs::open_prefix(const std::string_view logical_path,
                                                     const std::uint64_t max_bytes) const {
    if (source_) {
        auto bytes = open(logical_path); // Verify the complete committed file before exposing even a prefix.
        if (bytes) bytes.value().resize(static_cast<std::size_t>(std::min<std::uint64_t>(bytes.value().size(), max_bytes)));
        return bytes;
    }
    auto canonical = canonicalize(logical_path);
    if (!canonical) return core::Result<std::vector<std::byte>>::failure(canonical.error());
    if (!impl_) return core::Result<std::vector<std::byte>>::failure(error(
        diagnostic_codes::mount_invalid, "VFS is not mounted", canonical.value()));
    const auto found = impl_->by_path.find(canonical.value());
    if (found == impl_->by_path.end()) {
        return core::Result<std::vector<std::byte>>::failure(error(
            diagnostic_codes::not_found, "asset is not present in the mounted view", canonical.value()));
    }
    const auto& asset = impl_->assets[found->second.front()];
    return asset.read(std::min(asset.record.size, max_bytes));
}

core::Result<std::vector<std::byte>> Vfs::open(const AssetRecord& candidate, const std::string_view archive_name) const {
    if (source_) {
        using Result = core::Result<std::vector<std::byte>>;
        if (!content_reads_->allows(candidate)) return Result::failure(error(diagnostic_codes::content_unagreed,
            "read outside the agreed content closure: " + candidate.canonical_path, candidate.canonical_path, candidate.layer_id));
        auto bytes = source_->open(candidate, archive_name);
        if (!bytes) return bytes;
        const core::ContentInputReceipt receipt{candidate.canonical_path, candidate.layer_id,
            core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size()))};
        auto accepted = content_reads_->remember(std::span(&receipt, 1));
        if (!accepted) return Result::failure(accepted.error());
        return bytes;
    }
    if (!impl_) return core::Result<std::vector<std::byte>>::failure(error(
        diagnostic_codes::mount_invalid, "VFS is not mounted", candidate.canonical_path));
    const auto found = impl_->by_path.find(candidate.canonical_path);
    if (found == impl_->by_path.end()) return core::Result<std::vector<std::byte>>::failure(error(
        diagnostic_codes::not_found, "candidate is not present in the mounted view", candidate.canonical_path));
    for (const auto index : found->second) {
        const auto& asset = impl_->assets[index];
        if (asset.record != candidate) continue;
        // A merged asset keeps the archive entry it came from; its size no longer names that entry.
        if (candidate.origin == AssetOrigin::archive && !archive_name.empty() && !asset.merged) {
            std::lock_guard lock(impl_->archive_names_mutex);
            auto names = impl_->archive_names.find(asset.native_path);
            if (names == impl_->archive_names.end()) {
                // The public record's original_path includes the mount prefix.
                // Re-read metadata without that prefix once per archive; retain
                // names by byte range so no asset bytes or whole file are cached.
                const auto raw = parse_meg(asset.native_path, candidate.source_id, "");
                if (!raw) return core::Result<std::vector<std::byte>>::failure(raw.error());
                std::map<std::pair<std::uint64_t, std::uint64_t>, std::set<std::string>> entries;
                for (const auto& entry : raw.value().entries)
                    entries[std::pair{entry.offset, entry.size}].insert(entry.canonical_path);
                names = impl_->archive_names.emplace(asset.native_path, std::move(entries)).first;
            }
            const auto name = names->second.find(std::pair{asset.offset, candidate.size});
            if (name == names->second.end() || !name->second.contains(std::string(archive_name))) continue;
        }
        return asset.read(asset.record.size);
    }
    return core::Result<std::vector<std::byte>>::failure(error(
        diagnostic_codes::not_found, "candidate is not present in the mounted view", candidate.canonical_path));
}

core::Result<void> Vfs::read_chunks(const AssetRecord& candidate, const std::span<std::byte> buffer,
    const std::function<void(std::span<const std::byte>)>& consume) const {
    if (source_) {
        if (buffer.empty() || !consume) return core::Result<void>::failure(error(
            diagnostic_codes::mount_invalid, "chunked read requires a buffer and consumer", candidate.canonical_path));
        auto bytes = open(candidate); // Do not deliver any unverified partial bytes to the simulation.
        if (!bytes) return core::Result<void>::failure(bytes.error());
        for (std::size_t offset = 0; offset < bytes.value().size();) {
            const auto count = std::min(buffer.size(), bytes.value().size() - offset);
            std::copy_n(bytes.value().data() + offset, count, buffer.data());
            consume(buffer.first(count)); offset += count;
        }
        return core::Result<void>::success();
    }
    if (!impl_ || buffer.empty() || !consume) return core::Result<void>::failure(error(
        diagnostic_codes::mount_invalid, "chunked read requires a mounted VFS, buffer and consumer", candidate.canonical_path));
    const auto found = impl_->by_path.find(candidate.canonical_path);
    if (found != impl_->by_path.end()) {
        for (const auto index : found->second) {
            const auto& asset = impl_->assets[index];
            if (asset.record != candidate) continue;
            if (candidate.size > max_asset_bytes) return core::Result<void>::failure(error(
                diagnostic_codes::archive_limit, "asset exceeds the bounded read limit", candidate.canonical_path, candidate.source_id));
            if (asset.merged) {
                for (std::size_t at = 0; at < asset.merged->size();) {
                    const auto count = std::min(buffer.size(), asset.merged->size() - at);
                    std::copy_n(reinterpret_cast<const std::byte*>(asset.merged->data()) + at, count, buffer.data());
                    consume(buffer.first(count));
                    at += count;
                }
                return core::Result<void>::success();
            }
            BinaryFile input(asset.native_path.c_str());
            if (!input) return core::Result<void>::failure(native_io_error(
                asset.native_path, "cannot read asset source", candidate.canonical_path, candidate.source_id));
            if (!input.seek(asset.offset)) return core::Result<void>::failure(error(
                diagnostic_codes::native_io, "cannot seek asset source", candidate.canonical_path, candidate.source_id));
            auto remaining = candidate.size;
            while (remaining != 0) {
                const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(remaining,
                    std::min<std::uint64_t>(buffer.size(), static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max()))));
                if (!input.read_exact(buffer.data(), count)) return core::Result<void>::failure(error(
                    diagnostic_codes::native_io, "short read from asset source", candidate.canonical_path, candidate.source_id));
                consume(buffer.first(count));
                remaining -= count;
            }
            return core::Result<void>::success();
        }
    }
    return core::Result<void>::failure(error(
        diagnostic_codes::not_found, "candidate is not present in the mounted view", candidate.canonical_path));
}

core::Result<std::vector<AssetRecord>> Vfs::enumerate_raw(
    const std::string_view prefix,
    const std::string_view extension
) const {
    if (source_) {
        auto records = source_->enumerate_raw(prefix, extension);
        if (records) std::erase_if(records.value(), [&](const auto& record) { return !content_reads_->allows(record); });
        return records;
    }
    if (!impl_) return core::Result<std::vector<AssetRecord>>::failure(error(
        diagnostic_codes::mount_invalid, "VFS is not mounted"));
    std::string canonical_prefix;
    if (!prefix.empty()) {
        auto normalized = canonicalize(prefix);
        if (!normalized) return core::Result<std::vector<AssetRecord>>::failure(normalized.error());
        canonical_prefix = std::move(normalized.value());
    }
    std::vector<AssetRecord> result;
    for (const auto& asset : impl_->assets) {
        if (has_prefix(asset.record.canonical_path, canonical_prefix) &&
            has_extension(asset.record.canonical_path, extension)) result.push_back(asset.record);
    }
    std::stable_sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        if (left.canonical_path != right.canonical_path) return left.canonical_path < right.canonical_path;
        if (left.layer_id != right.layer_id) return left.layer_id < right.layer_id;
        if (left.origin != right.origin) return left.origin < right.origin;
        return left.source_id < right.source_id;
    });
    return core::Result<std::vector<AssetRecord>>::success(std::move(result));
}

core::Result<std::vector<AssetRecord>> Vfs::enumerate(
    const std::string_view prefix,
    const std::string_view extension
) const {
    if (source_) {
        if (!content_reads_->is_sealed()) return source_->enumerate(prefix, extension);
        auto records = enumerate_raw(prefix, extension);
        if (!records) return records;
        std::vector<AssetRecord> winners;
        std::set<std::string> emitted;
        for (const auto& record : records.value()) if (emitted.insert(record.canonical_path).second) {
            // Keep the original source precedence among agreed candidates, including an explicitly agreed lower
            // presentation-override candidate. Raw enumeration's label sort must never choose the winner.
            auto agreed = candidates(record.canonical_path);
            if (!agreed) return core::Result<std::vector<AssetRecord>>::failure(agreed.error());
            winners.push_back(agreed.value().front());
        }
        return core::Result<std::vector<AssetRecord>>::success(std::move(winners));
    }
    auto raw = enumerate_raw(prefix, extension);
    if (!raw) return raw;
    std::string canonical_prefix;
    if (!prefix.empty()) {
        auto normalized = canonicalize(prefix);
        if (!normalized) return core::Result<std::vector<AssetRecord>>::failure(normalized.error());
        canonical_prefix = std::move(normalized.value());
    }
    std::vector<AssetRecord> result;
    std::set<std::string> emitted;
    for (const auto& asset : impl_->assets) {
        if (!has_prefix(asset.record.canonical_path, canonical_prefix) ||
            !has_extension(asset.record.canonical_path, extension)) continue;
        if (emitted.insert(asset.record.canonical_path).second) result.push_back(asset.record);
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.canonical_path < right.canonical_path;
    });
    return core::Result<std::vector<AssetRecord>>::success(std::move(result));
}

namespace {
// The loose file `logical_path` names in one layer, without a mount: the layer's logical prefix is stripped the way the
// mount adds it, components match case-insensitively, a symbolic link or a non-file is not found.
std::optional<std::filesystem::path> loose_layer_file(const MountSpec& layer, std::string_view logical_path) {
    if (!layer.loose_logical_prefix.empty()) {
        const std::string_view prefix = layer.loose_logical_prefix;
        if (logical_path.size() <= prefix.size() || !logical_path.starts_with(prefix) || logical_path[prefix.size()] != '/') {
            return std::nullopt;
        }
        logical_path.remove_prefix(prefix.size() + 1);
    }
    const std::u8string relative(reinterpret_cast<const char8_t*>(logical_path.data()), logical_path.size());
    auto found = find_case_insensitive(layer.data_root, std::filesystem::path(relative), layer.layer_id);
    if (!found) return std::nullopt;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(found.value(), ec) || ec) return std::nullopt;
    return std::move(found).value();
}
} // namespace

std::optional<std::uint64_t> loose_file_size(const MountSpec& layer, const std::string_view logical_path) {
    const auto file = loose_layer_file(layer, logical_path);
    if (!file) return std::nullopt;
    std::error_code ec;
    const auto size = std::filesystem::file_size(*file, ec);
    if (ec) return std::nullopt;
    return static_cast<std::uint64_t>(size);
}

std::optional<std::string> read_loose_text(const MountSpec& layer, const std::string_view logical_path, const std::size_t max_bytes) {
    const auto file = loose_layer_file(layer, logical_path);
    if (!file) return std::nullopt;
    std::ifstream in(*file, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text;
    std::array<char, 65536> block{};
    while (in && text.size() < max_bytes) {
        in.read(block.data(), static_cast<std::streamsize>(block.size()));
        text.append(block.data(), static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
    }
    if (text.size() > max_bytes) text.resize(max_bytes);
    return text;
}

std::uint64_t prefetch_loose_file(const MountSpec& layer, const std::string_view logical_path) {
    const auto file = loose_layer_file(layer, logical_path);
    if (!file) return 0;
    BinaryFile in(file->c_str());
    std::vector<char> block(std::size_t{1} << 20U);
    std::uint64_t total = 0;
    while (const auto got = in.read(block.data(), block.size())) total += got;
    return total;
}

} // namespace eawr::vfs
