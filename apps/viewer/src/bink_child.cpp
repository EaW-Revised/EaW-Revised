#include "bink_child.hpp"
#include "ui/bink_protocol.hpp"
#include "../../../src/presentation/shader_stage/child_start.hpp"
#include "../../../src/presentation/shader_stage/role_switch.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace {
namespace helper = eawr::presentation::shader_runtime::helper;
using Outcome = helper::ChildStart::Outcome;
constexpr std::size_t helper_memory = 1024U * 1024U * 1024U;
// Like the translator's helper (SHP-05): a short first try, then one more within the same limit.
constexpr std::chrono::milliseconds first_try{5000}, start_limit{20000};
// One film is opened on one thread, so each film has its own reason and none can show the reason of another.
thread_local std::string open_problem;
bool refuse(std::string why) {
    open_problem = std::move(why);
    return false;
}
class Child final : public BinkDecoder {
public:
    explicit Child(std::shared_ptr<std::atomic_bool> cancelled) : cancelled_(std::move(cancelled)) {
        wchar_t value[2]{};
        trace_ = GetEnvironmentVariableW(L"EAWR_BINK_TRACE", value, 2) == 1 && value[0] == L'1';
    }
    bool start(const std::filesystem::path& program, const std::string& role_build, const std::filesystem::path& root,
               std::vector<std::byte> source, const BinkMetadata& metadata) {
        if (source.size() > std::numeric_limits<std::uint32_t>::max()) return false;
        std::error_code ec;
        const auto game = std::filesystem::canonical(root, ec);
        if (ec || !game.is_absolute()) return false;
        std::filesystem::path dll;
        for (const auto& candidate : {game / L"corruption" / L"bink2w64.dll", game / L"GameData" / L"bink2w64.dll"}) {
            auto resolved = std::filesystem::canonical(candidate, ec);
            if (ec) { ec.clear(); continue; }
            auto rel = resolved.lexically_relative(game);
            if (rel.empty() || *rel.begin() == L".." || rel.is_absolute()) continue;
            dll = std::move(resolved); break;
        }
        if (dll.empty()) return refuse("the game has no Bink library");
        if (!program.is_absolute() || !std::filesystem::is_regular_file(program, ec)) return refuse("the film program is missing");
        const auto output = static_cast<std::uint64_t>(metadata.width) * metadata.height * 4;
        const std::uint32_t audio_slot = bink_audio_slot(metadata);
        const std::uint64_t length = audio_slot != 0 ? bink_audio_offset(source.size(), output) + audio_slot
                                                      : sizeof(BinkExchange) + static_cast<std::uint64_t>(source.size()) + output;
        if (length > bink_memory_budget + sizeof(BinkExchange) || length > std::numeric_limits<DWORD>::max()) return false;
        BinkExchange first;
        const auto source_size = source.size();
        first.source_size = static_cast<std::uint32_t>(source_size);
        first.audio_slot = audio_slot;
        helper::ChildPlan plan{.program = program.native(), .role_build = role_build, .role = helper::role_film, .argument = dll.native(),
            .shared_bytes = length, .memory_bytes = helper_memory, .head = {}, .body = {}};
        plan.head.resize(sizeof(first));
        std::memcpy(plan.head.data(), &first, sizeof(first));
        plan.body = std::make_shared<const std::vector<std::byte>>(std::move(source));
        auto started = helper::start_child(plan, first_try, cancelled_.get(), child_);
        if (started.outcome == Outcome::timed_out)
            started = helper::start_child(plan, start_limit - first_try, cancelled_.get(), child_);
        if (started.outcome != Outcome::started) return refuse("the film program did not start (" + outcome_name(started.outcome) + " "
            + started.step + ", Windows error " + std::to_string(started.code) + ")");
        exchange_ = static_cast<BinkExchange*>(child_.shared);
        if (!wait() || exchange_->status == 2) return refuse("the film program " + ending());
        if (exchange_->status != 1 || exchange_->width != metadata.width || exchange_->height != metadata.height
            || exchange_->frames != metadata.frames || exchange_->rate_numerator != metadata.rate_numerator
            || exchange_->rate_denominator != metadata.rate_denominator || exchange_->output_size != output)
            return refuse("the film program describes another film");
        metadata_ = metadata; source_size_ = source_size;
        // #9022: audio only when the child opened track 0 with the header's own format and a bound
        // inside our slot; anything else plays the picture silently.
        const std::uint32_t audio_max = exchange_->audio_max; // read once: the child can still write to the mapping
        audio_ = exchange_->audio_channels != 0;
        if (audio_ && (exchange_->audio_rate != metadata.audio_rate || exchange_->audio_bits != 16
                || exchange_->audio_channels != metadata.audio_channels || audio_max == 0
                || audio_max > audio_slot)) audio_ = false;
        audio_note_ = metadata.audio_tracks != 0 && !audio_;
        audio_max_ = audio_ ? audio_max : 0;
        return true;
    }
    bool next(BinkFrame& frame) override {
        // The child can still write to the mapping, so its sizes are only compared with ours, never used to copy.
        const auto output = static_cast<std::uint64_t>(metadata_.width) * metadata_.height * 4;
        exchange_->status = 0; exchange_->command = 1;
        if (!SetEvent(child_.request.get()) || !wait() || exchange_->status != 1
            || exchange_->output_size != output
            || exchange_->width != metadata_.width || exchange_->height != metadata_.height
            || exchange_->rate_numerator != metadata_.rate_numerator
            || exchange_->rate_denominator != metadata_.rate_denominator) return false;
        frame.width = metadata_.width; frame.height = metadata_.height;
        frame.rate_numerator = metadata_.rate_numerator; frame.rate_denominator = metadata_.rate_denominator;
        frame.total_frames = metadata_.frames;
        frame.selected_frame = exchange_->selected_frame; // a play-once movie ends on it (movie_player)
        if (trace_) {
            for (std::size_t i = 0; i < 3; ++i) frame.trace_first[i] = exchange_->trace_first[i];
            frame.trace_last = exchange_->trace_last;
        }
        const auto* begin = reinterpret_cast<const std::uint8_t*>(exchange_ + 1) + source_size_;
        frame.rgba.assign(begin, begin + output);
        frame.pcm.clear();
        if (audio_) {
            const std::uint32_t bytes = exchange_->audio_size;
            if (bytes > audio_max_ || bytes % (metadata_.audio_channels * 2U) != 0) return false;
            frame.audio_rate = metadata_.audio_rate; frame.audio_channels = metadata_.audio_channels;
            frame.pcm.resize(bytes / 2U);
            const auto* slot = reinterpret_cast<const std::uint8_t*>(exchange_) + bink_audio_offset(source_size_, output);
            if (bytes != 0) std::memcpy(frame.pcm.data(), slot, bytes);
        }
        frame.audio_unavailable = audio_note_;
        return true;
    }
private:
    static std::string outcome_name(const Outcome outcome) {
        switch (outcome) {
        case Outcome::started: return "started";
        case Outcome::missing: return "missing";
        case Outcome::other_build: return "of another version";
        case Outcome::failed: return "failed at";
        case Outcome::timed_out: return "over the time limit";
        case Outcome::cancelled: return "cancelled";
        case Outcome::busy: return "earlier starts still held";
        case Outcome::no_module: return "module";
        case Outcome::no_thread: return "thread";
        }
        return "unknown";
    }
    // How the first answer went wrong. The program says that it cannot play the film and then ends with a number for the reason.
    std::string ending() const {
        if (WaitForSingleObject(child_.process.get(), 200) != WAIT_OBJECT_0) return "gave no answer in time";
        DWORD code{};
        GetExitCodeProcess(child_.process.get(), &code);
        return "ended with " + std::to_string(code);
    }
    bool wait() const {
        const std::array<HANDLE, 2> handles{child_.response.get(), child_.process.get()};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!cancelled_->load() && std::chrono::steady_clock::now() < deadline) {
            const auto result = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, 25);
            if (result == WAIT_OBJECT_0) return true;
            if (result != WAIT_TIMEOUT) return false;
        }
        return false;
    }
    helper::Child child_;
    BinkExchange* exchange_{}; // in the helper's shared memory
    BinkMetadata metadata_{};
    std::size_t source_size_{};
    std::uint32_t audio_max_{};
    bool trace_{}, audio_{}, audio_note_{};
    std::shared_ptr<std::atomic_bool> cancelled_;
};
}
std::unique_ptr<BinkDecoder> open_bink_child(const std::filesystem::path& program, const std::string& role_build,
    const std::filesystem::path& game_root, std::vector<std::byte> source,
    std::shared_ptr<std::atomic_bool> cancelled) {
    open_problem.clear();
    BinkMetadata metadata;
    if (!admit_bink(source, bink_memory_budget, metadata)) return {};
    auto child = std::make_unique<Child>(std::move(cancelled));
    if (!child->start(program, role_build, game_root, std::move(source), metadata)) return {};
    return child;
}
std::string take_bink_child_problem() {
    return std::exchange(open_problem, {});
}
} // namespace eawr::presentation::godot_backend
#else
namespace eawr::presentation::godot_backend {
std::string take_bink_child_problem() { return {}; }
std::unique_ptr<BinkDecoder> open_bink_child(const std::filesystem::path&, const std::string&,
    const std::filesystem::path&, std::vector<std::byte>, std::shared_ptr<std::atomic_bool>) { return {}; }
}
#endif
