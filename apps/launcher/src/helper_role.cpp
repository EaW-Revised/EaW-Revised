#include "helper_role.hpp"
#include "../../../src/presentation/shader_stage/role_switch.hpp"

#include <algorithm>

namespace eawr::launcher {
namespace {
namespace role = eawr::presentation::shader_runtime::helper;
bool is_number(const std::wstring_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](const wchar_t letter) { return letter >= L'0' && letter <= L'9'; });
}
} // namespace

HelperCall helper_call(const int count, const wchar_t* const* const arguments, const bool marked, const std::wstring_view line) noexcept {
    using Kind = HelperCall::Kind;
    if (count < 1 || arguments == nullptr)
        return {marked || line.find(role::role_switch) != std::wstring_view::npos ? Kind::refused : Kind::launcher, {}};
    bool named = false;
    for (int index = 1; index < count; ++index) named = named || role::role_switch == arguments[index];
    if (!marked && !named) return {};
    if (!marked || count != 8 || role::role_switch != arguments[1] || role::role_number != arguments[2]
        || !is_number(arguments[4]) || !is_number(arguments[5]) || !is_number(arguments[6]) || std::wstring_view(arguments[7]).empty())
        return {Kind::refused, {}};
#if EAWR_CRASH_WRITER_DEFAULT_PROCESS
    if (role::role_crash == arguments[3]) {
        if (role::role_crash != arguments[7]) return {Kind::refused, {}};
        return {Kind::crash, {arguments[4], arguments[5], arguments[6], arguments[7]}};
    }
#endif
    if (role::role_shader != arguments[3] && role::role_film != arguments[3]) return {Kind::refused, {}};
    return {role::role_film == arguments[3] ? Kind::film : Kind::shader, {arguments[4], arguments[5], arguments[6], arguments[7]}};
}

} // namespace eawr::launcher
