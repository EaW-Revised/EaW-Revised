#include "engine_home.hpp"

#include "instance.hpp"

#include <chrono>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace eawr::launcher {
namespace {
constexpr const char* kPartPrefix = "engine-";
constexpr const char* kPartSuffix = ".tmp";

// A copy that a stopped launcher left half done. One that another launcher is writing now cannot be deleted, or its launcher
// notices the loss when it renames it and starts its own engine.
void remove_leftovers(const fs::path& home) {
    std::error_code ec;
    std::vector<fs::path> parts;
    for (fs::directory_iterator it(home, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = path_to_utf8(it->path().filename());
        if (name.starts_with(kPartPrefix) && name.ends_with(kPartSuffix)) parts.push_back(it->path());
    }
    for (const fs::path& part : parts) fs::remove(part, ec);
}
} // namespace

fs::path default_engine_home() {
#ifdef _WIN32
    fs::path local;
    // The environment first, as for APPDATA: a test profile stays apart from the player's own folders.
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (size > 1) {
        std::wstring value(size, L'\0');
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), size);
        if (length > 0 && length < size) {
            value.resize(length);
            local = value;
        }
    }
    if (local.empty()) {
        PWSTR known = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &known)) && known != nullptr) local = known;
        CoTaskMemFree(known);
    }
    if (local.is_absolute()) return local / "EaW Revised" / "engine";
#endif
    return {};
}

StableEngine stable_engine(const fs::path& launcher_dir, const EngineChoice& own, const fs::path& home, const fs::path& cache_file) {
    StableEngine result{own.exe, false, {}};
    const auto refuse = [&](std::string why) {
        result.problem = std::move(why);
        return result;
    };
    if (!own.verified) return refuse("the engine is not the one runtime.json records");
    if (home.empty()) return refuse("Windows named no local application data folder");
    const fs::path target = home / kStableEngineName;
    std::error_code ec;
    // The copy counts only as a file of its own with exactly the packaged engine's bytes.
    const auto current = [&] {
        std::error_code status_error;
        if (!fs::is_regular_file(fs::symlink_status(target, status_error))) return false;
        const auto copy = choose_engine(launcher_dir, target, cache_file);
        return copy && copy->verified;
    };
    if (current()) {
        result.exe = target;
        return result;
    }
    fs::create_directories(home, ec);
    if (ec) return refuse("cannot create " + path_to_utf8(home) + ": " + ec.message());
    remove_leftovers(home);
    const fs::path part = home / (kPartPrefix + std::to_string(current_process_identity().pid) + "-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + kPartSuffix);
    const auto drop_part = [&] {
        std::error_code ignored;
        fs::remove(part, ignored);
    };
    fs::copy_file(own.exe, part, ec);
    if (ec) {
        const std::string why = ec.message();
        drop_part();
        return refuse("cannot copy the engine to " + path_to_utf8(home) + ": " + why);
    }
    if (file_sha256(part) != own.actual) {
        drop_part();
        return refuse("the copy in " + path_to_utf8(home) + " differs from the packaged engine");
    }
    fs::rename(part, target, ec);   // replaces in one step; refused while a game runs from the old copy
    if (ec) {
        const std::string why = ec.message();
        drop_part();
        // Another launcher may have put the same engine there in the meantime.
        if (!current()) return refuse("cannot replace " + path_to_utf8(target) + ": " + why);
    } else {
        result.copied = true;
    }
    result.exe = target;
    return result;
}

} // namespace eawr::launcher
