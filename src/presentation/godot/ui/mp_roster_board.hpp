#pragma once

#include "font_provider.hpp"
#include "kit.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"
#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/mp_roster.hpp"

#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/nine_patch_rect.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data::ui { class CommandBarCatalog; }
namespace eawr::vfs { class Vfs; }

namespace eawr::presentation::godot_backend {

class EawrHudButton;
class EawrUiButton;

// The in-match player list as the mod's own production-tray family draws it (docs/ui/mp-match-hud.md): the frame art and the
// text look come from the mounted command bar, the placement from the layered Data/XML/RevisedMpRoster.xml. One board draws
// both the skirmish roster (strip and P panel) and the galaxy map's Players list; a mode only composes the lines.
// Every control ignores the pointer except a line's action button (CompactPlayerRow::action), whose press the mode reads
// with take_action(); nothing here reads or changes the simulation.
class MpRosterBoard final {
public:
    enum class Kind : std::uint8_t { strip, panel, galaxy };

    // What the board asks its mode for: command-bar art by name, the fonts, the authored icon of a faction (null: its name is
    // written instead) and the rectangle of an anchor other than the viewport (the team dock), or nothing while it is not on screen.
    class Host {
    public:
        virtual ~Host() = default;
        [[nodiscard]] virtual godot::Ref<godot::Texture2D> texture(const std::string& name) = 0;
        [[nodiscard]] virtual FontProvider& fonts() = 0;
        [[nodiscard]] virtual godot::Ref<godot::Texture2D> faction_icon(const std::string& faction) = 0;
        [[nodiscard]] virtual std::optional<godot::Rect2> anchor(const std::string& name) = 0;
    };

    // What a draw needs from its caller. The pointers and the spans must outlive the call only.
    struct Show final {
        godot::Control* parent{};
        godot::Vector2 viewport;
        presentation::ui::ReferenceSpace space;
        Kind kind{Kind::strip};
        std::span<const presentation::ui::CompactPlayerRow> lines;
        std::size_t max_rows{8};
        godot::String header;
        Host* host{};
        godot::Ref<godot::Theme> action_theme; // the kit theme of the action buttons; only lines with an action need it
    };

    // Loads the layered definition and the tray look from the mounted skin. False (with the reason in `diagnostics`) when no file
    // names a roster, the file is switched off or the skin lacks the entry template: then nothing is ever drawn.
    // `host.fonts()` is only called once a definition exists, and the font provider must outlive the board.
    bool open(const data::ui::CommandBarCatalog& catalog, const vfs::Vfs& filesystem, Host& host, const std::string& language,
        std::vector<core::Diagnostic>& diagnostics);
    [[nodiscard]] bool available() const { return layout_.has_value(); }
    [[nodiscard]] const presentation::ui::mp_roster::Layout* layout() const { return layout_ ? &*layout_ : nullptr; }

    void show(const Show& request);
    void hide();
    // The `action_id` of an action button pressed since the last call.
    [[nodiscard]] std::optional<std::int64_t> take_action();
    [[nodiscard]] bool visible() const { return group_ && group_->is_visible(); }
    [[nodiscard]] godot::Rect2 rect() const { return rect_; }
    [[nodiscard]] std::string report_json() const;

private:
    struct Row {
        std::array<EawrHudButton*, 5> columns{};
        godot::ColorRect* chip{};
        EawrUiButton* action{}; // built when the line first has one
        std::int64_t action_id{};
    };

    FontProvider* fonts_{};
    std::optional<presentation::ui::mp_roster::Layout> layout_;
    godot::Ref<godot::Texture2D> frame_;
    presentation::ui::ResolvedFont entry_face_, header_face_;
    KitTextStyle entry_text_, header_text_;
    godot::Control* group_{};
    godot::NinePatchRect* back_{};
    EawrHudButton* header_{};
    std::vector<Row> rows_;
    std::vector<presentation::ui::CompactPlayerRow> drawn_;
    std::map<std::string, godot::Ref<godot::Texture2D>, std::less<>> icons_;
    godot::Vector2 viewport_;
    std::vector<godot::Rect2> drawn_anchors_;
    godot::String drawn_header_;
    Kind drawn_kind_{Kind::strip};
    std::string candidate_;
    godot::Rect2 rect_;
};

} // namespace eawr::presentation::godot_backend
