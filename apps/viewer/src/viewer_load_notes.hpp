#pragma once

#include "eawr/platform/load_note_writer.hpp"
#include "eawr/core/abandoned_work.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/mods/fingerprint.hpp"
#include "eawr/mods/profile.hpp"
#include "eawr/vfs/vfs.hpp"
#include "viewer_path.hpp"
#include "viewer_profile_arguments.hpp"
#include "viewer_log_path.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {
struct ViewerLoadNoteContext {
    mods::Profile profile;
    core::LoadNoteHeader header;
    core::LoadNoteCollector collected;
    std::vector<std::string> layers;
};
// Null until the context below is built and again after shutdown_viewer_load_notes().
inline std::unique_ptr<platform::LoadNoteWriter>& viewer_load_note_writer() {
    static std::unique_ptr<platform::LoadNoteWriter> writer;
    return writer;
}
inline ViewerLoadNoteContext& viewer_load_note_context() {
    static auto context = [] {
        ViewerLoadNoteContext result;
        const auto& selected = viewer_profile_options().profile;
        if (selected) { result.profile = *selected; result.header.profile_id = selected->id; }
        std::filesystem::path game;
        const auto args = viewer_profile_arguments();
        for (int64_t i = 0; i + 1 < args.size(); ++i) {
            const auto flag = args[i];
            if (flag == "--eawr-game-root") game = ViewerPath{std::string(args[i + 1].utf8().get_data())}.native();
            // Split as the mount splits it, so a note's chain position names the mod mounted there.
            if (!selected && flag == "--eawr-mod-root")
                result.profile.layers = mods::chain_profile_layers(
                    vfs::mod_chain_folders(ViewerPath{std::string(args[i + 1].utf8().get_data())}.native()));
        }
        // The fingerprint lists every file of the mods and of the game, so it runs beside the load (legacy #7365).
        viewer_load_note_writer() = std::make_unique<platform::LoadNoteWriter>([profile = result.profile, game] {
            core::degradation::SessionInfo info;
            if (!game.empty()) info.chain_fingerprint = mods::loadcheck_chain_fingerprint(profile, game, core::build_identity());
            core::degradation::describe_session(info);
            return info.chain_fingerprint;
        });
        return result;
    }();
    return context;
}
// Prints what the writer could not write. Main thread only.
inline void report_viewer_load_note_writes(platform::LoadNoteWriter& writer) {
    for (const auto& result : writer.take_reports()) {
        if (result.failure)
            godot::UtilityFunctions::printerr(viewer_log_text("load notes: " + result.failure->message));
        // A per-session copy that could not be written (or any file a publish left behind) is a warning, never a failure.
        for (const auto& leftover : result.leftovers)
            godot::UtilityFunctions::printerr(viewer_log_text("load notes (warning): " + leftover.message));
    }
}
// Writes what is still pending and ends the writer. Call from the viewer host's destructor, before the degradation summary
// (it carries the fingerprint) and before Godot teardown.
inline void shutdown_viewer_load_notes(const std::chrono::milliseconds wait) {
    auto writer = std::move(viewer_load_note_writer());
    if (!writer) return;
    if (!writer->finish(wait)) core::AbandonedWork::note(); // it reads only its own copies
    if (const auto time = writer->fingerprint_time())
        godot::UtilityFunctions::print(godot::String::utf8(
            ("load notes: chain fingerprint took " + std::to_string(time->count()) + " ms in the background").c_str()));
    report_viewer_load_note_writes(*writer);
}
// Also called during gameplay. Only the dedicated startup caller supplies a
// message check; ordinary publication must never dispatch into half-updated modes.
inline void publish_viewer_load_notes(std::vector<core::LoadNote> notes,
                                      const std::vector<std::string>& layers, bool append = false,
                                      void (*startup_message_check)() = nullptr) {
    for (const auto& note : notes) {
        if (note.code == "EAWR-GC-AI-PLANS")
            godot::UtilityFunctions::print(godot::String::utf8((note.code + ": " + note.message).c_str()));
        else if (note.code == "EAWR-GC-AI-PLAN-SKIPPED")
            godot::UtilityFunctions::push_warning(godot::String::utf8((note.code + ": " + note.message).c_str()));
    }
    std::erase_if(notes, [](const auto& note) {
        return note.code == "EAWR-GC-AI-PLANS" || note.code == "EAWR-GC-AI-PLAN-SKIPPED";
    });
    auto& context = viewer_load_note_context();
    if (!append) { context.collected.reset(); context.layers = layers; }
    std::vector<std::string> raw_mods;
    for (const auto& layer : context.layers) if (layer != "base" && layer != "expansion") raw_mods.push_back(layer);
    const std::vector<std::string> stock{"base", "expansion"};
    core::bind_load_note_layers(notes, raw_mods, stock);
    core::load_profile::Scope output_scope(core::load_profile::Phase::load_note_output);
    for (auto& note : notes) {
        if (note.layer.chain_position && *note.layer.chain_position < context.profile.layers.size())
            note.layer.mod_id = context.profile.layers[static_cast<std::size_t>(*note.layer.chain_position)].key;
        godot::UtilityFunctions::print(godot::String::utf8(core::format_diagnostic(core::load_note_diagnostic(note)).c_str()));
        if (startup_message_check) startup_message_check();
        // The ledger takes the note with its final (profile key) layer id, so a mod is one source however it was bound.
        core::degradation::record_load_notes(std::span<const core::LoadNote>(&note, 1));
        context.collected.append(std::move(note));
    }
    {
        // The session summary names the chain it ran on; the writer adds the fingerprint when it knows it.
        core::degradation::SessionInfo info;
        // The notes carry the layer key; the summary names a mod by its stable id (a Workshop folder given by path is
        // `workshop:<id>`, like the headless runs).
        for (const auto& layer : context.profile.layers) {
            info.mod_layers.push_back(layer.key);
            info.mods.push_back(layer.key.starts_with("path:") && !layer.root.empty()
                                    ? mods::folder_mod_id(mods::steam::path_from_utf8(layer.root)) : layer.key);
        }
        core::degradation::describe_session(info);
    }
    auto* settings = godot::ProjectSettings::get_singleton();
    if (settings == nullptr) {
        godot::UtilityFunctions::printerr(godot::String("load notes: not written (the project settings are not available)"));
        return;
    }
    const auto root = settings->globalize_path("user://").utf8();
    const auto user = ViewerPath{std::string(root.get_data(), static_cast<std::size_t>(root.length()))}.native();
    auto& writer = viewer_load_note_writer();
    if (!writer) return; // the viewer is closing
    writer->publish(user, context.header, context.collected.snapshot());
    report_viewer_load_note_writes(*writer);
}
} // namespace eawr::presentation::godot_backend
