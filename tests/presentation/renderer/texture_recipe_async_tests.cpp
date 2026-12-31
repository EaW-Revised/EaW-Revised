// Load-time G5: the opt-in asynchronous post-upload verification (--eawr-async-verify) must give every recipe the same
// outcome as the serial path, keep the snapshot whenever the serial path would, and still refuse changed content.
#include "../../support/check.hpp"
#include "texture_recipe.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

using namespace eawr;
using namespace eawr::presentation::godot_backend::detail;

namespace {

assets::Texture make_texture(const std::uint8_t fill, const std::size_t levels = 1, const std::uint8_t authored = 0) {
    assets::Texture texture;
    texture.source.logical_path = "data/art/textures/t" + std::to_string(fill) + ".dds";
    texture.source.authored_levels = authored;
    std::uint32_t size = 1U << (levels - 1);
    texture.width = texture.height = size;
    for (std::size_t level = 0; level < levels; ++level, size >>= 1U) {
        texture.mips.push_back({size, size, size * 4U, std::vector<std::byte>(size * size * 4U, std::byte{fill})});
    }
    return texture;
}

enum class Kind { same, changed_bytes, unresolvable, chained_same, chained_changed, no_loader };

struct Case {
    Kind kind;
    assets::Texture snapshot;
    assets::Texture disk;
    std::shared_ptr<std::atomic<bool>> available = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<std::atomic<unsigned>> delay_us = std::make_shared<std::atomic<unsigned>>(0);
};

Case make_case(const Kind kind, const std::uint8_t fill) {
    Case made;
    made.kind = kind;
    made.snapshot = make_texture(fill);
    made.disk = made.snapshot;
    if (kind == Kind::changed_bytes) made.disk.mips[0].bytes[0] = std::byte{255};
    if (kind == Kind::unresolvable) made.available->store(false);
    if (kind == Kind::chained_same || kind == Kind::chained_changed) {
        made.snapshot = make_texture(fill, 3, 1);
        made.disk = make_texture(fill, 3, 1);
        made.disk.mips.resize(1);
        made.disk.width = made.disk.height = 4;
        made.disk.source.authored_levels = 0;
        if (kind == Kind::chained_changed) made.disk.mips[0].bytes[0] = std::byte{255};
    }
    return made;
}

TextureLoader loader_of(const Case& made) {
    if (made.kind == Kind::no_loader) return {};
    return [disk = std::make_shared<assets::Texture>(made.disk), available = made.available,
               delay = made.delay_us](const assets::Source&) -> std::optional<assets::Texture> {
        if (const auto wait = delay->load()) std::this_thread::sleep_for(std::chrono::microseconds(wait));
        if (!available->load()) return std::nullopt;
        return *disk;
    };
}

} // namespace

int main() {
    testing::Checker checks;
    const auto check = [&](const bool value, const char* message) { checks.check(value, message, std::cerr); };
    UploadIdentityPool pool(3);
    const Kind kinds[] = {Kind::same, Kind::changed_bytes, Kind::unresolvable, Kind::chained_same, Kind::chained_changed,
                          Kind::no_loader};

    // 1. The same outcome as the serial path for every kind, with jittered worker delays and interleaved submission.
    struct Pair {
        Case made;
        std::unique_ptr<TextureRecipe> serial, async;
    };
    std::vector<Pair> pairs;
    for (unsigned round = 0; round < 12; ++round) {
        for (const Kind kind : kinds) {
            Pair pair;
            pair.made = make_case(kind, static_cast<std::uint8_t>(10 + pairs.size()));
            pair.made.delay_us->store(((round * 7U + static_cast<unsigned>(pairs.size())) % 5U) * 400U);
            pairs.push_back(std::move(pair));
        }
    }
    TextureRecipe::set_async_verify(false);
    const auto flag_off_before = pool.stats().peak_pending;
    for (auto& pair : pairs) {
        pair.serial = std::make_unique<TextureRecipe>(pair.made.snapshot, loader_of(pair.made), texture_item(pair.made.snapshot));
        pair.serial->uploaded(&pool); // flag off: must stay synchronous even with a pool
        check(pair.serial->retained() == nullptr || pair.made.kind == Kind::changed_bytes
                  || pair.made.kind == Kind::unresolvable || pair.made.kind == Kind::chained_changed
                  || pair.made.kind == Kind::no_loader,
              "flag off verifies synchronously: a reproduced snapshot is released at once");
    }
    check(pool.stats().peak_pending == flag_off_before, "flag off submits no jobs");
    TextureRecipe::set_async_verify(true);
    for (auto& pair : pairs) {
        pair.async = std::make_unique<TextureRecipe>(pair.made.snapshot, loader_of(pair.made), texture_item(pair.made.snapshot));
        pair.async->uploaded(&pool);
    }
    TextureRecipe::settle_all();
    for (auto& pair : pairs) {
        const bool kept_serial = pair.serial->retained() != nullptr;
        check((pair.async->retained() != nullptr) == kept_serial, "async verdict keeps or releases the snapshot exactly as the serial path");
        const auto serial_read = pair.serial->read();
        const auto async_read = pair.async->read();
        check(static_cast<bool>(serial_read) == static_cast<bool>(async_read), "async read succeeds exactly when the serial read does");
        if (serial_read && async_read) {
            check(serial_read->mips.size() == async_read->mips.size() && serial_read->mips[0].bytes == async_read->mips[0].bytes,
                  "async read returns the same bytes as the serial read");
        }
        check(pair.async->source().logical_path == pair.serial->source().logical_path, "source survives the verdict unchanged");
    }

    // 2. The changed-content guard: an unverified (changed) texture keeps its snapshot and serves it; a verified one
    // refuses content that changes later.
    {
        auto changed = make_case(Kind::changed_bytes, 77);
        TextureRecipe recipe(changed.snapshot, loader_of(changed), texture_item(changed.snapshot));
        recipe.uploaded(&pool);
        TextureRecipe::settle_all();
        check(recipe.retained() != nullptr, "changed content keeps the exact upload snapshot");
        const auto served = recipe.read();
        check(served && served->mips[0].bytes == changed.snapshot.mips[0].bytes, "and serves it, not the changed file");
        auto good = make_case(Kind::same, 78);
        auto disk = std::make_shared<assets::Texture>(good.disk);
        TextureRecipe verified(good.snapshot, [disk](const assets::Source&) { return std::optional<assets::Texture>(*disk); },
                               texture_item(good.snapshot));
        verified.uploaded(&pool);
        TextureRecipe::settle_all();
        check(verified.retained() == nullptr, "reproduced content releases the snapshot");
        check(verified.read() != nullptr, "and re-reads identical bytes");
        disk->mips[0].bytes[0] = std::byte{3};
        check(verified.read() == nullptr, "content that changes after verification is refused, not re-admitted");
    }

    // 2b. Every way a file can change after its verification is noticed, by both ways of reading it again.
    {
        assets::Texture original = make_texture(79, 5);
        std::uint8_t next = 0;
        for (auto& mip : original.mips) {
            for (auto& byte : mip.bytes) {
                next = static_cast<std::uint8_t>(next * 5U + 7U);
                byte = std::byte{next};
            }
        }
        struct Change {
            const char* name;
            void (*apply)(assets::Texture&);
        };
        const Change changes[] = {
            {"one bit of the first byte", [](assets::Texture& t) { t.mips[0].bytes.front() ^= std::byte{1}; }},
            {"one bit in the middle of the first level", [](assets::Texture& t) { t.mips[0].bytes[513] ^= std::byte{128}; }},
            {"one bit of the last byte of the smallest level", [](assets::Texture& t) { t.mips.back().bytes.back() ^= std::byte{1}; }},
            {"two swapped words", [](assets::Texture& t) {
                 std::swap_ranges(t.mips[0].bytes.begin(), t.mips[0].bytes.begin() + 8, t.mips[0].bytes.begin() + 8); }},
            {"two swapped rows", [](assets::Texture& t) {
                 std::swap_ranges(t.mips[1].bytes.begin(), t.mips[1].bytes.begin() + 32, t.mips[1].bytes.begin() + 32); }},
            {"a dropped level", [](assets::Texture& t) { t.mips.pop_back(); }},
            {"another size with the same bytes", [](assets::Texture& t) { t.width *= 2U; t.height /= 2U; }},
            {"another level size with the same bytes", [](assets::Texture& t) { t.mips[0].width *= 2U; t.mips[0].height /= 2U; }},
            {"another row pitch with the same bytes", [](assets::Texture& t) { t.mips[0].row_pitch *= 2U; }},
            {"the alpha flag", [](assets::Texture& t) { t.has_alpha = !t.has_alpha; }},
            {"changed pixels that still carry the old digest", [](assets::Texture& t) {
                 t.content_digest = assets::compute_texture_digest(t);
                 t.mips[0].bytes[40] ^= std::byte{4}; }},
        };
        for (const bool async : {false, true}) {
            TextureRecipe::set_async_verify(async);
            for (const Change& change : changes) {
                auto disk = std::make_shared<assets::Texture>(original);
                TextureRecipe recipe(original, [disk](const assets::Source&) { return std::optional<assets::Texture>(*disk); },
                                     texture_item(original));
                recipe.uploaded(&pool);
                TextureRecipe::settle_all();
                check(recipe.retained() == nullptr && recipe.read() != nullptr && recipe.reader()() != nullptr,
                      "an unchanged file is read again");
                change.apply(*disk);
                check(recipe.read() == nullptr, change.name);
                check(recipe.reader()() == nullptr, change.name);
                *disk = original;
                check(recipe.read() != nullptr, "the file as it was is accepted again");
            }
        }
        TextureRecipe::set_async_verify(true);
    }

    // 3. A recipe destroyed while its verification is still running neither crashes nor leaks a registry entry, and a
    // pending recipe still reports its snapshot (the in-flight state is never observable as released).
    {
        auto slow = make_case(Kind::same, 90);
        slow.delay_us->store(20000);
        {
            TextureRecipe recipe(slow.snapshot, loader_of(slow), texture_item(slow.snapshot));
            recipe.uploaded(&pool);
            check(recipe.retained() != nullptr || recipe.read() != nullptr, "an in-flight recipe still serves its snapshot");
        }
        TextureRecipe::settle_all();
    }
    {
        UploadIdentityPool ordered_pool(2);
        auto first = make_texture(101), second = make_texture(102);
        std::promise<void> release, started, second_done;
        auto gate = release.get_future().share();
        TextureRecipe a(first, [&](const assets::Source&) { started.set_value(); gate.wait(); return std::optional<assets::Texture>(first); }, texture_item(first));
        TextureRecipe b(second, [&](const assets::Source&) { second_done.set_value(); return std::optional<assets::Texture>(second); }, texture_item(second));
        a.uploaded(&ordered_pool);
        started.get_future().wait();
        b.uploaded(&ordered_pool);
        second_done.get_future().wait();
        auto fence = ordered_pool.submit_job([] { return UploadIdentity{}; }, 0);
        fence.wait(); // The only free worker has published the second verdict.
        check(b.retained() != nullptr, "later verdict waits for first submission");
        release.set_value();
        TextureRecipe::settle_all();
        check(!a.retained() && !b.retained(), "ordered verdicts eventually commit");
    }
    {
        auto tex = make_texture(103);
        auto throwing = [](const assets::Source&) -> std::optional<assets::Texture> { throw std::runtime_error("loader failed"); };
        TextureRecipe::set_async_verify(false);
        TextureRecipe serial(tex, throwing, texture_item(tex));
        bool serial_threw = false, async_threw = false;
        try { serial.uploaded(&pool); } catch (const std::runtime_error& e) { serial_threw = std::string(e.what()) == "loader failed"; }
        TextureRecipe::set_async_verify(true);
        TextureRecipe async(tex, throwing, texture_item(tex));
        try { async.uploaded(&pool); TextureRecipe::settle_all(); }
        catch (const std::runtime_error& e) { async_threw = std::string(e.what()) == "loader failed"; }
        check(serial_threw && async_threw, "loader exception type and diagnostic propagate");
        check(serial.retained() != nullptr && async.retained() != nullptr,
              "throwing verification leaves the snapshot in both paths");
    }
    {
        auto tex = make_texture(104), disk = tex;
        std::promise<void> release, started;
        auto gate = release.get_future().share();
        std::atomic<unsigned> calls{0};
        TextureRecipe recipe(tex, [&](const assets::Source&) {
            if (calls.fetch_add(1) == 0) { auto copy = disk; started.set_value(); gate.wait(); return std::optional<assets::Texture>(copy); }
            return std::optional<assets::Texture>(disk);
        }, texture_item(tex));
        recipe.uploaded(&pool);
        started.get_future().wait();
        disk.mips[0].bytes[0] = std::byte{1};
        std::promise<void> reading;
        auto result = std::async(std::launch::async, [&] { reading.set_value(); return recipe.read(); });
        reading.get_future().wait();
        check(result.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout,
              "read waits while verification is gated");
        release.set_value();
        check(!result.get(), "pending read refuses content changed after verification");
    }
    {
        auto tex = make_texture(105);
        std::promise<void> release, started;
        auto gate = release.get_future().share();
        auto recipe = std::make_unique<TextureRecipe>(tex, [&](const assets::Source&) { started.set_value(); gate.wait(); return std::optional<assets::Texture>(tex); }, texture_item(tex));
        recipe->uploaded(&pool);
        started.get_future().wait();
        std::thread settling([] { TextureRecipe::settle_all(); });
        std::thread destroying([&] { recipe.reset(); });
        release.set_value();
        settling.join();
        destroying.join();
        TextureRecipe::settle_all();
        check(true, "concurrent destruction and settlement complete");
    }
    {
        auto tex = make_texture(106);
        std::promise<void> release, started;
        auto gate = release.get_future().share();
        auto recipe = std::make_unique<TextureRecipe>(tex, [&](const assets::Source&) -> std::optional<assets::Texture> {
            started.set_value(); gate.wait(); throw std::runtime_error("destroyed loader failed");
        }, texture_item(tex));
        recipe->uploaded(&pool);
        started.get_future().wait();
        recipe.reset();
        release.set_value();
        bool threw = false;
        try { TextureRecipe::settle_all(); }
        catch (const std::runtime_error& e) { threw = std::string(e.what()) == "destroyed loader failed"; }
        check(threw, "destroyed recipe retains its ordered exception");
    }
    {
        ArrivalTextureWindow window;
        for (unsigned i = 0; i < 8; ++i) check(window.admit(1), "a short arrival batch fits");
        check(!window.admit(1), "a burst of small jobs stops at the request limit");
        window = {};
        constexpr auto cap = 128ULL << 20U;
        check(!window.admit(0) && !window.admit(cap + 1), "invalid and oversized images do not consume a slot");
        check(window.admit(cap - 1) && !window.admit(2) && window.admit(1) && !window.admit(1),
              "the remaining byte limit survives a refused job and admits an exact fit");
    }
    // A synchronous arrival can ask before its restore recipe has been verified.
    // Keep the verifier gated until the caller has obtained the worker's reader.
    {
        UploadIdentityPool verifier(1);
        auto pixels = std::make_shared<const assets::Texture>(make_texture(84));
        std::weak_ptr<const assets::Texture> lifetime = pixels;
        auto file = *pixels;
        std::promise<void> entered, resume;
        auto gate = resume.get_future().share();
        std::atomic<int> loads{};
        TextureRecipe recipe(*pixels, [&](const assets::Source&) {
            if (++loads == 1) {
                entered.set_value();
                gate.wait();
            }
            return std::optional<assets::Texture>(file);
        }, texture_item(*pixels), pixels);
        recipe.uploaded(&verifier);
        entered.get_future().wait();
        auto starting = std::async(std::launch::async, [&] { return recipe.arrival_reader(); });
        const auto status = starting.wait_for(std::chrono::seconds(2));
        resume.set_value();
        auto read = starting.get();
        TextureRecipe::settle_all();
        check(status == std::future_status::ready, "a live request does not block on verification");
        check(!recipe.retained() && read() == pixels && loads == 1,
              "a delayed worker receives the exact upload without another decode");
        read = {};
        pixels.reset();
        verifier.submit_job([] { return UploadIdentity{}; }, 0).wait();
        check(lifetime.expired(), "the completed arrival holds no extra snapshot");
        file.mips.front().bytes.front() = std::byte{0};
        check(!recipe.arrival_reader()(), "a later request still refuses changed pixels");
    }
    // The upload path shares a recipe's snapshot into the identity inputs. The snapshot is released when a verdict is applied,
    // and every accessor settles ready verdicts first, so reading it twice (test, then use) can return null the second time
    // (the 12-09 viewer crash). snapshot_or_copy reads it once and is never null.
    {
        UploadIdentityPool snapshot_pool(2);
        auto first = make_texture(110), second = make_texture(111);
        std::promise<void> release, started, second_done;
        auto gate = release.get_future().share();
        TextureRecipe a(first, [&](const assets::Source&) { started.set_value(); gate.wait(); return std::optional<assets::Texture>(first); }, texture_item(first));
        TextureRecipe b(second, [&](const assets::Source&) { second_done.set_value(); return std::optional<assets::Texture>(second); }, texture_item(second));
        a.uploaded(&snapshot_pool);
        started.get_future().wait();
        b.uploaded(&snapshot_pool);
        second_done.get_future().wait();
        snapshot_pool.submit_job([] { return UploadIdentity{}; }, 0).wait(); // b's verdict is published, but a's is not.
        const auto pending = b.snapshot_or_copy(second);
        check(pending && pending.get() == b.retained(), "a pending recipe shares its own snapshot, not a copy");
        release.set_value();
        TextureRecipe::settle_all();
        check(b.retained() == nullptr, "the verdict released the snapshot");
        const auto released = b.snapshot_or_copy(second);
        check(released && released->mips.size() == second.mips.size() && released->mips[0].bytes == second.mips[0].bytes,
              "a released recipe gives a copy of the fallback texture, never null");
    }
    {
        // Stress: verdicts are applied on this thread while the pool finishes jobs, so a snapshot read in two steps
        // would be null some of the time. The helper never is.
        UploadIdentityPool stress_pool(3);
        std::size_t null_results = 0, wrong_bytes = 0, reads = 0;
        for (unsigned round = 0; round < 200; ++round) {
            std::vector<Case> cases;
            std::vector<std::unique_ptr<TextureRecipe>> recipes;
            for (unsigned index = 0; index < 6; ++index) {
                cases.push_back(make_case(Kind::same, static_cast<std::uint8_t>(120 + index)));
                cases.back().delay_us->store(((round + index) % 4U) * 150U);
                recipes.push_back(std::make_unique<TextureRecipe>(cases.back().snapshot, loader_of(cases.back()), texture_item(cases.back().snapshot)));
                recipes.back()->uploaded(&stress_pool);
            }
            for (unsigned spin = 0; spin < 400; ++spin) {
                for (std::size_t index = 0; index < recipes.size(); ++index) {
                    const auto shared = recipes[index]->snapshot_or_copy(cases[index].snapshot);
                    ++reads;
                    if (!shared) ++null_results;
                    else if (shared->mips.empty() || shared->mips[0].bytes != cases[index].snapshot.mips[0].bytes) ++wrong_bytes;
                }
            }
            TextureRecipe::settle_all();
        }
        check(reads != 0 && null_results == 0, "snapshot_or_copy is never null while verdicts settle");
        check(wrong_bytes == 0, "snapshot_or_copy always holds the texture's bytes");
    }
    // External backpressure: a submit over the budget returns at once (the loader holds its next step on any_saturated()
    // instead), the pool reports itself saturated while the budget is held, and drains back to unsaturated.
    {
        check(!UploadIdentityPool::any_saturated(), "no pool is saturated before the test");
        UploadIdentityPool tight(1, 64, 2);
        std::promise<void> release, started;
        auto gate = release.get_future().share();
        tight.set_external_backpressure(true);
        auto first = tight.submit_job([&] { started.set_value(); gate.wait(); return UploadIdentity{}; }, 8);
        started.get_future().wait();
        auto second = tight.submit_job([] { return UploadIdentity{}; }, 8);
        std::promise<void> third_submitted;
        std::shared_future<UploadIdentity> third;
        std::thread submitter([&] { third = tight.submit_job([] { return UploadIdentity{}; }, 8); third_submitted.set_value(); });
        const bool returned = third_submitted.get_future().wait_for(std::chrono::seconds(10)) == std::future_status::ready;
        check(returned, "a submit over the budget does not wait in external-backpressure mode");
        check(UploadIdentityPool::any_saturated(), "the pool reports its held budget");
        check(!UploadIdentityPool::wait_for_space(std::chrono::microseconds(250)),
            "a full pool must allow the loader to return to the frame loop on timeout");
        auto waiter = std::async(std::launch::async, [] {
            return UploadIdentityPool::wait_for_space(std::chrono::seconds(5));
        });
        release.set_value();
        check(waiter.wait_for(std::chrono::seconds(3)) == std::future_status::ready && waiter.get(),
            "a worker draining the last saturated pool must wake the loader");
        submitter.join();
        first.wait();
        second.wait();
        third.wait();
        check(!UploadIdentityPool::any_saturated(), "the saturation ends when the work has drained");
        tight.set_external_backpressure(false);
        check(!UploadIdentityPool::any_saturated(), "leaving the mode keeps the pool unsaturated");
    }
    TextureRecipe::set_async_verify(false);
    return checks.finish();
}
