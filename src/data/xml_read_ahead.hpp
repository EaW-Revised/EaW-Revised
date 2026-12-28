#pragma once
#include "xml_internal.hpp"

#include "eawr/core/load_profile.hpp"
#include "eawr/vfs/vfs.hpp"

#include <condition_variable>
#include <cstddef>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace eawr::data {

// One registry include as load_catalog consumes it. `sha256` and `document` are filled only when the file was read.
struct PreparedXml {
    core::Result<std::vector<std::byte>> bytes;
    core::Result<vfs::AssetRecord> record;
    std::string sha256;
    std::optional<core::Result<ParsedDocument>> document;
};

// Reads, hashes and parses a list of files on a few threads while the caller takes them one by one in list order, so
// everything decided from a file (definitions, diagnostics, notes) is still decided by the caller, in the listed order.
// At most four files per thread are held ahead. Without helper threads take() does the work itself.
class XmlReadAhead final {
public:
    // `threads` counts the caller. Without `parallel_reads` the files are read one at a time in list order and only the
    // hash and the parse overlap: a spinning disk loses with parallel reads.
    XmlReadAhead(const vfs::Vfs& vfs, std::vector<std::string> paths, unsigned threads, bool parallel_reads);
    ~XmlReadAhead();
    XmlReadAhead(const XmlReadAhead&) = delete;
    XmlReadAhead& operator=(const XmlReadAhead&) = delete;

    // The next file of the list; rethrows what its preparation threw.
    [[nodiscard]] PreparedXml take();

private:
    struct Slot {
        std::optional<PreparedXml> file;
        std::exception_ptr error;
        bool done{};
    };
    void work(core::load_profile::Recording* recording);
    // Held from the claim of a file to the end of its read, so reads happen in list order; owns nothing with parallel reads.
    [[nodiscard]] std::unique_lock<std::mutex> read_turn();
    // Whether sleeping helpers have enough to do again. Waking a thread can cost as much as a small file, so they are woken
    // for half a window at a time and not for every file taken.
    [[nodiscard]] bool room() const noexcept { return claimed_ + window_ / 2 <= taken_ + window_; }
    void prepare(std::size_t index, std::unique_lock<std::mutex> turn);
    [[nodiscard]] PreparedXml load(std::size_t index, std::unique_lock<std::mutex> turn);

    const vfs::Vfs& vfs_;
    const std::vector<std::string> paths_;
    const bool parallel_reads_;
    std::size_t window_{1};
    std::mutex reading_; // taken before mutex_
    std::mutex mutex_;
    std::condition_variable ready_, room_;
    std::vector<Slot> slots_;
    std::size_t claimed_{}; // the first file nobody has started
    std::size_t taken_{};
    bool stopping_{};
    std::vector<std::unique_ptr<core::load_profile::Recording>> recordings_;
    std::vector<std::thread> threads_;
};

// How many threads LoadOptions::xml_threads asks for on this machine, the caller included.
[[nodiscard]] unsigned xml_thread_count(unsigned requested) noexcept;

} // namespace eawr::data
