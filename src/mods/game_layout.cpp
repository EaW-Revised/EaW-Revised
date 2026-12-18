#include "eawr/mods/game_layout.hpp"

#include <algorithm>
#include <system_error>
#include <utility>

namespace eawr::mods {
namespace {

namespace fs = std::filesystem;
using steam::find_child_ci;
using steam::lower_ascii;
using steam::path_to_utf8;

// The folder names the disc installer gives the two games.
constexpr std::string_view disc_base_folder = "Star Wars Empire at War";
constexpr std::string_view disc_expansion_folder = "Star Wars Empire at War Forces of Corruption";

std::optional<fs::path> folder(const fs::path& parent, const std::string_view name) {
    auto found = find_child_ci(parent, name);
    std::error_code error;
    if (!found || !fs::is_directory(*found, error)) return std::nullopt;
    return found;
}

std::optional<fs::path> file(const fs::path& parent, const std::string_view name) {
    auto found = find_child_ci(parent, name);
    std::error_code error;
    if (!found || !fs::is_regular_file(*found, error)) return std::nullopt;
    return found;
}

bool named(const fs::path& path, const std::string_view name) {
    return lower_ascii(path_to_utf8(path.filename())) == lower_ascii(name);
}

struct Expansion {
    fs::path path;
    std::optional<fs::path> executable;
    bool steam{false};
};

// Steam's folder is known by its name, because its base game folder holds a StarWarsG.exe too. Its swfoc.exe is only a
// crash reporter; the 2007 game is a swfoc.exe without a StarWarsG.exe beside it.
std::optional<Expansion> expansion_at(const fs::path& path) {
    auto steam_program = file(path, "StarWarsG.exe");
    if (named(path, "corruption")) return Expansion{path, std::move(steam_program), true};
    if (auto executable = file(path, "swfoc.exe"); executable && !steam_program) return Expansion{path, std::move(executable), false};
    return std::nullopt;
}

std::optional<Expansion> expansion_in(const fs::path& root) {
    std::optional<Expansion> incomplete;
    for (const std::string_view name : {"corruption", "EAWX"}) {
        const auto child = folder(root, name);
        if (!child) continue;
        auto found = expansion_at(*child);
        if (found && found->executable) return found;
        if (found && !incomplete) incomplete = std::move(found);
    }
    // A renamed folder. Sorted, so the same disk always gives the same answer.
    std::vector<fs::path> children;
    std::error_code error;
    for (fs::directory_iterator iterator(root, fs::directory_options::skip_permission_denied, error), end;
         !error && iterator != end; iterator.increment(error)) {
        std::error_code type_error;
        if (iterator->is_directory(type_error)) children.push_back(iterator->path());
    }
    std::sort(children.begin(), children.end());
    for (const fs::path& child : children) {
        auto found = expansion_at(child);
        if (found && found->executable) return found;
    }
    return incomplete;
}

// `path` is the base game's GameData folder or holds it.
std::optional<fs::path> base_at(const fs::path& path) {
    std::error_code error;
    if (named(path, "GameData") && fs::is_directory(path, error)) return path;
    return folder(path, "GameData");
}

bool has_gog_record(const fs::path& root) {
    std::error_code error;
    for (fs::directory_iterator iterator(root, fs::directory_options::skip_permission_denied, error), end;
         !error && iterator != end; iterator.increment(error)) {
        const std::string name = lower_ascii(path_to_utf8(iterator->path().filename()));
        if (name.starts_with("goggame-") && name.ends_with(".info")) return true;
    }
    return false;
}

fs::path real_path(const fs::path& path) {
    std::error_code error;
    fs::path real = fs::weakly_canonical(path, error);
    return error ? path.lexically_normal() : real;
}

LayoutResult failure(const LayoutProblem problem, fs::path at) { return {std::nullopt, problem, std::move(at)}; }

fs::path& split_base() {
    static fs::path base;
    return base;
}

} // namespace

std::string_view edition_name(const GameEdition edition) {
    switch (edition) {
    case GameEdition::steam: return "Steam";
    case GameEdition::gog: return "GOG";
    case GameEdition::disc: return "disc (2007)";
    }
    return "unknown";
}

LayoutResult resolve_game_layout(const LayoutRequest& request) {
    fs::path selected = request.selected;
    while (selected.has_relative_path() && !selected.has_filename()) selected = selected.parent_path();
    std::error_code error;
    if (selected.empty() || !fs::is_directory(selected, error)) return failure(LayoutProblem::not_a_folder, selected);
    selected = real_path(selected);
    if (named(selected, "GameData") && selected.has_parent_path()) selected = selected.parent_path();

    auto expansion = expansion_at(selected);
    if (!expansion) expansion = expansion_in(selected);
    // The disc's base game folder was picked: its expansion is the neighbour the same installer made.
    if (!expansion && base_at(selected)) {
        if (const auto neighbour = folder(selected.parent_path(), disc_expansion_folder)) expansion = expansion_at(*neighbour);
    }
    if (!expansion) return failure(LayoutProblem::no_expansion, selected);

    const fs::path parent = expansion->path.parent_path();
    std::optional<fs::path> base;
    if (request.base) {
        base = base_at(*request.base);
        if (!base) return failure(LayoutProblem::no_base, *request.base);
    } else {
        base = folder(parent, "GameData");
        if (!base && !expansion->steam) {
            if (const auto neighbour = folder(parent, disc_base_folder)) base = base_at(*neighbour);
            for (const fs::path& candidate : request.base_candidates) {
                if (base) break;
                base = base_at(candidate);
            }
        }
        if (!base) return failure(LayoutProblem::no_base, expansion->steam ? parent : expansion->path);
    }

    const auto base_data = folder(*base, "Data");
    if (!base_data) return failure(LayoutProblem::no_data, *base);
    const auto expansion_data = folder(expansion->path, "Data");
    if (!expansion_data) return failure(LayoutProblem::no_data, expansion->path);
    if (!expansion->executable) return failure(LayoutProblem::no_executable, expansion->path);

    GameLayout layout;
    layout.expansion = expansion->path;
    layout.base = real_path(*base);
    layout.split = !steam::same_location(layout.base.parent_path(), parent);
    layout.root = layout.split ? layout.expansion : parent;
    layout.expansion_data = *expansion_data;
    layout.base_data = layout.base / base_data->filename();
    layout.executable = *expansion->executable;
    layout.mods = find_child_ci(layout.expansion, "Mods").value_or(layout.expansion / "Mods");
    layout.edition = expansion->steam ? GameEdition::steam
        : has_gog_record(parent)      ? GameEdition::gog
                                      : GameEdition::disc;
    return {std::move(layout), LayoutProblem::none, {}};
}

void set_split_base(fs::path base) { split_base() = std::move(base); }

GameFolders game_folders(const fs::path& game_root) {
    GameFolders folders{game_root / "corruption", game_root / "GameData"};
    std::error_code error;
    if (game_root.empty() || fs::is_directory(folders.expansion / "Data", error)) return folders;
    LayoutRequest request;
    request.selected = game_root;
    if (!split_base().empty()) request.base = split_base();
    if (auto found = resolve_game_layout(request); found.layout) {
        folders.expansion = std::move(found.layout->expansion);
        folders.base = std::move(found.layout->base);
    } else if (auto expansion = expansion_at(game_root); expansion && expansion->executable) {
        folders.expansion = std::move(expansion->path); // a split install whose base game is not known (yet)
    }
    return folders;
}

} // namespace eawr::mods
