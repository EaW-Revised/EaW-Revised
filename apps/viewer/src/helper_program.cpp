#include "helper_program.hpp"
#include "eawr/core/build_identity.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>

namespace eawr::presentation::godot_backend {
namespace {
std::filesystem::path native(const godot::String& text) { return ViewerPath(std::string(text.utf8().get_data())).native(); }
} // namespace
HelperProgram helper_program(const char* const own) {
    const auto project = native(godot::ProjectSettings::get_singleton()->globalize_path(own));
    const auto release = project.parent_path().parent_path().parent_path();
    HelperProgram result;
    // The launcher names its own file: exactly that path has run on this computer, and no other spelling of it is used.
    const auto arguments = godot::OS::get_singleton()->get_cmdline_user_args();
    for (std::int64_t index = 0; index + 1 < arguments.size(); ++index)
        if (arguments[index] == godot::String("--eawr-helper-program")) result.path = native(arguments[index + 1]);
    std::error_code error;
    // Started without the launcher: an installed game has a runtime.json beside its project folder and no other helper. A source
    // tree and the graphics hosts have the small programs in the project.
    if (result.path.empty() && std::filesystem::is_regular_file(release / "runtime.json", error)) result.path = (release / "EAWR.exe").make_preferred();
    if (result.path.empty()) {
        result.path = project;
    } else {
        // The whole identity with the commit: two builds of one version must not pass as each other.
        result.role_build = std::string(core::build_identity());
    }
    return result;
}
} // namespace eawr::presentation::godot_backend
