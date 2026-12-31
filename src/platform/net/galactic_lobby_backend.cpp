#include "galactic_lobby_backend.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/campaign/auto_resolve_settings.hpp"
#include "eawr/net/lan_directory.hpp"
#include "eawr/net/online_lobby.hpp"

#include "eawr/platform/agreed_campaign.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/net/galactic_adapter.hpp"
#include "eawr/platform/sim_workers.hpp"

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/mods/save_description.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/galactic_setup.hpp"

#include <thread>
#include "../galactic/live_save_transport.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace eawr::presentation::godot_backend {
namespace {
campaign::MpSessionTerms terms_for(std::uint64_t seed, std::uint32_t command_quota, std::uint32_t byte_quota) {
    campaign::MpSessionTerms terms;
    terms.seed = seed; terms.command_quota = command_quota; terms.byte_quota = byte_quota;
    return terms;
}
bool same_preparation_inputs(const net::SetupOffer& a, const net::SetupOffer& b) {
    // Identity claims never replace the locally computed identity returned by identify.
    return a.seed == b.seed && a.domain == b.domain && a.setup == b.setup && a.seats == b.seats
        && a.input_delay == b.input_delay && a.recovery == b.recovery && a.final_tick_count == b.final_tick_count;
}

bool unchanged(const campaign::MpAgreement& agreement, const std::string& hash) {
    return agreement.session && agreement.session->completed_tick() == 0 && agreement.session->state_sha256() == hash;
}

// What decides the offer: the room, the host, the game options and each seat's choices. Readiness and the revision numbers do not.
bool same_offer_inputs(const net::LobbySnapshot& a, const net::LobbySnapshot& b) {
    if (a.start_attempt != net::LobbyDigest{} || b.start_attempt != net::LobbyDigest{}) return a == b;
    if (a.room != b.room || a.host != b.host || a.game != b.game || a.seats.size() != b.seats.size()) return false;
    for (std::size_t i = 0; i < a.seats.size(); ++i)
        if (a.seats[i].peer != b.seats[i].peer || a.seats[i].seat != b.seats[i].seat || a.seats[i].player != b.seats[i].player
            || !(a.seats[i].selection == b.seats[i].selection)) return false;
    return true;
}

struct PreparationWriter {
    std::vector<std::uint8_t> bytes;
    void word(std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8U))); }
    void text(std::string_view value) { word(value.size()); bytes.insert(bytes.end(), value.begin(), value.end()); }
};

core::Result<std::vector<core::ContentLayerIdentity>> simulation_content_layers(const vfs::Vfs& filesystem,
    std::span<const units::InputFile> consumed, std::span<const core::ContentInputReceipt> catalog_inputs) {
    using Result = core::Result<std::vector<core::ContentLayerIdentity>>;
    std::vector<core::ContentInputReceipt> receipts(catalog_inputs.begin(), catalog_inputs.end());
    for (const auto& input : consumed) receipts.push_back({input.logical_path, input.layer_id, input.sha256});
    try { return Result::success(campaign::prepared_content_layers(filesystem.layer_ids(), receipts)); }
    catch (const std::runtime_error& error) {
        return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, error.what()));
    }
}

template<class T> core::Result<T> unavailable(const std::optional<core::Diagnostic>& error) {
    if (error) return core::Result<T>::failure(*error);
    return core::Result<T>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "Campaign content is unavailable."));
}
} // namespace

std::string solo_campaign_difficulty(const vfs::Vfs& filesystem, const eawr::data::galactic::GalacticData& data,
    const std::string_view campaign, const std::string_view level) {
    campaign::LobbyAiLevels levels;
    if (const auto table = skirmish::load_difficulty_table(filesystem))
        levels = [table](std::string_view type) { return table->level_entries(type); };
    return campaign::solo_difficulty_entry(data, campaign, level, levels);
}

core::Result<GalacticLobbyContent> load_galactic_lobby_content(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    std::shared_ptr<const void> keepalive, std::array<std::uint8_t, 32> checkpoint_mod_list) {
    using Result = core::Result<GalacticLobbyContent>;
    // Shared with the galaxy screen, which mounts the same content: one load per catalog.
    auto data = data::galactic::shared_galactic_data(filesystem, catalog);
    if (!data) return Result::failure(data.error());
    std::vector<units::InputFile> consumed;
    auto identity = skirmish::read_data_identity(filesystem, &consumed);
    if (!identity) return Result::failure(identity.error());
    GalacticLobbyContent content;
    content.keepalive = std::move(keepalive);
    {
        std::string layers;
        for (const auto& id : filesystem.layer_ids()) layers += id + '\n';
        content.mod_layer_count = static_cast<std::uint32_t>(filesystem.layer_ids().size());
        content.mod_layers_hash = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(layers.data()), layers.size()));
    }
    content.data = std::move(data).value();
    content.types = std::make_shared<const units::GalacticTypeTable>(units::galactic_type_table(catalog));
    // The AI player types' own difficulty entries decide which difficulties the lobby offers for a campaign.
    if (const auto table = skirmish::load_difficulty_table(filesystem))
        content.local.ai_levels = [table](std::string_view type) { return table->level_entries(type); };
    content.local.script_manifest_digest = identity.value().script_manifest_digest;
    content.local.auto_resolve_fingerprint = [&filesystem, keepalive = content.keepalive] { return campaign::auto_resolve_file_fingerprint(filesystem); };
    content.local.xml_digest = identity.value().ai_data_digest;
    // The conventional closure deliberately excludes presentation overrides. Cover authored catalog includes
    // outside that closure without reintroducing presentation-only registry bytes into simulation identity.
    std::map<std::string, std::string> extra_inputs;
    std::vector<core::ContentInputReceipt> catalog_receipts;
    const auto extra = [&](const auto& source, const std::string& digest) {
        if (!source.logical_path.starts_with("data/xml/")) {
            extra_inputs.emplace(source.logical_path, digest);
            catalog_receipts.push_back({source.logical_path, source.layer_id, digest});
        }
    };
    for (const auto& registry : catalog.registry_roots())
        if (registry.source && registry.input_sha256) extra(*registry.source, *registry.input_sha256);
    for (const auto& registry : catalog.registry_files())
        if (registry.loaded && registry.source && registry.input_sha256) extra(*registry.source, *registry.input_sha256);
    // World registries (for example trade routes) can name files outside the conventional XML directory too.
    for (const auto& input : content.data->inputs) extra(input, input.sha256);
    PreparationWriter catalog_inputs; catalog_inputs.text("eawr-gc-catalog-extra-inputs-v1"); catalog_inputs.word(extra_inputs.size());
    for (const auto& [path, digest] : extra_inputs) { catalog_inputs.text(path); catalog_inputs.text(digest); }
    content.local.catalog_digest = core::sha256_hex(catalog_inputs.bytes);
    auto layers = simulation_content_layers(filesystem, consumed, catalog_receipts);
    if (!layers) return Result::failure(layers.error());
    content.local.mounted_layers = std::move(layers).value();
    PreparationWriter chain; chain.text("eawr-gc-mounted-content-v1"); chain.word(content.local.mounted_layers.size());
    for (const auto& layer : content.local.mounted_layers) chain.bytes.insert(chain.bytes.end(), layer.digest.begin(), layer.digest.end());
    content.local.mounted_chain_digest = core::sha256_hex(chain.bytes);
    std::vector<core::ContentInputReceipt> preparation_inputs = catalog_receipts;
    for (const auto& input : consumed) preparation_inputs.push_back({input.logical_path, input.layer_id, input.sha256});
    content.local.verify_preparation_content = [&filesystem, keepalive = content.keepalive,
        scripts = content.local.script_manifest_digest, xml = content.local.xml_digest, extra_inputs = std::move(extra_inputs),
        expected_layers = content.local.mounted_layers, catalog_receipts = std::move(catalog_receipts)] {
        static_cast<void>(keepalive);
        const core::gc_load::Scope scope("mp.verify_preparation_content");
        std::vector<units::InputFile> current_inputs;
        auto current = skirmish::read_data_identity(filesystem, &current_inputs);
        if (!current) return core::Result<void>::failure(current.error());
        auto current_layers = simulation_content_layers(filesystem, current_inputs, catalog_receipts);
        if (!current_layers) return core::Result<void>::failure(current_layers.error());
        if (current_layers.value().size() != expected_layers.size())
            return core::Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "mounted layer count changed during campaign preparation"));
        for (std::size_t i = 0; i < expected_layers.size(); ++i) if (expected_layers[i].digest != current_layers.value()[i].digest) {
            auto error = net::lobby_diagnostic(net::LobbyReason::setup_failed, "mounted content changed during campaign preparation");
            error.source_id = expected_layers[i].name;
            return core::Result<void>::failure(std::move(error));
        }
        if (current.value().script_manifest_digest != scripts || current.value().ai_data_digest != xml)
            return core::Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "mounted XML/Lua content changed during campaign preparation"));
        for (const auto& [path, digest] : extra_inputs) {
            auto bytes = filesystem.open(path);
            if (!bytes) return core::Result<void>::failure(bytes.error());
            if (core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size())) != digest) {
                auto error = net::lobby_diagnostic(net::LobbyReason::setup_failed, "mounted catalog input changed during campaign preparation: " + path);
                const auto source = std::find_if(catalog_receipts.begin(), catalog_receipts.end(), [&](const auto& receipt) { return receipt.logical_path == path; });
                if (source != catalog_receipts.end()) error.source_id = source->layer_id;
                return core::Result<void>::failure(std::move(error));
            }
        }
        return core::Result<void>::success();
    };
    content.local.command_quota = static_cast<std::uint32_t>(net::max_batch_commands);
    content.local.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    // RGC-126: the host's resolver of a default player name; it reads the mounted English text database on first use.
    content.local.default_player_name = [names = std::make_shared<campaign::DefaultPlayerNames>(filesystem, *content.data),
        data = content.data, keepalive = content.keepalive](std::string_view faction) {
        static_cast<void>(data); static_cast<void>(keepalive);
        return names->name(faction);
    };
    // The filesystem lives as long as `keepalive`, which the content owns.
    content.local.planner = [&filesystem, data = content.data, types = content.types](
        const campaign::CampaignSetupOptions& options, std::string_view campaign_name, std::string_view difficulty) {
        return campaign::plan_live_campaign_setup(filesystem, *data, *types, campaign_name, options, difficulty);
    };
    // A fresh prepared owner for every derivation; the selected agreement retains its exact root.
    auto files = std::shared_ptr<const vfs::Vfs>(content.keepalive, &filesystem);
    auto installed = std::make_shared<const data::Catalog>(catalog);
    content.local.prepare_session = [files, installed, data = content.data, types = content.types,
        known = std::move(preparation_inputs)](
        const campaign::CampaignSetupPlan& plan, std::string_view difficulty) -> core::Result<campaign::MpPreparedSession> {
        using Prepared = core::Result<campaign::MpPreparedSession>;
        auto view = vfs::Vfs::preparation_view(files, known);
        if (!view) return Prepared::failure(view.error());
        auto guarded = std::make_shared<const vfs::Vfs>(std::move(view).value());
        auto built = platform::PreparedLiveCampaign::from_plan(guarded, *installed, *data, *types,
            campaign::CampaignSetupPlan(plan), difficulty);
        if (!built) return Prepared::failure(built.error());
        auto prepared = std::shared_ptr<platform::PreparedLiveCampaign>(std::move(built).value());
        const auto refresh = guarded->model_refresh_cost();
        core::gc_load::trace.mark("mp_model_refresh.count=" + std::to_string(refresh.entries)
            + ".elapsed_ns=" + std::to_string(refresh.elapsed_ns));
        auto closure = guarded->seal_content();
        if (!closure) return Prepared::failure(closure.error());
        auto provider = prepared->services()->provider_identity;
        provider.layers = campaign::prepared_content_layers(guarded->layer_ids(), closure.value());
        PreparationWriter sealed; sealed.text("eawr-gc-sealed-provider-v1");
        sealed.bytes.insert(sealed.bytes.end(), provider.digest.begin(), provider.digest.end());
        sealed.word(provider.layers.size());
        for (const auto& layer : provider.layers) sealed.bytes.insert(sealed.bytes.end(), layer.digest.begin(), layer.digest.end());
        provider.digest = core::sha256(sealed.bytes);
        return Prepared::success({
            std::shared_ptr<campaign::GameSession>(prepared, &platform::AgreedCampaignAccess::session(*prepared)),
            prepared->services(), platform::AgreedCampaignAccess::load_notes(*prepared), std::move(provider)});
    };
    content.local.restore_session = [files, installed, data = content.data, types = content.types, checkpoint_mod_list](
        const campaign::CampaignSetupPlan& plan, std::string_view difficulty, std::span<const std::uint8_t> bytes)
        -> core::Result<campaign::MpPreparedSession> {
        auto built = platform::PreparedLiveCampaign::from_plan(files, *installed, *data, *types,
            campaign::CampaignSetupPlan(plan), difficulty, true, {300, 1, 3, 3, 300, 1}, false, bytes, checkpoint_mod_list);
        if (!built) return core::Result<campaign::MpPreparedSession>::failure(built.error());
        auto prepared = std::shared_ptr<platform::PreparedLiveCampaign>(std::move(built).value());
        return core::Result<campaign::MpPreparedSession>::success({
            std::shared_ptr<campaign::GameSession>(prepared, &platform::AgreedCampaignAccess::session(*prepared)),
            prepared->services(), platform::AgreedCampaignAccess::load_notes(*prepared)});
    };
    content.local.recover_history = [files, installed, data = content.data, types = content.types, checkpoint_mod_list](
        const campaign::CampaignSetupPlan& plan, std::string_view difficulty, std::span<const std::uint8_t> bytes)
        -> core::Result<checkpoint::RecoveredCheckpoint> {
        checkpoint::RecoveredCheckpoint recovered;
        auto built = platform::PreparedLiveCampaign::from_plan(files, *installed, *data, *types,
            campaign::CampaignSetupPlan(plan), difficulty, true, {300, 1, 3, 3, 300, 1}, false, bytes, checkpoint_mod_list,
            nullptr, &recovered);
        if (!built) return core::Result<checkpoint::RecoveredCheckpoint>::failure(built.error());
        return core::Result<checkpoint::RecoveredCheckpoint>::success(std::move(recovered));
    };
    return Result::success(std::move(content));
}

GalacticLobbyBackend::GalacticLobbyBackend(campaign::MpLocalContent local) : local_(std::move(local)) {
    ready_.store(true, std::memory_order_release);
    // This build's batch limits are part of what the offer agrees (the roster payload carries them).
    if (local_.command_quota == 0) local_.command_quota = static_cast<std::uint32_t>(net::max_batch_commands);
    if (local_.byte_quota == 0) local_.byte_quota = static_cast<std::uint32_t>(net::max_batch_bytes);
    if (!local_.restore_session && !local_.prepare_session && !local_.services) {
        local_.restore_session = [](const campaign::CampaignSetupPlan& plan, std::string_view, std::span<const std::uint8_t> bytes)
            -> core::Result<campaign::MpPreparedSession> {
            checkpoint::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
            const sim::InlineExecutor executor;
            auto restored = checkpoint::load_game_checkpoint(bytes, checkpoint::game_identities(plan.galaxy()), options, executor);
            if (!restored) return core::Result<campaign::MpPreparedSession>::failure(restored.error());
            return core::Result<campaign::MpPreparedSession>::success({
                std::make_shared<campaign::GameSession>(std::move(restored).value().session), {}, {}});
        };
    }
    if (local_.data) campaigns_ = campaign::list_all_lobby_campaigns(*local_.data, local_.ai_levels);
}

GalacticLobbyBackend::GalacticLobbyBackend(GalacticLobbyLoader loader) : loader_(std::move(loader)) {}

bool GalacticLobbyBackend::ensure() const {
    if (!ready_.load(std::memory_order_acquire)) {
        // One caller loads; the others wait here, not on `mutex_`.
        const std::lock_guard load_lock(load_mutex_);
        if (!ready_.load(std::memory_order_relaxed) && !loading_started_) {
            loading_started_ = true;
            std::optional<core::Diagnostic> error;
            GalacticLobbyContent loaded_content;
            if (!loader_) {
                error = net::lobby_diagnostic(net::LobbyReason::setup_failed, "This build has no campaign content loader.");
            } else {
                core::gc_load::Scope scope("lobby.content_load");
                try {
                    auto loaded = loader_();
                    if (!loaded) error = loaded.error();
                    else loaded_content = std::move(loaded).value();
                } catch (const std::exception& failure) {
                    error = net::lobby_diagnostic(net::LobbyReason::setup_failed,
                        std::string("The campaign content load failed: ") + failure.what());
                } catch (...) {
                    error = net::lobby_diagnostic(net::LobbyReason::setup_failed, "The campaign content load failed.");
                }
                loader_ = nullptr;
            }
            {
                const std::lock_guard lock(mutex_);
                load_error_ = std::move(error);
                if (!load_error_) {
                    content_ = std::move(loaded_content);
                    local_ = content_.local;
                    local_.data = content_.data.get();
                    local_.types = content_.types.get();
                    campaigns_ = campaign::list_all_lobby_campaigns(*local_.data, local_.ai_levels);
                }
            }
            ready_.store(true, std::memory_order_release);
        }
    }
    const std::lock_guard lock(mutex_);
    return !load_error_;
}

void GalacticLobbyBackend::prefetch_content(const std::shared_ptr<GalacticLobbyBackend>& backend) {
    if (!backend || backend->content_ready() || backend->prefetching_.exchange(true)) return;
    try {
        std::thread([backend] {
            try { static_cast<void>(backend->ensure()); } catch (...) {}   // ensure() reports a failed load itself
        }).detach();
    } catch (const std::system_error&) {
        backend->prefetching_ = false;   // the next caller loads on its own thread, as before
    }
}

const std::vector<sim::galactic::MpLobbyCampaign>& GalacticLobbyBackend::campaigns() const {
    (void)ensure();
    return campaigns_;
}

std::optional<core::Diagnostic> GalacticLobbyBackend::load_error() const {
    (void)ensure();
    const std::lock_guard lock(mutex_);
    return load_error_;
}

core::Result<void> GalacticLobbyBackend::validate(const net::LobbySnapshot& snapshot, bool starting) const {
    if (!ensure()) return unavailable<void>(load_error());
    // A checkpoint selection first publishes its saved rows to the staging
    // room. Peers must accept those rows before the checkpoint can transfer;
    // Start checks the same eligible catalog or a fully restored selection.
    if (!starting) {
        const auto staging_campaigns = campaign::list_all_lobby_campaigns(*local_.data, local_.ai_levels);
        return net::validate_galactic_lobby(snapshot, false, staging_campaigns, dialog_rows());
    }
    if (starting && transfer_->manifest() && !resume_)
        return core::Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::not_ready, "checkpoint_restore_pending"));
    if (resume_) {
        // Authoritative staging edits must remain receivable after a save was
        // restored. Missing saved humans refuse Ready/Start, never the room update.
        auto bound = bind_setup_seats(snapshot, {});
        if (!bound) return core::Result<void>::failure(bound.error());
        if (starting && !transfer_->view().restored)
            return core::Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::not_ready, "checkpoint_restore_pending"));
        return core::Result<void>::success();
    }
    return net::validate_galactic_lobby(snapshot, starting, campaigns_, dialog_rows());
}

core::Result<net::SetupOffer> GalacticLobbyBackend::offer(const net::LobbySnapshot& snapshot,
    const std::vector<net::SetupSeat>& seats) const {
    using Result = core::Result<net::SetupOffer>;
    const core::gc_load::Scope scope("lobby.host_offer");
    if (!ensure()) return unavailable<net::SetupOffer>(load_error());
    if (resume_) {
        auto bound = bind_setup_seats(snapshot, seats);
        if (!bound) return Result::failure(bound.error());
        const auto progress = transfer_->view();
        if (!progress.restored || (snapshot.host == resume_->manifest.peers.front() && resume_->bytes && !progress.agreed))
            return Result::failure(net::lobby_diagnostic(net::LobbyReason::not_ready, "checkpoint_restore_ack_pending"));
        if (resume_->agreement->session->state_sha256() != resume_->hash)
            return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "checkpoint_preparation_changed"));
        return Result::success(resume_->manifest.offer);
    }
    const std::lock_guard preparation_lock(preparation_mutex_);
    if (preparation_ && preparation_->snapshot == snapshot && preparation_->seats == seats
        && preparation_->offer.final_tick_count == final_tick_count()
        && unchanged(*preparation_->agreement, preparation_->state_hash))
        return Result::success(preparation_->offer);
    preparation_.reset();
    auto derived = derive_preparation(snapshot, seats);
    if (!derived) return Result::failure(derived.error());
    auto offer = derived.value().offer;
    preparation_ = std::move(derived).value();
    return Result::success(std::move(offer));
}

core::Result<std::vector<sim::IdentityDomain>> GalacticLobbyBackend::preparation_inputs(
    const net::LobbySnapshot& snapshot, const std::vector<net::SetupSeat>& seats) const {
    using Result = core::Result<std::vector<sim::IdentityDomain>>;
    if (!ensure()) return unavailable<std::vector<sim::IdentityDomain>>(load_error());
    if (resume_) return Result::success({}); // Checkpoint Start retains its existing transfer/restore agreement.
    auto draft = agreed_roster(snapshot);
    if (!draft) return Result::failure(draft.error());
    PreparationWriter inputs; inputs.text("eawr-gc-prepare-inputs-v1");
    inputs.text(snapshot.game.map); inputs.word(snapshot.game.options.size());
    inputs.bytes.insert(inputs.bytes.end(), snapshot.game.options.begin(), snapshot.game.options.end());
    const auto& roster = draft.value();
    inputs.text(roster.campaign); inputs.text(roster.difficulty); inputs.word(roster.custom);
    inputs.word(static_cast<std::uint64_t>(roster.credits)); inputs.word(static_cast<std::uint64_t>(roster.starting_tech));
    inputs.word(static_cast<std::uint64_t>(roster.maximum_tech)); inputs.word(roster.allow_heroes); inputs.word(roster.vote_timeout_seconds); inputs.word(roster.pause_orders);
    inputs.word(roster.players.size());
    for (const auto& player : roster.players) {
        inputs.word(player.player); inputs.word(player.faction_id); inputs.word(player.flags); inputs.text(player.faction);
        inputs.text(player.display_name);
        inputs.word(player.active); inputs.word(static_cast<std::uint8_t>(player.dropout)); inputs.word(player.manual_abilities);
    }
    inputs.word(roster.seats.size());
    for (const auto& seat : roster.seats) {
        inputs.word(seat.seat_id.value); inputs.word(seat.player); inputs.word(static_cast<std::uint8_t>(seat.kind));
        inputs.word(seat.lobby_slot); inputs.word(seat.active); inputs.word(seat.human_side_id);
    }
    inputs.word(roster.teams.size());
    for (const auto& team : roster.teams) { inputs.word(team.side); inputs.word(team.lead.value); inputs.word(team.observer_ai); }
    inputs.word(seats.size());
    for (const auto& seat : seats) { inputs.word(seat.peer); inputs.word(seat.seat.value); inputs.word(seat.player); }
    inputs.word(local_.command_quota); inputs.word(local_.byte_quota); inputs.word(final_tick_count());
    // Production lobby Start refuses enabled recovery before preparing; these are the exact disabled offer terms.
    const net::SetupRecoveryPolicy recovery;
    inputs.word(recovery.reconnect); inputs.word(recovery.resync); inputs.word(recovery.grace_ms); inputs.word(recovery.progress_timeout_ms);
    inputs.word(recovery.hard_cap_ms); inputs.word(recovery.max_log_bytes); inputs.word(recovery.resync_timeout_ms);
    sim::MatchIdentity identity;
    identity.domains = {
        sim::identity_domain("prepare-build", core::build_identity()),
        sim::identity_domain("prepare-catalog", local_.catalog_digest),
        {"prepare-inputs", 1, core::sha256(inputs.bytes)},
        sim::identity_domain("prepare-lua", local_.script_manifest_digest),
        sim::identity_domain("prepare-mount-order", local_.mounted_chain_digest),
        sim::identity_domain("prepare-xml", local_.xml_digest),
    };
    // #14110: the xml digest leaves RevisedAutoResolve.xml out, because only the modern rules read it. They compare it here, by name.
    if (roster.auto_resolve_selection.solver == sim::galactic::AutoResolveSolverId::modern)
        identity.domains.push_back(sim::identity_domain(std::string(net::preparation_auto_resolve_domain),
            std::to_string(roster.auto_resolve_selection.fingerprint)));
    return Result::success(sim::compute_match_identity(std::move(identity)).domains);
}

core::Result<sim::galactic::MpRoster> GalacticLobbyBackend::agreed_roster(const net::LobbySnapshot& snapshot) const {
    using Result = core::Result<sim::galactic::MpRoster>;
    auto draft = net::galactic_roster_draft(snapshot, campaigns_);
    if (!draft) return draft;
    auto roster = std::move(draft).value();
    if (roster.auto_resolve_selection.solver == sim::galactic::AutoResolveSolverId::modern && local_.auto_resolve_fingerprint)
        roster.auto_resolve_selection.fingerprint = local_.auto_resolve_fingerprint();
    std::optional<std::vector<net::LobbyPreparedName>> supplied;
    {
        const std::lock_guard lock(names_mutex_);
        if (prepared_names_ && prepared_names_->room == snapshot.room && prepared_names_->revision == snapshot.revision)
            supplied = prepared_names_->names;
    }
    std::size_t used = 0;
    for (auto& player : roster.players) {
        if (!player.display_name.empty()) continue;
        if (!supplied) {
            if (local_.default_player_name) player.display_name = local_.default_player_name(player.faction);
            continue;
        }
        const auto named = std::find_if(supplied->begin(), supplied->end(), [&](const auto& row) { return row.player == player.player; });
        if (named == supplied->end())
            return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed,
                "The host's preparation names omit player " + std::to_string(player.player) + "."));
        player.display_name = named->name; ++used;
    }
    if (supplied && used != supplied->size())
        return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed,
            "The host's preparation names list a player the room already names."));
    return Result::success(std::move(roster));
}

core::Result<std::vector<net::LobbyPreparedName>> GalacticLobbyBackend::preparation_names(
    const net::LobbySnapshot& snapshot, const std::vector<net::SetupSeat>&) const {
    using Result = core::Result<std::vector<net::LobbyPreparedName>>;
    if (!ensure()) return unavailable<std::vector<net::LobbyPreparedName>>(load_error());
    if (resume_) return Result::success({}); // a checkpoint Start carries its roster, names included, in the transferred setup
    auto draft = net::galactic_roster_draft(snapshot, campaigns_);
    if (!draft) return Result::failure(draft.error());
    std::vector<net::LobbyPreparedName> names;
    for (const auto& player : draft.value().players) {
        if (!player.display_name.empty()) continue;
        names.push_back({player.player, local_.default_player_name ? local_.default_player_name(player.faction) : std::string{}});
    }
    std::sort(names.begin(), names.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
    return Result::success(std::move(names));
}

core::Result<void> GalacticLobbyBackend::accept_preparation_names(const net::LobbySnapshot& snapshot,
    const std::vector<net::LobbyPreparedName>& names) const {
    const std::lock_guard lock(names_mutex_);
    prepared_names_ = PreparedNames{snapshot.room, snapshot.revision, names};
    return core::Result<void>::success();
}

core::Result<std::vector<sim::IdentityDomain>> GalacticLobbyBackend::preparation_domains(const net::SetupOffer& offer) const {
    const std::lock_guard lock(preparation_mutex_);
    if (!preparation_ || preparation_->snapshot.start_attempt == net::LobbyDigest{}
        || !same_preparation_inputs(preparation_->offer, offer) || !unchanged(*preparation_->agreement, preparation_->state_hash))
        return unavailable<std::vector<sim::IdentityDomain>>(net::lobby_diagnostic(net::LobbyReason::setup_failed, "prepared campaign candidate is unavailable or changed"));
    return core::Result<std::vector<sim::IdentityDomain>>::success(preparation_->domains);
}

core::Result<std::vector<core::ContentLayerIdentity>> GalacticLobbyBackend::preparation_mounts(
    const net::LobbySnapshot& snapshot, const net::SetupOffer* offer) const {
    using Result = core::Result<std::vector<core::ContentLayerIdentity>>;
    if (!ensure()) return unavailable<std::vector<core::ContentLayerIdentity>>(load_error());
    auto layers = local_.mounted_layers;
    if (offer) {
        const std::lock_guard lock(preparation_mutex_);
        if (!preparation_ || !same_preparation_inputs(preparation_->offer, *offer))
            return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "prepared mount content is unavailable"));
        const auto& tactical = preparation_->agreement->provider_identity.layers;
        if (!tactical.empty() && tactical.size() != layers.size())
            return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "prepared mount set changed"));
        if (!tactical.empty()) for (std::size_t i = 0; i < layers.size(); ++i) {
            PreparationWriter bytes; bytes.text("eawr-gc-prepared-layer-v1");
            bytes.bytes.insert(bytes.bytes.end(), layers[i].digest.begin(), layers[i].digest.end());
            bytes.bytes.insert(bytes.bytes.end(), tactical[i].digest.begin(), tactical[i].digest.end());
            layers[i].digest = core::sha256(bytes.bytes);
        }
    }
    // The host's existing display declaration supplies useful titles, never keys or checksum material.
    if (const auto description = mods::decode_description(snapshot.mounted_mods)) {
        for (std::size_t i = 0; i < std::min(layers.size(), description->entries.size()); ++i)
            if (!description->entries[i].name.empty()) layers[i].name = description->entries[i].name;
    }
    for (auto& layer : layers) {
        layer.name = layer.name.substr(layer.name.find_last_of("/\\") + 1);
        layer.name = net::sanitize_lobby_text(layer.name, 256);
    }
    return Result::success(std::move(layers));
}

core::Result<GalacticLobbyBackend::Preparation> GalacticLobbyBackend::derive_preparation(const net::LobbySnapshot& snapshot,
    const std::vector<net::SetupSeat>& seats) const {
    using Result = core::Result<Preparation>;
    const auto refused = [&](core::Diagnostic error) {
        if (error.source_id) {
            const auto names = preparation_mounts(snapshot, nullptr);
            if (names) for (std::size_t i = 0; i < local_.mounted_layers.size(); ++i)
                if (local_.mounted_layers[i].name == *error.source_id) { error.message += ": " + names.value()[i].name; break; }
        }
        return Result::failure(std::move(error));
    };
    auto options = net::decode_galactic_lobby_game(snapshot.game);
    if (!options) return Result::failure(options.error());
    auto draft = agreed_roster(snapshot);
    if (!draft) return Result::failure(draft.error());
    const auto terms = terms_for(options.value().seed, local_.command_quota, local_.byte_quota);
    auto derived = campaign::seal_mp_agreement(local_, draft.value(), terms);
    if (!derived) return refused(derived.error());
    auto agreement = std::make_shared<campaign::MpAgreement>(std::move(derived).value());
    const sim::MatchAgreement identity{std::string(core::build_identity()), agreement->content};
    auto offer = net::make_galactic_lobby_offer(options.value(), draft.value(), identity, seats);
    if (!offer) return Result::failure(offer.error());
    offer.value().final_tick_count = final_tick_count();
    auto hash = agreement->session->state_sha256();
    std::vector<sim::IdentityDomain> domains;
    if (snapshot.start_attempt != net::LobbyDigest{}) {
        if (local_.verify_preparation_content) {
            auto verified = local_.verify_preparation_content();
            if (!verified) return refused(verified.error());
        }
        auto prepared = campaign::prepared_mp_domains(*agreement);
        if (!prepared) return Result::failure(prepared.error());
        domains = std::move(prepared).value();
    }
    return Result::success(Preparation{snapshot, seats, std::move(offer).value(), std::move(agreement), std::move(hash), std::move(domains)});
}

struct GalacticLobbyBackend::PrepareJob {
    const GalacticLobbyBackend* owner{};
    net::LobbySnapshot snapshot;
    std::vector<net::SetupSeat> seats;
    std::uint64_t final_tick{};
    std::chrono::steady_clock::time_point started{std::chrono::steady_clock::now()};
    std::atomic<bool> done{};
    std::optional<core::Result<Preparation>> result; // written once by the worker before `done`, read by the owner after it
};
std::mutex& GalacticLobbyBackend::prepare_registry_mutex() { static std::mutex mutex; return mutex; }
GalacticLobbyBackend::PrepareJob*& GalacticLobbyBackend::prepare_registry_running() { static PrepareJob* running{}; return running; }

core::Result<net::SetupOffer> GalacticLobbyBackend::offer_async(const std::shared_ptr<GalacticLobbyBackend>& self,
    const net::LobbySnapshot& snapshot, const std::vector<net::SetupSeat>& seats) {
    using Result = core::Result<net::SetupOffer>;
    auto& me = *self;
    if (!me.ensure()) return unavailable<net::SetupOffer>(me.load_error());
    // A checkpoint restore answers at once from the restored session.
    if (me.resume_) return me.offer(snapshot, seats);
    {
        const std::lock_guard lock(me.preparation_mutex_);
        if (me.preparation_ && me.preparation_->snapshot == snapshot && me.preparation_->seats == seats
            && me.preparation_->offer.final_tick_count == me.final_tick_count()
            && unchanged(*me.preparation_->agreement, me.preparation_->state_hash)) {
            me.wanted_.store(false); me.waiting_.store(false);
            return Result::success(me.preparation_->offer);
        }
    }
    const std::lock_guard job_lock(me.job_mutex_);
    me.wanted_.store(true); me.release_.store(false);
    const auto tick = me.final_tick_count();
    if (me.job_) {
        const auto& job = *me.job_;
        const bool same = job.final_tick == tick && job.seats == seats && same_offer_inputs(job.snapshot, snapshot);
        if (!job.done.load(std::memory_order_acquire)) {
            me.waiting_.store(!same);
            return Result::failure(net::start_pending_diagnostic(same
                ? "The campaign is being prepared."
                : "Waiting for the earlier campaign preparation to finish."));
        }
        auto finished = std::move(me.job_);
        if (same) {
            me.wanted_.store(false); me.waiting_.store(false);
            auto result = std::move(*finished->result);
            if (!result) return Result::failure(result.error());
            auto prepared = std::move(result).value();
            // Answered for the request in hand: the cache key is this attempt's snapshot, as offer() would have stored it.
            prepared.snapshot = snapshot; prepared.seats = seats;
            auto offer = prepared.offer;
            { const std::lock_guard lock(me.preparation_mutex_); me.preparation_ = std::move(prepared); }
            return Result::success(std::move(offer));
        }
        // A finished derivation for other inputs: its result is dropped and the wanted one starts.
    }
    // The previous preparation is a whole prepared campaign session: free it before the next derivation allocates, as offer() does
    // (a retry after an aborted attempt must not hold two sessions at the derivation's peak).
    { const std::lock_guard lock(me.preparation_mutex_); me.preparation_.reset(); }
    auto job = std::make_shared<PrepareJob>();
    job->owner = &me; job->snapshot = snapshot; job->seats = seats; job->final_tick = tick;
    {
        const std::lock_guard registry(prepare_registry_mutex());
        if (prepare_registry_running() != nullptr) {
            me.waiting_.store(true);
            return Result::failure(net::start_pending_diagnostic("Waiting for the earlier campaign preparation to finish."));
        }
        prepare_registry_running() = job.get();
    }
    me.waiting_.store(false);
    me.job_ = job;
    try {
        std::thread([self, job] {
            const auto derived = [&]() -> core::Result<Preparation> {
                try {
                    const core::gc_load::Scope scope("lobby.host_offer");
                    return self->derive_preparation(job->snapshot, job->seats);
                } catch (const std::exception& failure) {
                    return core::Result<Preparation>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed,
                        std::string("The campaign preparation failed: ") + failure.what()));
                } catch (...) {
                    return core::Result<Preparation>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed,
                        "The campaign preparation failed."));
                }
            };
            job->result.emplace(derived());
            job->done.store(true, std::memory_order_release);
            {
                const std::lock_guard registry(prepare_registry_mutex());
                if (prepare_registry_running() == job.get()) prepare_registry_running() = nullptr;
            }
            const std::lock_guard lock(self->job_mutex_);
            if (self->release_.load() && self->job_ == job) self->job_.reset(); // nobody wants it: free the session now
        }).detach();
    } catch (const std::system_error&) {
        // No thread could start: do it here, as before, rather than not at all.
        { const std::lock_guard registry(prepare_registry_mutex()); prepare_registry_running() = nullptr; }
        me.job_.reset();
        me.wanted_.store(false);
        return me.offer(snapshot, seats);
    }
    return Result::failure(net::start_pending_diagnostic("The campaign is being prepared."));
}

GalacticLobbyBackend::PrepareProgress GalacticLobbyBackend::prepare_progress() const {
    PrepareProgress progress;
    if (!wanted_.load()) return progress;
    const auto now = std::chrono::steady_clock::now();
    const auto seconds = [&](std::chrono::steady_clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::seconds>(now - from);
    };
    if (waiting_.load()) {
        progress.state = PrepareProgress::State::waiting_for_earlier;
        const std::lock_guard registry(prepare_registry_mutex());
        if (const auto* running = prepare_registry_running()) progress.elapsed = seconds(running->started);
        return progress;
    }
    const std::lock_guard lock(job_mutex_);
    if (!job_) return progress;
    progress.state = PrepareProgress::State::running;
    progress.elapsed = seconds(job_->started);
    return progress;
}

void GalacticLobbyBackend::abandon_prepare() noexcept {
    release_prepare();
    try { const std::lock_guard lock(names_mutex_); prepared_names_.reset(); } catch (...) {}
    {
        const std::lock_guard lock(preparation_mutex_);
        // Legacy retries retain their existing memoization. Nonce-bound candidates never cross attempts.
        if (preparation_ && preparation_->snapshot.start_attempt != net::LobbyDigest{}) preparation_.reset();
    }
    const std::lock_guard lock(mutex_);
    if (nonce_bound_agreement_) { agreement_.reset(); nonce_bound_agreement_ = false; }
}

void GalacticLobbyBackend::release_prepare() noexcept {
    wanted_.store(false); waiting_.store(false); release_.store(true);
    const std::lock_guard lock(job_mutex_);
    if (job_ && job_->done.load(std::memory_order_acquire)) job_.reset();
}

core::Result<sim::MatchAgreement> GalacticLobbyBackend::identify(const net::SetupOffer& offer) {
    using Result = core::Result<sim::MatchAgreement>;
    const core::gc_load::Scope scope("lobby.identify");
    if (!ensure()) return unavailable<sim::MatchAgreement>(load_error());
    auto payload = net::decode_galactic_setup(offer.setup);
    if (!payload) return Result::failure(payload.error());
    if (payload.value().start == net::GalacticStart::checkpoint) {
        if (!resume_ || !transfer_->view().restored || !same_preparation_inputs(resume_->manifest.offer, offer)
            || resume_->agreement->session->completed_tick() != payload.value().initial_tick
            || resume_->agreement->session->state_sha256() != resume_->hash)
            return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "checkpoint_selection_or_hash_mismatch"));
        const sim::MatchAgreement identity{std::string(core::build_identity()), resume_->agreement->content};
        { const std::lock_guard lock(mutex_); agreement_ = resume_->agreement; }
        return Result::success(identity);
    }
    if (resume_) return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "checkpoint_selection_mismatch"));
    // The offer's claims are inputs to a local derivation, never replacements for it: a differing claim shows up as
    // a differing identity domain and the setup service refuses the offer before any shared step.
    const auto terms = terms_for(offer.seed, payload.value().command_quota, payload.value().byte_quota);
    std::shared_ptr<campaign::MpAgreement> agreement;
    bool concurrent{};
    {
        const std::lock_guard preparation_lock(preparation_mutex_);
        if (preparation_ && same_preparation_inputs(preparation_->offer, offer)) {
            if (unchanged(*preparation_->agreement, preparation_->state_hash)) {
                agreement = preparation_->agreement; concurrent = preparation_->snapshot.start_attempt != net::LobbyDigest{};
            }
            else preparation_.reset();
        }
    }
    if (!agreement) {
        auto derived = campaign::derive_mp_agreement(local_, payload.value().roster, terms);
        if (!derived) return Result::failure(derived.error());
        agreement = std::make_shared<campaign::MpAgreement>(std::move(derived).value());
    }
    const sim::MatchAgreement identity{std::string(core::build_identity()), agreement->content};
    { const std::lock_guard lock(mutex_); agreement_ = std::move(agreement); nonce_bound_agreement_ = concurrent; }
    return Result::success(identity);
}

core::Result<std::unique_ptr<net::SessionAdapter>> GalacticLobbyBackend::build(const net::SetupOffer& offer) {
    using Result = core::Result<std::unique_ptr<net::SessionAdapter>>;
    const core::gc_load::Scope scope("lobby.build_adapter");
    const auto current = agreement();
    if (!current) {
        return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "The campaign offer has not been derived from local content."));
    }
    if (!adapter_factory_) {
        return Result::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed,
            "Starting a multiplayer campaign needs the galactic lockstep adapter (GCMP-03), which this build does not have yet."));
    }
    // The adapter may step or mutate the owner even if construction later fails.
    { const std::lock_guard preparation_lock(preparation_mutex_); preparation_.reset(); }
    return adapter_factory_(offer, *current);
}

std::string GalacticLobbyBackend::start_summary(const net::SetupOffer& offer, const bool host) const {
    const auto hex = [](std::span<const std::uint8_t> bytes) {
        return core::sha256_hex(bytes).substr(0, 16);
    };
    std::ostringstream out;
    out << "role=" << (host ? "host" : "guest") << " mods=" << content_.mod_layer_count << ':'
        << (content_.mod_layers_hash.empty() ? std::string("none") : content_.mod_layers_hash.substr(0, 16))
        << " scripts=" << local_.script_manifest_digest.substr(0, 16) << " xml=" << local_.xml_digest.substr(0, 16)
        << " payload=" << hex(offer.setup);
    if (const auto payload = net::decode_galactic_setup(offer.setup)) {
        std::vector<std::uint8_t> claims;
        for (const auto& player : payload.value().roster.players)
            claims.insert(claims.end(), player.ai_configuration.begin(), player.ai_configuration.end());
        out << " ai=" << hex(claims) << " tick_zero=" << hex(payload.value().roster.tick_zero);
    }
    out << " identity=" << hex(offer.identity.content.sha256) << " domains=";
    for (std::size_t i = 0; i < offer.identity.content.domains.size(); ++i) {
        const auto& domain = offer.identity.content.domains[i];
        out << (i ? "," : "") << domain.name << ':' << hex(domain.digest).substr(0, 8);
    }
    return out.str();
}

std::shared_ptr<const campaign::MpAgreement> GalacticLobbyBackend::agreement() const {
    const std::lock_guard lock(mutex_);
    return agreement_;
}

std::optional<platform::LiveSaveCampaignSource> GalacticLobbyBackend::save_campaign_source(const net::GalacticLobbyOptions& options) const {
    if (!ensure() || !local_.data) return std::nullopt;
    const auto* authored = local_.data->campaign(options.campaign);
    if (authored == nullptr) return std::nullopt;
    platform::LiveSaveCampaignSource source;
    source.campaign = authored->name; source.campaign_set = authored->campaign_set;
    source.difficulty = options.difficulty;
    source.multiplayer = true; // a room's game resumes through a lobby, whichever kind of entry it started from
    if (options.custom) source.custom = campaign::CampaignCustomOptions{options.credits, options.starting_tech, options.maximum_tech, options.allow_heroes};
    const auto prepared = agreement();
    if (!prepared || !prepared->plan) return std::nullopt;
    for (const auto& row : prepared->plan->player_bindings())
        source.factions.push_back({row.player.player_id, row.faction, row.display_name});
    return source;
}

std::shared_ptr<const platform::CampaignServiceConfiguration> GalacticLobbyBackend::runtime_services() const {
    const auto current = agreement();
    return current ? std::static_pointer_cast<const platform::CampaignServiceConfiguration>(current->runtime_services) : nullptr;
}

} // namespace eawr::presentation::godot_backend

namespace eawr::presentation::godot_backend {
namespace {
using ResumeDigest = std::array<std::uint8_t, 32>;
template<class T> core::Result<T> resume_refusal(std::string reason) {
    return core::Result<T>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "checkpoint: " + std::move(reason)));
}
bool same_resume_room(const net::LobbySnapshot& left, const net::LobbySnapshot& right) {
    if (left.room != right.room || left.game != right.game || left.host != right.host || left.seats.size() != right.seats.size()) return false;
    for (std::size_t i = 0; i < left.seats.size(); ++i)
        if (left.seats[i].peer != right.seats[i].peer || left.seats[i].seat != right.seats[i].seat
            || left.seats[i].player != right.seats[i].player || left.seats[i].selection.slot != right.seats[i].selection.slot
            || left.seats[i].selection.autofire != right.seats[i].selection.autofire)
            return false;
    return true;
}
ResumeDigest resume_terms(const net::SaveManifest& manifest, const net::LobbySnapshot& snapshot) {
    if (snapshot.seats.size() != manifest.offer.seats.size() || manifest.peers.size() != manifest.offer.seats.size()) return {};
    std::vector<std::uint8_t> bytes;
    const auto word = [&](std::uint64_t value) {
        for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    };
    const auto text = [&](std::string_view value) { word(value.size()); bytes.insert(bytes.end(), value.begin(), value.end()); };
    text("eawr-gc-resume-terms-v1"); text(snapshot.room); text(snapshot.game.map);
    word(snapshot.game.options.size()); bytes.insert(bytes.end(), snapshot.game.options.begin(), snapshot.game.options.end());
    word(manifest.epoch); word(manifest.byte_length); word(manifest.offer.seed);
    word(manifest.offer.input_delay); word(manifest.offer.final_tick_count);
    for (std::size_t i = 0; i < manifest.offer.seats.size(); ++i) {
        const auto& seat = manifest.offer.seats[i];
        word(manifest.peers[i]); word(snapshot.seats[i].seat.value); word(seat.peer); word(seat.seat.value); word(seat.player);
        word(snapshot.seats[i].selection.autofire); // AB-45: recheck the choice even during a guest's asynchronous restore.
    }
    return core::sha256(bytes);
}
// #8890: the active human seats of the save that no player of the room holds (no binding names the seat), in saved seat order.
std::vector<sim::galactic::Seat> missing_human_seats(const checkpoint::GameResumeMetadata& metadata,
    std::span<const net::SetupSeat> bindings) {
    std::vector<sim::galactic::Seat> result;
    for (const auto& row : metadata.seats)
        if (row.kind == sim::SeatKind::human && row.active
            && std::none_of(bindings.begin(), bindings.end(), [&](const auto& binding) { return binding.seat == row.seat_id; }))
            result.push_back(row);
    return result;
}
// The humans joining a loaded save (#7869) and the seat ids the saved table gives them, in peer order; a peer taking back a
// departed saved seat (#7876) keeps the saved seat its binding names.
std::vector<campaign::MpExtraSeat> extra_seat_plan(const checkpoint::GameResumeMetadata& metadata,
    std::span<const net::GalacticExtraSeat> extras, std::span<const net::SetupSeat> bindings) {
    std::vector<sim::galactic::PlayerId> players;
    for (const auto& extra : extras) if (!extra.rejoin) players.push_back(extra.player);
    const auto plan = sim::galactic::plan_seat_admissions(metadata.seats, players, 0);
    std::vector<campaign::MpExtraSeat> result;
    std::size_t next = 0;
    for (const auto& extra : extras) {
        if (extra.rejoin) result.push_back({extra.player, extra.peer < bindings.size() ? bindings[extra.peer].seat : sim::SeatId{}, true});
        else result.push_back({extra.player, plan[next++].key.seat, false});
    }
    // #8890: an active saved human seat that no binding names has no player in the room: it leaves at the load barrier and the AI
    // takes the faction over. A pure function of the saved seat table and the agreed bindings, so every peer derives the same list
    // (the bindings are bound into the terms digest); last, so the joiners' indices above are unchanged.
    for (const auto& seat : missing_human_seats(metadata, bindings)) result.push_back({seat.player, seat.seat_id, false, true});
    return result;
}
core::Result<void> saved_bindings(const checkpoint::GameResumeMetadata& metadata, const net::SaveManifest& manifest,
    const net::LobbySnapshot& snapshot, std::span<const net::GalacticExtraSeat> extras = {}) {
    const auto humans = static_cast<std::size_t>(std::count_if(metadata.seats.begin(), metadata.seats.end(),
        [](const auto& row) { return row.kind == sim::SeatKind::human && row.active; }));
    const auto total = humans + extras.size();
    // #8890: fewer players than saved human seats is allowed (the AI takes the unclaimed seats); the host alone is the least. Every
    // binding below must still name a distinct active saved seat, a join or a departed seat taken back.
    if (manifest.offer.seats.size() > total || snapshot.seats.size() > total) return resume_refusal<void>("extra_human_seat");
    if (manifest.offer.seats.empty() || snapshot.seats.empty() || snapshot.seats.size() != manifest.offer.seats.size())
        return resume_refusal<void>("missing_human_seat");
    if (manifest.peers.size() != manifest.offer.seats.size()) return resume_refusal<void>("peer_mapping_mismatch");
    for (const auto& extra : extras)
        if (extra.peer >= manifest.offer.seats.size()) return resume_refusal<void>("peer_mapping_mismatch");
    const auto plan = extra_seat_plan(metadata, extras, manifest.offer.seats);
    std::set<sim::SeatId> mapped;
    for (std::size_t i = 0; i < manifest.offer.seats.size(); ++i) {
        const auto& binding = manifest.offer.seats[i];
        if (binding.peer != i || manifest.peers[i] != snapshot.seats[i].peer)
            return resume_refusal<void>("authenticated_peer_mapping_mismatch");
        if (const auto extra = std::find_if(extras.begin(), extras.end(), [&](const auto& row) { return row.peer == i; });
            extra != extras.end()) {
            const auto& expected = plan[static_cast<std::size_t>(extra - extras.begin())];
            if (extra->rejoin) {
                // A departed saved human seat that a joining player takes back (#7876).
                if (!mapped.insert(binding.seat).second) return resume_refusal<void>("duplicate_saved_seat");
                const auto departed = std::find_if(metadata.seats.begin(), metadata.seats.end(), [&](const auto& row) { return row.seat_id == binding.seat; });
                if (departed == metadata.seats.end() || departed->kind != sim::SeatKind::human) return resume_refusal<void>("unknown_saved_human_seat");
                if (departed->active) return resume_refusal<void>("saved_seat_not_departed");
                if (departed->player != binding.player || snapshot.seats[i].player != binding.player || extra->player != binding.player)
                    return resume_refusal<void>("saved_faction_mismatch");
                continue;
            }
            if (binding.seat != expected.seat || binding.player != expected.player || snapshot.seats[i].player != expected.player)
                return resume_refusal<void>("extra_seat_mismatch");
            if (!mapped.insert(binding.seat).second) return resume_refusal<void>("duplicate_saved_seat");
            continue;
        }
        if (!mapped.insert(binding.seat).second) return resume_refusal<void>("duplicate_saved_seat");
        const auto found = std::find_if(metadata.seats.begin(), metadata.seats.end(), [&](const auto& row) { return row.seat_id == binding.seat; });
        if (found == metadata.seats.end() || found->kind != sim::SeatKind::human) return resume_refusal<void>("unknown_saved_human_seat");
        if (!found->active) return resume_refusal<void>("inactive_saved_seat");
        if (found->player != binding.player || snapshot.seats[i].player != binding.player) return resume_refusal<void>("saved_faction_mismatch");
    }
    return core::Result<void>::success();
}
// #9637: every seat the room binds must open the campaign scene on the restored session (the live seat table, the plan's bindings and
// the observer setup agree). A seat that cannot refuses Start in the lobby, naming the seat, its player and faction and the rows checked,
// instead of ending one player's game after the campaign started.
core::Result<void> bound_seats_open(const campaign::MpAgreement& agreement, std::span<const net::SetupSeat> bindings) {
    if (!agreement.plan || !agreement.session) return core::Result<void>::success();
    for (const auto& binding : bindings)
        if (auto problem = campaign::mp_seat_view_problem(*agreement.plan, *agreement.session, binding.seat); !problem.empty())
            return resume_refusal<void>("seat_view_unavailable: " + problem);
    return core::Result<void>::success();
}
std::string digest_hex(const ResumeDigest& digest) {
    std::string text;
    for (const auto byte : digest) { text += "0123456789abcdef"[byte >> 4U]; text += "0123456789abcdef"[byte & 15U]; }
    return text;
}
void bind_resume_identity(campaign::MpAgreement& agreement, const net::GalacticSetupPayload& payload) {
    for (const auto& [name, digest] : std::vector<std::pair<std::string, ResumeDigest>>{
        {"gc-checkpoint-file", payload.checkpoint_digest}, {"gc-checkpoint-frontier", payload.frontier_digest},
        {"gc-checkpoint-terms", payload.terms_digest}})
        agreement.content.domains.push_back({name, 1, digest});
    agreement.content = sim::compute_match_identity(std::move(agreement.content));
}
}
core::Result<GalacticLobbyBackend::CheckpointCandidate> GalacticLobbyBackend::inspect_checkpoint(std::span<const std::uint8_t> bytes) const {
    using Result = core::Result<CheckpointCandidate>;
    if (!ensure()) return unavailable<CheckpointCandidate>(load_error());
    auto parsed = checkpoint::parse_checkpoint(bytes);
    if (!parsed) return Result::failure(parsed.error());
    return inspect_checkpoint(parsed.value());
}
core::Result<GalacticLobbyBackend::CheckpointCandidate> GalacticLobbyBackend::inspect_checkpoint(const checkpoint::Checkpoint& saved) const {
    using Result = core::Result<CheckpointCandidate>;
    if (!ensure()) return unavailable<CheckpointCandidate>(load_error());
    // #10814: an older or newer save is refused as that, whatever else in it this build cannot read.
    if ((saved.header.flags & checkpoint::flag_galaxy) != 0)
        if (auto version = checkpoint::check_galaxy_save_version(saved); !version) return Result::failure(version.error());
    auto source = platform::save_detail::decode_campaign(saved);
    if (!source) return Result::failure(source.error());
    if (!source.value() || !source.value()->multiplayer) return resume_refusal<CheckpointCandidate>("multiplayer_campaign_metadata_required");
    auto setup = checkpoint::inspect_game_setup(saved);
    if (!setup) return Result::failure(setup.error());
    auto metadata = checkpoint::inspect_game_resume(saved);
    if (!metadata) return Result::failure(metadata.error());
    auto saved_timeout = checkpoint::inspect_game_vote_timeout(saved);
    if (!saved_timeout) return Result::failure(saved_timeout.error());
    // Saved co-op games may use an SP entry; the ordinary new-game list remains MP-only.
    const auto saved_campaigns = campaign::list_all_lobby_campaigns(*local_.data, local_.ai_levels);
    const auto* catalog = campaign::find_mp_lobby_campaign(saved_campaigns, source.value()->campaign);
    if (!catalog || !setup.value().seat_control) return resume_refusal<CheckpointCandidate>("saved_campaign_or_control_unavailable");
    CheckpointCandidate candidate; candidate.saved = std::move(metadata).value(); candidate.seed = setup.value().seed;
    auto& roster = candidate.original_roster;
    roster.campaign = source.value()->campaign; roster.difficulty = source.value()->difficulty;
    // #6156: the save's own vote timeout, shown in the lobby and armed again on resume (the restore refuses a different one).
    if (saved_timeout.value()) roster.vote_timeout_seconds = static_cast<std::uint32_t>(*saved_timeout.value() / sim::galactic::galactic_frames_per_second);
    roster.cheats_permitted = setup.value().debug_commands; // DC-7 #8374: the save's own cheats flag, shown and kept on resume
    roster.pending_retreat = setup.value().pending_retreat_allowed; // DEV-43: the save's own retreat rule (a save made before it: off)
    roster.untagged_story_events = setup.value().untagged_story_events; // WST-D1: and its story-event rule
    roster.space_fleet_grouping = setup.value().space_fleet_grouping;
    roster.auto_resolve_always = setup.value().auto_resolve_always; // WAR-01: and its auto-resolve choice (a save made before it: ask)
    roster.auto_resolve_selection = setup.value().auto_resolve_selection; // #3148: and its auto-resolve rules
    // #8956: the save's own rule for orders while paused (a versus game made before the rule keeps the retail refusal).
    roster.pause_orders = setup.value().fleet_control && setup.value().fleet_control->pause == sim::galactic::PausePolicy::admit_all();
    if (source.value()->custom) {
        const auto& custom = *source.value()->custom; roster.custom = true;
        roster.credits = custom.credits; roster.starting_tech = custom.starting_tech;
        roster.maximum_tech = custom.maximum_tech; roster.allow_heroes = custom.allow_heroes;
    }
    roster.seats = setup.value().seats; roster.teams = setup.value().seat_control->teams;
    roster.tick_zero = candidate.saved.state_digest;
    for (const auto& player : setup.value().players) {
        const auto faction = std::find_if(catalog->factions.begin(), catalog->factions.end(), [&](const auto& row) {
            return row.player == player.player_id && row.faction_id == player.faction_id && row.flags == player.flags;
        });
        const auto controller = std::find_if(setup.value().seat_control->controllers.begin(), setup.value().seat_control->controllers.end(),
            [&](const auto& row) { return row.player == player.player_id; });
        if (faction == catalog->factions.end() || controller == setup.value().seat_control->controllers.end())
            return resume_refusal<CheckpointCandidate>("saved_faction_or_controller_identity_mismatch");
        sim::galactic::MpRosterPlayer row;
        row.player = player.player_id; row.faction_id = player.faction_id; row.flags = player.flags; row.faction = faction->name;
        const auto named = std::find_if(source.value()->player_names.begin(), source.value()->player_names.end(),
            [&](const auto& value) { return value.first == player.player_id; });
        if (named != source.value()->player_names.end()) row.display_name = named->second;
        else if (!source.value()->player_names.empty()) return resume_refusal<CheckpointCandidate>("saved_player_name_missing");
        // A version 2 save carries no names: this host resolves the faction's default name once and the transferred roster
        // carries it, so no guest reads its own text database for a restored game (RGC-126).
        else if (local_.default_player_name) row.display_name = local_.default_player_name(faction->name);
        row.dropout = controller->dropout; row.ai_configuration = controller->configuration;
        roster.players.push_back(std::move(row));
    }
    if (auto valid = sim::galactic::validate_mp_roster(roster); !valid) return Result::failure(valid.error());
    return Result::success(std::move(candidate));
}
net::GalacticRecoveryWorker::Restore GalacticLobbyBackend::recovery_factory(const net::SetupOffer& offer,
    std::size_t workers, net::GalacticClockPolicy clock_policy) const {
    if (!ensure() || !local_.restore_session || !workers || workers > platform::ThreadWorkerAdapter::max_worker_count) return {};
    auto payload = net::decode_galactic_setup(offer.setup);
    const auto prepared = agreement();
    if (!payload || !prepared || !prepared->plan) return {};
    // The humans that joined the loaded save (#7869): the returner seats them again unless its base already holds them.
    std::vector<campaign::MpExtraSeat> extras;
    for (const auto& extra : payload.value().extra_seats) {
        if (extra.peer >= offer.seats.size()) return {};
        extras.push_back({extra.player, offer.seats[extra.peer].seat, extra.rejoin});
    }
    // #8890: the saved human seats nobody holds leave again on the returner's base at the agreed checkpoint.
    if (prepared->resume)
        for (const auto& seat : missing_human_seats(*prepared->resume, offer.seats)) extras.push_back({seat.player, seat.seat_id, false, true});
    // Capture immutable plan/content closures, never the live agreement/session.
    return [restore = local_.restore_session, plan = prepared->plan, difficulty = payload.value().roster.difficulty,
        workers, clock_policy, extras = std::move(extras), initial_tick = payload.value().initial_tick,
        manual = sim::galactic::manual_ability_players(payload.value().roster),
        host_seat = offer.seats.empty() ? sim::SeatId{} : offer.seats.front().seat](const net::GalacticRecoveryPackage& package) -> core::Result<std::unique_ptr<net::SessionAdapter>> {
        if (!package.bytes) return resume_refusal<std::unique_ptr<net::SessionAdapter>>("checkpoint_unavailable");
        auto restored = restore(*plan, difficulty, *package.bytes);
        if (!restored) return core::Result<std::unique_ptr<net::SessionAdapter>>::failure(restored.error());
        auto owner = std::move(restored).value();
        owner.session->set_manual_ability_players(manual); // AB-45: the next battle starts as on the peers that stayed
        // Only the agreed checkpoint itself needs the joiners seated; a base saved later already holds them (or, for a seat that
        // left again, must not be given back).
        if (owner.session->completed_tick() == initial_tick)
            if (auto admitted = campaign::admit_mp_extra_seats(*owner.session, extras); !admitted)
                return core::Result<std::unique_ptr<net::SessionAdapter>>::failure(admitted.error());
        auto executor = std::make_shared<platform::ThreadWorkerAdapter>(workers);
        net::GalacticAdapterOptions options; options.clock_policy = clock_policy; options.host_seat = host_seat;
        auto adapter = net::GalacticSessionAdapter::owned(std::move(owner.session), std::move(executor), options,
            std::move(owner.runtime_services));
        if (!adapter) return core::Result<std::unique_ptr<net::SessionAdapter>>::failure(adapter.error());
        return core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(adapter).value());
    };
}
std::string GalacticLobbyBackend::content_id() const {
    return ready_.load(std::memory_order_acquire) && !load_error() ? campaign::mp_content_id(local_.xml_digest) : std::string{};
}
core::Result<GalacticLobbyBackend::EntryCampaign> GalacticLobbyBackend::prepare_entry(const net::SetupOffer& offer,
    const std::span<const std::uint8_t> base, const sim::SeatId own, const std::atomic<bool>* cancel, const std::span<const campaign::MpExtraSeat> added) {
    using Result = core::Result<EntryCampaign>;
    const core::gc_load::Scope scope("entry.prepare");
    if (!ensure()) return unavailable<EntryCampaign>(load_error());
    if (offer.domain != net::galactic_setup_domain) return resume_refusal<EntryCampaign>("not_a_campaign_match");
    if (auto valid = net::validate_galactic_offer(offer); !valid) return Result::failure(valid.error());
    if (auto other = net::validate_online_build(offer.identity.build, std::string(core::build_identity())); !other) return Result::failure(other.error());
    auto decoded = net::decode_galactic_setup(offer.setup);
    if (!decoded) return Result::failure(decoded.error());
    const auto& payload = decoded.value();
    auto parsed = checkpoint::parse_checkpoint(base);
    if (!parsed) return Result::failure(parsed.error());
    auto inspected = checkpoint::inspect_game_resume(parsed.value());
    if (!inspected) return Result::failure(inspected.error());
    const auto& saved = inspected.value();
    if (saved.completed_tick < payload.initial_tick) return resume_refusal<EntryCampaign>("base_older_than_the_match");
    const auto stopped = [cancel] { return cancel && cancel->load(std::memory_order_acquire); };

    auto start = saved; start.state_digest = payload.roster.tick_zero;
    auto planned = campaign::plan_mp_restore_identity(local_, payload.roster, terms_for(offer.seed, payload.command_quota, payload.byte_quota),
        base, start, cancel);
    if (!planned) return Result::failure(planned.error());
    auto agreement = std::make_shared<campaign::MpAgreement>(std::move(planned).value());
    if (payload.start == net::GalacticStart::checkpoint) bind_resume_identity(*agreement, payload);
    if (auto different = sim::describe_mismatch(offer.identity, {std::string(core::build_identity()), agreement->content}))
        return Result::failure(std::move(*different));
    if (stopped()) return resume_refusal<EntryCampaign>("restore_cancelled");

    if (!local_.restore_session) return resume_refusal<EntryCampaign>("fresh_restore_services_unavailable");
    auto restored = local_.restore_session(*agreement->plan, payload.roster.difficulty, base);
    if (!restored) return Result::failure(restored.error());
    agreement->session = std::move(restored.value().session);
    agreement->runtime_services = std::move(restored.value().runtime_services);
    agreement->load_notes = std::move(restored.value().load_notes);
    if (!agreement->session || agreement->session->completed_tick() != saved.completed_tick
        || agreement->session->state_sha256() != digest_hex(saved.state_digest))
        return resume_refusal<EntryCampaign>("restored_state_hash_mismatch");
    agreement->session->set_manual_ability_players(sim::galactic::manual_ability_players(payload.roster)); // AB-45: as on the peers that play
    if (stopped()) return resume_refusal<EntryCampaign>("restore_cancelled");

    // A match that began from a save: its first base is the saved file itself, which does not hold the players who joined it yet.
    const bool first_base = payload.start == net::GalacticStart::checkpoint && saved.completed_tick == payload.initial_tick;
    agreement->resume.reset();
    if (first_base) {
        agreement->resume = saved;
        if (auto admitted = campaign::admit_mp_extra_seats(*agreement->session, extra_seat_plan(saved, payload.extra_seats, offer.seats)); !admitted)
            return Result::failure(admitted.error());
    }
    // By seat id: a row before it may be empty, or belong to somebody who is still on the way in.
    std::vector<sim::galactic::PlayerId> missing;
    std::vector<sim::SeatId> missing_seats;
    for (const auto& extra : added) {
        const auto there = agreement->session->galaxy().seats();
        if (std::any_of(there.begin(), there.end(), [&](const auto& row) { return row.seat_id == extra.seat; })) continue;
        missing.push_back(extra.player); missing_seats.push_back(extra.seat);
    }
    if (auto admitted = agreement->session->admit_human_seats(missing, missing_seats); !admitted) return Result::failure(admitted.error());
    const auto held = agreement->session->galaxy().seats();
    const auto seat = std::find_if(held.begin(), held.end(), [&](const auto& row) { return row.seat_id == own; });
    if (seat == held.end() || seat->kind != sim::SeatKind::human) return resume_refusal<EntryCampaign>("unknown_saved_human_seat");
    const campaign::MpExtraSeat back{seat->player, own, true, false};
    if (auto admitted = campaign::admit_mp_extra_seats(*agreement->session, std::span(&back, 1)); !admitted) return Result::failure(admitted.error());
    if (auto problem = campaign::mp_seat_view_problem(*agreement->plan, *agreement->session, own); !problem.empty())
        return resume_refusal<EntryCampaign>("seat_view_unavailable: " + problem);

    EntryCampaign entry;
    entry.base_tick = saved.completed_tick; entry.seat_names = saved.seat_names;
    auto& options = entry.options;
    const auto& roster = payload.roster;
    const auto seats = agreement->session->galaxy().seats();
    options.campaign = roster.campaign; options.difficulty = roster.difficulty; options.input_delay = offer.input_delay; options.seed = offer.seed;
    options.custom = roster.custom; options.credits = roster.credits; options.starting_tech = roster.starting_tech;
    options.maximum_tech = roster.maximum_tech; options.allow_heroes = roster.allow_heroes; options.vote_timeout = roster.vote_timeout_seconds;
    options.cheats_permitted = roster.cheats_permitted; options.pending_retreat = roster.pending_retreat;
    options.untagged_story_events = roster.untagged_story_events;
    options.space_fleet_grouping = roster.space_fleet_grouping;
    for (const auto& player : roster.players)
        options.rows.push_back({player.player, player.faction_id, player.flags, player.faction,
            std::any_of(seats.begin(), seats.end(), [&](const auto& row) { return row.player == player.player && row.kind == sim::SeatKind::human; }),
            player.dropout});
    entry.agreement = agreement;
    { const std::lock_guard lock(mutex_); agreement_ = std::move(agreement); nonce_bound_agreement_ = false; }
    return Result::success(std::move(entry));
}
std::string GalacticLobbyBackend::difficulty_level(const net::GalacticLobbyOptions& options) const {
    const auto* found = campaign::find_mp_lobby_campaign(campaigns(), options.campaign);
    const auto level = found ? sim::galactic::lobby_difficulty_level(*found, options.difficulty) : std::nullopt;
    return !level ? std::string{} : *level == 0 ? "easy" : *level == 2 ? "hard" : "normal";
}
std::uint64_t GalacticLobbyBackend::initial_tick() const noexcept {
    return resume_ && resume_->agreement->resume ? resume_->agreement->resume->completed_tick : 0;
}
std::map<sim::SeatId, std::uint64_t> GalacticLobbyBackend::producer_sequences() const {
    return resume_ && resume_->agreement->resume ? resume_->agreement->resume->producer_sequences : std::map<sim::SeatId, std::uint64_t>{};
}
core::Result<GalacticLobbyBackend::PreparedCheckpoint> GalacticLobbyBackend::prepare_checkpoint(const net::LobbySnapshot& snapshot,
    sim::galactic::MpRoster roster, std::vector<net::SetupSeat> bindings,
    std::shared_ptr<const std::vector<std::uint8_t>> bytes, std::uint64_t epoch, const std::atomic<bool>* cancel,
    OfferSink on_offer, DisplayText display) const {
    // The host's Cancel restore stops the work at these phase boundaries: before parsing, after parsing, after the metadata, after the
    // restore itself (restore_mp_agreement also checks between its own phases), and before the offer is built (#7858).
    const auto stopped = [cancel] { return cancel && cancel->load(std::memory_order_acquire); };
    const auto cancelled = [] { return resume_refusal<PreparedCheckpoint>("restore_cancelled"); };
    if (!ensure()) return unavailable<PreparedCheckpoint>(load_error());
    if (snapshot.phase != net::LobbyPhase::staging || snapshot.host != 0 || !epoch
        || !bytes || bytes->empty() || bytes->size() > net::save_transfer_limit)
        return resume_refusal<PreparedCheckpoint>("invalid_selection_or_stale_epoch");
    auto options = net::decode_galactic_lobby_game(snapshot.game);
    if (!options) return core::Result<PreparedCheckpoint>::failure(options.error());
    const auto terms = terms_for(options.value().seed, local_.command_quota, local_.byte_quota);
    if (stopped()) return cancelled();
    restore_step_->store(1, std::memory_order_release);
    std::optional<core::gc_load::Scope> parse_scope(std::in_place, "restore.host.parse_and_inspect");
    auto parsed = checkpoint::parse_checkpoint(*bytes);
    if (!parsed) return core::Result<PreparedCheckpoint>::failure(parsed.error());
    if (stopped()) return cancelled();
    auto metadata_result = checkpoint::inspect_game_resume(parsed.value());
    parse_scope.reset();
    if (!metadata_result) return core::Result<PreparedCheckpoint>::failure(metadata_result.error());
    if (stopped()) return cancelled();

    // A peer the host marked "join <faction>" (saved seat 0, the faction in `player`) is a human joining the loaded save:
    // its seat id comes from the saved seat table, never from the viewer (#7869).
    // A peer mapped to a departed (inactive) saved human seat takes that seat back (#7876).
    std::vector<net::GalacticExtraSeat> extras;
    for (const auto& binding : bindings) {
        const auto saved = std::find_if(metadata_result.value().seats.begin(), metadata_result.value().seats.end(),
            [&](const auto& row) { return row.seat_id == binding.seat; });
        if (binding.seat.value == 0) extras.push_back({binding.peer, binding.player, false});
        else if (saved != metadata_result.value().seats.end() && saved->kind == sim::SeatKind::human && !saved->active)
            extras.push_back({binding.peer, binding.player, true});
    }
    const auto extra_plan = extra_seat_plan(metadata_result.value(), extras, bindings);
    for (std::size_t i = 0; i < extras.size(); ++i) {
        if (extras[i].peer >= bindings.size()) return resume_refusal<PreparedCheckpoint>("peer_mapping_mismatch");
        bindings[extras[i].peer].seat = extra_plan[i].seat;
    }
    // AB-45: a resumed game takes this room's preferences, not the save's: a faction's first seat decides.
    {
        std::set<sim::galactic::PlayerId> held;
        for (auto& player : roster.players) player.manual_abilities = false;
        for (std::size_t i = 0; i < bindings.size() && i < snapshot.seats.size(); ++i) {
            if (!held.insert(bindings[i].player).second) continue;
            for (auto& player : roster.players)
                if (player.player == bindings[i].player) player.manual_abilities = !snapshot.seats[i].selection.autofire;
        }
    }
    // The manifest of an agreement (restored, or only planned): everything the guests are told, none of it the session itself.
    const auto build_manifest = [&](campaign::MpAgreement& agreement) -> core::Result<net::SaveManifest> {
        const auto& metadata = *agreement.resume;
        net::SaveManifest manifest; manifest.epoch = epoch; manifest.byte_length = bytes->size();
        for (const auto& seat : snapshot.seats) manifest.peers.push_back(seat.peer);
        manifest.offer.domain = net::galactic_setup_domain; manifest.offer.seed = options.value().seed;
        manifest.offer.input_delay = options.value().input_delay; manifest.offer.final_tick_count = final_tick_count();
        manifest.offer.seats = bindings;
        if (auto bound = saved_bindings(metadata, manifest, snapshot, extras); !bound)
            return core::Result<net::SaveManifest>::failure(bound.error());
        net::GalacticSetupPayload payload; payload.roster = roster; payload.roster.tick_zero = metadata.state_digest;
        payload.extra_seats = extras;
        payload.start = net::GalacticStart::checkpoint; payload.initial_tick = metadata.completed_tick;
        payload.checkpoint_digest = core::sha256(*bytes); payload.state_digest = metadata.state_digest;
        payload.frontier_digest = metadata.frontier_digest; payload.terms_digest = resume_terms(manifest, snapshot);
        auto encoded = net::encode_galactic_setup(payload);
        if (!encoded) return core::Result<net::SaveManifest>::failure(encoded.error());
        manifest.offer.setup = std::move(encoded).value();
        bind_resume_identity(agreement, payload);
        manifest.offer.identity = {std::string(core::build_identity()), agreement.content};
        if (auto valid = net::validate_galactic_offer(manifest.offer); !valid)
            return core::Result<net::SaveManifest>::failure(valid.error());
        return core::Result<net::SaveManifest>::success(std::move(manifest));
    };
    restore_step_->store(2, std::memory_order_release);
    // #8912: with a sink, the offer goes out before the restore: the guests restore while this host does.
    std::optional<net::SaveManifest> early;
    if (on_offer) {
        const core::gc_load::Scope identity_scope("restore.host.identity_and_offer");
        auto planned = campaign::plan_mp_restore_identity(local_, roster, terms, *bytes, metadata_result.value(), cancel);
        if (!planned) return core::Result<PreparedCheckpoint>::failure(planned.error());
        auto manifest = build_manifest(planned.value());
        if (!manifest) return core::Result<PreparedCheckpoint>::failure(manifest.error());
        manifest.value().description = net::sanitize_lan_menu_text(display.description, net::save_description_limit);
        manifest.value().date = net::sanitize_lan_menu_text(display.date, net::save_date_limit);
        early = manifest.value();
        on_offer(EarlyOffer{std::move(manifest).value(), snapshot, bytes});
        if (stopped()) return cancelled();
    }
    restore_step_->store(3, std::memory_order_release);
    std::optional<core::gc_load::Scope> agreement_scope(std::in_place, "restore.host.restore_mp_agreement");
    auto restored = campaign::restore_mp_agreement(local_, roster, terms, *bytes, metadata_result.value(), cancel, extra_plan);
    agreement_scope.reset();
    restore_step_->store(4, std::memory_order_release);
    if (!restored) return core::Result<PreparedCheckpoint>::failure(restored.error());
    if (stopped()) return cancelled();
    const core::gc_load::Scope offer_scope("restore.host.offer_and_hash");
    auto agreement = std::make_shared<campaign::MpAgreement>(std::move(restored).value());
    auto built = build_manifest(*agreement);
    if (!built) return core::Result<PreparedCheckpoint>::failure(built.error());
    auto manifest = std::move(built).value();
    manifest.description = net::sanitize_lan_menu_text(display.description, net::save_description_limit);
    manifest.date = net::sanitize_lan_menu_text(display.date, net::save_date_limit);
    if (auto open = bound_seats_open(*agreement, manifest.offer.seats); !open) return core::Result<PreparedCheckpoint>::failure(open.error());
    // The early offer was only a plan: the restore has to give exactly what the guests were told.
    if (early && (!same_preparation_inputs(early->offer, manifest.offer) || sim::describe_mismatch(early->offer.identity, manifest.offer.identity)))
        return resume_refusal<PreparedCheckpoint>("restored_offer_differs_from_early_offer");
    const auto hash = agreement->session->state_sha256();
    return core::Result<PreparedCheckpoint>::success(PreparedCheckpoint{
        std::move(manifest), snapshot, std::move(agreement), std::move(bytes), hash});
}
void GalacticLobbyBackend::stage_early_offer(EarlyOffer offer) {
    const std::lock_guard lock(mutex_);
    early_ = std::move(offer);
}
void GalacticLobbyBackend::abandon_early_offer(std::string cause) {
    { const std::lock_guard lock(mutex_); early_.reset(); }
    // #9659: a restore that ended in a refusal tells the guests the cause (the seat, faction and rows), not a bare selection_cleared:
    // a guest holds the host's reason as its own refusal and logs the same seat the host does.
    // The epoch the guests were offered is used up: a new Apply must get a higher one, or the transfer refuses it as stale (#8950).
    if (early_selected_epoch_) {
        cancel_transfer_ = true; cancel_cause_ = std::move(cause);
        selection_epoch_ = std::max(selection_epoch_, early_selected_epoch_); early_selected_epoch_ = 0;
    }
}
core::Result<checkpoint::RecoveredCheckpoint> GalacticLobbyBackend::recover_checkpoint_history(std::uint64_t seed,
    sim::galactic::MpRoster roster, std::shared_ptr<const std::vector<std::uint8_t>> bytes) const {
    if (!ensure()) return unavailable<checkpoint::RecoveredCheckpoint>(load_error());
    if (!bytes || bytes->empty() || bytes->size() > net::save_transfer_limit)
        return resume_refusal<checkpoint::RecoveredCheckpoint>("invalid_selection_or_stale_epoch");
    return campaign::recover_mp_history(local_, roster, terms_for(seed, local_.command_quota, local_.byte_quota), *bytes);
}
core::Result<void> GalacticLobbyBackend::commit_checkpoint(PreparedCheckpoint prepared, const net::LobbySnapshot& current) {
    // #7878: only a real room change (players, seats, game settings) voids a prepared restore; the revision, readiness and
    // the host's display-only mod description move while a long restore runs without changing anything it was built from.
    if (current.phase != net::LobbyPhase::staging || !same_resume_room(prepared.snapshot, current)
        || prepared.manifest.epoch <= selection_epoch_)
        return resume_refusal<void>("invalid_selection_or_stale_epoch");
    selection_epoch_ = prepared.manifest.epoch;
    const auto epoch = prepared.manifest.epoch;
    resume_ = std::move(prepared);
    { const std::lock_guard lock(preparation_mutex_); preparation_.reset(); }
    // #8912: the transfer started from the early offer waits for this host; it is agreed once the guests have restored too.
    { const std::lock_guard lock(mutex_); early_.reset(); }
    if (early_selected_epoch_ == epoch) transfer_->host_restored(last_pump_ms_);
    return core::Result<void>::success();
}
bool GalacticLobbyBackend::same_checkpoint_room(const net::LobbySnapshot& left, const net::LobbySnapshot& right) {
    return same_resume_room(left, right);
}
std::string GalacticLobbyBackend::describe_checkpoint_room_change(const net::LobbySnapshot& before, const net::LobbySnapshot& after) {
    if (same_resume_room(before, after)) return {};
    const auto named = [](const net::LobbySeat& seat) { return seat.selection.name.empty() ? std::string("A player") : seat.selection.name; };
    const auto holds = [](const net::LobbySnapshot& room, const net::PeerIndex peer) {
        return std::any_of(room.seats.begin(), room.seats.end(), [&](const auto& seat) { return seat.peer == peer; });
    };
    std::string text;
    for (const auto& seat : after.seats)
        if (!holds(before, seat.peer)) text += (text.empty() ? "" : " ") + named(seat) + " joined the room.";
    for (const auto& seat : before.seats)
        if (!holds(after, seat.peer)) text += (text.empty() ? "" : " ") + named(seat) + " left the room.";
    if (!text.empty()) return text;
    if (before.room != after.room) return "The room was reopened.";
    if (before.host != after.host) return "The host changed.";
    if (before.game != after.game) return "The campaign settings changed.";
    for (const auto& seat : after.seats)
        for (const auto& previous : before.seats)
            if (previous.peer == seat.peer && previous.selection.autofire != seat.selection.autofire)
                return named(seat) + " changed their autofire setting.";
    return "A player changed seat.";
}
core::Result<void> GalacticLobbyBackend::select_checkpoint(const net::LobbySnapshot& snapshot,
    sim::galactic::MpRoster roster, std::vector<net::SetupSeat> bindings,
    std::shared_ptr<const std::vector<std::uint8_t>> bytes, std::uint64_t epoch) {
    if (epoch <= selection_epoch_) return resume_refusal<void>("invalid_selection_or_stale_epoch");
    auto prepared = prepare_checkpoint(snapshot, std::move(roster), std::move(bindings), std::move(bytes), epoch);
    if (!prepared) return core::Result<void>::failure(prepared.error());
    return commit_checkpoint(std::move(prepared).value(), snapshot);
}
std::optional<GalacticLobbyBackend::CheckpointView> GalacticLobbyBackend::checkpoint_view() const {
    const auto transferred = transfer_->manifest();
    const auto* manifest = resume_ ? &resume_->manifest : transferred.get();
    if (!manifest) return std::nullopt;
    auto payload = net::decode_galactic_setup(manifest->offer.setup);
    if (!payload) return std::nullopt;
    const auto tick = payload.value().initial_tick;
    auto roster = std::move(payload).value().roster;
    if (resume_ && resume_->agreement->resume) roster.seats = resume_->agreement->resume->seats;
    return CheckpointView{std::move(roster), tick,
        manifest->offer.seats, manifest->peers};
}
void GalacticLobbyBackend::clear_checkpoint(std::string cause) {
    resume_.reset(); abandon_restore_job(); cancel_transfer_ = true; cancel_cause_ = std::move(cause); ++selection_epoch_;
    early_selected_epoch_ = 0;
    { const std::lock_guard lock(mutex_); agreement_.reset(); early_.reset(); }
    { const std::lock_guard lock(preparation_mutex_); preparation_.reset(); }
}
void GalacticLobbyBackend::enter_room(const std::string& room) {
    if (room.empty() || room == room_) return;
    const bool first = room_.empty();
    room_ = room;
    if (first) return;   // the first room only gives the epochs their owner; whatever was selected before it belongs to it
    trace_checkpoint("new-room", "epoch_was=" + std::to_string(selection_epoch_) + " high_epoch_was=" + std::to_string(transfer_->view().epoch));
    resume_.reset(); abandon_restore_job(); cancel_transfer_ = false; cancel_cause_.clear();
    selection_epoch_ = 0; early_selected_epoch_ = 0;
    transfer_->new_room();
    { const std::lock_guard lock(mutex_); agreement_.reset(); early_.reset(); }
    { const std::lock_guard lock(preparation_mutex_); preparation_.reset(); }
}
core::Result<std::vector<net::SetupSeat>> GalacticLobbyBackend::bind_setup_seats(const net::LobbySnapshot& snapshot,
    const std::vector<net::SetupSeat>& ordinary) const {
    using Result = core::Result<std::vector<net::SetupSeat>>;
    if (!resume_) return Result::success(ordinary);
    const auto resumed = net::decode_galactic_setup(resume_->manifest.offer.setup);
    if (!resumed) return Result::failure(resumed.error());
    if (auto valid = saved_bindings(*resume_->agreement->resume, resume_->manifest, snapshot, resumed.value().extra_seats); !valid)
        return Result::failure(valid.error());
    if (!same_resume_room(resume_->snapshot, snapshot)) return resume_refusal<std::vector<net::SetupSeat>>("selection_or_membership_changed");
    return Result::success(resume_->manifest.offer.seats);
}
core::Result<void> GalacticLobbyBackend::restore_transfer(const net::SaveManifest& manifest,
    const net::LobbySnapshot& snapshot, std::span<const std::uint8_t> bytes) {
    if (!ensure()) return unavailable<void>(load_error());
    auto payload = net::decode_galactic_setup(manifest.offer.setup);
    if (!payload) return core::Result<void>::failure(payload.error());
    if (manifest.offer.identity.build != core::build_identity()) return resume_refusal<void>("build_identity_mismatch");
    if (resume_terms(manifest, snapshot) != payload.value().terms_digest || core::sha256(bytes) != payload.value().checkpoint_digest)
        return resume_refusal<void>("selection_mapping_or_file_digest_mismatch");
    if (resume_ && resume_->manifest.epoch == manifest.epoch && same_preparation_inputs(resume_->manifest.offer, manifest.offer)
        && resume_->hash == resume_->agreement->session->state_sha256()) return core::Result<void>::success();
    auto parsed = checkpoint::parse_checkpoint(bytes);
    if (!parsed) return core::Result<void>::failure(parsed.error());
    auto metadata_result = checkpoint::inspect_game_resume(parsed.value());
    if (!metadata_result) return core::Result<void>::failure(metadata_result.error());
    auto agreement = campaign::restore_mp_agreement(local_, payload.value().roster,
        terms_for(manifest.offer.seed, payload.value().command_quota, payload.value().byte_quota), bytes, metadata_result.value(), nullptr,
        extra_seat_plan(metadata_result.value(), payload.value().extra_seats, manifest.offer.seats));
    if (!agreement) return core::Result<void>::failure(agreement.error());
    const auto& metadata = *agreement.value().resume;
    if (metadata.completed_tick != payload.value().initial_tick || metadata.state_digest != payload.value().state_digest
        || metadata.frontier_digest != payload.value().frontier_digest) return resume_refusal<void>("restored_hash_or_frontier_mismatch");
    if (auto bound = saved_bindings(metadata, manifest, snapshot, payload.value().extra_seats); !bound) return bound;
    bind_resume_identity(agreement.value(), payload.value());
    const sim::MatchAgreement identity{std::string(core::build_identity()), agreement.value().content};
    if (auto mismatch = sim::describe_mismatch(manifest.offer.identity, identity)) return core::Result<void>::failure(*mismatch);
    if (auto open = bound_seats_open(agreement.value(), manifest.offer.seats); !open) return open;
    auto owner = std::make_shared<campaign::MpAgreement>(std::move(agreement).value());
    const auto hash = owner->session->state_sha256();
    resume_ = ResumeSelection{manifest, snapshot, std::move(owner), {}, hash}; selection_epoch_ = manifest.epoch;
    return core::Result<void>::success();
}
// One guest restore: the inputs it owns, the thread's result, and the epoch it was started for.
struct GalacticLobbyBackend::RestoreJob {
    std::uint64_t epoch{};
    GalacticLobbyContent content;       // keeps the loaded data and types alive for the worker
    campaign::MpLocalContent local;     // the worker's own copy of the backend's local content (its raw data/types point into `content`)
    net::SaveManifest manifest;
    net::GalacticSetupPayload payload;
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    std::chrono::steady_clock::time_point started{std::chrono::steady_clock::now()};
    std::atomic<bool> done{};
    std::atomic<bool> cancel{};   // set when the restore is abandoned: the worker stops at its next phase boundary
    std::optional<core::Result<campaign::MpAgreement>> result; // written once by the worker before `done`
};
std::optional<std::chrono::steady_clock::duration> GalacticLobbyBackend::restore_elapsed() const {
    if (!restore_job_ || restore_job_->done.load(std::memory_order_acquire)) return std::nullopt;
    return std::chrono::steady_clock::now() - restore_job_->started;
}
bool GalacticLobbyBackend::restore_finishing() const {
    return cancelled_restore_job_ && !cancelled_restore_job_->done.load(std::memory_order_acquire);
}
void GalacticLobbyBackend::abandon_restore_job() {
    if (!restore_job_) return;
    if (!restore_job_->done.load(std::memory_order_acquire)) {
        restore_job_->cancel.store(true, std::memory_order_release);
        cancelled_restore_job_ = std::move(restore_job_);
    }
    restore_job_.reset();
}
void GalacticLobbyBackend::launch_restore_thread(std::function<void()> work) {
    std::thread(std::move(work)).detach();
}
core::Result<bool> GalacticLobbyBackend::restore_transfer_async(const net::SaveManifest& manifest,
    std::shared_ptr<const std::vector<std::uint8_t>> bytes) {
    using Result = core::Result<bool>;
    if (!pumping_snapshot_) return core::Result<bool>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "checkpoint: no_room_snapshot"));
    const auto& snapshot = *pumping_snapshot_;
    if (restore_job_ && restore_job_->epoch != manifest.epoch) abandon_restore_job(); // a newer selection: the old result is dropped
    if (!restore_job_) {
        if (restore_finishing()) return Result::success(false);   // the cancelled worker is still ending: wait, never two restores at once
        if (!ensure()) return Result::failure(unavailable<void>(load_error()).error());
        auto payload = net::decode_galactic_setup(manifest.offer.setup);
        if (!payload) return Result::failure(payload.error());
        if (manifest.offer.identity.build != core::build_identity()) return Result::failure(resume_refusal<void>("build_identity_mismatch").error());
        if (resume_terms(manifest, snapshot) != payload.value().terms_digest)
            return Result::failure(resume_refusal<void>("selection_mapping_or_file_digest_mismatch").error());
        if (resume_ && resume_->manifest.epoch == manifest.epoch && same_preparation_inputs(resume_->manifest.offer, manifest.offer)
            && resume_->hash == resume_->agreement->session->state_sha256()) return Result::success(true);
        auto job = std::make_shared<RestoreJob>();
        job->epoch = manifest.epoch; job->content = content_; job->manifest = manifest;
        job->payload = std::move(payload).value(); job->bytes = std::move(bytes);
        job->local = local_; // a backend built straight from MpLocalContent has no shared data/types: its raw pointers stay as they are
        restore_job_ = job;
        try {
            restore_step_->store(1, std::memory_order_release);
            launch_restore_thread_([job, step = restore_step_] {
                core::gc_load::trace.begin("mp_restore_guest"); // ignored while another load trace runs; finished in log_checkpoint_transfer
                const core::gc_load::Scope scope("lobby.guest_restore");
                const auto restored = [&]() -> core::Result<campaign::MpAgreement> {
                    try {
                        const auto& file = *job->bytes;
                        std::optional<core::gc_load::Scope> digest_scope(std::in_place, "restore.guest.digest_parse_inspect");
                        if (core::sha256(file) != job->payload.checkpoint_digest)
                            return resume_refusal<campaign::MpAgreement>("selection_mapping_or_file_digest_mismatch");
                        const auto stopped = [&] { return job->cancel.load(std::memory_order_acquire); };
                        if (stopped()) return resume_refusal<campaign::MpAgreement>("restore_cancelled");
                        step->store(2, std::memory_order_release);
                        auto parsed = checkpoint::parse_checkpoint(file);
                        if (!parsed) return core::Result<campaign::MpAgreement>::failure(parsed.error());
                        if (stopped()) return resume_refusal<campaign::MpAgreement>("restore_cancelled");
                        auto metadata = checkpoint::inspect_game_resume(parsed.value());
                        digest_scope.reset();
                        if (!metadata) return core::Result<campaign::MpAgreement>::failure(metadata.error());
                        if (stopped()) return resume_refusal<campaign::MpAgreement>("restore_cancelled");
                        step->store(3, std::memory_order_release);
                        const core::gc_load::Scope agreement_scope("restore.guest.restore_mp_agreement");
                        return campaign::restore_mp_agreement(job->local, job->payload.roster,
                            terms_for(job->manifest.offer.seed, job->payload.command_quota, job->payload.byte_quota), file, metadata.value(),
                            &job->cancel, extra_seat_plan(metadata.value(), job->payload.extra_seats, job->manifest.offer.seats));
                    } catch (const std::exception& failure) {
                        return resume_refusal<campaign::MpAgreement>(std::string("restore_failed: ") + failure.what());
                    } catch (...) {
                        return resume_refusal<campaign::MpAgreement>("restore_failed");
                    }
                };
                job->result.emplace(restored());
                step->store(restore_steps, std::memory_order_release);
                job->done.store(true, std::memory_order_release);
            });
        } catch (const std::system_error&) {
            restore_job_.reset();
            restore_step_->store(0, std::memory_order_release);
            return resume_refusal<bool>("restore_worker_unavailable");
        }
        return Result::success(false);
    }
    if (!restore_job_->done.load(std::memory_order_acquire)) return Result::success(false);
    auto job = std::move(restore_job_);
    restore_job_.reset();
    auto result = std::move(*job->result);
    if (!result) return Result::failure(result.error());
    auto agreement = std::move(result).value();
    const auto& payload = job->payload;
    // The room may have changed while the worker ran: the mapping the digest names is checked again against this room.
    if (resume_terms(manifest, snapshot) != payload.terms_digest)
        return Result::failure(resume_refusal<void>("selection_mapping_or_file_digest_mismatch").error());
    if (!agreement.resume) return Result::failure(resume_refusal<void>("restored_metadata_missing").error());
    const auto& metadata = *agreement.resume;
    if (metadata.completed_tick != payload.initial_tick || metadata.state_digest != payload.state_digest
        || metadata.frontier_digest != payload.frontier_digest)
        return Result::failure(resume_refusal<void>("restored_hash_or_frontier_mismatch").error());
    if (auto bound = saved_bindings(metadata, manifest, snapshot, payload.extra_seats); !bound) return Result::failure(bound.error());
    bind_resume_identity(agreement, payload);
    const sim::MatchAgreement identity{std::string(core::build_identity()), agreement.content};
    if (auto mismatch = sim::describe_mismatch(manifest.offer.identity, identity)) return Result::failure(*mismatch);
    if (auto open = bound_seats_open(agreement, manifest.offer.seats); !open) return Result::failure(open.error());
    auto owner = std::make_shared<campaign::MpAgreement>(std::move(agreement));
    const auto hash = owner->session->state_sha256();
    resume_ = ResumeSelection{manifest, snapshot, std::move(owner), {}, hash}; selection_epoch_ = manifest.epoch;
    return Result::success(true);
}
void GalacticLobbyBackend::set_checkpoint_trace(net::GalacticCheckpointTransfer::Trace trace) {
    checkpoint_trace_ = trace;
    transfer_->set_trace(std::move(trace));
}
void GalacticLobbyBackend::pump_transfer(net::MessageTransport& transport, const net::LobbySnapshot& snapshot, std::uint64_t now) {
    struct Pumping {
        GalacticLobbyBackend& owner;
        Pumping(GalacticLobbyBackend& backend, const net::LobbySnapshot& room) : owner(backend) { owner.pumping_snapshot_ = &room; }
        ~Pumping() { owner.pumping_snapshot_ = nullptr; }
    } pumping(*this, snapshot);
    enter_room(snapshot.room);
    if (const auto cleared = transfer_->take_cleared_epoch(); cleared && (!resume_ || resume_->manifest.epoch <= *cleared)) {
        resume_.reset();
        if (restore_job_ && restore_job_->epoch <= *cleared) abandon_restore_job();
        ++selection_epoch_;
        const std::lock_guard lock(mutex_); agreement_.reset();
    }
    last_pump_ms_ = now;
    if (!progress_installed_) {
        progress_installed_ = true;
        transfer_->set_restore_progress([step = restore_step_] {
            return std::pair<std::uint32_t, std::uint32_t>{step->load(std::memory_order_acquire), restore_steps};
        });
    }
    if (cancel_transfer_) {
        trace_checkpoint("cancel", "now=" + std::to_string(now) + " reason=" + (cancel_cause_.empty() ? std::string("selection_cleared") : cancel_cause_.substr(0, 160)));
        transfer_->cancel(transport, cancel_cause_.empty() ? std::string("selection_cleared") : cancel_cause_);
        transfer_->reset(); abandon_restore_job(); cancel_transfer_ = false; cancel_cause_.clear();
    }
    // #8912: a restore in progress has already told us what it will produce; send the file to every guest now.
    {
        std::optional<EarlyOffer> early;
        { const std::lock_guard lock(mutex_); if (early_ && early_->manifest.epoch != early_selected_epoch_) early = early_; }
        if (early && early->manifest.epoch <= selection_epoch_) {
            // Cancelled or replaced while it was being made: nobody asked for this transfer any more.
            { const std::lock_guard lock(mutex_); early_.reset(); }
            early.reset();
        }
        if (early && !resume_) {
            if (!same_resume_room(early->snapshot, snapshot)) {
                transfer_->cancel(transport, "room_changed_during_restore");
                const std::lock_guard lock(mutex_); early_.reset();
            } else {
                trace_checkpoint_once("select-early", std::to_string(early->manifest.epoch),
                    "now=" + std::to_string(now) + " epoch=" + std::to_string(early->manifest.epoch) + " bytes=" + std::to_string(early->bytes->size()));
                auto selected = transfer_->select(transport, early->manifest, early->bytes, {}, now, true);
                if (!selected) {
                    trace_checkpoint_once("select-failed", std::to_string(early->manifest.epoch) + selected.error().message,
                        "now=" + std::to_string(now) + " reason=" + selected.error().message.substr(0, 160));
                    transfer_->cancel(transport, selected.error().message);
                    const std::lock_guard lock(mutex_); early_.reset();
                } else early_selected_epoch_ = early->manifest.epoch;
            }
        }
    }
    if (resume_ && resume_->bytes && transfer_->requested_epoch() != resume_->manifest.epoch) {
        trace_checkpoint_once("select-attempt", std::to_string(resume_->manifest.epoch),
            "now=" + std::to_string(now) + " epoch=" + std::to_string(resume_->manifest.epoch) + " bytes=" + std::to_string(resume_->bytes->size()));
        auto selected = transfer_->select(transport, resume_->manifest, resume_->bytes,
            [this, &snapshot](const auto& manifest, auto bytes) { return restore_transfer(manifest, snapshot, bytes); }, now);
        if (!selected) {
            trace_checkpoint_once("select-failed", std::to_string(resume_->manifest.epoch) + selected.error().message,
                "now=" + std::to_string(now) + " reason=" + selected.error().message.substr(0, 160));
            transfer_->cancel(transport, selected.error().message); return;
        }
    }
    if (resume_ && !same_resume_room(resume_->snapshot, snapshot)) {
        auto binding = bind_setup_seats(snapshot, {});
        if (!binding) {
            trace_checkpoint_once("cancel", std::to_string(resume_->manifest.epoch) + binding.error().message,
                "now=" + std::to_string(now) + " reason=" + binding.error().message.substr(0, 160));
            transfer_->cancel(transport, binding.error().message);
        }
    }
    transfer_->service_restore([this](const auto& manifest, auto bytes) {
        return restore_transfer_async(manifest, std::move(bytes));
    });
    static_cast<void>(transfer_->pump(transport, now));
    // Background refusals arrive without a foreground receive callback.
    if (const auto progress = transfer_->view(); progress.refusal) {
        if (progress.refusal->message == "checkpoint transfer: selection_cleared") {
            resume_.reset(); transfer_->reset(); abandon_restore_job(); ++selection_epoch_;
        }
        const std::lock_guard lock(mutex_); agreement_.reset();
    }
}
void GalacticLobbyBackend::receive_transfer(net::MessageTransport& transport, const net::LobbySnapshot& snapshot,
    const net::Received& received, std::uint64_t now) {
    struct Pumping {
        GalacticLobbyBackend& owner;
        Pumping(GalacticLobbyBackend& backend, const net::LobbySnapshot& room) : owner(backend) { owner.pumping_snapshot_ = &room; }
        ~Pumping() { owner.pumping_snapshot_ = nullptr; }
    } pumping(*this, snapshot);
    enter_room(snapshot.room);
    auto accepted = transfer_->receive_async(transport, received,
        [this](const auto& manifest, auto bytes) { return restore_transfer_async(manifest, std::move(bytes)); }, now);
    if (!accepted)
        trace_checkpoint("receive-failed", "now=" + std::to_string(now) + " from=" + std::to_string(received.from) + " kind="
            + std::to_string(received.frame.empty() ? 0 : received.frame.front()) + " reason=" + accepted.error().message.substr(0, 160));
    // Stale epochs must not cancel the newer selection. Every current-epoch
    // refusal is broadcast by the transfer owner and retained for the UI.
    if (!accepted && transfer_->view().refusal) {
        const auto error = *transfer_->view().refusal;
        if (received.from == snapshot.host && received.frame.front() == net::save_cancel_kind
            && error.message == "checkpoint transfer: selection_cleared") {
            resume_.reset(); transfer_->reset(); abandon_restore_job(); ++selection_epoch_;
        }
        const std::lock_guard lock(mutex_); agreement_.reset();
    }
}
} // namespace eawr::presentation::godot_backend
