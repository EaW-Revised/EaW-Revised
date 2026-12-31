#include "launcher_flow.hpp"

#include "engine_home.hpp"
#include "error_report.hpp"
#include "launch_plan.hpp"
#include "instance.hpp"
#include "launcher_state.hpp"
#include "text_formats.hpp"
#include "../../../include/eawr/core/sha256.hpp"
#include "../../../include/eawr/platform/steam_launch.hpp"
#include "../../../include/eawr/presentation/ui/render_thread_setting.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <array>
#include <cstdlib>
#include <random>
#include <ctime>
#include <cstdint>
#include <limits>
#include <span>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace eawr::launcher {

namespace {

constexpr const char* kTitle = "Empire at War Revised";

std::string timestamp() {
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    char buffer[32] = {};
    std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &parts);
    return buffer;
}

bool is_file(const fs::path& path) {
    std::error_code error;
    return fs::is_regular_file(path, error);
}

struct Context {
    const Options& options;
    Ui& ui;
    Log& log;

    int fail(const std::string& message, const fs::path& game_log = {}, std::optional<StoppedProgram> stopped = std::nullopt) const {
        log.line("error: " + message);
        ErrorInputs inputs;
        inputs.title = kTitle;
        inputs.problem = message;
        inputs.launcher_dir = options.launcher_dir;
        inputs.launcher_log = log.file();
        inputs.game_log = game_log;
        inputs.report_folder = options.report_folder;
        inputs.user = {home_folder(), short_form(home_folder()), user_name()};
        inputs.stopped = std::move(stopped);
        ui.show_report(make_error_report(inputs));
        return kExitError;
    }
};

struct Resolution {
    std::optional<fs::path> root;
    std::optional<fs::path> base;   // a split install's GameData folder
    int exit_code = kExitOk;
    bool remember = false;
};

// --steam-patches <folder>: the Steam installation whose patch another edition may use (GE-11), remembered.
bool remember_steam_folder(const Context& context) {
    const Options& options = context.options;
    if (!options.steam_patches) return true;
    const Validation validation = validate_install(*options.steam_patches);
    if (!validation.ok || validation.edition != mods::GameEdition::steam || !has_steam_patch(validation.root)) {
        context.fail("The folder " + path_to_utf8(*options.steam_patches) + " holds no Steam version of Forces of Corruption with its "
                     "patch files. Choose another with --steam-patches <folder>.");
        return false;
    }
    LauncherState state = load_state(options.user_data);
    if (state.steam_patches == validation.root) return true;
    state.steam_patches = validation.root;
    std::string save_error;
    if (!save_state(options.user_data, state, save_error)) context.log.line("could not remember the Steam folder: " + save_error);
    return true;
}

// The game files one start uses (GE-10): the profile's choice, or --game-data without a profile. Returns the reason a
// choice cannot be used; the game then does not start, because other files would change saves and network games unnoticed.
std::string choose_game_data(const Context& context, const RegistryReader& registry, const std::string& choice, LaunchInputs& inputs) {
    inputs.shared_files = choice == mods::game_data::shared;
    inputs.steam_patches.reset();
    if (choice != mods::game_data::steam_patch || has_steam_patch(inputs.game_root)) return {};
    inputs.steam_patches = find_steam_patch(load_state(context.options.user_data).steam_patches, registry);
    if (inputs.steam_patches) return {};
    return "This start uses the patch of the Steam version, and EAWR found no Steam version of Forces of Corruption on this computer. "
           "Choose \"As installed\" under Game files, or give its folder once with --steam-patches <folder>.";
}

Resolution resolve_game_root(const Context& context, const RegistryReader& registry) {
    const Options& options = context.options;
    Resolution resolution;
    const LauncherState state = load_state(options.user_data);
    std::vector<fs::path> bases = find_base_candidates(registry);
    if (state.base_root) bases.insert(bases.begin(), *state.base_root);

    if (options.game_root) {
        const Validation validation = validate_install(*options.game_root, true, bases);
        if (!validation.ok) {
            resolution.exit_code = context.fail(validation.error);
            return resolution;
        }
        resolution.root = validation.root;   // a one-off override: never replaces the player's saved choice
        resolution.base = validation.base;
        return resolution;
    }

    std::vector<Install> installs;
    bool saved_valid = false;
    if (state.game_root) {
        const Validation validation = validate_install(*state.game_root, true, bases);
        if (validation.ok) {
            saved_valid = true;
            if (!options.choose_game) {
                context.log.line("using the saved game folder " + path_to_utf8(validation.root));
                resolution.root = validation.root;
                resolution.base = validation.base;
                return resolution;
            }
            add_unique(installs, {validation.root, "saved choice", validation.base});
        } else {
            context.log.line("the saved game folder is no longer valid: " + validation.error);
        }
    }
    for (Install& install : discover_installs(registry)) add_unique(installs, std::move(install));
    context.log.line("found " + std::to_string(installs.size()) + " installation(s)" + (saved_valid ? " (including the saved one)" : ""));
    for (const Install& install : installs) context.log.line("  " + install.source + ": " + path_to_utf8(install.root));

    std::string heading;
    if (installs.size() == 1 && !options.choose_game) {
        resolution.root = installs.front().root;
        resolution.base = installs.front().base;
        resolution.remember = true;
        return resolution;
    }
    if (installs.empty()) {
        heading = "EAWR could not find Star Wars: Empire at War \xE2\x80\x93 Forces of Corruption on this computer. Browse to the folder that "
                  "contains GameData and corruption (Steam) or GameData and EAWX (GOG), or to the disc version's Forces of Corruption folder.";
    } else if (installs.size() == 1) {
        heading = "Which Forces of Corruption folder should EAWR use?";
    } else {
        heading = "More than one Forces of Corruption installation was found. Which one should EAWR use?";
    }

    for (;;) {
        const Ui::Pick pick = context.ui.pick_install(installs, heading);
        if (pick.kind == Ui::Pick::Kind::cancel) {
            context.log.line("cancelled while choosing the game folder");
            resolution.exit_code = kExitCancelled;
            return resolution;
        }
        if (pick.kind == Ui::Pick::Kind::install) {
            if (pick.index >= installs.size()) continue;
            resolution.root = installs[pick.index].root;
            resolution.base = installs[pick.index].base;
            resolution.remember = true;
            return resolution;
        }
        const std::optional<fs::path> browsed = context.ui.browse_for_folder(
            "Select the folder where Forces of Corruption is installed");
        if (!browsed) {
            if (installs.empty()) {
                context.log.line("cancelled while browsing for the game folder");
                resolution.exit_code = kExitCancelled;
                return resolution;
            }
            continue;
        }
        Validation validation = validate_install(*browsed, true, bases);
        if (validation.base_missing) {
            // The disc installs the two games into folders of the player's choice.
            context.log.line(validation.error);
            const std::optional<fs::path> base = context.ui.browse_for_folder(
                "Now select your Star Wars: Empire at War folder, the base game (the one containing GameData)");
            if (!base) continue;
            validation = validate_install(*browsed, true, {}, *base);
        }
        if (validation.ok) {
            resolution.root = validation.root;
            resolution.base = validation.base;
            resolution.remember = true;
            return resolution;
        }
        context.log.line("rejected " + path_to_utf8(*browsed) + ": " + validation.error);
        context.ui.show_error(kTitle, validation.error);
    }
}

// IPC files are deliberately small; bound the read before allocating/parsing.
std::optional<JsonValue> read_loop_json(const fs::path& path, std::size_t limit = 64 * 1024) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return {};
    std::string text(limit + 1, '\0');
    stream.read(text.data(), static_cast<std::streamsize>(text.size()));
    const auto size = stream.gcount();
    if (static_cast<std::size_t>(size) > limit || stream.bad()) return {};
    text.resize(static_cast<std::size_t>(size));
    auto json = parse_json(text);
    if (!json || json->kind != JsonValue::Kind::object) return {};
    return json;
}

// Keep room for the launcher's own switches and Windows command-line quoting.
std::optional<std::vector<std::wstring>> profile_arguments(const JsonValue& action) {
    std::vector<std::wstring> args;
    const auto* field = action.member("arguments");
    if (!field) return args;
    if (field->kind != JsonValue::Kind::array || field->array.size() > 64) return std::nullopt;
    std::size_t bytes = 0;
    for (const auto& item : field->array) {
        if (item.kind != JsonValue::Kind::string || item.string.size() > 2048) return std::nullopt;
        bytes += item.string.size();
        if (bytes > 8192) return std::nullopt;
        auto arg = path_argument(path_from_utf8(item.string));
        if (arg.empty() && !item.string.empty()) return std::nullopt;
        if (std::any_of(arg.begin(), arg.end(), [](wchar_t c) {
                return c < 0x20 || (c >= 0x7f && c <= 0x9f);
            })) return std::nullopt;
        args.push_back(std::move(arg));
    }
    if (evidence_requested(args)) return std::nullopt;
    return args;
}

void clear_dead_running_state(const fs::path& path, Log& log) {
    const auto json = read_loop_json(path);
    if (!json) return;
    if (!json->string_member("profile")) return;
    const auto* start_value = json->member("process_start_time");
    if (start_value && (start_value->kind != JsonValue::Kind::string || start_value->string.empty()
        || !std::all_of(start_value->string.begin(), start_value->string.end(),
                        [](char c) { return c >= '0' && c <= '9'; }))) return;
    const auto* pid_value = json->member("pid");
    if (!pid_value || pid_value->kind != JsonValue::Kind::number || !std::isfinite(pid_value->number)
        || pid_value->number < 1 || pid_value->number > (std::numeric_limits<unsigned>::max)()
        || std::floor(pid_value->number) != pid_value->number) return;
    const auto pid = static_cast<unsigned>(pid_value->number);
    const auto* saved_start = json->string_member("process_start_time");
    if (process_gone(pid, saved_start ? std::optional<std::string>(*saved_start) : std::nullopt)) {
        std::error_code error;
        if (fs::remove(path, error) && !error) log.line("removed stale game-running state");
    }
}

// The manager may read these files concurrently, so publish a complete replacement.
// `temp_tag` gives a writer its own temp name (path + "." + tag + ".tmp") when several processes write the same file.
bool write_loop_file(const fs::path& path, const std::string& contents, const std::string& temp_tag = {}) {
    fs::path temporary = path;
    temporary += temp_tag.empty() ? std::string(".tmp") : "." + temp_tag + ".tmp";
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    stream << contents;
    stream.close();
    if (!stream) return false;
#ifdef _WIN32
    const bool replaced = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    std::error_code error;
    fs::rename(temporary, path, error);
    const bool replaced = !error;
#endif
    if (!replaced) {
        std::error_code error;
        fs::remove(temporary, error);
    }
    return replaced;
}

// What identifies one launch-pending.json write: its pid, launch id and write time.
struct PendingSignature {
    std::optional<double> pid;
    std::string launch_id;
    std::string written;
    std::optional<std::string> start_time; // of that process; a marker of an older launcher has none
    bool operator==(const PendingSignature&) const = default;
};
std::optional<PendingSignature> read_pending_signature(const fs::path& path) {
    const auto json = read_loop_json(path);
    if (!json) return std::nullopt;
    PendingSignature signature;
    const auto* pid = json->member("pid");
    if (pid && pid->kind == JsonValue::Kind::number) signature.pid = pid->number;
    if (const auto* id = json->string_member("launch_id")) signature.launch_id = *id;
    if (const auto* written = json->string_member("written_utc")) signature.written = *written;
    if (const auto* started = json->string_member("process_start_time")) signature.start_time = *started;
    return signature;
}
// Compare-then-delete: removes the marker only while it still has the signature that was judged. There is a tiny window between
// the read and the delete in which another supervisor could replace the file; accepted on purpose: the marker only drives the
// launcher's 'starting' status line, so the worst case is a status glitch, never data loss.
bool remove_pending_if_unchanged(const fs::path& path, const std::optional<PendingSignature>& judged) {
    const auto now = read_pending_signature(path);
    if (now != judged) return false;
    std::error_code error;
    return fs::remove(path, error) && !error;
}

// launch-pending.json for one launch: written when the launch is picked up, removed again by release() or, on any way out
// (early return, exception), by the destructor. The marker carries this supervisor's pid and a launch id of its own, and
// only a marker that still carries both is ever removed: the file is shared by every instance-1 supervisor, so another
// supervisor's later marker (or a later launch of this one) must survive our release.
class PendingMark {
public:
    PendingMark(fs::path path, const std::string& profile, unsigned pid)
        : path_(std::move(path)), pid_(pid), launch_id_(make_launch_id(pid)) {
        // Its own temp name (pid + launch id), so two writers never share a temp file.
        write_loop_file(path_, launch_pending_json(profile, pid_, launch_id_, process_start_time(pid_).value_or(std::string())), launch_id_);
    }
    PendingMark(const PendingMark&) = delete;
    PendingMark& operator=(const PendingMark&) = delete;
    ~PendingMark() { release(); }
    // Removes the marker when it is ours (compare-then-delete); a second call (the destructor after release) does nothing.
    void release() noexcept {
        if (released_) return;
        released_ = true;
        try {
            const auto now = read_pending_signature(path_);
            if (!now || !now->pid || *now->pid != static_cast<double>(pid_) || now->launch_id != launch_id_) return;
            remove_pending_if_unchanged(path_, now);   // the tiny read/delete window is accepted, see above
        } catch (...) {
        }
    }
private:
    static std::string make_launch_id(unsigned pid) {
        static std::atomic<unsigned long long> counter{0};
        return std::to_string(pid) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
            + "-" + std::to_string(counter.fetch_add(1));
    }
    fs::path path_;
    unsigned pid_;
    std::string launch_id_;
    bool released_ = false;
};

// A launch-pending.json left by a crashed EAWR.exe: its pid is gone, or now belongs to some other program. Compare-then-delete:
// the file is re-read right before the delete and removed only when it is still the write that was judged, so a marker written
// after the check started (different launch id / time) is never removed.
void clear_stale_launch_pending(const fs::path& path, Log& log) {
    std::error_code exists_error;
    if (!fs::exists(path, exists_error)) return;
    const auto judged = read_pending_signature(path);
    if (!judged || !judged->pid) {   // the file is written whole (temp + rename): unparseable content is a leftover, not a launch
        if (remove_pending_if_unchanged(path, judged)) log.line("removed unreadable launch-pending state");
        return;
    }
    const double value = *judged->pid;
    if (!std::isfinite(value) || value < 1 || value > (std::numeric_limits<unsigned>::max)() || std::floor(value) != value) {
        if (remove_pending_if_unchanged(path, judged)) log.line("removed unreadable launch-pending state");
        return;
    }
    const auto pid = static_cast<unsigned>(value);
    bool stale = process_gone(pid, judged->start_time);
    if (!stale) {
        const auto image = process_image_name(pid);
        const auto own = process_image_name(current_process_identity().pid);
        stale = image && own && *image != *own;   // a live pid that is not EAWR.exe: the pid was reused (the start time tells a later EAWR.exe, also one in its helper role)
    }
    if (stale && remove_pending_if_unchanged(path, judged)) log.line("removed stale launch-pending state");
}

bool portable_profile_id(const std::string& id) {
    if (id.empty() || id.size() > 128) return false;
    for (char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
              || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    const auto lower = lower_ascii(id);
    if (lower == "con" || lower == "prn" || lower == "aux" || lower == "nul") return false;
    return !(lower.size() == 4 && (lower.starts_with("com") || lower.starts_with("lpt"))
             && lower[3] >= '0' && lower[3] <= '9');
}

struct FailureReport {
    std::string failure;                    // the game's own explanation
    std::vector<std::string> unfit_patches; // submod features that do not fit the installed mods, "<layer id>:<name>"
};

FailureReport failure_from_report(const fs::path& report) {
    std::ifstream stream(report, std::ios::binary);
    if (!stream) return {};
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    const std::optional<JsonValue> json = parse_json(text);
    if (!json) return {};
    const std::string* status = json->string_member("status");
    const std::string* failure = json->string_member("failure");
    if (status == nullptr || *status != "failed" || failure == nullptr) return {};
    FailureReport result{*failure, {}};
    if (const auto* names = json->member("unfit_patches"); names && names->kind == JsonValue::Kind::array)
        for (const auto& name : names->array)
            if (name.kind == JsonValue::Kind::string && !name.string.empty()) result.unfit_patches.push_back(name.string);
    return result;
}

// "mods:Low:tray" in the words of the game's message: "tray" of mods:Low.
std::string feature_words(const std::string& id) {
    const auto at = id.rfind(':');
    return at == std::string::npos ? '"' + id + '"' : '"' + id.substr(at + 1) + "\" of " + id.substr(0, at);
}

enum class Unfit : std::uint8_t { no_question, start_without, cancelled };

// A quote ends a value, as in the original game. Windows reads the \" of "MODPATH=Mods\x\" as a quote inside the
// argument, so the options after it arrive in the same argument: there a space or a quote ends each of them.
std::vector<std::wstring> split_launch_option(const std::wstring& argument) {
    std::vector<std::wstring> parts;
    std::size_t end = argument.find(L'"');
    if (end != 0) parts.push_back(argument.substr(0, end));
    while (end != std::wstring::npos) {
        const std::size_t start = argument.find_first_not_of(L" \t\"", end);
        if (start == std::wstring::npos) break;
        end = argument.find_first_of(L" \t\"", start);
        parts.push_back(argument.substr(start, end - start));
    }
    return parts;
}

} // namespace

std::optional<bool> Ui::ask(const std::string&, const std::string&, const std::string&, const std::string&) { return std::nullopt; }

Options parse_command_line(const std::vector<std::wstring>& args) {
    Options options;
    for (std::size_t index = 0; index < args.size(); ++index) {
        const std::wstring& argument = args[index];
        const auto value = [&](const char* name) -> const std::wstring* {
            if (index + 1 >= args.size()) {
                options.error = std::string("Option ") + name + " needs a value.";
                return nullptr;
            }
            return &args[++index];
        };
        if (argument == L"--") {
            options.extra.insert(options.extra.end(), args.begin() + static_cast<std::ptrdiff_t>(index) + 1, args.end());
            break;
        }
        if (argument == L"--game-root") {
            if (const std::wstring* text = value("--game-root")) options.game_root = path_from_argument(*text);
        } else if (argument == L"--steam-patches") {
            if (const std::wstring* text = value("--steam-patches")) options.steam_patches = path_from_argument(*text);
        } else if (argument == L"--game-data") {
            if (const std::wstring* text = value("--game-data")) {
                options.game_data = path_to_utf8(path_from_argument(*text));
                if (options.game_data.empty() || !mods::game_data::known(options.game_data))
                    options.error = "--game-data needs installed, shared or steam-patch.";
            }
        } else if (argument == L"--godot") {
            if (const std::wstring* text = value("--godot")) options.godot = path_from_argument(*text);
        } else if (argument == L"--project") {
            if (const std::wstring* text = value("--project")) options.project = path_from_argument(*text);
        } else if (argument == L"--user-data") {
            if (const std::wstring* text = value("--user-data")) options.user_data = path_from_argument(*text);
        } else if (argument == L"--godot-quit-after") {
            if (const std::wstring* text = value("--godot-quit-after")) {
                try {
                    std::size_t used = 0;
                    const int frames = std::stoi(*text, &used);
                    if (used != text->size() || frames < 0) throw std::invalid_argument("frames");
                    options.quit_after = frames;
                } catch (const std::exception&) {
                    options.error = "--godot-quit-after needs a whole number of frames.";
                }
            }
        } else if (argument == L"--allow-unknown-build") {
            options.allow_unknown_build = true;
        } else if (argument == L"--no-fog") {
            options.no_fog = true;
        } else if (argument == L"--render-thread") {
            // Removed (#5255): the game always uses the Separate render thread. An old shortcut must still start it.
            options.render_thread_ignored = true;
            if (index + 1 < args.size() && !args[index + 1].starts_with(L"-")) ++index;
        } else if (argument == L"--safe-render-thread") {
            options.render_thread_ignored = true;
        } else if (argument == L"--instance") {
            if (const std::wstring* text = value("--instance")) {
                if (*text == L"auto") {
                    options.instance_auto = true;
                } else if (const auto id = parse_instance_id(*text)) {
                    options.instance = *id;
                } else {
                    options.error = "--instance needs a whole number from 1 to " + std::to_string(kMaxInstanceId) + ", or auto.";
                }
            }
        } else if (argument == L"--profile") {
            if (const std::wstring* text = value("--profile")) options.profile = path_to_utf8(path_from_argument(*text));
        } else if (argument == L"--mods") {
            options.mods = true;
        } else if (argument == L"--choose-game") {
            options.choose_game = true;
        } else if (argument == L"--no-dialogs") {
            options.no_dialogs = true;
        } else if (argument == L"--help" || argument == L"-h" || argument == L"/?") {
            options.help = true;
        } else {
            options.extra.push_back(argument);
        }
        if (!options.error.empty()) break;
    }
    if (options.mods) {
        std::vector<std::wstring> rest;
        for (std::wstring& argument : options.extra) {
            std::vector<std::wstring> parts = split_launch_option(argument);
            if (std::none_of(parts.begin(), parts.end(), platform::steam_launch::is_mod_argument)) {
                rest.push_back(std::move(argument));
                continue;
            }
            for (std::wstring& part : parts) {
                auto& target = platform::steam_launch::is_mod_argument(part) ? options.steam_mods : rest;
                target.push_back(std::move(part));
            }
        }
        options.extra = std::move(rest);
    }
    return options;
}

std::vector<fs::path> godot_candidates(const fs::path& launcher_dir) {
    std::vector<fs::path> found;
    const fs::path name = path_from_utf8(kGodotExecutableName);
#ifdef __APPLE__
    const std::vector<fs::path> folders{launcher_dir / "godot", launcher_dir, launcher_dir.parent_path() / "MacOS"}; // kit, kit, app
#else
    const std::vector<fs::path> folders{launcher_dir / "godot", launcher_dir};
#endif
    for (const fs::path& folder : folders) {
        if (!folder.empty() && is_file(folder / name)) found.push_back(folder / name);
    }
    return found;
}

std::optional<fs::path> find_godot(const fs::path& launcher_dir) {
    const auto found = godot_candidates(launcher_dir);
    if (found.empty()) return std::nullopt;
    return found.front();
}

std::optional<std::string> file_sha256(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) return std::nullopt;
    eawr::core::Sha256Hasher hasher;
    std::vector<std::uint8_t> chunk(1u << 20);
    while (stream) {
        stream.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const auto got = static_cast<std::size_t>(stream.gcount());
        if (got > 0) hasher.update(std::span<const std::uint8_t>(chunk.data(), got));
    }
    if (stream.bad()) return std::nullopt;
    return hasher.hex_digest();
}

std::optional<std::string> expected_engine_sha256(const fs::path& launcher_dir) {
    const auto json = read_loop_json(launcher_dir / "runtime.json", 1u << 20);
    if (!json) return std::nullopt;
    const std::string* hash = json->string_member("godot_sha256");
    if (!hash) return std::nullopt;
    std::string lower = lower_ascii(*hash);
    if (lower.size() != 64 || !std::all_of(lower.begin(), lower.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) return std::nullopt;
    return lower;
}

namespace {
struct EngineStamp {
    std::string path;
    std::string size;
    std::string modified;
    bool operator==(const EngineStamp&) const = default;
};

std::optional<EngineStamp> engine_stamp(const fs::path& file) {
    std::error_code ec;
    const auto path = fs::canonical(file, ec);
    if (ec || !fs::is_regular_file(path, ec) || ec) return std::nullopt;
    const auto size = fs::file_size(path, ec);
    if (ec) return std::nullopt;
    const auto modified = fs::last_write_time(path, ec);
    if (ec) return std::nullopt;
    // libc++ counts file time in __int128, which std::to_string has no overload for.
    const auto modified_ticks = static_cast<long long>(modified.time_since_epoch().count());
    return EngineStamp{path_to_utf8(path), std::to_string(size), std::to_string(modified_ticks)};
}

#ifdef _WIN32
// Windows hands out the same folder under an 8.3 short name (a temp folder under a long user name
// shows that name as "LONGNA~1"). std::filesystem::weakly_canonical returns the long, on-disk spelling, so the folder is
// spelled the same way before the two are compared (#9477). Links and junctions are not followed here, so they still
// show up as a difference.
fs::path long_spelling(const fs::path& path) {
    fs::path existing = path;
    fs::path tail;
    std::error_code ec;
    while (!existing.empty() && !fs::exists(fs::symlink_status(existing, ec)) && existing != existing.parent_path()) {
        tail = tail.empty() ? existing.filename() : existing.filename() / tail;   // never a trailing separator
        existing = existing.parent_path();
    }
    if (existing.empty()) return path;
    std::wstring buffer(MAX_PATH, L'\0');
    DWORD length = GetLongPathNameW(existing.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length >= buffer.size()) {
        buffer.assign(length, L'\0');
        length = GetLongPathNameW(existing.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
    }
    if (length == 0 || length >= buffer.size()) return path;
    buffer.resize(length);
    fs::path result(buffer);
    if (!tail.empty()) result /= tail;   // path / empty would add a trailing separator and never equal the real path
    return result.lexically_normal();
}
#endif

// The cache folder counts only when the folder it is spelled as is the folder it really is: no link or junction
// on the way, so the cache cannot be pointed somewhere else.
bool cache_folder_is_direct(const fs::path& file) {
    std::error_code ec;
    const fs::path folder = file.parent_path();
    const fs::path real = fs::weakly_canonical(folder, ec);
    if (ec) return false;
    fs::path spelled = fs::absolute(folder, ec).lexically_normal();
    if (ec) return false;
#ifdef _WIN32
    spelled = long_spelling(spelled);
    // File names are case-insensitive here: the same folder spelled in another letter case is the same folder. A link
    // or junction still changes the names, not just the case.
    return CompareStringOrdinal(real.c_str(), -1, spelled.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    return real == spelled;
#endif
}

std::optional<std::string> cached_engine_hash(const fs::path& file, const EngineStamp& stamp) {
    if (file.empty()) return std::nullopt;
    if (!cache_folder_is_direct(file)) return std::nullopt;
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (ec || fs::is_symlink(status)) return std::nullopt;
    const auto json = read_loop_json(file, 8192);
    if (!json) return std::nullopt;
    const auto* path = json->string_member("path");
    const auto* size = json->string_member("size");
    const auto* modified = json->string_member("modified");
    const auto* hash = json->string_member("sha256");
    if (!path || !size || !modified || !hash || *path != stamp.path || *size != stamp.size || *modified != stamp.modified
        || hash->size() != 64 || !std::all_of(hash->begin(), hash->end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) return std::nullopt;
    return *hash;
}

void save_engine_hash(const fs::path& file, const EngineStamp& stamp, const std::string& hash) {
    if (file.empty() || hash.empty()) return;
    if (!cache_folder_is_direct(file)) return;
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (!ec && fs::is_symlink(status)) return;
    const auto json = "{\"path\":" + json_quote(stamp.path) + ",\"size\":" + json_quote(stamp.size)
        + ",\"modified\":" + json_quote(stamp.modified) + ",\"sha256\":" + json_quote(hash) + "}\n";
    const auto tag = std::to_string(current_process_identity().pid) + "-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    (void)write_loop_file(file, json, tag);
}
}

std::optional<EngineChoice> choose_engine(const fs::path& launcher_dir, const std::optional<fs::path>& override_exe,
                                          const fs::path& cache_file) {
    const std::string expected = expected_engine_sha256(launcher_dir).value_or(std::string());
    const auto check = [&](const fs::path& exe) {
        EngineChoice choice;
        choice.exe = exe;
        choice.expected = expected;
        const auto before = engine_stamp(exe);
        auto cached = before ? cached_engine_hash(cache_file, *before) : std::nullopt;
        if (cached && engine_stamp(exe) != before) cached.reset();
        choice.cached = cached.has_value();
        choice.actual = cached ? *cached : file_sha256(exe).value_or(std::string());
        if (!cached && before && !choice.actual.empty() && engine_stamp(exe) == before)
            save_engine_hash(cache_file, *before, choice.actual);
        choice.verified = !expected.empty() && choice.actual == expected;
        return choice;
    };
    if (override_exe) return check(*override_exe);
    std::optional<EngineChoice> first;
    for (const fs::path& candidate : godot_candidates(launcher_dir)) {
        EngineChoice choice = check(candidate);
        if (choice.verified) return choice;
        if (!first) first = std::move(choice);
    }
    return first;
}

Log::Log(fs::path file) : file_(std::move(file)) {
    std::error_code error;
    fs::create_directories(file_.parent_path(), error);
    const std::uintmax_t size = fs::file_size(file_, error);
    if (!error && size > (1u << 20)) fs::remove(file_, error);
}

void Log::line(const std::string& text) {
    if (file_.empty()) return;
    std::ofstream stream(file_, std::ios::binary | std::ios::app);
    if (stream) stream << timestamp() << ' ' << text << '\n';
}

std::string launch_pending_json(const std::string& profile, unsigned pid, const std::string& launch_id, const std::string& start_time) {
    return "{\"profile\":" + json_quote(profile) + ",\"pid\":" + std::to_string(pid)
        + (launch_id.empty() ? std::string() : ",\"launch_id\":" + json_quote(launch_id))
        + (start_time.empty() ? std::string() : ",\"process_start_time\":" + json_quote(start_time))
        + ",\"written_utc\":\"" + timestamp() + "\"}\n";
}

namespace {
// This process is still single threaded here; restore its environment after the synchronous child.
class SelfCheckSandbox {
public:
    SelfCheckSandbox() {
        std::error_code error;
        const fs::path base = fs::temp_directory_path(error);
        if (error) return;
        std::random_device random;
        for (int attempt = 0; attempt < 32; ++attempt) {
            path_ = base / ("eawr-self-check-" + std::to_string(random()) + "-" + std::to_string(random()));
            if (fs::create_directory(path_, error)) break;
            path_.clear();
            error.clear();
        }
        if (path_.empty()) return;
        for (std::size_t index = 0; index < names_.size(); ++index) {
#ifdef _WIN32
            SetLastError(ERROR_SUCCESS);
            const DWORD size = GetEnvironmentVariableW(names_[index], nullptr, 0);
            if (size > 0) {
                std::wstring old(size, L'\0');
                const DWORD length = GetEnvironmentVariableW(names_[index], old.data(), size);
                if (length >= size) return;
                old.resize(length);
                saved_[index] = std::move(old);
            } else if (GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
                saved_[index] = std::wstring();
            }
            if (!SetEnvironmentVariableW(names_[index], path_.c_str())) return;
#else
            const char* old = std::getenv(names_[index]);
            if (old) saved_[index] = old;
            if (setenv(names_[index], path_.c_str(), 1) != 0) return;
#endif
            ++changed_;
        }
        ready_ = true;
    }
    ~SelfCheckSandbox() {
        for (std::size_t index = 0; index < changed_; ++index) {
#ifdef _WIN32
            SetEnvironmentVariableW(names_[index], saved_[index] ? saved_[index]->c_str() : nullptr);
#else
            if (saved_[index]) setenv(names_[index], saved_[index]->c_str(), 1);
            else unsetenv(names_[index]);
#endif
        }
        std::error_code error;
        if (!path_.empty()) fs::remove_all(path_, error);
    }
    bool ready() const { return ready_; }
private:
#ifdef _WIN32
    const std::array<const wchar_t*, 5> names_ = {L"APPDATA", L"HOME", L"XDG_DATA_HOME", L"XDG_CONFIG_HOME", L"XDG_CACHE_HOME"};
    std::array<std::optional<std::wstring>, 5> saved_{};
#else
    const std::array<const char*, 5> names_ = {"APPDATA", "HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"};
    std::array<std::optional<std::string>, 5> saved_{};
#endif
    fs::path path_;
    std::size_t changed_ = 0;
    bool ready_ = false;
};
} // namespace

bool is_self_check(const Options& options) {
    return options.mods && std::find(options.extra.begin(), options.extra.end(), L"--eawr-self-check") != options.extra.end();
}

int run_self_check(const Options& options, ProcessRunner& runner) {
    SelfCheckSandbox sandbox;
    if (!sandbox.ready()) return 1;
    const auto godot = find_godot(options.launcher_dir);
    if (!godot || !is_file(options.launcher_dir / "launcher" / "project.godot")) return 1;
    const auto args = mods_arguments(options.launcher_dir, *godot, {}, {}, {}, true);
    const ChildResult child = runner.run(*godot, args, options.launcher_dir);
    return child.started ? static_cast<int>(child.exit_code) : 1;
}

int run_launcher_entry(const Options& options, const RegistryReader& registry, Ui& ui, ProcessRunner& runner) {
    if (is_self_check(options)) return run_self_check(options, runner);
    Log log(options.user_data.empty() ? fs::path() : instance_launcher_dir(options.user_data, options.instance.value_or(1)) / "launcher.log");
    return run_launcher(options, registry, ui, runner, log);
}

int run_launcher(const Options& options, const RegistryReader& registry, Ui& ui, ProcessRunner& runner, Log& log) {
    if (is_self_check(options)) return run_self_check(options, runner);
    const Context context{options, ui, log};
    log.line("launcher started; user data " + path_to_utf8(options.user_data));
    if (!options.error.empty()) return context.fail(options.error);
    if (options.user_data.empty()) {
        return context.fail("EAWR could not find the user data folder (%APPDATA%). Pass --user-data <folder>.");
    }
    const int instance = options.instance.value_or(1);
    const bool multi = instance >= 2;
    // Releases this process's claim on every way out (also one `--instance auto` took before we started); it only
    // ever removes a claim that names this very process.
    const ProcessIdentity self = current_process_identity();
    struct ClaimGuard {
        const fs::path& user_data;
        int instance;
        const ProcessIdentity& self;
        bool active;
        ~ClaimGuard() { if (active) release_claim(user_data, instance, self); }
    } claim_guard{options.user_data, instance, self, multi};
    // Every request/state/report file of this run lives in this instance's own folder: a second EAWR.exe
    // never clears another instance's files (instance 1 keeps <user-data>/launcher as before).
    const fs::path state_dir = instance_launcher_dir(options.user_data, instance);
    std::error_code error;
    fs::create_directories(state_dir, error);
    if (error) {
        return context.fail("EAWR cannot write to its user data folder " + path_to_utf8(options.user_data) + ": " + error.message());
    }
    if (options.profile && options.mods) return context.fail("--profile cannot be combined with --mods.");

    const fs::path primary_viewer = options.viewer_user_data.value_or(default_user_data_dir());
    if (multi) {
        const ClaimResult claim = claim_instance(options.user_data, instance, self);
        if (!claim.ok()) {
            if (claim.owner_pid == 0) {
                return context.fail("Instance " + std::to_string(instance) + " is being started by another launcher right now. Try again in a moment.");
            }
            return context.fail("Instance " + std::to_string(instance) + " is already running (process " + std::to_string(claim.owner_pid)
                                + "). Start another instance with --instance auto.");
        }
        if (claim.status == ClaimStatus::claimed_after_stale) log.line("instance " + std::to_string(instance) + ": reused a stale slot claim");
        log.line("instance " + std::to_string(instance) + " of the game; its files are in " + path_to_utf8(instance_root(options.user_data, instance)));
        std::string seed_error;
        if (primary_viewer.empty()) {
            return context.fail("EAWR could not find the first instance's user folder to copy the settings from.");
        }
        if (!seed_instance_files(primary_viewer, instance_viewer_dir(options.user_data, instance), instance, seed_error)) {
            return context.fail("EAWR cannot prepare instance " + std::to_string(instance) + ": " + seed_error);
        }
    }

    clear_dead_running_state(state_dir / "game-running.json", log);
    clear_stale_launch_pending(state_dir / "launch-pending.json", log);

    const Resolution resolution = resolve_game_root(context, registry);
    if (!resolution.root) return resolution.exit_code;
    const fs::path game_root = *resolution.root;
    log.line("game folder " + path_to_utf8(game_root));
    if (resolution.base) log.line("base game folder " + path_to_utf8(*resolution.base));
    // Arguments nobody here reads (launch options Steam passed on) go to the viewer, which skips what it does not
    // know. One line says which they were.
    std::string unknown;
    for (std::size_t i = 0; i < options.extra.size(); ++i) {
        const std::wstring& argument = options.extra[i];
        const bool value = i > 0 && options.extra[i - 1].starts_with(L"--eawr-") && !argument.starts_with(L"-");
        if (!value && !argument.starts_with(L"--eawr-")) unknown += " " + path_to_utf8(path_from_argument(argument));
    }
    if (!unknown.empty()) log.line("arguments EAWR does not know, ignored:" + unknown);
    if (options.render_thread_ignored)
        log.line("the render thread option is gone and is ignored: the game always uses the Separate render thread");
    if (resolution.remember) {
        LauncherState state = load_state(options.user_data);
        state.game_root = game_root;
        state.base_root = resolution.base;
        std::string save_error;
        if (!save_state(options.user_data, state, save_error)) log.line("could not remember the game folder: " + save_error);
    }

    if (!remember_steam_folder(context)) return kExitError;

    if (options.godot && !is_file(*options.godot)) {
        return context.fail("The Godot runtime " + path_to_utf8(*options.godot) + " does not exist.");
    }
    const auto engine_start = std::chrono::steady_clock::now();
    const auto chosen = choose_engine(options.launcher_dir, options.godot, state_dir / "engine-hash.json");
    if (!chosen) {
        return context.fail(std::string("The Godot runtime (") + kGodotExecutableName + ") is missing next to the launcher in "
                            + path_to_utf8(options.launcher_dir) + ". Extract the whole EAWR download into one folder and try again.");
    }
    const fs::path godot = chosen->exe;
    log.line(std::string("engine check: ") + (chosen->verified ? "SHA-256 matches runtime.json" : "not verified") + ", took "
             + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - engine_start).count())
             + " ms" + (chosen->cached ? " (cached)" : ""));
    // The engine must be our patched build. A mismatch is flagged to the viewer and logged, never a reason to refuse play.
    const bool engine_unverified = !chosen->verified;
    if (engine_unverified) {
        log.line(std::string(kEngineUnpatchedCode) + ": " + path_to_utf8(godot) + " has SHA-256 "
                 + (chosen->actual.empty() ? "(unreadable)" : chosen->actual) + ", runtime.json records "
                 + (chosen->expected.empty() ? "(none: missing or unreadable)" : chosen->expected) + "; starting anyway, flagged");
    }
    // The engine a GAME is started with, asked anew for each start: another version may have replaced the copy since. An
    // engine named on the command line is started as it is. With --project the viewer looks for Revised and shader-runtime
    // from the engine's path, so that start needs the installed engine.
    bool copy_refused = false;
    const auto game_engine = [&] {
        if (options.engine_home.empty() || options.godot || options.project || copy_refused) return godot;
        StableEngine stable = stable_engine(options.launcher_dir, *chosen, options.engine_home, state_dir / "engine-copy-hash.json");
        log.line(stable.problem.empty() ? "game engine " + path_to_utf8(stable.exe) + (stable.copied ? " (copied)" : "")
                                        : "game engine: this version's own, not the shared copy: " + stable.problem);
        return stable.exe;
    };
    // Starts a game. When Windows refuses to start the copy (security software may block programs in that folder), the
    // version's own engine is started, now and for the rest of this run. A copy that did start and was ended because its
    // running state could not be published is no such case: `created` tells them apart.
    const auto run_game = [&](const std::vector<std::wstring>& arguments, const std::function<bool(unsigned)>& publish) {
        const fs::path engine = game_engine();
        bool created = false;
        ChildResult result = runner.run_monitored(engine, arguments, options.launcher_dir, {}, [&](unsigned pid) {
            created = true;
            return publish(pid);
        });
        if (result.started || created || engine == godot) return result;
        copy_refused = true;
        log.line("game engine: this version's own, not the shared copy: " + path_to_utf8(engine) + " could not be started: " + result.error);
        return runner.run_monitored(godot, arguments, options.launcher_dir, {}, publish);
    };
    const fs::path project = options.project ? *options.project : options.launcher_dir / "project";
    if (!is_file(project / "project.godot")) {
        return context.fail("The game project folder " + path_to_utf8(project) + " is missing or incomplete. Extract the whole EAWR "
                            "download into one folder and try again.");
    }

    LaunchInputs inputs;
    inputs.project = project;
    inputs.game_root = game_root;
    inputs.base_root = resolution.base;
    inputs.allow_unknown_build = options.allow_unknown_build;
    inputs.no_fog = options.no_fog;
    inputs.engine_unverified = engine_unverified;
    inputs.report = state_dir / "front-end-report.json";
    if (!options.launcher_program.empty()) inputs.helper_program = options.launcher_program;
    fs::path settings_file;
    {
        const fs::path viewer_data = multi ? instance_viewer_dir(options.user_data, instance) : primary_viewer;
        const fs::path default_settings = viewer_data.empty() ? fs::path{} : viewer_data / "eawr-settings.cfg";
        settings_file = default_settings;
        for (std::size_t i = 0; i + 1 < options.extra.size(); ++i)
            if (options.extra[i] == L"--eawr-settings-file") {
                const fs::path forwarded = path_from_argument(options.extra[++i]);
                settings_file = forwarded.empty() ? default_settings : forwarded;
            }
        // Godot starts in the launcher folder; relative overrides must name the
        // same file here even when EAWR.exe was called from another directory.
        if (!settings_file.empty() && settings_file.is_relative()) settings_file = options.launcher_dir / settings_file;
    }
    const auto refresh_depth_prepass = [&] {
        const bool explicit_depth = std::any_of(options.extra.begin(), options.extra.end(), [](const std::wstring& arg) {
            return arg == L"--eawr-depth-prepass" || arg.starts_with(L"--eawr-depth-prepass=");
        });
        std::ifstream stream(settings_file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        inputs.depth_prepass_off = !explicit_depth && !evidence_requested(options.extra)
            && presentation::ui::stored_depth_prepass_off(text);
    };
    inputs.quit_after = options.quit_after;
    inputs.extra = options.extra;
    // An additional instance is started directly rather than through a launch-profile action.
    // Consume its names path here so the same existence check applies before forwarding it.
    for (auto it = inputs.extra.begin(); it != inputs.extra.end();) {
        if (*it != L"--eawr-mod-names-file") { ++it; continue; }
        it = inputs.extra.erase(it);
        if (it != inputs.extra.end() && !it->starts_with(L"--")) {
            const fs::path path = path_from_argument(*it);
            if (path.is_absolute()) inputs.mod_names_file = path;
            it = inputs.extra.erase(it);
        }
    }
    if (multi) {
        // Saves, the font cache and the prepared shaders stay shared with the first instance; the host port is this instance's own.
        inputs.save_dir = primary_viewer / "saves";
        inputs.font_cache = primary_viewer / "fonts";
        inputs.digest_cache = primary_viewer / "mods" / "cache" / "content";
        inputs.shader_store = primary_viewer;
        inputs.lan_game_port = instance_host_port(instance);
    }
    const fs::path next_action = state_dir / "next-action.json";
    const fs::path running_state = state_dir / "game-running.json";
    const fs::path launch_result = state_dir / "launch-result.json";
    const fs::path launch_pending = state_dir / "launch-pending.json";
    // Several manager windows may share instance 1. Their watchdog channels must never overwrite
    // each other's status or requests, even though their profiles live under the same user-data root.
    const fs::path watchdog_dir = state_dir / ("watchdog-" + std::to_string(self.pid) + "-" + self.start_time);
    fs::create_directories(watchdog_dir, error);
    if (error) return context.fail("EAWR cannot create its process watchdog channel: " + error.message());
    runner.configure_watchdog(watchdog_dir, !options.no_dialogs);
    runner.watch_requests(state_dir);
    std::string launch_profile;   // the profile of the launch being started, for launch-pending.json
    std::string game_data_problem = choose_game_data(context, registry, options.game_data, inputs);
    const auto select_profile_id = [&](const std::string* id) -> bool {
        if (!id || !portable_profile_id(*id)) return false;
        const fs::path profile = options.user_data / "mods" / "profiles" / path_from_utf8(*id + ".json");
        // Match the mod core's 4 MiB profile-file bound.
        const auto json = read_loop_json(profile, 4u * 1024u * 1024u);
        if (!json) return false;
        const auto* format = json->string_member("format");
        const auto* version = json->member("version");
        const auto* profile_id = json->string_member("id");
        const auto* launch = json->member("launch");
        if (!format || *format != "eawr-mod-profile" || !version || version->kind != JsonValue::Kind::number
            || version->number != 1 || !profile_id || *profile_id != *id
            || !launch || launch->kind != JsonValue::Kind::object) return false;
        // An old profile's launch.render_thread is not read: Separate is the only mode (#5255).
        inputs.mod_profile = profile;
        inputs.skip_patches.clear(); // asked again at every start
        launch_profile = *id;
        const auto* skip = launch->member("skip_intros");
        inputs.skip_intros = skip && skip->kind == JsonValue::Kind::boolean && skip->boolean;
        // launch.no_fog is the profile's own option; the command line's --no-fog stays on for every profile.
        const auto* fog = launch->member("no_fog");
        inputs.no_fog = options.no_fog || (fog && fog->kind == JsonValue::Kind::boolean && fog->boolean);
        // launch.render_driver: only the exact string "d3d12" asks for Direct3D 12; anything else is the project default.
        const auto* driver = launch->string_member("render_driver");
        inputs.direct3d12 = driver && *driver == "d3d12";
        const auto* data = launch->string_member("game_data");
        if (data && !mods::game_data::known(*data)) return false;
        game_data_problem = choose_game_data(context, registry, data ? *data : options.game_data, inputs);
        LauncherState state = load_state(options.user_data);
        state.last_profile = *id;
        std::string save_error;
        if (!save_state(options.user_data, state, save_error)) log.line("could not remember the profile: " + save_error);
        return true;
    };
    std::vector<std::wstring> request_args;
    const auto game_arguments = [&] {
        // Classify the original start before appending the manager's game-only arguments after --.
        auto args = godot_arguments(inputs);
        args.insert(args.end(), request_args.begin(), request_args.end());
        return args;
    };
    const auto select_profile = [&](const JsonValue& action) {
        request_args.clear();
        auto args = profile_arguments(action);
        if (!args) {
            context.fail("Invalid launch arguments. Use up to 64 strings without control characters or evidence switches "
                         "(2048 UTF-8 bytes each, 8192 total).");
            return false;
        }
        inputs.mod_names_file.reset();
        if (!select_profile_id(action.string_member("profile"))) return false;
        if (player_start_requested(inputs.extra)) request_args = std::move(*args);
        if (const auto* names = action.string_member("mod_names_file"); names && !names->empty()) {
            const auto path = path_from_utf8(*names);
            if (path.is_absolute()) inputs.mod_names_file = path;
        }
        // The manager's own switch, not the profile's. A request without it keeps what the manager last asked for.
        if (const auto* console = action.member("debug_console"); console && console->kind == JsonValue::Kind::boolean)
            inputs.debug_console = console->boolean;
        return true;
    };
    // The game refused its start because submod features do not fit the installed mods (docs/submod-patches.md, SMP-11): the
    // player may start without them. Only this game leaves them out.
    const auto ask_start_without = [&](const ChildResult& game) {
        if (!game.started || game.exit_code == 0 || runner.session_closed()) return Unfit::no_question;
        const auto report = failure_from_report(inputs.report);
        std::vector<std::string> names;
        for (const auto& name : report.unfit_patches)
            if (std::find(inputs.skip_patches.begin(), inputs.skip_patches.end(), name) == inputs.skip_patches.end()) names.push_back(name);
        if (names.empty()) return Unfit::no_question;
        const bool one = names.size() == 1;
        std::string listed;
        for (const auto& name : names) listed += (listed.empty() ? "" : ", ") + feature_words(name);
        const auto answer = ui.ask(kTitle, report.failure + "\n\nYou can start without " + listed
            + ". Everything else stays as it is.\nSaved games made with " + (one ? "it" : "them")
            + " may not load, and in multiplayer every player has to make the same choice.",
            one ? "Start without this feature" : "Start without these features", "Cancel");
        if (!answer) return Unfit::no_question;
        log.line("submod features that do not fit: " + listed + (*answer ? "; starting without them" : "; the player cancelled the start"));
        if (!*answer) return Unfit::cancelled;
        inputs.skip_patches.insert(inputs.skip_patches.end(), names.begin(), names.end());
        return Unfit::start_without;
    };
    // Instance n >= 2: the game's user:// follows APPDATA, set only for the game child (never the manager).
    const auto game_environment = [&](bool on) {
        runner.set_appdata(on && multi ? std::optional<fs::path>(instance_appdata_dir(options.user_data, instance)) : std::nullopt);
    };
    const auto running_json = [&](const std::string& id, unsigned pid) {
        std::string state = "{\"profile\":" + json_quote(id) + ",\"pid\":" + std::to_string(pid);
        if (const auto started = process_start_time(pid)) state += ",\"process_start_time\":\"" + *started + "\"";
        if (multi) state += ",\"instance\":" + std::to_string(instance) + ",\"host_port\":" + std::to_string(instance_host_port(instance));
        return state + "}\n";
    };
    // launch-pending.json names this supervisor (EAWR.exe's own pid) from the moment a launch is picked up until the game's
    // running state or a result is published, so a launcher can tell a launch that died before the spawn from a live one.
    // It is removed once game-running.json is written and on every other way out of the launch (PendingMark).
    const auto publish_started = [&](const std::string& id, unsigned pid, PendingMark& pending) {
        const bool published = write_loop_file(running_state, running_json(id, pid));
        pending.release();   // only a marker this launch wrote
        return published;
    };
    bool manager = options.mods;
    if (options.profile) {
        if (!select_profile_id(&*options.profile)) {
            return context.fail("The mod profile \"" + *options.profile + "\" is missing or not valid in "
                                + path_to_utf8(options.user_data / "mods" / "profiles") + ".");
        }
    }
    std::wstring steam_mods;   // one argument; '|' cannot be part of a file name
    for (const std::wstring& argument : options.steam_mods) steam_mods += (steam_mods.empty() ? L"" : L"|") + argument;
    // Bound immediate restart requests, but reset after a real game session.
    unsigned rapid_restarts = 0;
    for (;;) {
        if (manager && (!is_file(options.launcher_dir / "launcher" / "project.godot")
                       || !is_file(options.launcher_dir / kModsServiceName))) {
            return context.fail("Revised Launcher is missing or incomplete. Extract the whole EAWR download and try again.");
        }
        error.clear();
        fs::remove(next_action, error);
        if (error) return context.fail("EAWR cannot clear the launch request: " + error.message());
        fs::remove(inputs.report, error);   // never blame a new failure on an old report
        if (!manager && !game_data_problem.empty()) return context.fail(game_data_problem);
        if (!manager) refresh_depth_prepass();
        std::vector<std::wstring> args = manager
            ? mods_arguments(options.launcher_dir, godot, project, game_root, next_action) : game_arguments();
        if (manager && !runner.watchdog_token().empty()) {
            args.insert(args.end(), {L"--eawr-watchdog", path_argument(watchdog_dir / "watchdog.json"),
                                    L"--eawr-watchdog-token", widen_ascii(runner.watchdog_token())});
        }
        // Once: a manager started again by the watchdog keeps what the player chose since.
        if (manager && !steam_mods.empty()) {
            log.line("mods from the launch options: " + path_to_utf8(path_from_argument(steam_mods)));
            args.insert(args.end(), {L"--eawr-steam-mods", std::exchange(steam_mods, {})});
        }
        log.line("starting " + path_to_utf8(godot));

        // The log of a GAME child (the manager is never named here): instance 1 uses the first user:// folder as before,
        // an extra instance has its own because only its games run with the redirected APPDATA.
        const fs::path godot_log = (multi ? instance_viewer_dir(options.user_data, instance) : options.user_data) / "logs" / "godot.log";
        int live_error = 0;
        const auto poll_manager = [&] {
            if (live_error) return;
            const auto request = read_loop_json(next_action);
            if (!request) return;
            const auto* stay_open = request->member("stay_open");
            const auto* kind = request->string_member("action");
            if (!stay_open || stay_open->kind != JsonValue::Kind::boolean || !stay_open->boolean
                || !kind || *kind != "launch-profile") return;
            std::error_code io_error;
            const auto* requested_id = request->string_member("profile");
            const std::string id = requested_id && portable_profile_id(*requested_id) ? *requested_id : std::string();
            const auto result = [&](const char* status, unsigned exit_code) {
                const std::string json = "{\"profile\":\"" + id + "\",\"status\":\"" + status
                    + "\",\"exit_code\":" + std::to_string(exit_code) + "}\n";
                if (!write_loop_file(launch_result, json) && !live_error)
                    live_error = context.fail("EAWR cannot publish the launch result.");
            };
            fs::remove(next_action, io_error);
            if (io_error) {
                result("failed", 0);
                if (!live_error) live_error = context.fail("EAWR cannot consume the launch request: " + io_error.message());
                return;
            }
            if (!select_profile(*request)) { result("failed", 0); return; }
            if (!game_data_problem.empty()) { context.fail(game_data_problem); result("failed", 0); return; }
            refresh_depth_prepass();
            ChildResult game;
            Unfit unfit = Unfit::no_question;
            do {
                fs::remove(inputs.report, io_error);
                bool published = false;
                PendingMark pending(launch_pending, id, self.pid);
                const auto publish = [&](unsigned pid) {
                    published = publish_started(id, pid, pending);
                    return published;
                };
                game_environment(true);
                game = run_game(game_arguments(), publish);
                game_environment(false);
                pending.release();
                if (published) fs::remove(running_state, io_error);
                if (runner.session_closed()) return;
                if (published && io_error) live_error = context.fail("EAWR cannot clear the running game state: " + io_error.message());
                unfit = live_error ? Unfit::no_question : ask_start_without(game);
            } while (unfit == Unfit::start_without);
            if (!game.started) context.fail("EAWR could not start the game: " + game.error, godot_log);
            else if (game.exit_code != 0 && unfit != Unfit::cancelled) {
                std::string reason = game.exit_code == kExitGpuReset ? "The game stopped: GPU reset." : failure_from_report(inputs.report).failure;
                if (reason.empty() && game.seconds < kEarlyExitSeconds)
                    reason = "The game stopped right after starting (exit code " + std::to_string(game.exit_code) + ").";
                if (game.exit_code == kExitGpuReset) log.line(reason); // The still-open manager presents the result.
                else if (!reason.empty()) context.fail(reason, godot_log, StoppedProgram{"game", game.exit_code, game.seconds});
            }
            // A request from the game must not relaunch the already-open manager.
            fs::remove(next_action, io_error);
            result(game.started && game.exit_code == 0 ? "finished" : "failed", game.exit_code);
        };
        // An extra instance runs its one game directly: it publishes its own running state and result.
        const bool direct_instance = multi && !manager;
        ChildResult child;
        Unfit unfit = Unfit::no_question;
        const auto again_without = [&] {
            unfit = ask_start_without(child);
            if (unfit != Unfit::start_without) return false;
            std::error_code io_error;
            fs::remove(inputs.report, io_error);
            args = game_arguments();
            return true;
        };
        if (direct_instance) {
            const std::string id = options.profile.value_or(std::string());
            do {
                bool published = false;
                PendingMark pending(launch_pending, id, self.pid);
                const auto publish = [&](unsigned pid) {
                    published = publish_started(id, pid, pending);
                    return published;
                };
                game_environment(true);
                child = run_game(args, publish);
                game_environment(false);
                std::error_code io_error;
                pending.release();
                if (published) fs::remove(running_state, io_error);
            } while (again_without());
            const bool ok = child.started && child.exit_code == 0;
            const std::string result = "{\"profile\":" + json_quote(id) + ",\"status\":\"" + (ok ? "finished" : "failed")
                + "\",\"exit_code\":" + std::to_string(child.exit_code) + ",\"instance\":" + std::to_string(instance) + "}\n";
            if (!write_loop_file(launch_result, result)) log.line("could not publish the launch result");
        } else {
            if (manager) {
                child = runner.run_monitored(godot, args, options.launcher_dir, poll_manager, {});
            } else {
                // A game started from this loop's own request (--profile, or a manager launch that ended the manager).
                // The same running-state hand-over as the other paths: the pending marker goes the moment game-running.json
                // is written. A failed write never stops this game (it is not a stay-open launch with a result to report).
                do {
                    PendingMark pending(launch_pending, launch_profile, self.pid);
                    bool published = false;
                    const auto publish = [&](unsigned pid) {
                        published = publish_started(launch_profile, pid, pending);
                        if (!published) log.line("could not publish the running game state");
                        return true;
                    };
                    child = run_game(args, publish);
                    pending.release();
                    if (published) {
                        std::error_code io_error;
                        fs::remove(running_state, io_error);
                    }
                } while (again_without());
            }
        }
        if (runner.session_closed()) return kExitOk;
        if (live_error) return live_error;
        if (!child.started) {
            if (manager) return context.fail("EAWR could not start the mod manager: " + child.error);
            return context.fail("EAWR could not start the Godot runtime " + path_to_utf8(godot) + ": " + child.error
                                + ". Security software or Windows application control may have blocked it.", godot_log);
        }
        // The watchdog ended a frozen mod manager (the player chose Force close, or it stayed frozen after the
        // prompt): not an error. Start the manager again; a game that ran meanwhile has already ended with its own job.
        if (manager && (child.exit_code == static_cast<unsigned>(kExitLauncherForceClosed)
                        || child.exit_code == static_cast<unsigned>(kExitLauncherAutoEnded))) {
            log.line(std::string("the mod manager was ended by the watchdog after it stopped answering (")
                     + (child.exit_code == static_cast<unsigned>(kExitLauncherAutoEnded) ? "automatically" : "Force close")
                     + ", exit code " + std::to_string(child.exit_code) + ") after " + std::to_string(child.seconds)
                     + " s; starting it again");
            if (child.seconds >= kEarlyExitSeconds) rapid_restarts = 0; // A manager that ran a while is not a restart loop.
            if (++rapid_restarts > 16) return context.fail("EAWR stopped restarting the mod manager. Start Revised Launcher again to continue.");
            continue;
        }
        // Consume before interpreting the exit status, including requests left by a failed child.
        const auto action = read_loop_json(next_action);
        error.clear();
        fs::remove(next_action, error);
        if (error) return context.fail("EAWR cannot consume the launch request: " + error.message());
        if (manager && child.exit_code == 0 && action) {
            const auto* kind = action->string_member("action");
            if (kind && *kind == "apply-update") {
                const auto* executable = action->string_member("executable");
                const auto* arguments = action->member("arguments");
                if (!executable || executable->empty() || !arguments || arguments->kind != JsonValue::Kind::array
                    || arguments->array.size() > 1024) return context.fail("The update restart request is invalid.");
                std::vector<std::wstring> command;
                for (const auto& argument : arguments->array) {
                    if (argument.kind != JsonValue::Kind::string) return context.fail("The update restart request is invalid.");
                    command.push_back(path_argument(path_from_utf8(argument.string)));
                }
                if (!runner.start_detached(path_from_utf8(*executable), command, options.launcher_dir))
                    return context.fail("The update helper could not be started. Start Revised Launcher again to continue.");
                return kExitOk;
            }
        }
        log.line(std::string(manager ? "the mod manager" : "the game") + " exited with code "
                 + std::to_string(child.exit_code) + " after " + std::to_string(child.seconds) + " s");
        if (manager && child.exit_code != 0) {
            if (child.seconds < kEarlyExitSeconds) {
                context.fail("The mod manager stopped right after starting (exit code " + std::to_string(child.exit_code) + ").", {},
                             StoppedProgram{"mod manager", child.exit_code, child.seconds});
            }
            return static_cast<int>(child.exit_code);
        }
        if (child.exit_code != 0 && unfit != Unfit::cancelled) {
            // The viewer's report names a startup failure at any time (first-run provisioning can take minutes). Without one, only an
            // exit right after starting is shown; a crash after a long session has nothing to explain and stays in the log.
            std::string reason = child.exit_code == kExitGpuReset ? "The game stopped: GPU reset." : failure_from_report(inputs.report).failure;
            if (reason.empty() && child.seconds < kEarlyExitSeconds) {
                reason = "The game stopped right after starting (exit code " + std::to_string(child.exit_code) + ").";
            }
            if (!reason.empty()) context.fail(reason, godot_log, StoppedProgram{"game", child.exit_code, child.seconds});
        }
        if (direct_instance) return static_cast<int>(child.exit_code);   // one game per extra instance
        if (child.exit_code != 0 || !action) return static_cast<int>(child.exit_code);
        const auto* kind = action->string_member("action");
        if (!kind) return kExitOk;
        if (!manager && child.seconds >= kEarlyExitSeconds) rapid_restarts = 0;
        if (*kind == "launch-profile") {
            if (!select_profile(*action)) return kExitOk;
            manager = false;
        } else {
            return kExitOk;
        }
        if (++rapid_restarts > 16) return context.fail("EAWR stopped repeated launch requests. Start Revised Launcher again to continue.");
    }
}

} // namespace eawr::launcher
