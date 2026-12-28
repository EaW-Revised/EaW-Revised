#include "xml_read_ahead.hpp"

#include <algorithm>
#include <exception>
#include <utility>

namespace eawr::data {

namespace profile = core::load_profile;

unsigned xml_thread_count(const unsigned requested) noexcept {
    return requested != 0 ? requested : std::clamp(std::thread::hardware_concurrency(), 1U, 8U);
}

XmlReadAhead::XmlReadAhead(const vfs::Vfs& vfs, std::vector<std::string> paths, const unsigned threads,
                           const bool parallel_reads)
    : vfs_(vfs), paths_(std::move(paths)), parallel_reads_(parallel_reads), slots_(paths_.size()) {
    const auto helpers = std::min<std::size_t>(threads > 1 ? threads - 1 : 0, paths_.empty() ? 0 : paths_.size() - 1);
    window_ = 4 * (helpers + 1);
    // A recorder belongs to one thread, so each helper gets its own; the destructor adds them to the caller's. Made before
    // any thread runs: a constructor that throws later would leave one without an owner.
    if (profile::active != nullptr)
        for (std::size_t i = 0; i < helpers; ++i) recordings_.push_back(std::make_unique<profile::Recording>());
    threads_.reserve(helpers);
    for (std::size_t i = 0; i < helpers; ++i) {
        try {
            threads_.emplace_back([this, recording = recordings_.empty() ? nullptr : recordings_[i].get()] { work(recording); });
        } catch (const std::exception&) {
            break; // no more threads to be had: the ones that run, or the caller, do the rest
        }
    }
}

XmlReadAhead::~XmlReadAhead() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    room_.notify_all();
    for (auto& thread : threads_) thread.join();
    if (profile::active == nullptr) return;
    try {
        for (const auto& recording : recordings_) profile::merge(*profile::active, *recording);
    } catch (...) {
        // A report that cannot grow lacks these timings; the load itself is complete.
    }
}

std::unique_lock<std::mutex> XmlReadAhead::read_turn() {
    return parallel_reads_ ? std::unique_lock<std::mutex>() : std::unique_lock(reading_);
}

PreparedXml XmlReadAhead::take() {
    const auto index = taken_; // only this thread writes it
    const auto unclaimed = [&] {
        const std::lock_guard lock(mutex_);
        return claimed_ == index;
    };
    if (unclaimed()) {
        auto turn = read_turn();
        std::unique_lock lock(mutex_);
        if (claimed_ == index) { // a helper may have claimed it while this thread waited for its turn
            ++claimed_;
            lock.unlock();
            prepare(index, std::move(turn));
        }
    }
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [&] { return slots_[index].done; });
    auto slot = std::move(slots_[index]);
    slots_[index] = Slot{};
    ++taken_;
    const bool wake = claimed_ != paths_.size() && room();
    lock.unlock();
    if (wake) room_.notify_all();
    if (slot.error) std::rethrow_exception(slot.error);
    return std::move(*slot.file);
}

void XmlReadAhead::work(profile::Recording* const recording) {
    profile::active = recording;
    while (true) {
        auto turn = read_turn();
        std::unique_lock lock(mutex_);
        if (stopping_ || claimed_ == paths_.size()) return;
        if (claimed_ >= taken_ + window_) {
            if (turn.owns_lock()) turn.unlock(); // the caller may need it
            room_.wait(lock, [&] { return stopping_ || claimed_ == paths_.size() || room(); });
            continue;
        }
        const auto index = claimed_++;
        lock.unlock();
        prepare(index, std::move(turn));
    }
}

void XmlReadAhead::prepare(const std::size_t index, std::unique_lock<std::mutex> turn) {
    Slot result;
    try {
        result.file.emplace(load(index, std::move(turn)));
    } catch (...) {
        result.error = std::current_exception();
    }
    result.done = true;
    {
        const std::lock_guard lock(mutex_);
        slots_[index] = std::move(result);
    }
    ready_.notify_one();
}

PreparedXml XmlReadAhead::load(const std::size_t index, std::unique_lock<std::mutex> turn) {
    const auto& path = paths_[index];
    auto file = [&] {
        const profile::Scope read_scope(profile::Phase::xml_include_read);
        auto bytes = vfs_.open(path);
        auto record = vfs_.stat(path);
        return PreparedXml{std::move(bytes), std::move(record), {}, std::nullopt};
    }();
    if (turn.owns_lock()) turn.unlock();
    if (!file.bytes || !file.record) return file;
    const profile::LayerScope layer_timer(file.record.value().layer_id, profile::LayerKind::registry_ahead);
    {
        const profile::Scope hash_scope(profile::Phase::xml_input_hash);
        file.sha256 = input_hash(file.bytes.value());
    }
    file.document.emplace(parse_document(file.bytes.value(), file.record.value()));
    return file;
}

} // namespace eawr::data
