#include "conflict_methods.hpp"
#include "loadcheck.hpp"
#include "model_methods.hpp"
#include "profile_locks.hpp"
#include "records.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/mods/conflicts.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/mods/steam/paths.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>

namespace eawr::mods_service {
namespace {
namespace fs = std::filesystem;
using J = mods::steam::JsonValue;
using mods::steam::json_quote;
using mods::steam::path_from_utf8;
using mods::steam::path_to_utf8;

constexpr std::size_t kEnvelope = 2048; // room for the response around a page's rows
constexpr std::uint64_t kReadLimit = 512 * 1024;
constexpr std::uint64_t kStringsLimit = 64ULL * 1024 * 1024; // the largest .dat copy.strings decodes (retail ones are a few MB)
constexpr std::size_t kPatchLimit = 4000;
constexpr std::size_t kPathsReported = 20;
constexpr std::string_view kMarker = "eawr-patch.json";

Reply invalid(std::string text) { return Reply::fail(kInvalidParams, std::move(text)); }

std::string or_null(const std::string& text) { return text.empty() ? "null" : json_quote(text); }

bool optional_count(const J& params, std::string_view name, std::uint64_t low, std::uint64_t high, std::uint64_t& target) {
    const auto* value = params.member(name);
    if (!value) return true;
    const auto count = json_count(value);
    if (!count || *count < low || *count > high) return false;
    target = *count;
    return true;
}

std::string revision_tag(const LoadCheck::IndexedFiles& files) {
    const auto text = files.key + '\n' + files.revision;
    return core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())).substr(0, 12);
}

std::string copy_id(const std::string& tag, std::size_t path, std::size_t copy) {
    return tag + '-' + std::to_string(path) + '-' + std::to_string(copy);
}

struct CopyRef {
    std::size_t path{};
    std::size_t copy{};
};

std::optional<CopyRef> parse_copy_id(const std::string& id, const std::string& tag, const mods::FileIndex& index) {
    if (id.size() <= tag.size() + 1 || !id.starts_with(tag) || id[tag.size()] != '-') return {};
    CopyRef out;
    const char* at = id.data() + tag.size() + 1;
    const char* end = id.data() + id.size();
    const auto path = std::from_chars(at, end, out.path);
    if (path.ec != std::errc{} || path.ptr == end || *path.ptr != '-') return {};
    const auto copy = std::from_chars(path.ptr + 1, end, out.copy);
    if (copy.ec != std::errc{} || copy.ptr != end) return {};
    if (out.path >= index.rows.size() || out.copy >= mods::copy_count(index.rows[out.path])) return {};
    return out;
}

// The current index of the request's profile, or the reply to send instead.
std::optional<LoadCheck::IndexedFiles> require_index(Service& service, const J& params, bool reuse, Reply& error) {
    auto files = service.loadcheck().indexed_files(params, reuse);
    if (files.error) { error = std::move(*files.error); return {}; }
    if (!files.index) { error = invalid("no current file index: run a load check"); return {}; }
    return files;
}

// Cursors live beside the other paged methods'; the digest ties one to its index and question.
struct Cursor {
    std::string method;
    std::array<std::uint8_t, 32> digest{};
    std::size_t offset{};
};

std::optional<Cursor> read_cursor(Service& service, const J& params, std::string method, const std::string& question) {
    Cursor out{std::move(method), core::sha256(std::span(reinterpret_cast<const std::uint8_t*>(question.data()), question.size())), 0};
    const auto* cursor = params.member("cursor");
    if (!cursor || cursor->kind == J::Kind::null) return out;
    if (cursor->kind != J::Kind::string) return {};
    const auto found = service.model.pages.find(cursor->string);
    if (found == service.model.pages.end() || found->second.method != out.method || found->second.digest != out.digest) return {};
    out.offset = found->second.offset;
    return out;
}

std::string next_cursor(Service& service, const Cursor& cursor, std::size_t end, std::size_t total, std::string_view prefix) {
    if (end >= total) return "null";
    const auto token = std::string(prefix) + '-' + std::to_string(std::random_device{}()) + '-' + std::to_string(++service.model.sequence);
    if (service.model.pages.size() >= 64) service.model.pages.erase(service.model.pages.begin());
    service.model.pages.emplace(token, Page{cursor.method, cursor.digest, end});
    return json_quote(token);
}

// The container of a copy, checked against what the index recorded.
std::optional<fs::path> copy_file(const mods::FileIndex& index, const mods::FileCandidate& copy) {
    if (!copy.container || copy.container > index.containers.size()) return {};
    const auto file = path_from_utf8(index.containers[copy.container - 1]);
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || ec) return {};
    const auto size = fs::file_size(file, ec);
    if (ec) return {};
    if (copy.origin == "loose" ? size != copy.size : copy.offset > size || copy.size > size - copy.offset) return {};
    return file;
}

bool read_range(const fs::path& file, std::uint64_t offset, std::string& bytes) {
    std::ifstream input(file, std::ios::binary);
    if (!input) return false;
    input.seekg(static_cast<std::streamoff>(offset));
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<std::size_t>(input.gcount()) == bytes.size();
}

// Fills `bytes` from `start` in a copy; false when they cannot be had. A patched copy is in the index itself.
bool read_copy(const mods::FileIndex& index, const mods::FileCandidate& copy, const std::uint64_t start, std::string& bytes) {
    if (copy.origin == "patched") {
        if (!copy.offset) return false;
        bytes = index.merged[copy.offset - 1].substr(static_cast<std::size_t>(start), bytes.size());
        return true;
    }
    const auto file = copy_file(index, copy);
    return file && (bytes.empty() || read_range(*file, copy.offset + start, bytes));
}

// The features that make a patched copy, or null for a file of its own.
std::string patches_or_null(const mods::FileRow& row, const std::size_t copy) {
    const auto* patched = mods::patched_at(row, copy);
    return patched ? mods::file_patches_json(patched->features) : "null";
}

std::string base64(const std::string& bytes) {
    constexpr std::string_view digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const auto left = bytes.size() - i;
        std::uint32_t group = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << 16;
        if (left > 1) group |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8;
        if (left > 2) group |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + 2]));
        out += digits[group >> 18];
        out += digits[(group >> 12) & 63];
        out += left > 1 ? digits[(group >> 6) & 63] : '=';
        out += left > 2 ? digits[group & 63] : '=';
    }
    return out;
}

// Text table keys are bytes; mods use single bytes above ASCII (read as Latin-1 so the line stays UTF-8).
std::string key_text(const std::string& key) {
    std::string out;
    for (const char c : key) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x80) out += c;
        else {
            out += static_cast<char>(0xc0 | (byte >> 6));
            out += static_cast<char>(0x80 | (byte & 0x3f));
        }
    }
    return out;
}

std::string lower(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return text;
}

std::vector<std::string> segments(const std::string& path) {
    std::vector<std::string> out{{}};
    for (const char c : path) {
        if (c == '/' || c == '\\') out.emplace_back();
        else out.back() += c;
    }
    return out;
}

bool safe_name(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ') return false;
    for (const char c : name)
        if (static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"|?*\\/").find(c) != std::string_view::npos) return false;
    const auto stem = lower(name.substr(0, name.find('.')));
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return false;
    return !(stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9');
}

// Where a copy goes below the patch mod: its own path, in the stored letter case where that names the same file.
std::optional<fs::path> patch_destination(const std::string& logical, const std::string& stored) {
    auto parts = segments(logical);
    if (parts.size() < 2 || parts.front() != "data") return {};
    const auto cased = segments(stored);
    if (cased.size() <= parts.size()) {
        // A loose or prefixed entry stores the tail of the logical path.
        const auto skip = parts.size() - cased.size();
        for (std::size_t i = 0; i < cased.size(); ++i)
            if (lower(cased[i]) == parts[skip + i]) parts[skip + i] = cased[i];
    }
    parts.front() = "Data";
    fs::path out;
    for (const auto& part : parts) {
        if (!safe_name(part)) return {};
        out /= path_from_utf8(part);
    }
    return out;
}

bool is_link(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || !fs::exists(status)) return false;
    if (fs::is_symlink(status)) return true;
#ifdef _WIN32
    if (status.type() == fs::file_type::junction) return true;
#endif
    return false;
}

std::optional<std::string> marker_profile(const fs::path& folder) {
    std::ifstream input(folder / path_from_utf8(std::string(kMarker)), std::ios::binary);
    if (!input) return {};
    std::string text(4097, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(input.gcount()));
    if (text.size() > 4096) return {};
    const auto parsed = mods::steam::parse_json(text);
    const auto* profile = parsed ? parsed->string_member("profile") : nullptr;
    if (!profile) return {};
    return *profile;
}

// The profile's patch mod: the folder that carries its marker, else the first free name.
std::optional<fs::path> patch_folder(const fs::path& mods_folder, const std::string& id, const std::string& name) {
    std::vector<fs::path> children;
    std::error_code ec;
    for (fs::directory_iterator it(mods_folder, ec), end; !ec && it != end; it.increment(ec)) children.push_back(it->path());
    std::sort(children.begin(), children.end());
    for (const auto& child : children)
        if (!is_link(child) && marker_profile(child) == id) return child;
    std::string base;
    for (const char c : name)
        base += static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"|?*\\/;").find(c) != std::string_view::npos ? '_' : c;
    while (!base.empty() && (base.back() == ' ' || base.back() == '.')) base.pop_back();
    if (base.size() > 80) {
        base.resize(80);
        while (!base.empty() && (static_cast<unsigned char>(base.back()) & 0x80)) base.pop_back(); // no half characters
    }
    if (!safe_name(base)) base = id;
    base += " patch";
    for (int i = 1; i < 100; ++i) {
        const auto candidate = mods_folder / path_from_utf8(i == 1 ? base : base + ' ' + std::to_string(i));
        std::error_code probe;
        if (!fs::exists(fs::symlink_status(candidate, probe))) return candidate;
    }
    return {};
}

// What one patch.copy created, so a failure leaves nothing behind.
class Written {
public:
    Written() = default;
    Written(const Written&) = delete;
    Written& operator=(const Written&) = delete;
    ~Written() {
        if (kept_) return;
        std::error_code ec;
        for (auto it = created_.rbegin(); it != created_.rend(); ++it) fs::remove(*it, ec);
    }
    bool directories(const fs::path& folder) {
        std::vector<fs::path> missing;
        std::error_code ec;
        auto at = folder;
        while (!at.empty() && !fs::exists(fs::symlink_status(at, ec))) {
            missing.push_back(at);
            at = at.parent_path();
        }
        if (!fs::is_directory(at, ec)) return false;
        for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
            if (!fs::create_directory(*it, ec) || ec) return false;
            created_.push_back(*it);
        }
        return true;
    }
    // Streams one range into a new file; the file appears under its name only when complete.
    bool file(const fs::path& destination, const fs::path& source, std::uint64_t offset, std::uint64_t size) {
        auto partial = destination;
        partial += ".eawr-part";
        std::error_code ec;
        // A part left by a crash is ours (the name is); it must not block the copy for good.
        if (fs::exists(fs::symlink_status(partial, ec))) {
            fs::remove(partial, ec);
            if (fs::exists(fs::symlink_status(partial, ec))) return false;
        }
        created_.push_back(partial);
        {
            std::ifstream input(source, std::ios::binary);
            std::ofstream output(partial, std::ios::binary);
            if (!input || !output) return false;
            input.seekg(static_cast<std::streamoff>(offset));
            std::string buffer;
            while (size) {
                buffer.resize(static_cast<std::size_t>(std::min<std::uint64_t>(size, 1024 * 1024)));
                input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                if (static_cast<std::size_t>(input.gcount()) != buffer.size()) return false;
                output.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                size -= buffer.size();
            }
            output.close();
            if (!output) return false;
        }
        fs::rename(partial, destination, ec);
        if (ec) return false;
        created_.back() = destination;
        return true;
    }
    // A new file with this text; it appears under its name only when complete.
    bool text(const fs::path& destination, const std::string& content) {
        auto partial = destination;
        partial += ".eawr-part";
        created_.push_back(partial);
        {
            std::ofstream output(partial, std::ios::binary | std::ios::trunc);
            output << content;
            output.close();
            if (!output) return false;
        }
        std::error_code ec;
        fs::rename(partial, destination, ec);
        if (ec) return false;
        created_.back() = destination;
        return true;
    }
    void keep() { kept_ = true; }

private:
    std::vector<fs::path> created_;
    bool kept_ = false;
};

// Paths below the mod folder `root` in the letter case of what is there; parts that are not there keep the case given.
// On a case-sensitive disk a second folder Data would hide the mod's own data, and a second spelling of a file stops the load.
class ExistingCase {
public:
    explicit ExistingCase(fs::path root) : root_(std::move(root)) {}
    // `relative` starts with Data. Below its one data folder the mount reads every spelling of a folder, so all are searched.
    fs::path operator()(const fs::path& relative) {
        auto part = relative.begin();
        std::vector<fs::path> found{mods::steam::find_child_ci(root_, path_to_utf8(*part)).value_or(root_ / *part)};
        for (++part; part != relative.end(); ++part) {
            const auto wanted = lower(path_to_utf8(*part));
            std::vector<fs::path> matches;
            for (const auto& folder : found) {
                const auto& names = children(folder);
                if (const auto same = names.find(wanted); same != names.end())
                    matches.insert(matches.end(), same->second.begin(), same->second.end());
            }
            if (matches.empty()) break;
            std::sort(matches.begin(), matches.end()); // the disk lists them in no fixed order
            found = std::move(matches);
        }
        auto out = found.front();
        for (; part != relative.end(); ++part) out /= *part;
        return out;
    }

private:
    using Names = std::map<std::string, std::vector<fs::path>>; // by lower-case name
    // Listed once: a request can name thousands of files of one folder.
    const Names& children(const fs::path& folder) {
        const auto [entry, fresh] = listed_.try_emplace(folder);
        std::error_code ec;
        if (fresh)
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                entry->second[lower(path_to_utf8(it->path().filename()))].push_back(it->path());
        return entry->second;
    }
    fs::path root_;
    std::map<fs::path, Names> listed_;
};

// A file below `root` whatever the letter case of its folders; empty when there is none.
std::optional<fs::path> existing_path(const fs::path& root, const fs::path& relative) {
    const auto file = ExistingCase(root)(relative);
    for (auto at = file; at != root; at = at.parent_path()) if (is_link(at)) return {};
    std::error_code ec;
    return fs::is_regular_file(file, ec) ? std::optional(file) : std::nullopt;
}

} // namespace

Reply method_patches_save(Service& service, const J& params) {
    const auto* profile_id = params.string_member("profile");
    const auto* layer = params.string_member("layer");
    const auto* path = params.string_member("path");
    const auto* name = params.string_member("name");
    const auto* text = params.string_member("text");
    if (!profile_id || !layer || !path || !name || !text) return invalid("profile, layer, path, name and text must be strings");
    if (name->empty() || name->size() > 60 || !safe_name(*name)
        || !std::all_of(name->begin(), name->end(), [](const char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; }))
        return invalid("name must be 1..60 of a-z, 0-9, - and _");
    if (!text->starts_with("<patch>")) return invalid("text must be the patch file of patches.draft");
    auto& model = service.model;
    Reply error;
    const auto profile = records_profile(service, params, error);
    if (!profile) return error;
    if (profile_block_for(model.user_data, *profile_id).blocked())
        return Reply::fail(kProfileLocked, "profile \"" + *profile_id + "\" is running and its mods cannot be changed");
    if (model.game_root.empty()) return invalid("no game folder: call game.find first");
    const auto found = std::find_if(profile->layers.begin(), profile->layers.end(), [&](const auto& one) { return one.key == *layer; });
    if (found == profile->layers.end()) return invalid("that mod is not in the profile");
    // Only a mod in the game's own Mods folder is the author's: Steam and other folders are never written.
    const auto mods_folder = model.discovery.mods_folder.value_or(mods::game_folders(model.game_root).expansion / "Mods");
    const auto root = path_from_utf8(found->root);
    std::error_code ec;
    if (!layer->starts_with("mods:") || is_link(root) || !fs::equivalent(root.parent_path(), mods_folder, ec) || ec)
        return invalid("only a mod in the game's Mods folder can be changed");
    const auto relative = patch_destination(lower(*path), *path);
    if (!relative) return invalid("unsafe file name: " + *path);
    const auto copy = existing_path(root, *relative);
    if (!copy) return invalid("the mod has no copy of that file");
    const auto patch = ExistingCase(root)(fs::path("Data") / "EAWR" / "Patches" / path_from_utf8(*name + ".eawpatch"));
    for (auto at = patch; at != root; at = at.parent_path()) if (is_link(at)) return invalid("the mod holds a link");
    if (fs::is_regular_file(patch, ec)) return invalid("the mod already has a patch with that name");
    // The full copy would hide the patch. It stays the author's: it moves out of Data and is never deleted.
    fs::path aside = root / "Edited copies" / *relative;
    for (int number = 2; fs::exists(fs::symlink_status(aside, ec)); ++number) {
        if (number > 99) return invalid("too many kept copies of that file");
        aside = (root / "Edited copies" / *relative).parent_path()
            / path_from_utf8(path_to_utf8(relative->stem()) + ' ' + std::to_string(number) + path_to_utf8(relative->extension()));
    }
    for (auto at = aside.parent_path(); at != root; at = at.parent_path()) if (is_link(at)) return invalid("the mod holds a link");
    Written written;
    const auto refused = [] { return Reply::fail(kNotWritable, "the mod folder cannot be written; nothing was changed"); };
    if (!written.directories(patch.parent_path()) || !written.text(patch, *text) || !written.directories(aside.parent_path())) return refused();
    fs::rename(*copy, aside, ec);
    if (ec) return refused();
    written.keep();
    return Reply::ok("{\"file\":" + json_quote(path_to_utf8(patch)) + ",\"kept_copy\":" + json_quote(path_to_utf8(aside)) + '}');
}

Reply method_conflicts_overview(Service& service, const J& params) {
    const auto files = service.loadcheck().indexed_files(params, false);
    if (files.error) return *files.error;
    const auto head = ",\"index_version\":" + std::to_string(mods::kFileIndexVersion)
        + ",\"chain_fingerprint\":" + json_quote(files.key);
    if (!files.index)
        return Reply::ok("{\"ready\":false,\"requires_loadcheck\":true" + head + ",\"rows\":[],\"pairs\":[],\"patches\":[]}");
    auto out = "{\"ready\":true,\"requires_loadcheck\":false" + head + ',' + mods::conflict_overview_members(*files.index) + '}';
    if (out.size() + kEnvelope > kLineLimit) return Reply::fail(kInternalError, "conflict overview exceeds the line limit");
    return Reply::ok(std::move(out));
}

Reply method_conflicts_page(Service& service, const J& params) {
    const auto* row = params.string_member("row");
    const auto* section_name = params.string_member("section");
    if (!row || row->empty() || !section_name) return invalid("row and section must be strings");
    mods::ConflictSection section{};
    if (*section_name == "wins") section = mods::ConflictSection::wins;
    else if (*section_name == "loses") section = mods::ConflictSection::loses;
    else if (*section_name == "never_read") section = mods::ConflictSection::never_read;
    else if (*section_name == "no_conflicts") section = mods::ConflictSection::no_conflicts;
    else return invalid("section must be wins, loses, never_read or no_conflicts");
    std::string against;
    if (const auto* value = params.member("against"); value && value->kind != J::Kind::null) {
        if (value->kind != J::Kind::string) return invalid("against must be a string or null");
        against = value->string;
    }
    bool hide_identical = false;
    if (const auto* value = params.member("hide_identical")) {
        if (value->kind != J::Kind::boolean) return invalid("hide_identical must be boolean");
        hide_identical = value->boolean;
    }
    std::uint64_t limit = 500;
    if (!optional_count(params, "limit", 1, 2000, limit)) return invalid("limit must be 1..2000");
    Reply error;
    const auto files = require_index(service, params, true, error);
    if (!files) return error;
    const auto tag = revision_tag(*files);
    const auto question = tag + '\n' + json_quote(*row) + *section_name + '\n' + json_quote(against) + (hide_identical ? "1" : "0");
    const auto cursor = read_cursor(service, params, "conflicts.page:" + *params.string_member("profile"), question);
    if (!cursor) return invalid("unknown or stale cursor");
    const auto& index = *files->index;
    // The pages of one question share one computation.
    auto& model = service.model;
    if (model.conflict_question != question) {
        model.conflict_items = mods::conflict_items(index, *row, section, against, hide_identical);
        model.conflict_question = question;
    }
    const auto& items = model.conflict_items;
    if (cursor->offset > items.size()) return invalid("unknown or stale cursor");
    std::string rows;
    auto end = cursor->offset;
    while (end < items.size() && end - cursor->offset < limit) {
        const auto& item = items[end];
        const auto& path = index.rows[item.path];
        const auto& copy = mods::copy_at(path, item.copy);
        std::string out = "{\"path\":" + json_quote(path.path) + ",\"copy_id\":" + json_quote(copy_id(tag, item.path, item.copy))
            + ",\"size\":" + std::to_string(copy.size) + ",\"archive\":" + or_null(mods::copy_archive_path(copy));
        if (item.other_copy) {
            const auto& other = mods::copy_at(path, *item.other_copy);
            out += ",\"other\":" + json_quote(item.other)
                + ",\"other_copy_id\":" + json_quote(copy_id(tag, item.path, *item.other_copy))
                + ",\"other_size\":" + std::to_string(other.size)
                + ",\"other_archive\":" + or_null(mods::copy_archive_path(other));
        } else {
            out += ",\"other\":null,\"other_copy_id\":null,\"other_size\":null,\"other_archive\":null";
        }
        out += std::string(",\"identical\":") + (item.identical ? "true" : "false");
        if (mods::patched_at(path, item.copy) || (item.other_copy && mods::patched_at(path, *item.other_copy)))
            out += ",\"patches\":" + patches_or_null(path, item.copy) + ",\"other_patches\":"
                + (item.other_copy ? patches_or_null(path, *item.other_copy) : "null") + ",\"partial\":" + (item.partial ? "true" : "false");
        if (section == mods::ConflictSection::never_read)
            out += ",\"reason\":" + json_quote(item.reason) + ",\"cause\":" + or_null(item.cause);
        out += '}';
        if (rows.size() + out.size() + kEnvelope > kLineLimit) break;
        if (!rows.empty()) rows += ',';
        rows += out;
        ++end;
    }
    if (end == cursor->offset && end < items.size()) return Reply::fail(kInternalError, "one conflict row exceeds the page limit");
    auto answer = "{\"total\":" + std::to_string(items.size()) + ",\"next_cursor\":"
        + next_cursor(service, *cursor, end, items.size(), "conflicts") + ",\"items\":[" + rows + "]}";
    if (end >= items.size()) { // the last page: nothing more is asked of this question
        model.conflict_items.clear();
        model.conflict_items.shrink_to_fit();
        model.conflict_question.clear();
    }
    return Reply::ok(std::move(answer));
}

Reply method_copy_list(Service& service, const J& params) {
    const auto* wanted = params.string_member("path");
    if (!wanted || wanted->empty()) return invalid("path must be a logical path");
    auto path = lower(*wanted);
    std::replace(path.begin(), path.end(), '\\', '/');
    Reply error;
    const auto files = require_index(service, params, true, error);
    if (!files) return error;
    const auto& index = *files->index;
    const auto found = std::lower_bound(index.rows.begin(), index.rows.end(), path,
        [](const mods::FileRow& row, const std::string& value) { return row.path < value; });
    if (found == index.rows.end() || found->path != path) return invalid("no copy of that path");
    const auto at = static_cast<std::size_t>(found - index.rows.begin());
    const auto tag = revision_tag(*files);
    const auto view = mods::view_path(*found);
    const auto count = mods::copy_count(*found);
    auto order = mods::search_order(*found);
    const auto mounted_copies = order.size();
    for (std::size_t i = 0; i < found->unmounted.size(); ++i) order.push_back(found->candidates.size() + i);
    std::string out = "{\"path\":" + json_quote(found->path) + ",\"copies\":[";
    for (std::size_t place = 0; place < order.size(); ++place) {
        const auto i = order[place];
        const auto& copy = mods::copy_at(*found, i);
        const bool mounted = place < mounted_copies;
        const bool dead = !mounted || (view.dropped && view.chain.front() == i);
        const std::string reason = !mounted ? copy.unread : dead ? "list" : "";
        const std::string cause = !mounted ? copy.cause : found->list_cause;
        const bool used = !view.chain.empty() && view.chain.front() == i;
        if (place) out += ',';
        out += "{\"copy_id\":" + json_quote(copy_id(tag, at, i)) + ",\"row\":" + json_quote(mods::copy_row(*found, i))
            + ",\"layer\":" + json_quote(copy.layer) + ",\"archive\":" + or_null(mods::copy_archive_path(copy))
            + ",\"size\":" + std::to_string(copy.size)
            + ",\"sha256\":" + (count > 1 && copy.sha256 ? json_quote(*copy.sha256) : "null")
            + ",\"state\":" + json_quote(dead ? "never_read" : used ? "used" : "overridden")
            + ",\"reason\":" + or_null(reason) + ",\"cause\":" + or_null(dead ? cause : std::string{});
        if (const auto* patched = mods::patched_at(*found, i)) {
            out += ",\"patched_by\":[";
            for (const auto& patch : patched->features) out += (out.back() == '[' ? "" : ",") + json_quote(patch.feature);
            out += ']';
        }
        out += '}';
    }
    out += "]}";
    if (out.size() + kEnvelope > kLineLimit) return Reply::fail(kInternalError, "the copies of one path exceed the line limit");
    return Reply::ok(std::move(out));
}

Reply method_copy_read(Service& service, const J& params) {
    const auto* id = params.string_member("copy_id");
    const auto offset = json_count(params.member("offset"));
    const auto length = json_count(params.member("length"));
    if (!id || !offset || !length || *length < 1 || *length > kReadLimit)
        return invalid("copy_id, offset and length (1..524288) are required");
    Reply error;
    const auto files = require_index(service, params, true, error);
    if (!files) return error;
    const auto ref = parse_copy_id(*id, revision_tag(*files), *files->index);
    if (!ref) return invalid("unknown or stale copy id");
    const auto& copy = mods::copy_at(files->index->rows[ref->path], ref->copy);
    const auto start = std::min<std::uint64_t>(*offset, copy.size);
    std::string bytes(static_cast<std::size_t>(std::min<std::uint64_t>(*length, copy.size - start)), '\0');
    if (copy.origin == "patched" && !copy.offset) return invalid("the patched file is too large to show");
    if (copy.origin != "patched" && !copy_file(*files->index, copy)) return invalid("the copy's source changed: run a load check");
    if (!read_copy(*files->index, copy, start, bytes)) return invalid("the copy could not be read");
    return Reply::ok("{\"total\":" + std::to_string(copy.size) + ",\"offset\":" + std::to_string(start)
        + ",\"data\":\"" + base64(bytes) + "\"}");
}

Reply method_copy_strings(Service& service, const J& params) {
    const auto* id = params.string_member("copy_id");
    if (!id) return invalid("copy_id is required");
    std::uint64_t limit = 1000;
    if (!optional_count(params, "limit", 1, 5000, limit)) return invalid("limit must be 1..5000");
    Reply error;
    const auto files = require_index(service, params, true, error);
    if (!files) return error;
    const auto ref = parse_copy_id(*id, revision_tag(*files), *files->index);
    if (!ref) return invalid("unknown or stale copy id");
    const auto cursor = read_cursor(service, params, "copy.strings", *id);
    if (!cursor) return invalid("unknown or stale cursor");
    auto& model = service.model;
    if (model.strings_id != *id) {
        const auto& copy = mods::copy_at(files->index->rows[ref->path], ref->copy);
        if (copy.origin != "patched" && !copy_file(*files->index, copy)) return invalid("the copy's source changed: run a load check");
        if (copy.size > kStringsLimit) return Reply::fail(kUnreadableStrings, "text database is too large");
        std::string bytes(static_cast<std::size_t>(copy.size), '\0');
        if (!read_copy(*files->index, copy, 0, bytes)) return invalid("the copy could not be read");
        auto database = data::ui::load_text_database(std::as_bytes(std::span(bytes.data(), bytes.size())), {});
        if (!database)
            return Reply::fail(kUnreadableStrings, database.error().message, "{\"diagnostics\":[{\"code\":"
                + json_quote(database.error().code) + ",\"message\":" + json_quote(database.error().message) + "}]}");
        auto& entries = database.value().entries;
        std::stable_sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) { return left.key < right.key; });
        model.strings.clear();
        model.strings.reserve(entries.size());
        for (const auto& entry : entries) model.strings.push_back({key_text(entry.key), data::ui::to_utf8(entry.value)});
        model.strings_id = *id;
    }
    const auto total = model.strings.size();
    if (cursor->offset > total) return invalid("unknown or stale cursor");
    std::string rows;
    auto end = cursor->offset;
    while (end < total && end - cursor->offset < limit) {
        const auto out = '[' + json_quote(model.strings[end].first) + ',' + json_quote(model.strings[end].second) + ']';
        if (rows.size() + out.size() + kEnvelope > kLineLimit) break;
        if (!rows.empty()) rows += ',';
        rows += out;
        ++end;
    }
    if (end == cursor->offset && end < total) return Reply::fail(kInternalError, "one string exceeds the page limit");
    auto answer = "{\"total\":" + std::to_string(total) + ",\"rows\":[" + rows + "],\"next_cursor\":"
        + next_cursor(service, *cursor, end, total, "strings") + '}';
    if (end >= total) { // the last page: the decoded table is not kept
        model.strings.clear();
        model.strings.shrink_to_fit();
        model.strings_id.clear();
    }
    return Reply::ok(std::move(answer));
}

Reply method_patch_copy(Service& service, const J& params) {
    const auto* ids = params.member("copy_ids");
    if (!ids || ids->kind != J::Kind::array || ids->array.empty() || ids->array.size() > kPatchLimit)
        return invalid("copy_ids must hold 1..4000 ids");
    bool dry_run = false;
    if (const auto* value = params.member("dry_run")) {
        if (value->kind != J::Kind::boolean) return invalid("dry_run must be boolean");
        dry_run = value->boolean;
    }
    Reply error;
    const auto files = require_index(service, params, false, error);
    if (!files) return error;
    const auto profile = *params.string_member("profile"); // indexed_files validated it.
    auto& model = service.model;
    if (!dry_run && profile_block_for(model.user_data, profile).blocked())
        return Reply::fail(kProfileLocked, "profile \"" + profile + "\" is running and its patch mod cannot be changed");
    if (model.game_root.empty()) return invalid("no game folder: call game.find first");
    const auto mods_folder = model.discovery.mods_folder.value_or(mods::game_folders(model.game_root).expansion / "Mods");
    const auto folder = patch_folder(mods_folder, profile, files->profile_name);
    if (!folder) return invalid("no free name for the patch mod");

    const auto& index = *files->index;
    const auto tag = revision_tag(*files);
    struct Item { fs::path destination, source; std::uint64_t offset{}, size{}; bool archive{}, present{}; const std::string* text{}; };
    std::vector<Item> items;
    std::set<std::size_t> paths;
    ExistingCase existing_case(*folder);
    for (const auto& id : ids->array) {
        if (id.kind != J::Kind::string) return invalid("copy_ids must be strings");
        const auto ref = parse_copy_id(id.string, tag, index);
        if (!ref) return invalid("unknown or stale copy id");
        if (!paths.insert(ref->path).second) return invalid("two copies of one path: " + index.rows[ref->path].path);
        const auto& copy = mods::copy_at(index.rows[ref->path], ref->copy);
        const auto relative = patch_destination(index.rows[ref->path].path, copy.name);
        if (!relative) return invalid("unsafe file name: " + index.rows[ref->path].path);
        Item item;
        item.destination = existing_case(*relative);
        for (auto at = item.destination; at != *folder; at = at.parent_path())
            if (is_link(at)) return invalid("the patch mod holds a link: " + index.rows[ref->path].path);
        std::error_code ec;
        item.present = fs::exists(item.destination, ec);
        item.size = copy.size;
        if (!item.present && copy.origin == "patched") {
            // The file as the game reads it: the full copy goes over the submod's patch and must hold what it says.
            if (!copy.offset) return invalid("the patched file is too large to copy: " + index.rows[ref->path].path);
            item.text = &index.merged[copy.offset - 1];
        } else if (!item.present) {
            const auto source = copy_file(index, copy);
            if (!source) return invalid("a source changed: run a load check");
            item.source = *source;
            item.offset = copy.offset;
            item.archive = copy.origin == "archive";
        }
        items.push_back(std::move(item));
    }

    std::uint64_t copied = 0, bytes = 0, from_archive = 0, already = 0;
    for (const auto& item : items) {
        if (item.present) { ++already; continue; }
        ++copied;
        bytes += item.size;
        if (item.archive) ++from_archive;
    }
    std::error_code probe;
    const bool created = !fs::exists(*folder, probe);
    if (!dry_run) {
        const auto refused = [] { return Reply::fail(kNotWritable, "the game folder cannot be written; nothing was copied"); };
        Written written;
        if (!written.directories(existing_case("Data"))) return refused();
        const auto marker = *folder / path_from_utf8(std::string(kMarker));
        if (!fs::exists(marker, probe)) {
            const auto text = "{\"profile\":" + json_quote(profile) + "}\n";
            auto scratch = marker;
            scratch += ".source";
            {
                std::ofstream output(scratch, std::ios::binary);
                output << text;
                if (!output) return refused();
            }
            const bool placed = written.file(marker, scratch, 0, text.size());
            std::error_code ec;
            fs::remove(scratch, ec);
            if (!placed) return refused();
        }
        for (const auto& item : items) {
            if (item.present) continue;
            if (!written.directories(item.destination.parent_path())
                || !(item.text ? written.text(item.destination, *item.text)
                               : written.file(item.destination, item.source, item.offset, item.size))) return refused();
        }
        written.keep();
        if (created) rescan_catalog(service);
    }

    std::string listed;
    for (std::size_t i = 0; !dry_run && i < items.size() && i < kPathsReported; ++i) {
        if (i) listed += ',';
        listed += json_quote(path_to_utf8(items[i].destination));
    }
    const auto name = path_to_utf8(folder->filename());
    return Reply::ok(std::string("{\"dry_run\":") + (dry_run ? "true" : "false") + ",\"files\":" + std::to_string(copied)
        + ",\"bytes\":" + std::to_string(bytes) + ",\"from_archive\":" + std::to_string(from_archive)
        + ",\"already_there\":" + std::to_string(already) + ",\"folder\":" + json_quote(path_to_utf8(*folder))
        + ",\"mod_layer\":{\"key\":" + json_quote("mods:" + name) + ",\"root\":" + json_quote(path_to_utf8(*folder))
        + "},\"paths\":[" + listed + "]}");
}

} // namespace eawr::mods_service
