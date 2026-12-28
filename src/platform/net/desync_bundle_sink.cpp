#include "desync_bundle_sink.hpp"

#include "eawr/platform/publish_files.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace {
namespace fs = std::filesystem;

core::Result<std::string> fail(std::string message) {
    core::Diagnostic error;
    error.code = "EAWR-NET-0402";
    error.severity = core::Severity::error;
    error.message = std::move(message);
    return core::Result<std::string>::failure(std::move(error));
}

// The folder names an account, so it is never narrowed to the ANSI code page.
std::string utf8(const fs::path& path) {
    const auto encoded = path.u8string();
    return {encoded.begin(), encoded.end()};
}

struct Written {
    fs::path location;
    std::uint64_t bytes{};
};

struct MatchBundles {
    std::mutex mutex;
    std::map<std::string, Written> incidents; // by bundle id
    std::uint64_t bytes{};
};

core::Result<std::string> write_bundle(
    const fs::path& root, const DesyncBundleLimits& limits, MatchBundles& match, const net::DiagnosticBundle& bundle) {
    const std::lock_guard lock(match.mutex);
    std::uint64_t size = 0;
    for (const auto& file : bundle.files) size += file.bytes.size();
    auto known = match.incidents.find(bundle.id);
    if (known == match.incidents.end() && match.incidents.size() >= limits.incidents)
        return fail("This match already saved " + std::to_string(limits.incidents) + " desync diagnostic folders; no more are written.");
    const std::uint64_t others = match.bytes - (known == match.incidents.end() ? 0 : known->second.bytes);
    if (others > limits.bytes || size > limits.bytes - others)
        return fail("The desync diagnostics of this match would exceed " + std::to_string(limits.bytes) + " bytes; this one is not written.");

    std::error_code error;
    fs::create_directories(root, error);
    if (error) return fail("Cannot create the desync diagnostic folder: " + error.message());
    if (known == match.incidents.end()) {
        fs::path location;
        for (unsigned index = 0; index < 10000; ++index) {
            location = root / (bundle.id + "-" + std::to_string(index));
            if (fs::create_directory(location, error)) break;
            if (error || index == 9999) return fail("Cannot create a unique desync diagnostic folder: " + error.message());
        }
        known = match.incidents.emplace(bundle.id, Written{std::move(location)}).first;
    } else {
        fs::create_directories(known->second.location, error); // the player may have removed it
        if (error) return fail("Cannot create the desync diagnostic folder: " + error.message());
    }
    const auto& location = known->second.location;
    std::vector<platform::PublishedPathFile> files;
    for (const auto& file : bundle.files)
        files.push_back({file.name, location / file.name, {file.bytes.begin(), file.bytes.end()}});
    const auto published = platform::publish_path_files(files);
    if (published.failure) {
        std::string message = published.failure->message;
        for (const auto& leftover : published.leftovers) message += "; " + leftover.message;
        return fail(std::move(message));
    }
    match.bytes = others + size;
    known->second.bytes = size;
    return core::Result<std::string>::success(utf8(fs::absolute(location)));
}
} // namespace

net::DiagnosticSink desync_bundle_sink(fs::path root, const DesyncBundleLimits limits) {
    return [root = std::move(root), limits, match = std::make_shared<MatchBundles>()](const net::DiagnosticBundle& bundle) {
        return write_bundle(root, limits, *match, bundle);
    };
}

} // namespace eawr::presentation::godot_backend
