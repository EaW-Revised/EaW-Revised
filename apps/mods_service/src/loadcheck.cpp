#include "loadcheck.hpp"
#include "model_methods.hpp"
#include "eawr/mods/profile.hpp"
#include "eawr/mods/fingerprint.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/core/sha256.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <stdexcept>
#include <algorithm>
#include <charconv>
#include <array>
#include <set>
#ifdef _WIN32
#include <windows.h>
#else
#include "posix_child.hpp"
#include <unistd.h>
#endif

namespace eawr::mods_service {
namespace {
namespace fs = std::filesystem;
using J = mods::steam::JsonValue;
using core::json_quote;
// Includes response id, cursor, status and the current chain fingerprint.
constexpr std::size_t kReportEnvelopeBytes = 256;
// A cached index is trusted by its file time only once that time is this far in the past when the file is read.
constexpr auto kStampSettle = std::chrono::milliseconds(100);
std::string encode(const J& v) {
    switch (v.kind) {
    case J::Kind::null: return "null";
    case J::Kind::boolean: return v.boolean ? "true" : "false";
    case J::Kind::number: {
        std::array<char, 64> buffer{};
        const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), v.number);
        if (error != std::errc{}) throw std::runtime_error("cannot encode JSON number");
        return std::string(buffer.data(), end);
    }
    case J::Kind::string: return json_quote(v.string);
    case J::Kind::array: {
        std::string out = "[";
        for (const auto& item : v.array) { if (out.size() > 1) out += ','; out += encode(item); }
        return out + ']';
    }
    case J::Kind::object: {
        std::string out = "{";
        for (std::size_t i = 0; i < v.keys.size(); ++i) {
            if (i) out += ',';
            out += json_quote(v.keys[i]) + ':' + encode(v.values[i]);
        }
        return out + '}';
    }
    }
    return "null";
}
// Every directory we write must resolve beneath the chosen user-data root without redirects.
fs::path safe_folder(const fs::path& root, std::initializer_list<const char*> parts) {
    const auto folder = user_data_folder(root, parts);
    if (folder.empty()) throw std::runtime_error("unsafe user data folder");
    return folder;
}
std::string fingerprint(const mods::Profile& p, const fs::path& game, std::string_view engine) {
    auto result = mods::loadcheck_chain_fingerprint(p, game, engine);
    if (result.empty()) throw std::runtime_error("chain fingerprint unavailable");
    return result;
}
struct Input { mods::Profile profile; fs::path cache; };
std::optional<Input> input(Service& s, const J& params, Reply& error) {
    if (auto fresh = require_fresh_catalog(s)) { error = std::move(*fresh); return {}; }
    const auto* id = params.string_member("profile");
    if (!id) { error = Reply::fail(kInvalidParams, "profile must be an id"); return {}; }
    // Reuse the profile method's path guards and key re-resolution.
    J args; args.kind = J::Kind::object; args.keys = {"id"};
    J value; value.kind = J::Kind::string; value.string = *id; args.values = {value};
    auto loaded = method_profile_load(s, args);
    if (!loaded.error_code.empty()) { error = std::move(loaded); return {}; }
    auto doc = mods::steam::parse_json(loaded.result);
    const auto* p = doc ? doc->member("profile") : nullptr;
    auto parsed = p ? mods::profile_from_json(encode(*p)) : mods::ProfileResult{};
    if (!parsed.profile) { error = Reply::fail(kInvalidParams, "profile unavailable"); return {}; }
    Input out;
    out.profile = std::move(*parsed.profile);
    out.cache = safe_folder(s.model.user_data, {"mods", "cache", "loadcheck"});
    return out;
}
fs::path history_path(const fs::path& cache, std::string_view id) {
    const auto digest = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(id.data()), id.size()));
    return cache / ("last-" + digest + ".json");
}
// The index also depends on the Revised layer, which the chain fingerprint does not cover.
std::string index_name(const std::string& key, const fs::path& revised) {
    if (revised.empty()) return key + ".files";
    const auto tree = mods::tree_fingerprint(revised).tree;
    return key + "-" + tree.substr(0, 16) + ".files";
}
struct History { std::string key; std::uint64_t elapsed{}; };
std::optional<History> read_history(const fs::path& file) {
    // Missing, corrupt or redirected markers are indistinguishable from no run.
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (ec || !fs::is_regular_file(status) || fs::is_symlink(status)) return {};
    std::ifstream stream(file, std::ios::binary);
    if (!stream) return {};
    std::array<char, 257> bytes{};
    stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const auto count = stream.gcount();
    if (count < 0 || count > 256 || (!stream.eof() && stream.fail())) return {};
    const auto parsed = mods::steam::parse_json(std::string_view(bytes.data(), static_cast<std::size_t>(count)));
    const auto* key = parsed ? parsed->string_member("chain_fingerprint") : nullptr;
    if (!key || key->size() != 64 || key->find_first_not_of("0123456789abcdef") != std::string::npos
        || json_count(parsed->member("version")) != 1 || !json_count(parsed->member("elapsed_ms"))) return {};
    return History{*key, *json_count(parsed->member("elapsed_ms"))};
}
std::string timed_report(std::string report, std::uint64_t elapsed) {
    auto value = mods::steam::parse_json(report);
    if (!value) throw std::runtime_error("cannot time invalid report");
    // The service owns timing, even when a helper supplies an extra field.
    for (std::size_t i = 0; i < value->keys.size(); ++i) {
        if (value->keys[i] == "elapsed_ms") {
            value->keys.erase(value->keys.begin() + static_cast<std::ptrdiff_t>(i));
            value->values.erase(value->values.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    report = encode(*value);
    report.pop_back();
    return report + ",\"elapsed_ms\":" + std::to_string(elapsed) + '}';
}
#ifdef _WIN32
std::wstring quote(const fs::path& path) {
    // Windows argv escaping, including backslashes before a closing quote.
    std::wstring out = L"\""; unsigned slashes{};
    for (const auto c : path.native()) {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'"') out.append(slashes * 2 + 1, L'\\'); else out.append(slashes, L'\\');
        slashes = 0; out += c;
    }
    out.append(slashes * 2, L'\\'); return out + L'"';
}
fs::path helper_path() {
    std::wstring path(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    path.resize(count);
    return fs::path(path).parent_path() / "eawr_loadcheck.exe";
}
#else
fs::path helper_path() { return fs::path(posix_child::own_directory()) / "eawr_loadcheck"; }
#endif
// `path` with `suffix` appended to its last name.
fs::path suffixed(fs::path path, const char* suffix) { path += suffix; return path; }
std::string error_line(std::uint64_t id, std::string_view code, std::string_view message) {
    return "{\"id\":" + std::to_string(id) + ",\"error\":{\"code\":" + json_quote(code) + ",\"message\":" + json_quote(message)
        + ",\"data\":{\"error_count\":1,\"warning_count\":0,\"diagnostics\":[{\"code\":" + json_quote(code) + ",\"severity\":\"error\",\"count\":1,\"examples\":[" + json_quote(message) + "]}]}}}";
}
bool valid_report(const J& report) {
    const auto* ok = report.member("ok");
    const auto* rows = report.member("diagnostics");
    const auto* requirements = report.member("requirements");
    const auto errors = json_count(report.member("error_count"));
    const auto warnings = json_count(report.member("warning_count"));
    if (!report.string_member("stage") || !report.string_member("content_code") || !ok || ok->kind != J::Kind::boolean
        || !rows || rows->kind != J::Kind::array || !requirements || requirements->kind != J::Kind::array || !errors || !warnings) return false;
    std::uint64_t error_count{}, warning_count{};
    for (const auto& row : rows->array) {
        const auto* examples = row.member("examples");
        const auto* severity = row.string_member("severity");
        const auto count = json_count(row.member("count"));
        if (!row.string_member("code") || !count || !severity || !examples || examples->kind != J::Kind::array || examples->array.size() > 3) return false;
        if (*severity == "error") { if (*count > *errors - error_count) return false; error_count += *count; }
        else if (*severity == "warning") { if (*count > *warnings - warning_count) return false; warning_count += *count; }
        else if (*severity != "info") return false;
        for (const auto& example : examples->array) if (example.kind != J::Kind::string) return false;
    }
    return error_count == *errors && warning_count == *warnings;
}
std::string index_warning(const std::string& report) {
    auto parsed = mods::steam::parse_json(report);
    if (!parsed) return report;
    const auto warning = mods::steam::parse_json(R"({"code":"EAWR-MODS-SVC-0013","severity":"warning","count":1,"examples":["File index cache unavailable; run a load check to retry"]})");
    for (std::size_t i = 0; i < parsed->keys.size(); ++i) {
        if (parsed->keys[i] == "warning_count") parsed->values[i].number += 1;
        if (parsed->keys[i] == "diagnostics") parsed->values[i].array.push_back(*warning);
    }
    auto encoded = encode(*parsed);
    return encoded.size() <= kLineLimit - kReportEnvelopeBytes ? encoded : report;
}
#ifdef _WIN32
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
struct Attributes {
    std::vector<unsigned char> bytes;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};
// What Cancel ends: the helper's job (Windows) or process group (POSIX).
using JobRef = HANDLE;
void end_job(JobRef job, unsigned code) { TerminateJobObject(job, code); }
void release_job(JobRef& job) { if (job) CloseHandle(job); job = nullptr; }
unsigned long process_id() { return GetCurrentProcessId(); }
// Installs `from` as `to`, replacing it in one step.
bool replace_file(const fs::path& from, const fs::path& to) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}
#else
using JobRef = pid_t;
void end_job(JobRef group, unsigned) { posix_child::kill_group(group); }
void release_job(JobRef& group) { group = 0; }
unsigned long process_id() { return static_cast<unsigned long>(::getpid()); }
bool replace_file(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::rename(from, to, ec);
    return !ec;
}
#endif
}
struct LoadCheck::State {
    std::thread worker;
    std::atomic<bool> running{false}, cancelled{false};
    std::uint64_t request{};
    std::mutex mutex;
    JobRef job{};
    std::string profile_id;
    std::string cached_key;
    fs::file_time_type cached_stamp{};
    std::uintmax_t cached_size{};
    bool cached_settled{};
    std::shared_ptr<const mods::FileIndex> cached_index;
    // Request thread only.
    std::string reuse_profile;
    std::chrono::steady_clock::time_point reuse_at;
    std::optional<IndexedFiles> reuse;
};
LoadCheck::LoadCheck(Service& s) : state_(std::make_unique<State>()), service_(s) {}
LoadCheck::~LoadCheck() { stop(); }
void LoadCheck::stop() {
    { std::lock_guard lock(state_->mutex); if (state_->running) state_->cancelled = true; if (state_->job) end_job(state_->job, 9); }
    if (state_->worker.joinable()) state_->worker.join();
}
void LoadCheck::forget_profile(const std::string_view id) {
    std::lock_guard lock(state_->mutex);
    // Deletion cannot race a completed worker into recreating the marker.
    if (state_->running && state_->profile_id == id) {
        state_->cancelled = true;
        if (state_->job) end_job(state_->job, 9);
    }
    const auto cache = safe_folder(service_.model.user_data, {"mods", "cache", "loadcheck"});
    std::error_code ec;
    fs::remove(history_path(cache, id), ec);
    if (ec) throw std::runtime_error("cannot remove load check history");
}
std::optional<Reply> LoadCheck::start(std::uint64_t id, const J& params) {
    if (state_->running) return Reply::fail(kBusy, "a load check is already running");
    if (!emit) return Reply::fail(kInternalError, "load check output unavailable");
    if (state_->worker.joinable()) state_->worker.join();
    Reply error;
    auto prepared = input(service_, params, error);
    if (!prepared) return error;
    const auto game = service_.model.game_root;
    const auto user = service_.model.user_data;
    const auto build = service_.info().engine_build;
    const auto revised = revised_layer_root(service_.model);
    const auto game_files = game_file_arguments(service_.model, prepared->profile);
    state_->profile_id = prepared->profile.id;
    state_->cancelled = false; state_->request = id; state_->running = true;
    state_->worker = std::thread([this, id, prepared = std::move(*prepared), game, user, build, revised, game_files] {
        std::string response;
        fs::path scratch, files_path;
        try {
            const auto key = fingerprint(prepared.profile, game, build);
            // The profile snapshot contains the same resolved roots the service showed.
            scratch = prepared.cache / ("running-" + std::to_string(process_id()) + ".json");
            const auto report_path = suffixed(scratch, ".report");
            const auto marker_path = suffixed(scratch, ".last");
            files_path = suffixed(scratch, ".files");
            if (fs::exists(scratch) || fs::exists(report_path) || fs::exists(files_path) || fs::exists(marker_path)) throw std::runtime_error("load check scratch already exists");
            { std::ofstream snapshot(scratch, std::ios::binary); snapshot << mods::profile_to_json(prepared.profile); if (!snapshot) throw std::runtime_error("cannot write profile snapshot"); }
#ifdef _WIN32
            Handle read, write, sink, job, process, thread;
            SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
            if (!CreatePipe(&read.value, &write.value, &security, 0) || !SetHandleInformation(read.value, HANDLE_FLAG_INHERIT, 0)) throw std::runtime_error("cannot create helper pipe");
            sink.value = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (sink.value == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open helper log sink");
            job.value = CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) throw std::runtime_error("cannot create helper job");
            Attributes attributes;
            SIZE_T attribute_bytes{};
            InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_bytes);
            attributes.bytes.resize(attribute_bytes);
            const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.bytes.data());
            if (!InitializeProcThreadAttributeList(list, 1, 0, &attribute_bytes)) throw std::runtime_error("cannot initialize helper handles");
            attributes.list = list;
            std::array<HANDLE, 2> inherited{write.value, sink.value}; // Only stdout's write end and the NUL sink.
            if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), sizeof(inherited), nullptr, nullptr)) throw std::runtime_error("cannot restrict helper handles");
            STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup); startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            startup.StartupInfo.hStdOutput = write.value; startup.StartupInfo.hStdError = sink.value; startup.StartupInfo.hStdInput = sink.value;
            startup.lpAttributeList = list;
            PROCESS_INFORMATION child{};
            const auto helper = executable.empty() ? helper_path() : executable;
            auto command = quote(helper) + L" " + quote(scratch) + L" " + quote(user) + L" " + quote(report_path) + L" " + quote(game)
                + L" " + quote(mods::steam::path_from_utf8(key)) + L" " + quote(files_path);
            if (!revised.empty()) command += L" " + quote(revised);
            for (const auto& argument : game_files) command += L" " + quote(argument);
            const auto started = std::chrono::steady_clock::now();
            if (!CreateProcessW(helper.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &child)) throw std::runtime_error("cannot start load check helper");
            process.value = child.hProcess; thread.value = child.hThread;
            if (!AssignProcessToJobObject(job.value, process.value)) { TerminateProcess(process.value, 3); throw std::runtime_error("cannot contain load check helper"); }
            { std::lock_guard lock(state_->mutex);
                if (!DuplicateHandle(GetCurrentProcess(), job.value, GetCurrentProcess(), &state_->job, 0, FALSE, DUPLICATE_SAME_ACCESS)) throw std::runtime_error("cannot retain helper job");
                if (state_->cancelled) TerminateJobObject(job.value, 9); else ResumeThread(thread.value);
            }
            CloseHandle(write.value); write.value = nullptr;
#else
            const auto helper = executable.empty() ? helper_path() : executable;
            const auto started = std::chrono::steady_clock::now();
            std::vector<std::string> arguments{scratch.string(), user.string(), report_path.string(), game.string(), key,
                files_path.string()};
            if (!revised.empty()) arguments.push_back(revised.string());
            for (const auto& argument : game_files) arguments.push_back(argument.string());
            auto child = posix_child::spawn(helper.string(), arguments, false);
            { std::lock_guard lock(state_->mutex);
                state_->job = child.pid;
                if (state_->cancelled) posix_child::kill_group(child.pid);
            }
#endif
            std::string line, report;
            bool invalid = false;
            const auto consume = [&](const char* bytes, std::size_t got) {
                for (std::size_t i = 0; i < got; ++i) {
                    if (bytes[i] != '\n') { if (line.size() < kLineLimit) line += bytes[i]; else invalid = true; continue; }
                    const auto message = mods::steam::parse_json(line);
                    if (!message || message->kind != J::Kind::object) invalid = true;
                    else if (const auto* final = message->member("report"); final && final->kind == J::Kind::object && valid_report(*final) && report.empty()) report = encode(*final);
                    else if (message->string_member("stage") && json_count(message->member("done")) && json_count(message->member("total"))) {
                        const auto event = "{\"event\":\"loadcheck.progress\",\"id\":" + std::to_string(id) + ",\"data\":" + encode(*message) + '}';
                        if (event.size() > kLineLimit) invalid = true;
                        else if (!state_->cancelled) emit(event);
                    } else invalid = true;
                    line.clear();
                }
            };
            char bytes[4096];
#ifdef _WIN32
            DWORD got{};
            while (ReadFile(read.value, bytes, sizeof(bytes), &got, nullptr) && got) {
                consume(bytes, got);
                if (invalid) { TerminateJobObject(job.value, 3); break; }
            }
            WaitForSingleObject(process.value, INFINITE);
            const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count());
            DWORD exit{}; GetExitCodeProcess(process.value, &exit);
#else
            while (const auto got = posix_child::read_some(child.output, bytes, sizeof(bytes))) {
                consume(bytes, got);
                if (invalid) { posix_child::kill_group(child.pid); break; }
            }
            posix_child::close_fd(child.output);
            const int exit = posix_child::wait_exit(child.pid);
            const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count());
#endif
            { std::lock_guard lock(state_->mutex); release_job(state_->job); }
            if (state_->cancelled) response = error_line(id, kCancelled, "load check cancelled");
            else if (exit != 0 || invalid || !line.empty() || report.empty()) throw std::runtime_error("load check helper failed or returned an invalid report");
            else {
                report = timed_report(std::move(report), elapsed);
                if (report.size() > kLineLimit - kReportEnvelopeBytes) throw std::runtime_error("load check report exceeded the line limit");
                const auto final_key = fingerprint(prepared.profile, game, build);
                if (key != final_key) throw std::runtime_error("chain changed during load check");
                std::lock_guard commit(state_->mutex);
                if (state_->cancelled) throw std::runtime_error("load check cancelled");
                const auto files_cache = prepared.cache / index_name(key, revised);
                bool installed_index = false;
                try {
                    if (fs::exists(files_path)) {
                        if (fs::is_symlink(fs::symlink_status(files_path))) throw std::runtime_error("unsafe file index scratch");
                        std::ifstream index_stream(files_path, std::ios::binary);
                        if (!mods::read_file_index(index_stream, key)) throw std::runtime_error("invalid file index from helper");
                        index_stream.close();
                        if (fs::is_symlink(fs::symlink_status(files_cache))) throw std::runtime_error("unsafe file index cache");
                        if (!replace_file(files_path, files_cache))
                            throw std::runtime_error("cannot install file index cache");
                        installed_index = true;
                    }
                } catch (const std::exception&) {
                    report = index_warning(report);
                }
                // A failed rebuild must not leave a previous same-key index looking current.
                if (!installed_index) { std::error_code ec; fs::remove(files_cache, ec); }
                const auto cache = prepared.cache / (key + ".json");
                if (fs::is_symlink(fs::symlink_status(cache))) throw std::runtime_error("unsafe cache file");
                // The helper's report file is private scratch; install the validated stdout report atomically.
                { std::ofstream file(report_path, std::ios::binary | std::ios::trunc); file << report; if (!file) throw std::runtime_error("cannot cache report"); }
                if (!replace_file(report_path, cache)) throw std::runtime_error("cannot install cached report");
                const auto marker = history_path(prepared.cache, prepared.profile.id);
                if (fs::is_symlink(fs::symlink_status(marker))) throw std::runtime_error("unsafe history file");
                { std::ofstream file(marker_path, std::ios::binary | std::ios::trunc);
                  file << "{\"version\":1,\"chain_fingerprint\":" << json_quote(key) << ",\"elapsed_ms\":" << elapsed << '}';
                  if (!file) throw std::runtime_error("cannot cache history"); }
                if (!replace_file(marker_path, marker))
                    throw std::runtime_error("cannot install load check history");
                response = "{\"id\":" + std::to_string(id) + ",\"result\":{\"report\":" + report + "}}";
                state_->running = false;
            }
            std::error_code ec; fs::remove(report_path, ec);
        } catch (const std::exception& e) {
            { std::lock_guard lock(state_->mutex); release_job(state_->job); }
            response = error_line(id, state_->cancelled ? kCancelled : kInternalError, state_->cancelled ? "load check cancelled" : e.what());
        }
        if (!scratch.empty()) { std::error_code ec; fs::remove(scratch, ec); fs::remove(suffixed(scratch, ".report"), ec); fs::remove(suffixed(scratch, ".last"), ec); }
        { std::lock_guard lock(state_->mutex);
            if (state_->cancelled) response = error_line(id, kCancelled, "load check cancelled");
            { std::error_code ec; if (!files_path.empty()) fs::remove(files_path, ec); }
            state_->running = false;
        }
        emit(std::move(response));
    });
    return {};
}
void LoadCheck::invalidate_reuse() { state_->reuse.reset(); }
LoadCheck::IndexedFiles LoadCheck::indexed_files(const J& params, const bool reuse) {
    const auto* wanted = params.string_member("profile");
    if (reuse && wanted && state_->reuse && state_->reuse_profile == *wanted
        && std::chrono::steady_clock::now() - state_->reuse_at < std::chrono::seconds(2)) return *state_->reuse;
    IndexedFiles result;
    Reply error;
    auto prepared = input(service_, params, error);
    if (!prepared) { result.error = std::move(error); return result; }
    try {
        result.key = fingerprint(prepared->profile, service_.model.game_root, service_.info().engine_build);
        result.profile_name = prepared->profile.name;
        const auto cache = prepared->cache / index_name(result.key, revised_layer_root(service_.model));
        std::error_code ec;
        const auto status = fs::symlink_status(cache, ec);
        if (ec || !fs::is_regular_file(status) || fs::is_symlink(status)) return result;
        const auto stamp = fs::last_write_time(cache, ec);
        if (ec) return result;
        const auto size = fs::file_size(cache, ec);
        if (ec) return result;
        // libc++ counts file time in __int128, which std::to_string has no overload for.
        const auto stamp_ticks = static_cast<long long>(stamp.time_since_epoch().count());
        result.revision = std::to_string(stamp_ticks) + ':' + std::to_string(size);
        if (!state_->cached_settled || state_->cached_key != result.key || state_->cached_stamp != stamp || state_->cached_size != size) {
            // Taken before the read: file times only advance with the system clock tick (up to about 16 ms on
            // Windows), so a same-size rewrite this soon after the stamp could keep it. Read such a file again next time.
            const bool settled = fs::file_time_type::clock::now() - stamp > kStampSettle;
            std::ifstream bytes(cache, std::ios::binary);
            auto index = mods::read_file_index(bytes, result.key);
            state_->cached_index = index ? std::make_shared<mods::FileIndex>(std::move(*index)) : nullptr;
            state_->cached_key = result.key;
            state_->cached_stamp = stamp;
            state_->cached_size = size;
            state_->cached_settled = settled;
        }
        result.index = state_->cached_index;
        if (result.index && wanted) {
            state_->reuse = result;
            state_->reuse_profile = *wanted;
            state_->reuse_at = std::chrono::steady_clock::now();
        }
    } catch (const std::exception&) {
        // Changed/incomplete roots or invalid caches need a fresh load check, never an implicit asset scan.
    }
    return result;
}
Reply LoadCheck::cancel(const J& params) {
    const auto request = json_count(params.member("request"));
    if (!request) return Reply::fail(kInvalidParams, "request must be an id");
    std::lock_guard lock(state_->mutex);
    const bool active = state_->running && state_->request == *request;
    if (active) {
        state_->cancelled = true;
        if (state_->job) end_job(state_->job, 9);
    }
    return Reply::ok(active ? "{\"cancelled\":true}" : "{\"cancelled\":false}");
}
Reply LoadCheck::result(const J& params) {
    Reply error; auto prepared = input(service_, params, error); if (!prepared) return error;
    const auto key = fingerprint(prepared->profile, service_.model.game_root, service_.info().engine_build);
    const auto completed = read_history(history_path(prepared->cache, prepared->profile.id));
    const auto unavailable = [&](std::string_view status) {
        return Reply::ok("{\"report\":null,\"next_cursor\":null,\"status\":" + json_quote(status)
            + ",\"chain_fingerprint\":" + json_quote(key) + '}');
    };
    if (!completed) return unavailable("not_run");
    if (completed->key != key) return unavailable("out_of_date");
    const auto file = prepared->cache / (key + ".json");
    if (fs::is_symlink(fs::symlink_status(file))) return Reply::fail(kInvalidParams, "unsafe cache file");
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream) return unavailable("out_of_date");
    if (stream.tellg() < 0 || stream.tellg() > static_cast<std::streamoff>(kLineLimit)) return Reply::fail(kInternalError, "invalid cached report");
    stream.seekg(0); std::string text((std::istreambuf_iterator<char>(stream)), {});
    auto report = mods::steam::parse_json(text);
    if (!report || report->kind != J::Kind::object || !valid_report(*report)) return Reply::fail(kInternalError, "invalid cached report");
    report = mods::steam::parse_json(timed_report(std::move(text), completed->elapsed));
    auto* diagnostics = const_cast<J*>(report->member("diagnostics"));
    std::size_t offset{};
    if (const auto* cursor = params.member("cursor"); cursor && cursor->kind != J::Kind::null) {
        if (cursor->kind != J::Kind::string) return Reply::fail(kInvalidParams, "invalid cursor");
        const auto found = service_.model.pages.find(cursor->string);
        if (found == service_.model.pages.end() || found->second.method != "loadcheck.result:" + key) return Reply::fail(kInvalidParams, "stale cursor");
        offset = found->second.offset;
    }
    std::size_t limit = 100;
    if (const auto* v = params.member("limit")) { const auto count = json_count(v); if (!count || *count < 1 || *count > 500) return Reply::fail(kInvalidParams, "limit must be 1..500"); limit = static_cast<std::size_t>(*count); }
    if (offset > diagnostics->array.size()) return Reply::fail(kInvalidParams, "stale cursor");
    const auto end = std::min(offset + limit, diagnostics->array.size());
    std::string next = "null";
    if (end < diagnostics->array.size()) {
        const auto token = "lc-" + std::to_string(++service_.model.sequence);
        service_.model.pages[token] = {"loadcheck.result:" + key, {}, end}; next = json_quote(token);
    }
    diagnostics->array = std::vector<J>(diagnostics->array.begin() + static_cast<std::ptrdiff_t>(offset), diagnostics->array.begin() + static_cast<std::ptrdiff_t>(end));
    return Reply::ok("{\"report\":" + encode(*report) + ",\"next_cursor\":" + next
        + ",\"status\":\"current\",\"chain_fingerprint\":" + json_quote(key) + '}');
}

Reply method_loadnotes_read(Service& service, const J& params) {
    Reply error;
    std::string key;
    std::string identity;
    std::optional<Input> prepared;
    const auto* chain = params.string_member("chain_fingerprint");
    if (params.member("profile") && params.member("chain_fingerprint"))
        return Reply::fail(kInvalidParams, "choose profile or chain_fingerprint");
    if (params.member("chain_fingerprint")) {
        if (!chain || chain->size() != 64 || chain->find_first_not_of("0123456789abcdef") != std::string::npos)
            return Reply::fail(kInvalidParams, "invalid chain fingerprint");
        key = *chain;
        identity = "chain:" + key;
    } else {
        prepared = input(service, params, error);
        if (!prepared) return error;
        key = mods::loadcheck_chain_fingerprint(prepared->profile, service.model.game_root, service.info().engine_build);
        identity = prepared->profile.id;
    }
    const auto cache = prepared ? prepared->cache : safe_folder(service.model.user_data, {"mods", "cache", "loadcheck"});
    const auto digest = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(identity.data()), identity.size()));
    const auto folder = cache / ("last-" + digest);
    const auto file = folder / "load-notes.json";
    std::error_code ec;
    for (const auto& path : {folder, file}) {
        const auto status = fs::symlink_status(path, ec);
        if (ec == std::errc::no_such_file_or_directory || status.type() == fs::file_type::not_found)
            return Reply::ok("{\"report\":null,\"current_chain_fingerprint\":" + json_quote(key) + '}');
        if (ec || fs::is_symlink(status) || fs::weakly_canonical(path, ec) != path || ec)
            return Reply::fail(kInvalidParams, "unsafe load notes path");
    }
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream || stream.tellg() < 0 || stream.tellg() > 512 * 1024)
        return Reply::fail(kInvalidLoadNotes, "invalid load notes");
    stream.seekg(0);
    std::string text((std::istreambuf_iterator<char>(stream)), {});
    auto doc = mods::steam::parse_json(text);
    const auto bad = [] { return Reply::fail(kInvalidLoadNotes, "invalid load notes"); };
    const auto unique_keys = [](const auto& self, const J& v) -> bool {
        if (v.kind == J::Kind::object) {
            std::set<std::string> keys;
            for (std::size_t i = 0; i < v.keys.size(); ++i)
                if (!keys.insert(v.keys[i]).second || !self(self, v.values[i])) return false;
        } else if (v.kind == J::Kind::array) {
            for (const auto& item : v.array) if (!self(self, item)) return false;
        }
        return true;
    };
    if (!doc || !unique_keys(unique_keys, *doc) || doc->kind != J::Kind::object || json_count(doc->member("schema_version")) != 1
        || !doc->string_member("chain_fingerprint") || !doc->string_member("game_version")
        || !doc->string_member("written_at")) return bad();
    const auto* profile_id = doc->member("profile_id");
    if (!profile_id || (prepared ? (profile_id->kind != J::Kind::string || profile_id->string != identity)
                                : (profile_id->kind != J::Kind::null || *doc->string_member("chain_fingerprint") != key))) return bad();
    const auto* groups = doc->member("groups");
    const auto* truncated = doc->member("truncated");
    const auto* totals = doc->member("totals");
    auto valid_totals = [](const J* v) { return v && v->kind == J::Kind::object && json_count(v->member("A")) && json_count(v->member("B")) && json_count(v->member("C")); };
    auto valid_layer = [](const J* v) { return v && v->kind == J::Kind::object && v->string_member("mod_id") && v->member("chain_position") && (v->member("chain_position")->kind == J::Kind::null || json_count(v->member("chain_position"))); };
    if (!groups || groups->kind != J::Kind::array || !truncated || truncated->kind != J::Kind::boolean || !valid_totals(totals)) return bad();
    for (const auto& group : groups->array) {
        const auto* notes = group.member("notes");
        const auto* gt = group.member("truncated");
        if (group.kind != J::Kind::object || !valid_layer(group.member("layer")) || !group.string_member("file")
            || !valid_totals(group.member("totals")) || !gt || gt->kind != J::Kind::boolean || !notes || notes->kind != J::Kind::array) return bad();
        for (const auto& row : notes->array) {
            if (row.kind != J::Kind::object || !valid_layer(row.member("layer"))) return bad();
            for (const auto* field : {"code", "class", "file", "object", "tag", "authored_value", "action", "effective_value", "retail", "phase", "diagnostic_code", "message"})
                if (!row.string_member(field)) return bad();
            const auto& category = *row.string_member("class");
            const auto& action = *row.string_member("action");
            const auto& phase = *row.string_member("phase");
            if ((category != "A" && category != "B" && category != "C")
                || (action != "refused" && action != "accepted" && action != "default_used" && action != "clamped"
                    && action != "skipped_object" && action != "skipped_placement" && action != "runtime_degraded")
                || (phase != "load" && phase != "runtime")) return bad();
            const auto* line = row.member("line");
            if (!line || (line->kind != J::Kind::null && !json_count(line))) return bad();
        }
    }
    const auto report = encode(*doc);
    if (report.size() > kLineLimit - kReportEnvelopeBytes) return bad();
    return Reply::ok("{\"report\":" + report + ",\"current_chain_fingerprint\":" + json_quote(key) + '}');
}

Reply method_loadcheck_start(Service&, const J&) { return Reply::fail(kInternalError, "start dispatch unavailable"); }
Reply method_loadcheck_cancel(Service& s, const J& p) { return s.loadcheck().cancel(p); }
Reply method_loadcheck_result(Service& s, const J& p) { return s.loadcheck().result(p); }
}
