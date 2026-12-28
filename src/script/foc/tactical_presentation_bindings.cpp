// Tactical presentation verbs (the owner-set rule: a presentation verb of a battle host lives here, not in the registrar the galactic
// AI host shares). Story cinematic camera, screen fades and environment calls: docs/behaviour/tactical-story-cinematic.md.

#include "eawr/script/authoritative/story_presentation.hpp"

#include "tactical_ai_internal.hpp"

#include <array>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::script::foc {
namespace tactical_ai_detail {

namespace math = sim::math;
using authoritative::Binding;
using authoritative::BindingContext;
using authoritative::ValueList;
using numeric::LuaNumber;
using authoritative::Value;
using authoritative::BindingContext;
using authoritative::ValueList;
using numeric::LuaNumber;

using namespace detail;

namespace {

// OPC-01: one presentation request of the verb_presentation_call verb: the Lua call name, then its words as text. It never reaches
// the world, the replay, a save or a hash (ScriptedTacticalSession::register_presentation_verb).
void stage_call(BindingContext& context, std::string_view name, std::vector<std::string> words) {
    ValueList arguments;
    arguments.reserve(words.size() + 1);
    arguments.push_back(Value::text(std::string(name)));
    for (auto& word : words) arguments.push_back(Value::text(std::move(word)));
    context.issue_command(std::string(verb_presentation_call), std::move(arguments));
}

void warn(BindingContext& context, const std::string& name, const std::string& what) {
    context.report(authoritative::codes::script_warning, name + " -- " + what);
}

// OPC-02: the Lua presentation calls of the original take what the stock scripts pass (a Boolean, a name string or nothing). A call
// of another shape is a warning that stages nothing, never a script error: the original's answer for a wrong shape was not
// confirmed in the debug build (unverified), and a raised error would retire the script that calls it.
bool no_arguments(BindingContext& context, const std::string& name, const ValueList& arguments) {
    if (arguments.empty()) return true;
    warn(context, name, "expected no parameters, got " + std::to_string(arguments.size()) + "; the call is ignored.");
    return false;
}

std::optional<bool> one_flag(BindingContext& context, const std::string& name, const ValueList& arguments) {
    if (arguments.size() != 1) {
        warn(context, name, "expected 1 parameter, got " + std::to_string(arguments.size()) + "; the call is ignored.");
        return std::nullopt;
    }
    if (const auto* flag = std::get_if<bool>(&arguments[0].data)) return *flag;
    if (const auto* value = std::get_if<LuaNumber>(&arguments[0].data)) return *value > LuaNumber(0);
    warn(context, name, "parameter 1 is not a Boolean; the call is ignored.");
    return std::nullopt;
}

std::optional<std::string> one_name(BindingContext& context, const std::string& name, const ValueList& arguments) {
    if (arguments.size() != 1) {
        warn(context, name, "expected 1 parameter, got " + std::to_string(arguments.size()) + "; the call is ignored.");
        return std::nullopt;
    }
    if (const auto* text = as_text(arguments[0])) return *text;
    warn(context, name, "parameter 1 is not a string; the call is ignored.");
    return std::nullopt;
}

// A call without arguments that stages one request (Stop_All_Music and its kind).
Binding bare_call(std::string name) {
    return [name = std::move(name)](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (no_arguments(context, name, arguments)) stage_call(context, name, {});
        return none();
    };
}

// A call with one Boolean (Allow_Localized_SFX and its kind): the request words are "1" or "0".
Binding flag_call(std::string name) {
    return [name = std::move(name)](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (const auto flag = one_flag(context, name, arguments)) stage_call(context, name, {*flag ? "1" : "0"});
        return none();
    };
}

// A call with one name string (Play_Music, Play_Bink_Movie): the request word is the name as written.
Binding name_call(std::string name) {
    return [name = std::move(name)](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (const auto text = one_name(context, name, arguments)) stage_call(context, name, {*text});
        return none();
    };
}

// An integer written without a locale: a fixed-point coordinate as its raw value, so the viewer reads it back exactly.
std::string raw_text(const math::Fixed value) { return std::to_string(value.raw()); }

// A call whose argument form the debug build has not confirmed and the viewer has no consumer for (the GUI component calls): it
// accepts any arguments, stages nothing and notes the gap once per call.
Binding inert_call(std::string name) {
    return [name = std::move(name)](BindingContext& context, const ValueList&) -> core::Result<ValueList> {
        context.report(authoritative::codes::unsupported_api, name + ": the battle GUI component layer is not hosted; the call is ignored");
        return none();
    };
}

void register_object_presentation_calls(authoritative::ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors) {
    const auto add = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_binding(name, std::move(binding)); !added) errors.push_back(added.error());
    };
    // OPC-03..OPC-07 (#8640): the audio, music, movie and speech calls. Each is a presentation request the viewer plays; none is a world
    // command. Written out (not looped) so the coverage scan reads each name from its registration.
    add("Allow_Localized_SFX", flag_call("Allow_Localized_SFX"));
    add("Weather_Audio_Pause", flag_call("Weather_Audio_Pause"));
    add("Stop_All_Music", bare_call("Stop_All_Music"));
    add("Play_Music", name_call("Play_Music"));
    add("Resume_Mode_Based_Music", bare_call("Resume_Mode_Based_Music"));
    add("Play_Bink_Movie", name_call("Play_Bink_Movie"));
    add("Stop_Bink_Movie", bare_call("Stop_Bink_Movie"));
    add("Stop_All_Speech", bare_call("Stop_All_Speech"));
    add("Master_Volume_Restore", bare_call("Master_Volume_Restore"));
    add("SFXManager.Allow_Ambient_VO", flag_call("SFXManager.Allow_Ambient_VO"));
    add("SFXManager.Allow_Enemy_Sighted_VO", flag_call("SFXManager.Allow_Enemy_Sighted_VO"));
    add("SFXManager.Allow_HUD_VO", flag_call("SFXManager.Allow_HUD_VO"));
    add("SFXManager.Allow_Localized_SFXEvents", flag_call("SFXManager.Allow_Localized_SFXEvents"));
    add("SFXManager.Allow_Unit_Reponse_VO", flag_call("SFXManager.Allow_Unit_Reponse_VO")); // the original's spelling
    // OPC-13 (#8640): Point_Camera_At(object or position) moves the battle camera to it (presentation only). The words are the three raw
    // coordinates and the object ID or "-". A first parameter without a position is a warning that stages nothing (the original's answer
    // was not confirmed: unverified).
    add("Point_Camera_At", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1) {
            warn(context, "Point_Camera_At", "expected 1 parameter, got " + std::to_string(arguments.size()) + "; the call is ignored.");
            return none();
        }
        const auto position = position_of(*host, arguments[0]);
        if (!position) {
            warn(context, "Point_Camera_At", "could not deduce a position from parameter 1; the call is ignored.");
            return none();
        }
        const ViewUnit* unit = live_object(*host, arguments[0]);
        stage_call(context, "Point_Camera_At", {raw_text(position->x), raw_text(position->y), raw_text(position->z),
            unit != nullptr ? std::to_string(unit->id) : std::string("-")});
        return none();
    });
    // OPC-20 (#8640): Scroll_Camera_To(position or object[, object]) scrolls the battle camera to the point, and on arrival follows the
    // optional second object. It is a battle call: no parameter is a script error (the original's text: it expected a position), a first
    // parameter that gives no position is a warning that stages nothing, and a second parameter that is no live object is ignored. The
    // words are the three raw coordinates and the object to follow, by ID, or "-". The viewer has no consumer for the scroll yet (open
    // fidelity item of the OPC rules), so the call is accepted and silent there.
    add("Scroll_Camera_To", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.empty()) return fail("Scroll_Camera_To -- Expected position parameter 1");
        const auto position = position_of(*host, arguments[0]);
        if (!position) {
            warn(context, "Scroll_Camera_To", "Invalid position.");
            return none();
        }
        const ViewUnit* follow = arguments.size() > 1 ? live_object(*host, arguments[1]) : nullptr;
        stage_call(context, "Scroll_Camera_To", {raw_text(position->x), raw_text(position->y), raw_text(position->z),
            follow != nullptr ? std::to_string(follow->id) : std::string("-")});
        return none();
    });
    // OPC-14 (#8640): Enable_Fog(flag) sets the map's fog master flag and re-applies the environment (R-FOG-03, docs/behaviour/
    // p1-effective-environment.md); it is valid only in a land battle. In a space battle the call is a warning and stages nothing.
    add("Enable_Fog", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const auto flag = one_flag(context, "Enable_Fog", arguments);
        if (!flag) return none();
        if (host->setup.domain == tactical::BattleDomain::space) {
            warn(context, "Enable_Fog", "only valid in a land tactical game; the call is ignored.");
            return none();
        }
        stage_call(context, "Enable_Fog", {*flag ? "1" : "0"});
        return none();
    });
    // OPC-15 (#8640): the GUI component and button-icon calls (Halo and TR scripts). Their argument forms are not confirmed in the debug
    // build (unverified) and the battle has no GUI component layer to address, so each accepts any arguments, does nothing and notes the
    // gap once per call.
    add("GUI_Component_Enable", inert_call("GUI_Component_Enable"));
    add("GUI_Component_Visibility", inert_call("GUI_Component_Visibility"));
    add("GUI_Component_Text", inert_call("GUI_Component_Text"));
    add("GUI_Button_Icon", inert_call("GUI_Button_Icon"));
    // OPC-10 (#8636): Attach_Particle_Effect(name[, bone]) puts a named particle effect on the object. The effect name is looked up in
    // the particle data by the viewer; the bone is optional (unverified: no stock script passes one). Nothing is answered: no stock
    // script keeps a result. A dead receiver is ignored.
    const auto method = [&](std::string_view name, Binding binding) {
        if (auto added = scripts.register_method(handle_game_object, name, std::move(binding)); !added) errors.push_back(added.error());
    };
    method("Attach_Particle_Effect", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        const std::size_t count = arguments.size() - 1;
        if (count < 1 || count > 2) {
            warn(context, "Attach_Particle_Effect", "expected 1 or 2 parameters, got " + std::to_string(count) + "; the call is ignored.");
            return none();
        }
        const std::string* effect = as_text(arguments[1]);
        const std::string* bone = count == 2 ? as_text(arguments[2]) : nullptr;
        if (effect == nullptr || (count == 2 && bone == nullptr)) {
            warn(context, "Attach_Particle_Effect", "the parameters are not strings; the call is ignored.");
            return none();
        }
        std::vector<std::string> words{std::to_string(unit->id), *effect};
        if (bone != nullptr) words.push_back(*bone);
        stage_call(context, "Attach_Particle_Effect", std::move(words));
        return none();
    });
}

} // namespace

// Registered only for a battle scheduler (a galactic goal mode binds none of them), beside register_battle_object_bindings.
void register_tactical_presentation(authoritative::ScriptScheduler& scripts, const HostPtr& host, std::vector<core::Diagnostic>& errors) {
    if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") return;
    const auto add = [&](std::string_view name, Binding binding) {
        // Lookups inside the call see the caller's own staged creations (SSU-08), as in the other battle registrations.
        binding = [call = std::move(binding)](BindingContext& context, const ValueList& arguments) {
            const PendingScope scope(context);
            return call(context, arguments);
        };
        if (auto added = scripts.register_binding(name, std::move(binding)); !added) errors.push_back(added.error());
    };
    // The global shares the member's root hide flag. Lua booleans are accepted as a documented superset of numbers.
    add("Hide_Object", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") return fail("Hide_Object: Command only valid in a tactical game.");
        if (arguments.size() < 2) return fail("Hide_Object expects an object and a float.");
        if (as_handle(arguments[0], handle_game_object) == nullptr)
            return fail("Hide_Object: Expected game object parameter.");
        const ViewUnit* unit = live_object(*host, arguments[0]);
        if (unit == nullptr) return none();
        bool hidden = true;
        if (const auto* value = std::get_if<LuaNumber>(&arguments[1].data)) hidden = *value > LuaNumber(0);
        else if (const auto* flag = std::get_if<bool>(&arguments[1].data)) hidden = *flag;
        else context.report(authoritative::codes::script_error, "Hide_Object: invalid parameter 2, expected a float.");
        // The viewer and the sounds know the battle's own ID, not the reference a script holds for a unit it created (SSU-12).
        context.issue_command(std::string(verb_hide_sound), {handle(handle_game_object, unit->id), boolean(hidden)});
        context.issue_command(std::string(verb_hide), {number(LuaNumber(static_cast<std::int64_t>(script_issuer(*host, unit->owner)))), arguments[0], boolean(hidden)});
        return none();
    });
    // Sub-object hides are transient presentation commands; they are not part of a checkpoint or canonical state.
    add("Hide_Sub_Object", [host](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (host->ai_world && host->ai_world->goal_mode() == "GALACTIC") return fail("Hide_Sub_Object: Command only valid in a tactical game.");
        if (arguments.size() < 3) return fail("Hide_Sub_Object expects an object, a float and a name.");
        if (as_handle(arguments[0], handle_game_object) == nullptr) return fail("Hide_Sub_Object: Expected game object parameter.");
        const auto* name = as_text(arguments[2]);
        if (!name) return fail("Hide_Sub_Object: Expected string parameter 3.");
        bool hidden = true;
        if (const auto* value = std::get_if<LuaNumber>(&arguments[1].data)) hidden = *value > LuaNumber(0);
        else if (const auto* flag = std::get_if<bool>(&arguments[1].data)) hidden = *flag;
        else context.report(authoritative::codes::script_error, "Hide_Sub_Object: invalid parameter 2, expected a float.");
        // Named by the battle's own ID, as in Hide_Object.
        if (const ViewUnit* unit = live_object(*host, arguments[0]); unit != nullptr)
            context.issue_command(std::string(verb_hide_sub_object),
                {handle(handle_game_object, unit->id), boolean(hidden), Value::text(*name)});
        return none();
    });
    // TSC-01..TSC-14: presentation requests of three verbs (authoritative/story_presentation.hpp); they never reach the world, the
    // replay, a save or a hash.
    struct PositionReader final : authoritative::StoryPositionReader {
        explicit PositionReader(HostPtr world) : host(std::move(world)) {}
        std::optional<std::array<math::Fixed, 3>> read(const BindingContext& context, const Value& value) const override {
            auto position = position_of(*host, value);
            // An object the script created earlier this tick stands where it was made (Create_Generic_Object, then a key).
            if (!position) if (const auto pending = pending_created_object(*host, context, value)) position = pending->position;
            if (!position) return std::nullopt;
            return std::array<math::Fixed, 3>{position->x, position->y, position->z};
        }
        std::uint32_t object_kind() const override { return handle_game_object; }
        // A map marker or prop row (BHR-01/BHR-07) stands still and no unit draws it.
        bool fixed_object(const std::uint64_t id) const override { return is_hint_object(id); }
        HostPtr host;
    };
    const std::shared_ptr<const authoritative::StoryPositionReader> story_host = std::make_shared<PositionReader>(host);
    // Written out (not looped) so the coverage scan reads each name from its registration.
    add("Set_Cinematic_Camera_Key", authoritative::story_camera_key_binding("Set_Cinematic_Camera_Key", false, false, story_host));
    add("Transition_Cinematic_Camera_Key", authoritative::story_camera_key_binding("Transition_Cinematic_Camera_Key", false, true, story_host));
    add("Set_Cinematic_Target_Key", authoritative::story_camera_key_binding("Set_Cinematic_Target_Key", true, false, story_host));
    add("Transition_Cinematic_Target_Key", authoritative::story_camera_key_binding("Transition_Cinematic_Target_Key", true, true, story_host));
    add("Start_Cinematic_Camera", authoritative::story_camera_start_binding("Start_Cinematic_Camera"));
    add("End_Cinematic_Camera", authoritative::story_camera_end_binding("End_Cinematic_Camera"));
    add("Start_Cinematic_Mode", authoritative::story_cinematic_mode_binding(true));
    add("End_Cinematic_Mode", authoritative::story_cinematic_mode_binding(false));
    add("Transition_To_Tactical_Camera", authoritative::story_to_tactical_binding("Transition_To_Tactical_Camera"));
    add("Fade_Screen_In", authoritative::story_fade_binding("Fade_Screen_In", authoritative::StoryRequestKind::fade_screen_in));
    add("Fade_Screen_Out", authoritative::story_fade_binding("Fade_Screen_Out", authoritative::StoryRequestKind::fade_screen_out));
    add("Fade_On", authoritative::story_fade_binding("Fade_On", authoritative::StoryRequestKind::fade_on));
    add("Fade_Off", authoritative::story_fade_binding("Fade_Off", authoritative::StoryRequestKind::fade_off));
    add("Set_New_Environment", authoritative::story_environment_binding("Set_New_Environment", authoritative::StoryRequestKind::environment_index));
    add("Set_Cinematic_Environment", authoritative::story_environment_binding("Set_Cinematic_Environment", authoritative::StoryRequestKind::environment_cinematic));
    register_object_presentation_calls(scripts, host, errors);
    // The Lua camera-effects lock is distinct from the tutorial reward lock.
    add("Lock_Controls", [](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 1) return fail("Lock_Controls expects one flag");
        if (const auto* value = std::get_if<LuaNumber>(&arguments[0].data)) {
            context.issue_command(std::string(verb_lock_controls), {boolean(*value > LuaNumber(0))});
            return none();
        }
        context.issue_command(std::string(verb_lock_controls), {boolean(false)});
        context.report(authoritative::codes::invalid_request, "Lock_Controls expects a number; controls unlocked");
        return none();
    });

}

} // namespace tactical_ai_detail
} // namespace eawr::script::foc
