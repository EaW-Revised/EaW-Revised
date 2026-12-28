#pragma once

// The environment's distance fog (R-DEC-08 and R-FOG-01..05 of docs/behaviour/p1-effective-environment.md): the record's
// fog colour, enable byte and start/end distances, the two shader constants derived from them, and the factor an effect's
// vertex stage computes from the eye distance. Engine-free; the renderer binds the constants as shared shader values.

#include "eawr/presentation/lighting/lighting.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::lighting {

inline constexpr std::uint32_t fog_color_field_id = 0x0fU;   // 3 x float
inline constexpr std::uint32_t fog_enabled_field_id = 0x10U; // byte
inline constexpr std::uint32_t fog_start_field_id = 0x11U;   // float
inline constexpr std::uint32_t fog_end_field_id = 0x12U;     // float

struct DistanceFog final {
    bool enabled{};
    std::array<float, 3> color{1.0F, 1.0F, 1.0F}; // a stored (output) colour, as the fixed-function fog colour is
    float start_distance{1000.0F};
    float end_distance{10000.0F};
};

// The shader constants of one fog range: FOG_VALS = (1 / (near - far), -far / (near - far)), so that
// saturate(x * distance + y) is 1 at `near` and 0 at `far` (R-FOG-05). A range with near >= far cannot be expressed this
// way (the slope is not finite); it, and a disabled fog, give the neutral constants (0, 1): factor 1 at every distance.
// Our own shaders read these: they have no switch, so the pair itself must say "no fog". An effect gets effect_fog_vals.
struct FogVals final {
    float x{0.0F};
    float y{1.0F};
    friend bool operator==(const FogVals&, const FogVals&) = default;
};

[[nodiscard]] FogVals fog_vals(const DistanceFog& fog) noexcept;

// The pair a mounted effect is given as FOG_VALS (R-FOG-10). As in the original it is the pair of the range alone, also with
// the fog off: the switch is a separate state. An effect may calculate the range back from the pair, which (0, 1) does not
// allow. Without an environment it is the range the original starts with, 10000 to 15000; a range without length has no pair
// and gets that one too (the original has no protection there). The result is always finite and its slope is never zero.
[[nodiscard]] FogVals effect_fog_vals(const std::optional<DistanceFog>& fog) noexcept;

// Both shared shader values for one scene's fog. No fog (nullopt), a disabled fog and an unusable range all give the
// neutral values: constants (0, 1) and white. A scene sets this every time it becomes current, so the values never carry
// over from an earlier scene.
struct FogGlobals final {
    FogVals vals{};
    std::array<float, 3> color{1.0F, 1.0F, 1.0F};
    // 1 while the scene's fog-enable byte is set (R-FOG-01), 0 otherwise. With 0 an effect whose vertex stage writes any
    // constant factor (not only 1) is left unblended: the original turns the device's fog state off with the
    // environment's fog (R-FOG-08, S-37).
    float enabled{0.0F};
    friend bool operator==(const FogGlobals&, const FogGlobals&) = default;
};

[[nodiscard]] FogGlobals fog_globals(const std::optional<DistanceFog>& fog) noexcept;

// The fogs of the scenes that are alive. The shared shader values belong to the device, so one scene's fog is drawn at a
// time: the scene that set its fog last. A scene takes its fog along when it goes, and the one before it is drawn again.
class SceneFogs final {
public:
    void set(const void* scene, const FogGlobals& fog);
    void leave(const void* scene) noexcept;
    // R-FOG-08: a scene in the tactical overview keeps its fog but does not draw it. A scene that set no fog is ignored.
    void show(const void* scene, bool shown) noexcept;
    // Neutral without a scene.
    [[nodiscard]] FogGlobals drawn() const noexcept;

private:
    struct Entry final { const void* scene{}; FogGlobals fog{}; bool shown{true}; };
    std::vector<Entry> entries_; // the last one is drawn
};

// How an effect's vertex stage turns the two constants into the unfogged fraction (R-FOG-07). decay 0 is the original's
// straight line, saturate(x * distance + y). Otherwise the fraction is min(1, exp(-decay * (distance - near) /
// (far - near - range_offset))). Read from the mounted effect file (effect_fog.hpp).
struct FogCurve final {
    float decay{0.0F};
    float range_offset{0.0F};
    friend bool operator==(const FogCurve&, const FogCurve&) = default;
};

// The unfogged fraction at an eye distance on a curve.
[[nodiscard]] float fog_factor(const FogVals& vals, float distance, const FogCurve& curve = {}) noexcept;

// The fixed-function result of blending a stored colour toward the fog colour: factor * colour + (1 - factor) * fog.
[[nodiscard]] std::array<float, 3> fogged_color(const std::array<float, 3>& color, const DistanceFog& fog,
                                                float distance) noexcept;

// Reads one TED environment record. The colour is a float3 at 0x0f (default white), the enable a byte at 0x10 (default
// off), start a float at 0x11 (default 1000) and end a float at 0x12 (default 10000); every occurrence is read and the last
// valid one wins (R-DEC-02); a scalar that is short or not finite keeps the previous value (R-DEC-04); a short or
// non-finite colour makes the whole record unreadable, which is nullopt here. Then start = min(start, 10000) and
// end = max(start, end) (R-DEC-08).
[[nodiscard]] std::optional<DistanceFog> distance_fog(std::span<const RawField> fields);

// Whether the retail vertex stage of an effect computes the fog factor from FOG_VALS (the effect is blended toward the fog
// colour) rather than writing a constant (additive and similar effects, which stay unfogged). `program` is the effect's
// name with or without its .fx / .fxo extension; ASCII case does not matter.
[[nodiscard]] bool program_fades_to_fog(std::string_view program) noexcept;
// The names program_fades_to_fog accepts, lower case and without extension; and the key it compares.
[[nodiscard]] std::span<const std::string_view> fogged_program_names() noexcept;
[[nodiscard]] std::string fog_program_key(std::string_view program);

} // namespace eawr::presentation::lighting
