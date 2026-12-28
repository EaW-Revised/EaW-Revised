#include "eawr/script/program_identity.hpp"

#include "eawr/core/sha256.hpp"
#include "sflua_sandbox.hpp"

#include <map>
#include <mutex>
#include <new>
#include <span>
#include <string>
#include <utility>

namespace eawr::script {
namespace {

std::array<std::uint8_t, 32> tagged(std::string tag, const std::span<const std::uint8_t> bytes) {
    tag.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return core::sha256(std::span(reinterpret_cast<const std::uint8_t*>(tag.data()), tag.size()));
}

} // namespace

std::array<std::uint8_t, 32> program_digest(const ScriptText& script) {
    using Key = std::pair<std::array<std::uint8_t, 32>, bool>;
    static std::mutex mutex;
    static std::map<Key, std::array<std::uint8_t, 32>> known;
    const std::span bytes(reinterpret_cast<const std::uint8_t*>(script.bytes().data()), script.bytes().size());
    const Key key{core::sha256(bytes), script.from_game_archive()};
    {
        const std::lock_guard lock(mutex);
        if (const auto found = known.find(key); found != known.end()) return found->second;
    }
    const auto program = sflua::Sandbox::program_sha256(script);
    const auto digest = program ? tagged("program", *program) : tagged("bytes", key.first);
    const std::lock_guard lock(mutex);
    return known.emplace(key, digest).first->second;
}

std::string compile_problem(const std::string& path, const std::string& text) {
    const auto sandbox = sflua::Sandbox::open(sflua::SandboxLimits{});
    if (!sandbox) throw std::bad_alloc();
    const sflua::Sandbox::Scope scope(*sandbox);
    if (sandbox->load_script(ScriptText(text), "@" + path) == 0) return {};
    const char* message = sflua::lua_tostring(sandbox->state(), -1);
    return message ? message : "unknown error";
}

} // namespace eawr::script
