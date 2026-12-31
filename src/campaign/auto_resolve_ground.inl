// #14131: what the land map of a planet adds to a ground battle. Included by auto_resolve_live.cpp inside its own namespace.
// The land profile build reads every map of the campaign once and keeps these facts alone, so no battle and no prompt opens one.
using GroundFacts = AutoResolveGround;

std::vector<std::string> ground_words(std::string text) {
    std::replace(text.begin(), text.end(), ',', ' ');
    std::vector<std::string> out;
    std::istringstream words(text);
    for (std::string word; words >> word;) out.push_back(word);
    return out;
}

// One map, reduced to what stands where. Types are still numbers.
struct GroundMap {
    struct Object {
        std::uint32_t type{};
        bool placed{};
        std::int64_t x{}, y{}; // whole map units: the order of the points must not hang on a rounding
    };
    std::vector<Object> objects;
    std::string note;
};

GroundMap read_ground_map(const vfs::Vfs& files, const std::string& name) {
    GroundMap out;
    if (name.empty()) {
        out.note = "the planet names no land map";
        return out;
    }
    const auto path = vfs::canonicalize(key(name).starts_with("DATA/ART/MAPS/") ? name : "Data/Art/Maps/" + name);
    if (!path) {
        out.note = path.error().message;
        return out;
    }
    const auto map = assets::load_map(files, path.value()); // without type names: only a few types matter here
    if (!map || map.value().kind != assets::MapKind::land) {
        out.note = map ? "the planet's land map is a space map" : map.error().message;
        return out;
    }
    for (const auto& placement : map.value().placements) {
        if (!placement.type_crc) continue;
        auto& object = out.objects.emplace_back();
        object.type = *placement.type_crc;
        const auto inside = [](float value) { return value > -1.0e6F && value < 1.0e6F; }; // false for NaN too
        if (!placement.position || !inside(placement.position->x) || !inside(placement.position->y)) continue;
        object.placed = true;
        object.x = static_cast<std::int64_t>(placement.position->x);
        object.y = static_cast<std::int64_t>(placement.position->y);
    }
    return out;
}

// What a placed type means for the battle. Most mean nothing.
struct GroundKind {
    Fixed capacity{}; // of a landing point
    bool entry{}, spawner{};
    std::vector<std::string> units;
    std::string faction;
    std::int64_t quantity{1}, share{Fixed::scale};
};

GroundKind read_ground_kind(const data::Catalog& catalog, const std::string& type) {
    GroundKind kind;
    kind.entry = key(type) == "ATTACKER ENTRY POSITION";
    constexpr std::array<std::string_view, 7> tags{"Behavior", "LandBehavior", "Additional_Population_Capacity",
        "Spawned_Indigenous_Units_Type", "Affiliation", "Spawned_Indigenous_Units_Quantity", "Spawn_Indigenous_Units_Chance"};
    std::array<std::optional<std::string>, 7> texts;
    if (!catalog.read_texts(type, data::Category::game_object, tags, texts)) return kind;
    std::set<std::string> behaves;
    for (std::size_t i = 0; i < 2; ++i) for (const auto& word : ground_words(texts[i].value_or(""))) behaves.insert(key(word));
    const auto number = [&](std::size_t tag) { return data::retail::leading_number(texts[tag].value_or("")); };
    if (behaves.contains("REINFORCEMENT_POINT"))
        if (const auto value = number(2)) kind.capacity = std::max(Fixed{}, value->value);
    if (!behaves.contains("SPAWN_INDIGENOUS_UNITS")) return kind;
    kind.spawner = true;
    kind.units = ground_words(texts[3].value_or(""));
    if (const auto factions = ground_words(texts[4].value_or("")); !factions.empty()) kind.faction = factions.front();
    if (const auto value = number(5))
        kind.quantity = std::clamp<std::int64_t>(value->value.trunc_to_integer(), 0, gc::galactic_max_objects);
    // WGT-107: a share above one is a percentage.
    if (const auto value = number(6))
        kind.share = std::clamp<std::int64_t>(value->value.raw() > Fixed::scale ? value->value.raw() / 100 : value->value.raw(),
            0, Fixed::scale);
    return kind;
}

GroundFacts ground_facts_of(const GroundMap& map, const std::map<std::uint32_t, GroundKind>& kinds) {
    GroundFacts out;
    out.note = map.note;
    struct Point { std::int64_t x{}, y{}; Fixed capacity{}; };
    std::vector<Point> points;
    const GroundMap::Object* entry{};
    std::vector<std::pair<std::uint32_t, std::int64_t>> spawners; // type and how many stand on the map, first seen first
    for (const auto& object : map.objects) {
        const auto found = kinds.find(object.type);
        if (found == kinds.end()) continue;
        const auto& kind = found->second;
        if (kind.spawner) {
            const auto at = std::find_if(spawners.begin(), spawners.end(), [&](const auto& row) { return row.first == object.type; });
            if (at == spawners.end()) spawners.emplace_back(object.type, 1);
            else ++at->second;
        }
        if (!object.placed) continue;
        if (kind.entry && !entry) entry = &object;
        if (kind.capacity > Fixed{}) points.push_back({object.x, object.y, kind.capacity});
    }
    if (entry) std::stable_sort(points.begin(), points.end(), [&](const auto& a, const auto& b) {
        const auto away = [&](const auto& p) { return (p.x - entry->x) * (p.x - entry->x) + (p.y - entry->y) * (p.y - entry->y); };
        return away(a) < away(b);
    });
    for (const auto& point : points) out.landing.push_back(point.capacity);
    for (const auto& [type, placed] : spawners) {
        const auto& kind = kinds.at(type);
        if (kind.units.empty()) continue;
        const auto total = placed * kind.share / Fixed::scale * kind.quantity;
        const auto count = static_cast<std::int64_t>(kind.units.size());
        // The pick among the listed types is even, so each gets its part and the first ones what is left.
        for (std::int64_t i = 0; i < count; ++i) {
            const auto part = std::min<std::int64_t>(total / count + (i < total % count), std::numeric_limits<std::int32_t>::max());
            if (part <= 0) continue;
            const auto& unit = kind.units[static_cast<std::size_t>(i)];
            const auto same = std::find_if(out.natives.begin(), out.natives.end(),
                [&](const auto& row) { return key(row.type) == key(unit) && key(row.faction) == key(kind.faction); });
            if (same != out.natives.end()) same->count += static_cast<std::uint32_t>(part);
            else out.natives.push_back({unit, kind.faction, static_cast<std::uint32_t>(part)});
        }
    }
    return out;
}

// Every land map of the campaign's planets, by key(name). One map is one worker's job; what follows is quick and runs here.
// Empty when `stop` ended it.
std::map<std::string, GroundFacts> read_ground_maps(const vfs::Vfs& files, const data::Catalog& catalog,
    const data::galactic::GalacticData& data, const CampaignSetupPlan& plan, const sim::PartitionExecutor& executor,
    const std::atomic<bool>* stop) {
    const core::gc_load::Scope scope("prep.resolver_inputs.land_maps");
    const auto stopped = [&] { return stop && stop->load(); };
    std::vector<std::string> names;
    std::set<std::string> seen;
    for (const auto& location : plan.locations()) if (location.planet)
        if (const auto* planet = data.planet(location.original_type))
            if (seen.insert(key(planet->land_tactical_map)).second) names.push_back(planet->land_tactical_map);
    std::vector<std::optional<GroundMap>> maps(names.size());
    const std::function<void(std::size_t)> read = [&](std::size_t i) {
        if (stopped() || maps[i]) return;
        GroundMap map;
        try { map = read_ground_map(files, names[i]); }
        catch (const std::exception& error) { map = {{}, error.what()}; }
        maps[i] = std::move(map);
    };
    // A refused phase leaves holes, which this thread fills.
    static_cast<void>(executor.execute_phase("auto-resolve-land-maps", maps.size(), read));
    for (std::size_t i = 0; i < maps.size(); ++i) read(i);
    if (stopped()) return {};
    std::map<std::uint32_t, GroundKind> kinds;
    std::set<std::uint32_t> placed;
    for (const auto& map : maps) for (const auto& object : map->objects) placed.insert(object.type);
    std::set<std::uint32_t> doubtful;
    for (const auto& definition : catalog.definitions()) {
        if (!definition.namespace_winner || definition.id.empty() || definition.category != data::Category::game_object) continue;
        const auto type = assets::object_type_crc(definition.id);
        if (!placed.contains(type)) continue;
        // Two names with one number: nobody can tell which one the map means.
        if (!kinds.emplace(type, GroundKind{}).second) doubtful.insert(type);
        else kinds[type] = read_ground_kind(catalog, definition.id);
    }
    for (const auto type : doubtful) kinds.erase(type);
    std::map<std::string, GroundFacts> out;
    for (std::size_t i = 0; i < maps.size(); ++i) out.emplace(key(names[i]), ground_facts_of(*maps[i], kinds));
    return out;
}
