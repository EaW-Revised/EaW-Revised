#include "../../apps/viewer/src/script_sound_silence.hpp"

#include <cstdio>
#include <set>

namespace backend = eawr::presentation::godot_backend;
using Units = std::set<eawr::sim::EntityId>;

int main() {
    int failures = 0;
    const auto check = [&failures](const bool ok, const char* what) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
    };
    const auto frame = [](backend::ScriptSoundSilence& silence, const Units& present, const Units& hidden) {
        silence.observe([&](const auto id) { return present.contains(id); }, [&](const auto id) { return hidden.contains(id); });
    };
    const Units unit{7}, none;

    backend::ScriptSoundSilence arrival;
    check(arrival.silent(7, true) && !arrival.silent(7, false), "without a script call the sim's flag answers");
    arrival.request(7, true);
    frame(arrival, unit, none);
    check(arrival.silent(7, false), "Hide(true) silences before the sim has applied it");
    frame(arrival, unit, unit);
    check(arrival.silent(7, false), "the silence holds while the sim hides the unit");
    frame(arrival, unit, none);
    check(!arrival.silent(7, false), "TL-17: an arrival's show ends the silence with the sim's hide");

    // #9056: the frame whose snapshot shows the old hide ended also carries a new Hide(true).
    backend::ScriptSoundSilence renewed;
    renewed.request(7, true);
    frame(renewed, unit, unit);
    renewed.request(7, true);
    frame(renewed, unit, none);
    check(renewed.silent(7, false), "a new Hide(true) keeps its silence when the old hide ends in the same frame");
    frame(renewed, unit, unit);
    check(renewed.silent(7, false), "and holds it while the sim hides the unit again");
    frame(renewed, unit, none);
    check(!renewed.silent(7, false), "and ends with its own hide");

    backend::ScriptSoundSilence shown;
    shown.request(7, true);
    frame(shown, unit, unit);
    shown.request(7, false);
    check(!shown.silent(7, true), "Hide(false) un-silences before the sim has applied it");
    frame(shown, unit, unit);
    frame(shown, unit, none);
    check(!shown.silent(7, false), "and stays un-silenced once the sim shows the unit");

    backend::ScriptSoundSilence gone;
    gone.request(7, true);
    frame(gone, none, none);
    check(!gone.silent(7, false), "a unit that left the battle is forgotten");
    return failures == 0 ? 0 : 1;
}
