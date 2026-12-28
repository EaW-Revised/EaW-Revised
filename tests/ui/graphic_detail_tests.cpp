// #3045: the mounted GraphicDetails.xml presets and the texture detail floor the settings take from them (ST-V3, ST-V4).
#include "mesh_detail_setting.hpp"

#include "eawr/presentation/ui/settings.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ui_test_support.hpp"

#include <array>
#include <iostream>
#include <string>
#include <optional>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using Levels = std::array<int, 4>;
using test::ui::expect;

struct Read final {
    Levels mips{};
    std::array<std::optional<float>, 4> mesh;
};

Read read(const std::string& presets) {
    const test::ui::TempTree tree("graphic-detail");
    test::ui::write_text(tree.root / "XML" / "GraphicDetails.xml",
        "<GraphicDetailSettings><GraphicDetailLevelEnumeration>" + presets + "</GraphicDetailLevelEnumeration></GraphicDetailSettings>");
    const std::array mounts{vfs::MountSpec{"game", tree.root, "data", {}}};
    const auto files = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(files), "the data folder mounts");
    Read result;
    if (!files) return result;
    result.mips = viewer::texture_mip_levels(files.value());
    for (int level = 0; level < 4; ++level)
        result.mesh[static_cast<std::size_t>(level)] = viewer::mesh_detail_setting(files.value(), level);
    return result;
}

std::string preset(const std::string& name, const std::string& body) {
    return "<GraphicDetailLevel name=\"" + name + "\">" + body + "</GraphicDetailLevel>";
}

void presets_are_read_with_their_parents() {
    const Read stock_shape = read(preset("Default_0", "<TextureMipLevel> 2 </TextureMipLevel><MeshDetail>0.25</MeshDetail>")
        + preset("Default_1", "<Based_On>Default_0</Based_On><TextureMipLevel>1</TextureMipLevel>")
        + preset("Default_2", "<Based_On>Default_1</Based_On><TextureMipLevel>0</TextureMipLevel><MeshDetail>1.0</MeshDetail>")
        + preset("Default_3", "<Based_On>Default_2</Based_On>"));
    expect(stock_shape.mips == Levels{2, 1, 0, 0}, "each preset's own or inherited TextureMipLevel is read");
    expect(stock_shape.mesh[1] == 0.25F && stock_shape.mesh[3] == 1.0F, "MeshDetail is still inherited");

    const Read modded = read(preset("Default_0", "<TextureMipLevel>3</TextureMipLevel>")
        + preset("Default_1", "<TextureMipLevel>-1</TextureMipLevel>")
        + preset("Default_2", "<TextureMipLevel>low</TextureMipLevel>")
        + preset("Default_3", "<Based_On>Default_3</Based_On>"));
    expect(modded.mips == Levels{3, 0, 0, 0}, "a mod's value counts; a negative, unreadable or missing one leaves no mips out");
    expect(read("").mips == Levels{}, "no presets leave no mips out");
}

void the_floor_follows_the_settings() {
    constexpr Levels stock{2, 1, 0, 0};
    ui::VideoSettings video;
    expect(ui::texture_mip_floor(video, stock) == 0, "the default settings keep every mip with the stock table");
    video.detail_level = 0;
    expect(ui::texture_mip_floor(video, stock) == 2, "-1 follows the basic level");
    video.detail[ui::detail_slot_texture] = 1;
    expect(ui::texture_mip_floor(video, stock) == 1, "the advanced texture value overrides the basic level");
    video.detail[ui::detail_slot_texture] = 16;
    expect(ui::texture_mip_floor(video, stock) == 0, "a value above the slider is its top");
    video.texture_mip_drop = 3;
    expect(ui::texture_mip_floor(video, stock) == 3, "the project's own floor counts when it is larger");
    video.detail[ui::detail_slot_texture] = 0;
    video.texture_mip_drop = 1;
    expect(ui::texture_mip_floor(video, stock) == 2, "and the preset's when that is");
}
} // namespace

int main() {
    presets_are_read_with_their_parents();
    the_floor_follows_the_settings();
    return test::ui::failures() == 0 ? 0 : 1;
}
