#pragma once

#include <filesystem>
#include <system_error>

namespace eawr::presentation::godot_backend {

// Where a failed campaign's report is kept: beside `report`, `<name>.campaign-failure<extension>`.
[[nodiscard]] inline std::filesystem::path campaign_failure_report_path(const std::filesystem::path& report) {
    auto name = report.stem();
    name += ".campaign-failure";
    name += report.extension();
    return report.parent_path() / name;
}

// #12201: the campaign and the front end behind it write their reports to one path, so the menu's exit (or the next
// campaign) replaces a failed campaign's report. Copies it to a file of its own; the latest failure replaces an earlier
// one. An empty path (no report asked for) keeps nothing and is no error.
[[nodiscard]] inline std::error_code keep_campaign_failure_report(const std::filesystem::path& report) {
    std::error_code error;
    if (!report.empty())
        std::filesystem::copy_file(report, campaign_failure_report_path(report),
                                   std::filesystem::copy_options::overwrite_existing, error);
    return error;
}

} // namespace eawr::presentation::godot_backend
