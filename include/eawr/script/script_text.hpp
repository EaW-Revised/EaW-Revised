#pragma once
// The bytes of a Lua script and whether they may be compiled code (docs/lua-sandbox.md, "Compiled scripts"). Steam has its
// scripts as source text; the older editions have the same scripts only compiled. Compiled code is accepted from the
// game's own archives alone, so this type carries where the bytes come from, from the read to the Lua loader.
#include "eawr/core/result.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eawr::script {

class ScriptText final {
public:
    ScriptText() = default;
    // Text from anywhere: if these bytes are compiled code, they are refused.
    ScriptText(std::string bytes) : bytes_(std::move(bytes)) {}
    ScriptText(const char* text) : bytes_(text) {}

    [[nodiscard]] const std::string& bytes() const noexcept { return bytes_; }
    [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
    [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }
    [[nodiscard]] bool compiled() const noexcept { return !bytes_.empty() && bytes_.front() == '\x1b'; }
    // Compiled code from one of the game's own archives; false for every source text.
    [[nodiscard]] bool from_game_archive() const noexcept { return from_game_archive_; }

    friend bool operator==(const ScriptText&, const ScriptText&) = default;

private:
    friend core::Result<ScriptText> read_script(const vfs::Vfs& files, std::string_view logical_path);
    std::string bytes_;
    bool from_game_archive_{false};
};

// The script that wins at this path (CS-02). The only function that makes a ScriptText whose compiled code is accepted.
[[nodiscard]] core::Result<ScriptText> read_script(const vfs::Vfs& files, std::string_view logical_path);

// Scripts by logical path.
class ScriptModules final : public std::map<std::string, ScriptText> {
public:
    using std::map<std::string, ScriptText>::map;
    ScriptModules() = default;
    ScriptModules(const std::map<std::string, std::string>& texts) : map(texts.begin(), texts.end()) {}
};

// The native Lua 5.0.2 chunk of an accepted compiled script, its functions named `chunk_name`; nullopt for any other script
// and for a chunk that is not well formed.
[[nodiscard]] std::optional<std::string> native_chunk(const ScriptText& script, std::string_view chunk_name);

// A script's text for the engine's searches (names it calls, types it mentions): the source without its comments, or for an
// accepted compiled script a listing of its globals, fields, literals and calls. Empty for a compiled script that is refused.
class SearchableScript final {
public:
    explicit SearchableScript(const ScriptText& script); // `script` must outlive this object
    explicit SearchableScript(ScriptText&&) = delete;
    SearchableScript(const SearchableScript&) = delete;
    SearchableScript& operator=(const SearchableScript&) = delete;
    [[nodiscard]] std::string_view text() const noexcept { return listing_ ? std::string_view(*listing_) : source_; }

private:
    std::string_view source_;
    std::optional<std::string> listing_;
};

} // namespace eawr::script
