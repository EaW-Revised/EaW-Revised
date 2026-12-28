// Read-only engine pass. No session, VM, battle or script execution is created.
#include "report.hpp"
#include "records.hpp"
#include "eawr/data/xml.hpp"
#include "game_data.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/mods/profile.hpp"
#include "eawr/mods/file_index.hpp"
#include "eawr/mods/chain.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/simulation_model.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/patches.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/core/load_profile_report.hpp"
#include "eawr/platform/load_notes.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/mods/fingerprint.hpp"
#include "eawr/scene/changed_effects.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "../../src/mods/thread_priority.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <algorithm>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#include <winioctl.h>
#include <shellapi.h>
#endif
namespace {
namespace fs = std::filesystem;
using eawr::core::json_quote;
using eawr::core::Severity;
// Working set of this process, for the memory samples of a load profile (zero off Windows).
struct MemorySample { std::uint64_t working_set{}, peak{}; };
MemorySample process_memory() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
        return {counters.WorkingSetSize, counters.PeakWorkingSetSize};
#endif
    return {};
}
// Clears the thread's recorder pointer on every exit path, including an exception out of the load.
struct RecorderGuard {
    ~RecorderGuard() { eawr::core::load_profile::active = nullptr; }
};
// The value of EAWR_LOAD_PROFILE, empty when unset or empty. Asks for the needed size first, so any length works.
fs::path profile_path_from_environment() {
#ifdef _WIN32
    std::size_t length{};
    if (_wgetenv_s(&length, nullptr, 0, L"EAWR_LOAD_PROFILE") != 0 || length <= 1) return {};
    std::vector<wchar_t> value(length);
    if (_wgetenv_s(&length, value.data(), value.size(), L"EAWR_LOAD_PROFILE") != 0 || length <= 1) return {};
    return fs::path(std::wstring(value.data()));
#else
    if (const char* env = std::getenv("EAWR_LOAD_PROFILE"); env && *env) return fs::path(env);
    return {};
#endif
}
// Whether the volume of `path` is a spinning disk or solid state; unknown if the path or the OS will not say.
eawr::units::DiskKind volume_disk_kind(const fs::path& path) {
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec);
    return ec ? eawr::units::DiskKind::unknown : eawr::units::volume_disk_kind(absolute.root_name().wstring());
}

void emit(const std::string& text) {
#ifdef _WIN32
    auto line = text + '\n';
    while (!line.empty()) {
        DWORD written{};
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line.data(), static_cast<DWORD>(line.size()), &written, nullptr) || !written) return;
        line.erase(0, written);
    }
#else
    std::cout << text << std::endl;
#endif
}
// Hashing the copies of the file index takes many minutes on a large chain, so it says how far it is: whole GB, or MB
// when there is less than one GB to read. Only these events carry this stage name.
struct ReadingProgress final : eawr::mods::FileIndexProgress {
    std::uint64_t told{};
    void bytes_read(const std::uint64_t done, const std::uint64_t total) override {
        const bool large = total >= 1'000'000'000;
        const std::uint64_t unit = large ? 1'000'000'000 : 1'000'000;
        if (done / unit <= told) return;
        told = done / unit;
        emit(std::string("{\"stage\":\"reading mod files (") + (large ? "GB" : "MB") + ")\",\"done\":"
            + std::to_string(told) + ",\"total\":" + std::to_string(total / unit) + '}');
    }
};
int run(std::vector<fs::path> args) {
    // What the service knows about the installation: a split install's base game and the Steam game a profile's patch is from.
    fs::path steam_root;
    for (std::size_t i = 0; i < args.size();) {
        const bool base = args[i] == "--base-root", steam = args[i] == "--steam-root";
        if (!base && !steam) { ++i; continue; }
        if (i + 1 >= args.size()) return 2;
        if (base) eawr::mods::set_split_base(args[i + 1]); else steam_root = args[i + 1];
        args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
    }
    if (!args.empty() && args.front() == "--records") {
        args.erase(args.begin());
        return eawr::loadcheck::records(args, steam_root);
    }
    bool notes_requested = false, notes_json = false;
    std::erase_if(args, [&](const fs::path& arg) {
        if (arg == "--notes") { notes_requested = true; return true; }
        if (arg == "--json") { notes_json = true; return true; }
        return false;
    });
    if (notes_json && !notes_requested) return 2;
    // Opt-in measurement (--load-profile <out.json> or EAWR_LOAD_PROFILE): a recording of the load plus a type cap that
    // lets a run be repeated at growing sizes. Neither changes what is loaded when absent.
    fs::path profile_out;
    std::size_t type_limit = 0;
    bool type_limit_given = false;
    for (std::size_t i = 0; i < args.size();) {
        const bool out_flag = args[i] == "--load-profile", limit_flag = args[i] == "--load-profile-type-limit";
        if (!out_flag && !limit_flag) { ++i; continue; }
        if (i + 1 >= args.size()) return 2;
        if (out_flag) profile_out = args[i + 1];
        else {
            const auto text = args[i + 1].string();
            std::size_t used = 0;
            try { type_limit = std::stoull(text, &used); } catch (...) { return 2; }
            if (used != text.size() || type_limit == 0) return 2;
            type_limit_given = true;
        }
        args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
    }
    if (profile_out.empty()) profile_out = profile_path_from_environment();
    if (type_limit_given && profile_out.empty()) {
        // A capped load must never be mistaken for a full one: the cap only exists inside a measurement run.
        std::cerr << "--load-profile-type-limit needs --load-profile <out.json> or EAWR_LOAD_PROFILE" << '\n';
        return 2;
    }
    eawr::core::load_profile::Recording recording;
    const RecorderGuard recorder_guard;
    if (!profile_out.empty()) eawr::core::load_profile::active = &recording;
    std::size_t types_available = 0;
    std::string memory_samples, model_cache;
    // The process memory when a stage begins (so, at the end of the one before) and at the end of the run.
    const auto sample_memory = [&](const std::string& stage_name) {
        if (profile_out.empty()) return;
        const auto memory = process_memory();
        memory_samples += std::string(memory_samples.empty() ? "" : ",") + "{\"before\":" + json_quote(stage_name)
            + ",\"working_set\":" + std::to_string(memory.working_set) + ",\"peak_working_set\":"
            + std::to_string(memory.peak) + '}';
    };
    // profile, user data, report, game root, optional key/index, optional Revised folder for the index
    if (args.size() != 4 && args.size() != 6 && args.size() != 7) return 2;
    const auto user = fs::weakly_canonical(args[1]);
    const auto destination = fs::weakly_canonical(args[2]);
    const auto relative = destination.lexically_relative(user);
    if (relative.empty() || *relative.begin() == ".." || fs::is_symlink(fs::symlink_status(args[2]))) return 2;
    if (args.size() >= 6) {
        const auto index_relative = fs::weakly_canonical(args[5]).lexically_relative(user);
        if (index_relative.empty() || *index_relative.begin() == ".." || fs::is_symlink(fs::symlink_status(args[5]))) return 2;
    }
    auto profile = eawr::mods::load_profile(args[0]);
    if (!profile.profile) return 2;
    eawr::loadcheck::Groups diagnostics;
    eawr::core::LoadNoteCollector notes;
    std::string stage = "requirements", code;
    bool ok = true;
    std::string requirements = "[{\"kind\":\"foc\",\"key\":\"foc\",\"satisfied\":";
    const auto game_folders = eawr::mods::game_folders(args[3]);
    requirements += fs::is_directory(game_folders.expansion / "Data") ? "true}" : "false}";
    eawr::mods::DiscoveryInput discovery;
    for (const auto& layer : profile.profile->layers) discovery.manual_folders.push_back(eawr::mods::steam::path_from_utf8(layer.root));
    auto records = eawr::mods::discover(discovery);   // discover() already reads the modinfo files
    for (auto& record : records.records)
        for (const auto& layer : profile.profile->layers)
            if (record.root == layer.root) {
                const auto* variant = record.metadata.string_member("variant_file");
                const auto marker = layer.key.find("#variant:");
                if ((!variant && marker == std::string::npos)
                    || (variant && marker != std::string::npos && layer.key.substr(marker + 9) == *variant)) record.key = layer.key;
            }
    for (const auto& layer : profile.profile->layers) {
        const auto chain = eawr::mods::resolve_chain(layer.key, records.records, {});
        for (const auto& edge : chain.edges) {
                // A launch-script MODPATH only hints at a parent (often the mod's own folder name) and needs player
                // confirmation: it is never a requirement. The shipped known chains reach the service per request,
                // not this helper, so modinfo/player edges stay the only hard requirements here.
                if (edge.why == "launch-script") continue;
                const auto& parent = edge.parent;
                const bool present = std::any_of(profile.profile->layers.begin(), profile.profile->layers.end(),
                    [&](const auto& candidate) { return candidate.key == parent; });
                requirements += ",{\"kind\":\"parent\",\"key\":" + json_quote(parent) + ",\"satisfied\":" + (present ? "true}" : "false}");
                if (!present) { ok = false; eawr::loadcheck::add(diagnostics, "EAWR-MODS-0003", "Needs parent " + parent, Severity::error); }
        }
    }
    const auto progress = [&](std::string next, unsigned done) {
        sample_memory(next);
        stage = std::move(next);
        emit("{\"stage\":" + json_quote(stage) + ",\"done\":" + std::to_string(done) + ",\"total\":5}");
    };
    const auto failure = [&](const eawr::core::Diagnostic& d) {
        eawr::loadcheck::add(diagnostics, d); ok = false;
    };
    // The file index is written last: the copies it defers are read on a low-priority thread beside the steps that
    // follow. Conflict inspection is optional: it cannot invalidate playable content.
    std::optional<eawr::mods::FileIndex> index;
    std::future<bool> remaining; // of `index`; its destructor waits, also on an exception out of the pass
    const auto index_warning = [&](std::string message) {
        std::error_code ec;
        fs::remove(args[5], ec);
        eawr::loadcheck::add(diagnostics, "EAWR-MODS-SVC-0013", std::move(message), Severity::warning);
    };
    const auto write_index = [&] {
        if (!remaining.valid()) return;
        try {
            if (!remaining.get()) { index_warning("File index unavailable: a copy could not be read"); return; }
            std::ofstream cache(args[5], std::ios::binary | std::ios::trunc);
            const bool written = eawr::mods::write_file_index(cache, *index);
            cache.close(); // Include delayed flush/close failures before publishing.
            if (!written || !cache) index_warning("Could not write the file index cache");
        } catch (const std::exception& error) {
            index_warning("File index unavailable: " + std::string(error.what()));
        }
    };
    const auto pass = [&] {
        progress("mount", 0);
        std::vector<eawr::vfs::LayerRoot> roots;
        for (const auto& layer : profile.profile->layers) {
            roots.emplace_back(layer.key, eawr::vfs::mod_data_root(eawr::mods::steam::path_from_utf8(layer.root)));
        }
        roots.emplace_back("expansion", game_folders.expansion / "Data");
        roots.emplace_back("base", game_folders.base / "Data");
        if (const auto files = eawr::loadcheck::use_game_data(profile.profile->launch.game_data, eawr::mods::steam::path_to_utf8(steam_root)); !files) { failure(files.error()); return; }
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) { failure(chain.error()); return; }
        std::vector<eawr::vfs::MountSpec> mounts;
        for (const auto& manifest : chain.value()) mounts.push_back(manifest.mount);
        eawr::vfs::check_patched_scripts(eawr::script::compile_problem);
        auto filesystem = eawr::vfs::Vfs::mount(mounts);
        if (!filesystem) { failure(filesystem.error()); return; }
        // The game does not start with a submod feature that does not fit, so the check is not clean either.
        for (const auto& feature : filesystem.value().patch_features()) {
            if (feature.state != eawr::vfs::PatchState::failed) continue;
            ok = false;
            eawr::loadcheck::add(diagnostics, std::string(eawr::vfs::diagnostic_codes::patch_unfit),
                "\"" + feature.name + "\" of " + feature.layer_id + " does not fit: " + feature.problem, Severity::error);
        }
        // Text lists and icons only change what a player sees: what is wrong with one is left out, never fatal.
        for (const auto& note : eawr::assets::loose_icons(filesystem.value())->notes)
            eawr::loadcheck::add(diagnostics, std::string(eawr::assets::diagnostic_codes::loose_icon), note, Severity::warning);
        if (const auto lists = filesystem.value().enumerate(eawr::data::ui::text_list_folder, ".txt"); lists && !lists.value().empty())
            if (const auto texts = eawr::data::ui::load_language_text_database(filesystem.value(), "english"))
                for (const auto& d : texts.value().diagnostics)
                    if (d.code == eawr::data::ui::diagnostic_codes::text_list_line)
                        eawr::loadcheck::add(diagnostics, d.code, d.logical_path.value_or("") + ": " + d.message, d.severity);
        if (args.size() >= 6) {
            progress("files", 0);
            try {
                // The index shows the chain the game mounts, so with the Revised layer it needs a mount of its own.
                auto shown = chain.value();
                std::optional<eawr::vfs::Vfs> revised, revised_merged;
                const auto patches = filesystem.value().patch_features();
                if (args.size() == 7) {
                    auto with_revised = roots;
                    if (eawr::vfs::insert_revised_layer(with_revised, true, {}, args[6])) {
                        auto resolved = eawr::vfs::resolve_manifest_chain(with_revised);
                        if (!resolved) throw std::runtime_error(resolved.error().message);
                        shown = std::move(resolved.value());
                        std::vector<eawr::vfs::MountSpec> specs;
                        for (const auto& manifest : shown) specs.push_back(manifest.mount);
                        auto mounted = eawr::vfs::Vfs::mount(specs, false); // the conflict views show the files themselves
                        if (!mounted) throw std::runtime_error(mounted.error().message);
                        revised = std::move(mounted.value());
                        // Only a file the Revised layer has too is patched differently with it.
                        const auto in_revised = [&](const std::string& path) {
                            const auto copies = revised->candidates(path);
                            return copies && std::any_of(copies.value().begin(), copies.value().end(),
                                [](const auto& copy) { return copy.layer_id == eawr::vfs::revised_layer_id; });
                        };
                        if (std::any_of(patches.begin(), patches.end(), [&](const auto& feature) {
                                return std::any_of(feature.files.begin(), feature.files.end(), in_revised); })) {
                            auto merged = eawr::vfs::Vfs::mount(specs);
                            if (!merged) throw std::runtime_error(merged.error().message);
                            revised_merged = std::move(merged.value());
                        }
                    }
                }
                if (!revised && !patches.empty()) {
                    auto mounted = eawr::vfs::Vfs::mount(mounts, false);
                    if (!mounted) throw std::runtime_error(mounted.error().message);
                    revised = std::move(mounted.value());
                }
                std::vector<std::string> layers;
                for (const auto& manifest : shown) layers.push_back(manifest.mount.layer_id);
                ReadingProgress reading;
                auto built = eawr::mods::build_file_index(revised ? *revised : filesystem.value(), layers,
                    eawr::mods::steam::path_to_utf8(args[4]), shown, &reading, true,
                    revised_merged ? revised_merged->patch_features() : patches);
                if (!built) index_warning("File index unavailable: " + built.error().message);
                else {
                    index = std::move(built.value());
                    remaining = std::async(std::launch::async, [&index] {
                        eawr::mods::set_hash_thread_background(true, false); // CPU below normal, normal I/O
                        return eawr::mods::hash_remaining_copies(*index);
                    });
                }
            } catch (const std::exception& error) {
                index_warning("File index unavailable: " + std::string(error.what()));
            }
        }
        progress("catalog", 1);
        auto catalog = eawr::data::load_catalog(filesystem.value(), profile.profile->layers.empty()
            ? eawr::data::Profile::foc : eawr::data::Profile::remake);
        if (!catalog) { failure(catalog.error()); return; }
        std::vector<std::string> mod_ids;
        for (const auto& layer : profile.profile->layers) mod_ids.push_back(layer.key);
        const std::vector<std::string> stock_ids{"expansion", "base"};
        auto layer_ids = mod_ids; // the owners a report row can name
        layer_ids.insert(layer_ids.end(), stock_ids.begin(), stock_ids.end());
        eawr::core::bind_load_note_layers(catalog.value().notes, mod_ids, stock_ids);
        for (auto& note : catalog.value().notes) notes.append(std::move(note));
        for (const auto& d : catalog.value().diagnostics) eawr::loadcheck::add(diagnostics, d, layer_ids);
        if (catalog.value().health.failed()) { ok = false; return; }
        {
            // Per-mod shader activation report: every visible model layer whose shader nothing draws (no adapter, alias,
            // planet/environment/built-in route). The header-only scan reads no geometry; the native translation is off in
            // this pass, so a name only that route could admit is listed too.
            const auto audit = eawr::scene::audit_model_shaders(filesystem.value(), nullptr, true);
            auto shader_notes = eawr::scene::shader_audit_notes(audit);
            // A rewritten effect the standard shader draws: a line in this report only, never a message in the game.
            for (auto& note : eawr::scene::changed_effect_notes(eawr::scene::changed_effects(filesystem.value(), audit, stock_ids)))
                shader_notes.push_back(std::move(note));
            // A sky effect on an ordinary object: that part of the object is not drawn.
            if (!audit.sky_uses.empty())
                for (auto& note : eawr::scene::sky_effect_notes(audit, eawr::scene::object_model_types(catalog.value().catalog.definitions())))
                    shader_notes.push_back(std::move(note));
            eawr::core::bind_load_note_layers(shader_notes, mod_ids, stock_ids);
            for (auto& note : shader_notes) notes.append(std::move(note));
            std::cerr << "shader audit: " << audit.models_scanned << " models, " << audit.visible_meshes
                      << " visible mesh layers, " << audit.unhandled.size() << " unhandled shader names, "
                      << audit.models_unreadable << " unreadable models" << '\n';
        }
        progress("types", 2);
        // The load check reads each model once and keeps only the simulation projection: no VfsAssetCache pins.
        eawr::units::SimulationModelStore models(filesystem.value());
        eawr::units::LoadInput input;
        input.catalog = &catalog.value().catalog; input.filesystem = &filesystem.value();
        input.model = models.model_lookup(); input.digest = models.digest_lookup();
        {
            eawr::core::load_profile::Scope select_scope(eawr::core::load_profile::Phase::type_select);
            for (const auto& d : catalog.value().catalog.definitions())
                if (d.namespace_winner && d.category == eawr::data::Category::game_object) input.types.push_back(d.id);
            types_available = input.types.size();
            // Catalog order is the registry order: the first N entries are the same on every run.
            if (type_limit && input.types.size() > type_limit) input.types.resize(type_limit);
            if (type_limit)
                eawr::loadcheck::add(diagnostics, "EAWR-MODS-LC-0001", eawr::core::load_profile::partial_load_message(input.types.size(), types_available, type_limit),
                    Severity::warning);
        }
        // An empty catalog must never fall back to the pinned test fleet.
        if (input.types.empty()) { ok = false; eawr::loadcheck::add(diagnostics, "EAWR-MODS-SVC-0011", "Catalog has no game object types", Severity::error); return; }
        {
            // Decode the planned models on worker threads ahead of the loader, which still takes them in its own order.
            eawr::units::PrefetchOptions prefetch;
            // Models come from the game install and from every mod layer: the slowest volume sets the reader depth.
            std::vector<eawr::units::DiskKind> kinds{volume_disk_kind(args[3])};
            for (const auto& layer : profile.profile->layers)
                kinds.push_back(volume_disk_kind(eawr::mods::steam::path_from_utf8(layer.root)));
            prefetch.disk = eawr::units::slowest_disk(kinds);
            models.prefetch(eawr::units::planned_model_paths(input), prefetch);
        }
        auto tables = eawr::units::load_unit_tables(input);
        if (!profile_out.empty()) {
            const auto stats = models.stats();
            model_cache = "{\"calls\":" + std::to_string(stats.requests) + ",\"unique_loads\":" + std::to_string(stats.decoded)
                + ",\"entries\":" + std::to_string(stats.retained) + ",\"read_bytes\":" + std::to_string(stats.read_bytes)
                + ",\"hashed_bytes\":" + std::to_string(stats.hashed_bytes) + ",\"live_full_models\":"
                + std::to_string(stats.live_full) + ",\"peak_full_models\":" + std::to_string(stats.peak_full)
                + ",\"prefetch_planned\":" + std::to_string(stats.prefetch_planned) + ",\"served_ready\":"
                + std::to_string(stats.served_ready) + ",\"served_waited\":" + std::to_string(stats.served_waited)
                + ",\"served_claimed\":" + std::to_string(stats.served_claimed) + ",\"wait_us\":" + std::to_string(stats.wait_us)
                + ",\"readers_peak\":" + std::to_string(stats.readers_peak) + ",\"readers_limit_final\":"
                + std::to_string(stats.readers_limit_final) + ",\"window_bytes\":" + std::to_string(stats.window_bytes)
                + ",\"disk\":" + (stats.disk == 2 ? "\"spinning\"" : stats.disk == 1 ? "\"solid_state\"" : "\"unknown\"") + '}';
        }
        if (!tables) { failure(tables.error()); return; }
        for (const auto& row : tables.value().unresolved) {
            eawr::core::Diagnostic missing;
            missing.code = "EAWR-UNITS-0001";
            missing.severity = Severity::warning;
            missing.message = row.owner + ": " + row.field + ": " + row.reason;
            // The row names its owner; the owner's definition gives the file. An owner that is no object has none.
            if (const auto* definition = catalog.value().catalog.find(row.owner)) {
                missing.logical_path = definition->root.source.logical_path;
                missing.source_id = definition->root.source.source_id;
                missing.line = definition->root.source.line;
            }
            eawr::loadcheck::add(diagnostics, missing, layer_ids);
        }
        progress("units", 3);
        std::vector<eawr::core::Diagnostic> skipped;
        const auto content = eawr::skirmish::session_content(tables.value(), {}, {}, eawr::units::ContentErrors::skip_object, &skipped);
        for (const auto& d : skipped) eawr::loadcheck::add(diagnostics, d);
        if (!content) { failure(content.error()); return; }
        for (const auto& note : content.value().load_notes) notes.append(note);
        if (!skipped.empty())
            eawr::loadcheck::add(diagnostics, "EAWR-UNITS-0007", eawr::skirmish::content_load_summary(skipped), Severity::info);
        progress("identity", 4);
        auto data = eawr::skirmish::read_data_identity(filesystem.value());
        if (!data) { failure(data.error()); return; }
        // A script file the identity read left out is reported, never fatal (owner rule 2026-12-08).
        eawr::core::bind_load_note_layers(data.value().notes, mod_ids, stock_ids);
        for (auto& note : data.value().notes) notes.append(std::move(note));
        eawr::skirmish::StartInputs identity;
        identity.tables = &tables.value();
        identity.script_manifest_digest = data.value().script_manifest_digest;
        identity.ai_data_digest = data.value().ai_data_digest;
        const auto skipped_ids = eawr::skirmish::skipped_type_ids(skipped);
        code = eawr::loadcheck::content_code(eawr::skirmish::match_identity(identity, skipped_ids));
        write_index();
        progress("complete", 5);
    };
    pass();
    write_index(); // a pass that stopped early still leaves the conflict views their index
    sample_memory("end");
    eawr::core::load_profile::active = nullptr;
    if (!profile_out.empty()) {
        std::ofstream profile_file(profile_out, std::ios::binary | std::ios::trunc);
        eawr::core::load_profile::write_report(profile_file, recording, 50,
            "\"types_available\":" + std::to_string(types_available) + ",\"type_limit\":" + std::to_string(type_limit)
            + ",\"stage\":" + json_quote(stage) + ",\"memory\":[" + memory_samples + "],\"model_cache\":"
            + (model_cache.empty() ? std::string("null") : model_cache));
        if (!profile_file) return 3;
    }
    const auto snapshot = notes.snapshot();
    eawr::core::LoadNoteHeader header;
    header.profile_id = profile.profile->id;
    header.chain_fingerprint = args.size() >= 6 ? eawr::mods::steam::path_to_utf8(args[4])
        : eawr::mods::loadcheck_chain_fingerprint(*profile.profile, args[3], eawr::core::build_identity());
    header = eawr::platform::stamp_load_note_header(std::move(header));
    const auto saved_notes = eawr::platform::write_load_notes(user, header, snapshot);
    if (saved_notes.failure)
        eawr::loadcheck::add(diagnostics, "EAWR-LOAD-0002", saved_notes.failure->message, Severity::warning);
    // A per-session copy that could not be written (or a file a publish left behind) is a warning too.
    for (const auto& leftover : saved_notes.leftovers)
        eawr::loadcheck::add(diagnostics, "EAWR-LOAD-0002", leftover.message, Severity::warning);
    for (const auto& note : snapshot)
        std::cerr << eawr::core::format_diagnostic(eawr::core::load_note_diagnostic(note)) << '\n';
    const auto report = "{\"scope\":\"space-skirmish\",\"stage\":" + json_quote(stage) + ",\"ok\":" + (ok ? "true" : "false")
        + ",\"content_code\":" + json_quote(code) + ",\"requirements\":" + requirements + "]"
        + ",\"error_count\":" + std::to_string(eawr::loadcheck::count(diagnostics, Severity::error))
        + ",\"warning_count\":" + std::to_string(eawr::loadcheck::count(diagnostics, Severity::warning))
        + ",\"diagnostics\":" + eawr::loadcheck::groups_json(diagnostics) + '}';
    std::ofstream file(args[2], std::ios::binary | std::ios::trunc);
    file << report;
    if (!file) return 3;
    emit("{\"report\":" + report + '}');
    if (notes_requested) {
        auto listing = notes_json ? eawr::core::load_notes_json(snapshot, header) : eawr::core::load_notes_text(snapshot);
        if (!listing.empty() && listing.back() == '\n') listing.pop_back();
        emit(listing);
    }
    return 0; // Reported loader failures are successful transport, ok=false.
}
}
#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count{}; auto argv = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<fs::path> args;
    for (int i = 1; argv && i < count; ++i) args.emplace_back(argv[i]);
    if (argv) LocalFree(argv);
    try { return run(args); } catch (...) { return 3; }
}
#else
int main(int argc, char** argv) {
    std::vector<fs::path> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    try { return run(args); } catch (...) { return 3; }
}
#endif
