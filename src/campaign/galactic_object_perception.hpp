#pragma once

// EvaluatePerception for galactic object and story scripts (#6473, GOL-17). A script may ask any data-authored perception
// equation for a player and a planet. The equations are the mounted data's own (data/xml/ai/perceptualequations); their
// token lookups are answered from the completed world, so the answer does not depend on whether the galactic AI runs, on
// how many workers the step uses, or on any AI lane.

#include "eawr/core/result.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include "../script/foc/ai_equations.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::foc::ai {
class GalacticWorld;
struct GalacticPerceptionSetup;
} // namespace eawr::script::foc::ai

namespace eawr::campaign {

// GOL-17: the AI's own perception code for the lookups the script resolver does not answer itself. It keeps its own
// store, bound on demand to the completed world a script asks about, with no fog and no remembered values, so it shares
// nothing with an AI lane and nothing of it is saved.
class GalacticScriptWorld final {
public:
    explicit GalacticScriptWorld(const script::foc::ai::GalacticPerceptionSetup&);
    ~GalacticScriptWorld();
    GalacticScriptWorld(const GalacticScriptWorld&) = delete;
    GalacticScriptWorld& operator=(const GalacticScriptWorld&) = delete;
    // nullopt: unavailable; `why` is set only when the world itself could not be bound.
    [[nodiscard]] std::optional<script::foc::ai::Real> lookup(const std::shared_ptr<const sim::galactic::GalacticSnapshot>&,
        sim::galactic::PlayerId, std::optional<sim::galactic::PlanetId>, const script::foc::ai::Lookup&,
        const std::vector<script::foc::ai::Binding>&, std::string& why) const;

private:
    std::unique_ptr<script::foc::ai::GalacticWorld> world_;
    mutable std::mutex mutex_;
    mutable std::shared_ptr<const sim::galactic::GalacticSnapshot> bound_;
};

// The script world and the completed snapshot one call reads.
struct GalacticScriptView {
    const GalacticScriptWorld& world;
    std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot;
};

class GalacticObjectPerception final {
public:
    // The perception equations of the mounted files. A file that does not load is named in notes(), never fatal.
    [[nodiscard]] static core::Result<std::shared_ptr<const GalacticObjectPerception>> load(const vfs::Vfs&);
    [[nodiscard]] const std::vector<std::string>& notes() const noexcept { return notes_; }
    [[nodiscard]] std::size_t equation_count() const noexcept { return equations_.size(); }
    // Identity of the loaded equation text, for the content fingerprint of a saved game.
    [[nodiscard]] const std::string& digest() const noexcept { return digest_; }
    // The equation's value for `player` with `target` as the planet under evaluation, read from the completed world.
    // nullopt: no value; `why` then says which equation or lookup could not be answered. `base_income` holds the
    // campaign's normalized authored planet incomes (Variable_Target.BaseIncome); without it that lookup is unanswered.
    // `type_ids` maps an upper-case type name to its original type identity (Variable_Self.HasUnit, WGA-288); without it that
    // lookup is unanswered. `script` answers every other lookup; without it they are unanswered.
    [[nodiscard]] std::optional<script::foc::ai::Real> evaluate(std::string_view name, sim::galactic::PlayerId player,
        std::optional<sim::galactic::PlanetId> target, const sim::galactic::GalacticSnapshot&, std::uint64_t seed,
        std::string& why, std::uint64_t& visited,
        const std::map<sim::galactic::PlanetId, script::foc::ai::Real>* base_income = nullptr,
        const std::map<std::string, sim::galactic::TypeId, std::less<>>* type_ids = nullptr,
        std::uint32_t logical_fps = sim::galactic::galactic_frames_per_second,
        const std::map<sim::galactic::PlanetId, std::string>* planet_types = nullptr,
        const GalacticScriptView* script = nullptr) const;

private:
    script::foc::ai::EquationSet equations_;
    std::vector<std::string> notes_;
    std::string digest_;
};

} // namespace eawr::campaign
