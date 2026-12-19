#include "eawr/core/script_profile.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace eawr::core::script_profile {

namespace {

struct Tally {
    std::uint64_t calls{}, total_ns{}, arg_ns{}, call_ns{}, result_ns{}, max_ns{}, arg_units{}, result_units{};
    void add(const Tally& other) noexcept {
        calls += other.calls; total_ns += other.total_ns; arg_ns += other.arg_ns; call_ns += other.call_ns;
        result_ns += other.result_ns; arg_units += other.arg_units; result_units += other.result_units;
        max_ns = std::max(max_ns, other.max_ns);
    }
};
struct Key {
    const std::string* script;
    const std::string* name;
    bool operator==(const Key&) const noexcept = default;
    bool operator<(const Key& other) const noexcept {
        if (script != other.script) return std::less<const void*>()(script, other.script);
        return std::less<const void*>()(name, other.name);
    }
};
struct KeyHash {
    std::size_t operator()(const Key& key) const noexcept {
        return std::hash<const void*>()(key.script) * 1000003U ^ std::hash<const void*>()(key.name);
    }
};
struct Service { std::uint64_t turns{}, total_ns{}, api_ns{}, builtin_ns{}, max_ns{}, loads{}, load_ns{}; };

struct ThreadData {
    std::mutex mutex;
    std::unordered_map<Key, Tally, KeyHash> api;
    std::unordered_map<const std::string*, Service> services;
    std::array<Tally, static_cast<std::size_t>(Builtin::count)> builtins{};
    std::unordered_map<const std::string*, std::array<Tally, static_cast<std::size_t>(Builtin::count)>> script_builtins;
};

struct Registry {
    std::mutex mutex;
    std::vector<std::shared_ptr<ThreadData>> threads;
    std::set<std::string> names; // node-based: element addresses are stable
    std::string path;
    bool exit_hook{};
};
Registry& registry() { static Registry* const value = new Registry(); return *value; }

thread_local const std::string* tls_script = nullptr;
thread_local std::uint64_t tls_api_ns = 0, tls_builtin_ns = 0, tls_units = 0;

ThreadData& thread_data() {
    thread_local std::shared_ptr<ThreadData> mine = [] {
        auto data = std::make_shared<ThreadData>();
        auto& reg = registry();
        const std::lock_guard lock(reg.mutex);
        reg.threads.push_back(data);
        return data;
    }();
    return *mine;
}

constexpr std::array<const char*, static_cast<std::size_t>(Builtin::count)> builtin_names{
    "pairs", "next", "table.foreach", "table.foreachi", "table.sort", "table.insert", "table.remove", "table.concat",
    "tostring", "loadstring"};

void at_exit_report() { write_report(); }

bool initial_enabled() {
#ifdef _MSC_VER
    char* value = nullptr; std::size_t size = 0;
    if (_dupenv_s(&value, &size, "EAWR_SCRIPT_PROFILE") != 0 || value == nullptr) return false;
    const std::string path(value);
    std::free(value);
#else
    const char* value = std::getenv("EAWR_SCRIPT_PROFILE");
    if (value == nullptr) return false;
    const std::string path(value);
#endif
    if (path.empty()) return false;
    set_report_path(path);
    return true;
}

} // namespace

std::atomic<bool> g_enabled{false};
namespace { const bool g_init = [] { g_enabled.store(initial_enabled()); return true; }(); }

const std::string* intern(const std::string_view text) {
    auto& reg = registry();
    const std::lock_guard lock(reg.mutex);
    return &*reg.names.emplace(text).first;
}

void set_current(const std::string* script) noexcept { tls_script = script; }
const std::string* current() noexcept { return tls_script; }

void record_api(const std::string* script, const std::string* api, const std::uint64_t arg_ns, const std::uint64_t call_ns,
                const std::uint64_t result_ns, const std::uint64_t arg_units, const std::uint64_t result_units) {
    const std::uint64_t total = arg_ns + call_ns + result_ns;
    tls_api_ns += total;
    auto& data = thread_data();
    const std::lock_guard lock(data.mutex);
    Tally& row = data.api[Key{script, api}];
    ++row.calls; row.total_ns += total; row.arg_ns += arg_ns; row.call_ns += call_ns; row.result_ns += result_ns;
    row.arg_units += arg_units; row.result_units += result_units; row.max_ns = std::max(row.max_ns, total);
}

void record_builtin(const Builtin which, const std::uint64_t ns, const std::uint64_t units) {
    tls_builtin_ns += ns;
    auto& data = thread_data();
    const std::lock_guard lock(data.mutex);
    Tally& row = data.script_builtins[tls_script][static_cast<std::size_t>(which)];
    ++row.calls; row.total_ns += ns; row.arg_units += units; row.max_ns = std::max(row.max_ns, ns);
}

void record_service(const std::string* script, const std::uint64_t total_ns, const std::uint64_t api_ns, const std::uint64_t builtin_ns) {
    auto& data = thread_data();
    const std::lock_guard lock(data.mutex);
    Service& row = data.services[script];
    ++row.turns; row.total_ns += total_ns; row.api_ns += api_ns; row.builtin_ns += builtin_ns; row.max_ns = std::max(row.max_ns, total_ns);
}

void record_load(const std::string* script, const std::uint64_t ns) {
    auto& data = thread_data();
    const std::lock_guard lock(data.mutex);
    Service& row = data.services[script];
    ++row.loads; row.load_ns += ns;
}

void set_units(const std::uint64_t units) noexcept { tls_units = units; }
std::uint64_t take_units() noexcept { const auto value = tls_units; tls_units = 0; return value; }

void begin_service() noexcept { tls_api_ns = 0; tls_builtin_ns = 0; }
ServiceTotals end_service() noexcept { return {tls_api_ns, tls_builtin_ns}; }

void set_report_path(std::string path) {
    auto& reg = registry();
    const bool on = !path.empty();
    {
        const std::lock_guard lock(reg.mutex);
        reg.path = std::move(path);
        if (on && !reg.exit_hook) { reg.exit_hook = true; std::atexit(at_exit_report); }
    }
    g_enabled.store(on); // an empty path turns the profile off again (tests)
}

namespace {

double ms(const std::uint64_t ns) { return static_cast<double>(ns) / 1.0e6; }
double us(const std::uint64_t ns) { return static_cast<double>(ns) / 1.0e3; }
std::string json_string(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
    }
    return out + "\"";
}

} // namespace

bool write_report() {
    auto& reg = registry();
    std::string path;
    std::vector<std::shared_ptr<ThreadData>> threads;
    {
        const std::lock_guard lock(reg.mutex);
        path = reg.path;
        threads = reg.threads;
    }
    if (path.empty()) return false;
    std::map<Key, Tally> api;
    std::map<const std::string*, Service> services;
    std::map<const std::string*, std::array<Tally, static_cast<std::size_t>(Builtin::count)>> script_builtins;
    for (const auto& thread : threads) {
        const std::lock_guard lock(thread->mutex);
        for (const auto& [key, row] : thread->api) api[key].add(row);
        for (const auto& [script, row] : thread->services) {
            Service& into = services[script];
            into.turns += row.turns; into.total_ns += row.total_ns; into.api_ns += row.api_ns; into.builtin_ns += row.builtin_ns;
            into.max_ns = std::max(into.max_ns, row.max_ns); into.loads += row.loads; into.load_ns += row.load_ns;
        }
        for (const auto& [script, rows] : thread->script_builtins)
            for (std::size_t i = 0; i < rows.size(); ++i) script_builtins[script][i].add(rows[i]);
    }
    const auto name_of = [](const std::string* text) { return text ? *text : std::string("(none)"); };

    std::ostringstream json;
    json << std::fixed << std::setprecision(3);
    json << "{\n  \"schema\": 1,\n  \"scripts\": [";
    std::vector<const std::string*> scripts;
    for (const auto& [script, row] : services) scripts.push_back(script);
    for (const auto& [key, row] : api) if (std::find(scripts.begin(), scripts.end(), key.script) == scripts.end()) scripts.push_back(key.script);
    for (const auto& [script, rows] : script_builtins) if (std::find(scripts.begin(), scripts.end(), script) == scripts.end()) scripts.push_back(script);
    std::sort(scripts.begin(), scripts.end(), [&](const std::string* a, const std::string* b) {
        const auto sa = services.find(a), sb = services.find(b);
        const std::uint64_t ta = sa == services.end() ? 0 : sa->second.total_ns, tb = sb == services.end() ? 0 : sb->second.total_ns;
        return ta != tb ? ta > tb : name_of(a) < name_of(b);
    });
    std::ostringstream text;
    text << std::fixed << std::setprecision(2);
    std::uint64_t grand_total = 0, grand_api = 0, grand_builtin = 0;
    for (const auto script : scripts) { const auto it = services.find(script); if (it != services.end()) { grand_total += it->second.total_ns; grand_api += it->second.api_ns; grand_builtin += it->second.builtin_ns; } }
    text << "Per-script cost (wall ms; service = the instance's service turns; api = host API calls inside; builtin = sandbox pairs/next/table.* inside; lua = the rest)\n";
    text << "ALL scripts: service " << ms(grand_total) << " ms, api " << ms(grand_api) << " ms, builtin " << ms(grand_builtin)
         << " ms, lua " << ms(grand_total - std::min(grand_total, grand_api + grand_builtin)) << " ms\n\n";
    bool first_script = true;
    for (const auto script : scripts) {
        const auto sit = services.find(script);
        const Service svc = sit == services.end() ? Service{} : sit->second;
        const std::uint64_t lua = svc.total_ns - std::min(svc.total_ns, svc.api_ns + svc.builtin_ns);
        json << (first_script ? "\n" : ",\n") << "    {\"script\": " << json_string(name_of(script)) << ", \"turns\": " << svc.turns
             << ", \"service_ms\": " << ms(svc.total_ns) << ", \"api_ms\": " << ms(svc.api_ns) << ", \"builtin_ms\": " << ms(svc.builtin_ns)
             << ", \"lua_ms\": " << ms(lua) << ", \"worst_turn_ms\": " << ms(svc.max_ns) << ", \"loads\": " << svc.loads << ", \"load_ms\": " << ms(svc.load_ns)
             << ", \"api\": [";
        first_script = false;
        text << name_of(script) << ": " << svc.turns << " turns, service " << ms(svc.total_ns) << " ms (mean " << us(svc.turns ? svc.total_ns / svc.turns : 0)
             << " us, worst " << ms(svc.max_ns) << " ms), api " << ms(svc.api_ns) << ", builtin " << ms(svc.builtin_ns) << ", lua " << ms(lua)
             << "; load " << svc.loads << "x " << ms(svc.load_ns) << " ms\n";
        std::vector<std::pair<Key, Tally>> rows;
        for (const auto& [key, row] : api) if (key.script == script) rows.emplace_back(key, row);
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.total_ns > b.second.total_ns; });
        bool first_row = true;
        std::size_t shown = 0;
        for (const auto& [key, row] : rows) {
            json << (first_row ? "\n" : ",\n") << "      {\"call\": " << json_string(name_of(key.name)) << ", \"calls\": " << row.calls
                 << ", \"total_ms\": " << ms(row.total_ns) << ", \"mean_us\": " << us(row.total_ns / std::max<std::uint64_t>(row.calls, 1))
                 << ", \"args_us\": " << us(row.arg_ns) << ", \"binding_ms\": " << ms(row.call_ns) << ", \"results_ms\": " << ms(row.result_ns)
                 << ", \"worst_us\": " << us(row.max_ns) << ", \"arg_units\": " << row.arg_units << ", \"result_units\": " << row.result_units << "}";
            first_row = false;
            if (shown++ < 14)
                text << "    api  " << std::left << std::setw(46) << name_of(key.name) << std::right << std::setw(9) << row.calls << " calls "
                     << std::setw(10) << ms(row.total_ns) << " ms  mean " << std::setw(8) << us(row.total_ns / std::max<std::uint64_t>(row.calls, 1))
                     << " us  (args " << ms(row.arg_ns) << " / binding " << ms(row.call_ns) << " / results " << ms(row.result_ns) << " ms)  units in/out "
                     << row.arg_units << "/" << row.result_units << "\n";
        }
        json << "\n      ], \"builtins\": [";
        const auto bit = script_builtins.find(script);
        bool first_builtin = true;
        if (bit != script_builtins.end()) {
            for (std::size_t i = 0; i < bit->second.size(); ++i) {
                const Tally& row = bit->second[i];
                if (row.calls == 0) continue;
                json << (first_builtin ? "\n" : ",\n") << "      {\"call\": \"" << builtin_names[i] << "\", \"calls\": " << row.calls << ", \"total_ms\": " << ms(row.total_ns)
                     << ", \"mean_us\": " << us(row.total_ns / row.calls) << ", \"worst_us\": " << us(row.max_ns) << ", \"units\": " << row.arg_units << "}";
                first_builtin = false;
                text << "    blt  " << std::left << std::setw(46) << builtin_names[i] << std::right << std::setw(9) << row.calls << " calls "
                     << std::setw(10) << ms(row.total_ns) << " ms  mean " << std::setw(8) << us(row.total_ns / row.calls) << " us  units " << row.arg_units << "\n";
            }
        }
        json << "\n      ]}";
    }
    json << "\n  ],\n  \"apis\": [";
    {
        std::map<std::string, Tally> by_name;
        for (const auto& [key, row] : api) by_name[name_of(key.name)].add(row);
        std::vector<std::pair<std::string, Tally>> rows(by_name.begin(), by_name.end());
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.total_ns > b.second.total_ns; });
        bool first = true;
        text << "\nAll scripts together, by host API call:\n";
        for (const auto& [name, row] : rows) {
            json << (first ? "\n" : ",\n") << "    {\"call\": " << json_string(name) << ", \"calls\": " << row.calls << ", \"total_ms\": " << ms(row.total_ns)
                 << ", \"mean_us\": " << us(row.total_ns / std::max<std::uint64_t>(row.calls, 1)) << ", \"args_ms\": " << ms(row.arg_ns)
                 << ", \"binding_ms\": " << ms(row.call_ns) << ", \"results_ms\": " << ms(row.result_ns) << ", \"worst_us\": " << us(row.max_ns)
                 << ", \"arg_units\": " << row.arg_units << ", \"result_units\": " << row.result_units << "}";
            first = false;
            text << "  " << std::left << std::setw(46) << name << std::right << std::setw(9) << row.calls << " calls " << std::setw(10) << ms(row.total_ns)
                 << " ms  mean " << std::setw(8) << us(row.total_ns / std::max<std::uint64_t>(row.calls, 1)) << " us  args " << ms(row.arg_ns) << " / binding "
                 << ms(row.call_ns) << " / results " << ms(row.result_ns) << " ms  units in/out " << row.arg_units << "/" << row.result_units
                 << "  ns per result unit " << (row.result_units ? row.total_ns / row.result_units : 0) << "\n";
        }
    }
    json << "\n  ]\n}\n";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << json.str();
    }
    std::ofstream out_text(path + ".txt", std::ios::binary | std::ios::trunc);
    if (!out_text) return false;
    out_text << text.str();
    return true;
}

} // namespace eawr::core::script_profile
