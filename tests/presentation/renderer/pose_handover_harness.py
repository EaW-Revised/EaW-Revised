"""Runs the live hook's own lines around the late pose handover: every way a frame can end while particles still run."""

HARNESS = r'''
#include "eawr/presentation/space/held_poses.hpp"
#include <atomic>
#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
using Log = std::vector<std::string>;
Log events; // main thread only
namespace core {
struct Diagnostic { std::string code, message, logical_path; std::optional<int> line, column, source_id; };
std::string format_diagnostic(const Diagnostic& error) { return error.message; }
template<class T> class Result {
public:
    static Result success(T value) { Result r; r.value_ = std::move(value); return r; }
    static Result failure(Diagnostic error) { Result r; r.error_ = std::move(error); return r; }
    explicit operator bool() const { return value_.has_value(); }
    T& value() { return *value_; }
    const Diagnostic& error() const { return error_; }
private:
    std::optional<T> value_; Diagnostic error_;
};
}
namespace sim { using EntityId = std::uint64_t; using AssetId = std::uint64_t; }
struct Lane {
    std::thread thread; std::atomic<bool> release{}, latched{}, saw_latches{};
    // The job reads the latches at the last moment it can: just before the join lets it end.
    void kick() { release = false; thread = std::thread([this] { while (!release) std::this_thread::yield(); saw_latches = latched.load(); }); }
    bool in_flight() const { return thread.joinable(); }
    void join() { if (!in_flight()) return; release = true; thread.join(); events.push_back("join"); }
    ~Lane() { if (in_flight()) { release = true; thread.join(); } }
};
struct ParticleLatches {
    Lane& lane;
    explicit ParticleLatches(Lane& owner) : lane(owner) { lane.latched = true; }
    void clear() { if (lane.latched.exchange(false)) events.push_back("clear"); }
    ~ParticleLatches() { clear(); }
};
struct GodotRenderer {
    using PreparedSkinPose = int;
    Lane* lane{}; bool throw_on_upload{}; sim::EntityId refuse{}; unsigned uploads_beside_lane{};
    std::vector<int> uploads;
    core::Result<int> set_prepared_skin_pose(sim::EntityId entity, sim::AssetId, const PreparedSkinPose& pose) {
        if (throw_on_upload) throw std::runtime_error("injected publication failure");
        if (entity == refuse) return core::Result<int>::failure({"", "bone count", {}, {}, {}, {}});
        if (lane->in_flight()) ++uploads_beside_lane;
        uploads.push_back(pose); return core::Result<int>::success(0);
    }
};
struct SpacePopulation {
    eawr::presentation::space::HeldPoses<sim::EntityId, sim::AssetId, int> held_poses_;
    std::string failure_;
    const std::string& failure() const { return failure_; }
    void hold_live_poses(bool on) noexcept { held_poses_.hold(on); }
    void drop_held_poses() noexcept { held_poses_.drop(); }
    bool send_held_poses(GodotRenderer&);
};
__SEND__
struct SpaceLiveUpdate {
    bool quit{}; std::optional<std::string> capture_suffix, error; std::function<void()> finish;
};
struct Battle { bool latest{true}; };
struct LiveSession {
    bool lan{true}, throws{}, fails{};
    Battle battle; SpaceLiveUpdate next;
    core::Result<SpaceLiveUpdate> frame(SpacePopulation& population, GodotRenderer&, double) {
        for (int pose = 1; pose <= 3; ++pose) assert(population.held_poses_.take(10U + pose % 2, 100, pose));
        if (throws) throw std::runtime_error("injected frame failure");
        if (fails) return core::Result<SpaceLiveUpdate>::failure({"EAWR-VIEWER-LIVE-SESSION", "frame failed", {}, {}, {}, {}});
        return core::Result<SpaceLiveUpdate>::success(next);
    }
    core::Diagnostic frame_failure(std::string message) const {
        if (lan) events.push_back("battle-end");
        return {"EAWR-VIEWER-LIVE-SESSION", std::move(message), {}, {}, {}, {}};
    }
};
struct FrameTimer { explicit FrameTimer(double*, bool = false) {} void finish() {} };
struct UnitEmitters {
    bool fail{}, async{}, pending{}; std::string message{"emitter failed"};
    bool frame() { if (fail) return false; pending = async; return true; }
    void set_async_final(bool) {}
    bool final_pending() const { return pending; }
    bool finish_frame(const SpacePopulation&) { if (pending) events.push_back("finish"); pending = false; return true; }
    const std::string& failure() const { return message; }
};
struct Workers { unsigned count() const { return 4; } };
struct MapState { Workers workers; Workers* particle_workers{&workers}; bool perf_trace{}; double emitter_frame_ms{}; };
struct Frame {
    // Declared first: outlives the latches, as the owner of the lane does.
    Lane lane; SpacePopulation scene; GodotRenderer renderer; LiveSession session; UnitEmitters units; MapState state;
    bool use_lane{true}, window_throws{};
    Frame() { renderer.lane = &lane; events.clear(); }
    core::Result<SpaceLiveUpdate> run() {
        SpacePopulation* const population = &scene; LiveSession* const live_session = &session;
        UnitEmitters* const emitters = &units; MapState* const map_state = &state; const double delta = 0;
__HOLD__
        const auto& battle = live_session->battle;
        const auto window = [&](bool) -> bool { if (window_throws) throw std::runtime_error("injected window failure"); return false; };
__EARLY__
        const auto latches = std::make_shared<ParticleLatches>(lane);
        const auto emitter_frame = [emitters] { return emitters->frame(); };
        const bool on_lane = use_lane;
        if (on_lane) lane.kick();
__INLINE__
        const auto settle_lane = [this] { lane.join(); };
__HANDOVER__
        static_cast<void>(combat_owed);
        auto finish_lane = [latches, settle_lane] { settle_lane(); latches->clear(); };
        auto finish = [latches, emitters, population] { static_cast<void>(emitters->finish_frame(*population)); latches->clear(); };
__OWNED__
        if (on_lane) finish_lane(); else finish();
        return update;
    }
    // Nothing of the frame is left: no pose waits, the next one goes straight to the renderer, no job runs.
    void check_clean() { assert(scene.held_poses_.empty() && !scene.held_poses_.take(1, 1, 1) && !lane.in_flight() && !units.pending); }
    std::string thrown() {
        try { static_cast<void>(run()); } catch (const std::runtime_error& error) { return error.what(); }
        return {};
    }
};
int main() {
    { // The normal frame: all poses in order while the lane runs, and the view's finish joins.
        Frame f; auto update = f.run();
        assert(update && update.value().finish && events.empty() && f.lane.in_flight());
        assert((f.renderer.uploads == std::vector<int>{1, 2, 3}) && f.renderer.uploads_beside_lane == 3);
        update.value().finish(); assert((events == Log{"join", "clear"}) && f.lane.saw_latches); f.check_clean();
    }
    { // A throw from the renderer: the lane ends before its latches clear, and the error is the renderer's.
        Frame f; f.renderer.throw_on_upload = true;
        assert(f.thrown() == "injected publication failure");
        assert((events == Log{"join", "clear"}) && f.lane.saw_latches); f.check_clean();
    }
    { // The same with the emitters' last batch on the workers instead of a lane.
        Frame f; f.use_lane = false; f.units.async = true; f.renderer.throw_on_upload = true;
        assert(f.thrown() == "injected publication failure");
        assert((events == Log{"finish", "clear"})); f.check_clean();
    }
    { // The work beside the lane throws after the poses went out.
        Frame f; f.window_throws = true;
        assert(f.thrown() == "injected window failure" && f.renderer.uploads.size() == 3);
        assert((events == Log{"join", "clear"}) && f.lane.saw_latches); f.check_clean();
    }
    for (const bool lane : {true, false}) { // A refused pose: joined first, then the network battle's end is logged.
        Frame f; f.use_lane = lane; f.units.async = !lane; f.renderer.refuse = 11;
        const auto update = f.run();
        assert(!update && update.error().code == "EAWR-VIEWER-LIVE-SESSION");
        assert(update.error().message.find("bone count") != std::string::npos);
        assert((events == Log{lane ? "join" : "finish", "battle-end", "clear"})); f.check_clean();
    }
    { // A capture frame joins before the poses go out.
        Frame f; f.session.next.capture_suffix = "x"; auto update = f.run();
        assert(update && !update.value().finish && f.renderer.uploads.size() == 3 && f.renderer.uploads_beside_lane == 0);
        assert((events == Log{"join", "clear"})); f.check_clean();
    }
    { // The emitters fail inline: their error stays, and none of the frame's poses waits for another frame.
        Frame f; f.use_lane = false; f.units.fail = true;
        const auto update = f.run();
        assert(!update && update.error().code == "EAWR-VIEWER-UNIT-EMITTERS" && update.error().message == "emitter failed");
        assert(f.renderer.uploads.empty() && (events == Log{"clear"})); f.check_clean();
    }
    { // The session's frame throws while poses are held.
        Frame f; f.session.throws = true;
        assert(f.thrown() == "injected frame failure" && f.renderer.uploads.empty() && events.empty()); f.check_clean();
    }
    { // A failed frame hands over what it posed and keeps its own error, also when the renderer refuses.
        for (const sim::EntityId refuse : {0, 11}) {
            Frame f; f.session.fails = true; f.renderer.refuse = refuse;
            const auto update = f.run();
            assert(!update && update.error().message == "frame failed" && events.empty());
            assert(f.renderer.uploads.size() == (refuse ? 0U : 3U)); f.check_clean();
        }
    }
    { // No battle frame yet: a refused pose ends the battle like any other.
        Frame f; f.session.battle.latest = false; f.renderer.refuse = 10;
        const auto update = f.run();
        assert(!update && (events == Log{"battle-end"}) && (f.renderer.uploads == std::vector<int>{1})); f.check_clean();
    }
}
'''


def slices(source: str, send: str) -> dict[str, str]:
    """The hook's own lines, in the order they stand in; a marker that is gone or moved fails here."""
    def cut(start: str, end: str, after: int, keep_end: bool = False) -> tuple[str, int]:
        begin = source.index(start, after)
        stop = source.index(end, begin)
        return source[begin:stop + (len(end) if keep_end else 0)], stop
    hold, at = cut('struct PoseHold final {', 'population->hold_live_poses(false);', 0, True)
    early, at = cut('if (!update || update.value().error || !battle.latest) {', '// The ability clicks are taken', at)
    source.index('const auto latches = std::make_shared<ParticleLatches>(', at)  # so the latches outlive the guard below
    inline, at = cut('if (!on_lane) {', 'particle_since(particle_start);', at)
    handover, at = cut('struct UnfinishedParticles final {', 'const bool combat_owed = window(true);', at, True)
    owned, at = cut('if (pending) {', 'if (auto finished = on_lane ?', at)
    return {'__SEND__': send, '__HOLD__': hold, '__EARLY__': early, '__INLINE__': inline,
            '__HANDOVER__': handover, '__OWNED__': owned}
