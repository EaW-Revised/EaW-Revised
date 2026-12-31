#include "patch_merge.hpp"

#include "eawr/vfs/patches.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace eawr::vfs::patch {
namespace {

// Why a feature does not fit. Never leaves apply().
struct Misfit : std::runtime_error {
    using std::runtime_error::runtime_error;
};

constexpr std::size_t none = std::numeric_limits<std::size_t>::max();

// A few bytes of patch can double a text again and again, so all that a merge builds has an end (SMP-19). The largest files
// of the known mods stay far below these.
constexpr std::size_t most_text = 64U * 1024U * 1024U;          // one merged file
constexpr std::size_t most_feature_text = 256U * 1024U * 1024U; // all merged files of one patch file
constexpr std::size_t most_pieces = 1'000'000;                  // XML elements, matches of a text, words of a script
constexpr std::size_t most_compared = 256U * 1024U * 1024U;     // characters read to find one text
constexpr std::size_t most_notes = 1000;                        // of one patch file; past it they are left out, the feature stays

void one_more(const std::size_t pieces, const std::string_view what) {
    if (pieces >= most_pieces) throw Misfit("more than " + std::to_string(most_pieces) + " " + std::string(what));
}
void need_room(const std::size_t used, const std::size_t more) {
    if (used > most_text || more > most_text - used)
        throw Misfit("the merged file would be larger than " + std::to_string(most_text / (1024U * 1024U)) + " MB");
}
void extend(std::string& out, const std::string_view more) {
    need_room(out.size(), more.size());
    out += more;
}

bool space(const char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }
char lower(const char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
std::string lowered(const std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), lower);
    return out;
}
std::string_view trim(std::string_view text) noexcept {
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return text;
}
std::vector<std::string_view> words(const std::string_view text) {
    std::vector<std::string_view> out;
    for (std::size_t at = 0; at < text.size();) {
        while (at < text.size() && space(text[at])) ++at;
        const std::size_t begin = at;
        while (at < text.size() && !space(text[at])) ++at;
        if (at > begin) out.push_back(text.substr(begin, at - begin));
    }
    return out;
}
// Runs of white space count as one blank, and none at the ends.
std::string plain(const std::string_view text) {
    std::string out;
    for (const auto word : words(text)) {
        if (!out.empty()) out += ' ';
        out += word;
    }
    return out;
}
// How values are compared: white space and ASCII case do not count.
std::string key(const std::string_view text) { return lowered(plain(text)); }
std::string without_space(const std::string_view text) {
    std::string out;
    for (const char c : text) if (!space(c)) out += lower(c);
    return out;
}
std::string shortened(const std::string_view text) {
    std::string out = plain(text);
    if (out.size() > 70) { out.resize(67); out += "..."; }
    return out;
}
std::size_t line_of(const std::string_view text, const std::size_t at) {
    return 1 + static_cast<std::size_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(std::min(at, text.size())), '\n'));
}
bool ascii(const std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](const char c) { return static_cast<unsigned char>(c) < 0x80; });
}
bool surrogate(const std::uint32_t code) { return code >= 0xd800 && code < 0xe000; }
bool utf8(const std::string_view text) {
    for (std::size_t at = 0; at < text.size();) {
        const auto lead = static_cast<unsigned char>(text[at]);
        const std::size_t length = lead < 0x80 ? 1 : (lead >= 0xc2 && lead < 0xe0) ? 2 : (lead >= 0xe0 && lead < 0xf0) ? 3
            : (lead >= 0xf0 && lead < 0xf5) ? 4 : 0;
        if (length == 0 || length > text.size() - at) return false;
        // The second byte tells the long forms of small numbers, the surrogates and what lies past U+10FFFF.
        const auto second = length > 1 ? static_cast<unsigned char>(text[at + 1]) : 0U;
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) || (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
            return false;
        for (std::size_t next = 1; next < length; ++next)
            if ((static_cast<unsigned char>(text[at + next]) & 0xc0U) != 0x80U) return false;
        at += length;
    }
    return true;
}

// ---- XML, by position, so that every byte a change does not name stays as its author wrote it

struct Attribute {
    std::string name; // lower case
    std::size_t begin{}, end{}; // the value between its quotes, as written
};
struct Element {
    std::string tag;
    std::vector<Attribute> attributes;
    std::vector<std::size_t> children;
    std::size_t parent{none};
    std::size_t begin{}, end{};             // from `<` to past the last `>`
    std::size_t inner_begin{}, inner_end{}; // what stands between the tags
    bool closed_in_place{};                 // <tag/>
};
struct Document {
    std::string_view text;
    std::vector<Element> elements; // the first is the root
    [[nodiscard]] std::string_view raw(const Element& e) const { return text.substr(e.begin, e.end - e.begin); }
};

void append_utf8(std::string& out, const std::uint32_t code) {
    if (code < 0x80) out += static_cast<char>(code);
    else if (code < 0x800) { out += static_cast<char>(0xc0U | (code >> 6U)); out += static_cast<char>(0x80U | (code & 0x3fU)); }
    else if (code < 0x10000) {
        out += static_cast<char>(0xe0U | (code >> 12U)); out += static_cast<char>(0x80U | ((code >> 6U) & 0x3fU));
        out += static_cast<char>(0x80U | (code & 0x3fU));
    } else {
        out += static_cast<char>(0xf0U | (code >> 18U)); out += static_cast<char>(0x80U | ((code >> 12U) & 0x3fU));
        out += static_cast<char>(0x80U | ((code >> 6U) & 0x3fU)); out += static_cast<char>(0x80U | (code & 0x3fU));
    }
}

// A reference that stands for no character stays as written; in a patch, check_references() refuses the surrogates.
std::string decoded(const std::string_view text) {
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = text[at] == '&' ? text.find(';', at) : std::string_view::npos;
        if (end != std::string_view::npos && end - at <= 10) {
            const auto name = text.substr(at + 1, end - at - 1);
            const std::size_t size = out.size();
            if (name == "lt") out += '<';
            else if (name == "gt") out += '>';
            else if (name == "amp") out += '&';
            else if (name == "quot") out += '"';
            else if (name == "apos") out += '\'';
            else if (name.size() > 1 && name[0] == '#') {
                const bool hex = name[1] == 'x' || name[1] == 'X';
                const auto digits = name.substr(hex ? 2 : 1);
                std::uint32_t code = 0;
                const auto read = std::from_chars(digits.data(), digits.data() + digits.size(), code, hex ? 16 : 10);
                if (read.ec == std::errc{} && read.ptr == digits.data() + digits.size() && code != 0 && code < 0x110000 && !surrogate(code))
                    append_utf8(out, code);
            }
            if (out.size() != size) { at = end + 1; continue; }
        }
        out += text[at++];
    }
    return out;
}

std::string escaped(const std::string_view text, const bool attribute = false) {
    std::string out;
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"' && attribute) out += "&quot;";
        else if (c == '\'' && attribute) out += "&apos;";
        else out += c;
    }
    return out;
}

// Skips what is no element at `at`; returns the position after it, or `at` when an element tag starts there.
std::size_t past_markup(const std::string_view text, const std::size_t at) {
    for (const auto& [open, close] : {std::pair{std::string_view("<!--"), std::string_view("-->")},
             std::pair{std::string_view("<![CDATA["), std::string_view("]]>")}, std::pair{std::string_view("<?"), std::string_view(">")}}) { // some mods' headers lack the last ?
        if (!text.substr(at).starts_with(open)) continue;
        const auto end = text.find(close, at + open.size());
        if (end == std::string_view::npos) throw Misfit("line " + std::to_string(line_of(text, at)) + ": " + std::string(open) + " is not closed");
        return end + close.size();
    }
    return at;
}

Document read_xml(const std::string_view text) {
    Document document{text, {}};
    std::vector<std::size_t> open;
    const auto bad = [&](const std::size_t at, const std::string& what) {
        return Misfit("line " + std::to_string(line_of(text, at)) + ": " + what);
    };
    for (std::size_t at = text.find('<'); at != std::string_view::npos; at = text.find('<', at)) {
        if (const auto past = past_markup(text, at); past != at) { at = past; continue; }
        if (text.substr(at).starts_with("<!")) throw bad(at, "a document type is not supported");
        if (text.substr(at).starts_with("</")) {
            const auto end = text.find('>', at);
            if (end == std::string_view::npos) throw bad(at, "a tag is not closed");
            const auto name = trim(text.substr(at + 2, end - at - 2));
            if (open.empty() || lowered(document.elements[open.back()].tag) != lowered(name))
                throw bad(at, "</" + std::string(name) + "> closes nothing");
            auto& element = document.elements[open.back()];
            element.inner_end = at;
            element.end = at = end + 1;
            open.pop_back();
            continue;
        }
        Element element;
        element.begin = at++;
        const auto name_end = [&](const std::size_t from) {
            std::size_t end = from;
            while (end < text.size() && !space(text[end]) && text[end] != '/' && text[end] != '>' && text[end] != '=' && text[end] != '<') ++end;
            return end;
        };
        const auto tag_end = name_end(at);
        if (tag_end == at) throw bad(element.begin, "a stray '<'");
        element.tag = std::string(text.substr(at, tag_end - at));
        for (at = tag_end;;) {
            while (at < text.size() && space(text[at])) ++at;
            if (at >= text.size()) throw bad(element.begin, "<" + element.tag + "> is not closed");
            if (text[at] == '>') { ++at; break; }
            if (text[at] == '/' && at + 1 < text.size() && text[at + 1] == '>') { at += 2; element.closed_in_place = true; break; }
            const auto end = name_end(at);
            Attribute attribute{lowered(text.substr(at, end - at)), 0, 0};
            std::size_t equals = end;
            while (equals < text.size() && space(text[equals])) ++equals;
            if (end == at || equals >= text.size() || text[equals] != '=') throw bad(at, "<" + element.tag + "> has an unreadable attribute");
            ++equals;
            while (equals < text.size() && space(text[equals])) ++equals;
            if (equals >= text.size() || (text[equals] != '"' && text[equals] != '\'')) throw bad(at, "<" + element.tag + "> has an attribute without quotes");
            attribute.begin = equals + 1;
            attribute.end = text.find(text[equals], equals + 1);
            if (attribute.end == std::string_view::npos) throw bad(at, "<" + element.tag + "> has an attribute that is not closed");
            at = attribute.end + 1;
            element.attributes.push_back(std::move(attribute));
        }
        element.inner_begin = element.inner_end = element.end = at;
        const std::size_t index = document.elements.size();
        one_more(index, "elements");
        if (open.empty()) {
            if (index != 0) throw bad(element.begin, "a second root element");
        } else {
            element.parent = open.back();
            document.elements[open.back()].children.push_back(index);
        }
        if (!element.closed_in_place) open.push_back(index);
        document.elements.push_back(std::move(element));
    }
    if (!open.empty()) {
        const auto& element = document.elements[open.back()];
        throw bad(element.begin, "<" + element.tag + "> is not closed");
    }
    if (document.elements.empty()) throw Misfit("no XML element");
    return document;
}

// Refuses references to surrogate numbers in the values and the text of a patch, also where they would be copied as written.
// Comments and CDATA hold no references.
void check_references(const Document& document) {
    const auto text = document.text;
    const auto check = [&](const std::size_t begin, const std::size_t end) {
        const auto part = text.substr(0, end); // a search past the end would read the rest of the file for every element
        for (std::size_t at = part.find("&#", begin); at != std::string_view::npos; at = part.find("&#", at + 2)) {
            const bool hex = at + 2 < end && (text[at + 2] == 'x' || text[at + 2] == 'X');
            const char* const last = text.data() + end;
            std::uint32_t code = 0;
            const auto read = std::from_chars(text.data() + at + (hex ? 3 : 2), last, code, hex ? 16 : 10);
            if (read.ec != std::errc{} || read.ptr == last || *read.ptr != ';' || !surrogate(code)) continue;
            const auto written = text.substr(at, static_cast<std::size_t>(read.ptr - text.data()) + 1 - at);
            throw Misfit("line " + std::to_string(line_of(text, at)) + ": " + shortened(written) + " is a surrogate number, which stands for no character");
        }
    };
    std::size_t next = 0; // the elements stand in the order of their tags
    for (std::size_t at = 0; at < text.size();) {
        const auto tag = std::min(text.find('<', at), text.size());
        check(at, tag);
        if (tag == text.size()) break;
        if (const auto past = past_markup(text, tag); past != tag) at = past;
        else if (text.substr(tag).starts_with("</")) at = text.find('>', tag) + 1; // read_xml() found it
        else {
            const auto& element = document.elements[next++];
            for (const auto& attribute : element.attributes) check(attribute.begin, attribute.end);
            at = element.inner_begin;
        }
    }
}

bool readable_xml(const std::string_view text) {
    try { static_cast<void>(read_xml(text)); return true; } catch (const Misfit&) { return false; }
}

// The character data of an element, without comments and child tags.
std::string text_of(const Document& document, const Element& element) {
    const auto inner = document.text.substr(element.inner_begin, element.inner_end - element.inner_begin);
    std::string out;
    for (std::size_t at = 0; at < inner.size();) {
        if (inner[at] != '<') {
            const auto end = std::min(inner.find('<', at), inner.size());
            out += decoded(inner.substr(at, end - at));
            at = end;
        } else if (const auto past = past_markup(inner, at); past != at) {
            constexpr std::string_view cdata = "<![CDATA[";
            if (inner.substr(at).starts_with(cdata)) out += inner.substr(at + cdata.size(), past - at - cdata.size() - 3);
            at = past;
        } else {
            at = std::min(inner.find('>', at), inner.size() - 1) + 1;
        }
    }
    return out;
}

std::optional<std::string> attribute_of(const Document& document, const Element& element, const std::string_view name) {
    for (const auto& attribute : element.attributes)
        if (attribute.name == name) return decoded(document.text.substr(attribute.begin, attribute.end - attribute.begin));
    return std::nullopt;
}

// ---- addresses: /Root/Tag[@Name='x'][Child='y'][.='z']/@Attribute

struct Test {
    enum class Kind { attribute, child, self } kind{};
    std::string name;  // lower case
    std::string value; // as key()
};
struct Step {
    std::string tag;
    std::vector<Test> tests;
};
struct Address {
    std::string text;
    std::vector<Step> steps;
    std::string attribute; // lower case; empty: the element itself
};

Address read_address(const std::string& text) {
    Address address{text, {}, {}};
    const auto bad = [&] { return Misfit("cannot read the address " + text); };
    std::size_t at = 0;
    const auto blank = [&] { while (at < text.size() && space(text[at])) ++at; };
    while (at < text.size()) {
        if (text[at] != '/' || !address.attribute.empty()) throw bad();
        ++at;
        const auto begin = at;
        while (at < text.size() && text[at] != '/' && text[at] != '[') ++at;
        const auto name = trim(std::string_view(text).substr(begin, at - begin));
        if (name.empty() || name == "." || name == ".." || name.find_first_of("*()|:") != std::string_view::npos) throw bad();
        if (name.front() == '@') {
            if (name.size() == 1 || at < text.size() || address.steps.empty()) throw bad();
            address.attribute = lowered(name.substr(1));
            break;
        }
        Step step{lowered(name), {}};
        while (at < text.size() && text[at] == '[') {
            ++at;
            blank();
            const auto left = at;
            while (at < text.size() && text[at] != '=' && text[at] != ']') ++at;
            auto subject = trim(std::string_view(text).substr(left, at - left));
            if (at >= text.size() || text[at] != '=' || subject.empty()) throw bad();
            ++at;
            blank();
            if (at >= text.size() || (text[at] != '\'' && text[at] != '"')) throw bad();
            const auto end = text.find(text[at], at + 1);
            if (end == std::string::npos) throw bad();
            Test test{subject == "." ? Test::Kind::self : subject.front() == '@' ? Test::Kind::attribute : Test::Kind::child, {},
                key(std::string_view(text).substr(at + 1, end - at - 1))};
            if (test.kind == Test::Kind::attribute) subject.remove_prefix(1);
            if (test.kind != Test::Kind::self) test.name = lowered(subject);
            at = end + 1;
            blank();
            if (at >= text.size() || text[at] != ']') throw bad();
            ++at;
            step.tests.push_back(std::move(test));
        }
        address.steps.push_back(std::move(step));
    }
    if (address.steps.empty()) throw bad();
    return address;
}

bool holds(const Document& document, const Element& element, const Test& test) {
    if (test.kind == Test::Kind::self) return key(text_of(document, element)) == test.value;
    if (test.kind == Test::Kind::attribute) {
        const auto value = attribute_of(document, element, test.name);
        return value && key(*value) == test.value;
    }
    return std::any_of(element.children.begin(), element.children.end(), [&](const std::size_t child) {
        const auto& candidate = document.elements[child];
        return lowered(candidate.tag) == test.name && key(text_of(document, candidate)) == test.value;
    });
}

std::vector<std::size_t> find(const Document& document, const std::vector<Step>& steps, const std::size_t depth = none) {
    std::vector<std::size_t> found;
    for (std::size_t level = 0; level < std::min(depth, steps.size()); ++level) {
        std::vector<std::size_t> pool;
        if (level == 0) pool.push_back(0);
        for (const auto index : found) {
            const auto& children = document.elements[index].children;
            pool.insert(pool.end(), children.begin(), children.end());
        }
        found.clear();
        for (const auto index : pool) {
            const auto& element = document.elements[index];
            if (lowered(element.tag) == steps[level].tag && std::all_of(steps[level].tests.begin(), steps[level].tests.end(),
                    [&](const Test& test) { return holds(document, element, test); })) found.push_back(index);
        }
    }
    return found;
}

// ---- one change of a patch file

struct Change {
    const Document& document; // the patch file
    const Element& element;
    [[nodiscard]] std::optional<std::string> get(const std::string_view name) const { return attribute_of(document, element, name); }
    [[nodiscard]] std::string need(const std::string_view name) const {
        auto value = get(name);
        if (!value) throw Misfit(std::string(name) + "=\"...\" is missing");
        return *value;
    }
    [[nodiscard]] bool yes(const std::string_view name) const {
        const auto value = get(name);
        if (value && key(*value) != "yes" && key(*value) != "no") throw Misfit(std::string(name) + " must be yes or no");
        return value && key(*value) == "yes";
    }
    void only(const std::initializer_list<std::string_view> allowed) const {
        for (const auto& attribute : element.attributes)
            if (std::find(allowed.begin(), allowed.end(), attribute.name) == allowed.end())
                throw Misfit("unknown setting \"" + attribute.name + "\" (a typing error, or a newer version of the patch format)");
    }
    void count(const std::size_t found, const std::string& what) const {
        const auto wanted = key(get("matches").value_or("1"));
        if (wanted == "all") {
            if (found == 0) throw Misfit(what + ": expected at least 1, found 0");
            return;
        }
        std::size_t number = 0;
        const auto read = std::from_chars(wanted.data(), wanted.data() + wanted.size(), number);
        if (read.ec != std::errc{} || read.ptr != wanted.data() + wanted.size() || number == 0) throw Misfit("matches must be a number or all");
        if (found != number) throw Misfit(what + ": expected " + wanted + ", found " + std::to_string(found));
    }
};

struct Splice {
    std::size_t begin{}, end{};
    std::string text;
    // Who wrote what in `text`, by position in it; not set: this change wrote all of it.
    std::optional<std::vector<Mark>> writers{};
    bool value{}; // the value of an element or attribute: it has a writer also when it is empty
};
struct Splices {
    std::vector<Splice> list;
    std::size_t size{}; // of the new text in all of them
    void add(Splice splice) {
        need_room(size, splice.text.size());
        size += splice.text.size();
        list.push_back(std::move(splice));
    }
};

std::string spliced(const std::string_view text, Splices& changes) { // sorts them
    auto& splices = changes.list;
    std::sort(splices.begin(), splices.end(), [](const Splice& a, const Splice& b) { return a.begin < b.begin; });
    std::string out;
    std::size_t at = 0;
    for (const auto& splice : splices) {
        if (splice.begin < at) throw Misfit("two matches overlap");
        extend(out, text.substr(at, splice.begin - at));
        extend(out, splice.text);
        at = splice.end;
    }
    extend(out, text.substr(at));
    return out;
}

// Where the marks of a text are after `splices` (sorted, without overlap), with those of the new text. One pass over both.
std::vector<Mark> moved(const std::vector<Mark>& marks, const std::vector<Splice>& splices) {
    std::vector<Mark> out;
    out.reserve(marks.size() + splices.size());
    std::size_t next = 0, cut = 0, shift = 0; // `shift` may wrap around below 0 and back
    const auto keep = [&](const Mark& mark, const std::size_t until) {
        const auto begin = std::max(mark.begin, cut), end = std::min(mark.end, until);
        if (begin < end || (mark.begin == mark.end && begin == end)) out.push_back({begin + shift, end + shift, mark.writer});
    };
    for (const auto& splice : splices) {
        for (; next < marks.size() && (marks[next].end < splice.begin
                 || (marks[next].end == splice.begin && marks[next].begin < marks[next].end)); ++next) keep(marks[next], splice.begin);
        if (next < marks.size() && marks[next].begin < splice.begin) keep(marks[next], splice.begin);
        const auto at = splice.begin + shift;
        if (splice.writers) for (const auto& mark : *splice.writers) out.push_back({at + mark.begin, at + mark.end, mark.writer});
        else if (!splice.text.empty() || splice.value) out.push_back({at, at + splice.text.size(), this_feature});
        cut = splice.end;
        while (next < marks.size() && marks[next].end <= splice.end) ++next;
        shift += splice.text.size() - (splice.end - splice.begin);
    }
    for (; next < marks.size(); ++next) keep(marks[next], none);
    return out;
}

std::string_view newline_of(const std::string_view text) {
    const auto at = text.find('\n');
    return at != std::string_view::npos && at > 0 && text[at - 1] == '\r' ? "\r\n" : "\n";
}
// Text from a patch file with the target's own line ends.
std::string with_newlines(const std::string_view text, const std::string_view newline) {
    std::string out;
    for (const char c : text) {
        if (c == '\r') continue;
        if (c == '\n') out += newline;
        else out += c;
    }
    return out;
}
// The white space before `at` on its line; nullopt when something else stands there.
std::optional<std::string_view> indent_at(const std::string_view text, const std::size_t at) {
    std::size_t begin = at;
    while (begin > 0 && text[begin - 1] != '\n') --begin;
    const auto lead = text.substr(begin, at - begin);
    if (!std::all_of(lead.begin(), lead.end(), space)) return std::nullopt;
    return lead;
}
// Widens a range to whole lines when nothing else stands on them.
Splice removal(const std::string_view text, const std::size_t begin, const std::size_t end) {
    const auto lead = indent_at(text, begin);
    const auto line_end = text.find('\n', end);
    const auto tail = text.substr(end, line_end == std::string_view::npos ? std::string_view::npos : line_end - end);
    if (!lead || !std::all_of(tail.begin(), tail.end(), space)) return {begin, end, {}};
    return {begin - lead->size(), line_end == std::string_view::npos ? text.size() : line_end + 1, {}};
}

struct Context {
    Sources& sources;
    std::string path;
    std::vector<std::string>& notes;
    std::string inserted; // everything this change put in, for the encoding check
    std::vector<PatchEdit>& edits;
    std::vector<Mark>& marks; // who wrote what in the text as it is now
    bool identical_append{};
    void note(const std::string& text) {
        if (notes.size() < most_notes) notes.push_back(path.substr(5) + ": " + text);
        else if (notes.size() == most_notes) notes.push_back("more than " + std::to_string(most_notes) + " notes, the others are left out");
    }
    // One note for all places where a <set> found its value.
    void note_set(const std::string_view address, const std::size_t places) {
        note("already there: " + shortened(address) + (places > 1 ? " (" + std::to_string(places) + " places)" : std::string{}));
    }
    void edit(const Change& change, std::string place, const std::string_view before, const std::string_view after, std::vector<PatchTake> replaces) {
        edits.push_back({path, lowered(change.element.tag), std::move(place), shortened(before), shortened(after), std::move(replaces)});
    }
    // The text with the changes in it; from then on the marks are those of the new text.
    [[nodiscard]] std::string put(const std::string_view text, Splices splices) {
        auto out = spliced(text, splices);
        marks = moved(marks, splices.list);
        return out;
    }
    // The first mark that reaches past `begin`, or stands there without a length.
    [[nodiscard]] std::vector<Mark>::const_iterator marks_from(const std::size_t begin) const {
        return std::partition_point(marks.begin(), marks.end(), [&](const Mark& mark) {
            return mark.end < begin || (mark.end == begin && mark.begin < mark.end);
        });
    }
    // The earlier features that wrote something from `begin` to `end`, the latest first. `value`: the range is one whole value, so
    // nobody is named when a part of it has no certain writer; else it is an element, and what stands beside it is not in it.
    [[nodiscard]] std::vector<std::size_t> writers(const std::size_t begin, const std::size_t end, const bool value) const {
        std::vector<std::size_t> out;
        for (auto mark = marks_from(begin); mark != marks.end() && mark->begin <= end; ++mark) {
            const bool inside = mark->begin < mark->end ? (begin < end ? mark->begin < end : mark->begin < begin)
                                                        : value || (mark->begin > begin && mark->begin < end);
            if (!inside || mark->writer == this_feature) continue;
            if (mark->writer != unknown_writer) out.push_back(mark->writer);
            else if (value) return {};
        }
        std::sort(out.begin(), out.end(), std::greater<>());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
};

// Whose values one change replaces, each feature once, with the first value of it that was found.
struct Taken {
    std::vector<std::size_t> writers;
    std::vector<PatchTake> list;
    // True for the first one: that value stands for the change.
    bool add(const Context& context, const std::vector<std::size_t>& more, const std::string_view before) {
        const bool first = list.empty();
        for (const auto writer : more) {
            if (std::find(writers.begin(), writers.end(), writer) != writers.end()) continue;
            writers.push_back(writer);
            list.push_back({context.sources.feature(writer), shortened(before)});
        }
        return first && !list.empty();
    }
};

// The literal elements inside <add> and <replace>.
std::vector<std::string> payload(const Change& change) {
    std::vector<std::string> out;
    for (const auto child : change.element.children) out.emplace_back(change.document.raw(change.document.elements[child]));
    if (out.empty()) throw Misfit("no element inside <" + change.element.tag + ">");
    return out;
}

std::string together(const std::vector<std::string>& children) {
    std::string out;
    for (const auto& child : children) if (out.size() < 200) out += (out.empty() ? "" : " ") + child;
    return out;
}

// New children at the end (or the start) of an element.
Splice into(const std::string_view text, const Element& parent, const std::vector<std::string>& children, const bool at_start) {
    const std::string newline(newline_of(text));
    const std::string indent(indent_at(text, parent.begin).value_or(std::string_view{}));
    std::string block;
    for (const auto& child : children) extend(block, indent + "\t" + with_newlines(child, newline) + newline);
    if (parent.closed_in_place)
        return {parent.end - 2, parent.end, ">" + newline + block + indent + "</" + parent.tag + ">"};
    if (at_start) return {parent.inner_begin, parent.inner_begin, newline + block.substr(0, block.size() - newline.size())};
    if (const auto lead = indent_at(text, parent.inner_end); lead && parent.inner_end - lead->size() > parent.inner_begin) {
        const auto at = parent.inner_end - lead->size();
        return {at, at, block};
    }
    return {parent.inner_end, parent.inner_end, newline + block + indent};
}

std::string set_value(const std::string& text, const Change& change, Context& context) {
    change.only({"sel", "value", "old", "create", "matches"});
    auto address = read_address(change.need("sel"));
    const auto value = change.need("value");
    const auto old = change.get("old");
    const auto document = read_xml(text);
    const auto name = "'" + address.text + "'";
    auto found = find(document, address.steps);
    const auto value_of = [&](const Document& in, const std::size_t index) {
        return address.attribute.empty() ? std::optional(text_of(in, in.elements[index])) : attribute_of(in, in.elements[index], address.attribute);
    };
    if (found.empty()) {
        // The row may already hold the wanted value: /List/Row[.='old'] no longer finds it then.
        auto wanted = address.steps;
        bool by_value = false;
        for (auto& test : wanted.back().tests) if (test.kind == Test::Kind::self) { test.value = key(value); by_value = true; }
        if (by_value && address.attribute.empty()) {
            if (const auto done = find(document, wanted); !done.empty()) {
                change.count(done.size(), name);
                context.note_set(address.text, done.size());
                return text;
            }
        }
        if (change.yes("create") && address.attribute.empty()) {
            if (address.steps.size() < 2 || !address.steps.back().tests.empty()) throw Misfit("create needs a plain tag below the root: " + address.text);
            const auto parents = find(document, address.steps, address.steps.size() - 1);
            change.count(parents.size(), "the parent of " + name);
            const auto raw_name = trim(std::string_view(address.text).substr(address.text.rfind('/') + 1));
            const std::string element = "<" + std::string(raw_name) + ">" + escaped(value) + "</" + std::string(raw_name) + ">";
            Splices splices;
            for (const auto parent : parents) splices.add(into(text, document.elements[parent], {element}, false));
            context.inserted += element;
            context.edit(change, address.text, {}, value, {});
            return context.put(text, std::move(splices));
        }
    }
    change.count(found.size(), name);
    // What the mods themselves say, below the changes of weaker submods.
    std::optional<std::vector<std::optional<std::string>>> shipped; // nullopt: nothing changed this file before
    const auto original = context.sources.original(context.path);
    const bool as_shipped = original && *original == text;
    if (original && !as_shipped && readable_xml(*original)) {
        const auto before = read_xml(*original);
        shipped.emplace();
        for (const auto row : find(before, address.steps)) shipped->push_back(value_of(before, row));
    }
    Splices splices;
    std::string before, replaced; // `replaced`: the first value of an earlier patch
    std::size_t same = 0, replaces = 0; // places with the value already there, and with one of an earlier patch
    Taken taken;
    for (std::size_t row = 0; row < found.size(); ++row) {
        const auto index = found[row];
        const auto& element = document.elements[index];
        if (address.attribute.empty() && !element.children.empty()) throw Misfit(name + " holds other elements, not one value");
        const auto now = value_of(document, index);
        if (!now) throw Misfit(name + ": the attribute is missing");
        if (key(*now) == key(value)) { ++same; continue; }
        const bool same_rows = shipped && shipped->size() == found.size() && (*shipped)[row];
        const bool changed_before = shipped && (shipped->empty() || (same_rows && key(*(*shipped)[row]) != key(*now)));
        if (old && key(*now) != key(*old) && !(changed_before && same_rows && key(*(*shipped)[row]) == key(*old)))
            throw Misfit(name + ": expected the value '" + shortened(*old) + "', found '"
                + (changed_before && same_rows ? shortened(*(*shipped)[row]) + "' in the mod and '" + shortened(*now) + "' from an earlier patch"
                                               : shortened(*now) + "'"));
        if (splices.list.empty()) before = *now;
        // A value that is the mod's own again is nobody's.
        if (!as_shipped && !(same_rows && key(*(*shipped)[row]) == key(*now))) {
            auto begin = element.inner_begin, end = element.inner_end;
            if (!address.attribute.empty()) {
                const auto attribute = std::find_if(element.attributes.begin(), element.attributes.end(),
                    [&](const Attribute& one) { return one.name == address.attribute; }); // there is one: it has a value
                begin = attribute->begin;
                end = attribute->end;
            }
            if (taken.add(context, context.writers(begin, end, true), *now)) before = *now;
        }
        if (changed_before && ++replaces == 1) replaced = shortened(*now);
        if (!address.attribute.empty()) {
            for (const auto& attribute : element.attributes)
                if (attribute.name == address.attribute) splices.add({attribute.begin, attribute.end, escaped(value, true), {}, true});
        } else if (element.closed_in_place) {
            splices.add({element.end - 2, element.end, ">" + escaped(value) + "</" + element.tag + ">"});
        } else {
            splices.add({element.inner_begin, element.inner_end, escaped(value), {}, true});
        }
        context.inserted += value;
    }
    if (same > 0) context.note_set(address.text, same);
    if (replaces > 0)
        context.note(shortened(address.text) + ": replaces '" + replaced + "'" + (replaces > 1 ? " and " + std::to_string(replaces - 1) + " more" : std::string{})
            + ", set by an earlier patch");
    if (!splices.list.empty()) context.edit(change, address.text, before, value, std::move(taken.list));
    return context.put(text, std::move(splices));
}

std::vector<std::size_t> elements_for(const Document& document, const Change& change) {
    const auto address = read_address(change.need("sel"));
    if (!address.attribute.empty()) throw Misfit("<" + change.element.tag + "> takes an element, not an attribute: " + address.text);
    auto found = find(document, address.steps);
    change.count(found.size(), "'" + address.text + "'");
    return found;
}

std::string add_elements(const std::string& text, const Change& change, Context& context) {
    change.only({"sel", "pos", "repeat", "matches"});
    const auto document = read_xml(text);
    const auto position = key(change.get("pos").value_or("append"));
    const bool inside = position == "append" || position == "prepend";
    if (!inside && position != "before" && position != "after") throw Misfit("pos must be append, prepend, before or after");
    const auto children = payload(change);
    const std::string newline(newline_of(text));
    Splices splices;
    for (const auto index : elements_for(document, change)) {
        const auto& element = document.elements[index];
        if (!inside && element.parent == none) throw Misfit("nothing can stand beside the root element");
        const auto& parent = inside ? element : document.elements[element.parent];
        if (!change.yes("repeat")) for (const auto& child : children) {
            const auto fresh = read_xml(child);
            const auto name = attribute_of(fresh, fresh.elements.front(), "name");
            for (const auto sibling : parent.children) {
                const auto& other = document.elements[sibling];
                if (lowered(other.tag) != lowered(fresh.elements.front().tag)) continue;
                const auto other_name = attribute_of(document, other, "name");
                if ((name && other_name && key(*name) == key(*other_name)) || without_space(document.raw(other)) == without_space(child))
                    throw Misfit("'" + shortened(child) + "' is already there");
            }
        }
        if (inside) splices.add(into(text, element, children, position == "prepend"));
        else {
            const std::string indent(indent_at(text, element.begin).value_or(std::string_view{}));
            std::string block;
            for (const auto& child : children)
                extend(block, position == "after" ? newline + indent + with_newlines(child, newline) : with_newlines(child, newline) + newline + indent);
            const auto at = position == "after" ? element.end : element.begin;
            splices.add({at, at, std::move(block)});
        }
    }
    for (const auto& child : children) context.inserted += child;
    context.edit(change, change.need("sel"), {}, together(children), {});
    return context.put(text, std::move(splices));
}

std::string remove_elements(const std::string& text, const Change& change, Context& context) {
    change.only({"sel", "matches"});
    const auto document = read_xml(text);
    Splices splices;
    std::string before;
    Taken taken;
    for (const auto index : elements_for(document, change)) {
        const auto& element = document.elements[index];
        if (element.parent == none) throw Misfit("the root element cannot be removed");
        if (splices.list.empty()) before = document.raw(element);
        if (taken.add(context, context.writers(element.begin, element.end, false), document.raw(element))) before = document.raw(element);
        splices.add(removal(text, element.begin, element.end));
    }
    context.edit(change, change.need("sel"), before, {}, std::move(taken.list));
    return context.put(text, std::move(splices));
}

std::string replace_elements(const std::string& text, const Change& change, Context& context) {
    change.only({"sel", "matches"});
    const auto document = read_xml(text);
    const auto children = payload(change);
    const std::string newline(newline_of(text));
    Splices splices;
    std::string before;
    Taken taken;
    for (const auto index : elements_for(document, change)) {
        const auto& element = document.elements[index];
        if (element.parent == none) throw Misfit("the root element cannot be replaced");
        if (splices.list.empty()) before = document.raw(element);
        if (taken.add(context, context.writers(element.begin, element.end, false), document.raw(element))) before = document.raw(element);
        const std::string indent(indent_at(text, element.begin).value_or(std::string_view{}));
        std::string block;
        for (const auto& child : children) extend(block, (block.empty() ? std::string{} : newline + indent) + with_newlines(child, newline));
        splices.add({element.begin, element.end, std::move(block)});
    }
    for (const auto& child : children) context.inserted += child;
    context.edit(change, change.need("sel"), before, together(children), std::move(taken.list));
    return context.put(text, std::move(splices));
}

// ---- text

// Where the words of `wanted` stand in this order with any white space between them. A place starts after the end of the one
// before, so that all of them can be replaced.
std::vector<std::pair<std::size_t, std::size_t>> occurrences(const std::string_view text, const std::string_view wanted) {
    const auto parts = words(wanted);
    std::vector<std::pair<std::size_t, std::size_t>> out;
    if (parts.empty()) return out;
    std::size_t compared = 0;
    for (std::size_t begin = text.find(parts.front()); begin != std::string_view::npos;) {
        std::size_t at = begin + parts.front().size();
        bool match = true;
        for (std::size_t part = 1; part < parts.size() && match; ++part) {
            const auto gap = at;
            while (at < text.size() && space(text[at])) ++at;
            match = at > gap && text.substr(at).starts_with(parts[part]);
            at += match ? parts[part].size() : 0;
            if ((compared += at - gap + parts[part].size()) > most_compared) throw Misfit("the text to find repeats itself too often in this file");
        }
        if (match) {
            one_more(out.size(), "matches");
            out.emplace_back(begin, at);
        }
        begin = text.find(parts.front(), match ? at : begin + 1);
    }
    return out;
}

// The ends of the places of `wanted`, also of those that overlap, but not more than `most`. Reads the text once, however often
// `wanted` repeats itself: after a character that does not fit it goes on with the longest start that still does.
std::vector<std::size_t> overlapping_ends(const std::string_view text, const std::string_view wanted, const std::size_t most = none) {
    const auto pattern = plain(wanted);
    std::vector<std::size_t> out;
    if (pattern.empty()) return out;
    std::vector<std::size_t> shorter(pattern.size()); // the longest other start of the pattern that also ends at this character
    const auto longer = [&](std::size_t fits, const char next) {
        while (fits > 0 && (fits == pattern.size() || pattern[fits] != next)) fits = shorter[fits - 1];
        return pattern[fits] == next ? fits + 1 : fits;
    };
    for (std::size_t at = 1; at < pattern.size(); ++at) shorter[at] = longer(shorter[at - 1], pattern[at]);
    const auto first = std::string_view(pattern).substr(0, pattern.find(' '));
    for (std::size_t at = 0, fits = 0; at < text.size() && out.size() < most;) {
        if (fits == 0 && (at = text.find(first, at)) == std::string_view::npos) break;
        const bool blank = space(text[at]);
        fits = longer(fits, blank ? ' ' : text[at]);
        ++at;
        while (blank && at < text.size() && space(text[at])) ++at;
        if (fits == pattern.size()) {
            one_more(out.size(), "matches");
            out.push_back(at);
        }
    }
    return out;
}

// The place of `wanted` when it stands exactly once.
std::optional<std::pair<std::size_t, std::size_t>> only_place(const std::string_view text, const std::string_view wanted) {
    const auto ends = overlapping_ends(text, wanted, 2);
    if (ends.size() != 1) return std::nullopt;
    const auto pattern = plain(wanted);
    auto begin = ends.front();
    for (auto left = pattern.size(); left-- > 0;) {
        --begin;
        if (pattern[left] == ' ') while (space(text[begin - 1])) --begin;
    }
    return std::pair{begin, ends.front()};
}

// Words, and every other sign by itself.
std::vector<std::pair<std::size_t, std::size_t>> pieces(const std::string_view text) {
    const auto word = [](const char c) {
        return (lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-' || static_cast<unsigned char>(c) >= 0x80;
    };
    std::vector<std::pair<std::size_t, std::size_t>> out;
    for (std::size_t at = 0; at < text.size();) {
        const auto begin = at;
        if (space(text[at++])) continue;
        if (word(text[begin])) while (at < text.size() && word(text[at])) ++at;
        out.emplace_back(begin, at);
    }
    return out;
}

// An <edit> writes text around the part it changes again. Finds what is new in `fresh`, which takes the place of the text from
// `begin` to `end`, and whose text is gone. Where that cannot be told, the new text gets no certain writer.
Splice rewritten(const std::string_view text, const std::size_t begin, const std::size_t end, const std::string& fresh,
    const std::vector<std::pair<std::size_t, std::size_t>>& now, const Context& context, Taken& taken) {
    constexpr std::size_t most_searched = 200; // pieces of the changed part
    const auto old_text = text.substr(begin, end - begin);
    const auto old = pieces(old_text);
    const auto was = [&](const std::size_t at) { return old_text.substr(old[at].first, old[at].second - old[at].first); };
    const auto is = [&](const std::size_t at) { return std::string_view(fresh).substr(now[at].first, now[at].second - now[at].first); };
    std::size_t front = 0, back = 0;
    while (front < old.size() && front < now.size() && was(front) == is(front)) ++front;
    while (back < old.size() - front && back < now.size() - front && was(old.size() - 1 - back) == is(now.size() - 1 - back)) ++back;
    const auto old_end = old.size() - back, now_end = now.size() - back;
    // Only values differ, one for one: what stands between them stays its writer's.
    const auto plain_value = [](const std::string_view piece, const std::string_view left) {
        return piece.find_first_of("<>/=\"'") == std::string_view::npos && left != "<" && left != "/";
    };
    bool paired = old_end == now_end;
    for (std::size_t at = front; paired && at < old_end; ++at)
        paired = was(at) == is(at) || (plain_value(was(at), at > 0 ? was(at - 1) : "") && plain_value(is(at), at > 0 ? is(at - 1) : ""));

    // The writer of a piece of the old text; none: the mod itself, or an earlier change of this feature.
    const auto writer = [&](const std::size_t at) {
        auto mark = context.marks_from(begin + old[at].first);
        while (mark != context.marks.end() && mark->begin == mark->end) ++mark;
        return mark == context.marks.end() || mark->begin >= begin + old[at].second ? none : mark->writer;
    };
    std::vector<std::size_t> gone;
    bool certain = true;
    for (std::size_t at = front; at < old_end;) {
        const auto who = writer(at);
        auto last = at + 1;
        if (paired) {
            if (who != none && was(at) != is(at)) gone.push_back(who);
        } else if (who != none && who != this_feature) {
            while (last < old_end && writer(last) == who) ++last;
            // The same words again in the new text may be the old ones.
            bool again = old_end - front > most_searched || now_end - front > most_searched;
            for (auto from = front; !again && from + (last - at) <= now_end; ++from) {
                again = true;
                for (std::size_t i = 0; again && i < last - at; ++i) again = was(at + i) == is(from + i);
            }
            if (again) certain = false;
            else gone.push_back(who);
        }
        at = last;
    }
    std::erase_if(gone, [](const std::size_t who) { return who == this_feature || who == unknown_writer; });
    std::sort(gone.begin(), gone.end(), std::greater<>());
    taken.add(context, gone, old_text);

    std::vector<Mark> writers;
    const auto wrote = [&](const std::size_t from, const std::size_t to, const std::size_t who) {
        if (who == none) return;
        if (!writers.empty() && writers.back().writer == who && from > 0 && writers.back().end == now[from - 1].second) writers.back().end = now[to - 1].second;
        else writers.push_back({now[from].first, now[to - 1].second, who});
    };
    for (std::size_t at = 0; at < front; ++at) wrote(at, at + 1, writer(at));
    bool emptied = front == now_end && front < old_end && front > 0; // a value, not an element
    for (std::size_t at = front; emptied && at < old_end; ++at) emptied = was(at) != "<";
    if (emptied) writers.push_back({now[front - 1].second, now[front - 1].second, this_feature});
    for (std::size_t at = front; at < now_end; ++at)
        wrote(at, at + 1, paired && was(at) == is(at) ? writer(at) : certain ? this_feature : unknown_writer);
    for (std::size_t at = now_end; at < now.size(); ++at) wrote(at, at + 1, writer(old_end + (at - now_end)));
    return {begin, end, fresh, std::move(writers)};
}

std::string edit_text(const std::string& text, const Change& change, Context& context) {
    change.only({"matches"});
    std::optional<std::string> wanted, put;
    for (const auto child : change.element.children) {
        const auto& part = change.document.elements[child];
        auto& slot = lowered(part.tag) == "find" ? wanted : lowered(part.tag) == "put" ? put : throw Misfit("<edit> takes <find> and <put>, not <" + part.tag + ">");
        if (slot || !part.children.empty()) throw Misfit("<edit> takes one <find> and one <put>, both plain text");
        slot = text_of(change.document, part);
    }
    if (!wanted || !put || trim(*wanted).empty()) throw Misfit("<edit> needs a <find> with text and a <put>");
    const auto replacement = trim(*put);
    const auto found = occurrences(text, *wanted);
    if (found.empty() && !replacement.empty()) {
        if (const auto done = occurrences(text, replacement); !done.empty()) {
            change.count(done.size(), "the text '" + shortened(replacement) + "'");
            context.note("already there: " + shortened(replacement));
            return text;
        }
    }
    change.count(found.size(), "the text '" + shortened(*wanted) + "'");
    // An insertion names its neighbour again, so <find> still matches where the wanted text already stands: done there.
    const auto done = replacement.empty() ? decltype(found){} : occurrences(text, replacement);
    if (found.size() == 1 && key(change.get("matches").value_or("1")) != "all") {
        // One is wanted, so a place that overlaps the first counts too, unless the wanted text already stands around all of them.
        const auto begin = found.front().first;
        const auto ends = overlapping_ends(std::string_view(text).substr(begin), *wanted);
        if (ends.size() > 1 && std::none_of(done.begin(), done.end(), [&](const auto& place) { return place.first <= begin && place.second >= begin + ends.back(); }))
            change.count(ends.size(), "the text '" + shortened(*wanted) + "'");
    }
    const auto fresh = with_newlines(replacement, newline_of(text));
    const auto parts = pieces(fresh);
    Splices splices;
    Taken taken;
    bool stands = false;
    auto next = done.begin();
    for (const auto& [begin, end] : found) {
        while (next != done.end() && next->second < end) ++next;
        if (next != done.end() && next->first <= begin) { stands = true; continue; }
        auto splice = rewritten(text, begin, end, fresh, parts, context, taken);
        splices.add(fresh.empty() ? removal(text, begin, end) : std::move(splice));
    }
    if (stands) context.note("already there: " + shortened(replacement));
    if (splices.list.empty()) return text;
    context.inserted += fresh;
    context.edit(change, {}, *wanted, replacement, std::move(taken.list));
    return context.put(text, std::move(splices));
}

// ---- Lua

struct Token {
    std::string text;
    char quoted{}; // opening delimiter, including '[' for a long string
    bool operator==(const Token&) const = default;
};

// Lua 5.0 words and signs, without comments; a string is one token.
std::vector<Token> lua_tokens(const std::string_view text) {
    std::vector<Token> out;
    const auto put = [&](const std::string_view token, const char quoted) {
        one_more(out.size(), "words and signs in a script");
        out.push_back({std::string(token), quoted});
    };
    const auto word = [](const char c) { return (lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9') || c == '_'; };
    // Past a [[...]] at `at`; they nest in Lua 5.0.
    const auto past_long = [&](std::size_t at) {
        for (int depth = 0; at < text.size();) {
            if (text.substr(at).starts_with("[[")) { ++depth; at += 2; }
            else if (text.substr(at).starts_with("]]")) { at += 2; if (--depth == 0) return at; }
            else ++at;
        }
        return at;
    };
    for (std::size_t at = 0; at < text.size();) {
        if (space(text[at])) { ++at; continue; }
        if (text.substr(at).starts_with("--")) {
            at = text.substr(at + 2).starts_with("[[") ? past_long(at + 2) : std::min(text.find('\n', at), text.size());
        } else if (text.substr(at).starts_with("[[")) {
            const auto end = past_long(at);
            put(text.substr(at + 2, end - at >= 4 ? end - at - 4 : 0), '[');
            at = end;
        } else if (text[at] == '"' || text[at] == '\'') {
            const auto begin = at + 1;
            for (at = begin; at < text.size() && text[at] != text[begin - 1]; ++at) if (text[at] == '\\') ++at;
            at = std::min(at, text.size());
            put(text.substr(begin, at - begin), text[begin - 1]);
            ++at;
        } else if (word(text[at])) {
            const auto begin = at;
            while (at < text.size() && word(text[at])) ++at;
            put(text.substr(begin, at - begin), 0);
        } else {
            const auto pair = text.substr(at, 2);
            const std::size_t length = text.substr(at).starts_with("...") ? 3 :
                (pair == ".." || pair == "==" || pair == "~=" || pair == "<=" || pair == ">=") ? 2 : 1;
            put(text.substr(at, length), 0);
            at += length;
        }
    }
    return out;
}

struct Definition { std::size_t begin, end; };

struct Script {
    std::vector<Token> tokens;
    std::map<std::string, Definition> definitions; // last unconditional, file-level definition
    std::set<std::string> locals;
    bool definitions_only{true};
    std::set<std::string> functions; // global functions it defines
    std::set<std::string> requires_; // lower case, no extension
    bool balanced{true};
    bool returns{}; // a return outside every function
};

Script read_script(const std::string_view text, const bool compare = false) {
    Script script;
    auto tokens = lua_tokens(text);
    std::size_t begin = none, covered = 0, definitions = 0;
    std::string defining;
    int blocks = 0, round = 0, square = 0, curly = 0;
    const auto is = [&](const std::size_t at, const std::string_view sign) { return at < tokens.size() && !tokens[at].quoted && tokens[at].text == sign; };
    for (std::size_t at = 0; at < tokens.size(); ++at) {
        if (tokens[at].quoted) continue;
        const auto& token = tokens[at].text;
        const bool named = at + 1 < tokens.size() && !tokens[at + 1].quoted;
        if (compare && blocks == 0 && token == "local") {
            if (is(at + 1, "function") && at + 2 < tokens.size()) script.locals.insert(tokens[at + 2].text);
            else for (auto i = at + 1; i < tokens.size(); i += 2) {
                script.locals.insert(tokens[i].text);
                if (!is(i + 1, ",")) break;
            }
        }
        if (compare && token == "=" && at > 0) script.definitions.erase(tokens[at - 1].text);
        if (token == "function") {
            if (compare) {
                const bool declaration = named && is(at + 2, "(");
                const bool assignment = at >= 2 && is(at - 1, "=") && is(at + 1, "(");
                if (declaration || assignment) {
                    const auto& name = tokens[declaration ? at + 1 : at - 2].text;
                    script.definitions.erase(name);
                    if (blocks == 0 && round == 0 && square == 0 && curly == 0 &&
                        (declaration || at == 2 || (!is(at - 3, ".") && !is(at - 3, ",")))) {
                        begin = declaration ? at : at - 2;
                        defining = name;
                    }
                }
            }
            ++blocks;
            if (named && is(at + 2, "(") && !(at > 0 && is(at - 1, "local"))) script.functions.insert(tokens[at + 1].text);
            if (at >= 2 && is(at - 1, "=") && !tokens[at - 2].quoted && !(at >= 3 && (is(at - 3, "local") || is(at - 3, ".") || is(at - 3, "]"))))
                script.functions.insert(tokens[at - 2].text);
        } else if (token == "do" || token == "then" || token == "repeat") ++blocks;
        else if (token == "elseif" || token == "end" || token == "until") {
            if (--blocks < 0) script.balanced = false;
            if (blocks == 0 && begin != none && token == "end") {
                ++definitions;
                if (begin != covered) script.definitions_only = false;
                covered = at + 1;
                script.definitions[defining] = {begin, covered};
                begin = none;
            }
        }
        else if (token == "return") { if (blocks == 0) script.returns = true; }
        else if (token == "(") ++round;
        else if (token == ")") { if (--round < 0) script.balanced = false; }
        else if (token == "[") ++square;
        else if (token == "]") { if (--square < 0) script.balanced = false; }
        else if (token == "{") ++curly;
        else if (token == "}") { if (--curly < 0) script.balanced = false; }
        else if (token == "require") {
            const auto name = is(at + 1, "(") ? at + 2 : at + 1;
            if (name < tokens.size() && tokens[name].quoted) {
                auto file = lowered(tokens[name].text);
                file.erase(0, file.find_last_of("/\\") + 1);
                if (file.ends_with(".lua")) file.resize(file.size() - 4);
                script.requires_.insert(std::move(file));
            }
        }
    }
    if (blocks != 0 || round != 0 || square != 0 || curly != 0) script.balanced = false;
    if (covered != tokens.size() || definitions != script.definitions.size()) script.definitions_only = false;
    if (compare) script.tokens = std::move(tokens);
    return script;
}

std::string joined(const std::set<std::string>& names) {
    std::string out;
    for (const auto& name : names) out += (out.empty() ? "" : ", ") + name;
    return out;
}

// Compare complete definitions, including parameter names and the spelling of string literals.
// A reference to a file local could bind differently in the appended block.
bool same_definition(const Script& existing, const Script& fresh, const std::string& name) {
    const auto found = existing.definitions.find(name);
    if (!existing.balanced || found == existing.definitions.end()) return false;
    const auto old = found->second, added = fresh.definitions.at(name);
    if (old.end - old.begin != added.end - added.begin) return false;
    for (std::size_t i = 0; i < old.end - old.begin; ++i) {
        const auto& token = existing.tokens[old.begin + i];
        if (token != fresh.tokens[added.begin + i] || (!token.quoted && existing.locals.contains(token.text))) return false;
    }
    return true;
}

// The script's own functions and those of every script it requires.
struct Functions {
    std::set<std::string> names, different;
};

Functions known_functions(const Script& script, Sources& sources, const Script* fresh = nullptr) {
    Functions result;
    auto& [known, different] = result;
    const auto compare = [&](const Script& candidate, std::map<std::string, std::size_t>& counts) {
        if (!fresh) return;
        for (const auto& name : candidate.functions) {
            if (!fresh->definitions.contains(name)) continue;
            ++counts[name];
            if (!same_definition(candidate, *fresh, name)) different.insert(name);
        }
    };
    std::map<std::string, std::size_t> own;
    compare(script, own);
    known = script.functions;
    std::set<std::string> seen = script.requires_;
    std::vector<std::string> open(seen.begin(), seen.end());
    while (!open.empty()) {
        const auto name = std::move(open.back());
        open.pop_back();
        const auto libraries = sources.scripts(name, fresh != nullptr);
        std::map<std::string, std::size_t> counts;
        for (const auto& library : libraries) {
            const auto read = read_script(library, fresh != nullptr);
            compare(read, counts);
            known.insert(read.functions.begin(), read.functions.end());
            for (const auto& next : read.requires_) if (seen.insert(next).second) open.push_back(next);
        }
        // A missing definition in even one possible resolution is ambiguous.
        for (const auto& [function, count] : counts) if (count != libraries.size()) different.insert(function);
    }
    return result;
}

std::string append_code(const std::string& text, const Change& change, Context& context) {
    change.only({"file", "replaces", "adds"});
    if (!context.path.ends_with(".lua")) throw Misfit("<append> is for Lua scripts");
    std::string code;
    if (const auto file = change.get("file")) {
        const auto side = context.sources.side(*file);
        if (!side) throw Misfit("the submod has no Data/EAWR/Patches/" + *file);
        code = *side;
    } else code = text_of(change.document, change.element);
    if (trim(code).empty()) throw Misfit("<append> has no code");
    const auto names = [&](const std::string_view attribute) {
        std::set<std::string> out;
        const auto list = change.get(attribute).value_or("");
        for (const auto name : words(list)) out.emplace(name);
        return out;
    };
    const auto replaces = names("replaces"), adds = names("adds");
    const bool may_skip = !adds.empty() && !change.get("replaces");
    const auto fresh = read_script(code, may_skip);
    const bool only_adds = may_skip && fresh.definitions_only && fresh.functions == adds && fresh.definitions.size() == adds.size();
    const auto script = read_script(text, only_adds);
    if (!fresh.balanced) throw Misfit("the added code has a block or bracket that is not closed");
    if (fresh.returns) throw Misfit("the added code has a return outside a function");
    if (script.returns) throw Misfit("the script ends with a return, so nothing can be added after it; use <edit>");
    const auto [known, different] = known_functions(script, context.sources, only_adds ? &fresh : nullptr);
    std::set<std::string> gone, silent, taken, absent;
    for (const auto& name : replaces) if (!known.contains(name)) gone.insert(name);
    for (const auto& name : adds) if (known.contains(name)) taken.insert(name);
    for (const auto& name : fresh.functions) if (known.contains(name) && !replaces.contains(name) && !adds.contains(name)) silent.insert(name);
    for (const auto* list : {&replaces, &adds}) for (const auto& name : *list) if (!fresh.functions.contains(name)) absent.insert(name);
    if (!gone.empty()) throw Misfit("the function to replace is gone: " + joined(gone));
    if (only_adds && !different.empty()) throw Misfit("the function to add exists with different code: " + joined(different));
    if (only_adds && taken == adds) {
        // Even a definition in a library would capture the target's locals if appended here.
        for (const auto& token : fresh.tokens) if (!token.quoted && script.locals.contains(token.text))
            throw Misfit("the function to add already exists and uses a file local: " + token.text);
        context.identical_append = true;
        context.note("already in the mod: " + shortened(joined(adds)));
        return text;
    }
    if (!taken.empty()) throw Misfit("the function to add already exists: " + joined(taken));
    if (!silent.empty()) throw Misfit("replaces a function without listing it: " + joined(silent));
    if (!absent.empty()) throw Misfit("listed but not in the added code: " + joined(absent));
    // Two features may stand in front of one function: the later one is called first.
    std::vector<PatchTake> replaced;
    auto left = replaces;
    const auto earlier = context.sources.earlier(context.path);
    for (auto it = earlier.rbegin(); it != earlier.rend() && !left.empty(); ++it) {
        if (it->edit->action != "append") continue;
        bool same = false;
        for (const auto& name : lua_tokens(it->edit->place)) same = left.erase(name.text) != 0 || same;
        if (same && std::none_of(replaced.begin(), replaced.end(), [&](const PatchTake& one) { return one.feature == it->feature; }))
            replaced.push_back({it->feature, {}});
    }
    auto changed = replaces;
    changed.insert(adds.begin(), adds.end());
    context.edit(change, joined(changed), {}, code, std::move(replaced));
    const std::string newline(newline_of(text));
    context.inserted += code;
    std::string block = !text.empty() && text.back() != '\n' ? newline : std::string{};
    extend(block, "do" + newline + with_newlines(code, newline) + newline + "end" + newline);
    Splices splices;
    splices.add({text.size(), text.size(), std::move(block)});
    return context.put(text, std::move(splices));
}

// ---- a whole patch file

std::string canonical_target(const std::string_view written) {
    const auto path = canonicalize("Data/" + std::string(trim(written)));
    if (!path || !path.value().starts_with("data/") || path.value().starts_with("data/eawr/"))
        throw Misfit("not a path of a game file below Data: " + std::string(trim(written)));
    return path.value();
}

std::string change_text(const std::string& text, const Change& change, Context& context) {
    const auto action = lowered(change.element.tag);
    if (action == "set") return set_value(text, change, context);
    if (action == "add") return add_elements(text, change, context);
    if (action == "remove") return remove_elements(text, change, context);
    if (action == "replace") return replace_elements(text, change, context);
    if (action == "edit") return edit_text(text, change, context);
    if (action == "append") return append_code(text, change, context);
    throw Misfit("unknown action <" + change.element.tag + "> (a typing error, or a newer version of the patch format)");
}

void change_file(const Document& patch, const Element& block, const std::string_view written, Sources& sources, Outcome& outcome) {
    const auto path = canonical_target(written);
    const std::string shown(trim(written));
    auto known = outcome.files.find(path);
    if (known == outcome.files.end()) {
        auto text = sources.current(path);
        if (!text) throw Misfit(shown + ": no mod below this submod has this file");
        if (text->starts_with("\xff\xfe") || text->starts_with("\xfe\xff")) throw Misfit(shown + ": UTF-16 files cannot be patched");
        if (text->starts_with('\x1b')) throw Misfit(shown + ": a compiled script cannot be patched");
        known = outcome.files.emplace(path, std::move(*text)).first;
        outcome.marks.emplace(path, sources.marks(path));
    }
    const std::string before = known->second;
    const bool legacy = !utf8(before);
    auto& marks = outcome.marks.at(path);
    std::size_t number = 0;
    for (const auto index : block.children) {
        const auto& element = patch.elements[index];
        ++number;
        try {
            Context context{sources, path, outcome.notes, {}, outcome.edits, marks};
            known->second = change_text(known->second, Change{patch, element}, context);
            if (context.identical_append) outcome.identical_append = true;
            if (legacy && !ascii(context.inserted)) throw Misfit("the file is not UTF-8, so only plain ASCII text can be put in");
        } catch (const Misfit& misfit) {
            throw Misfit(shown + ", change " + std::to_string(number) + " (" + element.tag + "): " + misfit.what());
        }
    }
    std::size_t size = 0;
    for (const auto& [unused, text] : outcome.files) size += text.size();
    if (size > most_feature_text)
        throw Misfit("the merged files of this feature would be larger than " + std::to_string(most_feature_text / (1024U * 1024U)) + " MB together");
    // What the mod had in order stays in order. A file that was already broken is the mod's own; an <edit> may be its repair.
    if (path.ends_with(".xml") && readable_xml(before) && !readable_xml(known->second)) throw Misfit(shown + ": the changes leave broken XML");
    const auto balanced = [&](const std::string& text) {
        try { return read_script(text).balanced; } catch (const Misfit& misfit) { throw Misfit(shown + ": " + misfit.what()); }
    };
    if (path.ends_with(".lua") && balanced(before) && !balanced(known->second))
        throw Misfit(shown + ": the changes leave a block or bracket that is not closed");
}

// ---- the other way round: a patch from an edited full copy

constexpr std::size_t most_changes = 400; // past this a whole file says it better

// Between double quotes, so the single ones of an address stay readable.
std::string quoted_attribute(const std::string_view value) {
    std::string out = "\"";
    for (const char c : value) out += c == '"' ? std::string("&quot;") : escaped(std::string_view(&c, 1));
    return out + "\"";
}
// Element text as an author likes to read it.
std::string literal(const std::string_view text) {
    if (text.find_first_of("<>&") == std::string_view::npos) return std::string(text);
    return text.find("]]>") == std::string_view::npos ? "<![CDATA[" + std::string(text) + "]]>" : escaped(text);
}

// Keeps the longest run of rising values; the others become `none`.
void keep_rising(std::vector<std::size_t>& values) {
    std::vector<std::size_t> tails, before(values.size(), none); // positions in `values`
    for (std::size_t at = 0; at < values.size(); ++at) {
        if (values[at] == none) continue;
        const auto place = std::lower_bound(tails.begin(), tails.end(), values[at],
            [&](const std::size_t position, const std::size_t value) { return values[position] < value; });
        if (place != tails.begin()) before[at] = *(place - 1);
        if (place == tails.end()) tails.push_back(at); else *place = at;
    }
    std::vector<bool> kept(values.size());
    for (auto at = tails.empty() ? none : tails.back(); at != none; at = before[at]) kept[at] = true;
    for (std::size_t at = 0; at < values.size(); ++at) if (!kept[at]) values[at] = none;
}

// Finds one difference between two XML texts at a time. Layout, comments, the case of values and the order of children that
// each have a tag of their own do not count.
class XmlDraft {
public:
    XmlDraft(const Document& now, const Document& wanted) : now_(now), wanted_(wanted), now_sums_(sums(now)), wanted_sums_(sums(wanted)) {}

    // The next change as an element of a patch file; empty: nothing is left. nullopt: this action format cannot say it.
    [[nodiscard]] std::optional<std::string> next() const { return compare(0, 0); }

private:
    const Document& now_;
    const Document& wanted_;
    std::vector<std::size_t> now_sums_, wanted_sums_; // of everything that counts in an element

    static std::vector<std::size_t> sums(const Document& document) {
        std::vector<std::size_t> out(document.elements.size());
        const std::hash<std::string> hash;
        for (std::size_t at = out.size(); at-- > 0;) { // children come after their parent
            const auto& element = document.elements[at];
            std::string text = lowered(element.tag);
            std::vector<std::string> attributes;
            for (const auto& attribute : element.attributes)
                attributes.push_back(attribute.name + '=' + key(decoded(document.text.substr(attribute.begin, attribute.end - attribute.begin))));
            std::sort(attributes.begin(), attributes.end());
            for (const auto& attribute : attributes) text += '\1' + attribute;
            text += '\2';
            if (element.children.empty()) text += key(text_of(document, element));
            // Children keep their order among those of the same tag.
            auto children = element.children;
            std::stable_sort(children.begin(), children.end(), [&](const std::size_t a, const std::size_t b) {
                return lowered(document.elements[a].tag) < lowered(document.elements[b].tag);
            });
            for (const auto child : children) text += '\3' + std::to_string(out[child]);
            out[at] = hash(text);
        }
        return out;
    }

    static std::string name_of(const Document& document, const std::size_t at) {
        return key(attribute_of(document, document.elements[at], "name").value_or(""));
    }

    // An attribute's name as its author wrote it.
    static std::string spelled(const Document& document, const Attribute& attribute) {
        auto end = document.text.rfind('=', attribute.begin);
        while (end > 0 && space(document.text[end - 1])) --end;
        return std::string(document.text.substr(end - attribute.name.size(), attribute.name.size()));
    }

    // [subject='value'], when a value can stand in an address.
    static std::optional<std::string> test(const std::string& subject, const std::string_view value) {
        const auto text = plain(value);
        if (text.empty() || text.size() > 120 || (text.find('\'') != std::string::npos && text.find('"') != std::string::npos)) return std::nullopt;
        const char quote = text.find('\'') == std::string::npos ? '\'' : '"';
        return "[" + subject + "=" + quote + text + quote + "]";
    }

    // The step to an element that no sibling shares.
    [[nodiscard]] std::optional<std::string> step(const std::size_t at) const {
        const auto& element = now_.elements[at];
        if (element.tag.find_first_of("*()|:[]@") != std::string::npos) return std::nullopt;
        if (element.parent == none) return "/" + element.tag;
        std::vector<std::size_t> rivals;
        for (const auto sibling : now_.elements[element.parent].children)
            if (lowered(now_.elements[sibling].tag) == lowered(element.tag)) rivals.push_back(sibling);
        std::string out = "/" + element.tag;
        std::vector<std::string> tests;
        for (const auto& attribute : element.attributes) // Name first
            if (auto one = test("@" + spelled(now_, attribute), *attribute_of(now_, element, attribute.name)))
                tests.insert(attribute.name == "name" ? tests.begin() : tests.end(), std::move(*one));
        if (element.children.empty()) { if (auto one = test(".", text_of(now_, element))) tests.push_back(std::move(*one)); }
        else for (const auto child : element.children) {
            const auto& candidate = now_.elements[child];
            if (candidate.children.empty() && candidate.tag.find_first_of("*()|:[]@=") == std::string::npos)
                if (auto one = test(candidate.tag, text_of(now_, candidate))) tests.push_back(std::move(*one));
        }
        for (int used = 0; rivals.size() > 1 && used < 4; ++used) {
            std::vector<std::size_t> fewest = rivals;
            const std::string* best = nullptr;
            for (const auto& one : tests) {
                const auto parsed = read_address("/x" + one).steps.front().tests.front();
                std::vector<std::size_t> left;
                for (const auto rival : rivals) if (holds(now_, now_.elements[rival], parsed)) left.push_back(rival);
                if (left.size() < fewest.size()) { fewest = std::move(left); best = &one; }
                if (fewest.size() == 1) break; // no better one; an element can have thousands of children to try
            }
            if (!best) break;
            out += *best;
            rivals = std::move(fewest);
        }
        return rivals.size() == 1 ? std::optional(out) : std::nullopt;
    }
    [[nodiscard]] std::optional<std::string> address(const std::size_t at) const {
        std::string out;
        for (auto element = at; element != none; element = now_.elements[element].parent) {
            const auto one = step(element);
            if (!one) return std::nullopt;
            out = *one + out;
        }
        return out;
    }

    // The edited element as it stands in the edited copy, indented for the patch file.
    [[nodiscard]] std::string block(const std::size_t at) const {
        const auto& element = wanted_.elements[at];
        const auto lead = indent_at(wanted_.text, element.begin).value_or(std::string_view{});
        std::string out = "\n      ";
        const auto raw = with_newlines(wanted_.raw(element), "\n");
        for (std::size_t from = 0; from < raw.size();) {
            const auto end = std::min(raw.find('\n', from), raw.size());
            auto line = std::string_view(raw).substr(from, end - from);
            if (from != 0) {
                out += "\n      ";
                if (line.starts_with(lead)) line.remove_prefix(lead.size());
            }
            out += line;
            from = end + 1;
        }
        return out;
    }
    [[nodiscard]] std::optional<std::string> replaced(const std::size_t now, const std::size_t wanted) const {
        const auto where = address(now);
        if (!where || now_.elements[now].parent == none) return std::nullopt;
        return "<replace sel=" + quoted_attribute(*where) + ">" + block(wanted) + "\n    </replace>";
    }

    // For every wanted child the present child it continues, or none.
    [[nodiscard]] std::vector<std::size_t> pairs(const Element& now, const Element& wanted) const {
        std::vector<std::size_t> partner(wanted.children.size(), none);
        std::vector<bool> used(now.children.size());
        const auto pair_by = [&](const auto& now_key, const auto& wanted_key) {
            std::map<std::string, std::vector<std::size_t>> open;
            for (std::size_t at = now.children.size(); at-- > 0;)
                if (!used[at]) if (auto name = now_key(now.children[at]); !name.empty()) open[std::move(name)].push_back(at);
            for (std::size_t at = 0; at < wanted.children.size(); ++at) {
                if (partner[at] != none) continue;
                const auto found = open.find(wanted_key(wanted.children[at]));
                if (found == open.end() || found->second.empty()) continue;
                partner[at] = found->second.back();
                used[partner[at]] = true;
                found->second.pop_back();
            }
        };
        pair_by([&](const std::size_t at) { return std::to_string(now_sums_[at]); }, [&](const std::size_t at) { return std::to_string(wanted_sums_[at]); });
        const auto named = [](const Document& document) {
            return [&document](const std::size_t at) {
                const auto name = name_of(document, at);
                return name.empty() ? std::string() : lowered(document.elements[at].tag) + '\1' + name;
            };
        };
        pair_by(named(now_), named(wanted_));
        // What is left without a name pairs up when both sides have equally many of its tag: their values changed.
        std::map<std::string, std::pair<std::size_t, std::size_t>> left;
        for (std::size_t at = 0; at < used.size(); ++at) if (!used[at]) ++left[lowered(now_.elements[now.children[at]].tag)].first;
        for (std::size_t at = 0; at < partner.size(); ++at) if (partner[at] == none) ++left[lowered(wanted_.elements[wanted.children[at]].tag)].second;
        const auto rest = [&left](const Document& document) {
            return [&document, &left](const std::size_t at) {
                const auto tag = lowered(document.elements[at].tag);
                const auto count = left.find(tag);
                return name_of(document, at).empty() && count != left.end() && count->second.first == count->second.second ? tag : std::string();
            };
        };
        pair_by(rest(now_), rest(wanted_));
        // Order counts among children that share a tag, so each tag is looked at on its own.
        std::map<std::string, std::vector<std::size_t>> kinds; // positions in `partner`
        for (std::size_t at = 0; at < partner.size(); ++at)
            if (partner[at] != none) kinds[lowered(wanted_.elements[wanted.children[at]].tag)].push_back(at);
        for (const auto& [unused, places] : kinds) {
            std::vector<std::size_t> ordered;
            for (const auto at : places) ordered.push_back(partner[at]);
            keep_rising(ordered);
            for (std::size_t at = 0; at < places.size(); ++at) partner[places[at]] = ordered[at];
        }
        return partner;
    }

    [[nodiscard]] std::optional<std::string> compare(const std::size_t now, const std::size_t wanted) const {
        if (now_sums_[now] == wanted_sums_[wanted]) return std::string();
        const auto& before = now_.elements[now];
        const auto& after = wanted_.elements[wanted];
        if (lowered(before.tag) != lowered(after.tag) || before.attributes.size() != after.attributes.size()
            || before.children.empty() != after.children.empty()) {
            // Only children were added to an empty element, or taken from a full one: that needs no whole new element.
            if (lowered(before.tag) != lowered(after.tag) || before.attributes.size() != after.attributes.size()
                || !plain(text_of(now_, before)).empty() || after.children.empty()) return replaced(now, wanted);
        }
        for (const auto& attribute : after.attributes) {
            const auto from = attribute_of(now_, before, attribute.name), to = attribute_of(wanted_, after, attribute.name);
            if (!from || !to) return replaced(now, wanted);
            if (key(*from) == key(*to)) continue;
            const auto where = address(now);
            if (!where) return replaced(now, wanted);
            return "<set sel=" + quoted_attribute(*where + "/@" + spelled(wanted_, attribute)) + " old=" + quoted_attribute(plain(*from)) + " value="
                + quoted_attribute(trim(*to)) + "/>";
        }
        if (before.children.empty() && after.children.empty()) {
            const auto where = address(now);
            const auto old = text_of(now_, before), value = text_of(wanted_, after);
            if (!where) return std::nullopt;
            return "<set sel=" + quoted_attribute(*where) + " old=" + quoted_attribute(plain(old)) + " value=" + quoted_attribute(trim(value)) + "/>";
        }
        auto found = children(now, wanted);
        return found ? found : replaced(now, wanted);
    }

    [[nodiscard]] std::optional<std::string> children(const std::size_t now, const std::size_t wanted) const {
        const auto& before = now_.elements[now];
        const auto& after = wanted_.elements[wanted];
        const auto partner = pairs(before, after);
        std::vector<bool> kept(before.children.size());
        for (const auto one : partner) if (one != none) kept[one] = true;
        for (std::size_t at = 0; at < kept.size(); ++at) {
            if (kept[at]) continue;
            const auto where = address(before.children[at]);
            if (!where) return std::nullopt;
            return "<remove sel=" + quoted_attribute(*where) + "/>";
        }
        for (std::size_t at = 0; at < partner.size(); ++at) {
            if (partner[at] != none) continue;
            const auto parent = address(now);
            if (!parent) return std::nullopt;
            const auto& fresh = wanted_.elements[after.children[at]];
            const auto same_tag = [&](const Document& document, const Element& element) {
                return std::count_if(element.children.begin(), element.children.end(),
                    [&](const std::size_t child) { return lowered(document.elements[child].tag) == lowered(fresh.tag); });
            };
            if (fresh.children.empty() && fresh.attributes.empty() && same_tag(now_, before) == 0 && same_tag(wanted_, after) == 1
                && fresh.tag.find_first_of("*()|:[]@") == std::string::npos)
                return "<set sel=" + quoted_attribute(*parent + "/" + fresh.tag) + " value=" + quoted_attribute(trim(text_of(wanted_, fresh))) + " create=\"yes\"/>";
            std::size_t end = at; // new neighbours of one tag go in together
            std::string blocks;
            bool twice = false;
            const auto tag_of = [&](const std::size_t child) { return lowered(wanted_.elements[after.children[child]].tag); };
            for (; end < partner.size() && partner[end] == none && tag_of(end) == tag_of(at); ++end) {
                blocks += block(after.children[end]);
                const auto name = name_of(wanted_, after.children[end]);
                for (const auto child : before.children)
                    twice = twice || now_sums_[child] == wanted_sums_[after.children[end]]
                        || (!name.empty() && lowered(now_.elements[child].tag) == lowered(wanted_.elements[after.children[end]].tag) && name_of(now_, child) == name);
            }
            // Beside its own kind: order counts there only.
            std::string where = *parent, position;
            if (end < partner.size()) {
                std::size_t anchor = none;
                for (std::size_t next = end; next < partner.size() && anchor == none; ++next)
                    if (partner[next] != none && tag_of(next) == tag_of(at)) { anchor = next; position = " pos=\"before\""; }
                for (std::size_t last = at; last-- > 0 && anchor == none;)
                    if (partner[last] != none && tag_of(last) == tag_of(at)) { anchor = last; position = " pos=\"after\""; }
                if (anchor != none) {
                    const auto beside = address(before.children[partner[anchor]]);
                    if (!beside) return std::nullopt;
                    where = *beside;
                }
            }
            return "<add sel=" + quoted_attribute(where) + position + (twice ? " repeat=\"yes\"" : "") + ">" + blocks + "\n    </add>";
        }
        for (std::size_t at = 0; at < partner.size(); ++at) {
            auto found = compare(before.children[partner[at]], after.children[at]);
            if (!found || !found->empty()) return found;
        }
        return std::nullopt; // the sums differ, but nothing that a change can name
    }
};

// The lines of a text that hold something, and where they differ.
struct Line { std::size_t begin{}, end{}; std::string words; };
struct Hunk { std::size_t now_begin{}, now_end{}, wanted_begin{}, wanted_end{}; }; // lines

std::vector<Line> lines_of(const std::string_view text) {
    std::vector<Line> out;
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find('\n', at), text.size());
        const auto line = text.substr(at, end - at);
        if (auto words = plain(line); !words.empty()) {
            const auto begin = at + static_cast<std::size_t>(std::find_if_not(line.begin(), line.end(), space) - line.begin());
            out.push_back({begin, begin + trim(line).size(), std::move(words)});
        }
        at = end + 1;
    }
    return out;
}

void differences(const std::vector<Line>& now, const std::vector<Line>& wanted, Hunk area, std::vector<Hunk>& out) {
    while (area.now_begin < area.now_end && area.wanted_begin < area.wanted_end && now[area.now_begin].words == wanted[area.wanted_begin].words) {
        ++area.now_begin; ++area.wanted_begin;
    }
    while (area.now_begin < area.now_end && area.wanted_begin < area.wanted_end && now[area.now_end - 1].words == wanted[area.wanted_end - 1].words) {
        --area.now_end; --area.wanted_end;
    }
    if (area.now_begin == area.now_end && area.wanted_begin == area.wanted_end) return;
    if (area.now_begin == area.now_end || area.wanted_begin == area.wanted_end) { out.push_back(area); return; }
    // Lines that stand once on both sides hold the two texts together.
    struct Seen { std::size_t now{}, wanted{}, line{}; };
    std::map<std::string_view, Seen> seen;
    for (auto at = area.now_begin; at < area.now_end; ++at) { auto& one = seen[now[at].words]; ++one.now; one.line = at; }
    for (auto at = area.wanted_begin; at < area.wanted_end; ++at) ++seen[wanted[at].words].wanted;
    std::vector<std::size_t> anchors(area.wanted_end - area.wanted_begin, none);
    for (std::size_t at = 0; at < anchors.size(); ++at)
        if (const auto& one = seen[wanted[area.wanted_begin + at].words]; one.now == 1 && one.wanted == 1) anchors[at] = one.line;
    keep_rising(anchors);
    Hunk part{area.now_begin, area.now_begin, area.wanted_begin, area.wanted_begin};
    bool split = false;
    for (std::size_t at = 0; at < anchors.size(); ++at) {
        if (anchors[at] == none) continue;
        split = true;
        part.now_end = anchors[at];
        part.wanted_end = area.wanted_begin + at;
        differences(now, wanted, part, out);
        part.now_begin = part.now_end + 1;
        part.wanted_begin = part.wanted_end + 1;
    }
    if (!split) { out.push_back(area); return; }
    part.now_end = area.now_end;
    part.wanted_end = area.wanted_end;
    differences(now, wanted, part, out);
}

std::vector<std::string> text_changes(const std::string& path, const std::string& base, const std::string& edited, Sources& sources) {
    const auto now = lines_of(base), wanted = lines_of(edited);
    std::vector<Hunk> hunks;
    differences(now, wanted, {0, now.size(), 0, wanted.size()}, hunks);
    const auto part = [](const std::string& text, const std::vector<Line>& lines, const std::size_t begin, const std::size_t end) {
        return begin == end ? std::string() : with_newlines(std::string_view(text).substr(lines[begin].begin, lines[end - 1].end - lines[begin].begin), "\n");
    };
    std::vector<std::string> out;
    std::string text = base; // with the changes so far
    struct Applied { Hunk hunk; std::size_t begin, added; std::string removed; };
    std::vector<Applied> applied;
    for (std::size_t at = 0; at < hunks.size(); ++at) {
        auto hunk = hunks[at];
        if (path.ends_with(".lua") && hunk.now_begin == now.size()) { // code after the last line of a script
            const auto code = part(edited, wanted, hunk.wanted_begin, hunk.wanted_end);
            const auto script = read_script(text), fresh = read_script(code);
            if (script.balanced && !script.returns && fresh.balanced && !fresh.returns) {
                const auto known = known_functions(script, sources).names;
                std::string replaces, adds;
                for (const auto& name : fresh.functions) { auto& list = known.contains(name) ? replaces : adds; list += (list.empty() ? "" : " ") + name; }
                out.push_back("<append" + (replaces.empty() ? std::string() : " replaces=\"" + replaces + "\"")
                    + (adds.empty() ? std::string() : " adds=\"" + adds + "\"") + ">" + literal("\n" + code + "\n") + "</append>");
                continue;
            }
        }
        // Grows until the text to find stands once.
        std::string find;
        std::optional<std::pair<std::size_t, std::size_t>> place;
        for (bool up = true;; up = !up) {
            find = part(base, now, hunk.now_begin, hunk.now_end);
            if ((place = only_place(text, find))) break;
            const auto floor = applied.empty() ? 0 : applied.back().hunk.now_end;
            const bool can_up = hunk.now_begin > floor, can_down = hunk.now_end < now.size();
            if (!can_up && !can_down) {
                if (applied.empty()) throw Misfit("a changed text stands more than once in the file: " + shortened(find));
                // Only repeated text remains. Undo the preceding edit and try both changes together.
                const auto& previous = applied.back();
                text.replace(previous.begin, previous.added, previous.removed);
                hunk.now_begin = previous.hunk.now_begin;
                hunk.wanted_begin = previous.hunk.wanted_begin;
                applied.pop_back();
                out.pop_back();
                continue;
            }
            if ((up && can_up) || !can_down) { --hunk.now_begin; --hunk.wanted_begin; continue; }
            if (at + 1 < hunks.size() && hunk.now_end == hunks[at + 1].now_begin) { // into the next change: one change then
                ++at;
                hunk.now_end = hunks[at].now_end;
                hunk.wanted_end = hunks[at].wanted_end;
                continue;
            }
            ++hunk.now_end; ++hunk.wanted_end;
        }
        const auto put = part(edited, wanted, hunk.wanted_begin, hunk.wanted_end);
        out.push_back("<edit>\n      <find>" + literal(find) + "</find>\n      <put>" + literal(put) + "</put>\n    </edit>");
        const auto [begin, end] = *place;
        applied.push_back({hunk, begin, put.size(), text.substr(begin, end - begin)});
        text.replace(begin, end - begin, put);
    }
    return out;
}

std::string patch_text(const std::string& shown, const std::vector<std::string>& changes) {
    std::string out = "<patch>\n  <file path=" + quoted_attribute(shown) + ">\n";
    for (const auto& change : changes) out += "    " + change + "\n";
    return out + "  </file>\n</patch>\n";
}

} // namespace

Draft draft(const std::string& path, const std::string& shown, const std::string& edited, Sources& sources) {
    Draft result;
    try {
        const auto base = sources.current(path);
        if (!base) throw Misfit("no mod below this submod has this file, so there is nothing to patch");
        for (const auto* text : {&*base, &edited}) {
            if (text->starts_with("\xff\xfe") || text->starts_with("\xfe\xff")) throw Misfit("UTF-16 files cannot be patched");
            if (text->starts_with('\x1b')) throw Misfit("a compiled script cannot be patched");
            if (text->find('\0') != std::string::npos) throw Misfit("this is not a text file");
        }
        std::vector<std::string> changes;
        bool by_element = path.ends_with(".xml") && readable_xml(*base) && readable_xml(edited);
        if (by_element) {
            const auto wanted = read_xml(edited);
            std::string text = *base;
            for (;;) {
                const auto now = read_xml(text);
                const auto next = XmlDraft(now, wanted).next();
                if (!next) { by_element = false; changes.clear(); break; } // say it as text then
                if (next->empty()) break;
                if (changes.size() == most_changes) throw Misfit("more than " + std::to_string(most_changes) + " changes; ship the whole file");
                changes.push_back(*next);
                const auto one = patch_text(shown, {*next});
                const auto document = read_xml(one);
                std::vector<std::string> unused;
                std::vector<PatchEdit> edits;
                std::vector<Mark> marks;
                Context context{sources, path, unused, {}, edits, marks};
                text = change_text(text, Change{document, document.elements[document.elements[1].children.front()]}, context);
            }
            if (by_element) result.notes.emplace_back("comments, layout and changes of upper and lower case only are not in the patch");
        }
        if (!by_element) {
            changes = text_changes(path, *base, edited, sources);
            if (changes.size() > most_changes) throw Misfit("more than " + std::to_string(most_changes) + " changes; ship the whole file");
        }
        if (changes.empty()) throw Misfit("the edited copy says the same as the file below it");
        result.changes = changes.size();
        result.patch = patch_text(shown, changes);
        // The proof: what the game would make of it.
        const auto merged = patch::apply(result.patch, sources);
        if (!merged.problem.empty()) throw Misfit("the patch does not merge: " + merged.problem);
        const auto& text = merged.files.at(path);
        if (by_element) {
            const auto now = read_xml(text), wanted = read_xml(edited);
            if (XmlDraft(now, wanted).next() != std::string()) throw Misfit("the merged file differs from the edited copy");
        } else {
            auto expected = words(edited), got = words(text);
            if (changes.back().starts_with("<append")) { // do ... end around the added code
                if (got.empty() || got.back() != "end") throw Misfit("the merged file differs from the edited copy");
                got.pop_back();
                const auto [begin, unused] = std::mismatch(got.begin(), got.end(), expected.begin(), expected.end());
                static_cast<void>(unused);
                if (begin == got.end() || *begin != "do") throw Misfit("the merged file differs from the edited copy");
                got.erase(begin);
            }
            if (got != expected) throw Misfit("the merged file differs from the edited copy");
        }
    } catch (const Misfit& misfit) {
        result.problem = misfit.what();
        result.patch.clear();
        result.changes = 0;
    }
    return result;
}

Outcome apply(const std::string_view patch, Sources& sources) {
    Outcome outcome;
    try {
        if (!utf8(patch)) throw Misfit("the patch file is not UTF-8");
        const auto document = read_xml(patch);
        check_references(document);
        const auto& root = document.elements.front();
        if (lowered(root.tag) != "patch") throw Misfit("the patch file does not start with <patch>");
        Change{document, root}.only({});
        if (root.children.empty()) throw Misfit("the patch file changes nothing");
        for (const auto index : root.children) {
            const auto& block = document.elements[index];
            if (lowered(block.tag) != "file") throw Misfit("unknown element <" + block.tag + "> in <patch>");
            const Change file{document, block};
            file.only({"path"});
            if (block.children.empty()) throw Misfit("a <file> without changes");
            const auto paths = file.need("path");
            for (std::size_t at = 0; at <= paths.size();) {
                const auto end = std::min(paths.find('|', at), paths.size());
                change_file(document, block, std::string_view(paths).substr(at, end - at), sources, outcome);
                at = end + 1;
            }
        }
    } catch (const Misfit& misfit) {
        outcome.problem = misfit.what();
        outcome.identical_append = false;
        outcome.files.clear();
        outcome.notes.clear();
        outcome.edits.clear();
        outcome.marks.clear();
    }
    return outcome;
}

} // namespace eawr::vfs::patch
