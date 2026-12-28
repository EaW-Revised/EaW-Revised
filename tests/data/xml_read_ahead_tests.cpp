// #7369: registry includes are read, hashed and parsed on several threads and merged in registry order. Everything a load
// returns has to be the same for every thread count.
#include "eawr/core/load_profile.hpp"
#include "eawr/core/prepared_content.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"
#include "xml_read_ahead.hpp"
#include "../support/temp_dir.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
namespace data = eawr::data;
namespace lp = eawr::core::load_profile;

namespace {
int failures = 0;
void expect(const bool condition, const std::string& message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}

void write(const fs::path& path, const std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

struct TempTree {
    fs::path root = fs::temp_directory_path() / ("eawr-xml-read-ahead-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ~TempTree() { eawr::testing::remove_temp_directory(root); }
};

constexpr int object_files = 120;

void write_tree(const fs::path& xml) {
    std::string list = "<Game_Object_Files>\n";
    for (int i = 0; i < object_files; ++i) {
        const auto number = std::to_string(i);
        list += "<File>objects-" + number + ".xml</File>\n";
        if (i % 10 == 3) list += "<File>missing-" + number + ".xml</File>\n";
        if (i % 25 == 7) list += "<File>objects-2.xml</File>\n"; // a repeated include
        // Every file defines SHARED, so the winner depends on the merge order. Sizes differ, so files finish out of order.
        std::string text = "<Objects><SpaceUnit Name=\"SHARED\"><Tactical_Health>" + number + "</Tactical_Health></SpaceUnit>";
        for (int unit = 0; unit < (i * 37) % 60; ++unit)
            text += "\n<SpaceUnit Name=\"UNIT_" + number + '_' + std::to_string(unit) + "\"><Tactical_Health>5</Tactical_Health>"
                "<Not_A_Known_Tag attr=\"1\">x</Not_A_Known_Tag></SpaceUnit>";
        text += i % 15 == 4 ? "<Broken></Objects>" : "</Objects>";
        if (i % 15 == 9) text = "<?xmlversion=\"1.0\"?>" + text; // accepted with a note
        write(xml / ("objects-" + number + ".xml"), text);
    }
    write(xml / "GameObjectFiles.xml", list + "</Game_Object_Files>");
    write(xml / "HardpointDataFiles.xml", "<Hard_Point_Files><File>hardpoints-a.xml</File><File>unreadable.xml</File>"
        "<File>hardpoints-b.xml</File></Hard_Point_Files>");
    write(xml / "hardpoints-a.xml", "<HardPoints><HardPoint Name=\"HP\"><Damage>1</Damage></HardPoint></HardPoints>");
    write(xml / "unreadable.xml", "<HardPoints/>");
    write(xml / "hardpoints-b.xml", "<HardPoints><HardPoint Name=\"HP\"><Damage>2</Damage></HardPoint></HardPoints>");
    write(xml / "FactionFiles.xml", "<Faction_Files/>");
    write(xml / "CampaignFiles.xml", "<Campaign_Files><File>campaigns.xml</File></Campaign_Files>");
    write(xml / "campaigns.xml", "<Campaigns><Campaign Name=\"CAMPAIGN_A\"/></Campaigns>");
    // A repeat in the primary list is loaded again; an addition that is already loaded is skipped.
    write(xml / "SFXEventFiles.xml", "<SFXEvent_Files><File>sfx-a.xml</File><File>sfx-a.xml</File></SFXEvent_Files>");
    write(xml / "SFXEventFilesAdditions.xml",
        "<SFXEvent_Files><File>sfx-a.xml</File><File>sfx-b.xml</File><File>sfx-b.xml</File></SFXEvent_Files>");
    write(xml / "sfx-a.xml", "<SFXEvents><SFXEvent Name=\"SFX_A\"/></SFXEvents>");
    write(xml / "sfx-b.xml", "<SFXEvents><SFXEvent Name=\"SFX_B\"/></SFXEvents>");
}

std::string text_of(const eawr::data::SourceLocation& source) {
    return std::string(source.logical_path) + '|' + std::string(source.source_id) + '|' + std::string(source.layer_id) + '|'
        + std::to_string(source.line) + ':' + std::to_string(source.column);
}

void add_node(std::vector<std::string>& lines, const data::XmlNode& node) {
    lines.push_back("node " + std::string(node.name) + '=' + std::string(node.raw_text) + ' ' + text_of(node.source));
    for (const auto& attribute : node.attributes)
        lines.push_back("attribute " + std::string(attribute.name) + '=' + std::string(attribute.value) + ' ' + text_of(attribute.source));
    for (const auto& child : node.children) add_node(lines, child);
}

// Every ordered part of a load result, one line each.
std::vector<std::string> lines_of(const data::LoadResult& loaded) {
    std::vector<std::string> lines;
    for (const auto& definition : loaded.catalog.definitions()) {
        lines.push_back("definition " + definition.id + ' ' + std::to_string(static_cast<int>(definition.category)) + ' '
            + std::to_string(definition.registry_order) + ' ' + std::to_string(definition.definition_order)
            + (definition.winner ? " winner" : ""));
        add_node(lines, definition.root);
    }
    for (const auto& file : loaded.catalog.registry_files())
        lines.push_back("file " + file.included_path + ' ' + std::to_string(file.include_order) + ' ' + file.outcome + ' '
            + file.input_sha256.value_or("-") + ' ' + (file.source ? text_of(*file.source) : "-"));
    for (const auto& root : loaded.catalog.registry_roots())
        lines.push_back("root " + root.registry_path + ' ' + root.outcome + ' ' + root.input_sha256.value_or("-"));
    for (const auto& file : loaded.catalog.physical_inventory())
        lines.push_back("inventory " + file.record.canonical_path + ' ' + file.outcome.value_or("-")
            + (file.active_registry_file ? " active" : "") + (file.parsed ? " parsed" : ""));
    for (const auto& diagnostic : loaded.diagnostics)
        lines.push_back("diagnostic " + std::to_string(static_cast<int>(diagnostic.severity)) + ' '
            + eawr::core::format_diagnostic(diagnostic));
    lines.push_back("health " + data::describe_load_health(loaded.health) + ' '
        + (loaded.health.fatal ? eawr::core::format_diagnostic(*loaded.health.fatal) : "-"));
    return lines;
}

data::LoadOptions with_threads(const unsigned threads, const bool parallel_reads) {
    data::LoadOptions options;
    options.xml_threads = threads;
    options.parallel_reads = parallel_reads;
    return options;
}
} // namespace

int main() {
    const TempTree tree;
    write_tree(tree.root / "XML");
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the fixture mounts");
    if (!mounted) return 1;
    fs::remove(tree.root / "XML" / "unreadable.xml"); // mounted, and gone when it is read

    const auto serial = data::load_catalog(mounted.value(), data::Profile::eaw, with_threads(1, false));
    expect(static_cast<bool>(serial), "the serial load works");
    if (!serial) return 1;
    const auto wanted = lines_of(serial.value());
    const auto& health = serial.value().health;
    expect(health.include_missing == 12 && health.include_failed == 9 && health.hardpoint_include_failed == 1 && health.fatal,
        "the fixture has missing, broken and unreadable includes: " + data::describe_load_health(health));
    for (const unsigned threads : {2U, 4U, 8U}) {
        for (const bool parallel_reads : {false, true}) {
            const auto name = std::to_string(threads) + " threads" + (parallel_reads ? ", parallel reads" : "");
            const auto loaded = data::load_catalog(mounted.value(), data::Profile::eaw, with_threads(threads, parallel_reads));
            expect(static_cast<bool>(loaded), name + ": loads");
            if (!loaded) continue;
            const auto lines = lines_of(loaded.value());
            const auto differs = std::mismatch(wanted.begin(), wanted.end(), lines.begin(), lines.end());
            expect(lines == wanted, name + ": same catalog, first difference at "
                + (differs.first == wanted.end() ? std::string("the end") : *differs.first));
            expect(loaded.value().notes == serial.value().notes, name + ": same load notes");
        }
    }

    // A content contract records the same reads whatever thread count is asked for.
    const auto shared = std::make_shared<const eawr::vfs::Vfs>(std::move(mounted.value()));
    const auto receipts = [&](const unsigned threads) {
        std::vector<std::string> result;
        auto view = eawr::vfs::Vfs::preparation_view(shared, {});
        if (!view) return result;
        const auto loaded = data::load_catalog(view.value(), data::Profile::eaw, with_threads(threads, true));
        const auto sealed = view.value().seal_content();
        if (loaded && sealed)
            for (const auto& input : sealed.value()) result.push_back(input.logical_path + ' ' + input.sha256);
        return result;
    };
    const auto serial_receipts = receipts(1);
    expect(!serial_receipts.empty() && receipts(8) == serial_receipts, "a content contract holds the same files");

    // Helper threads do parse, and their timings reach the caller's recording. One load can finish before a helper gets
    // a processor on a busy machine, so several are allowed.
    bool helped = false;
    for (int attempt = 0; attempt < 20 && !helped; ++attempt) {
        lp::Recording recording;
        lp::active = &recording;
        const auto loaded = data::load_catalog(*shared, data::Profile::eaw, with_threads(4, true));
        lp::active = nullptr;
        const auto entries = loaded ? loaded.value().catalog.registry_files().size() : 0;
        const auto calls = [&](const lp::Phase phase) { return recording.costs[static_cast<std::size_t>(phase)].calls; };
        expect(calls(lp::Phase::xml_include_read) == entries, "every include read is recorded once");
        expect(calls(lp::Phase::xml_input_hash) == entries - 13, "every file that was read is hashed once"); // 12 missing, 1 unreadable
        const auto& repeated = recording.file("data/xml/objects-2.xml");
        expect(repeated.requests == 6 && repeated.bytes == fs::file_size(tree.root / "XML" / "objects-2.xml"),
            "a repeated include keeps its size");
        const auto& threads = recording.threads[static_cast<std::size_t>(lp::Phase::xml_input_hash)];
        helped = std::any_of(threads.begin(), threads.end(), [](const auto token) { return token != lp::current_thread_token(); });
    }
    expect(helped, "helper threads prepare includes");

    // Taking only a part of the list and leaving stops the helpers.
    for (const bool parallel_reads : {false, true}) {
        data::XmlReadAhead ahead(*shared, {"data/xml/objects-0.xml", "data/xml/none.xml", "data/xml/objects-1.xml",
            "data/xml/objects-2.xml", "data/xml/objects-3.xml"}, 4, parallel_reads);
        const auto first = ahead.take();
        const auto second = ahead.take();
        expect(first.record && first.record.value().canonical_path == "data/xml/objects-0.xml" && first.document && *first.document
            && first.sha256.size() == 64, "the first file is prepared");
        expect(!second.bytes && !second.document && second.sha256.empty(), "a missing file is reported in its place");
    }
    if (failures == 0) std::cout << "xml read-ahead contracts passed\n";
    return failures == 0 ? 0 : 1;
}
