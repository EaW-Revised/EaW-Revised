// #3768: the galactic-campaign-v1 setup proposal over the existing setup/readiness service. Two peers and eight
// seats reach the tick-zero barrier on identities each peer derived from its own content; every refusal happens
// before a shared step; the skirmish proposal bytes keep their documented layout.
#include "eawr/checkpoint/save_file.hpp"
#include "setup_test_support.hpp"
#include "eawr/net/galactic_checkpoint_transfer.hpp"
#include "eawr/net/galactic_join.hpp"
#include "eawr/net/galactic_checkpoint_worker.hpp"
#include "eawr/net/transfer_pacer.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "fake_transport.hpp"

#include "eawr/campaign/mp_agreement.hpp"
#include "eawr/net/galactic_setup.hpp"
#include "eawr/sim/world.hpp"

#include "eawr/net/tcp_transport.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/net/network_introduction.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace setup_test;
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace dg = eawr::data::galactic;
using Fixed = eawr::sim::math::Fixed;
using Digest = std::array<std::uint8_t, 32>;

Fixed whole(std::int64_t value) { return Fixed::from_integer(value).value(); }

struct Names {
    std::string a{"REBEL"}, b{"EMPIRE"}, ai{"UNDERWORLD"}, extra_ai, neutral{"NEUTRAL"};
};

dg::GalacticData make_data(const Names& names) {
    dg::GalacticData d;
    std::vector<std::string> factions{names.a, names.b, names.ai};
    if (!names.extra_ai.empty()) factions.push_back(names.extra_ai);
    for (const auto& name : factions) {
        dg::Faction row; row.name = name; row.is_neutral = false; row.is_playable = name == names.a || name == names.b;
        row.displayed_tech_level_adjustment = 0;
        row.multiplayer_campaign_heroes = {"Hero", "Hero"};
        d.factions.push_back(row);
    }
    dg::Faction neutral; neutral.name = names.neutral; neutral.is_neutral = true; neutral.displayed_tech_level_adjustment = 0;
    d.factions.push_back(neutral);
    dg::Planet planet; planet.name = "P"; planet.galactic_position = dg::Position{}; planet.behaviors = {"PLANET"};
    d.planets.push_back(planet);
    d.constants = {{"MaximumFleetMovementDistance", "10", whole(10)}, {"Fiscal_Cycle_Time_In_Secs", "45", whole(45)}};
    dg::Campaign campaign; campaign.name = "Multiplayer"; campaign.locations = {"P"}; campaign.planets = {"P"};
    campaign.supports_custom_settings = true; campaign.is_multiplayer = true;
    for (const auto& name : factions) {
        campaign.starting_credits.push_back({name, 9000}); campaign.starting_tech_levels.push_back({name, 2});
        campaign.max_tech_levels.push_back({name, 5}); campaign.home_locations.push_back({name, "P"});
    }
    d.campaigns.push_back(campaign);
    return d;
}
eawr::units::GalacticTypeTable make_types() {
    eawr::units::GalacticType ship; ship.name = "Ship"; ship.object_class = "SpaceUnit"; ship.can_hyperspace_without_ability = true;
    auto hero = ship; hero.name = "Hero";
    eawr::units::GalacticTypeTable table; table.types = {ship, hero};
    return table;
}
// What one peer owns: its installed content, as the loader would hand it over. Pointers into itself: never moved.
struct Local {
    dg::GalacticData data;
    eawr::units::GalacticTypeTable types;
    cp::MpLocalContent content;
    explicit Local(const Names& names = {}) : data(make_data(names)), types(make_types()) {
        content.data = &data; content.types = &types;
        content.script_manifest_digest = std::string(64, 'a'); content.xml_digest = std::string(64, 'b');
        content.command_quota = static_cast<std::uint32_t>(net::max_batch_commands);
        content.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
        // Independent of the digests, so a single content difference moves exactly its own identity domain.
        content.ai_configuration = [](std::string_view faction, gc::PlayerId player, std::string_view) {
            std::string text = "ai:" + std::string(faction) + ":" + std::to_string(player);
            return eawr::core::Result<Bytes>::success(Bytes(text.begin(), text.end()));
        };
    }
    Local(const Local&) = delete;
    Local& operator=(const Local&) = delete;
};

gc::MpRosterPlayer mk_faction(gc::PlayerId id, const std::string& name) {
    gc::MpRosterPlayer row; row.player = id; row.faction_id = id; row.faction = name;
    return row;
}
gc::Seat mk_human(std::uint32_t seat, gc::PlayerId player, std::uint32_t side, std::uint32_t slot) {
    return {sim::SeatId{seat}, player, sim::SeatKind::human, slot, true, side};
}
gc::Seat mk_ai_seat(std::uint32_t seat, gc::PlayerId player) {
    return {sim::SeatId{seat}, player, sim::SeatKind::ai, 0, true, 0};
}
// Two human sides against each other, plus data-driven AI factions and the neutral player.
gc::MpRoster two_sides(const Names& names = {}) {
    gc::MpRoster roster; roster.campaign = "Multiplayer"; roster.difficulty = "Normal_Default";
    roster.players = {mk_faction(1, names.a), mk_faction(2, names.b), mk_faction(3, names.ai)};
    roster.seats = {mk_human(1, 1, 1, 0), mk_human(2, 2, 2, 1), mk_ai_seat(101, 3)};
    gc::PlayerId next = 4;
    if (!names.extra_ai.empty()) { roster.players.push_back(mk_faction(next, names.extra_ai)); roster.seats.push_back(mk_ai_seat(102, next)); ++next; }
    roster.players.push_back(mk_faction(next, names.neutral));
    roster.teams = {{1, sim::SeatId{1}, false}, {2, sim::SeatId{2}, false}};
    return roster;
}
// Eight humans share one faction against two AI factions.
gc::MpRoster coop_eight() {
    gc::MpRoster roster; roster.campaign = "Multiplayer"; roster.difficulty = "Normal_Default";
    roster.players = {mk_faction(1, "REBEL"), mk_faction(2, "EMPIRE"), mk_faction(3, "UNDERWORLD"), mk_faction(4, "NEUTRAL")};
    for (std::uint32_t seat = 1; seat <= 8; ++seat) roster.seats.push_back(mk_human(seat, 1, 1, seat - 1));
    roster.seats.push_back(mk_ai_seat(101, 2)); roster.seats.push_back(mk_ai_seat(102, 3));
    roster.teams = {{1, sim::SeatId{1}, false}};
    return roster;
}

constexpr std::uint64_t match_seed = 4242;
cp::MpSessionTerms default_terms() {
    cp::MpSessionTerms terms;
    terms.seed = match_seed;
    terms.command_quota = static_cast<std::uint32_t>(net::max_batch_commands);
    terms.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    return terms;
}

// The setup proposal a host would publish: the sealed roster, the host's own derived identity, one peer per human seat.
net::SetupOffer make_offer(Local& host, gc::MpRoster draft, std::optional<Digest> forged_tick_zero = {}) {
    const auto terms = default_terms();
    auto sealed = require(cp::seal_mp_roster(host.content, std::move(draft), terms));
    if (forged_tick_zero) sealed.tick_zero = *forged_tick_zero;
    auto agreement = require(cp::derive_mp_agreement(host.content, sealed, terms));
    net::SetupOffer proposal;
    proposal.domain = std::string(net::galactic_setup_domain);
    proposal.seed = match_seed;
    net::GalacticSetupPayload payload; payload.roster = sealed;
    proposal.setup = require(net::encode_galactic_setup(payload));
    net::PeerIndex peer = 0;
    for (const auto& seat : sealed.seats) if (seat.kind == sim::SeatKind::human) proposal.seats.push_back({peer++, seat.seat_id, seat.player});
    proposal.identity = {std::string(eawr::core::build_identity()), agreement.content};
    if (forged_tick_zero) {
        for (auto& entry : proposal.identity.content.domains)
            if (entry.name == net::galactic_tick_zero_domain) entry.digest = *forged_tick_zero;
        proposal.identity.content = sim::compute_match_identity(std::move(proposal.identity.content));
    }
    return proposal;
}

// The tick-zero state of a derived campaign. Stepping belongs to the galactic adapter (GCMP #3769); setup only needs
// the barrier hash, which is the session's own state digest.
class TickZeroAdapter final : public net::SessionAdapter {
public:
    explicit TickZeroAdapter(std::shared_ptr<cp::GameSession> session) : session_(std::move(session)) {}
    std::uint64_t completed_tick() const override { return 0; }
    std::string state_hash() const override { return session_->state_sha256(); }
    Bytes canonical_state() const override { const auto hash = state_hash(); return Bytes(hash.begin(), hash.end()); }
    eawr::core::Result<void> validate(const net::SeatInput&) const override { return unavailable<void>(); }
    eawr::core::Result<void> install(std::span<const net::SeatInput>) override { return unavailable<void>(); }
    eawr::core::Result<Bytes> canonical_input() const override { return eawr::core::Result<Bytes>::success(Bytes{}); }
    eawr::core::Result<net::CompletedTick> step() override { return unavailable<net::CompletedTick>(); }
    bool is_departure(const net::SeatInput&) const override { return false; }
private:
    template<class T> static eawr::core::Result<T> unavailable() {
        eawr::core::Diagnostic diagnostic; diagnostic.code = "EAWR-TEST-0001";
        diagnostic.message = "the galactic lockstep adapter is GCMP #3769";
        return eawr::core::Result<T>::failure(std::move(diagnostic));
    }
    std::shared_ptr<cp::GameSession> session_;
};

struct Holder {
    std::shared_ptr<cp::MpAgreement> agreement;
    int builds{};
};

// A lying host adjusts what its own identify provider reports so that it accepts its own proposal.
using HostAdjust = std::function<void(sim::MatchAgreement&, const net::SetupOffer&)>;

class Group {
public:
    Group(std::vector<std::shared_ptr<Local>> members, const net::SetupOffer& proposal, net::SetupOptions options = {},
        HostAdjust host_adjust = {})
        : network(static_cast<std::uint32_t>(members.size())), members_(std::move(members)) {
        for (net::PeerIndex peer = 0; peer < members_.size(); ++peer) {
            transports.push_back(std::make_unique<eawr::testing::FakeTransport>(network, peer));
            net::DesyncOptions monitor_options; monitor_options.exchange_every = 1000;
            monitors.push_back(std::make_unique<net::DesyncMonitor>(*transports.back(), monitor_options));
            holders.push_back(std::make_shared<Holder>());
            auto provider = providers(*monitors.back(), executor);
            provider.identify = [local = members_[peer], holder = holders.back(), adjust = peer == 0 ? host_adjust : HostAdjust{}](
                const net::SetupOffer& selected) -> eawr::core::Result<sim::MatchAgreement> {
                auto payload = net::decode_galactic_setup(selected.setup);
                if (!payload) return eawr::core::Result<sim::MatchAgreement>::failure(payload.error());
                cp::MpSessionTerms session_terms;
                session_terms.seed = selected.seed;
                session_terms.command_quota = payload.value().command_quota; session_terms.byte_quota = payload.value().byte_quota;
                auto derived = cp::derive_mp_agreement(local->content, payload.value().roster, session_terms);
                if (!derived) return eawr::core::Result<sim::MatchAgreement>::failure(derived.error());
                holder->agreement = std::make_shared<cp::MpAgreement>(std::move(derived).value());
                sim::MatchAgreement result{std::string(eawr::core::build_identity()), holder->agreement->content};
                if (adjust) adjust(result, selected);
                return eawr::core::Result<sim::MatchAgreement>::success(std::move(result));
            };
            provider.build = [holder = holders.back()](const net::SetupOffer&)
                -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
                ++holder->builds;
                return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success(
                    std::make_unique<TickZeroAdapter>(holder->agreement->session));
            };
            sessions.push_back(peer == 0 ? require(net::SetupSession::host(*transports.back(), proposal, std::move(provider), options))
                                         : require(net::SetupSession::join(*transports.back(), std::move(provider), options)));
        }
    }
    void pump(bool expect_ok) {
        ++network.round;
        for (auto& session : sessions) {
            auto pumped = session.pump(network.round);
            if (expect_ok) require(std::move(pumped));
        }
    }
    bool every(net::SetupPhase phase) const {
        return std::all_of(sessions.begin(), sessions.end(), [phase](const auto& session) { return session.phase() == phase; });
    }
    void ready() {
        for (unsigned i = 0; i < 400; ++i) { pump(true); if (every(net::SetupPhase::ready)) return; }
        throw std::runtime_error("galactic setup never reached ready");
    }
    void refused() {
        for (unsigned i = 0; i < 400; ++i) {
            pump(false);
            if (std::all_of(sessions.begin(), sessions.end(), [](const auto& session) { return session.refusal().has_value(); })) return;
        }
        throw std::runtime_error("refusal did not reach every peer");
    }
    // Identity domains that differ between the host's and a peer's local derivation.
    std::set<std::string> differing(std::size_t peer) const {
        std::set<std::string> out;
        const auto& left = holders[0]->agreement->content.domains;
        const auto& right = holders[peer]->agreement->content.domains;
        for (const auto& domain : left) {
            const auto found = std::find_if(right.begin(), right.end(), [&](const auto& row) { return row.name == domain.name; });
            if (found == right.end() || found->digest != domain.digest) out.insert(domain.name);
        }
        return out;
    }
    eawr::testing::FakeNetwork network;
    sim::InlineExecutor executor;
    std::vector<std::unique_ptr<eawr::testing::FakeTransport>> transports;
    std::vector<std::unique_ptr<net::DesyncMonitor>> monitors;
    std::vector<std::shared_ptr<Holder>> holders;
    std::vector<net::SetupSession> sessions;
private:
    std::vector<std::shared_ptr<Local>> members_;
};

std::vector<std::shared_ptr<Local>> peers_of(std::size_t count, const Names& names = {}) {
    std::vector<std::shared_ptr<Local>> out;
    for (std::size_t i = 0; i < count; ++i) out.push_back(std::make_shared<Local>(names));
    return out;
}
std::string hex(std::span<const std::uint8_t> digest) {
    std::string out;
    for (const auto byte : digest) {
        out.push_back("0123456789abcdef"[byte >> 4U]);
        out.push_back("0123456789abcdef"[byte & 15U]);
    }
    return out;
}

void check_ready_group(Group& group, const net::SetupOffer& proposal, const std::string& label) {
    group.ready();
    std::vector<net::SetupResult> results;
    for (auto& session : group.sessions) results.push_back(require(session.take_result()));
    const auto claim = require(net::decode_galactic_setup(proposal.setup)).roster.tick_zero;
    for (std::size_t peer = 0; peer < results.size(); ++peer) {
        auto& result = results[peer];
        expect(result.adapter().completed_tick() == 0, label + ": the barrier never steps tick one");
        expect(result.adapter().state_hash() == hex(claim), label + ": every peer's own tick-zero digest equals the agreed one");
        expect(result.offer().seats == proposal.seats && result.offer().seed == proposal.seed, label + ": seat mapping and seed agreed");
        expect(group.holders[peer]->builds == 1, label + ": each peer built from its own derivation once");
        expect(group.holders[peer]->agreement->content == group.holders[0]->agreement->content, label + ": identical derived identities");
    }
}

void agreement_rules_flavour() {
    Local host, peer;
    auto mp_terms = default_terms();
    auto sp_terms = mp_terms; sp_terms.rules_flavour = cp::CampaignRulesFlavour::single_player;
    auto mp_roster = coop_eight(), sp_roster = coop_eight();
    const auto mp = require(cp::seal_mp_agreement(host.content, mp_roster, mp_terms));
    const auto sp = require(cp::seal_mp_agreement(host.content, sp_roster, sp_terms));
    const auto same = require(cp::derive_mp_agreement(peer.content, sp_roster, sp_terms));
    expect(mp.plan->rules_flavour() == cp::CampaignRulesFlavour::multiplayer
        && sp.plan->mode() == cp::CampaignSetupMode::multiplayer
        && sp.plan->rules_flavour() == cp::CampaignRulesFlavour::single_player,
        "agreement resolves rules independently of networked transport");
    expect(mp.content != sp.content && same.content == sp.content,
        "agreed flavour is deterministic and different flavours cannot agree");
    const auto rules_domain = [](const auto& agreement) {
        const auto found = std::find_if(agreement.content.domains.begin(), agreement.content.domains.end(),
            [](const auto& row) { return row.name == cp::mp_domains::rules; });
        return found->digest;
    };
    expect(rules_domain(mp) != rules_domain(sp), "rules digest explicitly seals the flavour");
    const auto mismatch = require(cp::derive_mp_agreement(peer.content, sp_roster, mp_terms));
    expect(mismatch.content != sp.content, "a peer using another flavour refuses the SP agreement");
    // B2: a single-player entry is admitted with single-player rules and its authored human faction only.
    peer.data.campaigns.front().is_multiplayer = false;
    expect(!cp::derive_mp_agreement(peer.content, sp_roster, sp_terms), "a single-player entry with no human faction is refused");
    for (auto* local : {&host, &peer}) { local->data.campaigns.front().is_multiplayer = false; local->data.campaigns.front().starting_active_player = "Rebel"; }
    auto coop_roster = coop_eight();
    const auto sealed = require(cp::seal_mp_agreement(host.content, coop_roster, default_terms()));
    const auto derived = require(cp::derive_mp_agreement(peer.content, coop_roster, default_terms()));
    expect(derived.plan->mode() == cp::CampaignSetupMode::multiplayer
        && derived.plan->rules_flavour() == cp::CampaignRulesFlavour::single_player
        && derived.plan->multiplayer_heroes().empty() && !derived.plan->solo_reference_human(),
        "an omitted flavour follows the single-player entry: networked transport, authored rules, no MP heroes");
    expect(sealed.content == derived.content, "both peers derive the same co-op agreement from the entry alone");
    expect(net::galactic_content_id(sealed.content) == cp::mp_content_id(std::string(64, 'b')) && cp::mp_content_id(std::string(64, 'd')) != cp::mp_content_id(std::string(64, 'b')),
        "a claim's content is known without the campaign and is part of the match's identity");
    auto explicit_mp = default_terms(); explicit_mp.rules_flavour = cp::CampaignRulesFlavour::multiplayer;
    expect(!cp::derive_mp_agreement(peer.content, coop_roster, explicit_mp),
        "multiplayer rules on a single-player entry are refused");
    peer.data.campaigns.front().starting_active_player = "Empire";
    expect(!cp::derive_mp_agreement(peer.content, coop_roster, default_terms()), "humans off the authored faction are refused");
    peer.data.campaigns.front().starting_active_player = "Rebel";
    peer.data.campaigns.front().is_story_campaign = true;
    expect(!cp::derive_mp_agreement(peer.content, coop_roster, default_terms()), "a story campaign is refused");
    peer.data.campaigns.front().is_story_campaign.reset(); peer.data.campaigns.front().tutorial = true;
    expect(!cp::derive_mp_agreement(peer.content, coop_roster, default_terms()), "a tutorial is refused");
}
void agreement_two_peers() {
    auto cohort = peers_of(2);
    const auto proposal = make_offer(*cohort[0], two_sides());
    Group group(cohort, proposal);
    check_ready_group(group, proposal, "two peers");
    const auto& domains = group.holders[1]->agreement->content.domains;
    for (const auto name : {"gc-campaign", "gc-content", "gc-map", "gc-story", "gc-ai-data", "gc-ai-controllers", "gc-resolver", "gc-rules", "gc-tick-zero"})
        expect(std::any_of(domains.begin(), domains.end(), [&](const auto& row) { return row.name == name; }), std::string("identity domain ") + name);
    expect(net::galactic_tick_zero_domain == cp::mp_domains::tick_zero, "net and campaign agree on the tick-zero domain name");
    const auto roster = require(net::decode_galactic_setup(proposal.setup)).roster;
    expect(roster.teams.size() == 2 && roster.seats.size() == 3, "two human sides plus an AI seat");
}
void agreement_eight_seats() {
    auto cohort = peers_of(8);
    const auto proposal = make_offer(*cohort[0], coop_eight());
    expect(proposal.seats.size() == 8, "eight human peers on one faction");
    Group group(cohort, proposal);
    check_ready_group(group, proposal, "eight seats");
}
void data_driven_factions() {
    const Names renamed{"CORPORATE_SECTOR", "ZANN_CONSORTIUM", "HUTT_CARTEL", "BLACK_SUN", "UNCLAIMED"};
    auto cohort = peers_of(2, renamed);
    const auto proposal = make_offer(*cohort[0], two_sides(renamed));
    Group group(cohort, proposal);
    check_ready_group(group, proposal, "renamed factions");
    const auto roster = require(net::decode_galactic_setup(proposal.setup)).roster;
    expect(roster.players.size() == 5 && roster.players[0].faction == "CORPORATE_SECTOR" && roster.players[3].faction == "BLACK_SUN"
        && !roster.players[2].ai_configuration.empty() && !roster.players[3].ai_configuration.empty()
        && roster.players[0].ai_configuration.empty(), "renamed and additional AI factions keep their own controller configuration");
    auto stock = peers_of(2);
    const auto stock_offer = make_offer(*stock[0], two_sides());
    expect(net::decode_galactic_setup(stock_offer.setup).value().roster.tick_zero != roster.tick_zero,
        "faction names and counts are part of the agreed tick-zero state");
}

// Each variant changes one thing about the second peer's installed content or build.
void content_refusals() {
    struct Variant {
        std::string name;
        std::function<void(Local&)> change;
        std::set<std::string> expected_within; // domains that must differ
        std::set<std::string> exactly;         // when nonempty, the complete set
    };
    const std::vector<Variant> variants{
        {"campaign xml", [](Local& l) { l.data.planets[0].planet_credit_value = whole(17); }, {"gc-content"}, {}},
        {"map", [](Local& l) { l.data.planets[0].galactic_position = dg::Position{whole(5), whole(0), whole(0)}; }, {"gc-map"}, {}},
        {"story scripts", [](Local& l) { l.content.script_manifest_digest = std::string(64, 'c'); }, {}, {"gc-story"}},
        {"story names", [](Local& l) { l.data.campaigns[0].rebel_story_name = "Other_Story"; }, {"gc-story"}, {}},
        {"faction story associations", [](Local& l) { l.data.campaigns[0].story_names.push_back({"Extra", "Extra.xml"}); },
            {"gc-content", "gc-story"}, {}},
        {"ai data", [](Local& l) { l.content.xml_digest = std::string(64, 'd'); }, {}, {"gc-ai-data"}},
        {"resolver", [](Local& l) { l.data.constants.push_back({"AutoResolve_Test", "2", whole(2)}); }, {"gc-resolver"}, {}},
        // Sandbox policy v4: a peer still on the previous Lua sandbox policy disagrees on the rules domain alone.
        {"sandbox policy v3", [](Local& l) { l.content.sandbox_policy = "eawr-lua-sandbox-v3"; }, {}, {"gc-rules"}},
        {"ai controllers", [](Local& l) {
             l.content.ai_configuration = [](std::string_view, gc::PlayerId, std::string_view) {
                 return eawr::core::Result<Bytes>::success(Bytes{9, 9, 9});
             }; }, {"gc-ai-controllers", "gc-tick-zero"}, {}},
    };
    for (const auto& variant : variants) {
        auto cohort = peers_of(2);
        variant.change(*cohort[1]);
        const auto proposal = make_offer(*cohort[0], two_sides());
        Group group(cohort, proposal);
        group.refused();
        const auto& refusal = *group.sessions[1].refusal();
        expect(refusal.reason == net::SetupReason::identity && refusal.domain.starts_with("gc-"),
            variant.name + ": refused as an identity mismatch naming a campaign domain, got " + refusal.domain);
        expect(*group.sessions[0].refusal() == refusal, variant.name + ": the host retains the same refusal");
        expect(group.holders[1]->builds == 0 && group.holders[0]->builds == 1,
            variant.name + ": the mismatched peer never builds a session");
        const auto differing = group.differing(1);
        for (const auto& name : variant.expected_within)
            expect(differing.contains(name), variant.name + ": " + name + " must differ");
        if (!variant.exactly.empty()) expect(differing == variant.exactly, variant.name + ": exactly the named domains differ");
        expect(!differing.empty() && refusal.domain == *differing.begin(), variant.name + ": the refusal names the first differing domain");
        expect(!group.sessions[1].take_result() && !group.sessions[0].take_result(), variant.name + ": no result without agreement");
    }
}
// The proposal decoded fine but this peer's content cannot run it at all.
void incompatible_content() {
    {
        auto cohort = peers_of(2);
        cohort[1]->data.campaigns.clear();
        const auto proposal = make_offer(*cohort[0], two_sides());
        Group group(cohort, proposal); group.refused();
        expect(group.sessions[1].refusal()->reason == net::SetupReason::local_build
            && group.sessions[1].refusal()->message.find("not installed") != std::string::npos, "a missing campaign is refused");
    }
    {
        auto cohort = peers_of(2);
        cohort[1]->data.campaigns[0].is_multiplayer = false;
        const auto proposal = make_offer(*cohort[0], two_sides());
        Group group(cohort, proposal); group.refused();
        expect(group.sessions[1].refusal()->reason == net::SetupReason::local_build, "a single-player campaign is refused");
    }
    {
        auto cohort = peers_of(2);
        cohort[1]->data.factions[1].is_playable = false;
        const auto proposal = make_offer(*cohort[0], two_sides());
        Group group(cohort, proposal); group.refused();
        expect(group.sessions[1].refusal()->reason == net::SetupReason::local_build
            && group.holders[1]->builds == 0, "a human seat on a faction this content does not let humans play is refused");
    }
    {
        auto cohort = peers_of(2);
        cohort[1]->content.command_quota -= 1;
        const auto proposal = make_offer(*cohort[0], two_sides());
        Group group(cohort, proposal); group.refused();
        expect(group.sessions[1].refusal()->reason == net::SetupReason::local_build
            && group.sessions[1].refusal()->message.find("quotas") != std::string::npos, "different batch quotas are refused");
    }
}
// The peer derives with a different local seed; the host's tick-zero claim cannot replace its result.
void seed_refusal() {
    auto cohort = peers_of(2);
    const auto proposal = make_offer(*cohort[0], two_sides());
    const auto peer = cohort[1];
    peer->content.planner = [local = peer.get()](const cp::CampaignSetupOptions& options,
        std::string_view campaign, std::string_view) {
        auto different = options;
        ++different.seed;
        return cp::plan_campaign_setup(local->data, local->types, campaign, different);
    };
    Group group(cohort, proposal);
    group.refused();
    const auto& refusal = *group.sessions[1].refusal();
    expect(refusal.reason == net::SetupReason::identity && refusal.domain == "gc-tick-zero",
        "a differing local seed is refused with gc-tick-zero as the first differing domain");
    expect(group.differing(1) == std::set<std::string>{"gc-tick-zero"}, "only tick zero differs for a seed change");
    expect(*group.sessions[0].refusal() == refusal && group.holders[1]->builds == 0,
        "seed refusal reaches the host before the peer builds an adapter");
    expect(!group.sessions[0].take_result() && !group.sessions[1].take_result(), "a seed mismatch cannot release shared steps");
}
// A host that claims a tick-zero digest its content does not produce never replaces a peer's own computation.
void forged_host_digest() {
    Digest forged{};
    forged.fill(0x5a);
    auto cohort = peers_of(2);
    const auto proposal = make_offer(*cohort[0], two_sides(), forged);
    Group group(cohort, proposal, {}, [forged](sim::MatchAgreement& reported, const net::SetupOffer&) {
        for (auto& entry : reported.content.domains)
            if (entry.name == net::galactic_tick_zero_domain) entry.digest = forged;
        reported.content = sim::compute_match_identity(std::move(reported.content));
    });
    group.refused();
    const auto& refusal = *group.sessions[1].refusal();
    expect(refusal.reason == net::SetupReason::identity && refusal.domain == "gc-tick-zero", "forged tick-zero claim is refused by name");
    expect(group.holders[1]->builds == 0, "the peer never builds from a forged claim");
    expect(group.holders[1]->agreement->tick_zero != forged, "the peer kept its own digest");
    // The forged claim cannot ride an identity that disagrees with it either.
    auto honest = peers_of(2);
    auto mismatched = make_offer(*honest[0], two_sides());
    auto roster = require(net::decode_galactic_setup(mismatched.setup));
    roster.roster.tick_zero = forged;
    mismatched.setup = require(net::encode_galactic_setup(roster));
    expect(!net::encode_setup_offer(mismatched), "payload and identity must carry the same tick-zero claim");
}
// A roster whose AI configuration the peer would not use is refused even when the rest of the proposal is honest.
void forged_controller_claim() {
    auto cohort = peers_of(2);
    auto proposal = make_offer(*cohort[0], two_sides());
    auto payload = require(net::decode_galactic_setup(proposal.setup));
    payload.roster.players[2].ai_configuration = Bytes{1, 2, 3};
    proposal.setup = require(net::encode_galactic_setup(payload));
    // The lying host keeps its honest digests and reports them for its own check, as a forged proposal would.
    Group group(cohort, proposal, {}, [](sim::MatchAgreement& reported, const net::SetupOffer& selected) {
        reported = selected.identity;
    });
    group.refused();
    expect(group.sessions[1].refusal().has_value() && group.sessions[1].refusal()->reason == net::SetupReason::identity
        && group.sessions[1].refusal()->domain == "gc-ai-controllers", "a controller claim that differs from local derivation is refused");
    expect(group.holders[1]->builds == 0, "the peer never builds from a forged controller claim");
}

// #8071: the agreed AI difficulty is part of every AI faction's controller claim, so a peer is refused a claim that was not made at
// the difficulty the offer's roster states: the players never start at different levels.
void difficulty_is_agreed_and_a_mismatch_is_refused() {
    auto cohort = peers_of(2);
    // The production claim (no test override): faction, player, the agreed difficulty and the local content digests.
    for (auto& peer : cohort) peer->content.ai_configuration = {};
    auto hard_roster = two_sides();
    hard_roster.difficulty = "Hard_Default";
    const auto normal = make_offer(*cohort[0], two_sides());
    auto proposal = make_offer(*cohort[0], hard_roster);
    const auto normal_claim = require(net::decode_galactic_setup(normal.setup)).roster.players[2].ai_configuration;
    auto payload = require(net::decode_galactic_setup(proposal.setup));
    expect(payload.roster.difficulty == "Hard_Default", "the agreed roster carries the host's difficulty");
    expect(!normal_claim.empty() && payload.roster.players[2].ai_configuration != normal_claim,
        "the AI faction's controller claim differs between difficulties");
    expect(normal.identity.content != proposal.identity.content, "the agreed content identity differs between difficulties");
    {   // Both peers derive the claim from the roster's own difficulty and agree.
        auto honest = peers_of(2);
        for (auto& peer : honest) peer->content.ai_configuration = {};
        const auto offer = make_offer(*honest[0], hard_roster);
        Group agreed(honest, offer);
        check_ready_group(agreed, offer, "Hard difficulty");
    }
    // A claim made at Normal under an offer that says Hard is refused by name, and the peer never builds.
    payload.roster.players[2].ai_configuration = normal_claim;
    proposal.setup = require(net::encode_galactic_setup(payload));
    Group group(cohort, proposal, {}, [](sim::MatchAgreement& reported, const net::SetupOffer& selected) { reported = selected.identity; });
    group.refused();
    expect(group.sessions[1].refusal().has_value() && group.sessions[1].refusal()->reason == net::SetupReason::identity
        && group.sessions[1].refusal()->domain == "gc-ai-controllers", "a controller claim at another difficulty is refused");
    expect(group.holders[1]->builds == 0, "the peer never builds from a claim at another difficulty");
}

void payload_codec() {
    auto cohort = peers_of(1);
    const auto proposal = make_offer(*cohort[0], two_sides());
    const auto payload = require(net::decode_galactic_setup(proposal.setup));
    expect(require(net::encode_galactic_setup(payload)) == proposal.setup, "payload is canonical");
    {
        auto named = payload; named.roster.players[0].display_name = "A player";
        const auto bytes = require(net::encode_galactic_setup(named));
        expect(require(net::decode_galactic_setup(bytes)).roster.players[0].display_name == "A player",
            "the agreed player name survives the setup codec");
        named.roster.players[0].display_name = std::string(300, 'x');
        const auto long_name = require(net::encode_galactic_setup(named));
        expect(require(net::decode_galactic_setup(long_name)).roster.players[0].display_name == named.roster.players[0].display_name,
            "data-authored display text is bounded by the payload, not the faction identifier limit");
    }
    {   // #6156: the host's battle-vote timeout rides the agreed roster and a peer that disagrees is a different offer.
        auto timed = payload; timed.roster.vote_timeout_seconds = 45;
        const auto bytes = require(net::encode_galactic_setup(timed));
        expect(bytes != proposal.setup && require(net::decode_galactic_setup(bytes)).roster.vote_timeout_seconds == 45,
            "the vote timeout round trips through the setup payload");
        timed.roster.vote_timeout_seconds = gc::mp_roster_max_vote_timeout_seconds + 1U;
        expect(!net::encode_galactic_setup(timed), "a timeout beyond the campaign's lifetime is refused");
    }
    {   // DC-7 #8374: the host's cheats flag rides the agreed roster; off by default.
        expect(!payload.roster.cheats_permitted, "a new campaign offer carries cheats off");
        auto cheats = payload; cheats.roster.cheats_permitted = true;
        const auto bytes = require(net::encode_galactic_setup(cheats));
        expect(bytes != proposal.setup && require(net::decode_galactic_setup(bytes)).roster.cheats_permitted,
            "the cheats flag round trips through the setup payload and changes the agreed bytes");
        expect(proposal.setup[4] == 13 && bytes[4] == 13, "the payload with names, the two room-rule flags and the autofire preference is version 13");
        const auto cheats_offset = 8U + 4U + payload.roster.campaign.size() + 4U + payload.roster.difficulty.size() + 1U + 24U + 1U + 4U;
        expect(bytes.at(cheats_offset) == 1U && proposal.setup.at(cheats_offset) == 0U, "the cheats byte sits after the vote timeout");
    }
    {   // AB-45: each player's autofire preference is part of the agreed setup.
        auto manual = payload; manual.roster.players.back().manual_abilities = true;
        const auto bytes = require(net::encode_galactic_setup(manual));
        const auto decoded = require(net::decode_galactic_setup(bytes));
        expect(bytes != proposal.setup && !decoded.roster.players.front().manual_abilities && decoded.roster.players.back().manual_abilities,
            "the autofire preference round trips per player and changes the agreed bytes");
    }
    {   // DEV-43: the room's retreat rule is one flag byte of the one version, after the pause-orders flag; a payload with any other byte is refused.
        auto retreat = payload; retreat.roster.pending_retreat = !payload.roster.pending_retreat;
        const auto bytes = require(net::encode_galactic_setup(retreat));
        expect(bytes.size() == proposal.setup.size() && bytes != proposal.setup && bytes[4] == 13, "the retreat flag changes one byte of the same version");
        expect(require(net::decode_galactic_setup(bytes)).roster.pending_retreat == retreat.roster.pending_retreat, "the retreat rule round trips");
        const auto retreat_offset = 8U + 4U + payload.roster.campaign.size() + 4U + payload.roster.difficulty.size() + 1U + 24U + 1U + 4U + 2U;
        auto bad = proposal.setup; bad.at(retreat_offset) = 2;
        expect(!net::decode_galactic_setup(bad), "a retreat flag byte of 2 is refused");
    }
    {   // #8956: the room's rule for orders while paused rides the agreed roster.
        auto paused = payload; paused.roster.pause_orders = true;
        const auto bytes = require(net::encode_galactic_setup(paused));
        expect(bytes != proposal.setup && require(net::decode_galactic_setup(bytes)).roster.pause_orders && !payload.roster.pause_orders,
            "the pause-orders flag round trips through the setup payload and changes the agreed bytes");
    }
    for (std::size_t size = 0; size < proposal.setup.size(); ++size)
        expect(!net::decode_galactic_setup(std::span(proposal.setup).first(size)), "every truncated payload is refused");
    auto trailing = proposal.setup; trailing.push_back(0);
    expect(!net::decode_galactic_setup(trailing), "trailing byte refused");
    auto wrong_magic = proposal.setup; wrong_magic[0] ^= 1;
    expect(!net::decode_galactic_setup(wrong_magic), "wrong magic refused");
    auto wrong_version = proposal.setup; wrong_version[4] = 12;
    expect(!net::decode_galactic_setup(wrong_version), "unknown payload version refused");
    for (std::size_t index = 8; index < proposal.setup.size(); ++index) {
        auto flipped = proposal.setup; flipped[index] ^= 0x80;
        const auto decoded = net::decode_galactic_setup(flipped);
        expect(!decoded || require(net::encode_galactic_setup(decoded.value())) == flipped, "any accepted mutation re-encodes to itself");
    }
    auto resume = payload; resume.start = net::GalacticStart::checkpoint; resume.initial_tick = 1'000'001;
    resume.checkpoint_digest.fill(1); resume.state_digest.fill(2); resume.frontier_digest.fill(3); resume.terms_digest.fill(4);
    expect(require(net::decode_galactic_setup(require(net::encode_galactic_setup(resume)))) == resume,
        "resume start, nonzero tick and four agreement digests round-trip in wire v2");
    {   // #7869: humans joining a loaded save ride the payload; a new campaign carries none.
        auto joined = resume; joined.extra_seats = {{2, 1}, {3, 1}};
        expect(require(net::decode_galactic_setup(require(net::encode_galactic_setup(joined)))) == joined, "extra seats round-trip");
        expect(require(net::encode_galactic_setup(joined)) != require(net::encode_galactic_setup(resume)), "extra seats change the payload bytes");
        auto fresh = payload; fresh.extra_seats = {{1, 1}};
        expect(!net::encode_galactic_setup(fresh), "a new campaign cannot carry extra seats");
        auto unordered = resume; unordered.extra_seats = {{3, 1}, {2, 1}};
        expect(!net::encode_galactic_setup(unordered), "extra seats ascend by peer");
        auto unlisted = resume; unlisted.extra_seats = {{2, 0}};
        expect(!net::encode_galactic_setup(unlisted), "an extra seat names a faction");
        auto many = resume; for (std::uint32_t peer = 0; peer <= gc::galactic_max_human_seats; ++peer) many.extra_seats.push_back({peer, 1});
        expect(!net::encode_galactic_setup(many), "more extra seats than human seats are refused");
    }
    auto incomplete_resume = resume; incomplete_resume.frontier_digest = {};
    expect(!net::encode_galactic_setup(incomplete_resume), "incomplete resume agreement is refused");
    auto mixed_start = resume; mixed_start.start = net::GalacticStart::new_campaign;
    expect(!net::encode_galactic_setup(mixed_start), "new campaign cannot carry resume agreement");
    auto bad_quota = payload; bad_quota.command_quota += 1;
    expect(!net::encode_galactic_setup(bad_quota), "quotas other than the session limits are refused");
    expect(require(net::decode_setup_offer(require(net::encode_setup_offer(proposal)))).setup == proposal.setup, "offer round trip keeps the payload");
    auto tactical_offer = offer(); tactical_offer.final_tick_count = net::max_session_ticks + 1;
    expect(!net::encode_setup_offer(tactical_offer), "tactical offers retain their one-million-tick limit");
    auto long_offer = proposal; long_offer.final_tick_count = gc::galactic_max_ticks;
    expect(require(net::decode_setup_offer(require(net::encode_setup_offer(long_offer)))).final_tick_count == gc::galactic_max_ticks,
        "GC setup agrees the full campaign tick limit");
    long_offer.final_tick_count += 1;
    expect(!net::encode_setup_offer(long_offer), "GC setup refuses ticks beyond the simulation limit");
    auto old_offer = require(net::encode_setup_offer(proposal)); old_offer[1] = 3;
    const auto old_digest = eawr::core::sha256(std::span(old_offer).first(old_offer.size() - 32));
    std::copy(old_digest.begin(), old_digest.end(), old_offer.end() - 32);
    const auto old_refusal = net::decode_setup_offer(old_offer);
    expect(!old_refusal && old_refusal.error().message.find("matching builds") != std::string::npos,
        "old GC setup revisions are refused with a clear matching-build message");
    auto wrong_tactical_revision = require(net::encode_setup_offer(offer())); wrong_tactical_revision[1] = 4;
    const auto tactical_digest = eawr::core::sha256(std::span(wrong_tactical_revision).first(wrong_tactical_revision.size() - 32));
    std::copy(tactical_digest.begin(), tactical_digest.end(), wrong_tactical_revision.end() - 32);
    expect(!net::decode_setup_offer(wrong_tactical_revision), "tactical revision 4 is refused");
    const auto encoded = require(net::encode_setup_offer(proposal));
    for (std::size_t size = 0; size < encoded.size(); size += 17)
        expect(!net::decode_setup_offer(std::span(encoded).first(size)), "every truncated offer is refused");

    // #5573: the guest names the part of the campaign payload that differs from its own derivation.
    const auto bytes_of = [](const net::GalacticSetupPayload& value) { return require(net::encode_galactic_setup(value)); };
    expect(net::galactic_setup_difference(proposal.setup, proposal.setup).empty(), "equal payloads name no part");
    auto changed_zero = payload; changed_zero.roster.tick_zero[0] ^= 1;
    expect(net::galactic_setup_difference(proposal.setup, bytes_of(changed_zero)) == net::setup_difference_start_state,
        "a differing tick-zero claim names the start state");
    auto changed_ai = changed_zero;
    const auto ai = std::find_if(changed_ai.roster.players.begin(), changed_ai.roster.players.end(),
        [](const auto& player) { return !player.ai_configuration.empty(); });
    expect(ai != changed_ai.roster.players.end(), "the fixture has an AI claim");
    ai->ai_configuration.push_back(42);
    expect(net::galactic_setup_difference(proposal.setup, bytes_of(changed_ai)) == net::setup_difference_ai_configuration,
        "a differing AI claim wins over the tick-zero claim it moves");
    auto changed_rules = changed_ai;
    auto& rules = changed_rules.roster.auto_resolve_selection;
    rules.difficulty_modifiers = false;
    expect(net::galactic_setup_difference(proposal.setup, bytes_of(changed_rules)) == net::setup_difference_auto_resolve_difficulty,
        "a differing auto-resolve difficulty setting is named first");
    rules.fingerprint = 7;
    expect(net::galactic_setup_difference(proposal.setup, bytes_of(changed_rules)) == net::setup_difference_auto_resolve_fingerprint,
        "a differing auto-resolve fingerprint is named");
    rules.version += 1;
    expect(net::galactic_setup_difference(proposal.setup, bytes_of(changed_rules)) == net::setup_difference_auto_resolve_version,
        "a differing auto-resolve version is named");
    auto changed_heroes = payload; changed_heroes.roster.custom = true; changed_heroes.roster.allow_heroes = !changed_heroes.roster.allow_heroes;
    expect(net::galactic_setup_difference(proposal.setup, bytes_of(changed_heroes)).empty(),
        "a room-choice difference names no derived part");
    expect(net::galactic_setup_difference(proposal.setup, std::span(proposal.setup).first(10)).empty(), "an undecodable payload names no part");
}

void local_load_notes() {
    auto cohort = peers_of(2);
    const auto proposal = make_offer(*cohort[0], two_sides());
    const auto payload = require(net::decode_galactic_setup(proposal.setup));
    for (std::size_t i = 0; i < cohort.size(); ++i) {
        cohort[i]->content.prepare_session = [i](const cp::CampaignSetupPlan& plan, std::string_view) {
            auto made = cp::GameSession::create(plan.galaxy());
            if (!made) return eawr::core::Result<cp::MpPreparedSession>::failure(made.error());
            eawr::core::LoadNote note; note.code = "LOCAL"; note.object = std::to_string(i);
            cp::MpPreparedSession prepared;
            prepared.session = std::make_shared<cp::GameSession>(std::move(made).value());
            prepared.load_notes.push_back(std::move(note));
            return eawr::core::Result<cp::MpPreparedSession>::success(std::move(prepared));
        };
        const auto agreement = require(cp::derive_mp_agreement(cohort[i]->content, payload.roster, default_terms()));
        expect(agreement.load_notes.size() == 1 && agreement.load_notes[0].object == std::to_string(i),
            "each agreement retains its own preparation notes");
        expect(agreement.content == proposal.identity.content, "local notes do not change identity");
    }
    expect(require(net::encode_galactic_setup(payload)) == proposal.setup, "local notes do not change wire bytes");
}

void roster_refusals() {
    auto cohort = peers_of(1);
    const auto base = make_offer(*cohort[0], two_sides());
    const auto accepted = [&](const std::function<void(net::GalacticSetupPayload&)>& mutate) {
        auto payload = require(net::decode_galactic_setup(base.setup));
        mutate(payload);
        return static_cast<bool>(net::encode_galactic_setup(payload));
    };
    expect(accepted([](auto&) {}), "the unchanged payload is accepted");
    // A third human side (#8071): the AI seat on faction 3 becomes a human seat of its own side, which needs its lead entry.
    const auto third_side = [](net::GalacticSetupPayload& p) {
        p.roster.seats[2] = mk_human(3, 3, 3, 2);
        p.roster.players[2].ai_configuration.clear();
    };
    expect(accepted([&](auto& p) { third_side(p); p.roster.teams.push_back({3, sim::SeatId{3}, false}); }),
        "a third human side with its lead entry is accepted");
    auto without_lead = require(net::decode_galactic_setup(base.setup));
    third_side(without_lead);
    const auto no_lead = gc::validate_mp_roster(without_lead.roster);
    expect(!no_lead && no_lead.error().message.find("every human side needs exactly one lead entry") != std::string::npos,
        "a third human side without a lead entry is refused for the missing lead");
    expect(!accepted([](auto& p) { p.roster.seats[1].human_side_id = 1; }), "one side may not hold two factions");
    expect(!accepted([](auto& p) { p.roster.seats[2].seat_id = p.roster.seats[0].seat_id; }), "duplicate seat IDs are refused");
    expect(!accepted([](auto& p) { std::swap(p.roster.seats[0], p.roster.seats[1]); }), "seat IDs must ascend");
    expect(!accepted([](auto& p) { p.roster.seats[0].player = 99; }), "a seat on an unlisted faction is refused");
    expect(!accepted([](auto& p) { p.roster.seats[0].human_side_id = 0; }), "a human seat needs a side");
    expect(!accepted([](auto& p) { p.roster.seats[2].human_side_id = 1; }), "an AI seat has no side");
    expect(!accepted([](auto& p) { p.roster.seats[0].kind = sim::SeatKind::ai; p.roster.seats[0].human_side_id = 0; }),
        "a roster needs two human seats");
    expect(!accepted([](auto& p) { p.roster.teams[0].lead = sim::SeatId{2}; }), "a lead outside its side is refused");
    expect(!accepted([](auto& p) { p.roster.teams.pop_back(); }), "every side needs a lead entry");
    expect(!accepted([](auto& p) { p.roster.players[0].ai_configuration = Bytes{1}; }), "a human faction carries no AI configuration");
    expect(!accepted([](auto& p) { p.roster.players[2].ai_configuration.clear(); }), "an AI faction needs its controller configuration");
    expect(!accepted([](auto& p) { p.roster.players[2].ai_configuration.assign(5000, 1); }), "an AI configuration is bounded");
    expect(!accepted([](auto& p) { p.roster.players[2].dropout = gc::FactionControl::human; }), "a dropout is AI or passive");
    expect(!accepted([](auto& p) { p.roster.players[2].faction = p.roster.players[1].faction; }), "faction names are distinct");
    expect(!accepted([](auto& p) { p.roster.players[2].faction_id = p.roster.players[1].faction_id; }), "faction IDs are distinct");
    expect(!accepted([](auto& p) { p.roster.campaign.clear(); }), "a campaign is named");
    expect(!accepted([](auto& p) { p.roster.credits = 5; }), "custom values need the custom flag");
    expect(accepted([](auto& p) { p.roster.custom = true; p.roster.credits = 5000; p.roster.starting_tech = 1; p.roster.maximum_tech = 4; }),
        "custom options travel in the roster");
    // Nine humans: eight seats is the ceiling.
    auto crowd = coop_eight();
    crowd.seats.insert(crowd.seats.begin() + 8, mk_human(9, 1, 1, 8));
    for (auto& player : crowd.players) if (player.player != 1) player.ai_configuration = Bytes{1};
    expect(!gc::validate_mp_roster(crowd), "nine human seats are refused");
}

void offer_refusals() {
    auto cohort = peers_of(1);
    const auto base = make_offer(*cohort[0], two_sides());
    expect(static_cast<bool>(net::encode_setup_offer(base)), "the unchanged campaign offer is accepted");
    auto proposal = base; proposal.seats[1].seat = sim::SeatId{101};
    expect(!net::encode_setup_offer(proposal), "a peer cannot take an AI seat");
    proposal = base; proposal.seats[1].player = 1;
    expect(!net::encode_setup_offer(proposal), "a peer's faction must be the seat's faction");
    proposal = base; proposal.seats[1].seat = proposal.seats[0].seat;
    expect(!net::encode_setup_offer(proposal), "two peers cannot share a seat");
    proposal = base; proposal.seats[1].seat = sim::SeatId{7};
    expect(!net::encode_setup_offer(proposal), "an unlisted seat is unauthorized");
    proposal = base; proposal.seats[1].peer = 5;
    expect(!net::encode_setup_offer(proposal), "peer indices are canonical");
    proposal = base; proposal.seats.pop_back();
    expect(!net::encode_setup_offer(proposal), "a roster with fewer than two peers is refused");
    {
        auto three = peers_of(1);
        auto roster = coop_eight();
        auto crowded = make_offer(*three[0], roster);
        crowded.seats.pop_back();
        expect(!net::encode_setup_offer(crowded), "every human seat needs its peer");
        crowded = make_offer(*three[0], roster);
        crowded.seats.push_back({8, sim::SeatId{101}, 2});
        expect(!net::encode_setup_offer(crowded), "a ninth peer is refused");
    }
    {   // #12287: a human who joined an earlier load has a seat in the save's own table only, above every seat of the campaign's start.
        auto loaded = base;
        auto payload = require(net::decode_galactic_setup(base.setup));
        payload.start = net::GalacticStart::checkpoint; payload.initial_tick = 1;
        payload.checkpoint_digest.fill(1); payload.state_digest.fill(2); payload.frontier_digest.fill(3); payload.terms_digest.fill(4);
        loaded.setup = require(net::encode_galactic_setup(payload));
        expect(static_cast<bool>(net::encode_setup_offer(loaded)), "the offer of a loaded save with the seats of the start is accepted");
        const auto last = payload.roster.seats.back().seat_id.value;
        const auto with = [&](const std::uint32_t seat, const sim::tactical::PlayerId player) {
            auto offer = loaded; offer.seats.push_back({2, sim::SeatId{seat}, player}); return offer;
        };
        for (const sim::tactical::PlayerId player : {1U, 3U}) {
            const auto joined = with(last + 1, player);
            const auto bytes = net::encode_setup_offer(joined);
            expect(static_cast<bool>(bytes), "a seat admitted after the start is accepted, on a shared faction and on a former AI faction");
            if (bytes) expect(require(net::decode_setup_offer(bytes.value())).seats == joined.seats, "the guest reads the same seats");
        }
        expect(!net::encode_setup_offer(with(last + 1, 99)), "an admitted seat on an unlisted faction is refused");
        expect(!net::encode_setup_offer(with(last - 1, 1)), "a seat no admission can have made is refused");
        expect(!net::encode_setup_offer(with(last + gc::galactic_max_human_seats + 1, 1)), "a seat beyond the human seats is refused");
        expect(!net::encode_setup_offer(with(0, 1)), "seat zero is refused");
        expect(!net::encode_setup_offer(with(last, 3)), "an AI seat of the start is refused in a loaded save");
        expect(!net::encode_setup_offer(with(2, 2)), "a seat of the start is taken once in a loaded save");
        auto twice = with(last + 1, 1); twice.seats.push_back({3, sim::SeatId{last + 1}, 1});
        expect(!net::encode_setup_offer(twice), "an admitted seat is taken once");
        auto moved = with(last + 1, 1); moved.seats[1].player = 1;
        expect(!net::encode_setup_offer(moved), "a seat of the start keeps its faction in a loaded save");
        auto fresh = base; fresh.seats[1].seat = sim::SeatId{last + 1};
        expect(!net::encode_setup_offer(fresh), "a new campaign has no admitted seats");
    }
    proposal = base; proposal.identity.content.domains.erase(std::remove_if(proposal.identity.content.domains.begin(),
        proposal.identity.content.domains.end(), [](const auto& row) { return row.name == "gc-tick-zero"; }), proposal.identity.content.domains.end());
    proposal.identity.content = sim::compute_match_identity(std::move(proposal.identity.content));
    expect(!net::encode_setup_offer(proposal), "the identity must carry the tick-zero domain");
    proposal = base; proposal.domain = "campaign-v1";
    expect(!net::encode_setup_offer(proposal), "an unknown domain is refused");
    proposal = base; proposal.domain = std::string(net::tactical_setup_domain);
    expect(!net::encode_setup_offer(proposal), "campaign bytes are not a skirmish setup");
    proposal = setup_test::offer(); proposal.domain = std::string(net::galactic_setup_domain);
    expect(!net::encode_setup_offer(proposal), "skirmish bytes are not a campaign setup");
}

void readiness() {
    {
        auto cohort = peers_of(2);
        const auto proposal = make_offer(*cohort[0], two_sides());
        Group group(cohort, proposal);
        expect(!group.sessions[0].cancel(), "cancel returns the typed refusal");
        group.refused();
        expect(group.sessions[1].refusal()->reason == net::SetupReason::cancelled, "cancellation reaches the peer");
    }
    {
        auto cohort = peers_of(2);
        const auto proposal = make_offer(*cohort[0], two_sides());
        net::SetupOptions options; options.timeout_ms = 10;
        Group group(cohort, proposal, options);
        for (unsigned i = 0; i < 12; ++i) {
            ++group.network.round;
            static_cast<void>(group.sessions[0].pump(group.network.round));
        }
        expect(group.sessions[0].refusal() && group.sessions[0].refusal()->reason == net::SetupReason::timeout,
            "a peer that never answers times the setup out");
    }
    {
        auto cohort = peers_of(2);
        const auto proposal = make_offer(*cohort[0], two_sides());
        Group group(cohort, proposal);
        group.ready();
        expect(!group.sessions[0].cancel(), "a ready setup can still be cancelled before the hand-off");
        group.refused();
        expect(!group.sessions[1].take_result(), "no result after cancel");
    }
}

// Full revision-3 offer captured once from the encoder shared with origin/main cad8df340.
// The fixed synthetic build label keeps this literal stable across builds; it includes the entire SKSU body.
void skirmish_layout_pinned() {
    auto selected = offer();
    selected.identity.build = "setup-wire-pin-v1";
    constexpr std::string_view expected_hex =
        "2803000000e502000000000000030000000000000040420f000000000014000000746163746963616c2d736b69726d697368"
        "2d76316904000045415752504c590004003103010000000100000018000000010000001e000000e502000000000000000000"
        "00000000000300000000000000030000000000000000000000000000008e4b73d0a9254545a8a85561682283164a356574a2"
        "66cf984fb9215cbeafbf7c020000000200fe001600646174612f6172742f6d6170732f746573742e74656440006161616161"
        "6161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161"
        "616161616161616161100000000000008813000000010000000000000005000000000000007b000000000000000300000000"
        "000000010000000000000000000002000000000800636f6e7175657374080073746172626173650100000003000000010000"
        "000100000002000000010000000700666c6565742d61020000000100000004000000010000000700666c6565742d62030000"
        "000000000001000000010000000800666c6565742d61690700bf01656177722d6d617463682d6964656e7469747901000000"
        "080000000700000061692d646174610100000032e83e92d45d71f69dcf9d214688f0375542108631b45d344e5df2eb91c115"
        "660a0000006d61702d64696765737401000000ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668"
        "eb080000006d61702d7061746801000000eccb79d65f536e6d36d0ae3dd22fc790c9f40127ecbc5c2da44fe471f95ceb9b0b"
        "0000006e756d657269632d61626901000000992a93455c71fedd36ac9bbc439952c041cf61445958472af479269b8d873513"
        "0500000072756c657301000000b317bcc0c540953efb46f561c58953f0ca5c1bbb3c3a2ea2ae892d429255f07e0700000073"
        "616e64626f7801000000b7ad567477c83756aab9a542b2be04f77dbae25115d85f22070d74d8cc4779dc0f00000073637269"
        "70742d6d616e6966657374010000008c5967fd8486f34493710cc39b240aad46536cf4ee421ffd0479e6542db03e36050000"
        "00756e697473010000008e4b73d0a9254545a8a85561682283164a356574a266cf984fb9215cbeafbf7cd5f02573ead8e360"
        "216423e48136efe3fc69286d99d5ade4927d428afa50b8cb0100000001000000000000000000000001000000000000000200"
        "0000020000000100000000000000010000000000000003000000030000000200000000000000010000000000000001000000"
        "0000000001000000000000000100000000000000000000ceffffffff00000000000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000100000000020000000000000001000000000000000200000000000000"
        "0000003200000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "0001000000000300000000000000010000000000000003000000000000000000003200000000000000640000000000000000"
        "0000000000000000000000000000000000000000000000000000000000000001000000000200000000000000070000000100"
        "0000010000000b000000020000001100000073657475702d776972652d70696e2d76319f010000656177722d6d617463682d"
        "6964656e7469747901000000080000000700000061692d646174610100000032e83e92d45d71f69dcf9d214688f037554210"
        "8631b45d344e5df2eb91c115660a0000006d61702d64696765737401000000ffe054fe7ae0cb6dc65c3af9b61d5209f43985"
        "1db43d0ba5997337df154668eb080000006d61702d7061746801000000eccb79d65f536e6d36d0ae3dd22fc790c9f40127ec"
        "bc5c2da44fe471f95ceb9b0b0000006e756d657269632d61626901000000992a93455c71fedd36ac9bbc439952c041cf6144"
        "5958472af479269b8d8735130500000072756c657301000000b317bcc0c540953efb46f561c58953f0ca5c1bbb3c3a2ea2ae"
        "892d429255f07e0700000073616e64626f7801000000b7ad567477c83756aab9a542b2be04f77dbae25115d85f22070d74d8"
        "cc4779dc0f0000007363726970742d6d616e6966657374010000008c5967fd8486f34493710cc39b240aad46536cf4ee421f"
        "fd0479e6542db03e3605000000756e697473010000008e4b73d0a9254545a8a85561682283164a356574a266cf984fb9215c"
        "beafbf7cd5f02573ead8e360216423e48136efe3fc69286d99d5ade4927d428afa50b8cb0030750000000000003075000000"
        "000000e09304000000000000000004000000003075000000000000a4865f45b2d759fefa3294b70c09d2e5095165b00125bc"
        "bc117e02e6766fb89c";
    expect(hex(require(net::encode_setup_offer(selected))) == expected_hex,
        "skirmish offer bytes, including the SKSU body, keep the revision 3 encoding");
    expect(net::tactical_setup_domain == "tactical-skirmish-v1" && net::setup_offer_kind == 40 && net::setup_accept_kind == 41
        && net::setup_refuse_kind == 42 && net::setup_start_kind == 43 && net::setup_preview_kind == 44,
        "skirmish domain id and message kinds are unchanged");
    expect(net::galactic_setup_domain != net::tactical_setup_domain, "the campaign domain is a new domain id");
}

// #6130: a 3.9 MB co-op save (60 chunks) must cross a reliable link in a handful of rounds, not one
// four-chunk window per three rounds (about 45 rounds). One round is one host frame here.
struct PacingFixture {
    std::shared_ptr<const Bytes> file;
    net::SaveManifest manifest;
};
PacingFixture pacing_fixture(std::size_t byte_count = 60 * net::save_chunk_bytes, bool eight_seats = false) {
    auto cohort = peers_of(eight_seats ? 8 : 2);
    const auto new_game = make_offer(*cohort[0], eight_seats ? coop_eight() : two_sides());
    PacingFixture fixture;
    fixture.file = std::make_shared<const Bytes>(byte_count, std::uint8_t{29});
    auto payload = require(net::decode_galactic_setup(new_game.setup));
    payload.start = net::GalacticStart::checkpoint; payload.initial_tick = 137;
    payload.state_digest = payload.roster.tick_zero; payload.checkpoint_digest = eawr::core::sha256(*fixture.file);
    payload.frontier_digest.fill(3); payload.terms_digest.fill(4);
    fixture.manifest.epoch = 1; fixture.manifest.byte_length = fixture.file->size(); fixture.manifest.peers = {0, 1};
    fixture.manifest.offer = new_game; fixture.manifest.offer.setup = require(net::encode_galactic_setup(payload));
    return fixture;
}

// The same 3.9 MB save over a real loopback TCP pair, as two lobby frames' worth of work per round: each round is one
// host pump plus whatever the sockets deliver in the next few milliseconds. The save must cross in about a dozen
// rounds and well under a second.
void checkpoint_transfer_over_tcp(const PacingFixture& fixture = pacing_fixture(), const Bytes* expected_checkpoint = nullptr) {
    const auto& file = fixture.file;
    const bool heavy = expected_checkpoint || file->size() > 64U * 1024U * 1024U;
    const auto restore = [&](const auto&, std::span<const std::uint8_t> bytes) {
        expect(std::equal(bytes.begin(), bytes.end(), file->begin(), file->end()),
            "the TCP receiver restores exactly the host's checkpoint bytes");
        if (expected_checkpoint) {
            expect(require(eawr::checkpoint::expand_save_file(bytes, "guest")) == *expected_checkpoint,
                "every decoded guest byte matches the host canonical checkpoint");
            const auto payload = require(net::decode_galactic_setup(fixture.manifest.offer.setup));
            const auto resume = require(eawr::checkpoint::inspect_game_resume(require(eawr::checkpoint::parse_checkpoint(bytes))));
            expect(resume.completed_tick == payload.initial_tick && resume.state_digest == payload.state_digest,
                "the received checkpoint restores the advertised tick and state identity");
        }
        return eawr::core::Result<void>::success();
    };
    net::TcpOptions options; options.build_identity = "checkpoint-pacing-test";
    auto host = require(net::TcpTransport::host("127.0.0.1", 0, options));
    options.seat = 1;
    auto guest = require(net::TcpTransport::connect("127.0.0.1", host->port(), options));
    const auto started = std::chrono::steady_clock::now();
    const auto elapsed_ms = [&] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count());
    };
    while (host->link(1) != net::LinkState::open || guest->link(0) != net::LinkState::open) {
        static_cast<void>(host->poll()); static_cast<void>(guest->poll());
        if (elapsed_ms() > 5000) { expect(false, "the loopback pair connects"); return; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    net::GalacticCheckpointTransfer send, receive;
    const auto transfer_started = std::chrono::steady_clock::now();
    require(send.select(*host, fixture.manifest, file, restore, 0));
    std::uint64_t rounds = 0;
    const auto drain = [&](std::uint64_t now) {
        // Deliver what the sockets carry: the lobby's frame boundary lets a round trip finish inside one frame on a LAN.
        // Quiet means no frame arrived and nothing is still queued for a socket, for a few consecutive polls.
        for (int quiet = 0, polls = 0; quiet < 3 && polls < 5000; ++polls) {
            bool any = false;
            while (auto frame = guest->poll()) { any = true; static_cast<void>(receive.receive(*guest, *frame, restore, now)); }
            while (auto frame = host->poll()) { any = true; static_cast<void>(send.receive(*host, *frame, restore, now)); }
            any = any || host->has_pending_output() || guest->has_pending_output();
            quiet = any ? 0 : quiet + 1;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const std::uint64_t round_limit = heavy ? 5000 : 200;
    for (std::uint64_t round = 1; round < round_limit && !send.view().agreed && !send.view().refusal; ++round) {
        rounds = round;
        const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - transfer_started).count());
        static_cast<void>(send.pump(*host, now));
        drain(now);
        static_cast<void>(receive.pump(*guest, now));
        drain(now);
    }
    const auto total_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - transfer_started).count());
    std::cout << "checkpoint tcp pacing: bytes=" << file->size() << " rounds=" << rounds << " ms=" << total_ms << '\n';
    expect(send.view().agreed && receive.view().restored && !send.view().refusal && !receive.view().refusal,
        "the host and guest agree after a real TCP checkpoint transfer");
    expect(receive.view().received == fixture.manifest.byte_length && receive.view().total == file->size(),
        "the advertised size equals the complete guest transfer");
    if (!heavy) {
        expect(rounds <= 12, "a 3.9 MB save crosses a real TCP pair in about a dozen pump rounds");
        expect(total_ms < 1000, "a 3.9 MB save crosses a loopback TCP pair well under a second");
    }
}

void checkpoint_transfer_disk(const std::string& directory, const std::string& name) {
    const auto slot = require(eawr::platform::read_save_slot(directory, name));
    auto fixture = pacing_fixture(0);
    const auto canonical = require(eawr::platform::read_saved_game_bytes(directory, name));
    fixture.file = std::make_shared<const Bytes>(require(eawr::platform::read_saved_game_file(directory, name)));
    const auto physical = std::filesystem::file_size(std::filesystem::path(directory) / (name + ".eawrsave"));
    expect(!slot.diagnostic && physical == fixture.file->size() && physical < canonical.size() && slot.bytes == canonical.size() && slot.bytes > 64U * 1024U * 1024U,
        "the host offers the stored compressed file for a heavy checkpoint");
    const auto resume = require(eawr::checkpoint::inspect_game_resume(require(eawr::checkpoint::parse_checkpoint(*fixture.file))));
    auto payload = require(net::decode_galactic_setup(fixture.manifest.offer.setup));
    payload.initial_tick = slot.completed_tick;
    payload.state_digest = resume.state_digest;
    payload.frontier_digest = resume.frontier_digest;
    payload.checkpoint_digest = eawr::core::sha256(*fixture.file);
    fixture.manifest.offer.setup = require(net::encode_galactic_setup(payload));
    fixture.manifest.byte_length = fixture.file->size();
    std::cout << "heavy disk checkpoint: physical=" << physical << " advertised=" << fixture.manifest.byte_length << " decoded=" << canonical.size()
        << " tick=" << slot.completed_tick << '\n';
    checkpoint_transfer_over_tcp(fixture, &canonical);
}

// What the start rate alone needs for a file: an online transfer that never speeds up takes at least this long, whatever the link.
std::uint64_t start_rate_wire_ms(std::uint64_t bytes) {
    return bytes * 1000 / net::save_receiver_rate_floor(1);
}
// The same file on a link that never holds it back: the transfer's own pacer on a virtual clock, one chunk after the other at the
// pacer's rate, each acknowledged 1 ms after it left.
std::uint64_t grown_wire_ms(std::uint64_t bytes) {
    net::TransferPacer pacer(net::save_receiver_rate_floor(1));
    double left_ms = 0;
    for (std::uint64_t end = 0; end < bytes;) {
        const auto length = std::min<std::uint64_t>(net::save_chunk_bytes, bytes - end);
        end += length;
        left_ms += static_cast<double>(length) * 1000.0 / static_cast<double>(pacer.rate());
        const auto now = static_cast<std::uint64_t>(left_ms);
        pacer.on_send(end, now);
        pacer.on_ack(end, now + 1);
    }
    return static_cast<std::uint64_t>(left_ms) + 1;
}

// #6130: TCP alone missed the native GNS rate cap. Exercise the real checkpoint protocol over GNS too.
// Retain the protocol's whole-blob SHA-256 check and measure the complete transfer to agreement.
// One loop serves both ends every millisecond, like the game's checkpoint workers. Slow frames: checkpoint_transfer_threaded.
void checkpoint_transfer_over_gns() {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto fixture = pacing_fixture(10 * 1024 * 1024);
    // #12879: a transfer starts at save_send_rate_total and grows. Only one that grew stays under what the start rate alone needs.
    // The size leaves room for that: at the pacer's full growth the same file takes less than a quarter of the limit.
    const auto limit_ms = start_rate_wire_ms(fixture.file->size());
    expect(grown_wire_ms(fixture.file->size()) * 4 < limit_ms, "the pacer's full growth takes under a quarter of the limit (a weaker growth or a smaller file does not)");
    const auto expected_hash = eawr::core::sha256(*fixture.file);
    unsigned restores{};
    const auto restore = [&](const auto&, std::span<const std::uint8_t> bytes) {
        expect(bytes.size() == fixture.file->size() && eawr::core::sha256(bytes) == expected_hash,
            "GNS restores the byte-identical 10 MiB checkpoint");
        ++restores;
        return eawr::core::Result<void>::success();
    };
    net::GnsOptions options; options.build_identity = "checkpoint-gns-pacing-test";
    options.timeout = 10s;
    auto host = require(net::GnsTransport::host("127.0.0.1", 0, options));
    options.seat = 1;
    auto guest = require(net::GnsTransport::connect("127.0.0.1", host->port(), options));
    const auto connect_deadline = Clock::now() + 10s;
    while (host->link(1) != net::LinkState::open || guest->link(0) != net::LinkState::open) {
        static_cast<void>(host->poll()); static_cast<void>(guest->poll());
        expect(Clock::now() < connect_deadline, "the GNS checkpoint pair connects");
        std::this_thread::sleep_for(1ms);
    }
    // Before a save exists, idle pumps must not manufacture application traffic.
    for (int i = 0; i < 20; ++i) {
        expect(!host->poll() && !guest->poll(), "higher GNS rates do not generate lobby or battle frames");
        std::this_thread::sleep_for(1ms);
    }
    net::GalacticCheckpointTransfer send, receive;
    const auto started = Clock::now();
    const auto now_ms = [&] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count());
    };
    require(send.select(*host, fixture.manifest, fixture.file, restore, now_ms()));
    std::uint64_t frames{}, progress_samples{}, previous_received{};
    while (!send.view().agreed) {
        ++frames;
        require(send.pump(*host, now_ms()));
        while (auto frame = guest->poll()) require(receive.receive(*guest, *frame, restore, now_ms()));
        require(receive.pump(*guest, now_ms()));
        while (auto frame = host->poll()) require(send.receive(*host, *frame, restore, now_ms()));
        const auto received = receive.view().received;
        expect(received >= previous_received, "GNS checkpoint progress never goes backwards");
        if (received > previous_received) ++progress_samples;
        previous_received = received;
        expect(now_ms() < 60'000, "the GNS checkpoint transfer has a bounded deadline");
        if (!send.view().agreed) std::this_thread::sleep_for(1ms);
    }
    const auto elapsed = now_ms();
    const auto sent = send.view(), received = receive.view();
    std::cout << "checkpoint gns pacing: bytes=" << fixture.file->size() << " frame_ms=1 frames=" << frames << " progress_samples=" << progress_samples
        << " host_wire_ms=" << sent.last_chunk_ms - sent.first_chunk_ms
        << " guest_wire_ms=" << received.last_chunk_ms - received.first_chunk_ms
        << " elapsed_ms=" << elapsed << " limit_ms=" << limit_ms << std::endl;
    expect(received.restored && !sent.refusal && !received.refusal && restores == 2,
        "GNS checkpoint reaches whole-file agreement at both endpoints");
    expect(progress_samples > 1 && received.received == fixture.file->size(), "GNS checkpoint publishes incremental progress");
    expect(elapsed < limit_ms, "a checkpoint crosses real GNS loopback faster than its start rate alone allows");
    // A subsequent small battle-sized frame must arrive once, in order, with no manufactured backlog.
    const Bytes battle_frame{17, 31, 47};
    require(host->send(1, battle_frame));
    std::optional<net::Received> tail;
    const auto tail_deadline = Clock::now() + 2s;
    while (!tail) {
        expect(!host->poll(), "the drained checkpoint leaves no guest application backlog");
        tail = guest->poll();
        expect(Clock::now() < tail_deadline, "ordinary traffic after the checkpoint is not starved");
        std::this_thread::sleep_for(1ms);
    }
    expect(tail->from == 0 && tail->frame == battle_frame, "ordinary battle-sized traffic follows the checkpoint unchanged");
    expect(!guest->poll(), "the rate change does not duplicate battle traffic");
}

// The foreground deliberately sleeps for 250 ms. No native poll or protocol pump runs there: a lobby starts
// GalacticCheckpointWorker on both sides, and while it runs the frame does not serve the transfer.
// must_grow (#12880): the slow frame may not hold back the rate growth either. The file and limit are those of
// checkpoint_transfer_over_gns, which has no slow frame.
void checkpoint_transfer_threaded(bool use_gns, bool must_grow = false) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    // TCP is not rate controlled. An online transfer starts at save_send_rate_total: its file is smaller and its wire budget is
    // 1.5 times what that rate alone needs, so the budget holds without any rate increase (must_grow and net_gns_wan_save_transfer*
    // guard that one).
    const auto fixture = pacing_fixture((use_gns && !must_grow ? 3 : 10) * 1024 * 1024);
    const std::uint64_t wire_budget_ms = must_grow ? start_rate_wire_ms(fixture.file->size())
        : use_gns ? fixture.file->size() * 1500 / net::save_send_rate_total : 2000;
    const auto expected_hash = eawr::core::sha256(*fixture.file);
    std::unique_ptr<net::MessageTransport> host, guest;
    if (use_gns) {
        net::GnsOptions options; options.build_identity = "checkpoint-thread-test";
        auto opened = require(net::GnsTransport::host("127.0.0.1", 0, options));
        guest = require(net::GnsTransport::connect("127.0.0.1", opened->port(), options)); host = std::move(opened);
    } else {
        net::TcpOptions options; options.build_identity = "checkpoint-thread-test";
        auto opened = require(net::TcpTransport::host("127.0.0.1", 0, options));
        guest = require(net::TcpTransport::connect("127.0.0.1", opened->port(), options)); host = std::move(opened);
    }
    const auto connected_by = Clock::now() + 10s;
    while (host->link(1) != net::LinkState::open || guest->link(0) != net::LinkState::open) {
        static_cast<void>(host->poll()); static_cast<void>(guest->poll());
        expect(Clock::now() < connected_by, "threaded checkpoint pair connects"); std::this_thread::sleep_for(1ms);
    }
    const Bytes ordinary{17, 31, 47}; require(host->send(1, ordinary));
    net::GalacticCheckpointWorker sender, receiver;
    sender.start(*host); receiver.start(*guest);
    const auto started = Clock::now();
    require(sender.select(*host, fixture.manifest, fixture.file,
        [](const auto&, auto) { return eawr::core::Result<void>::success(); }, 0));
    unsigned ui_frames{}, restores{};
    std::uint64_t previous{}, progress_samples{}, arrivals{}, seen{};
    while (!sender.view().agreed || !receiver.view().restored) {
        // The frame only watches: received data that shows up during it was moved by the workers alone.
        const auto frame_end = Clock::now() + 250ms;
        while (Clock::now() < frame_end) {
            std::this_thread::sleep_for(10ms);
            if (const auto now_received = receiver.view().received; now_received > seen) { ++arrivals; seen = now_received; }
        }
        ++ui_frames;
        const auto progress = receiver.view();
        expect(progress.received >= previous, "threaded byte counters are monotone");
        if (progress.received > previous) ++progress_samples;
        previous = progress.received;
        receiver.service_restore([&](const auto&, auto bytes) {
            expect(bytes->size() == fixture.file->size() && eawr::core::sha256(*bytes) == expected_hash,
                "threaded transfer publishes the byte-identical whole blob");
            ++restores; return eawr::core::Result<bool>::success(true);
        });
        expect(!sender.view().refusal && !receiver.view().refusal && !sender.failure() && !receiver.failure(),
            "threaded checkpoint has no refusal or worker failure");
        expect(Clock::now() - started < std::chrono::milliseconds(wire_budget_ms) + 3s, "threaded checkpoint completes within a bounded deadline");
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
    const auto sent = sender.view(), received = receiver.view();
    const auto wire = sent.last_chunk_ms - sent.first_chunk_ms;
    std::cout << "checkpoint threaded: transport=" << (use_gns ? "gns" : "tcp")
        << " bytes=" << fixture.file->size() << " frame_ms=250 ui_frames=" << ui_frames
        << " host_wire_ms=" << wire << " guest_wire_ms=" << received.last_chunk_ms - received.first_chunk_ms
        << " elapsed_ms=" << elapsed << " progress_samples=" << progress_samples
        << " arrivals=" << arrivals << " wire_budget_ms=" << wire_budget_ms << std::endl;
    // The wire budget excludes foreground restore publication and its next 250 ms ACK observation.
    // The outer deadline still bounds the complete UI-mediated handshake.
    expect(wire < wire_budget_ms && received.last_chunk_ms - received.first_chunk_ms < wire_budget_ms,
        "the wire transfer stays within its budget with 250 ms foreground frames");
    expect(static_cast<std::uint64_t>(elapsed) < wire_budget_ms + 2000,
        "foreground restore publication and ACK observation finish within two seconds of the wire budget");
    // Work done once per foreground frame shows at most one arrival per frame. The unpaced TCP transfer is too short to tell.
    if (use_gns) expect(arrivals > ui_frames, "the workers keep the data moving while the foreground frame runs");
    expect(restores == 1 && received.restored && received.received == fixture.file->size() && progress_samples > 0,
        "foreground observes progress and publishes one completed restore");
    sender.stop(); receiver.stop();
    const auto tail = receiver.poll_foreground();
    expect(tail && tail->from == 0 && tail->frame == ordinary && !receiver.poll_foreground(),
        "the I/O worker preserves unrelated application traffic exactly once");
}

void checkpoint_worker_restart(unsigned stopped_mutation) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto fixture = pacing_fixture(4 * net::save_chunk_bytes);
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    std::atomic<bool> poll_entered{}, release_poll{}, send_entered{}, release_send{};
    std::atomic<unsigned> native_polls{};
    class SelectionGate final : public net::MessageTransport {
    public:
        SelectionGate(net::MessageTransport& native, std::atomic<bool>& entered, std::atomic<bool>& released)
            : native_(native), entered_(entered), released_(released) {}
        eawr::core::Result<void> send(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override { return native_.send(peer, bytes); }
        std::optional<net::Received> poll() override { return native_.poll(); }
        net::LinkState link(net::PeerIndex peer) const override { return native_.link(peer); }
        net::PeerIndex self() const override {
            if (!entered_.exchange(true))
                while (!released_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return native_.self();
        }
        std::uint32_t peer_count() const override { return native_.peer_count(); }
    private:
        net::MessageTransport& native_; std::atomic<bool>& entered_; std::atomic<bool>& released_;
    } gated_host(host, send_entered, release_send);
    net::GalacticCheckpointWorker sender, receiver;
    struct ReleaseGates {
        std::atomic<bool>& poll; std::atomic<bool>& selection;
        ~ReleaseGates() { poll = true; selection = true; }
    } release{release_poll, release_send};
    network.before_poll = [&](net::PeerIndex peer) {
        ++native_polls;
        if (peer == 0 && !release_poll.load()) {
            poll_entered = true;
            while (!release_poll.load()) std::this_thread::sleep_for(1ms);
        }
        ++network.round;
    };
    const auto wait = [&](const auto& ready) {
        const auto deadline = Clock::now() + 3s;
        while (!ready()) {
            expect(Clock::now() < deadline, "restart reaches its controlled command boundary");
            std::this_thread::sleep_for(1ms);
        }
    };
    const auto restore = [](const auto&, auto) { return eawr::core::Result<void>::success(); };
    sender.start(gated_host);
    wait([&] { return poll_entered.load(); });
    auto newer = fixture.manifest; ++newer.epoch;
    require(sender.select(host, fixture.manifest, fixture.file, restore, 0));
    require(sender.select(host, newer, fixture.file, restore, 0));
    release_poll = true;
    wait([&] { return send_entered.load(); });
    // Stop while the first selection reads native identity, with the newer command queued.
    std::atomic<bool> stopping{};
    std::jthread stopper([&] { stopping = true; sender.stop(); });
    while (!stopping.load()) std::this_thread::yield();
    std::this_thread::sleep_for(20ms);
    release_send = true;
    stopper.join();
    const auto retained = sender.manifest();
    expect(retained != nullptr, "stop retains the applied manifest");
    const auto retained_epoch = retained->epoch;
    expect(sender.manifest() == sender.manifest(), "stopped manifest reads reuse an owned immutable snapshot");
    if (stopped_mutation == 1) {
        ++newer.epoch;
        const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch()).count());
        require(sender.select(host, newer, fixture.file, restore, now));
        expect(sender.view().epoch == newer.epoch && !sender.view().refusal,
            "a stopped direct selection supersedes the pending command");
    } else if (stopped_mutation == 2) {
        sender.cancel(host, "stopped_cancel");
        expect(sender.view().refusal.has_value(), "stopped cancellation is applied directly");
        const auto polls_before_restart = native_polls.load();
        sender.start(gated_host);
        wait([&] { return native_polls.load() > polls_before_restart; });
        sender.stop(); // final publication proves the restarted worker drained any retained commands
        expect(sender.view().epoch == retained_epoch && sender.view().refusal.has_value(),
            "a queued selection cannot resurrect a transfer cancelled while stopped");
        return;
    }
    sender.start(gated_host); receiver.start(guest);
    // Deduplication permits pending work on a normal restart and preserves a newer stopped selection.
    require(sender.select(host, newer, fixture.file, restore, 0));
    wait([&] {
        receiver.service_restore([](const auto&, auto) { return eawr::core::Result<bool>::success(true); });
        return sender.view().epoch == newer.epoch && sender.view().agreed && receiver.view().restored;
    });
    const auto current = sender.manifest();
    expect(current && current->epoch == newer.epoch && retained->epoch == retained_epoch,
        "owned manifest snapshots remain valid across replacement and repeated reads");
    sender.stop(); receiver.stop(); sender.reset();
    expect(!sender.manifest() && retained->epoch == retained_epoch,
        "reset releases the selected manifest without invalidating an owned snapshot");
}

void checkpoint_worker_received_restart(bool direct_receive) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto now = [] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch()).count());
    };
    const auto fixture = pacing_fixture(4 * net::save_chunk_bytes);
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    net::GalacticCheckpointTransfer sender;
    const auto restore = [](const auto&, auto) { return eawr::core::Result<void>::success(); };
    require(sender.select(host, fixture.manifest, fixture.file, restore, now()));
    require(sender.pump(host, now())); require(sender.pump(host, now()));
    ++network.round;
    std::vector<net::Received> frames;
    while (auto frame = guest.poll()) frames.push_back(std::move(*frame));
    expect(frames.size() == 5, "the queued stream contains its manifest and four chunks");
    std::atomic<bool> entered{}, released{};
    network.before_poll = [&](net::PeerIndex peer) {
        if (peer == 1 && !released.load()) {
            entered = true;
            while (!released.load()) std::this_thread::sleep_for(1ms);
        }
        ++network.round;
    };
    net::GalacticCheckpointWorker receiver;
    struct ReleasePoll {
        std::atomic<bool>& flag;
        ~ReleasePoll() { flag = true; }
    } release{released};
    const auto wait = [&](const auto& ready) {
        const auto deadline = Clock::now() + 3s;
        while (!ready()) {
            expect(Clock::now() < deadline, "queued receive restart completes without a lost frame");
            std::this_thread::sleep_for(1ms);
        }
    };
    unsigned restores{};
    const auto restored = [&](const auto&, auto bytes) {
        expect(*bytes == *fixture.file, "restarted queued frames restore the byte-identical blob");
        ++restores; return eawr::core::Result<bool>::success(true);
    };
    receiver.start(guest);
    wait([&] { return entered.load(); });
    const auto queued = frames.size() - (direct_receive ? 1U : 0U);
    for (std::size_t index = 0; index < queued; ++index)
        require(receiver.receive_async(guest, frames[index], restored, now()));
    std::atomic<bool> stopping{};
    std::jthread stopper([&] { stopping = true; receiver.stop(); });
    while (!stopping.load()) std::this_thread::yield();
    std::this_thread::sleep_for(20ms); released = true; stopper.join();
    expect(receiver.view().received == 0, "stop leaves the consumed wire frames queued for handover");
    if (direct_receive) require(receiver.receive_async(guest, frames.back(), restored, now()));
    else require(receiver.pump(guest, now()));
    receiver.start(guest);
    wait([&] {
        receiver.service_restore(restored);
        {
            const std::lock_guard lock(net::checkpoint_io_mutex());
            while (auto frame = host.poll()) require(sender.receive(host, *frame, restore, now()));
            require(sender.pump(host, now()));
        }
        return sender.view().agreed && receiver.view().restored;
    });
    receiver.stop();
    expect(restores == 1, "stopped pump or receive preserves ordered frames and exactly one restore");
}

// #9795: new_room() on the worker forgets the epoch high-water mark, stopped (the owner's thread) and running (the worker's own thread).
// The fixture's selection is epoch 1; a second room's first selection is epoch 1 again, which the first room's mark would refuse.
void checkpoint_worker_new_room(const bool running) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto now = [] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch()).count());
    };
    const auto fixture = pacing_fixture(2 * net::save_chunk_bytes);
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    const auto restore = [](const auto&, auto) { return eawr::core::Result<void>::success(); };
    const auto restored = [](const auto&, auto) { return eawr::core::Result<bool>::success(true); };
    const std::string label = running ? "running worker: " : "stopped worker: ";
    const auto wait = [&](const std::string& what, const auto& ready) {
        const auto deadline = Clock::now() + 3s;
        while (!ready()) {
            if (Clock::now() >= deadline) { expect(false, label + what); return; }
            std::this_thread::sleep_for(1ms);
        }
    };
    net::GalacticCheckpointWorker receiver;
    const auto deliver = [&](net::GalacticCheckpointTransfer& sender) {
        require(sender.select(host, fixture.manifest, fixture.file, restore, now()));
        require(sender.pump(host, now()));
        ++network.round;
        if (running) return;
        while (auto frame = guest.poll())
            if (net::GalacticCheckpointTransfer::handles(frame->frame)) static_cast<void>(receiver.receive_async(guest, *frame, restored, now()));
    };
    if (running) receiver.start(guest);
    net::GalacticCheckpointTransfer first;
    deliver(first);
    wait("the first room's save arrives", [&] {
        return receiver.manifest() && receiver.manifest()->epoch == 1 && receiver.view().received == fixture.file->size();
    });
    // A new room: the transfer and the epoch mark are gone, and the same epoch from the new room's host is accepted.
    receiver.new_room();
    wait("the new room starts empty", [&] { return !receiver.manifest() && receiver.view().epoch == 0; });
    net::GalacticCheckpointTransfer second;
    deliver(second);
    wait("the new room's first manifest (the same epoch) is accepted", [&] { return receiver.manifest() && receiver.manifest()->epoch == 1; });
    if (running) receiver.stop();
}

// Stress the actual queued command / publication / join paths. Fake transport callbacks run
// under the same native gate as real sockets, including injected departures and corruption.
void checkpoint_worker_stress() {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto fixture = pacing_fixture(4 * net::save_chunk_bytes);
    const auto restore = [](const auto&, auto) { return eawr::core::Result<void>::success(); };
    for (unsigned iteration = 0; iteration < 64; ++iteration) {
        eawr::testing::FakeNetwork network(2);
        bool corrupted{};
        std::atomic<bool> throw_guest{};
        std::atomic<bool> inside_ack{}, release_ack{};
        network.before_send = [&](net::PeerIndex from, net::PeerIndex, std::span<const std::uint8_t> bytes) {
            if (iteration % 6 != 0 || from != 1 || bytes.size() < 17 || bytes.front() != net::save_progress_kind) return;
            std::uint64_t acknowledged{};
            for (unsigned byte = 0; byte < 8; ++byte) acknowledged |= std::uint64_t{bytes[9 + byte]} << (8 * byte);
            if (acknowledged <= net::save_chunk_bytes) return;
            inside_ack = true;
            while (!release_ack.load()) std::this_thread::sleep_for(1ms);
        };
        network.before_poll = [&](net::PeerIndex peer) {
            if (peer == 1 && throw_guest.exchange(false)) throw std::runtime_error("injected native poll failure");
            ++network.round;
            if (iteration % 6 == 3 && peer == 1 && !corrupted) {
                for (auto& queued : network.inbox[peer]) {
                    if (queued.received.frame.size() > 32 && queued.received.frame.front() == net::save_chunk_kind) {
                        queued.received.frame[20] ^= 1; corrupted = true; break;
                    }
                }
            }
        };
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        std::atomic<bool> paused{true};
        class PausedGuest final : public net::MessageTransport {
        public:
            PausedGuest(net::MessageTransport& native, std::atomic<bool>& pause) : native_(native), pause_(pause) {}
            eawr::core::Result<void> send(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override { return native_.send(peer, bytes); }
            std::optional<net::Received> poll() override {
                if (pause_.load() && delivered_ >= 2) return {};
                auto frame = native_.poll(); if (frame) ++delivered_; return frame;
            }
            net::LinkState link(net::PeerIndex peer) const override { return native_.link(peer); }
            net::PeerIndex self() const override { return native_.self(); }
            std::uint32_t peer_count() const override { return native_.peer_count(); }
        private:
            net::MessageTransport& native_; std::atomic<bool>& pause_; unsigned delivered_{};
        } incoming(guest, paused);
        net::GalacticCheckpointWorker sender, receiver;
        struct ReleaseAck {
            std::atomic<bool>& released;
            ~ReleaseAck() { released = true; }
        } releasing_ack{release_ack};
        sender.start(host); receiver.start(incoming);
        require(sender.select(host, fixture.manifest, fixture.file, restore, 0));
        const auto deadline = Clock::now() + 2s;
        while (receiver.view().received == 0) {
            expect(Clock::now() < deadline, "stress starts with a partially received checkpoint");
            std::this_thread::sleep_for(1ms);
        }
        expect(receiver.view().received < fixture.file->size(), "cancel and leave occur with chunks still in flight");
        if (iteration % 6 == 0) {
            paused = false;
            while (!inside_ack.load()) {
                expect(Clock::now() < deadline, "receiver processes a second chunk before concurrent cancellation");
                std::this_thread::sleep_for(1ms);
            }
            // The receiver is still inside that chunk's ACK send when cancellation is queued.
            sender.cancel(host, "stress_cancel"); release_ack = true;
        }
        else if (iteration % 6 == 1) {
            const std::lock_guard lock(net::checkpoint_io_mutex()); network.open[1] = false;
        } else if (iteration % 6 == 2) {
            sender.cancel(host, "selection_cleared"); sender.reset();
            auto newer = fixture.manifest; ++newer.epoch;
            require(sender.select(host, newer, fixture.file, restore, 0));
        }
        if (iteration % 6 == 4) {
            const std::lock_guard lock(net::checkpoint_io_mutex()); network.open[0] = false;
        }
        if (iteration % 6 == 5) throw_guest = true;
        paused = false;
        const bool replacement = iteration % 6 == 2;
        const auto unsettled = [&] {
            if (replacement) return !(sender.view().epoch == fixture.manifest.epoch + 1 && sender.view().agreed && receiver.view().restored);
            if (iteration % 6 == 0) return !sender.view().refusal || !receiver.view().refusal;
            return !sender.view().refusal && !receiver.view().refusal && !sender.view().agreed && !sender.failure() && !receiver.failure();
        };
        while (unsettled()) {
            // A cancelled or departed guest cannot publish a successful foreground restore.
            if (iteration % 6 != 0 && iteration % 6 != 1)
                receiver.service_restore([](const auto&, auto) { return eawr::core::Result<bool>::success(true); });
            expect(Clock::now() < deadline, "cancel, departure, replacement and hash refusal terminate");
            std::this_thread::sleep_for(1ms);
        }
        if (replacement) {
            expect(receiver.view().epoch == fixture.manifest.epoch + 1 && receiver.view().restored,
                "replacement completes only the new epoch after cancellation");
            expect(receiver.take_cleared_epoch() == fixture.manifest.epoch,
                "the foreground retains the old clear even when a newer manifest arrived in the same wire drain");
            expect(receiver.view().epoch == fixture.manifest.epoch + 1 && receiver.view().restored,
                "consuming the old clear cannot reset the newer verified transfer");
        }
        if (iteration % 6 == 3) expect(corrupted && receiver.view().refusal && !receiver.view().restored,
            "the threaded receiver refuses a corrupted whole-file digest");
        if (iteration % 6 == 1) expect(sender.view().refusal.has_value(), "guest departure cancels on the sender thread");
        if (iteration % 6 == 0) expect(inside_ack.load() && sender.view().refusal.has_value(),
            "cancellation overlaps receiver chunk processing and refuses the sender");
        if (iteration % 6 == 4) expect(receiver.view().refusal.has_value(), "host departure cancels on the receiver thread");
        if (iteration % 6 == 5) {
            expect(receiver.failure().has_value(), "native worker exceptions are published to the foreground");
            while (receiver.running()) {
                expect(Clock::now() < deadline, "a failed worker stops reporting running");
                std::this_thread::sleep_for(1ms);
            }
            const auto failed_pump = receiver.pump(incoming, 0);
            expect(!failed_pump && failed_pump.error().code == receiver.failure()->code,
                "fatal worker failure cannot resume protocol pumping on the foreground thread");
        }
        else expect(!sender.failure() && !receiver.failure(), "normal cancellation does not produce a worker exception");
        const auto stopping = Clock::now(); sender.stop(); receiver.stop();
        // Scheduling a stopped worker can take longer on a loaded host; the join remains bounded.
        expect(Clock::now() - stopping < 2s, "join/leave stress has a bounded shutdown join");
        // Reattach and immediately stop: no captured native pointer may escape the join.
        sender.start(host); receiver.start(incoming); sender.stop(); receiver.stop();
    }
    std::cout << "checkpoint worker stress: 64 cancel/leave/reselect/corruption iterations passed\n";
}

// An acknowledgement alone, with no host pump, sends the next chunks: the sender refills the window in the frame the
// acknowledgement arrives in, not on the next pump (#6130).
void checkpoint_transfer_send_on_ack() {
    const auto fixture = pacing_fixture(3 * net::save_window_chunks * net::save_chunk_bytes);
    const auto& file = fixture.file;
    const auto restore = [&](const auto&, std::span<const std::uint8_t> bytes) {
        expect(bytes.size() == file->size(), "the receiver restores the whole file");
        return eawr::core::Result<void>::success();
    };
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    net::GalacticCheckpointTransfer send, receive;
    require(send.select(host, fixture.manifest, file, restore, 0));
    require(send.pump(host, 0)); require(send.pump(host, 0)); // the manifest and one window of chunks, no more
    network.round = 1;
    std::size_t delivered = 0;
    while (auto frame = guest.poll()) {
        delivered += frame->frame.front() == net::save_chunk_kind;
        require(receive.receive(guest, *frame, restore, 1)); // each chunk makes the guest acknowledge
    }
    expect(delivered == net::save_window_chunks, "the first pumps queue exactly one window");
    network.round = 2; // one fake millisecond per hop: the guest's acknowledgements are due now
    std::size_t acked = 0;
    while (auto frame = host.poll()) { // the acknowledgements reach the host; the host is NOT pumped again
        acked += frame->frame.front() == net::save_progress_kind;
        require(send.receive(host, *frame, restore, 2));
    }
    expect(acked == net::save_window_chunks, "the guest acknowledged every chunk");
    network.round = 3; // the chunks the acknowledgements sent at round 2 are due now
    std::size_t refilled = 0;
    while (auto frame = guest.poll()) refilled += frame->frame.front() == net::save_chunk_kind;
    expect(refilled == net::save_window_chunks, "the acknowledgements alone sent the next window, without a pump");
}

void checkpoint_transfer_large() {
    const auto fixture = pacing_fixture(64U * 1024U * 1024U + 1U);
    const auto restore = [&](const auto&, std::span<const std::uint8_t> bytes) {
        expect(bytes.size() == fixture.file->size() && std::equal(bytes.begin(), bytes.end(), fixture.file->begin()),
            "large checkpoint arrives byte-identical");
        return eawr::core::Result<void>::success();
    };
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    net::GalacticCheckpointTransfer send, receive;
    require(send.select(host, fixture.manifest, fixture.file, restore, 0));
    for (std::uint64_t round = 1; round < 5000 && !send.view().agreed; ++round) {
        network.round = round;
        require(send.pump(host, round));
        while (auto frame = guest.poll()) require(receive.receive(guest, *frame, restore, round));
        require(receive.pump(guest, round));
        while (auto frame = host.poll()) require(send.receive(host, *frame, restore, round));
    }
    expect(send.view().agreed && receive.view().restored, "checkpoint above 64 MiB transfers and restores");
    checkpoint_transfer_over_tcp(fixture);
}

void checkpoint_transfer_pacing() {
    const auto fixture = pacing_fixture();
    const auto& file = fixture.file;
    const auto& manifest = fixture.manifest;
    const auto restore = [&](const auto&, std::span<const std::uint8_t> bytes) {
        expect(bytes.size() == file->size(), "the receiver restores the whole file");
        return eawr::core::Result<void>::success();
    };
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    net::GalacticCheckpointTransfer send, receive;
    require(send.select(host, manifest, file, restore, 0));
    // Without acknowledgements the window is the bound: two pumps queue save_window_chunks chunks, no more.
    require(send.pump(host, 0)); require(send.pump(host, 0));
    const auto queued = std::count_if(network.inbox[1].begin(), network.inbox[1].end(), [](const auto& entry) {
        return entry.received.frame.front() == net::save_chunk_kind;
    });
    expect(queued == static_cast<std::ptrdiff_t>(net::save_window_chunks),
        "repeated pumps never queue more than the window of chunks without ACK progress");
    std::uint64_t rounds = 0;
    for (std::uint64_t round = 1; round < 200 && !send.view().agreed && !send.view().refusal; ++round) {
        network.round = round; rounds = round;
        static_cast<void>(send.pump(host, round));
        while (auto frame = guest.poll()) static_cast<void>(receive.receive(guest, *frame, restore, round));
        static_cast<void>(receive.pump(guest, round));
        while (auto frame = host.poll()) static_cast<void>(send.receive(host, *frame, restore, round));
    }
    expect(send.view().agreed && receive.view().restored && !send.view().refusal && !receive.view().refusal,
        "a 3.9 MB save transfers");
    expect(rounds <= 12, "a 3.9 MB save needs about a dozen frames at most (the four-chunk window needed about 45)");
    expect(net::save_window_chunks >= 16, "the window holds at least sixteen chunks");
    const auto host_view = send.view(), guest_view = receive.view();
    expect(host_view.chunks == 60 && guest_view.chunks == 60, "both seats report 60 chunks");
    // The guest may finish inside the receive that delivers the last chunk, before its next pump: zero pumps is then correct.
    expect(host_view.pumps > 0 && host_view.pumps <= rounds + 2 && guest_view.pumps <= rounds + 2, "pump counts are recorded (two extra pumps ran before the loop)");
    expect(host_view.timed_chunks && guest_view.timed_chunks, "chunk timing is recorded on both seats");
    expect(host_view.last_chunk_ms >= host_view.first_chunk_ms && guest_view.last_chunk_ms >= guest_view.first_chunk_ms,
        "last chunk is not before the first");
    expect(host_view.restored_ms >= host_view.last_chunk_ms && guest_view.restored_ms >= guest_view.last_chunk_ms
        && host_view.restored_ms > 0 && guest_view.restored_ms > 0, "restore completes after the last chunk on both seats");
    expect(host_view.last_chunk_ms - host_view.first_chunk_ms < 12, "the host's wire time is within the round budget");
}

// #6130 step 4: a lobby receiver restores on a private worker. The last chunk is acknowledged at once, the restore ACK waits
// for the worker, the worker is polled from pump, and the verified file stays retained for the lobby afterwards.
void checkpoint_transfer_async_restore() {
    const auto fixture = pacing_fixture();
    const auto& file = fixture.file;
    const auto sync_restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    net::GalacticCheckpointTransfer send, receive;
    require(send.select(host, fixture.manifest, file, sync_restore, 0));
    int polls = 0;
    bool worker_done = false, ack_before_done = false;
    std::shared_ptr<const Bytes> held;
    const auto worker = [&](const net::SaveManifest&, std::shared_ptr<const Bytes> bytes) {
        ++polls;
        expect(bytes && bytes->size() == file->size(), "the worker sees the whole file");
        if (held) expect(held == bytes, "every poll sees the one file allocation");
        held = bytes; worker_done = polls >= 6;
        return eawr::core::Result<bool>::success(worker_done);
    };
    for (std::uint64_t round = 1; round < 200 && !send.view().agreed && !send.view().refusal; ++round) {
        network.round = round;
        require(send.pump(host, round));
        while (auto frame = guest.poll()) require(receive.receive_async(guest, *frame, worker, round));
        require(receive.pump(guest, round));
        while (auto frame = host.poll()) {
            if (frame->frame.front() == net::save_restore_kind) ack_before_done = ack_before_done || !worker_done;
            require(send.receive(host, *frame, sync_restore, round));
        }
        if (!worker_done) expect(!receive.view().restored, "the guest is not restored while its worker runs");
    }
    expect(send.view().agreed && receive.view().restored && !send.view().refusal && !receive.view().refusal,
        "the host agrees once the guest's worker finished");
    expect(polls >= 6 && !ack_before_done, "the restore ACK waits for the private worker");
    expect(receive.restored_bytes() && receive.restored_bytes() == held && receive.restored_bytes()->size() == file->size(),
        "the lobby keeps the one verified file allocation after the worker");
    expect(receive.view().restored_ms >= receive.view().last_chunk_ms, "restore time is after the last chunk");
}

// A restore that outlasts the 30 s silence limit is not an idle peer (#6130): neither side refuses while it runs.
void checkpoint_transfer_long_restore() {
    const auto fixture = pacing_fixture();
    const auto& file = fixture.file;
    const auto sync_restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    net::GalacticCheckpointTransfer send, receive;
    require(send.select(host, fixture.manifest, file, sync_restore, 0));
    constexpr std::uint64_t second = 1000, restore_seconds = 90;
    std::uint64_t first_done_round = 0;
    const auto worker = [&](const net::SaveManifest&, std::shared_ptr<const Bytes>) {
        return eawr::core::Result<bool>::success(first_done_round != 0);
    };
    std::uint64_t last_chunk_round = 0;
    for (std::uint64_t round = 1; round < 400 && !send.view().agreed && !send.view().refusal && !receive.view().refusal; ++round) {
        network.round = round;
        const auto now = round * second;
        require(send.pump(host, now));
        while (auto frame = guest.poll()) {
            require(receive.receive_async(guest, *frame, worker, now));
            if (receive.view().received == receive.view().total && !last_chunk_round) last_chunk_round = round;
        }
        if (last_chunk_round && round >= last_chunk_round + restore_seconds) first_done_round = round; // the worker finishes late
        require(receive.pump(guest, now));
        while (auto frame = host.poll()) require(send.receive(host, *frame, sync_restore, now));
    }
    expect(last_chunk_round != 0, "the guest received the whole file");
    expect(!send.view().refusal && !receive.view().refusal, "a restore longer than the idle limit is not refused");
    expect(send.view().agreed && receive.view().restored, "the host agrees once the slow restore finished");
}

// #8912: the 10 minute whole-transfer budget bounds the wire, not the restore. A guest whose restore takes longer (a 86 MB Remake save on
// a slow PC with four players) is not refused; the restore is bounded by the link and one absolute cap, and the cap still ends a stuck one.
void checkpoint_transfer_restore_beyond_wire_budget() {
    const auto fixture = pacing_fixture();
    const auto& file = fixture.file;
    const auto sync_restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    constexpr std::uint64_t second = 1000;
    for (const std::uint64_t restore_seconds : {std::uint64_t{700}, std::uint64_t{4000}}) {
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer send, receive;
        require(send.select(host, fixture.manifest, file, sync_restore, 0));
        std::uint64_t done_round = 0, last_chunk_round = 0;
        const auto worker = [&](const net::SaveManifest&, std::shared_ptr<const Bytes>) {
            return eawr::core::Result<bool>::success(done_round != 0);
        };
        for (std::uint64_t round = 1; round < 5000 && !send.view().agreed && !send.view().refusal && !receive.view().refusal; ++round) {
            network.round = round;
            const auto now = round * second;
            // The cap case ends in the host's refusal, which pump returns as an error: observe it through view().refusal.
            const auto pumped = send.pump(host, now);
            if (restore_seconds < 3600) require(pumped);
            else if (!pumped) break;
            while (auto frame = guest.poll()) {
                require(receive.receive_async(guest, *frame, worker, now));
                if (receive.view().received == receive.view().total && !last_chunk_round) last_chunk_round = round;
            }
            if (last_chunk_round && round >= last_chunk_round + restore_seconds) done_round = round;
            // The guest's own cap fires first (it counts from its last chunk): its refusal is an error here too.
            const auto guest_pumped = receive.pump(guest, now);
            if (restore_seconds < 3600) require(guest_pumped);
            else if (!guest_pumped) break;
            while (auto frame = host.poll()) require(send.receive(host, *frame, sync_restore, now));
        }
        expect(last_chunk_round != 0, "the guest received the whole file");
        if (restore_seconds < 3600) {
            expect(!send.view().refusal && !receive.view().refusal, "a restore past the 10 minute wire budget is not refused");
            expect(send.view().agreed && receive.view().restored, "the host agrees once the long restore finished");
        } else {
            const auto reason = send.view().refusal ? send.view().refusal->message : receive.view().refusal ? receive.view().refusal->message : std::string{};
            expect(reason.find("restore_deadline") != std::string::npos, "a restore past the absolute cap is refused by the cap, not by another rule");
        }
    }
}

// #8912: the host sends the save at once and restores it itself while the guest restores; the room is agreed only when both are done.
// A restore longer than the old 600 s whole-transfer budget is not refused while the guest keeps reporting its step, and a guest that
// stops reporting is refused after the silence limit.
void checkpoint_transfer_simultaneous_restore() {
    const auto fixture = pacing_fixture();
    const auto& file = fixture.file;
    const auto sync_restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    constexpr std::uint64_t second = 1000;
    // Mode 0: both report; 1: the guest stops reporting; 2: the host's link closes while the guest restores.
    for (const unsigned mode : {0U, 1U, 2U}) {
        const bool guest_goes_silent = mode == 1, host_dies = mode == 2;
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer send, receive;
        std::uint32_t step = 0;
        receive.set_restore_progress([&] { return std::pair<std::uint32_t, std::uint32_t>{step, 5}; });
        require(send.select(host, fixture.manifest, file, {}, 0, true));
        expect(!send.view().restored && !send.view().agreed, "a host that still restores is not yet restored");
        std::uint64_t last_chunk_round = 0, guest_done_round = 0;
        constexpr std::uint64_t guest_restore_seconds = 700, host_restore_seconds = 800;
        bool host_reported = false, saw_step = false;
        const auto worker = [&](const net::SaveManifest&, std::shared_ptr<const Bytes>) {
            return eawr::core::Result<bool>::success(guest_done_round != 0);
        };
        for (std::uint64_t round = 1; round < 1200 && !send.view().agreed && !send.view().refusal && !receive.view().refusal; ++round) {
            network.round = round;
            const auto now = round * second;
            // A refusal is returned as an error by pump: the silent-guest case ends in one, read it from view().refusal.
            const auto host_pumped = send.pump(host, now);
            if (mode == 0) require(host_pumped);
            else if (!host_pumped) break;
            if (!host_reported && last_chunk_round && round >= last_chunk_round + host_restore_seconds) {
                send.host_restored(now); host_reported = true;
            }
            while (auto frame = guest.poll()) {
                require(receive.receive_async(guest, *frame, worker, now));
                if (receive.view().received == receive.view().total && !last_chunk_round) last_chunk_round = round;
            }
            if (last_chunk_round) step = static_cast<std::uint32_t>(std::min<std::uint64_t>(5, (round - last_chunk_round) / 150));
            if (last_chunk_round && round >= last_chunk_round + guest_restore_seconds) guest_done_round = round;
            const bool silent = guest_goes_silent && last_chunk_round && round >= last_chunk_round + 100;
            if (host_dies && last_chunk_round && round == last_chunk_round + 100) network.open[0] = false;
            if (!silent) {
                const auto guest_pumped = receive.pump(guest, now);
                if (host_dies && !guest_pumped) break;
                if (!host_dies) require(guest_pumped);
            }
            while (auto frame = host.poll()) require(send.receive(host, *frame, sync_restore, now));
            if (!send.view().restoring.empty()) saw_step = true;
            if (!host_reported) expect(!send.view().agreed, "the room is not agreed while the host still restores");
        }
        expect(last_chunk_round != 0, "the guest received the whole file while the host was restoring");
        if (host_dies) {
            expect(receive.view().refusal && receive.view().refusal->message.find("host_disconnected") != std::string::npos
                    && receive.view().refusal->message.find("restore_deadline") == std::string::npos,
                "a guest that restores while the host's link closes is refused at once, not at the cap");
            continue;
        }
        if (guest_goes_silent) {
            expect(send.view().refusal && send.view().refusal->message.find("restore_heartbeat_lost") != std::string::npos,
                "a restoring guest that stops reporting is refused after the silence limit");
            continue;
        }
        expect(saw_step, "the host sees the guest's restore step");
        expect(!send.view().refusal && !receive.view().refusal, "a restore past the old 600 s budget is not refused while it reports");
        expect(send.view().agreed && send.view().restored && receive.view().restored, "agreed once the host and the guest have restored");
    }
}

// #6178 follow-up: the transfer reports every stage to its trace, so a stalled room shows where it stopped.
void checkpoint_transfer_trace() {
    auto cohort = peers_of(2);
    const auto new_game = make_offer(*cohort[0], two_sides());
    const auto file = std::make_shared<const Bytes>(25 * net::save_chunk_bytes + 5, std::uint8_t{31});
    auto payload = require(net::decode_galactic_setup(new_game.setup));
    payload.start = net::GalacticStart::checkpoint; payload.initial_tick = 137;
    payload.state_digest = payload.roster.tick_zero; payload.checkpoint_digest = eawr::core::sha256(*file);
    payload.frontier_digest.fill(3); payload.terms_digest.fill(4);
    net::SaveManifest manifest; manifest.epoch = 1; manifest.byte_length = file->size(); manifest.peers = {0, 1};
    manifest.offer = new_game; manifest.offer.setup = require(net::encode_galactic_setup(payload));
    const auto restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    for (const bool corrupt : {false, true}) {
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer send, receive;
        std::vector<std::string> host_events, guest_events, details;
        send.set_trace([&](std::string_view event, const std::string& detail) { host_events.emplace_back(event); details.push_back(detail); });
        receive.set_trace([&](std::string_view event, const std::string& detail) { guest_events.emplace_back(event); details.push_back(detail); });
        require(send.select(host, manifest, file, restore, 0));
        bool changed = false;
        for (std::uint64_t round = 1; round < 200 && !send.view().agreed && !send.view().refusal; ++round) {
            network.round = round;
            static_cast<void>(send.pump(host, round));
            while (auto frame = guest.poll()) {
                if (corrupt && frame->frame.front() == net::save_chunk_kind && !changed && frame->frame.size() > 40) { frame->frame.back() ^= 1; changed = true; }
                static_cast<void>(receive.receive(guest, *frame, restore, round));
            }
            while (auto frame = host.poll()) static_cast<void>(send.receive(host, *frame, restore, round));
            static_cast<void>(receive.pump(guest, round));
        }
        const auto has = [](const std::vector<std::string>& events, std::string_view name) {
            return std::find(events.begin(), events.end(), name) != events.end();
        };
        const auto count = [](const std::vector<std::string>& events, std::string_view name) {
            return std::count(events.begin(), events.end(), name);
        };
        expect(has(host_events, "selected") && has(host_events, "manifest-sent") && has(host_events, "first-chunk"),
            "the host traces selection, the manifest and the first chunk");
        expect(has(guest_events, "manifest") && has(guest_events, "chunk"), "the guest traces the manifest and its chunks");
        // 26 chunks: the guest reports chunk 0, 10, 20 and the final one at most; never one line per chunk.
        expect(count(guest_events, "chunk") <= 4, "the guest traces every tenth chunk, not every chunk");
        if (!corrupt) {
            expect(has(guest_events, "restore-start") && has(guest_events, "restore-end"), "the guest traces its restore");
            expect(has(host_events, "chunk-ack") && has(host_events, "peer-restored") && has(host_events, "agreed"),
                "the host traces acknowledgements, the guest's restore and the agreement");
            expect(!has(host_events, "refused") && !has(guest_events, "refused"), "a clean transfer traces no refusal");
        } else {
            expect(has(guest_events, "refused") || has(host_events, "refused"), "a corrupted chunk is traced as a refusal");
            expect(!has(host_events, "agreed"), "a refused transfer is not agreed");
        }
        for (const auto& detail : details)
            expect(detail.find("now=") != std::string::npos && detail.find("epoch=") != std::string::npos,
                "every trace line carries the clock and the epoch");
    }
}

// Stage 1 of the slow-transfer fix: a WAN link seeds its send rate once and then stays at the provider's minimum, so
// the transfer asks every link for the floor exactly once, when its first chunk leaves, and logs what it found.
struct RateCall { net::PeerIndex peer; std::uint32_t min_bps, max_bps; };
class RateFloorTransport final : public net::MessageTransport {
public:
    explicit RateFloorTransport(eawr::testing::FakeTransport& native) : native_(native) {}
    eawr::core::Result<void> send(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override { return native_.send(peer, bytes); }
    std::optional<net::Received> poll() override { return native_.poll(); }
    net::LinkState link(net::PeerIndex peer) const override { return native_.link(peer); }
    net::PeerIndex self() const override { return native_.self(); }
    std::uint32_t peer_count() const override { return native_.peer_count(); }
    // Provider model measured on a live link: min == max pins the rate; a release (min < max) leaves the rate where it was.
    net::SendRateReport set_send_rate_limits(net::PeerIndex peer, std::uint32_t min_bps, std::uint32_t max_bps) override {
        calls.push_back({peer, min_bps, max_bps});
        const auto before = current.count(peer) ? current[peer] : net::save_send_rate_base;
        if (min_bps == max_bps) current[peer] = min_bps;
        return {before, current.count(peer) ? current[peer] : before, 80, true};
    }
    std::vector<RateCall> calls;
    std::map<net::PeerIndex, std::uint32_t> current;
private:
    eawr::testing::FakeTransport& native_;
};

// A transport that takes a whole window at once and sends it at the pinned rate, like the online one. One round is 1 ms.
class QueueingTransport final : public net::MessageTransport {
public:
    QueueingTransport(eawr::testing::FakeTransport& native, bool reports) : native_(native), reports_(reports) {}
    eawr::core::Result<void> send(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override {
        queue_.push_back({peer, Bytes(bytes.begin(), bytes.end())}); queued_ += static_cast<double>(bytes.size());
        return eawr::core::Result<void>::success();
    }
    void drain(double ms) {
        budget_ = queue_.empty() ? 0.0 : budget_ + ms * rate_ / 1000.0;
        while (!queue_.empty() && budget_ >= static_cast<double>(queue_.front().second.size())) {
            const auto size = static_cast<double>(queue_.front().second.size());
            require(native_.send(queue_.front().first, queue_.front().second));
            budget_ -= size; queued_ -= size; queue_.pop_front();
        }
    }
    std::optional<net::Received> poll() override { return native_.poll(); }
    net::LinkState link(net::PeerIndex peer) const override { return native_.link(peer); }
    net::PeerIndex self() const override { return native_.self(); }
    std::uint32_t peer_count() const override { return native_.peer_count(); }
    std::optional<net::LinkStats> link_stats(net::PeerIndex) const override {
        net::LinkStats stats; stats.sample_count = 1;
        if (reports_) stats.queued_bytes = static_cast<std::uint64_t>(std::max(queued_ - budget_, 0.0));
        return stats;
    }
    net::SendRateReport set_send_rate_limits(net::PeerIndex, std::uint32_t min_bps, std::uint32_t max_bps) override {
        const auto before = static_cast<std::uint32_t>(rate_);
        if (min_bps == max_bps) rate_ = min_bps;
        return {before, static_cast<std::uint32_t>(rate_), 80, true};
    }
private:
    eawr::testing::FakeTransport& native_;
    bool reports_{};
    std::deque<std::pair<net::PeerIndex, Bytes>> queue_;
    double queued_{}, budget_{}, rate_{static_cast<double>(net::save_send_rate_base)};
};

// #11186: how long a 4 MB save takes over an 80 ms path when the transport queues the window itself.
std::uint64_t queued_save_ms(bool reports) {
    const auto fixture = pacing_fixture(64 * net::save_chunk_bytes);
    const auto restore = [](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    eawr::testing::FakeNetwork network(2);
    network.emulate({"80ms", {40, 0, 0, 0, 0, 0}, {40, 0, 0, 0, 0, 0}});
    eawr::testing::FakeTransport native_host(network, 0), guest(network, 1);
    QueueingTransport host(native_host, reports);
    net::GalacticCheckpointTransfer send, receive;
    require(send.select(host, fixture.manifest, fixture.file, restore, 0));
    std::uint64_t now = 0;
    while (now < 20'000 && !send.view().agreed && !send.view().refusal) {
        now += 5; network.round = now;
        static_cast<void>(send.pump(host, now));
        host.drain(5.0);
        while (auto frame = guest.poll()) static_cast<void>(receive.receive(guest, *frame, restore, now));
        while (auto frame = native_host.poll()) static_cast<void>(send.receive(host, *frame, restore, now));
        static_cast<void>(receive.pump(guest, now));
    }
    expect(send.view().agreed && receive.view().restored, "the queued save arrives whole");
    return now;
}
void checkpoint_transfer_times_departures() {
    const auto timed = queued_save_ms(true), blind = queued_save_ms(false);
    std::cout << "4 MB save, 80 ms path, queueing transport: " << timed << " ms with the queue report, " << blind << " ms without\n";
    expect(timed <= 5000, "the save's rate rises when the transport reports its queue");
    expect(blind >= 7000, "control: without the report the save stays at its 512 KiB/s start");
}

// One uplink of a busy PC, with the online library's timing: its queue leaves in packets at the pinned rate and shares one FIFO uplink
// with the game's packets to another player (200 bytes every 33 ms). The other machine acknowledges every 50 ms whatever its game
// does; the ping leaves that delay out and is the mean of the two best of three samples 100 ms apart. step() is 1 ms.
struct Uplink {
    const char* name{};
    double mbit{};
    std::uint64_t one_way_ms{};
    std::uint64_t drop_at_ms{};        // the uplink changes to `drop_mbit` at this time (0: never)
    double drop_mbit{};
    bool fast_local{};
};
class SharedUplink final : public net::MessageTransport {
public:
    SharedUplink(eawr::testing::FakeTransport& native, const Uplink& uplink) : native_(native), uplink_(uplink) {
        const auto ping = static_cast<std::uint32_t>(2 * uplink.one_way_ms); samples_ = {ping, ping, ping};
    }
    eawr::core::Result<void> send(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override {
        held_.push_back({peer, Bytes(bytes.begin(), bytes.end())}); held_bytes_ += bytes.size();
        return eawr::core::Result<void>::success();
    }
    void step(std::uint64_t now) {
        const double line = (uplink_.drop_at_ms && now >= uplink_.drop_at_ms ? uplink_.drop_mbit : uplink_.mbit) * 125.0;
        if (now % 33 == 0) fifo_.push_back({200.0 + header, now, true, false, 0});
        pace_ = held_.empty() ? 0.0 : pace_ + rate_ / 1000.0;
        while (!held_.empty()) {
            const auto size = std::min<std::size_t>(1200, held_.front().second.size() - offset_);
            if (pace_ < static_cast<double>(size)) break;
            pace_ -= static_cast<double>(size); offset_ += size; held_bytes_ -= size; left_ += size;
            const bool last = offset_ == held_.front().second.size();
            fifo_.push_back({static_cast<double>(size) + header, now, false, last, left_});
            if (last) { crossing_.push_back(std::move(held_.front())); held_.pop_front(); offset_ = 0; }
        }
        line_ += line;
        while (!fifo_.empty() && line_ >= fifo_.front().size) {
            const auto packet = fifo_.front(); fifo_.pop_front(); line_ -= packet.size;
            if (packet.game) { worst_game_delay = std::max(worst_game_delay, now - packet.queued); continue; }
            arrived_ = packet.end; wait_ = now - packet.queued;
            if (packet.last) { require(native_.send(crossing_.front().first, crossing_.front().second)); crossing_.pop_front(); }
        }
        if (fifo_.empty()) line_ = 0.0;   // a line saves nothing up while it is idle
        if (now % 50 == 0 && arrived_ != reported_ && (now < silent_from || now >= silent_to)) {
            reported_ = arrived_;
            acks_.push_back({now + 2 * uplink_.one_way_ms, arrived_, static_cast<std::uint32_t>(2 * uplink_.one_way_ms + wait_)});
        }
        while (!acks_.empty() && acks_.front().due <= now) {
            const auto ack = acks_.front(); acks_.pop_front(); delivered_ = ack.end;
            if (ack.ping > 2000) continue;   // the library throws such a sample away
            if (now < next_sample_) { samples_[0] = std::min(samples_[0], ack.ping); continue; }
            samples_ = {ack.ping, samples_[0], samples_[1]}; next_sample_ = now + 100;
        }
    }
    std::optional<net::Received> poll() override { return native_.poll(); }
    net::LinkState link(net::PeerIndex peer) const override { return native_.link(peer); }
    net::PeerIndex self() const override { return native_.self(); }
    std::uint32_t peer_count() const override { return native_.peer_count(); }
    std::optional<net::LinkStats> link_stats(net::PeerIndex) const override {
        net::LinkStats stats; stats.sample_count = 1; stats.queued_bytes = held_bytes_;
        const auto ping = (samples_[0] + samples_[1] + samples_[2] - *std::max_element(samples_.begin(), samples_.end())) / 2;
        stats.network = net::LinkStats::Network{delivered_, left_ - delivered_, ping};
        stats.fast_local = uplink_.fast_local;
        return stats;
    }
    net::SendRateReport set_send_rate_limits(net::PeerIndex, std::uint32_t min_bps, std::uint32_t max_bps) override {
        const auto before = static_cast<std::uint32_t>(rate_);
        if (min_bps == max_bps) { rate_ = min_bps; lowest_rate = std::min(lowest_rate, min_bps); }
        lowest_bound = min_bps; highest_bound = max_bps;
        return {before, static_cast<std::uint32_t>(rate_), static_cast<std::int32_t>(2 * uplink_.one_way_ms), true};
    }
    std::uint64_t worst_game_delay{};
    std::uint32_t lowest_rate{std::numeric_limits<std::uint32_t>::max()}, lowest_bound{}, highest_bound{};
    std::uint64_t silent_from{}, silent_to{};   // the other machine acknowledges nothing in this time
private:
    static constexpr double header = 48.0;
    struct Packet { double size{}; std::uint64_t queued{}; bool game{}, last{}; std::uint64_t end{}; };
    struct Ack { std::uint64_t due{}, end{}; std::uint32_t ping{}; };
    eawr::testing::FakeTransport& native_;
    Uplink uplink_;
    std::deque<std::pair<net::PeerIndex, Bytes>> held_, crossing_;
    std::deque<Packet> fifo_;
    std::deque<Ack> acks_;
    std::array<std::uint32_t, 3> samples_{};
    std::uint64_t held_bytes_{}, left_{}, arrived_{}, reported_{}, delivered_{}, wait_{}, next_sample_{};
    std::size_t offset_{};
    double pace_{}, line_{}, rate_{static_cast<double>(net::save_send_rate_base)};
};

struct MatchRun { std::uint64_t ms{}, game_delay{}; std::uint32_t lowest_rate{}; };
// A checkpoint into a running match. Each side services the transfer only once per its own gap, and the source pauses for 4 s right
// after the first chunks left, as measured with a big mod (#11982).
MatchRun match_transfer(const Uplink& uplink, std::size_t byte_count, std::uint64_t source_gap, std::uint64_t returner_gap) {
    auto cohort = peers_of(2);
    const auto offer = make_offer(*cohort[0], two_sides());
    const auto file = std::make_shared<const Bytes>(byte_count, std::uint8_t{29});
    net::SaveManifest manifest; manifest.epoch = 1; manifest.byte_length = file->size(); manifest.peers = {0, 1}; manifest.offer = offer;
    net::RecoveryTransferIdentity identity;
    identity.source = offer.seats[0].seat; identity.target = offer.seats[1].seat;
    identity.proof[0] = eawr::core::sha256(*file); identity.proof[1].fill(7); identity.proof[2].fill(9);
    identity.proof[3] = eawr::core::sha256(require(net::encode_setup_offer(offer)));
    manifest.recovery = identity;
    const auto restore = [](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    const auto rebuilt = [](const auto&, std::shared_ptr<const Bytes>) { return eawr::core::Result<bool>::success(true); };
    eawr::testing::FakeNetwork network(2);
    network.emulate({uplink.name, {uplink.one_way_ms, 0, 0, 0, 0, 0}, {uplink.one_way_ms, 0, 0, 0, 0, 0}});
    eawr::testing::FakeTransport native_source(network, 0), returner(network, 1);
    SharedUplink source(native_source, uplink);
    net::GalacticCheckpointTransfer send(true), receive(true);
    require(send.select(source, manifest, file, restore, 0));
    std::uint64_t now = 0;
    while (now < 600'000 && !send.view().agreed && !send.view().refusal) {
        network.round = ++now;
        if (now % returner_gap == 0) {
            while (auto frame = returner.poll()) static_cast<void>(receive.receive_recovery(returner, *frame, rebuilt, now));
            static_cast<void>(receive.pump(returner, now));
        }
        if (now % source_gap == 0 && (now == source_gap || now > 4000)) {
            while (auto frame = native_source.poll()) static_cast<void>(send.receive(source, *frame, restore, now));
            static_cast<void>(send.pump(source, now));
        }
        source.step(now);
    }
    const bool whole = send.view().agreed && receive.view().restored;
    std::cout << "checkpoint into a match, " << uplink.name << ", serviced every " << source_gap << '/' << returner_gap << " ms: "
              << byte_count / 1'000'000 << " MB in " << now << " ms" << (whole ? "" : " (NOT WHOLE)") << ", worst game packet delay "
              << source.worst_game_delay << " ms, lowest rate " << source.lowest_rate << '\n';
    return {whole ? now : 600'000, source.worst_game_delay, source.lowest_rate};
}
// #11982: the pacer took the source's own gaps and pauses for a slow link, and 87 MB crawled over a free one for ten minutes.
void match_transfer_uses_a_free_link() {
    // Two local copies, or a nearby LAN peer in an online room. Includes the source's four-second pause.
    const auto local = match_transfer({"local ICE", 1000.0, 1, 0, 0, true}, 25U * 1024U * 1024U, 33, 33);
    expect(local.ms < 9000 && local.game_delay <= 40, "a local match transfers 25 MiB at speed after a paused host resumes");
    // Both ICE candidates can be host addresses even across a distant routed network.
    const auto distant = match_transfer({"distant host ICE", 5.0, 40, 0, 0, true}, 2'000'000, 33, 33);
    expect(distant.ms < 60'000 && distant.game_delay <= 40, "a distant host pair keeps the WAN protection");
    const Uplink free{"1 Gbit 2 ms", 1000.0, 1};
    struct Case { std::uint64_t source_gap, returner_gap, limit_ms; };
    std::vector<std::string> slow;
    for (const auto& c : {Case{33, 33, 45'000}, Case{150, 33, 70'000}, Case{190, 5, 75'000}, Case{300, 100, 100'000}})
        if (match_transfer(free, 86'938'640, c.source_gap, c.returner_gap).ms > c.limit_ms)
            slow.push_back(std::to_string(c.source_gap) + " ms");
    std::string note; for (const auto& gap : slow) note += " " + gap;
    expect(slow.empty(), "a source that services the transfer rarely still uses a free link; too slow at" + note);
    expect(match_transfer(free, 20'000'000, 33, 3000).lowest_rate >= net::match_send_rate_start,
        "slow replies of a busy returner never lower the rate of a free link");
}
// The other players' packets on the source's uplink: at most 40 ms extra from 5 Mbit up (agreed 12-24), and hardly more at 2 Mbit
// thanks to the low start. An uplink that drops under a transfer at full speed costs one hitch: there it stays under the 2.2 s and
// more that main's rules gave for the rest of the transfer.
void match_transfer_leaves_room_for_the_game() {
    std::string over, lowered;
    for (const auto& uplink : {Uplink{"5 Mbit 20 ms", 5.0, 10}, Uplink{"5 Mbit 80 ms", 5.0, 40}, Uplink{"10 Mbit 45 ms", 10.0, 22},
             Uplink{"20 Mbit 80 ms", 20.0, 40}, Uplink{"50 Mbit 40 ms", 50.0, 20}})
        for (const auto& [source_gap, returner_gap] : {std::pair<std::uint64_t, std::uint64_t>{33, 33}, {190, 5}})
        {
            // 87 MB: long enough to get up to the speed of the link.
            const auto run = match_transfer(uplink, uplink.mbit == 20.0 ? 86'938'640 : 12'000'000, source_gap, returner_gap);
            const auto label = std::string(" ") + uplink.name + "/" + std::to_string(source_gap) + " ms";
            if (run.game_delay > 40) over += label;
            if (uplink.mbit >= 10.0 && run.lowest_rate < net::match_send_rate_start) lowered += label;
        }
    expect(over.empty(), "game packets wait at most 40 ms behind a transfer into the match; over it:" + over);
    expect(lowered.empty(), "the source's own pause and gaps never lower the rate under its start on a faster uplink; lowered:" + lowered);
    for (const std::uint64_t source_gap : {std::uint64_t{33}, std::uint64_t{190}}) {
        expect(match_transfer({"2 Mbit 80 ms", 2.0, 40}, 6'000'000, source_gap, 33).game_delay <= 100, "a transfer into the match is hardly noticed on a 2 Mbit uplink");
        expect(match_transfer({"20 to 3 Mbit", 20.0, 40, 8000, 3.0}, 12'000'000, source_gap, 33).game_delay <= 400, "an uplink that drops early costs a short hitch");
        expect(match_transfer({"20 to 3 Mbit late", 20.0, 40, 25'000, 3.0}, 60'000'000, source_gap, 33).game_delay <= 2000, "an uplink that drops at full speed is not worse than before");
    }
}
// The link gets its own bounds back when the returner holds the file, and nothing may pin it again while the returner restores: here
// the other machine stays silent for 3 s in that time, with one small message on the way.
void match_transfer_never_pins_a_finished_link() {
    auto cohort = peers_of(2);
    const auto offer = make_offer(*cohort[0], two_sides());
    const auto file = std::make_shared<const Bytes>(2'000'000, std::uint8_t{29});
    net::SaveManifest manifest; manifest.epoch = 1; manifest.byte_length = file->size(); manifest.peers = {0, 1}; manifest.offer = offer;
    net::RecoveryTransferIdentity identity;
    identity.source = offer.seats[0].seat; identity.target = offer.seats[1].seat;
    identity.proof[0] = eawr::core::sha256(*file); identity.proof[1].fill(7); identity.proof[2].fill(9);
    identity.proof[3] = eawr::core::sha256(require(net::encode_setup_offer(offer)));
    manifest.recovery = identity;
    const auto restore = [](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    const Uplink uplink{"50 Mbit 40 ms", 50.0, 20};
    eawr::testing::FakeNetwork network(2);
    network.emulate({uplink.name, {uplink.one_way_ms, 0, 0, 0, 0, 0}, {uplink.one_way_ms, 0, 0, 0, 0, 0}});
    eawr::testing::FakeTransport native_source(network, 0), returner(network, 1);
    SharedUplink source(native_source, uplink);
    net::GalacticCheckpointTransfer send(true), receive(true);
    require(send.select(source, manifest, file, restore, 0));
    const auto released = [&] { return source.lowest_bound == net::save_send_rate_base && source.highest_bound == net::save_send_rate_release_max; };
    const Bytes small{17, 31, 47};
    std::uint64_t now = 0, whole_at = 0;
    bool pinned_again = false;
    while (now < 60'000 && !send.view().agreed && !send.view().refusal) {
        network.round = ++now;
        const auto rebuilt = [&](const auto&, std::shared_ptr<const Bytes>) { return eawr::core::Result<bool>::success(whole_at && now >= whole_at + 20'000); };
        if (now % 33 == 0) {
            while (auto frame = returner.poll()) if (net::GalacticCheckpointTransfer::handles(frame->frame))
                static_cast<void>(receive.receive_recovery(returner, *frame, rebuilt, now));
            static_cast<void>(receive.pump(returner, now));
            while (auto frame = native_source.poll()) static_cast<void>(send.receive(source, *frame, restore, now));
            static_cast<void>(send.pump(source, now));
        }
        if (!whole_at && send.view().timed_chunks && send.view().last_chunk_ms > send.view().first_chunk_ms && released()) {
            whole_at = now; source.silent_from = now + 5000; source.silent_to = now + 8000;
        }
        if (whole_at && now == whole_at + 5000) require(source.send(1, small));
        if (whole_at && !released()) pinned_again = true;
        source.step(now);
    }
    expect(whole_at != 0 && send.view().agreed && receive.view().restored, "the returner restores after the silence");
    expect(!pinned_again && released(), "the link stays released while the returner restores and after it");
    std::cout << "link released at " << whole_at << " ms, agreed at " << now << " ms\n";
}

// Hot join A2: a seat added after Start is in no offer. Both ends take it from the match's seat table; without that it is refused.
void match_transfer_to_an_added_seat() {
    auto cohort = peers_of(2);
    const auto offer = make_offer(*cohort[0], two_sides());
    const auto file = std::make_shared<const Bytes>(100'000, std::uint8_t{29});
    const auto restore = [](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    const auto rebuilt = [](const auto&, std::shared_ptr<const Bytes>) { return eawr::core::Result<bool>::success(true); };
    const eawr::sim::SeatId added{99};
    for (const bool source_knows : {false, true}) for (const bool target_knows : {false, true}) {
        net::SaveManifest manifest; manifest.epoch = 1; manifest.byte_length = file->size(); manifest.peers = {0, 1}; manifest.offer = offer;
        net::RecoveryTransferIdentity identity;
        identity.source = offer.seats[0].seat; identity.target = added;
        identity.proof[0] = eawr::core::sha256(*file); identity.proof[1].fill(7); identity.proof[2].fill(9);
        identity.proof[3] = eawr::core::sha256(require(net::encode_setup_offer(offer)));
        manifest.recovery = identity;
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport source(network, 0), target(network, 1);
        net::GalacticCheckpointTransfer send(true), receive(true);
        if (source_knows) send.allow_seats({offer.seats[0].seat, offer.seats[1].seat, added});
        if (target_knows) receive.allow_seats({offer.seats[0].seat, offer.seats[1].seat, added});
        const auto selected = send.select(source, manifest, file, restore, 0);
        expect(static_cast<bool>(selected) == source_knows, "the source serves an added seat only from its table");
        if (!selected) continue;
        bool refused = false;
        for (std::uint64_t now = 1; now < 5'000 && !refused && !send.view().agreed; ++now) {
            network.round = now;
            while (auto frame = target.poll()) if (!receive.receive_recovery(target, *frame, rebuilt, now)) refused = true;
            if (!refused) static_cast<void>(receive.pump(target, now));
            while (auto frame = source.poll()) static_cast<void>(send.receive(source, *frame, restore, now));
            static_cast<void>(send.pump(source, now));
        }
        expect(refused != target_knows && receive.view().restored == target_knows, "the receiver accepts an added seat only from its table");
    }
}
// #11139: the worker pins links through a transport that lives only as long as its thread. Stopping mid-transfer (leaving the
// lobby) must release them before stop() returns, and a later new room must not touch that transport again.
void checkpoint_worker_stop_releases_rate() {
    using namespace std::chrono_literals;
    const auto fixture = pacing_fixture(40 * net::save_chunk_bytes);
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport native_host(network, 0);
    RateFloorTransport host(native_host);
    net::GalacticCheckpointWorker worker;
    worker.start(host);
    require(worker.select(host, fixture.manifest, fixture.file,
        [](const auto&, auto) { return eawr::core::Result<void>::success(); }, 0));
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!worker.view().timed_chunks && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
    expect(worker.view().timed_chunks, "the worker sends the first chunk");
    worker.stop();
    expect(!host.calls.empty() && host.calls.front().min_bps == host.calls.front().max_bps,
        "the link rate is pinned through the worker's transport");
    expect(!host.calls.empty() && host.calls.back().min_bps == net::save_send_rate_base
            && host.calls.back().max_bps == net::save_send_rate_release_max,
        "stopping mid-transfer releases the link before stop returns");
    const auto calls = host.calls.size();
    worker.new_room();
    expect(host.calls.size() == calls, "a new room after stop does not reach the old worker's transport");
}

// Runs one transfer to `guests` receivers over a rate-controlled transport; `abandon` cancels it mid-way. A second
// transfer on the same transport must re-seed every link at its start, whatever rate the first one left behind.
void send_rate_floor_case(std::uint32_t guests, bool abandon) {
    // One guest is the two-seat offer; seven is the eight-seat offer (a manifest names exactly the offer's seats).
    auto fixture = pacing_fixture(40 * net::save_chunk_bytes, guests == 7);
    fixture.manifest.peers.clear();
    for (net::PeerIndex peer = 0; peer <= guests; ++peer) fixture.manifest.peers.push_back(peer);
    const auto restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    eawr::testing::FakeNetwork network(guests + 1);
    eawr::testing::FakeTransport native_host(network, 0);
    std::vector<std::unique_ptr<eawr::testing::FakeTransport>> guest;
    for (net::PeerIndex peer = 1; peer <= guests; ++peer) guest.push_back(std::make_unique<eawr::testing::FakeTransport>(network, peer));
    RateFloorTransport host(native_host);
    const auto share = net::save_receiver_rate_floor(guests);
    for (int transfer = 0; transfer < 2; ++transfer) {
        const bool cancel = abandon && transfer == 1;
        // A leftover from "an earlier transfer": every link starts the second transfer at the lowest rate.
        for (net::PeerIndex peer = 1; peer <= guests; ++peer) host.current[peer] = net::save_send_rate_base;
        host.calls.clear();
        std::vector<net::GalacticCheckpointTransfer> receive(guests + 1);
        net::GalacticCheckpointTransfer send;
        std::string first_chunk, agreed;
        send.set_trace([&](std::string_view event, const std::string& detail) {
            if (event == "first-chunk") first_chunk = detail; else if (event == "agreed") agreed = detail;
        });
        auto manifest = fixture.manifest; manifest.epoch = static_cast<std::uint64_t>(transfer + 1);
        require(send.select(host, manifest, fixture.file, restore, 0));
        for (std::uint64_t round = 1; round < 400 && !send.view().agreed && !send.view().refusal; ++round) {
            network.round = round;
            static_cast<void>(send.pump(host, round * 10));
            if (cancel && round == 2) { send.cancel(host, "test_abandon"); break; }
            for (net::PeerIndex peer = 1; peer <= guests; ++peer) {
                auto& transport = *guest[peer - 1];
                while (auto frame = transport.poll()) static_cast<void>(receive[peer].receive(transport, *frame, restore, round * 10));
            }
            while (auto frame = native_host.poll()) static_cast<void>(send.receive(host, *frame, restore, round * 10));
            for (net::PeerIndex peer = 1; peer <= guests; ++peer) static_cast<void>(receive[peer].pump(*guest[peer - 1], round * 10));
        }
        expect(cancel ? static_cast<bool>(send.view().refusal) : send.view().agreed, "the transfer ends as the case intends");
        std::map<net::PeerIndex, std::vector<RateCall>> per_peer;
        for (const auto& call : host.calls) per_peer[call.peer].push_back(call);
        expect(per_peer.size() == guests, "every receiving link is controlled");
        for (const auto& [peer, calls] : per_peer) {
            expect(peer != 0 && calls.size() >= 2, "a receiving link gets its start rate and its release");
            if (calls.size() < 2) continue;
            expect(calls.front().min_bps == share && calls.front().max_bps == share,
                "every transfer re-seeds each link at its stage-1 share, never at a leftover rate");
            expect(calls.back().min_bps == net::save_send_rate_base && calls.back().max_bps == net::save_send_rate_release_max,
                "the transport's own bounds go back when the transfer ends or is abandoned");
            for (std::size_t i = 1; i + 1 < calls.size(); ++i)
                expect(calls[i].min_bps == calls[i].max_bps && calls[i].min_bps >= net::save_send_rate_base
                    && calls[i].min_bps <= net::TransferPacerConfig{}.max_rate, "a pacer step pins min = max inside the base and the cap");
        }
        expect(first_chunk.find("floor=" + std::to_string(share)) != std::string::npos && first_chunk.find("rate_before=65536") != std::string::npos
            && first_chunk.find("rate_after=" + std::to_string(share)) != std::string::npos && first_chunk.find("controlled=yes") != std::string::npos,
            "the first-chunk line shows the re-seed from the leftover rate to the share");
        if (!cancel) expect(agreed.find("released_rates=1:") != std::string::npos, "the agreed line names the rate each link was left at");
        // Drop whatever the first transfer left in flight before the next one starts.
        network.round += 1000;
        while (native_host.poll()) {}
        for (auto& transport : guest) while (transport->poll()) {}
    }
}

// A reset in the middle of a transfer (nothing refused or cancelled it first) must not leave a link pinned to the
// transfer's rate: the transport's own bounds go back before the state is dropped.
void checkpoint_transfer_reset_releases_pins() {
    auto fixture = pacing_fixture(40 * net::save_chunk_bytes);
    const auto restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport native_host(network, 0);
    RateFloorTransport host(native_host);
    net::GalacticCheckpointTransfer send;
    require(send.select(host, fixture.manifest, fixture.file, restore, 0));
    static_cast<void>(send.pump(host, 10));   // first chunk leaves: the link is pinned to the share
    expect(!host.calls.empty() && host.calls.back().min_bps == host.calls.back().max_bps, "the link is pinned while the transfer runs");
    const auto before = host.calls.size();
    send.reset();
    expect(host.calls.size() == before + 1 && host.calls.back().peer == 1 && host.calls.back().min_bps == net::save_send_rate_base
        && host.calls.back().max_bps == net::save_send_rate_release_max, "reset puts the transport's own bounds back on a pinned link");
    send.reset();
    expect(host.calls.size() == before + 1, "a second reset does not touch the link again");
}

void checkpoint_transfer_send_rate_floor() {
    // 512 KiB/s is the TOTAL: split over the receivers, never under the base, and about 4.2 Mbit of host uplink.
    static_assert(net::save_send_rate_total == 512U * 1024U && net::save_send_rate_base == 64U * 1024U);
    static_assert(net::save_receiver_rate_floor(1) == 512U * 1024U);
    static_assert(net::save_receiver_rate_floor(3) == 512U * 1024U / 3U);
    static_assert(net::save_receiver_rate_floor(7) == 512U * 1024U / 7U);
    static_assert(net::save_receiver_rate_floor(8) == 64U * 1024U);
    static_assert(net::save_receiver_rate_floor(64) == 64U * 1024U);
    static_assert(net::save_send_rate_total * 8U < 4'400'000U);
    for (std::uint32_t guests = 1; guests <= 7; ++guests)
        expect(net::save_receiver_rate_floor(guests) * guests <= net::save_send_rate_total || net::save_receiver_rate_floor(guests) == net::save_send_rate_base,
            "the receivers' floors add up to at most the total");
    send_rate_floor_case(1, false); send_rate_floor_case(7, false); send_rate_floor_case(7, true);
    checkpoint_transfer_reset_releases_pins();
}

void checkpoint_transfer_contracts() {
    auto cohort = peers_of(2);
    const auto new_game = make_offer(*cohort[0], two_sides());
    const auto file = std::make_shared<const Bytes>(9 * net::save_chunk_bytes + 17, std::uint8_t{23});
    auto payload = require(net::decode_galactic_setup(new_game.setup));
    payload.start = net::GalacticStart::checkpoint; payload.initial_tick = 137;
    payload.state_digest = payload.roster.tick_zero; payload.checkpoint_digest = eawr::core::sha256(*file);
    payload.frontier_digest.fill(3); payload.terms_digest.fill(4);
    net::SaveManifest manifest; manifest.epoch = 1; manifest.byte_length = file->size(); manifest.peers = {0, 1};
    manifest.offer = new_game; manifest.offer.setup = require(net::encode_galactic_setup(payload));
    const auto restore = [&](const auto& selected, std::span<const std::uint8_t> bytes) {
        expect(selected.epoch > 0 && bytes.size() == file->size() && std::equal(bytes.begin(), bytes.end(), file->begin()),
            "receiver privately restores exactly the selected file");
        return eawr::core::Result<void>::success();
    };
    for (const std::string mode : {"lan", "wan", "corrupt", "truncate", "duplicate", "out_of_order", "cancel", "hash", "idle", "whole"}) {
        eawr::testing::FakeNetwork network(2);
        if (mode == "wan") network.emulate(eawr::testing::wan_profiles[2]);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer send, receive;
        require(send.select(host, manifest, file, restore, 0));
        bool changed = false;
        for (std::uint64_t round = 1; round < 4000 && !send.view().agreed && !send.view().refusal; ++round) {
            network.round = round;
            static_cast<void>(send.pump(host, round));
            while (auto frame = guest.poll()) {
                if (frame->frame.front() == net::save_chunk_kind && !changed && (mode == "corrupt" || mode == "truncate")) {
                    if (mode == "corrupt") frame->frame.back() ^= 1; else frame->frame.pop_back();
                    changed = true;
                }
                if (frame->frame.front() == net::save_chunk_kind && !changed && mode == "out_of_order") {
                    frame->frame[9] = 1; changed = true;
                }
                static_cast<void>(receive.receive(guest, *frame, restore, round));
                if (frame->frame.front() == net::save_chunk_kind && !changed && mode == "duplicate") {
                    static_cast<void>(receive.receive(guest, *frame, restore, round)); changed = true;
                }
            }
            if (mode == "cancel" && round == 2) receive.cancel(guest, "peer_cancelled");
            while (auto frame = host.poll()) {
                if (mode == "hash" && frame->frame.front() == net::save_restore_kind) frame->frame.back() ^= 1;
                if (mode != "idle" && mode != "whole") static_cast<void>(send.receive(host, *frame, restore, round));
            }
            static_cast<void>(receive.pump(guest, round));
            if (mode == "idle" && round == 2) static_cast<void>(send.pump(host, 30'000));
            if (mode == "whole" && round == 2) static_cast<void>(send.pump(host, 600'000));
        }
        if (mode == "lan" || mode == "wan") {
            expect(send.view().agreed && receive.view().restored, "transfer completes over LAN and delayed reliable streams");
            const auto retained = receive.restored_bytes();
            expect(retained && *retained == *file && receive.restored_bytes() == retained,
                "successful lobby restore retains one immutable verified buffer for recovery");
            expect(!send.view().refusal, "successful transfer has no refusal");
            // An old manifest cannot replace the prepared owner or newer selection.
            auto newer = manifest; newer.epoch = 2;
            require(send.select(host, newer, file, restore, network.round));
            require(send.pump(host, network.round));
            network.round += 1000;
            auto cancelled = guest.poll();
            expect(cancelled && cancelled->frame.front() == net::save_cancel_kind,
                "selection replacement cancels the previous epoch before its new manifest");
            if (cancelled) {
                const auto refused = receive.receive(guest, *cancelled, restore, network.round);
                expect(!receive.restored_bytes(), "selection cancellation releases the old recovery buffer");
                expect(!refused && refused.error().message.find("selection_changed") != std::string::npos,
                    "previous selection receives its named cancellation");
            }
            auto stale = guest.poll();
            expect(stale && stale->frame.front() == net::save_manifest_kind, "new manifest follows previous epoch cancellation");
            if (stale) {
                require(receive.receive(guest, *stale, restore, network.round));
                auto replay = *stale; replay.frame[1] = 1;
                const auto rejected = receive.receive(guest, replay, restore, network.round);
                expect(!rejected && receive.view().epoch == 2 && !receive.view().refusal, "stale selection epoch refuses without poisoning newer transfer");
                Bytes old_clear{net::save_cancel_kind, 1,0,0,0,0,0,0,0, 17,0,0,0};
                const std::string clear = "selection_cleared"; old_clear.insert(old_clear.end(), clear.begin(), clear.end());
                const auto old_refused = receive.receive(guest, {0, old_clear}, restore, network.round);
                expect(!old_refused && receive.view().epoch == 2 && !receive.view().refusal,
                    "stale New Campaign cannot clear a newer epoch");
                old_clear[1] = 2;
                const auto unauthenticated = send.receive(host, {1, old_clear}, restore, network.round);
                expect(!unauthenticated && !send.view().refusal && send.manifest(),
                    "a guest cannot issue host-only selection clear");
            }
        } else {
            expect(send.view().refusal.has_value(), "transfer failure yields a named refusal: " + mode);
            // #9795: an idle refusal names the silent guest and why; it is never a bare code.
            if (mode == "idle")
                expect(send.view().refusal && send.view().refusal->message == "checkpoint transfer: idle_progress_deadline: peer 1 sent no progress for 30 s",
                    "the idle refusal names the silent guest: " + (send.view().refusal ? send.view().refusal->message : std::string("none")));
            // Cancellation never kills the room transport; a fresh epoch can transfer again.
            auto next = manifest; next.epoch = 3;
            require(send.select(host, next, file, restore, network.round));
            expect(!send.view().refusal && host.link(1) == net::LinkState::open, "room remains usable after transfer refusal");
        }
    }
    {
        // Display text is bounded and sanitized independently of the agreed offer.
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer transfer, receiver;
        auto display = manifest;
        display.description = std::string(200, 'x') + "\nignored";
        display.date = "  Today\n\x01  ";
        require(transfer.select(host, display, file, restore, 0));
        expect(transfer.manifest()->description == std::string(net::save_description_limit, 'x')
            && transfer.manifest()->date == "Today", "host sanitizes and bounds display metadata");
        expect(require(net::encode_setup_offer(transfer.manifest()->offer)) == require(net::encode_setup_offer(manifest.offer)),
            "display metadata does not change the agreed offer or state identity");
        require(transfer.pump(host, 0)); network.round = 1;
        auto incoming = guest.poll();
        expect(incoming && incoming->frame.front() == net::save_manifest_kind, "display manifest arrives first");
        if (incoming) {
            auto legacy = *incoming;
            const auto extension_size = 1U + 4U + net::save_description_limit + 4U + 5U;
            legacy.frame.resize(legacy.frame.size() - extension_size);
            net::GalacticCheckpointTransfer old_receiver;
            require(old_receiver.receive(guest, legacy, restore, 1));
            expect(old_receiver.manifest() && old_receiver.manifest()->description.empty() && old_receiver.manifest()->date.empty(),
                "old host manifest leaves display metadata unavailable");
            require(receiver.receive(guest, *incoming, restore, 1));
            expect(receiver.manifest() && receiver.manifest()->description == std::string(net::save_description_limit, 'x')
                && receiver.manifest()->date == "Today", "joiner receives sanitized host display values");
            auto malformed = *incoming;
            malformed.frame[malformed.frame.size() - extension_size + 1] = 255;
            net::GalacticCheckpointTransfer rejected;
            expect(!rejected.receive(guest, malformed, restore, 1) && !rejected.manifest(),
                "oversized untrusted text is refused before staging");
            auto untrusted = *incoming;
            untrusted.frame.back() = '\n';
            net::GalacticCheckpointTransfer sanitized;
            require(sanitized.receive(guest, untrusted, restore, 1));
            expect(sanitized.manifest()->date == "Toda", "receiver strips untrusted control characters");
            receiver.cancel(guest, "peer_cancelled");
            expect(receiver.view().refusal && !receiver.view().agreed, "cancellation still refuses the selection");
        }
    }
    {
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer transfer, receiver;
        require(transfer.select(host, manifest, file, restore, 0));
        require(transfer.pump(host, 0)); require(transfer.pump(host, 0));
        const auto chunks = std::count_if(network.inbox[1].begin(), network.inbox[1].end(), [](const auto& entry) {
            return entry.received.frame.front() == net::save_chunk_kind;
        });
        // The fixture save is nine chunks and a bit: it fits the window, so repeated pumps send each chunk once.
        expect(chunks == 10 && chunks <= static_cast<std::ptrdiff_t>(net::save_window_chunks),
            "repeated pumps send each chunk of a save that fits the window exactly once");
        network.round = 1; auto incoming = guest.poll();
        expect(incoming && incoming->frame.front() == net::save_manifest_kind, "manifest precedes its bounded chunk window");
        if (incoming) {
            const auto declared = static_cast<std::uint64_t>(net::save_transfer_limit) + 1;
            for (unsigned byte = 0; byte < 8; ++byte) incoming->frame[9 + byte] = static_cast<std::uint8_t>(declared >> (byte * 8U));
            const auto rejected = receiver.receive(guest, *incoming, restore, 1);
            expect(!rejected && !receiver.manifest() && receiver.view().total == 0,
                "oversized incoming manifest refuses before staging allocation independently of host buffer length");
        }
    }
    {
        eawr::testing::FakeNetwork network(2); eawr::testing::FakeTransport host(network, 0);
        net::GalacticCheckpointTransfer transfer;
        auto oversize = manifest; oversize.byte_length = net::save_transfer_limit + 1;
        expect(!transfer.select(host, oversize, file, restore, 0), "oversize transfer refuses before allocating staging memory");
        auto duplicate = manifest; duplicate.peers = {0, 0};
        expect(!transfer.select(host, duplicate, file, restore, 0), "duplicate peer binding refuses");
    }
}

// #9659: a refusal's cause crosses the wire whole, in both directions, and every peer holds the same text. The host's refusal (a
// bound seat that cannot open the scene) reaches each guest, and a guest's reaches the host and, through it, every other guest. The
// text is the shape a saved-seat refusal has (seat, faction, every binding / seat / observer row), well over the old 256-byte cap at
// six seats; a text over the limit is cut at the limit (bounded), never turned into "malformed_cancellation".
std::string seat_refusal_text(const unsigned humans) {
    std::string text = "EAWR-NET-RESUME: checkpoint: seat_view_unavailable: seat " + std::to_string(humans) + " (player 1, faction REBEL_ALLIANCE_LONG_NAME): "
        "the seat is not active (its player left the saved game and nobody took the seat back). Bindings checked:";
    for (unsigned player = 1; player <= humans + 2; ++player)
        text += " [player " + std::to_string(player) + " active=1 faction=FACTION_NUMBER_" + std::to_string(player) + "]";
    text += ". Seats:";
    for (unsigned seat = 1; seat <= humans; ++seat) text += " [seat " + std::to_string(seat) + " player 1 human active=" + (seat == humans ? "0" : "1") + "]";
    text += ". Human observers: 1 2 3";
    return text;
}
// #9795: selection epochs belong to one room. A guest that finished a transfer in room A (epoch 5) judges room B's first selection
// (epoch 2, the host counts from the start again) by room B's own epochs; inside one room an older epoch is still refused.
void checkpoint_transfer_new_room_epochs() {
    auto cohort = peers_of(2);
    const auto new_game = make_offer(*cohort[0], two_sides());
    const auto file = std::make_shared<const Bytes>(3 * net::save_chunk_bytes + 5, std::uint8_t{41});
    auto payload = require(net::decode_galactic_setup(new_game.setup));
    payload.start = net::GalacticStart::checkpoint; payload.initial_tick = 137;
    payload.state_digest = payload.roster.tick_zero; payload.checkpoint_digest = eawr::core::sha256(*file);
    payload.frontier_digest.fill(3); payload.terms_digest.fill(4);
    net::SaveManifest manifest; manifest.byte_length = file->size(); manifest.peers = {0, 1};
    manifest.offer = new_game; manifest.offer.setup = require(net::encode_galactic_setup(payload));
    const auto restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    std::uint64_t round = 0;
    const auto run = [&](net::GalacticCheckpointTransfer& send, net::GalacticCheckpointTransfer& receive) {
        for (const auto stop = round + 400; round < stop && !send.view().agreed && !send.view().refusal; ) {
            ++round; network.round = round;
            static_cast<void>(send.pump(host, round));
            while (auto frame = guest.poll()) static_cast<void>(receive.receive(guest, *frame, restore, round));
            static_cast<void>(receive.pump(guest, round));
            while (auto frame = host.poll()) static_cast<void>(send.receive(host, *frame, restore, round));
        }
    };
    std::vector<std::string> guest_log;
    net::GalacticCheckpointTransfer receive;
    receive.set_trace([&](std::string_view event, const std::string& detail) { guest_log.push_back(std::string(event) + " " + detail); });

    // Room A: epoch 5 reaches agreement.
    net::GalacticCheckpointTransfer room_a;
    manifest.epoch = 5;
    require(room_a.select(host, manifest, file, restore, 0));
    run(room_a, receive);
    expect(room_a.view().agreed && receive.view().restored && receive.view().epoch == 5, "room A: the epoch 5 transfer is agreed");

    // Room B, still judged by room A's epochs (the old behaviour): the first manifest, epoch 2, is dropped, and the drop is logged.
    net::GalacticCheckpointTransfer room_b;
    manifest.epoch = 2;
    require(room_b.select(host, manifest, file, restore, round));
    guest_log.clear();
    const auto steps = round + 60;
    while (round < steps) {
        ++round; network.round = round;
        static_cast<void>(room_b.pump(host, round));
        while (auto frame = guest.poll()) {
            const auto dropped = receive.receive(guest, *frame, restore, round);
            if (frame->frame.front() == net::save_manifest_kind)
                expect(!dropped && dropped.error().message.find("stale_selection_epoch") != std::string::npos,
                    "inside one room an older epoch is still refused as stale");
        }
        while (auto frame = host.poll()) static_cast<void>(room_b.receive(host, *frame, restore, round));
    }
    expect(!room_b.view().agreed && receive.view().epoch == 5, "the stale manifest of the same room installs nothing");
    const auto drop = std::find_if(guest_log.begin(), guest_log.end(), [](const auto& line) { return line.rfind("manifest-dropped", 0) == 0; });
    expect(drop != guest_log.end() && drop->find("reason=stale_selection_epoch") != std::string::npos
            && drop->find("epoch=2") != std::string::npos && drop->find("high_epoch=5") != std::string::npos,
        "the guest logs the dropped manifest with its epoch, high_epoch and reason");

    // The guest enters room B: its epochs start again, the same selection arrives and the transfer completes.
    for (auto& inbox : network.inbox) inbox.clear();   // nothing of the room that was left is still on the wire
    receive.new_room();
    expect(!receive.manifest() && !receive.view().refusal && receive.view().epoch == 0, "a new room starts without the earlier room's transfer");
    net::GalacticCheckpointTransfer room_b2;
    manifest.epoch = 2;
    require(room_b2.select(host, manifest, file, restore, round));
    run(room_b2, receive);
    expect(room_b2.view().agreed && receive.view().restored && receive.view().epoch == 2 && !room_b2.view().refusal,
        "room B: the same guest, without a restart, receives every chunk and restores");
    // Inside room B the protection is back: epoch 1 after epoch 2 is stale.
    manifest.epoch = 1;
    net::GalacticCheckpointTransfer older;
    require(older.select(host, manifest, file, restore, round));
    ++round; network.round = round;
    static_cast<void>(older.pump(host, round));
    ++round; network.round = round;
    bool refused_older = false;
    while (auto frame = guest.poll())
        if (frame->frame.front() == net::save_manifest_kind) refused_older = !receive.receive(guest, *frame, restore, round);
    expect(refused_older && receive.view().epoch == 2, "room B keeps its own stale-epoch protection");
}
void checkpoint_refusal_cause_both_ways() {
    for (const unsigned humans : {2U, 6U}) {
        for (const bool from_host : {true, false}) {
            const std::string label = std::to_string(humans) + (from_host ? " peers, host refuses" : " peers, a guest refuses");
            auto cohort = peers_of(humans);
            gc::MpRoster roster = coop_eight();
            roster.seats.erase(std::remove_if(roster.seats.begin(), roster.seats.end(),
                [&](const gc::Seat& seat) { return seat.kind == sim::SeatKind::human && seat.seat_id.value > humans; }), roster.seats.end());
            const auto offer = make_offer(*cohort[0], std::move(roster));
            expect(offer.seats.size() == humans, label + ": one peer per human seat");
            const auto file = std::make_shared<const Bytes>(2 * net::save_chunk_bytes + 5, std::uint8_t{29});
            auto payload = require(net::decode_galactic_setup(offer.setup));
            payload.start = net::GalacticStart::checkpoint; payload.initial_tick = 11;
            payload.state_digest = payload.roster.tick_zero; payload.checkpoint_digest = eawr::core::sha256(*file);
            payload.frontier_digest.fill(3); payload.terms_digest.fill(4);
            net::SaveManifest manifest; manifest.epoch = 1; manifest.byte_length = file->size(); manifest.offer = offer;
            manifest.offer.setup = require(net::encode_galactic_setup(payload));
            for (net::PeerIndex peer = 0; peer < humans; ++peer) manifest.peers.push_back(peer);
            // A restore that never finishes keeps the transfer open while the refusal travels.
            const auto restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };

            eawr::testing::FakeNetwork network(humans);
            std::vector<std::unique_ptr<eawr::testing::FakeTransport>> transports;
            for (net::PeerIndex peer = 0; peer < humans; ++peer) transports.push_back(std::make_unique<eawr::testing::FakeTransport>(network, peer));
            std::vector<net::GalacticCheckpointTransfer> transfers(humans);
            require(transfers[0].select(*transports[0], manifest, file, restore, 0));
            std::uint64_t round = 0;
            const auto deliver = [&] {
                ++round; network.round = round;
                for (net::PeerIndex peer = 0; peer < humans; ++peer) {
                    static_cast<void>(transfers[peer].pump(*transports[peer], round));
                    while (auto frame = transports[peer]->poll()) static_cast<void>(transfers[peer].receive(*transports[peer], *frame, restore, round));
                }
            };
            for (unsigned step = 0; step < 40; ++step) deliver();
            for (net::PeerIndex peer = 1; peer < humans; ++peer)
                expect(transfers[peer].manifest() != nullptr, label + ": every guest holds the host's manifest before the refusal");

            const std::string cause = seat_refusal_text(humans);
            expect(cause.size() > 256, label + ": the cause is longer than the old 256-byte wire cap (" + std::to_string(cause.size()) + ")");
            const net::PeerIndex refuser = from_host ? 0 : humans - 1;
            transfers[refuser].cancel(*transports[refuser], cause);
            for (unsigned step = 0; step < 40; ++step) deliver();
            for (net::PeerIndex peer = 0; peer < humans; ++peer) {
                const auto refusal = transfers[peer].view().refusal;
                expect(refusal && refusal->message == "checkpoint transfer: " + cause,
                    label + ": peer " + std::to_string(peer) + " holds the whole cause (seat, faction, binding, seat and observer rows)"
                    + (refusal ? " got: " + refusal->message.substr(0, 80) : std::string(" got none")));
                expect(!transfers[peer].view().agreed && !transfers[peer].view().restored, label + ": peer " + std::to_string(peer) + " is not agreed after the refusal");
            }
        }
    }
    // Bounded: a text past the limit is cut to it (at a character boundary) and still arrives as the cause.
    for (const bool from_host : {true, false}) {
        auto cohort = peers_of(2);
        const auto offer = make_offer(*cohort[0], two_sides());
        const auto file = std::make_shared<const Bytes>(net::save_chunk_bytes + 1, std::uint8_t{31});
        auto payload = require(net::decode_galactic_setup(offer.setup));
        payload.start = net::GalacticStart::checkpoint; payload.initial_tick = 11;
        payload.state_digest = payload.roster.tick_zero; payload.checkpoint_digest = eawr::core::sha256(*file);
        payload.frontier_digest.fill(3); payload.terms_digest.fill(4);
        net::SaveManifest manifest; manifest.epoch = 1; manifest.byte_length = file->size(); manifest.peers = {0, 1}; manifest.offer = offer;
        manifest.offer.setup = require(net::encode_galactic_setup(payload));
        const auto restore = [&](const auto&, std::span<const std::uint8_t>) { return eawr::core::Result<void>::success(); };
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer send, receive;
        require(send.select(host, manifest, file, restore, 0));
        for (std::uint64_t round = 1; round <= 8; ++round) {
            network.round = round; static_cast<void>(send.pump(host, round));
            while (auto frame = guest.poll()) static_cast<void>(receive.receive(guest, *frame, restore, round));
            while (auto frame = host.poll()) static_cast<void>(send.receive(host, *frame, restore, round));
        }
        std::string long_cause(net::save_refusal_limit * 2, 'a');
        long_cause.replace(net::save_refusal_limit - 1, 2, "\xC3\xA9");   // a two-byte character that straddles the limit
        if (from_host) send.cancel(host, long_cause); else receive.cancel(guest, long_cause);
        for (std::uint64_t round = 9; round <= 16; ++round) {
            network.round = round; static_cast<void>(send.pump(host, round)); static_cast<void>(receive.pump(guest, round));
            while (auto frame = guest.poll()) static_cast<void>(receive.receive(guest, *frame, restore, round));
            while (auto frame = host.poll()) static_cast<void>(send.receive(host, *frame, restore, round));
        }
        const auto& peer_view = (from_host ? receive : send).view();
        const std::string expected = "checkpoint transfer: " + long_cause.substr(0, net::save_refusal_limit - 1);
        expect(peer_view.refusal && peer_view.refusal->message == expected,
            std::string("an over-long cause is bounded to the limit, whole characters only (") + (from_host ? "host to guest" : "guest to host") + ")"
            + (peer_view.refusal ? " got " + std::to_string(peer_view.refusal->message.size()) + " bytes: " + peer_view.refusal->message.substr(0, 40) : std::string(" got none")));
    }
}
void recovery_transfer_contracts() {
    auto cohort = peers_of(2);
    const auto offer = make_offer(*cohort[0], two_sides());
    const auto file = std::make_shared<const Bytes>(2 * net::save_chunk_bytes + 17, std::uint8_t{31});
    net::SaveManifest manifest; manifest.epoch = 19; manifest.byte_length = file->size();
    manifest.peers = {0, 1}; manifest.offer = offer;
    net::RecoveryTransferIdentity identity;
    identity.source = offer.seats[0].seat; identity.target = offer.seats[1].seat;
    identity.proof[0] = eawr::core::sha256(*file); identity.proof[1].fill(7); identity.proof[2].fill(9);
    identity.proof[3] = eawr::core::sha256(require(net::encode_setup_offer(offer)));
    manifest.recovery = identity;
    const auto source_restore = [](const net::SaveManifest&, std::span<const std::uint8_t>) {
        return eawr::core::Result<void>::success();
    };
    for (const bool cancel : {false, true}) {
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport host(network, 0), guest(network, 1);
        net::GalacticCheckpointTransfer send(true), receive(true), lobby;
        expect(!lobby.select(host, manifest, file, source_restore, 0), "tick-zero recovery cannot be selected as a lobby save");
        require(send.select(host, manifest, file, source_restore, 0));
        bool worker_done = false; std::shared_ptr<const Bytes> staged;
        const auto worker = [&](const net::SaveManifest& incoming, std::shared_ptr<const Bytes> bytes) {
            expect(incoming.recovery && incoming.recovery->initial_tick == 0
                && incoming.offer.setup == offer.setup, "recovery keeps tick zero and the original agreed offer");
            if (staged) expect(staged == bytes, "worker polls retain one immutable file allocation");
            staged = std::move(bytes);
            return eawr::core::Result<bool>::success(worker_done);
        };
        for (std::uint64_t round = 1; round < 50 && !receive.view().refusal && !send.view().agreed; ++round) {
            network.round = round; require(send.pump(host, round));
            while (auto frame = guest.poll()) {
                if (frame->frame.front() == net::save_manifest_kind)
                    expect(!lobby.receive(guest, *frame, source_restore, round), "normal lobby refuses a recovery manifest trailer");
                require(receive.receive_recovery(guest, *frame, worker, round));
            }
            require(receive.pump(guest, round));
            while (auto frame = host.poll()) {
                if (frame->frame.front() == net::save_restore_kind)
                    expect(worker_done, "restore ACK waits for private worker completion");
                require(send.receive(host, *frame, source_restore, round));
            }
            if (staged && !worker_done) {
                expect(!receive.view().restored && !send.view().agreed, "complete bytes do not imply a restored owner");
                expect(*staged == *file, "private restore sees the exact bounded checkpoint bytes");
                if (cancel) { receive.cancel(guest, "cancelled"); break; }
                worker_done = true;
            }
        }
        if (cancel) expect(receive.view().refusal.has_value() && !receive.view().restored, "cancellation never acknowledges a staged owner");
        else expect(send.view().agreed && receive.view().restored, "recovery-only tick-zero transfer finishes after worker proof");
    }
}

// #9004: one side of a room made of two-peer GNS connections, so each guest's path can cross its own proxy socket. The host (seat
// 0) holds one connection per guest; a guest holds its connection to the host.
class RoomOfPairs final : public net::MessageTransport {
public:
    RoomOfPairs(net::PeerIndex self, std::uint32_t peers, std::vector<std::unique_ptr<net::GnsTransport>> pairs)
        : self_(self), peers_(peers), pairs_(std::move(pairs)) {}
    eawr::core::Result<void> send(net::PeerIndex to, std::span<const std::uint8_t> frame) override {
        const auto* pair = at(to);
        if (!pair) throw std::runtime_error("no connection to this seat");
        return (*pair)->send(remote(), frame);
    }
    std::optional<net::Received> poll() override {
        for (std::size_t i = 0; i < pairs_.size(); ++i) {
            const auto served = next_++ % pairs_.size();
            if (auto frame = pairs_[served]->poll()) {
                frame->from = self_ == 0 ? static_cast<net::PeerIndex>(served + 1) : net::PeerIndex{0};
                return frame;
            }
        }
        return {};
    }
    net::LinkState link(net::PeerIndex peer) const override {
        const auto* pair = at(peer);
        return pair ? (*pair)->link(remote()) : net::LinkState::closed;
    }
    net::PeerIndex self() const override { return self_; }
    std::uint32_t peer_count() const override { return peers_; }
    std::optional<net::LinkStats> link_stats(net::PeerIndex peer) const override {
        const auto* pair = at(peer);
        return pair ? (*pair)->link_stats(remote()) : std::nullopt;
    }
    net::SendRateReport set_send_rate_floor(net::PeerIndex peer, std::uint32_t floor) override {
        const auto* pair = at(peer);
        return pair ? (*pair)->set_send_rate_floor(remote(), floor) : net::SendRateReport{};
    }
    net::SendRateReport set_send_rate_limits(net::PeerIndex peer, std::uint32_t min_bps, std::uint32_t max_bps) override {
        const auto* pair = at(peer);
        return pair ? (*pair)->set_send_rate_limits(remote(), min_bps, max_bps) : net::SendRateReport{};
    }
    std::size_t queued_received(net::PeerIndex peer) const override {
        const auto* pair = at(peer);
        return pair ? (*pair)->queued_received(remote()) : 0;
    }
private:
    [[nodiscard]] net::PeerIndex remote() const { return self_ == 0 ? net::PeerIndex{1} : net::PeerIndex{0}; } // in the pair's own numbering
    [[nodiscard]] const std::unique_ptr<net::GnsTransport>* at(net::PeerIndex peer) const {
        const std::size_t index = self_ == 0 ? static_cast<std::size_t>(peer) - 1 : peer;
        return peer != self_ && index < pairs_.size() ? &pairs_[index] : nullptr;
    }
    net::PeerIndex self_{};
    std::uint32_t peers_{};
    std::vector<std::unique_ptr<net::GnsTransport>> pairs_;
    std::size_t next_{};
};

// #11139: one save transfer between real processes through gns_wan_processes.py's WAN shaper (--save-bytes), through the
// same worker the lobby uses. The host prints the pacer's first-chunk trace (controlled=yes/no, ping_ms) and the elapsed time.
// `seat` is a guest's own seat, 1 to `guests`; the host listens on one port per guest.
int wan_save_peer(bool host_side, std::uint16_t port, std::size_t byte_count, net::PeerIndex seat = 1, std::uint32_t guests = 1) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    // Incompressible-looking but deterministic bytes: both processes derive the same file.
    auto fixture = pacing_fixture(0);
    auto bytes = std::make_shared<Bytes>(byte_count);
    std::uint64_t x = 0x9E3779B97F4A7C15ULL;
    for (auto& b : *bytes) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; b = static_cast<std::uint8_t>(x); }
    fixture.file = bytes;
    {
        auto payload = require(net::decode_galactic_setup(fixture.manifest.offer.setup));
        payload.checkpoint_digest = eawr::core::sha256(*fixture.file);
        fixture.manifest.byte_length = fixture.file->size();
        fixture.manifest.offer.setup = require(net::encode_galactic_setup(payload));
    }
    if (guests > 1) {
        auto roster = coop_eight();
        roster.seats.erase(roster.seats.begin() + guests + 1, roster.seats.begin() + 8); // the host and the guests stay, and the AI seats
        auto payload = require(net::decode_galactic_setup(fixture.manifest.offer.setup));
        fixture.manifest.offer = make_offer(*peers_of(1)[0], roster);
        payload.roster = require(net::decode_galactic_setup(fixture.manifest.offer.setup)).roster;
        payload.state_digest = payload.roster.tick_zero;
        fixture.manifest.offer.setup = require(net::encode_galactic_setup(payload));
        fixture.manifest.peers.clear();
        for (std::uint32_t peer = 0; peer <= guests; ++peer) fixture.manifest.peers.push_back(static_cast<net::PeerIndex>(peer));
    }
    net::GnsOptions options; options.build_identity = "wan-save";
    options.timeout = 60s; options.handshake_timeout = 60s;
    std::vector<std::unique_ptr<net::GnsTransport>> pairs;
    for (std::uint32_t i = 0; i < (host_side ? guests : 1U); ++i)
        pairs.push_back(host_side ? require(net::GnsTransport::host("127.0.0.1", port, options))
                                  : require(net::GnsTransport::connect("127.0.0.1", port, options)));
    if (host_side) {
        std::cout << "PORT";
        for (const auto& pair : pairs) std::cout << ' ' << pair->port();
        std::cout << std::endl;
    }
    const auto transport = std::make_unique<RoomOfPairs>(host_side ? net::PeerIndex{0} : seat, guests + 1, std::move(pairs));
    const auto all_open = [&] {
        for (std::uint32_t peer = host_side ? 1U : 0U; peer <= (host_side ? guests : 0U); ++peer)
            if (transport->link(static_cast<net::PeerIndex>(peer)) != net::LinkState::open) return false;
        return true;
    };
    const auto connected = Clock::now() + 60s;
    while (!all_open()) {
        static_cast<void>(transport->poll());
        if (Clock::now() > connected) throw std::runtime_error("wan-save handshake deadline");
        std::this_thread::sleep_for(1ms);
    }
    net::GalacticCheckpointWorker worker;
    worker.set_trace([](std::string_view event, const std::string& detail) { std::cout << "TRACE " << event << ' ' << detail << std::endl; });
    worker.start(*transport);
    const auto started = Clock::now();
    const auto ms = [&] { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count()); };
    if (host_side)
        require(worker.select(*transport, fixture.manifest, fixture.file, [](const auto&, auto) { return eawr::core::Result<void>::success(); }, 0));
    bool restored = false;
    while (host_side ? !worker.view().agreed : !restored) {
        if (!host_side) worker.service_restore([&](const auto&, auto got) {
            if (got->size() != byte_count) throw std::runtime_error("wan-save size differs");
            restored = true; return eawr::core::Result<bool>::success(true);
        });
        static_cast<void>(worker.pump(*transport, ms())); // drains the protocol's trace lines on this (foreground) thread
        if (worker.failure()) throw std::runtime_error(worker.failure()->message);
        if (ms() > 170'000) throw std::runtime_error("wan-save deadline");
        std::this_thread::sleep_for(20ms);
    }
    const auto elapsed = ms();
    std::cout << "SAVE side=" << (host_side ? "host" : "guest") << " bytes=" << byte_count << " elapsed_ms=" << elapsed
              << " mb_per_s=" << (static_cast<double>(byte_count) / 1048576.0) / (static_cast<double>(elapsed) / 1000.0) << std::endl;
    // Let the peer see our last acknowledgement before the link closes.
    const auto linger = Clock::now() + 3s;
    while (Clock::now() < linger) std::this_thread::sleep_for(10ms);
    worker.stop();
    std::cout << "RESULT hash=" << eawr::core::sha256_hex(*fixture.file) << std::endl;
    return 0;
}

// Two-process loopback measurement: --first-base host|guest PORT PIN ALIAS FILE PUMP_MS.
// Start the host with alias "-", then give its READY alias to the guest. Use a private rig relay's
// certificate pin, or "-" on both sides for TCP. FILE is a checkpoint path or # followed by a byte count.
int first_base_probe(bool host, std::uint16_t port, const std::string& pin, std::string alias, const std::string& input, unsigned gap) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto began = Clock::now();
    const auto elapsed = [](auto start) {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
    };
    const bool online = pin != "-";
    net::NetworkIntroductionOptions service;
    service.address = "127.0.0.1"; service.port = port; service.certificate_sha256 = pin;
    std::unique_ptr<net::NetworkOnlineLobby> directory;
    std::shared_ptr<net::NetworkGnsRoom> room;
    std::unique_ptr<net::MessageTransport> link;
    if (online) {
        if (host) {
            directory = std::make_unique<net::NetworkOnlineLobby>(service);
            net::OnlineRoomMetadata meta;
            meta.name = "Transfer"; meta.host_name = "Host"; meta.build = "build-hash"; meta.protocol = "protocol-tag";
            meta.content = "content-tag"; meta.mod = "mod-tag"; meta.mode = "mode"; meta.map = "map"; meta.capacity = 2;
            auto published = require(directory->publish(meta, ""));
            room = require(net::NetworkGnsRoom::open(service, published, directory->principal(), "host-peer"));
            alias = room->alias();
        } else room = require(net::NetworkGnsRoom::attach_alias(service, alias, "guest-peer"));
        while (!room->roster().capacity && elapsed(began) < 10000) std::this_thread::sleep_for(2ms);
        net::GnsOptions options;
        options.build_identity = "first-base"; options.peers = 2; options.seat = host ? 0U : 1U;
        // A private relay with a TURN fixture must exercise the data relay even on one machine.
        options.turn_only = room->turn_credentials().has_value();
        std::cout << "turn_only=" << options.turn_only << std::endl;
        options.max_frame_size = static_cast<std::uint32_t>(net::max_lobby_frame_bytes);
        link = require(host ? net::GnsTransport::host_room(room, options) : net::GnsTransport::join_room(room, options));
    } else {
        net::TcpOptions options; options.build_identity = "first-base"; options.seat = host ? 0U : 1U;
        link = require(host ? net::TcpTransport::host("127.0.0.1", port, options) : net::TcpTransport::connect("127.0.0.1", port, options));
    }
    if (host) std::cout << "READY " << alias << std::endl;
    const auto other = host ? 1U : 0U;
    while (online ? !static_cast<net::GnsTransport&>(*link).mesh_complete() : link->link(other) != net::LinkState::open) {
        static_cast<void>(link->poll());
        if (elapsed(began) > 30000) throw std::runtime_error("first-base handshake");
        std::this_thread::sleep_for(1ms);
    }
    // A published pre-match listing expires after 30 s. Use a started room like the match does.
    if (online && host) require(static_cast<net::GnsTransport&>(*link).lock_room());
    std::cout << "connected_ms=" << elapsed(began) << std::endl;
    auto stream = net::open_match_stream(*link, "gc-room", 12, net::LobbyDigest{5}, {0, 1});
    auto file = std::make_shared<Bytes>();
    if (input.starts_with("#")) file->resize(std::stoull(input.substr(1)), 29);
    else {
        std::ifstream in(input, std::ios::binary);
        file->resize(static_cast<std::size_t>(std::filesystem::file_size(input)));
        if (!in.read(reinterpret_cast<char*>(file->data()), static_cast<std::streamsize>(file->size()))) throw std::runtime_error("fixture");
    }
    auto cohort = peers_of(2);
    const auto offer = make_offer(*cohort[0], two_sides());
    net::GalacticSeatEntry entry;
    entry.self = 1; entry.epoch = 3; entry.rows.resize(2);
    entry.rows[0].seat = offer.seats[0].seat; entry.rows[1].seat = offer.seats[1].seat;
    entry.match_identity = eawr::core::sha256(require(net::encode_setup_offer(offer)));
    net::RecoveryTransferIdentity identity;
    identity.source = entry.rows[0].seat; identity.target = entry.rows[1].seat;
    identity.proof[0] = eawr::core::sha256(*file); identity.proof[1].fill(7); identity.proof[2].fill(9); identity.proof[3] = entry.match_identity;
    net::SaveManifest manifest;
    manifest.epoch = net::galactic_entry_transfer_epoch(entry.epoch); manifest.byte_length = file->size();
    manifest.offer = offer; manifest.peers = {0, 1}; manifest.recovery = identity;
    net::GalacticPairStream pair(*stream, 0, 1);
    net::GalacticCheckpointTransfer send(true);
    send.require_acceptance();
    send.set_trace([](std::string_view event, const std::string& detail) { std::cout << event << ' ' << detail << std::endl; });
    net::GalacticFirstBase first(*stream, entry, {});
    const auto start = Clock::now();
    const auto restore = [](const auto&, auto) { return eawr::core::Result<void>::success(); };
    if (host) require(send.select(pair, manifest, file, restore, 0));
    std::uint64_t frames{}, pumps{}, last{}, cpu_us{};
    while (host ? !send.view().agreed : !first.base()) {
        const auto now = elapsed(start);
        const auto work = Clock::now();
        ++pumps;
        while (auto frame = stream->poll()) {
            ++frames;
            if (host) require(send.receive(pair, *frame, restore, now));
            else require(first.receive(*frame, now));
        }
        if (host) require(send.pump(pair, now));
        else require(first.pump(now));
        if (host && now >= last + (now < 3000 ? 50 : 1000)) {
            last = now;
            if (const auto stats = pair.link_stats(1); stats && stats->network)
                std::cout << "sample ms=" << now << " delivered=" << stats->network->delivered_bytes << " queued=" << stats->queued_bytes.value_or(0)
                    << " ping=" << stats->network->ping_ms << " unacked=" << stats->network->unacked_bytes << std::endl;
        }
        cpu_us += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - work).count());
        if (now > 600000) throw std::runtime_error("first-base deadline");
        if (host ? !send.view().agreed : !first.base()) std::this_thread::sleep_for(std::chrono::milliseconds(gap));
    }
    const auto ms = elapsed(start);
    if (!host) expect(*first.base()->bytes == *file, "first base exact");
    std::cout << "RESULT host=" << host << " online=" << online << " bytes=" << file->size() << " elapsed_ms=" << ms
              << " Bps=" << file->size() * 1000 / std::max<std::uint64_t>(ms, 1) << " pumps=" << pumps << " frames=" << frames
              << " work_us=" << cpu_us << std::endl;
    if (!host) for (unsigned i = 0; i < 200; ++i) { static_cast<void>(stream->poll()); std::this_thread::sleep_for(5ms); }
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 8 && std::string_view(argv[1]) == "--first-base")
            return first_base_probe(std::string_view(argv[2]) == "host", static_cast<std::uint16_t>(std::stoul(argv[3])), argv[4],
                argv[5], argv[6], static_cast<unsigned>(std::stoul(argv[7])));
        if ((argc == 5 || argc == 7) && std::string_view(argv[1]) == "--wan-save") { // [seat, number of guests]
            if (!net::GnsTransport::available()) { std::cout << "GNS disabled\n"; return 77; }
            return wan_save_peer(std::string_view(argv[2]) == "host", static_cast<std::uint16_t>(std::stoul(argv[3])), std::stoull(argv[4]),
                argc == 7 ? static_cast<net::PeerIndex>(std::stoul(argv[5])) : net::PeerIndex{1},
                argc == 7 ? static_cast<std::uint32_t>(std::stoul(argv[6])) : 1U);
        }
        if (argc == 4 && std::string_view(argv[1]) == "--disk-checkpoint") { checkpoint_transfer_disk(argv[2], argv[3]); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "--large-checkpoint") { checkpoint_transfer_large(); return 0; }
        if (argc == 2 && (std::string_view(argv[1]) == "--gns-checkpoint" || std::string_view(argv[1]) == "--gns-checkpoint-slow")) {
            if (!net::GnsTransport::available()) { std::cout << "GNS disabled: checkpoint timing skipped\n"; return 77; }
            if (std::string_view(argv[1]) == "--gns-checkpoint-slow") checkpoint_transfer_threaded(true, true);
            else checkpoint_transfer_over_gns();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--gns-checkpoint-threaded") {
            if (!net::GnsTransport::available()) return 77;
            checkpoint_transfer_threaded(true); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--match-transfer") {
            match_transfer_to_an_added_seat(); match_transfer_never_pins_a_finished_link(); match_transfer_uses_a_free_link(); match_transfer_leaves_room_for_the_game();
            std::cout << "match transfer contracts passed\n"; return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--checkpoint-worker") {
            checkpoint_transfer_threaded(false);
            for (unsigned mutation = 0; mutation < 3; ++mutation) checkpoint_worker_restart(mutation);
            checkpoint_worker_received_restart(false); checkpoint_worker_received_restart(true);
            checkpoint_worker_new_room(false); checkpoint_worker_new_room(true);
            checkpoint_worker_stress(); return 0;
        }
        checkpoint_transfer_contracts(); checkpoint_transfer_new_room_epochs(); checkpoint_refusal_cause_both_ways(); checkpoint_transfer_pacing(); checkpoint_transfer_trace(); checkpoint_transfer_send_rate_floor(); checkpoint_transfer_times_departures(); checkpoint_worker_stop_releases_rate(); checkpoint_transfer_send_on_ack(); checkpoint_transfer_over_tcp(); checkpoint_transfer_async_restore(); checkpoint_transfer_long_restore(); checkpoint_transfer_restore_beyond_wire_budget(); checkpoint_transfer_simultaneous_restore(); recovery_transfer_contracts();
        skirmish_layout_pinned(); payload_codec(); local_load_notes(); roster_refusals(); offer_refusals();
        agreement_rules_flavour(); agreement_two_peers(); agreement_eight_seats(); data_driven_factions();
        content_refusals(); incompatible_content(); seed_refusal(); forged_host_digest(); forged_controller_claim(); difficulty_is_agreed_and_a_mismatch_is_refused(); readiness();
        std::cout << "galactic setup contracts passed: payload, roster rules, two peers, eight seats, refusals, forged digests\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
