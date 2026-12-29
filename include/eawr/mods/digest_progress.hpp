#pragma once
// How far the content digests of a set of mods are, and the log lines that say so (#9009). Everything here reads the counters the
// hashing threads already keep: no mod file is opened and no hashing thread ever waits for a line to be written.
#include "eawr/mods/content_digest.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace eawr::mods {

struct DigestProgress {
    std::size_t mods = 0;
    std::size_t mods_done = 0;        // settled: a digest, or a reason why there is none
    std::size_t mods_failed = 0;      // of mods_done: no digest
    std::size_t mods_unmeasured = 0;  // their job has not listed the files yet, so bytes_total lacks them
    std::uint64_t files_done = 0, files_total = 0;
    std::uint64_t bytes_done = 0, bytes_total = 0;
    std::uint64_t files_reused = 0;   // of files_done: the result came from a cache, this process did not read the file
    std::string current;              // key of the mod being hashed (an id, a Mods folder name or a hash: never a full path)
    std::chrono::milliseconds elapsed{0};   // from the first request until now, or until the last job ended

    [[nodiscard]] bool settled() const { return mods_done == mods; }
};

// `records` as ContentDigests::apply(record, true) left them. Memory only.
[[nodiscard]] inline DigestProgress digest_progress(const ContentDigests& digests, const std::span<const ModRecord> records,
                                                    const std::chrono::steady_clock::time_point now) {
    DigestProgress out;
    std::optional<std::chrono::steady_clock::time_point> first, last;
    for (const ModRecord& record : records) {
        ++out.mods;
        const std::uint64_t files = record.fingerprint.tree_files;
        out.files_total += files;
        const ContentJobStats stats = digests.stats(record.key);
        if (!stats.known) {   // no job was needed (the finished digest was cached) or none was possible
            ++out.mods_done;
            if (record.content.state == ContentDigestState::ready) {
                out.files_done += files;
                out.files_reused += files;
                out.bytes_done += record.content.bytes;
                out.bytes_total += record.content.bytes;
            } else ++out.mods_failed;
            continue;
        }
        first = first ? std::min(*first, stats.queued_at) : stats.queued_at;
        const ContentDigest state = digests.progress(record.key);
        out.bytes_total += stats.bytes_total;
        if (stats.finished) {
            ++out.mods_done;
            last = last ? std::max(*last, stats.finished_at) : stats.finished_at;
            if (state.state == ContentDigestState::ready) {   // also when another process finished the whole mod
                out.files_done += files;
                out.files_reused += files - std::min(stats.files_hashed, files);
                out.bytes_done += state.bytes;
                continue;
            }
            ++out.mods_failed;
        } else {
            if (stats.files_total == 0) ++out.mods_unmeasured;
            else if (out.current.empty()) out.current = record.key;
        }
        out.files_done += std::min(state.files, files);
        out.files_reused += std::min(stats.files_reused, files);
        out.bytes_done += state.bytes;
    }
    if (first) out.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>((out.settled() && last ? *last : now) - *first);
    return out;
}

// When to write a line and what it says: the first look, then at most one per interval while hashing runs, then one at the end.
class DigestProgressLog {
public:
    static constexpr std::chrono::seconds interval{10};

    [[nodiscard]] bool finished() const { return finished_; }
    [[nodiscard]] std::optional<std::string> step(const std::chrono::steady_clock::time_point now, const DigestProgress& progress) {
        if (finished_) return std::nullopt;
        const auto number = [](const std::uint64_t value) { return std::to_string(value); };
        const auto megabytes = [&](const std::uint64_t bytes) { return number(bytes / 1'000'000); };
        const std::string counts = number(progress.files_done) + " of " + number(progress.files_total) + " files, "
            + megabytes(progress.bytes_done) + " of " + megabytes(progress.bytes_total) + " MB";
        if (progress.settled()) {
            finished_ = true;
            if (progress.mods == 0) return std::nullopt;
            const auto tenths = static_cast<std::uint64_t>(progress.elapsed.count() / 100);
            std::string line = "mod hashing done in " + number(tenths / 10) + "." + number(tenths % 10) + " s: " + counts + ", "
                + number(progress.files_reused) + " files reused, " + number(progress.mods) + " mods";
            if (progress.mods_failed != 0) line += ", " + number(progress.mods_failed) + " of them without a result";
            return line;
        }
        if (next_ && now < *next_) return std::nullopt;
        next_ = now + interval;
        std::string line = "mod hashing: " + counts;
        if (progress.mods_unmeasured != 0) line += " (" + number(progress.mods_unmeasured) + " mods not measured yet)";
        line += ", " + number(progress.mods_done) + " of " + number(progress.mods) + " mods done";
        if (!progress.current.empty()) line += ", now " + progress.current;
        return line;
    }

private:
    bool finished_ = false;
    std::optional<std::chrono::steady_clock::time_point> next_;
};

} // namespace eawr::mods
