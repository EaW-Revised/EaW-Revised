// #5472: the settings edit of the mods service starts over when another process wrote the file after it was read.

#include "file_edit.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace {
namespace fs = std::filesystem;
namespace service = eawr::mods_service;
int failures = 0;

void expect(const bool condition, const std::string_view message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAILED: " << message << '\n';
}

void write(const fs::path& file, const std::string_view text) {
    std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

std::string read(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::optional<std::string> append_layer(const std::optional<std::string>& text) { return text.value_or("new\n") + "layer=1\n"; }

struct Edit final : service::TextEdit {
    std::function<std::optional<std::string>(const std::optional<std::string>&)> change{append_layer};
    std::function<void()> other_writer{[] {}};
    std::optional<std::string> apply(const std::optional<std::string>& text) override { return change(text); }
    void before_check() override { other_writer(); }
};
service::FileEditResult run(const fs::path& target, const fs::path& temporary, const std::function<void()>& other_writer = [] {}) {
    Edit edit;
    edit.other_writer = other_writer;
    return service::edit_text_file(target, temporary, edit);
}
} // namespace

int main() {
    const fs::path folder = fs::temp_directory_path()
        / ("eawr-file-edit-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(folder);
    const fs::path target = folder / "settings.cfg";
    const fs::path temporary = folder / "settings.tmp";
    using Result = service::FileEditResult;

    expect(run(target, temporary) == Result::saved && read(target) == "new\nlayer=1\n",
           "a missing file is created from the edit's own start text");

    write(target, "audio=24\n");
    int writes = 0;
    const auto once = [&] { if (writes++ == 0) write(target, "audio=81\n"); };
    expect(run(target, temporary, once) == Result::saved, "one concurrent write is retried");
    expect(read(target) == "audio=81\nlayer=1\n" && writes == 2, "the other writer's value and the edit are both kept");

    fs::remove(target);
    writes = 0;
    const auto created = [&] { if (writes++ == 0) write(target, "audio=7\n"); };
    expect(run(target, temporary, created) == Result::saved && read(target) == "audio=7\nlayer=1\n",
           "a file created after the read is not overwritten with the start text");

    writes = 0;
    const auto always = [&] { write(target, "audio=" + std::to_string(++writes) + "\n"); };
    expect(run(target, temporary, always) == Result::contended, "a file that keeps changing is an error");
    expect(writes == static_cast<int>(service::kFileEditAttempts) && read(target) == "audio=" + std::to_string(writes) + "\n",
           "the attempts are bounded and the last writer's file stays");

    write(target, "other 99\n");
    Edit refuse;
    refuse.change = [](const auto&) { return std::optional<std::string>{}; };
    expect(service::edit_text_file(target, temporary, refuse) == Result::refused
           && read(target) == "other 99\n", "a refused edit leaves the file alone");
    expect(!fs::exists(temporary), "no temporary file is left");

    fs::remove_all(folder);
    if (failures != 0) return 1;
    std::cout << "mods service file edit passed\n";
    return 0;
}
