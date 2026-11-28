#pragma once

// One decoded UI atlas page per atlas file (#8579).
//
// Every UI screen and widget loads the skin's mega-texture atlas and used to keep its own decoded copy of the page
// (an 8192 x 4096 RGBA8 page is 128 MiB); nine screens alive in a battle held nine identical copies. The page is only
// ever read (regions are cut from it), so the screens can share one. The cache holds each page weakly: the page lives
// while a screen holds it and is freed when the last screen goes, so a page nobody uses is never kept.
//
// The key comes from the stored file (read, not decoded), so a screen that finds its page already live never decodes it:
// no 128 MiB transient and no decode time for the second to ninth screen.
//
// Engine-free on purpose (the payload is a template parameter), so the sharing rules are unit-testable without Godot.

#include "eawr/assets/assets.hpp"
#include "eawr/assets/texture_digest.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <tuple>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

// What makes two decoded pages the same pixels: the file (logical path), where it was read from (source and layer, so
// two mods that ship the same path never share), its stored size and two digests of its stored bytes. Equal keys mean
// the same file with the same bytes read from the same place; the decoded and converted result is a pure function of
// them.
struct AtlasPageKey final {
    std::string logical_path; // lower case
    std::string source_id;
    std::string layer_id;
    std::uint8_t origin{};
    std::uint64_t stored_size{};
    std::uint64_t digest_key{}, digest_check{};

    [[nodiscard]] auto tie() const {
        return std::tie(logical_path, source_id, layer_id, origin, stored_size, digest_key, digest_check);
    }

    friend bool operator==(const AtlasPageKey&, const AtlasPageKey&) = default;
    friend bool operator<(const AtlasPageKey& left, const AtlasPageKey& right) {
        return left.tie() < right.tie();
    }
};

// The key of a page file as read: its provenance and the stored bytes (hashing them is a fraction of decoding them).
[[nodiscard]] inline AtlasPageKey atlas_page_key(const assets::Source& source, const std::span<const std::byte> stored) {
    AtlasPageKey key;
    key.logical_path = source.logical_path;
    std::transform(key.logical_path.begin(), key.logical_path.end(), key.logical_path.begin(),
                   [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
    key.source_id = source.source_id;
    key.layer_id = source.layer_id;
    key.origin = static_cast<std::uint8_t>(source.origin);
    key.stored_size = stored.size();
    assets::ContentDigest first;
    assets::ContentDigest second(1);
    assets::ContentDigest::bytes_both(first, second, stored.data(), stored.size());
    key.digest_key = first.value();
    key.digest_check = second.value();
    return key;
}

// `Payload` is what one screen shares (the engine image). acquire() returns the live one for the key or builds it with
// `make` (called with the lock released, so a slow build never blocks another screen's lookup of a different page).
template <class Payload>
class SharedPageCache final {
public:
    using Handle = std::shared_ptr<const Payload>;

    // `make` returns a Payload; a payload with `usable()` false (a failed decode) is handed out but never cached.
    template <class Make>
    [[nodiscard]] Handle acquire(const AtlasPageKey& key, Make&& make) {
        {
            const std::lock_guard lock(mutex_);
            if (const auto found = pages_.find(key); found != pages_.end()) {
                if (Handle live = found->second.lock()) return live;
                pages_.erase(found);
            }
        }
        Handle built = std::make_shared<const Payload>(make());
        if (!built->usable()) return built;
        const std::lock_guard lock(mutex_);
        // A second screen may have built the same page meanwhile: keep the first, free this one.
        if (const auto found = pages_.find(key); found != pages_.end()) {
            if (Handle live = found->second.lock()) return live;
        }
        pages_[key] = built;
        return built;
    }

    // Distinct pages still held by at least one screen.
    [[nodiscard]] std::size_t live_pages() {
        const std::lock_guard lock(mutex_);
        std::size_t live = 0;
        for (auto it = pages_.begin(); it != pages_.end();) {
            if (it->second.expired()) { it = pages_.erase(it); continue; }
            ++live;
            ++it;
        }
        return live;
    }

private:
    std::mutex mutex_;
    std::map<AtlasPageKey, std::weak_ptr<const Payload>> pages_;
};

} // namespace eawr::presentation::godot_backend::detail
