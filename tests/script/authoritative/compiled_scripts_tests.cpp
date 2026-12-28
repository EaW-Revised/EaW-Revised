// Compiled scripts (docs/lua-sandbox.md, "Compiled scripts").
//
//   compiled_scripts_tests contracts | stock
//
// contracts needs no game files: which compiled scripts are accepted. stock reads the installed game. For every script
// that it has both compiled and as source, it compares the two: the program, the memory account, the text searches, and a
// run on the game's library with a save and a load. No expected value from the game is kept here; it prints names only.

#include "../../support/env.hpp"
#include "../../support/runtime_path.hpp"
#include "../../support/temp_dir.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/units/script_type_names.hpp"
#include "eawr/vfs/vfs.hpp"
#include "harness.hpp"
#include "p0_oracle.hpp"
#include "sflua_persist.hpp"
#include "sflua_sandbox.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace eawr::script::authoritative::test;
namespace script = eawr::script;
namespace units = eawr::units;
namespace numeric = eawr::script::numeric;
namespace vfs = eawr::vfs;

// The logical sizes of docs/lua-sandbox.md, "Memory quota".

struct Pair {
    script::ScriptText compiled;
    script::ScriptText source;
};
using Corpus = std::map<std::string, Pair>; // by path

// What a native chunk computes: everything but the debug information (source name, lines inside functions, local names),
// which the compiled scripts do not have.
class Program final {
public:
    explicit Program(const std::string_view chunk) : chunk_(chunk) {
        if (chunk.size() < header) { good_ = false; return; }
        at_ = header;
        function();
        good_ = good_ && at_ == chunk_.size();
    }
    [[nodiscard]] bool good() const { return good_; }
    [[nodiscard]] const std::string& text() const { return text_; }
    [[nodiscard]] std::size_t functions() const { return functions_; }

private:
    static constexpr std::size_t header = 14 + sizeof(double);
    static constexpr std::uint8_t number_tag = 3, string_tag = 4;

    std::string_view take(const std::size_t size) {
        if (!good_ || size > chunk_.size() - at_) { good_ = false; return {}; }
        const auto part = chunk_.substr(at_, size);
        at_ += size;
        return part;
    }
    template <typename T> T number() {
        T value{};
        const auto part = take(sizeof(T));
        if (part.size() == sizeof(T)) std::memcpy(&value, part.data(), sizeof(T));
        return value;
    }
    void keep(const std::size_t size) { text_ += take(size); }
    std::size_t count() {
        const auto value = number<std::int32_t>();
        if (value < 0) good_ = false;
        text_ += std::to_string(value) + ":";
        return good_ ? static_cast<std::size_t>(value) : 0;
    }
    void function() {
        ++functions_;
        take(number<std::size_t>());
        keep(4 + 4); // first line; upvalues, parameters, vararg, stack
        take(sizeof(std::int32_t) * static_cast<std::size_t>(std::max(0, number<std::int32_t>())));
        for (auto left = number<std::int32_t>(); good_ && left > 0; --left) {
            take(number<std::size_t>());
            take(8);
        }
        for (auto left = number<std::int32_t>(); good_ && left > 0; --left) take(number<std::size_t>());
        for (auto left = count(); good_ && left > 0; --left) {
            const auto tag = number<std::uint8_t>();
            text_ += std::to_string(tag) + ",";
            if (tag == number_tag) keep(sizeof(double));
            else if (tag == string_tag) { const auto size = number<std::size_t>(); text_ += std::to_string(size) + ":"; keep(size); }
            else if (tag != 0) good_ = false;
        }
        for (auto left = count(); good_ && left > 0; --left) function();
        keep(4 * count());
    }

    std::string_view chunk_;
    std::size_t at_{0};
    std::string text_;
    std::size_t functions_{0};
    bool good_{true};
};

bool loads(const script::ScriptText& text) {
    const auto sandbox = script::sflua::Sandbox::open({});
    const script::sflua::Sandbox::Scope scope(*sandbox);
    return sandbox->load_script(text, "@test") == 0;
}

// The sandbox's memory account after loading a script: the charge, and what a measurement then counts. The long string
// makes the measurement due; nothing holds it.
std::pair<std::uint64_t, std::uint64_t> account(const script::ScriptText& text, const std::string& name) {
    const auto sandbox = script::sflua::Sandbox::open({});
    const script::sflua::Sandbox::Scope scope(*sandbox);
    const auto before = sandbox->memory_charged();
    if (sandbox->load_script(text, name) != 0) return {};
    const auto charged = sandbox->memory_charged() - before;
    const std::string filler(std::size_t{1} << 20U, 'x');
    script::sflua::lua_pushlstring(sandbox->state(), filler.data(), filler.size());
    script::sflua::lua_settop(sandbox->state(), -2);
    sandbox->settle_memory();
    return {charged, sandbox->memory_measured()};
}

std::string fixture(const std::string_view name) {
    std::ifstream stream(eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tests/script/fixtures", EAWR_SCRIPT_FIXTURES) / name);
    std::string bytes;
    for (unsigned value = 0; stream >> std::hex >> value;) bytes.push_back(static_cast<char>(value));
    return bytes;
}

void write(const std::filesystem::path& path, const std::string& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

// The bytes of a .meg archive with these files.
std::string meg(const std::vector<std::pair<std::string, std::string>>& entries) {
    std::string out;
    const auto number = [&](const std::size_t value, const unsigned bytes) {
        for (unsigned index = 0; index < bytes; ++index) out.push_back(static_cast<char>((value >> (8U * index)) & 0xffU));
    };
    std::size_t payload = 8;
    for (const auto& [name, data] : entries) payload += 2 + name.size() + 20;
    number(entries.size(), 4);
    number(entries.size(), 4);
    for (const auto& [name, data] : entries) { number(name.size(), 2); out += name; }
    for (std::size_t index = 0; index < entries.size(); ++index) {
        number(0, 4); // the name's CRC, which the reader does not use
        number(index, 4);
        number(entries[index].second.size(), 4);
        number(payload, 4);
        number(index, 4);
        payload += entries[index].second.size();
    }
    for (const auto& [name, data] : entries) out += data;
    return out;
}

struct TempTree {
    std::filesystem::path root = std::filesystem::temp_directory_path()
        / ("eawr-compiled-scripts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    TempTree() { std::filesystem::create_directories(root); }
    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;
    ~TempTree() { eawr::testing::remove_temp_directory(root); }
};

std::optional<vfs::Vfs> mount(const std::vector<vfs::LayerRoot>& roots) {
    auto chain = vfs::resolve_manifest_chain(roots);
    expect(chain.has_value(), "the folders resolve: " + (chain ? std::string() : chain.error().message));
    if (!chain) return std::nullopt;
    std::vector<vfs::MountSpec> specs;
    for (auto& resolved : chain.value()) specs.push_back(std::move(resolved.mount));
    auto mounted = vfs::Vfs::mount(specs);
    expect(mounted.has_value(), "the folders mount: " + (mounted ? std::string() : mounted.error().message));
    if (!mounted) return std::nullopt;
    return std::move(mounted).value();
}

// Our own compiler's chunk rewritten into the game's compiled format, without debug records.
template <typename T> T read_native(std::string_view& in) {
    T value{};
    std::memcpy(&value, in.data(), sizeof(T));
    in.remove_prefix(sizeof(T));
    return value;
}

template <typename T> void append_value(std::string& out, const T value) {
    out.append(reinterpret_cast<const char*>(&value), sizeof(T));
}

void move_bytes(std::string_view& in, std::string& out, const std::size_t size) {
    out += in.substr(0, size);
    in.remove_prefix(size);
}

void pglua_string(std::string_view& in, std::string& out) {
    const auto size = read_native<std::size_t>(in);
    append_value(out, static_cast<std::uint32_t>(size));
    move_bytes(in, out, size);
}

void pglua_function(std::string_view& in, std::string& out, std::int32_t& persistence) {
    pglua_string(in, out);                             // source
    append_value(out, read_native<std::int32_t>(in));  // first line
    append_value(out, ++persistence);
    move_bytes(in, out, 4);                            // upvalues, parameters, vararg, stack
    in.remove_prefix(sizeof(std::int32_t) * static_cast<std::size_t>(read_native<std::int32_t>(in))); // lines
    for (auto left = read_native<std::int32_t>(in); left > 0; --left) {
        in.remove_prefix(read_native<std::size_t>(in));
        in.remove_prefix(8);
    }
    for (auto left = read_native<std::int32_t>(in); left > 0; --left) in.remove_prefix(read_native<std::size_t>(in));
    for (int empty = 0; empty < 3; ++empty) append_value(out, std::int32_t{0});
    auto count = read_native<std::int32_t>(in);
    append_value(out, count);
    for (; count > 0; --count) {
        const auto tag = read_native<std::uint8_t>(in);
        append_value(out, tag);
        if (tag == LUA_TNUMBER) move_bytes(in, out, sizeof(double));
        else if (tag == LUA_TSTRING) pglua_string(in, out);
    }
    count = read_native<std::int32_t>(in);
    append_value(out, count);
    for (; count > 0; --count) pglua_function(in, out, persistence);
    count = read_native<std::int32_t>(in);
    append_value(out, count);
    move_bytes(in, out, 4 * static_cast<std::size_t>(count));
}

std::string as_compiled(const std::string& source) {
    const auto sandbox = script::sflua::Sandbox::open({});
    const script::sflua::Sandbox::Scope scope(*sandbox);
    expect(sandbox->load_source(source, "@compiled") == 0, "the source compiles");
    std::string native;
    script::sflua::lua_dump(
        sandbox->state(),
        [](script::sflua::lua_State*, const void* bytes, std::size_t size, void* out) {
            static_cast<std::string*>(out)->append(static_cast<const char*>(bytes), size);
            return 1;
        },
        &native);
    // The format's header (tests/script/acceptance), of the same length as the native one.
    constexpr unsigned char header[] = {0x1b, 0x4c, 0x75, 0x70, 0x51, 0x01, 0x04, 0x04, 0x04, 0x06, 0x08, 0x09, 0x09, 0x08, 0xb6,
        0x09, 0x93, 0x68, 0xe7, 0xf5, 0x7d, 0x41};
    std::string out(reinterpret_cast<const char*>(header), sizeof(header));
    std::string_view rest = std::string_view(native).substr(sizeof(header));
    std::int32_t persistence = 0;
    pglua_function(rest, out, persistence);
    return out;
}

// CS-07: the chunk that a script keeps from its first load under `name`; empty when there is none.
std::string kept(const script::ScriptText& text, const std::string_view name) {
    const auto chunk = text.loaded_chunks() ? text.loaded_chunks()->find(name) : nullptr;
    return chunk ? *chunk : std::string();
}

// A later load equals a first one: the program, the memory account, the kept chunk.
void check_reload(const script::ScriptText& text, const std::string& name, const std::string& what) {
    const script::ScriptText copy = text; // copies share the kept chunk
    const auto first = account(text, name);
    const std::string chunk = kept(text, name);
    expect(first.first != 0 && !chunk.empty() && kept(copy, name) == chunk, "the first load keeps a chunk: " + what);
    expect(account(copy, name) == first, "a later load has the same memory account: " + what);
    if (text.compiled()) {
        expect(chunk == script::native_chunk(text, name).value_or(""), "the kept chunk is the converted one: " + what);
    } else { // against a script that was never loaded before
        const script::ScriptText fresh(text.bytes());
        expect(account(fresh, name) == first && kept(fresh, name) == chunk, "a compile of its own keeps the same chunk: " + what);
    }
    const Program left(chunk), right(kept(copy, name));
    expect(left.good() && left.text() == right.text(), "the kept chunk is well formed: " + what);
}

void reload_contracts() {
    const std::string source = "local limit = 3\nfunction Count(n)\n local sum = 0\n for i = 1, n do sum = sum + i end\n"
        " return function() return sum, limit, nil, true, 'text' end\nend\n";
    const script::ScriptText text(source);
    check_reload(text, "@one", "a source");
    expect(kept(text, "@two").empty() && loads(text) && kept(text, "@test") != kept(text, "@one"), "each name has its own chunk");
    expect(text == script::ScriptText(source) && !(text == script::ScriptText(source + " ")), "a kept chunk is not part of a script's value");
    const script::ScriptText broken("x = = 1"), refused(kept(text, "@one"));
    expect(!loads(broken) && !loads(broken) && kept(broken, "@test").empty(), "a script that does not compile keeps nothing");
    expect(refused.compiled() && !loads(refused) && kept(refused, "@test").empty(), "our own chunk is refused as a script");

    // The first loads of one script on several threads.
    const script::ScriptText shared(source);
    std::vector<std::pair<std::uint64_t, std::uint64_t>> accounts(8);
    std::vector<std::thread> threads;
    for (auto& result : accounts) threads.emplace_back([&result, copy = shared] { result = account(copy, "@one"); });
    for (auto& thread : threads) thread.join();
    expect(std::all_of(accounts.begin(), accounts.end(), [&](const auto& value) { return value == account(text, "@one"); })
        && kept(shared, "@one") == kept(text, "@one"), "loads on several threads agree");
}

// CS-07: a require inside a sort comparator fails in the compiler's own tables. A chunk kept by another load must not
// change that: the script catches the error, and its charges and text are in the state.
void sort_comparator_contracts() {
    const std::string path = "Library/M.lua";
    const std::string name = "@" + *auth::ModuleManifest::normalise(path);
    const std::string main = "function main()\n local seen\n local list = {2, 1}\n table.sort(list, function(a, b)\n"
        "  local ok, problem = pcall(require, 'M')\n  seen = tostring(ok) .. ' ' .. tostring(problem)\n  return a < b end)\n"
        " Seen = seen\n Test_Report(seen, list[1], list[2])\nend\nCreate_Thread('main')\n";
    struct Run {
        std::string digest, save;
        std::vector<std::string> commands, diagnostics;
        bool operator==(const Run&) const = default;
    };
    const auto run = [&](const script::ScriptText& module) {
        Session session = make_session({{"Main.lua", main}, {path, module}});
        const std::string error = run_script(session, 3);
        expect(error.empty(), "the sorting script starts: " + error);
        auto saved = session.scheduler->save();
        expect(saved.has_value(), "the sorting script's session saves");
        return Run{session.scheduler->state_digest(), saved ? std::move(saved).value() : std::string(),
            std::move(session.commands), std::move(session.diagnostics)};
    };
    const script::ScriptText cold("return 42"), warm("return 42");
    expect(loads(warm) && account(warm, name).first != 0 && !kept(warm, name).empty(), "another state has loaded the module");
    const Run first = run(cold), second = run(warm);
    expect(kept(cold, name).empty(), "a load inside a comparator keeps nothing");
    expect(first.commands.size() == 1 && any_contains(first.commands, "EAWR-SCRIPT-0206"), "the comparator's error\n" + joined(first.commands));
    expect(first == second, "a kept chunk changes nothing inside a comparator\n" + joined(first.commands) + joined(second.commands));

    // The same at the loader: charge, status and text of each load made inside one comparator.
    const auto inside = [](const script::ScriptText& module, const std::string& chunk_name) {
        struct Call {
            script::sflua::Sandbox* sandbox;
            const script::ScriptText* module;
            const std::string* chunk_name;
            int status;
            std::uint64_t charged;
            std::string text;
        };
        const auto sandbox = script::sflua::Sandbox::open({});
        const script::sflua::Sandbox::Scope scope(*sandbox);
        sandbox->set_budget(100000);
        static Call* call = nullptr;
        Call mine{sandbox.get(), &module, &chunk_name, -1, 0, {}};
        call = &mine;
        auto* state = sandbox->state();
        script::sflua::lua_pushstring(state, "Load");
        script::sflua::lua_pushcclosure(state, [](script::sflua::lua_State* running) {
            const auto before = call->sandbox->memory_charged();
            call->status = call->sandbox->load_script(*call->module, *call->chunk_name);
            call->charged = call->sandbox->memory_charged() - before;
            const char* message = call->status != 0 ? script::sflua::lua_tostring(running, -1) : nullptr;
            call->text = message != nullptr ? message : "";
            script::sflua::lua_settop(running, 0);
            return 0;
        }, 0);
        script::sflua::lua_settable(state, LUA_GLOBALSINDEX);
        const bool sorted = sandbox->load_source("table.sort({2, 1}, function(a, b) Load() return a < b end)", "@sort") == 0
            && script::sflua::lua_pcall(state, 0, 0, 0) == 0;
        const char* problem = sorted ? nullptr : script::sflua::lua_tostring(state, -1);
        expect(sorted && mine.status != -1, std::string("the sort runs and its comparator loads: ") + (problem != nullptr ? problem : ""));
        call = nullptr;
        return std::tuple(mine.status, mine.charged, mine.text);
    };
    const script::ScriptText fresh("return 42");
    const auto refused = inside(fresh, name);
    expect(std::get<0>(refused) != 0 && std::get<1>(refused) == 0 && contains(std::get<2>(refused), "EAWR-SCRIPT-0206"),
        "the compile fails in the comparator's table rule, without a charge: " + std::get<2>(refused));
    expect(inside(warm, name) == refused, "a kept chunk is not used inside a comparator: " + std::get<2>(inside(warm, name)));
}

// CS-07: a load without the sandbox's rules (a restore) takes and keeps no chunk.
void restore_contracts() {
    namespace sflua = script::sflua;
    const auto unscoped = [](const script::ScriptText& text) { return sflua::Sandbox::open({})->load_script(text, "@test") == 0; };
    const script::ScriptText weak("return '__mode'");
    expect(unscoped(weak) && kept(weak, "@test").empty(), "a load without a scope keeps nothing");
    expect(!loads(weak) && !loads(weak) && kept(weak, "@test").empty(), "a session's load still refuses the literal");

    // A saved graph whose functions name one script in three spellings.
    const std::string source = "function Later() return 1 end\n";
    const std::vector<std::string> names{"@MAIN.LUA", "@Main.lua", "@./MAIN.LUA"};
    sflua::CFunctionTable functions;
    std::string error;
    expect(sflua::CFunctionTable::create({}, functions, error), "the function table: " + error);
    script::persist::ByteWriter saved;
    {
        const auto sandbox = sflua::Sandbox::open({});
        const sflua::Sandbox::Scope scope(*sandbox);
        for (const auto& name : names) {
            sflua::lua_pushstring(sandbox->state(), name.c_str());
            expect(sandbox->load_script(source, name) == 0, "loads as " + name);
            sflua::lua_settable(sandbox->state(), LUA_GLOBALSINDEX);
        }
        expect(sflua::save_graph(*sandbox, functions, saved, error), "the graph saves: " + error);
    }
    const auto restore = [&](const script::ScriptText& script) {
        sflua::RestoreContext context;
        context.functions = &functions;
        std::set<std::string> asked;
        context.module_source = [&](const std::string_view name) { asked.emplace(name); return &script; };
        script::persist::ByteReader in(saved.bytes());
        const auto restored = sflua::restore_graph(in, context, error);
        expect(restored != nullptr && asked == std::set<std::string>(names.begin(), names.end()), "the graph restores: " + error);
        script::persist::ByteWriter again;
        expect(restored && sflua::save_graph(*restored, functions, again, error) && again.bytes() == saved.bytes(),
            "a restored graph saves the same bytes: " + error);
    };
    const auto unchanged = [&](const script::ScriptText& script, const std::string& chunk) {
        return kept(script, names[0]) == chunk && kept(script, names[1]).empty() && kept(script, names[2]).empty();
    };
    const script::ScriptText never(source), loaded(source);
    restore(never);
    expect(unchanged(never, {}), "a restore keeps no chunk under any spelling");
    expect(account(loaded, names[0]).first != 0, "a session loads the script");
    const std::string chunk = kept(loaded, names[0]);
    restore(loaded);
    restore(loaded);
    expect(!chunk.empty() && unchanged(loaded, chunk), "restores leave the kept chunk alone and add none");
}

// CS-05: a Lua error reads the same from compiled code and from source, whatever the source calls its locals and on
// whichever line it stands, so a thread that fails leaves the same state. Only the host's log has the source's line.
void error_states(const std::filesystem::path& root) {
    const std::string source = "function main()\n local t\n local ok, message = pcall(function() t.x = 1 end)\n"
        " Test_Report(message)\n coroutine.yield(true)\n t.x = 1\nend\nCreate_Thread('main')\n";
    const std::string renamed = "function main()\n\n local subject\n local ok, problem = pcall(function()\n subject.x = 1 end)\n"
        " Test_Report(problem)\n\n coroutine.yield(true)\n subject.x = 1\nend\nCreate_Thread('main')\n";
    const auto expansion = root / "forms" / "Data";
    write(expansion / "MegaFiles.xml", "<Mega_Files><File>Data\\Config.meg</File></Mega_Files>");
    write(expansion / "Config.meg", meg({{"DATA/SCRIPTS/FAIL.LUA", as_compiled(source)}}));
    const auto files = mount({{"expansion", expansion}});
    if (!files) return;
    const auto compiled = script::read_script(*files, "data/scripts/fail.lua");
    expect(compiled.has_value() && compiled.value().from_game_archive(), "the rewritten chunk is accepted");
    if (!compiled) return;
    struct Run {
        std::string digest;
        std::vector<std::string> commands, diagnostics;
    };
    const auto run = [](const script::ScriptText& script) {
        Session session = make_session({{"Main.lua", script}});
        const std::string error = run_script(session, 3);
        expect(error.empty(), "the script starts: " + error);
        return Run{session.scheduler->state_digest(), std::move(session.commands), std::move(session.diagnostics)};
    };
    const script::ScriptText first(source);
    const Run left = run(first), other = run(script::ScriptText(renamed)), right = run(compiled.value());
    // CS-07: the second session takes the chunk of the first.
    for (const auto& [text, before] : {std::pair{&first, &left}, std::pair{&compiled.value(), &right}}) {
        expect(!kept(*text, "@MAIN.LUA").empty(), "a session keeps the script's chunk");
        const Run again = run(*text);
        expect(again.digest == before->digest && again.commands == before->commands && again.diagnostics == before->diagnostics,
            "a later session has the same state, texts and lines\n" + joined(again.diagnostics) + joined(before->diagnostics));
    }
    expect(left.commands.size() == 1 && left.diagnostics.size() == 1, "one caught error and one failed thread\n" + joined(left.diagnostics));
    expect(left.commands == right.commands && left.commands == other.commands, "scripts read the same error text\n"
        + joined(left.commands) + joined(right.commands) + joined(other.commands));
    expect(left.digest == right.digest, "a failed thread leaves the same state from source and compiled code");
    expect(left.digest == other.digest, "and from source with other names and lines");
    expect(any_contains(left.diagnostics, "MAIN.LUA:6: attempt to index"), "the log names the source line\n" + joined(left.diagnostics));
    expect(any_contains(other.diagnostics, "MAIN.LUA:9: attempt to index"), "each source its own\n" + joined(other.diagnostics));
    expect(any_contains(right.diagnostics, "attempt to index"), "compiled code has no line\n" + joined(right.diagnostics));
}

void run_contracts() {
    const std::string compiled = fixture("minimal-valid.pglua.hex");
    const std::string damaged = fixture("malformed-trailing.pglua.hex");
    expect(script::ScriptText(compiled).compiled() && script::ScriptText(damaged).compiled(), "the fixtures are compiled scripts");

    // Compiled code without an origin: the game's format, a native chunk, the bare marker.
    for (const auto& bytes : {compiled, numeric::test::p0_compile("return 1").value(), std::string("\x1b")}) {
        const script::ScriptText text(bytes);
        expect(text.compiled() && !text.from_game_archive(), "plain bytes have no trusted origin");
        expect(!script::native_chunk(text, "@test") && !loads(text), "compiled code without an origin is refused");
        expect(script::SearchableScript(text).text().empty(), "refused compiled code has no listing");
    }
    const auto sandbox = script::sflua::Sandbox::open({});
    const script::sflua::Sandbox::Scope scope(*sandbox);
    expect(sandbox->load_source(compiled, "@test") != 0, "load_source, which loadstring uses, takes source only");

    const script::ScriptText source("Find_Object_Type(\"A\")");
    expect(!source.compiled() && loads(source), "source loads");
    expect(script::SearchableScript(source).text().data() == source.bytes().data(), "source is searched as it is");
    const script::ScriptText empty;
    expect(!empty.compiled() && script::SearchableScript(empty).text().empty(), "an empty script is source");

    // Who may bring compiled code. Each name below says where its file is.
    const TempTree tree;
    const auto base = tree.root / "game" / "Data", expansion = tree.root / "expansion" / "Data";
    const auto mod = tree.root / "mod" / "Data", total = tree.root / "total" / "Data";
    const std::string manifest = "<Mega_Files><File>Data\\Config.meg</File></Mega_Files>";
    write(base / "MegaFiles.xml", manifest);
    write(base / "Config.meg", meg({{"DATA/SCRIPTS/BASE.LUA", compiled}, {"DATA/SCRIPTS/SOURCE.LUA", source.bytes()}}));
    write(base / "Scripts" / "BaseLoose.lua", compiled);
    write(expansion / "MegaFiles.xml", manifest);
    write(expansion / "Config.meg", meg({{"DATA/SCRIPTS/EXPANSION.LUA", compiled}, {"DATA/SCRIPTS/DAMAGED.LUA", damaged},
        {"DATA/SCRIPTS/REPLACED.LUA", compiled}}));
    write(expansion / "Patch2.meg", meg({{"DATA/SCRIPTS/PATCH.LUA", compiled}}));
    write(expansion / "Scripts" / "ExpansionLoose.lua", compiled);
    write(mod / "Patch2.meg", meg({{"DATA/SCRIPTS/MODPATCH.LUA", compiled}}));
    write(mod / "Scripts" / "Replaced.lua", compiled);
    write(total / "MegaFiles.xml", manifest);
    write(total / "Config.meg", meg({{"DATA/SCRIPTS/EXPANSION.LUA", compiled}, {"DATA/SCRIPTS/TOTAL.LUA", compiled}}));

    const auto accepted = [&](const vfs::Vfs& files, const std::string& name, const bool expected, const std::string& what) {
        const auto read = script::read_script(files, "data/scripts/" + name + ".lua");
        expect(read.has_value(), what + " is read");
        if (!read) return;
        expect(read.value().compiled() && read.value().from_game_archive() == expected, what + (expected ? " is trusted" : " is not trusted"));
        expect(loads(read.value()) == expected && script::native_chunk(read.value(), "@test").has_value() == expected,
            what + (expected ? " loads" : " is refused"));
    };
    if (const auto files = mount({{"expansion", expansion}, {"base", base}})) {
        accepted(*files, "base", true, "a base game archive's script");
        accepted(*files, "expansion", true, "an expansion archive's script");
        accepted(*files, "patch", true, "an expansion patch archive's script");
        accepted(*files, "baseloose", false, "a loose file in the base game's folder");
        accepted(*files, "expansionloose", false, "a loose file in the expansion's folder");
        const auto text = script::read_script(*files, "data/scripts/source.lua");
        expect(text.has_value() && !text.value().from_game_archive() && text.value() == source, "source has no use for its origin");
        const auto broken = script::read_script(*files, "data/scripts/damaged.lua");
        expect(broken.has_value() && broken.value().from_game_archive() && !script::native_chunk(broken.value(), "@test")
            && !loads(broken.value()) && script::SearchableScript(broken.value()).text().empty(), "a damaged game script is refused");
        expect(!script::read_script(*files, "data/scripts/absent.lua"), "an absent script is an error");

        // CS-06: the compiled form counts as its source. The same bytes from elsewhere are refused and count as something else.
        const auto digest = [](const script::ScriptText& script) {
            auth::ModuleManifest modules;
            expect(modules.add("Main.lua", script).has_value(), "one module");
            return modules.digest();
        };
        const auto trusted = script::read_script(*files, "data/scripts/expansion.lua");
        expect(trusted.has_value() && trusted.value().bytes() == compiled && digest(trusted.value()) != digest(compiled),
            "the digest covers where compiled code comes from");
        expect(text.has_value() && digest(text.value()) == digest(source), "the digest of source does not depend on its file");
        expect(digest(source.bytes() + "\n-- a comment\n") == digest(source) && digest(source.bytes() + "\nExtra = 1\n") != digest(source),
            "the digest covers the program, not its text");
        const auto names_tray = [](const std::string& code) {
            auth::ModuleManifest modules;
            expect(modules.add("Main.lua", code).has_value(), "one module");
            return modules.names_symbol("EawrTray");
        };
        expect(!names_tray("-- EawrTray\n--[[ a [[ nested ]] EawrTray ]]\nX = 1"), "a comment names nothing");
        expect(names_tray("X = '--' EawrTray.Hide_Types()") && names_tray("X = [[ -- ]] Y = EawrTray"),
            "a comment mark inside a string hides nothing");
        expect(digest("not lua (") != digest("not lua )"), "a script that does not compile counts by its bytes");
    }
    if (const auto files = mount({{"path:mod", mod}, {"expansion", expansion}, {"base", base}})) {
        accepted(*files, "modpatch", false, "a script in a mod's Patch2.meg");
        accepted(*files, "replaced", false, "a mod's loose script over a game script");
        accepted(*files, "expansion", true, "a game script under a mod");
    }
    if (const auto files = mount({{"path:total", total}, {"expansion", expansion}, {"base", base}})) {
        accepted(*files, "total", false, "a script in a mod's own Config.meg");
        accepted(*files, "expansion", true, "a game script that ranks before a mod's Config.meg (SHF-02)");
    }
    auto chain = vfs::resolve_manifest_chain(std::vector<vfs::LayerRoot>{{"base", mod}, {"expansion", expansion}, {"base", base}});
    bool mounted = false;
    if (chain) {
        std::vector<vfs::MountSpec> specs;
        for (auto& resolved : chain.value()) specs.push_back(std::move(resolved.mount));
        mounted = vfs::Vfs::mount(specs).has_value();
    }
    expect(!mounted, "a mod cannot take the base game's name beside it");

    error_states(tree.root);
    reload_contracts();
    sort_comparator_contracts();
    restore_contracts();
}

// Each script of one game, compiled and as source where the install has both. The compiled form is read from a mount of
// the same layer without the archives that hold source, so it gets its origin the way a session's scripts do.
std::optional<Corpus> read_layer(const std::string& layer, const std::filesystem::path& data) {
    auto resolved = vfs::resolve_manifest_mount(layer, data);
    if (!resolved) return std::nullopt;
    Corpus corpus;
    for (const auto& archive : resolved.value().mount.active_archives) {
        auto alone = resolved.value().mount;
        alone.active_archives = {archive};
        const std::vector<vfs::MountSpec> specs{std::move(alone)};
        const auto mounted = vfs::Vfs::mount(specs);
        if (!mounted) return std::nullopt;
        const auto scripts = mounted.value().enumerate("data/scripts", ".lua");
        if (!scripts) return std::nullopt;
        for (const auto& record : scripts.value()) {
            if (record.origin != vfs::AssetOrigin::archive) continue;
            auto text = script::read_script(mounted.value(), record.canonical_path);
            if (!text) return std::nullopt;
            auto& pair = corpus[record.canonical_path];
            (text.value().compiled() ? pair.compiled : pair.source) = std::move(text).value();
        }
    }
    std::erase_if(corpus, [](const auto& entry) { return entry.second.compiled.empty() || entry.second.source.empty(); });
    return corpus;
}

std::set<std::string> distinct(const std::vector<std::string>& names) { return {names.begin(), names.end()}; }

void check_searches(const std::string& path, const std::string_view source, const std::string_view listing) {
    units::ScriptTypeNames left, right;
    units::scan_script_type_names(source, left);
    units::scan_script_type_names(listing, right);
    expect(distinct(left.names) == distinct(right.names), "type names in " + path);
    expect(distinct(left.candidates) == distinct(right.candidates), "candidate type names in " + path);
    expect(left.literal_calls == right.literal_calls && left.other_calls == right.other_calls, "type name calls in " + path);
    units::ScriptLiterals one, two;
    units::scan_script_literals(source, one);
    units::scan_script_literals(listing, two);
    expect(distinct(one.strings) == distinct(two.strings), "literals in " + path);
    expect(one.modules == two.modules, "required modules in " + path);
}

// The scheduler's own search answers for a whole set of scripts: a name that only a comment holds must not decide it.
void check_symbols(const Corpus& corpus) {
    for (const auto& directories : {std::vector<std::string>{"library", "story"}, {"library", "miscellaneous"},
             {"library", "gameobject"}, {"library", "ai", "freestore", "evaluators"}}) {
        auth::ModuleManifest source, compiled;
        for (const auto& [path, pair] : corpus) {
            if (std::none_of(directories.begin(), directories.end(),
                    [&](const auto& directory) { return path.starts_with("data/scripts/" + directory + "/"); })) continue;
            expect(source.add(path, pair.source).has_value() && compiled.add(path, pair.compiled).has_value(), "manifest " + path);
        }
        for (const auto* symbol : {"Spawn_Unit", "Prevent_AI_Usage", "Give_Money", "EvaluatePerception",
                 "Assemble_Fleet", "Reachable_Target", "Find_All_Objects_Of_Type", "Is_Category", "EawrTray", "EawrTray_On_Click", "EawrTray_On_Refresh"})
            expect(source.names_symbol(symbol) == compiled.names_symbol(symbol), directories.back() + " scripts name " + symbol);
    }
}

// A script of ours on the game's own library, interrupted by a save and a load.
std::vector<std::string> run_library(const Corpus& corpus, const bool compiled, const bool interrupted) {
    std::vector<std::string> digests;
    script::ScriptModules modules;
    for (const auto& [path, pair] : corpus)
        if (path.starts_with("data/scripts/library/"))
            modules.emplace("Library/" + path.substr(path.rfind('/') + 1), compiled ? pair.compiled : pair.source);
    modules.emplace("Main.lua",
        "require(\"PGBase\")\nServiceRate = 0\n"
        "function main()\n local round = 0\n while round < 6 do\n  round = round + 1\n"
        "  Test_Report(round, Simple_Mod(10 * round, 7), Clamp(round, 2, 4), Dirty_Floor(round / 2), TestValid(nil))\n"
        "  coroutine.yield()\n end\nend\n"
        "Worker = coroutine.create(main)\nRegister_Event(\"On_Step\", function()\n local ok, problem = coroutine.resume(Worker)\n"
        " if not ok then Test_Report(problem) end\nend)\n");
    Session session = make_session(modules);
    const eawr::sim::InlineExecutor executor;
    const auto created = session.scheduler->create_instance(1, "Main.lua");
    expect(created.has_value(), "the library loads: " + (created ? std::string() : created.error().message));
    if (!created) return {};
    for (std::uint64_t round = 1; round <= 6; ++round) {
        if (interrupted && round == 4) {
            const auto saved = session.scheduler->save();
            expect(saved.has_value(), "a session on the library saves");
            if (!saved) return {};
            Session next = make_session(modules);
            const auto restored = next.scheduler->load(saved.value());
            expect(restored.has_value(), "the save loads: " + (restored ? std::string() : restored.error().message));
            next.commands = std::move(session.commands);
            session = std::move(next);
        }
        expect(session.scheduler->submit_event(dispatch_event({session.scheduler->completed_tick() + 1, auth::first_simulation_producer, 0}, 1, "On_Step", {})).has_value(),
            "submit a step");
        step(session, executor);
        digests.push_back(session.scheduler->state_digest());
    }
    expect(session.diagnostics.empty() && session.removed.empty(),
        "no script fault" + (session.diagnostics.empty() ? std::string() : ": " + session.diagnostics.front()));
    expect(session.commands.size() == 6, "six reports, not " + std::to_string(session.commands.size()));
    auto results = std::move(session.commands);
    results.insert(results.end(), digests.begin(), digests.end());
    return results;
}

int run_stock() {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root) {
        std::cout << "SKIPPED: EAWR_EAW_GAME_ROOT is not set\n";
        return 77;
    }
    const std::filesystem::path game(*root);
    const auto base = read_layer("base", game / "GameData" / "Data");
    const auto expansion = read_layer("expansion", game / "corruption" / "Data");
    expect(base && expansion, "both games' scripts are read");
    if (!base || !expansion) return 1;
    if (base->empty() || expansion->empty()) {
        std::cout << "SKIPPED: this install does not have its scripts both compiled and as source\n";
        return 77;
    }
    for (const auto* layer : {&*base, &*expansion}) {
        for (const auto& [path, pair] : *layer) {
            const auto chunk = script::native_chunk(pair.compiled, "@" + path);
            const auto compiled = numeric::test::p0_compile(pair.source.bytes());
            expect(chunk && compiled, "both forms compile: " + path);
            if (!chunk || !compiled) continue;
            const Program left(*chunk), right(*compiled);
            expect(left.good() && right.good() && left.functions() == right.functions() && left.text() == right.text(),
                "the same program: " + path);
            expect(loads(pair.compiled) && !loads(pair.compiled.bytes()), "the sandbox loads it by its origin: " + path);
            const script::SearchableScript listing(pair.compiled);
            check_searches(path, pair.source.bytes(), listing.text());
            const auto charge = account(pair.compiled, "@" + path);
            expect(charge.first != 0 && charge == account(pair.source, "@" + path), "the same memory account: " + path);
            expect(script::program_digest(pair.compiled) == script::program_digest(pair.source), "the same identity: " + path);
            check_reload(pair.source, "@" + path, "source " + path);
            check_reload(pair.compiled, "@" + path, "compiled " + path);
        }
    }
    std::cout << "compared " << base->size() << " base game and " << expansion->size() << " expansion scripts in both forms\n";
    Corpus mounted = *expansion;
    mounted.insert(base->begin(), base->end());
    check_symbols(mounted);
    const auto source = run_library(mounted, false, false), compiled = run_library(mounted, true, false);
    expect(source.size() == 12 && source == compiled, "compiled libraries run like their source, with the same state digests");
    expect(run_library(mounted, true, true) == compiled, "compiled libraries run on after a save and a load");
    return 0;
}

} // namespace

int main(const int argc, char** argv) {
    const std::string_view mode = argc >= 2 ? argv[1] : "";
    if (mode == "contracts") {
        run_contracts();
        expect(script::compile_problem("data/scripts/a.lua", "x = 1\n").empty(), "a script that compiles has no problem");
        const auto problem = script::compile_problem("data/scripts/a.lua", "x = 1\ny = = 2\n");
        expect(problem.find("a.lua:2:") != std::string::npos, "a script that does not compile names its line: " + problem);
    }
    else if (mode == "stock") { if (run_stock() == 77) return 77; }
    else return 2;
    return local_checker.finish();
}
