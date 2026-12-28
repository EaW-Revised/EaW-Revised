#include "eawr/core/trace_file.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

// #4540: the campaign layer's opt-in trace is written here, outside the simulation boundary.
int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "expected a scratch directory\n"; return 1; }
    int failures = 0;
    const auto expect = [&](bool ok, const char* message) { if (!ok) { ++failures; std::cerr << "FAIL: " << message << '\n'; } };
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto file = root / "trace.csv";
    expect(eawr::core::append_trace_line(file.string(), "0,1,first"), "the first line creates the file");
    expect(eawr::core::append_trace_line(file.string(), "0,2,second"), "a later line is written too");
    std::ifstream input(file, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(input), {}};
    std::erase(text, '\r');
    expect(text == "0,1,first\n0,2,second\n", "lines are appended in order, one newline each");
    expect(!eawr::core::append_trace_line((root / "missing" / "trace.csv").string(), "x"), "an unwritable path is reported");
    return failures ? 1 : 0;
}
