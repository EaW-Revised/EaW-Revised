#pragma once

#include "eawr/core/load_note.hpp"
#include "eawr/core/result.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "../script/foc/ai_engine.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace eawr::campaign {

// The campaign-side registry a battle continues (L-55, #8532): its values, its checked commit and its runtime load notes.
class CampaignGlobalStore {
public:
    using Registry = script::foc::ai::Engine::GlobalValues;
    virtual ~CampaignGlobalStore() = default;
    [[nodiscard]] virtual const Registry* values() const = 0; // null when the owner is gone
    virtual void commit(script::authoritative::ServiceReport&) = 0;
    virtual void notes(std::vector<core::LoadNote>&) = 0;
};

// L-55 (#8532): the campaign's GlobalValue registry as its battles see it, one store per game. A battle starts from the
// campaign's registry and its last published registry replaces the campaign's at the child-ending barrier, as checked writes
// through the same commit as a story service, so the next campaign service reads it.
//
// The final registry a battle publishes was valid in the battle, so the write-back reaches it whatever the quotas: removals
// first, then the writes in rising byte growth, so no step holds more than the final registry or the starting one (a battle that
// deletes Z and sets A at the quota keeps A, and a write that shrinks one row frees room for one that grows another).
class CampaignBattleGlobals final : public script::foc::CampaignGlobals {
public:
    using Registry = CampaignGlobalStore::Registry;
    explicit CampaignBattleGlobals(std::shared_ptr<CampaignGlobalStore> store);
    [[nodiscard]] Values seed() const override;
    void publish(Values battle) override;
    // The battle ended (return or retreat): commit its registry into the campaign's. Nothing was published: nothing changes.
    [[nodiscard]] core::Result<void> write_back();
private:
    std::shared_ptr<CampaignGlobalStore> store_;
    mutable std::optional<Values> battle_; // runtime only: a restored battle publishes again at its restore
};

// #13067: a rejoin or a load restores a running battle before the campaign owner installs its link (the owner state loads
// first, the AI services after). A battle prepared before that publishes here; `bind` hands the last registry published
// until then to the owner's link and forwards everything after it.
class LateCampaignGlobals final : public script::foc::CampaignGlobals {
public:
    [[nodiscard]] Values seed() const override;
    void publish(Values battle) override;
    void bind(std::shared_ptr<script::foc::CampaignGlobals> link);
private:
    std::shared_ptr<script::foc::CampaignGlobals> link_;
    std::optional<Values> waiting_; // runtime only, as the link's own copy
};

} // namespace eawr::campaign
