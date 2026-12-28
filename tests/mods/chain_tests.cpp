#include "eawr/mods/chain.hpp"
#include "eawr/mods/discovery.hpp"
#include "eawr/mods/shader_translation.hpp"
#include "eawr/mods/steam/library_folders.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <tuple>

namespace {
using namespace eawr::mods;
namespace fs = std::filesystem;
using J = steam::JsonValue;
#define REQUIRE(x) do { if (!(x)) throw std::runtime_error("chain check line " + std::to_string(__LINE__) + ": " #x); } while (false)
struct Fixture {
    fs::path root = fs::temp_directory_path() / ("eawr-chain-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() { fs::create_directories(root); }
    ~Fixture() { std::error_code error; fs::remove_all(root, error); }
    void write(const fs::path& path, const std::string& text) const {
        fs::create_directories((root / path).parent_path());
        std::ofstream file(root / path, std::ios::binary); file << text;
    }
};
ModRecord record(std::string key, std::string info = "") {
    ModRecord r; r.key = std::move(key); r.has_data = true; r.metadata.kind = J::Kind::object;
    r.kind = r.key.starts_with("workshop:") ? ModKind::workshop : ModKind::mods_folder;
    if (!info.empty()) { r.metadata.keys = {"modinfo"}; r.metadata.values = {*steam::parse_json(info)}; }
    return r;
}
bool has(const Chain& c, std::string_view code) {
    return std::any_of(c.diagnostics.begin(), c.diagnostics.end(), [&](const auto& d) { return d.code == code; });
}
bool has(const OrderCheck& c, std::string_view code) {
    return std::any_of(c.diagnostics.begin(), c.diagnostics.end(), [&](const auto& d) { return d.code == code; });
}
bool warned(const std::vector<Warning>& warnings, std::string_view code) {
    return std::any_of(warnings.begin(), warnings.end(), [&](const auto& w) { return w.code == code; });
}
void parsing() {
    auto info = parse_modinfo(R"({"name":"Synthetic", "version":"1.2.3", "dependencies":["ResolveLastItem",{"modtype":0,"identifier":".\\Mods\\Base"},{"modtype":1,"identifier":"100"}],"role":"parent-only"})");
    REQUIRE(info && info->version == "1.2.3" && info->role == ModRole::parent_only);
    REQUIRE(info->dependencies->layout == ResolveLayout::last_item);
    REQUIRE(info->dependencies->parents == (std::vector<std::string>{"mods:Base", "workshop:100"}));
    REQUIRE(parse_modinfo("{/*comment*/\"name\":\"a//b\",\"dependencies\":[\"FullResolved\",],}//tail"));
    REQUIRE(parse_modinfo(R"({"name":"A","dependencies":[]})"));
    const auto titled = parse_modinfo(R"({"steamdata":{"title":"Local Steam title"},"dependencies":[]})");
    REQUIRE(titled && titled->name == "Local Steam title" && titled->dependencies);
    REQUIRE(parse_modinfo(R"({"name":"Explicit","steamdata":{"title":"Lower priority"}})")->name == "Explicit");
    REQUIRE(parse_modinfo(R"({"name":"","steamdata":{"title":"Fallback"}})")->name == "Fallback");
    REQUIRE(!parse_modinfo(R"({"steamdata":{"title":42}})"));
    REQUIRE(!parse_modinfo(R"({"steamdata":{"title":""}})"));
    Catalog named;
    auto title_record = record("workshop:10");
    title_record.name = titled->name;
    title_record.metadata = *steam::parse_json(R"({"modinfo":{"steamdata":{"title":"Local Steam title"}}})");
    named.records.push_back(title_record);
    KnownChains lower_names;
    lower_names.chains.push_back({"10", "Known chain name", {}, ModRole::unknown});
    apply_known_chains(named, lower_names);
    REQUIRE(named.records.front().name == "Local Steam title");
    for (const auto* bad : {"{", "[]", "{}", "{\"name\":null}", "{\"name\":\"\"}", "/*broken",
                           R"({"version":"1.0","dependencies":[{"modtype":0,"identifier":"Base"}]})"}) REQUIRE(!parse_modinfo(bad));
    // Only the name is required (spec III.1.2). A wrong-typed OPTIONAL field is dropped and named; the rest is kept (#8964).
    for (const auto* bad : {R"({"name":"x","version":1})", R"({"name":"x","dependencies":null})",
                           R"({"name":"x","dependencies":["Unknown"]})", R"({"name":"x","dependencies":[{"modtype":1,"identifier":"abc"}]})",
                           R"({"name":"x","dependencies":[{"modtype":0.5,"identifier":"abc"}]})",
                           R"({"name":"x","dependencies":[{"modtype":0,"identifier":""}]})", R"({"name":"x","role":5})",
                           R"({"name":"x","role":"nonsense"})"}) {
        const auto lenient = parse_modinfo(bad);
        REQUIRE(lenient && lenient->name == "x" && lenient->dropped_fields.size() == 1);
        REQUIRE(!lenient->metadata.member(lenient->dropped_fields[0]));
    }
    const auto partial = parse_modinfo(R"({"name":"Keep","version":["x"],"dependencies":[{"modtype":0,"identifier":"Base"}]})");
    REQUIRE(partial && partial->name == "Keep" && !partial->version && partial->dropped_fields == (std::vector<std::string>{"version"}));
    REQUIRE(partial->dependencies && partial->dependencies->parents == (std::vector<std::string>{"mods:Base"}));
    REQUIRE(parse_modinfo(R"({"name":"x","version":"1"})")->dropped_fields.empty());
    REQUIRE(!parse_modinfo(std::string(kMaxModText + 1, ' ')));
    const auto known = parse_known_chains(R"({"format":"eawr-known-chains","version":1,"unknown":true,"chains":[{"id":"10","name":"Synthetic","parents":["20","30"],"role":"parent-only","other":1}]})");
    REQUIRE(known.warnings.empty() && known.chains.size() == 1 && known.chains[0].parents[1] == "30");
    for (const auto* bad : {"{}", "{", R"({"format":"eawr-known-chains","version":2,"chains":[]})",
                           R"({"format":"eawr-known-chains","version":1,"chains":[{"id":"x","name":"x","parents":[]}]})",
                           R"({"format":"eawr-known-chains","version":1,"chains":[{"id":"10","name":"x","parents":[1]}]})"}) {
        const auto result = parse_known_chains(bad);
        REQUIRE(result.chains.empty() && warned(result.warnings, codes::malformed_known_chains));
    }
    REQUIRE(launch_script_hints("run STEAMMOD=10 MODPATH=\"Mods/Local Base\" XSTEAMMOD=99 STEAMMOD=oops MODPATH=%VAR%")
            == (std::vector<std::string>{"workshop:10", "mods:Local Base"}));
    REQUIRE(launch_script_hints(std::string(kMaxModText + 1, 'x')).empty());
}
void resolution() {
    std::vector<ModRecord> records{record("workshop:10", R"({"name":"Leaf","dependencies":[{"modtype":1,"identifier":"20"}]})"),
                                   record("workshop:20"), record("workshop:30"), record("mods:Local")};
    KnownChains known; known.chains.push_back({"10", "Known name", {"30"}, ModRole::unknown});
    auto c = resolve_chain("workshop:10", records, known);
    REQUIRE(c.launchable && c.layers == (std::vector<std::string>{"workshop:10", "workshop:20"}) && c.rows[1].why == "modinfo");
    REQUIRE(c.edges.size() == 1 && c.edges[0].child == "workshop:10" && c.edges[0].parent == "workshop:20" && c.edges[0].why == "modinfo");
    c = resolve_chain("workshop:10", records, known, {{"workshop:10", {"mods:Local"}}});
    REQUIRE(c.launchable && c.rows[1].why == "player" && c.layers.back() == "mods:Local");
    REQUIRE(resolve_chain("workshop:10", records, known, {{"workshop:10", {}}}).layers.size() == 1);
    records[0].metadata = J{};
    c = resolve_chain("workshop:10", records, known);
    REQUIRE(c.rows[1].why == "known-chain" && c.layers.back() == "workshop:30");
    records[0].metadata = *steam::parse_json(R"({"launch_script_hints":["workshop:20"]})");
    REQUIRE(resolve_chain("workshop:10", records, known).rows[1].why == "known-chain");
    c = resolve_chain("workshop:10", records, {});
    REQUIRE(c.rows[1].why == "launch-script" && !c.launchable && has(c, codes::script_hint));
    REQUIRE(resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}}).launchable);
    records[0].metadata = J{};
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:999"}}});
    REQUIRE(!c.launchable && has(c, codes::parent_not_installed) && !c.diagnostics.back().listed_by_steam.has_value());
    REQUIRE(c.diagnostics.back().message.find("Steam listing is unknown") != std::string::npos);
    records[1].state = ModState::downloading;
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}});
    REQUIRE(!c.launchable && has(c, codes::downloading) && c.diagnostics.back().listed_by_steam == true && !c.diagnostics.back().installed);
    records[1].state = ModState::missing;
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}});
    REQUIRE(has(c, codes::parent_not_installed) && c.diagnostics.back().listed_by_steam == true);
    records[1].warnings = {{std::string(codes::folder_not_listed), "synthetic unlisted folder"}};
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}});
    REQUIRE(c.diagnostics.back().listed_by_steam == false);
    records[1].warnings.push_back({std::string(codes::workshop_manifest_unreadable), "synthetic unreadable list"});
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}});
    REQUIRE(!c.diagnostics.back().listed_by_steam.has_value());
    REQUIRE(c.diagnostics.back().message.find("Steam listing is unknown") != std::string::npos);
    records[1].warnings.clear();
    records[1].state = ModState::installed;
    records[1].has_data = false;
    REQUIRE(has(resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}}), codes::not_playable));
    records[1].has_data = true; records[1].role = ModRole::parent_only;
    REQUIRE(resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}}).launchable);
    REQUIRE(!resolve_chain("workshop:20", records, {}).launchable);
    records[1].role = ModRole::unknown;
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20"}}, {"workshop:20", {"workshop:10"}}});
    REQUIRE(!c.launchable && has(c, codes::chain_cycle));
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20", "workshop:20"}}});
    REQUIRE(c.launchable && has(c, codes::chain_duplicate) && c.layers.size() == 2);
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20", "workshop:30", "workshop:20"}}});
    REQUIRE(c.launchable && has(c, codes::chain_duplicate) && c.layers.size() == 3);
    // Diamond: all direct parents precede their shared ancestor.
    c = resolve_chain("workshop:10", records, {}, {{"workshop:10", {"workshop:20", "workshop:30"}},
                      {"workshop:20", {"mods:Local"}}, {"workshop:30", {"mods:Local"}}});
    REQUIRE(c.launchable && c.layers == (std::vector<std::string>{"workshop:10", "workshop:20", "workshop:30", "mods:Local"}));
    REQUIRE(!has(c, codes::chain_duplicate));
    REQUIRE(c.edges.size() == 4 && c.edges[2].parent == "mods:Local" && c.edges[3].parent == "mods:Local");
    REQUIRE(c.edges[2].child != c.edges[3].child && c.edges[2].why == "player" && c.edges[3].why == "player");
    const auto hash = c.fingerprint;
    REQUIRE(hash.size() == 64 && chain_fingerprint(c.layers, records) == hash);
    auto changed = records;
    changed[1].fingerprint.acf_manifest = "new";
    REQUIRE(chain_fingerprint(c.layers, changed) != hash);
    changed = records; changed[1].fingerprint.tree = "new";
    REQUIRE(chain_fingerprint(c.layers, changed) != hash);
    auto order = c.layers; std::swap(order[1], order[2]);
    REQUIRE(chain_fingerprint(order, records) != hash);
    records[0] = record("workshop:10", R"({"name":"x","dependencies":["FullResolved",{"modtype":1,"identifier":"20"}]})");
    REQUIRE(resolve_chain("workshop:10", records, {}, {{"workshop:20", {"mods:Local"}}}).layers.size() == 2);
    records[0] = record("workshop:10", R"({"name":"x","dependencies":["ResolveLastItem",{"modtype":1,"identifier":"20"},{"modtype":1,"identifier":"30"}]})");
    c = resolve_chain("workshop:10", records, {}, {{"workshop:20", {"missing"}}, {"workshop:30", {"mods:Local"}}});
    REQUIRE(c.launchable && c.layers.size() == 4);
    Catalog catalog; catalog.records = records;
    apply_known_chains(catalog, known);
    REQUIRE(catalog.records[0].name != "Known name");
    catalog.records[0].metadata = J{}; apply_known_chains(catalog, known);
    REQUIRE(catalog.records[0].name == "Known name");
}
// eaw.modinfo spec IV.2 test cases (ResolveRecursive): our order must equal the spec's breadth-first order (#8967).
void spec_resolution() {
    using Graph = std::vector<std::pair<std::string, std::vector<std::string>>>;
    const auto resolve = [](const Graph& graph) {
        std::vector<ModRecord> records;
        for (const auto& [name, deps] : graph) {
            std::string list;
            for (const auto& d : deps) list += std::string(list.empty() ? "" : ",") + R"({"modtype":0,"identifier":")" + d + R"("})";
            records.push_back(record("mods:" + name, R"({"name":")" + name + R"(","dependencies":[)" + list + "]}"));
        }
        for (const auto& [name, deps] : graph) for (const auto& d : deps)
            if (std::none_of(records.begin(), records.end(), [&](const auto& r) { return r.key == "mods:" + d; })) records.push_back(record("mods:" + d));
        return resolve_chain("mods:A", records, {});
    };
    const auto order = [](const Chain& c) {
        std::string text;
        for (const auto& l : c.layers) text += std::string(text.empty() ? "" : ",") + l.substr(5);
        return text;
    };
    const std::vector<std::pair<const char*, std::pair<Graph, const char*>>> cases{
        {"A", {{{"A", {"B", "C"}}, {"B", {"D"}}, {"C", {"E"}}}, "A,B,C,D,E"}},
        {"B", {{{"A", {"C", "B"}}, {"B", {"D"}}, {"C", {"E"}}}, "A,C,B,E,D"}},
        {"C", {{{"A", {"B", "C"}}, {"B", {"D"}}, {"C", {"D"}}, {"D", {"E"}}}, "A,B,C,D,E"}},
        {"D", {{{"A", {"B", "C", "D"}}, {"B", {"E"}}, {"C", {"E"}}, {"D", {"E"}}}, "A,B,C,D,E"}},
        {"E", {{{"A", {"B", "C"}}, {"B", {"E"}}, {"C", {"D"}}, {"E", {"D"}}}, "A,B,C,E,D"}},
        {"F", {{{"A", {"B", "C"}}, {"B", {"D"}}, {"C", {"E"}}, {"E", {"D"}}}, "A,B,C,E,D"}},
        {"G", {{{"A", {"B", "C", "D", "E", "F", "G"}}}, "A,B,C,D,E,F,G"}},
        {"H", {{{"A", {"B", "C"}}, {"B", {"D"}}, {"C", {"G"}}, {"D", {"E", "F"}}, {"G", {"I"}}, {"F", {"I"}}}, "A,B,C,D,G,E,F,I"}},
        {"I", {{{"A", {"C", "B"}}, {"C", {"D"}}, {"B", {"E"}}, {"E", {"X"}}, {"X", {"D", "F"}}, {"D", {"F"}}}, "A,C,B,E,X,D,F"}},
        {"J", {{{"A", {"B", "C", "D"}}, {"B", {"X"}}, {"C", {"X", "F"}}, {"D", {"E"}}, {"E", {"X", "F"}}}, "A,B,C,D,E,X,F"}},
    };
    for (const auto& [label, test] : cases) {
        const auto c = resolve(test.first);
        if (order(c) != test.second) throw std::runtime_error(std::string("spec IV.2 case ") + label + ": got " + order(c) + ", spec " + test.second);
        REQUIRE(c.launchable && !has(c, codes::chain_cycle));
    }
    // Cycles K (A:A), L (A:B, B:A), M (A:B, B:C,D, D:E, E:A).
    for (const auto& graph : {Graph{{"A", {"A"}}}, Graph{{"A", {"B"}}, {"B", {"A"}}},
                              Graph{{"A", {"B"}}, {"B", {"C", "D"}}, {"D", {"E"}}, {"E", {"A"}}}}) {
        const auto c = resolve(graph);
        REQUIRE(!c.launchable && has(c, codes::chain_cycle));
    }
}
void player_orders() {
    std::vector<ModRecord> records{
        record("workshop:10", R"({"name":"Leaf","dependencies":[{"modtype":1,"identifier":"20"}]})"),
        record("workshop:20"), record("mods:Other")};
    records[1].role = ModRole::parent_only;
    const std::vector<std::string> clean{"workshop:10", "workshop:20", "mods:Other"};
    const std::vector<std::string> accepted{std::string(codes::chain_order), std::string(codes::chain_duplicate),
        std::string(codes::parent_not_installed), std::string(codes::chain_cycle), std::string(codes::downloading),
        std::string(codes::scan_incomplete)};
    auto check = check_order(clean, records, {});
    REQUIRE(check.launchable && check.warnings.empty() && check.diagnostics.empty());
    REQUIRE(check_order({}, records, {}).launchable);
    // A parent-only layer in first position is still not a playable leaf.
    const std::vector<std::string> reversed{"workshop:20", "workshop:10"};
    REQUIRE(!check_order(reversed, records, {}, accepted).launchable);
    records[1].role = ModRole::unknown;
    check = check_order(reversed, records, {});
    REQUIRE(!check.launchable && check.warnings.size() == 1 && check.warnings[0].code == codes::chain_order);
    REQUIRE(check_order(reversed, records, {}, accepted).launchable);
    const std::vector<std::string> duplicate{"workshop:10", "workshop:20", "workshop:20"};
    REQUIRE(!check_order(duplicate, records, {}).launchable);
    REQUIRE(check_order(duplicate, records, {}, accepted).launchable);
    const std::vector<std::string> missing{"workshop:10"}, unknown{"absent"};
    REQUIRE(!check_order(missing, records, {}, accepted).launchable);
    REQUIRE(!check_order(unknown, records, {}, accepted).launchable);
    REQUIRE(check_order(missing, records, {}).diagnostics[0].key == "workshop:20");
    for (const auto state : {ModState::downloading, ModState::missing}) {
        records[1].state = state;
        check = check_order(clean, records, {}, accepted);
        REQUIRE(!check.launchable && has(check, state == ModState::downloading ? codes::downloading : codes::parent_not_installed));
    }
    check = check_order(missing, records, {}, accepted);
    REQUIRE(!check.launchable && check.diagnostics.size() == 1 && has(check, codes::parent_not_installed));
    records[1].state = ModState::needs_update;
    REQUIRE(check_order(clean, records, {}).launchable);
    for (const auto code : {codes::tree_walk_capped, codes::tree_walk_incomplete}) {
        records[1].warnings = {{std::string(code), "synthetic change-check limit"}};
        REQUIRE(resolve_chain("workshop:10", records, {}).launchable);
        REQUIRE(check_order(clean, records, {}).launchable);
    }
    records[1].warnings = {{std::string(codes::scan_incomplete), "synthetic metadata scan incomplete"}};
    REQUIRE(resolve_chain("workshop:10", records, {}).launchable);
    check = check_order(clean, records, {}, accepted);
    REQUIRE(!check.launchable && has(check, codes::scan_incomplete));
    records[1].warnings.clear();
    records[1] = record("workshop:20", R"({"name":"Parent","dependencies":[{"modtype":1,"identifier":"10"}]})");
    check = check_order(clean, records, {}, accepted);
    REQUIRE(!check.launchable && has(check, codes::chain_cycle));
    records[1] = record("workshop:20");
    records[0] = record("workshop:10", R"({"name":"Leaf","dependencies":[{"modtype":1,"identifier":"20"},{"modtype":1,"identifier":"20"}]})");
    check = check_order(clean, records, {});
    REQUIRE(check.launchable && check.warnings.empty() && check.diagnostics.empty());
    records[0] = record("workshop:10");
    KnownChains known; known.chains.push_back({"10", "Known", {"20"}, ModRole::unknown});
    REQUIRE(!check_order(missing, records, known, accepted).launchable);
    REQUIRE(check_order(reversed, records, known, accepted).launchable);
    // Sibling constraints and aliases come from exactly the resolver graph.
    records[0] = record("workshop:10", R"({"name":"Leaf","dependencies":["FullResolved",{"modtype":1,"identifier":"20"},{"modtype":0,"identifier":"Other"}]})");
    const std::vector<std::string> siblings{"workshop:10", "mods:Other", "workshop:20"};
    check = check_order(siblings, records, {});
    REQUIRE(!check.launchable && check.warnings.size() == 1 && check.warnings[0].code == codes::chain_order);
    REQUIRE(check.warnings[0].message.find("declared order") != std::string::npos);
    REQUIRE(check_order(siblings, records, {}, accepted).launchable);
    const std::vector<std::string> aliases{"mods:Other", "mods:other"};
    REQUIRE(!check_order(aliases, records, {}).launchable);
    REQUIRE(check_order(aliases, records, {}, accepted).launchable);
}
void files() {
    Fixture f;
    f.write("Titled/Data/XML/a.xml", "synthetic");
    f.write("Titled/modinfo.json", R"({"steamdata":{"title":"Discovered title"}})");
    DiscoveryInput title_input; title_input.manual_folders = {f.root / "Titled"};
    const auto title_catalog = discover(title_input);
    REQUIRE(title_catalog.records.size() == 1 && title_catalog.records.front().name == "Discovered title");
    f.write("Named/Data/XML/a.xml", "synthetic");
    f.write("Named/modinfo.json", R"({"name":"Explicit main","steamdata":{"title":"Lower main title"}})");
    f.write("Named/variant-modinfo.json", R"({"steamdata":{"title":"Variant title"}})");
    title_input.manual_folders = {f.root / "Named"};
    const auto variant_catalog = discover(title_input);
    REQUIRE(variant_catalog.records.size() == 2);
    REQUIRE(variant_catalog.records[0].name == "Explicit main");
    REQUIRE(variant_catalog.records[1].name == "Variant title");
    REQUIRE(variant_catalog.records[1].metadata.member("variant_file"));
    f.write("Leaf/Data/XML/a.xml", "synthetic");
    f.write("Leaf/modinfo.json", R"({"name":"Main","version":"1.0.0","dependencies":[{"modtype":0,"identifier":"Base"}]})");
    f.write("Leaf/a-modinfo.json", R"({"name":"Variant A"})");
    f.write("Leaf/b-modinfo.json", R"({"name":"Variant B","dependencies":[]})");
    f.write("Leaf/broken-modinfo.json", "{");
    f.write("Leaf/start.cmd", "run STEAMMOD=10 MODPATH=Mods/Base");
    f.write("Leaf/nested/ignored-modinfo.json", R"({"name":"Ignored"})");
    DiscoveryInput input; input.manual_folders = {f.root / "Leaf"};
    const auto catalog = discover(input);
    REQUIRE(catalog.records.size() == 3 && catalog.records[0].name == "Main");
    REQUIRE(catalog.records[1].name == "Variant A" && catalog.records[2].name == "Variant B");
    REQUIRE(catalog.records[1].key.ends_with("#variant:a-modinfo.json"));
    REQUIRE(catalog.records[1].metadata.member("modinfo")->string_member("version") != nullptr);
    REQUIRE(catalog.records[0].has_warning(codes::malformed_modinfo));
    auto rows = catalog.records; rows.push_back(record("mods:Base"));
    REQUIRE(resolve_chain(rows[1].key, rows, {}).layers.back() == "mods:Base");
    REQUIRE(resolve_chain(rows[2].key, rows, {}).layers.size() == 1);
    REQUIRE(resolve_chain(rows[1].key, rows, {}).launchable);
    Catalog again = catalog; read_mod_metadata(again);
    REQUIRE(again.records.size() == 3);
    // EAWR-MODS-0011 is reported once per problem, also when the records are read a second time.
    const auto count_0011 = [](const ModRecord& r) {
        std::size_t n = 0;
        for (const auto& w : r.warnings) if (w.code == codes::malformed_modinfo) ++n;
        return n;
    };
    REQUIRE(count_0011(catalog.records[0]) == 1 && count_0011(again.records[0]) == 1);
    REQUIRE(catalog.records[0].warnings.front().message.find("could not be read") != std::string::npos
            && catalog.records[0].warnings.front().message.find("ask the mod author") != std::string::npos);
    // A Steam Workshop upload descriptor is no eaw.modinfo: no warning, no malformed shader policy.
    f.write("Upload/Data/XML/a.xml", "synthetic");
    f.write("Upload/modinfo.json",
            R"({"publishedfileid": "1", "contentfolder": "x", "previewfile": "x\\logo.jpg", "visibility": 0, "title": "Some title", "description": "", "metadata": "", "tags": ["FOC"]})");
    DiscoveryInput upload_input; upload_input.manual_folders = {f.root / "Upload"};
    auto upload = discover(upload_input);
    REQUIRE(upload.records.size() == 1 && upload.records[0].warnings.empty());
    REQUIRE(!upload.records[0].metadata.member("modinfo"));
    REQUIRE(shader_translation_policy(&upload.records[0]).translation_allowed());
    read_mod_metadata(upload);
    REQUIRE(upload.records.size() == 1 && upload.records[0].warnings.empty());
    // Descriptor keys plus one unknown key (for example a typo of "name") is a real modinfo: 0011 and fail closed.
    f.write("Upload3/Data/XML/a.xml", "synthetic");
    f.write("Upload3/modinfo.json", R"({"publishedfileid": "1", "title": "t", "nmae": "typo"})");
    upload_input.manual_folders = {f.root / "Upload3"};
    const auto typo = discover(upload_input);
    REQUIRE(count_0011(typo.records[0]) == 1);
    REQUIRE(!shader_translation_policy(&typo.records[0]).translation_allowed());
    // The same shape with a real modinfo field (name or dependencies) is not a descriptor.
    f.write("Upload2/Data/XML/a.xml", "synthetic");
    f.write("Upload2/modinfo.json", R"({"publishedfileid": "1", "title": "t", "dependencies": 5})");
    upload_input.manual_folders = {f.root / "Upload2"};
    REQUIRE(count_0011(discover(upload_input).records[0]) == 1);
    // #8964: a wrong-typed optional field costs only that field, with a warning naming it.
    f.write("Lenient/Data/XML/a.xml", "synthetic");
    f.write("Lenient/modinfo.json", R"({"name":"Lenient","version":7,"dependencies":[{"modtype":0,"identifier":"Base"}]})");
    input.manual_folders = {f.root / "Lenient"};
    const auto lenient = discover(input);
    REQUIRE(lenient.records.size() == 1 && lenient.records[0].name == "Lenient");
    REQUIRE(count_0011(lenient.records[0]) == 1 && lenient.records[0].warnings.front().message.find("\"version\"") != std::string::npos);
    REQUIRE(!lenient.records[0].metadata.member("modinfo")->member("version"));
    auto lenient_rows = lenient.records; lenient_rows.push_back(record("mods:Base"));
    REQUIRE(resolve_chain(lenient_rows[0].key, lenient_rows, {}).layers.back() == "mods:Base");
    // #8966: `custom` merges per key (spec III.3.2); the variant wins on a shared key; other properties still replace.
    f.write("Merge/Data/XML/a.xml", "synthetic");
    f.write("Merge/modinfo.json", R"({"name":"Main","custom":{"keep":1,"both":"main"},"summary":"s"})");
    f.write("Merge/v-modinfo.json", R"({"name":"Var","custom":{"both":"variant","extra":true}})");
    input.manual_folders = {f.root / "Merge"};
    const auto merged = discover(input);
    REQUIRE(merged.records.size() == 2);
    const auto* custom = merged.records[1].metadata.member("modinfo")->member("custom");
    REQUIRE(custom && custom->member("keep") && custom->member("extra") && custom->string_member("both") && *custom->string_member("both") == "variant");
    REQUIRE(*merged.records[0].metadata.member("modinfo")->member("custom")->string_member("both") == "main");
    REQUIRE(merged.records[1].metadata.member("modinfo")->string_member("summary") != nullptr);
    // Variant with bad optional fields: main's valid values stay, one 0011 per dropped field, the rest of the variant applies.
    f.write("VarBad/Data/XML/a.xml", "synthetic");
    f.write("VarBad/modinfo.json", R"({"name":"Main","version":"1.0.0","dependencies":[{"modtype":0,"identifier":"Base"}]})");
    f.write("VarBad/v-modinfo.json", R"({"name":"Var","dependencies":null,"version":3,"summary":"variant"})");
    input.manual_folders = {f.root / "VarBad"};
    const auto var_bad = discover(input);
    REQUIRE(var_bad.records.size() == 2);
    const auto* var_info = var_bad.records[1].metadata.member("modinfo");
    REQUIRE(var_info && var_info->member("dependencies") && var_info->string_member("version") && *var_info->string_member("version") == "1.0.0");
    REQUIRE(var_info->string_member("summary") && *var_info->string_member("summary") == "variant");
    REQUIRE(count_0011(var_bad.records[1]) == 2 && count_0011(var_bad.records[0]) == 2);
    auto var_rows = var_bad.records; var_rows.push_back(record("mods:Base"));
    REQUIRE(resolve_chain(var_rows[1].key, var_rows, {}).layers.back() == "mods:Base");
    // A dropped `dependencies` counts as absent, so the known-parents fallback applies.
    f.write("NoDeps/Data/XML/a.xml", "synthetic");
    f.write("NoDeps/modinfo.json", R"({"name":"NoDeps","dependencies":"Base"})");
    input.manual_folders = {f.root / "NoDeps"};
    const auto no_deps = discover(input);
    REQUIRE(count_0011(no_deps.records[0]) == 1 && !no_deps.records[0].metadata.member("modinfo")->member("dependencies"));
    auto no_deps_rows = no_deps.records; no_deps_rows.push_back(record("mods:Base"));
    REQUIRE(resolve_chain(no_deps_rows[0].key, no_deps_rows, {}, {{no_deps_rows[0].key, {"mods:Base"}}}).layers.back() == "mods:Base");
    // `custom` merges one level only (spec III.3.2: per key/value pair): a nested object is replaced by the variant's;
    // a main without `custom` just takes the variant's; a non-object variant `custom` replaces by reference.
    f.write("Deep/Data/XML/a.xml", "synthetic");
    f.write("Deep/modinfo.json", R"({"name":"Main","custom":{"nest":{"a":1,"b":2},"n":1}})");
    f.write("Deep/v-modinfo.json", R"({"name":"V1","custom":{"nest":{"a":9}}})");
    f.write("Deep/w-modinfo.json", R"({"name":"V2","custom":5})");
    input.manual_folders = {f.root / "Deep"};
    const auto deep = discover(input);
    REQUIRE(deep.records.size() == 3);
    const auto* nest = deep.records[1].metadata.member("modinfo")->member("custom")->member("nest");
    REQUIRE(nest && nest->member("a") && !nest->member("b") && deep.records[1].metadata.member("modinfo")->member("custom")->member("n"));
    REQUIRE(deep.records[2].metadata.member("modinfo")->member("custom")->kind != J::Kind::object);
    f.write("NoCustom/Data/XML/a.xml", "synthetic");
    f.write("NoCustom/modinfo.json", R"({"name":"Main"})");
    f.write("NoCustom/v-modinfo.json", R"({"name":"Var","custom":{"k":1}})");
    input.manual_folders = {f.root / "NoCustom"};
    const auto no_custom = discover(input);
    REQUIRE(no_custom.records.size() == 2 && no_custom.records[1].metadata.member("modinfo")->member("custom")->member("k"));
    f.write("Only/Data/a.txt", "synthetic");
    f.write("Only/v-modinfo.json", R"({"name":"Only variant"})");
    input.manual_folders = {f.root / "Only"};
    REQUIRE(discover(input).records.size() == 1 && discover(input).records[0].name == "Only variant");
    f.write("Bad/Data/a.txt", "synthetic"); f.write("Bad/modinfo.json", "{");
    f.write("Bad/v-modinfo.json", std::string(kMaxModText + 1, ' '));
    input.manual_folders = {f.root / "Bad"};
    const auto bad = discover(input);
    REQUIRE(bad.records.size() == 1 && bad.records[0].has_warning(codes::malformed_modinfo));
    REQUIRE(!steam::read_text_file(f.root / "Bad/v-modinfo.json", kMaxModText));
    // A broken Steam manifest cannot establish that a record-less parent is unlisted.
    f.write("Steam/steamapps/workshop/appworkshop_32470.acf", "\"AppWorkshop\" {");
    input.steam_libraries = {f.root / "Steam"};
    const auto unknown_catalog = discover(input);
    REQUIRE(warned(unknown_catalog.warnings, codes::workshop_manifest_unreadable));
    const auto unknown_parent = resolve_chain(unknown_catalog.records[0].key, unknown_catalog.records, {},
                                             {{unknown_catalog.records[0].key, {"workshop:999"}}});
    REQUIRE(has(unknown_parent, codes::parent_not_installed) && !unknown_parent.diagnostics.back().listed_by_steam.has_value());
    REQUIRE(unknown_parent.diagnostics.back().message.find("Steam listing is unknown") != std::string::npos);
    f.write("corruption/Data/XML/retail.xml", "synthetic"); f.write("corruption/Data/retail.meg", "synthetic");
    f.write("corruption/Data/other.txt", "irrelevant");
    const std::vector<std::string> retail{"XML/retail.xml", "retail.meg"};
    REQUIRE(detect_data_overwrite(f.root / "corruption", retail).empty());
    f.write("corruption/Data/XML/extra.XML", "synthetic");
    REQUIRE(warned(detect_data_overwrite(f.root / "corruption", retail), codes::data_overwrite));
    fs::remove(f.root / "corruption/Data/XML/extra.XML");
    f.write("corruption/Data/extra.MEG", "synthetic");
    REQUIRE(warned(detect_data_overwrite(f.root / "corruption", retail), codes::data_overwrite));
    REQUIRE(warned(detect_data_overwrite(f.root / "corruption", retail, 0), codes::scan_incomplete));
    REQUIRE(detect_data_overwrite(f.root / "missing", retail).empty());
    // Default discovery and metadata reads leave every file's size and timestamp unchanged.
    using Snapshot = std::map<std::string, std::tuple<std::uintmax_t, fs::file_time_type>>;
    auto snapshot = [&]() {
        Snapshot s;
        for (const auto& entry : fs::recursive_directory_iterator(f.root))
            s[entry.path().generic_string()] = {fs::is_directory(entry.path()) ? 0 : fs::file_size(entry.path()),
                                              fs::last_write_time(entry.path())};
        return s;
    };
    const auto writable = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
    for (const auto& entry : fs::recursive_directory_iterator(f.root)) if (entry.is_regular_file())
        fs::permissions(entry.path(), writable, fs::perm_options::remove);
    // Attribute setup can change directory times on NTFS. Observe only the reads between snapshots,
    // using fresh stat calls rather than directory_entry's cached timestamps (as in mods_tests.cpp).
    const auto before = snapshot();
    static_cast<void>(discover(input));
    input.manual_folders = {f.root / "Leaf"};
    REQUIRE(discover(input).records[1].name == "Variant A");
    static_cast<void>(detect_data_overwrite(f.root / "corruption", retail));
    const auto after = snapshot();
    for (const auto& [path, value] : before) {
        const auto found = after.find(path);
        if (found == after.end() || found->second != value) std::cerr << "read-only snapshot changed: " << path << '\n';
    }
    REQUIRE(before == after);
    for (const auto& entry : fs::recursive_directory_iterator(f.root)) if (entry.is_regular_file())
        fs::permissions(entry.path(), writable, fs::perm_options::add);
    // Variant references use the public name-qualified identity, while stored keys remain filename-stable.
    auto workshop = record("workshop:90"); workshop.name = "Synthetic variant";
    workshop.key += "#variant:v-modinfo.json";
    workshop.metadata = *steam::parse_json(R"({"variant_file":"v-modinfo.json"})");
    rows = {record("workshop:80", R"({"name":"Sub","dependencies":[{"modtype":1,"identifier":"90:Synthetic variant"}]})"), workshop};
    REQUIRE(resolve_chain("workshop:80", rows, {}).launchable);
}
// Number of JSON values below one value, itself included: what the kept metadata costs in memory.
std::size_t value_count(const J& value) {
    std::size_t count = 1;
    for (const auto& item : value.array) count += value_count(item);
    for (const auto& item : value.values) count += value_count(item);
    return count;
}
// A crafted mod: one modinfo.json of about 1 MB and many small variant files (#12519, #12520). Every check of the
// small case comes first, so a reader that copies the big file into each variant fails before the large case runs.
void large_modinfo() {
    Fixture f;
    f.write("Big/Data/XML/a.xml", "synthetic");
    std::string big = R"({"name":"Big","version":"1.2","dependencies":[{"modtype":0,"identifier":"Base"}],"custom":{"k":1},"x":[0)";
    while (big.size() < 1'000'000) big += ",0";
    f.write("Big/modinfo.json", big + "]}");
    const auto write_variant = [&](std::size_t i) {
        f.write("Big/v" + std::to_string(i) + "-modinfo.json", R"({"name":"V)" + std::to_string(i) + "\"}");
    };
    const auto count_0011 = [](const ModRecord& r) {
        return std::count_if(r.warnings.begin(), r.warnings.end(), [](const auto& w) { return w.code == codes::malformed_modinfo; });
    };
    const auto check = [&](const Catalog& catalog, std::size_t variants) {
        REQUIRE(catalog.records.size() == variants + 1);
        std::size_t values = 0, bytes = 0;
        for (const auto& r : catalog.records) {
            values += value_count(r.metadata);
            bytes += record_to_json(r).size();
            const auto* info = r.metadata.member("modinfo");
            REQUIRE(info && !info->member("x") && info->member("custom") && info->member("custom")->member("k"));
            REQUIRE(info->string_member("version") && *info->string_member("version") == "1.2" && info->member("dependencies"));
            REQUIRE(count_0011(r) == 1 && r.warnings.back().message.find("shortened") != std::string::npos);
            REQUIRE(r.warnings.back().message.starts_with("Big: "));
        }
        REQUIRE(values < 40 * catalog.records.size() && bytes < 4096 * catalog.records.size());
    };
    DiscoveryInput input; input.manual_folders = {f.root / "Big"}; input.walk_trees = false;
    for (std::size_t i = 0; i < 2; ++i) write_variant(i);
    auto catalog = discover(input);
    check(catalog, 2);
    read_mod_metadata(catalog);   // a second read adds neither records nor warnings
    check(catalog, 2);
    auto rows = catalog.records; rows.push_back(record("mods:Base"));
    REQUIRE(resolve_chain(rows[1].key, rows, {}).layers.back() == "mods:Base");
    // The largest folder the reader accepts: Data, modinfo.json and variant files only.
    const std::size_t most = kMaxModTopEntries - 2;
    for (std::size_t i = 2; i < most; ++i) write_variant(i);
    check(discover(input), most);

    // Big content in fields the format knows: every record stays inside the per-mod bound, the small fields survive.
    f.write("Big/modinfo.json", R"({"name":"Big","version":"1.2","summary":")" + std::string(200'000, 's') + R"(","custom":{"t":")"
            + std::string(700'000, 'c') + "\"}}");
    const auto known = discover(input);
    REQUIRE(known.records.size() == most + 1);
    std::size_t bytes = 0;
    for (const auto& r : known.records) {
        bytes += record_to_json(r).size();
        REQUIRE(r.metadata.member("modinfo")->string_member("version") && count_0011(r) == 1);
    }
    REQUIRE(bytes < 2 * kMaxModInfoTotalCost);

    // One problem per variant file: the list of warnings, which every record of the mod carries, stays short.
    for (std::size_t i = 0; i < most; ++i)
        f.write("Big/v" + std::to_string(i) + "-modinfo.json", R"({"name":"V","version":1})");
    const auto noisy = discover(input);
    REQUIRE(noisy.records.size() == most + 1);
    for (const auto& r : noisy.records) {
        REQUIRE(static_cast<std::size_t>(count_0011(r)) == kMaxModInfoWarnings + 2);   // plus "more" and "shortened"
        REQUIRE(r.warnings.back().message.find("shortened") != std::string::npos);
    }

    // A row built from a file of almost 1 MiB fits well into one 1 MiB line, whatever fills the file.
    const std::size_t fill = kMaxModText - 200;
    std::string keys = R"({"name":"Row","version":"1.2")", controls, parents = R"({"name":"Row","version":"1.2","dependencies":[)";
    for (std::size_t i = 0; keys.size() < fill; ++i) keys += ",\"k" + std::to_string(i) + "\":0";
    while (controls.size() + 6 < fill) controls += "\\u0001";
    while (parents.size() < fill) parents += R"({"modtype":0,"identifier":"B"},)";
    parents.pop_back();
    f.write("Row/Data/XML/a.xml", "synthetic");
    input.manual_folders = {f.root / "Row"};
    for (const auto& text : {keys + "}", R"({"name":"Row","version":"1.2","summary":")" + controls + "\"}", parents + "]}",
                             R"({"version":"1.2","steamdata":{"title":"Row","description":")" + std::string(fill, 'd') + "\"}}"}) {
        REQUIRE(text.size() <= kMaxModText);
        f.write("Row/modinfo.json", text);
        const auto row = discover(input);
        REQUIRE(row.records.size() == 1 && row.records[0].name == "Row" && record_to_json(row.records[0]).size() < kMaxModText / 2);
        const auto* info = row.records[0].metadata.member("modinfo");
        REQUIRE(info && info->string_member("version") && *info->string_member("version") == "1.2" && count_0011(row.records[0]) == 1);
        // The kept part is still a valid modinfo for the resolver.
        REQUIRE(info->string_member("name") && *info->string_member("name") == "Row");
    }
    // A very long name is cut between characters, and the cut name is the one that is kept.
    std::string longest;
    while (longest.size() < 900'000) longest += "\xE2\x82\xAC";
    f.write("Row/modinfo.json", "{\"name\":\"" + longest + "\"}");
    const auto cut = discover(input).records;
    REQUIRE(cut.size() == 1 && cut[0].name.size() <= kMaxModName && !cut[0].name.empty() && cut[0].name.size() % 3 == 0);
    REQUIRE(*cut[0].metadata.member("modinfo")->string_member("name") == cut[0].name && count_0011(cut[0]) == 1);
    // An ordinary file keeps every field, unknown ones too, without a warning.
    f.write("Row/modinfo.json", R"({"name":"Row","mine":[1,2],"summary":")" + std::string(20'000, 's') + "\"}");
    const auto ordinary = discover(input).records;
    REQUIRE(ordinary[0].warnings.empty() && ordinary[0].metadata.member("modinfo")->member("mine"));
    REQUIRE(ordinary[0].metadata.member("modinfo")->string_member("summary")->size() == 20'000);
}
}
void test_chains() {
    try { parsing(); resolution(); spec_resolution(); player_orders(); files(); large_modinfo(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; std::exit(1); }
}
