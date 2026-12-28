#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace eawr::platform {

// Starts the line of a failed preparation's text that names what failed (campaign_loading_error).
inline constexpr std::string_view campaign_loading_cause = "\nCause: ";

// What the error box may show of a failed battle preparation (#12133). Players share pictures of it, so it names a file
// by its path below the game or mod folder, or by its bare name when it lies elsewhere, never by where it is on the
// player's machine. The report and the log keep the full text. `folders` are the folders a shown path starts below.
[[nodiscard]] inline std::string campaign_loading_box_text(const std::string_view text,
    const std::span<const std::string> folders) {
    constexpr std::size_t limit = 500; // bytes; the fixed message with one file error stays below it
    const auto separator = [](const char c) { return c == '/' || c == '\\'; };
    const auto blank = [](const char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    const auto lower = [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    const auto letter = [&](const char c) { return lower(c) >= 'a' && lower(c) <= 'z'; };
    // Every byte of a UTF-8 sequence counts as part of a word.
    const auto word = [&](const char c) {
        return letter(c) || (c >= '0' && c <= '9') || c == '_' || (static_cast<unsigned char>(c) & 0x80U) != 0;
    };
    const auto drive = [&](const std::size_t at) {
        return at + 2 < text.size() && letter(text[at]) && text[at + 1] == ':' && separator(text[at + 2]);
    };
    // An absolute path begins here: C:/x, //server/x or /home/<name>. A logical path (data/xml/x.xml) never does.
    const auto begins = [&](const std::size_t at) {
        if (drive(at)) return at == 0 || !word(text[at - 1]);
        if (!separator(text[at]) || at + 1 >= text.size() || blank(text[at + 1])) return false;
        if (text[at] == '\\' && text[at + 1] != '\\') return false;
        return at == 0 || blank(text[at - 1]) || std::string_view("'\"`([{=,;").find(text[at - 1]) != std::string_view::npos;
    };
    // The length of the longest listed folder this path lies below, its separator included; 0 without one.
    const auto below = [&](const std::size_t at) {
        std::size_t longest = 0;
        for (const auto& folder : folders) {
            std::size_t size = folder.size();
            while (size > 0 && separator(folder[size - 1])) --size;
            if (size == 0 || size < longest || at + size >= text.size() || !separator(text[at + size])) continue;
            std::size_t same = 0;
            while (same < size && (lower(text[at + same]) == lower(folder[same])
                || (separator(text[at + same]) && separator(folder[same])))) ++same;
            if (same == size) longest = size + 1;
        }
        return longest;
    };
    // A quoted path ends at its closing quote, not at an apostrophe in a name. An unquoted one can hold spaces, so it
    // runs to the first character no path holds: that can drop words after it, but never shows a part of the path.
    const auto end_of = [&](const std::size_t at) {
        const char quote = at > 0 && (text[at - 1] == '\'' || text[at - 1] == '`') ? text[at - 1] : '\0';
        std::size_t end = at;
        for (; end < text.size(); ++end) {
            const char c = text[end];
            const bool last = end + 1 == text.size();
            if (c == '\n' || c == '\r' || c == '"' || c == '<' || c == '>' || c == '|') break;
            if (c == ':' && (last || !separator(text[end + 1]))) break;
            if (quote != '\0' && c == quote && (last || !word(text[end + 1]))) break;
        }
        return end;
    };

    std::string shown;
    for (std::size_t at = 0; at < text.size();) {
        if (!begins(at)) { shown += text[at++]; continue; }
        if (const auto skip = below(at); skip != 0) { // the rest is copied as it is
            at += skip;
            continue;
        }
        const auto end = end_of(at);
        auto stop = end;
        while (stop > at && separator(text[stop - 1])) --stop;
        auto name = stop;
        while (name > at && !separator(text[name - 1])) --name;
        shown += text.substr(name, stop - name);
        at = end;
    }
    if (shown.size() > limit) {
        std::size_t cut = limit;
        while (cut > 0 && (static_cast<unsigned char>(shown[cut]) & 0xC0U) == 0x80U) --cut; // never inside a UTF-8 sequence
        shown.resize(cut);
        shown += "...";
    }
    return shown;
}

// The text of a failed campaign for the notice after the return to the menu (#12200). That notice shows one line of the
// error, so the cause joins the fixed message on it. The text is the box's, without a path of the player's machine; it
// is shortened first, because the end of a line also ends an unquoted path.
[[nodiscard]] inline std::string campaign_loading_notice_text(const std::string_view text,
    const std::span<const std::string> folders) {
    auto shown = campaign_loading_box_text(text, folders);
    if (const auto cause = shown.find(campaign_loading_cause); cause != std::string::npos) shown[cause] = ' ';
    return shown;
}
} // namespace eawr::platform
