#pragma once
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

namespace eawr::core {
// The player-facing form of a build identity: "<label> (<short sha>)", with " dirty" appended for a modified tree.
// The identity is "<label>+<40-hex commit>[+dirty][+gcsyncN]": a release sets the label (the kit, for example 0.3.2g)
// through EAWR_KIT_LABEL, a development build's label is the project version. An identity of any other shape
// (a test override) is shown unchanged. Display only: never compared, hashed or written to a replay.
[[nodiscard]] inline std::string build_label(std::string_view identity) {
    const auto plus = identity.find('+');
    if (plus == std::string_view::npos || plus == 0) return std::string(identity);
    const auto rest = identity.substr(plus + 1);
    const auto end = rest.find('+');
    const auto sha = rest.substr(0, end);
    if (sha.size() != 40) return std::string(identity);
    for (const char c : sha)
        if (!std::isxdigit(static_cast<unsigned char>(c))) return std::string(identity);
    std::string out(identity.substr(0, plus));
    out += " (";
    out += sha.substr(0, 7);
    out += ')';
    for (std::size_t at = end; at != std::string_view::npos && at < rest.size();) {
        const auto next = rest.find('+', at + 1);
        if (rest.substr(at + 1, next == std::string_view::npos ? next : next - at - 1) == "dirty") out += " dirty";
        at = next;
    }
    return out;
}

// The release version a build reports as `game_release`: the identity's label when it is the release's own version,
// that is the project version alone or followed by a numbered "-rc<N>" / "-preview.<N>" (the release tag rule of
// tools/release/release_version.py, N from 1 to 999), for example "0.3.14-preview.2". Any other label (a kit such as
// 0.3.3c, a label of another project version, an identity override) gives the project version. A prerelease label
// matters because the updater ranks 0.3.14-preview.2 below 0.3.14: reporting the plain 0.3.14 would hide every
// later preview of the same version from the players who run one. Display and update checks only.
[[nodiscard]] inline std::string game_release(std::string_view identity, std::string_view project_version) {
    const auto label = identity.substr(0, identity.find('+'));
    if (project_version.empty() || label.substr(0, project_version.size()) != project_version) return std::string(project_version);
    auto rest = label.substr(project_version.size());
    if (rest.empty()) return std::string(project_version);
    constexpr std::string_view kRc = "-rc";
    constexpr std::string_view kPreview = "-preview.";
    if (rest.substr(0, kRc.size()) == kRc) rest.remove_prefix(kRc.size());
    else if (rest.substr(0, kPreview.size()) == kPreview) rest.remove_prefix(kPreview.size());
    else return std::string(project_version);
    if (rest.empty() || rest.size() > 3 || rest.front() == '0') return std::string(project_version);
    for (const char c : rest)
        if (c < '0' || c > '9') return std::string(project_version);
    return std::string(label);
}
}
