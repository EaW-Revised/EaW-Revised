// The window/taskbar icon pick (include/eawr/mods/window_icon.hpp): which files a folder and a mod chain offer, how a
// file is read by its content (a bitmap or PNG renamed to .ico), and the pick with a mod icon present, unusable or
// absent. Synthetic files only, no engine.

#include "../support/check.hpp"
#include "../support/temp_dir.hpp"
#include "eawr/mods/window_icon.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace icon = eawr::mods::window_icon;
eawr::testing::Checker checker;
using Bytes = std::vector<std::uint8_t>;

void write(const fs::path& file, const Bytes& bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
}
void le16(Bytes& out, const std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}
void le32(Bytes& out, const std::uint32_t value) {
    le16(out, value & 0xFFFFU);
    le16(out, value >> 16U);
}
void info_header(Bytes& out, const std::uint32_t width, const std::uint32_t height, const std::uint32_t bits) {
    le32(out, 40);
    le32(out, width);
    le32(out, height);
    le16(out, 1);
    le16(out, bits);
    for (int field = 0; field < 6; ++field) le32(out, 0);
}

// The shape of the mod icon that started this: a 64x64 8-bit Windows bitmap. Palette 0 red, 1 blue; the stored
// bottom row is red and the stored top row blue, so the decoded image has blue on its first line.
Bytes bitmap_8bit() {
    Bytes out{'B', 'M'};
    le32(out, 14 + 40 + 1024 + 64 * 64);
    le32(out, 0);
    le32(out, 14 + 40 + 1024);
    info_header(out, 64, 64, 8);
    for (int color = 0; color < 256; ++color)
        le32(out, color == 0 ? 0x00FF0000U : color == 1 ? 0x000000FFU : 0U);
    for (int row = 0; row < 64; ++row)
        for (int column = 0; column < 64; ++column) out.push_back(static_cast<std::uint8_t>(row < 32 ? 0 : 1));
    return out;
}

// A real ICO container with one 32-bit bitmap entry per size, opaque green.
Bytes ico(const std::vector<std::uint32_t>& sides) {
    Bytes out;
    le16(out, 0);
    le16(out, 1);
    le16(out, static_cast<std::uint32_t>(sides.size()));
    std::vector<Bytes> entries;
    for (const auto side : sides) {
        Bytes entry;
        info_header(entry, side, side * 2, 32);
        for (std::uint32_t pixel = 0; pixel < side * side; ++pixel) le32(entry, 0xFF00FF00U);
        entry.resize(entry.size() + static_cast<std::size_t>(((side + 31) / 32) * 4) * side, 0);
        entries.push_back(std::move(entry));
    }
    std::uint32_t offset = 6 + 16 * static_cast<std::uint32_t>(sides.size());
    for (std::size_t index = 0; index < sides.size(); ++index) {
        out.push_back(static_cast<std::uint8_t>(sides[index] & 0xFFU));
        out.push_back(static_cast<std::uint8_t>(sides[index] & 0xFFU));
        out.push_back(0);
        out.push_back(0);
        le16(out, 1);
        le16(out, 32);
        le32(out, static_cast<std::uint32_t>(entries[index].size()));
        le32(out, offset);
        offset += static_cast<std::uint32_t>(entries[index].size());
    }
    for (const auto& entry : entries) out.insert(out.end(), entry.begin(), entry.end());
    return out;
}

// An ICO whose directory entries all point to the same 16 px bitmap: the file stays small, whatever it promises.
Bytes ico_sharing_one_picture(const std::uint32_t count) {
    const auto single = ico({16});
    const std::uint32_t picture = static_cast<std::uint32_t>(single.size()) - (6 + 16);
    Bytes out;
    le16(out, 0);
    le16(out, 1);
    le16(out, count);
    for (std::uint32_t index = 0; index < count; ++index) {
        out.insert(out.end(), single.begin() + 6, single.begin() + 6 + 8);
        le32(out, picture);
        le32(out, 6 + 16 * count);
    }
    out.insert(out.end(), single.begin() + 6 + 16, single.end());
    return out;
}

// Signature and IHDR only: the header is what is checked here, the engine decodes the rest.
Bytes png_header(const std::uint32_t side) {
    Bytes out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    for (int axis = 0; axis < 2; ++axis)
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>((side >> shift) & 0xFFU));
    return out;
}

const Bytes junk{'n', 'o', 't', ' ', 'a', 'n', ' ', 'i', 'c', 'o', 'n', '.'};

std::string s(const fs::path& path) { return path.string(); }
std::string file_name(const std::string& path) { return fs::path(path).filename().string(); }
std::string names(const std::vector<std::string>& paths) {
    std::string out;
    for (const auto& path : paths) out += (out.empty() ? "" : ",") + file_name(path);
    return out;
}
std::string name(const std::optional<icon::Icon>& choice) {
    return choice ? file_name(choice->path) : std::string("<none>");
}
void expect(const std::string& got, const std::string& want, const std::string& what) {
    checker.check(got == want, what + ": got " + got + ", want " + want, std::cerr);
}
void check(const bool value, const std::string& what) { checker.check(value, what, std::cerr); }
bool pixel_is(const icon::Icon& value, const std::size_t at, const std::uint8_t r, const std::uint8_t g,
              const std::uint8_t b, const std::uint8_t a) {
    return value.rgba.size() >= (at + 1) * 4 && value.rgba[at * 4] == r && value.rgba[at * 4 + 1] == g
        && value.rgba[at * 4 + 2] == b && value.rgba[at * 4 + 3] == a;
}
} // namespace

int main() {
    const auto base = fs::temp_directory_path() / ("eawr_window_icon_" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(base);

    // Which files a folder offers and in what order: only .ico names, icon.ico first, non-recursive.
    write(base / "empty" / "readme.txt", junk);
    expect(names(icon::files_in_folder(s(base / "empty"))), "", "a folder without .ico");
    expect(names(icon::files_in_folder(s(base / "missing"))), "", "a missing folder");
    write(base / "named" / "Zeta.ico", junk);
    write(base / "named" / "Icon.ICO", junk);
    write(base / "named" / "alpha.ico", junk);
    expect(names(icon::files_in_folder(s(base / "named"))), "Icon.ICO,alpha.ico,Zeta.ico", "icon.ico first, any case");
    write(base / "several" / "Beta.ico", junk);
    write(base / "several" / "alpha (icon v3).ico", junk);
    write(base / "several" / "Alpha (icon v2).ico", junk);
    expect(names(icon::files_in_folder(s(base / "several"))), "Alpha (icon v2).ico,alpha (icon v3).ico,Beta.ico",
           "by case-insensitive name");
    write(base / "nested" / "sub" / "deep.ico", junk);
    expect(names(icon::files_in_folder(s(base / "nested"))), "", "non-recursive");
    write(base / "bothmod" / "Root.ico", junk);
    write(base / "bothmod" / "Data" / "icon.ico", junk);
    expect(names(icon::files_in_mod(s(base / "bothmod"))), "Root.ico,icon.ico", "the root before Data/");

    // Content, not name.
    write(base / "content" / "bitmap.ico", bitmap_8bit());
    const auto bitmap = icon::read_icon(s(base / "content" / "bitmap.ico"));
    check(bitmap && !bitmap->native && bitmap->format == icon::Format::bmp && bitmap->width == 64
          && bitmap->height == 64 && bitmap->encoded.empty() && bitmap->rgba.size() == 64U * 64U * 4U,
          "a bitmap renamed .ico is read as a bitmap");
    check(bitmap && pixel_is(*bitmap, 0, 0, 0, 255, 255) && pixel_is(*bitmap, 64U * 64U - 1U, 255, 0, 0, 255),
          "the bitmap's palette and bottom-up rows");
    write(base / "content" / "real.ico", ico({16, 32}));
    const auto real = icon::read_icon(s(base / "content" / "real.ico"));
    check(real && real->native && real->width == 32 && pixel_is(*real, 0, 0, 255, 0, 255),
          "a real ICO is native and offers its largest entry");
    write(base / "content" / "tiny.ico", ico({8}));
    const auto tiny = icon::read_icon(s(base / "content" / "tiny.ico"));
    check(tiny && !tiny->native && tiny->width == 8, "an ICO with nothing 16 px wide is decoded, not passed on");
    auto cut = ico({16, 32});
    cut.resize(cut.size() - 100);  // the 32 px entry now ends outside the file
    write(base / "content" / "cut.ico", cut);
    const auto damaged = icon::read_icon(s(base / "content" / "cut.ico"));
    check(damaged && !damaged->native && damaged->width == 16, "a damaged entry: the sound one, decoded");
    // The directory is read up to a fixed number of entries; every one costs a decode, so a longer one is refused.
    write(base / "content" / "full.ico", ico_sharing_one_picture(icon::max_ico_entries));
    const auto full = icon::read_icon(s(base / "content" / "full.ico"));
    check(full && full->native && full->width == 16 && pixel_is(*full, 0, 0, 255, 0, 255),
          "an ICO with the most entries allowed is read as before");
    write(base / "content" / "crowded.ico", ico_sharing_one_picture(icon::max_ico_entries + 1));
    check(!icon::read_icon(s(base / "content" / "crowded.ico")), "an ICO with one entry too many is refused");
    write(base / "content" / "png.ico", png_header(48));
    const auto png = icon::read_icon(s(base / "content" / "png.ico"));
    check(png && !png->native && png->format == icon::Format::png && png->width == 48 && !png->encoded.empty(),
          "a PNG renamed .ico goes to the engine's PNG decoder");
    write(base / "content" / "huge.ico", png_header(icon::max_side + 1));
    check(!icon::read_icon(s(base / "content" / "huge.ico")), "a picture over the size limit is refused");
    write(base / "content" / "junk.ico", junk);
    check(!icon::read_icon(s(base / "content" / "junk.ico")), "unknown content is refused");
    auto short_bitmap = bitmap_8bit();
    short_bitmap.resize(short_bitmap.size() - 1);
    write(base / "content" / "short.ico", short_bitmap);
    check(!icon::read_icon(s(base / "content" / "short.ico")), "a truncated bitmap is refused");
    check(!icon::read_icon(s(base / "content" / "absent.ico")), "a missing file is refused");

    // The pick: mod icon present, unusable, absent.
    write(base / "revised" / "revised.ico", ico({16, 32}));
    write(base / "bundled" / "revised.ico", ico({16}));
    const std::vector<std::string> fallbacks{s(base / "revised" / "revised.ico"), s(base / "bundled" / "revised.ico")};
    write(base / "good" / "logo.ico", bitmap_8bit());
    write(base / "other" / "Icon.ico", ico({32}));
    write(base / "broken" / "Icon.ico", junk);
    write(base / "nomod" / "Data" / "file.xml", junk);

    auto picked = icon::choose(std::vector<std::string>{s(base / "nomod"), s(base / "good"), s(base / "other")},
                               fallbacks);
    expect(name(picked), "logo.ico", "present: the highest-priority mod that has one");
    check(picked && picked->from_mod, "a mod pick is marked from_mod");
    expect(name(icon::choose(std::vector<std::string>{s(base / "other"), s(base / "good")}, fallbacks)), "Icon.ico",
           "chain order decides");

    std::vector<std::string> skipped;
    auto unusable = icon::choose(std::vector<std::string>{s(base / "broken")}, fallbacks, nullptr, nullptr, &skipped);
    check(unusable && !unusable->from_mod && unusable->path == fallbacks[0], "unusable: the Revised icon");
    expect(names(skipped), "Icon.ico", "the unusable file is reported");
    expect(name(icon::choose(std::vector<std::string>{s(base / "broken"), s(base / "good")}, fallbacks)), "logo.ico",
           "unusable: the next mod in the chain");
    write(base / "crowded" / "icon.ico", ico_sharing_one_picture(4000));
    skipped.clear();
    const auto crowded = icon::choose(std::vector<std::string>{s(base / "crowded")}, fallbacks, nullptr, nullptr,
                                      &skipped);
    check(crowded && !crowded->from_mod && crowded->path == fallbacks[0], "thousands of entries: the Revised icon");
    expect(names(skipped), "icon.ico", "the file with thousands of entries is reported");
    write(base / "second" / "Icon.ico", junk);
    write(base / "second" / "z.ico", bitmap_8bit());
    expect(name(icon::choose(std::vector<std::string>{s(base / "second")}, fallbacks)), "z.ico",
           "unusable: the next file of the same mod");
    // The engine refusing a picture (a damaged PNG body) moves on in the same way.
    const auto refused = icon::choose(std::vector<std::string>{s(base / "good")}, fallbacks,
                                      [](const icon::Icon& value, void*) { return !value.from_mod; });
    check(refused && refused->path == fallbacks[0], "a refused picture moves on");

    auto absent = icon::choose(std::vector<std::string>{s(base / "nomod"), s(base / "empty")}, fallbacks);
    check(absent && !absent->from_mod && absent->path == fallbacks[0], "absent: the Revised icon");
    const auto stock = icon::choose({}, fallbacks);
    check(stock && stock->path == fallbacks[0], "stock game (no chain)");
    const auto layer_off = icon::choose({}, std::vector<std::string>{"", fallbacks[1]});
    check(layer_off && layer_off->path == fallbacks[1], "Revised layer off: the viewer's own copy");
    expect(name(icon::choose({}, {})), "<none>", "nothing at all");

    eawr::testing::remove_temp_directory(base);
    return checker.finish();
}
