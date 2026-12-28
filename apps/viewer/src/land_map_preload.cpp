#include "land_map_preload.hpp"

#include "battle_content.hpp"
#include "galactic/early_preparation.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>

namespace eawr::presentation::godot_backend {
namespace {
// One worker run's exchange with the main thread.
struct Feed final {
    std::mutex mutex;
    std::vector<LandMapPreload::Entry> ready;
    std::string wanted;
    std::atomic<bool> finished{};
};

struct Request final {
    std::shared_ptr<const BattleContent> content;
    std::shared_ptr<skirmish::SetupMapFactsStore> facts;
    std::shared_ptr<const std::vector<skirmish::SetupMap>> pending;
    std::shared_ptr<Feed> feed;
    [[nodiscard]] bool same(const Request& other) const noexcept {
        return content == other.content && pending == other.pending;
    }
};

struct Done final {};

constexpr std::uint64_t kept_model_bytes = 64ULL << 20;

std::optional<Done> read_ahead(const Request& request, const std::atomic<bool>& cancelled) {
    const struct Finish final {
        Feed& feed;
        ~Finish() { feed.finished = true; } // however it ends, nobody waits for it any longer
    } finish{*request.feed};
    const auto& filesystem = *request.content->filesystem;
    // Its own resolver: the screen's stays the main thread's. Both read and write the one facts store. One map at a time, so
    // the menu holds one decode; the maps share most of their models, whose collision geometry it keeps until it is done.
    const auto resolver = skirmish::land_setup_resolver(request.content->filesystem, request.content->catalog, request.facts,
        kept_model_bytes);
    const auto take = [](std::vector<skirmish::SetupMap>& left, const std::vector<skirmish::SetupMap>::iterator at) {
        auto map = std::move(*at);
        left.erase(at);
        return map;
    };
    const auto deliver = [&](skirmish::SetupMap map, std::optional<assets::Texture> picture) {
        const std::scoped_lock lock(request.feed->mutex);
        request.feed->ready.push_back({std::move(map), std::move(picture)});
    };
    auto maps = *request.pending;
    auto pictures = maps;
    std::erase_if(pictures, [](const skirmish::SetupMap& map) { return map.preview_path.empty(); });
    while (!maps.empty()) {
        if (cancelled.load()) return std::nullopt;
        const auto wanted = [&] {
            const std::scoped_lock lock(request.feed->mutex);
            return request.feed->wanted;
        }();
        const auto chosen = [&](const skirmish::SetupMap& map) { return map.path == wanted; };
        // The chosen map first, its picture and then its read; without one every picture, then the maps.
        auto picture = std::find_if(pictures.begin(), pictures.end(), chosen);
        auto unread = std::find_if(maps.begin(), maps.end(), chosen);
        if (unread == maps.end()) {
            picture = pictures.begin();
            unread = maps.begin();
        }
        if (picture != pictures.end()) {
            auto map = take(pictures, picture);
            if (auto loaded = assets::load_texture(filesystem, map.preview_path)) deliver(std::move(map), std::move(loaded).value());
        } else {
            auto map = take(maps, unread);
            resolver->resolve(map);
            deliver(std::move(map), std::nullopt);
        }
    }
    return Done{};
}
} // namespace

struct LandMapPreload::State final {
    // No settling: the menu offers the read only after its demo battle's load, and in the lobby somebody waits for it.
    viewer::galactic::EarlyPreparation<Request, Done> preparation{read_ahead, std::chrono::milliseconds{0}};
    std::shared_ptr<Feed> feed{std::make_shared<Feed>()};
    std::shared_ptr<const std::vector<skirmish::SetupMap>> pending;
};

LandMapPreload::LandMapPreload() : state_(std::make_unique<State>()) {}
LandMapPreload::~LandMapPreload() = default;

void LandMapPreload::offer(const std::shared_ptr<const BattleContent>& content,
    const std::shared_ptr<skirmish::SetupMapFactsStore>& facts, const std::vector<skirmish::SetupMap>& maps) {
    if (!content) return; // nothing listed yet
    if (!state_->pending) {
        std::vector<skirmish::SetupMap> pending;
        for (const auto& map : maps) if (map.pending) pending.push_back(map);
        state_->pending = std::make_shared<const std::vector<skirmish::SetupMap>>(std::move(pending));
    }
    if (state_->pending->empty()) return;
    state_->preparation.offer(Request{content, facts, state_->pending, state_->feed});
}

std::vector<LandMapPreload::Entry> LandMapPreload::drain() {
    const std::scoped_lock lock(state_->feed->mutex);
    return std::exchange(state_->feed->ready, {});
}

void LandMapPreload::want(const std::string& path) {
    const std::scoped_lock lock(state_->feed->mutex);
    state_->feed->wanted = path;
}

bool LandMapPreload::reading() const {
    return state_->pending && !state_->pending->empty() && !state_->feed->finished.load();
}

void LandMapPreload::cancel() {
    state_->preparation.release();
    state_->pending.reset();
    // The next run gets its own feed, so the end of this one cannot be taken for its end.
    auto feed = std::make_shared<Feed>();
    {
        const std::scoped_lock lock(state_->feed->mutex);
        feed->wanted = state_->feed->wanted;
    }
    state_->feed = std::move(feed);
}

} // namespace eawr::presentation::godot_backend
