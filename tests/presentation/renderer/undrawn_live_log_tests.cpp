#include "undrawn_live_log.hpp"

#include <iostream>
#include <string>

namespace {

using eawr::presentation::godot_backend::UndrawnLiveLog;
using eawr::presentation::godot_backend::UndrawnRow;

int failures = 0;

void expect(const bool ok, const char* what) {
    if (ok) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

} // namespace

int main() {
    UndrawnLiveLog log;

    // The first unit of a (kind, row, type) gets a line that names all three, the entity and the detail.
    const auto first = log.note("unit", UndrawnRow::no_slot, "UNSC_HALCYON", 5, "no model slot", 0.0);
    expect(first.has_value(), "the first occurrence prints");
    expect(first && contains(*first, "row=no_slot") && contains(*first, "type=UNSC_HALCYON")
               && contains(*first, "entity=5") && contains(*first, "count=1") && contains(*first, "detail=no model slot"),
           "the first line names the row, type, entity, count and detail");

    // The same unit seen every frame stays silent, however long it lasts.
    bool silent = true;
    for (int frame = 1; frame <= 10000; ++frame)
        silent = silent && !log.note("unit", UndrawnRow::no_slot, "UNSC_HALCYON", 5, "no model slot", frame * 0.016).has_value();
    expect(silent, "a unit missed every frame prints once");

    // A second unit inside the interval is counted, not printed; after the interval one count line appears.
    UndrawnLiveLog counted;
    expect(counted.note("unit", UndrawnRow::no_slot, "A", 1, "", 0.0).has_value(), "group A announced");
    expect(!counted.note("unit", UndrawnRow::no_slot, "A", 2, "", 1.0).has_value(), "a second unit inside the interval is quiet");
    expect(!counted.note("unit", UndrawnRow::no_slot, "A", 3, "", 29.9).has_value(), "still quiet just before the interval");
    const auto summary = counted.note("unit", UndrawnRow::no_slot, "A", 4, "", 30.0);
    expect(summary.has_value() && contains(*summary, "count=4") && !contains(*summary, "entity="),
           "one count line after the interval");
    expect(!counted.note("unit", UndrawnRow::no_slot, "A", 4, "", 90.0).has_value(), "no new unit, no new line");
    expect(counted.count("unit", UndrawnRow::no_slot, "A") == 4, "the count holds every distinct unit");

    // Another type, another row and another kind each get their own first line.
    expect(counted.note("unit", UndrawnRow::no_slot, "B", 1, "", 31.0).has_value(), "another type announces");
    expect(counted.note("unit", UndrawnRow::no_drawable_model, "A", 1, "", 31.0).has_value(), "another row announces");
    expect(counted.note("launch slot", UndrawnRow::no_slot, "A", 1, "", 31.0).has_value(), "another kind announces");

    // Upload rejections: a limited number of lines, one notice, then silence; all are counted.
    UndrawnLiveLog uploads;
    std::size_t lines = 0;
    for (std::size_t index = 0; index < 100; ++index)
        if (uploads.note_upload_rejection("asset " + std::to_string(index)).has_value()) ++lines;
    expect(lines == UndrawnLiveLog::upload_line_limit + 1, "limit lines plus one notice");
    expect(uploads.upload_rejections() == 100, "every rejection is counted");
    UndrawnLiveLog one;
    const auto upload = one.note_upload_rejection("unit 7 (UNSC_HALCYON) shader Foo.fx: Godot rejected mesh");
    expect(upload && contains(*upload, "UNSC_HALCYON") && contains(*upload, "Godot rejected mesh"), "the line carries the asset name");

    // Parts left out because nothing draws their shader: one line per (shader, model), however many ships use it.
    UndrawnLiveLog shaders;
    const auto part = shaders.note_unknown_shader("ModHull.fx", "Mod_Cruiser", "data/art/models/mod_cruiser.alo", 5);
    expect(part && contains(*part, "shader=ModHull.fx") && contains(*part, "surfaces=5") && contains(*part, "type=Mod_Cruiser")
               && contains(*part, "model=data/art/models/mod_cruiser.alo"),
           "the line names the shader, the parts left out, the type and the model");
    expect(!shaders.note_unknown_shader("ModHull.fx", "Mod_Cruiser", "data/art/models/mod_cruiser.alo", 5).has_value()
               && !shaders.note_unknown_shader("MODHULL.FX", "Mod_Cruiser_Two", "data/art/models/mod_cruiser.alo", 5).has_value(),
           "another ship of the same model prints nothing, whatever the spelling of the shader");
    expect(shaders.note_unknown_shader("ModHull.fx", "Mod_Frigate", "data/art/models/mod_frigate.alo", 1).has_value()
               && shaders.note_unknown_shader("ModGlass.fx", "Mod_Cruiser", "data/art/models/mod_cruiser.alo", 1).has_value(),
           "another model and another shader announce");
    std::size_t shader_lines = 3;
    for (std::size_t index = 0; index < 100; ++index)
        if (shaders.note_unknown_shader("ModHull.fx", "T", "model " + std::to_string(index), 1).has_value()) ++shader_lines;
    expect(shader_lines == UndrawnLiveLog::shader_line_limit + 1, "limit shader lines plus one notice");

    if (failures != 0) std::cerr << failures << " check(s) failed\n";
    return failures == 0 ? 0 : 1;
}
