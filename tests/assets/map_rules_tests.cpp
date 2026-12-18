#include "map_test_support.hpp"

namespace eawr::tests::map_contracts {
// --- The map rules (docs/game-data-rules.md, GDR-20 to GDR-22) ---------------------------------------------------
namespace {

struct Placed {
    std::string type;
    std::uint32_t owner{};
};

constexpr const char* bothawui = "data/art/maps/_mp_space_bothawui.ted";
constexpr const char* kamino = "data/art/maps/_mp_space_kamino.ted";

// The map's objects after loading, as "type:owner" in order.
std::string loaded(const std::vector<Placed>& objects, const std::string& path, const std::string& layer = "expansion",
    const vfs::AssetOrigin origin = vfs::AssetOrigin::archive) {
    static const assets::ObjectTypeCatalog catalog{{type_ref("Skirmish_Hutt_Asteroid_Base"), type_ref("Kamino_Backdrop_Large"),
        type_ref("Some_Squadron"), type_ref("Rock")}};
    auto fixture = space_fixture();
    fixture.records.clear();
    std::uint32_t serial = 0;
    for (const auto& object : objects) {
        std::vector<std::byte> body;
        mini(body, 0, integer(++serial));
        mini(body, 1, integer(assets::object_type_crc(object.type)));
        mini(body, 2, integer(object.owner));
        mini(body, 4, vector3(1, 2, 3));
        mini(body, 5, vector3(0, 0, 0));
        fixture.raw_records.push_back(object_record(body));
    }
    const auto bytes = ted(fixture);
    const auto map = assets::load_map(bytes, {path, "maps.meg", layer, origin, bytes.size()}, catalog);
    expect(static_cast<bool>(map), "a map with rules loads");
    if (!map) return {};
    std::string out;
    std::uint32_t ordinal = 0;
    for (const auto& placement : map.value().placements) {
        expect(placement.key.record_ordinal == ordinal++, "an object's number is its place in the list");
        out += placement.type_candidates.empty() ? "?" : placement.type_candidates.front().logical_name;
        for (const auto& field : placement.fields)
            if (field.id == 2) out += ":" + std::to_string(std::to_integer<int>(field.bytes.front())) + " ";
    }
    return out;
}

} // namespace

void map_rules() {
    const std::vector<Placed> bases{{"Rock", 0}, {"Skirmish_Hutt_Asteroid_Base", 0}, {"Some_Squadron", 1}};
    const std::string as_authored = "Rock:0 Skirmish_Hutt_Asteroid_Base:0 Some_Squadron:1 ";
    const std::string ruled = "Some_Squadron:1 Skirmish_Hutt_Asteroid_Base:3 Rock:0 ";
    expect(loaded(bases, bothawui) == ruled, "GDR-20, GDR-22: the bases are neutral and the objects in their order");
    expect(loaded({{"Some_Squadron", 1}, {"Skirmish_Hutt_Asteroid_Base", 3}, {"Rock", 0}}, bothawui) == ruled,
        "a map that has the result already stays as it is");
    expect(loaded(bases, "data/art/maps/other.ted") == as_authored, "another map stays as it is");
    expect(loaded(bases, bothawui, "mod") == as_authored, "a mod's map stays as it is");
    expect(loaded(bases, bothawui, "expansion", vfs::AssetOrigin::loose) == as_authored, "a loose map stays as it is");
    const std::string empty_of_ships = "Kamino_Backdrop_Large:0 Rock:2 Rock:1 ";
    expect(loaded({{"Rock", 1}, {"Some_Squadron", 1}, {"Kamino_Backdrop_Large", 0}, {"Rock", 2}}, kamino) == empty_of_ships,
        "GDR-21: no ships on the map, the backdrop first");
    expect(loaded({{"Kamino_Backdrop_Large", 0}, {"Rock", 2}, {"Rock", 1}}, kamino) == empty_of_ships,
        "a map without ships stays as it is");
}

} // namespace eawr::tests::map_contracts
