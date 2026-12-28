#include "eawr/presentation/ui/story_summary.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>

namespace eawr::presentation::ui {
namespace {
std::string_view trimmed(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}
bool iequals(std::string_view left, std::string_view right) {
    return std::equal(left.begin(), left.end(), right.begin(), right.end(), [](char a, char b) {
        return std::toupper(static_cast<unsigned char>(a)) == std::toupper(static_cast<unsigned char>(b)); });
}
bool starts_with_word(std::string_view line, std::string_view word) {
    if (line.size() <= word.size() || !iequals(line.substr(0, word.size()), word)) return false;
    return std::isspace(static_cast<unsigned char>(line[word.size()])) != 0;
}
// WST-83: an operand is one word.
std::string operand(std::string_view line, const std::size_t keyword) {
    const auto body = trimmed(line.substr(keyword));
    return std::string(body.substr(0, body.find_first_of(" \t#]")));
}
} // namespace

std::optional<StoryChapterText> story_dialog_chapter(const std::string_view file_text, const std::int64_t chapter) {
    using Kind = StoryStep::Kind;
    std::optional<StoryChapterText> found;
    bool inside = false;
    const auto add = [&](StoryStep step) { found->steps.push_back(std::move(step)); };
    std::string_view rest = file_text;
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        const auto line = trimmed(rest.substr(0, end));
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        if (line.empty() || line.front() == '#') continue;
        if (line.front() == '[') {
            inside = false;
            const auto close = line.find(']');
            auto body = trimmed(line.substr(1, close == std::string_view::npos ? std::string_view::npos : close - 1));
            constexpr std::string_view word = "CHAPTER";
            if (body.size() <= word.size() || !iequals(body.substr(0, word.size()), word)) continue;
            body = trimmed(body.substr(word.size()));
            std::int64_t number{};
            const auto parsed = std::from_chars(body.data(), body.data() + body.size(), number);
            if (parsed.ec == std::errc{} && number == chapter && !found) { inside = true; found.emplace(); }
            continue;
        }
        if (!inside) continue;
        if (starts_with_word(line, "TITLE")) add({.kind = Kind::title, .key = std::string(trimmed(line.substr(5)))});
        else if (starts_with_word(line, "TEXT")) add({.kind = Kind::text, .key = std::string(trimmed(line.substr(4)))});
        else if (iequals(line, "EXTRA_TEXT") || starts_with_word(line, "EXTRA_TEXT")) add({.kind = Kind::extra_text});
        else if (starts_with_word(line, "SFX")) add({.kind = Kind::sound, .key = operand(line, 3)});
        else if (starts_with_word(line, "MOVIE")) add({.kind = Kind::movie, .key = operand(line, 5)});
        else if (starts_with_word(line, "MOVIE_ONCE")) add({.kind = Kind::movie_once, .key = operand(line, 10)});
        else if (iequals(line, "STOPMOVIE") || starts_with_word(line, "STOPMOVIE")) add({.kind = Kind::stop_movie});
        else if (starts_with_word(line, "DIALOG")) add({.kind = Kind::speech, .key = operand(line, 6)});
        else if (iequals(line, "WAIT_SPEECH") || starts_with_word(line, "WAIT_SPEECH")) add({.kind = Kind::wait_speech});
        else if (starts_with_word(line, "WAIT")) {
            // WST-83: an integer; a word (stock writes `WAIT SPEECH`) reads as zero and waits nothing.
            std::int32_t milliseconds{};
            const auto body = trimmed(line.substr(4));
            const auto parsed = std::from_chars(body.data(), body.data() + body.size(), milliseconds);
            if (parsed.ec != std::errc{}) milliseconds = 0;
            add({.kind = Kind::wait, .count = static_cast<std::uint32_t>(std::max(milliseconds, 0))});
        }
        else if (starts_with_word(line, "TEXTCOLOR")) {
            // Three or four integers r g b [a], alpha 255 when omitted (WST-83); a malformed line keeps the colour in effect
            // (diagnosis belongs to the loader).
            StoryColour parts{0, 0, 0, 255};
            auto body = trimmed(line.substr(9));
            bool good = true;
            for (auto& part : parts) {
                body = trimmed(body);
                if (body.empty() && &part == &parts.back()) break;
                int value{};
                const auto parsed = std::from_chars(body.data(), body.data() + body.size(), value);
                if (parsed.ec != std::errc{}) { good = false; break; }
                part = static_cast<std::uint8_t>(std::clamp(value, 0, 255));
                body.remove_prefix(static_cast<std::size_t>(parsed.ptr - body.data()));
            }
            if (good) add({.kind = Kind::colour, .colour = parts});
        } else if (starts_with_word(line, "NEWLINE")) {
            // n blank rows; a malformed or missing count is one row. Bounded so a bad file cannot flood the list.
            int count = 1;
            const auto body = trimmed(line.substr(7));
            const auto parsed = std::from_chars(body.data(), body.data() + body.size(), count);
            if (parsed.ec != std::errc{}) count = 1;
            if (count > 0) add({.kind = Kind::blank, .count = static_cast<std::uint32_t>(std::min(count, 32))});
        }
    }
    return found;
}

std::string StoryChapterText::first_text_key() const {
    for (const auto& step : steps) if (step.kind == StoryStep::Kind::text) return step.key;
    return {};
}

namespace {
// WST-56: a `%s` takes the next argument (nothing once they run out) and `%%` is a percent sign, as the original's printf.
std::string fill_arguments(const std::string_view text, const std::span<const std::string> arguments) {
    std::string out;
    std::size_t used = 0;
    for (std::size_t at = 0; at < text.size(); ++at) {
        if (text[at] != '%' || at + 1 == text.size()) { out += text[at]; continue; }
        if (text[at + 1] == '%') { out += '%'; ++at; continue; }
        auto end = at + 1;
        while (end < text.size() && (text[end] == '-' || text[end] == 'l' || (text[end] >= '0' && text[end] <= '9'))) ++end;
        if (end == text.size() || (text[end] != 's' && text[end] != 'S')) { out += text[at]; continue; }
        if (used < arguments.size()) out += arguments[used];
        ++used;
        at = end;
    }
    return out;
}
std::optional<std::uint64_t> id_of(const std::string_view text) {
    std::uint64_t value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? std::optional(value) : std::nullopt;
}
} // namespace

std::vector<std::string> story_extra_lines(const std::span<const std::string> tokens, const StoryTextNames& names) {
    std::vector<std::string> lines;
    const auto split = [](const std::string_view token) {
        const auto colon = token.find(':');
        return colon == std::string_view::npos ? std::pair{std::string_view{}, token}
                                               : std::pair{token.substr(0, colon), token.substr(colon + 1)};
    };
    for (std::size_t at = 0; at < tokens.size();) {
        const auto [kind, key] = split(tokens[at++]);
        if (kind != "line") continue; // an argument without a line: a state from before lines were marked
        std::vector<std::string> arguments;
        for (; at < tokens.size(); ++at) {
            const auto [what, value] = split(tokens[at]);
            if (what == "line") break;
            std::optional<std::string> text;
            if (what == "text") text = names.text(value);
            else if (what == "int") text = std::string(value);
            else if (what == "name") text = names.named_type(value);
            else if (const auto id = id_of(value)) text = what == "type" ? names.type(*id) : names.object(*id);
            arguments.push_back(text.value_or(std::string{}));
        }
        lines.push_back(fill_arguments(names.text(key), arguments));
    }
    return lines;
}

void StoryPlayback::restart() { next_ = 0; due_ = 0; lines_.clear(); }
void StoryPlayback::closed() { restart(); header_.clear(); speaking_ = false; }

bool StoryPlayback::advance(const StoryChapterText& chapter, const std::uint64_t now_ms, const Source& source) {
    using Kind = StoryStep::Kind;
    bool changed = false;
    while (next_ < chapter.steps.size() && due_ <= now_ms) {
        const auto& step = chapter.steps[next_];
        if (step.kind == Kind::wait_speech && speaking_) break; // looked at again until the speech has ended
        ++next_;
        switch (step.kind) {
        case Kind::title: header_ = source.text(step.key); changed = true; break;
        case Kind::text: lines_.push_back({source.text(step.key), colour_}); changed = true; break;
        case Kind::extra_text:
            for (auto& line : source.extra_lines()) { lines_.push_back({std::move(line), colour_}); changed = true; }
            break;
        case Kind::colour: colour_ = step.colour; break;
        case Kind::blank: lines_.insert(lines_.end(), step.count, Line{{}, colour_}); changed = true; break;
        case Kind::wait: due_ = now_ms + step.count; break;
        case Kind::sound: source.sound(step.key); break;
        case Kind::movie: source.movie(step.key, true); break;
        case Kind::movie_once: source.movie(step.key, false); break;
        case Kind::stop_movie: source.stop_movie(); break;
        case Kind::speech: speaking_ = source.speech(step.key); break;
        case Kind::wait_speech: break;
        }
    }
    return changed;
}

StoryGoalColours StoryGoalInk::next(const StoryChapterText& chapter, const bool completed, const bool viewed) {
    for (const auto& step : chapter.steps) {
        if (step.kind == StoryStep::Kind::text) break;
        if (step.kind != StoryStep::Kind::colour) continue;
        full_ = step.colour;
        for (std::size_t part = 0; part < full_.size(); ++part)
            dimmed_[part] = static_cast<std::uint8_t>(full_[part] * 66U / 100U);
    }
    if (completed) return {dimmed_, dimmed_};
    if (viewed) return {dimmed_, {0xAC, 0xAC, 0xFF, 0xFF}};
    return {full_, full_};
}

StoryQuietNotice story_quiet_notice(const std::string_view text, const std::string_view mission_sound, const bool sound_on) {
    // WST-144: no text means no line, but the sound does not depend on the text.
    StoryQuietNotice notice;
    notice.line = !text.empty();
    if (sound_on) (notice.line ? notice.line_sound : notice.sound) = mission_sound;
    return notice;
}

void StorySummary::request(const Request action, const std::string_view tag, const std::int64_t chapter) {
    switch (action) {
    case Request::open:
        if (!visible_) ++showing_;
        visible_ = true; // WST-144: a popup leaves the button's flash alone
        break;
    case Request::refresh:
        if (!visible_) return;
        break;
    case Request::flash_button:
        flashing_ = true; ++revision_;
        return;
    case Request::refresh_or_flash:
        if (!visible_) { flashing_ = true; ++revision_; return; }
        break; // WST-70: an open summary refreshes without the quiet branch
    }
    listed_viewed_ = viewed_; // the list is filled before the goal is read
    tag_ = std::string(tag); chapter_ = chapter; ++revision_;
    if (const auto* goal = find(tag_)) tab_ = goal->completed ? Tab::completed : Tab::active;
    mark_viewed();
}

std::size_t StorySummary::close() {
    const bool was_visible = visible_;
    visible_ = false;
    std::size_t removed = 0;
    for (auto at = goals_.begin(); at != goals_.end();) {
        if (at->remove_after_viewed && viewed(at->tag)) { at = goals_.erase(at); ++removed; } else ++at;
    }
    std::erase_if(viewed_, [&](const std::string& tag) { return !find(tag); });
    if (removed || was_visible) { settle_selection(); ++revision_; }
    return removed;
}

const StoryGoalRow* StorySummary::find(const std::string_view tag) const {
    for (const auto& goal : goals_) if (goal.tag == tag) return &goal;
    return nullptr;
}

bool StorySummary::viewed(const std::string_view tag) const {
    return std::find(viewed_.begin(), viewed_.end(), tag) != viewed_.end();
}

bool StorySummary::listed_viewed(const std::string_view tag) const {
    return std::find(listed_viewed_.begin(), listed_viewed_.end(), tag) != listed_viewed_.end();
}

void StorySummary::mark_viewed() {
    if (visible_ && !tag_.empty() && find(tag_) && !viewed(tag_)) viewed_.push_back(tag_);
}

bool StorySummary::has_goals() const noexcept {
    return std::any_of(goals_.begin(), goals_.end(), [](const StoryGoalRow& goal) { return !goal.hidden; });
}

std::vector<const StoryGoalRow*> StorySummary::rows() const {
    std::vector<const StoryGoalRow*> result;
    for (const auto& goal : goals_)
        if (!goal.hidden && goal.completed == (tab_ == Tab::completed)) result.push_back(&goal);
    return result;
}

const StoryGoalRow* StorySummary::selected() const {
    const auto* goal = find(tag_);
    return goal && !goal->hidden && goal->completed == (tab_ == Tab::completed) ? goal : nullptr;
}

// Keeps the shown goal on the shown tab: a goal that left it (completed, hidden, removed) gives way to the tab's first.
void StorySummary::settle_selection() {
    if (const auto* goal = selected()) { chapter_ = goal->chapter; return; }
    const auto shown = rows();
    if (shown.empty()) { if (find(tag_)) { tag_.clear(); chapter_ = 0; } return; } // an unlisted request tag stays as asked
    tag_ = shown.front()->tag; chapter_ = shown.front()->chapter;
    mark_viewed();
}

void StorySummary::set_goal(StoryGoalRow row) {
    auto at = std::find_if(goals_.begin(), goals_.end(), [&](const StoryGoalRow& goal) { return goal.tag == row.tag; });
    if (at == goals_.end()) goals_.insert(goals_.begin(), std::move(row)); else *at = std::move(row);
    ++revision_;
    if (!tag_.empty() || visible_) settle_selection();
}

void StorySummary::erase_goal(const std::string_view tag) {
    const auto before = goals_.size();
    std::erase_if(goals_, [&](const StoryGoalRow& goal) { return goal.tag == tag; });
    if (goals_.size() == before) return;
    std::erase_if(viewed_, [&](const std::string& seen) { return seen == tag; });
    ++revision_;
    settle_selection();
}

void StorySummary::clear_goals() {
    if (goals_.empty() && viewed_.empty()) return;
    goals_.clear(); viewed_.clear(); listed_viewed_.clear(); tag_.clear(); chapter_ = 0; ++revision_;
}

void StorySummary::choose_tab(const Tab tab) {
    if (tab == tab_) return;
    tab_ = tab; tag_.clear(); chapter_ = 0; ++showing_;
    listed_viewed_ = viewed_;
    settle_selection();
    ++revision_;
}

void StorySummary::select(const std::string_view tag) {
    const auto* goal = find(tag);
    if (!goal || goal->hidden || goal->completed != (tab_ == Tab::completed) || tag_ == tag) return;
    tag_ = goal->tag; chapter_ = goal->chapter;
    mark_viewed();
    ++revision_;
}

} // namespace eawr::presentation::ui
