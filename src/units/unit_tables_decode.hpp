#pragma once

#include "unit_internal.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/data/tag_trace.hpp"

#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>

namespace eawr::units::unit_tables_detail {

using namespace detail;

struct HardpointTypeName final {
    std::string_view name;
    HardpointType type;
};

constexpr HardpointTypeName hardpoint_types[] = {
    {"HARD_POINT_WEAPON_LASER", HardpointType::weapon_laser},
    {"HARD_POINT_WEAPON_MISSILE", HardpointType::weapon_missile},
    {"HARD_POINT_WEAPON_TORPEDO", HardpointType::weapon_torpedo},
    {"HARD_POINT_WEAPON_ION_CANNON", HardpointType::weapon_ion_cannon},
    {"HARD_POINT_WEAPON_MASS_DRIVER", HardpointType::weapon_mass_driver},
    {"HARD_POINT_WEAPON_SPECIAL", HardpointType::weapon_special},
    {"HARD_POINT_SHIELD_GENERATOR", HardpointType::shield_generator},
    {"HARD_POINT_ENGINE", HardpointType::engine},
    {"HARD_POINT_FIGHTER_BAY", HardpointType::fighter_bay},
    {"HARD_POINT_TRACTOR_BEAM", HardpointType::tractor_beam},
    {"HARD_POINT_GRAVITY_WELL", HardpointType::gravity_well},
    {"HARD_POINT_ENABLE_SPECIAL_ABILITY", HardpointType::enable_special_ability},
    {"HARD_POINT_DUMMY_ART", HardpointType::dummy_art},
};

struct Frames final {
    const assets::Model* model{};
    std::vector<sim::math::Mat3x4> frames;
    // Private to one ordered loader, one model path and its fixed bind pose.
    mutable std::map<decltype(sim::math::Mat3x4::rows), std::vector<CollisionMesh>> collision;
    void append_collision(const sim::math::Mat3x4& base, std::uint32_t hardpoint, std::vector<CollisionMesh>& out) const;
};

[[nodiscard]] bool is_weapon(const HardpointType type) noexcept;
[[nodiscard]] bool has_behavior(Object& object, const std::string_view behavior);
[[nodiscard]] bool has_reveal(Object& object);
[[nodiscard]] bool has_space_obstacle(Object& object);
[[nodiscard]] std::vector<std::string> mask(const std::string_view text);
// A land table loads this object through load_land_body: a ground class or movement class, or an object that
// authors the land model and no space model. Schema classes and tags only, no FoC name lists.
[[nodiscard]] bool land_ground_object(Object& object);
// LE-LOADER: a land object that is a build pad or a construction child (TACTICAL_BUILD_OBJECTS / TACTICAL_UNDER_CONSTRUCTION).
[[nodiscard]] bool land_pad_object(Object& object);

struct AbilityFields final {
    const data::XmlNode& node;
    std::string operator()(std::string_view tag) const;
    [[nodiscard]] bool only_unique_fields(std::initializer_list<std::string_view> names) const;
};

// Names the loaded unit rows point at, case-folded, for the per-projectile "who uses this" question (death payload,
// retreat payload, spawned object, fired projectile). One pass over the units instead of one walk per projectile.
struct ProjectileUse final {
    using Names = std::unordered_set<std::string, NameHash, NameEqual>;
    Names death, retreat, spawned, fired;
};
[[nodiscard]] ProjectileUse build_projectile_use(const UnitTables& tables);

class Loader final {
public:
    Loader(const LoadInput& input, UnitTables& tables, Report& report, bool placement_index = false);

    void run(const std::vector<std::string>& types, const std::vector<std::string>& obstacles);
    void read_land_statics(std::span<const std::string> types) {
        for (const auto& type : types) load_obstacle(type);
    }

private:
    [[nodiscard]] bool cancelled() const noexcept {
        return input_.cancel != nullptr && input_.cancel->load(std::memory_order_acquire);
    }
    void enqueue(const std::string& id, const UnitKind kind);

    // The unit `id` is done (loaded or failed): tell the decode-ahead when no queued unit still waits for its hinted model
    // and the loader never asked for it.
    void release_hint(const std::string& id);

    void want_projectile(const std::string& id);
    // WFP-02 (#10210): the type resolves to an object class other than Projectile (read from the catalog, never from a name).
    bool names_game_object_class(const std::string& id);
    // #10843: a Spawn_Effect type's Particle_Lifetime_Frames; 0 when it has none or does not resolve.
    std::uint32_t particle_lifetime(const std::string& id);
    // WSD-14: a game object that is neither a projectile nor a particle.
    bool names_unit_class(const std::string& id);

    void record_layers(const Object& object);

    const Frames* frames(const std::string& path, const std::string& owner);

    // A bone of the owner model; failing that, a bone of the hardpoint's
    // attached model (loaded only then) placed at the owner's attachment bone.
    BonePoint point(const std::string& bone, const Frames* owner, const std::string& owner_id,
                    const std::string& field, const std::string& attached_path = {},
                    const std::optional<std::size_t> attach_bone = std::nullopt, bool attached_only = false);

    std::optional<std::uint32_t> count(Object& object, const std::string_view tag, const bool required,
        const bool negative_unbounded = false);

    std::vector<InaccuracyEntry> inaccuracy(Object& object, const std::string_view tag);

    std::optional<bool> flag(Object& object, const std::string_view tag, const bool required);

    void load_hardpoint(const std::string& id, UnitType& unit, const Frames* owner, Object* land_host = nullptr);
    bool land_mount_ready(const Hardpoint& mount, const Weapon& weapon);

    std::vector<SpawnEntry> spawn_list(Object& object, const std::string_view tag, const bool enqueue_squadrons);

    void load_spawner(Object& object, UnitType& unit);

    void load_abilities(Object& object, UnitType& unit);

    void load_unit_abilities(Object& object, UnitType& unit);
    void load_bounty_ability(UnitType& unit, const AbilityFields& child_text);
    void load_garrison_upgrade(UnitType& unit, const AbilityFields& child_text);
    void load_cluster_bomb_ability(UnitType& unit, const std::string& name, const AbilityFields& child_text);
    void load_buzz_droids_ability(UnitType& unit, const std::string& name, const AbilityFields& child_text);
    void load_special_healing(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_beam(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_blast(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_stealth(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_super_laser(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_leech(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_corrupt(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_laser_defense(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    void load_special_redirect(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text);
    bool load_special_ability(UnitType& unit, const std::string& name, const AbilityFields& child_text,
        bool land_body = false);
    void load_bonus_abilities(Object& object, UnitType& unit, const std::string& name, const AbilityFields& child_text);
    void load_nested_abilities(Object& object, UnitType& unit);
    void load_land_nested_abilities(Object& object, UnitType& unit);
    [[nodiscard]] std::uint32_t land_ability_clip_frames(const UnitType&, Object&, std::string_view clip) const;
    void load_land_reflectors(Object& object, UnitType& unit);
    void load_land_attacks(Object& object, UnitType& unit);
    void load_land_weapon_swap(Object& object, UnitType& unit); // WLAB-71 (#3239)

    // #530 (docs/behaviour/space-purchasing.md PU-10 to PU-21, PU-31): what a station builds for
    // each faction, and what a type costs, takes and counts in a skirmish.
    void load_production(Object& object, UnitType& unit);

    void load_body(Object& object, UnitType& unit);
    void read_object_turret(Object& object, UnitType& unit, const Frames* model);
    // The object weapon of a body (Projectile_Types and its recharge, pulse, scatter, cone and muzzle rows).
    // `object_damage` also reads the object's own Projectile_Damage (land objects).
    void read_object_weapon(Object& object, UnitType& unit, const Frames* model, bool object_damage);
    // WDP-01: the weapon bones' places at each frame of a SPOILER_LOCK type's DEPLOY and UNDEPLOY clips.
    void load_deploy_poses(Object& object, UnitType& unit);
    // LS shoot PR 1: a ground object's body in a land table (Land_Model_Name, health, armor, weapon, targeting,
    // collision and death rows) and its ordinary weapon mounts.
    void load_land_body(Object& object, UnitType& unit);
    void load_planetary_weapon(Object& object, UnitType& unit);

    void load_squadron(Object& object, UnitType& unit);

    // L2a (#1450): a land company object into tables_.land_companies; land loads only.
    void load_land_company(Object& object, bool starting_unit = false);
    void load_land_placement_body(Object& object); // #10887
    void name_land_release_roots();
    LandLandingData land_landing(Object& company_object, const std::string& company_id, Object* cargo);
    void load_landing_target(Object& lander, LandLandingData& landing);
    void load_land_body(Object& object, UnitType& unit, bool landing_target);
    void load_land_company_production(Object& object, Production& production);
    LandCompanyMember land_member(Object& object);
    LandGarrisonData land_garrison(Object& object);
    LandLocomotionData land_locomotion(Object& object);
    void load_land_movement_classes();
    void load_land_static(Object& object);
    // LE-LOADER: a land build pad or construction child (TACTICAL_BUILD_OBJECTS / TACTICAL_UNDER_CONSTRUCTION): the pad
    // behaviours, the capture inputs, the constructed type, the menu rows, price and time, and the build attachment. It reads
    // the same tags as the space path. The space decode is deliberately not shared: its enqueue order is the type-table order
    // that the space content identity and the replay pins rest on, so it stays byte-identical.
    void load_land_pad(Object& object, UnitType& unit);
    // LC-86 (#6183): the fog inputs shared by a land body and a placed static row.
    LandRevealInputs read_land_reveal(Object& object);

    // CategoryMask and Property_Flags, as names and as enum bits (#270). Returns the categories.
    const std::vector<std::string>& mask_flags(Object& object, UnitType& unit);

    // #271: a squadron reveals through the team container it spawns.
    void load_team(Object& object, UnitType& unit);

    void load_selection(Object& object, UnitType& unit);

    void load_unit(const std::string& id, const UnitKind hint);
    void load_company(Object& object, UnitType& unit);

    // #71: a map object type's footprint alone.
    void load_obstacle(const std::string& id);

    SpaceFootprint read_footprint(Object& object, const Frames* model);

    // One float of a nested ability or hardpoint block as the retail parser reads it (see `real` in unit_internal.hpp).
    [[nodiscard]] std::optional<Fixed> real(std::string_view owner, std::string_view tag, std::string_view text) {
        return units::detail::real(report_, owner, tag, text);
    }

    void load_projectile(const std::string& id);
    // Built once before the first projectile (the unit rows are final by then).
    [[nodiscard]] const ProjectileUse& projectile_use();

    // Resolve cross-table references to indices once every table is loaded.
    void link();

    const LoadInput& input_;
    UnitTables& tables_;
    Report& report_;
    bool placement_index_{};
    std::map<std::string, std::string> xml_digests_;
    std::map<std::string, Frames> models_;
    std::vector<std::pair<std::string, UnitKind>> queue_;
    std::set<std::string> queued_;
    std::map<std::string, std::string> hinted_path_; // lower-case unit id -> model path handed to model_hint
    std::map<std::string, unsigned> hinted_pending_; // model path -> hinted units not yet done
    std::vector<std::string> projectile_ids_;
    std::vector<std::string> production_ids_;
    std::vector<std::string> obstacle_ids_;
    std::map<std::string, std::size_t> land_release_roots_; // folded physical name -> company index
    std::map<std::string, LandLandingContact> landing_contacts_; // once per effective transport, including invalid targets
    std::set<std::string> wanted_projectiles_;
    std::vector<std::string> priority_ids_;
    std::optional<ProjectileUse> projectile_use_;
};

} // namespace eawr::units::unit_tables_detail
