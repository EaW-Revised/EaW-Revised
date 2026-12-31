#include "match_chat_overlay.hpp"

#include "key_map_input.hpp"
#include "settings_store.hpp"
#include "viewer_path.hpp"
#include "ui/battle_overlay.hpp"
#include "ui/dialog_builder.hpp"
#include "ui/font_provider.hpp"
#include "ui/input_routing.hpp"
#include "ui/kit.hpp"
#include "ui/theme_builder.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/ui/dialog_catalog.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/theme.hpp"
#include "eawr/vfs/vfs.hpp"

#include <godot_cpp/classes/base_button.hpp>
#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <optional>
#include <sstream>
#include <vector>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace model = presentation::ui;
namespace chat = presentation::ui::match_chat;

namespace {
EawrMatchChat* g_active = nullptr;

// Test-only transport for the real-window switch exercise; no network or simulation is involved.
class TestChatTransport final : public net::MessageTransport {
public:
    core::Result<void> send(net::PeerIndex, std::span<const std::uint8_t>) override { return core::Result<void>::success(); }
    std::optional<net::Received> poll() override { return std::nullopt; }
    net::LinkState link(net::PeerIndex) const override { return net::LinkState::open; }
    net::PeerIndex self() const override { return 0; }
    std::uint32_t peer_count() const override { return 2; }
};
TestChatTransport test_transport;
std::shared_ptr<net::MatchChatHub> test_hub;

std::filesystem::path default_font_cache(const std::filesystem::path& given) {
    if (!given.empty()) return given;
    const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
    for (int64_t index = 0; index + 1 < arguments.size(); ++index)
        if (arguments[index] == String("--eawr-font-cache")) return ViewerPath{std::string(arguments[index + 1].utf8().get_data())}.native();
    if (const String environment = OS::get_singleton()->get_environment("EAWR_FONT_CACHE"); !environment.is_empty())
        return ViewerPath{std::string(environment.utf8().get_data())}.native();
    const std::filesystem::path project =
        ViewerPath{std::string(ProjectSettings::get_singleton()->globalize_path("res://").utf8().get_data())}.native();
    return (project / ".." / ".." / ".." / "out" / "fonts").lexically_normal();
}

chat::SnapshotIn adapt(const net::ChatSnapshot& snapshot) {
    chat::SnapshotIn out;
    out.self_spectator = snapshot.self_role == net::ChatRole::bystander;
    out.lost_lines = snapshot.lost_lines;
    for (const auto& seat : snapshot.seats) out.seats.push_back({seat.name, seat.colour_index});
    for (const auto& line : snapshot.lines)
        out.lines.push_back({line.sequence, line.sender, line.channel == net::ChatChannel::allies,
            line.sender_role == net::ChatRole::bystander, line.system, line.text, line.cheat, line.announcement,
            line.former ? std::optional(chat::SeatIn{line.former->name, line.former->colour_index}) : std::nullopt});
    return out;
}
chat::SendResult adapt(const net::ChatPostResult result) {
    switch (result) {
    case net::ChatPostResult::sent: return chat::SendResult::sent;
    case net::ChatPostResult::empty: return chat::SendResult::empty;
    case net::ChatPostResult::too_long: return chat::SendResult::too_long;
    case net::ChatPostResult::rate_limited: return chat::SendResult::rate_limited;
    case net::ChatPostResult::not_allowed: return chat::SendResult::not_allowed;
    case net::ChatPostResult::send_failed: break;
    }
    return chat::SendResult::send_failed;
}
} // namespace

// Everything built from the content: the catalogue, the skin, the fonts, the text, the data file,
// the window and input models, and the Godot nodes of the current layout.
struct EawrMatchChat::Resources {
    data::ui::DialogCatalog dialogs;
    std::optional<assets::MegaTextureAtlas> atlas;
    std::shared_ptr<UiTextures> textures;
    std::unique_ptr<FontProvider> fonts;
    std::optional<data::ui::TextDatabase> text_database;
    std::optional<data::ui::TextLookup> text;
    chat::WindowStyle style;
    chat::Window window;
    chat::Input input;
    // The layout of the current viewport size.
    Vector2 size;
    Control* root{};
    Control* rows_root{};
    BuiltDialog dialog;
    LineEdit* edit{};
    BaseButton* team{};
    Ref<Font> font;
    int font_px{};
    double wrap_px{}, window_x{}, window_y{};
    std::uint64_t built_rows_generation{};
    bool rows_dirty{true};
    // #10655: the edit line's authored width, the widest and the number of the shown rows, the line height and the top bar.
    float edit_width{}, rows_width{}, line_height{};
    std::optional<Rect2> bar;
    explicit Resources(chat::WindowStyle value) : style(value), window(std::move(value)) {}
    [[nodiscard]] std::string words(std::string_view key) {
        if (!text) return std::string(key);
        return data::ui::to_utf8(text->text(key));
    }
};

EawrMatchChat::EawrMatchChat() {
    if (g_active == nullptr) g_active = this;
    hidden_ = InterfaceSwitch::instance().hidden();
    interface_follow_ = InterfaceSwitch::instance().subscribe(follower_);
    set_process(true);
}
EawrMatchChat::~EawrMatchChat() {
    if (test_fixture_ && test_hub) { net::ActiveMatchChat::retire(test_hub.get()); test_hub.reset(); }
    if (g_active == this) g_active = nullptr;
}
EawrMatchChat* EawrMatchChat::active() noexcept { return g_active; }
void EawrMatchChat::set_seat_colours(std::vector<SeatColour> colours) {
    if (seat_colours_ == colours) return;
    seat_colours_ = std::move(colours);
    if (resources_) resources_->rows_dirty = true;
}

void EawrMatchChat::_bind_methods() {
    ClassDB::bind_method(D_METHOD("test_setup", "game_root", "layer_root", "font_cache"), &EawrMatchChat::test_setup);
    ClassDB::bind_method(D_METHOD("test_press_interface"), &EawrMatchChat::test_press_interface);
    ClassDB::bind_method(D_METHOD("test_state"), &EawrMatchChat::test_state);
    ClassDB::bind_method(D_METHOD("test_set_text", "text"), &EawrMatchChat::test_set_text);
}

bool EawrMatchChat::test_setup(String game_root, String layer_root, String font_cache) {
    const auto game = ViewerPath{std::string(game_root.utf8().get_data())}.native();
    const auto layer = ViewerPath{std::string(layer_root.utf8().get_data())}.native();
    const std::vector<vfs::LayerRoot> roots{{"mod", layer / "Data"}, {"expansion", game / "corruption" / "Data"},
                                             {"base", game / "GameData" / "Data"}};
    auto chain = vfs::resolve_manifest_chain(roots);
    if (!chain) return false;
    std::vector<vfs::MountSpec> specs;
    for (auto& item : chain.value()) specs.push_back(std::move(item.mount));
    auto mounted = vfs::Vfs::mount(specs);
    if (!mounted) return false;
    files_ = std::make_shared<vfs::Vfs>(std::move(mounted.value()));
    vfs_ = files_.get();
    font_cache_ = std::string(font_cache.utf8().get_data());
    harness_ = test_fixture_ = true;
    net::MatchChatHub::Options options;
    options.roles = {net::ChatRole::player, net::ChatRole::player};
    options.seats = {{"Test", 0}, {"Ally", 1}};
    test_hub = std::make_shared<net::MatchChatHub>(std::move(options));
    test_hub->attach(test_transport, 0);
    const std::string message = "Visible incoming line";
    std::vector<std::uint8_t> frame{net::match_chat_request_kind, static_cast<std::uint8_t>(net::ChatChannel::all),
                                    static_cast<std::uint8_t>(message.size()), 0};
    frame.insert(frame.end(), message.begin(), message.end());
    test_hub->receive_frame(net::Received{1, std::move(frame)});
    test_hub->pump(1);
    net::ActiveMatchChat::publish(test_hub);
    return true;
}

bool EawrMatchChat::test_press_interface() { return InterfaceSwitch::instance().press(); }
void EawrMatchChat::test_set_text(String text) { if (resources_ && resources_->edit) resources_->edit->set_text(text); }
Dictionary EawrMatchChat::test_state() const {
    Dictionary state;
    state["ready"] = ready();
    state["hidden"] = hidden_;
    state["visible"] = resources_ && resources_->root && resources_->root->is_visible_in_tree();
    state["open"] = resources_ && resources_->input.is_open();
    state["typing"] = typing();
    state["focus"] = resources_ && resources_->edit && resources_->edit->has_focus();
    state["text"] = resources_ && resources_->edit ? resources_->edit->get_text() : String();
    state["rows"] = resources_ ? static_cast<int64_t>(resources_->window.rows().size()) : 0;
    // #10655: [x, y, width, height] in viewport pixels; an empty array for what is not shown.
    const auto rect = [](const Rect2& value) {
        return Array::make(value.position.x, value.position.y, value.size.x, value.size.y);
    };
    state["edit_rect"] = resources_ && resources_->edit ? rect(resources_->edit->get_global_rect()) : Array();
    state["bar_rect"] = resources_ && resources_->bar ? rect(*resources_->bar) : Array();
    state["rows_rect"] = resources_ && resources_->rows_root && resources_->rows_width > 0.0F
        ? rect(Rect2(static_cast<float>(resources_->window_x),
              static_cast<float>(resources_->window_y) + resources_->rows_root->get_position().y, resources_->rows_width,
              resources_->line_height * static_cast<float>(resources_->rows_root->get_child_count())))
        : Array();
    return state;
}

void EawrMatchChat::ensure(std::shared_ptr<const vfs::Vfs> files, std::string font_cache) {
    if (g_active != nullptr) {
        // A match after a match: the content may differ (another mod chain), so the next frame rebuilds from this one.
        g_active->files_ = std::move(files);
        g_active->vfs_ = g_active->files_.get();
        g_active->font_cache_ = std::move(font_cache);
        g_active->drop_resources();
        return;
    }
    auto* tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
    if (tree == nullptr || tree->get_root() == nullptr) return;
    auto* node = memnew(EawrMatchChat);
    node->files_ = std::move(files);
    node->vfs_ = node->files_.get();
    node->font_cache_ = std::move(font_cache);
    node->set_layer(layer_index);
    node->set_name("EawrMatchChat");
    tree->get_root()->call_deferred("add_child", node);
}

EawrMatchChat* EawrMatchChat::make_for_harness(Node& parent, const vfs::Vfs& files, std::string font_cache) {
    auto* node = memnew(EawrMatchChat);
    node->vfs_ = &files;
    node->harness_ = true;
    node->font_cache_ = std::move(font_cache);
    node->set_layer(layer_index);
    node->set_name("EawrMatchChatHarness");
    parent.add_child(node);
    return node;
}

bool EawrMatchChat::ready() const noexcept { return resources_ && resources_->root != nullptr; }

void EawrMatchChat::harness_set_text(const std::string& text) {
    if (resources_ && resources_->edit != nullptr) resources_->edit->set_text(String::utf8(text.c_str()));
}

void EawrMatchChat::drop_resources() {
    if (resources_ && resources_->root != nullptr) { remove_child(resources_->root); resources_->root->queue_free(); }
    resources_.reset();
    failed_ = false;
    seen_hub_ = false;
    idle_after_end_ms_ = 0;
}

bool EawrMatchChat::build_resources() {
    if (vfs_ == nullptr) { failure_ = "no content filesystem"; return false; }
    const vfs::Vfs& files = *vfs_;
    // The data file first: no file in any layer means no chat window (nothing is invented).
    const auto loaded = chat::load_window_style(files);
    if (loaded.invalid) UtilityFunctions::push_warning(String("EAWR-UI-MP-CHAT: an invalid Data/XML/RevisedMpChat.xml layer was skipped: ")
        + String::utf8(loaded.first_error.c_str()));
    if (!loaded.value) { failure_ = "Data/XML/RevisedMpChat.xml is not in any layer"; return false; }
    auto resources = std::make_unique<Resources>(*loaded.value);
    auto catalog = data::ui::load_dialog_catalog(files);
    if (!catalog) { failure_ = core::format_diagnostic(catalog.error()); return false; }
    resources->dialogs = std::move(catalog).value();
    if (resources->dialogs.script.find(resources->style.dialog_name) == nullptr) {
        failure_ = resources->style.dialog_name + " is not in the dialog resources";
        return false;
    }
    auto atlas = UiTextures::load_atlas(files, "data/art/textures/" + resources->dialogs.skin.texture_file + ".mtd");
    if (!atlas) { failure_ = core::format_diagnostic(atlas.error()); return false; }
    resources->atlas.emplace(std::move(atlas.value().atlas));
    resources->textures = std::move(atlas.value().textures);
    if (!resources->textures->page_failure().empty()) { failure_ = resources->textures->page_failure(); return false; }
    const std::filesystem::path cache = default_font_cache(font_cache_.empty() ? std::filesystem::path{} : ViewerPath{font_cache_}.native());
    const vfs::MountSpec font_spec{.layer_id = "font-cache", .data_root = cache,
        .loose_logical_prefix = std::string(model::font_cache_prefix), .active_archives = {}};
    auto font_mount = vfs::Vfs::mount(std::span<const vfs::MountSpec>(&font_spec, 1));
    const vfs::Vfs unmounted;
    resources->fonts = std::make_unique<FontProvider>(
        model::load_font_cache(font_mount ? font_mount.value() : unmounted, ViewerPath::utf8(cache)));
    if (auto database = data::ui::load_language_text_database(files, "english")) {
        resources->text_database.emplace(std::move(database).value());
        resources->text.emplace(*resources->text_database);
    }
    // The sender's colour: the lobby slot's colour index into the data's MP_Color_* list (WGUI-151).
    resources_ = std::move(resources);
    return true;
}

void EawrMatchChat::rebuild_layout() {
    Resources& r = *resources_;
    const Vector2 size = get_viewport()->get_visible_rect().size;
    r.size = size;
    if (r.root != nullptr) { remove_child(r.root); r.root->queue_free(); r.root = nullptr; r.rows_root = nullptr; r.edit = nullptr; r.team = nullptr; r.dialog = {}; }
    model::ThemeSources sources;
    sources.catalog = &r.dialogs;
    sources.atlas = &r.atlas->directory;
    sources.standalone = model::vfs_standalone_textures(*vfs_);
    sources.fonts = &r.fonts->cache();
    sources.language = "english";
    const auto& families = r.fonts->system_families();
    sources.system = [&families](std::string_view face) { return model::match_system_face(face, families).has_value(); };
    const auto space = model::reference_space({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)});
    const auto theme_model = model::build_theme_model(sources, space);
    // The window sits in the safe area, so on an ultrawide screen it stays with the 16:9 picture, never in the far corner.
    const double safe_left = space.safe_left * space.scale, safe_width = space.safe_width * space.scale;
    r.window_x = safe_left + r.style.x * safe_width;
    r.window_y = r.style.y * size.y;
    r.wrap_px = r.style.wrap_width * safe_width;
    const int px = model::font_pixel_height(static_cast<std::int32_t>(r.style.font_size), model::font_screen_height(space));
    r.font_px = std::max(px, 8);
    const auto resolved = r.fonts->resolve(model::FontRequest{r.style.font_name, static_cast<std::int32_t>(r.style.font_size)}, "english");
    r.font = r.fonts->font(resolved, r.style.font_bold);

    r.root = memnew(Control);
    r.root->set_name("EawrMatchChatRoot");
    r.root->set_position(Vector2());
    r.root->set_size(size);
    r.root->set_mouse_filter(Control::MOUSE_FILTER_IGNORE); // the pointer always reaches the world: nothing here is clickable but the box
    add_child(r.root);
    r.rows_root = memnew(Control);
    r.rows_root->set_name("EawrMatchChatRows");
    r.rows_root->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    r.root->add_child(r.rows_root);

    const auto* definition = r.dialogs.script.find(r.style.dialog_name);
    r.dialog = build_dialog(*definition, theme_model, r.text ? &*r.text : nullptr, model::Placement::upper_left);
    r.dialog.frame->set_theme(build_theme(theme_model, *r.textures, *r.fonts));
    r.root->add_child(r.dialog.frame);
    r.dialog.frame->set_visible(r.input.is_open() && !hidden_);
    for (auto& gadget : r.dialog.gadgets) {
        if (gadget.id == r.style.edit_control) r.edit = Object::cast_to<LineEdit>(gadget.control);
        else if (gadget.id == r.style.team_control) r.team = Object::cast_to<BaseButton>(gadget.control);
    }
    if (r.edit != nullptr) { r.edit->set_max_length(static_cast<int>(net::match_chat_max_characters)); r.edit->set_text(String::utf8(r.input.text().c_str())); }
    if (r.team != nullptr) r.team->set_pressed_no_signal(r.input.team_only());
    r.edit_width = r.edit != nullptr ? r.edit->get_size().x : 0.0F;
    r.rows_dirty = true;
}

// #10655: neither the box nor a line covers a top bar or runs under it. The box keeps its place and its edit line ends
// short of the bar; the lines keep their place unless one would reach the bar, and then start under it.
void EawrMatchChat::avoid_top_bar() {
    Resources& r = *resources_;
    r.bar = EawrBattleOverlay::shown_top_bar();
    const float gap = 4.0F * r.size.y / 720.0F;
    if (r.edit != nullptr) {
        Vector2 size(r.edit_width, r.edit->get_size().y);
        const Rect2 full(r.edit->get_global_position(), size);
        if (r.bar && full.intersects(r.bar->grow(gap))) size.x = std::max(r.bar->position.x - gap - full.position.x, 0.0F);
        if (r.edit->get_size() != size) r.edit->set_size(size);
    }
    if (r.rows_root == nullptr) return;
    float down = 0.0F;
    const Rect2 lines(static_cast<float>(r.window_x), static_cast<float>(r.window_y), r.rows_width,
        r.line_height * static_cast<float>(r.rows_root->get_child_count()));
    if (r.bar && lines.has_area() && lines.intersects(r.bar->grow(gap))) down = r.bar->get_end().y + gap - lines.position.y;
    r.rows_root->set_position(Vector2(0.0F, down));
}

void EawrMatchChat::refresh_rows() {
    Resources& r = *resources_;
    if (r.rows_root == nullptr) return;
    for (int64_t i = r.rows_root->get_child_count() - 1; i >= 0; --i) {
        Node* child = r.rows_root->get_child(i);
        r.rows_root->remove_child(child);
        child->queue_free();
    }
    const float line_height = r.font.is_valid() ? r.font->get_height(r.font_px) : static_cast<float>(r.font_px);
    const auto& rows = r.window.rows();
    r.line_height = line_height;
    r.rows_width = 0.0F;
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        auto* label = memnew(Label);
        label->set_text(String::utf8(row.text.c_str()));
        label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        Color colour(1, 1, 1, 1);
        if (row.notice) colour = Color(r.style.notice_rgba[0] / 255.0F, r.style.notice_rgba[1] / 255.0F, r.style.notice_rgba[2] / 255.0F, r.style.notice_rgba[3] / 255.0F);
        else if (const auto seat_colour = chat::row_seat_colour(row, seat_colours_)) {
            const auto& rgb = *seat_colour;
            colour = Color(rgb[0] / 255.0F, rgb[1] / 255.0F, rgb[2] / 255.0F, 1.0F);
        }
        if (r.font.is_valid()) label->add_theme_font_override("font", r.font);
        label->add_theme_font_size_override("font_size", r.font_px);
        label->add_theme_color_override("font_color", colour);
        // Project presentation choice (not a retail value): a thin dark outline so the lines read over the battle.
        label->add_theme_color_override("font_outline_color", Color(0, 0, 0, 0.85F));
        label->add_theme_constant_override("outline_size", std::max(1, r.font_px / 8));
        const double step = (r.style.oldest_at_top ? static_cast<double>(index) : static_cast<double>(rows.size() - 1 - index)) * line_height;
        label->set_position(Vector2(static_cast<float>(r.window_x), static_cast<float>(r.window_y + step)));
        r.rows_root->add_child(label);
        if (r.font.is_valid())
            r.rows_width = std::max(r.rows_width, r.font->get_string_size(label->get_text(), HORIZONTAL_ALIGNMENT_LEFT, -1, r.font_px).x);
    }
    r.rows_dirty = false;
}

void EawrMatchChat::open_box() {
    Resources& r = *resources_;
    const auto snapshot = hub_ ? hub_->snapshot() : nullptr;
    r.input.open(snapshot && snapshot->self_role == net::ChatRole::bystander);
    if (r.edit != nullptr) { r.edit->set_text(""); }
    if (r.team != nullptr) { r.team->set_pressed_no_signal(r.input.team_only()); r.team->set_visible(!r.input.spectator()); }
    if (r.dialog.frame != nullptr) r.dialog.frame->set_visible(!hidden_);
    if (r.edit != nullptr) r.edit->grab_focus(); // the focused edit line is what keeps typed keys from the world (UI-07)
}

void EawrMatchChat::close_box() {
    Resources& r = *resources_;
    r.input.close();
    if (r.dialog.frame != nullptr) r.dialog.frame->set_visible(false);
    if (r.edit != nullptr) { r.edit->release_focus(); r.edit->set_text(""); }
}

void EawrMatchChat::send_box() {
    Resources& r = *resources_;
    if (r.edit != nullptr) r.input.set_text(std::string(r.edit->get_text().utf8().get_data()));
    if (r.team != nullptr) r.input.set_team_only(r.team->is_pressed());
    chat::Input::Submission out;
    if (r.input.submit(out) != chat::Input::Result::submitted) return;
    if (hub_ && !hub_->submit(out.text, out.team_only ? net::ChatChannel::allies : net::ChatChannel::all)) {
        const auto key = chat::notice_key(chat::SendResult::send_failed, r.style);
        r.window.notice(r.words(key), Time::get_singleton()->get_ticks_msec(), r.wrap_px,
            [&r](std::string_view text) { return r.font.is_valid() ? static_cast<double>(r.font->get_string_size(String::utf8(std::string(text).c_str()), HORIZONTAL_ALIGNMENT_LEFT, -1, r.font_px).x) : 0.0; });
        r.rows_dirty = true;
    }
    if (r.edit != nullptr) r.edit->set_text(""); // WGUI-149: the box stays open, empty, the choice stored
}

void EawrMatchChat::type_and_send(const std::string& text, const bool team_only) {
    if (!resources_ || !hub_) return;
    if (!resources_->input.is_open()) open_box();
    if (resources_->edit != nullptr) resources_->edit->set_text(String::utf8(text.c_str()));
    if (resources_->team != nullptr) resources_->team->set_pressed_no_signal(team_only);
    resources_->input.set_team_only(team_only);
    send_box();
}

void EawrMatchChat::harness_click_team() {
    if (resources_ && resources_->team != nullptr) resources_->team->set_pressed(!resources_->team->is_pressed());
}

bool EawrMatchChat::typing() const noexcept { return !hidden_ && resources_ && resources_->input.is_open(); }

void EawrMatchChat::set_interface_hidden(const bool hidden) {
    hidden_ = hidden;
    if (!resources_) return;
    if (resources_->root != nullptr) resources_->root->set_visible(!hidden);
    if (resources_->edit != nullptr && resources_->input.is_open()) {
        if (hidden) resources_->edit->release_focus();
        else resources_->edit->grab_focus();
    }
}

bool EawrMatchChat::handle_key(const InputEventKey& event) {
    if (hidden_ || !resources_ || !hub_ || !event.is_pressed() || event.is_echo()) return false;
    Resources& r = *resources_;
    const auto snapshot = hub_->snapshot();
    if (!snapshot || !snapshot->attached) return false;
    if (r.input.is_open()) {
        const auto code = key_map_code(event);
        if (code == static_cast<std::int64_t>(KEY_ESCAPE)) { close_box(); return true; }
        if (code == static_cast<std::int64_t>(KEY_TAB)) {
            // The check box is the one state a click and a Tab share: Tab inverts what the box shows now (a spectator has no
            // team-only choice).
            if (!r.input.spectator()) {
                const bool next = r.team != nullptr ? !r.team->is_pressed() : !r.input.team_only();
                r.input.set_team_only(next);
                if (r.team != nullptr) r.team->set_pressed_no_signal(next);
            }
            return true;
        }
        if (code == static_cast<std::int64_t>(KEY_ENTER) || code == static_cast<std::int64_t>(KEY_KP_ENTER)) { send_box(); return true; }
        return false; // every other key is the edit line's (it holds the focus)
    }
    // Closed: the player's INITIATE_CHAT binding (the key map, KM-B2), never a key typed into another text control and
    // never while a modal dialog or the console owns the input.
    const auto* settings = ActiveSettings::get();
    static const model::PlayerSettings defaults{};
    const auto chord = model::effective_key(settings != nullptr ? *settings : defaults, "INITIATE_CHAT");
    if (!chord || !(*chord == key_map_chord(event))) return false;
    const auto focus = input_focus(*get_viewport());
    if (focus.text_focus || focus.modal_open) return false;
    open_box();
    return true;
}

void EawrMatchChat::refresh_hub() {
    auto current = net::ActiveMatchChat::current();
    if (current != hub_) {
        if (resources_ && resources_->input.is_open()) close_box();
        hub_ = std::move(current);
        seen_revision_ = 0;
        // #10816: the window outlives a match; its lines do not. A hub that carries into a battle is the same object.
        if (resources_) { resources_->window.clear(); refresh_rows(); }
        if (hub_) { seen_hub_ = true; idle_after_end_ms_ = 0; }
    }
}

void EawrMatchChat::_process(double) {
    refresh_hub();
    const auto now = static_cast<std::uint64_t>(Time::get_singleton()->get_ticks_msec());
    if (!hub_) {
        // The match ended: let go of the content after a moment (the last lines may still be read), then free this node.
        if (seen_hub_ && !harness_) {
            if (idle_after_end_ms_ == 0) idle_after_end_ms_ = now;
            if (now - idle_after_end_ms_ > 15000) {
                if (g_active == this) g_active = nullptr; // a later match makes a fresh one
                queue_free();
            }
        }
        return;
    }
    if (test_fixture_ && test_hub) test_hub->pump(now); // the fixture has no match driver to pump it
    if (failed_) return;
    if (!resources_) {
        if (!build_resources()) {
            failed_ = true;
            UtilityFunctions::push_warning(String("EAWR-UI-MP-CHAT: the chat window is unavailable: ") + String::utf8(failure_.c_str()));
            return;
        }
        rebuild_layout();
    } else if (get_viewport()->get_visible_rect().size != resources_->size) {
        rebuild_layout();
    }
    Resources& r = *resources_;
    const auto measure_function = [&r](std::string_view text) {
        return r.font.is_valid() ? static_cast<double>(r.font->get_string_size(String::utf8(std::string(text).c_str()), HORIZONTAL_ALIGNMENT_LEFT, -1, r.font_px).x) : 0.0;
    };
    const chat::Measure measure(measure_function);
    const auto words_function = [&r](std::string_view key) { return r.words(key); };
    const chat::TextOf words(words_function);
    if (hub_->revision() != seen_revision_) {
        if (const auto snapshot = hub_->snapshot()) {
            seen_revision_ = snapshot->revision;
            r.window.update(adapt(*snapshot), now, r.wrap_px, measure, words);
        }
    }
    // #10655: why a line did not leave, for the log a report comes with.
    for (const auto& refusal : hub_->take_refusals())
        UtilityFunctions::print(String("EAWR net event=chat-not-sent ") + String::utf8(refusal.c_str()));
    for (const auto result : hub_->take_notices()) {
        const auto key = chat::notice_key(adapt(result), r.style);
        if (!key.empty()) r.window.notice(r.words(key), now, r.wrap_px, measure);
    }
    r.window.expire(now); // wall time, whatever the simulation or the pause state does
    if (r.window.take_dirty() || r.rows_dirty) refresh_rows();
    if (r.style.fade && r.style.expiry_ms > 0 && r.rows_root != nullptr) {
        // The authored Fade: a line's opacity falls linearly over its life (retail ships No, so the default never fades).
        const auto& rows = r.window.rows();
        const int64_t shown = r.rows_root->get_child_count();
        for (int64_t i = 0; i < shown && static_cast<std::size_t>(i) < rows.size(); ++i) {
            auto* item = Object::cast_to<CanvasItem>(r.rows_root->get_child(i));
            if (item == nullptr) continue;
            const double left = rows[static_cast<std::size_t>(i)].expires_ms > now ? static_cast<double>(rows[static_cast<std::size_t>(i)].expires_ms - now) : 0.0;
            item->set_modulate(Color(1, 1, 1, static_cast<float>(std::min(1.0, left / static_cast<double>(r.style.expiry_ms)))));
        }
    }
    // HIDE-UI-HOOK: the hide-interface switch calls set_interface_hidden(); nothing else decides visibility here.
    r.root->set_visible(!hidden_);
    avoid_top_bar();
}

std::string EawrMatchChat::report_json() const {
    std::ostringstream out;
    out << "{\"active\": " << (resources_ ? "true" : "false") << ", \"failure\": \"" << failure_ << "\"";
    if (resources_) {
        out << ", \"typing\": " << (resources_->input.is_open() ? "true" : "false")
            << ", \"team_only\": " << (resources_->input.team_only() ? "true" : "false")
            << ", \"team_box\": " << (resources_->team != nullptr && resources_->team->is_pressed() ? "true" : "false")
            << ", \"spectator\": " << (resources_->input.spectator() ? "true" : "false")
            << ", \"rows\": [";
        bool first = true;
        for (const auto& row : resources_->window.rows()) {
            out << (first ? "" : ", ") << "{\"notice\": " << (row.notice ? "true" : "false") << ", \"text\": \"";
            for (const char c : row.text) { if (c == '"' || c == '\\') out << '\\'; out << c; }
            out << "\", \"sender\": " << row.sender;
            if (const auto rgb = chat::row_seat_colour(row, seat_colours_))
                out << ", \"colour\": [" << static_cast<unsigned>((*rgb)[0]) << ", " << static_cast<unsigned>((*rgb)[1])
                    << ", " << static_cast<unsigned>((*rgb)[2]) << "]";
            out << "}";
            first = false;
        }
        out << "]";
    }
    out << "}";
    return out.str();
}

} // namespace eawr::presentation::godot_backend
