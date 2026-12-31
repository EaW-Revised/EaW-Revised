#include <set>
#include "cli_galactic_install.hpp"
#include "cli_galactic_install_report.hpp"
#include "cli_galactic_save_loop.hpp"
#include "cli_memory_checkpoint.hpp"
#include "galactic_lobby_backend.hpp"

#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/auto_resolve_strength.hpp"
#include "eawr/campaign/auto_resolve_profile_content.hpp"
#include "eawr/campaign/auto_resolve_settings.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/shared_unit_tables.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/gc_ai_stats.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/synchronized_log.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include "eawr/script/foc/galactic_ai.hpp"

#include <array>
#include "eawr/diagnostics/gc_memory.hpp"
#include <fstream>
#include <thread>
#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <mutex>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace sim_headless::cli {

namespace {

namespace gc = eawr::sim::galactic;
namespace cp = eawr::campaign;

using Report = InstalledCampaignReport;

[[nodiscard]] std::string quoted(const std::string& text) { return eawr::core::json_quote(text); }

// Diagnostics a stage went on without: counts by code, plus every message as a fact so nothing is silent.
void diagnostics_fact(Report& report, const std::string& stage, const std::span<const eawr::core::Diagnostic> rows) {
    std::map<std::string, std::size_t> by_code;
    std::ostringstream messages;
    messages << '[';
    for (std::size_t i = 0; i < rows.size(); ++i) {
        ++by_code[rows[i].code];
        messages << (i ? ",\n      " : "\n      ") << quoted(rows[i].code + ": " + rows[i].message);
    }
    messages << "\n    ]";
    report.fact(stage + "_diagnostics", messages.str());
    std::ostringstream detail;
    detail << rows.size() << " diagnostics";
    for (const auto& [code, count] : by_code) detail << ' ' << code << '=' << count;
    std::cout << "       " << stage << ": " << detail.str() << '\n';
}

// The human player's side of a started campaign: one fleet move, one purchase, the fiscal clock. Each result is a
// stage line; nothing here changes the session beyond ordinary player commands.
void gameplay(Report& report, gc::GalacticSession& session, const eawr::platform::ThreadWorkerAdapter& executor,
    const std::uint64_t play_ticks, const std::string& buy_name, const std::span<const eawr::campaign::FleetTypeBinding> bindings) {
    const auto first = session.snapshot();
    gc::SeatId seat_id{};
    gc::PlayerId player{};
    for (const auto& row : first->seats()) {
        if (row.kind == gc::SeatKind::human && row.active) {
            seat_id = row.seat_id;
            player = row.player;
            break;
        }
    }
    if (!player) {
        report.note("play", false, "no active human seat");
        return;
    }
    std::uint64_t sequence = 0;
    const auto submit = [&](gc::CommandPayload payload) {
        return session.submit(gc::GameCommand{{session.completed_tick() + 1, seat_id, ++sequence}, std::move(payload)});
    };
    const auto credits_of = [&](const gc::GalacticSnapshot& snapshot) -> std::int64_t {
        if (!snapshot.player_economy()) return -1;
        for (const auto& row : snapshot.player_economy()->players)
            if (row.player == player) return row.credits.trunc_to_integer();
        return -1;
    };
    // A failed step ends the gameplay stage with its diagnostic; it is never read as "still travelling" or "not produced".
    std::string step_error;
    const auto advance = [&]() {
        const auto stepped = session.step(executor);
        if (!stepped) step_error = eawr::core::format_diagnostic(stepped.error());
        return bool(stepped);
    };
    const auto start_cycle = first->clock().fiscal_cycle;
    const auto start_credits = credits_of(*first);

    // Fleet move: the first human fleet in orbit with a route out of its planet.
    bool moved = false;
    std::string refusal;
    for (const auto& fleet : first->fleets()) {
        if (moved || fleet.owner != player || fleet.motion.transit || fleet.members.empty()) continue;
        for (const auto& route : first->routes()) {
            if (route.from != fleet.orbit && route.to != fleet.orbit) continue;
            const auto destination = route.from == fleet.orbit ? route.to : route.from;
            gc::MoveFleet order;
            order.fleet = fleet.id;
            order.path = {fleet.orbit, destination};
            if (const auto sent = submit(order); !sent) {
                if (refusal.empty()) refusal = eawr::core::format_diagnostic(sent.error());
                continue;
            }
            std::uint64_t ticks = 0;
            bool arrived = false;
            while (ticks < play_ticks && !arrived) {
                if (!advance()) break;
                ++ticks;
                for (const auto& now : session.snapshot()->fleets())
                    if (now.id == fleet.id) arrived = now.orbit == destination && !now.motion.transit;
            }
            report.note("play-move", arrived, "fleet " + std::to_string(fleet.id) + " from planet " + std::to_string(fleet.orbit)
                + " to planet " + std::to_string(destination) + (arrived ? " arrived after " : " still travelling after ")
                + std::to_string(ticks) + " ticks" + (step_error.empty() ? std::string{} : "; step failed: " + step_error));
            if (!step_error.empty()) return;
            moved = true;
            break;
        }
    }
    if (!moved) report.note("play-move", false, "no human fleet could be ordered along a route; first refusal: "
        + (refusal.empty() ? std::string("none (no human fleet in orbit with a route)") : refusal));

    // Production: the cheapest allowed space unit on any planet the human may build on.
    const auto now = session.snapshot();
    const gc::ObservedProductionOffer* best = nullptr;
    for (const auto& offer : now->production_offers()) {
        if (offer.player != player || offer.admission != gc::ProductionAdmission::allowed || !offer.price
            || offer.kind != gc::ProductionKind::unit || offer.domain != gc::ProductionDomain::space
            || offer.price->trunc_to_integer() < 100) continue; // a priced unit, not a one-credit information card
        if (!best || offer.price->raw() < best->price->raw()) best = &offer;
    }
    if (!best) {
        report.note("play-build", false, "no allowed space unit offer for the human player");
    } else {
        const auto planet = best->planet;
        const auto type = best->type;
        const auto domain = best->domain;
        const auto price = best->price->trunc_to_integer();
        const auto fleets_before = static_cast<std::size_t>(std::count_if(now->fleets().begin(), now->fleets().end(),
            [&](const auto& fleet) { return fleet.owner == player && fleet.orbit == planet; }));
        gc::ProductionCommand order;
        order.planet = planet;
        order.type = type;
        order.action = gc::ProductionAction::buy;
        order.domain = domain;
        const auto accepted = submit(order);
        if (!accepted) {
            report.note("play-build", false, "purchase refused: " + eawr::core::format_diagnostic(accepted.error()));
        } else {
            std::uint64_t ticks = 0;
            bool built = false;
            while (ticks < play_ticks && !built) {
                if (!advance()) break;
                ++ticks;
                const auto current = session.snapshot();
                const auto count = std::count_if(current->fleets().begin(), current->fleets().end(),
                    [&](const auto& fleet) { return fleet.owner == player && fleet.orbit == planet; });
                built = static_cast<std::size_t>(count) > fleets_before;
            }
            report.note("play-build", built, "type " + std::to_string(type) + " at planet " + std::to_string(planet) + " price "
                + std::to_string(price) + (built ? " produced after " : " not produced after ") + std::to_string(ticks) + " ticks"
                + (step_error.empty() ? std::string{} : "; step failed: " + step_error));
            if (!step_error.empty()) return;
        }
    }

    // Income of a purchased structure (#10028): the human's credits per fiscal cycle before and after one structure is bought,
    // with the modifiers the economy forecast publishes for the planet it stands on.
    if (!buy_name.empty()) {
        const auto wanted = std::find_if(bindings.begin(), bindings.end(), [&](const auto& row) {
            return eawr::core::iequals(row.original_type, buy_name); });
        const auto cycle_credits = [&](const std::size_t cycles) {
            std::vector<std::int64_t> out;
            auto cycle = session.snapshot()->clock().fiscal_cycle;
            auto last = credits_of(*session.snapshot());
            for (std::uint64_t ticks = 0; ticks < play_ticks * 4 && out.size() < cycles; ++ticks) {
                if (!advance()) break;
                const auto current = session.snapshot();
                if (current->clock().fiscal_cycle == cycle) continue;
                cycle = current->clock().fiscal_cycle;
                out.push_back(credits_of(*current) - last);
                last = credits_of(*current);
            }
            return out;
        };
        const auto join = [](const std::vector<std::int64_t>& values) {
            std::string text;
            for (const auto value : values) text += (text.empty() ? "" : ", ") + std::to_string(value);
            return "[" + text + "]";
        };
        if (wanted == bindings.end()) {
            report.note("play-income", false, "structure type " + buy_name + " is not bound in this campaign");
        } else {
            const auto before = cycle_credits(3);
            const auto offers = session.snapshot()->production_offers();
            const auto offer = std::find_if(offers.begin(), offers.end(), [&](const auto& row) {
                return row.player == player && row.type == wanted->id && row.admission == gc::ProductionAdmission::allowed; });
            if (offer == offers.end()) {
                report.note("play-income", false, "no allowed offer of " + buy_name + " for the human player; credits per cycle " + join(before));
            } else {
                const auto planet = offer->planet;
                const auto price = offer->price ? offer->price->trunc_to_integer() : -1;
                gc::ProductionCommand order;
                order.planet = planet; order.type = wanted->id; order.action = gc::ProductionAction::buy; order.domain = offer->domain;
                const auto accepted = submit(order);
                if (!accepted) {
                    report.note("play-income", false, "purchase of " + buy_name + " refused: " + eawr::core::format_diagnostic(accepted.error()));
                } else {
                    (void)cycle_credits(2); // the purchase price and the build time pass here
                    const auto after = cycle_credits(3);
                    std::string modifiers;
                    if (const auto* forecast = session.snapshot()->economy_forecast()) for (const auto& row : forecast->planets) {
                        if (row.planet != planet || !row.modifiers) continue;
                        for (const auto& modifier : *row.modifiers)
                            modifiers += " (type " + std::to_string(modifier.source_type) + " "
                                + std::to_string(modifier.income.trunc_to_integer()) + ")";
                    }
                    report.note("play-income", true, "credits per fiscal cycle before buying " + buy_name + " " + join(before)
                        + "; after (planet " + std::to_string(planet) + ", price " + std::to_string(price) + ") " + join(after)
                        + "; planet modifiers:" + (modifiers.empty() ? std::string(" none published") : modifiers));
                }
            }
        }
    }

    // Days: let the fiscal clock run three more cycles past the orders (bounded by the same step budget per cycle).
    const auto target_cycle = session.snapshot()->clock().fiscal_cycle + 3;
    for (std::uint64_t ticks = 0; ticks < play_ticks * 3 && session.snapshot()->clock().fiscal_cycle < target_cycle; ++ticks)
        if (!advance()) break;
    const auto end = session.snapshot();
    report.note("play-days", step_error.empty() && end->clock().fiscal_cycle >= start_cycle,
        "fiscal cycle " + std::to_string(start_cycle) + " -> " + std::to_string(end->clock().fiscal_cycle) + ", tick "
            + std::to_string(end->completed_tick()) + ", human credits " + std::to_string(start_credits) + " -> "
            + std::to_string(credits_of(*end)) + (step_error.empty() ? std::string{} : "; step failed: " + step_error));
}

} // namespace

int run_installed_campaign(const InstalledCampaignRequest& request) {
    static std::string trace_filter;
    trace_filter = request.perception_trace;
    struct TraceScope {
        ~TraceScope() { eawr::script::foc::galactic_ai::observe_perception_failures(nullptr); }
    } trace_scope;
    if (!trace_filter.empty()) eawr::script::foc::galactic_ai::observe_perception_failures(
        [](std::string_view equation, gc::PlayerId player, gc::PlanetId target, std::span<const std::string> tokens) {
            if (equation != trace_filter) return;
            std::ostringstream output;
            output << "gc-perception-unavailable equation=" << equation << " player=" << player << " target=" << target << " lookup=";
            for (std::size_t i = 0; i < tokens.size(); ++i) output << (i ? "." : "") << tokens[i];
            output << '\n';
            eawr::core::write_synchronized(std::clog, output.str());
        });

    Report report;
    report.fact("seed", std::to_string(request.seed));
    const auto finish = [&](const int code) {
        if (!request.report_path.empty() && !report.write(request.report_path)) {
            std::cerr << "could not write " << request.report_path << '\n';
            return 4;
        }
        return code;
    };
    const auto fail = [&](const std::string& stage, const eawr::core::Diagnostic& diagnostic) {
        report.note(stage, false, eawr::core::format_diagnostic(diagnostic));
        return finish(3);
    };

    const std::filesystem::path root(request.game_root);
    auto layers = request.mod_root.empty() ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(request.mod_root);
    layers.emplace_back("expansion", root / "corruption" / "Data");
    layers.emplace_back("base", root / "GameData" / "Data");
    auto chain = eawr::vfs::resolve_manifest_chain(layers);
    if (!chain) return fail("mount", chain.error());
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : chain.value()) mounts.push_back(std::move(manifest.mount));
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    if (!filesystem) return fail("mount", filesystem.error());
    report.note("mount", true, std::to_string(mounts.size()) + " layers");

    const auto profile = request.mod_root.empty() ? eawr::data::Profile::foc : eawr::data::Profile::remake;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), profile);
    if (!catalog) return fail("catalog", catalog.error());
    {
        std::map<std::string, std::size_t> by_code;
        for (const auto& diagnostic : catalog.value().diagnostics) ++by_code[diagnostic.code];
        std::ostringstream detail;
        detail << catalog.value().diagnostics.size() << " diagnostics";
        for (const auto& [code, count] : by_code) detail << ' ' << code << '=' << count;
        report.note("catalog", true, detail.str());
    }

    if (request.lobby_prepare) {
        namespace viewer = eawr::presentation::godot_backend;
        namespace net = eawr::net;
        using Clock = std::chrono::steady_clock;
        const auto milliseconds = [](const Clock::duration elapsed) {
            return std::to_string(std::chrono::duration<double, std::milli>(elapsed).count());
        };
        auto files = std::make_shared<const eawr::vfs::Vfs>(std::move(filesystem).value());
        const auto load_started = Clock::now();
        viewer::GalacticLobbyBackend backend([&]() {
            return viewer::load_galactic_lobby_content(*files, catalog.value().catalog, files);
        });
        const auto& campaigns = backend.campaigns();
        report.fact("lobby_content_ms", milliseconds(Clock::now() - load_started));
        if (const auto error = backend.load_error()) return fail("lobby-content", *error);
        const gc::MpLobbyCampaign* selected = nullptr;
        std::size_t largest{};
        std::string hostable; // every campaign a lobby could host, so a chain's big campaign can be named explicitly
        for (const auto& campaign : campaigns) {
            // A test harness choice, not the lobby's rule (D8, #8071: a room plans the host's row and players claim the others): the
            // install run is a deliberate two-human run, so it plans two rows here and below. This only asks "could a room host it".
            const auto options = net::default_galactic_lobby_options(campaign, "normal", request.seed, 3, 2);
            if (!options || std::none_of(options.value().rows.begin(), options.value().rows.end(),
                [](const auto& row) { return row.human; })) continue;
            hostable += campaign.name + ":" + std::to_string(campaign.planet_points.size()) + ";";
            if (request.campaign != "auto") {
                if (cp::find_mp_lobby_campaign(campaigns, request.campaign) == &campaign) selected = &campaign;
            } else {
                // Catalog order breaks ties; selection uses authored size, never a stock campaign-name list.
                const auto size = campaign.planet_points.size();
                if (!selected || size > largest) { selected = &campaign; largest = size; }
            }
        }
        report.fact("lobby_hostable", eawr::core::json_quote(hostable));
        if (!selected) {
            report.note("lobby-campaign", false, "no hostable lobby campaign matches the requested name");
            return finish(3);
        }
        auto options = net::default_galactic_lobby_options(*selected, "normal", request.seed, 3, 2); // harness choice: the install run seats two human sides on purpose (see above)
        if (!options) return fail("lobby-options", options.error());
        auto encoded = net::encode_galactic_lobby_game(options.value());
        if (!encoded) return fail("lobby-options", encoded.error());
        net::LobbySnapshot snapshot;
        snapshot.game = std::move(encoded).value();
        snapshot.phase = net::LobbyPhase::starting;
        snapshot.frozen_revision = snapshot.revision;
        snapshot.start_attempt[0] = 1;
        std::vector<net::SetupSeat> seats;
        std::uint32_t side{};
        for (const auto& row : options.value().rows) {
            if (!row.human) continue;
            ++side;
            const auto index = static_cast<std::uint32_t>(seats.size());
            snapshot.seats.push_back({index, eawr::sim::SeatId{index + 1}, row.player,
                {"timing" + std::to_string(side), row.faction, 0, side, row.player}, true});
            seats.push_back({index, {index + 1}, row.player});
        }
        // Co-op entries have one human side: two peers share it, as the real co-op lobby permits.
        if (seats.size() == 1) {
            auto guest = snapshot.seats.front();
            guest.peer = 1; guest.seat = {2};
            guest.selection.name = "timing-guest"; // seat names are unique per room
            snapshot.seats.push_back(guest);
            seats.push_back({1, {2}, guest.player});
        }
        report.fact("lobby_campaign", quoted(selected->name));
        report.fact("lobby_planets", std::to_string(selected->planet_points.size()));
        report.fact("lobby_seats", std::to_string(seats.size()));
        report.note("lobby-content", true, selected->name);
        const auto prepare_started = Clock::now();
        const auto inputs = backend.preparation_inputs(snapshot, seats);
        if (!inputs) return fail("lobby-inputs", inputs.error());
        const auto mounts = backend.preparation_mounts(snapshot, nullptr);
        if (!mounts) return fail("lobby-mounts", mounts.error());
        const auto offer = backend.offer(snapshot, seats);
        report.fact("lobby_prepare_ms", milliseconds(Clock::now() - prepare_started));
        if (!offer) return fail("lobby-prepare", offer.error());
        const auto identify_started = Clock::now();
        const auto identity = backend.identify(offer.value());
        report.fact("lobby_identify_ms", milliseconds(Clock::now() - identify_started));
        if (!identity) return fail("lobby-identify", identity.error());
        report.note("lobby-prepare", true, "production preparation and local agreement completed; no gameplay ticks");
        return finish(0);
    }

    const auto data = eawr::data::galactic::load_galactic_data(filesystem.value(), catalog.value().catalog);
    if (!data) return fail("galactic-data", data.error());
    {
        std::map<std::string, std::size_t> families;
        for (const auto& issue : data.value().issues) {
            ++families[std::string(eawr::data::galactic::to_string(issue.kind)) + ' ' + issue.tag];
        }
        std::ostringstream facts;
        facts << '{';
        bool first = true;
        for (const auto& [family, count] : families) {
            facts << (first ? "" : ", ") << quoted(family) << ": " << count;
            first = false;
        }
        facts << '}';
        report.fact("issue_families", facts.str());
        std::ostringstream rows;
        rows << '[';
        for (std::size_t i = 0; i < data.value().issues.size(); ++i) {
            const auto& issue = data.value().issues[i];
            rows << (i ? ",\n      " : "\n      ") << "{\"kind\": " << quoted(std::string(eawr::data::galactic::to_string(issue.kind)))
                 << ", \"file\": " << quoted(issue.file) << ", \"line\": " << issue.line << ", \"owner\": " << quoted(issue.owner)
                 << ", \"tag\": " << quoted(issue.tag) << ", \"value\": " << quoted(issue.value)
                 << ", \"reason\": " << quoted(issue.reason) << '}';
        }
        rows << "\n    ]";
        report.fact("issues", rows.str());
        for (const auto& [family, count] : families) std::cout << "       issue " << family << " x" << count << '\n';
        std::ostringstream detail;
        detail << data.value().campaigns.size() << " campaigns, " << data.value().planets.size() << " planets, "
               << data.value().trade_routes.size() << " routes, " << data.value().factions.size() << " factions, "
               << data.value().issues.size() << " issues";
        report.note("galactic-data", true, detail.str());
    }

    std::string campaign_name = request.campaign;
    if (!request.auto_resolve_report.empty() && campaign_name == "auto") {
        std::size_t largest{};
        for (const auto& campaign : data.value().campaigns)
            if (campaign.planets.size() > largest) { largest = campaign.planets.size(); campaign_name = campaign.name; }
    }
    const auto* source = data.value().campaign(campaign_name);
    if (source == nullptr) {
        report.note("campaign", false, "no campaign named \"" + request.campaign + "\" in the loaded data");
        return finish(3);
    }
    {
        std::ostringstream detail;
        detail << source->locations.size() << " locations, " << source->planets.size() << " planets, "
               << source->trade_routes.size() << " routes, " << source->starting_forces.size() << " starting forces";
        report.note("campaign", true, detail.str());
    }

    const auto referenced = cp::campaign_referenced_types(data.value(), campaign_name);
    const auto types = eawr::units::galactic_type_table(catalog.value().catalog, false, referenced);
    {
        std::map<std::string, std::size_t> families;
        std::map<std::string, std::string> samples;
        for (const auto& issue : types.issues) {
            const auto family = std::string(eawr::data::galactic::to_string(issue.kind)) + ' ' + issue.tag;
            if (++families[family] == 1) samples.emplace(family, issue.owner + ": " + issue.reason);
        }
        std::ostringstream facts;
        facts << '{';
        bool first = true;
        for (const auto& [family, count] : families) {
            facts << (first ? "" : ", ") << quoted(family) << ": " << count;
            first = false;
        }
        facts << '}';
        report.fact("type_issue_families", facts.str());
        for (const auto& [family, count] : families)
            std::cout << "       type issue " << family << " x" << count << " (first: " << samples[family] << ")\n";
    }
    report.note("types", true, std::to_string(types.types.size()) + " galactic types");

    cp::CampaignSetupOptions options;
    options.seed = request.seed;
    // The same entry rules and human faction the lobby applies: a multiplayer entry authors no starting faction.
    options.rules_flavour = cp::campaign_rules_flavour(*source);
    const auto human_faction = cp::local_start_faction(data.value(), *source);
    for (const auto& faction : data.value().factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool local = !human_faction.empty() && faction.name == human_faction;
        if (local) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) {
            options.seats.push_back({gc::SeatId{id}, id, local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true,
                local ? id : 0});
        }
    }
    std::vector<std::string> originals;
    for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    for (const auto& original : originals) options.types.push_back({options.types.size() + 1, original});

    const std::string difficulty = "Normal_Default";
    if (!request.auto_resolve_report.empty()) {
        using Clock = std::chrono::steady_clock;
        const auto milliseconds = [](const Clock::time_point since) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count();
        };
        const auto plan = cp::plan_live_campaign_setup(filesystem.value(), data.value(), types, campaign_name, options, difficulty);
        if (!plan) return fail("auto-resolve-plan", plan.error());
        const auto shared = cp::prepare_shared_unit_tables(filesystem.value(), catalog.value().catalog, plan.value());
        if (!shared) return fail("auto-resolve-tables", shared.error());
        const eawr::platform::ThreadWorkerAdapter workers(request.workers);
        const auto inputs_started = Clock::now();
        const auto inputs = cp::prepare_auto_resolver_inputs(filesystem.value(), catalog.value().catalog, data.value(), types,
            plan.value(), shared.value(), std::shared_ptr<const eawr::vfs::Vfs>(std::shared_ptr<void>{}, &filesystem.value()));
        const auto inputs_ms = milliseconds(inputs_started);
        if (!inputs) return fail("auto-resolve-inputs", inputs.error());
        std::ostringstream text;
        text << "campaign " << campaign_name << "; mod " << (request.mod_root.empty() ? std::string("none") : request.mod_root.string())
             << "\nresolver inputs " << inputs_ms << " ms after the shared unit tables, " << request.workers << " workers\n";
        // What the modern rules add to a load: preparing the source, then building, and the same result on every worker count.
        const auto source_started = Clock::now();
        const auto source = cp::prepare_auto_resolve_profiles(shared.value()->tables(), types, {},
            cp::load_auto_resolve_profile_tuning(filesystem.value()), &workers);
        cp::read_auto_resolve_sizes(*source, catalog.value().catalog);
        text << "space: source preparation " << milliseconds(source_started) << " ms on " << request.workers << " workers\n";
        // Every raw field and note as text: equal digests of two builds mean equal profiles (#14030).
        const auto digest = [](const cp::AutoResolveProfiles& value, const std::vector<eawr::core::LoadNote>& notes) {
            std::ostringstream raw;
            const auto number = [&](const auto item) { raw << static_cast<long long>(item) << ' '; };
            const auto word = [&](const std::string& item) { raw << item.size() << ':' << item << ' '; };
            const auto fixed = [&](const eawr::sim::math::Fixed item) { raw << item.raw() << ' '; };
            const auto all = [&](const auto& items, const auto& one) {
                raw << '[' << items.size() << ' ';
                for (const auto& item : items) one(item);
            };
            const auto craft = [&](const cp::AutoResolveCraft& row) {
                number(row.type); number(row.starting); number(row.reserve); fixed(row.release_seconds); };
            all(value.types, [&](const cp::AutoResolveProfile& row) {
                word(row.type); number(row.category); number(row.armour_type); number(row.shield_type); number(row.role_mask);
                all(row.weapons, [&](const cp::AutoResolveWeapon& gun) {
                    number(gun.damage_type); all(gun.targets, number); fixed(gun.range); fixed(gun.dps); number(gun.shield_only);
                    number(gun.ignores_shields); number(gun.exclusions); fixed(gun.shots); fixed(gun.ready_frames);
                    fixed(gun.travel_frames); fixed(gun.first_damage); number(gun.diminishing); all(gun.repeat_factor, fixed);
                    all(gun.hit_share, fixed);
                });
                all(row.mounts, [&](const cp::AutoResolveProfile::Mount& mount) { fixed(mount.shots); fixed(mount.bearing_shots); });
                fixed(row.first_factor); number(row.repeat_mask);
                all(row.mixed_repeat, [&](const auto& cell) { number(cell.first.first); number(cell.first.second); fixed(cell.second); });
                for (const auto item : {row.hull, row.shields, row.recharge, row.range, row.speed}) fixed(item);
                all(row.craft, craft);
                for (const auto& tier : row.tier_craft) all(tier, craft);
                all(row.bonuses, [&](const cp::AutoResolveBonus& bonus) {
                    all(bonus.recipients, number); number(bonus.stacking_category); number(bonus.faction); number(bonus.self);
                    all(bonus.percentages, fixed); number(bonus.player_wide); number(bonus.enabled);
                    all(bonus.player_overrides, [&](const auto& lock) { number(lock.first); number(lock.second); });
                });
                for (const bool item : {row.hero, row.station, row.transport, row.immune, row.superweapon, row.counters_superweapon,
                         row.fallback}) number(item);
                for (const auto item : {row.attack, row.durability, row.build_cost, row.combat_power}) fixed(item);
                word(row.fallback_reason);
                if (value.land) number(row.members); // a space digest stays comparable with earlier builds
            });
            all(value.player_factions, [&](const auto& row) { number(row.first); number(row.second); });
            for (const auto* names : {&value.categories, &value.damage_types, &value.armour_types}) all(*names, word);
            fixed(value.recharge_seconds);
            all(value.half_widths, fixed);
            for (const auto* table : {&value.armour, &value.shields}) all(*table, [&](const auto& row) { all(row, fixed); });
            all(notes, [&](const eawr::core::LoadNote& note) {
                word(note.code); word(note.object); word(note.tag); word(note.effective_value); word(note.message); });
            const auto bytes = raw.str();
            return eawr::core::sha256_hex({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
        };
        std::optional<cp::AutoResolveProfiles> first;
        std::vector<eawr::core::LoadNote> first_notes;
        bool equal = true;
        for (const std::size_t count : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            const eawr::platform::ThreadWorkerAdapter pool(count);
            const auto started = Clock::now();
            std::vector<eawr::core::LoadNote> notes;
            auto profiles = cp::build_auto_resolve_profiles(*source, pool, &notes);
            const auto cost = milliseconds(started);
            if (!profiles) return fail("auto-resolve-profiles", profiles.error());
            if (!first) {
                first = std::move(profiles).value();
                first_notes = std::move(notes);
            } else equal = equal && profiles.value() == *first && notes == first_notes;
            text << "space: profile build " << cost << " ms on " << count << " workers\n";
        }
        text << "space: equal on 1/2/4/8 workers: " << (equal ? "yes" : "NO") << '\n';
        text << "space: raw profile and note digest " << digest(*first, first_notes) << '\n';
        // The land side. A load reads its tables beside the space build; here each part is timed by itself.
        const auto pick_started = Clock::now();
        auto land_types = cp::auto_resolve_land_types(catalog.value().catalog, types, &workers);
        text << "land: " << land_types.size() << " types picked in " << milliseconds(pick_started) << " ms on " << request.workers << " workers\n";
        const auto land_started = Clock::now();
        const auto land_source = cp::load_auto_resolve_land_source(filesystem.value(), catalog.value().catalog, types,
            std::move(land_types), {}, cp::read_auto_resolve_settings(filesystem.value()).land_rules);
        if (!land_source) return fail("auto-resolve-land", land_source.error());
        text << "land: unit tables and source " << milliseconds(land_started) << " ms on one thread\n";
        std::optional<cp::AutoResolveProfiles> land;
        std::vector<eawr::core::LoadNote> land_notes;
        bool land_equal = true;
        for (const std::size_t count : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            const eawr::platform::ThreadWorkerAdapter pool(count);
            const auto started = Clock::now();
            std::vector<eawr::core::LoadNote> notes;
            auto built = cp::build_auto_resolve_profiles(*land_source.value(), pool, &notes);
            const auto cost = milliseconds(started);
            if (!built) return fail("auto-resolve-land-profiles", built.error());
            if (!land) {
                land = std::move(built).value();
                land_notes = std::move(notes);
            } else land_equal = land_equal && built.value() == *land && notes == land_notes;
            text << "land: profile build " << cost << " ms on " << count << " workers\n";
        }
        text << "land: equal on 1/2/4/8 workers: " << (land_equal ? "yes" : "NO") << '\n';
        text << "land: raw profile and note digest " << digest(*land, land_notes) << '\n';
        equal = equal && land_equal;
        eawr::core::gc_load::trace.begin("auto_resolve_profiles", true);
        // As a load does it, except that the parts above left the merged objects in the catalog.
        const auto both_started = Clock::now();
        static_cast<void>(cp::auto_resolver_land_profiles(*inputs.value(), &workers));
        const auto& profiles = cp::auto_resolver_profiles(*inputs.value());
        text << "space and land as in a load " << milliseconds(both_started) << " ms on " << request.workers << " workers; phases:\n";
        text << eawr::core::gc_load::trace.finish("report").value_or("") << '\n';
        {
            // The phase prep.resolver_inputs.land_maps above is the time these took.
            const auto& ground = cp::auto_resolver_ground(*inputs.value());
            std::size_t landing{}, natives{}, unread{};
            for (const auto& [name, facts] : ground) {
                landing += !facts.landing.empty();
                natives += !facts.natives.empty();
                unread += !facts.note.empty();
                if (!facts.note.empty()) text << "land map " << name << ": " << facts.note << '\n';
            }
            text << "land maps: " << ground.size() << " read, " << landing << " with landing points, " << natives
                 << " with native units, " << unread << " not usable\n";
        }
        for (const auto& note : cp::auto_resolver_load_notes(*inputs.value())) text << "note " << note.message << '\n';
        // The plan holds requests, not placed fleets. Use the same placement and roster services as a live start.
        const auto services = cp::prepare_live_campaign_services(
            filesystem.value(), catalog.value().catalog, data.value(), types, plan.value(), difficulty);
        if (!services) return fail("profile-placement-services", services.error());
        const auto root = cp::CampaignRoot::create(plan.value(), services.value());
        if (!root) return fail("profile-placement", root.error());
        const auto snapshot = root.value().game()->galaxy().snapshot();
        std::set<std::string> roster, launches, missing;
        std::size_t unresolved{};
        for (const auto& planet : snapshot->planets()) {
            std::set<gc::PlayerId> owners;
            if (planet.owner) owners.insert(planet.owner);
            for (const auto& fleet : snapshot->fleets())
                if (fleet.orbit == planet.id && fleet.owner) owners.insert(fleet.owner);
            for (const auto owner : owners) {
                cp::ConflictRecord conflict;
                conflict.layer = cp::BattleLayer::space;
                conflict.id = 1;
                conflict.planet = planet.id;
                conflict.defender = planet.owner ? planet.owner : owner;
                if (owner != conflict.defender) conflict.invader = owner;
                else for (const auto& player : plan.value().player_bindings()) {
                    if (player.player.player_id && player.player.player_id != owner) {
                        conflict.invader = player.player.player_id;
                        break;
                    }
                }
                const auto sample = cp::collect_live_auto_resolve_roster(conflict, *snapshot, plan.value(), types);
                if (!sample) {
                    text << "unresolved orbit " << planet.id << ' ' << sample.error().message << '\n';
                    ++unresolved;
                    continue;
                }
                const auto resolved = cp::gather_auto_resolve_sides(conflict, sample.value(), types);
                if (!resolved) {
                    text << "unresolved roster " << planet.id << ' ' << resolved.error().message << '\n';
                    ++unresolved;
                    continue;
                }
                for (const auto& side : resolved.value().sides) for (const auto& unit : side.combatants) {
                    const auto* type = cp::find_auto_resolve_profile(profiles, unit.type);
                    if (!unit.bonus_type.empty() && !cp::find_auto_resolve_profile(profiles, unit.bonus_type))
                        missing.insert(unit.bonus_type);
                    if (!type) { missing.insert(unit.type); continue; }
                    roster.insert(type->type);
                    const auto tier = std::min<std::size_t>(unit.tech, type->tier_craft.size() - 1);
                    for (const auto& craft : type->tier_craft[tier]) {
                        const auto& launched = profiles.types[craft.type];
                        if (craft.starting && launched.speed.raw() > 0) launches.insert(launched.type);
                    }
                }
            }
        }
        for (const auto& name : missing) text << "missing fleet profile " << name << '\n';
        for (const auto& name : roster)
            if (cp::find_auto_resolve_profile(profiles, name)->fallback) text << "fleet fallback " << name << '\n';
        for (const auto& name : launches)
            if (cp::find_auto_resolve_profile(profiles, name)->fallback) text << "launch fallback " << name << '\n';
        text << "starting fleet types " << roster.size() << " launch types " << launches.size()
             << " missing " << missing.size() << " unresolved " << unresolved << '\n';
        // A computer side against a human one, both ways round.
        const auto bindings = plan.value().player_bindings();
        for (const auto level : {eawr::sim::tactical::AiLevel::easy, eawr::sim::tactical::AiLevel::normal,
                 eawr::sim::tactical::AiLevel::hard}) {
            for (std::size_t human = 0; human < 2 && bindings.size() > 1; ++human) {
                const std::array<cp::AutoResolveDifficultySeat, 2> seats{{
                    {bindings[0].player.player_id, human == 0}, {bindings[1].player.player_id, human == 1}}};
                const auto modifiers = cp::auto_resolver_difficulty(*inputs.value(), seats, level);
                text << "difficulty " << eawr::sim::tactical::to_string(level);
                for (std::size_t side = 0; side < 2; ++side) {
                    const auto& row = modifiers.sides[side];
                    text << " | " << bindings[side].faction << (seats[side].human ? " human" : " computer")
                         << " health " << eawr::units::fixed_decimal(row.health) << " shield "
                         << eawr::units::fixed_decimal(row.shield) << " damage " << eawr::units::fixed_decimal(row.damage);
                }
                text << '\n';
            }
        }
        std::istringstream pairs(request.auto_resolve_pairs);
        for (std::string pair; std::getline(pairs, pair, ',');) {
            const auto colon = pair.find(':');
            if (colon == std::string::npos) continue;
            const auto* a = cp::find_auto_resolve_profile(profiles, pair.substr(0, colon));
            const auto* b = cp::find_auto_resolve_profile(profiles, pair.substr(colon + 1));
            if (!a || !b) { text << "pair " << pair << " not found\n"; continue; }
            for (const auto& [from, to] : {std::pair{a, b}, std::pair{b, a}}) {
                // TTK fixtures issue the attack order after one second.
                const auto attack = cp::auto_resolve_attack(profiles, *from, *to, eawr::sim::tactical::logical_frames_per_second);
                text << "pair " << from->type << " -> " << to->type << " per second: shields "
                     << eawr::units::fixed_decimal(attack.shields) << " hull " << eawr::units::fixed_decimal(attack.hull)
                     << " past-shields " << eawr::units::fixed_decimal(attack.bypass) << "; target shields "
                     << eawr::units::fixed_decimal(to->shields) << " (+" << eawr::units::fixed_decimal(to->recharge)
                     << " per recharge) hull " << eawr::units::fixed_decimal(to->hull)
                     << " startup " << eawr::units::fixed_decimal(attack.startup_seconds)
                     << " first credit " << eawr::units::fixed_decimal(attack.first_hit_credit) << '\n';
            }
        }
        text << cp::describe_auto_resolve_profiles(profiles);
        text << '\n';
        for (const auto& note : land_notes) text << "land note " << note.message << '\n';
        text << cp::describe_auto_resolve_profiles(*land);
        std::ofstream output(request.auto_resolve_report, std::ios::binary);
        output << text.str();
        if (!output) {
            report.note("auto-resolve-report", false, "cannot write " + request.auto_resolve_report);
            return finish(4);
        }
        report.note("auto-resolve-report", equal, campaign_name);
        return finish(equal ? 0 : 3);
    }
    if (request.live_ticks) {
        // The viewer's own start path: prepared campaign with the native AI, run by the live session in driven mode.
        const auto owner = std::make_shared<const eawr::vfs::Vfs>(std::move(filesystem).value());
        auto prepared = eawr::platform::PreparedLiveCampaign::create(
            owner, catalog.value().catalog, data.value(), types, request.campaign, options, difficulty, request.live_ai,
            std::array<std::uint64_t, 6>{300, 1, 3, 3, 300, 1}, request.goals_every != 0 || eawr::diagnostics::GcMemory::enabled());
        if (!prepared) return fail("live-prepare", prepared.error());
        std::ostringstream ai;
        for (const auto& installed : prepared.value()->native_ai_players()) ai << ' ' << installed.player << '=' << installed.player_type;
        report.note("live-prepare", true, std::string("native AI ") + (prepared.value()->native_ai_installed() ? "installed for" : "not installed;") + ai.str());
        {
            const auto& notes = prepared.value()->native_ai_diagnostics();
            std::ostringstream lines;
            lines << '[';
            for (std::size_t i = 0; i < notes.size(); ++i) lines << (i ? ",\n      " : "\n      ") << quoted(notes[i]);
            lines << "\n    ]";
            report.fact("live_prepare_diagnostics", lines.str());
            report.note("live-prepare-diagnostics", true, std::to_string(notes.size()) + " AI load diagnostics");
        }
        {
            // RGC-172/173 (walk E, Q09): every Story_Name pair resolves when the roster holds every loaded faction.
            auto plots = cp::load_story_plots(*owner, data.value(), prepared.value()->plan());
            if (!plots) return fail("story-plots", plots.error());
            std::size_t dropped = 0;
            std::ostringstream lines;
            lines << '[';
            for (const auto& note : plots.value().notes) {
                if (note.find("WST-88") != std::string::npos) ++dropped;
                lines << (&note == plots.value().notes.data() ? "\n      " : ",\n      ") << quoted(note);
            }
            lines << "\n    ]";
            report.fact("story_plot_notes", lines.str());
            std::size_t scripted = 0;
            for (const auto& sub : plots.value().subplots) if (!sub.script.empty()) ++scripted;
            report.note("story-plots", dropped == 0, std::to_string(source->story_names.size()) + " Story_Name pairs listed, "
                + std::to_string(plots.value().plots.size()) + " plots loaded, " + std::to_string(plots.value().subplots.size())
                + " sub-plots (" + std::to_string(scripted) + " with a Lua_Script), " + std::to_string(dropped) + " pair traversals ended early (WST-88)");
        }
        const auto before = prepared.value()->snapshot();
        report.victory("live-start-victory", before->completed_tick(), before->victory());
        const auto goal_reader = prepared.value()->native_ai_goal_reader();
        eawr::platform::LiveGameSession::Options live_options;
        live_options.load_note_sink = [](std::span<const eawr::core::LoadNote> notes) {
            eawr::core::degradation::record_load_notes(notes);
            for (const auto& note : notes)
                std::cerr << eawr::core::format_diagnostic(eawr::core::load_note_diagnostic(note)) << '\n';
        };
        live_options.workers = request.workers;
        live_options.saves.directory = request.save_loop_directory;
        live_options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
        // WST-53, #10120: what the story and object scripts ran into.
        std::mutex script_mutex;
        LiveScriptFaults script_faults;
        live_options.tick_diagnostics = [&](const std::span<const eawr::core::Diagnostic> rows) {
            const std::lock_guard lock(script_mutex);
            script_faults.add(rows);
        };
        auto live = eawr::platform::LiveGameSession::start(std::move(prepared).value(), live_options);
        if (!live) return fail("live-start", live.error());
        if (!request.save_loop_directory.empty()) {
            const auto seats = before->seats();
            const auto human = std::find_if(seats.begin(), seats.end(), [](const auto& seat) {
                return seat.active && seat.kind == gc::SeatKind::human;
            });
            if (human == seats.end()) { report.note("save-loop", false, "no active human seat"); return finish(3); }
            return finish(run_save_loop(request, report, *live.value(), live_options, human->seat_id) ? 0 : 3);
        }
        // What stopped the checkpoint, or nothing: the run then ends with that line in its report (#8426).
        const auto memory_checkpoint = [&](std::uint64_t tick) -> std::optional<std::string> {
            if (!eawr::diagnostics::GcMemory::enabled()) return std::nullopt;
            constexpr std::array<std::uint64_t, 6> ticks{0, 600, 1800, 3600, 7200, 14400};
            if (std::find(ticks.begin(), ticks.end(), tick) == ticks.end()) return std::nullopt;
            const std::filesystem::path directory(eawr::diagnostics::GcMemory::directory());
            const auto unwritten = [&] {
                return "the memory checkpoint of tick " + std::to_string(tick) + " could not be written to " + directory.string();
            };
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            const auto stem = std::to_string(tick);
            const auto pending = directory / (stem + ".pending");
            {
                eawr::diagnostics::GcMemory memory;
                memory.row("shared.cli.catalog_definitions", catalog.value().catalog.definitions());
                memory.row("shared.cli.galactic_types", types.types);
                std::ofstream output(pending);
                output << "{\"tick\":" << tick << ",\"cli\":";
                memory.write(output);
                output << ",\"native\":";
                if (goal_reader) {
                    const auto rows = goal_reader();
                    output << (rows.empty() ? "null" : rows.front());
                } else output << "null";
                output << '}';
                output.flush();
                if (!output) return unwritten();
            }
            std::filesystem::rename(pending, directory / (stem + ".json"), error);
            if (error) return unwritten();
            // The external sampler observes the exact stopped tick, then releases it.
            return await_memory_release(directory, tick, std::chrono::minutes(2));
        };
        const auto memory_failure = [&](const std::string& reason) {
            live.value()->stop();
            report.note("memory-sampler", false, reason);
            return finish(3);
        };
        if (const auto stopped = memory_checkpoint(0)) return memory_failure(*stopped);
        // Advance in short chunks and note every fleet seen travelling, so the report shows movement the final frame no longer has.
        std::set<gc::FleetId> ever_travelling;
        std::map<gc::PlayerId, std::size_t> travelling_by_owner;
        bool reached = true, timed_out = false;
        const auto timeout = std::chrono::minutes(30);
        constexpr std::uint64_t sample_ticks = 60;
        const auto next_sample = [&](std::uint64_t current) {
            auto next = std::min(current + sample_ticks, request.live_ticks);
            if (request.goals_every) next = std::min(next, (current / request.goals_every + 1) * request.goals_every);
            return next;
        };
        // No presentation answers the human seat here: an AI invasion of its planets parks the paused galaxy on a ready
        // conflict choice. Answer it once per conflict by resolving (fighting when the conflict refuses Resolve), and report any
        // other wait by name.
        eawr::sim::EntityId answered_conflict{};
        std::uint64_t chosen_menu{}; // the hero menu preparation --live-choose already answered
        // A campaign may open with a battle nobody can auto-resolve: it is played on with no orders, reported, and given up
        // on past the limit, so a battle that never ends does not pass for a finished run.
        eawr::platform::UnattendedBattles battles{std::chrono::minutes(10), request.live_battle_limit, {}};
        std::optional<std::uint64_t> over_limit;
        std::optional<cp::CampaignSwitchRequest> campaign_switch; // WST-95: a LOAD_CAMPAIGN reward the plots reached
        std::optional<eawr::platform::LiveAwaitedInput> stalled;
        std::size_t answered_conflicts = 0, answered_speech = 0, resumed_pauses = 0;
        bool victory_reported = false;
        // WST-109: nothing plays the story's speech here, so its lines end as streams that cannot start do. The front line is
        // reported at each sample boundary, where the session stands still, so the report lands on the same tick every run.
        const auto answer_speech = [&](const eawr::platform::LiveGameFrame& frame) {
            if (!frame.latest) return;
            const auto speech = live.value()->story_speech();
            const auto battle = live.value()->battle_story_speech(); // WST-121: a story battle's own lines end the same way
            for (const auto& seat : frame.latest->seats()) {
                if (seat.kind != gc::SeatKind::human || !seat.active) continue;
                if (speech && !speech->lines.empty()) {
                    live.value()->submit(eawr::platform::LiveGameOrder{seat.seat_id, gc::StorySpeechDone{speech->lines.front().line}, {}});
                    ++answered_speech;
                }
                if (battle && !battle->queue.lines.empty()) {
                    live.value()->submit(eawr::platform::LiveGameOrder{seat.seat_id,
                        gc::StoryBattleSpeechDone{battle->conflict, battle->queue.lines.front().line}, {}});
                    ++answered_speech;
                }
                return;
            }
        };
        for (std::uint64_t target = next_sample(0); reached; target = next_sample(target)) {
            auto advanced = eawr::platform::advance_unattended(*live.value(), target,
                std::chrono::duration_cast<std::chrono::milliseconds>(timeout), answered_conflict,
                false, std::chrono::seconds(20), &battles);
            // A story hold of the galaxy (a PAUSE_GALACTIC reward: the player ends it with the play button) is answered the way the
            // player does, with a resume from the human seat, so the run can measure what comes after it. Counted in the report.
            while (!advanced.reached && !advanced.timed_out && advanced.stalled
                   && advanced.stalled->kind == eawr::platform::LiveAwaitedInput::Kind::galaxy_paused && resumed_pauses < 1000) {
                const auto waiting = live.value()->frame();
                std::optional<gc::SeatId> human_seat;
                if (waiting.latest)
                    for (const auto& seat : waiting.latest->seats())
                        if (seat.kind == gc::SeatKind::human && seat.active) { human_seat = seat.seat_id; break; }
                if (!human_seat) break;
                live.value()->submit(eawr::platform::LiveGameOrder{*human_seat, gc::ResumeGalaxy{}, {}});
                ++resumed_pauses;
                answered_conflicts += advanced.answered; // the next call replaces this one's count
                advanced = eawr::platform::advance_unattended(*live.value(), target,
                    std::chrono::duration_cast<std::chrono::milliseconds>(timeout), answered_conflict,
                false, std::chrono::seconds(20), &battles);
            }
            reached = advanced.reached;
            timed_out = advanced.timed_out;
            answered_conflicts += advanced.answered;
            stalled = advanced.stalled;
            if (advanced.battle_over_limit) over_limit = battles.rows.back().conflict;
            if (!reached) break;
            if (const auto stopped = memory_checkpoint(target)) return memory_failure(*stopped);
            const auto sampled = live.value()->frame();
            if (!victory_reported && sampled.latest && sampled.latest->victory() && sampled.latest->victory()->pending) {
                report.victory("live-first-victory", sampled.latest->completed_tick(), sampled.latest->victory());
                victory_reported = true;
            }
            if (sampled.campaign_switch) { campaign_switch = *sampled.campaign_switch; break; } // the host's cue to start the target
            if (request.hero_choice && sampled.latest && sampled.latest->hero_action_menus()) {
                const auto& menu = *sampled.latest->hero_action_menus();
                if (menu.neutralization && menu.preparation != chosen_menu) {
                    std::string rows;
                    std::size_t buyable = 0;
                    for (const auto& row : *menu.neutralization) {
                        const bool can = row.prepared.valid && row.affordable && row.live_prepared;
                        rows += " type " + std::to_string(row.current_type) + (can ? "" : " (grey)");
                        if (!can || buyable++ != *request.hero_choice) continue;
                        for (const auto& seat : sampled.latest->seats())
                            if (seat.kind == gc::SeatKind::human && seat.active) {
                                live.value()->submit(eawr::platform::LiveGameOrder{seat.seat_id,
                                    gc::ExecutePreparedAbility{*row.live_prepared}, {}});
                                chosen_menu = menu.preparation;
                                break;
                            }
                    }
                    report.note("live-hero-menu", true, "tick " + std::to_string(sampled.latest->completed_tick()) + ": "
                        + std::to_string(menu.neutralization->size()) + " rows:" + rows
                        + (chosen_menu == menu.preparation ? "; chose buyable row " + std::to_string(*request.hero_choice) : "; no choice"));
                }
            }
            if (sampled.latest)
                for (const auto& fleet : sampled.latest->fleets())
                    if (fleet.motion.transit && ever_travelling.insert(fleet.id).second) ++travelling_by_owner[fleet.owner];
            if (!eawr::diagnostics::GcMemory::enabled() && goal_reader && request.goals_every && (target % request.goals_every == 0 || target >= request.live_ticks))
                for (const auto& line : goal_reader()) report.note("live-goals", true, "tick " + std::to_string(target) + " " + line);
            // --live-galactic-frames: the galactic clock is the measure (tactical battles advance ticks, not galactic frames).
            if (request.live_galactic_frames && sampled.latest && sampled.latest->clock().galactic_frame >= request.live_galactic_frames) break;
            if (target >= request.live_ticks) break;
            answer_speech(sampled);
        }
        // Join before reading faults so every callback is finished on failure and timeout too.
        live.value()->stop();
        const auto frame = live.value()->frame();
        const auto failure = live.value()->failure();
        if (frame.latest) {
            report.victory("live-end-victory", frame.latest->completed_tick(), frame.latest->victory());
            report.fact("live_clock", "{\"galactic_frame\":" + std::to_string(frame.latest->clock().galactic_frame)
                + ",\"tactical_frame\":" + std::to_string(frame.latest->clock().tactical_frame) + '}');
            report.holdings(*frame.latest);
        }
        {
            const std::lock_guard lock(script_mutex);
            report.story_scripts(script_faults.story);
            report.object_scripts(script_faults.object);
        }
        // How close the story and object scripts came to the per-service limits (staged commands/posts/diagnostics
        // against Quotas::staged_*, host work and script steps against the instruction budget).
        for (const auto& [label, peak] : eawr::script::authoritative::host_work_peaks()) {
            namespace auth = eawr::script::authoritative;
            const auth::Quotas quotas;
            report.note("script-host-peaks", true, label + " scripts, largest use by one instance in one service over "
                + std::to_string(peak.services) + " services: commands " + std::to_string(peak.commands) + "/"
                + std::to_string(quotas.staged_commands) + ", presentation " + std::to_string(peak.presentation) + " staged of "
                + std::to_string(peak.presentation_requests) + " requested, posts " + std::to_string(peak.posts) + "/"
                + std::to_string(quotas.staged_posts) + ", diagnostics " + std::to_string(peak.diagnostics) + "/"
                + std::to_string(quotas.staged_diagnostics) + ", host units " + std::to_string(peak.host_units)
                + ", script steps " + std::to_string(peak.instructions) + " of " + std::to_string(quotas.instructions_per_service));
        }
        if (campaign_switch) {
            // A headless run has no session to replace: it reports what the host would start (the same resolution the viewer
            // makes) and ends; the next invocation starts that campaign.
            const auto resolved = cp::resolve_campaign_switch(data.value(), *campaign_switch);
            report.note("live-campaign-switch", true, resolved
                ? "tick " + std::to_string(campaign_switch->tick) + ": LOAD_CAMPAIGN starts " + resolved.value().campaign + " as "
                    + resolved.value().faction + " at " + resolved.value().difficulty
                : cp::campaign_switch_warning(resolved.error().message));
        }
        if (answered_conflicts)
            report.note("live-conflicts", true, "answered " + std::to_string(answered_conflicts)
                + " conflict choice(s) of the human seat by resolving (no presentation to ask)");
        if (resumed_pauses)
            report.note("live-pauses", true, "resumed " + std::to_string(resumed_pauses)
                + " story hold(s) of the galaxy from the human seat (the player's play button)");
        if (answered_speech)
            report.note("live-speech", true, "ended " + std::to_string(answered_speech)
                + " story speech line(s) at sample boundaries (no presentation plays them)");
        for (const auto& battle : battles.rows)
            report.note("live-battle", true, "conflict " + std::to_string(battle.conflict) + " loaded at session tick "
                + std::to_string(battle.loaded_tick) + (battle.ended_tick
                    ? ", ended by session tick " + std::to_string(*battle.ended_tick) + ", winner player " + std::to_string(battle.winner)
                    : ", not ended when the run stopped"));
        if (frame.latest)
            report.note("live-galaxy", true, "galaxy tick " + std::to_string(frame.latest->completed_tick()) + " at session tick "
                + std::to_string(frame.session_tick));
        if (over_limit) {
            report.note("live-run", false, "conflict " + std::to_string(*over_limit) + " ran past the battle limit of "
                + std::to_string(request.live_battle_limit) + " session ticks (--live-battle-limit)");
            return finish(3);
        }
        if (failure || !reached || !frame.latest) {
            report.live_failure(failure, reached, timed_out, request.live_ticks, live.value()->completed_tick(),
                stalled ? stalled->describe() : std::string{});
            return finish(3);
        }
        std::size_t moved_fleets = 0, new_fleets = 0, flipped_planets = 0;
        std::map<gc::FleetId, const gc::Fleet*> old_fleets;
        for (const auto& fleet : before->fleets()) old_fleets.emplace(fleet.id, &fleet);
        for (const auto& fleet : frame.latest->fleets()) {
            const auto old = old_fleets.find(fleet.id);
            if (old == old_fleets.end()) ++new_fleets;
            else if (old->second->orbit != fleet.orbit || fleet.motion.transit) ++moved_fleets;
        }
        std::map<gc::PlanetId, gc::PlayerId> old_owner;
        for (const auto& planet : before->planets()) old_owner.emplace(planet.id, planet.owner);
        for (const auto& planet : frame.latest->planets())
            if (old_owner.contains(planet.id) && old_owner.at(planet.id) != planet.owner) ++flipped_planets;
        std::ostringstream detail;
        detail << "tick " << frame.latest->completed_tick() << ", fiscal cycle " << frame.latest->clock().fiscal_cycle << ", "
               << moved_fleets << " fleets moved or travelling, " << new_fleets << " new fleets, " << flipped_planets
               << " planets changed owner, pending conflict " << (frame.pending_conflict ? "yes" : "no") << "; "
               << ever_travelling.size() << " distinct fleets were seen travelling (by owner:";
        for (const auto& [travelling_owner, count] : travelling_by_owner) detail << ' ' << travelling_owner << '=' << count;
        detail << ')';
        report.note("live-run", true, detail.str());
        // Async AI step 1 counters (diagnostic, on with EAWR_PROFILE_GALACTIC_AI=1 or --gc-tick-trace): window, faction, join, copy and engine lines.
        for (const auto& line : eawr::gc_profile::AiStats::instance().describe()) report.note("ai-stats", true, line);
        for (const auto& line : eawr::gc_profile::describe_copies()) report.note("ai-stats", true, line);
#ifdef EAWR_GCAI_TRIPWIRE
        for (const auto& site : eawr::script::foc::galactic_ai_trip_sites)
            if (site.key.load()) report.note("lane-tripwire", false, std::string(site.kind) + " " + site.file + ":" + std::to_string(site.line) + " " + site.function);
#endif
        if (request.fingerprint) {
            // A fingerprint of the end state of the live run, for A/B equality of two builds of the same campaign (#6933):
            // tick, planet owners, fleets with their members, player credits and tech. Diagnostic only.
            std::vector<std::uint8_t> bytes;
            const auto put = [&bytes](const std::uint64_t value) {
                for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
            };
            put(frame.latest->completed_tick());
            for (const auto& planet : frame.latest->planets()) { put(planet.id); put(planet.owner); }
            for (const auto& fleet : frame.latest->fleets()) {
                put(fleet.id); put(fleet.owner); put(fleet.orbit); put(fleet.motion.transit ? 1U : 0U); put(fleet.members.size());
                for (const auto& member : fleet.members) { put(member.id); put(member.type); }
            }
            if (const auto& economy = frame.latest->player_economy(); economy)
                for (const auto& account : economy->players) {
                    put(account.player); put(static_cast<std::uint64_t>(account.credits.raw()));
                    put(static_cast<std::uint64_t>(account.current_tech));
                }
            const auto digest = eawr::core::sha256(bytes);
            static constexpr char hex[] = "0123456789abcdef";
            std::string text;
            for (const auto byte : digest) { text.push_back(hex[byte >> 4]); text.push_back(hex[byte & 15U]); }
            report.note("live-fingerprint", true, "end-state sha256 " + text);
        }
        return finish(0);
    }
    auto planned =cp::plan_live_campaign_setup(filesystem.value(), data.value(), types, request.campaign, options, difficulty);
    if (!planned) return fail("plan", planned.error());
    report.note("plan", true, "campaign setup plan built");
    diagnostics_fact(report, "plan", planned.value().diagnostics());
    const auto services = cp::prepare_live_campaign_services(
        filesystem.value(), catalog.value().catalog, data.value(), types, planned.value(), difficulty);
    if (!services) return fail("services", services.error());
    report.note("services", true, "stock providers prepared");
    diagnostics_fact(report, "services", services.value().load_diagnostics);
    const auto campaign_root = cp::CampaignRoot::create(planned.value(), services.value());
    if (!campaign_root) return fail("placement", campaign_root.error());
    const auto& setup = campaign_root.value().game()->galaxy().setup();
    {
        std::size_t members = 0;
        for (const auto& fleet : setup.fleets) members += fleet.members.size();
        std::ostringstream detail;
        detail << setup.players.size() << " players, " << setup.planets.size() << " planets, " << setup.routes.size()
               << " routes, " << setup.fleets.size() << " fleets, " << members << " fleet members";
        report.note("placement", true, detail.str());
    }

    auto session = gc::GalacticSession::create(setup);
    if (!session) return fail("session", session.error());
    report.note("session", true, "tick-zero hash " + session.value().state_sha256());
    const eawr::platform::ThreadWorkerAdapter executor(request.workers);
    for (std::uint64_t tick = 0; tick < request.ticks; ++tick) {
        const auto step = session.value().step(executor);
        if (!step) return fail("step " + std::to_string(tick + 1), step.error());
    }
    report.note("ticks", true, std::to_string(request.ticks) + " ticks, final hash " + session.value().state_sha256());
    if (request.play_ticks) gameplay(report, session.value(), executor, request.play_ticks, request.play_buy, planned.value().type_bindings());
    return finish(0);
}

} // namespace sim_headless::cli
