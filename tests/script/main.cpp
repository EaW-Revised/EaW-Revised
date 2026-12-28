#include "../support/runtime_path.hpp"
#include <system_error>
#include <utility>
#include "../support/check.hpp"
#include "host_support.hpp"
#include "eawr/script/pglua.hpp"
#include "eawr/script/script_host.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace host_test_support {

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

TempTree::TempTree() { std::filesystem::create_directories(root); }
TempTree::~TempTree() { std::error_code ignored; std::filesystem::remove_all(root, ignored); }


void expect(const bool condition, const std::string_view message) {
    local_checker.check(condition, message, std::cerr);
}

void write_text(const std::filesystem::path& path, const std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!stream) throw std::runtime_error("failed to write synthetic Lua fixture");
}

std::vector<std::byte> read_hex(const std::filesystem::path& path) {
    std::ifstream stream(path);
    std::vector<std::byte> result;
    unsigned value = 0;
    while (stream >> std::hex >> value) result.push_back(static_cast<std::byte>(value));
    return result;
}

void test_pglua() {
    const auto root = eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tests/script/fixtures", EAWR_SCRIPT_FIXTURES);
    const auto minimal = read_hex(root / "minimal-valid.pglua.hex");
    auto converted = eawr::script::convert_pglua(minimal, "synthetic/minimal.pglua");
    if (!converted) std::cerr << "minimal conversion: " << converted.error().code << ' ' << converted.error().message << '\n';
    const auto expected_size = 74U + (sizeof(std::size_t) - 4U);
    expect(converted && converted.value().bytes.size() == expected_size,
        "minimal PGLua converts to native-width Lua 5.0.2");
    expect(converted && converted.value().prototypes.size() == 1 &&
        converted.value().prototypes[0].persistence_id == 1,
        "minimal PGLua retains persistence metadata");

    const auto nested = read_hex(root / "nested-debug.pglua.hex");
    auto nested_result = eawr::script::convert_pglua(nested, "synthetic/nested-debug.pglua");
    if (!nested_result) std::cerr << "nested conversion: " << nested_result.error().code << ' ' << nested_result.error().message << '\n';
    expect(nested_result && nested_result.value().prototypes.size() == 2,
        "independent nested/debug fixture decodes both prototypes");

    const auto malformed = read_hex(root / "malformed-trailing.pglua.hex");
    auto malformed_result = eawr::script::convert_pglua(malformed, "synthetic/malformed.pglua");
    expect(!malformed_result && malformed_result.error().code == eawr::script::diagnostic_codes::load_parse,
        "malformed trailing-data fixture is rejected before the VM");

    const std::array<std::pair<std::size_t, std::byte>, 7> header_mutations{{
        {3U, std::byte{0x61}}, {4U, std::byte{0x52}}, {5U, std::byte{0x00}},
        {7U, std::byte{0x08}}, {13U, std::byte{0x04}}, {38U, std::byte{0x00}},
        {33U, std::byte{0x7f}},
    }};
    for (const auto& [offset, replacement] : header_mutations) {
        auto mutation = minimal;
        mutation[offset] = replacement;
        expect(!eawr::script::convert_pglua(mutation, "synthetic/mutation.pglua"),
            "independent malformed PGLua mutation is rejected");
    }
    auto truncated = minimal;
    truncated.pop_back();
    expect(!eawr::script::convert_pglua(truncated, "synthetic/truncated.pglua"),
        "truncated PGLua fixture is rejected");
}

constexpr std::uint32_t return_word = 27U | (1U << 15U);

void append_u32(std::vector<std::byte>& output, const std::uint32_t value) {
    for (unsigned shift = 0; shift != 32; shift += 8) output.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
}

void append_string(std::vector<std::byte>& output, const std::string_view value) {
    append_u32(output, static_cast<std::uint32_t>(value.size() + 1));
    for (const char character : value) output.push_back(static_cast<std::byte>(character));
    output.push_back(std::byte{0});
}

std::vector<std::byte> pglua_file(const std::filesystem::path& minimal) {
    auto header = read_hex(minimal);
    header.resize(22);
    return header;
}

// One prototype record up to its constants (six registers, no debug records); `constants` is the count and the entries.
void append_prototype_head(std::vector<std::byte>& output, const std::uint32_t id, const std::vector<std::byte>& constants) {
    append_string(output, "=(none)");
    append_u32(output, 0);
    append_u32(output, id);
    output.insert(output.end(), {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{6}});
    for (int empty = 0; empty < 3; ++empty) append_u32(output, 0); // lines, locals, upvalue names
    output.insert(output.end(), constants.begin(), constants.end());
}

void append_code(std::vector<std::byte>& output, const std::vector<std::uint32_t>& code) {
    append_u32(output, static_cast<std::uint32_t>(code.size()));
    for (const auto word : code) append_u32(output, word);
}

// PG-G02: FORLOOP (28) and SETLISTO (32) run as upstream Lua 5.0.2.
void test_pglua_loops() {
    const auto root = eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tests/script/fixtures", EAWR_SCRIPT_FIXTURES);
    const auto abx = [](const std::uint32_t opcode, const std::uint32_t a, const std::uint32_t bx) { return opcode | (bx << 6U) | (a << 24U); };
    const auto abc = [](const std::uint32_t opcode, const std::uint32_t a, const std::uint32_t b, const std::uint32_t c) {
        return opcode | (c << 6U) | (b << 15U) | (a << 24U);
    };
    constexpr std::uint32_t bias = 131071U;
    std::vector<std::byte> constants;
    append_u32(constants, 5);
    for (const double number : {1.0, 3.0}) {
        constants.push_back(std::byte{3});
        const auto bits = std::bit_cast<std::uint64_t>(number);
        append_u32(constants, static_cast<std::uint32_t>(bits));
        append_u32(constants, static_cast<std::uint32_t>(bits >> 32U));
    }
    for (const auto* name : {"loop_count", "Three", "list"}) {
        constants.push_back(std::byte{4});
        append_string(constants, name);
    }
    auto chunk = pglua_file(root / "minimal-valid.pglua.hex");
    append_prototype_head(chunk, 1, constants);
    append_u32(chunk, 0); // nested prototypes
    append_code(chunk, {
        abx(1, 0, 0), abx(1, 1, 1), abx(1, 2, 0),                         // for i = 1, 3, 1 do
        abc(13, 0, 0, 2), abx(20, 0, bias + 3),
        abx(5, 3, 2), abc(12, 3, 3, 250), abx(7, 3, 2),                   //   loop_count = loop_count + 1
        abx(28, 0, bias - 4),                                             // end
        abc(10, 0, 0, 0), abx(5, 1, 3), abc(25, 1, 1, 0), abx(32, 0, 0),  // list = {Three()}
        abx(7, 0, 4), return_word,
    });
    TempTree tree;
    write_text(tree.root / "Scripts" / "main.lua", "loop_count = 0\nfunction Three() return 7, 8, 9 end\n"
        "function Run() require('compiled') return {loop_count, table.getn(list), list[1], list[3]} end\n");
    write_text(tree.root / "Scripts" / "compiled.lua", std::string(reinterpret_cast<const char*>(chunk.data()), chunk.size()));
    const std::array mounts{eawr::vfs::MountSpec{"synthetic", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "compiled loop VFS mounts");
    if (!mounted) return;
    eawr::script::ScriptHost host(mounted.value());
    auto loaded = host.load("data/scripts/main.lua", {"data/scripts"});
    expect(static_cast<bool>(loaded), "compiled loop root loads");
    if (!loaded) return;
    const auto outcome = host.start(loaded.value(), "Run");
    if (outcome.error) std::cerr << "compiled loop: " << outcome.error->diagnostic.message << '\n';
    const auto* storage = outcome.result ? std::get_if<eawr::script::ScriptValue::SequenceStorage>(&outcome.result->storage()) : nullptr;
    std::vector<float> numbers;
    if (storage && *storage) {
        for (const auto& value : **storage) {
            const auto* number = std::get_if<float>(&value.storage());
            numbers.push_back(number ? *number : -1.0F);
        }
    }
    expect(numbers == std::vector<float>{3.0F, 3.0F, 7.0F, 9.0F}, "a compiled numeric for loop and an open list constructor run");
}

// The rejection contract of docs/behaviour/pglua-chunks.md: byte offset, prototype path, field and reason; and the depth limit.
void test_pglua_diagnostics() {
    const auto root = eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tests/script/fixtures", EAWR_SCRIPT_FIXTURES);
    const auto header = pglua_file(root / "minimal-valid.pglua.hex");
    const std::vector<std::byte> no_constants(4);

    auto bad = header;
    append_prototype_head(bad, 1, no_constants);
    append_u32(bad, 2);
    for (const std::uint32_t id : {2U, 3U}) {
        append_prototype_head(bad, id, no_constants);
        append_u32(bad, 0);
        append_code(bad, {return_word, id == 3U ? 35U : return_word, return_word});
    }
    const auto bad_word = bad.size() - 8; // the second of the last prototype's three instructions
    append_code(bad, {return_word});
    const auto refused = eawr::script::convert_pglua(bad, "synthetic/bad-opcode.pglua");
    expect(!refused && refused.error().code == eawr::script::diagnostic_codes::unsupported_feature
            && refused.error().column == bad_word
            && refused.error().message == "unknown PGLua opcode at PC 1 (prototype root.1, field instruction)",
        "a rejected instruction names its byte offset, prototype path, field and reason: "
            + (refused ? std::string("accepted") : refused.error().message));

    auto truncated = header;
    append_prototype_head(truncated, 1, no_constants);
    truncated.resize(truncated.size() - 2);
    const auto cut = eawr::script::convert_pglua(truncated, "synthetic/truncated.pglua");
    expect(!cut && cut.error().message.ends_with("(prototype root, field constant)"), "a truncated count names its field");

    // The root has depth 0: 128 nested levels below it load, one more does not.
    const auto nested = [&](const std::uint32_t levels) {
        auto chunk = header;
        for (std::uint32_t id = 1; id <= levels + 1; ++id) {
            append_prototype_head(chunk, id, no_constants);
            append_u32(chunk, id <= levels ? 1 : 0);
        }
        for (std::uint32_t id = 0; id <= levels; ++id) append_code(chunk, {return_word});
        return eawr::script::convert_pglua(chunk, "synthetic/nested.pglua");
    };
    const auto deepest = nested(128);
    expect(deepest && deepest.value().prototypes.size() == 129 && deepest.value().prototypes.back().path.size() == 128,
        "128 nested prototype levels are accepted");
    const auto deeper = nested(129);
    expect(!deeper && deeper.error().code == eawr::script::diagnostic_codes::resource_limit, "129 nested prototype levels are refused");
}

void test_wide_strings() {
    eawr::script::WideString value(std::u16string{u'A', char16_t{0xd83d}, char16_t{0xde00}, u'B'});
    expect(value.size() == 4, "wide length counts UTF-16 code units");
    expect(value.at(1).units() == std::u16string({char16_t{0xd83d}, char16_t{0xde00}, u'B'}),
        "wide at returns the suffix from a unit position");
    expect(value.substr(1, 1).units() == std::u16string({char16_t{0xd83d}}),
        "wide substring preserves a split surrogate unit");
    eawr::script::WideString ascii(u"AB");
    auto copy = ascii.append_ascii("C");
    expect(copy && ascii.units() == u"ABC" && copy.value().units() == u"ABC",
        "wide mutation returns a distinct equal wrapper");
    auto comparison = ascii.compare_ascii("ABC");
    expect(comparison && comparison.value() == 0.0F,
        "wide compare accepts the narrow ASCII compatibility type");
    auto found = ascii.find_ascii("BC");
    expect(found && found.value() == 1.0F, "wide found position is zero-based at the binary32 boundary");
    expect(!ascii.find_ascii("missing") &&
        ascii.find_ascii("missing").error().code == eawr::script::diagnostic_codes::unsupported_feature,
        "wide not-found sentinel remains an explicit unsupported gate");
    auto rejected = ascii.append_ascii("\xc3\xa9");
    expect(!rejected && rejected.error().code == eawr::script::diagnostic_codes::unsupported_feature,
        "non-ASCII narrow/wide conversion stays explicitly unsupported");
}

void test_diagnostic_provenance() {
    TempTree tree;
    const auto mod_root = tree.root / "mod";
    const auto base_root = tree.root / "base";

    write_text(base_root / "Scripts" / "main.lua", R"lua(
function ParseShadowed() require("Broken") end
function MissingShadowed() require("MissingBinding") end
function RuntimeShadowed() require("RuntimeFailure") end
    )lua");
    write_text(base_root / "Scripts" / "lib" / "Broken.lua", "return true\n");
    write_text(base_root / "Scripts" / "lib" / "MissingBinding.lua", "return true\n");
    write_text(base_root / "Scripts" / "lib" / "RuntimeFailure.lua", "return true\n");

    write_text(mod_root / "Scripts" / "lib" / "Broken.lua", "local valid = true\nlocal = broken\n");
    write_text(mod_root / "Scripts" / "lib" / "MissingBinding.lua", R"lua(local function invoke()
    Lock_Controls(1)
end
invoke()
    )lua");
    write_text(mod_root / "Scripts" / "lib" / "RuntimeFailure.lua", R"lua(local function explode()
    error("shadowed runtime failure")
end
explode()
    )lua");

    const std::array mounts{
        eawr::vfs::MountSpec{"mod", mod_root, "data", {}},
        eawr::vfs::MountSpec{"base", base_root, "data", {}},
    };
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "shadowed diagnostic VFS mounts");
    if (!mounted) return;

    eawr::script::ScriptHost host(mounted.value());
    expect(static_cast<bool>(host.register_api("Lock_Controls", "(number)->()")),
        "shadowed diagnostic missing binding registers");
    auto loaded = host.load("data/scripts/main.lua", {"data/scripts/lib"});
    expect(static_cast<bool>(loaded), "shadowed diagnostic root script loads");
    if (!loaded) return;

    const auto id = loaded.value();
    auto parsed = host.start(id, "ParseShadowed");
    expect(!parsed.succeeded() && parsed.error &&
        parsed.error->diagnostic.code == eawr::script::diagnostic_codes::load_parse &&
        parsed.error->diagnostic.logical_path == "data/scripts/lib/broken.lua" &&
        parsed.error->diagnostic.source_id == "mod:loose:data/Scripts/lib/Broken.lua" &&
        parsed.error->diagnostic.line == 2,
        "shadowed module parse diagnostic retains canonical winner path, source id, and line");

    auto missing = host.start(id, "MissingShadowed");
    expect(!missing.succeeded() && missing.error &&
        missing.error->diagnostic.code == eawr::script::diagnostic_codes::missing_engine_api &&
        missing.error->diagnostic.logical_path == "data/scripts/lib/missingbinding.lua" &&
        missing.error->diagnostic.source_id == "mod:loose:data/Scripts/lib/MissingBinding.lua" &&
        missing.error->diagnostic.line == 2 &&
        missing.error->traceback.find("MissingBinding.lua") != std::string::npos,
        "shadowed missing binding retains winning module provenance and Lua frame");

    auto runtime = host.start(id, "RuntimeShadowed");
    expect(!runtime.succeeded() && runtime.error &&
        runtime.error->diagnostic.code == eawr::script::diagnostic_codes::lua_execution &&
        runtime.error->diagnostic.logical_path == "data/scripts/lib/runtimefailure.lua" &&
        runtime.error->diagnostic.source_id == "mod:loose:data/Scripts/lib/RuntimeFailure.lua" &&
        runtime.error->diagnostic.line == 2 &&
        runtime.error->traceback.find("RuntimeFailure.lua") != std::string::npos,
        "shadowed runtime error retains winning module provenance and Lua frame");
}

} // namespace

using namespace host_test_support;

int main() {
    test_pglua();
    test_pglua_loops();
    test_pglua_diagnostics();
    test_wide_strings();
    test_host();
    test_host_threads_and_modules();
    test_diagnostic_provenance();
    if (failures != 0) {
        std::cerr << failures << " script contract test(s) failed\n";
        return 1;
    }
    std::cout << "script contracts passed\n";
    return 0;
}
