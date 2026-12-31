// BP-51 to BP-54: the atlas cells and sizes of the debris sprites, through the reader, CPU system and quad builder the
// viewer uses. Without an argument on a made-up emitter; with --stock on the installed game's effects, whose expected
// values are the rows of docs/behaviour/battle-presentation.md. Mods may change those files, so the values live only here.
#include "render_test_support.hpp"

#include "../../support/env.hpp"
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/live/projectiles.hpp"
#include "eawr/vfs/vfs.hpp"

#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string_view>

namespace {
using namespace particle_render_contracts;

constexpr float lifetime = 2.0F;
constexpr float full_width = 12.0F; // shrinks to nothing over the lifetime
constexpr std::uint32_t burst = 3;
constexpr std::uint32_t atlas_side = 8;

Bytes track(const float first, const float last, const std::uint32_t mode) {
    Bytes data;
    append(data, mini(2, scalar(first)));
    append(data, mini(3, scalar(last)));
    append(data, mini(4, integer(mode)));
    return chunk(0, std::move(data));
}

// One burst of alpha-blended billboards from an 8 x 8 atlas.
Bytes debris_file(const float first_cell, const float last_cell, const std::uint32_t mode,
                  const std::uint32_t size_mode = 0, const float end_rate = 0, Bytes cell_keys = {},
                  const float duration = lifetime) {
    Bytes properties;
    append(properties, mini(0x04, integer(2)));
    append(properties, mini(0x05, integer(1)));
    append(properties, mini(0x07, flag(true)));
    append(properties, mini(0x0f, scalar(duration)));
    append(properties, mini(0x10, integer(atlas_side * atlas_side)));
    append(properties, mini(0x25, scalar(4.0F * duration))); // no second burst while the test looks
    append(properties, mini(0x26, integer(burst)));
    append(properties, mini(0x27, integer(1)));
    Bytes groups;
    append(groups, old_group());         // velocity
    append(groups, old_group(duration)); // lifetime
    append(groups, old_group());         // position
    Bytes tracks;
    for (int channel = 0; channel < 4; ++channel) { append(tracks, track_header(1, 1, true)); append(tracks, chunk(1, {})); }
    append(tracks, track(full_width, 0.0F, size_mode)); append(tracks, chunk(1, {}));
    append(tracks, track(first_cell, last_cell, mode)); append(tracks, chunk(1, std::move(cell_keys)));
    append(tracks, track(0.0F, end_rate, 0)); append(tracks, chunk(1, {}));
    Bytes emitter;
    append(emitter, chunk(2, std::move(properties)));
    Bytes texture; text(texture, "p_synthetic_atlas.tga"); append(emitter, chunk(0x03, std::move(texture)));
    Bytes name; text(name, "chunks"); append(emitter, chunk(0x16, std::move(name)));
    append(emitter, chunk(0x29, std::move(groups), true));
    append(emitter, chunk(1, std::move(tracks), true));
    Bytes root; Bytes title; text(title, "debris-test"); append(root, chunk(0, std::move(title)));
    append(root, chunk(1, integer(1)));
    append(root, chunk(0x800, chunk(0x700, std::move(emitter), true), true));
    append(root, chunk(2, Bytes{std::byte{1}}));
    return chunk(0x900, std::move(root), true);
}

struct Case final {
    const char* what;
    float first, last;
    std::uint32_t mode; // 0 linear, 2 holds each key until the next one
    std::array<std::uint32_t, 4> cells;
};
// Binary fractions of the lifetime; the last is the last age at which the particle still lives.
constexpr std::array<float, 4> ages{0.25F, 1.0F, 1.75F, 2.0F - 1.0F / 1024.0F};
constexpr std::array<Case, 4> cases{{
    {"PS-55: cache lookup precedes atlas cell truncation", 0.0F, 8.0F, 0, {0, 3, 6, 7}},
    {"BP-54: a held track from 7 to 2 draws cell 7 all its life", 7.0F, 2.0F, 2, {7, 7, 7, 7}},
    {"BP-54: an interpolated track draws the integer part, not the nearest cell", 7.0F, 2.0F, 0, {6, 4, 2, 2}},
    {"BP-51: cells count row by row from the top left", 12.0F, 13.9F, 0, {12, 12, 13, 13}},
}};

void check_quads(const Case& item, const particles::VertexStream& stream, const particles::CpuSystem& cpu,
                 const std::uint32_t cell, const float width) {
    constexpr float side = 1.0F / static_cast<float>(atlas_side);
    const float left = static_cast<float>(cell % atlas_side) * side;
    const float top = static_cast<float>(cell / atlas_side) * side;
    // Corners as (right, up) of the camera: top left, bottom left, top right, bottom right.
    constexpr std::array<std::array<float, 2>, 4> corners{{{-1, 1}, {-1, -1}, {1, 1}, {1, -1}}};
    expect(cpu.particles().size() == burst && stream.quads == burst && stream.vertices.size() == burst * corners.size(),
        "BP-52: every particle of the burst is one quad");
    for (std::size_t index = 0; index < stream.vertices.size(); ++index) {
        const auto& vertex = stream.vertices[index];
        const auto [right, up] = corners[index % corners.size()];
        expect(close(vertex.u, left + (right > 0 ? side : 0.0F)) && close(vertex.v, top + (up > 0 ? 0.0F : side)), item.what);
        expect(close(vertex.position.x, right * width / 2) && close(vertex.position.z, up * width / 2)
                && close(vertex.position.y, 0),
            "BP-52: the authored size is the full width of the quad");
        expect(close(vertex.color.x, 1) && close(vertex.color.y, 1) && close(vertex.color.z, 1) && close(vertex.color.w, 1),
            "BP-51: the vertex colour stays white");
    }
}

// PS-55: for a straight ramp the lookup has a closed form, including the initial hold.
float ramp_age(const float age) {
    return age < 1.0F / 31.0F ? 0.0F : std::min(age, 1.0F) * (31.0F / 32.0F);
}

// The cell of the 8 x 8 atlas a particle draws, nothing when its UVs are no such cell.
std::optional<std::uint32_t> drawn_cell(const particles::Particle& particle) {
    constexpr float side = static_cast<float>(atlas_side);
    const auto uv = particle.texcoords;
    if (!close(uv.z * side, 1) || !close(uv.w * side, 1)) return std::nullopt;
    return static_cast<std::uint32_t>(std::lround(uv.y * side)) * atlas_side
        + static_cast<std::uint32_t>(std::lround(uv.x * side));
}

Bytes cell_key(const float cell, const float time) {
    Bytes key = scalar(cell);
    append(key, scalar(time));
    return mini(5, std::move(key));
}

void check_atlas_boundaries() {
    struct Sample { float seconds; std::uint32_t cell; };
    const auto check = [](const Bytes& file, std::initializer_list<Sample> samples, const char* message) {
        const auto loaded = particles::load_alo(file, "atlas.alo");
        expect(loaded.has_value(), "PS-55: atlas boundary file loads");
        if (!loaded) return;
        particles::CpuSystem cpu(loaded.value(), 5, 16);
        float now = 0;
        for (const auto& [seconds, cell] : samples) {
            static_cast<void>(cpu.advance(seconds - now));
            now = seconds;
            expect(cpu.particles().size() == burst, "PS-55: atlas burst is live");
            if (cpu.particles().empty()) return;
            expect(drawn_cell(cpu.particles().front()) == cell, message);
        }
    };
    check(debris_file(9, 0, 0, 0, 0, cell_key(0, 0.75F)), {{lifetime * (16.0F / 31), 3}},
          "PS-55: the linear sample at half time divides once after weighting");
    check(debris_file(1, 5, 0, 0, 0, cell_key(5, 0)), {{0.02F, 5}},
          "PS-55: a zero-span linear key takes the later value");
    check(debris_file(1, 5, 1, 0, 0, cell_key(5, 0)), {{0.02F, 1}},
          "PS-55: a zero-span smooth key keeps the earlier value");
    check(debris_file(1, 5, 2, 0, 0, cell_key(5, 0)), {{0.02F, 1}},
          "PS-55: a zero-span held key keeps the earlier value");
    check(debris_file(7, 7, 0, 0, 0, cell_key(7, 0.59F)), {{0.02F, 6}, {1.5F, 7}},
          "PS-55: equal linear keys round down at birth and still resample later");
    Bytes reversed = cell_key(6, 0.75F);
    append(reversed, cell_key(2, 0.25F));
    check(debris_file(0, 7, 2, 0, 0, std::move(reversed)), {{lifetime / 2, 2}},
          "PS-55: held interior keys sample in time order");
    // Samples 15 and 16 are 30 and 32. Multiplication by the stored reciprocal
    // puts the blend just below 31, whereas dividing elapsed by duration gives 31.
    check(debris_file(0, 32, 0, 0, 0, cell_key(32, 0.5F), 1.28125F), {{0.640625F, 30}},
          "PS-55: sampled lifetime reciprocal sets the atlas phase");
}

void check_float_curves() {
    const auto loaded = particles::load_alo(debris_file(0, 8, 2, 1, 1, cell_key(8, 0.5F)), "curves.alo");
    expect(loaded.has_value(), "PS-55: keyed float curves load");
    if (!loaded) return;
    particles::CpuSystem cpu(loaded.value(), 5, 16);
    static_cast<void>(cpu.advance(0.02F));
    expect(cpu.particles().size() == burst, "PS-55: one complete burst");
    if (cpu.particles().empty()) return;
    expect(cpu.particles().front().size == full_width / 2 && cpu.particles().front().rotation_angle == 0,
           "PS-55: the first interval holds the starting size and rate");
    static_cast<void>(cpu.advance(0.98F));
    // Midlife blends cosine samples 15/32 and 16/32. The linear rate is 15.5/32 turns per second.
    const auto& particle = cpu.particles().front();
    expect(close(particle.size, 3.1470257F) && close(particle.rotation_angle, 0.98F * (15.5F / 32) * 6.2831853F),
           "PS-55: size and rotation use adjacent float samples");
    static_cast<void>(cpu.advance(0.05F));
    // At 0.525 the lookup is 16.275. Entry 16 still holds 0 and entry 17 holds 8.
    expect(cpu.particles().front().texcoords.x == 0.25F && cpu.particles().front().texcoords.y == 0,
           "PS-55: a held interior key crosses cells between samples");
}

void run(const Case& item) {
    const auto loaded = particles::load_alo(debris_file(item.first, item.last, item.mode), "debris.alo");
    expect(loaded.has_value(), "the made-up debris file loads");
    if (!loaded) return;
    const auto plans = particles::plan_system(loaded.value());
    expect(plans.size() == 1 && plans[0].drawable && plans[0].blend == particles::Blend::alpha
            && plans[0].family == particles::RenderFamily::billboard,
        "BP-51: selector 2 is an alpha-blended billboard");
    if (plans.size() != 1) return;
    particles::CameraFrame camera;
    camera.position = {0, -100, 0};
    camera.right = {1, 0, 0};
    camera.up = {0, 0, 1};
    particles::CpuSystem cpu(loaded.value(), 5, 16);
    particles::VertexStream stream;
    float now = 0;
    for (std::size_t step = 0; step < ages.size(); ++step) {
        static_cast<void>(cpu.advance(ages[step] - now));
        now = ages[step];
        stream.clear();
        particles::build_stream(plans[0], cpu.particles(), camera, stream);
        check_quads(item, stream, cpu, item.cells[step], full_width * (1.0F - ramp_age(now / lifetime)));
    }
    static_cast<void>(cpu.advance(lifetime - now));
    expect(cpu.particles().empty(), "BP-52: the burst ends with its lifetime");
}

// --stock: the rows of BP-52 and BP-53. An empty value is one the row does not state.
struct Debris final {
    std::uint32_t cell{};
    std::uint32_t count{};             // of one burst, or per second for the smoke
    std::optional<float> width;        // full width at birth, before the particle's own random scale
    std::optional<float> end_width;    // at the end of its life
    std::optional<float> lifetime;     // seconds; the longest where the file varies it
    bool continuous{};
    particles::Blend blend{particles::Blend::alpha};
};
struct Effect final {
    const char* file;
    const char* type; // the object type a unit names, empty for a model proxy
    std::vector<Debris> debris; // in the order of the file's emitters
};

const std::vector<Effect>& documented_effects() {
    constexpr auto additive = particles::Blend::additive;
    constexpr std::nullopt_t unstated = std::nullopt;
    static const std::vector<Effect> effects{
        // BP-52: ships
        {"p_debris01", "", {{5, 20, 10.0F, 10.0F, 2.0F}, {6, 15, 10.0F, 10.0F, 2.0F}}},
        {"p_explosion_big00", "Large_Explosion_Space", {{7, 20, 10.0F, 0.0F, 4.0F}}},
        {"p_imperial_explosion_big00", "", {{7, 20, 10.0F, 0.0F, 4.0F}}},
        {"p_explosion_empire_big00", "Large_Explosion_Space_Empire",
            {{7, 6, 10.0F, 0.0F, 3.0F}, {13, 6, 10.0F, 0.0F, 3.0F}}},
        {"p_rebelsmokedeath", "",
            {{6, 2, 15.0F, 15.0F, 3.0F, true}, {4, 5, unstated, unstated, 1.5F, true, additive}}},
        {"p_imperial_midshipsmoke", "",
            {{6, 2, 15.0F, 15.0F, 3.0F, true}, {4, 15, unstated, unstated, 0.5F, true, additive}}},
        // BP-53: stations, their break clones and fighters
        {"p_explosion_huge00", "Huge_Explosion_Space", {{7, 20, 10.0F, 0.0F, unstated}}},
        {"p_explosion_empire_huge00", "Huge_Explosion_Space_Empire", {{7, 20, 15.0F, 0.0F, unstated}}},
        {"p_explosion_small00", "Small_Explosion_Space", {{7, 15, 7.0F, 0.0F, 1.0F}}},
        {"p_explosion_empire_small00", "Small_Explosion_Space_Empire", {{7, 20, 5.0F, 0.0F, 1.0F}}},
    };
    return effects;
}
// BP-53 gives the explosion chains of the break clones by cell and size only.
struct Chain final { const char* file; float cell_7_width, cell_5_width; };
constexpr std::array<Chain, 6> chains{{
    {"p_explosion_chain", 7, 11}, {"p_explosion_chain4", 7, 11}, {"p_explosion_chain5_e", 7, 11},
    {"p_explosion_chain3", 7, 7}, {"p_explosion_chain3_e", 7, 7}, {"p_explosion_chain_e", 7, 7},
}};

template <class T> T take(eawr::core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message);
    return std::move(value).value();
}

struct Sprites final {
    const particles::EmitterDefinition* emitter{};
    particles::Blend blend{};
    std::uint32_t cell{};
    std::size_t births{}; // of the first event
    float width{}, end_width{}, longest{};
};

// Runs one emitter alone and reads what its particles draw. The size is read without the particle's own random scale.
std::optional<Sprites> watch(const particles::SystemDefinition& system, const std::size_t index, const std::string& file) {
    const auto plan = particles::plan_system(system)[index];
    const auto& emitter = system.emitters[index];
    const float longest = particles::postload_lifetime_range(emitter).maximum;
    if (!plan.drawable || !(longest > 0)) return std::nullopt;
    auto alone = system;
    alone.emitters = {emitter};
    // The viewer binds the proxy's host mesh. Without vertices the chain emitters stay inactive.
    particles::CpuSystem cpu(alone, 5, 4096, test_mesh_binding());
    Sprites seen{&emitter, plan.blend};
    seen.longest = longest;
    constexpr int steps = 1000;
    for (int step = 0; step < steps; ++step) {
        static_cast<void>(cpu.advance(longest / static_cast<float>(steps)));
        if (step == 0) {
            seen.births = cpu.particles().size();
            if (cpu.particles().empty()) return std::nullopt;
            const auto cell = drawn_cell(cpu.particles().front());
            if (!cell || (*cell != 13 && (*cell < 4 || *cell > 7))) return std::nullopt; // no debris sprite
            seen.cell = *cell;
            seen.width = emitter.size.keys.front().value * 2;
            seen.end_width = emitter.size.keys.back().value * 2;
        }
        for (const auto& particle : cpu.particles()) {
            expect(drawn_cell(particle) == seen.cell, ("BP-54: one cell for the whole life: " + file).c_str());
            expect(particle.death_time - particle.spawn_time <= longest + 0.001F,
                ("no particle outlives the longest lifetime: " + file).c_str());
            const float age = (cpu.presentation_time() - particle.spawn_time) / (particle.death_time - particle.spawn_time);
            expect(close(2 * particle.size / particle.size_scale,
                       seen.width + (seen.end_width - seen.width) * ramp_age(age), 0.01F),
                ("BP-52/BP-53/PS-55: the size follows the cached ramp: " + file).c_str());
            if (plan.blend == particles::Blend::alpha)
                expect(close(particle.color.x, 1) && close(particle.color.y, 1) && close(particle.color.z, 1),
                    ("BP-51: the vertex colour is white: " + file).c_str());
        }
    }
    return seen;
}

int stock() {
    using namespace eawr;
    const auto root = testing::game_root();
    if (!root) return testing::skip_installed("SKIPPED: the installed game is required\n", 77, std::cout);
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    const auto check = [](const bool condition, const std::string& message) { expect(condition, message.c_str()); };

    const auto debris_of = [&](const particles::SystemDefinition& system, const std::string& file) {
        std::vector<Sprites> found;
        for (std::size_t index = 0; index < system.emitters.size(); ++index) {
            const auto sprites = watch(system, index, file);
            if (!sprites) continue;
            check(core::iequals(sprites->emitter->color_texture, "p_particle_master.tga"),
                "BP-51: the debris uses the particle master atlas: " + file);
            found.push_back(*sprites);
        }
        return found;
    };
    const auto system_of = [&](const std::string& name) {
        const auto path = assets::resolve_model(filesystem, name, "debris sprite test");
        if (path.empty()) throw std::runtime_error("the installed game has no " + name);
        return take(particles::load_alo(take(filesystem.open(path)), path));
    };

    for (const auto& effect : documented_effects()) {
        const std::string file = effect.file;
        if (*effect.type != 0) {
            const auto object = take(loaded.catalog.resolve(effect.type, data::Category::game_object));
            const auto land = object.single_text("Land_Model_Name"), space = object.single_text("Space_Model_Name");
            const std::string model(presentation::live::battle_model_name(land, space, false));
            check(core::iequals(std::filesystem::path(model).stem().string(), file),
                std::string("BP-52/BP-53: the effect type names its file: ") + effect.type);
        }
        const auto system = system_of(file + ".alo");
        const auto found = debris_of(system, file);
        check(found.size() == effect.debris.size(), "BP-52/BP-53: number of debris emitters: " + file);
        for (std::size_t index = 0; index < std::min(found.size(), effect.debris.size()); ++index) {
            const auto& want = effect.debris[index];
            const auto& have = found[index];
            const std::string where = file + ", cell " + std::to_string(want.cell);
            check(have.cell == want.cell, "BP-52/BP-53: cell: " + where);
            check(have.blend == want.blend, "BP-51: blend mode: " + where);
            if (want.width) check(close(have.width, *want.width), "BP-52/BP-53: full width: " + where);
            if (want.end_width) check(close(have.end_width, *want.end_width), "BP-52: full width at the end: " + where);
            if (want.lifetime) check(close(have.longest, *want.lifetime), "BP-52/BP-53: lifetime: " + where);
            check(have.emitter->bursting != want.continuous, "BP-52/BP-53: burst or steady stream: " + where);
            // A burst is born at once; the smoke sheds its count in each second.
            check(want.continuous ? close(have.emitter->particles_per_interval / have.emitter->spawn_interval,
                                        static_cast<float>(want.count))
                                  : have.births == want.count,
                "BP-52/BP-53: count: " + where);
        }
    }
    for (const auto& chain : chains) {
        const std::string file = chain.file;
        const auto system = system_of(file + ".alo");
        const auto found = debris_of(system, file);
        check(found.size() == 2 && found[0].cell == 7 && found[1].cell == 5, "BP-53: chain cells: " + file);
        if (found.size() != 2) continue;
        check(found[0].emitter->mesh_mode == particles::MeshSpawnMode::random_vertex
                && found[1].emitter->mesh_mode == particles::MeshSpawnMode::random_vertex,
            "BP-53: chain debris spawns on mesh vertices: " + file);
        check(close(found[0].width, chain.cell_7_width) && close(found[1].width, chain.cell_5_width),
            "BP-53: chain full widths: " + file);
        check(found[0].blend == particles::Blend::alpha && found[1].blend == particles::Blend::alpha,
            "BP-51: chain blend mode: " + file);
    }
    return local_checker.finish();
}
} // namespace

int main(const int count, const char* const* const arguments) {
    if (count > 1 && std::string_view(arguments[1]) == "--stock") return stock();
    check_float_curves();
    check_atlas_boundaries();
    for (const auto& item : cases) run(item);
    return local_checker.finish();
}
