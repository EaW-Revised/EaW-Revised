#include "eawr/script/authoritative/manifest_pins.hpp"

#include "eawr/vfs/vfs.hpp"

#include <utility>

namespace eawr::script::authoritative {

std::vector<std::string> scoring_script_directories() {
    return {"data/scripts/library/", "data/scripts/miscellaneous/"};
}

namespace {

// One pass over the mounted `.lua` files of `directories`; `take` receives each canonical path with its script.
template <class Take>
core::Result<void> visit_script_directories(const vfs::Vfs& files, const std::span<const std::string> directories, Take&& take) {
    using Void = core::Result<void>;
    for (const std::string& directory : directories) {
        auto assets = files.enumerate(directory, ".lua");
        if (!assets) return Void::failure(assets.error());
        for (const auto& asset : assets.value()) {
            auto script = read_script(files, asset.canonical_path);
            if (!script) {
                // A pinned file must be readable: skipping one could make two peers' manifests differ.
                auto diagnostic = script.error();
                diagnostic.message = "script " + asset.canonical_path + " cannot be read: " + diagnostic.message;
                return Void::failure(std::move(diagnostic));
            }
            if (auto taken = take(asset.canonical_path, std::move(script).value()); !taken) return taken;
        }
    }
    return Void::success();
}

} // namespace

core::Result<void> pin_script_directories(
    const vfs::Vfs& files, const std::span<const std::string> directories, ModuleManifest& manifest) {
    return visit_script_directories(files, directories,
        [&](const std::string& path, ScriptText script) { return manifest.add(path, std::move(script)); });
}

core::Result<ScriptModules> read_script_directories(
    const vfs::Vfs& files, const std::span<const std::string> directories) {
    using Modules = core::Result<ScriptModules>;
    ScriptModules modules;
    auto read = visit_script_directories(files, directories, [&](const std::string& path, ScriptText script) {
        modules.try_emplace(path, std::move(script));
        return core::Result<void>::success();
    });
    if (!read) return Modules::failure(read.error());
    return Modules::success(std::move(modules));
}

} // namespace eawr::script::authoritative
