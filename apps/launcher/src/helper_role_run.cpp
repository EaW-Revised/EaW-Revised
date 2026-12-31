// EAWR.exe as a helper of the game: the record the game looks for in the file, and the start itself. Nothing of the
// launcher is used here, and no window library: those are loaded on demand (apps/launcher/CMakeLists.txt).
#include "helper_role.hpp"
#include "../../../src/presentation/shader_stage/helper_role.hpp"
#include "../../viewer/bink_helper/serve.hpp"
#include "../../viewer/shader_helper/serve.hpp"

#if EAWR_CRASH_WRITER_DEFAULT_PROCESS
#include "../../viewer/src/crash_writer.hpp"
#endif
#include <windows.h>
#include <cstdlib>
#include <string_view>

namespace eawr::launcher {
namespace role = eawr::presentation::shader_runtime::helper;
static_assert(std::string_view(EAWR_LAUNCHER_BUILD).size() <= sizeof(role::RoleRecord::build), "the identity of the build fits into the record");
// finish_kit.py and the game look for these bytes. The number is read from here at each start, so the record stays in the file.
extern const role::RoleRecord helper_role_record;
constinit const role::RoleRecord helper_role_record = role::role_record(EAWR_LAUNCHER_BUILD);

std::optional<int> run_as_helper() noexcept {
    // The arguments as the C runtime read them: CommandLineToArgvW would load shell32.
    const bool marked = GetEnvironmentVariableW(role::role_variable, nullptr, 0) != 0;
    const auto call = helper_call(__argc, __wargv, marked, GetCommandLineW());
    if (call.kind == HelperCall::Kind::launcher) return std::nullopt;
    const volatile std::uint32_t& offered = helper_role_record.role;
    if (call.kind == HelperCall::Kind::refused || offered != role::role_version) return kExitHelperRefused;
#if EAWR_CRASH_WRITER_DEFAULT_PROCESS
    if (call.kind == HelperCall::Kind::crash) return crash::serve(call.values[0], call.values[1], call.values[2]);
#endif
    if (call.kind == HelperCall::Kind::film) return bink_helper::serve(call.values[0], call.values[1], call.values[2], call.values[3]);
    return shader_helper::serve(call.values[0], call.values[1], call.values[2], call.values[3]);
}

} // namespace eawr::launcher
