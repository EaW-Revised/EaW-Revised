#include "eawr/presentation/shader_activation_mods.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/scene/checked_effects.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/mods/chain.hpp"
#include "eawr/core/sha256.hpp"
#include "../../support/compiled_effect.hpp"
#include "../../support/temp_dir.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace eawr;
namespace shader_runtime = eawr::presentation::shader_runtime;
using namespace presentation::shader_activation;
#define REQUIRE(x) do { if (!(x)) throw std::runtime_error("snapshot line " + std::to_string(__LINE__) + ": " #x); } while(false)
struct Folder {
    std::filesystem::path root = std::filesystem::temp_directory_path() /
        ("eawr-activation-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ~Folder() { testing::remove_temp_directory(root); }
    void write(std::string_view layer, std::string_view file, std::string_view text) {
        const auto path = root / layer / "art" / file;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary); out << text; REQUIRE(out.good());
    }
    vfs::Vfs mount() {
        for (const auto* layer : {"child", "parent", "retail"}) std::filesystem::create_directories(root / layer);
        const std::array mounts{vfs::MountSpec{"child", root / "child", "data", {}},
            vfs::MountSpec{"parent", root / "parent", "data", {}}, vfs::MountSpec{"retail", root / "retail", "data", {}}};
        auto mounted = vfs::Vfs::mount(mounts); REQUIRE(mounted); return std::move(mounted).value();
    }
};
mods::ModRecord record(std::string_view json) {
    const auto info = mods::parse_modinfo(json); REQUIRE(info);
    mods::ModRecord result; result.key = "parent";
    result.metadata.kind = mods::steam::JsonValue::Kind::object;
    result.metadata.keys = {"modinfo"}; result.metadata.values = {info->metadata}; return result;
}
struct Payload final : Artifact {};
presentation::shader_cache::Identity base_identity() {
    presentation::shader_cache::Identity result;
    result.package_sha256 = result.capability_manifest = result.options_manifest_sha256 = std::string(64, 'a');
    for (auto* field : {&result.compiler_abi, &result.resolver_policy, &result.translator,
         &result.binding_policy, &result.state_policy, &result.admission_policy,
         &result.shader_abi, &result.language, &result.platform, &result.architecture})
        *field = "invented-1";
    return result;
}
shader_runtime::Digest digest(std::span<const std::byte> bytes) {
    const auto computed = core::sha256({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
    shader_runtime::Digest result{};
    for (std::size_t i = 0; i < computed.size(); ++i) result[i] = static_cast<std::byte>(computed[i]);
    return result;
}
void effective_inventory_and_policies() {
    Folder folder;
    folder.write("parent", "parent-only.fxo", "parent");
    folder.write("parent", "overridden.fxo", "parent"); folder.write("child", "overridden.fxo", "child");
    folder.write("parent", "both.fxo", "compiled"); folder.write("child", "both.fx", "source");
    folder.write("child", "source-only.fx", "source"); folder.write("retail", "retail.fxo", "retail");
    folder.write("retail", "ignored.fx", "unused retail source");
    auto mounted = folder.mount();
    auto parent = record(R"({"name":"Invented","shader_translation":false})");
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}, contributor_policy("parent", parent), LayerPolicy{"retail", false, Policy::allowed}};
    const std::array reachable{std::string("DATA/ART/BOTH"), std::string("data/art/missing")};
    Cancellation cancellation;
    auto captured = capture(mounted, "chain", layers, reachable,
        [](auto) { return "same-name"; }, {}, cancellation);
    REQUIRE(captured);
    auto& snapshot = captured.value();
    REQUIRE(snapshot.compiled_inventory == 4 && snapshot.source_inventory == 1 && snapshot.reachable == 2);
    REQUIRE(snapshot.inputs.size() == 6);
    folder.write("child", "overridden.fxo", "edited");
    std::size_t prepared = 0;
    Operations operations{[&](const Input& input, const Cancellation&) {
        ++prepared; REQUIRE(input.layer == "child" || input.layer == "retail");
        if (input.layer == "child") REQUIRE(input.bytes.size() == 5 && input.bytes[0] == std::byte{'c'});
        return Prepared{std::make_shared<Payload>(), {{0, 0}}, {}};
    }, [](const Input&, const Prepared&, Variant, const Cancellation&) { return Admitted{std::make_shared<Payload>(), {}}; }};
    Publisher publisher;
    Job job(publisher.begin(), snapshot.chain_identity, std::move(snapshot.inputs), operations);
    job.step(100); REQUIRE(job.progress().state == State::complete && prepared == 2);
    const auto completed = complete(publisher, job, {64, 128, 64, 64, 4096, 65536});
    REQUIRE(completed && completed->report.note && completed->report.note->details_available);
    REQUIRE(completed->report.counts.routes[0] == 2 && completed->report.counts.routes[1] == 3 && completed->report.counts.routes[3] == 1);
    REQUIRE(completed->report.details.find("opted_out") != std::string::npos);
    REQUIRE(completed->report.details.find("source_effect") != std::string::npos);
    REQUIRE(!complete(publisher, job, {64, 128, 64, 64, 4096, 65536}));
    // Content changed after capture cannot change the owned job snapshot.
    folder.write("child", "overridden.fxo", "edited");
    const auto active = publisher.active();
    const auto& effect = active->effects[2];
    REQUIRE(effect.input.effect == "data/art/overridden");
    REQUIRE(effect.input.bytes.empty() && !effect.input.context);
    parent = record(R"({"name":"Invented","shader_translation":"false"})");
    REQUIRE(contributor_policy("parent", parent).policy == Policy::malformed);
    auto invalid_layers = layers; invalid_layers[0].layer = "parent";
    REQUIRE(!capture(mounted, "chain", invalid_layers, {}, {}, {}, cancellation));
    REQUIRE(!capture(mounted, "chain", std::span(layers).first(1), {}, {}, {}, cancellation));
}
void source_closure_and_failures() {
    Folder folder; folder.write("child", "source.fx", "source");
    auto mounted = folder.mount(); Cancellation cancellation;
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}};
    std::size_t frozen = 0;
    auto freezer = [&](const vfs::AssetRecord& selected, const Cancellation&) {
        ++frozen;
        auto bytes = mounted.open(selected); REQUIRE(bytes);
        shader_runtime::PreprocessedSource source;
        source.expanded = bytes.value(); source.expanded_sha256 = digest(source.expanded);
        source.dependencies.push_back({assets::source_from(selected), digest(bytes.value())});
        return shader_runtime::SourcePreparation{std::move(source), {}, 1, 1};
    };
    auto captured = capture(mounted, "chain", layers, {}, {}, freezer, cancellation); REQUIRE(captured && frozen == 1);
    auto snapshot = std::move(captured).value();
    const auto source = std::dynamic_pointer_cast<const SourceSnapshot>(snapshot.inputs[0].context);
    REQUIRE(source && source->source.expanded.size() == 6);
    folder.write("child", "source.fx", "edited");
    REQUIRE(source->source.expanded[0] == std::byte{'s'});
    auto broken = [&](const vfs::AssetRecord& selected, const Cancellation& token) {
        auto result = freezer(selected, token); result.source->dependencies[0].sha256 = {}; return result;
    };
    auto failed = capture(mounted, "chain", layers, {}, {}, broken, cancellation); REQUIRE(failed);
    REQUIRE(failed.value().inputs[0].snapshot_failure && failed.value().inputs[0].bytes.empty());
    REQUIRE(failed.value().inputs[0].snapshot_failure->stage == report::FailureStage::preprocess);
    std::size_t called = 0;
    Operations operations{[&](const Input&, const Cancellation&) { ++called; return Prepared{}; }, {}};
    Job job(1, "chain", std::move(failed.value().inputs), operations); job.step(100);
    REQUIRE(job.progress().state == State::complete && called == 0);
    REQUIRE(job.result()->effects[0].fallback == report::Route::surface_omitted);
    auto caps = SnapshotLimits{}; caps.job.input_bytes = 1;
    auto budget = capture(mounted, "chain", layers, {}, {}, freezer, cancellation, caps); REQUIRE(budget);
    REQUIRE(budget.value().inputs[0].snapshot_failure->reason == report::Reason::budget_exceeded);
    caps = {}; caps.inventory_entries = 0;
    REQUIRE(!capture(mounted, "chain", layers, {}, {}, freezer, cancellation, caps));
    const auto blocked = std::array{LayerPolicy{"child", true, Policy::opted_out}};
    const auto before = frozen;
    auto opted_out = capture(mounted, "chain", blocked, {}, {}, freezer, cancellation); REQUIRE(opted_out);
    REQUIRE(frozen == before && !opted_out.value().inputs[0].context);
    cancellation.requested.store(true);
    REQUIRE(!capture(mounted, "chain", layers, {}, {}, freezer, cancellation));
}
// SAC-13: a restricted inventory reads, preprocesses and prepares the named effects only; an empty one does no work at all.
void restricted_inventory() {
    Folder folder;
    folder.write("retail", "drawn.fxo", "has an adapter"); folder.write("retail", "gap.fxo", "gap");
    folder.write("child", "source.fx", "source gap"); folder.write("child", "other.fx", "other source");
    auto mounted = folder.mount(); Cancellation cancellation;
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}, LayerPolicy{"parent", true, Policy::allowed}, LayerPolicy{"retail", false, Policy::allowed}};
    std::size_t frozen = 0, prepared = 0;
    const auto freezer = [&](const vfs::AssetRecord&, const Cancellation&) { ++frozen; return shader_runtime::SourcePreparation{}; };
    const Operations operations{[&](const Input&, const Cancellation&) { ++prepared; return Prepared{}; }, {}};
    const std::vector<std::string> none, some{"data/art/absent", "data/art/gap", "data/art/source"};
    auto empty = capture(mounted, "chain", layers, {}, {}, freezer, cancellation, {}, {}, &none); REQUIRE(empty);
    REQUIRE(empty.value().inputs.empty() && empty.value().input_bytes == 0 && empty.value().source_opens == 0 && frozen == 0);
    Job idle(1, "chain", std::move(empty.value().inputs), operations, {}, true, {"meshgloss", "meshalpha"}); idle.step(100);
    REQUIRE(idle.progress().state == State::complete && idle.progress().work == 0 && prepared == 0);
    REQUIRE(idle.result() && idle.result()->gaps_only && idle.result()->effects.empty());
    REQUIRE(idle.result()->unchecked == std::vector<std::string>({"meshalpha", "meshgloss"})); // CEV-07: sorted for the look-up
    auto restricted = capture(mounted, "chain", layers, {}, {}, freezer, cancellation, {}, {}, &some); REQUIRE(restricted);
    REQUIRE(restricted.value().inputs.size() == 2 && frozen == 1);
    REQUIRE(restricted.value().inputs[0].effect == "data/art/gap" && restricted.value().inputs[1].effect == "data/art/source");
    Job job(2, "chain", std::move(restricted.value().inputs), operations, {}, true); job.step(100);
    REQUIRE(prepared == 1); // the source form failed to preprocess in this fixture and keeps its typed refusal
    auto every = capture(mounted, "chain", layers, {}, {}, freezer, cancellation); REQUIRE(every);
    REQUIRE(every.value().inputs.size() == 4 && frozen == 3);
    Job all(3, "chain", std::move(every.value().inputs), operations); all.step(100);
    REQUIRE(all.result() && !all.result()->gaps_only);
}
// SAC-22: without a preprocessor an effect that exists only as source is refused unread, and one line names all of them.
void source_only_effects() {
    Folder folder; folder.write("child", "source.fx", "source"); folder.write("child", "both.fx", "source"); folder.write("child", "both.fxo", "compiled");
    auto mounted = folder.mount(); Cancellation cancellation;
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}};
    auto captured = capture(mounted, "chain", layers, {}, {}, {}, cancellation); REQUIRE(captured);
    auto& snapshot = captured.value();
    REQUIRE(snapshot.inputs.size() == 2 && !snapshot.inputs[0].snapshot_failure && snapshot.source_opens == 0 && snapshot.input_bytes == 8);
    REQUIRE(snapshot.inputs[1].snapshot_failure->reason == report::Reason::source_effect && snapshot.inputs[1].bytes.empty() && snapshot.inputs[1].sha256.empty());
    const auto notes = capture_notes(snapshot);
    REQUIRE(notes.size() == 1 && notes[0] == "1 effect(s) exist only as source text and are not translated: data/art/source");
    std::size_t prepared = 0;
    Job job(1, "chain", std::move(snapshot.inputs), {[&](const Input&, const Cancellation&) { ++prepared; return Prepared{}; }, {}}); job.step(100);
    REQUIRE(prepared == 1 && job.result()->effects[1].fallback == report::Route::surface_omitted);
    Snapshot many;
    for (std::size_t i = 0; i < 10; ++i) {
        Input input; input.effect = "line\n" + std::to_string(i);
        input.snapshot_failure = Diagnostic{report::FailureStage::selection, i == 0 ? report::Reason::failed_before : report::Reason::source_effect};
        many.inputs.push_back(std::move(input));
    }
    const auto lines = capture_notes(many);
    REQUIRE(lines.size() == 2 && lines[0].starts_with("line\\x0a0 is not translated: ") && lines[1].ends_with("line\\x0a8 and 1 more"));
    for (const auto& line : lines) REQUIRE(line.find('\n') == std::string::npos);
}
// SAC-23: an effect that ended a start is refused unread by the translator; every other one is marked while the graphics driver has it,
// and never while the translator works.
void guarded_work() {
    Folder folder; folder.write("child", "bad.fxo", "bad"); folder.write("child", "good.fxo", "good"); folder.write("child", "source.fx", "source");
    auto mounted = folder.mount(); Cancellation cancellation;
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}};
    int held = 0, begun = 0;
    Guard guard;
    guard.failed_before = [](const Input& input) { REQUIRE(input.sha256.size() == 64); return input.bytes.size() == 3; };
    guard.running = [&](const Input&) { ++held; ++begun; return std::shared_ptr<void>(static_cast<void*>(&held), [&held](void*) { --held; }); };
    const auto freezer = [&](const vfs::AssetRecord&, const Cancellation&) { REQUIRE(held == 0); return shader_runtime::SourcePreparation{}; };
    auto captured = capture(mounted, "chain", layers, {}, {}, freezer, cancellation, {}, {}, nullptr, guard); REQUIRE(captured);
    REQUIRE(held == 0 && begun == 0);
    const auto& bad = captured.value().inputs[0];
    REQUIRE(bad.effect == "data/art/bad" && bad.snapshot_failure->reason == report::Reason::failed_before && bad.bytes.empty());
    REQUIRE(capture_notes(captured.value()).size() == 1);
    std::size_t prepared = 0, admitted = 0;
    const Operations inner{[&](const Input&, const Cancellation&) { ++prepared; REQUIRE(held == 0); return Prepared{std::make_shared<Payload>(), {{0, 0}, {1, 0}}, {}}; },
        [&](const Input&, const Prepared&, Variant, const Cancellation&) { ++admitted; REQUIRE(held == 1); return Admitted{std::make_shared<Payload>(), {}}; }};
    Job job(1, "chain", captured.value().inputs, guarded_operations(inner, guard));
    while (job.progress().state == State::running) { job.step(1); REQUIRE(held == 0); }
    REQUIRE(job.result() && prepared == 1 && admitted == 2 && begun == 2);
    // SAC-42: with several at the same time one common marker stands from the first admission to the last confirmation; one at a
    // time, the effect's own marker stands until its confirmation.
    int common = 0, commons = 0;
    guard.together = [&] { ++common; ++commons; return std::shared_ptr<void>(static_cast<void*>(&common), [&common](void*) { --common; }); };
    for (const std::size_t together : {std::size_t{1}, std::size_t{4}}) {
        const bool several = together > 1U;
        auto two_steps = inner; two_steps.together = together; commons = 0;
        two_steps.admit = [&](const Input&, const Prepared&, Variant, const Cancellation&) {
            REQUIRE(several ? held == 0 && common == 1 : held == 1 && common == 0);
            return Admitted{std::make_shared<Payload>(), {}};
        };
        two_steps.confirm = [&](const Input&, const Artifact&, const Cancellation&) {
            REQUIRE(several ? held == 0 && common == 1 : held == 1 && common == 0);
            return std::vector<Diagnostic>{};
        };
        Job begun_first(3, "chain", captured.value().inputs, guarded_operations(two_steps, guard));
        while (begun_first.progress().state == State::running) begun_first.step(1);
        REQUIRE(begun_first.result() && held == 0 && common == 0 && commons == (several ? 1 : 0));
        {
            Job left(4, "chain", captured.value().inputs, guarded_operations(two_steps, guard));
            left.step(2); // the refused effect, then the preparation: nothing is at work between two steps, so nothing is marked
            REQUIRE(held + common == 0);
            left.step(1); // begins the first program
            REQUIRE(held + common == 1);
        }
        REQUIRE(held + common == 0); // a load that is given up leaves no marker
    }
    const Operations throwing{inner.prepare, [&](const Input&, const Prepared&, Variant, const Cancellation&) -> Admitted {
        REQUIRE(held == 1); throw std::runtime_error("invented"); }};
    Job failed(2, "chain", captured.value().inputs, guarded_operations(throwing, guard)); failed.step(100);
    REQUIRE(failed.progress().state == State::failed && held == 0); // an error the program survives leaves no marker
}
// SAC-42: the effect that is prepared while begun programs are at the graphics driver has no marker of its own.
void prepared_beside_begun_ones() {
    Folder folder; folder.write("child", "first.fxo", "first"); folder.write("child", "second.fxo", "second");
    auto mounted = folder.mount(); Cancellation cancellation;
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}};
    int own = 0, common = 0, prepared = 0;
    const auto marker = [](int& count) { ++count; return std::shared_ptr<void>(static_cast<void*>(&count), [&count](void*) { --count; }); };
    Guard guard;
    guard.running = [&](const Input&) { return marker(own); };
    guard.together = [&] { return marker(common); };
    auto captured = capture(mounted, "chain", layers, {}, {}, {}, cancellation, {}, {}, nullptr, guard); REQUIRE(captured);
    Operations inner{[&](const Input&, const Cancellation&) {
            REQUIRE(own == 0 && common == prepared);
            ++prepared; return Prepared{std::make_shared<Payload>(), {{0, 0}}, {}};
        }, [&](const Input&, const Prepared&, Variant, const Cancellation&) { REQUIRE(own == 0 && common == 1); return Admitted{std::make_shared<Payload>(), {}}; }};
    inner.together = 4U;
    inner.confirm = [&](const Input&, const Artifact&, const Cancellation&) { REQUIRE(own == 0 && common == 1); return std::vector<Diagnostic>{}; };
    Job job(1, "chain", captured.value().inputs, guarded_operations(inner, guard));
    while (job.progress().state == State::running) job.step(1);
    REQUIRE(job.result() && job.progress().admitted == 2U && prepared == 2 && own == 0 && common == 0);
}
void cache_identity_controls() {
    Folder folder; folder.write("child", "invented.fxo", "synthetic compiled content");
    auto mounted = folder.mount(); Cancellation cancellation;
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}};
    auto identity = [](const Input&) { return std::optional(base_identity()); };
    auto captured = capture(mounted, "chain", layers, {}, {}, {}, cancellation, {}, identity); REQUIRE(captured);
    const auto& selected = captured.value().inputs[0]; REQUIRE(selected.cache_key);
    auto changed = base_identity(); changed.macros = {{"invented", "changed"}};
    const auto changed_key = activation_key(selected, changed); REQUIRE(changed_key);
    REQUIRE(changed_key->sha256 != selected.cache_key->sha256);
    auto different_layer = selected; different_layer.layer = "another-layer";
    const auto layer_key = activation_key(different_layer, base_identity()); REQUIRE(layer_key);
    REQUIRE(layer_key->sha256 == selected.cache_key->sha256); // the same file after another mod order (STC-08)
    const auto cache = std::make_shared<presentation::shader_cache::Cache>(folder.root / "cache",
        presentation::shader_cache::Limits{65536, 8192, 16, 64});
    CacheCodec codec;
    codec.validate = [](std::span<const std::uint8_t> bytes) { return bytes.size() == 1 && bytes[0] == 42U; };
    codec.decode = [](std::span<const std::uint8_t>) { return Prepared{std::make_shared<Payload>(), {{0, 0}}, {}}; };
    codec.encode = [](const Prepared&) { return std::vector<std::uint8_t>{42}; };
    std::size_t translations = 0, prewarms = 0;
    Operations fresh{[&](const Input&, const Cancellation&) { ++translations; return Prepared{std::make_shared<Payload>(), {{0, 0}}, {}}; },
        [&](const Input&, const Prepared&, Variant, const Cancellation&) { ++prewarms; return Admitted{std::make_shared<Payload>(), {}}; }};
    auto operations = cached_operations(fresh, cache, codec);
    Job cold(1, "chain", captured.value().inputs, operations); cold.step(100);
    REQUIRE(cold.progress().state == State::complete && translations == 1 && prewarms == 1);
    REQUIRE(cold.result()->effects[0].input.bytes.empty());
    Job warm(2, "chain", captured.value().inputs, operations); warm.step(100);
    REQUIRE(warm.progress().state == State::complete && translations == 1 && prewarms == 2);
    // A different full key must not dedupe under the same material name.
    auto another = captured.value().inputs[0]; another.cache_key = changed_key;
    Job distinct(3, "chain", {captured.value().inputs[0], another}, operations); distinct.step(100);
    REQUIRE(distinct.progress().effects == 2 && translations == 2 && prewarms == 4);
    const auto blocked = std::array{LayerPolicy{"child", true, Policy::opted_out}};
    auto opted_out = capture(mounted, "chain", blocked, {}, {}, {}, cancellation, {}, identity); REQUIRE(opted_out);
    Job skipped(4, "chain", std::move(opted_out.value().inputs), operations); skipped.step(100);
    REQUIRE(translations == 2 && prewarms == 4 && skipped.progress().state == State::complete);
}
// SAC-37: an effect drawn with a lower technique says so, with the technique taken and why each better one was refused.
void lower_technique_is_named() {
    const auto with = [](std::string name) {
        Input input; input.effect = std::move(name); input.logical = "data/art/" + input.effect + ".fxo"; input.bytes = {std::byte{1}};
        input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(input.bytes.data()), input.bytes.size()});
        return input;
    };
    const Diagnostic state{report::FailureStage::technique_admission, report::Reason::unsupported_state};
    const Diagnostic device{report::FailureStage::godot_admission, report::Reason::link_failure};
    const Operations operations{[&](const Input& input, const Cancellation&) {
        const Technique refused{0U, "be\nst", state, "blend \"state\""}, second{1U, "second"}, third{3U, "third"};
        if (input.effect == "best") return Prepared{std::make_shared<Payload>(), {{1U, 0U}, {3U, 0U}}, {}, {second, third}};
        if (input.effect == "none") return Prepared{{}, {}, {state}, {refused}};
        return Prepared{std::make_shared<Payload>(), {{1U, 0U}, {3U, 0U}}, {}, {refused, second, third}};
    }, [&](const Input& input, const Prepared&, const Variant variant, const Cancellation&) {
        if (input.effect == "device" && variant.technique == 1U) return Admitted{{}, {device}};
        return Admitted{std::make_shared<Payload>(), {}};
    }};
    Publisher publisher;
    Job job(publisher.begin(), "chain", {with("best"), with("device"), with("lower"), with("none")}, operations); job.step(100);
    const auto completed = complete(publisher, job, {64, 128, 64, 64, 4096, 65536}); REQUIRE(completed);
    const auto& effects = completed->generation->effects;
    const auto best = technique_choice(effects[0]), last = technique_choice(effects[1]), lower = technique_choice(effects[2]), none = technique_choice(effects[3]);
    REQUIRE(best.taken && best.taken->name == "second" && best.refused.empty());
    REQUIRE(last.taken && last.taken->name == "third" && last.refused.size() == 2 && last.refused[1].diagnostic.reason == report::Reason::link_failure);
    REQUIRE(lower.taken && lower.taken->name == "second" && lower.refused.size() == 1 && lower.refused[0].diagnostic.reason == report::Reason::unsupported_state);
    REQUIRE(!none.taken && none.refused.size() == 1);
    const auto lines = technique_notes(*completed->generation);
    REQUIRE(lines.size() == 2);
    REQUIRE(lines[0] == "device: the best technique that passed is third; refused above it: be\\x0ast (unsupported_state: blend \\x22state\\x22), second (link_failure)");
    REQUIRE(lines[1] == "lower: the best technique that passed is second; refused above it: be\\x0ast (unsupported_state: blend \\x22state\\x22)");
    // The report holds the same: one warning row under the technique's name, beside the one that was taken. It stays a translated effect.
    const auto& details = completed->report.details;
    const auto holds = [&](const std::string_view effect, const std::initializer_list<std::string_view> parts) {
        for (std::size_t at = details.find(effect); at != std::string::npos; at = details.find(effect, at + 1U)) {
            const auto end = details.find("effect=\"", at + 1U);
            const auto text = details.substr(at, end == std::string::npos ? end : end - at);
            // One row: a group is one effect and reason, and each line under it is one context.
            for (std::size_t from = 0U; from < text.size();) {
                const auto line = text.substr(from, text.find('\n', from) - from); from += line.size() + 1U;
                if (std::all_of(parts.begin(), parts.end(), [&](const auto part) { return line.find(part) != std::string::npos; })) return true;
            }
        }
        return false;
    };
    REQUIRE(details.find("reason=\"unsupported_state\"") != std::string::npos && details.find("reason=\"link_failure\"") != std::string::npos);
    REQUIRE(holds("effect=\"lower\"", {"severity=\"warning\"", "route=\"translated\"", "selected_technique=\"second\"", " technique=\"be\\x0ast\""}));
    // A technique the renderer refused gets the same named row, and keeps the row of its variant.
    REQUIRE(holds("effect=\"device\"", {"severity=\"warning\"", "route=\"translated\"", "selected_technique=\"third\"", " technique=\"be\\x0ast\""}));
    REQUIRE(holds("effect=\"device\"", {"phase=\"godot_admission\"", "severity=\"warning\"", "selected_technique=\"third\"", " technique=\"second\""}));
    REQUIRE(holds("effect=\"device\"", {"phase=\"godot_admission\"", "severity=\"error\"", " technique=\"technique-id:1\""}));
    REQUIRE(details.find("effect=\"best\"") == std::string::npos);
}
// CEV-07: from the survey of the mounted files through the capture to the look-up by a surface's name, for a file in the terrain folder.
void terrain_folder_reaches_the_translator() {
    const auto text = [](const float literal) {
        const auto bytes = testing::CompiledEffect{.literal = literal}.bytes();
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    const std::array layers{LayerPolicy{"child", true, Policy::allowed}, LayerPolicy{"parent", true, Policy::allowed}, LayerPolicy{"retail", false, Policy::allowed}};
    const std::string root = "data/art/shaders/terrainmeshgloss", below = "data/art/shaders/terrain/terrainmeshgloss";
    const Operations operations{[](const Input&, const Cancellation&) { return Prepared{std::make_shared<Payload>(), {{0U, 0U}}, {}, {}}; },
        [](const Input&, const Prepared&, Variant, const Cancellation&) { return Admitted{std::make_shared<Payload>(), {}}; }};
    // `chosen`: the file the surface TerrainMeshGloss.fx is drawn from; `all`: how many files of that name the policy `all` holds.
    const auto check = [&](Folder& folder, const std::string& chosen, const std::string& content, const std::size_t all) {
        auto mounted = folder.mount(); Cancellation cancellation;
        const auto survey = scene::survey_effects(mounted);
        REQUIRE(survey.unchecked.size() == 1U && survey.unchecked[0].version);
        const std::vector<std::string> places{std::string(survey.unchecked[0].place())};
        const auto only = presentation::shader_material::routing::effect_identities(places);
        REQUIRE(only == std::vector<std::string>{chosen});
        for (const bool gaps : {true, false}) {
            auto snapshot = capture(mounted, "chain", layers, {}, {}, {}, cancellation, {}, {}, gaps ? &only : nullptr); REQUIRE(snapshot);
            REQUIRE(snapshot.value().inputs.size() == (gaps ? 1U : all));
            Job job(1, "chain", std::move(snapshot.value().inputs), operations, {}, gaps, only); job.step(1000);
            REQUIRE(job.result());
            for (const std::string_view name : {"TerrainMeshGloss.fx", "TERRAINMESHGLOSS.FXO"}) {
                const auto identity = presentation::shader_material::routing::mounted_identity(*job.result(), name);
                REQUIRE(identity && identity.value() == chosen);
                const auto& effects = job.result()->effects;
                const auto drawn = std::find_if(effects.begin(), effects.end(), [&](const auto& item) { return item.input.effect == chosen; });
                REQUIRE(drawn != effects.end() && drawn->input.logical == chosen + ".fxo" && !drawn->variants.empty());
                REQUIRE(drawn->input.sha256 == core::sha256_hex({reinterpret_cast<const std::uint8_t*>(content.data()), content.size()}));
                REQUIRE(std::binary_search(job.result()->unchecked.begin(), job.result()->unchecked.end(), identity.value()));
            }
        }
    };
    const std::string changed = text(0.75F), other = text(0.625F);
    Folder folder;
    folder.write("child", "shaders/Terrain/TerrainMeshGloss.fxo", changed);
    check(folder, below, changed, 1U);
    // A source text of the same name in the shader folder comes after a compiled file.
    folder.write("child", "shaders/TerrainMeshGloss.fx", "a text");
    check(folder, below, changed, 2U);
    // A compiled one there comes first.
    folder.write("parent", "shaders/TerrainMeshGloss.fxo", other);
    check(folder, root, other, 2U);
    // An effect without a shader of ours keeps its folder the same way, and a name that is nowhere keeps its plain identity.
    Folder ground;
    ground.write("child", "shaders/terrain/InventedGround.fxo", changed);
    auto mounted = ground.mount();
    REQUIRE(scene::survey_effects(mounted).gaps == std::vector<std::string>{"data/art/shaders/terrain/inventedground.fxo"});
    // Two files of one name: a material that says the folder means the other one, and both reach the translator.
    ground.write("child", "shaders/InventedGround.fxo", other);
    auto two = ground.mount(); Cancellation cancellation;
    const auto gaps = scene::survey_effects(two).gaps;
    REQUIRE(gaps == std::vector<std::string>({"data/art/shaders/inventedground.fxo", "data/art/shaders/terrain/inventedground.fxo"}));
    const auto only = presentation::shader_material::routing::effect_identities(gaps);
    auto snapshot = capture(two, "chain", layers, {}, {}, {}, cancellation, {}, {}, &only); REQUIRE(snapshot);
    REQUIRE(snapshot.value().inputs.size() == 2U && snapshot.value().inputs[0].sha256 != snapshot.value().inputs[1].sha256);
    Job job(1, "chain", std::move(snapshot.value().inputs), operations, {}, true); job.step(1000);
    REQUIRE(job.result());
    const auto plain = presentation::shader_material::routing::mounted_identity(*job.result(), "InventedGround.fx");
    const auto below_it = presentation::shader_material::routing::mounted_identity(*job.result(), "Terrain\\InventedGround.fx");
    REQUIRE(plain && plain.value() == "data/art/shaders/inventedground" && below_it && below_it.value() == "data/art/shaders/terrain/inventedground");
    const auto nowhere = presentation::shader_material::routing::mounted_identity(Generation{}, "TerrainMeshGloss.fx");
    REQUIRE(nowhere && nowhere.value() == root);
}
}
int main() {
    try { effective_inventory_and_policies(); source_closure_and_failures(); restricted_inventory(); source_only_effects(); guarded_work(); prepared_beside_begun_ones(); cache_identity_controls(); lower_technique_is_named(); terrain_folder_reaches_the_translator(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
