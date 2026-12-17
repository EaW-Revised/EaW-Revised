// OPC-18 script highlight markers (apps/viewer/src/script_highlights.hpp): engine-free contracts.
#include "script_highlights.hpp"

#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

using eawr::viewer::ScriptHighlights;

int failures = 0;

void check(const bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

eawr::platform::LivePresentationCall call(const std::uint64_t tick, const std::string& name, const std::string& object, const std::string& on,
    const std::string& raw_height = "0") {
    return {tick, name, {object, on, raw_height}};
}

std::string raw(const std::int64_t units) { return std::to_string(units * eawr::sim::math::Fixed::scale); }

std::size_t markers(const ScriptHighlights& highlights, const std::uint64_t object) {
    const auto found = highlights.objects().find(object);
    return found == highlights.objects().end() ? 0 : found->second.markers.size();
}

} // namespace

int main() {
    std::set<std::uint64_t> alive{7, 8};
    const auto is_alive = [&](const std::uint64_t id) { return alive.contains(id); };

    // A call waits until the frame shows the tick after its script service, then the marker stands at the height.
    {
        ScriptHighlights highlights;
        check(highlights.stage(call(10, "Highlight", "7", "1", raw(250))), "a Highlight call is taken");
        check(!highlights.stage({10, "Add_Radar_Blip", {"a", "0", "0", "0", "-"}}), "another call is left alone");
        highlights.update(10.5, is_alive);
        check(markers(highlights, 7) == 0, "the marker waits for the frame of the next tick");
        highlights.update(11.0, is_alive);
        check(markers(highlights, 7) == 1, "the marker shows once the next tick is presented");
        const auto& marker = highlights.objects().at(7).markers.front();
        check(!marker.small && marker.height == 250.0, "the marker is the large one, raised by the height");
    }

    // Each true adds a marker; false takes off only the newest, and a second false does nothing more.
    {
        ScriptHighlights highlights;
        highlights.stage(call(1, "Highlight", "7", "1", raw(250)));
        highlights.stage(call(1, "Highlight", "7", "1", raw(250)));
        highlights.update(2.0, is_alive);
        check(markers(highlights, 7) == 2, "a second true adds a second marker");
        const auto first = highlights.objects().at(7).markers.front().serial;
        highlights.stage(call(3, "Highlight", "7", "0"));
        highlights.stage(call(3, "Highlight", "7", "0"));
        highlights.update(4.0, is_alive);
        check(markers(highlights, 7) == 1 && highlights.objects().at(7).markers.front().serial == first,
            "false takes off the newest marker only, and a second false leaves the older one");
        alive.erase(7);
        highlights.update(5.0, is_alive);
        check(markers(highlights, 7) == 0 && highlights.objects().empty(), "an object that goes takes every marker with it");
        alive.insert(7);
    }

    // Highlight_Small makes the small marker, below the object for a negative height; either call's false takes the held marker off.
    {
        ScriptHighlights highlights;
        highlights.stage(call(1, "Highlight_Small", "8", "1", raw(-100)));
        highlights.update(2.0, is_alive);
        const auto& marker = highlights.objects().at(8).markers.front();
        check(marker.small && marker.height == -100.0, "the small marker stands below the object");
        highlights.stage(call(2, "Highlight", "8", "0"));
        highlights.update(3.0, is_alive);
        check(markers(highlights, 8) == 0 && highlights.empty(), "Highlight(false) takes the small marker off");
    }

    // A call for an object that is gone by its frame leaves nothing; a malformed call is taken and dropped.
    {
        ScriptHighlights highlights;
        highlights.stage(call(1, "Highlight", "9", "1"));
        check(highlights.stage({1, "Highlight", {"7", "yes", "0"}}), "a malformed call is still a highlight call");
        highlights.stage({1, "Highlight_Small", {"7", "1"}});
        highlights.update(2.0, is_alive);
        check(highlights.objects().empty() && highlights.empty(), "a gone object and malformed calls leave no marker");
    }

    if (failures != 0) return 1;
    std::cout << "script highlight contracts passed\n";
    return 0;
}
