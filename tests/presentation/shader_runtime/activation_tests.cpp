#include "eawr/presentation/shader_activation.hpp"
#include "eawr/presentation/translator_state.hpp"
#include "eawr/core/sha256.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace eawr::presentation::shader_activation;
#define REQUIRE(x) do { if (!(x)) throw std::runtime_error("activation line " + std::to_string(__LINE__) + ": " #x); } while(false)
struct Payload final : Artifact {};
auto payload() { return std::make_shared<Payload>(); }
Input input(std::string name = "invented") {
    Input result; result.effect = std::move(name); result.layer = "parent";
    result.logical = "data/art/invented.fxo"; result.mount = "archive";
    result.bytes = {std::byte{1}, std::byte{2}};
    result.sha256 = eawr::core::sha256_hex({reinterpret_cast<const std::uint8_t*>(result.bytes.data()), result.bytes.size()});
    return result;
}
Operations operations(std::size_t& preparations, std::size_t& admissions) {
    return {[&](const Input&, const Cancellation&) {
        ++preparations; return Prepared{payload(), {{2, 1}, {0, 0}, {2, 1}}, {}};
    }, [&](const Input&, const Prepared&, Variant variant, const Cancellation&) {
        ++admissions;
        if (variant.technique == 2U) return Admitted{};
        return Admitted{payload(), {}};
    }};
}
void deterministic_work_and_routes() {
    std::size_t preparations = 0, admissions = 0;
    auto a = input("a"); a.adapter = "a";
    auto b = input("b");
    Job job(1, "chain", {b, a, a}, operations(preparations, admissions));
    job.step(1);
    REQUIRE(job.progress().state == State::running && !job.result());
    REQUIRE(job.progress().effects == 2 && job.progress().variants == 2);
    job.step(2);
    REQUIRE(job.progress().work == 3 && job.progress().prepared == 1);
    job.step(100);
    REQUIRE(job.progress().state == State::complete);
    REQUIRE(preparations == 2 && admissions == 4 && job.progress().work == 6);
    REQUIRE(job.progress().admitted == 2 && job.progress().failed_variants == 2);
    const auto generation = job.result();
    REQUIRE(generation->effects[0].input.effect == "a");
    REQUIRE(route(generation->effects[0], {0, 0}) == report::Route::translated);
    REQUIRE(route(generation->effects[0], {2, 1}) == report::Route::hand_adapter_approximation);
    REQUIRE(route(generation->effects[1], {2, 1}) == report::Route::surface_omitted);
    REQUIRE(route(generation->effects[0], {999, 99}) == report::Route::hand_adapter_approximation);
    REQUIRE(preparations == 2 && admissions == 4); // lookup schedules nothing
    std::size_t other_preparations = 0, other_admissions = 0;
    Job other(2, "chain", {a, b}, operations(other_preparations, other_admissions));
    while (other.progress().state == State::running) other.step(1);
    REQUIRE(other.progress().work == job.progress().work);
    REQUIRE(other_preparations == preparations && other_admissions == admissions);
}
void policy_and_missing() {
    auto blocked = input("blocked"); blocked.policy = Policy::opted_out;
    blocked.bytes.clear(); blocked.sha256.clear(); blocked.adapter = "blocked";
    auto malformed = blocked; malformed.effect = "malformed"; malformed.policy = Policy::malformed;
    auto missing = blocked; missing.effect = "missing"; missing.form = report::SelectedForm::absent;
    auto source = input("source"); source.form = report::SelectedForm::source;
    std::size_t preparations = 0, admissions = 0;
    Job job(1, "chain", {blocked, malformed, missing, source}, operations(preparations, admissions));
    job.step(100);
    REQUIRE(job.progress().state == State::complete && preparations == 1 && admissions == 2);
    const auto generation = job.result();
    REQUIRE(generation->effects[0].diagnostics[0].reason == report::Reason::opted_out);
    REQUIRE(generation->effects[1].diagnostics[0].reason == report::Reason::malformed_policy);
    REQUIRE(route(generation->effects[2], {}) == report::Route::missing_effect_green);
    REQUIRE(route(generation->effects[3], {2, 1}) == report::Route::surface_omitted);
}
void publication_and_cancellation() {
    std::size_t preparations = 0, admissions = 0;
    Publisher publisher;
    Job first(publisher.begin(), "first", {input()}, operations(preparations, admissions));
    REQUIRE(!publisher.publish(first));
    first.step(100); REQUIRE(publisher.publish(first));
    const auto pinned = publisher.active();
    REQUIRE(!publisher.publish(first));
    Job stale(publisher.begin(), "stale", {input()}, operations(preparations, admissions));
    Job newest(publisher.begin(), "newest", {input()}, operations(preparations, admissions));
    stale.step(100); REQUIRE(!publisher.publish(stale));
    newest.step(100); REQUIRE(publisher.publish(newest));
    REQUIRE(pinned->chain_identity == "first");
    Job cancelled(publisher.begin(), "cancelled", {input()}, operations(preparations, admissions));
    cancelled.step(100); publisher.cancel(cancelled.result()->id);
    REQUIRE(!publisher.publish(cancelled));
    REQUIRE(publisher.active()->chain_identity == "newest");
    Job cooperative(publisher.begin(), "cooperative", {input()}, operations(preparations, admissions));
    cooperative.step(1); cooperative.cancel(); cooperative.step(100);
    REQUIRE(cooperative.progress().state == State::cancelled && !cooperative.result());
    REQUIRE(!publisher.publish(cooperative));
    Job* current = nullptr;
    auto callbacks = operations(preparations, admissions);
    callbacks.admit = [&](const Input&, const Prepared&, Variant, const Cancellation&) {
        current->cancel(); return Admitted{payload(), {}};
    };
    Job during(publisher.begin(), "during", {input()}, std::move(callbacks)); current = &during;
    during.step(100); REQUIRE(during.progress().state == State::cancelled && !during.result());
    auto typed = operations(preparations, admissions);
    typed.prepare = [](const Input&, const Cancellation&) {
        return Prepared{{}, {}, {{report::FailureStage::stage_compile, report::Reason::cancelled, report::Severity::warning}}};
    };
    Job typed_cancel(publisher.begin(), "typed-cancel", {input()}, std::move(typed));
    typed_cancel.step(100); REQUIRE(typed_cancel.progress().state == State::cancelled && !publisher.publish(typed_cancel));
}
void limits_and_failure() {
    std::size_t preparations = 0, admissions = 0;
    auto altered = input(); altered.bytes.push_back(std::byte{});
    Job bad_hash(1, "chain", {altered}, operations(preparations, admissions));
    REQUIRE(bad_hash.progress().state == State::failed && !bad_hash.result());
    altered = input(); altered.adapter = "different";
    Job conflict(1, "chain", {input(), altered}, operations(preparations, admissions));
    REQUIRE(conflict.progress().state == State::failed);
    auto limits = Limits{}; limits.input_bytes = 1;
    Job bytes(1, "chain", {input()}, operations(preparations, admissions), limits);
    REQUIRE(bytes.progress().state == State::failed);
    limits = {}; limits.variants = 1;
    Job variants(1, "chain", {input()}, operations(preparations, admissions), limits);
    variants.step(100); REQUIRE(variants.progress().state == State::failed && admissions == 0);
    limits.variants = 2;
    Job deduped(1, "chain", {input()}, operations(preparations, admissions), limits);
    deduped.step(100); REQUIRE(deduped.progress().state == State::complete);
    limits = {}; limits.diagnostics = 0;
    auto missing = Input{}; missing.effect = "missing"; missing.form = report::SelectedForm::absent;
    Job diagnostics(1, "chain", {missing}, {}, limits);
    diagnostics.step(100); REQUIRE(diagnostics.progress().state == State::failed);
    auto throwing = operations(preparations, admissions);
    throwing.prepare = [](const Input&, const Cancellation&) -> Prepared { throw std::runtime_error("owner failure"); };
    Job failed(1, "chain", {input()}, throwing); failed.step(100);
    REQUIRE(failed.progress().state == State::failed && !failed.result());
    Job empty(1, "empty", {}, {}); REQUIRE(empty.progress().state == State::complete);
}
// The effects of one layer are worked on together; the result keeps the order by name.
void work_by_layer() {
    std::vector<std::string> worked;
    std::vector<Input> inputs;
    for (const auto* name : {"a", "b", "c", "d", "e"}) {
        inputs.push_back(input(name));
        inputs.back().layer = name[0] == 'b' || name[0] == 'd' ? "mod" : "base";
    }
    Operations plan{[&](const Input& effect, const Cancellation&) { worked.push_back(effect.effect); return Prepared{payload(), {{0, 0}}, {}}; },
        [](const Input&, const Prepared&, Variant, const Cancellation&) { return Admitted{payload(), {}}; }};
    Job job(1, "chain", inputs, plan);
    job.step(100);
    REQUIRE((worked == std::vector<std::string>{"a", "c", "e", "b", "d"}));
    const auto generation = job.result();
    REQUIRE(generation && generation->effects.size() == 5U);
    for (std::size_t index = 0; index < 5U; ++index) {
        REQUIRE(generation->effects[index].input.effect == inputs[index].effect && generation->effects[index].variants.size() == 1U);
        REQUIRE(generation->effects[index].input.bytes.empty());
    }
}
// SAC-42: several variants are begun before the first is confirmed; the answer is the same as one at a time.
void confirmed_in_order() {
    struct Named final : Artifact { std::string name; };
    for (const std::size_t together : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{99}}) {
        std::size_t begun = 0, confirmed = 0, most = 0;
        std::vector<std::string> order;
        Operations plan{[](const Input&, const Cancellation&) { return Prepared{payload(), {{0, 0}, {1, 0}}, {}}; },
            [&](const Input& effect, const Prepared&, const Variant variant, const Cancellation&) {
                if (effect.effect == "d") return Admitted{}; // refused before anything is begun
                auto made = std::make_shared<Named>(); made->name = effect.effect + std::to_string(variant.technique);
                most = std::max(most, ++begun - confirmed);
                return Admitted{made, {}};
            }};
        plan.together = together;
        plan.confirm = [&](const Input& effect, const Artifact& artifact, const Cancellation&) {
            const auto& name = dynamic_cast<const Named&>(artifact).name;
            REQUIRE(name.starts_with(effect.effect));
            order.push_back(name); ++confirmed;
            if (name == "b1") return std::vector<Diagnostic>{{report::FailureStage::godot_admission, report::Reason::admission_failure}};
            return std::vector<Diagnostic>{};
        };
        Job job(1, "chain", {input("a"), input("b"), input("c"), input("d")}, plan);
        std::size_t finished = 0;
        while (job.progress().state == State::running) {
            job.step(1);
            REQUIRE(job.finished_effects() >= finished && (confirmed == 6U || !job.result()));
            finished = job.finished_effects();
            REQUIRE(finished <= confirmed / 2U + 1U); // an effect with an unconfirmed variant is not finished
        }
        REQUIRE(job.progress().state == State::complete && finished == 4U && begun == 6U);
        REQUIRE((order == std::vector<std::string>{"a0", "a1", "b0", "b1", "c0", "c1"}));
        REQUIRE(most == std::min<std::size_t>(std::max<std::size_t>(together, 1U), 6U));
        REQUIRE(job.progress().admitted == 5U && job.progress().failed_variants == 3U && job.progress().variants == 8U);
        const auto generation = job.result();
        REQUIRE(route(generation->effects[1], {0, 0}) == report::Route::translated);
        REQUIRE(route(generation->effects[1], {1, 0}) == report::Route::surface_omitted);
        REQUIRE(!generation->effects[1].variants[1].artifact && generation->effects[1].variants[1].diagnostics.size() == 1U);
        Job stopped(2, "chain", {input("a")}, plan);
        stopped.step(2); stopped.cancel(); stopped.step(100);
        REQUIRE(stopped.progress().state == State::cancelled && !stopped.result());
    }
}
// SAC-42: a begun variant that does not draw gives its room back; the one that found none is asked again, as one at a time.
void room_comes_back() {
    for (const std::size_t together : {std::size_t{1}, std::size_t{4}}) for (const bool draws : {false, true}) {
        std::size_t used = 0;
        struct Room final : Artifact { std::size_t& used; explicit Room(std::size_t& count) : used(count) { ++used; } ~Room() override { --used; } };
        Operations plan{[](const Input&, const Cancellation&) { return Prepared{payload(), {{0, 0}}, {}}; },
            [&](const Input&, const Prepared&, Variant, const Cancellation&) {
                if (used == 2U) return Admitted{{}, {{report::FailureStage::godot_admission, report::Reason::budget_exceeded}}, true};
                return Admitted{std::make_shared<Room>(used), {}};
            }};
        plan.together = together;
        plan.confirm = [&](const Input& effect, const Artifact&, const Cancellation&) {
            if (draws || effect.effect != "b") return std::vector<Diagnostic>{};
            return std::vector<Diagnostic>{{report::FailureStage::godot_admission, report::Reason::admission_failure}};
        };
        Job job(1, "chain", {input("a"), input("b"), input("c")}, plan);
        for (std::size_t steps = 0; job.progress().state == State::running; ++steps) { REQUIRE(steps < 20U); job.step(1); }
        const auto generation = job.result();
        REQUIRE(generation && job.progress().admitted == 2U && job.progress().failed_variants == 1U);
        const auto& last = generation->effects[2].variants[0];
        REQUIRE((last.route == report::Route::translated) == !draws);
        REQUIRE(last.diagnostics.size() == (draws ? 1U : 0U) && (!draws || last.diagnostics[0].reason == report::Reason::budget_exceeded));
    }
}
// SAC-41: the translator worked at the start and is lost in the middle of a load, for good after the third failure.
void translator_lost_in_the_middle() {
    std::size_t preparations = 0, admissions = 0;
    auto work = operations(preparations, admissions);
    work.prepare = [inner = std::move(work.prepare)](const Input& effect, const Cancellation& cancellation) {
        const auto lost = [](const report::Reason reason) { return Prepared{{}, {}, {{report::FailureStage::stage_compile, reason, report::Severity::error}}}; };
        if (effect.effect == "b") return lost(report::Reason::translator_stopped);
        if (effect.effect == "d") return lost(report::Reason::dependency_unavailable);
        return inner(effect, cancellation);
    };
    std::vector<Input> effects;
    for (const auto* name : {"a", "b", "c", "d"}) { effects.push_back(input(name)); effects.back().adapter = name; }
    Publisher publisher;
    Job job(publisher.begin(), "chain", std::move(effects), std::move(work));
    job.step(100);
    REQUIRE(job.progress().state == State::complete && publisher.publish(job));
    const auto generation = publisher.active();
    for (const std::size_t kept : {0U, 2U}) REQUIRE(route(generation->effects[kept], {0, 0}) == report::Route::translated);
    for (const std::size_t left : {1U, 3U}) REQUIRE(route(generation->effects[left], {0, 0}) == report::Route::hand_adapter_approximation);
}
// SAC-41: one run of the game with several mod setups. A reason is said when it is new, and again after a load that worked.
void reasons_in_one_run() {
    TranslatorState state;
    const auto said = [&](const std::string& problem) { state.off(problem); return state.take_line(); };
    const std::string missing = "the package is not installed", damaged = "the package cannot be used";
    const auto first = said(missing);
    REQUIRE(first.find(missing) != std::string::npos && state.take_line().empty());
    REQUIRE(said(missing).empty());
    REQUIRE(said(damaged).find(damaged) != std::string::npos && said(damaged).empty());
    state.worked();
    REQUIRE(state.take_line().empty() && said(missing) == first);
}
void prepare_beside_the_frames() {
    const auto main_thread = std::this_thread::get_id();
    std::atomic<bool> go{};
    std::atomic<std::size_t> prepared{};
    std::size_t admitted{};
    Operations slow{[&](const Input&, const Cancellation& cancellation) {
        while (!go && !cancellation.cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (std::this_thread::get_id() != main_thread) ++prepared;
        return Prepared{payload(), {{0, 0}}, {}};
    }, [&](const Input&, const Prepared&, Variant, const Cancellation&) {
        if (std::this_thread::get_id() == main_thread) ++admitted;
        return Admitted{payload(), {}};
    }};
    {
        Job job(1, "chain", {input("a"), input("b")}, background_prepare(slow, std::chrono::milliseconds(1)));
        for (int step = 0; step < 5; ++step) job.step(100);
        REQUIRE(job.waiting() && job.progress().state == State::running && job.progress().work == 0U && job.progress().prepared == 0U);
        REQUIRE(job.finished_effects() == 0U && prepared == 0U);
        go = true;
        while (job.progress().state == State::running) job.step(100);
        REQUIRE(!job.waiting() && job.progress().state == State::complete && job.progress().work == 4U && job.progress().prepared == 2U);
        REQUIRE(prepared == 2U && admitted == 2U && job.result());
    }
    go = false;
    {
        Job job(1, "chain", {input()}, background_prepare(slow, std::chrono::milliseconds(1)));
        job.step(1);
        REQUIRE(job.waiting());
        job.cancel(); job.step(1);
        REQUIRE(job.progress().state == State::cancelled && !job.result());
    } // the running work ends with the job, it is not left behind
    REQUIRE(prepared == 3U && admitted == 2U);
    auto throwing = slow;
    throwing.prepare = [](const Input&, const Cancellation&) -> Prepared { throw std::runtime_error("owner failure"); };
    Job failed(1, "chain", {input()}, background_prepare(throwing, std::chrono::seconds(10)));
    failed.step(100);
    REQUIRE(failed.progress().state == State::failed && !failed.result());
    // The error comes after a step that had to wait: the job has ended and must not say that it still waits.
    go = false;
    throwing.prepare = [&](const Input&, const Cancellation& cancellation) -> Prepared {
        while (!go && !cancellation.cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        throw std::runtime_error("owner failure");
    };
    Job late(1, "chain", {input()}, background_prepare(throwing, std::chrono::milliseconds(1)));
    late.step(100);
    REQUIRE(late.waiting() && late.progress().state == State::running);
    go = true;
    while (late.progress().state == State::running) late.step(100);
    REQUIRE(!late.waiting() && late.progress().state == State::failed && !late.result());
    go = false;
    Job stopped(1, "chain", {input()}, background_prepare(slow, std::chrono::milliseconds(1)));
    stopped.step(1);
    REQUIRE(stopped.waiting());
    stopped.cancel(); stopped.step(1);
    REQUIRE(!stopped.waiting() && stopped.progress().state == State::cancelled);
}
}
int main() {
    try { work_by_layer(); confirmed_in_order(); room_comes_back(); translator_lost_in_the_middle(); reasons_in_one_run(); prepare_beside_the_frames(); deterministic_work_and_routes(); policy_and_missing(); publication_and_cancellation(); limits_and_failure(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
