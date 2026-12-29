#pragma once
#include "galactic_mode.hpp"
#include "ui/dialog_builder.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/platform/live_story_feed.hpp"
#include "eawr/presentation/ui/story_summary.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <godot_cpp/variant/vector2.hpp>

namespace godot { class Control; }

namespace eawr::presentation::godot_backend {
class EawrOverlayButton;

// The story summary / "Active Story Objectives" window behind the story-arc button (WST-58/68/70, WGUI-36, H088),
// built on the authored story summary dialog: the Active and Completed tabs, the goal list, the chapter's "incoming
// transmission" header and recap, the hint and the Close button. It consumes only the session's unhashed story
// presentation feed (goal rows and summary requests) and the dialog file's text; it owns no campaign state. Which goals
// are viewed is local state (not saved): HCB-71. The chapter plays in steps with its sounds, its speech and the speaker's hologram,
// which plays in the command bar's movie slot beside the window (WST-83/137).
class StorySummaryWidget final {
public:
    void service(GalacticMode::State&);
    void open(GalacticMode::State&);
    // WGUI-36: the story button has something to open.
    [[nodiscard]] bool has_goals() const noexcept { return model_.has_goals(); }
    [[nodiscard]] bool visible() const noexcept { return model_.visible(); } // the window is open (a modal layer)
    [[nodiscard]] bool holds_galactic_pause() const noexcept { return model_.holds_galactic_pause(); }
    [[nodiscard]] const presentation::ui::StorySummary& model() const noexcept { return model_; }
    [[nodiscard]] std::string report_json() const;
    static constexpr const char* story_button = "b_story_arc_g"; // the galactic command bar's story button
    // State::read_story_feed: the snapshot before its first row, then every row in feed order. feed_row is true for a quiet
    // mission that found the window closed at that row: the story button then flashes.
    void feed_started(const platform::LiveStoryPresentations& published);
    [[nodiscard]] bool feed_row(GalacticMode::State&, const platform::LiveStoryPresentation& row, bool incomplete);
    // A new or loaded session: forget the goals and the viewed marks; the window itself stays built.
    void reset();

private:
    void rebuild(GalacticMode::State&);
    void refresh(GalacticMode::State&);
    void refresh_recap(); // the header and the recap list from the playback
    // Runs the shown goal's chapter up to now; true when the header or the recap list changed.
    bool play(GalacticMode::State&);
    [[nodiscard]] std::vector<std::string> extra_lines(GalacticMode::State&, const presentation::ui::StoryGoalRow&);
    void close();
    void choose(std::int64_t index);
    [[nodiscard]] std::string resolve(GalacticMode::State&, const std::string& key);
    [[nodiscard]] const std::string& dialog_text(GalacticMode::State&, const std::string& name);
    [[nodiscard]] std::optional<presentation::ui::StoryChapterText> chapter_of(GalacticMode::State&, const presentation::ui::StoryGoalRow&);
    presentation::ui::StorySummary model_;
    GalacticMode::State* state_{}; // set by service(); close() raises the closing story event through it
    std::uint64_t drawn_{};
    // WST-58: the local faction's Default_Transmission_Message key and SFXEvent_Mission_Added event, read once.
    std::optional<std::pair<std::string, std::string>> transmission_;
    void announce_transmission(GalacticMode::State& state, bool sound);
    bool dirty_{true};
    std::shared_ptr<data::ui::TextDatabase> text_;
    bool text_tried_{};
    std::map<std::string, std::string> dialog_texts_; // by dialog name: the file's text, read once
    godot::Control* root_{};
    std::optional<BuiltDialog> dialog_;
    std::vector<EawrOverlayButton*> relays_;
    godot::Vector2 built_size_;
    godot::Vector2 failed_size_; // the size a dialog build failed at: not retried until the size changes
    std::size_t build_failures_{};
    std::vector<std::string> arial_families_; std::size_t system_family_count_{}; // report only: what the host offers
    std::vector<std::string> list_tags_; // the goal list's rows, in order, for selection
    presentation::ui::StoryPlayback playback_;
    // What playback_ runs: it starts over when another goal is shown or the window or tab opens.
    struct Playing { std::string tag, dialog; std::int64_t chapter{}; std::uint64_t showing{}; bool operator==(const Playing&) const = default; };
    std::optional<Playing> playing_;
    std::optional<presentation::ui::StoryChapterText> playing_chapter_;
    std::size_t rebuilds_{};
    std::uint64_t speeches_ended_{}; // of the galaxy's audio, as last seen
};
void service_story_summary(GalacticMode::State&);
} // namespace eawr::presentation::godot_backend
