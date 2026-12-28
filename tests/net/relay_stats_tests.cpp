// Contracts of the relay's daily statistics: what is counted, the UTC day change, restarts, the memory bound, retention, and
// that no address reaches a file or a report. No sockets and no wall time: both clocks are the test's.
#include "../support/check.hpp"
#include "relay_stats.hpp"
#include "relay_tls.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace eawr::net::relay;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Wall = std::chrono::system_clock::time_point;
using Day = std::chrono::sys_days;
void expect(bool condition, const char* reason) {
    if (!condition) eawr::testing::require(condition, reason);
}
constexpr Day day_one{std::chrono::year{2026} / 12 / 23};
constexpr std::chrono::days one_day{1};
Wall wall;
RelayStatistics::Time steady;
std::vector<std::string> warnings;
std::set<std::array<std::uint8_t, 32>> keys;
std::uint8_t next_key{};
bool random_works{true};
bool counted_random(std::array<std::uint8_t, 32>& key) {
    if (!random_works) return false;
    key.fill(++next_key); keys.insert(key); return true;
}
std::string slurp(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}
void put(const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }
fs::path file(const fs::path& directory, Day day) { return directory / ("relay-stats-" + day_text(day) + ".json"); }
struct Folder {
    fs::path path;
    explicit Folder(const fs::path& root) {
        const auto name = random_code(); expect(name.has_value(), "Folder name");
        path = root / name.value(); fs::create_directories(path);
        wall = Wall{day_one} + 12h; steady = {}; warnings.clear(); random_works = true;
    }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
    RelayStatistics open() const {
        return RelayStatistics(path.string(), [] { return wall; }, [](const eawr::core::Diagnostic& d) { warnings.push_back(d.code); }, steady, counted_random);
    }
};
DayStatistics day(const Folder& folder, Day date) {
    const auto found = read_day(folder.path.string(), date);
    expect(found.has_value(), "The day's file is readable"); return *found;
}

void unique_addresses() {
    UniqueAddresses unique(counted_random);
    expect(!unique.count(), "Nothing is counted before there is a key");
    unique.renew();
    for (int round = 0; round < 3; ++round) for (const auto* address : {"198.51.100.1", "198.51.100.2", "2001:db8::/64"}) unique.add(address);
    expect(unique.count() == 3U, "An address counts once");
    unique.renew();
    expect(unique.count() == 0U, "A new key starts from nothing");
    unique.add("198.51.100.1");
    expect(unique.count() == 1U && !unique.full(), "...and counts the address again");
    for (std::size_t i = 0; i < UniqueAddresses::limit + 500; ++i) unique.add("flood-" + std::to_string(i));
    expect(unique.count() == UniqueAddresses::limit && unique.full(), "Memory is bounded and the count says that it stopped");
    unique.renew();
    expect(unique.count() == 0U && !unique.full(), "The bound is per day");
    random_works = false; unique.renew(); unique.add("198.51.100.1");
    expect(!unique.count(), "Without secure randomness the number is unknown, never a weaker hash");
    random_works = true;
    UniqueAddresses real; real.renew(); real.add("198.51.100.1"); real.add("198.51.100.1"); real.add("198.51.100.2");
    expect(real.count() == 2U, "The system generator and hash work");
}

void counting_and_midnight(const fs::path& root) {
    Folder folder(root);
    RelayTotals totals;
    {
        auto statistics = folder.open();
        expect(day(folder, day_one).complete == false, "The file exists from the start");
        const auto first_period = statistics.period();
        statistics.seen("198.51.100.1"); statistics.seen("198.51.100.2"); statistics.seen("198.51.100.1");
        totals = {2, 1, 5, 1, 3, 2, 1000};
        statistics.update(totals, 7, 2, steady);
        statistics.update(totals, 4, 1, steady);
        expect(day(folder, day_one).totals.rooms == 0, "Not every change is written");
        steady += 5min; statistics.update(totals, 4, 1, steady);
        auto s = day(folder, day_one);
        expect(s.totals.rooms == 2 && s.totals.matches == 1 && s.totals.joins == 5 && s.totals.reconnects == 1 && s.totals.invitations == 3
            && s.totals.invitations_joined == 2 && s.totals.signal_bytes == 1000, "Counts after five minutes");
        expect(s.peak_connections == 7 && s.peak_rooms == 2, "The highest moment stays");
        expect(s.unique_min == 2U && s.unique_max == 2U && s.restarts == 0 && !s.complete, "Two addresses so far");

        const auto used = keys.size();
        wall = Wall{day_one} + 24h - 1ms; statistics.update(totals, 4, 1, steady);
        expect(statistics.period() == first_period, "The day lasts until midnight UTC");
        ++totals.joins;
        wall += 1ms; statistics.update(totals, 3, 1, steady);
        expect(statistics.period() == first_period + 1 && keys.size() == used + 1, "Midnight UTC makes a new key");
        s = day(folder, day_one);
        expect(s.complete && s.totals.joins == 6 && s.unique_min == 2U, "The old day is closed with everything up to midnight");
        s = day(folder, day_one + one_day);
        expect(s.totals.joins == 0 && s.unique_min == 0U, "The new day starts from zero");
        statistics.seen("198.51.100.1"); ++totals.rooms;
        statistics.update(totals, 3, 2, steady);
    }
    const auto s = day(folder, day_one + one_day);
    expect(s.totals.rooms == 1 && s.totals.joins == 0 && s.unique_min == 1U && s.unique_max == 1U && !s.complete, "A clean stop writes the day so far");
    expect(s.peak_connections == 3 && s.peak_rooms == 2, "What is open at midnight counts in the new day's peak");
    expect(warnings.empty(), "Nothing to warn about");
    for (const auto& entry : fs::directory_iterator(folder.path))
        for (const auto* secret : {"198.51", "2001:db8"})
            expect(slurp(entry.path()).find(secret) == std::string::npos && entry.path().string().find(secret) == std::string::npos, "No address in any file");
    expect(std::distance(fs::directory_iterator(folder.path), fs::directory_iterator{}) == 2, "Two day files and nothing else");
}

void restart_within_a_day(const fs::path& root) {
    Folder folder(root);
    {
        auto statistics = folder.open();
        for (const auto* address : {"a", "b", "c"}) statistics.seen(address);
        statistics.update({4, 2, 6, 0, 0, 0, 10}, 9, 3, steady);
    }
    {
        auto statistics = folder.open();
        statistics.seen("a"); statistics.seen("d");
        statistics.update({1, 1, 1, 0, 0, 0, 5}, 5, 4, steady);
    }
    auto s = day(folder, day_one);
    expect(s.restarts == 1 && s.totals.rooms == 5 && s.totals.matches == 3 && s.totals.joins == 7 && s.totals.signal_bytes == 15, "Counts add up over a restart");
    expect(s.peak_connections == 9 && s.peak_rooms == 4, "The higher peak stays");
    expect(s.unique_min == 3U && s.unique_max == 5U, "Addresses of two keys cannot be compared: a range");
    random_works = false;
    { auto statistics = folder.open(); statistics.seen("a"); }
    s = day(folder, day_one);
    expect(s.restarts == 2 && !s.unique_min && !s.unique_max && s.totals.rooms == 5, "Unknown stays unknown and the other counts go on");
    random_works = true;
    put(file(folder.path, day_one), "{ broken");
    { auto statistics = folder.open(); }
    expect(warnings == std::vector<std::string>{"EAWR-NET-1560"} && day(folder, day_one).restarts == 0, "A damaged file is reported and counted from zero");
}

void clock_and_failures(const fs::path& root) {
    Folder folder(root);
    {
        auto statistics = folder.open();
        statistics.update({1, 0, 0, 0, 0, 0, 0}, 1, 1, steady);
        wall += 48h; statistics.update({2, 0, 0, 0, 0, 0, 0}, 1, 1, steady);
        wall -= 48h; statistics.update({3, 0, 0, 0, 0, 0, 0}, 1, 1, steady);
        statistics.update({5, 0, 0, 0, 0, 0, 0}, 1, 1, steady);
    }
    auto s = day(folder, day_one);
    expect(s.totals.rooms == 4 && s.restarts == 1, "A clock set back continues the earlier day under a new key");
    expect(day(folder, day_one + 2 * one_day).totals.rooms == 1, "...and leaves the other day as it was");
    expect(!read_day(folder.path.string(), day_one + one_day), "A day the service did not see has no file");

    warnings.clear();
    const auto missing = folder.path / "missing";
    {
        RelayStatistics statistics(missing.string(), [] { return wall; }, [](const eawr::core::Diagnostic& d) { warnings.push_back(d.code + d.message); }, steady, counted_random);
        for (int i = 0; i < 4; ++i) { steady += 5min; statistics.update({}, 1, 1, steady); }
        expect(warnings.size() == 1 && warnings[0].starts_with("EAWR-NET-1560") && warnings[0].find("missing") == std::string::npos, "One warning, without the path");
        fs::create_directories(missing);
        steady += 5min; statistics.update({7, 0, 0, 0, 0, 0, 0}, 1, 1, steady);
        expect(warnings.size() == 1, "Writing works again by itself");
    }
    expect(read_day(missing.string(), day_one)->totals.rooms == 7, "Nothing counted meanwhile was lost");
}

void retention(const fs::path& root) {
    Folder folder(root);
    const auto keep = day_one - std::chrono::days(400), drop = day_one - std::chrono::days(401);
    put(file(folder.path, keep), "x"); put(file(folder.path, drop), "x"); put(file(folder.path, day_one - std::chrono::days(3000)), "x");
    const std::vector<std::string> others{"relay-stats-2020-01-01.json.bak", "relay-stats-2020-13-01.json", "relay-stats-2020-1-001.json", "notes-2020-01-01.json", "cert.pem"};
    for (const auto& name : others) put(folder.path / name, "x");
    auto statistics = folder.open();
    expect(fs::exists(file(folder.path, keep)) && !fs::exists(file(folder.path, drop)), "Kept 400 days, then removed");
    expect(!fs::exists(file(folder.path, day_one - std::chrono::days(3000))), "Every older day goes");
    for (const auto& name : others) expect(fs::exists(folder.path / name), "Only the service's own day files are ever removed");
    wall += 24h; statistics.update({}, 0, 0, steady);
    expect(!fs::exists(file(folder.path, keep)), "The day change removes the next one");
}

void files_and_reports(const fs::path& root) {
    Folder folder(root);
    DayStatistics s;
    s.complete = true; s.totals = {41, 28, 97, 6, 3, 2, 12400000}; s.peak_connections = 34; s.peak_rooms = 6; s.unique_min = s.unique_max = 58U;
    const auto text = encode_day(day_one, s);
    expect(text == "{\n  \"format\": 1,\n  \"date_utc\": \"2026-12-23\",\n  \"complete\": true,\n  \"restarts\": 0,\n  \"rooms\": 41,\n  \"matches\": 28,\n"
        "  \"joins\": 97,\n  \"reconnects\": 6,\n  \"invitations\": 3,\n  \"invitations_joined\": 2,\n  \"peak_connections\": 34,\n  \"peak_rooms\": 6,\n"
        "  \"signal_bytes\": 12400000,\n  \"unique_ips_min\": 58,\n  \"unique_ips_max\": 58,\n  \"unique_ips_capped\": false\n}\n", "The file holds these fields and no others");
    expect(decode_day(day_one, text).has_value(), "It reads back");
    expect(!decode_day(day_one + one_day, text), "A file under another date is refused");
    auto changed = [&](const std::string& from, const std::string& to) { auto copy = text; return copy.replace(copy.find(from), from.size(), to); };
    for (const auto& bad : {changed("41", "-1"), changed("41", "99999999999999999999999"), changed("  \"joins\": 97,\n", ""), changed("41,", "41, \"ip\": \"198.51.100.1\","),
            changed("\"format\": 1", "\"format\": 2"), changed("41", "\x1b[31m41"), text + text, std::string(5000, ' ')})
        expect(!decode_day(day_one, bad), "Anything else is refused, so a report prints only checked numbers");

    put(file(folder.path, day_one), text);
    s.complete = false; s.restarts = 1; s.unique_min = 39U; s.unique_max = 51U;
    put(file(folder.path, day_one - one_day), encode_day(day_one - one_day, s));
    s.restarts = 0; s.unique_min = s.unique_max = std::nullopt;
    put(file(folder.path, day_one + one_day), encode_day(day_one + one_day, s));
    put(file(folder.path, day_one - 2 * one_day), "198.51.100.1");
    const auto now = Wall{day_one} + 30h;
    expect(statistics_line(folder.path.string(), now) == "EAWR relay 2026-12-23 (UTC): 41 rooms, 28 matches, 97 joins, 6 reconnects, 3 invitations (2 joined), "
        "peak 34 connections and 6 rooms, 12.4 MB signalling, 58 unique IPs\n", "One line for a mail");
    expect(statistics_line(folder.path.string(), now + 72h) == "EAWR relay 2026-12-26 (UTC): no statistics for this day\n", "A missing day says so");
    const auto table = statistics_table(folder.path.string(), now);
    std::cout << table << statistics_line(folder.path.string(), now);
    expect(std::count(table.begin(), table.end(), '\n') == 5, "Header, three readable days and the note");
    expect(table.find("39-51 (1 restart) (incomplete day)") != std::string::npos && table.find("unknown (so far)") != std::string::npos
        && table.find("198.51") == std::string::npos, "Ranges, gaps and the running day are marked; an unreadable file is left out");
    s.unique_min = s.unique_max = UniqueAddresses::limit; s.unique_capped = true;
    put(file(folder.path, day_one), encode_day(day_one, s));
    expect(statistics_line(folder.path.string(), now).find("65536+ unique IPs") != std::string::npos, "A stopped count reads as a lower bound");
}
}

int main(int argc, char** argv) {
    try {
        expect(argc == 2, "Artifact directory argument");
        const fs::path root(argv[1]);
        unique_addresses(); counting_and_midnight(root); restart_within_a_day(root); clock_and_failures(root); retention(root); files_and_reports(root);
        std::cout << "Relay daily statistics contracts passed\n"; return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
