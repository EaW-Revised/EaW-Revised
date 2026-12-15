#pragma once

// #9031: "Import from game" (docs/ui/keyboard-map.md, KM-I1..KM-I8). FoC's player settings are read through a read-only
// source (the Windows registry, or a text fake in tests) into a settings draft. Engine-free and presentation only:
// nothing here reaches a simulation, a replay or a hash, and nothing ever writes the retail game's settings.

#include "eawr/presentation/ui/settings.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::ui {

// The key the retail game keeps its profiles under, below the player's own registry hive (KM-S1, KM-S4).
inline constexpr std::string_view retail_settings_root = "Software\\Petroglyph\\StarWars FOC";

enum class RetailRead : std::uint8_t { ok, absent, failed };

// A read-only view of the retail game's settings on this PC.
class RetailSource {
public:
    virtual ~RetailSource() = default;
    // False where the retail game keeps no such settings (KM-I8: "Windows only").
    [[nodiscard]] virtual bool supported() const noexcept = 0;
    // The DWORD `name` of `key` (below the root, backslash separated). `failed`: there, but not readable as a DWORD.
    [[nodiscard]] virtual RetailRead dword(std::string_view key, std::string_view name, std::uint32_t& value) const = 0;
    // The scan code (set 1) the player's keyboard layout puts a virtual key on; 0 when none (KM-I4).
    [[nodiscard]] virtual std::uint32_t scan_code(std::uint32_t virtual_key) const = 0;
};

// This PC's settings: the registry below `root` on Windows, an unsupported source elsewhere.
[[nodiscard]] std::shared_ptr<const RetailSource> platform_retail_source(std::string_view root = retail_settings_root);

// A fake from text, for tests and scripted runs, which never read the player's registry. "[key]" starts a key, "name=n" is
// a DWORD of it (a value that is no number reads as `failed`), and a "[layout]" section maps virtual keys to scan codes
// over the US layout. Empty text is a PC without the retail settings.
[[nodiscard]] std::shared_ptr<const RetailSource> text_retail_source(std::string_view text);

enum class RetailState : std::uint8_t { found, absent, unsupported, damaged };

// Where the current profile's key map is (KM-I1) and how many entries it stores (KM-S5: capped at the table's size).
struct RetailPlayerKey final {
    RetailState state{RetailState::absent};
    std::string key;          // "Profiles\Profile<n>\Player"
    std::uint32_t entries{};  // KeySettingsCount, capped
};
[[nodiscard]] RetailPlayerKey locate_retail_player(const RetailSource&);

// A retail virtual key as a key-map key name (KM-I4): keys that every layout keeps in place by their code, character keys
// through the player's layout to the physical position. Empty when the map has no name for it.
[[nodiscard]] std::string_view retail_key_name(const RetailSource&, std::uint32_t virtual_key);

enum class RetailOutcome : std::uint8_t {
    imported, // an override this build reads
    unused,   // stored for a command nothing reads yet (KM-B3, KM-I5)
    kept,     // not imported: a project key or the camera keys hold the chord (KM-I6)
    skipped,  // not imported: no key name, an unknown modifier or an unreadable value (KM-I4)
};
enum class RetailSkip : std::uint8_t { none, key, modifier, unreadable };

struct RetailKeyEntry final {
    std::string_view command;
    RetailOutcome outcome{RetailOutcome::imported};
    RetailSkip skip{RetailSkip::none};
    std::string chord;       // the chord text, `none` for unbound; empty when skipped
    std::string_view holder; // kept: the project command that holds the chord; empty for the camera keys
};

struct RetailKeyImport final {
    RetailState state{RetailState::absent};
    std::vector<RetailKeyEntry> entries; // only those that differ from the retail default (KM-I3), in index order
    [[nodiscard]] std::size_t count(RetailOutcome outcome) const noexcept;
};

// KM-I2..KM-I6: writes the player's changed retail keys into `draft.keys`. Anything but `found` changes nothing.
[[nodiscard]] RetailKeyImport import_retail_keys(const RetailSource&, PlayerSettings& draft);

// KM-I9: how many of the other settings an import changed, by the options page they belong to.
struct RetailOptionsImport final {
    std::size_t sound{};
    std::size_t video{};
    std::size_t game{};
    [[nodiscard]] std::size_t total() const noexcept { return sound + video + game; }
};

// KM-I9: the retail options this build keeps a setting for, written into `draft` where the player's retail value differs
// from the retail game's own initial one. Anything but a found profile changes nothing.
[[nodiscard]] RetailOptionsImport import_retail_options(const RetailSource&, PlayerSettings& draft);

// KM-I7, KM-I8: the result line under the rows.
[[nodiscard]] std::string retail_import_summary(const RetailKeyImport&, const RetailOptionsImport& = {});

} // namespace eawr::presentation::ui
