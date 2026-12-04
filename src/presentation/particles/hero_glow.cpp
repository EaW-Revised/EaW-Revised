#include "eawr/presentation/particles/hero_glow.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace eawr::presentation::particles {
namespace {

// The effect advances in steps no longer than a logical frame's worth, so a long gap does not change its shape.
constexpr double max_step_seconds = 1.0 / 30.0;
// A bound on one update's catch-up (a hidden or throttled window); the effect is a loop of seconds, not a record.
constexpr double max_catch_up_seconds = 1.0;
constexpr std::size_t max_particles = 256;

// The tray looks at the effect straight on: the particle basis' right and up are the screen's.
CameraFrame tray_camera() {
    CameraFrame camera;
    camera.position = {0.0F, -1000.0F, 0.0F};
    camera.right = {1.0F, 0.0F, 0.0F};
    camera.up = {0.0F, 0.0F, 1.0F};
    return camera;
}

} // namespace

class HeroGlow::Backend final : public RenderBackend {
public:
    std::uint64_t create_emitter(const EmitterRenderPlan& plan) override {
        const std::uint64_t id = next_++;
        Entry entry;
        entry.slot = building_slot_;
        entry.texture = plan.texture;
        entry.blend = plan.blend;
        entries_.emplace(id, std::move(entry));
        return id;
    }
    void update_emitter(const std::uint64_t resource, const VertexStream& stream) override {
        const auto found = entries_.find(resource);
        if (found == entries_.end()) return;
        found->second.vertices = stream.vertices;
        found->second.indices = stream.indices;
    }
    void destroy_emitter(const std::uint64_t resource) override { entries_.erase(resource); }

    void building(const std::size_t slot) noexcept { building_slot_ = slot; }
    [[nodiscard]] std::vector<HeroGlowDraw> draws(const std::size_t slot) const {
        std::vector<HeroGlowDraw> out;
        for (const auto& [id, entry] : entries_) {
            if (entry.slot != slot || entry.indices.empty()) continue;
            out.push_back({entry.texture, entry.blend, entry.vertices, entry.indices});
        }
        return out;
    }

private:
    struct Entry final {
        std::size_t slot{};
        std::string texture;
        Blend blend{Blend::alpha};
        std::vector<ParticleVertex> vertices;
        std::vector<std::uint32_t> indices;
    };
    std::map<std::uint64_t, Entry> entries_;
    std::uint64_t next_{1};
    std::size_t building_slot_{};
};

HeroGlow::HeroGlow(SystemDefinition system)
    : system_(std::move(system)), backend_(std::make_unique<Backend>()),
      registry_(std::make_unique<EffectRegistry>(*backend_)) {}

HeroGlow::~HeroGlow() {
    // The registry's destructor releases through the backend, so the registry goes first.
    registry_.reset();
}

void HeroGlow::start(const std::size_t slot) {
    backend_->building(slot);
    auto spawned = registry_->spawn(system_, seed_++, max_particles);
    if (!spawned) return;
    live_[slot] = {spawned.value(), 0.0};
    // The first frame: the effect at age zero.
    (void)registry_->advance(spawned.value(), 0.0F, tray_camera());
}

void HeroGlow::stop(const std::size_t slot) {
    const auto found = live_.find(slot);
    if (found == live_.end()) return;
    (void)registry_->release(found->second.handle);
    live_.erase(found);
}

void HeroGlow::update(const std::span<const bool> active, const double game_seconds) {
    double delta = clock_set_ ? game_seconds - clock_ : 0.0;
    const bool backwards = clock_set_ && delta < 0.0;
    clock_ = game_seconds;
    clock_set_ = true;
    if (backwards) {
        std::vector<std::size_t> running;
        for (const auto& [slot, live] : live_) running.push_back(slot);
        for (const std::size_t slot : running) stop(slot);
        delta = 0.0;
    }
    delta = std::min(delta, max_catch_up_seconds);
    // Slots that are off drop their effect; slots that turned on start one.
    std::vector<std::size_t> gone;
    for (const auto& [slot, live] : live_) {
        if (slot >= active.size() || !active[slot]) gone.push_back(slot);
    }
    for (const std::size_t slot : gone) stop(slot);
    for (std::size_t slot = 0; slot < active.size(); ++slot) {
        if (active[slot] && !live_.contains(slot)) start(slot);
    }
    if (delta <= 0.0) return; // A frozen clock advances nothing.
    for (auto& [slot, live] : live_) {
        double left = delta;
        while (left > 0.0) {
            const double step = std::min(left, max_step_seconds);
            if (!registry_->advance(live.handle, static_cast<float>(step), tray_camera())) break;
            live.age += step;
            left -= step;
        }
    }
}

bool HeroGlow::playing(const std::size_t slot) const noexcept { return live_.contains(slot); }

std::vector<HeroGlowDraw> HeroGlow::draws(const std::size_t slot) const { return backend_->draws(slot); }

double HeroGlow::age(const std::size_t slot) const noexcept {
    const auto found = live_.find(slot);
    return found == live_.end() ? 0.0 : found->second.age;
}

} // namespace eawr::presentation::particles
