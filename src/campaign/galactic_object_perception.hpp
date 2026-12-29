#pragma once

// EvaluatePerception for galactic object and story scripts (#6473, GOL-17). A script may ask any data-authored perception
// equation for a player and a planet. The equations are the mounted data's own (data/xml/ai/perceptualequations); their
// lookups read the completed world and the calling story's staged values (L-55, GOL-23). They do not depend on whether
// the galactic AI runs, how many workers the step uses, or any AI lane.

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/sim/galactic/ai_funding.hpp"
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

namespace eawr::script::foc {
struct AiContent;
} // namespace eawr::script::foc
namespace eawr::script::foc::ai {
class GalacticWorld;
struct GalacticPerceptionSetup;
} // namespace eawr::script::foc::ai
namespace eawr::script::foc::detail {
struct Host;
struct WorldScriptReads;
} // namespace eawr::script::foc::detail
namespace eawr::script::foc::tactical_ai_detail {
class ScriptEvaluators;
} // namespace eawr::script::foc::tactical_ai_detail

namespace eawr::campaign {

// GOL-17: the AI's own perception code for the lookups the script resolver does not answer itself. It keeps its own
// store, bound on demand to the completed world a script asks about, with no fog and no remembered values, so it shares
// nothing with an AI lane and nothing of it is saved.
class GalacticScriptWorld final {
public:
    explicit GalacticScriptWorld(const script::foc::ai::GalacticPerceptionSetup&);
    // GA-24: where Variable_Self.BudgetAllocation reads each player's budget; without it, or while it answers nothing, the
    // lookup stays unavailable. Scripts run on the world's thread: the reader must answer only what the world may see there.
    using Budgets = std::map<sim::galactic::PlayerId, sim::galactic::funding::Ledger>;
    struct BudgetReader {
        virtual ~BudgetReader() = default;
        [[nodiscard]] virtual std::optional<Budgets> read() const = 0;
    };
    void use_budgets(std::shared_ptr<const BudgetReader>, std::vector<sim::galactic::PlayerId>) const;
    // GOL-22: the mounted script corpus and type table the Script_<Module>.Evaluate lookups run; without them they stay
    // unavailable.
    void use_evaluators(const script::foc::AiContent&, script::ScriptModules modules, bool multiplayer = false) const;
    // GOL-22: the campaign's GlobalValue registry as the world thread may read it.
    struct GlobalReader {
        virtual ~GlobalReader() = default;
        [[nodiscard]] virtual std::optional<script::authoritative::Value> read(const std::string&) const = 0;
    };
    void use_globals(std::shared_ptr<const GlobalReader>) const;
    [[nodiscard]] std::optional<script::authoritative::Value> global_value(const std::string&) const;
    ~GalacticScriptWorld();
    GalacticScriptWorld(const GalacticScriptWorld&) = delete;
    GalacticScriptWorld& operator=(const GalacticScriptWorld&) = delete;
    // nullopt: unavailable; `why` is set only when the world itself could not be bound.
    // `reads` answers what an evaluator script asks back while it runs; a Script_ lookup needs it.
    [[nodiscard]] std::optional<script::foc::ai::Real> lookup(const std::shared_ptr<const sim::galactic::GalacticSnapshot>&,
        sim::galactic::PlayerId, std::optional<sim::galactic::PlanetId>, const script::foc::ai::Lookup&,
        const std::vector<script::foc::ai::Binding>&, std::string& why,
        const script::foc::detail::WorldScriptReads* reads = nullptr) const;

private:
    [[nodiscard]] std::optional<script::foc::ai::Real> evaluate_script(std::string_view module, sim::galactic::PlayerId,
        const std::vector<script::foc::ai::Binding>&, const script::foc::detail::WorldScriptReads&, std::string& why) const;

    std::shared_ptr<script::foc::ai::GalacticWorld> world_;
    // GOL-22: the evaluator host, its corpus and its scripts, made when the first Script_ lookup asks. No state of theirs
    // outlives a call.
    std::unique_ptr<const script::foc::ai::GalacticPerceptionSetup> setup_;
    mutable std::shared_ptr<script::foc::detail::Host> host_;
    mutable script::ScriptModules modules_;
    mutable std::shared_ptr<script::foc::tactical_ai_detail::ScriptEvaluators> evaluators_;
    mutable std::shared_ptr<const GlobalReader> globals_;
    // Recursive: an evaluator asks perceptions back on the same thread.
    mutable std::recursive_mutex mutex_;
    mutable std::shared_ptr<const sim::galactic::GalacticSnapshot> bound_;
    mutable std::shared_ptr<const BudgetReader> budgets_;
    mutable std::vector<sim::galactic::PlayerId> budget_players_;
};

// A story's staged GlobalValue writes (L-55) and the level visible to the next placement (GOL-23).
struct GalacticScriptStaged {
    virtual ~GalacticScriptStaged() = default;
    [[nodiscard]] virtual std::optional<std::optional<script::authoritative::Value>> global_value(const std::string&) const = 0;
    [[nodiscard]] virtual core::Result<std::optional<script::numeric::LuaNumber>> starbase_level(sim::galactic::PlanetId) const = 0;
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
    [[nodiscard]] bool has_equation(std::string_view name) const { return equations_.find(name) != nullptr; }
    // Identity of the loaded equation text, for the content fingerprint of a saved game.
    [[nodiscard]] const std::string& digest() const noexcept { return digest_; }
    // The equation's value for `player` with `target` as the planet under evaluation.
    // nullopt: no value; `why` then says which equation or lookup could not be answered. `base_income` holds the
    // campaign's normalized authored planet incomes (Variable_Target.BaseIncome); without it that lookup is unanswered.
    // `type_ids` maps an upper-case type name to its original type identity (Variable_Self.HasUnit, WGA-288); without it that
    // lookup is unanswered. The story's staged reads are independent of `script`, the optional general AI lookup provider.
    [[nodiscard]] std::optional<script::foc::ai::Real> evaluate(std::string_view name, sim::galactic::PlayerId player,
        std::optional<sim::galactic::PlanetId> target, const sim::galactic::GalacticSnapshot&, std::uint64_t seed,
        std::string& why, std::uint64_t& visited,
        const std::map<sim::galactic::PlanetId, script::foc::ai::Real>* base_income = nullptr,
        const std::map<std::string, sim::galactic::TypeId, std::less<>>* type_ids = nullptr,
        std::uint32_t logical_fps = sim::galactic::galactic_frames_per_second,
        const std::map<sim::galactic::PlanetId, std::string>* planet_types = nullptr,
        const GalacticScriptView* script = nullptr, const GalacticScriptStaged* staged = nullptr) const;

private:
    script::foc::ai::EquationSet equations_;
    std::vector<std::string> notes_;
    std::string digest_;
};

} // namespace eawr::campaign
