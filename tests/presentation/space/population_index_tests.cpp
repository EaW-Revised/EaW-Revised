#include "../../support/check.hpp"
#include "../../../apps/viewer/src/surface_bind_poses.hpp"
#include "eawr/presentation/space/compose_slot_pages.hpp"
#include "eawr/presentation/space/population_index.hpp"
#include "eawr/presentation/space/parked_places.hpp"
#include "eawr/presentation/space/view_cull.hpp"
#include "eawr/presentation/skin_pose.hpp"
#include "../../../src/presentation/godot/texture_budget.hpp"
#include "../../../src/presentation/godot/texture_stream.hpp"
#include "../../../apps/viewer/src/land_damage_assets.hpp"
#include "../../../apps/viewer/src/map_prop_textures.hpp"
#include "../../../src/presentation/godot/legacy/mesh_shield.hpp"
#include "../../../src/presentation/godot/legacy/tree.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <new>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace {
namespace space = eawr::presentation::space;
namespace math = eawr::sim::math;
using eawr::sim::EntityId;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(const bool condition, const char* message) {
    if (!condition) local_checker.check_before_print(condition, message, std::cerr, "FAIL: ");
}

struct Piece final {
    eawr::sim::RenderInstance instance;
    std::optional<std::size_t> live;
    math::Mat3x4 local{math::identity_matrix()};
    bool shield{};
    bool attached{};
    std::optional<std::uint32_t> socket{};
    [[nodiscard]] std::optional<std::uint32_t> attachment_bone() const { return socket; }
};
struct Clip final { std::size_t ship{}; };
const auto hull = [](const Piece& piece) { return !piece.shield && !piece.attached; };

void test_surface_bind_poses() {
    using eawr::presentation::godot_backend::SurfaceBindPoses;
    SurfaceBindPoses poses;
    eawr::assets::Model model;
    model.bones.resize(2);
    for (auto& bone : model.bones) bone.relative_transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    model.bones[1].parent = 0;
    model.bones[0].relative_transform[3] = 3.0F;
    auto owner = std::make_shared<const eawr::assets::Model>(model);
    std::weak_ptr<const eawr::assets::Model> geometry = owner;
    auto first = poses.get(owner);
    auto second = poses.get(owner);
    expect(first && first == second && first->at(1).model_asset[12] == 3.0F,
        "surfaces of the same immutable model share their initial pose");
    owner.reset();
    expect(geometry.expired() && !poses.get({}), "a live surface pose must not keep the geometry alive");
    model.bones[0].relative_transform[3] = -4.0F;
    owner = std::make_shared<const eawr::assets::Model>(model);
    auto fresh = poses.get(owner);
    expect(fresh && fresh != first && fresh->at(1).model_asset[12] == -4.0F
        && first && first->at(1).model_asset[12] == 3.0F, "a replacement model samples its own hierarchy");
    std::weak_ptr<const SurfaceBindPoses::Bones> weak = fresh;
    fresh.reset();
    expect(weak.expired() && poses.get(owner), "only live surface records retain a pose");
    model.bones[0].parent = 1;
    owner = std::make_shared<const eawr::assets::Model>(model);
    expect(!poses.get(owner) && !poses.get(owner), "invalid hierarchies retain the unposed fallback");
}

void test_linear_frame_budget() {
    // Interleaved surfaces exercise the index independently of composition order.
    for (const std::size_t ships : {64U, 128U, 256U, 512U}) {
        std::vector<Piece> pieces;
        std::vector<Clip> clips;
        for (std::size_t surface = 0; surface < 7; ++surface) {
            for (std::size_t ship = 0; ship < ships; ++ship) {
                pieces.push_back({{1 + 13 * pieces.size(), 1, {}}, ship, {}, surface == 6, surface == 5});
                if (surface < 2) clips.push_back({ship});
            }
        }
        pieces.push_back({{999999, 1, {}}, std::nullopt}); // a static map piece
        space::PopulationIndex index;
        index.rebuild(ships, pieces, clips, hull);
        expect(index.work().rebuilt_pieces == 7 * ships + 1, "composition indexes each piece once");
        std::vector<std::size_t> listed;
        index.gather(pieces.size(), [](const std::size_t ship) { return ship == 3; }, listed);
        expect(listed.size() == 8, "a frame visits the shown ship and the map, however many slots are pooled");
        for (unsigned frame = 0; frame < 8; ++frame) {
            const auto before = index.work();
            for (std::size_t ship = 0; ship < ships; ++ship) {
                expect(index.entities(ship).size() == 7, "fog includes hull attachment and shell surfaces");
                expect(index.entities(ship, true).size() == 5, "light flash excludes attached models and shells");
                expect(index.pieces(ship).size() == 7 && index.clips(ship).size() == 2,
                       "piece and clip requests visit only the selected ship");
            }
            const auto after = index.work();
            expect(after.entity_visits - before.entity_visits == 12 * ships
                   && after.piece_visits - before.piece_visits == 7 * ships
                   && after.clip_visits - before.clip_visits == 2 * ships,
                   "a frame scans linear work at every fleet size, never ships times population");
            expect(after.rebuilt_pieces == before.rebuilt_pieces, "frames never rebuild membership");
        }
        expect(index.entities(ships).empty() && index.clips(ships).empty() && index.pieces(ships).empty(),
               "unknown ships have no neighbouring membership");
        expect(index.opacity_changed(0, 1.0F) && !index.opacity_changed(0, 1.0F),
               "first opacity initializes potentially reused entity IDs, then settled ships skip renderer calls");
        expect(index.opacity_changed(0, .25F) && !index.opacity_changed(0, .25F)
               && index.opacity_changed(0, .5F) && index.opacity_changed(0, 1.0F)
               && !index.opacity_changed(0, 1.0F), "fade changes propagate once including restoration to opaque");
        expect(index.work().opacity_changes == 4, "settled opacity has no per-piece update work");

        const EntityId survivor = index.entities(ships - 1).front();
        index.reset_opacity(0);
        expect(index.opacity_changed(0, 1.0F), "explicit retirement forgets cached opacity for reused slots");
        expect(index.opacity_changed(ships - 1, .5F), "survivor starts fading");
        std::erase_if(pieces, [](const Piece& piece) { return piece.live == 0; });
        std::erase_if(clips, [](const Clip& clip) { return clip.ship == 0; });
        index.rebuild(ships, pieces, clips, hull);
        expect(index.entities(0).empty() && index.clips(0).empty() && index.pieces(0).empty(),
               "retirement removes every borrowed piece and clip index");
        expect(index.entities(ships - 1).front() == survivor && !index.opacity_changed(ships - 1, .5F),
               "compaction preserves survivor IDs and already-applied opacity");
        for (const auto piece : index.pieces(ships - 1)) expect(pieces[piece].live == ships - 1, "compacted indices are current");
        for (const auto clip : index.clips(ships - 1)) expect(clips[clip].ship == ships - 1, "compacted clip indices are current");
        index.clear();
        index.rebuild(ships, pieces, clips, hull);
        expect(index.opacity_changed(1, 1.0F), "recompose explicitly restores opaque state for reused IDs");
        expect(index.opacity_changed(ships - 1, .5F), "release and recompose invalidate opacity");
    }
}

void test_append_equals_rebuild() {
    // Proxy growth appends ships past the existing rows; the incremental index must equal a full rebuild.
    std::vector<Piece> pieces;
    std::vector<Clip> clips;
    const auto add_ship = [&](const std::size_t ship) {
        for (std::size_t surface = 0; surface < 3; ++surface) {
            pieces.push_back({{1 + 13 * pieces.size(), 1, {}}, ship, {}, surface == 2, surface == 1});
            if (surface == 0) clips.push_back({ship});
        }
    };
    pieces.push_back({{999999, 1, {}}, std::nullopt});
    for (std::size_t ship = 0; ship < 5; ++ship) add_ship(ship);
    space::PopulationIndex incremental;
    incremental.rebuild(5, pieces, clips, hull);
    EntityId reused = 0;
    expect(incremental.opacity_changed(1, .5F), "opacity cached before growth");
    for (std::size_t grown = 5; grown < 9; grown += 2) {
        const auto first_piece = pieces.size();
        const auto first_clip = clips.size();
        add_ship(grown);
        add_ship(grown + 1);
        incremental.append(grown + 2, pieces, first_piece, clips, first_clip, hull);
        space::PopulationIndex full;
        full.rebuild(grown + 2, pieces, clips, hull);
        for (std::size_t ship = 0; ship < grown + 3; ++ship) {
            const auto same = [](const auto lhs, const auto rhs) { return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end()); };
            expect(same(incremental.pieces(ship), full.pieces(ship)) && same(incremental.entities(ship), full.entities(ship))
                   && same(incremental.entities(ship, true), full.entities(ship, true))
                   && same(incremental.clips(ship), full.clips(ship)), "append equals a full rebuild");
        }
        reused = incremental.entities(grown).front();
    }
    expect(reused != 0, "appended ships are indexed");
    expect(!incremental.opacity_changed(1, .5F), "growth keeps the cached opacity of existing ships");
    // Retirement erases a ship's pieces and rebuilds; an append after that must still equal a full rebuild
    // (the incremental path relies on every erase going through a rebuild first).
    const std::size_t ships = 9;
    std::erase_if(pieces, [](const Piece& piece) { return piece.live == std::size_t{2}; });
    std::erase_if(clips, [](const Clip& clip) { return clip.ship == 2; });
    incremental.rebuild(ships, pieces, clips, hull);
    {
        const auto first_piece = pieces.size();
        const auto first_clip = clips.size();
        add_ship(ships);
        incremental.append(ships + 1, pieces, first_piece, clips, first_clip, hull);
        space::PopulationIndex full;
        full.rebuild(ships + 1, pieces, clips, hull);
        for (std::size_t ship = 0; ship < ships + 1; ++ship) {
            const auto same = [](const auto lhs, const auto rhs) { return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end()); };
            expect(same(incremental.pieces(ship), full.pieces(ship)) && same(incremental.entities(ship), full.entities(ship))
                   && same(incremental.entities(ship, true), full.entities(ship, true))
                   && same(incremental.clips(ship), full.clips(ship)), "append after a retire-and-rebuild equals a full rebuild");
        }
        expect(incremental.pieces(2).empty(), "the retired ship stays empty after the append");
    }
    incremental.truncate(5);
    expect(incremental.ship_count() == 5 && incremental.entities(5).empty(), "truncate drops the appended rows");
}

void test_entries_of_a_piece() {
    struct Entry final { EntityId entity{}; int value{}; };
    const std::vector<Entry> entries{{3, 1}, {7, 2}, {7, 3}, {9, 4}};
    const auto values = [&](const EntityId entity) {
        std::vector<int> found;
        for (const auto& entry : space::entries_of(entries, entity)) found.push_back(entry.value);
        return found;
    };
    expect(values(3) == std::vector{1} && values(9) == std::vector{4}, "the first and the last piece are found");
    expect(values(7) == std::vector{2, 3}, "a piece with two entries gives both, in order");
    expect(values(1).empty() && values(8).empty() && values(10).empty(), "a piece without an entry gives none");
    expect(space::entries_of(std::vector<Entry>{}, 3).empty(), "an empty list gives none");

    std::vector<int> grown;
    std::size_t moves = 0;
    for (int value = 0; value < 1000; ++value) {
        const auto before = grown.capacity();
        space::reserve_geometric(grown, grown.size() + 1);
        if (grown.capacity() != before) ++moves;
        grown.push_back(value);
    }
    expect(moves <= 11, "adding one at a time moves the values a few times, not every time");
}

void test_compose_slot_growth() {
    space::ComposeSlotPages<std::map<unsigned, unsigned>> slots;
    slots.resize(127);
    slots[126][3] = 7;
    const auto* original = &slots[126];
    slots.resize(129);
    slots[127] = slots[126];
    slots[128] = slots[126];
    const auto* copy = &slots[128];
    slots.resize(385);
    slots[127][3] = 9;
    slots[384][3] = 11;
    const auto& view = slots;
    expect(view.size() == 385 && &view[126] == original && &view[128] == copy,
           "growing across pages preserves old ship addresses");
    expect(view[126].at(3) == 7 && view[127].at(3) == 9 && view[128].at(3) == 7 && view[384].at(3) == 11,
           "copied hardpoint bindings remain private to each ship");
    slots.resize(127);
    slots.resize(385);
    expect(&view[126] == original && view[126].at(3) == 7
           && view[127].empty() && view[128].empty() && view[384].empty(),
           "reused rows are fresh both within the retained page and on discarded pages");
    slots.clear();
    expect(view.size() == 0, "clear removes every ship");
    slots.resize(127);
    expect(view[126].empty(), "recomposing after clear drops the original binding");
}

struct ThrowingSlot final {
    static inline std::size_t live{};
    static inline std::optional<std::size_t> fail_at;
    unsigned value{};
    ThrowingSlot() {
        if (fail_at == live) throw std::bad_alloc{};
        ++live;
    }
    ThrowingSlot(const ThrowingSlot& other) : value(other.value) { ++live; }
    ~ThrowingSlot() { --live; }
};

void test_compose_slot_rollback() {
    {
        space::ComposeSlotPages<ThrowingSlot> slots;
        slots.resize(125);
        slots[124].value = 42;
        const auto* original = &slots[124];
        // Fill the old page, add one full 128-row page, then fail partway through the next.
        ThrowingSlot::fail_at = 259;
        bool failed = false;
        try {
            slots.resize(300);
        } catch (const std::bad_alloc&) {
            failed = true;
        }
        ThrowingSlot::fail_at.reset();
        expect(failed && slots.size() == 125 && ThrowingSlot::live == 125
               && &slots[124] == original && slots[124].value == 42,
               "failed growth destroys all new rows and keeps the original prefix intact");
        slots.resize(300);
        expect(ThrowingSlot::live == 300 && slots[124].value == 42 && slots[259].value == 0,
               "the failed append can be retried without leaked or stale rows");
        slots.resize(128);
        expect(ThrowingSlot::live == 128, "shrinking to a page boundary destroys the entire suffix");
    }
    expect(ThrowingSlot::live == 0, "destroying the store releases its remaining rows");
}

void test_attachment_marks() {
    const std::vector<std::vector<unsigned>> states{{0, 0}, {}, {0, 0, 0}};
    space::AttachmentMarks marks;
    marks.configure(states);
    for (unsigned frame = 0; frame < 8; ++frame) {
        marks.clear();
        marks.mark(2, 1); marks.mark(0, 0); marks.mark(2, 1); marks.mark(0, 0); marks.mark(2, 2);
        expect(marks.count() == 3, "nonadjacent surfaces count one attachment per decision and hardpoint");
        expect(marks.shown(2, 1) && marks.shown(0, 0) && !marks.shown(0, 1) && !marks.shown(1, 0)
            && !marks.shown(2, 3) && !marks.shown(3, 0), "reticles require that exact submitted host and slot");
        marks.clear();
        marks.mark(2, 2);
        expect(!marks.shown(2, 1) && !marks.shown(0, 0) && marks.shown(2, 2),
            "a hidden attachment cannot keep its reticle from the prior frame");
        expect(marks.count() == 1, "hidden and destroyed attachments leave no stale marks next frame");
    }
}

void test_attachment_marks_extend_equals_configure() {
    // Growth extends the marks by the new decisions; the result must behave like a configure of all of them.
    const std::vector<std::vector<unsigned>> first{{0, 0}, {}, {0, 0, 0}};
    const std::vector<std::vector<unsigned>> all{{0, 0}, {}, {0, 0, 0}, {0}, {0, 0}};
    space::AttachmentMarks extended;
    extended.configure(first);
    extended.mark(2, 2);
    extended.extend(all);
    space::AttachmentMarks configured;
    configured.configure(all);
    expect(extended.decisions() == configured.decisions() && extended.decisions() == all.size(), "extend adds a row per new decision");
    extended.clear();
    for (unsigned frame = 0; frame < 4; ++frame) {
        for (auto* marks : {&extended, &configured}) {
            marks->clear();
            marks->mark(4, 1); marks->mark(3, 0); marks->mark(4, 1); marks->mark(0, 1); marks->mark(2, 2); marks->mark(3, 0);
        }
        expect(extended.count() == 4 && extended.count() == configured.count(), "extended marks count like configured ones");
    }
    extended.truncate(3);
    expect(extended.decisions() == 3, "truncate drops the extended rows");
    const std::vector<std::vector<unsigned>> grown{{0, 0}, {}, {0, 0, 0}, {0, 0, 0, 0}};
    extended.extend(grown);
    extended.clear();
    extended.mark(3, 3);
    expect(extended.count() == 1, "re-extending after a truncate gives usable rows");
}

class Executor final : public eawr::presentation::particles::StepExecutor {
public:
    explicit Executor(const std::size_t workers) : workers_(workers) {}
    bool run(const std::size_t count, const std::function<void(std::size_t)>& task) const override {
        ++runs;
        std::atomic<std::size_t> next{};
        const auto work = [&] {
            for (auto i = next.fetch_add(1); i < count; i = next.fetch_add(1)) { task(i); ++tasks; }
        };
        std::vector<std::thread> threads;
        for (std::size_t i = 1; i < workers_; ++i) threads.emplace_back(work);
        work();
        for (auto& thread : threads) thread.join();
        return !fail;
    }
    bool fail{};
    mutable std::size_t runs{};
    mutable std::atomic<std::size_t> tasks{};
private:
    std::size_t workers_{};
};

void test_parallel_visibility_and_palettes() {
    using namespace eawr::presentation;
    namespace animation = eawr::presentation::animation;
    constexpr std::size_t count = 513; // uneven final visibility batch
    std::vector<std::vector<animation::BonePose>> source(count);
    std::vector<SkinPosePalette<animation::Matrix>> reference(count);
    const auto identity = [](const animation::Matrix& matrix) { return matrix; };
    for (std::size_t unit = 0; unit < count; ++unit) {
        source[unit].resize(1 + unit % 31);
        for (std::size_t bone = 0; bone < source[unit].size(); ++bone) {
            auto& row = source[unit][bone];
            row.skin_asset = row.model_asset = animation::Player::identity_matrix();
            row.skin_asset[12] = static_cast<float>(unit * 17 + bone);
            row.model_asset[13] = static_cast<float>(bone * 3);
            row.model_asset[1] = unit % 2 ? -0.0F : 0.0F;
            row.visible = (unit + bone) % 5 != 0;
        }
        store_skin_pose(source[unit], reference[unit].palette, reference[unit].model_transforms, identity);
    }
    const auto exact = [](const auto& left, const auto& right) {
        if (left.size() != right.size()) return false;
        for (std::size_t bone = 0; bone < left.size(); ++bone)
            if (std::bit_cast<std::array<std::uint32_t, 16>>(left[bone])
                != std::bit_cast<std::array<std::uint32_t, 16>>(right[bone])) return false;
        return true;
    };
    const auto visible = [](const std::size_t index) { return index % 7 != 1 && index % 11 != 3; };
    std::vector<std::uint8_t> expected;
    expect(space::prepare_population_visibility(count, expected, nullptr, visible), "serial visibility prepares");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        Executor executor(workers);
        std::vector<std::uint8_t> shown;
        expect(space::prepare_population_visibility(count, shown, &executor, visible)
            && shown == expected && executor.tasks == 9, "visibility is byte-identical with one bounded task per range");
        std::vector<std::shared_ptr<const SkinPosePalette<animation::Matrix>>> palettes(count);
        std::vector<SkinPoseWork> work(count);
        std::vector<std::size_t> converted(count, 0);
        const auto prepare = [&](const std::size_t index) {
            const auto convert = [&](const animation::Matrix& matrix) { ++converted[index]; return matrix; };
            palettes[index] = prepare_skin_palette<animation::Matrix>(source[index], convert, &work[index]);
        };
        expect(executor.run(count, prepare), "independent palettes prepare on all worker counts");
        bool identical = true;
        for (std::size_t unit = 0; unit < count; ++unit) {
            identical = identical && palettes[unit] && work[unit].builds == 1 && work[unit].validations == 1
                && converted[unit] == source[unit].size() // model values only; skin conversion stays changed-only
                && exact(palettes[unit]->palette, reference[unit].palette)
                && exact(palettes[unit]->model_transforms, reference[unit].model_transforms);
        }
        expect(identical, "worker palettes retain exact serial bytes including hidden bones and signed zero");
        // Reuse and retire input storage; published palettes must own all their bytes.
        const auto retained = palettes[0];
        auto replacement = source[0];
        replacement[0].visible = !replacement[0].visible;
        palettes[0] = prepare_skin_palette<animation::Matrix>(replacement, identity);
        replacement.clear();
        expect(retained && exact(retained->palette, reference[0].palette), "published palettes outlive mutable input samples");
        auto bad = source[1];
        bad[0].model_asset[3] = std::numeric_limits<float>::infinity();
        expect(!prepare_skin_palette<animation::Matrix>(bad, identity), "non-finite worker palette rejects before publication");
        executor.fail = true;
        expect(!space::prepare_population_visibility(count, shown, &executor, visible), "visibility executor failure is explicit");
        executor.fail = false;
        expect(space::prepare_population_visibility(0, shown, &executor, visible) && shown.empty(), "retirement clears stale visibility rows");
    }
}

// The pieces a walk over the whole population would not skip for a hidden ship, in its order.
std::vector<std::size_t> full_walk(const std::vector<Piece>& pieces, const std::vector<bool>& shown) {
    std::vector<std::size_t> listed;
    for (std::size_t index = 0; index < pieces.size(); ++index) {
        const auto& live = pieces[index].live;
        if (live && *live < shown.size() && !shown[*live]) continue;
        listed.push_back(index);
    }
    return listed;
}

void test_gathered_pieces_equal_full_walk() {
    for (std::uint32_t seed = 1; seed <= 40; ++seed) {
        std::uint32_t state = seed * 2654435761U;
        const auto random = [&state](const std::uint32_t below) {
            state = state * 1664525U + 1013904223U;
            return (state >> 8U) % below;
        };
        std::vector<Piece> pieces;
        std::vector<Clip> clips;
        std::vector<bool> shown;
        std::size_t ships = 0;
        EntityId next = 1;
        const auto add_shipless = [&] { pieces.push_back({{next++, 1, {}}, std::nullopt}); };
        const auto add_ship = [&] {
            const auto surfaces = random(5); // some slots compose no piece at all
            for (std::uint32_t surface = 0; surface < surfaces; ++surface)
                pieces.push_back({{next++, 1, {}}, ships, {}, surface == 3});
            ++ships;
            shown.push_back(random(4) == 0);
        };
        for (std::uint32_t entry = 0, count = 20 + random(200); entry < count; ++entry) {
            if (random(10) == 0) add_shipless();
            else add_ship();
        }
        space::PopulationIndex index;
        index.rebuild(ships, pieces, clips, hull);
        std::vector<std::size_t> listed{7, 7, 7}; // stale scratch
        std::vector<std::pair<std::size_t, std::vector<Piece>>> parked;
        for (std::uint32_t step = 0; step < 60; ++step) {
            const auto action = random(5);
            if (action == 0 && ships > 0) {
                // Retirement takes a ship's pieces out; a pooled slot keeps them for later.
                const std::size_t ship = random(static_cast<std::uint32_t>(ships));
                std::vector<Piece> taken;
                for (const auto piece : index.pieces(ship)) taken.push_back(pieces[piece]);
                if (!taken.empty()) {
                    parked.emplace_back(ship, std::move(taken));
                    std::erase_if(pieces, [&](const Piece& piece) { return piece.live == ship; });
                    index.rebuild(ships, pieces, clips, hull);
                    shown[ship] = false;
                }
            } else if (action == 1 && !parked.empty()) {
                // Reuse restores the original identities and submission order.
                pieces.insert(pieces.end(), parked.back().second.begin(), parked.back().second.end());
                shown[parked.back().first] = random(2) == 0;
                parked.pop_back();
                std::sort(pieces.begin(), pieces.end(), [](const Piece& left, const Piece& right) {
                    return left.instance.entity_id < right.instance.entity_id;
                });
                index.rebuild(ships, pieces, clips, hull);
            } else if (action == 2) {
                const auto first_piece = pieces.size();
                add_ship();
                add_ship();
                index.append(ships, pieces, first_piece, clips, clips.size(), hull);
            } else if (action == 3 && random(3) == 0) {
                // A failed append drops the new pieces and rows, and the next append reuses their places.
                const auto first_piece = pieces.size();
                const auto first_ship = ships;
                add_shipless();
                add_ship();
                index.append(ships, pieces, first_piece, clips, clips.size(), hull);
                pieces.resize(first_piece);
                index.truncate(first_ship);
                ships = first_ship;
                shown.resize(first_ship);
                index.gather(pieces.size(), [&](const std::size_t ship) { return shown[ship]; }, listed);
                expect(listed == full_walk(pieces, shown), "a rolled back append leaves no listed piece");
                add_shipless();
                index.append(ships, pieces, first_piece, clips, clips.size(), hull);
            } else {
                for (std::uint32_t flips = random(8); flips > 0 && ships > 0; --flips) {
                    const std::size_t ship = random(static_cast<std::uint32_t>(ships));
                    shown[ship] = !shown[ship];
                }
            }
            index.gather(pieces.size(), [&](const std::size_t ship) { return shown[ship]; }, listed);
            expect(listed == full_walk(pieces, shown), "the gathered pieces are the full walk's, in its order");
        }
    }
}

std::vector<std::size_t> every(const std::vector<Piece>& pieces) {
    std::vector<std::size_t> listed(pieces.size());
    std::iota(listed.begin(), listed.end(), std::size_t{0});
    return listed;
}

void test_identity_piece_conversion() {
    auto extremes = math::identity_matrix();
    extremes.rows[0][0] = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::min());
    extremes.rows[2][3] = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    const std::array<std::optional<math::Mat3x4>, 3> transforms{extremes, math::identity_matrix(), std::nullopt};
    const auto convert = [](math::Mat3x4 value) {
        std::swap(value.rows[1], value.rows[2]);
        return value;
    };
    std::vector<Piece> initial(257);
    for (auto& piece : initial) piece.live = 0;
    // A one-unit change to any raw component must still take the checked composition path.
    for (std::size_t index = 0; index < 12; ++index) {
        initial[index].live = 1;
        auto& component = initial[index].local.rows[index / 4][index % 4];
        component = math::Fixed::from_raw(component.raw() + 1);
    }
    initial[63].live.reset();
    initial[64].live = 2;
    initial[128].local.rows[0][0] = math::Fixed::from_raw(math::Fixed::scale + 1);

    auto expected = initial;
    std::vector<std::uint8_t> expected_errors(initial.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
        auto& piece = expected[index];
        if (!piece.live || !transforms[*piece.live]) continue;
        const auto result = math::compose(*transforms[*piece.live], piece.local);
        if (result) piece.instance.fixed_transform = convert(result.value());
        else expected_errors[index] = 1;
    }
    expect(expected_errors[128] && std::count(expected_errors.begin(), expected_errors.end(), 1) == 1,
           "only the scale just above identity overflows at the negative limit");
    for (const std::size_t workers : {0U, 1U, 2U, 4U, 8U}) {
        Executor executor(workers);
        auto pieces = initial;
        std::vector<std::uint8_t> errors(initial.size(), 1);
        expect(space::compose_population_pieces(std::span<Piece>(pieces), every(pieces), transforms, errors,
                   workers ? &executor : nullptr, convert) && errors == expected_errors,
               "identity pieces clear stale errors and preserve adjacent checked failures");
        for (std::size_t index = 0; index < pieces.size(); ++index)
            expect(pieces[index].instance == expected[index].instance,
                   "converted piece matches full composition across workers, hidden slots and batch boundaries");
    }
}

void test_animated_mounts() {
    using namespace eawr::presentation::animation;
    const auto fixed = [](const int n) { return math::Fixed::from_raw(n * math::Fixed::scale); };
    auto root = math::identity_matrix();
    root.rows[0][3] = fixed(80);
    root.rows[1][1] = fixed(2);
    const std::array<std::optional<math::Mat3x4>, 2> roots{root, root};
    const auto convert = [](math::Mat3x4 m) { std::swap(m.rows[1], m.rows[2]); return m; };
    for (const std::size_t workers : {0U, 1U, 2U, 4U, 8U}) {
        Executor executor(workers);
        std::vector<std::vector<BonePose>> poses(2);
        poses[0].resize(2);
        auto& front = poses[0][0].model_asset;
        front = Player::identity_matrix();
        front[0] = front[5] = 0;
        front[1] = 1;
        front[4] = -1;
        front[13] = 4;
        auto& rear = poses[0][1].model_asset;
        rear = Player::identity_matrix();
        rear[12] = -7;
        std::vector<Piece> pieces(257);
        for (auto& piece : pieces) piece.live = 0;
        pieces[0].socket = pieces[64].socket = 0; // two surfaces, same mount at bind identity
        pieces[65].socket = 1;
        pieces[65].local.rows[0][3] = fixed(11);
        pieces[128] = pieces[65];
        pieces[128].live = 1; // restored with no pose
        pieces[256].socket = 2; // invalid socket in a populated pose
        const auto listed = every(pieces);
        std::vector<std::uint8_t> errors;
        const auto compose = [&] {
            expect(space::compose_population_pieces(std::span<Piece>(pieces), listed, roots, errors,
                workers ? &executor : nullptr, convert, poses), "mounted pieces compose");
        };
        compose();
        auto expected = root;
        expected.rows[0][0] = expected.rows[1][1] = {};
        expected.rows[0][1] = fixed(-1);
        expected.rows[1][0] = fixed(2);
        expected.rows[1][3] = fixed(8);
        expect(pieces[0].instance.fixed_transform == convert(expected)
            && pieces[64].instance.fixed_transform == convert(expected),
            "all mount surfaces inherit rotation and translation before basis conversion");
        expect(pieces[1].instance.fixed_transform == convert(root)
            && pieces[65].instance.fixed_transform.rows[0][3] == fixed(73)
            && pieces[128].instance.fixed_transform.rows[0][3] == fixed(91),
            "hull, separate rear socket and unsampled slot use independent frames");
        expect(errors[256] && std::count(errors.begin(), errors.end(), 1) == 1, "only the invalid socket fails");
        front[13] = -3;
        rear[12] = 5;
        compose();
        expect(pieces[0].instance.fixed_transform.rows[2][3] == fixed(-6)
            && pieces[65].instance.fixed_transform.rows[0][3] == fixed(85)
            && pieces[65].local.rows[0][3] == fixed(11), "new samples replace the previous pose without changing bind data");
    }
}

void test_exact_parallel_compose() {
    std::vector<std::optional<math::Mat3x4>> transforms(8, math::identity_matrix());
    transforms[3].reset(); // hidden ship retains its previous piece transforms
    for (std::size_t ship = 0; ship < transforms.size(); ++ship) {
        if (!transforms[ship]) continue;
        transforms[ship]->rows[0][0] = math::Fixed::from_raw(-math::Fixed::scale);
        transforms[ship]->rows[0][3] = math::Fixed::from_raw(static_cast<std::int64_t>(ship) * 17);
    }
    std::vector<Piece> initial(513);
    std::vector<eawr::sim::RenderInstance> expected;
    for (std::size_t index = 0; index < initial.size(); ++index) {
        auto& piece = initial[index];
        piece.instance = {1 + index * 11, 1, math::identity_matrix()};
        if (index % 9 != 8) piece.live = index % 8;
        piece.local.rows[0][3] = math::Fixed::from_raw(static_cast<std::int64_t>(index) * 31);
        auto result = piece.instance;
        if (piece.live && transforms[*piece.live]) {
            result.fixed_transform = math::compose(*transforms[*piece.live], piece.local).value();
        }
        expected.push_back(result);
    }
    const auto immutable = transforms;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        Executor executor(workers);
        auto pieces = initial;
        std::vector<std::uint8_t> errors;
        const auto identity = [](const math::Mat3x4& value) { return value; };
        expect(space::compose_population_pieces(std::span<Piece>(pieces), every(pieces), transforms, errors, &executor, identity),
               "parallel exact piece composition completes");
        expect(executor.runs == 1 && executor.tasks == 9, "partition covers all pieces once including the last partial batch");
        for (std::size_t index = 0; index < pieces.size(); ++index) {
            expect(pieces[index].instance == expected[index] && errors[index] == 0,
                   "worker count preserves every raw Q24 transform and static or hidden piece");
        }
        expect(transforms == immutable, "composition never writes ship transforms used by effects and picking");
        // Only the listed pieces are written; an error keeps its place in the list.
        {
            auto subset = initial;
            const std::vector<std::size_t> listed{1, 8, 130, 512};
            std::vector<std::uint8_t> staged;
            expect(space::compose_population_pieces(std::span<Piece>(subset), listed, transforms, staged, &executor,
                       identity) && staged == std::vector<std::uint8_t>(listed.size(), 0),
                   "a listed composition completes");
            for (std::size_t index = 0; index < subset.size(); ++index) {
                const bool named = std::find(listed.begin(), listed.end(), index) != listed.end();
                expect(subset[index].instance == (named ? expected[index] : initial[index].instance),
                       "composition writes the listed pieces and no other");
            }
        }
        const auto* scratch = errors.data();
        pieces.erase(pieces.begin() + 2, pieces.end());
        expect(space::compose_population_pieces(std::span<Piece>(pieces), every(pieces), transforms, errors, &executor, identity)
               && errors.data() == scratch && executor.runs == 1, "small frames retain scratch and stay inline");
        pieces.resize(513, initial.front());
        transforms[0] = math::identity_matrix();
        transforms[0]->rows[0][0] = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        pieces[0].live = 0;
        pieces[0].local.rows[0][0] = math::Fixed::from_raw(2 * math::Fixed::scale);
        expect(space::compose_population_pieces(std::span<Piece>(pieces), every(pieces), transforms, errors, &executor, identity)
               && errors[0] == 1, "overflow is staged for ordered main-thread diagnostics");
        executor.fail = true;
        expect(!space::compose_population_pieces(std::span<Piece>(pieces), every(pieces), transforms, errors, &executor, identity),
               "executor failure reaches the caller");
        transforms = immutable;
    }
}
} // namespace


// Hull groups upload only the members whose sphere, swept along the light, reaches the widened frustum.
void test_view_cull_sweep() {
    // Eye at the origin looking down -Z, 45 degrees vertical, 16:9.
    const space::ViewCull view({0.0F, 0.0F, 0.0F}, {0.0F, 0.0F, -1.0F}, {0.0F, 1.0F, 0.0F}, std::tan(0.3926990817F), 16.0F / 9.0F);
    const std::array<float, 3> none{};
    expect(view.visible({0.0F, 0.0F, -100.0F}, 10.0F, none), "a ship in the middle of the view is kept");
    expect(view.visible({0.0F, 0.0F, -100.0F}, 10.0F, {5000.0F, 0.0F, 0.0F}), "a ship in view casts whatever the light direction");
    expect(!view.visible({900.0F, 0.0F, -100.0F}, 10.0F, none), "a ship far off to the right is dropped without a sweep");
    expect(view.visible({900.0F, 0.0F, -100.0F}, 10.0F, {-1000.0F, 0.0F, 0.0F}),
        "a ship just outside the view still casts when the light carries its shadow into the view");
    expect(!view.visible({900.0F, 0.0F, -100.0F}, 10.0F, {1000.0F, 0.0F, 0.0F}),
        "a ship whose shadow falls away from the view is dropped");
    expect(!view.visible({0.0F, 900.0F, -100.0F}, 10.0F, {0.0F, 1000.0F, 0.0F}), "above the view, shadow falling upward");
    expect(view.visible({0.0F, 900.0F, -100.0F}, 10.0F, {0.0F, -1000.0F, 0.0F}), "above the view, shadow falling down into it");
    expect(view.visible({0.0F, 0.0F, 500.0F}, 10.0F, {0.0F, 0.0F, -1000.0F}), "a ship behind the eye whose shadow runs through the view");
    expect(!view.visible({0.0F, 0.0F, 500.0F}, 10.0F, none), "a ship behind the eye with no sweep is dropped");
    // The 15 percent widening keeps a ship that only just touches the frustum edge, and a big sphere reaches in.
    const float edge = 100.0F * std::tan(0.3926990817F) * (16.0F / 9.0F);
    expect(view.visible({edge * 1.05F + 10.0F, 0.0F, -100.0F}, 10.0F, none), "the widened edge keeps a ship that grazes the view");
    expect(view.visible({1000.0F, 0.0F, -100.0F}, 950.0F, none), "a large sphere reaching into the view is kept");
}

// An object out of view keeps its new place back. After every step the engine must hold the real place of every object
// that can be seen, and of every object it would still draw in view at an old place.
void test_parked_places() {
    struct Ship final { space::ParkedPlace parking; bool casts{}; std::array<float, 4> engine{}; bool live{}; };
    std::vector<Ship> ships(64);
    space::ParkedPlaces<Ship> parked;
    std::uint32_t state = 4645;
    const auto roll = [&state](const float low, const float high) {
        state = state * 1664525U + 1013904223U;
        return low + (high - low) * static_cast<float>(state >> 8U) / 16777216.0F;
    };
    const auto look = [](const float x, const float z) {
        return space::ViewCull({0.0F, 0.0F, 0.0F}, {x, 0.0F, z}, {0.0F, 1.0F, 0.0F}, std::tan(0.3926990817F), 16.0F / 9.0F);
    };
    space::ViewCull view = look(0.0F, -1.0F);
    std::array<float, 3> sweep{0.0F, -4000.0F, 0.0F};
    const auto seen = [&](const Ship& ship, const std::array<float, 4>& at) {
        return view.visible({at[0], at[1], at[2]}, at[3], ship.casts ? sweep : std::array<float, 3>{});
    };
    int sent = 0, kept = 0, came_back = 0, wrong = 0, steps_with_waiting = 0;
    const auto move = [&](Ship& ship, const std::array<float, 4>& at) {
        if (parked.place(ship, at, seen)) { ship.engine = at; ++sent; } else ++kept;
    };
    const auto recheck = [&] { parked.recheck(seen, [&](Ship& ship) { ship.engine = ship.parking.now; ++came_back; }); };
    const auto check = [&] {
        std::size_t waiting = 0;
        for (const Ship& ship : ships) {
            if (!ship.live) continue;
            waiting += ship.parking.slot != 0;
            const bool same = ship.engine == ship.parking.now;
            if (!same && (seen(ship, ship.parking.now) || seen(ship, ship.engine))) ++wrong;
            if (same != (ship.parking.slot == 0) && !same) ++wrong; // behind, but not waiting to be sent
        }
        if (waiting != parked.size()) ++wrong;
        steps_with_waiting += waiting != 0;
    };
    for (int step = 0; step < 600; ++step) {
        if (step % 40 == 20) { view = look(roll(-1.0F, 1.0F), roll(-1.0F, 1.0F)); recheck(); check(); }              // a camera cut
        else if (step % 40 > 30) { const float turn = static_cast<float>(step) * 0.2F; view = look(std::sin(turn), std::cos(turn)); recheck(); check(); } // a fast pan
        if (step % 90 == 45) { sweep = {roll(-4000.0F, 4000.0F), roll(-4000.0F, 0.0F), 0.0F}; recheck(); check(); }   // another light
        for (std::size_t index = 0; index < ships.size(); ++index) {
            Ship& ship = ships[index];
            if (!ship.live) { // an arrival: the engine starts it at the origin, whatever the view
                if (roll(0.0F, 1.0F) > 0.1F) continue;
                ship = {}; ship.live = true; ship.casts = index % 2 == 0;
                ship.parking.now = {roll(-2000.0F, 2000.0F), roll(0.0F, 900.0F), roll(-2000.0F, 2000.0F), roll(1.0F, 60.0F)};
                move(ship, ship.parking.now);
                if (ship.engine != ship.parking.now) ++wrong;
                continue;
            }
            const float what = roll(0.0F, 1.0F);
            if (what < 0.02F) { parked.forget(ship); ship.live = false; continue; }                                  // it is gone
            if (what < 0.04F) { parked.unbound(ship); move(ship, ship.parking.now); if (ship.engine != ship.parking.now) ++wrong; continue; } // another mesh
            if (what < 0.30F) continue;                                                                             // it stands still
            auto at = ship.parking.now;
            for (std::size_t axis = 0; axis < 3; ++axis) at[axis] += roll(-60.0F, 60.0F);
            move(ship, at);
        }
        check();
    }
    expect(wrong == 0, "whatever can be seen is where it should be, in the same step");
    expect(sent > 1000 && kept > 1000 && came_back > 50 && steps_with_waiting > 500, "the steps cover objects in view, waiting and coming back");
}

void test_unit_texture_delivery() {
    namespace backend = eawr::presentation::godot_backend::detail;
    constexpr std::uint64_t threshold = 1U << 20U;
    backend::UnitTextures images;
    images.add(threshold - 1U, false);
    expect(!images.stream(true, true, true, true), "small units stay eager");
    images.add(1U, false);
    expect(images.stream(true, true, true, true), "the base image and its bindings reach the stream threshold together");
    expect(!images.stream(false, true, true, true) && !images.stream(true, false, true, true)
        && !images.stream(true, true, false, true) && !images.stream(true, true, true, false),
        "only resident units with streaming and sharing enabled can stream");
    images.add(1U, true);
    expect(!images.stream(true, true, true, true), "a generated binding keeps the entire unit eager");

    using Stream = backend::TextureStream<int, std::function<std::optional<int>()>>;
    std::promise<void> release;
    const auto gate = release.get_future().share();
    Stream stream(1);
    // Our adapter starts the job. A translated hull requests the same texture while fading.
    stream.request({7, 8}, [gate] { gate.wait(); return 41; }, false);
    while (stream.find({7, 8}) != Stream::Found::running) std::this_thread::yield();
    stream.request({7, 8}, [] { return -1; }, true);
    release.set_value();
    const auto shared = stream.take({7, 8}, [] { return -2; });
    expect(shared == 41 && stream.finished() == 1U, "both shader paths use the original request");
    if (!shared) return;
    const int solid = 0, fade = 1;
    const std::array bindings{std::pair{0, *shared}, std::pair{1, 42}};
    std::array<std::array<int, 2>, 2> bound{};
    const auto bind = [&](const int material, const int name, const int texture) {
        bound.at(static_cast<std::size_t>(material)).at(static_cast<std::size_t>(name)) = texture;
    };
    backend::bind_streamed_samplers(solid, &fade, bindings, bind);
    expect(bound[0] == std::array{41, 42} && bound[1] == bound[0], "the fade pass and the solid pass share every sampler");
    bound = {};
    backend::bind_streamed_samplers<int>(solid, nullptr, bindings, bind);
    expect(bound[0] == std::array{41, 42} && bound[1] == std::array{0, 0}, "a single pass needs no second material");

    // A late failure can affect a sampler after several successful ones. Keep
    // both passes drawable and retry only the failed sampler.
    for (const bool permanent : {false, true}) {
        int retries{}, replacements{};
        std::array<std::pair<int, int>, 2> delivered{};
        for (int sampler = 0; sampler < 2; ++sampler) {
            const auto publish = [&](int value) { delivered.at(static_cast<std::size_t>(sampler)) = {sampler, value}; };
            const auto retry = [&] {
                ++retries;
                return permanent ? std::optional<int>{} : std::optional<int>{42};
            };
            expect(backend::deliver_streamed_texture(sampler ? std::optional<int>{} : shared, retry, publish, [&] {
                ++replacements;
                publish(93);
                return true;
            }), "a late failure still delivers a complete set");
        }
        backend::bind_streamed_samplers(solid, &fade, delivered, bind);
        expect(retries == 1 && replacements == int(permanent), "only the failed sampler retries, once");
        expect(bound[0] == std::array{41, permanent ? 93 : 42} && bound[0] == bound[1],
            "solid and fading passes see the recovered or replacement image together");
    }

    // A worker can finish after the last owner has left. Nothing takes the result, so shutdown must return it once.
    std::promise<void> finish;
    const auto waiting = finish.get_future().share();
    stream.request({7, 9}, [waiting] { waiting.wait(); return 43; }, false);
    while (stream.find({7, 9}) != Stream::Found::running) std::this_thread::yield();
    finish.set_value();
    const auto unused = stream.stop();
    expect(unused == std::vector{43}, "an in-flight texture with no remaining owner returns to the renderer for disposal");
}

// The few operations of the renderer's vector and box that StreamedPlaces uses.
struct Point final {
    float x{}, y{}, z{};
    [[nodiscard]] Point operator+(const Point& other) const { return {x + other.x, y + other.y, z + other.z}; }
    [[nodiscard]] Point operator*(const float factor) const { return {x * factor, y * factor, z * factor}; }
    [[nodiscard]] float length() const { return std::sqrt(x * x + y * y + z * z); }
};
struct Box final {
    Point position, size;
    [[nodiscard]] Box merge(const Box& other) const {
        const Point low{std::min(position.x, other.position.x), std::min(position.y, other.position.y), std::min(position.z, other.position.z)};
        const Point a = position + size, b = other.position + other.size;
        return {low, Point{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)} + low * -1.0F};
    }
};

// #12672: a waiting piece is looked for where its bones put it, and a shadow with holes in it counts as well as the piece.
void test_streamed_places() {
    namespace backend = eawr::presentation::godot_backend::detail;
    using Places = backend::StreamedPlaces<Box>;
    using Need = backend::TextureNeed;
    const space::ViewCull view({0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 0.25F, 1.0F), wide({0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 0.5F, 1.0F);
    const std::array<float, 3> sweep{-4000, 0, 0}; // the light comes from the side
    const auto seen = [&](const std::array<float, 3>& centre, const float radius, const bool shadow) {
        return view.visible(centre, radius, shadow ? sweep : std::array<float, 3>{});
    };
    const auto close_by = [&](const std::array<float, 3>& centre, const float radius) { return wide.visible(centre, radius, {}); };
    std::vector<Point> bones{{}, {}}; // where the pose moves each bone
    Point object{};
    const auto place = [&](const std::uint32_t bone, const Box& box) {
        return Box{box.position + object + (bone < bones.size() ? bones[bone] : Point{}), box.size};
    };
    const Box ten{{-5, -5, -5}, {10, 10, 10}};
    // One surface on one bone. The view is about 290 to each side at this distance.
    Places places;
    const auto need = [&](const std::uint64_t asset, const bool casts, const bool cutout) {
        return places.need(asset, {.may_cast = casts, .cutout = cutout}, place, seen, close_by);
    };
    places.wait(1, {{{0U, ten}}});
    object = {-2000, 0, 1000};
    expect(need(1, false, false) == Need::later, "a piece far from the view can wait");
    bones[0] = {1800, 0, 0};
    expect(need(1, false, false) == Need::now, "a bone that carries it into the view needs the texture in the same frame");
    bones[0] = {1550, 0, 0};
    expect(need(1, false, false) == Need::soon, "one that carries it close to the view puts it ahead in the queue");
    // The rest pose stands in the view, the bone has carried the piece out of it.
    object = {0, 0, 1000};
    bones[0] = {-2000, 0, 0};
    expect(need(1, false, false) == Need::later, "a piece its bone has carried away does not hold the frame up");

    // Vertices between two bones lie between their places: neither end is in the view, the middle is.
    places.wait(2, {{{0U, ten}, {1U, ten}}});
    bones = {{-600, 0, 0}, {600, 0, 0}};
    expect(need(2, false, false) == Need::now, "a skin stretched across the view is in it");
    // The same two bones on two surfaces: nothing is between them.
    places.wait(3, {{{0U, ten}}, {{1U, ten}}});
    expect(need(3, false, false) == Need::later, "separate surfaces leave the gap between them empty");
    bones[1] = {0, 0, 0};
    expect(need(3, false, false) == Need::now, "one surface in the view is enough");

    // A caster beside the view, on the side of the light.
    object = {3000, 0, 1000};
    bones = {{}, {}};
    places.wait(4, {{{Places::no_bone, ten}}});
    expect(need(4, true, true) == Need::now, "a shadow with holes in it needs the texture before the piece itself is seen");
    expect(need(4, true, false) == Need::soon, "a solid shadow is right without it and only hurries the request");
    expect(need(4, false, true) == Need::later, "a piece that casts nothing is not looked for by its shadow");
    const auto now = [&](const backend::PieceNow& piece) { return places.need(4, piece, place, seen, close_by); };
    expect(now({.opacity = 0.5F, .cutout = true}) == Need::later, "a fading piece casts no shadow, with holes or without");
    expect(now({.shown = false, .cutout = true}) == Need::later, "nor does a hidden one");
    object = {-3000, 0, 1000};
    expect(need(4, true, true) == Need::later, "nor one whose shadow falls away from the view");
    object = {0, 0, 1000};
    expect(now({.opacity = 0.5F}) == Need::now, "a fading piece in the view needs its texture");
    expect(now({.opacity = 0.0F}) == Need::later && now({.shown = false}) == Need::later, "one that is not drawn needs none");

    places.wait(7, {});
    expect(need(7, false, false) == Need::now, "a piece without a known place is never put off");

    // A small quad 100 units from a parent that turns toward the camera: the turn can bring it into the view from anywhere on
    // that circle, and its pose does not say so. Such a piece is not streamed, whatever carries the bone.
    eawr::assets::Model model;
    model.bones.resize(4);
    for (std::size_t bone = 0; bone < 4; ++bone) model.bones[bone].parent = static_cast<std::int32_t>(bone) - 1; // a chain
    model.meshes.resize(2);
    model.meshes[0].visible = true;
    model.meshes[0].bone = 3;
    model.meshes[0].submeshes.resize(1);
    model.meshes[1].bone = 1;
    model.meshes[1].submeshes.resize(1);
    expect(!backend::turns_with_camera(model), "a model without such a bone can be streamed");
    model.bones[3].billboard = 1;
    expect(backend::turns_with_camera(model), "a piece on a turning bone cannot");
    model.bones[3].billboard = 0;
    model.bones[1].billboard = 1;
    expect(backend::turns_with_camera(model), "nor one far below it");
    model.meshes[0].bone = 0;
    model.meshes[1].visible = false;
    expect(!backend::turns_with_camera(model), "a piece above it can, and what is not drawn does not count");
    model.meshes[0].bone = -1;
    model.meshes[0].submeshes[0].skin_bones = {0, 2};
    expect(backend::turns_with_camera(model), "a skin counts with each of its bones");
    model.bones[0].parent = 2;
    model.bones[1].billboard = 0;
    expect(!backend::turns_with_camera(model), "a broken parent chain ends");

    // A scaled parent and a child turned by 45 degrees: the box around the turned piece reaches the view, 194 against 250,
    // where the longest side alone does not.
    places.wait(8, {{{Places::no_bone, {{760 - 566, -141, 1000}, {1132, 282, 0}}}}});
    object = {};
    expect(!view.visible({760, 0, 1000}, std::sqrt(170000.0F), {}) && need(8, false, false) == Need::now,
        "a corner of a stretched piece counts");

    // What the effects themselves say: our tree cuts its leaves out, our plain hull does not. The translated text is checked where
    // it is made (shader_material_contracts).
    namespace legacy = eawr::presentation::godot_backend::legacy;
    const bool hull = backend::cuts_holes(legacy::mesh_shield::farseer_source), tree = backend::cuts_holes(legacy::tree::shader_source);
    expect(tree && !hull, "the shader text decides");

    // A wave of units out of view, beside it toward the light so that every shadow crosses it, with 40 bones each.
    Places wave;
    bones.assign(40, {});
    Places::Surface skin;
    for (std::uint32_t bone = 0; bone < 40; ++bone) skin.emplace_back(bone, ten);
    std::size_t waits = 0, hurries = 0;
    for (std::uint64_t unit = 0; unit < 200; ++unit) wave.wait(unit, {skin});
    const auto frame = [&] {
        for (std::uint64_t unit = 0; unit < 200; ++unit) {
            object = {2000.0F + 10.0F * static_cast<float>(unit), 0, 1000};
            const auto wanted = wave.need(unit, {.cutout = hull}, place, seen, close_by);
            if (wanted == Need::now) ++waits;
            if (wanted == Need::soon) ++hurries;
        }
    };
    frame();
    expect(hurries == 200, "each shadow of the wave reaches the view");
    expect(waits == 0 && wave.checks() == 200U * 40U, "unseen units are checked and do not hold the frame up");
    // Once an asset has its textures nothing of this is left: no box is kept and none is looked at.
    for (std::uint64_t unit = 0; unit < 200; ++unit) wave.ready(unit);
    const auto before = wave.checks();
    for (int again = 0; again < 100; ++again) frame();
    expect(wave.waiting() == 0 && wave.checks() == before && waits == 0, "an asset with its textures costs no check in any later frame");
}

// The whole way of a waiting texture while the only worker is busy: the bone turns the untransformed box, the object stretches
// it, the corner that comes into the view asks for the texture, and the renderer makes the queued job itself.
void test_streamed_corner_is_not_kept_waiting() {
    namespace backend = eawr::presentation::godot_backend::detail;
    using Stream = backend::TextureStream<int, std::function<std::optional<int>()>>;
    using Need = backend::TextureNeed;
    std::promise<void> release;
    const auto gate = release.get_future().share();
    Stream stream(1);
    stream.request({1, 1}, [gate] { gate.wait(); return 1; }, false);
    while (stream.find({1, 1}) != Stream::Found::running) std::this_thread::yield();
    int made{};
    stream.request({2, 2}, [&made] { ++made; return 42; }, false);

    const Box square{{-100, -100, 0}, {200, 200, 0}};
    float turn{};
    const auto place = [&](const std::uint32_t, const Box& box) {
        Point low{1e9F, 1e9F, 1e9F}, high{-1e9F, -1e9F, -1e9F};
        for (unsigned corner = 0U; corner < 8U; ++corner) {
            const Point at{box.position.x + (corner & 1U ? box.size.x : 0), box.position.y + (corner & 2U ? box.size.y : 0),
                box.position.z + (corner & 4U ? box.size.z : 0)};
            const Point to{4 * (at.x * std::cos(turn) - at.y * std::sin(turn)) + 760, at.x * std::sin(turn) + at.y * std::cos(turn), at.z + 1000};
            low = {std::min(low.x, to.x), std::min(low.y, to.y), std::min(low.z, to.z)};
            high = {std::max(high.x, to.x), std::max(high.y, to.y), std::max(high.z, to.z)};
        }
        return Box{low, high + low * -1.0F};
    };
    const space::ViewCull view({0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 0.25F, 1.0F);
    const auto seen = [&](const std::array<float, 3>& centre, const float radius, const bool) { return view.visible(centre, radius, {}); };
    const auto close_by = [](const std::array<float, 3>&, const float) { return false; };
    backend::StreamedPlaces<Box> places;
    places.wait(1, {{{0U, square}}});
    const auto deliver = [&]() -> std::optional<int> {
        if (places.need(1, {}, place, seen, close_by) != Need::now) return {};
        return stream.take({2, 2}, [] { return -1; });
    };
    expect(!deliver() && made == 0, "the part that is not turned yet ends before the view and waits");
    turn = 3.14159265F / 4;
    expect(deliver() == 42 && made == 1, "its turned corner is in the view, so its queued texture is made at once");
    expect(stream.find({1, 1}) == Stream::Found::running, "while the worker is still busy with another one");
    release.set_value();
}

// A part turned by 45 degrees on an object stretched by (4,1,1), at the right edge of the view: a corner is inside, and the
// longest column does not reach it. Groups and single places cull with the same sphere.
void test_turned_part_of_a_stretched_object() {
    const float k = std::sqrt(0.5F), half = std::sqrt(100.0F * 100.0F * 2.0F + 1.0F);
    const std::array<float, 3> x{4 * k, k, 0}, y{-4 * k, k, 0}, z{0, 0, 1};
    const float radius = space::stretched_radius(half, x, y, z);
    for (int step = 0; step < 720; ++step) { // no direction is stretched further than the bound
        const float turn = static_cast<float>(step) * 3.14159265F / 360.0F, a = std::cos(turn), b = std::sin(turn);
        const std::array<float, 3> to{x[0] * a + y[0] * b, x[1] * a + y[1] * b, 0};
        expect(half * std::hypot(to[0], to[1]) <= radius * 1.0001F, "the bound holds in every direction");
    }
    expect(std::fabs(space::stretched_radius(10.0F, {0, 3, 0}, {-2, 0, 0}, {0, 0, 1}) - 30.0F) < 1e-4F,
        "square columns keep the longest one");
    const space::ViewCull view({0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 0.25F, 1.0F);
    const std::array<float, 3> centre{755, 0, 1000};
    const float corner = centre[0] - std::fabs(100 * x[0] - 100 * y[0]);
    expect(corner > 0 && corner < 250, "a real corner lies inside the edge at 250");
    expect(!view.visible(centre, half * std::sqrt(8.5F), {}), "the longest column alone loses it");
    expect(view.visible(centre, radius, {}), "the group draws the part");
    struct Part { space::ParkedPlace parking{}; };
    space::ParkedPlaces<Part> parked;
    Part part;
    const auto seen = [&](const Part&, const std::array<float, 4>& at) { return view.visible({at[0], at[1], at[2]}, at[3], {}); };
    const auto stands = [&](const float reach) {
        expect(parked.place(part, {9000, 0, 1000, reach}, seen), "the first place is always sent");
        const bool sent = parked.place(part, {centre[0], centre[1], centre[2], reach}, seen);
        parked.unbound(part);
        return sent;
    };
    expect(stands(radius), "a part that leaves its group there gets its place");
    expect(!stands(half * std::sqrt(8.5F)), "and would wait unseen with the longest column alone");
}

// The texture stream makes each job once however it is asked for, and a take never misses.
void test_texture_stream() {
    using Stream = eawr::presentation::godot_backend::detail::TextureStream<int, std::function<std::optional<int>()>>;
    std::atomic<int> runs{0};
    const auto job = [&runs](const int value) -> Stream::Job { return [&runs, value] { ++runs; return std::optional<int>(value); }; };
    {
        Stream stream(2);
        for (int index = 0; index < 40; ++index) stream.request({7, static_cast<std::uint64_t>(index)}, job(index), index % 5 == 0);
        // a repeated request is the same job
        for (int index = 0; index < 40; ++index) stream.request({7, static_cast<std::uint64_t>(index)}, job(-1), true);
        for (int index = 39; index >= 0; --index) {
            const auto made = stream.take({7, static_cast<std::uint64_t>(index)}, job(-2));
            expect(made.has_value() && *made == index, "a taken texture is the job that was asked for");
            expect(stream.find({7, static_cast<std::uint64_t>(index)}) == Stream::Found::absent, "a taken texture leaves the stream");
        }
        expect(runs.load() == 40, "each job ran once however often it was asked for");
        // never asked: the caller's fallback makes it
        const auto fallback = stream.take({9, 9}, job(5));
        expect(fallback.has_value() && *fallback == 5 && runs.load() == 41, "an unasked texture is made by the fallback");
        // a failed job is a failed take, not a hang
        stream.request({3, 3}, [] { return std::optional<int>(); }, false);
        expect(!stream.take({3, 3}, job(0)).has_value(), "a failed job is a failed take");
        // what nobody takes is handed back at stop
        const auto finished = stream.finished();
        stream.request({4, 4}, job(44), false);
        while (stream.find({4, 4}) != Stream::Found::ready) std::this_thread::yield();
        expect(stream.finished() == finished + 1, "a job that is ready has been counted");
        const auto left = stream.stop();
        expect(left.size() == 1 && left.front() == 44, "an untaken texture is handed back at stop");
    }
}

// #12674: a texture nobody waits for any more is not kept until shutdown.
void test_texture_stream_unused() {
    namespace backend = eawr::presentation::godot_backend::detail;
    using Stream = backend::TextureStream<int, std::function<std::optional<int>()>>;
    const Stream::Key hull{1, 1}, light{2, 2}, blocker{9, 9};
    std::atomic<int> runs{0};
    const auto job = [&runs](const int value) -> Stream::Job { return [&runs, value] { ++runs; return std::optional<int>(value); }; };
    const auto finish = [](const Stream& stream, const std::uint64_t count) {
        while (stream.finished() < count) std::this_thread::yield();
    };
    // Two assets wait for the hull texture, one of them also for the light. The last one to leave ends the wait.
    backend::TextureWaiters waiters;
    waiters.add(hull);
    waiters.add(hull);
    waiters.add(light);
    expect(!waiters.last(hull) && waiters.last(light) && waiters.last(hull), "only the last waiting asset gives a texture up");
    expect(waiters.empty() && !waiters.last(hull), "an asset that is gone cannot leave twice");

    Stream stream(1);
    stream.request(hull, job(10), false);
    finish(stream, 1);
    expect(stream.discard(hull) == 10 && stream.find(hull) == Stream::Found::absent, "a finished texture comes back at once");
    expect(!stream.discard(hull).has_value(), "it comes back once");

    std::promise<void> release;
    const auto gate = release.get_future().share();
    stream.request(blocker, [gate] { gate.wait(); return std::optional<int>(90); }, false);
    while (stream.find(blocker) != Stream::Found::running) std::this_thread::yield();
    stream.request(light, job(20), false);
    expect(!stream.discard(light).has_value() && stream.find(light) == Stream::Found::absent, "a queued job is forgotten");
    expect(!stream.discard(blocker).has_value(), "a texture being made is not waited for");
    expect(stream.find(blocker) == Stream::Found::absent && stream.take_unwanted().empty(), "and is not offered meanwhile");
    release.set_value();
    finish(stream, 2);
    expect(stream.take_unwanted() == std::vector{90} && stream.take_unwanted().empty(), "it is handed over once when it is done");
    expect(runs.load() == 1, "the forgotten job never ran");

    if (failures) return; // the rest would wait for a job that never starts

    // A second asset asks while the texture of the first is still being made: it takes that very result.
    for (const bool asks : {true, false}) {
        std::promise<void> go;
        const auto wait = go.get_future().share();
        const auto before = stream.finished();
        stream.request(hull, [wait] { wait.wait(); return std::optional<int>(11); }, false);
        while (stream.find(hull) != Stream::Found::running) std::this_thread::yield();
        expect(!stream.discard(hull).has_value(), "the first asset leaves during the job");
        if (asks) {
            stream.request(hull, job(-1), true);
            expect(stream.find(hull) == Stream::Found::running, "the second asset takes the running job over");
            go.set_value();
        } else {
            std::thread later([&go] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); go.set_value(); });
            expect(stream.take(hull, job(-2)) == 11, "a take without a request takes the running job over as well");
            later.join();
            finish(stream, before + 1);
        }
        if (asks) {
            finish(stream, before + 1);
            expect(stream.take(hull, job(-2)) == 11, "and gets the texture the first one asked for");
        }
        expect(stream.take_unwanted().empty() && stream.find(hull) == Stream::Found::absent, "nothing is left over");
    }
    expect(runs.load() == 1, "neither takeover made the texture again");

    // A failed job leaves nothing to free. What was never collected still comes back at the end.
    std::promise<void> last;
    const auto open = last.get_future().share();
    const auto before = stream.finished();
    stream.request(light, [open] { open.wait(); return std::optional<int>(); }, false);
    while (stream.find(light) != Stream::Found::running) std::this_thread::yield();
    static_cast<void>(stream.discard(light));
    stream.request(blocker, [] { return std::optional<int>(91); }, false);
    last.set_value();
    finish(stream, before + 2);
    expect(stream.take_unwanted().empty(), "a failed job has no texture");
    expect(stream.stop() == std::vector{91} && stream.stop().empty(), "stop hands back the rest, once");
}

// #12673: the detail drops while a texture waits for its worker, or while the worker makes it. The pool has room again when
// it arrives, so nothing else would ever bring it to the size of the others.
void test_streamed_texture_after_drop() {
    namespace backend = eawr::presentation::godot_backend::detail;
    struct Texture final { std::uint32_t dropped{}; std::uint64_t bytes{}; };
    using Stream = backend::TextureStream<Texture, std::function<std::optional<Texture>()>>;
    using Budget = backend::TextureBudget;
    const Budget::MipEdges edges{{1024, 1024}, {512, 512}, {256, 256}, {128, 128}, {64, 64}};
    const auto bytes_at = [](const std::uint32_t drop) { return std::uint64_t{1024} * 1024U >> (2U * drop); };
    for (const bool started : {false, true}) { // the drop comes while the job is queued, or while it runs
        Budget budget;
        budget.set_override(64U << 20U);
        budget.add(100U << 20U); // far too much: the pool has to give way
        std::map<int, Texture> pool{{1, {0, bytes_at(0)}}};
        std::size_t rebuilt = 0;
        const auto rebuild = [&](const std::size_t limit) {
            std::size_t done = 0;
            for (auto& [name, texture] : pool) {
                static_cast<void>(name);
                const auto drop = Budget::usable_drop(edges, budget.drop());
                if (drop <= texture.dropped) continue;
                if (done == limit) return false;
                ++done;
                ++rebuilt;
                budget.downsized(texture.bytes, bytes_at(drop), 1);
                texture = {drop, bytes_at(drop)};
            }
            return true;
        };
        std::atomic<int> made{0};
        std::promise<void> release, reached;
        const auto gate = release.get_future().share();
        Stream stream(1);
        const auto make = backend::at_current_drop(budget, [&](const std::uint32_t drop) -> std::optional<Texture> {
            ++made;
            if (started) { // the size is chosen, the pixels are not finished
                reached.set_value();
                gate.wait();
            }
            const auto usable = Budget::usable_drop(edges, drop);
            return Texture{usable, bytes_at(usable)};
        });
        if (!started) {
            stream.request({9, 9}, [&]() -> std::optional<Texture> { reached.set_value(); gate.wait(); return Texture{}; }, false);
            reached.get_future().wait();
        }
        stream.request({1, 2}, make, false);
        stream.request({1, 2}, make, true); // a second asset with the same texture
        if (started) reached.get_future().wait();

        // The first drop comes to its end: the rest of the pool is smaller, and memory was freed besides.
        backend::TextureDropProgress progress;
        expect(budget.raise(), "the detail drops one level");
        progress.at_frame(budget, 1, [] { return std::uint64_t{0}; }, rebuild);
        budget.remove(99U << 20U, 1);
        expect(!progress.behind(budget.drop()) && pool.at(1).dropped == 1 && rebuilt == 1, "the pool reached the new size");
        release.set_value();
        const auto arrived = stream.take({1, 2}, make);
        expect(arrived.has_value() && made.load() == 1, "one texture is made for both assets");
        if (!arrived) return;
        expect(arrived->dropped == (started ? 0U : 1U), "a job that had to wait makes the size that is wanted now");
        budget.add(arrived->bytes);
        progress.arrived(budget, edges, arrived->dropped);
        pool.emplace(2, *arrived);
        progress.at_upload(budget, 2, rebuild);
        expect(!budget.over() && progress.behind(budget.drop()) == started, "with room, only the outdated texture is still behind");
        for (std::uint64_t frame = 3; frame < 6; ++frame)
            progress.at_frame(budget, frame, [] { return std::uint64_t{1U << 20U}; }, rebuild);
        expect(pool.at(2).dropped == 1 && pool.at(2).bytes == bytes_at(1), "the late texture ends at the size of the others");
        expect(rebuilt == (started ? 2U : 1U) && !progress.behind(budget.drop()), "and is made smaller once at most");
        expect(budget.state().resident_bytes == (1U << 20U) + pool.at(1).bytes + pool.at(2).bytes - bytes_at(0),
            "the memory is counted at that size");
    }
}

// #12680: the smaller levels of a texture that is drawn already come from a worker, once, and only while it is in use.
void test_wanted_chains() {
    namespace backend = eawr::presentation::godot_backend::detail;
    using Stream = backend::TextureStream<int, std::function<std::optional<int>()>>;
    using Chains = backend::WantedChains;
    const Chains::Key hull{1, 2}, light{3, 4}, other{5, 6};
    Stream stream(1);
    Chains chains;
    std::promise<void> release;
    const auto gate = release.get_future().share();
    std::atomic<int> runs{0};
    const auto start = [&](const Chains::Key& texture, const int value) {
        if (!chains.start(texture)) return;
        stream.request(Chains::job(texture), [&runs, gate, value] { gate.wait(); ++runs; return value > 0 ? std::optional<int>(value) : std::nullopt; }, false);
    };
    const auto finished = [&] { return chains.take([&](const Chains::Key& job) { return stream.find(job) == Stream::Found::ready; }); };
    start(hull, 10);
    start(hull, 11); // a second ship with the same texture
    start(light, 0);
    start(other, 30);
    expect(finished().empty() && !chains.empty(), "a frame goes on without the chains");
    expect(stream.find(hull) == Stream::Found::absent, "the job is not taken for the texture itself");
    expect(chains.drop(other) && !stream.discard(Chains::job(other)).has_value(), "the last ship with a texture takes its job along");
    release.set_value();
    while (stream.finished() < 2) std::this_thread::yield();
    expect(finished() == std::vector{hull, light} && chains.empty() && finished().empty(), "each finished chain is handed over once");
    expect(stream.discard(Chains::job(hull)) == 10 && !stream.discard(Chains::job(light)).has_value(), "a chain that failed leaves the texture as it is");
    expect(runs.load() == 2 && !chains.drop(hull), "one job for each texture in use");
}

// A frame that skips the pass over the waiting assets installs exactly what a pass in every frame installs, in the same
// frame and order: random arrivals, pool gains and losses, new assets and assets in the view.
void test_pending_texture_gate() {
    using Gate = eawr::presentation::godot_backend::detail::PendingTextureGate;
    constexpr std::uint32_t asset_count = 90, texture_count = 70, frames = 6000;
    std::minstd_rand engine(20261222U);
    const auto roll = [&engine](const std::uint32_t range) { return static_cast<std::uint32_t>(engine() % range); };
    std::vector<std::vector<std::uint32_t>> textures(asset_count);
    for (auto& used : textures) for (std::uint32_t index = 0; index <= roll(3); ++index) used.push_back(roll(texture_count));
    struct Side final {
        std::set<std::uint32_t> pending, pool, ready;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> installed; // frame, asset
        Gate gate;
        std::uint64_t finished{};
        std::uint32_t passes{};
    } every, gated;
    std::uint32_t quiet = 0;
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        std::vector<std::uint32_t> done, gained, lost, started;
        std::set<std::uint32_t> view;
        if (roll(12) == 0) for (std::uint32_t index = 0; index <= roll(3); ++index) done.push_back(roll(texture_count));
        if (roll(20) == 0) gained.push_back(roll(texture_count));
        if (roll(6) == 0) lost.push_back(roll(texture_count));
        if (roll(15) == 0) for (std::uint32_t index = 0; index <= roll(8); ++index) started.push_back(roll(asset_count));
        if (roll(25) == 0) view.insert(roll(asset_count));
        const auto run = [&](Side& side, const bool always) {
            for (const auto texture : done) { side.ready.insert(texture); ++side.finished; }
            const auto gain = [&side](const std::uint32_t texture) { if (side.pool.insert(texture).second) side.gate.note(); };
            for (const auto texture : gained) gain(texture);
            for (const auto texture : lost) side.pool.erase(texture);
            for (const auto asset : started) if (side.pending.insert(asset).second) side.gate.note();
            const bool in_view = std::any_of(view.begin(), view.end(), [&side](const auto asset) { return side.pending.contains(asset); });
            const bool due = side.gate.due(side.finished, in_view);
            if (!always && !due) return false;
            ++side.passes;
            const std::vector<std::uint32_t> waiting(side.pending.begin(), side.pending.end());
            for (const auto asset : waiting) {
                const bool complete = std::all_of(textures[asset].begin(), textures[asset].end(),
                    [&side](const auto texture) { return side.pool.contains(texture) || side.ready.contains(texture); });
                if (!complete && !view.contains(asset)) continue;
                for (const auto texture : textures[asset]) { side.ready.erase(texture); gain(texture); }
                side.pending.erase(asset);
                side.installed.emplace_back(frame, asset);
            }
            return true;
        };
        run(every, true);
        if (!run(gated, false)) ++quiet;
        expect(every.pending == gated.pending && every.pool == gated.pool && every.ready == gated.ready,
            "a skipped pass leaves nothing behind");
        if (failures) return;
    }
    expect(every.installed == gated.installed && every.installed.size() > 200, "the same assets are installed in the same frames");
    expect(every.passes == frames && gated.passes + quiet == frames && quiet > frames / 2, "quiet frames skip the pass");
    Gate gate;
    expect(gate.due(0, false) && !gate.due(0, false), "the first frame looks, the next one does not");
    expect(gate.due(1, false) && !gate.due(1, false), "a finished job is one pass");
    gate.note();
    expect(gate.due(1, false) && !gate.due(1, false), "a noted texture is one pass");
    expect(gate.due(1, true) && gate.due(1, true) && !gate.due(1, false), "a waiting asset in the view is served at once");
}

void test_map_prop_textures() {
    using eawr::presentation::godot_backend::map_prop_surfaces;
    using Assets = std::vector<eawr::sim::AssetId>;
    struct Slot final {
        EntityId live_entity{};
        bool launch_slot{}, death_clone{}, projectile_slot{}, placement_preview{}, breakoff{};
    };
    const std::array<EntityId, 3> props{3, 7, 11};
    std::vector<Slot> slots{{}, {4}, {7}, {3}, {11}, {3}};
    std::vector<Assets> surfaces{{1}, {2}, {6, 8, 6}, {8, 5}, {9}};
    expect(map_prop_surfaces(slots, surfaces, props) == Assets{6, 8, 5, 9},
        "FW-24: only unfogged live props count, in first surface order, stopping at the shorter table");
    expect(map_prop_surfaces(slots, surfaces, {}).empty(), "no classified props means no warm-up");
    slots = {{3, true}, {7, false, true}, {11, false, false, true},
             {7, false, false, false, true}, {3, false, false, false, false, true}};
    expect(map_prop_surfaces(slots, surfaces, props).empty(), "auxiliary slots never request prop textures");
    slots.assign(257, Slot{4});
    slots[255] = slots[256] = Slot{7};
    surfaces.assign(257, Assets{1});
    surfaces.back() = {2};
    expect(map_prop_surfaces(slots, surfaces, props) == Assets{1}, "only the first 256 placements are inspected");
    slots.assign(2, Slot{7});
    surfaces = {Assets(511, 1), {2, 3}};
    expect(map_prop_surfaces(slots, surfaces, props) == Assets{1, 2}, "duplicates spend the 512 reference budget");
    surfaces.front().clear();
    for (unsigned id = 1; id <= 65; ++id) surfaces.front().push_back(id);
    const auto limited = map_prop_surfaces(slots, surfaces, props);
    expect(limited.size() == 64 && limited.back() == 64, "at most 64 distinct surfaces reach optional admission");
}

void test_land_damage_assets() {
    using Stages = std::vector<eawr::presentation::ui::DamageStage>;
    eawr::presentation::godot_backend::LandDamageAssets damage;
    damage.add(0, Stages{{1.0, 7}}, 7);
    damage.add(1, Stages{{0.5, 2}, {0.5, 5}, {0.0, 8}}, 5);
    damage.add(2, Stages{{0.0, 7}}, std::nullopt);
    damage.add(3, Stages{}, 7);
    struct Surface {
        std::optional<std::size_t> live;
        std::optional<std::uint32_t> alternate;
        eawr::sim::RenderInstance instance;
    };
    const std::vector<Surface> pieces{
        {0, 7, {1, 90, {}}}, {1, 0, {2, 20, {}}}, {1, 5, {3, 90, {}}}, {1, 5, {4, 30, {}}},
        {1, 2, {5, 40, {}}}, {1, 8, {6, 50, {}}}, {2, 7, {7, 60, {}}}, {3, 7, {8, 70, {}}},
        {4, 7, {9, 80, {}}}, {0, std::nullopt, {10, 10, {}}}, {std::nullopt, 7, {11, 11, {}}}};
    expect(damage.surfaces(pieces) == std::vector<eawr::sim::AssetId>{90, 20, 30},
        "only reachable damage surfaces of placed slots, once per upload in composition order");
}

int main() {
    test_surface_bind_poses();
    test_linear_frame_budget();
    test_append_equals_rebuild();
    test_entries_of_a_piece();
    test_gathered_pieces_equal_full_walk();
    test_compose_slot_growth();
    test_compose_slot_rollback();
    test_attachment_marks();
    test_attachment_marks_extend_equals_configure();
    test_identity_piece_conversion();
    test_animated_mounts();
    test_exact_parallel_compose();
    test_parallel_visibility_and_palettes();
    test_view_cull_sweep();
    test_parked_places();
    test_unit_texture_delivery();
    test_streamed_places();
    test_streamed_corner_is_not_kept_waiting();
    test_turned_part_of_a_stretched_object();
    test_texture_stream();
    test_land_damage_assets();
    test_map_prop_textures();
    test_texture_stream_unused();
    test_streamed_texture_after_drop();
    test_wanted_chains();
    test_pending_texture_gate();
    if (failures) return 1;
    std::cout << "population piece index contracts passed\n";
}
