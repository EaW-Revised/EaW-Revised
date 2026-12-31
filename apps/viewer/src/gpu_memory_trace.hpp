#pragma once

#include "battle_memory.hpp"
#include "eawr/core/host_probe.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "settings_store.hpp"
#include "viewer_path.hpp"
#include "startup_trace.hpp"
#include "viewer_log_path.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <system_error>
#include <cstdint>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/classes/os.hpp>

namespace eawr::presentation::godot_backend {

// #2856: GPU memory samples at the points that tell a load-time footprint
// from growth: the setup screen, the battle's first frame, presented ticks
// 300 / 1800 / 18000 / 54000 (10 s, 1, 10 and 30 minutes at 30 Hz), the
// battle's release and the setup screen after it. Samples are persisted to a
// journal, so a run that never writes its report retains diagnostic history.
// Periodic records use a native file worker; console flushes stay off the frame.
// Engine counters and all Godot calls remain on the main thread.
class GpuMemoryTrace final {
public:
    struct Sample final {
        std::string label;
        double tick{-1.0};
        GodotRenderer::GpuMemory memory;
        double query_ms{}, log_ms{};
        bool console_printed{};
    };
    static constexpr std::array<double, 4> tick_marks{300.0, 1800.0, 18000.0, 54000.0};

    ~GpuMemoryTrace() { shutdown_journal(); }

    void shutdown_journal() {
        {
            std::lock_guard lock(log_mutex_);
            log_stopping_ = true;
        }
        log_ready_.notify_all();
        if (log_writer_.joinable()) log_writer_.join();
    }

    void sample(std::string label, const double tick = -1.0) {
        record(std::move(label), tick, true);
    }
    // A new battle restarts the tick marks.
    void battle_started() {
        next_mark_ = 0;
        need_.reset();
        plan_.reset();
        memory_tick_pending_ = true;
        census_tick_pending_ = true;
    }
    // What the battle being loaded is expected to need (#13663): one line now, and the real figures beside it later.
    // With a plan (the rule is on) one more: what was chosen, and why.
    void expect_battle(const BattleMemoryNeed& need, const std::optional<BattleMemoryPlan>& plan = {}) {
        need_ = need;
        plan_ = plan;
        next_mark_ = 0; // a conquest starts its battles without battle_started()
        picture_noted_ = false;
        godot::UtilityFunctions::print(godot::String(battle_memory_line(need).c_str()));
        if (plan) godot::UtilityFunctions::print(godot::String(battle_memory_line(*plan, need).c_str()));
        sample("battle_expected");
    }
    // Noted once per battle, at its first picture. The demo battle of the menu draws the same view with settings of its own, so
    // after it nothing is known. `changes`: RenderState::main_view_changes.
    [[nodiscard]] bool wants_picture() const { return need_ && !picture_noted_; }
    void picture_drawn(const std::uint64_t bytes, const std::uint64_t changes) {
        kept_picture_ = {.bytes = bytes, .changes = changes};
        picture_noted_ = true;
    }
    // Every battle of a session, right after its first picture and at whatever tick: a land battle can hold the most here, before
    // the upload memory shrinks again.
    void first_picture() const { print_real("first"); }
    [[nodiscard]] std::uint64_t kept_picture(const std::uint64_t changes) const { return kept_picture_.reusable(changes); }
    void forget_picture() { kept_picture_ = {}; }
    // Godot frees released resources a few frames later; sample again once the setup
    // screen has drawn `settle_frames` frames after the battle went.
    static constexpr std::uint32_t settle_frames = 30;
    void battle_released() {
        sample("battle_released");
        settle_ = settle_frames;
    }
    void setup_frame() {
        if (settle_ != 0 && --settle_ == 0) sample("setup_settled");
    }
    void at_tick(const double tick) {
        if (census_tick_pending_ && tick >= 600.0) {
            // A direct start never calls battle_started(), so pending starts true (like the tick-1200 mark)
            // and the census switch is read once, here.
            census_tick_pending_ = false;
            if (GodotRenderer::texture_census_enabled()) startup_trace.memory_tick_600();
        }
        if (memory_tick_pending_ && tick >= 1200.0) {
            memory_tick_pending_ = false;
            startup_trace.memory_tick_1200();
        }
        while (next_mark_ < tick_marks.size() && tick >= tick_marks[next_mark_]) {
            record("battle_tick_" + std::to_string(static_cast<std::uint64_t>(tick_marks[next_mark_])), tick, false);
            // Twice: heat effects and what flies in later make a battle grow after its first seconds.
            if (next_mark_ <= 1) print_real(std::to_string(static_cast<std::uint64_t>(tick_marks[next_mark_])));
            ++next_mark_;
        }
    }
    void write(std::ostream& output) const {
        bool journal_failed;
        {
            std::unique_lock lock(log_mutex_);
            log_ready_.wait(lock, [this] { return log_queue_.empty() && !log_active_; });
            journal_failed = log_failed_;
        }
        output << "  \"gpu_memory\":{\"units\":\"bytes\",\"journal_path\":" << quoted(log_path_text_)
               << ",\"journal_failed\":" << (journal_failed ? "true" : "false") << ",\"current\":"
               << json(Sample{"report", -1.0, GodotRenderer::gpu_memory(), 0.0, 0.0, false}) << ",\"expected\":";
        if (need_) {
            output << "{\"card_bytes\":" << need_->card_bytes << ",\"in_use_bytes\":" << need_->in_use_bytes
                   << ",\"reused_bytes\":" << need_->reused_bytes << ",\"target_bytes\":" << need_->target_bytes << ",\"engine_bytes\":" << need_->engine_bytes << ",\"textures\":" << need_->files.textures
                   << ",\"texture_bytes\":" << need_->files.texture_bytes << ",\"models\":" << need_->files.models
                   << ",\"model_bytes\":" << need_->files.model_bytes << ",\"total_bytes\":" << need_->total() << '}';
        } else output << "null";
        output << ",\"chosen\":";
        if (plan_) {
            output << "{\"overflow_bytes\":" << plan_->overflow_bytes << ",\"texture_drop\":" << plan_->texture_drop
                   << ",\"fits_card\":" << (plan_->fits_card ? "true" : "false") << ",\"needed_bytes\":" << plan_->needed_bytes << '}';
        } else output << "null";
        output << ",\"samples\":[";
        for (std::size_t i = 0; i < samples_.size(); ++i) output << (i ? "," : "") << json(samples_[i]);
        output << "]},\n";
    }

private:
    bool memory_tick_pending_{true};
    bool census_tick_pending_{true};
    void ensure_journal() {
        if (!log_path_text_.empty()) return;
        auto* os = godot::OS::get_singleton();
        const auto arguments = os->get_cmdline_user_args();
        for (std::int64_t index = 0; index + 1 < arguments.size(); ++index) {
            if (godot::String(arguments[index]) == godot::String("--eawr-report")) {
                log_path_text_ = std::string(godot::String(arguments[index + 1]).utf8().get_data()) + ".gpu-memory.jsonl";
                break;
            }
        }
        if (log_path_text_.empty()) {
            log_path_text_ = std::string(os->get_user_data_dir().utf8().get_data())
                + "/logs/gpu-memory-" + std::to_string(os->get_process_id()) + ".jsonl";
        }
        log_path_ = ViewerPath(log_path_text_).native();
        godot::UtilityFunctions::print("EAWR GPU memory journal: ", viewer_log_path(log_path_text_));
        try {
            log_writer_ = std::thread([this] { journal_loop(); });
        } catch (const std::system_error&) {
            std::lock_guard lock(log_mutex_);
            log_failed_ = true;
        }
    }

    // The real figures beside what was expected. Read anew: past 64 samples none are added.
    void print_real(const std::string& tick) const {
        if (!need_) return;
        const auto memory = GodotRenderer::gpu_memory();
        const auto mib = [](const std::uint64_t bytes) { return std::to_string((bytes + (1U << 19U)) >> 20U); };
        godot::UtilityFunctions::print(godot::String(("EAWR battle memory, real (MiB): tick=" + tick + " textures="
            + mib(memory.textures.live_bytes) + " meshes=" + mib(memory.meshes.live_bytes) + " total="
            + mib(memory.device_total) + " taken_on_card=" + mib(memory.blocks_taken) + " expected=" + mib(need_->total())).c_str()));
    }

    void record(std::string label, const double tick, const bool console) {
        if (samples_.size() >= 64) return;
        ensure_journal();
        using Clock = std::chrono::steady_clock;
        const auto query_start = Clock::now();
        auto memory = GodotRenderer::gpu_memory();
        const double query_ms = std::chrono::duration<double, std::milli>(Clock::now() - query_start).count();
        samples_.push_back({std::move(label), tick, std::move(memory), query_ms, 0.0, console});
        const auto log_start = Clock::now();
        const std::string line = json(samples_.back(), false);
        if (log_writer_.joinable()) {
            {
                std::lock_guard lock(log_mutex_);
                if (!log_stopping_) log_queue_.push_back(line);
            }
            log_ready_.notify_one();
        }
        if (console) {
            godot::UtilityFunctions::print(godot::String::utf8(("EAWR gpu memory " + line).c_str()));
        }
        samples_.back().log_ms = std::chrono::duration<double, std::milli>(Clock::now() - log_start).count();
    }

    // Native I/O only: no engine objects, GPU queries, or mutable samples cross
    // the thread boundary. The queue is bounded by the existing 64-record cap.
    void journal_loop() {
        try {
            std::error_code error;
            if (!log_path_.parent_path().empty()) std::filesystem::create_directories(log_path_.parent_path(), error);
            std::ofstream output(log_path_, std::ios::binary | std::ios::trunc);
            {
                std::lock_guard lock(log_mutex_);
                log_failed_ = static_cast<bool>(error) || !output;
            }
            for (;;) {
                std::string line;
                {
                    std::unique_lock lock(log_mutex_);
                    log_ready_.wait(lock, [this] { return log_stopping_ || !log_queue_.empty(); });
                    if (log_queue_.empty()) break;
                    line = std::move(log_queue_.front());
                    log_queue_.pop_front();
                    log_active_ = true;
                }
                output << line << '\n';
                output.flush();
                {
                    std::lock_guard lock(log_mutex_);
                    log_failed_ = log_failed_ || !output;
                    log_active_ = false;
                }
                log_ready_.notify_all();
            }
        } catch (...) {
            {
                std::lock_guard lock(log_mutex_);
                log_failed_ = true;
                log_stopping_ = true;
                log_active_ = false;
                log_queue_.clear();
            }
            log_ready_.notify_all();
        }
    }

    [[nodiscard]] static std::string quoted(const std::string& text) {
        std::string result{"\""};
        for (const char raw : text) {
            const auto c = static_cast<unsigned char>(raw);
            if (c == '"' || c == '\\') result += '\\';
            if (c < 0x20) {
                constexpr char hex[] = "0123456789abcdef";
                result += "\\u00";
                result += hex[c >> 4];
                result += hex[c & 15];
            } else result += static_cast<char>(c);
        }
        return result + '"';
    }

    [[nodiscard]] static std::string json(const GodotRenderer::GpuMemoryCategory& item) {
        std::ostringstream output;
        output << "{\"live\":" << item.live << ",\"live_bytes\":" << item.live_bytes << ",\"unique\":" << item.unique
               << ",\"unique_bytes\":" << item.unique_bytes << ",\"duplicate_bytes\":"
               << item.live_bytes - item.unique_bytes << ",\"compressed_bytes\":" << item.compressed_bytes
               << ",\"uncompressed_bytes\":" << item.uncompressed_bytes << ",\"uploads\":" << item.uploads
               << ",\"reuses\":" << item.reuses << '}';
        return output.str();
    }
    [[nodiscard]] static std::string json(const GodotRenderer::TextureBudgetFacts& budget) {
        std::ostringstream output;
        std::string source;
        for (const char c : budget.source) {
            if (c == '"' || c == '\\') source += '\\';
            if (static_cast<unsigned char>(c) >= 0x20) source += c;
        }
        output << "{\"constrained\":" << (budget.constrained ? "true" : "false")
               << ",\"device_bytes\":" << budget.device_bytes << ",\"source\":\"" << source
               << "\",\"texture_budget\":" << budget.texture_budget << ",\"other_bytes\":" << budget.other_bytes
               << ",\"resident_bytes\":"
               << budget.resident_bytes << ",\"mip_drop\":" << budget.drop << ",\"mip_drop_floor\":"
               << budget.minimum_drop << ",\"downsized\":" << budget.downsized << ",\"over_budget\":"
               << budget.over_budget << ",\"rebuild_failures\":" << budget.rebuild_failures;
        if (budget.keeps_loaded)
            output << ",\"overflow_bytes\":" << budget.overflow_bytes << ",\"planned_drop\":" << budget.planned_drop;
        output << '}';
        return output.str();
    }
    [[nodiscard]] static std::string json(const Sample& sample, const bool timings = true) {
        const GodotRenderer::GpuMemory& memory = sample.memory;
        std::ostringstream output;
        output << "{\"label\":\"" << sample.label << "\",\"tick\":" << sample.tick
               << ",\"device\":{\"textures\":" << memory.device_textures << ",\"buffers\":" << memory.device_buffers
               << ",\"total\":" << memory.device_total << "},\"blocks\":{\"used\":" << memory.blocks_used
               << ",\"taken\":" << memory.blocks_taken << ",\"taken_system\":" << memory.blocks_taken_system
               << "},\"textures\":" << json(memory.textures)
               << ",\"texture_arrays\":" << json(memory.texture_arrays) << ",\"meshes\":" << json(memory.meshes)
               << ",\"budget\":" << json(memory.budget)
               << ",\"residency\":{\"deferred\":" << memory.deferred << ",\"admissions\":" << memory.admissions
               << ",\"evictions\":" << memory.evictions << ",\"dormant\":" << memory.dormant
               << ",\"admission_failures\":" << memory.admission_failures << "}"
               << ",\"console_printed\":" << (sample.console_printed ? "true" : "false");
        if (timings) output << ",\"cost_ms\":{\"query\":" << sample.query_ms << ",\"log\":" << sample.log_ms << '}';
        output << '}';
        return output.str();
    }

    std::vector<Sample> samples_;
    std::optional<BattleMemoryNeed> need_;
    std::optional<BattleMemoryPlan> plan_;
    KeptBattlePicture kept_picture_;
    bool picture_noted_{};
    std::size_t next_mark_{};
    std::uint32_t settle_{};
    std::string log_path_text_;
    std::filesystem::path log_path_;
    mutable std::mutex log_mutex_;
    mutable std::condition_variable log_ready_;
    std::deque<std::string> log_queue_;
    bool log_stopping_{}, log_active_{}, log_failed_{};
    std::thread log_writer_;
};
inline GpuMemoryTrace gpu_memory_trace;

// What main memory may hold as things are now: by the switch or the player's option, and by how much of it is free.
[[nodiscard]] inline std::uint64_t battle_overflow_now() {
    const auto* settings = ActiveSettings::get();
    return battle_overflow_bytes(
        battle_overflow_limit(battle_overflow_switch(), settings != nullptr && settings->video.system_memory_textures),
        core::host::available_memory_bytes());
}

// Between battles (#13663): full detail again, and what main memory may hold by what is free now.
inline void rest_battle_memory() {
    if (GodotRenderer::memory_rule())
        GodotRenderer::plan_battle_memory(battle_overflow_now(), 0);
}

// Held by the battle that chose: however it ends, also cancelled, refused or on the way back to the galaxy, the choice ends too.
struct BattleMemoryHold final {
    bool chosen{};
    BattleMemoryHold() = default;
    BattleMemoryHold(const BattleMemoryHold&) = delete;
    BattleMemoryHold& operator=(const BattleMemoryHold&) = delete;
    ~BattleMemoryHold() { if (chosen) rest_battle_memory(); }
};

} // namespace eawr::presentation::godot_backend
