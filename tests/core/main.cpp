#include <string_view>
#include "../support/check.hpp"
#include "../../src/core/volume_extents.hpp"
#include "eawr/core/build_label.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/synchronized_log.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/core/result.hpp"
#include "eawr/core/text.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <set>
#include <thread>
#include <vector>

namespace {

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const char* const message) {
    local_checker.check(condition, message, std::cerr);
}

void check_volume_extents() {
    using namespace eawr::core::host::detail;
    struct Extent { std::uint32_t DiskNumber; };
    using Reply = VolumeExtents<Extent>;
    Reply reply{3, {{3}, {4}, {3}}};
    const auto bytes = offsetof(Reply, extents) + 3 * sizeof(Extent);
    unsigned probes = 0;
    const auto ssd = [&](std::uint32_t) -> std::optional<bool> { ++probes; return false; };
    expect(backing_seek_penalty(reply, bytes, ssd) == false && probes == 2,
           "each backing SSD is checked once, including discontiguous extents");
    const auto mixed = [](const std::uint32_t disk) -> std::optional<bool> { return disk == 4; };
    expect(backing_seek_penalty(reply, bytes, mixed) == true, "one spinning disk limits the whole volume");
    const auto missing = [](const std::uint32_t disk) -> std::optional<bool> {
        if (disk == 4) return std::nullopt;
        return false;
    };
    expect(!backing_seek_penalty(reply, bytes, missing), "an inaccessible disk cannot authorize parallel reads");
    probes = 0;
    expect(!backing_seek_penalty(reply, bytes - 1, ssd), "truncated extent list is ignored");
    reply.count = 0;
    expect(!backing_seek_penalty(reply, sizeof(reply), ssd), "empty extent list is ignored");
    reply.count = 33;
    expect(!backing_seek_penalty(reply, sizeof(reply), ssd) && probes == 0,
           "invalid counts never read beyond the extent buffer");
}

bool core_support_self_test() {
    eawr::testing::Checker checker;
    std::ostringstream diagnostic;
    checker.check(false, "counting self-test", diagnostic);
    if (checker.finish() != 1 || checker.failures != 1
        || diagnostic.str() != "FAIL: counting self-test\n") return false;
    try {
        eawr::testing::require(false, "throwing self-test");
    } catch (const std::runtime_error& error) {
        return std::string(error.what()) == "throwing self-test";
    }
    return false;
}

} // namespace

int main() {
    check_volume_extents();
    if (!core_support_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    {
        std::ostringstream output;
        std::vector<std::thread> writers;
        for (int worker = 0; worker < 8; ++worker) {
            writers.emplace_back([&output, worker] {
                for (int line = 0; line < 100; ++line)
                    eawr::core::write_synchronized(output, std::to_string(worker) + ":" + std::to_string(line) + "\n");
            });
        }
        for (auto& writer : writers) writer.join();
        std::set<std::string> lines;
        std::istringstream input(output.str());
        for (std::string line; std::getline(input, line);) lines.insert(line);
        expect(lines.size() == 800, "synchronized diagnostic writes preserve complete distinct lines");
        for (int worker = 0; worker < 8; ++worker)
            for (int line = 0; line < 100; ++line)
                expect(lines.contains(std::to_string(worker) + ":" + std::to_string(line)),
                       "synchronized diagnostic line is present");
    }
    using eawr::core::Diagnostic;
    using eawr::core::Result;
    using eawr::core::Severity;

    using eawr::core::parse_decimal_double;
    expect(parse_decimal_double("12") == 12.0, "decimal parse reads an integer");
    expect(parse_decimal_double("-0.5") == -0.5, "decimal parse reads a negative fraction");
    expect(parse_decimal_double("1.5e2") == 150.0, "decimal parse reads an exponent");
    expect(parse_decimal_double(".25") == 0.25, "decimal parse reads a leading-dot fraction");
    expect(!parse_decimal_double(""), "decimal parse rejects empty");
    expect(!parse_decimal_double("+1"), "decimal parse rejects a leading plus");
    expect(!parse_decimal_double(" 1"), "decimal parse rejects leading whitespace");
    expect(!parse_decimal_double("1 "), "decimal parse rejects trailing whitespace");
    expect(!parse_decimal_double("1x"), "decimal parse rejects trailing text");
    expect(!parse_decimal_double("1e"), "decimal parse rejects a dangling exponent");
    expect(!parse_decimal_double("."), "decimal parse rejects a lone dot");
    expect(!parse_decimal_double("inf"), "decimal parse rejects inf");
    expect(!parse_decimal_double("nan"), "decimal parse rejects nan");
    expect(!parse_decimal_double("0x10"), "decimal parse rejects hex");
    expect(!parse_decimal_double("1e999"), "decimal parse rejects out-of-range");

    using eawr::core::json_quote;
    expect(json_quote("") == "\"\"", "JSON quotes an empty string");
    expect(json_quote("quote\" and slash\\") == "\"quote\\\" and slash\\\\\"",
           "JSON escapes quotes and backslashes");
    expect(json_quote(std::string_view("a\0b", 3)) == "\"a\\u0000b\"",
           "JSON preserves embedded nulls");
    std::string controls;
    for (unsigned byte = 0; byte < 32; ++byte) controls += static_cast<char>(byte);
    const std::string expected_controls =
        "\\u0000\\u0001\\u0002\\u0003\\u0004\\u0005\\u0006\\u0007"
        "\\u0008\\t\\n\\u000b\\u000c\\r\\u000e\\u000f"
        "\\u0010\\u0011\\u0012\\u0013\\u0014\\u0015\\u0016\\u0017"
        "\\u0018\\u0019\\u001a\\u001b\\u001c\\u001d\\u001e\\u001f";
    expect(json_quote(controls) == '"' + expected_controls + '"', "JSON escapes every control byte");
    std::string high_bytes;
    for (unsigned byte = 127; byte < 256; ++byte) high_bytes += static_cast<char>(byte);
    expect(json_quote(high_bytes) == '"' + high_bytes + '"', "JSON preserves every non-ASCII byte");
    expect(json_quote("\xc3\xa9") == "\"\xc3\xa9\"", "JSON preserves UTF-8 bytes");
    expect(eawr::core::json_quote_short_controls("\b\f\n\r\t\x01") == "\"\\b\\f\\n\\r\\t\\u0001\"",
           "Short-control JSON keeps backspace and form-feed escapes");
    expect(eawr::core::json_quote_ascii("\n\t\x7f\xc3\xa9") == "\"\\u000a\\u0009\\u007f\\u00c3\\u00a9\"",
           "ASCII JSON escapes controls and high bytes individually");
    expect(eawr::core::json_quote_ascii_short_controls("\n\t\b\x7f\xc3\xa9") == "\"\\n\\t\\u0008\\u007f\\u00c3\\u00a9\"",
           "ASCII short-control JSON keeps the original report bytes");
    expect(eawr::core::json_quote_space_controls(controls) == '"' + std::string(32, ' ') + '"',
           "Space-control JSON replaces every control byte");
    expect(eawr::core::json_quote_drop_controls(controls) == "\"\"", "Drop-control JSON omits every control byte");
    expect(eawr::core::json_quote_drop_controls("a\n\"\\\xc3\xa9") == "\"a\\\"\\\\\xc3\xa9\"",
           "Drop-control JSON still quotes punctuation and preserves high bytes");

    expect(eawr::core::json_quote_verbatim_controls(controls) == '"' + controls + '"',
           "Verbatim-control quoting preserves the existing UI report bytes");

    const Diagnostic diagnostic{
        .code = "EAWR-TEST-0001",
        .severity = Severity::warning,
        .message = "synthetic diagnostic",
        .logical_path = "fixture/input.xml",
        .line = 7,
        .column = 11,
        .source_id = "fixture",
    };
    expect(
        eawr::core::format_diagnostic(diagnostic) ==
            "EAWR-TEST-0001 [warning] fixture/input.xml:7:11 (source fixture): synthetic diagnostic",
        "Diagnostic fields must retain stable formatting and 1-based locations"
    );

    auto success = Result<std::string>::success("value");
    expect(success.has_value(), "successful Result must have a value");
    expect(success.value() == "value", "successful Result must preserve its value");

    auto failure = Result<std::string>::failure(diagnostic);
    expect(!failure.has_value(), "failed Result must not have a value");
    expect(failure.error().code == "EAWR-TEST-0001", "failed Result must preserve its diagnostic");

    const std::string sha = "0123456789abcdef0123456789abcdef01234567";
    expect(eawr::core::build_label("0.3.2g+" + sha + "+gcsync3") == "0.3.2g (0123456)", "kit label with short sha");
    expect(eawr::core::build_label("0.1.0+" + sha + "+dirty+gcsync3") == "0.1.0 (0123456) dirty", "dirty dev build");
    expect(eawr::core::build_label("0.1.0+" + sha) == "0.1.0 (0123456)", "identity without suffixes");
    expect(eawr::core::build_label("strict-source-inventory") == "strict-source-inventory", "override of another shape unchanged");
    expect(eawr::core::build_label("1.0+short+gcsync3") == "1.0+short+gcsync3", "short commit unchanged");
    expect(eawr::core::build_label("+" + sha) == "+" + sha, "empty label unchanged");
    expect(eawr::core::build_label("").empty(), "empty identity");
    // game_release: the release's own version (a numbered preview or candidate), else the project version.
    expect(eawr::core::game_release("0.3.14-preview.2+" + sha + "+gcsync2", "0.3.14") == "0.3.14-preview.2", "preview label is the release");
    expect(eawr::core::game_release("0.3.14-rc1+" + sha, "0.3.14") == "0.3.14-rc1", "candidate label is the release");
    expect(eawr::core::game_release("0.3.14+" + sha + "+gcsync2", "0.3.14") == "0.3.14", "plain label");
    expect(eawr::core::game_release("0.3.14-preview.999", "0.3.14") == "0.3.14-preview.999", "identity without a commit");
    expect(eawr::core::game_release("0.3.14-preview.2.kit.6+" + sha + "+gcsync2", "0.3.14") == "0.3.14-preview.2.kit.6", "kit after a preview");
    expect(eawr::core::game_release("0.3.14-preview.0.kit.1+" + sha, "0.3.14") == "0.3.14-preview.0.kit.1", "kit before the first preview");
    expect(eawr::core::game_release("0.3.14.1-preview.0.kit.12+" + sha, "0.3.14.1") == "0.3.14.1-preview.0.kit.12", "kit of a hotfix");
    expect(eawr::core::game_release("0.3.14-kit.6+" + sha, "0.3.14") == "0.3.14", "kit label without its preview");
    expect(eawr::core::game_release("0.3.14-preview.2.kit.0+" + sha, "0.3.14") == "0.3.14", "kit number starts at 1");
    expect(eawr::core::game_release("0.3.14-preview.2.kit.06+" + sha, "0.3.14") == "0.3.14", "kit number with a leading zero");
    expect(eawr::core::game_release("0.3.14-preview.2.kit.+" + sha, "0.3.14") == "0.3.14", "empty kit number");
    expect(eawr::core::game_release("0.3.14-preview.2.kit.6.kit.7+" + sha, "0.3.14") == "0.3.14", "two kit numbers");
    expect(eawr::core::game_release("0.3.14-preview.00.kit.6+" + sha, "0.3.14") == "0.3.14", "kit after preview 00");
    expect(eawr::core::game_release("0.3.14-preview.2.kit.6-land+" + sha, "0.3.14") == "0.3.14", "kit label with more text");
    expect(eawr::core::game_release("0.3.14-rc1.kit.6+" + sha, "0.3.14") == "0.3.14", "kit after a candidate");
    expect(eawr::core::game_release("0.3.14c+" + sha, "0.3.14") == "0.3.14", "old kit label gives the project version");
    expect(eawr::core::game_release("0.3.14-test+" + sha, "0.3.14") == "0.3.14", "unnumbered suffix gives the project version");
    expect(eawr::core::game_release("0.3.14-preview.0+" + sha, "0.3.14") == "0.3.14", "preview number starts at 1");
    expect(eawr::core::game_release("0.3.14-preview.1000+" + sha, "0.3.14") == "0.3.14", "preview number has at most three digits");
    expect(eawr::core::game_release("0.3.14-preview.+" + sha, "0.3.14") == "0.3.14", "empty preview number");
    expect(eawr::core::game_release("0.3.14-preview.1a+" + sha, "0.3.14") == "0.3.14", "non-numeric preview number");
    expect(eawr::core::game_release("0.3.15-preview.1+" + sha, "0.3.14") == "0.3.14", "label of another project version");
    expect(eawr::core::game_release("0.3.140-preview.1+" + sha, "0.3.14") == "0.3.14", "label that extends the version digits");
    expect(eawr::core::game_release("strict-source-inventory", "0.3.14") == "0.3.14", "identity override");
    expect(eawr::core::game_release("", "0.3.14") == "0.3.14", "empty identity");
    expect(eawr::core::game_release("0.3.14.1+" + sha + "+gcsync2", "0.3.14.1") == "0.3.14.1", "hotfix release");
    expect(eawr::core::game_release("0.3.14.1c+" + sha, "0.3.14.1") == "0.3.14.1", "hotfix kit label");
    expect(eawr::core::game_release("0.3.14-preview.2+" + sha + "+dirty+gcsync2", "0.3.14") == "0.3.14-preview.2", "a dirty tree keeps its preview label");
    expect(eawr::core::game_release("0.3.14-RC1+" + sha, "0.3.14") == "0.3.14", "uppercase candidate suffix");
    expect(eawr::core::game_release("0.3.14-Preview.1+" + sha, "0.3.14") == "0.3.14", "uppercase preview suffix");
    expect(eawr::core::game_release("v0.3.14-preview.1+" + sha, "0.3.14") == "0.3.14", "a tag's leading v is no label");
    expect(eawr::core::game_release("0.3.14-rc0+" + sha, "0.3.14") == "0.3.14", "candidate number starts at 1");
    expect(eawr::core::game_release("0.3.14-rc01+" + sha, "0.3.14") == "0.3.14", "candidate number with a leading zero");
    expect(eawr::core::game_release("0.3.14-preview.01+" + sha, "0.3.14") == "0.3.14", "preview number with a leading zero");
    expect(eawr::core::game_release("0.3.14.1-preview.1+" + sha, "0.3.14") == "0.3.14", "four-part preview of another version");
    expect(eawr::core::game_release("0.3.14-preview.1+" + sha, "").empty(), "empty project version");
    expect(eawr::core::build_label("0.3.14.1+" + sha + "+gcsync2") == "0.3.14.1 (0123456)", "hotfix build label");

    if (failures == 0) {
        std::cout << "core contracts passed\n";
    }
    return failures == 0 ? 0 : 1;
}
