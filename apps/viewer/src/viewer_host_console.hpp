#pragma once

// DC-2 (#8371): the console's view of the running viewer host (private to the viewer host translation units: the
// host owns it through a unique_ptr, so its definition must be visible wherever the host is destroyed).

#include "viewer_host.hpp"

#include "eawr/core/build_identity.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/console/battle.hpp"
#include "eawr/presentation/console/galaxy.hpp"
#include "eawr/presentation/console/session.hpp"

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend {

namespace console_detail {

// The menus register no names; a skirmish battle and the galaxy of a campaign (DC-5 #8378) lend their own through the battle
// and galaxy consoles below. `list <kind>` and Tab then simply find nothing to offer on a menu.
struct NoNames final : console::NameIndex {
    [[nodiscard]] std::vector<console::Name> names(console::ArgumentType) const override { return {}; }
};

} // namespace console_detail

// The ConsoleContext of the mode that is running, looked up at each call: the front end, a skirmish battle (space or
// land), the galaxy of a campaign and a battle inside a campaign. The overlay never talks to a mode directly.
struct ViewerHost::ConsoleBridge final : console::ConsoleHost {
    explicit ConsoleBridge(ViewerHost& host) : host_(host), lookup_(empty_) {}

    [[nodiscard]] console::Context context() const override {
        if (host_.galactic_mode_) return host_.galactic_mode_->console_facts().battle ? console::Context::gc_battle : console::Context::galaxy;
        if (host_.map_mode_) return console::Context::skirmish;
        return console::Context::menu;
    }
    [[nodiscard]] const console::NameIndex& names() const override {
        if (const auto* battle = battle_console(); battle != nullptr && battle->active()) return battle->names();
        if (const auto* galaxy = galaxy_console(); galaxy != nullptr && galaxy->active()) return galaxy->names();
        return names_;
    }
    // Skirmishes and campaign battles lend their facts and command path; the battle setup carries the permission.
    [[nodiscard]] console::CheatStatus cheats() const override {
        if (const auto* battle = battle_console()) return battle->cheats();
        if (const auto* galaxy = galaxy_console()) return galaxy->cheats();
        return {};
    }
    // In multiplayer the console opens only where the host allowed cheats: read from the same agreed flag (DC-7 #8374 sets it).
    [[nodiscard]] bool host_cheats() const override { return multiplayer() && cheats().permitted; }
    [[nodiscard]] const std::vector<console::Command>& mode_commands() const override {
        if (const auto* battle = battle_console()) return battle->commands();
        if (const auto* galaxy = galaxy_console()) return galaxy->commands();
        return ConsoleHost::mode_commands();
    }
    ModeOutcome run_mode_command(const std::string_view line) override {
        if (auto* battle = battle_console()) {
            auto outcome = battle->run(line, *this);
            if (!outcome.refused) watch_frames_ = refusal_watch_frames; // a queued command may be refused a few ticks later (#9969)
            return outcome;
        }
        if (auto* galaxy = galaxy_console()) return galaxy->run(line, *this);
        return {true, text("TEXT_EAWR_CONSOLE_ERROR_CONTEXT")};
    }
    [[nodiscard]] std::string text(const std::string_view key) const override {
        return data::ui::to_utf8(lookup_.text(key));
    }
    std::optional<bool> set_perf_overlay(const std::optional<bool> shown) override {
        if (host_.galactic_mode_) return host_.galactic_mode_->perf_overlay(shown);
        if (host_.map_mode_) return host_.map_mode_->perf_overlay(shown);
        return std::nullopt; // the menus draw no performance overlay yet
    }
    [[nodiscard]] std::string version() const override {
        std::string text = "EAWR " + std::string(core::build_identity());
        if (!host_.active_content_profile_.empty()) text += "\nContent: " + host_.active_content_profile_;
        return text;
    }
    [[nodiscard]] bool game_active() const override { return host_.galactic_mode_ || host_.map_mode_; }
    [[nodiscard]] bool multiplayer() const override {
        if (host_.galactic_mode_) return host_.galactic_mode_->console_facts().multiplayer;
        return host_.map_mode_ && host_.map_mode_->console_multiplayer();
    }
    // #9969: the battle's later refusals of commands this console queued. Only asked for a while after a command is sent.
    std::vector<std::string> take_notices() override {
        if (watch_frames_ == 0) return {};
        --watch_frames_;
        if (auto* battle = battle_console()) return battle->refusals(*this);
        return {};
    }
    void log(const std::string_view line) override {
        godot::UtilityFunctions::print(godot::String("[console] ") + godot::String::utf8(std::string(line).c_str()));
    }

private:
    // The battle console of the running skirmish or campaign battle, rebound when the battle changes.
    console::BattleConsole* battle_console() const {
        console::BattleLink* link = nullptr;
        if (host_.galactic_mode_) {
            if (host_.galactic_mode_->console_facts().battle) link = host_.galactic_mode_->console_battle();
        } else if (host_.map_mode_) {
            link = &host_.map_mode_->console_battle();
        }
        if (link == nullptr) return nullptr;
        if (battle_link_ != link) {
            battle_ = std::make_unique<console::BattleConsole>(*link);
            battle_link_ = link;
        }
        return battle_.get();
    }

    // DC-5 (#8378): the galaxy console of the running campaign while its galaxy map is on screen (a battle of the campaign is
    // not attached yet); null elsewhere.
    console::GalaxyConsole* galaxy_console() const {
        if (!host_.galactic_mode_ || host_.galactic_mode_->console_facts().battle) return nullptr;
        auto& link = host_.galactic_mode_->console_galaxy();
        if (galaxy_link_ != &link) {
            galaxy_ = std::make_unique<console::GalaxyConsole>(link);
            galaxy_link_ = &link;
        }
        return galaxy_.get();
    }

    static constexpr std::uint32_t refusal_watch_frames = 3600; // about a minute of frames: far past a multiplayer input delay
    std::uint32_t watch_frames_{};
    ViewerHost& host_;
    mutable console::GalaxyLink* galaxy_link_{};
    mutable std::unique_ptr<console::GalaxyConsole> galaxy_;
    mutable console::BattleLink* battle_link_{};
    mutable std::unique_ptr<console::BattleConsole> battle_;
    console_detail::NoNames names_;
    data::ui::TextDatabase empty_; // the built-in English texts; a mounted language database is not consulted yet
    mutable data::ui::TextLookup lookup_;
};

} // namespace eawr::presentation::godot_backend
