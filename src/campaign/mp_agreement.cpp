#include "eawr/campaign/mp_agreement.hpp"
#include "eawr/campaign/auto_resolve_solver.hpp"

#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/numeric/backend.hpp"
#include "eawr/sim/math/math.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>

namespace eawr::campaign {
namespace gc = sim::galactic;
namespace {
using Digest = std::array<std::uint8_t, 32>;
// Owner question #4358 D2: run non-human faction AI on every peer; keep the default reversible here.
constexpr auto default_nonhuman_controller = gc::FactionControl::ai;

template<class T> core::Result<T> refuse(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(gc::diagnostic_codes::invalid_setup);
    diagnostic.message = "multiplayer campaign: " + std::move(message);
    return core::Result<T>::failure(std::move(diagnostic));
}
class Writer {
public:
    explicit Writer(std::string_view tag) { text(tag); }
    void integer(std::uint64_t value) {
        for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    }
    void text(std::string_view value) { integer(value.size()); bytes.insert(bytes.end(), value.begin(), value.end()); }
    void raw(std::span<const std::uint8_t> value) { integer(value.size()); bytes.insert(bytes.end(), value.begin(), value.end()); }
    [[nodiscard]] Digest digest() const { return core::sha256(bytes); }
    std::vector<std::uint8_t> bytes;
};
std::string upper(std::string_view value) {
    std::string out(value);
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
sim::IdentityDomain domain(std::string_view name, const Digest& digest) {
    return sim::IdentityDomain{std::string(name), 1, digest};
}
core::Result<Digest> digest_from_hex(const std::string& hex) {
    Digest out{};
    if (hex.size() != 64) return refuse<Digest>("session state digest is not 64 hex digits");
    const auto nibble = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<std::uint8_t>(nibble(hex[2 * i]) << 4 | nibble(hex[2 * i + 1]));
    return core::Result<Digest>::success(out);
}

core::Result<std::vector<std::uint8_t>> default_ai_configuration(const MpLocalContent& local,
    std::string_view faction, gc::PlayerId player, std::string_view difficulty) {
    Writer out("eawr-gc-ai-controller-v1");
    out.text(upper(faction)); out.integer(player); out.text(difficulty);
    out.text(local.xml_digest); out.text(local.script_manifest_digest);
    return core::Result<std::vector<std::uint8_t>>::success(std::move(out.bytes));
}
core::Result<std::vector<std::uint8_t>> ai_configuration_for(const MpLocalContent& local,
    std::string_view faction, gc::PlayerId player, std::string_view difficulty) {
    if (local.ai_configuration) return local.ai_configuration(faction, player, difficulty);
    return default_ai_configuration(local, faction, player, difficulty);
}

struct Derived {
    CampaignSetupOptions options;
    std::shared_ptr<const CampaignSetupPlan> plan;
    std::shared_ptr<GameSession> session;
    std::shared_ptr<const void> runtime_services;
    std::vector<core::LoadNote> load_notes;
    Digest tick_zero{};
    std::vector<std::vector<std::uint8_t>> ai_configuration;
    core::PreparedContentIdentity provider_identity{};
};

// Controller kind a faction has at tick zero: the roster's human sides hold their factions, everyone else is AI.
core::Result<Derived> derive_local(const MpLocalContent& local, const gc::MpRoster& roster, const MpSessionTerms& terms,
    std::span<const std::uint8_t> checkpoint_bytes = {}, checkpoint::RecoveredCheckpoint* recovered = nullptr,
    const Digest* identity_only_tick_zero = nullptr, bool* identity_matched = nullptr) {
    using Result = core::Result<Derived>;
    const core::gc_load::Scope derive_scope("mp.derive_local");
    if (!local.data || !local.types) return refuse<Derived>("local content is not loaded");
    if (local.command_quota == 0 || local.byte_quota == 0
        || terms.command_quota != local.command_quota || terms.byte_quota != local.byte_quota)
        return refuse<Derived>("batch quotas differ from this build's session limits");
    const auto& data = *local.data;
    const auto* campaign = data.campaign(roster.campaign);
    if (!campaign) return refuse<Derived>("campaign " + roster.campaign + " is not installed");
    const bool multiplayer_entry = campaign->is_multiplayer.value_or(false);
    const auto flavour = terms.rules_flavour.value_or(campaign_rules_flavour(*campaign));
    if (!multiplayer_entry) {
        // Co-op on a single-player entry (design B2, D3): single-player rules only, never a story campaign or tutorial.
        if (flavour != CampaignRulesFlavour::single_player || !campaign->is_listed.value_or(true) || campaign->tutorial.value_or(false)
            || campaign->is_story_campaign.value_or(false) || campaign->starting_active_player.empty())
            return refuse<Derived>("campaign " + roster.campaign + " is not a multiplayer campaign");
    }
    Derived out;
    out.provider_identity = local.service_identity;
    auto& options = out.options;
    options.seed = terms.seed;
    options.mode = CampaignSetupMode::multiplayer;
    options.rules_flavour = flavour;
    if (roster.vote_timeout_seconds) options.vote_timeout_seconds = roster.vote_timeout_seconds;
    options.debug_commands = roster.cheats_permitted; // DC-7 #8374: the host's one cheats flag
    options.pending_retreat_allowed = roster.pending_retreat; // DEV-43: the host's retreat rule
    options.untagged_story_events = roster.untagged_story_events; // WST-D1: the host's story-event rule
    options.space_fleet_grouping = roster.space_fleet_grouping;
    options.auto_resolve_always = roster.auto_resolve_always; // WAR-01: the host's auto-resolve choice
    // #3148: the host's auto-resolve rules. A peer that cannot run exactly them refuses and names what differs.
    {
        const auto& wanted = roster.auto_resolve_selection;
        if (!find_auto_resolve_solver(wanted.solver))
            return refuse<Derived>("auto_resolve_solver_mismatch: " + gc::auto_resolve_selection_refusal(wanted));
        if (wanted.version != find_auto_resolve_solver(wanted.solver)->version())
            return refuse<Derived>("auto_resolve_version_mismatch: " + gc::auto_resolve_selection_refusal(wanted));
        const auto fingerprint = wanted.solver == gc::AutoResolveSolverId::modern && local.auto_resolve_fingerprint
            ? local.auto_resolve_fingerprint() : 0;
        if (wanted.fingerprint != fingerprint)
            return refuse<Derived>("auto_resolve_fingerprint_mismatch: RevisedAutoResolve.xml differs");
        options.auto_resolve_selection = wanted;
    }
    if (roster.custom) options.custom = CampaignCustomOptions{roster.credits, roster.starting_tech, roster.maximum_tech, roster.allow_heroes};
    for (const auto& player : roster.players) {
        // RGC-126: an authored default name is the HOST's resolved value in the agreed roster; a peer never resolves its own
        // (two peers with different text databases would show scripts and saves different names).
        if (player.display_name.empty()) {
            const auto* faction = data.faction(player.faction);
            if (faction && !faction->text_id.empty()) return refuse<Derived>("player " + std::to_string(player.player) + " has no agreed display name");
        }
        options.players.push_back({{player.player, player.faction_id, player.flags}, player.faction, player.active, player.display_name});
    }
    options.seats = roster.seats;
    std::vector<std::string> names;
    for (const auto& type : local.types->types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    gc::TypeId next_type{};
    for (const auto& name : names) options.types.push_back({++next_type, name});
    std::set<gc::PlayerId> human_players, active_humans;
    for (const auto& seat : roster.seats) if (seat.kind == sim::SeatKind::human) {
        human_players.insert(seat.player);
        if (seat.active) active_humans.insert(seat.player);
    }
    if (!multiplayer_entry) for (const auto& player : roster.players) if (human_players.contains(player.player)) {
        // Co-op seats hold the entry's authored human faction and nothing else (design D2).
        std::string held = player.faction, human = campaign->starting_active_player;
        for (auto* text : {&held, &human}) for (auto& c : *text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (held != human) return refuse<Derived>("campaign " + roster.campaign + " seats humans only on its authored human faction");
    }
    gc::SeatControlSetup control;
    control.teams = roster.teams;
    for (const auto& player : roster.players) {
        gc::FactionController controller;
        controller.player = player.player;
        controller.dropout = player.dropout;
        const bool human = human_players.contains(player.player);
        controller.kind = human ? (active_humans.contains(player.player) ? gc::FactionControl::human : player.dropout)
                                : default_nonhuman_controller;
        if (!human) {
            const core::gc_load::Scope scope("mp.derive_local.ai_config");
            auto configuration = ai_configuration_for(local, player.faction, player.player, roster.difficulty);
            if (!configuration) return Result::failure(configuration.error());
            controller.configuration = configuration.value();
        }
        out.ai_configuration.push_back(controller.configuration);
        control.controllers.push_back(std::move(controller));
    }
    options.seat_control = std::move(control);
    // #8956: orders while paused for a room with several human sides, which the builder's default refuses. Only then is it stated: for
    // every other room the default already admits, and an explicit policy also enters the content identity, which a saved game of
    // those rooms was made without.
    if (roster.pause_orders && roster.teams.size() > 1) options.pause_policy = sim::galactic::PausePolicy::admit_all();
    if (auto playable = validate_live_campaign_seats(data, options.players, options.seats); !playable)
        return Result::failure(playable.error());
    std::optional<core::gc_load::Scope> plan_scope(std::in_place, "mp.derive_local.plan");
    auto planned = local.planner ? local.planner(options, roster.campaign, roster.difficulty)
                                 : plan_campaign_setup(data, *local.types, roster.campaign, options);
    plan_scope.reset();
    if (!planned) return Result::failure(planned.error());
    if (planned.value().mode() != CampaignSetupMode::multiplayer
        || planned.value().rules_flavour() != flavour)
        return refuse<Derived>("planner did not preserve agreed transport and campaign rules");
    out.plan = std::make_shared<const CampaignSetupPlan>(std::move(planned).value());
    std::string hex;
    if (!checkpoint_bytes.empty()) {
        // The checkpoint's sealed setup identifies both the selected entry and its
        // rules flavour. Verify it before invoking even a custom restore callback.
        std::optional<core::gc_load::Scope> verify_scope(std::in_place, "restore.derive.parse_and_verify");
        auto saved = checkpoint::parse_checkpoint(checkpoint_bytes);
        if (!saved) return Result::failure(saved.error());
        auto saved_setup = checkpoint::inspect_game_setup(saved.value());
        if (!saved_setup) return Result::failure(saved_setup.error());
        // DC-7 #8374: a save keeps the cheats flag it was played with; a resume offer cannot turn it on or off. Checked
        // before the identity so the rules-flavour retry of the restore entry points reports it too.
        if (saved_setup.value().debug_commands != roster.cheats_permitted) return refuse<Derived>("saved_cheats_flag_mismatch");
        // DEV-43: likewise the retreat rule (a save made before it reads as off).
        if (saved_setup.value().pending_retreat_allowed != roster.pending_retreat) return refuse<Derived>("saved_retreat_rule_mismatch");
        if (saved_setup.value().untagged_story_events != roster.untagged_story_events) return refuse<Derived>("saved_story_event_rule_mismatch");
        if (saved_setup.value().space_fleet_grouping != roster.space_fleet_grouping) return refuse<Derived>("saved_grouping_rule_mismatch");
        // WAR-01: and the auto-resolve choice (a save made before it was applied asked, whatever its room showed).
        if (saved_setup.value().auto_resolve_always != roster.auto_resolve_always) return refuse<Derived>("saved_auto_resolve_mismatch");
        if (saved_setup.value().auto_resolve_selection != roster.auto_resolve_selection) return refuse<Derived>("saved_auto_resolve_rules_mismatch");
        const auto identities = checkpoint::game_identities(out.plan->galaxy());
        if (!saved_setup.value().uses_network_transport()
            || saved_setup.value().seed != out.plan->galaxy().seed
            || saved_setup.value().campaign_identity != out.plan->galaxy().campaign_identity
            || saved_setup.value().content_identity != out.plan->galaxy().content_identity) {
            // #9637: name which part differs, so a field report says whether the seed, the roster/seat setup or the installed data moved.
            std::string parts;
            const auto add = [&](const bool differs, std::string_view name) { if (differs) parts += (parts.empty() ? "" : ", ") + std::string(name); };
            add(!saved_setup.value().uses_network_transport(), "network transport");
            add(saved_setup.value().seed != out.plan->galaxy().seed, "seed");
            add(saved_setup.value().campaign_identity != out.plan->galaxy().campaign_identity, "campaign identity (roster, seats, rules)");
            add(saved_setup.value().content_identity != out.plan->galaxy().content_identity, "content identity (installed data)");
            return refuse<Derived>("saved_setup_identity_mismatch: differs in " + parts);
        }
        if (auto valid = checkpoint::check_identities(saved.value().header, identities); !valid)
            return Result::failure(valid.error());
        if (identity_matched) *identity_matched = true;
        verify_scope.reset();
        if (identity_only_tick_zero) { // #8912: the plan and the setup identity are all the caller asked for
            out.tick_zero = *identity_only_tick_zero;
            return Result::success(std::move(out));
        }
        if (recovered) {
            // Only the converted bytes are wanted: no session is restored here.
            if (!local.recover_history) return refuse<Derived>("history_recovery_unavailable");
            auto converted = local.recover_history(*out.plan, roster.difficulty, checkpoint_bytes);
            if (!converted) return Result::failure(converted.error());
            *recovered = std::move(converted).value();
            return Result::success(std::move(out));
        }
        if (local.restore_session) {
            std::optional<core::gc_load::Scope> session_scope(std::in_place, "restore.derive.restore_session");
            auto prepared = local.restore_session(*out.plan, roster.difficulty, checkpoint_bytes);
            session_scope.reset();
            if (!prepared) return Result::failure(prepared.error());
            out.session = std::move(prepared.value().session);
            out.runtime_services = std::move(prepared.value().runtime_services);
            out.load_notes = std::move(prepared.value().load_notes);
        } else return refuse<Derived>("fresh_restore_services_unavailable");
        if (!out.session) return refuse<Derived>("restore_owner_unavailable");
        const core::gc_load::Scope hash_scope("restore.derive.state_hash");
        hex = out.session->state_sha256();
    } else if (local.prepare_session) {
        std::optional<core::gc_load::Scope> prepare_scope(std::in_place, "mp.derive_local.prepare_session");
        auto prepared = local.prepare_session(*out.plan, roster.difficulty);
        prepare_scope.reset();
        if (!prepared) return Result::failure(prepared.error());
        out.session = std::move(prepared.value().session);
        out.runtime_services = std::move(prepared.value().runtime_services);
        out.load_notes = std::move(prepared.value().load_notes);
        out.provider_identity = prepared.value().provider_identity;
        if (!out.session || out.session->completed_tick() != 0)
            return refuse<Derived>("campaign preparation did not return a tick-zero session");
        const core::gc_load::Scope hash_scope("mp.derive_local.tick_zero_hash");
        hex = out.session->state_sha256();
    } else if (local.services) {
        auto services = local.services(*out.plan);
        if (!services) return Result::failure(services.error());
        // The root owns the session and the setup context; the shared pointer keeps the root alive with it.
        auto root = CampaignRoot::create(CampaignSetupPlan(*out.plan), services.value());
        if (!root) return Result::failure(root.error());
        auto owner = std::make_shared<CampaignRoot>(std::move(root).value());
        if (!owner->game()) return refuse<Derived>("campaign root has no session");
        const auto notes = owner->load_notes();
        out.load_notes.assign(notes.begin(), notes.end());
        hex = owner->game()->state_sha256();
        out.session = std::shared_ptr<GameSession>(owner, owner->game());
    } else {
        auto created = GameSession::create(out.plan->galaxy());
        if (!created) return Result::failure(created.error());
        out.session = std::make_shared<GameSession>(std::move(created).value());
        hex = out.session->state_sha256();
    }
    auto zero = digest_from_hex(hex);
    if (!zero) return Result::failure(zero.error());
    out.tick_zero = zero.value();
    return Result::success(std::move(out));
}

// A saved game's setup. An MP entry may also have been launched with SP rules, and the save names its flavour only through the setup
// identity: when the entry's own flavour does not match it, the other one is tried. A flavour that matched is the save's own, so what
// fails after that is the answer; trying the other one would replace it with an identity mismatch that says nothing about the cause.
core::Result<Derived> derive_saved(const MpLocalContent& local, const gc::MpRoster& roster, const MpSessionTerms& terms,
    std::span<const std::uint8_t> bytes, checkpoint::RecoveredCheckpoint* recovered = nullptr,
    const Digest* identity_only_tick_zero = nullptr, const std::atomic<bool>* cancel = nullptr) {
    bool matched = false;
    auto derived = derive_local(local, roster, terms, bytes, recovered, identity_only_tick_zero, &matched);
    if (derived || matched || terms.rules_flavour || (cancel && cancel->load(std::memory_order_acquire))) return derived;
    const auto* entry = local.data ? local.data->campaign(roster.campaign) : nullptr;
    if (!entry || !entry->is_multiplayer.value_or(false)) return derived;
    auto alternate = terms;
    alternate.rules_flavour = CampaignRulesFlavour::single_player;
    auto other = derive_local(local, roster, alternate, bytes, recovered, identity_only_tick_zero, &matched);
    return other || matched ? std::move(other) : std::move(derived);
}

// The galaxy layout as the map identity: planet positions and the route graph, in setup order.
Digest map_digest(const gc::GalacticSetup& setup) {
    Writer out("eawr-gc-map-v1");
    out.integer(setup.planets.size());
    for (const auto& planet : setup.planets) {
        out.integer(planet.id);
        out.integer(static_cast<std::uint64_t>(planet.position.x.raw())); out.integer(static_cast<std::uint64_t>(planet.position.y.raw()));
        out.integer(static_cast<std::uint64_t>(planet.position.z.raw()));
        out.integer(planet.owner);
    }
    out.integer(setup.routes.size());
    for (const auto& route : setup.routes) {
        out.integer(route.id); out.integer(route.from); out.integer(route.to);
        out.integer(static_cast<std::uint64_t>(route.hs_speed_factor.raw()));
    }
    return out.digest();
}
Digest story_digest(const MpLocalContent& local, const data::galactic::Campaign& campaign) {
    Writer out("eawr-gc-story-v2");
    out.text(campaign.rebel_story_name); out.text(campaign.empire_story_name); out.text(campaign.underworld_story_name);
    out.integer(campaign.story_names.size());
    for (const auto& route : campaign.story_names) { out.text(route.faction); out.text(route.name); }
    out.text(local.script_manifest_digest);
    return out.digest();
}
// The auto-resolve resolver is code; its data inputs are the campaign's permission flags, the excluded locations and
// every authored constant whose tag names the auto-resolve rules.
Digest resolver_digest(const MpLocalContent& local, const data::galactic::Campaign& campaign) {
    Writer out("eawr-gc-resolver-v1");
    out.integer(campaign.is_autoresolve_allowed.has_value() ? (*campaign.is_autoresolve_allowed ? 2 : 1) : 0);
    std::vector<std::string> excluded;
    for (const auto& location : campaign.autoresolve_exclusion_locations) excluded.push_back(upper(location));
    std::sort(excluded.begin(), excluded.end());
    out.integer(excluded.size());
    for (const auto& location : excluded) out.text(location);
    std::map<std::string, std::string> constants;
    for (const auto& constant : local.data->constants) {
        const auto tag = upper(constant.tag);
        if (tag.find("AUTORESOLVE") != std::string::npos || tag.find("AUTO_RESOLVE") != std::string::npos)
            constants.emplace(tag, constant.text);
    }
    out.integer(constants.size());
    for (const auto& [tag, text] : constants) { out.text(tag); out.text(text); }
    return out.digest();
}
Digest rules_digest(const MpLocalContent& local, CampaignRulesFlavour flavour) {
    const auto abi = script::numeric::numeric_abi();
    Writer out("eawr-gc-rules-v5");
    out.integer(flavour == CampaignRulesFlavour::multiplayer ? 1 : 0);
    out.integer(gc::galactic_rules_version); out.integer(gc::galactic_frames_per_second);
    out.integer(sim::math::Fixed::fractional_bits);
    out.text(abi.name); out.integer(abi.version);
    out.text(local.sandbox_policy.empty() ? script::authoritative::sandbox_policy_identity : std::string_view(local.sandbox_policy));
    out.integer(local.command_quota); out.integer(local.byte_quota);
    return out.digest();
}
Digest content_digest(std::string_view tag, std::string_view text) {
    Writer out(tag);
    out.text(text);
    return out.digest();
}
Digest ai_data_digest(std::string_view xml_digest) { return content_digest("eawr-gc-ai-data-v1", xml_digest); }
core::Result<void> fill_ai_claims(const MpLocalContent& local, gc::MpRoster& draft) {
    using Result = core::Result<void>;
    std::set<gc::PlayerId> human_players;
    for (const auto& seat : draft.seats) if (seat.kind == sim::SeatKind::human) human_players.insert(seat.player);
    for (auto& player : draft.players) {
        player.ai_configuration.clear();
        if (human_players.contains(player.player)) continue;
        auto configuration = ai_configuration_for(local, player.faction, player.player, draft.difficulty);
        if (!configuration) return Result::failure(configuration.error());
        player.ai_configuration = std::move(configuration).value();
    }
    return Result::success();
}

MpAgreement agreement_from_derived(const MpLocalContent& local, const gc::MpRoster& roster, Derived value) {
    const auto& setup = value.plan->galaxy();
    const auto* campaign = local.data->campaign(roster.campaign);
    // Claims never replace the local value. A differing claim enters beside it, so the digest differs.
    Writer controllers("eawr-gc-ai-controllers-v1");
    controllers.integer(roster.players.size());
    bool claims_match = true;
    for (std::size_t i = 0; i < roster.players.size(); ++i) {
        const auto& player = roster.players[i];
        controllers.integer(player.player); controllers.text(upper(player.faction));
        controllers.integer(player.dropout == gc::FactionControl::passive ? 1 : 0);
        controllers.raw(value.ai_configuration[i]);
        claims_match = claims_match && player.ai_configuration == value.ai_configuration[i];
    }
    if (!claims_match) {
        controllers.text("claim-differs");
        for (const auto& player : roster.players) controllers.raw(player.ai_configuration);
    }
    Writer zero("eawr-gc-tick-zero-v1");
    zero.raw(value.tick_zero);
    if (roster.tick_zero != value.tick_zero) { zero.text("claim-differs"); zero.raw(roster.tick_zero); }
    MpAgreement out;
    out.content.domains = {
        domain(mp_domains::campaign, setup.campaign_identity),
        domain(mp_domains::content, setup.content_identity),
        domain(mp_domains::map, map_digest(setup)),
        domain(mp_domains::story, story_digest(local, *campaign)),
        domain(mp_domains::ai_data, ai_data_digest(local.xml_digest)),
        domain(mp_domains::ai_controllers, controllers.digest()),
        domain(mp_domains::resolver, resolver_digest(local, *campaign)),
        domain(mp_domains::rules, rules_digest(local, value.plan->rules_flavour())),
        domain(mp_domains::tick_zero, roster.tick_zero == value.tick_zero ? value.tick_zero : zero.digest()),
    };
    out.content = sim::compute_match_identity(std::move(out.content));
    out.tick_zero = value.tick_zero;
    out.ai_configuration = std::move(value.ai_configuration);
    out.plan = std::move(value.plan);
    out.session = std::move(value.session);
    if (out.session) out.session->set_manual_ability_players(gc::manual_ability_players(roster)); // AB-45
    out.runtime_services = std::move(value.runtime_services);
    out.load_notes = std::move(value.load_notes);
    out.provider_identity = value.provider_identity;
    out.provider_identity_required = static_cast<bool>(local.prepare_session) || static_cast<bool>(local.services);
    return out;
}
} // namespace

std::string mp_content_id(std::string_view xml_digest) {
    std::string text;
    for (const auto byte : ai_data_digest(xml_digest)) for (const auto part : {static_cast<unsigned>(byte) >> 4U, byte & 15U}) text += "0123456789abcdef"[part];
    return text;
}
core::Result<std::vector<sim::IdentityDomain>> prepared_mp_domains(const MpAgreement& agreement) {
    using Result = core::Result<std::vector<sim::IdentityDomain>>;
    if (!agreement.session || agreement.resume || agreement.session->completed_tick() != 0)
        return refuse<std::vector<sim::IdentityDomain>>("prepared identity requires an unstepped new campaign");
    if ((agreement.provider_identity_required || agreement.runtime_services) && agreement.provider_identity.digest == Digest{})
        return refuse<std::vector<sim::IdentityDomain>>("runtime provider content identity is unavailable");
    auto saved = checkpoint::save_game_checkpoint(*agreement.session, checkpoint::game_identities(agreement.session->galaxy().setup()));
    if (!saved) return Result::failure(saved.error());
    auto domains = agreement.content.domains;
    domains.push_back(domain("gc-prepared-owner", core::sha256(saved.value())));
    domains.push_back(domain("gc-prepared-provider", agreement.provider_identity.digest));
    sim::MatchIdentity identity; identity.domains = std::move(domains);
    return Result::success(sim::compute_match_identity(std::move(identity)).domains);
}

core::Result<gc::MpRoster> seal_mp_roster(const MpLocalContent& local, gc::MpRoster draft, const MpSessionTerms& terms) {
    using Result = core::Result<gc::MpRoster>;
    const core::gc_load::Scope scope("mp.seal_roster");
    if (auto valid = gc::validate_mp_roster(draft, false); !valid) return Result::failure(valid.error());
    if (auto filled = fill_ai_claims(local, draft); !filled) return Result::failure(filled.error());
    auto derived = derive_local(local, draft, terms);
    if (!derived) return Result::failure(derived.error());
    draft.tick_zero = derived.value().tick_zero;
    return Result::success(std::move(draft));
}

core::Result<MpAgreement> seal_mp_agreement(const MpLocalContent& local, gc::MpRoster& draft, const MpSessionTerms& terms) {
    using Result = core::Result<MpAgreement>;
    const core::gc_load::Scope scope("mp.seal_agreement");
    auto sealed = draft;
    if (auto valid = gc::validate_mp_roster(sealed, false); !valid) return Result::failure(valid.error());
    if (auto filled = fill_ai_claims(local, sealed); !filled) return Result::failure(filled.error());
    auto derived = derive_local(local, sealed, terms);
    if (!derived) return Result::failure(derived.error());
    sealed.tick_zero = derived.value().tick_zero;
    if (auto valid = gc::validate_mp_roster(sealed); !valid) return Result::failure(valid.error());
    auto agreement = agreement_from_derived(local, sealed, std::move(derived).value());
    draft = std::move(sealed);
    return Result::success(std::move(agreement));
}

core::Result<MpAgreement> derive_mp_agreement(const MpLocalContent& local, const gc::MpRoster& roster, const MpSessionTerms& terms) {
    using Result = core::Result<MpAgreement>;
    const core::gc_load::Scope scope("mp.derive_agreement");
    if (auto valid = gc::validate_mp_roster(roster); !valid) return Result::failure(valid.error());
    auto derived = derive_local(local, roster, terms);
    if (!derived) return Result::failure(derived.error());
    return Result::success(agreement_from_derived(local, roster, std::move(derived).value()));
}

core::Result<void> admit_mp_extra_seats(GameSession& session, const std::span<const MpExtraSeat> extras) {
    if (extras.empty()) return core::Result<void>::success();
    // A joiner's seat is in place when it exists; a taken-back seat when it is active again.
    const auto has = [&](const MpExtraSeat& extra) {
        const auto seats = session.galaxy().seats();
        if (extra.leave)
            return std::any_of(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == extra.seat && !row.active; });
        return std::any_of(seats.begin(), seats.end(), [&](const auto& row) {
            return row.seat_id == extra.seat && row.kind == sim::SeatKind::human && row.player == extra.player && (!extra.rejoin || row.active); });
    };
    std::vector<sim::SeatId> back;
    std::vector<sim::SeatId> gone;
    std::vector<gc::PlayerId> players;
    bool joins_missing = false;
    for (const auto& extra : extras) {
        if (extra.leave) {
            // A seat that is already inactive (a recovery base saved after it left) is left as it is.
            const auto seats = session.galaxy().seats();
            if (std::any_of(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == extra.seat && row.active; })) gone.push_back(extra.seat);
        }
        else if (extra.rejoin) { if (!has(extra)) back.push_back(extra.seat); }
        else { players.push_back(extra.player); joins_missing = joins_missing || !has(extra); }
    }
    // One pass in seat order: each may queue a boundary in a running battle (#10670), and those run in key order.
    std::vector<std::pair<sim::SeatId, bool>> changes;
    for (const auto seat : gone) changes.emplace_back(seat, true);
    for (const auto seat : back) changes.emplace_back(seat, false);
    std::sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [seat, leaves] : changes) {
        const std::array one{seat};
        if (auto changed = leaves ? session.depart_human_seats(one) : session.reseat_human_seats(one); !changed) return changed;
    }
    if (joins_missing)
        if (auto admitted = session.admit_human_seats(players); !admitted) return admitted;
    if (!std::all_of(extras.begin(), extras.end(), has)) return refuse<void>("extra_seat_mismatch");
    return core::Result<void>::success();
}

std::string mp_seat_view_problem(const CampaignSetupPlan& plan, const GameSession& session, const sim::SeatId seat) {
    const auto& galaxy = session.galaxy();
    const auto seats = galaxy.seats();
    const auto live = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
    const auto bindings = plan.player_bindings();
    const auto binding_of = [&](const gc::PlayerId player) {
        return std::find_if(bindings.begin(), bindings.end(), [&](const auto& row) { return row.player.player_id == player; });
    };
    const auto faction_of = [&](const gc::PlayerId player) {
        const auto found = binding_of(player);
        return found == bindings.end() ? std::string{} : found->faction;
    };
    std::string reason;
    if (live == seats.end()) reason = "the seat is not in the session's seat table";
    else if (live->kind != sim::SeatKind::human) reason = "the seat is not a human seat";
    else if (!live->active) reason = "the seat is not active (its player left the saved game and nobody took the seat back)";
    else {
        const auto& snapshot = galaxy.snapshot();
        // A session built without an observer setup (a headless fixture) has no per-seat view to open: nothing to check there.
        if (!snapshot || !snapshot->observer()) return {};
        const auto view = galaxy.view_snapshot({live->player});
        if (!view) reason = "the seat's player is not a human observer of the campaign";
        else if (view->view_player() != live->player) reason = "the seat's view belongs to player " + std::to_string(view->view_player());
        else if (const auto binding = binding_of(live->player); binding == bindings.end()) reason = "the plan binds no faction to the seat's player";
        else if (!binding->active) reason = "the plan marks the seat's player inactive";
        else if (binding->faction.empty()) reason = "the plan binds an empty faction name to the seat's player";
    }
    if (reason.empty()) return {};
    std::string out = "seat " + std::to_string(seat.value);
    if (live != seats.end()) out += " (player " + std::to_string(live->player) + ", faction " + faction_of(live->player) + ")";
    out += ": " + reason + ". Bindings checked:";
    for (const auto& row : bindings)
        out += " [player " + std::to_string(row.player.player_id) + " active=" + (row.active ? "1" : "0") + " faction=" + row.faction + "]";
    out += ". Seats:";
    for (const auto& row : seats)
        out += " [seat " + std::to_string(row.seat_id.value) + " player " + std::to_string(row.player) + (row.kind == sim::SeatKind::human ? " human" : " other")
            + " active=" + (row.active ? "1" : "0") + "]";
    out += ". Human observers:";
    if (const auto& snapshot = galaxy.snapshot(); snapshot && snapshot->observer())
        for (const auto player : snapshot->observer()->human_observers) out += " " + std::to_string(player);
    return out;
}

core::Result<MpAgreement> plan_mp_restore_identity(const MpLocalContent& local, const gc::MpRoster& roster,
    const MpSessionTerms& terms, std::span<const std::uint8_t> bytes, const checkpoint::GameResumeMetadata& metadata,
    const std::atomic<bool>* cancel) {
    using Result = core::Result<MpAgreement>;
    const auto stopped = [cancel] { return cancel && cancel->load(std::memory_order_acquire); };
    if (auto valid = gc::validate_mp_roster(roster); !valid) return Result::failure(valid.error());
    if (stopped()) return refuse<MpAgreement>("restore_cancelled");
    const Digest tick_zero = metadata.state_digest;
    auto derived = derive_saved(local, roster, terms, bytes, nullptr, &tick_zero, cancel);
    if (stopped()) return refuse<MpAgreement>("restore_cancelled");
    if (!derived) return Result::failure(derived.error());
    auto claims = roster; claims.tick_zero = derived.value().tick_zero;
    auto agreement = agreement_from_derived(local, claims, std::move(derived).value());
    agreement.resume = metadata;
    return Result::success(std::move(agreement));
}

core::Result<MpAgreement> restore_mp_agreement(const MpLocalContent& local, const gc::MpRoster& roster,
    const MpSessionTerms& terms, std::span<const std::uint8_t> bytes, const checkpoint::GameResumeMetadata& metadata,
    const std::atomic<bool>* cancel, const std::span<const MpExtraSeat> extras) {
    using Result = core::Result<MpAgreement>;
    const auto stopped = [cancel] { return cancel && cancel->load(std::memory_order_acquire); };
    if (auto valid = gc::validate_mp_roster(roster); !valid) return Result::failure(valid.error());
    if (stopped()) return refuse<MpAgreement>("restore_cancelled");
    auto derived = derive_saved(local, roster, terms, bytes, nullptr, nullptr, cancel);
    if (stopped()) return refuse<MpAgreement>("restore_cancelled");
    if (!derived) return Result::failure(derived.error());
    // #8946: a save whose script bindings were mapped by name restores to a rebased hash (the same on every peer, which derive it
    // from the same file). The host's claim is then compared with the restored hash in the view the older build had (saved binding
    // list and numbers), so a claim that does not match the save is still refused.
    auto* restored_scripts = derived.value().session->galactic_scripts();
    const bool rebased = restored_scripts && !restored_scripts->binding_upgrades().empty();
    Digest claimed_view = derived.value().tick_zero;
    if (rebased) {
        restored_scripts->set_pre_upgrade_view(true);
        auto older = digest_from_hex(derived.value().session->state_sha256());
        restored_scripts->set_pre_upgrade_view(false);
        if (!older) return Result::failure(older.error());
        claimed_view = older.value();
    }
    if (derived.value().session->completed_tick() != metadata.completed_tick
        || claimed_view != metadata.state_digest)
        return refuse<MpAgreement>("restored_state_hash_mismatch");
    // #9637: the start claim of a restore is the digest the checkpoint was agreed on (the saved one, equal to the claimed view just
    // checked), never this build's rebased hash. The early offer (plan_mp_restore_identity) and every peer's own restore therefore name
    // the same claim, whether or not a script binding was added since the save; the rebased hash is still the same on every peer.
    derived.value().tick_zero = claimed_view;
    // The saved state matched what the host claimed; now seat the joining humans (the amended hash is what the
    // lockstep tick hashes and the setup's terms digest, which binds every seat id, then hold every peer to).
    if (auto admitted = admit_mp_extra_seats(*derived.value().session, extras); !admitted) return Result::failure(admitted.error());
    // The resume claim replaces the tick-zero claim only in this start domain.
    auto claims = roster; claims.tick_zero = derived.value().tick_zero;
    auto agreement = agreement_from_derived(local, claims, std::move(derived).value());
    agreement.resume = metadata;
    return Result::success(std::move(agreement));
}

core::Result<checkpoint::RecoveredCheckpoint> recover_mp_history(const MpLocalContent& local, const gc::MpRoster& roster,
    const MpSessionTerms& terms, std::span<const std::uint8_t> bytes) {
    using Result = core::Result<checkpoint::RecoveredCheckpoint>;
    if (auto valid = gc::validate_mp_roster(roster); !valid) return Result::failure(valid.error());
    if (bytes.empty()) return refuse<checkpoint::RecoveredCheckpoint>("no saved game to convert");
    checkpoint::RecoveredCheckpoint recovered;
    auto derived = derive_saved(local, roster, terms, bytes, &recovered);
    if (!derived) return Result::failure(derived.error());
    if (recovered.bytes.empty()) return refuse<checkpoint::RecoveredCheckpoint>("history_recovery_unavailable");
    return Result::success(std::move(recovered));
}
} // namespace eawr::campaign
