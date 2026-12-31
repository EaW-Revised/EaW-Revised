// Text database contracts, rules UI-T1 to UI-T4 (#168). Fixtures are built
// here from the documented layout. With EAWR_EAW_GAME_ROOT set, the FoC
// MasterTextFile_English.dat is also loaded read-only through the FoC VFS.

#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/ui/auto_resolve_text.hpp"
#include "eawr/core/prepared_content.hpp"

#include "../support/process_cpu.hpp"
#include "ui_test_support.hpp"
#include "../../apps/mods_loadcheck/report.cpp" // the load check's report; it belongs to no library

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using eawr::test::ui::expect;
namespace ui = eawr::data::ui;

void u8(std::vector<std::byte>& bytes, const std::uint8_t value) {
    bytes.push_back(static_cast<std::byte>(value));
}
void u32(std::vector<std::byte>& bytes, const std::uint32_t value) {
    for (unsigned shift = 0U; shift < 32U; shift += 8U) {
        u8(bytes, static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}

struct Record final {
    Record(std::string key_text, std::u16string value_text,
           const std::optional<std::uint32_t> stored_crc = std::nullopt)
        : key(std::move(key_text)), value(std::move(value_text)), crc(stored_crc) {}
    std::string key;
    std::u16string value;
    std::optional<std::uint32_t> crc;
};

// Writes the UI-T1 layout in the order given; callers choose the order.
std::vector<std::byte> encode(const std::vector<Record>& records) {
    std::vector<std::byte> bytes;
    u32(bytes, static_cast<std::uint32_t>(records.size()));
    for (const auto& record : records) {
        u32(bytes, record.crc.value_or(ui::text_key_crc(record.key)));
        u32(bytes, static_cast<std::uint32_t>(record.value.size()));
        u32(bytes, static_cast<std::uint32_t>(record.key.size()));
    }
    for (const auto& record : records) {
        for (const char16_t unit : record.value) {
            u8(bytes, static_cast<std::uint8_t>(unit & 0xffU));
            u8(bytes, static_cast<std::uint8_t>((unit >> 8U) & 0xffU));
        }
    }
    for (const auto& record : records) {
        for (const char character : record.key) u8(bytes, static_cast<std::uint8_t>(character));
    }
    return bytes;
}

std::vector<Record> sorted(std::vector<Record> records) {
    std::stable_sort(records.begin(), records.end(), [](const Record& left, const Record& right) {
        return ui::text_key_crc(left.key) < ui::text_key_crc(right.key);
    });
    return records;
}

eawr::assets::Source source(const std::string& path, const std::size_t size) {
    return {path, "synthetic", "test", eawr::vfs::AssetOrigin::loose, size};
}

eawr::core::Result<ui::TextDatabase> load(const std::vector<std::byte>& bytes) {
    return ui::load_text_database(
        bytes, source("data/text/mastertextfile_test.dat", bytes.size()));
}

bool fails_with(const std::vector<std::byte>& bytes, const std::string_view code) {
    auto loaded = load(bytes);
    return !loaded && loaded.error().code == code;
}

void crc_contracts() {
    using ui::text_key_crc;
    expect(text_key_crc("123456789") == 0xcbf43926U, "key CRC is the IEEE CRC-32 check value");
    expect(text_key_crc("") == 0U, "empty key CRC is zero");
    expect(text_key_crc("TEXT_A") != text_key_crc("text_a"), "key CRC is over the exact bytes");
}

// UI-T1: exact layout, value decoding and the sorted flag.
void layout_contracts() {
    using namespace eawr::data::ui;
    const auto records = sorted({
        {"TEXT_ALPHA", u"Alpha"},
        {"TEXT_BETA", u"B\u00e9ta \U0001F600"},
        {"TEXT_EMPTY", u""},
        {"TEXT WITH SPACE", u"Space"},
    });
    const auto bytes = encode(records);
    auto loaded = load(bytes);
    expect(static_cast<bool>(loaded), "sorted fixture loads");
    if (!loaded) return;
    const auto& database = loaded.value();
    expect(database.entries.size() == 4U, "every record is kept");
    expect(database.sorted_by_crc, "CRC-sorted fixture is flagged sorted");
    expect(database.duplicates.empty() && database.diagnostics.empty(), "unique keys report nothing");
    for (std::size_t index = 0U; index < records.size(); ++index) {
        expect(database.entries[index].key == records[index].key, "entries keep file order");
        expect(database.entries[index].value == records[index].value, "UTF-16LE values round-trip");
        expect(database.entries[index].crc == text_key_crc(records[index].key), "stored CRC kept");
    }
    const auto* beta = database.find("TEXT_BETA");
    expect(beta != nullptr && to_utf8(beta->value) == "B\xc3\xa9ta \xf0\x9f\x98\x80",
           "surrogate pairs and Latin-1 decode to UTF-8");
    const auto* empty = database.find("TEXT_EMPTY");
    expect(empty != nullptr && empty->value.empty(), "zero-length value is valid");
    expect(database.find("TEXT WITH SPACE") != nullptr, "printable ASCII keys include spaces");

    auto unsorted = records;
    std::swap(unsorted.front(), unsorted.back());
    auto credits = load(encode(unsorted));
    expect(credits && !credits.value().sorted_by_crc, "display-order file loads unsorted");
    expect(credits && credits.value().find("TEXT_ALPHA") != nullptr, "unsorted file still looks up");

    auto empty_file = load(encode({}));
    expect(empty_file && empty_file.value().entries.empty() && empty_file.value().sorted_by_crc,
           "zero records load");
    expect(empty_file && empty_file.value().diagnostics.size() == 1U
               && empty_file.value().diagnostics[0].code == diagnostic_codes::text_database_record,
           "ML-50: a file without records is reported");
    const auto of_length = [](const std::size_t text, const std::size_t key) {
        return load(encode({{std::string(key, 'K'), std::u16string(text, u'x')}}));
    };
    const auto fits = of_length(4095U, 4095U);
    expect(fits && fits.value().diagnostics.empty(), "ML-50: 4095 units and bytes are within the original limits");
    const auto long_text = of_length(4096U, 8U);
    const auto long_key = of_length(1U, 4096U);
    expect(long_text && long_text.value().diagnostics.size() == 1U && long_text.value().entries[0].value.size() == 4096U,
           "ML-50: a text of 4096 units is kept and reported");
    expect(long_key && long_key.value().diagnostics.size() == 1U && long_key.value().entries[0].key.size() == 4096U,
           "ML-50: a key of 4096 bytes is kept and reported");

    expect(fails_with({std::byte{1}, std::byte{0}}, diagnostic_codes::text_database_layout), "short count");
    auto short_table = bytes;
    short_table.resize(4U + 12U * 3U + 2U);
    expect(fails_with(short_table, diagnostic_codes::text_database_layout), "short record table");
    auto short_payload = bytes;
    short_payload.pop_back();
    expect(fails_with(short_payload, diagnostic_codes::text_database_layout), "short key data");
    auto trailing = bytes;
    trailing.push_back(std::byte{0});
    expect(fails_with(trailing, diagnostic_codes::text_database_layout), "trailing bytes are rejected");
    expect(fails_with(encode({{"", u"x", 0U}}), diagnostic_codes::text_database_record), "empty key");
    // Mods ship free-text keys with bytes outside printable ASCII (made-up samples here): kept, warned.
    for (const char* odd : {"TEXT_\x7f", "TEXT_\xc3\xa9", "It\xb4s a free-text key"}) {
        auto kept = load(encode({{odd, u"x"}, {"TEXT_PLAIN", u"y"}}));
        expect(kept && kept.value().find(odd) != nullptr && kept.value().find("TEXT_PLAIN") != nullptr,
               "key with bytes outside printable ASCII is kept, not fatal");
        expect(kept && kept.value().diagnostics.size() == 1U &&
                   kept.value().diagnostics.front().severity == eawr::core::Severity::warning &&
                   kept.value().diagnostics.front().code == diagnostic_codes::text_database_record,
               "non-ASCII key reports one warning");
    }
    std::vector<Record> many;
    for (int n = 0; n < 40; ++n) many.push_back({"It\xb4s key " + std::to_string(n), u"x"});
    auto capped = load(encode(many));
    expect(capped && capped.value().entries.size() == 40U && capped.value().diagnostics.size() == 1U,
           "many non-ASCII keys report one summary warning, not one each");
    auto mismatch = load_text_database(bytes, source("data/text/x.dat", bytes.size() + 1U));
    expect(!mismatch && mismatch.error().code == diagnostic_codes::text_database_layout,
           "provenance size mismatch");
}

// UI-T5: a record whose key does not hash to its stored CRC never costs the file; it lives under the stored CRC.
void crc_mismatch_contracts() {
    using namespace eawr::data::ui;
    // The record's text says TEXT_OLD_NAME, its stored CRC is TEXT_NEW_NAME's. Records are written in stored-CRC order.
    std::vector<Record> records{
        {"TEXT_FIRST", u"first"},
        {"TEXT_OLD_NAME", u"renamed", text_key_crc("TEXT_NEW_NAME")},
        {"TEXT_LAST", u"last"},
    };
    std::stable_sort(records.begin(), records.end(), [](const Record& left, const Record& right) {
        return left.crc.value_or(text_key_crc(left.key)) < right.crc.value_or(text_key_crc(right.key));
    });
    auto loaded = load(encode(records));
    expect(static_cast<bool>(loaded), "UI-T5: a CRC mismatch does not drop the file");
    if (!loaded) return;
    const auto& database = loaded.value();
    expect(database.entries.size() == 3U, "UI-T5: every record is kept");
    expect(database.sorted_by_crc, "UI-T5: the order is judged by the stored CRC");
    expect(database.find("TEXT_FIRST") != nullptr && database.find("TEXT_FIRST")->value == u"first"
               && database.find("TEXT_LAST") != nullptr && database.find("TEXT_LAST")->value == u"last",
           "UI-T5: the other strings resolve");
    expect(database.find("TEXT_NEW_NAME") != nullptr && database.find("TEXT_NEW_NAME")->value == u"renamed",
           "UI-T5: the record answers to its stored CRC");
    expect(database.find("TEXT_OLD_NAME") == nullptr, "UI-T5: its key text's own CRC finds nothing");
    expect(database.diagnostics.size() == 1U
               && database.diagnostics.front().severity == eawr::core::Severity::warning
               && database.diagnostics.front().code == diagnostic_codes::text_database_record
               && database.diagnostics.front().message.find("TEXT_OLD_NAME") != std::string::npos,
           "UI-T5: exactly one warning, naming the record");

    // A record that does hash to a CRC wins over a mismatched one stored under the same CRC.
    auto shared = load(encode({{"TEXT_OTHER", u"wrong", text_key_crc("TEXT_REAL")}, {"TEXT_REAL", u"right"}}));
    expect(shared && shared.value().find("TEXT_REAL") != nullptr && shared.value().find("TEXT_REAL")->value == u"right",
           "UI-T5: the exact key wins");

    std::vector<Record> many;
    for (std::uint32_t n = 0; n < 40; ++n) many.push_back({"TEXT_" + std::to_string(n), u"x", n});
    auto capped = load(encode(many));
    expect(capped && capped.value().entries.size() == 40U && capped.value().diagnostics.size() == 1U,
           "UI-T5: many mismatches report one summary warning");
}

// UI-T5 keeps records even when every stored CRC is the same (#12488).
void shared_crc_contracts() {
    std::vector<Record> records{{"Z", u"first"}, {"A", u"same"}};
    for (unsigned index = 0; index < 24000U; ++index) {
        records.emplace_back("KEY_" + std::to_string(index), u"");
    }
    records.emplace_back("A", u"same");
    records.emplace_back("Z", u"other");
    records.emplace_back("Z", u"first");

    const auto normal = encode(records);
    for (auto& record : records) record.crc = 0U;
    const auto shared = encode(records);

    // Measure only loading CPU time. Allow 100 ms for coarse Windows CPU accounting.
    const auto start = eawr::testing::process_cpu_ms();
    const auto baseline = load(normal);
    const auto middle = eawr::testing::process_cpu_ms();
    const auto loaded = load(shared);
    const auto finish = eawr::testing::process_cpu_ms();
    expect(baseline && loaded, "both large text tables load");
    expect(finish - middle <= 32.0 * (middle - start) + 100.0,
           "one stored CRC must not make loading dozens of times slower");
    if (!loaded) return;

    const auto& db = loaded.value();
    expect(db.entries.size() == records.size() &&
               std::is_sorted(db.crc_order.begin(), db.crc_order.end()),
           "one CRC keeps all records in file order for lookup");
    expect(db.duplicates.size() == 2U, "only repeated keys under the shared CRC are duplicates");
    if (db.duplicates.size() == 2U) {
        expect(db.duplicates[0].key == "Z" && !db.duplicates[0].values_equal &&
                   db.duplicates[0].records == std::vector<std::size_t>{0, 24003, 24004},
               "the first group retains all records and the differing middle value");
        expect(db.duplicates[1].key == "A" && db.duplicates[1].values_equal &&
                   db.duplicates[1].records == std::vector<std::size_t>{1, 24002},
               "the second group retains equal values");
    }
    expect(db.diagnostics.size() == 3U &&
               db.diagnostics[1].message.starts_with("text key 'Z'") &&
               db.diagnostics[2].message.starts_with("text key 'A'"),
           "duplicate warnings follow the CRC warning in first-record order");
}

// UI-T2: exact lookup and duplicate reporting.
void lookup_contracts() {
    using namespace eawr::data::ui;
    auto loaded = load(encode(sorted({
        {"MISSION_Name", u"mixed"},
        {"MISSION_NAME", u"upper"},
        {"TEXT_SAME", u"same"},
        {"TEXT_TWICE", u"first"},
        {"TEXT_SAME", u"same"},
        {"TEXT_TWICE", u"second"},
        {"TEXT_TWICE", u"third"},
    })));
    expect(static_cast<bool>(loaded), "duplicate fixture loads");
    if (!loaded) return;
    const auto& database = loaded.value();
    expect(database.find("MISSION_Name") != nullptr && database.find("MISSION_Name")->value == u"mixed",
           "case-distinct key resolves to its own record");
    expect(database.find("MISSION_NAME") != nullptr && database.find("MISSION_NAME")->value == u"upper",
           "upper-case key resolves to its own record");
    expect(database.find("mission_name") == nullptr, "lookup is case-sensitive");
    expect(database.find("TEXT_TWIC") == nullptr, "lookup is not by prefix");
    expect(database.find("TEXT_TWICE") != nullptr && database.find("TEXT_TWICE")->value == u"first",
           "first duplicate in file order wins");
    expect(database.duplicates.size() == 2U, "each duplicated key is reported once");
    expect(database.diagnostics.size() == 2U, "one diagnostic per duplicated key");
    for (const auto& diagnostic : database.diagnostics) {
        expect(diagnostic.code == diagnostic_codes::text_duplicate_key &&
                   diagnostic.severity == eawr::core::Severity::warning,
               "duplicate diagnostic is a warning");
    }
    for (const auto& duplicate : database.duplicates) {
        if (duplicate.key == "TEXT_TWICE") {
            expect(duplicate.records.size() == 3U && !duplicate.values_equal,
                   "three differing TEXT_TWICE records");
            expect(database.entries[duplicate.records.front()].value == u"first",
                   "duplicate records are listed in file order");
        } else {
            expect(duplicate.key == "TEXT_SAME" && duplicate.records.size() == 2U &&
                       duplicate.values_equal,
                   "two equal TEXT_SAME records");
        }
    }

    // Distinct keys sharing one CRC-32 (a known collision pair) stay distinct.
    expect(text_key_crc("plumless") == text_key_crc("buckeroo"), "collision pair shares a CRC");
    auto collision = load(encode({{"plumless", u"p"}, {"buckeroo", u"b"}}));
    expect(collision && collision.value().duplicates.empty(), "colliding keys are not duplicates");
    expect(collision && collision.value().find("buckeroo") != nullptr &&
               collision.value().find("buckeroo")->value == u"b",
           "the second colliding key resolves to its own record");
}

// UI-T3: a missing key renders its key and is reported once.
void missing_key_contracts() {
    using namespace eawr::data::ui;
    auto loaded = load(encode(sorted({{"TEXT_PRESENT", u"present"}})));
    expect(static_cast<bool>(loaded), "missing-key fixture loads");
    if (!loaded) return;
    TextLookup lookup(loaded.value());
    for (const auto& label : ui::auto_resolve_texts) {
        expect(lookup.contains(label.key) && lookup.text(label.key) == label.english && !label.english.empty(),
               "auto-resolve panel keys have English fallbacks");
    }
    expect(lookup.text("TEXT_PRESENT") == u"present", "present key renders its value");
    expect(lookup.diagnostics().empty(), "present key reports nothing");
    expect(lookup.text("TEXT_ABSENT") == u"TEXT_ABSENT", "missing key renders the key text");
    expect(lookup.text("TEXT_ABSENT") == u"TEXT_ABSENT", "missing key renders again");
    expect(lookup.diagnostics().size() == 1U, "one diagnostic per missing key");
    expect(lookup.text("TEXT_OTHER") == u"TEXT_OTHER", "second missing key renders");
    expect(lookup.diagnostics().size() == 2U, "second missing key adds one diagnostic");
    expect(!lookup.contains(""), "an empty key is not a built-in text entry");
    (void)lookup.text("");
    expect(lookup.diagnostics().size() == 3U, "an empty missing key uses the missing-key path");
    for (const auto& diagnostic : lookup.diagnostics()) {
        expect(diagnostic.code == diagnostic_codes::text_missing_key &&
                   diagnostic.severity == eawr::core::Severity::warning,
               "missing-key diagnostic is a warning");
    }
    expect(lookup.diagnostics().front().message.find("TEXT_ABSENT") != std::string::npos,
           "missing-key diagnostic names the key");
    // The retail executable's own defaults for the two mod-dialog keys the database lacks.
    expect(lookup.text("TEXT_EAWR_GIFT_UNITS") == u"Gift", "project gift caption uses the localised lookup fallback");
    expect(lookup.text("TEXT_EAWR_GC_FACTION_UNITS") == u"Faction units, player icons", "GC faction colour option has a built-in caption");
    expect(lookup.text("TEXT_EAWR_GC_PLAYER_UNITS") == u"Player-coloured units", "GC player colour option has a built-in caption");
    expect(lookup.text("TEXT_EAWR_UNIT_ICON_COLOURS") == u"Unit icons in battle"
               && lookup.text("TEXT_EAWR_UNIT_ICON_COLOURS_RETAIL") == u"Retail (icon tinted)"
               && lookup.text("TEXT_EAWR_UNIT_ICON_COLOURS_FRAME") == u"Frame colour only",
           "#9033: the unit icons in battle option has built-in captions");
    expect(lookup.text("TEXT_EAWR_GC_COLOURS_TOOLTIP") == u"This choice applies only to your view.", "GC colour option has a built-in tooltip");
    // #8157: the notices of a refused hero ability are project text: every key resolves to a sentence, never to itself.
    for (const std::string_view key : {
        "TEXT_EAWR_ABILITY_SEAT_INACTIVE",
        "TEXT_EAWR_ABILITY_TARGET_GONE",
        "TEXT_EAWR_ABILITY_NOT_YOURS",
        "TEXT_EAWR_ABILITY_LIMIT",
        "TEXT_EAWR_ABILITY_UNAVAILABLE",
        "TEXT_EAWR_ABILITY_DISABLED",
        "TEXT_EAWR_ABILITY_NOT_HERE",
        "TEXT_EAWR_ABILITY_MUST_BE_IN_ORBIT",
        "TEXT_EAWR_ABILITY_NO_ENEMY_HERO",
        "TEXT_EAWR_ABILITY_ALLIED_HERO",
        "TEXT_EAWR_ABILITY_NOT_TARGETABLE",
        "TEXT_EAWR_ABILITY_NEUTRALIZE_UNAVAILABLE",
        "TEXT_EAWR_ABILITY_UNEXPLORED",
        "TEXT_EAWR_ABILITY_NO_CREDITS",
        "TEXT_EAWR_ABILITY_NO_ROUTE",
        "TEXT_EAWR_ABILITY_CANNOT_DEPART",
        "TEXT_EAWR_ABILITY_PATH_BLOCKED",
        "TEXT_EAWR_ABILITY_CANNOT_TRAVEL",
        "TEXT_EAWR_ABILITY_ORDER_UNAVAILABLE",
        "TEXT_EAWR_ABILITY_MARKET_OWN_PLANET",
        "TEXT_EAWR_ABILITY_MARKET_NO_TRADERS",
        "TEXT_EAWR_ABILITY_MARKET_CANNOT_HOST",
        "TEXT_EAWR_ABILITY_MARKET_OTHER_CORRUPTION",
        "TEXT_EAWR_ABILITY_MARKET_NOT_ESTABLISHED",
        "TEXT_EAWR_ABILITY_MARKET_NOTHING_OFFERED",
        "TEXT_EAWR_ABILITY_MARKET_CANNOT_PRICE",
        "TEXT_EAWR_ABILITY_REFUSED"}) {
        const auto text = lookup.text(key);
        expect(!text.empty() && text != std::u16string(key.begin(), key.end()), "a hero ability notice key resolves in the project text table");
    }
    // #8802: the battle prompt's refusal sentences are project text too.
    for (const std::string_view key : {
        "TEXT_EAWR_BATTLE_NOT_IN_FIGHT", "TEXT_EAWR_BATTLE_NOT_READY", "TEXT_EAWR_BATTLE_SIDE_CHOSE_BEGIN",
        "TEXT_EAWR_BATTLE_SIDE_CHOSE_AUTO", "TEXT_EAWR_BATTLE_TIME_UP", "TEXT_EAWR_BATTLE_FORCED_TACTICAL",
        "TEXT_EAWR_BATTLE_CHOICE_SENT", "TEXT_EAWR_BATTLE_CHOICE_UNAVAILABLE", "TEXT_EAWR_BATTLE_JOIN_TIME_UP"}) {
        const auto text = lookup.text(key);
        expect(!text.empty() && text != std::u16string(key.begin(), key.end()), "a battle prompt refusal key resolves in the project text table");
    }
    expect(lookup.text("TEXT_EAWR_BATTLE_SIDE_CHOSE_BEGIN") == u"Your side already chose Begin: the battle starts", "the first-choice sentence");
    // #8803: the words of the players list of a multiplayer galaxy map are project text, each overridable by a language table.
    for (const std::string_view key : {
        "TEXT_EAWR_ROSTER_YOU", "TEXT_EAWR_ROSTER_HOST",
        "TEXT_EAWR_ROSTER_WAITING", "TEXT_EAWR_ROSTER_LEFT_QUIT", "TEXT_EAWR_ROSTER_LEFT_LOST", "TEXT_EAWR_ROSTER_LEFT",
        "TEXT_EAWR_ROSTER_AI", "TEXT_EAWR_ROSTER_COMPUTER", "TEXT_EAWR_ROSTER_PLAYER",
        "TEXT_EAWR_ROSTER_SEAT_FREE", "TEXT_EAWR_ROSTER_LAST_PLAYED",
        "TEXT_EAWR_NET_WAITING_FOR", "TEXT_EAWR_NET_LOST_CONNECTION", "TEXT_EAWR_NET_NOT_RESPONDING", "TEXT_EAWR_NET_TIME_WAITED",
        "TEXT_EAWR_NET_GAME_CONTINUES", "TEXT_EAWR_NET_KEEPING_OPEN", "TEXT_EAWR_NET_KEEP_OPEN", "TEXT_EAWR_NET_QUIT",
        "TEXT_EAWR_NET_CHAT", "TEXT_EAWR_NET_YOU_LOST", "TEXT_EAWR_NET_REJOIN", "TEXT_EAWR_ROSTER_REMOVE", "TEXT_EAWR_NET_KICK",
        "TEXT_EAWR_NET_KICK_NAMED", "TEXT_EAWR_NET_REMOVING", "TEXT_EAWR_NET_REMOVED", "TEXT_EAWR_NET_YOU_REMOVED",
        "TEXT_EAWR_ALLOW_JOINING", "TEXT_EAWR_ALLOW_JOINING_TIP", "TEXT_EAWR_JOIN_ASKS", "TEXT_EAWR_JOIN_PICK", "TEXT_EAWR_JOIN_PICK_TAKEN", "TEXT_EAWR_JOIN_PICK_FREE", "TEXT_EAWR_JOIN_PICK_BESIDE", "TEXT_EAWR_JOIN_PICK_COMPUTER", "TEXT_EAWR_JOIN_PLAYED", "TEXT_EAWR_JOIN_WAS_REMOVED",
        "TEXT_EAWR_JOIN_TIME", "TEXT_EAWR_JOIN_ACCEPT", "TEXT_EAWR_JOIN_REFUSE", "TEXT_EAWR_JOIN_ASKING", "TEXT_EAWR_JOIN_CONNECTING",
        "TEXT_EAWR_JOIN_LOADING", "TEXT_EAWR_JOIN_BATTLE", "TEXT_EAWR_JOIN_RETURNING", "TEXT_EAWR_JOIN_JOINED", "TEXT_EAWR_JOIN_FAILED",
        "TEXT_EAWR_NET_CONTINUE_ALONE", "TEXT_EAWR_SAVE_NO_ANSWER", "TEXT_EAWR_SAVE_THIS_PC_ONLY"}) {
        const auto text = lookup.text(key);
        expect(!text.empty() && text != std::u16string(key.begin(), key.end()), "a players list word resolves in the project text table");
    }
    expect(lookup.text("TEXT_EAWR_ROSTER_LEFT_QUIT") == u"Left the game", "the list's leave wording");
    expect(lookup.text("TEXT_EAWR_HIDDEN_PLANET") == u"Hidden planet", "hidden finder marker uses the text lookup fallback");
    auto hidden_marker = load(encode(sorted({{"TEXT_EAWR_HIDDEN_PLANET", u"Planète cachée"}})));
    expect(hidden_marker && ui::TextLookup(hidden_marker.value()).text("TEXT_EAWR_HIDDEN_PLANET") == u"Planète cachée",
        "a mounted language table overrides the hidden finder marker");
    auto authored_gift = load(encode(sorted({{"TEXT_EAWR_GIFT_UNITS", u"Donner"}})));
    expect(authored_gift && ui::TextLookup(authored_gift.value()).text("TEXT_EAWR_GIFT_UNITS") == u"Donner",
        "authored language/mod text overrides the project gift caption");
    expect(lookup.diagnostics().size() == 3U, "a built-in default reports nothing");
}

// UI-T4: the language path, resolved through the VFS so the FoC layer wins.
void path_contracts() {
    using namespace eawr::data::ui;
    auto english = text_database_path("ENGLISH");
    expect(english && english.value() == "Data/Text/MasterTextFile_ENGLISH.dat", "language path");
    auto german = text_database_path("German");
    expect(german && german.value() == "Data/Text/MasterTextFile_German.dat", "language case kept");
    for (const std::string_view bad : {"", "../ENGLISH", "ENG LISH", "ENGLISH.dat", "ENGLISH/x",
                                       "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFG"}) {
        auto rejected = text_database_path(bad);
        expect(!rejected && rejected.error().code == diagnostic_codes::text_language,
               "invalid language is rejected");
    }

    eawr::test::ui::TempTree tree("text");
    const auto expansion = tree.root / "corruption" / "Data";
    const auto base = tree.root / "GameData" / "Data";
    eawr::test::ui::write_bytes(expansion / "Text" / "mastertextfile_english.dat",
                encode({{"TEXT_LAYER", u"expansion"}}));
    eawr::test::ui::write_bytes(base / "Text" / "mastertextfile_english.dat", encode({{"TEXT_LAYER", u"base"}}));
    eawr::test::ui::write_bytes(base / "Text" / "mastertextfile_german.dat", encode({{"TEXT_LAYER", u"base-de"}}));
    const std::array mounts{
        eawr::vfs::MountSpec{"expansion", expansion, "data", {}},
        eawr::vfs::MountSpec{"base", base, "data", {}},
    };
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "fixture VFS mounts");
    if (!filesystem) return;
    auto loaded = load_language_text_database(filesystem.value(), "English");
    expect(loaded && loaded.value().find("TEXT_LAYER")->value == u"expansion",
           "the FoC text folder wins over the base game");
    expect(loaded && loaded.value().source.layer_id == "expansion", "source names the FoC layer");
    auto fallback = load_language_text_database(filesystem.value(), "GERMAN");
    expect(fallback && fallback.value().find("TEXT_LAYER")->value == u"base-de",
           "a language only the base game ships still resolves");
    // ML-43 (#1443): the requested language, then English, then another installed one.
    auto missing = load_language_text_database(filesystem.value(), "KLINGON");
    expect(missing && missing.value().find("TEXT_LAYER")->value == u"expansion"
               && missing.value().source.logical_path == "data/text/mastertextfile_english.dat",
           "an absent language takes the installed English file and names it");
    expect(missing && missing.value().diagnostics.size() == 1U
               && missing.value().diagnostics[0].code == diagnostic_codes::text_language,
           "the change of language is reported once");
    expect(loaded && loaded.value().diagnostics.empty(), "a language that is there reports nothing");

    const auto one_folder = [&](const std::string& name, const std::vector<std::pair<std::string, std::vector<std::byte>>>& files) {
        const auto data = tree.root / name / "Data";
        std::filesystem::create_directories(data / "Text");
        for (const auto& [language, bytes] : files)
            eawr::test::ui::write_bytes(data / "Text" / ("mastertextfile_" + language + ".dat"), bytes);
        const std::array mount{eawr::vfs::MountSpec{name, data, "data", {}}};
        return eawr::vfs::Vfs::mount(mount);
    };
    const auto third = one_folder("third", {{"polish", encode({{"TEXT_LAYER", u"pl"}})}, {"french", encode({{"TEXT_LAYER", u"fr"}})}});
    expect(static_cast<bool>(third), "the third-language fixture mounts");
    if (!third) return;
    const auto other = load_language_text_database(third.value(), "ENGLISH");
    expect(other && other.value().find("TEXT_LAYER")->value == u"fr", "without English another installed language is read");
    expect(other && other.value().find("TEXT_ONLY_STOCK") == nullptr, "a key the chosen file lacks stays missing");
    const auto none = one_folder("none", {});
    const auto nothing = none ? load_language_text_database(none.value(), "GERMAN") : load_language_text_database(third.value(), "?");
    expect(none && !nothing && nothing.error().code == eawr::vfs::diagnostic_codes::not_found,
           "no installed language is a VFS not-found error");
    const auto damaged = one_folder("damaged", {{"german", {std::byte{1}}}, {"english", encode({{"TEXT_LAYER", u"en"}})}});
    const auto broken = damaged ? load_language_text_database(damaged.value(), "German") : load_language_text_database(third.value(), "?");
    expect(damaged && !broken && broken.error().code == diagnostic_codes::text_database_layout,
           "a damaged file is an error of its own, never passed over as missing");
    const auto shared = shared_language_text_database(filesystem.value(), "KLINGON");
    expect(shared && shared.value()->find("TEXT_LAYER")->value == u"expansion" && shared.value()->diagnostics.size() == 1U,
           "a shared load of an absent language takes the installed file too");
    expect(damaged && !shared_language_text_database(damaged.value(), "German"), "and a damaged file is its error");
    expect(none && !shared_language_text_database(none.value(), "German"), "and without any language it is refused");
}

// The shared load: one database per file, whatever the case of the language, and never another file's.
void shared_contracts() {
    using namespace eawr::data::ui;
    eawr::test::ui::TempTree tree("text-shared");
    const auto text = tree.root / "Data" / "Text";
    eawr::test::ui::write_bytes(text / "mastertextfile_english.dat", encode({{"TEXT_WORD", u"first"}}));
    eawr::test::ui::write_bytes(text / "mastertextfile_german.dat", encode({{"TEXT_WORD", u"erste"}}));
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root / "Data", "data", {}}};
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "shared fixture VFS mounts");
    if (!filesystem) return;
    const auto first = shared_language_text_database(filesystem.value(), "english");
    const auto again = shared_language_text_database(filesystem.value(), "ENGLISH");
    expect(first && again && first.value() == again.value(), "one file is loaded once");
    if (!first) return;
    expect(first.value()->find("TEXT_WORD")->value == u"first", "the shared load has the file's text");
    const auto other = shared_language_text_database(filesystem.value(), "german");
    expect(other && other.value()->find("TEXT_WORD")->value == u"erste", "another language loads its own file");
    // The same name and size with new content (an edited or updated mod), mounted again.
    const auto file = text / "mastertextfile_english.dat";
    expect(static_cast<bool>(shared_language_text_database(filesystem.value(), "english")), "the English file is the kept one");
    const auto before = std::filesystem::last_write_time(file);
    eawr::test::ui::write_bytes(file, encode({{"TEXT_WORD", u"later"}}));
    std::filesystem::last_write_time(file, before + std::chrono::seconds(5));
    auto remounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(remounted), "edited fixture VFS mounts");
    if (!remounted) return;
    const auto edited = shared_language_text_database(remounted.value(), "english");
    expect(edited && edited.value()->find("TEXT_WORD")->value == u"later", "an edited file of the same size loads anew");
    expect(first.value()->find("TEXT_WORD")->value == u"first", "a holder keeps the database it was given");
}

// SMP-13 and SMP-14: a submod's text lists over the mod's text file.
void text_list_contracts() {
    using namespace eawr::data::ui;
    const std::string written = "\xef\xbb\xbf# note = no text\r\n\r\nTEXT_A = one = two\r\n  TEXT_B=\xc3\xa9\xf0\x9f\x9a\x80  \n"
        "TEXT_LINES = first\\nsecond \\\\n \\x\nno text here\n= no name\nTEXT_A = again\nTEXT_BAD = \xff\nTEXT_EMPTY =\nTEXT_LAST = end";
    const auto list = read_text_list(written, source("data/eawr/text/english.txt", 0U));
    const auto is = [&](const char* key, const std::u16string& value) {
        const auto found = list.texts.find(key);
        return found != list.texts.end() && found->second == value;
    };
    expect(list.texts.size() == 5U && is("TEXT_A", u"one = two") && is("TEXT_B", u"\u00e9\U0001f680") && is("TEXT_EMPTY", u"")
               && is("TEXT_LAST", u"end"), "one text per line; the first = ends the name and spaces around it do not count");
    expect(is("TEXT_LINES", u"first\nsecond \\n \\x"), "\\n is a line break and a double backslash is a backslash");
    expect(list.diagnostics.size() == 4U && list.diagnostics[0].line == 6U && list.diagnostics[1].line == 7U
               && list.diagnostics[2].line == 8U && list.diagnostics[3].line == 9U
               && list.diagnostics[2].message == "line 8 is skipped: 'TEXT_A' is already in this list",
           "a line without =, without a name, a second one and one that is not UTF-8 are skipped with their number");

    auto database = load(encode(sorted({{"TEXT_A", u"old"}, {"TEXT_TWICE", u"x"}, {"TEXT_TWICE", u"x"}, {"TEXT_KEPT", u"kept"}})));
    expect(static_cast<bool>(database), "the text fixture loads");
    if (!database) return;
    apply_texts(database.value(), {{"TEXT_A", u"new"}, {"TEXT_TWICE", u"both"}, {"TEXT_ADDED", u"added"}, {"TEXT_ZERO", u"z"}});
    const auto text = [](const TextDatabase& from, const char* key) {
        const auto* entry = from.find(key);
        return entry ? entry->value : std::u16string(u"(none)");
    };
    expect(text(database.value(), "TEXT_A") == u"new" && text(database.value(), "TEXT_KEPT") == u"kept"
               && text(database.value(), "TEXT_ADDED") == u"added" && text(database.value(), "TEXT_ZERO") == u"z",
           "texts change, new ones are found and the others stay");
    expect(std::count_if(database.value().entries.begin(), database.value().entries.end(),
                         [](const auto& entry) { return entry.value == u"both"; }) == 2, "every record of a repeated key changes");

    eawr::test::ui::TempTree tree("text-list");
    const auto write = [](const std::filesystem::path& path, const std::string_view content) {
        eawr::test::ui::write_bytes(path, std::vector<std::byte>(reinterpret_cast<const std::byte*>(content.data()),
                                                                reinterpret_cast<const std::byte*>(content.data()) + content.size()));
    };
    const auto strong = tree.root / "strong", weak = tree.root / "weak", mod = tree.root / "mod";
    eawr::test::ui::write_bytes(mod / "Text" / "MasterTextFile_English.dat", encode(sorted({{"TEXT_A", u"mod"}, {"TEXT_B", u"mod"}})));
    eawr::test::ui::write_bytes(mod / "Text" / "MasterTextFile_German.dat", encode(sorted({{"TEXT_A", u"mod-de"}, {"TEXT_B", u"mod-de"}})));
    write(weak / "EAWR" / "Text" / "English.txt", "TEXT_A = weak\nTEXT_B = weak\nTEXT_ONLY_ENGLISH = english\nbad line\n");
    write(strong / "EAWR" / "Text" / "English.txt", "TEXT_A = strong\nTEXT_NEW = new\n");
    write(strong / "EAWR" / "Text" / "German.txt", "TEXT_NEW = neu\n");
    const std::array mounts{eawr::vfs::MountSpec{"strong", strong, "data", {}}, eawr::vfs::MountSpec{"weak", weak, "data", {}},
                            eawr::vfs::MountSpec{"mod", mod, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the text list fixture mounts");
    if (!mounted) return;
    const auto files = std::make_shared<const eawr::vfs::Vfs>(std::move(mounted.value()));
    const auto english = load_language_text_database(*files, "ENGLISH");
    expect(english && text(english.value(), "TEXT_A") == u"strong" && text(english.value(), "TEXT_B") == u"weak"
               && text(english.value(), "TEXT_NEW") == u"new", "the stronger submod wins and both lists count");
    std::size_t skipped = 0U, replaced = 0U;
    if (english) for (const auto& diagnostic : english.value().diagnostics) {
        skipped += diagnostic.message == "line 4 is skipped: it has no '='" ? 1U : 0U;
        replaced += diagnostic.message == "'TEXT_A': the text of strong replaces the one of weak" ? 1U : 0U;
    }
    expect(skipped == 1U && replaced == 1U, "a skipped line and a replaced text are reported");
    const auto german = load_language_text_database(*files, "German");
    expect(german && text(german.value(), "TEXT_A") == u"mod-de" && text(german.value(), "TEXT_NEW") == u"neu"
               && text(german.value(), "TEXT_ONLY_ENGLISH") == u"english",
           "another language keeps its own texts and takes from English.txt only what it lacks");
    auto view = eawr::vfs::Vfs::preparation_view(files, {});
    expect(static_cast<bool>(view), "a preparation view opens");
    if (view) {
        const auto before = load_language_text_database(view.value(), "English");
        const auto agreed = view.value().seal_content();
        const auto after = load_language_text_database(view.value(), "English");
        expect(before && after && text(before.value(), "TEXT_A") == u"strong" && text(after.value(), "TEXT_A") == u"strong"
                   && agreed && agreed.value().size() == 1U, "text lists show in a match and stay out of its agreement");
    }

    // The shared load reads the same lists, and a changed or missing list makes it load anew.
    const auto shared = shared_language_text_database(*files, "english");
    const auto again = shared_language_text_database(*files, "English");
    expect(shared && again && shared.value() == again.value() && text(*shared.value(), "TEXT_A") == u"strong"
               && text(*shared.value(), "TEXT_B") == u"weak" && text(*shared.value(), "TEXT_NEW") == u"new",
           "the shared texts are loaded once and have the lists of every layer");
    const auto shared_german = shared_language_text_database(*files, "German");
    expect(shared_german && text(*shared_german.value(), "TEXT_NEW") == u"neu"
               && text(*shared_german.value(), "TEXT_ONLY_ENGLISH") == u"english",
           "another language's shared texts have its own list and what only English.txt has");
    const auto remounted = [&](const char* key) {
        auto mount = eawr::vfs::Vfs::mount(mounts);
        if (!mount) return std::u16string(u"(no mount)");
        const auto loaded = shared_language_text_database(mount.value(), "english");
        return loaded ? text(*loaded.value(), key) : std::u16string(u"(refused)");
    };
    expect(remounted("TEXT_B") == u"weak", "the English texts are the kept ones");
    const auto list_file = weak / "EAWR" / "Text" / "English.txt";
    const auto written_at = std::filesystem::last_write_time(list_file);
    write(list_file, "TEXT_A = weak\nTEXT_B = seen\nTEXT_ONLY_ENGLISH = english\nbad line\n");
    std::filesystem::last_write_time(list_file, written_at + std::chrono::seconds(5));
    expect(remounted("TEXT_B") == u"seen", "an edited list of the same size loads anew, also under a stronger list");
    std::filesystem::remove(strong / "EAWR" / "Text" / "English.txt");
    expect(remounted("TEXT_A") == u"weak" && remounted("TEXT_NEW") == u"(none)", "a list that is gone loads anew");
}

// #12477: replaced texts are allowed, so the load check shows them as information beside the one skipped line.
void text_list_report_contracts() {
    eawr::test::ui::TempTree tree("text-list-report");
    const auto write = [&](const std::string& layer, const std::string_view content) {
        const auto* data = reinterpret_cast<const std::byte*>(content.data());
        eawr::test::ui::write_bytes(tree.root / layer / "EAWR" / "Text" / "English.txt", std::vector<std::byte>(data, data + content.size()));
    };
    write("strong", "TEXT_NEW = 1\nbroken line\n");
    write("middle", "TEXT_A = 2\nTEXT_B = 2\nTEXT_C = 2\nTEXT_D = 2\n");
    write("weak", "TEXT_A = 1\nTEXT_B = 1\nTEXT_C = 1\nTEXT_D = 1\n");
    eawr::test::ui::write_bytes(tree.root / "mod" / "Text" / "MasterTextFile_English.dat", encode(sorted({{"TEXT_A", u"mod"}})));
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const char* layer : {"strong", "middle", "weak", "mod"}) mounts.push_back({layer, tree.root / layer, "data", {}});
    const auto files = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(files), "the text list report fixture mounts");
    if (!files) return;
    const auto texts = ui::load_language_text_database(files.value(), "english");
    expect(static_cast<bool>(texts), "the text list report fixture loads");
    if (!texts) return;
    using eawr::core::Severity;
    eawr::loadcheck::Groups groups;
    eawr::loadcheck::add_text_lists(groups, texts.value().diagnostics);
    expect(eawr::loadcheck::count(groups, Severity::warning) == 1U, "one skipped line is one warning");
    expect(eawr::loadcheck::count(groups, Severity::info) == 4U, "every replaced text is information");
    std::size_t line = 0U, replaced = 0U;
    for (const auto& [code, group] : groups) for (const auto& example : group.examples) {
        line += group.severity == Severity::warning && example == "data/eawr/text/english.txt: line 2 is skipped: it has no '='" ? 1U : 0U;
        replaced += group.severity == Severity::info
            && example.ends_with("': the text of middle replaces the one of weak") ? 1U : 0U;
    }
    expect(line == 1U, "the warning's example names the skipped line");
    expect(replaced == 3U, "the information shows replaced texts");
}

// Read-only FoC corpus check (#168 acceptance).
void corpus_contracts() {
    using namespace eawr::data::ui;
    auto filesystem = eawr::test::ui::foc_corpus("text database");
    if (!filesystem) return;

    auto loaded = load_language_text_database(filesystem.value(), "English");
    if (!loaded) std::cerr << eawr::core::format_diagnostic(loaded.error()) << '\n';
    expect(static_cast<bool>(loaded), "FoC English text database loads with every CRC valid");
    if (!loaded) return;
    const auto& database = loaded.value();
    std::size_t excess{};
    for (const auto& duplicate : database.duplicates) excess += duplicate.records.size() - 1U;
    std::cout << "text database corpus: " << database.source.logical_path << " ("
              << database.source.layer_id << ") " << database.entries.size() << " records, "
              << (database.sorted_by_crc ? "sorted" : "not sorted") << " by CRC, "
              << database.duplicates.size() << " duplicated key(s), " << excess
              << " excess record(s)\n";
    for (const auto& diagnostic : database.diagnostics) {
        std::cout << "  " << eawr::core::format_diagnostic(diagnostic) << '\n';
    }
    expect(database.source.layer_id == "expansion", "the FoC text file is used");
    expect(database.entries.size() == 19224U, "FoC holds 19,224 records");
    expect(database.sorted_by_crc, "FoC records are sorted by CRC");
    expect(database.duplicates.size() == 1U && database.duplicates.front().key == "TEXT_END_OF_DATA",
           "TEXT_END_OF_DATA is the only duplicated key");
    expect(excess == 6U, "6 excess TEXT_END_OF_DATA records are reported");
    expect(!database.duplicates.empty() && database.duplicates.front().values_equal,
           "the TEXT_END_OF_DATA copies are identical");
    const auto* mixed = database.find("MBTM00_Galactic");
    const auto* upper = database.find("MBTM00_GALACTIC");
    expect(mixed != nullptr && upper != nullptr && mixed != upper,
           "the corpus holds keys that differ only in case");

    auto credits = load_text_database(filesystem.value(), "Data/Text/CreditsText_English.dat");
    expect(static_cast<bool>(credits), "FoC credits text uses the same layout");
    if (credits) {
        std::cout << "credits text corpus: " << credits.value().entries.size() << " records, "
                  << (credits.value().sorted_by_crc ? "sorted" : "not sorted") << " by CRC, "
                  << credits.value().duplicates.size() << " duplicated key(s)\n";
        expect(!credits.value().sorted_by_crc, "credits text is in display order, not CRC order");
    }
}
} // namespace

void text_database_contracts() {
    crc_contracts();
    layout_contracts();
    crc_mismatch_contracts();
    shared_crc_contracts();
    lookup_contracts();
    missing_key_contracts();
    path_contracts();
    shared_contracts();
    text_list_contracts();
    text_list_report_contracts();
    corpus_contracts();
}
