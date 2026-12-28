#include "eawr/presentation/ui/campaign_setup.hpp"

#include "eawr/presentation/ui/skirmish_setup.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace eawr::presentation::ui {
namespace {

char fold(const char c) noexcept { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

bool same(const std::string_view a, const std::string_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const char x, const char y) {
        return fold(x) == fold(y);
    });
}

// Case-insensitive ordering of two titles (WGP-66).
bool before(const std::string_view a, const std::string_view b) noexcept {
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
                                        [](const char x, const char y) { return fold(x) < fold(y); });
}

} // namespace

std::string_view to_string(const CampaignDifficulty difficulty) noexcept {
    switch (difficulty) {
    case CampaignDifficulty::easy: return "easy";
    case CampaignDifficulty::normal: return "normal";
    case CampaignDifficulty::hard: return "hard";
    }
    return "normal";
}

CampaignSetupModel::CampaignSetupModel(std::vector<CampaignFacts> campaigns, std::vector<FactionFacts> factions,
                                       const CampaignHostSupport support, const CampaignListKind kind)
    : campaigns_(std::move(campaigns)), support_(support), kind_(kind) {
    // WGP-65: listed, not multiplayer, not a tutorial, and the first entry of each set. FES-15: the tutorial picker
    // lists the tutorial sets instead, listed or not.
    const bool tutorial = kind_ == CampaignListKind::tutorial;
    std::vector<std::string> sets;
    for (std::size_t index = 0; index < campaigns_.size(); ++index) {
        const CampaignFacts& entry = campaigns_[index];
        if ((!entry.listed && !tutorial) || entry.multiplayer || entry.tutorial != tutorial) continue;
        // An entry without a set is its own set.
        const std::string& key = entry.campaign_set.empty() ? entry.name : entry.campaign_set;
        if (std::any_of(sets.begin(), sets.end(), [&](const std::string& seen) { return same(seen, key); })) continue;
        sets.push_back(key);
        rows_.push_back({index, entry.title.empty() ? entry.name : entry.title, entry.description});
    }
    // WGP-66: ascending Sort_Order, equal keys by title; a stable sort keeps the data's order beyond that.
    // FES-15: the tutorial picker sorts by title alone.
    std::stable_sort(rows_.begin(), rows_.end(), [&](const CampaignRow& a, const CampaignRow& b) {
        const std::int64_t left = campaigns_[a.campaign].sort_order;
        const std::int64_t right = campaigns_[b.campaign].sort_order;
        if (!tutorial && left != right) return left < right;
        return before(a.title, b.title);
    });
    // WGP-40a: every playable faction, the named ones first in the faction table's own order (nothing sorts the
    // drop-down by name), then the factions without display text in table order. A captionless faction keeps its
    // blank title: retail lists it as a row with no caption, after the named sides.
    for (FactionFacts& faction : factions) {
        if (!faction.playable) continue;
        factions_.push_back({faction.name, faction.title, faction.displayed_tech_adjustment});
    }
    std::stable_partition(factions_.begin(), factions_.end(), [](const FactionChoice& choice) {
        return choice.title.find_first_not_of(" \t\r\n") != std::string::npos;
    });
    all_factions_ = factions_;
    // DEV-52: open on the first offered side (the original opens on the last one, WGP-40).
    if (!factions_.empty()) faction_ = 0;
    select_opening_row();
}

// FES-15: the tutorial picker opens on its first row; the custom list opens with none (WGP-66).
void CampaignSetupModel::select_opening_row() {
    if (kind_ == CampaignListKind::tutorial && !rows_.empty()) select_row(0);
}

void CampaignSetupModel::reset(const std::string_view last_campaign) {
    accepted_.reset(); editing_.reset();
    row_.reset();
    // WGP-66: only the listed entry itself matches, not another faction's entry of the same set.
    for (std::size_t i = 0; i < rows_.size() && !last_campaign.empty(); ++i)
        if (same(campaigns_[rows_[i].campaign].name, last_campaign)) { row_ = i; break; }
    faction_.reset();
    refresh_factions();
    faction_ = factions_.empty() ? std::nullopt : std::optional<std::size_t>(0); // DEV-52
    difficulty_ = CampaignDifficulty::normal;
    refresh_options_visible();
    select_opening_row();
}

void CampaignSetupModel::refresh_factions() {
    // DEV-26: playable means an authored player variant of the selected campaign set.
    // DEV-52: a still-offered side stays selected across a campaign change, else the first offered one.
    const std::string previous = faction_ ? factions_[*faction_].name : std::string{};
    factions_.clear();
    for (const auto& side : all_factions_) {
        if (row_) {
            const auto& listed = campaigns_[rows_[*row_].campaign];
            const auto& set = listed.campaign_set.empty() ? listed.name : listed.campaign_set;
            const bool offered = std::any_of(campaigns_.begin(), campaigns_.end(), [&](const auto& entry) {
                const auto& key = entry.campaign_set.empty() ? entry.name : entry.campaign_set;
                return same(key, set) && same(entry.faction, side.name);
            });
            if (!offered) continue;
        }
        factions_.push_back(side);
    }
    faction_.reset();
    for (std::size_t i = 0; i < factions_.size(); ++i)
        if (same(factions_[i].name, previous)) faction_ = i;
    if (!faction_ && !factions_.empty()) faction_ = 0;
}

void CampaignSetupModel::refresh_options_visible() noexcept {
    // FES-15: a tutorial set never shows the custom-settings button (its dialog has none).
    if (!row_ || kind_ == CampaignListKind::tutorial) { options_visible_ = false; return; }
    if (const CampaignFacts* found = variant()) options_visible_ = found->supports_custom_settings;
}

void CampaignSetupModel::select_row(const std::optional<std::size_t> row) {
    accepted_.reset(); editing_.reset(); // WGP-67
    row_ = row && *row < rows_.size() ? row : std::nullopt;
    refresh_factions();
    refresh_options_visible();
}

const CampaignRow* CampaignSetupModel::selected() const noexcept { return row_ ? &rows_[*row_] : nullptr; }

std::string_view CampaignSetupModel::selected_name() const noexcept {
    return row_ ? std::string_view(campaigns_[rows_[*row_].campaign].name) : std::string_view{};
}

std::string_view CampaignSetupModel::description() const noexcept {
    return row_ ? std::string_view(rows_[*row_].description) : std::string_view{};
}

void CampaignSetupModel::select_faction(const std::optional<std::size_t> faction) {
    accepted_.reset(); editing_.reset(); // WGP-67
    if (faction && *faction < factions_.size()) faction_ = faction;
    refresh_options_visible();
}

bool CampaignSetupModel::difficulty_available(const CampaignDifficulty level) const noexcept {
    return level == CampaignDifficulty::normal || support_.difficulty;
}

std::string CampaignSetupModel::difficulty_reason(const CampaignDifficulty level) const {
    if (difficulty_available(level)) return {};
    return "The galactic mode starts every campaign at the authored normal difficulty; "
           "other levels are not applied yet.";
}

bool CampaignSetupModel::select_difficulty(const CampaignDifficulty level) {
    if (!difficulty_available(level)) return false;
    difficulty_ = level;
    return true;
}

const CampaignFacts* CampaignSetupModel::variant() const noexcept {
    if (!row_) return nullptr;
    const CampaignFacts& listed = campaigns_[rows_[*row_].campaign];
    // FES-15: a tutorial set is played as its listed entry's own side; there is no side to choose.
    if (kind_ == CampaignListKind::tutorial) return &listed;
    if (!faction_) return nullptr;
    const std::string& set = listed.campaign_set.empty() ? listed.name : listed.campaign_set;
    const std::string& faction = factions_[*faction_].name;
    for (const CampaignFacts& entry : campaigns_) {
        const std::string& key = entry.campaign_set.empty() ? entry.name : entry.campaign_set;
        if (same(key, set) && same(entry.faction, faction)) return &entry;
    }
    return nullptr;
}

std::string CampaignSetupModel::start_disabled_reason() const {
    if (variant() != nullptr) return {};
    if (!row_) return "Choose a campaign first.";
    if (kind_ == CampaignListKind::tutorial) return "This tutorial has no playable entry.";
    if (!faction_) return "No playable faction is available.";
    const FactionChoice& side = factions_[*faction_];
    return "This campaign cannot be played as " + (side.title.empty() ? side.name : side.title) + ".";
}

std::optional<CampaignStartRequest> CampaignSetupModel::start_request() const {
    const CampaignFacts* found = variant();
    if (found == nullptr) return std::nullopt;
    CampaignStartRequest request;
    request.kind = CampaignStartRequest::Kind::custom;
    request.campaign = found->name;
    request.faction = kind_ == CampaignListKind::tutorial ? found->faction : factions_[*faction_].name;
    request.difficulty = std::string(to_string(difficulty_));
    request.custom_options = accepted_ && accepted_->custom;
    if (request.custom_options) request.economy = CampaignStartRequest::Economy{
        accepted_->credits, accepted_->starting, accepted_->maximum, accepted_->always_auto_resolve};
    return request;
}

bool CampaignSetupModel::options_available() const noexcept {
    const CampaignFacts* found = variant();
    return kind_ == CampaignListKind::custom && support_.custom_options && found != nullptr && found->supports_custom_settings
        && found->minimum_custom_tech <= found->maximum_custom_tech;
}

std::int64_t CampaignSetupModel::minimum_tech() const noexcept {
    return variant() ? variant()->minimum_custom_tech : 1;
}
std::int64_t CampaignSetupModel::maximum_tech() const noexcept {
    return variant() ? variant()->maximum_custom_tech : 5;
}
CampaignSetupModel::TechOptions CampaignSetupModel::tech_options() const noexcept {
    if (editing_) return *editing_;
    if (accepted_) return *accepted_;
    const auto* found = variant();
    if (!found || !faction_) return {};
    const auto adjustment = factions_[*faction_].displayed_tech_adjustment;
    return {found->starting_tech + adjustment, found->maximum_tech + adjustment, false, found->starting_credits};
}
std::int64_t CampaignSetupModel::minimum_credits() const noexcept {
    return variant() ? variant()->minimum_custom_credits : CampaignFacts{}.minimum_custom_credits;
}
std::int64_t CampaignSetupModel::maximum_credits() const noexcept {
    return variant() ? variant()->maximum_custom_credits : CampaignFacts{}.maximum_custom_credits;
}
std::int64_t CampaignSetupModel::shown_credits() const noexcept {
    return setup_credits_clamp({minimum_credits(), maximum_credits()}, tech_options().credits);
}
double CampaignSetupModel::credits_button_step() const noexcept {
    return setup_credits_button_step({minimum_credits(), maximum_credits()});
}
bool CampaignSetupModel::select_credits(const double value) {
    if (!editing_) return false;
    editing_->credits = setup_credits_edit({minimum_credits(), maximum_credits()}, value);
    editing_->custom = true;
    return true;
}
bool CampaignSetupModel::select_always_auto_resolve(const bool always) {
    if (!editing_) return false;
    editing_->always_auto_resolve = always;
    editing_->custom = true;
    return true;
}
bool CampaignSetupModel::open_options() {
    if (!options_available()) return false;
    editing_ = tech_options();
    // WGP-68/70: opening the page clamps working custom credits; without custom options the authored value stays.
    if (editing_->custom) editing_->credits = shown_credits();
    return true;
}
void CampaignSetupModel::close_options(const bool accept) {
    if (accept && editing_) accepted_ = editing_;
    editing_.reset();
}
void CampaignSetupModel::default_options() {
    if (!editing_) return;
    const auto* found = variant();
    if (!found || !faction_) return;
    const auto adjustment = factions_[*faction_].displayed_tech_adjustment;
    editing_ = TechOptions{found->starting_tech + adjustment, found->maximum_tech + adjustment, false, found->starting_credits};
}
bool CampaignSetupModel::select_starting_tech(const std::int64_t displayed) {
    if (!editing_) return false;
    const auto upper = std::clamp(editing_->maximum, minimum_tech(), maximum_tech());
    editing_->starting = std::clamp(displayed, minimum_tech(), upper);
    editing_->maximum = upper;
    editing_->custom = true;
    return true;
}
bool CampaignSetupModel::select_maximum_tech(const std::int64_t displayed) {
    if (!editing_) return false;
    editing_->starting = std::clamp(editing_->starting, minimum_tech(), maximum_tech());
    editing_->maximum = std::clamp(displayed, editing_->starting, maximum_tech());
    editing_->custom = true;
    return true;
}

std::string CampaignSetupModel::options_disabled_reason() const {
    if (options_available()) return {};
    if (kind_ == CampaignListKind::tutorial) return "A tutorial has no custom options.";
    if (!support_.custom_options)
        return "The galactic mode does not apply custom campaign options (credits, tech levels, auto-resolve) yet.";
    if (variant() == nullptr) return start_disabled_reason();
    return "This campaign does not support custom settings.";
}

std::string tutorial_entry_disabled_reason(const std::size_t listed_rows, const std::string_view problem) {
    if (!problem.empty()) return "The campaign data could not be read: " + std::string(problem);
    if (listed_rows == 0) return "The loaded data lists no tutorial campaign.";
    return {};
}

std::string campaign_entry_disabled_reason(const std::size_t listed_rows, const std::string_view problem) {
    if (!problem.empty()) return "The campaign data could not be read: " + std::string(problem);
    if (listed_rows == 0) return "The loaded data lists no galactic conquest campaign.";
    return {};
}

} // namespace eawr::presentation::ui
