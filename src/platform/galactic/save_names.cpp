#include "save_names.hpp"

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <exception>
#include <map>
#include <span>
#include <string_view>

namespace eawr::platform {
namespace {
namespace ck = checkpoint;

void field(std::string& out, const std::string_view text) {
    for (unsigned shift = 0; shift < 32; shift += 8) out.push_back(static_cast<char>((text.size() >> shift) & 0xFFU));
    out.append(text);
}
void field(std::string& out, const data::XmlNode& node) {
    field(out, node.name); field(out, node.raw_text);
    field(out, std::to_string(node.attributes.size()));
    for (const auto& attribute : node.attributes) { field(out, attribute.name); field(out, attribute.value); }
    field(out, std::to_string(node.children.size()));
    for (const auto& child : node.children) field(out, child);
}

// The class and the fingerprint of every type's effective values.
void describe_types(const data::Catalog& shared, std::vector<ck::NamedType>& types) {
    const data::tag_trace::Unrecorded unrecorded; // reading a type for its name is not the campaign using its tags
    // An override set of its own resolves apart from the shared catalog, whose memory of resolved objects the game has let go.
    const auto catalog = data::with_overrides(shared, {});
    if (!catalog) return;
    std::string bytes;
    for (auto& row : types) {
        const auto object = catalog.value().resolve_shared(row.name, data::Category::game_object);
        if (!object) continue;
        row.name = object.value()->object_id; // as authored; some identity lists hold upper-case names
        row.object_class = object.value()->type_name;
        bytes.clear();
        field(bytes, row.object_class);
        for (const auto& value : object.value()->values) field(bytes, value.value);
        const auto digest = core::sha256(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
        std::copy_n(digest.begin(), row.fingerprint.size(), row.fingerprint.begin());
        catalog.value().release_resolved_objects();
    }
}

// Whether the original game has this program at this path: its own file wins there, or a mod ships a copy that differs in nothing
// that runs. A submod patch leaves the game's layer on the file it changes, but such a file has no place on disk.
bool original_game_script(const vfs::Vfs& files, const std::vector<vfs::AssetRecord>& rows, const ck::Digest& program) {
    for (const auto& row : rows) {
        if ((row.layer_id != "expansion" && row.layer_id != "base") || !files.read_location(row)) continue;
        if (&row == &rows.front()) return true;
        const auto bytes = files.open(row);
        if (bytes && script::program_digest(std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size())) == program)
            return true;
    }
    return false;
}
} // namespace

core::Result<ck::ScriptTextRecord> saved_script_texts(const vfs::Vfs& mounted, const std::span<const HostedScripts> scripts) {
    using Result = core::Result<ck::ScriptTextRecord>;
    // The mount itself: a multiplayer match reads through a view that refuses every file the match did not agree on. Nothing read
    // here reaches the simulation.
    const auto& files = mounted.display_files();
    std::map<std::string, ck::SavedScript> rows;
    for (const auto& [host, modules] : scripts) for (const auto& [path, script] : *modules) {
        const auto saved_host = static_cast<std::uint8_t>(host & ~ck::script_host_ai);
        if (saved_host == 0) continue;
        const auto program = script::program_digest(script);
        const auto [at, inserted] = rows.try_emplace(path);
        auto& row = at->second;
        row.hosts = static_cast<std::uint8_t>(row.hosts | saved_host);
        if (!inserted) {
            if (row.program == program) continue;
            core::Diagnostic problem;
            problem.code = std::string(ck::diagnostic_codes::section_invalid);
            problem.message = "script " + path + " has two contents";
            return Result::failure(std::move(problem));
        }
        row.path = path; row.program = program;
        const auto found = files.candidates(path);
        if (!found) return Result::failure(found.error()); // without its source nobody can say whose script it is
        if (original_game_script(files, found.value(), program)) row.origin = ck::ScriptTextOrigin::original_game;
        else if (script.compiled()) row.origin = ck::ScriptTextOrigin::compiled;
        else row.text = std::make_shared<const std::string>(script.bytes());
    }
    ck::ScriptTextRecord record;
    record.scripts.reserve(rows.size());
    for (auto& [path, row] : rows) { (void)path; record.scripts.push_back(std::move(row)); }
    return Result::success(std::move(record));
}

SaveNames::SaveNames(Source source, const campaign::CampaignSetupPlan& plan) : source_(std::move(source)) {
    std::map<sim::galactic::TypeId, ck::NamedType> types;
    const auto add = [&](const sim::galactic::TypeId id, const std::string& name, const ck::NamedTypeUse use) {
        const auto [at, inserted] = types.try_emplace(id, ck::NamedType{id, use, name, {}, {}});
        if (!inserted && !core::iequals(at->second.name, name) && problem_.empty())
            problem_ = "type number " + std::to_string(id) + " stands for both " + at->second.name + " and " + name;
    };
    for (const auto& binding : plan.type_bindings()) add(binding.id, binding.original_type, ck::NamedTypeUse::placed);
    // The planets' types follow the last bound type, one per planet in location order (WGS-92).
    auto next = plan.type_bindings().empty() ? sim::galactic::TypeId{} : plan.type_bindings().back().id;
    for (const auto& location : plan.locations()) if (location.planet) {
        add(++next, location.original_type, ck::NamedTypeUse::planet);
        record_.planets.push_back({location.planet->id, location.original_type});
    }
    for (const auto& [name, id] : source_.planet_types) add(id, name, ck::NamedTypeUse::planet);
    for (const auto* rows : {&source_.script_types, &source_.unused_types})
        for (const auto& [name, id] : *rows) add(id, name, ck::NamedTypeUse::unused);
    record_.types.reserve(types.size());
    for (auto& [id, row] : types) { (void)id; record_.types.push_back(std::move(row)); }

    const auto& routes = plan.galaxy().routes;
    const auto names = plan.route_names();
    if (routes.size() != names.size()) problem_ = "the campaign's routes and route names differ in number";
    else for (std::size_t i = 0; i < routes.size(); ++i) record_.routes.push_back({routes[i].id, names[i]});
    for (const auto& binding : plan.player_bindings())
        record_.factions.push_back({binding.player.player_id, binding.player.faction_id, binding.faction});
    const auto by_id = [](const auto& a, const auto& b) { return a.id < b.id; };
    std::sort(record_.planets.begin(), record_.planets.end(), by_id);
    std::sort(record_.routes.begin(), record_.routes.end(), by_id);
    std::sort(record_.factions.begin(), record_.factions.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
    record_.abilities = std::move(source_.abilities);
    source_.script_types = {}; source_.unused_types = {}; source_.planet_types = {};
}
SaveNames::SaveNames(const ck::NameRecord& record, std::optional<ck::ScriptTextRecord> texts) : record_(record), texts_(std::move(texts)) {}
SaveNames::~SaveNames() = default;

void SaveNames::make_names() const {
    try {
        if (source_.catalog) describe_types(*source_.catalog, record_.types);
        std::map<std::string, ck::NamedScript> scripts;
        for (const auto& [host, modules] : source_.scripts) for (const auto& [path, script] : *modules) {
            const auto program = script::program_digest(script);
            auto& row = scripts.try_emplace(path, ck::NamedScript{path, 0, program}).first->second;
            row.hosts = static_cast<std::uint8_t>(row.hosts | host);
            if (row.program != program && problem_.empty()) problem_ = "script " + path + " has two contents";
        }
        for (auto& [path, row] : scripts) { (void)path; record_.scripts.push_back(std::move(row)); }
        if (problem_.empty()) {
            auto encoded = ck::encode_name_record(record_);
            if (encoded) section_ = std::make_shared<const ck::Section>(std::move(encoded).value());
            else problem_ = encoded.error().message;
        }
    } catch (const std::exception& error) { problem_ = error.what(); }
    if (!section_) core::degradation::record("EAWR-SAVE-0106", core::degradation::campaign_source(), "save name record",
        "saves of this campaign carry no name list and cannot be updated to other mod files: " + problem_);
}

void SaveNames::make_script_texts() const {
    std::string problem;
    try {
        if (source_.files) {
            auto read = saved_script_texts(*source_.files, source_.scripts);
            if (read) texts_ = std::move(read).value();
            else problem = read.error().message;
        }
        if (!texts_ && problem.empty()) return; // no installed files: there is nothing to record
        if (texts_) {
            if (const auto left_out = ck::apply_script_text_limits(*texts_))
                core::degradation::record("EAWR-SAVE-0107", core::degradation::campaign_source(), "save script texts",
                    std::to_string(left_out) + " mod scripts are over the size limit; saves of this campaign name them without their text");
            auto encoded = ck::encode_script_text_record(*texts_);
            if (encoded) script_texts_ = std::make_shared<const ck::Section>(std::move(encoded).value());
            else problem = encoded.error().message;
        }
    } catch (const std::exception& error) { problem = error.what(); }
    if (!script_texts_) core::degradation::record("EAWR-SAVE-0107", core::degradation::campaign_source(), "save script texts",
        "saves of this campaign carry no script texts; a running script cannot finish after a mod update changes it: " + problem);
}

void SaveNames::make() const {
    if (made_) return;
    made_ = true;
    make_names();
    make_script_texts();
    source_ = {}; record_ = {}; texts_.reset();
}

std::shared_ptr<const ck::Section> SaveNames::section() const noexcept {
    try {
        const std::lock_guard lock(mutex_);
        make();
        return section_;
    } catch (...) { return nullptr; }
}
std::shared_ptr<const ck::Section> SaveNames::script_texts() const noexcept {
    try {
        const std::lock_guard lock(mutex_);
        make();
        return script_texts_;
    } catch (...) { return nullptr; }
}

} // namespace eawr::platform
