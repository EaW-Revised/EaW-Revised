#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace eawr::net {
namespace redact_detail {
inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool hex(char c) { return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
inline bool word(char c) { return digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
// Both return the end of the address that starts at `at`, or `at` when there is none.
inline std::size_t ipv4_end(std::string_view text, std::size_t at) {
    std::size_t j = at, groups = 0;
    while (groups < 4) {
        const auto begin = j;
        while (j < text.size() && digit(text[j]) && j - begin < 3) ++j;
        if (j == begin) break;
        if (++groups < 4) { if (j < text.size() && text[j] == '.') ++j; else break; }
    }
    if (groups != 4) return at;
    if (j < text.size() && text[j] == ':') {
        auto k = j + 1;
        while (k < text.size() && digit(text[k])) ++k;
        if (k > j + 1) j = k;
    }
    return j;
}
// True when text[begin, end) can be a port and nothing follows that would make it a group in the middle of something else.
inline bool port_at(std::string_view text, std::size_t begin, std::size_t end) {
    unsigned value = 0;
    if (end == begin || end - begin > 5) return false;
    for (auto k = begin; k < end; ++k) {
        if (!digit(text[k])) return false;
        value = value * 10 + static_cast<unsigned>(text[k] - '0');
    }
    return value <= 65535 && !(end + 1 < text.size() && text[end] == ':' && (hex(text[end + 1]) || text[end + 1] == ':'));
}
// Eight groups, or fewer around one "::": a clock time (12:34:56) and a lone "::" are not addresses. A port behind a bare address
// goes with it: a short one looks like one more group, one of five digits or behind a full address can only be a port. An IPv4 tail
// and a %zone belong to the address.
inline std::size_t ipv6_end(std::string_view text, std::size_t at) {
    std::size_t j = at, groups = 0;
    bool colon = false; // one ':' stands before this group
    bool gap = text.substr(j, 2) == "::";
    if (gap) j += 2;
    for (;;) {
        if (gap || groups > 0) if (const auto tail = ipv4_end(text, j); tail != j) { groups += 2; j = tail; break; }
        const auto begin = j;
        while (j < text.size() && hex(text[j])) ++j;
        if (j == begin) break;
        const bool full = groups == (gap ? 7U : 8U);
        if (colon && (full || (gap && groups < 7 && j - begin == 5)) && port_at(text, begin, j)) break;
        if (j - begin > 4) return at;
        ++groups;
        colon = false;
        if (text.substr(j, 2) == "::") {
            if (gap) return at;
            gap = true; j += 2;
        } else if (j + 1 < text.size() && text[j] == ':' && hex(text[j + 1])) { ++j; colon = true; }
        else break;
    }
    if (groups == 0 || (gap ? groups > 7 : groups != 8) || (j < text.size() && word(text[j]))) return at;
    if (j + 1 < text.size() && text[j] == '%' && word(text[j + 1]))
        for (++j; j < text.size() && (word(text[j]) || text[j] == '-'); ++j) {}
    return j;
}
} // namespace redact_detail
// Text for the diagnostic log (#4021): dotted IPv4 (with an optional port) and IPv6, bracketed (with an optional port) or bare,
// become "<addr>", and control characters become '?', so a line carries no address and no attacker-chosen escape.
inline std::string redact_log_text(std::string_view text) {
    using namespace redact_detail;
    std::string result;
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == '[') {
            const auto close = text.find(']', i);
            if (close != std::string_view::npos && close - i <= 48) {
                i = close + 1;
                if (i < text.size() && text[i] == ':') for (++i; i < text.size() && digit(text[i]); ++i) {}
                result += "<addr>"; continue;
            }
        }
        if ((hex(text[i]) || text[i] == ':') && (i == 0 || !word(text[i - 1])))
            if (const auto end = ipv6_end(text, i); end != i) { result += "<addr>"; i = end; continue; }
        if (digit(text[i]) && (i == 0 || !digit(text[i - 1])))
            if (const auto end = ipv4_end(text, i); end != i) { result += "<addr>"; i = end; continue; }
        const auto c = static_cast<unsigned char>(text[i++]);
        result += c < 0x20 ? '?' : static_cast<char>(c);
    }
    return result;
}
} // namespace eawr::net
