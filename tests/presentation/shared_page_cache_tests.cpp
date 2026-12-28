// The shared decoded UI atlas page (#8579, src/presentation/godot/ui/shared_page_cache.hpp): engine-free contracts.
#include "ui/shared_page_cache.hpp"

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace detail = eawr::presentation::godot_backend::detail;
namespace assets = eawr::assets;

int failures = 0;
void check(const bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

// Stands in for the engine image: counts live payloads so a free is observable.
struct Page final {
    static inline int alive = 0;
    int id{};
    bool good{true};
    explicit Page(const int new_id, const bool is_good = true) : id(new_id), good(is_good) { ++alive; }
    Page(const Page& other) : id(other.id), good(other.good) { ++alive; }
    Page(Page&& other) noexcept : id(other.id), good(other.good) { ++alive; }
    Page& operator=(const Page&) = default;
    ~Page() { --alive; }
    [[nodiscard]] bool usable() const noexcept { return good; }
};

// A stored page file as the loader reads it: provenance plus the file bytes.
struct StoredPage final {
    assets::Source source;
    std::vector<std::byte> bytes;
};

StoredPage stored_page(const std::string& path, const std::string& source, const std::string& layer,
                       const std::size_t size = 64, const unsigned char fill = 7) {
    StoredPage page;
    page.source.logical_path = path;
    page.source.source_id = source;
    page.source.layer_id = layer;
    page.source.stored_size = size;
    page.bytes.assign(size, static_cast<std::byte>(fill));
    return page;
}

detail::AtlasPageKey key_of(const StoredPage& page) { return detail::atlas_page_key(page.source, page.bytes); }

} // namespace

int main() {
    using Cache = detail::SharedPageCache<Page>;

    {   // Two loads of the same atlas share one page; it is freed when the last user goes.
        Cache cache;
        int builds = 0;
        const auto key = key_of(stored_page("data/art/textures/skin.tga", "mod_a", "base"));
        auto first = cache.acquire(key, [&] { ++builds; return Page(1); });
        auto second = cache.acquire(key, [&] { ++builds; return Page(2); });
        check(first == second, "same atlas file: one shared page");
        check(builds == 1, "same atlas file: decoded once");
        check(second->id == 1, "same atlas file: the first decode is the one kept");
        check(Page::alive == 1, "same atlas file: one payload alive for two users");
        check(cache.live_pages() == 1, "same atlas file: one live page");
        first.reset();
        check(Page::alive == 1 && cache.live_pages() == 1, "one user left: the page stays");
        second.reset();
        check(Page::alive == 0, "last user gone: the page is freed");
        check(cache.live_pages() == 0, "last user gone: the cache holds nothing");
        auto again = cache.acquire(key, [&] { ++builds; return Page(3); });
        check(builds == 2 && again->id == 3, "after the free the page is decoded again");
    }

    {   // Case of the logical path does not split a page.
        Cache cache;
        auto lower = cache.acquire(key_of(stored_page("data/art/textures/skin.tga", "m", "l")),
                                   [] { return Page(1); });
        auto upper = cache.acquire(key_of(stored_page("Data/Art/Textures/SKIN.TGA", "m", "l")),
                                   [] { return Page(2); });
        check(lower == upper, "logical path case does not split the page");
    }

    {   // The mod chain differs: the same path from another source or layer never shares.
        Cache cache;
        const auto mod_a = key_of(stored_page("data/art/textures/skin.tga", "mod_a", "base"));
        const auto mod_b = key_of(stored_page("data/art/textures/skin.tga", "mod_b", "base"));
        const auto layer = key_of(stored_page("data/art/textures/skin.tga", "mod_a", "patch"));
        const auto size = key_of(stored_page("data/art/textures/skin.tga", "mod_a", "base", 128));
        check(!(mod_a == mod_b) && !(mod_a == layer) && !(mod_a == size), "keys differ by source, layer and stored size");
        auto a = cache.acquire(mod_a, [] { return Page(1); });
        auto b = cache.acquire(mod_b, [] { return Page(2); });
        auto c = cache.acquire(layer, [] { return Page(3); });
        auto d = cache.acquire(size, [] { return Page(4); });
        check(a != b && a != c && a != d && b != c, "different mod chains keep their own pages");
        check(a->id == 1 && b->id == 2 && c->id == 3 && d->id == 4, "each chain got its own decode");
        check(cache.live_pages() == 4, "four distinct live pages");
    }

    {   // The stored bytes separate two files of the same name and size; equal bytes from equal provenance are one key.
        const auto plain = stored_page("p.tga", "m", "l", 64, 7);
        const auto edited = stored_page("p.tga", "m", "l", 64, 8);
        auto flipped = plain;
        flipped.bytes[63] = std::byte{9};
        check(!(key_of(plain) == key_of(edited)), "different bytes: different page");
        check(!(key_of(plain) == key_of(flipped)), "one changed byte: different page");
        check(key_of(plain) == key_of(stored_page("p.tga", "m", "l", 64, 7)), "same file read twice: one key");
    }

    {   // The lookup needs only the stored file: a second screen decodes nothing (the make callable never runs).
        Cache cache;
        int decodes = 0;
        const auto file = stored_page("data/art/textures/skin.tga", "m", "l");
        auto first = cache.acquire(key_of(file), [&] { ++decodes; return Page(1); });
        for (int screen = 0; screen < 8; ++screen) {
            auto next = cache.acquire(key_of(stored_page("data/art/textures/skin.tga", "m", "l")),
                                      [&] { ++decodes; return Page(2); });
            check(next == first, "later screen: the live page");
        }
        check(decodes == 1, "nine screens: one decode");
    }

    {   // A page that failed to decode is handed out but never cached: the next screen tries again.
        Cache cache;
        int builds = 0;
        const auto key = key_of(stored_page("broken.tga", "m", "l"));
        auto first = cache.acquire(key, [&] { ++builds; return Page(1, false); });
        auto second = cache.acquire(key, [&] { ++builds; return Page(2, true); });
        check(first != second && builds == 2, "a failed decode is not shared");
        check(!first->usable() && second->usable(), "the retry can succeed");
        check(cache.live_pages() == 1, "only the usable page is cached");
    }

    {   // A source stamp finds the live page without the stored bytes, and only while somebody holds it.
        Cache cache;
        const detail::AtlasStampKey stamp{"data/art/textures/skin.tga", "m", "l", "C:/mod/skin.tga", 64, 5, 0, 64};
        check(!cache.find(stamp), "nothing remembered: no page");
        auto page = cache.acquire(key_of(stored_page("data/art/textures/skin.tga", "m", "l")), [] { return Page(1); });
        cache.remember(stamp, page);
        check(cache.find(stamp) == page, "remembered stamp: the live page");
        auto touched = stamp;
        touched.container_mtime = 6;
        auto other_layer = stamp;
        other_layer.layer_id = "patch";
        check(!cache.find(touched) && !cache.find(other_layer), "another file time or layer: no page");
        page.reset();
        check(!cache.find(stamp) && Page::alive == 0, "last user gone: the stamp holds nothing");
        auto broken = cache.acquire(key_of(stored_page("broken.tga", "m", "l")), [] { return Page(2, false); });
        cache.remember(stamp, broken);
        check(!cache.find(stamp), "a failed decode is never remembered");
    }

    {   // Whole pictures: one texture per file and drawn size, while something draws it.
        detail::PictureIndex index;
        std::vector<std::uint64_t> living{11, 12, 13};
        const auto alive = [&](const std::uint64_t id) { return std::find(living.begin(), living.end(), id) != living.end(); };
        const detail::AtlasStampKey file{"data/art/textures/back.tga", "m", "l", "C:/mod/back.tga", 64, 5, 0, 64};
        check(index.find(file, alive).made.empty() && index.find(file, alive).sized(1920, 1080) == 0, "nothing made: nothing shared");
        index.add(file, 3840, 2160, {1920, 1080, 11});
        const auto found = index.find(file, alive);
        check(found.sized(1920, 1080) == 11, "same file, same size: the texture that exists");
        check(found.sized(1280, 720) == 0 && found.made.size() == 1, "another size is not that texture");
        check(found.texel_width == 3840 && found.texel_height == 2160, "the picture's own size is known without its pixels");
        index.add(file, 3840, 2160, {1280, 720, 12});
        check(index.find(file, alive).sized(1920, 1080) == 11 && index.find(file, alive).sized(1280, 720) == 12, "one per size");
        living = {12, 13};
        check(index.find(file, alive).sized(1920, 1080) == 0 && index.find(file, alive).made.front().id == 12,
            "a freed texture is never handed out; the other size still is");
        auto edited = file;
        edited.container_mtime = 6;
        auto other_mod = file;
        other_mod.source_id = "n";
        check(index.find(edited, alive).made.empty() && index.find(other_mod, alive).made.empty(), "an edited file or another mod's file: nothing");
        living = {};
        check(index.find(file, alive).made.empty(), "nobody draws it: nothing to share");
    }

    check(Page::alive == 0, "nothing leaks at the end");
    if (failures == 0) std::cout << "shared_page_cache_tests: ok\n";
    return failures == 0 ? 0 : 1;
}
