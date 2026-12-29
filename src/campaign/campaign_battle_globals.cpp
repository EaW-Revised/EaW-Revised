#include "campaign_battle_globals.hpp"

#include <algorithm>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace eawr::campaign {
namespace {
using Scalar = script::foc::ai::Engine::GlobalScalar;
std::size_t row_bytes(const std::string& key, const Scalar& scalar) {
    const auto payload = std::visit([](const auto& part) -> std::size_t {
        using T = std::decay_t<decltype(part)>;
        if constexpr (std::is_same_v<T, std::string>) return 9 + part.size();
        else if constexpr (std::is_same_v<T, script::authoritative::GlobalTable>) return 9 + part.encoded.size();
        else if constexpr (std::is_same_v<T, bool>) return 10;
        else return 8;
    }, scalar);
    return 2 * (8 + key.size()) + payload;
}
std::optional<Scalar> scalar_of(const script::authoritative::Value& value) {
    if (const auto* flag = std::get_if<bool>(&value.data)) return Scalar{*flag};
    if (const auto* number = std::get_if<script::numeric::LuaNumber>(&value.data)) return Scalar{*number};
    if (const auto* text = std::get_if<std::string>(&value.data)) return Scalar{*text};
    if (const auto* list = std::get_if<script::authoritative::ValueList>(&value.data))
        if (auto table = script::authoritative::encode_global_table(*list)) return Scalar{std::move(*table)};
    return std::nullopt; // engine objects never enter a registry (L-55)
}
} // namespace

CampaignBattleGlobals::CampaignBattleGlobals(std::shared_ptr<CampaignGlobalStore> store) : store_(std::move(store)) {}

CampaignBattleGlobals::Values CampaignBattleGlobals::seed() const {
    Values out;
    const auto* current = store_->values();
    if (!current) return out;
    battle_.reset(); // a new battle starts from the campaign: whatever an earlier one published without returning is dropped
    for (const auto& [key, scalar] : *current) out.emplace(key, script::foc::ai::Engine::global_value_of(scalar));
    return out;
}

void CampaignBattleGlobals::publish(Values battle) { battle_ = std::move(battle); }

core::Result<void> CampaignBattleGlobals::write_back() {
    if (!battle_) return core::Result<void>::success();
    auto battle = std::move(*battle_);
    battle_.reset();
    const auto* current = store_->values();
    if (!current) {
        core::Diagnostic error; error.code = "EAWR-GCAI-BATTLE-0001";
        error.message = "campaign GlobalValue owner is gone at the battle end";
        return core::Result<void>::failure(std::move(error));
    }
    struct Write { std::string key; std::optional<Scalar> value; long long growth; };
    std::vector<Write> removals, writes;
    for (const auto& [key, scalar] : *current) {
        static_cast<void>(scalar);
        const auto after = battle.find(key);
        if (after == battle.end() || !scalar_of(after->second)) removals.push_back({key, std::nullopt, 0});
    }
    for (const auto& [key, value] : battle) {
        const auto scalar = scalar_of(value);
        if (!scalar) continue;
        const auto now = current->find(key);
        if (now != current->end() && *scalar == now->second) continue;
        const auto before = now == current->end() ? 0LL : static_cast<long long>(row_bytes(key, now->second));
        writes.push_back({key, scalar, static_cast<long long>(row_bytes(key, *scalar)) - before});
    }
    std::stable_sort(writes.begin(), writes.end(), [](const Write& a, const Write& b) { return a.growth < b.growth; });
    script::authoritative::ServiceReport report;
    const auto add = [&](const Write& item) {
        script::authoritative::ScriptCommand write;
        write.sequence = report.commands.size();
        write.verb = std::string(script::authoritative::global_value_command);
        write.arguments = {script::authoritative::Value::text(item.key),
            item.value ? script::foc::ai::Engine::global_value_of(*item.value) : script::authoritative::Value{}};
        report.commands.push_back(std::move(write));
    };
    for (const auto& item : removals) add(item);
    for (const auto& item : writes) add(item);
    if (report.commands.empty()) return core::Result<void>::success();
    store_->commit(report);
    if (!report.load_notes.empty()) store_->notes(report.load_notes);
    return core::Result<void>::success();
}

LateCampaignGlobals::Values LateCampaignGlobals::seed() const { return link_ ? link_->seed() : Values{}; }

void LateCampaignGlobals::publish(Values battle) {
    if (link_) link_->publish(std::move(battle));
    else waiting_ = std::move(battle);
}

void LateCampaignGlobals::bind(std::shared_ptr<script::foc::CampaignGlobals> link) {
    link_ = std::move(link);
    if (!link_ || !waiting_) return;
    link_->publish(std::move(*waiting_));
    waiting_.reset();
}

} // namespace eawr::campaign
