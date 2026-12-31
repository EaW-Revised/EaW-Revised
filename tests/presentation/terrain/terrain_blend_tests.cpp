#include "terrain_test_support.hpp"

namespace eawr_terrain_test {

namespace {

constexpr float pi_f = 3.14159265F;

void rotate_rows(std::array<std::array<float, 3>, 3>& m, const std::size_t a, const std::size_t b,
                 const float angle) {
    const float s = std::sin(angle);
    const float c = std::cos(angle);
    for (auto& row : m) {
        const float first = row[a];
        const float second = row[b];
        row[a] = c * first + s * second;
        row[b] = -s * first + c * second;
    }
}

// The retail rows are rebuilt here from the transform's own steps, so the
// closed form in retail_texgen is checked against the construction.
std::array<std::array<float, 3>, 3> retail_rows(const eawr::presentation::terrain::LayerMapping& mapping) {
    std::array<std::array<float, 3>, 3> m{};
    for (std::size_t i = 0; i < 3; ++i) m[i][i] = 1.0F / mapping.tile_size;
    rotate_rows(m, 1, 2, mapping.tilt);     // Rotate_X
    rotate_rows(m, 0, 1, mapping.rotation); // Rotate_Z
    return m;
}

bool same_axis(const eawr::assets::Vec3f axis, const std::array<float, 3>& row) {
    return near_value(axis.x, row[0], 1e-5F) && near_value(axis.y, row[1], 1e-5F)
        && near_value(axis.z, row[2], 1e-5F);
}

float wrapped(const float angle) {
    constexpr float full_turn = 6.28318531F;
    const float turn = std::fmod(angle, full_turn);
    return turn < 0.0F ? turn + full_turn : turn;
}

// --- Blend descriptors and bilinear weights --------------------------
void blend_descriptor_tests() {
    using namespace eawr::presentation::terrain;
    auto blended = synthetic_map(2, 2);
    blended.terrain->samples[0].material_slot = 0;
    blended.terrain->samples[1].material_slot = 1;
    blended.terrain->samples[2].material_slot = 1;
    blended.terrain->samples[3].material_slot = 1;
    blended.terrain->materials[1].fields = {
        {0x07, 0, f32(8.0F)}, {0x08, 0, f32(0.0F)},
        {0x09, 0, f32(0.0F)}, {0x0a, 0, vec3(0.25F, 0.5F, 0.75F)}};
    const auto blend = blend_map(blended);
    expect(blend && blend.value().layers.size() == 2
               && blend.value().sample_layers == std::vector<std::uint8_t>({0, 1, 1, 1}),
           "sample slots are compacted into stable blend layer indices");
    if (blend) {
        const auto& mapping = blend.value().layers[1].mapping;
        const auto axes = retail_texgen(mapping);
        expect(near_value(mapping.tile_size, 8.0F) && near_value(mapping.tint.y, 0.5F)
                   && near_value(axes.u_axis.x, 0.125F) && near_value(axes.v_axis.y, 0.125F),
               "tile size and tint minis decode into the layer texgen");
        const auto weights = blend_weights(blend.value(), 10.0F, 10.0F);
        expect(weights.size() == 2 && weights[0].layer == 0 && weights[1].layer == 1
                   && near_value(weights[0].weight, 0.25F)
                   && near_value(weights[1].weight, 0.75F),
               "three corners sharing a layer combine their bilinear weights");
    }
}

// --- Layer order and hard edges (docs/behaviour/land-ground-layers.md) ---
eawr::presentation::terrain::BlendMap layered(const std::uint32_t width, const std::uint32_t height,
                                              const std::vector<std::uint8_t>& slots, const std::vector<bool>& marked,
                                              const int hole_slot = -1) {
    auto map = synthetic_map(width, height, marked.size(), false);
    for (std::size_t index = 0; index < slots.size(); ++index) map.terrain->samples[index].material_slot = slots[index];
    for (std::size_t slot = 0; slot < marked.size(); ++slot) {
        map.terrain->materials[slot].fields = {{0x12, 0, {std::byte{static_cast<std::uint8_t>(marked[slot] ? 1 : 0)}}}};
    }
    if (hole_slot >= 0) map.terrain->materials[static_cast<std::size_t>(hole_slot)].fields = {{0x23, 0, {std::byte{1}}}};
    auto result = eawr::presentation::terrain::blend_map(map);
    expect(static_cast<bool>(result), "a layered synthetic map blends");
    return result ? std::move(result.value()) : eawr::presentation::terrain::BlendMap{};
}

bool shows(const eawr::presentation::terrain::CellLayers& cell, const std::vector<std::pair<int, int>>& expected) {
    if (cell.count != expected.size()) return false;
    for (std::size_t index = 0; index < expected.size(); ++index) {
        if (cell.layer[index] != expected[index].first || cell.corners[index] != expected[index].second) return false;
    }
    return true;
}

// GRL-10 of docs/behaviour/land-ground-relief.md.
void corner_normal_tests() {
    using namespace eawr::presentation::terrain;
    auto map = synthetic_map(3, 3);
    for (auto& sample : map.terrain->samples) sample.height_sample = 0;
    const auto rise = [&map](const std::size_t index) {
        for (auto& sample : map.terrain->samples) sample.height_sample = 0;
        map.terrain->samples[index].height_sample = 1000;
        const auto normal = corner_normals(map)[4];
        return std::pair{-normal.x / normal.z, -normal.y / normal.z};
    };
    const float step = 1000.0F * map.terrain->height_scale / map.terrain->cell_spacing;
    const auto flat = corner_normals(map);
    expect(flat.size() == 9 && near_value(flat[4].z, 1.0F) && near_value(flat[4].x, 0.0F), "GRL-10: flat ground looks up");
    const auto straight = rise(5), corner = rise(8), before = rise(1);
    expect(near_value(straight.first, step / 4.0F) && near_value(straight.second, 0.0F),
           "GRL-10: a straight neighbour counts for a quarter of the rise");
    expect(near_value(corner.first, step / 8.0F) && near_value(corner.second, step / 8.0F),
           "GRL-10: a neighbour across the corner counts half as much, along both sides");
    expect(near_value(before.first, 0.0F) && near_value(before.second, -step / 4.0F), "GRL-10: the slope keeps its side");
    map.terrain.reset();
    expect(corner_normals(map).empty(), "no terrain, no normals");
}

// Where a shadow falls on level ground, on a step up and beyond the map.
void shadow_landing_tests() {
    using namespace eawr::presentation::terrain;
    auto map = synthetic_map(9, 9);
    for (auto& sample : map.terrain->samples) sample.height_sample = 0;
    const float cell = static_cast<float>(map.terrain->cell_spacing);
    const auto meets = [](const std::optional<eawr::assets::Vec3f>& at, const float x, const float y, const float z) {
        return at && near_value(at->x, x, 0.01F) && near_value(at->y, y, 0.01F) && near_value(at->z, z, 0.01F);
    };
    const auto level = ground_heights(map);
    expect(level.width == 9 && level.height == 9 && level.samples.size() == 81, "one height for each sample");
    const eawr::assets::Vec3f top{6.3F * cell, 4.0F * cell, 2.0F * cell};
    expect(meets(shadow_landing(level, top, {1.0F, 0.0F, 1.0F}), 4.3F * cell, 4.0F * cell, 0.0F), "on level ground the shadow is as long as the point is high");
    expect(meets(shadow_landing(level, top, {0.0F, 0.0F, 1.0F}), 6.3F * cell, 4.0F * cell, 0.0F), "under a light from straight above it lies below");
    auto stepped = level;
    for (std::size_t row = 0; row < 9; ++row) for (std::size_t column = 0; column <= 5; ++column) stepped.samples[row * 9 + column] = cell;
    // The ground rises between the samples 6 and 5: the ray x - 4.3 meets the slope 6 - x.
    expect(meets(shadow_landing(stepped, top, {1.0F, 0.0F, 1.0F}), 5.15F * cell, 4.0F * cell, 0.85F * cell), "rising ground catches it earlier");
    // A crest one sample wide is not stepped over, along the grid or across it, nor in the last cell before the edge of the map.
    auto crest = level;
    for (std::size_t row = 0; row < 9; ++row) crest.samples[row * 9 + 4] = cell;
    expect(meets(shadow_landing(crest, {6.25F * cell, 4.0F * cell, 1.5F * cell}, {1.0F, 0.0F, 0.25F}), 4.05F * cell, 4.0F * cell, 0.95F * cell), "a narrow crest catches the shadow");
    auto turned = level;
    for (std::size_t column = 0; column < 9; ++column) turned.samples[4 * 9 + column] = cell;
    expect(meets(shadow_landing(turned, {4.0F * cell, 1.75F * cell, 1.5F * cell}, {0.0F, -1.0F, 0.25F}), 4.0F * cell, 3.95F * cell, 0.95F * cell), "and so does one across the other axis");
    expect(meets(shadow_landing(level, {0.7F * cell, 4.0F * cell, 0.6F * cell}, {1.0F, 0.0F, 1.0F}), 0.1F * cell, 4.0F * cell, 0.0F), "the last cell counts up to the edge");
    // One raised sample in the way of a ray that runs diagonally: inside a cell the ground is curved.
    auto peak = level;
    peak.samples[4 * 9 + 4] = cell;
    expect(meets(shadow_landing(peak, {6.0F * cell, 6.0F * cell, 0.5F * cell}, {1.0F, 1.0F, 0.0001F}), (5.0F - std::sqrt(0.5F)) * cell,
           (5.0F - std::sqrt(0.5F)) * cell, 0.5F * cell), "on a single peak the curved ground is met on its near side");
    expect(!shadow_landing(level, {1.0F * cell, 4.0F * cell, 2.0F * cell}, {1.0F, 0.0F, 1.0F}), "a shadow that leaves the map lands nowhere");
    expect(!shadow_landing(level, top, {1.0F, 0.0F, -1.0F}) && !shadow_landing(level, {6.0F * cell, 4.0F * cell, -1.0F}, {1.0F, 0.0F, 1.0F}),
           "nor does one of a light from below or of a point in the ground");
    map.terrain.reset();
    expect(ground_heights(map).samples.empty() && !shadow_landing(ground_heights(map), top, {1.0F, 0.0F, 1.0F}), "no terrain, no landing");
}

void layer_order_tests() {
    using namespace eawr::presentation::terrain;
    // One cell with three slots: 0 at two corners, 1 and 2 at one each.
    const auto three = layered(2, 2, {0, 1, 2, 0}, {false, false, false});
    expect(shows(cell_layers(three, 0, 0), {{0, 0x0F}, {1, 0x02}, {2, 0x04}}),
           "GND-03: the lowest layer covers its cell, the others start at their corners");
    const auto weights = blend_weights(three, 10.0F, 10.0F);
    expect(weights.size() == 3 && near_value(weights[0].weight, 0.5625F) && near_value(weights[1].weight, 0.1875F)
               && near_value(weights[2].weight, 0.25F),
           "GND-02: each layer lies over the ones below it, not in an even mix");

    // Slot 0 on the left, 1 on the right; the cell between them.
    const std::vector<std::uint8_t> halves{0, 0, 1, 1, 0, 0, 1, 1};
    const auto soft = layered(4, 2, halves, {false, false});
    const auto hard = layered(4, 2, halves, {false, true});
    const auto lower = layered(4, 2, halves, {true, false});
    expect(shows(cell_layers(soft, 1, 0), {{0, 0x0F}, {1, 0x0A}}), "two ordinary textures fade over one cell");
    expect(shows(cell_layers(hard, 1, 0), {{1, 0x0F}}), "GND-04: a marked texture fills the cell and hides the lower one");
    expect(shows(cell_layers(hard, 0, 0), {{0, 0x0F}}) && shows(cell_layers(hard, 2, 0), {{1, 0x0F}}),
           "GND-04: the marked texture ends on the cell line");
    expect(shows(cell_layers(lower, 1, 0), {{0, 0x0F}, {1, 0x0A}}), "GND-04: a higher ordinary texture still fades over a marked one");
    const auto at_line = blend_weights(hard, 19.9F, 5.0F);
    const auto past_line = blend_weights(hard, 20.1F, 5.0F);
    expect(at_line.size() == 1 && at_line[0].layer == 0 && past_line.size() == 1 && past_line[0].layer == 1,
           "the reference weights jump at the cell line");
}

void shared_corner_tests() {
    using namespace eawr::presentation::terrain;
    // Slot 1 is the lowest one of the right cell, so it also counts at the corner that names slot 2 in the left cell.
    const std::vector<std::uint8_t> row{0, 2, 1, 1, 1, 1};
    const auto joined = layered(3, 2, row, {false, false, false});
    expect(shows(cell_layers(joined, 1, 0), {{1, 0x0F}, {2, 0x01}}) && shows(cell_layers(joined, 0, 0), {{0, 0x0F}, {1, 0x0E}, {2, 0x02}}),
           "GND-05: a corner raised by one cell counts in its neighbour");
    // The same six samples with the shared corner on the line between two patches.
    constexpr std::uint32_t width = patch_cells + 2;
    std::vector<std::uint8_t> wide(static_cast<std::size_t>(width) * 2, 0);
    for (std::uint32_t line = 0; line < 2; ++line) {
        for (std::uint32_t column = 0; column < 3; ++column) {
            wide[static_cast<std::size_t>(line) * width + patch_cells - 1 + column] = row[line * 3 + column];
        }
    }
    const auto apart = layered(width, 2, wide, {false, false, false});
    expect(shows(cell_layers(apart, patch_cells - 1, 0), {{0, 0x0F}, {1, 0x0C}, {2, 0x02}}),
           "GND-01: a cell of another patch does not raise the corner");
}

void water_view_tests() {
    using namespace eawr::presentation::water_view;
    // An area as a camera sees it: narrow near the eye, wide far away.
    Area seen;
    for (const Place& corner : {Place{-100.0F, 0.0F}, Place{100.0F, 0.0F}, Place{400.0F, -600.0F}, Place{-400.0F, -600.0F}}) seen.add(corner);
    expect(overlaps(seen, {-10.0F, -20.0F, 10.0F, -10.0F}) && overlaps(seen, {-2000.0F, -2000.0F, 2000.0F, 2000.0F}),
           "a piece inside the picture and one around it are seen");
    expect(overlaps(seen, {380.0F, -900.0F, 700.0F, -580.0F}), "a piece at a corner of the picture is seen");
    expect(!overlaps(seen, {250.0F, -200.0F, 570.0F, 0.0F}), "a piece beside the slanted edge is not seen, though the boxes meet");
    expect(!overlaps(seen, {-50.0F, 10.0F, 50.0F, 300.0F}), "a piece behind the picture is not seen");
    const std::vector<Rectangle> pieces{{250.0F, -200.0F, 570.0F, 0.0F}, {-50.0F, 10.0F, 50.0F, 300.0F}};
    expect(!any_seen(seen, pieces) && !any_seen(seen, {}) && !any_seen(Area{}, pieces), "no mirror picture without water in view");

    // The horizon in the middle of the picture: the eye 10 above the water looks along -z, half angles of 45 degrees, far plane 100.
    const Rectangle sea{-1000.0F, -1000.0F, 1000.0F, 1000.0F};
    View level{.eye = {0.0F, 10.0F, 0.0F}, .right = {1.0F, 0.0F, 0.0F}, .up = {0.0F, 1.0F, 0.0F}, .ahead = {0.0F, 0.0F, -1.0F},
        .tan_x = 1.0F, .tan_y = 1.0F, .near_plane = 1.0F, .far_plane = 100.0F};
    const Area ahead = seen_area(level, 0.0F, sea);
    expect(overlaps(ahead, {-5.0F, -80.0F, 5.0F, -75.0F}) && overlaps(ahead, {-5.0F, -99.0F, 5.0F, -98.0F}),
           "water straight ahead is seen up to the far plane");
    expect(overlaps(ahead, {90.0F, -99.0F, 94.0F, -96.0F}), "so is water at the far corners, farther from the eye than the far plane is deep");
    expect(!overlaps(ahead, {-5.0F, -120.0F, 5.0F, -101.0F}), "nothing is seen behind the far plane");
    expect(!overlaps(ahead, {-5.0F, -9.0F, 5.0F, -6.0F}) && !overlaps(ahead, {-5.0F, 20.0F, 5.0F, 30.0F}),
           "nor below the lower edge of the picture, nor behind the eye");
    expect(!overlaps(ahead, {60.0F, -50.0F, 70.0F, -40.0F}), "nor beside it");
    // Straight down: a square under the eye, as wide as the height.
    View down = level;
    down.up = {0.0F, 0.0F, -1.0F};
    down.ahead = {0.0F, -1.0F, 0.0F};
    const Area below = seen_area(down, 0.0F, sea);
    expect(below.count >= 4 && overlaps(below, {9.0F, 9.0F, 12.0F, 12.0F}) && !overlaps(below, {10.5F, -2.0F, 12.0F, 2.0F}),
           "looking down, the picture's square is seen");
    down.far_plane = 9.0F;
    expect(seen_area(down, 0.0F, sea).count == 0, "water deeper than the far plane is not seen");
    // Upwards: the water leaves the picture.
    View upward = level;
    upward.up = {0.0F, 0.6F, 0.8F};
    upward.ahead = {0.0F, 0.8F, -0.6F};
    expect(!any_seen(seen_area(upward, 0.0F, sea), std::vector<Rectangle>{sea}), "a camera that looks up sees no water");
}

void hole_corner_tests() {
    using namespace eawr::presentation::terrain;
    // Slot 2 is a hole at one corner; slot 1 is paving (marked) or natural ground beside it, slot 0 natural ground.
    const std::vector<std::uint8_t> corner{0, 1, 2, 0};
    const auto natural = layered(2, 2, corner, {false, false, false}, 2);
    const auto paving = layered(2, 2, corner, {false, true, false}, 2);
    expect(natural.layers.size() == 2 && natural.sample_layers[2] == BlendMap::hole_layer, "a hole is not in the list of layers");
    expect(shows(cell_layers(natural, 0, 0), {{0, 0x0F}, {1, 0x02}}),
           "GND-06: natural ground at a hole keeps its own weights and the lowest layer covers the hole's corner");
    expect(shows(cell_layers(paving, 0, 0), {{1, 0x0F}}), "GND-04/06: paving at a hole fills the cell");
    // Only one texture and the hole; the hole has the lower number (LWD-27, not followed) or the higher one.
    for (const int hole : {0, 1}) {
        for (const bool marked : {false, true}) {
            const auto low = static_cast<std::uint8_t>(hole), ground = static_cast<std::uint8_t>(1 - hole);
            const auto edge = layered(3, 2, {ground, ground, low, ground, low, low}, {marked, marked}, hole);
            expect(shows(cell_layers(edge, 0, 0), {{0, 0x0F}}) && shows(cell_layers(edge, 1, 0), {{0, 0x0F}}),
                   "LWD-24: the ground stays solid up to the line of the cell at a hole");
            const auto weights = blend_weights(edge, 30.0F, 10.0F);
            expect(weights.size() == 1 && weights[0].layer == 0 && near_value(weights[0].weight, 1.0F),
                   "LWD-24: a hole takes no share of the colour");
        }
    }
    // Slot 0 on the far left, slot 1 at the hole: the first cell without ground takes slot 1, not the map's lowest layer.
    const auto beside = layered(5, 2, {0, 1, 2, 2, 2, 0, 1, 2, 2, 2}, {false, false, false}, 2);
    expect(cell_layers(beside, 2, 0).count == 0 && shows(table_layers(beside, 2, 0), {{1, 0x0F}}),
           "a cell that is left out has the texture of its drawn neighbour for the pixels on their line");
    expect(shows(table_layers(beside, 1, 0), {{1, 0x0F}}) && table_layers(beside, 3, 0).count == 0,
           "a drawn cell keeps its own layers, and one without a drawn neighbour has none");
    const auto empty = layered(3, 2, {0, 1, 1, 0, 1, 1}, {false, false}, 1);
    expect(cell_layers(empty, 1, 0).count == 0 && blend_weights(empty, 30.0F, 10.0F).empty(), "a cell with four holes has no layer");
}

// --- Layer projection: the retail TexU/TexV on every fragment --------
void retail_projection_tests() {
    using namespace eawr::presentation::terrain;
    bool retail_matches_construction = true;
    bool wrapping_keeps_axes = true;
    for (const float tilt : {-4.0F, -pi_f / 2.0F, -0.8029F, -2e-4F, 0.0F, 2e-4F, 0.8029F,
                             pi_f / 2.0F, 1.2217F, pi_f, 4.0F}) {
        for (const float rotation : {-1.2F, 0.0F, 0.5585F, 2.932F, 4.765F, 7.5F}) {
            const LayerMapping mapping{50.0F, rotation, tilt, {1.0F, 1.0F, 1.0F}};
            const TexGen retail = retail_texgen(mapping);
            const auto rows = retail_rows(mapping);
            retail_matches_construction = retail_matches_construction
                && same_axis(retail.u_axis, rows[0]) && same_axis(retail.v_axis, rows[1]);
            // The viewer's parameter texture stores both angles wrapped into
            // [0, 2pi) and no sign; the axes must not change.
            const TexGen stored = retail_texgen({50.0F, wrapped(rotation), wrapped(tilt), {}});
            wrapping_keeps_axes = wrapping_keeps_axes
                && same_axis(stored.u_axis, {retail.u_axis.x, retail.u_axis.y, retail.u_axis.z})
                && same_axis(stored.v_axis, {retail.v_axis.x, retail.v_axis.y, retail.v_axis.z});
        }
    }
    expect(retail_matches_construction,
           "retail TexU/TexV are rows 0 and 1 of Scale, Rotate_X(tilt), Rotate_Z(rotation)");
    expect(wrapping_keeps_axes,
           "rotation and tilt wrapped into [0, 2pi) keep the retail axes for every sign");
}

void rotation_sign_tests() {
    using namespace eawr::presentation::terrain;
    // #125: the rotation sign on flat ground. A quarter turn sends U from
    // source +X to -Y and V from +Y to +X, so a positive rotation turns the
    // texture clockwise seen from +Z. The viewer's earlier flat projection,
    // U = (cos r, sin r, 0) / tile, turned it the other way.
    const TexGen quarter = retail_texgen({10.0F, pi_f / 2.0F, 0.0F, {}});
    const TexGen authored = retail_texgen({50.0F, 0.5585F, 0.0F, {}});
    expect(same_axis(quarter.u_axis, {0.0F, -0.1F, 0.0F}) && same_axis(quarter.v_axis, {0.1F, 0.0F, 0.0F})
               && authored.u_axis.x > 0.0F && authored.u_axis.y < 0.0F
               && authored.v_axis.x > 0.0F && authored.v_axis.y > 0.0F
               && near_value(authored.u_axis.x * authored.v_axis.y - authored.u_axis.y * authored.v_axis.x,
                             1.0F / 2500.0F, 1e-8F),
           "a positive layer rotation turns U toward source -Y, clockwise seen from +Z, unmirrored");

    const LayerMapping upright_wall{50.0F, 0.0F, pi_f / 2.0F, {1.0F, 1.0F, 1.0F}};
    expect(retail_texgen(upright_wall).v_axis.z < 0.0F
               && retail_texgen({50.0F, 0.0F, 0.8029F, {}}).v_axis.z < 0.0F
               && retail_texgen({50.0F, 0.0F, -0.8029F, {}}).v_axis.z > 0.0F
               && retail_texgen({50.0F, 0.5585F, 0.0F, {}}).v_axis.z == 0.0F,
           "a positive retail tilt leans V down source Z, a negative one up, zero not at all");
    expect(retail_texgen({50.0F, 0.0F, pi_f, {}}).v_axis.y < 0.0F
               && retail_texgen({50.0F, 0.0F, -0.8029F, {}}).v_axis.y > 0.0F,
           "a tilt past a quarter turn mirrors V, a small negative one does not");
}

void authored_tilt_tests() {
    using namespace eawr::presentation::terrain;
    // blend_map carries the authored descriptor through, not a per-map choice
    // of tilt sign.
    auto cliff = synthetic_map(3, 3);
    for (std::size_t i = 0; i < cliff.terrain->samples.size(); ++i) {
        cliff.terrain->samples[i].material_slot = 1;
        cliff.terrain->samples[i].height_sample =
            static_cast<std::int16_t>(1000 - static_cast<int>(i / 3) * 1000);
    }
    bool authored_tilt_kept = true;
    for (const float tilt : {-0.8029F, 0.0F, 0.8029F}) {
        cliff.terrain->materials[1].fields = {{0x09, 0, f32(tilt)}};
        const auto cliff_blend = blend_map(cliff);
        authored_tilt_kept = authored_tilt_kept && cliff_blend
            && cliff_blend.value().layers.size() == 1
            && cliff_blend.value().layers[0].mapping.tilt == tilt;
    }
    expect(authored_tilt_kept, "steep layers keep their authored tilt, negative ones included");
}

// Effective FoC family-zero maps: only um11 mixes water and road track types.
void family_zero_selection_tests(eawr::assets::Map& wet, const eawr::assets::RawChunk& river) {
    using namespace eawr::presentation::terrain;
    struct FamilyZeroCase final {
        const char* name;
        std::uint32_t mode;
        std::uint32_t non_water_type;
        std::size_t groups;
        std::size_t water_tracks;
    };
    constexpr std::array family_zero_cases{
        FamilyZeroCase{"_land_planet_bespin_01", 4, 1, 4, 0},
        FamilyZeroCase{"_land_planet_utapau_01", 4, 1, 18, 0},
        FamilyZeroCase{"_mp_land_bespin", 4, 1, 4, 0},
        FamilyZeroCase{"_mp_land_naboo", 5, 2, 4, 0},
        FamilyZeroCase{"_mp_land_utapau", 4, 1, 18, 0},
        FamilyZeroCase{"um01_a_crimelord_unleashed", 4, 1, 8, 0},
        FamilyZeroCase{"um04_visions_of_the_past", 4, 1, 65, 0},
        FamilyZeroCase{"um11_raiders_of_the_lost_holocron", 4, 1, 231, 42},
    };
    for (const auto& entry : family_zero_cases) {
        wet.water_records[0].fields[1].bytes[0] = std::byte{0};
        auto group = river;
        group.children[0].payload.clear();
        mini(group.children[0].payload, 0x01, {std::byte{static_cast<std::uint8_t>(entry.mode)}, std::byte{0}, std::byte{0}, std::byte{0}});
        mini(group.children[0].payload, 0x10, {std::byte{static_cast<std::uint8_t>(entry.non_water_type)}, std::byte{0}, std::byte{0}, std::byte{0}});
        wet.chunks[0].children[0].children[0].children.assign(entry.groups, group);
        for (std::size_t index = 0; index < entry.water_tracks; ++index) {
            wet.chunks[0].children[0].children[0].children[index].children[0].payload[8] = std::byte{0};
        }
        const auto selected = visible_rivers(wet);
        if (selected.rivers.size() != entry.groups ||
            std::any_of(selected.rivers.begin(), selected.rivers.end(),
                [&](const auto& value) { return value.mode != entry.mode; }) ||
            std::count_if(selected.rivers.begin(), selected.rivers.end(), [](const auto& value) {
                return track_pass(value) == TrackPass::water_decoration;
            }) != static_cast<std::ptrdiff_t>(entry.water_tracks)) {
            std::cerr << "FAIL: family-zero selection " << entry.name << '\n';
            ++failures;
        }
    }
}

void track_classification_tests(eawr::assets::Map& wet, const eawr::assets::RawChunk& river) {
    using namespace eawr::presentation::terrain;
    wet.water_records[0].fields[1].bytes[0] = std::byte{0};
    auto group = river;
    group.children[0].payload.clear();
    for (const std::uint32_t mode : {4U, 5U, 9U}) {
        for (const std::uint32_t type : {0U, 1U, 2U}) {
            group.children[0].payload.clear();
            mini(group.children[0].payload, 0x01, {std::byte{static_cast<std::uint8_t>(mode)}, std::byte{0}, std::byte{0}, std::byte{0}});
            mini(group.children[0].payload, 0x10, {std::byte{static_cast<std::uint8_t>(type)}, std::byte{0}, std::byte{0}, std::byte{0}});
            wet.chunks[0].children[0].children[0].children = {group};
            const auto selected = visible_rivers(wet);
            expect(selected.rivers.size() == 1 && selected.rivers[0].mode == mode
                       && selected.rivers[0].type == type
                       && track_pass(selected.rivers[0]) == (type == 0 ? TrackPass::water_decoration : TrackPass::track),
                   "track pass follows mini 0x10 independently of draw mode");
        }
    }
}

// --- Terrain track strips (TT-01..TT-05, docs/behaviour/foc-river-group-selection.md) ---
void track_strip_tests() {
    using namespace eawr::presentation::terrain;
    // Ground rising 1 per unit along +X: cells of 20, height = x.
    auto map = synthetic_map(12, 6);
    map.terrain->height_scale = 1.0F;
    map.terrain->cell_spacing = 20.0F;
    for (std::uint32_t row = 0; row < 6; ++row) {
        for (std::uint32_t column = 0; column < 12; ++column) {
            map.terrain->samples[row * 12 + column].height_sample = static_cast<std::int16_t>(column * 20U);
        }
    }
    map.water_records.push_back({"1/257/0", 0, {{0x15, 0, f32(12.5F)},
        {0x16, 0, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}}}}});

    River river;
    // Control point heights far above the ground: the strip must not follow them.
    river.points = {{40.0F, 50.0F, 300.0F}, {100.0F, 50.0F, 300.0F}, {160.0F, 50.0F, 300.0F}};
    river.widths = {10.0F, 20.0F, 30.0F};
    river.strip = {0.0F, 1.0F, 0.0F};
    river.section = 30;
    river.type = 2;
    river.opacity = 0.5F;
    river.tile_length = 84.0F;
    river.custom_height = 2.0F;
    const auto model = river_model(river, map);
    expect(model.meshes.size() == 1, "a three-point track builds one strip");
    if (model.meshes.empty()) return;
    const auto& vertices = model.meshes[0].submeshes[0].vertices;
    // Two spans of 60 units at most 30 apart: five cross-sections of three lines.
    expect(vertices.size() == 15 && model.meshes[0].submeshes[0].indices.size() == 48,
           "TT-02: a cross-section every authored length, one line per authored strip opacity");
    if (vertices.size() != 15) return;
    const auto& right = vertices[6];
    const auto& middle = vertices[7];
    const auto& left = vertices[8];
    expect(near_value(middle.position.x, 100.0F) && near_value(middle.position.y, 50.0F)
               && near_value(right.position.y, 40.0F) && near_value(left.position.y, 60.0F),
           "TT-02: the strip runs from the right bank to the left at the authored width");
    expect(near_value(middle.position.z, 102.0F) && near_value(right.position.z, 102.0F) && near_value(left.position.z, 102.0F),
           "TT-03: a river is level across at the ground under its centre plus its own height");
    expect(near_value(middle.normal.x, -std::sqrt(0.5F)) && near_value(middle.normal.z, std::sqrt(0.5F)),
           "TT-03: the strip takes the ground's normal, so the map's lights shade it like the ground");
    expect(near_value(middle.texcoord[0].x, 60.0F / 84.0F) && near_value(middle.texcoord[0].y, 0.5F)
               && near_value(right.texcoord[0].y, 0.0F) && near_value(left.texcoord[0].y, 1.0F),
           "TT-04: the texture runs along the track, one repeat per tile length");
    expect(near_value(middle.color.w, 0.5F) && near_value(right.color.w, 0.0F) && near_value(left.color.w, 0.0F)
               && near_value(vertices[4].color.w, 0.5F),
           "TT-05: opacity fades from the middle line to both banks");
    expect(near_value(vertices[1].color.w, 0.0F) && near_value(vertices[13].color.w, 0.0F),
           "TT-05: both ends fade out by their authored shares");

    // The strip in the ground: a wall one cell beside the centre line stands 40 above it.
    auto walled = map;
    for (std::uint32_t column = 0; column < 12; ++column) {
        walled.terrain->samples[3 * 12 + column].height_sample = static_cast<std::int16_t>(column * 20U + 40U);
    }
    const auto covered = cover_ground(model, river.strip.size(), walled);
    const auto& fine = covered.meshes[0].submeshes[0];
    // At most 10 apart: the banks are 30.1 long between sections, so four steps each, and two across each half.
    expect(fine.vertices.size() == 17 * 5 && fine.indices.size() == 16 * 4 * 6, "the covering strip follows half ground cells");
    if (fine.vertices.size() == 17 * 5) {
        const auto& centre = fine.vertices[8 * 5 + 2];
        const auto& bank = fine.vertices[8 * 5 + 4];
        const auto& between = fine.vertices[8 * 5 + 3];
        expect(near_value(centre.position.x, 100.0F) && near_value(centre.position.z, 102.0F) && near_value(centre.color.w, 0.5F)
                   && near_value(between.color.w, 0.25F) && near_value(between.texcoord[0].y, 0.75F),
               "covering keeps the strip's surface, opacity and texture");
        // Around the left bank (100, 60): the wall's crest at x = 105 is 105 + 40, 43 above the strip.
        expect(near_value(bank.color.x, 43.0F / track_cover_scale) && bank.color.x > centre.color.x,
               "covering records how far the ground stands above the strip");
    }

    auto road = river;
    road.type = 1;
    road.points = {{100.0F, 20.0F, 0.0F}, {100.0F, 50.0F, 0.0F}, {100.0F, 80.0F, 0.0F}};
    road.widths = {20.0F, 20.0F, 20.0F};
    road.tile_length = 0.0F;
    road.end_opacity = 1.0F;
    const auto road_model = river_model(road, map);
    expect(!road_model.meshes.empty() && near_value(road_model.meshes[0].submeshes[0].vertices[4].position.z, 110.0F)
               && near_value(road_model.meshes[0].submeshes[0].vertices.back().texcoord[0].x, 1.0F)
               && near_value(road_model.meshes[0].submeshes[0].vertices[7].color.w, 0.5F),
           "TT-03/04/05: a road takes the ground under its right edge, one repeat without a tile length, and its end share");

    auto waves = river;
    waves.type = 0;
    const auto wave_model = river_model(waves, map);
    expect(!wave_model.meshes.empty() && near_value(wave_model.meshes[0].submeshes[0].vertices[7].position.z, 13.5F)
               && near_value(wave_model.meshes[0].submeshes[0].vertices[7].normal.z, 1.0F),
           "TT-03: a water track lies one unit above the header's water level");

    river.points.pop_back();
    river.widths.pop_back();
    expect(river_model(river, map).meshes.empty(), "TT-02: fewer than three control points draw nothing");
}

// --- Holes in the ground (LWD-24, docs/behaviour/land-water-draw.md) --
void hole_tests() {
    using namespace eawr::presentation::terrain;
    auto map = synthetic_map(4, 3); // 3 x 2 cells
    const auto whole = build(map);
    auto& ground = *map.terrain;
    ground.materials.resize(3);
    const eawr::assets::RawField hole{0x23, 0, {std::byte{1}}};
    ground.materials[2].fields.assign(1, hole);
    for (auto& sample : ground.samples) sample.material_slot = 1;
    // Holes at columns 0 and 1: the two cells of column 0 are left out, those of column 1 have two solid corners.
    for (std::size_t row = 0; row < 3; ++row) ground.samples[row * 4].material_slot = ground.samples[row * 4 + 1].material_slot = 2;
    const auto built = build(map);
    expect(whole && built && whole.value().triangle_count == 12 && built.value().triangle_count == 8,
           "LWD-24: only a cell with four hole corners is left out");
    if (!whole || !built) return;
    expect(built.value().chunks.size() == 1 && built.value().chunks[0].surfaces.size() == 1
               && built.value().chunks[0].surfaces[0].material_slot == 1, "LWD-24: a cell at the edge is drawn by its solid slot");
    expect(built.value().bounds_min.x == whole.value().bounds_min.x && built.value().bounds_max.y == whole.value().bounds_max.y
               && built.value().bounds_min.z == whole.value().bounds_min.z && built.value().bounds_max.z == whole.value().bounds_max.z,
           "LWD-24: the map keeps its size");
    float left = 1.0e9F;
    for (const auto& vertex : built.value().chunks[0].surfaces[0].vertices) left = std::min(left, vertex.position.x);
    expect(near_value(left, ground.cell_spacing), "LWD-24: nothing is drawn left of the edge cells");

    const auto blend = blend_map(map);
    expect(blend && blend.value().layers.size() == 1 && blend.value().sample_layers[0] == BlendMap::hole_layer
               && blend.value().sample_layers[2] == 0, "LWD-24: a hole is no layer");
    if (blend) {
        const auto edge = blend_weights(blend.value(), ground.cell_spacing * 1.25F, ground.cell_spacing * 0.5F);
        expect(edge.size() == 1 && edge[0].layer == 0 && near_value(edge[0].weight, 1.0F), "LWD-24: the lowest layer covers the whole edge cell");
        expect(blend_weights(blend.value(), ground.cell_spacing * 0.5F, ground.cell_spacing * 0.5F).empty(), "LWD-24: no layer inside a hole");
    }

    WaterPlane plane;
    plane.family = 1;
    plane.height = -1000.0F; // far below all ground: only the holes keep the plane
    const auto water = water_model(plane, map);
    expect(water.meshes.size() == 1 && water.meshes[0].submeshes[0].indices.size() == 4U * 6U,
           "LWD-01: the plane is there where a corner is a hole");
    expect(has_holes(ground) && water_model(plane, map, true).meshes.empty(), "LWD-02: over a hole above the water nothing is seen of it");
    plane.edge_opacity = 0.5F;
    expect(water_model(plane, map, true).meshes.size() == 1, "LWD-02: with an edge opacity it is seen");

    ground.materials[2].fields[0].bytes[0] = std::byte{0};
    const auto off = build(map);
    expect(off && off.value().triangle_count == 12 && !has_holes(ground), "LWD-24: the field at 0 is solid ground");
    ground.materials[1].fields.assign(1, hole);
    ground.materials[2].fields.assign(1, hole);
    const auto none = build(map);
    expect(none && none.value().triangle_count == 12, "a map that is all hole keeps its ground");
}

// --- The open water plane (docs/behaviour/land-water-draw.md) --------
void water_plane_tests() {
    using namespace eawr::presentation::terrain;
    auto map = synthetic_map(4, 3);
    map.terrain->cell_spacing = 20.0F;
    map.terrain->height_scale = 1.0F;
    // One low corner at (0, 0) and one shallow one at (3, 2); all other ground lies on the water's height.
    for (auto& sample : map.terrain->samples) sample.height_sample = 5;
    map.terrain->samples[0].height_sample = -15;
    map.terrain->samples[11].height_sample = 1;
    WaterPlane plane;
    plane.family = 1;
    plane.height = 5.0F;
    expect(near_value(water_opacity(plane, -3.0F), 0.0F) && near_value(water_opacity(plane, 4.0F), 0.4F)
               && near_value(water_opacity(plane, 20.0F), 1.0F), "LWD-02: opacity grows with the depth up to the fade depth of 10");
    plane.edge_opacity = 0.5F;
    expect(near_value(water_opacity(plane, 0.0F), 0.5F) && near_value(water_opacity(plane, 5.0F), 0.75F), "LWD-02: the edge opacity lifts the shore");
    plane.edge_opacity = 0.0F;
    const auto model = water_model(plane, map);
    expect(model.meshes.size() == 1 && model.meshes[0].submeshes[0].indices.size() == 12
               && model.meshes[0].submeshes[0].vertices.size() == 8, "LWD-01: only cells with a corner below the water are drawn");
    float deepest = 0.0F, shallow = 0.0F;
    bool level = true;
    for (const auto& vertex : model.meshes[0].submeshes[0].vertices) {
        level = level && near_value(vertex.position.z, 5.0F);
        if (near_value(vertex.position.x, 0.0F) && near_value(vertex.position.y, 0.0F)) deepest = vertex.color.w;
        else if (near_value(vertex.position.x, 60.0F) && near_value(vertex.position.y, 40.0F)) shallow = vertex.color.w;
        else level = level && near_value(vertex.color.w, 0.0F);
    }
    expect(level && near_value(deepest, 1.0F) && near_value(shallow, 0.4F), "LWD-01, LWD-02: level mesh, opacity per ground vertex");
    plane.height = -20.0F;
    expect(water_model(plane, map).meshes.empty(), "LWD-01: no plane where no ground lies below it");
    auto large = synthetic_map(300, 140);
    for (auto& sample : large.terrain->samples) sample.height_sample = -100;
    plane.height = 0.0F;
    std::size_t cells = 0;
    bool indexed = true;
    for (const auto& mesh : water_model(plane, large).meshes) {
        cells += mesh.submeshes[0].indices.size() / 6;
        for (const auto index : mesh.submeshes[0].indices) indexed = indexed && index < mesh.submeshes[0].vertices.size();
    }
    expect(cells == 299U * 139U && indexed, "LWD-01: a large map is split into blocks without a gap");

    // The same plane in tiles: every cell once, each tile no wider than 16 cells, one place and one opacity on a common line.
    for (std::size_t index = 0; index < large.terrain->samples.size(); ++index) {
        large.terrain->samples[index].height_sample = static_cast<std::int16_t>(static_cast<int>(index * 7919U % 23U) - 14);
    }
    const auto read_plane = [&](const std::size_t block) {
        std::map<std::array<float, 4>, int> drawn; // the corner and the opacity of every triangle's corner, and how often
        float widest = 0.0F;
        const auto blocks = water_model(plane, large, false, block);
        for (const auto& mesh : blocks.meshes) {
            widest = std::max({widest, mesh.bounds_max.x - mesh.bounds_min.x, mesh.bounds_max.y - mesh.bounds_min.y});
            for (const auto index : mesh.submeshes[0].indices) {
                const auto& vertex = mesh.submeshes[0].vertices[index];
                ++drawn[{vertex.position.x, vertex.position.y, vertex.position.z, vertex.color.w}];
            }
        }
        return std::tuple{std::move(drawn), widest, blocks.meshes.size()};
    };
    const auto [whole_drawn, whole_width, whole_count] = read_plane(water_block);
    const auto [tile_drawn, tile_width, tile_count] = read_plane(water_tile);
    expect(whole_drawn == tile_drawn && !tile_drawn.empty(), "the tiles draw the plane's cells once, with the same opacity");
    expect(tile_width <= 16.0F * large.terrain->cell_spacing && whole_width > tile_width && tile_count == 19U * 9U && whole_count == 6U,
           "a tile spans at most 16 cells");
    for (auto& sample : large.terrain->samples) sample.height_sample = 10;
    large.terrain->samples[20 * 300 + 40].height_sample = -10;
    const auto pond = water_model(plane, large, false, water_tile);
    expect(pond.meshes.size() == 1 && near_value(pond.meshes[0].bounds_max.x - pond.meshes[0].bounds_min.x, 2.0F * large.terrain->cell_spacing),
           "a tile without water is not there, and a tile's bounds hold only its water");

    const auto rows = scroll_rows({.size = 100.0F, .turn = 1.5707963F, .speed = 0.05F, .direction = 3.1415927F});
    expect(near_value(rows.u[0], 0.0F) && near_value(rows.u[1], 0.01F) && near_value(rows.v[0], -0.01F) && near_value(rows.v[1], 0.0F)
               && near_value(rows.per_second[0], -0.05F) && near_value(rows.per_second[1], 0.0F),
           "LWD-05: a turned record turns both rows, the movement has its own direction");

    eawr::assets::RawChunk values{.id = 178543565};
    mini(values.payload, 0, f32(108.0F));
    mini(values.payload, 1, f32(0.25F));
    mini(values.payload, 2, f32(0.07F));
    mini(values.payload, 3, f32(1.5F));
    eawr::assets::RawChunk record{.id = 7, .group = true};
    record.children.push_back(values);
    eawr::assets::RawChunk bundle{.id = 257, .group = true};
    bundle.children.push_back(record);
    eawr::assets::RawChunk main{.id = 1, .group = true};
    main.children.push_back(bundle);
    map.chunks = {main};
    map.water_records.push_back({"1/257/0", 0, {{0x16, 0, {std::byte{3}, std::byte{0}, std::byte{0}, std::byte{0}}},
        {0x17, 0, f32(0.4F)}, {0x18, 0, f32(0.3F)}, {0x19, 0, f32(0.2F)}, {0x21, 0, f32(5.0F)}, {0x22, 0, f32(0.1F)}}});
    map.water_textures = {{0x1f, "third.tga"}};
    const auto read = water_plane(map);
    expect(read && near_value(read->mirror_share, 0.4F) && near_value(read->mirror_distortion, 0.3F) && near_value(read->below_distortion, 0.2F)
               && near_value(read->fade_depth, 5.0F) && near_value(read->edge_opacity, 0.1F) && read->third_texture == "third.tga",
           "the header fields of the better steps are read");
    expect(read && near_value(read->scrolls[0].size, 108.0F) && near_value(read->scrolls[0].turn, 0.25F)
               && near_value(read->scrolls[0].speed, 0.07F) && near_value(read->scrolls[0].direction, 1.5F)
               && near_value(read->scrolls[1].size, 150.0F) && near_value(read->scrolls[1].speed, 0.05F),
           "LWD-05: scroll records are read, a missing one keeps the defaults");
}

// --- Water header and nested river mini streams ----------------------
void water_tests() {
    using namespace eawr::presentation::terrain;
    auto wet = synthetic_map(2, 2);
    wet.water_records.push_back({"1/257/0", 0,
        {{0x15, 0, f32(12.5F)}, {0x16, 0, {std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}}},
         {0x1a, 0, vec3(0.2F, 0.4F, 0.6F)}, {0x20, 0, f32(1.5F)}}});
    wet.water_textures = {{0x1d, "bump.tga"}, {0x1e, "water.tga"}};
    const auto plane = water_plane(wet);
    expect(plane && plane->family == 1 && near_value(plane->height, 12.5F)
               && near_value(plane->alpha, 1.0F) && near_value(plane->color.y, 0.4F)
               && plane->base_texture == "water.tga" && plane->bump_texture == "bump.tga",
           "water header minis decode family, height, tint, clamped alpha and textures");
    wet.water_records[0].fields[1].bytes[0] = std::byte{0};
    expect(!water_plane(wet) && water_header(wet) && near_value(water_header(wet)->alpha, 1.0F),
           "water family zero has no plane but retains ribbon colour and opacity");

    eawr::assets::RawChunk parameters{.id = 257};
    mini(parameters.payload, 0x01, {std::byte{5}, std::byte{0}, std::byte{0}, std::byte{0}});
    mini(parameters.payload, 0x03, f32(2.0F));
    mini(parameters.payload, 0x10, {std::byte{2}, std::byte{0}, std::byte{0}, std::byte{0}});
    mini(parameters.payload, 0x02, {std::byte{28}, std::byte{0}, std::byte{0}, std::byte{0}});
    mini(parameters.payload, 0x04, f32(-0.3F));
    mini(parameters.payload, 0x05, f32(0.6F));
    mini(parameters.payload, 0x0a, f32(1.0F));
    mini(parameters.payload, 0x0b, f32(0.25F));
    mini(parameters.payload, 0x0c, f32(7.0F));
    mini(parameters.payload, 0x0d, f32(84.0F));
    mini(parameters.payload, 0x0e, {std::byte{1}});
    mini(parameters.payload, 0x0f, {std::byte{0}});
    eawr::assets::RawChunk points{.id = 258};
    mini(points.payload, 0x07, vec3(0.0F, 0.0F, 1.0F));
    mini(points.payload, 0x07, vec3(10.0F, 0.0F, 1.0F));
    eawr::assets::RawChunk name{.id = 259};
    for (const char c : std::string{"river.tga"}) name.payload.push_back(std::byte{static_cast<unsigned char>(c)});
    name.payload.push_back(std::byte{0});
    eawr::assets::RawChunk widths{.id = 260};
    mini(widths.payload, 0x08, f32(4.0F));
    mini(widths.payload, 0x08, f32(6.0F));
    eawr::assets::RawChunk river{.id = 256, .group = true};
    eawr::assets::RawChunk strip{.id = 261};
    for (const float value : {0.0F, 1.0F, 0.0F}) mini(strip.payload, 0x09, f32(value));
    river.children = {parameters, points, name, widths, strip};
    eawr::assets::RawChunk wave_group{.id = 9, .group = true};
    wave_group.children = {river};
    eawr::assets::RawChunk bundle{.id = 257, .group = true};
    bundle.children = {wave_group};
    eawr::assets::RawChunk root{.id = 1, .group = true};
    root.children = {bundle};
    wet.chunks = {root};
    expect(rivers(wet).rivers.size() == 1 && visible_rivers(wet).rivers.size() == 1,
           "family zero draws its authored mode-5 water ribbon without a plane");
    wet.chunks[0].children[0].children[0].children[0].children[0].payload[2] = std::byte{4};
    expect(visible_rivers(wet).rivers.size() == 1 && visible_rivers(wet).rivers[0].mode == 4,
           "family zero still draws a mode-4 effect ribbon");
    wet.chunks[0].children[0].children[0].children[0].children[0].payload[2] = std::byte{5};
    wet.water_records[0].fields[1].bytes[0] = std::byte{1};
    const auto decoded_rivers = rivers(wet);
    expect(decoded_rivers.rivers.size() == 1 && decoded_rivers.skipped == 0
               && decoded_rivers.rivers[0].points.size() == 2
               && decoded_rivers.rivers[0].widths.size() == 2
               && decoded_rivers.rivers[0].texture == "river.tga"
               && decoded_rivers.rivers[0].mode == 5 && decoded_rivers.rivers[0].type == 2
               && near_value(decoded_rivers.rivers[0].flow, 2.0F),
           "nested river records decode draw mode, track type, points, widths, texture and flow");
    const auto& decoded = decoded_rivers.rivers[0];
    expect(decoded.section == 28 && near_value(decoded.cross_flow, -0.3F) && near_value(decoded.opacity, 0.6F)
               && near_value(decoded.start_opacity, 1.0F) && near_value(decoded.end_opacity, 0.25F)
               && near_value(decoded.custom_height, 7.0F) && near_value(decoded.tile_length, 84.0F)
               && decoded.clamp_along && !decoded.clamp_across && decoded.strip == std::vector<float>{0.0F, 1.0F, 0.0F},
           "TT-01: section length, cross flow, opacities, own height, tile length, clamps and strip decode");
    expect(visible_rivers(wet).rivers.size() == 1,
           "an active water family admits authored rivers for drawing");
    family_zero_selection_tests(wet, river);
    track_classification_tests(wet, river);
    wet.chunks = {root};
    wet.water_records[0].fields[1].bytes[0] = std::byte{1};
    wet.chunks[0].children[0].children[0].children[0].children[3].payload.clear();
    const auto bad_rivers = rivers(wet);
    expect(bad_rivers.rivers.empty() && bad_rivers.skipped == 1,
           "a river with mismatched points and widths is skipped");
}

} // namespace

void run_blend_tests() {
    blend_descriptor_tests();
    corner_normal_tests();
    shadow_landing_tests();
    layer_order_tests();
    hole_corner_tests();
    water_view_tests();
    shared_corner_tests();
    retail_projection_tests();
    rotation_sign_tests();
    authored_tilt_tests();
    hole_tests();
    water_plane_tests();
    water_tests();
    track_strip_tests();
}

} // namespace eawr_terrain_test
