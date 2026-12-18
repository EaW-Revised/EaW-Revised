#include "eawr/script/script_text.hpp"

#include "eawr/script/pglua.hpp"
#include "eawr/vfs/vfs.hpp"
#include "pglua_prototype.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace eawr::script {
namespace {

std::span<const std::byte> as_bytes(const std::string_view text) { return std::as_bytes(std::span(text.data(), text.size())); }

constexpr std::uint32_t constant_base = 250; // an operand from here on is a constant, below it a register

bool identifier(const std::string_view text) {
    const auto letter = [](const char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    return !text.empty() && letter(text.front())
        && std::all_of(text.begin(), text.end(), [&](const char c) { return letter(c) || (c >= '0' && c <= '9'); });
}

// `t.NAME` and `t["NAME"]` compile to the same instruction. A name in capitals that is assigned into a global table is taken
// as the second: a table keyed by object type names (compiled_scripts_stock checks the answers against the source).
bool capitals(const std::string_view text) {
    return std::none_of(text.begin(), text.end(), [](const char c) { return c >= 'a' && c <= 'z'; });
}

std::string quoted_literal(const std::string_view text) {
    const char quote = text.find('"') == std::string_view::npos ? '"' : '\'';
    std::string out(1, quote);
    for (const char c : text) {
        if (c == '\\' || c == quote) out.push_back('\\');
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\0') out += "\\0";
        else out.push_back(c);
    }
    out.push_back(quote);
    return out;
}

// The source without its comments, or nullopt when it has none (CS-04). As Lua 5.0 reads it: "--[[" runs to the matching
// "]]" with nested pairs counted, any other "--" to the end of the line, and a comment mark inside a string is text.
std::optional<std::string> without_comments(const std::string_view source) {
    const auto long_end = [&](std::size_t at) { // `at` is the opening "[["
        int depth = 0;
        while (at + 1 < source.size()) {
            const auto pair = source.substr(at, 2);
            if (pair == "[[") {
                ++depth;
                at += 2;
            } else if (pair == "]]") {
                at += 2;
                if (--depth == 0) return at;
            } else {
                ++at;
            }
        }
        return source.size();
    };
    std::optional<std::string> out;
    std::size_t kept = 0; // the source before this is in `out`
    for (std::size_t at = 0; at < source.size();) {
        const char c = source[at];
        if (c == '"' || c == '\'') {
            for (++at; at < source.size() && source[at] != c && source[at] != '\n'; ++at)
                if (source[at] == '\\') ++at;
            ++at;
        } else if (source.substr(at, 2) == "[[") {
            at = long_end(at);
        } else if (source.substr(at, 2) == "--") {
            const std::size_t end = source.substr(at + 2, 2) == "[[" ? long_end(at + 2) : std::min(source.find('\n', at + 2), source.size());
            if (!out) out.emplace();
            out->append(source.substr(kept, at - kept));
            out->push_back(' ');
            kept = at = end;
        } else {
            ++at;
        }
    }
    if (out) out->append(source.substr(kept));
    return out;
}

// Follows which registers hold a global or a string literal, so that a literal is listed where the script uses it: as
// a call's argument, as part of a concatenation, or by itself.
class Listing final {
public:
    explicit Listing(std::string& out) : out_(out) {}

    void function(const pglua::Prototype& prototype) {
        std::map<std::uint32_t, Held> held;
        // A jump's target joins two paths: what the skipped instructions loaded is no longer certain to be there.
        std::map<std::size_t, std::size_t> joins;
        for (std::size_t pc = 0; pc < prototype.code.size(); ++pc) {
            const std::uint32_t word = prototype.code[pc];
            if ((word & 0x3fU) != 20U) continue;
            const auto target = static_cast<std::int64_t>(pc) + 1 + static_cast<std::int64_t>((word >> 6U) & 0x3ffffU) - 131071;
            if (target <= static_cast<std::int64_t>(pc)) continue;
            const auto [at, added] = joins.emplace(static_cast<std::size_t>(target), pc);
            if (!added) at->second = std::min(at->second, pc);
        }
        const auto text = [&](const std::uint32_t constant) -> const std::string* {
            const auto& value = prototype.constants[constant];
            return value.tag == 4 ? &value.string.bytes : nullptr;
        };
        const auto drop = [&](const std::uint32_t reg) {
            const auto found = held.find(reg);
            if (found == held.end()) return;
            if (!found->second.global) statement(quoted_literal(found->second.text));
            held.erase(found);
        };
        const auto drop_from = [&](const std::uint32_t first) {
            while (true) {
                const auto found = held.lower_bound(first);
                if (found == held.end()) return;
                drop(found->first);
            }
        };
        const auto value = [&](const std::uint32_t operand) {
            if (operand < constant_base) return;
            if (const auto* literal = text(operand - constant_base)) statement(quoted_literal(*literal));
        };
        // A key is in a register when its constant's number is too high for an operand.
        const auto key = [&](const std::uint32_t operand, const bool into_global) {
            std::string name;
            if (operand >= constant_base) {
                const auto* literal = text(operand - constant_base);
                if (!literal) return;
                name = *literal;
            } else {
                const auto found = held.find(operand);
                if (found == held.end() || found->second.global) return;
                name = found->second.text;
                held.erase(found);
            }
            statement(identifier(name) && !(into_global && capitals(name)) ? "_." + name : quoted_literal(name));
        };
        for (std::size_t pc = 0; pc < prototype.code.size(); ++pc) {
            if (const auto join = joins.find(pc); join != joins.end()) {
                std::vector<std::uint32_t> uncertain;
                for (const auto& [reg, what] : held) if (what.pc > join->second) uncertain.push_back(reg);
                for (const auto reg : uncertain) drop(reg);
            }
            const std::uint32_t word = prototype.code[pc];
            const std::uint32_t a = word >> 24U;
            const std::uint32_t b = (word >> 15U) & 0x1ffU;
            const std::uint32_t c = (word >> 6U) & 0x1ffU;
            const std::uint32_t bx = (word >> 6U) & 0x3ffffU;
            switch (word & 0x3fU) {
            case 1: // LOADK
                drop(a);
                if (const auto* literal = text(bx)) held[a] = {*literal, pc, false};
                break;
            case 5: // GETGLOBAL
                drop(a);
                if (const auto* name = text(bx)) { statement(*name); held[a] = {*name, pc, true}; }
                break;
            case 7: // SETGLOBAL
                if (const auto* name = text(bx)) statement(*name);
                break;
            case 6: // GETTABLE
                key(c, false);
                drop(a);
                break;
            case 11: // SELF
                key(c, false);
                drop(a);
                drop(a + 1);
                break;
            case 9: // SETTABLE
                key(b, held.contains(a) && held.at(a).global);
                value(c);
                break;
            case 12: case 13: case 14: case 15: // arithmetic
                value(b);
                value(c);
                drop(a);
                break;
            case 21: case 22: case 23: // comparisons
                value(b);
                value(c);
                break;
            case 3: // LOADNIL
                for (std::uint32_t reg = a; reg <= b; ++reg) drop(reg);
                break;
            case 19: { // CONCAT
                std::string joined = "_";
                for (std::uint32_t reg = b; reg <= c; ++reg) {
                    const auto found = held.find(reg);
                    joined += " .. ";
                    joined += found == held.end() || found->second.global ? "_" : quoted_literal(found->second.text);
                    held.erase(reg);
                }
                statement(joined);
                drop(a);
                break;
            }
            case 25: case 26: call(held, a, b, prototype.max_stack); drop_from(a); break; // CALL, TAILCALL
            case 31: case 32: drop_from(a + 1); break; // SETLIST, SETLISTO
            case 34: // CLOSURE, then one pseudo instruction per upvalue
                drop(a);
                function(prototype.nested[bx]);
                pc += prototype.nested[bx].upvalues;
                break;
            case 0: case 2: case 4: case 10: case 16: case 17: case 18: drop(a); break; // the other writes of one register
            default: break;
            }
        }
        drop_from(0);
    }

private:
    struct Held {
        std::string text;
        std::size_t pc{0};
        bool global{false};
    };

    void statement(const std::string& text) { out_ += text; out_ += ";\n"; }

    void call(std::map<std::uint32_t, Held>& held, const std::uint32_t a, const std::uint32_t b, const std::uint32_t max_stack) {
        const auto callee = held.find(a);
        if (callee == held.end() || !callee->second.global) return;
        std::string text = callee->second.text + "(";
        // b == 0: the arguments run up to the results of the call before, so their number is open.
        const std::uint32_t end = b == 0 ? max_stack : a + b;
        for (std::uint32_t reg = a + 1; reg < end; ++reg) {
            const auto found = held.find(reg);
            if (reg != a + 1) text += ", ";
            text += found == held.end() || found->second.global ? "_" : quoted_literal(found->second.text);
            if (found != held.end()) held.erase(found);
        }
        statement(text + ")");
    }

    std::string& out_;
};

} // namespace

core::Result<ScriptText> read_script(const vfs::Vfs& files, const std::string_view logical_path) {
    using Result = core::Result<ScriptText>;
    const auto bytes = files.open(logical_path);
    if (!bytes) return Result::failure(bytes.error());
    ScriptText script(std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
    if (script.compiled()) {
        const auto record = files.stat(logical_path);
        if (!record) return Result::failure(record.error());
        script.from_game_archive_ = record.value().origin == vfs::AssetOrigin::archive
            && (record.value().layer_id == "base" || record.value().layer_id == "expansion");
    }
    return Result::success(std::move(script));
}

std::optional<std::string> native_chunk(const ScriptText& script, const std::string_view chunk_name) {
    if (!script.from_game_archive()) return std::nullopt;
    const auto converted = convert_pglua(as_bytes(script.bytes()), std::string(chunk_name), std::nullopt, chunk_name);
    if (!converted) return std::nullopt;
    const auto& chunk = converted.value().bytes;
    return std::string(reinterpret_cast<const char*>(chunk.data()), chunk.size());
}

SearchableScript::SearchableScript(const ScriptText& script) : source_(script.bytes()) {
    if (!script.compiled()) {
        listing_ = without_comments(source_);
        return;
    }
    listing_.emplace();
    if (!script.from_game_archive()) return;
    if (const auto root = pglua::decode(as_bytes(script.bytes()), "listing")) Listing(*listing_).function(root.value());
}

} // namespace eawr::script
