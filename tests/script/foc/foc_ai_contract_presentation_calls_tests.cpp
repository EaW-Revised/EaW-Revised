// Contracts of the object-presentation calls of a battle script (OPC rules; docs/behaviour/object-presentation-calls.md): the audio,
// music, movie, speech, camera, fog, GUI, radar-blip and particle calls. The production bindings run on a real tactical session: every
// accepted call is one presentation request in script order, a call of another shape is a warning that stages nothing, and none of
// them ever enters the replay input.
#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/replay.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {

namespace {

struct Request {
    std::string name;
    std::vector<std::string> words;
};

struct Outcome {
    std::vector<Request> requests;
    std::vector<std::string> diagnostics; // the code of each
    bool replay_clean{};
    bool done{};
};

bool is_sentinel(const Request& request) { return request.name == "Remove_Radar_Blip" && request.words == std::vector<std::string>{"END"}; }

// Runs `scene` (the body of Scene(unit) for the unit 10) on a land or space battle and collects what it staged.
std::optional<Outcome> run_scene(const std::string& body, const bool land) {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}};
    setup.units = {{10, 100, 1, {fixed(50), fixed(-50), {}}}, {20, 200, 2, {fixed(450), fixed(-450), {}}}};
    auto world = t::TacticalSession::create(setup, {}, {}, {}, t::FogRules{{}, {}, fixed(100), 6, 6});
    if (!world) { expect(false, "OPC: world starts"); return std::nullopt; }
    auto host = ai::make_tactical_host();
    host->setup.domain = land ? t::BattleDomain::land : t::BattleDomain::space;
    host->world = &world.value();
    host->view = foc::detail::build_view(world.value(), *world.value().snapshot());
    auth::ModuleManifest manifest;
    if (!manifest.add("PRESENT.LUA", "function Scene(unit) " + body + " Remove_Radar_Blip('END') end").has_value()) {
        expect(false, "OPC: scene module loads");
        return std::nullopt;
    }
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "OPC: scheduler starts"); return std::nullopt; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_tactical_presentation(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "PRESENT.LUA").has_value(), "OPC: bindings register");
    auth::ScriptEvent event;
    event.key = {2, auth::first_simulation_producer, 1, 2};
    event.target = 1;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Scene";
    event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
    expect(scripts.value().submit_event(std::move(event)).has_value(), "OPC: scene queues");
    auto linked = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(scripts).value());
    if (!linked) { expect(false, "OPC: session links"); return std::nullopt; }
    auto& session = linked.value();
    expect(session.register_presentation_verb(foc::verb_presentation_call).has_value(), "OPC: the call verb is presentation");
    Outcome outcome;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    for (int tick = 0; tick < 6; ++tick) {
        host->world = &session.world();
        host->view = foc::detail::build_view(session.world(), *session.world().snapshot());
        auto step = session.step(executor);
        if (!step) { expect(false, "OPC: session steps"); return std::nullopt; }
        for (const auto& diagnostic : step.value().scripts.diagnostics) outcome.diagnostics.push_back(diagnostic.code);
        for (const auto& command : step.value().presentation) {
            if (command.verb != foc::verb_presentation_call || command.arguments.empty()) continue;
            Request request;
            for (std::size_t at = 0; at < command.arguments.size(); ++at) {
                const auto* word = std::get_if<std::string>(&command.arguments[at].data);
                if (word == nullptr) { expect(false, "OPC: every word is text"); continue; }
                if (at == 0) request.name = *word; else request.words.push_back(*word);
            }
            outcome.requests.push_back(std::move(request));
        }
    }
    outcome.replay_clean = session.record().commands.empty();
    // The scene ends with a sentinel request: it proves the script ran to its end, and is not part of the outcome.
    outcome.done = !outcome.requests.empty() && is_sentinel(outcome.requests.back());
    if (outcome.done) outcome.requests.pop_back();
    return outcome;
}

std::string raw(const std::int64_t whole) { return std::to_string(whole * (std::int64_t{1} << eawr::sim::math::Fixed::fractional_bits)); }

bool is(const Request& request, const std::string& name, const std::vector<std::string>& words) {
    return request.name == name && request.words == words;
}

} // namespace

void object_presentation_calls() {
    // OPC-03..OPC-17 in a land battle: every accepted call, in script order.
    const std::string all =
        "Allow_Localized_SFX(false) Weather_Audio_Pause(true) Stop_All_Music() Play_Music('Music_Event') Resume_Mode_Based_Music() "
        "Play_Bink_Movie('Star_Wars_Intro') Stop_Bink_Movie() Stop_All_Speech() Master_Volume_Restore() "
        "SFXManager.Allow_Ambient_VO(true) SFXManager.Allow_Enemy_Sighted_VO(false) SFXManager.Allow_HUD_VO(true) "
        "SFXManager.Allow_Localized_SFXEvents(false) SFXManager.Allow_Unit_Reponse_VO(true) "
        "Point_Camera_At(unit) Enable_Fog(false) unit.Attach_Particle_Effect('STUN_FX') unit.Attach_Particle_Effect('STUN_FX', 'Bone_A') "
        "Add_Radar_Blip(unit, 'blip_a') Remove_Radar_Blip('blip_a') Remove_All_Text() Remove_All_Text('ignored')";
    const auto outcome = run_scene(all, true);
    if (!outcome) return;
    expect(outcome->diagnostics.empty(), "OPC: a well-formed scene raises no diagnostic");
    expect(outcome->done, "OPC: the script runs to its end");
    expect(outcome->replay_clean, "OPC: no call enters the replay input");
    const std::vector<std::pair<std::string, std::vector<std::string>>> expected = {
        {"Allow_Localized_SFX", {"0"}}, {"Weather_Audio_Pause", {"1"}}, {"Stop_All_Music", {}}, {"Play_Music", {"Music_Event"}},
        {"Resume_Mode_Based_Music", {}}, {"Play_Bink_Movie", {"Star_Wars_Intro"}}, {"Stop_Bink_Movie", {}}, {"Stop_All_Speech", {}},
        {"Master_Volume_Restore", {}}, {"SFXManager.Allow_Ambient_VO", {"1"}}, {"SFXManager.Allow_Enemy_Sighted_VO", {"0"}},
        {"SFXManager.Allow_HUD_VO", {"1"}}, {"SFXManager.Allow_Localized_SFXEvents", {"0"}}, {"SFXManager.Allow_Unit_Reponse_VO", {"1"}},
        {"Point_Camera_At", {raw(50), raw(-50), raw(0), "10"}}, {"Enable_Fog", {"0"}},
        {"Attach_Particle_Effect", {"10", "STUN_FX"}}, {"Attach_Particle_Effect", {"10", "STUN_FX", "Bone_A"}},
        {"Add_Radar_Blip", {"blip_a", raw(50), raw(-50), raw(0), "10"}}, {"Remove_Radar_Blip", {"blip_a"}},
        {"Remove_All_Text", {}}, {"Remove_All_Text", {}}};
    expect(outcome->requests.size() == expected.size(), "OPC: one request per accepted call");
    for (std::size_t at = 0; at < expected.size() && at < outcome->requests.size(); ++at)
        expect(is(outcome->requests[at], expected[at].first, expected[at].second), "OPC: request " + expected[at].first + " matches the call");

    // OPC-02: a number is a flag too (above zero is on); a wrong shape is a warning that stages nothing and the script goes on.
    const auto numbers = run_scene("Allow_Localized_SFX(1) Weather_Audio_Pause(0)", true);
    if (numbers) {
        expect(numbers->requests.size() == 2 && is(numbers->requests[0], "Allow_Localized_SFX", {"1"})
                && is(numbers->requests[1], "Weather_Audio_Pause", {"0"}), "OPC-02: a number is read as a flag");
    }
    const auto wrong = run_scene("Allow_Localized_SFX() Allow_Localized_SFX('x') Stop_All_Music(1) Play_Music(5) Play_Music() "
                                 "Play_Bink_Movie() unit.Attach_Particle_Effect() unit.Attach_Particle_Effect(3) unit.Attach_Particle_Effect('a', 'b', 'c') "
                                 "Point_Camera_At() Point_Camera_At('nowhere') Enable_Fog('x') Remove_Radar_Blip('kept')", true);
    if (wrong) {
        expect(wrong->done, "OPC-02: wrong shapes never retire the script");
        expect(wrong->requests.size() == 1 && is(wrong->requests[0], "Remove_Radar_Blip", {"kept"}), "OPC-02: wrong shapes stage nothing");
        expect(wrong->diagnostics.size() == 12, "OPC-02: each wrong shape is one diagnostic");
        for (const auto& code : wrong->diagnostics)
            expect(code == std::string(auth::codes::script_warning), "OPC-02: a wrong shape is a warning, not a script error");
    }
    // OPC-14: Enable_Fog is a land call; in a space battle it is a warning and stages nothing.
    const auto space = run_scene("Enable_Fog(true) Allow_Localized_SFX(true)", false);
    if (space) {
        expect(space->requests.size() == 1 && is(space->requests[0], "Allow_Localized_SFX", {"1"}), "OPC-14: Enable_Fog stages nothing in space");
        expect(space->diagnostics.size() == 1 && space->diagnostics[0] == std::string(auth::codes::script_warning), "OPC-14: and warns once");
    }
    // OPC-20: Scroll_Camera_To(position or object[, object]) stages the point and the object to follow ("-" when there is none); a second
    // parameter that is no live object is ignored; a first parameter that gives no position is a warning that stages nothing; no
    // parameter is a script error that ends the calling script, as in the original.
    for (const bool land : {false, true}) {
        const auto scroll = run_scene("Scroll_Camera_To(unit) Scroll_Camera_To(unit, unit) Scroll_Camera_To(unit, 'x')", land);
        if (!scroll) continue;
        expect(scroll->diagnostics.empty() && scroll->done && scroll->replay_clean, "OPC-20: a well-formed scroll raises nothing and enters no replay");
        expect(scroll->requests.size() == 3 && is(scroll->requests[0], "Scroll_Camera_To", {raw(50), raw(-50), raw(0), "-"})
                && is(scroll->requests[1], "Scroll_Camera_To", {raw(50), raw(-50), raw(0), "10"})
                && is(scroll->requests[2], "Scroll_Camera_To", {raw(50), raw(-50), raw(0), "-"}),
            "OPC-20: the request carries the point and the object to follow");
    }
    const auto scroll_nowhere = run_scene("Scroll_Camera_To('nowhere') Allow_Localized_SFX(true)", false);
    if (scroll_nowhere) {
        expect(scroll_nowhere->done && scroll_nowhere->requests.size() == 1 && is(scroll_nowhere->requests[0], "Allow_Localized_SFX", {"1"}),
            "OPC-20: a first parameter without a position stages nothing and the script goes on");
        expect(scroll_nowhere->diagnostics.size() == 1 && scroll_nowhere->diagnostics[0] == std::string(auth::codes::script_warning),
            "OPC-20: and warns once");
    }
    const auto scroll_none = run_scene("Scroll_Camera_To() Allow_Localized_SFX(true)", false);
    if (scroll_none) {
        expect(!scroll_none->done && scroll_none->requests.empty(), "OPC-20: no parameter ends the calling script");
        expect(scroll_none->diagnostics.size() == 1 && scroll_none->diagnostics[0] != std::string(auth::codes::script_warning),
            "OPC-20: with one script error, not a warning");
    }
    // OPC-15: the GUI calls accept any arguments, stage nothing and note the gap per call.
    const auto gui = run_scene("GUI_Component_Enable('a', true) GUI_Component_Visibility('a', false) GUI_Component_Text('a', 'b') GUI_Button_Icon('a', 'b')", true);
    if (gui) {
        expect(gui->requests.empty() && gui->done, "OPC-15: GUI calls stage nothing and the script goes on");
        expect(gui->diagnostics.size() == 4, "OPC-15: each GUI call notes the gap");
        for (const auto& code : gui->diagnostics)
            expect(code == std::string(auth::codes::unsupported_api), "OPC-15: the note is an unsupported-API diagnostic");
    }
}

} // namespace foc_contract
