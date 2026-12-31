#include "renderer_internal.hpp"
#include "renderer_upload_internal.hpp"
#include "resource_churn_probe.hpp"
#include "../shader_material_fixture.hpp"
#include "eawr/presentation/shader_material_activation.hpp"
#include "eawr/presentation/hull_batching.hpp"
#include <godot_cpp/classes/os.hpp>

// This access is defined only in the linked Godot probe. It exercises the
// production upload and Resource lifecycle without adding a runtime test API.
namespace eawr::presentation::godot_backend::detail {
struct ModelRecipeProbe final {
    [[nodiscard]] static bool grouped(const GodotRenderer& renderer, sim::EntityId entity) {
        const auto& instances = renderer.impl_->instances_;
        const auto found = instances.find(entity);
        return found != instances.end() && found->second.batch_hidden && found->second.batch_group != 0;
    }
    [[nodiscard]] static bool visible(const GodotRenderer& renderer, sim::EntityId entity) {
        const auto& instances = renderer.impl_->instances_;
        const auto found = instances.find(entity);
        return found != instances.end() && (found->second.applied_visible || grouped(renderer, entity));
    }
    [[nodiscard]] static std::int64_t collapsed(const GodotRenderer& renderer) {
        std::int64_t total{};
        for (const auto& [id, group] : renderer.impl_->batch_groups_) {
            static_cast<void>(id);
            if (group.members > 1) total += static_cast<std::int64_t>(group.members) - 1;
        }
        return total;
    }
    [[nodiscard]] static std::vector<std::string> verify_hulls(GodotRenderer& renderer) {
        std::vector<std::string> failures;
        const auto check = [&](bool valid, const char* message) { if (!valid) failures.emplace_back(message); };
        auto& impl = *renderer.impl_;
        auto model = eawr_resource_churn_probe::plate(60.0F);
        model.meshes[0].submeshes[0].shader = "Engine/Invented.fx";
        const auto texture = eawr_resource_churn_probe::solid(255, 0, 0);
        const auto material = eawr_resource_churn_probe::unshaded("1.0, 0.0, 0.0");
        auto resident = std::make_shared<shader_material::Resident>();
        resident->program.material = material;
        auto generation = std::make_shared<shader_activation::Generation>();
        shader_activation::EffectResult effect;
        effect.input.effect = "data/art/shaders/engine/invented";
        effect.variants.push_back({{}, shader_report::Route::translated, std::move(resident), {}});
        generation->effects.push_back(std::move(effect));
        renderer.set_shader_generation(generation, {});
        check(impl.upload_resource(810, model, texture, material, {}, {}).has_value(), "hull fixture upload failed");
        const auto both = eawr_resource_churn_probe::scene(1, {{1, 810, -100}, {2, 810, 100}});
        const bool batching_before = hull_batching::enabled;
        hull_batching::enabled = false;
        for (int i = 0; i < 4; ++i) renderer.submit(both);
        check(impl.batch_groups_.empty(), "flag off created a multimesh group");
        hull_batching::enabled = true;
        // Mark the existing instances after enabling: production normally enables before creation.
        impl.batch_mark(1); impl.batch_mark(2);
        for (int i = 0; i < 4; ++i) renderer.submit(both);
        check(impl.batch_groups_.size() == 1 && impl.batch_registry_.member_total() == 2,
              "two hulls must form one group");
        std::array<float, 12> survivor{};
        if (!impl.batch_groups_.empty()) {
            const auto& group = impl.batch_groups_.begin()->second;
            const auto slot = impl.instances_.at(2).batch_slot;
            std::copy_n(group.transforms.begin() + slot * 12, 12, survivor.begin());
            check(group.members == 2 && RenderingServer::get_singleton()->multimesh_get_visible_instances(group.multimesh) == 2,
                  "group draws both members");
        }
        {
            // The shadow policy is fixed when a piece is created: flipping the asset flag later must not
            // change the group key, or batched and unbatched pieces would diverge.
            const bool group_casts = impl.batch_groups_.begin()->second.casts;
            renderer.set_casts_shadows(810, false);
            for (int i = 0; i < 4; ++i) renderer.submit(both);
            check(impl.batch_groups_.size() == 1 && impl.batch_registry_.member_total() == 2
                      && impl.batch_groups_.begin()->second.casts == group_casts,
                  "late set_casts_shadows must not change the group key of live pieces");
            renderer.set_casts_shadows(810, true);
            for (int i = 0; i < 4; ++i) renderer.submit(both);
            check(impl.batch_groups_.size() == 1 && impl.batch_registry_.member_total() == 2,
                  "restoring the asset caster flag keeps both pieces grouped");
        }
        {
            // Fade (ship spawn): a piece with an opacity leaves at once; the group survives with the other
            // member or drops, and both rejoin after the fade ends.
            renderer.set_unit_opacity(1, 0.5F);
            renderer.submit(both);
            check(impl.instances_.at(1).batch_group == 0 && impl.batch_registry_.member_total() <= 1,
                  "a fading hull must leave its group in the same submit");
            renderer.set_unit_opacity(2, 0.5F);
            renderer.submit(both);
            check(impl.batch_registry_.member_total() == 0 && impl.batch_groups_.empty(),
                  "a group whose members all fade must be dropped and freed");
            renderer.set_unit_opacity(1, 1.0F);
            renderer.set_unit_opacity(2, 1.0F);
            for (int i = 0; i < 5; ++i) renderer.submit(both);
            check(impl.batch_groups_.size() == 1 && impl.batch_registry_.member_total() == 2,
                  "hulls regroup after the fade ends");
        }
        renderer.set_instance_visible(1, false);
        const auto serial = impl.batch_serial_;
        renderer.flush_instance_changes();
        check(impl.batch_serial_ == serial, "visibility flush must not advance batch serial");
        check(impl.batch_registry_.member_total() == 1 && !impl.batch_groups_.empty()
                  && RenderingServer::get_singleton()->multimesh_get_visible_instances(
                      impl.batch_groups_.begin()->second.multimesh) == 1,
              "visibility flush updates visible instances");
        renderer.set_instance_visible(1, true);
        for (int i = 0; i < 4; ++i) renderer.submit(both);
        renderer.submit(eawr_resource_churn_probe::scene(2, {{2, 810, 100}}));
        check(impl.instances_.size() == 1 && impl.batch_registry_.member_total() == 1,
              "destroyed hull must leave its group");
        if (!impl.batch_groups_.empty()) {
            const auto& group = impl.batch_groups_.begin()->second;
            check(group.members == 1 && std::equal(survivor.begin(), survivor.end(), group.transforms.begin())
                  && RenderingServer::get_singleton()->multimesh_get_visible_instances(group.multimesh) == 1,
                  "surviving hull transform moves into slot zero and draws once");
        }
        renderer.set_instance_visible(2, false);
        renderer.submit(eawr_resource_churn_probe::scene(3, {{2, 810, 100}}));
        check(impl.batch_registry_.member_total() == 0, "hidden hull must leave at the next submit");
        renderer.set_instance_visible(2, true);
        renderer.submit(both);
        for (int i = 0; i < 4; ++i) renderer.submit(both);
        check(impl.batch_registry_.member_total() == 2, "visible hulls regroup before translation");
        renderer.set_unit_colorization(2, {0.25F, 0.5F, 0.75F});
        renderer.submit(both);
        check(impl.instances_.at(2).batch_group == 0 && impl.batch_registry_.member_total() == 1,
              "recolored hull leaves its old group in the same submit");
        renderer.set_unit_colorization(1, {0.25F, 0.5F, 0.75F});
        for (int i = 0; i < 4; ++i) renderer.submit(both);
        check(impl.batch_registry_.member_total() == 2, "matching colors regroup");
        const auto translated = impl.upload_translation(810, model, texture, {});
        check(translated && translated.value(), "asset translation upload accepted");
        renderer.submit(both);
        check(impl.instances_.at(1).batch_group == 0 && impl.instances_.at(2).batch_group == 0,
              "asset translation removes both members in the next submit");
        impl.retire_translation(810);
        for (int i = 0; i < 4; ++i) renderer.submit(both);
        check(impl.batch_registry_.member_total() == 2, "retired asset translation allows regrouping");
        const std::array parameters{MaterialBinding{"test_parameter", 1.0F}};
        check(renderer.set_translated_parameters(2, parameters).has_value(), "translated parameters accepted");
        for (int i = 0; i < 4; ++i) renderer.submit(both);
        check(impl.instances_.at(2).batch_group == 0, "translated hull must never group");
        {
            // Composition with the shared idle skeleton (real code, batching ON): pieces at rest batch while sharing one
            // skeleton; a moved piece leaves the batch but keeps the shared skeleton; removal forgets the piece before
            // its instance and its share of the skeleton are released, in either state. A model on two bones keeps a
            // skeleton (rigid single-bone pieces hold none; the block after this one covers them).
            auto rigid = eawr_resource_churn_probe::two_bone_plate(60.0F);
            rigid.meshes[0].submeshes[0].shader = "Engine/Invented.fx";
            rigid.meshes[1].submeshes[0].shader = "Engine/Invented.fx";
            check(impl.upload_resource(811, rigid, texture, material, {}, {}).has_value(), "skinned hull fixture upload failed");
            const auto scene_of = [&](const std::uint64_t tick, std::initializer_list<sim::EntityId> ids) {
                std::vector<eawr_resource_churn_probe::Member> placed;
                std::int64_t x = -100;
                for (const auto id : ids) { placed.push_back({id, 811, x}); x += 100; }
                return eawr_resource_churn_probe::scene(tick, placed);
            };
            const auto idle_pose = [&](const float shift, std::initializer_list<sim::EntityId> ids) {
                presentation::animation::BonePose bone, other;
                bone.skin_asset = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, shift, 0, 0, 1};
                other.skin_asset = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                const std::array<presentation::animation::BonePose, 2> bones{bone, other};
                const auto pose = GodotRenderer::prepare_skin_pose(bones);
                renderer.begin_skin_batch(true);
                for (const auto id : ids) renderer.prepare_shared_idle_surface(7, id, 811);
                for (const auto id : ids)
                    check(renderer.set_prepared_skin_pose(id, 811, pose, 7).has_value(), "shared idle pose bind failed");
                static_cast<void>(renderer.end_skin_batch());
            };
            const auto shares = [&](const sim::EntityId first, const sim::EntityId second) {
                const auto a = impl.instances_.find(first), b = impl.instances_.find(second);
                return a != impl.instances_.end() && b != impl.instances_.end() && a->second.shared_idle_skeleton
                    && a->second.shared_idle_skeleton == b->second.shared_idle_skeleton && a->second.skeleton.is_valid();
            };
            renderer.submit(scene_of(10, {30, 31, 32}));
            idle_pose(0.0F, {30, 31, 32});
            for (int i = 0; i < 4; ++i) renderer.submit(scene_of(11 + i, {30, 31, 32}));
            check(shares(30, 31) && shares(31, 32), "three idle pieces must share one skeleton with batching on");
            check(impl.batch_registry_.member_total() == 3 && impl.batch_groups_.size() == 1,
                  "rest-pose shared pieces must still batch");
            {
                // Replace transition: the same entity now shows another asset. It must drop its share of the skeleton,
                // leave the old asset's batch group and not stay in it as a stale member; its siblings keep both.
                check(impl.upload_resource(812, rigid, texture, material, {}, {}).has_value(), "second skinned hull fixture upload failed");
                renderer.submit(eawr_resource_churn_probe::scene(19, {{30, 811, -100}, {31, 812, 0}, {32, 811, 100}}));
                const auto replaced = impl.instances_.find(31);
                check(replaced != impl.instances_.end() && replaced->second.asset_id == 812 && !replaced->second.shared_idle_skeleton
                          && replaced->second.skeleton.is_valid() && replaced->second.batch_group == 0,
                      "a replaced shared piece must hold its own skeleton and no batch slot of the old asset");
                check(impl.batch_registry_.member_total() == 2 && impl.batch_groups_.size() == 1 && shares(30, 32),
                      "replacing a batched shared piece must leave its siblings batched and sharing");
            }
            renderer.submit(scene_of(20, {30, 32}));
            check(impl.instances_.size() == 2 && impl.batch_registry_.member_total() == 2 && shares(30, 32),
                  "removing a batched shared piece must leave its siblings batched and sharing");
            idle_pose(25.0F, {30, 32});
            renderer.submit(scene_of(21, {30, 32}));
            check(impl.batch_registry_.member_total() == 0 && impl.batch_groups_.empty() && shares(30, 32),
                  "a moved shared piece must leave the batch and keep the shared skeleton");
            renderer.submit(scene_of(22, {32}));
            check(impl.instances_.size() == 1 && shares(32, 32), "removing a posed shared piece keeps its sibling's skeleton");
            renderer.submit(scene_of(23, {}));
            check(impl.instances_.empty() && impl.batch_groups_.empty() && renderer.lifecycle_counts().skeletons == 0,
                  "removing every shared piece must release the skeleton and the batch");
            for (const sim::EntityId id : std::initializer_list<sim::EntityId>{30, 31, 32}) renderer.clear_skin_pose(id);
            check(renderer.release(811).has_value(), "skinned hull fixture release failed");
            check(renderer.release(812).has_value(), "second skinned hull fixture release failed");
        }
        {
            // Skeleton-free rigid pieces (real code, batching ON): no skeleton RID, the bone folds into the instance
            // transform; rest pieces batch; a posed piece stays in its group with the bone in its slot; clearing the pose
            // returns it; a replacement and removals release everything.
            auto rigid = eawr_resource_churn_probe::plate(60.0F, 1, true);
            rigid.meshes[0].submeshes[0].shader = "Engine/Invented.fx";
            check(impl.upload_resource(813, rigid, texture, material, {}, {}).has_value(), "skeleton-free fixture upload failed");
            const auto scene_of = [&](const std::uint64_t tick, std::initializer_list<sim::EntityId> ids) {
                std::vector<eawr_resource_churn_probe::Member> placed;
                std::int64_t x = -100;
                for (const auto id : ids) { placed.push_back({id, 813, x}); x += 100; }
                return eawr_resource_churn_probe::scene(tick, placed);
            };
            const auto pose_all = [&](const float shift, std::initializer_list<sim::EntityId> ids, const bool rotate = false) {
                presentation::animation::BonePose bone;
                // Column-major: a quarter turn about z (x axis to y) when `rotate`, then the shift along x.
                bone.skin_asset = rotate ? std::array<float, 16>{0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, shift, 0, 0, 1}
                                         : std::array<float, 16>{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, shift, 0, 0, 1};
                const std::array<presentation::animation::BonePose, 1> bones{bone};
                for (const auto id : ids) check(renderer.set_skin_pose(id, 813, bones).has_value(), "skeleton-free pose bind failed");
            };
            const auto piece_in_group = [&](const sim::EntityId id) {
                const auto found = impl.instances_.find(id);
                return found != impl.instances_.end() && found->second.batch_group != 0;
            };
            const auto free_piece = [&](const sim::EntityId id) {
                const auto found = impl.instances_.find(id);
                return found != impl.instances_.end() && found->second.rigid_bone == 0 && !found->second.skeleton.is_valid();
            };
            renderer.submit(scene_of(40, {50, 51, 52}));
            check(free_piece(50) && free_piece(51) && free_piece(52), "rigid single-bone pieces must hold no skeleton");
            auto counts = renderer.lifecycle_counts();
            check(counts.skeletons == 0 && counts.skeleton_free == 3, "skeleton-free pieces are counted, not their skeletons");
            for (int i = 0; i < 4; ++i) renderer.submit(scene_of(41 + i, {50, 51, 52}));
            check(impl.batch_registry_.member_total() == 3 && impl.batch_groups_.size() == 1,
                  "rest-pose skeleton-free pieces must still batch");
            pose_all(25.0F, {50, 52});
            renderer.submit(scene_of(46, {50, 51, 52}));
            check(impl.batch_registry_.member_total() == 3 && impl.batch_groups_.size() == 1 && free_piece(50) && free_piece(52),
                  "posed skeleton-free pieces must stay in the batch and stay skeleton-free");
            {
                // The group slot holds object x bone: x moved by the bone's 25 units for the posed pieces, not for 51.
                const auto slot_x = [&](const sim::EntityId id) {
                    const auto& piece = impl.instances_.at(id);
                    return impl.batch_groups_.at(piece.batch_group).transforms[static_cast<std::size_t>(piece.batch_slot) * 12 + 3];
                };
                check(piece_in_group(50) && piece_in_group(51) && piece_in_group(52)
                          && std::abs(slot_x(50) - (impl.instances_.at(50).object_transform.origin.x + 25.0F)) < 1e-3F
                          && std::abs(slot_x(52) - (impl.instances_.at(52).object_transform.origin.x + 25.0F)) < 1e-3F
                          && std::abs(slot_x(51) - impl.instances_.at(51).object_transform.origin.x) < 1e-3F,
                      "a posed member's group slot must hold object x bone");
                // The slot must equal the instance's composed world transform (object x bone), basis and origin.
                const auto slot_matches_world = [&](const sim::EntityId id) {
                    const auto& piece = impl.instances_.at(id);
                    const Transform3D world = GodotRenderer::Impl::world_transform(piece);
                    const auto& transforms = impl.batch_groups_.at(piece.batch_group).transforms;
                    const std::size_t base = static_cast<std::size_t>(piece.batch_slot) * 12;
                    bool same = true;
                    for (std::size_t row = 0; row < 3; ++row) {
                        for (std::size_t column = 0; column < 3; ++column)
                            same = same && std::abs(transforms[base + row * 4 + column] - static_cast<float>(world.basis.rows[row][column])) < 1e-3F;
                    }
                    return same && std::abs(transforms[base + 3] - static_cast<float>(world.origin.x)) < 1e-3F;
                };
                // A second move that also rotates must rewrite the slot (not only the first translation).
                pose_all(40.0F, {50}, true);
                check(!impl.instances_.at(50).bone_transform.basis.is_equal_approx(Basis()) && piece_in_group(50)
                          && std::abs(slot_x(50) - (impl.instances_.at(50).object_transform.origin.x + 40.0F)) < 1e-3F && slot_matches_world(50),
                      "a second, rotating bone move must rewrite the member's group slot");
                // Copying a pose onto a grouped skeleton-free piece goes through the same slot write.
                renderer.copy_instance_pose(50, 51, 1.0F);
                check(piece_in_group(51) && !impl.instances_.at(51).bone_transform.basis.is_equal_approx(Basis())
                          && std::abs(slot_x(51) - (impl.instances_.at(51).object_transform.origin.x + 40.0F)) < 1e-3F && slot_matches_world(51),
                      "a pose copied onto a grouped skeleton-free piece must rewrite its group slot");
                renderer.clear_skin_pose(51);
                pose_all(25.0F, {50});
            }
            {
                const auto posed = impl.instances_.at(50);
                const auto evidence = renderer.bone_evidence(50, 0);
                check(evidence && std::abs((*evidence)[9] - 25.0F) < 1e-3F, "the bone must read back as posed");
                // The engine transform itself is not readable through the extension API; the state it is built
                // from is: the bone matrix, and the world transform composed from it.
                check(std::abs(posed.bone_transform.origin.x - 25.0F) < 1e-3F
                          && std::abs(GodotRenderer::Impl::world_transform(posed).origin.x
                                      - (posed.object_transform.origin.x + 25.0F)) < 1e-3F,
                      "the instance transform must be object x bone");
            }
            pose_all(0.0F, {50});
            renderer.clear_skin_pose(52);
            renderer.submit(scene_of(47, {50, 51, 52}));
            {
                const auto& piece = impl.instances_.at(52);
                check(piece.batch_group != 0 && std::abs(impl.batch_groups_.at(piece.batch_group).transforms[
                          static_cast<std::size_t>(piece.batch_slot) * 12 + 3] - piece.object_transform.origin.x) < 1e-3F,
                      "clearing the pose must rewrite the member's group slot to the object transform");
                const auto& cleared = impl.instances_.at(52);
                check(cleared.bone_transform == Transform3D()
                          && GodotRenderer::Impl::world_transform(cleared) == cleared.object_transform,
                      "clearing the pose must return the instance to its object transform");
            }
            // Replace transition: entity 51 now shows a non-rigid asset and must drop the bone state.
            check(impl.upload_resource(814, eawr_resource_churn_probe::plate(60.0F), texture, material, {}, {}).has_value(),
                  "plain fixture upload failed");
            renderer.submit(eawr_resource_churn_probe::scene(48, {{50, 813, -100}, {51, 814, 0}, {52, 813, 100}}));
            check(impl.instances_.at(51).rigid_bone == -1 && !impl.instances_.at(51).skeleton.is_valid()
                      && impl.instances_.at(51).bone_transform == Transform3D(),
                  "a replaced piece must drop its bone state");
            renderer.submit(scene_of(49, {}));
            counts = renderer.lifecycle_counts();
            check(impl.instances_.empty() && counts.skeletons == 0 && counts.skeleton_free == 0,
                  "removing every skeleton-free piece must leave nothing behind");
            for (const sim::EntityId id : std::initializer_list<sim::EntityId>{50, 51, 52}) renderer.clear_skin_pose(id);
            // Copies into the projectile pool and the ordinary pool share the same rigid mesh.
            // Only the projectile copy may avoid the engine skeleton, including on a later reuse.
            pose_all(0.0F, {53});
            const std::array<GodotRenderer::ProxyInstance, 2> copies{
                GodotRenderer::ProxyInstance{54, 53, 813, true}, GodotRenderer::ProxyInstance{55, 53, 813}};
            const auto reserved = renderer.reserve_proxy_instances(copies);
            check(reserved.outcome == GodotRenderer::ProxyOutcome::reserved, "rigid projectile copy failed");
            if (reserved.outcome == GodotRenderer::ProxyOutcome::reserved) {
                const auto shot = [&]() -> const auto& { return impl.instances_.at(54); };
                const auto rid = shot().rid;
                check(free_piece(54) && shot().reserved_proxy && !shot().applied_visible
                          && impl.instances_.at(55).skeleton.is_valid(),
                      "only the rigid projectile may omit a skeleton on reservation");
                pose_all(15.0F, {54}, true);
                renderer.submit(scene_of(50, {54, 55}));
                check(shot().applied_visible && !shot().bone_transform.basis.is_equal_approx(Basis())
                          && std::abs(GodotRenderer::Impl::world_transform(shot()).origin.x
                                      - (shot().object_transform.origin.x + 15.0F)) < 1e-3F,
                      "the reserved projectile must apply a later rotation and translation");
                renderer.submit(scene_of(51, {}));
                check(!shot().applied_visible && !shot().visible, "an absent projectile must be hidden");
                pose_all(27.0F, {54});
                renderer.submit(scene_of(52, {54}));
                check(free_piece(54) && shot().rid == rid && shot().applied_visible
                          && std::abs(shot().bone_transform.origin.x - 27.0F) < 1e-3F,
                      "reuse must keep the original projectile RID and the new pose");
                renderer.clear_skin_pose(54);
                check(GodotRenderer::Impl::world_transform(shot()) == shot().object_transform,
                      "clearing a reserved rigid projectile must restore its object transform");
                renderer.submit(eawr_resource_churn_probe::scene(53, {{54, 814, 0}}));
                renderer.submit(scene_of(54, {54}));
                check(shot().rigid_bone == -1 && shot().skeleton.is_valid(),
                      "a replacement must drop the old projectile bind and use the standard proxy path");
                renderer.forget_instance_pose(54);
                renderer.forget_instance_pose(55);
                check(impl.instances_.empty() && impl.proxy_.charges.empty(),
                      "retiring both copies must release both reservations");
            }
            renderer.clear_skin_pose(53);
            check(renderer.release(813).has_value(), "skeleton-free fixture release failed");
            check(renderer.release(814).has_value(), "plain fixture release failed");
        }
        {
            // Reserved proxies (pooled projectile and fighter models, #8472): a shown proxy at rest joins a hull group
            // like any piece; hiding it (the sweep), posing it or copying a pose onto it makes it leave in that submit.
            auto pooled = eawr_resource_churn_probe::two_bone_plate(60.0F);
            pooled.meshes[0].submeshes[0].shader = "Engine/Invented.fx";
            pooled.meshes[1].submeshes[0].shader = "Engine/Invented.fx";
            check(impl.upload_resource(815, pooled, texture, material, {}, {}).has_value(), "proxy fixture upload failed");
            const std::array<GodotRenderer::ProxyInstance, 3> proxies{
                GodotRenderer::ProxyInstance{60, 59, 815}, GodotRenderer::ProxyInstance{61, 59, 815},
                GodotRenderer::ProxyInstance{62, 59, 815}};
            check(renderer.reserve_proxy_instances(proxies).outcome == GodotRenderer::ProxyOutcome::reserved,
                  "proxy reservation failed");
            const auto scene_of = [&](const std::uint64_t tick, std::initializer_list<sim::EntityId> ids) {
                std::vector<eawr_resource_churn_probe::Member> placed;
                std::int64_t x = -100;
                for (const auto id : ids) { placed.push_back({id, 815, x}); x += 100; }
                return eawr_resource_churn_probe::scene(tick, placed);
            };
            const auto grouped = [&](const sim::EntityId id) {
                const auto found = impl.instances_.find(id);
                return found != impl.instances_.end() && found->second.batch_group != 0;
            };
            const auto drawn_slots = [&]() -> std::int64_t {
                std::int64_t total{};
                for (const auto& [id, group] : impl.batch_groups_) {
                    static_cast<void>(id);
                    total += RenderingServer::get_singleton()->multimesh_get_visible_instances(group.multimesh);
                }
                return total;
            };
            for (int i = 0; i < 4; ++i) renderer.submit(scene_of(60 + i, {60, 61, 62}));
            check(grouped(60) && grouped(61) && grouped(62) && impl.batch_groups_.size() == 1 && drawn_slots() == 3,
                  "shown rest-pose proxies must join one hull group");
            check(impl.instances_.at(60).reserved_proxy && impl.instances_.at(60).skeleton.is_valid(),
                  "a grouped proxy keeps its reservation and its skeleton");
            check(!impl.instances_.at(60).applied_visible && !impl.instances_.at(61).applied_visible
                      && !impl.instances_.at(62).applied_visible,
                  "a grouped proxy must keep its own engine instance hidden (no double draw)");
            renderer.submit(scene_of(64, {60, 62}));
            check(!grouped(61) && !impl.instances_.at(61).visible && impl.instances_.at(61).reserved_proxy
                      && grouped(60) && grouped(62) && drawn_slots() == 2,
                  "a proxy the snapshot no longer carries must be hidden and leave its group in the same submit");
            for (int i = 0; i < 4; ++i) renderer.submit(scene_of(65 + i, {60, 61, 62}));
            check(grouped(61) && drawn_slots() == 3, "a proxy shown again must rejoin its group");
            // Three proxies tinted the same share one coloured group (the key carries the colour bits).
            for (const sim::EntityId id : std::initializer_list<sim::EntityId>{60, 61, 62})
                renderer.set_unit_colorization(id, {0.25F, 0.5F, 0.75F});
            for (int i = 0; i < 4; ++i) renderer.submit(scene_of(69 + i, {60, 61, 62}));
            check(grouped(60) && grouped(61) && grouped(62) && impl.batch_groups_.size() == 1 && drawn_slots() == 3,
                  "proxies with one tint must share one coloured hull group");
            {
                presentation::animation::BonePose bone, other;
                bone.skin_asset = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 25.0F, 0, 0, 1};
                other.skin_asset = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                const std::array<presentation::animation::BonePose, 2> bones{bone, other};
                check(renderer.set_skin_pose(60, 815, bones).has_value(), "proxy pose bind failed");
            }
            renderer.submit(scene_of(73, {60, 61, 62}));
            check(!grouped(60) && impl.instances_.at(60).visible && impl.instances_.at(60).applied_visible && grouped(61) && grouped(62) && drawn_slots() == 2,
                  "a proxy that starts animating must leave its group in the same submit and draw on its own");
            // A pooled proxy taking the next shot copies its owner's pose without passing a pose setter.
            renderer.copy_instance_pose(60, 62, 1.0F);
            renderer.submit(scene_of(74, {60, 61, 62}));
            check(!grouped(62) && grouped(61) && drawn_slots() == 1,
                  "a posed copy onto a grouped proxy must leave its group in the same submit");
            renderer.set_unit_colorization(61, {0.75F, 0.5F, 0.25F});
            renderer.submit(scene_of(75, {60, 61, 62}));
            check(impl.batch_registry_.member_total() == 0 && impl.batch_groups_.empty(),
                  "a recoloured proxy leaves the group of the uncoloured key");
            check(renderer.release(815).has_value(), "proxy fixture release failed");
            check(impl.instances_.empty() && impl.batch_groups_.empty() && renderer.lifecycle_counts().skeletons == 0,
                  "releasing the asset frees grouped and ungrouped proxies");
            for (const sim::EntityId id : std::initializer_list<sim::EntityId>{60, 61, 62}) renderer.clear_skin_pose(id);
        }
        // Leave batching in its production state so the churn and leak steps that follow run with it on.
        hull_batching::enabled = batching_before;
        return failures;
    }
    [[nodiscard]] static std::vector<std::string> verify_textures(GodotRenderer& renderer, const std::string& capture_prefix) {
        std::vector<std::string> failures;
        const auto check = [&](const bool valid, const char* message) {
            if (!valid) failures.emplace_back(message);
        };
        auto& impl = *renderer.impl_;
        auto& rendering = *::godot::RenderingServer::get_singleton();
        auto texture = eawr_resource_churn_probe::solid(180, 70, 25, 256);
        for (const std::uint32_t edge : {128U, 64U})
            texture.mips.push_back(eawr_resource_churn_probe::solid(180, 70, 25, edge).mips.front());
        texture.source.logical_path = "data/art/textures/recipe-test.dds";
        auto disk = texture;
        unsigned loads{};
        renderer.set_texture_loader([&](const assets::Source&) -> std::optional<assets::Texture> {
            ++loads;
            return disk;
        });
        const auto model = eawr_resource_churn_probe::plate(60.0F);
        const auto material = eawr_resource_churn_probe::unshaded("1.0, 1.0, 1.0");
        for (const sim::AssetId asset : {820U, 821U})
            check(renderer.upload(asset, model, texture, material).has_value(), "reloadable texture upload failed");
        // Verification may run the loader on a worker. Finish it before reading
        // its counter or checking the lifetime of the retained payload.
        TextureRecipe::settle_all();
        if (impl.resources_.size() != 2) return {"reloadable fixture did not create both resources"};
        check(loads == 1 && renderer.recipe_memory().texture_capacity.texture_payload_bytes == 0,
            "successful shared upload must verify once and drop its CPU payload");
        auto& first = impl.resources_.at(820);
        auto& second = impl.resources_.at(821);
        const Ref<Image> initial = rendering.texture_2d_get(first.texture);
        if (initial.is_null() || initial->is_empty()) return {"initial texture readback failed"};
        const auto initial_bytes = initial->get_data();
        check(initial->save_png(String((capture_prefix + ".before.png").c_str())) == OK,
            "initial texture eye-check capture failed");
        impl.evict_resource(rendering, 820, first);
        check(impl.admit_resource(rendering, 820, first) && loads == 1,
            "a still-resident shared GPU texture must re-admit without decoding");
        impl.evict_resource(rendering, 820, first);
        impl.evict_resource(rendering, 821, second);
        check(impl.texture_pool_.empty(), "last eviction must release the GPU texture pool entry");
        check(impl.admit_resource(rendering, 820, first) && loads == 2,
            "fully evicted texture must restore by decoding once");
        const Ref<Image> restored = rendering.texture_2d_get(first.texture);
        check(restored.is_valid() && restored->get_data() == initial_bytes,
            "restored texture must have exactly the original GPU mip bytes");
        if (restored.is_valid())
            check(restored->save_png(String((capture_prefix + ".restored.png").c_str())) == OK,
                "restored texture eye-check capture failed");
        check(renderer.recipe_memory().texture_capacity.texture_payload_bytes == 0,
            "re-admission must release its transient CPU texture");
        texture_budget().set_minimum_drop(1);
        check(impl.apply_texture_drop(rendering), "mip-drop rebuild did not finish");
        const Ref<Image> smaller = rendering.texture_2d_get(first.texture);
        check(smaller.is_valid() && smaller->get_width() == 128 && loads == 2
            && smaller->get_data() == initial_bytes.slice(initial->get_mipmap_offset(1)),
            "mip change must use the GPU chain after CPU payload release");
        impl.evict_resource(rendering, 820, first);
        check(impl.admit_resource(rendering, 820, first) && loads == 3,
            "eviction after a mip change must re-decode at the active drop");
        const Ref<Image> smaller_restored = rendering.texture_2d_get(first.texture);
        check(smaller_restored.is_valid() && smaller_restored->get_width() == 128
            && smaller_restored->get_data() == smaller->get_data(),
            "restored lower mip must be identical to the downsized GPU texture");
        impl.evict_resource(rendering, 820, first);
        disk.mips[0].bytes[0] = std::byte{0};
        check(!impl.admit_resource(rendering, 820, first) && !first.mesh.is_valid(),
            "changed content must refuse admission without leaking partial GPU resources");
        disk = texture;
        check(impl.admit_resource(rendering, 820, first), "a later valid restore must recover after refused admission");
        for (const sim::AssetId asset : {820U, 821U})
            check(renderer.release(asset).has_value(), "reloadable recipe release failed");
        renderer.set_texture_loader({});
        texture_budget().reset();
        return failures;
    }

    // SH-42 #13184: the stored engine_supplied flag replaced the kept token text. Hand-made text covers what the flag
    // must say; uploads through a real cache cover that admission stores it and that the binding check obeys it.
    [[nodiscard]] static std::vector<std::string> verify_engine_supplied(::godot::Node3D& host) {
        std::vector<std::string> failures;
        const auto check = [&](const bool valid, const char* message) { if (!valid) failures.emplace_back(message); };
        const std::string text = "shader_type spatial;\n"
            "// uniform sampler2D plain_map : hint_screen_texture;\n"
            "uniform sampler2D screen_map : hint_screen_texture, filter_linear;\n"
            "uniform sampler2D depth_map : hint_depth_texture;\n"
            "uniform sampler2D plain_map : source_color;\n"
            "uniform float strength;\n";
        std::vector<ReflectedUniform> uniforms(4);
        const std::array names{"screen_map", "depth_map", "plain_map", "strength"};
        for (std::size_t index = 0; index < names.size(); ++index) {
            uniforms[index].name = names[index];
            uniforms[index].type = index == 3 ? Variant::FLOAT : Variant::OBJECT;
            if (index == 3) continue;
            uniforms[index].hint = PROPERTY_HINT_RESOURCE_TYPE; // as Godot reflects one sampler
            uniforms[index].hint_string = "Texture2D";
        }
        const auto tokens = shader_tokens(text);
        if (!tokens) return {"hand-made shader text did not tokenise"};
        annotate_engine_supplied(uniforms, *tokens);
        check(uniforms[0].engine_supplied && uniforms[1].engine_supplied, "screen and depth samplers are engine-supplied");
        check(!uniforms[2].engine_supplied, "a hint inside a comment must not make a plain sampler engine-supplied");
        check(!uniforms[3].engine_supplied, "a number is never engine-supplied");
        check(engine_supplied_mismatches(text, uniforms) == 0, "stored flags must equal the token-derived answers");
        uniforms[2].engine_supplied = true;
        check(engine_supplied_mismatches(text, uniforms) == 1, "the comparison must notice one wrong flag");

        const auto shaders = std::make_shared<GodotShaderCache>();
        GodotRenderer renderer(host, shaders, false);
        const auto model = eawr_resource_churn_probe::plate(60.0F);
        const auto texture = eawr_resource_churn_probe::solid(255, 0, 0);
        auto material = eawr_resource_churn_probe::unshaded("1.0, 0.0, 0.0");
        const auto program = [](const std::string_view sampler) {
            return "shader_type spatial;\nrender_mode unshaded, cull_disabled;\nuniform sampler2D probe_map"
                + std::string(sampler) + ";\nuniform float strength = 1.0;\n"
                "void fragment() { ALBEDO = texture(probe_map, SCREEN_UV).rgb * strength; }\n";
        };
        // Twice, so that the second upload is answered from the cached entry.
        material.program = program(" : hint_screen_texture, filter_linear");
        for (const sim::AssetId asset : {840U, 841U})
            check(renderer.upload(asset, model, texture, material).has_value(),
                "an unbound screen sampler must be accepted: the engine supplies it");
        const auto flags = shaders->flag_check();
        // `strength` and the uniform admission adds itself (with_compile_probe), and the screen sampler if Godot lists it.
        check(flags.shaders == 1 && flags.supplied <= 1 && flags.uniforms == 2 + flags.supplied && flags.mismatches == 0,
            "the cached shader must hold its reflected uniforms and no wrong flag");
        material.program = program("");
        check(!renderer.upload(842, model, texture, material).has_value(),
            "an unbound sampler the engine does not supply must be refused");
        for (const sim::AssetId asset : {840U, 841U})
            check(renderer.release(asset).has_value(), "engine-supplied fixture release failed");
        return failures;
    }

    // Renderer-level release: an authoritative loader/cache model releases after
    // admission and reloads on restore; a changed-on-disk model is refused and
    // counted; a derived model that keeps a source path never releases.
    [[nodiscard]] static std::vector<std::string> verify_models(GodotRenderer& renderer) {
        std::vector<std::string> failures;
        const auto check = [&](const bool valid, const char* message) {
            if (!valid) failures.emplace_back(message);
        };
        auto& impl = *renderer.impl_;
        auto& rendering = *::godot::RenderingServer::get_singleton();
        const auto counts_before = renderer.model_recipe_counts(); // cumulative: earlier checks share this renderer
        const auto failures_before = renderer.model_reload_failures();
        auto authored = eawr_resource_churn_probe::plate(60.0F, 2, true);
        authored.source.logical_path = "data/art/models/recipe-test.alo";
        auto disk = authored;
        unsigned loads{};
        renderer.set_model_loader([&](const assets::Source&) -> std::optional<assets::Model> {
            ++loads;
            return disk;
        });
        const auto texture = eawr_resource_churn_probe::solid(255, 0, 0);
        const auto material = eawr_resource_churn_probe::unshaded("1.0, 0.0, 0.0");
        const auto owner = std::make_shared<const assets::Model>(authored);
        check(renderer.upload(830, ModelUpload{owner, ModelSurface{0, 0, false}}, texture, material).has_value(),
            "authoritative model upload failed");
        check(renderer.upload(831, authored, texture, material).has_value(), "derived model upload failed");
        if (impl.resources_.size() != 2) return {"model fixture did not create both resources"};
        auto& first = impl.resources_.at(830);
        auto& derived = impl.resources_.at(831);
        // Admission can defer the digest. Observe the post-verification state.
        first.recipe->model.settle(true);
        check(first.recipe->model.released() && loads == 0,
            "authoritative model must release after admission without a second decode");
        check(!derived.recipe->model.released() && derived.recipe->model.retained() != nullptr,
            "a derived model that keeps a source path must keep its snapshot");
        const auto counts = renderer.model_recipe_counts();
        check(counts.first == counts_before.first + 1 && counts.second == counts_before.second + 1,
            "one released and one counted fallback expected");
        std::vector<::godot::String> before;
        for (std::int32_t index = 0; index < rendering.mesh_get_surface_count(first.mesh); ++index)
            before.push_back(::godot::UtilityFunctions::var_to_bytes(
                rendering.mesh_surface_get_arrays(first.mesh, index)).hex_encode());
        impl.evict_resource(rendering, 830, first);
        impl.evict_resource(rendering, 831, derived);
        check(impl.admit_resource(rendering, 830, first) && loads == 1, "released model must restore by one reload");
        check(impl.admit_resource(rendering, 831, derived) && loads == 1, "derived model must restore without a reload");
        impl.admission_model_.clear(); // reconcile_residency ends every admission batch this way
        std::vector<::godot::String> after;
        for (std::int32_t index = 0; index < rendering.mesh_get_surface_count(first.mesh); ++index)
            after.push_back(::godot::UtilityFunctions::var_to_bytes(
                rendering.mesh_surface_get_arrays(first.mesh, index)).hex_encode());
        check(after == before, "restored model must recreate exactly the same GPU mesh arrays");
        impl.evict_resource(rendering, 830, first);
        disk.meshes[0].submeshes[0].vertices[0].position.x += 7.0F;
        check(!impl.admit_resource(rendering, 830, first) && renderer.model_reload_failures() == failures_before + 1
                && !first.mesh.is_valid(),
            "a changed-on-disk model must refuse admission and count the failure");
        impl.admission_model_.clear();
        disk = authored;
        check(impl.admit_resource(rendering, 830, first), "a later valid restore must recover after a refused reload");
        for (const sim::AssetId asset : {830U, 831U})
            check(renderer.release(asset).has_value(), "model recipe release failed");
        renderer.set_model_loader({});
        return failures;
    }

    [[nodiscard]] static std::vector<std::string> verify(GodotRenderer& renderer) {
        std::vector<std::string> failures;
        const auto check = [&](const bool valid, const char* message) {
            if (!valid) failures.emplace_back(message);
        };
        auto& impl = *renderer.impl_;
        auto owner = std::make_shared<const assets::Model>(eawr_resource_churn_probe::plate(60.0F, 2, true));
        const auto* address = owner.get();
        const auto texture = eawr_resource_churn_probe::solid(255, 0, 0);
        const auto material = eawr_resource_churn_probe::unshaded("1.0, 0.0, 0.0");
        for (const sim::AssetId asset : {810U, 811U}) {
            check(renderer.upload(asset, ModelUpload{owner, ModelSurface{0, 1, false}},
                texture, material).has_value(), "production shared-model upload failed");
        }
        // The upload identity is hashed on a pool worker from shared snapshots that include the model; a worker still hashing
        // holds one more reference. Wait for both digests (the job drops its inputs before its digest is observable), then count.
        for (const sim::AssetId asset : {810U, 811U}) impl.resources_.at(asset).identity.wait();
        check(owner.use_count() == 3, "production uploads must retain the cache owner twice without copying");
        const auto shared_memory = renderer.recipe_memory();
        check(shared_memory.recipes == 2 && shared_memory.models == 1 && shared_memory.textures == 1
            && shared_memory.model_capacity == assets::payload_capacity(*owner),
            "production recipe probe must deduplicate shared models and textures");
        {
            auto temporary = eawr_resource_churn_probe::plate(40.0F);
            check(renderer.upload(812, temporary, texture, material).has_value(), "production fallback upload failed");
            if (impl.resources_.size() != 3) {
                check(false, "production fallback upload must retain exactly three resources");
                return failures;
            }
            const auto& kept = impl.resources_.at(812).recipe->model.snapshot();
            check(kept.get() != &temporary && kept.use_count() == 1,
                "reference upload must own exactly one independent model snapshot");
            temporary.meshes[0].submeshes[0].vertices[0].position.x = 99999.0F;
            check(kept->meshes[0].submeshes[0].vertices[0].position.x != 99999.0F,
                "fallback snapshot must not alias the caller model");
        }
        if (impl.resources_.size() != 3) {
            check(false, "production fixture must retain exactly three resources");
            return failures;
        }
        std::weak_ptr<const assets::Model> lifetime = owner;
        const auto retained_memory = renderer.recipe_memory();
        check(retained_memory.recipes == 3 && retained_memory.models == 2 && retained_memory.textures == 1,
            "production fallback must add one model and share the texture owner");
        owner.reset();
        auto& rendering = *::godot::RenderingServer::get_singleton();
        const auto mesh_bytes = [&](const auto& resource) {
            std::vector<::godot::String> bytes;
            const auto count = rendering.mesh_get_surface_count(resource.mesh);
            for (std::int32_t index = 0; index < count; ++index) {
                bytes.push_back(::godot::UtilityFunctions::var_to_bytes(
                    rendering.mesh_surface_get_arrays(resource.mesh, index)).hex_encode());
            }
            return bytes;
        };
        const auto* fallback = impl.resources_.at(812).recipe->model.retained();
        for (const sim::AssetId asset : {810U, 811U, 812U}) {
            auto& resource = impl.resources_.at(asset);
            const auto before = mesh_bytes(resource);
            check(before.size() == 1, "production fixture must upload only its selected surface");
            impl.evict_resource(rendering, asset, resource);
            check(!resource.mesh.is_valid(), "actual Resource mesh must be evicted");
            const auto evicted_memory = renderer.recipe_memory();
            check(evicted_memory.model_capacity == retained_memory.model_capacity
                && evicted_memory.texture_capacity == retained_memory.texture_capacity
                && evicted_memory.recipes == retained_memory.recipes,
                "GPU eviction must retain the same counted CPU recipe payload");
            check(!lifetime.expired(), "eviction must keep the cache owner alive after cache release");
            check(impl.admit_resource(rendering, asset, resource), "actual Resource re-admission failed");
            check(resource.mesh.is_valid() && mesh_bytes(resource) == before,
                "re-admission must recreate exactly the same GPU mesh arrays");
            check(resource.recipe->model.retained() == (asset == 812 ? fallback : address),
                "re-admission must preserve the retained model address");
        }
        check(impl.resources_.at(812).recipe->model.snapshot().use_count() == 1,
            "fallback re-admission must reuse its one snapshot");
        for (const sim::AssetId asset : {810U, 811U, 812U})
            check(renderer.release(asset).has_value(), "production recipe release failed");
        check(lifetime.expired(), "releasing both production uploads must release their shared model");
        const auto released_memory = renderer.recipe_memory();
        check(released_memory.recipes == 0 && released_memory.models == 0 && released_memory.textures == 0
            && released_memory.model_capacity.total_bytes() == 0 && released_memory.texture_capacity.total_bytes() == 0,
            "final recipe release must remove all counted CPU payload");
        return failures;
    }
};
} // namespace eawr::presentation::godot_backend::detail

namespace {

// A one-bone palette that moves the plate; read back as posed.
std::vector<presentation::animation::BonePose> moved_palette() {
    presentation::animation::BonePose posed;
    posed.skin_asset = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 25, 0, 0, 1};
    return std::vector<presentation::animation::BonePose>{posed};
}

} // namespace

std::int64_t EawrResourceChurnProbe::batch_collapsed() const {
    return renderer_ ? presentation::godot_backend::detail::ModelRecipeProbe::collapsed(*renderer_) : 0;
}

void EawrResourceChurnProbe::build_steps() {
    const ProbeAssets probe_assets{solid(255, 0, 0), solid(0, 255, 0), solid(0, 0, 255, 32),
        unshaded("1.0, 0.0, 0.0"), unshaded("0.0, 1.0, 0.0"), unshaded("0.0, 0.0, 1.0")};
    steps_.push_back({"model-recipe-lifecycle", [this] {
        renderer_ = std::make_unique<GodotRenderer>(*host_);
        const auto failures = presentation::godot_backend::detail::ModelRecipeProbe::verify(*renderer_);
        for (const auto& failure : failures) check(false, failure);
        evidence_.push_back(std::string("\"model_recipe_lifecycle\":") + (failures.empty() ? "true" : "false"));
        const auto texture_failures = presentation::godot_backend::detail::ModelRecipeProbe::verify_textures(*renderer_, report_path_);
        for (const auto& failure : texture_failures) check(false, failure);
        evidence_.push_back(std::string("\"texture_recipe_lifecycle\":") + (texture_failures.empty() ? "true" : "false"));
        const auto flag_failures = presentation::godot_backend::detail::ModelRecipeProbe::verify_engine_supplied(*host_);
        for (const auto& failure : flag_failures) check(false, failure);
        evidence_.push_back(std::string("\"engine_supplied_flags\":") + (flag_failures.empty() ? "true" : "false"));
        const auto model_failures = presentation::godot_backend::detail::ModelRecipeProbe::verify_models(*renderer_);
        for (const auto& failure : model_failures) check(false, failure);
        evidence_.push_back(std::string("\"model_reload_lifecycle\":") + (model_failures.empty() ? "true" : "false"));
        renderer_.reset();
    }, {}});
    if (model_recipes_only_) return;
    // Two members, one scaled, share a slot buffer. A mirrored third member must keep
    // its individual winding. The wall behind them receives the directional shadow.
    for (const int centre : {0, 30000}) {
        using Probe = presentation::godot_backend::detail::ModelRecipeProbe;
        const auto reference = std::make_shared<std::array<Ref<Image>, 2>>();
        const auto name = std::string("translated_hulls_") + std::to_string(centre);
        const auto scene_at = [centre](bool moved, bool singular = false) {
            using Fixed = sim::math::Fixed;
            auto scaled = lane(centre);
            scaled.rows[0][0] = Fixed::from_raw(Fixed::scale * 3 / 2);
            scaled.rows[2][2] = Fixed::from_raw(Fixed::scale * 5 / 4);
            if (singular) scaled.rows[1][1] = Fixed::from_raw(0);
            if (moved) scaled.rows[2][3] = Fixed::from_raw(100 * Fixed::scale);
            auto mirrored = lane(centre + 270);
            mirrored.rows[0][0] = Fixed::from_raw(-Fixed::scale);
            auto back = lane(centre);
            back.rows[1][3] = Fixed::from_raw(180 * Fixed::scale);
            std::vector<sim::RenderInstance> pieces{
                {1, 810, lane(centre - 270)}, {2, 810, scaled}, {3, 810, mirrored}, {4, 811, back}};
            return std::make_shared<const sim::RenderSnapshot>(moved ? 2 : 1, std::move(pieces));
        };
        for (const int arm : {0, 1, 2}) {
            const auto capture = [this, reference, name, arm](bool moved) {
                const auto image = viewport_->get_texture()->get_image();
                if (moved || arm == 2) renderer_.reset();
                if (image.is_null() || image->is_empty()) { check(false, "translated hull readback failed"); return; }
                auto& baseline = (*reference)[moved ? 1 : 0];
                if (!arm) {
                    if (moved && (*reference)[0].is_valid()) {
                        int motion{};
                        for (int y = 0; y < view_height; ++y) for (int x = 124; x < 196; ++x) {
                            const auto a = (*reference)[0]->get_pixel(x, y), b = image->get_pixel(x, y);
                            if ((a.r > a.b + 0.2F) != (b.r > b.b + 0.2F)) ++motion;
                        }
                        check(motion > 100, "moving the scaled hull must change the reference picture");
                    }
                    baseline = image;
                    return;
                }
                if (baseline.is_null()) return;
                int changed{}, peak{}, total{};
                std::array<int, 3> visible{};
                for (int y = 0; y < view_height; ++y) for (int x = 0; x < view_width; ++x) {
                    const auto a = baseline->get_pixel(x, y), b = image->get_pixel(x, y);
                    if (a.r > a.b + 0.2F) ++visible[x < 124 ? 0 : x < 196 ? 1 : 2];
                    const auto delta = [](const float u, const float v) { return static_cast<int>(std::lround(255 * std::abs(u-v))); };
                    const int r = delta(a.r, b.r), g = delta(a.g, b.g), blue = delta(a.b, b.b);
                    peak = std::max({peak, r, g, blue});
                    total += r + g + blue;
                    if (r || g || blue) ++changed;
                }
                check(*std::min_element(visible.begin(), visible.end()) > 100, "each translated hull must cover visible pixels");
                const auto mean = static_cast<double>(total) / (3 * view_width * view_height);
                evidence_.push_back("\"" + name + (moved ? "_left" : arm == 1 ? "_grouped" : "_no_cast") + "\":{\"changed\":"
                    + std::to_string(changed) + ",\"peak\":" + std::to_string(peak) + ",\"mean\":" + std::to_string(mean) + "}");
                if (arm == 1) check(changed <= 32 && mean <= 0.03, "grouped colour, depth or sun shadow changed");
                else check(changed > 100 && peak > 20, "shadow negative control must change visible pixels");
                if (moved || arm == 2) baseline.unref();
            };
            steps_.push_back({name + "_" + std::to_string(arm), [this, centre, arm, scene_at] {
                renderer_ = std::make_unique<GodotRenderer>(*host_);
                shader_fixture::Fixture fixture;
                fixture.hull();
                auto program = fixture.assemble();
                if (!program) { check(false, program.error().message); return; }
                check(program.value().batch == presentation::shader_material::BatchSupport::transform,
                    "the reflected hull must use transform registers");
                // Same compiled shader, with its default CPU register branch for the reference.
                if (arm == 0) program.value().derive_transform = false;
                auto resident = std::make_shared<presentation::shader_material::Resident>();
                resident->program = std::move(program).value();
                auto generation = std::make_shared<presentation::shader_activation::Generation>();
                presentation::shader_activation::EffectResult effect;
                effect.input.effect = "data/art/shaders/engine/invented";
                effect.variants.push_back({{}, presentation::shader_report::Route::translated, std::move(resident), {}});
                generation->effects.push_back(std::move(effect));
                renderer_->set_shader_generation(generation, {});
                presentation::FixedCamera camera;
                camera.width = view_width;
                camera.height = view_height;
                camera.eye = {static_cast<float>(centre), 0.0F, 800.0F};
                camera.target = {static_cast<float>(centre), 0.0F, 0.0F};
                renderer_->set_camera(camera);
                GodotRenderer::LightingState lighting;
                lighting.shadows = true;
                lighting.toward_light = {0.8F, 0.25F, 1.0F};
                lighting.shadow_max_distance = 1600.0F;
                lighting.shadow_atlas_size = 1024;
                renderer_->set_lighting(lighting);
                auto hull = plate(84.0F);
                auto& mesh = hull.meshes.front().submeshes.front();
                mesh.shader = "Engine/Invented.fx";
                // Keep the original single winding so a wrong mirror flip loses visible pixels.
                const auto loaded = renderer_->upload_shader_material(810, hull);
                check(loaded && loaded.value(), "translated test hull must upload");
                if (!loaded || !loaded.value()) return;
                renderer_->set_casts_shadows(810, arm != 2);
                auto wall = unshaded("1.0");
                wall.program = "shader_type spatial; render_mode ambient_light_disabled, cull_disabled;"
                    "void fragment(){ ALBEDO=vec3(0.7); }"
                    "void light(){ DIFFUSE_LIGHT += mix(vec3(0.1),vec3(1.0),ATTENUATION); }";
                check(renderer_->upload(811, plate(1500.0F), solid(255,255,255), wall).has_value(), "receiver must upload");
                renderer_->set_casts_shadows(811, false);
                const auto snapshot = scene_at(false);
                const bool before = presentation::hull_batching::enabled;
                presentation::hull_batching::enabled = arm != 0;
                for (int i = 0; i < 4; ++i) renderer_->submit(snapshot);
                const auto before_idle = renderer_->translation_work();
                renderer_->submit(snapshot);
                const auto after_idle = renderer_->translation_work();
                check(after_idle.parameter_calls == before_idle.parameter_calls && after_idle.cached >= before_idle.cached + 3,
                    "a retained unmoved hull must not resend shader parameters");
                check(Probe::grouped(*renderer_, 1) == (arm != 0) && Probe::grouped(*renderer_, 2) == (arm != 0)
                    && !Probe::grouped(*renderer_, 3) && batch_collapsed() == (arm == 0 ? 0 : 1),
                    "only the two positive transforms may share a draw");
                // The local eye and light have no inverse on this submit. Leaving
                // the group must not reveal stale private shader parameters.
                renderer_->submit(scene_at(false, true));
                check(!Probe::grouped(*renderer_, 2) && !Probe::visible(*renderer_, 2) && Probe::visible(*renderer_, 1),
                    "a singular hull must remain hidden on the first failed submit");
                renderer_->submit(snapshot);
                check(Probe::visible(*renderer_, 2), "a valid transform must restore the hull immediately");
                for (int i = 0; i < 3; ++i) renderer_->submit(snapshot);
                check(Probe::grouped(*renderer_, 2) == (arm != 0), "the recovered hull must be eligible again");
                renderer_->set_distance_fade(2, 0.5F);
                renderer_->submit(snapshot);
                check(!Probe::grouped(*renderer_, 2) && Probe::visible(*renderer_, 2),
                    "an individual distance fade takes the hull out of its group on the same submit");
                renderer_->set_distance_fade(2, 1.0F);
                for (int i = 0; i < 4; ++i) renderer_->submit(snapshot);
                check(Probe::grouped(*renderer_, 2) == (arm != 0), "the full-strength hull can group again");
                presentation::hull_batching::enabled = before;
            }, [capture] { capture(false); }});
            if (arm == 2) continue;
            // A new colour key ejects the scaled hull. Its private registers must describe
            // the new transform on this very submit, even after several hidden frames.
            steps_.push_back({name + "_leave_" + std::to_string(arm), [this, arm, scene_at] {
                const bool before = presentation::hull_batching::enabled;
                presentation::hull_batching::enabled = arm != 0;
                renderer_->set_unit_colorization(2, {0.25F, 0.5F, 0.75F});
                renderer_->submit(scene_at(true));
                check(!Probe::grouped(*renderer_, 2) && batch_collapsed() == 0, "the recoloured hull must leave immediately");
                presentation::hull_batching::enabled = before;
            }, [capture] { capture(true); }});
        }
    }
    steps_.push_back({"instanced-hull-lifecycle", [this] {
        renderer_ = std::make_unique<GodotRenderer>(*host_);
        const auto failures = presentation::godot_backend::detail::ModelRecipeProbe::verify_hulls(*renderer_);
        for (const auto& failure : failures) check(false, failure);
        renderer_.reset();
        // Diagnostic control: EAWR_CHURN_NO_BATCHING=1 runs the remaining steps with batching off, as before the default flip.
        if (OS::get_singleton()->get_environment("EAWR_CHURN_NO_BATCHING") == String("1")) presentation::hull_batching::enabled = false;
    }, {}});

    build_baseline_steps(probe_assets);
    build_upload_steps(probe_assets);
    build_churn_steps();
    build_churn_summary_step();
    build_unavailable_steps(probe_assets);
    build_skin_pose_steps();
    build_pose_retire_steps();
    build_skin_pose_release_step(probe_assets);
    build_shutdown_steps(probe_assets);
}

void EawrResourceChurnProbe::build_baseline_steps(const ProbeAssets& probe_assets) {
    const assets::Texture& red_texture = probe_assets.red_texture;
    const assets::Texture& blue_texture = probe_assets.blue_texture;
    const presentation::MaterialDescription& red_material = probe_assets.red_material;
    const presentation::MaterialDescription& blue_material = probe_assets.blue_material;
    // A throwaway renderer draws a plain and a skinned instance once, so
    // engine resources created lazily on the first 3D draw are in the
    // baseline; the baseline is then taken with no renderer alive.
    steps_.push_back({"warm-up", [=, this] {
        renderer_ = std::make_unique<GodotRenderer>(*host_);
        upload(red, plate(60.0F), red_texture, red_material);
        upload(skinned, plate(60.0F, 1, true), blue_texture, blue_material);
        submit(scene(1, {{1, red, -200}, {2, skinned, 200}}), 2);
    }, [this] { expect_drawn("warm-up"); }});
    steps_.push_back({"warm-up-destroyed", [this] {
        renderer_.reset();
        expected_drawn_ = 0;
    }, [this] {
        baseline_ = sample();
        record("baseline", baseline_);
        check(baseline_.objects == 0, "objects drawn with no renderer alive");
    }});
}

void EawrResourceChurnProbe::build_upload_steps(const ProbeAssets& probe_assets) {
    const assets::Texture& red_texture = probe_assets.red_texture;
    const assets::Texture& green_texture = probe_assets.green_texture;
    const assets::Texture& blue_texture = probe_assets.blue_texture;
    const presentation::MaterialDescription& red_material = probe_assets.red_material;
    const presentation::MaterialDescription& green_material = probe_assets.green_material;
    const presentation::MaterialDescription& blue_material = probe_assets.blue_material;
    // Shared references and replacement discipline.
    steps_.push_back({"upload-shared", [=, this] {
        renderer_ = std::make_unique<GodotRenderer>(*host_);
        upload(red, plate(60.0F), red_texture, red_material);
        upload(green, plate(60.0F), green_texture, green_material);
        upload(skinned, plate(60.0F, 1, true), blue_texture, blue_material);
        // The same content again is a second lease on the same RID bundle.
        upload(red, plate(60.0F), red_texture, red_material);
        check(references(red) == 2, "identical re-upload must share the live bundle");
        // Different content under the live ID is refused, not silently kept.
        const auto conflicting = renderer_->upload(red, plate(60.0F), green_texture, red_material);
        check(!conflicting && conflicting.error().code == presentation::diagnostic_codes::duplicate_asset,
            "a different texture under a live asset ID must fail with EAWR-RENDER-0002");
        check(references(red) == 2, "a refused conflicting upload must not change the lease count");
        expected_drawn_ = 0;
    }, [this] {
        with_assets_ = sample();
        record("with-assets", with_assets_);
        check(with_assets_.texture > baseline_.texture && with_assets_.buffer > baseline_.buffer,
            "uploaded textures and meshes must be visible in RenderingServer memory");
        evidence_.push_back("\"shared_references\":" + std::to_string(references(red)));
        evidence_.push_back(std::string("\"conflicting_upload_refused\":")
            + (count_code(presentation::diagnostic_codes::duplicate_asset) == 1 ? "true" : "false"));
    }});

    // A failed upload after GPU allocation leaves no RID behind.
    steps_.push_back({"failed-upload", [this] {
        const std::size_t before = renderer_->resources().size();
        const auto failed = renderer_->upload(partial, partially_invalid_plate(), solid(9, 9, 9, 64), unshaded("0.5, 0.5, 0.5"));
        check(!failed && failed.error().code == presentation::diagnostic_codes::upload_failed,
            "an out-of-range palette bone must fail the upload with EAWR-RENDER-0005");
        check(renderer_->resources().size() == before && references(partial) == 0,
            "a failed upload must not enter the registry");
    }, [this] {
        const Sample now = sample();
        record("failed-upload", now);
        check(now.texture == with_assets_.texture && now.buffer == with_assets_.buffer,
            "a failed upload must free its texture and partial mesh (RenderingServer memory "
            + std::to_string(now.texture) + "/" + std::to_string(now.buffer) + " vs "
            + std::to_string(with_assets_.texture) + "/" + std::to_string(with_assets_.buffer) + ")");
        evidence_.push_back(std::string("\"failed_upload_memory_restored\":")
            + (now.texture == with_assets_.texture && now.buffer == with_assets_.buffer ? "true" : "false"));
    }});
}

void EawrResourceChurnProbe::build_churn_steps() {
    // Repeated scene switching: shared assets, asset swaps, skinned
    // instances, unavailable assets, empty scenes and fresh entity IDs. The
    // fresh skinned entities are posed like a live sim poses spawned units,
    // and retired with clear_skin_pose once the next cycle starts, so the
    // pose store stays bounded while every cycle poses two new IDs.
    for (int cycle = 0; cycle < churn_cycles; ++cycle) {
        const sim::EntityId fresh = 1000 + static_cast<sim::EntityId>(cycle) * 4;
        const sim::EntityId retired = fresh - 4;
        const std::uint64_t tick = 100 + static_cast<std::uint64_t>(cycle) * 8;
        const std::vector<std::pair<std::shared_ptr<const sim::RenderSnapshot>, std::size_t>> scenes{
            {scene(tick, {{1, red, -480}, {2, red, -360}, {3, red, -240}, {4, red, -120}, {5, red, 0},
                {6, red, 120}, {7, green, 240}, {8, skinned, 360}, {9, skinned, 480}}), 9},
            {scene(tick + 1, {{1, red, -480}, {2, red, -360}, {3, red, -240}, {8, skinned, 360}}), 4},
            {scene(tick + 2, {}), 0},
            {scene(tick + 3, {{1, green, -480}, {2, green, -360}, {3, green, -240}, {4, green, -120},
                {5, green, 0}, {6, green, 120}, {7, red, 240}, {8, skinned, 360}, {9, skinned, 480}}), 9},
            {scene(tick + 4, {{1, red, -480}, {2, red, -360}, {3, red, -240}, {4, unavailable, -120},
                {5, unavailable, 0}, {6, unavailable, 120}, {7, unavailable_other, 240}, {8, skinned, 360}}), 4},
            {scene(tick + 5, {{fresh, red, -300}, {fresh + 1, green, -100}, {fresh + 2, skinned, 100},
                {fresh + 3, skinned, 300}}), 4},
        };
        for (std::size_t item = 0; item < scenes.size(); ++item) {
            const auto snapshot = scenes[item].first;
            const std::size_t expected = scenes[item].second;
            steps_.push_back({"churn-" + std::to_string(cycle) + "-" + std::to_string(item), [=, this] {
                if (item == 0 && cycle > 0) {
                    renderer_->clear_skin_pose(retired + 2);
                    renderer_->clear_skin_pose(retired + 3);
                }
                if (item == 5) {
                    const auto palette = moved_palette();
                    check(renderer_->set_skin_pose(fresh + 2, skinned, palette).has_value()
                        && renderer_->set_skin_pose(fresh + 3, skinned, palette).has_value(),
                        "fresh skinned entities must accept a pose");
                    churn_posed_ += 2;
                }
                submit(snapshot, expected);
            }, [=, this] { verify_churn_switch(cycle, item, expected, fresh); }, 2});
        }
    }
}

void EawrResourceChurnProbe::verify_churn_switch(
    const int cycle, const std::size_t item, const std::size_t expected, const sim::EntityId fresh) {
    const Sample now = sample();
    check(now.objects == static_cast<std::int64_t>(expected), "churn drew "
        + std::to_string(now.objects) + " objects, expected " + std::to_string(expected));
    ++churn_steps_;
    churn_frames_ += 2;
    churn_max_texture_ = std::max(churn_max_texture_, now.texture);
    const auto counts = renderer_->lifecycle_counts();
    check(counts.instances == expected, "churn left stale or missing registry instances");
    churn_max_poses_ = std::max(churn_max_poses_, counts.skin_poses);
    // Only the current cycle's two fresh skinned entities hold a
    // pose; a retired ID that kept one would grow this per cycle.
    check(counts.skin_poses == (item == 5 ? 2U : 0U),
        "churn holds " + std::to_string(counts.skin_poses) + " stored poses");
    if (item == 5) {
        // evidence() re-reads, so each answer is taken at once.
        for (const sim::EntityId entity : {fresh + 2, fresh + 3}) {
            const auto* read_back = evidence(entity);
            if (read_back && read_back->skeleton_posed) ++churn_posed_readback_;
        }
    }
    if (item == 0) {
        // Every full scene holds the same two skeletons; their
        // transform textures must not accumulate across switches.
        if (cycle == 0) {
            churn_full_ = now;
            record("churn-full-first", now);
        } else if (now.texture != churn_full_.texture || now.buffer != churn_full_.buffer) {
            ++churn_texture_drift_;
        }
        check(counts.skeletons + counts.skeleton_free == 2, "a full scene must hold exactly two live skeleton holders");
    }
    if (item == 2) {
        check(now.texture == with_assets_.texture && now.buffer == with_assets_.buffer,
            "an empty scene must hold exactly the uploaded assets' memory");
        check(counts.skeletons == 0 && counts.skeleton_free == 0, "an empty scene must hold no skeleton");
    }
}

void EawrResourceChurnProbe::build_churn_summary_step() {
    steps_.push_back({"churn-summary", [this] {
        const sim::EntityId last = 1000 + static_cast<sim::EntityId>(churn_cycles - 1) * 4;
        renderer_->clear_skin_pose(last + 2);
        renderer_->clear_skin_pose(last + 3);
        submit(scene(900, {}), 0);
    }, [this] {
        const Sample now = sample();
        record("after-churn", now);
        check(churn_texture_drift_ == 0, "RenderingServer memory drifted across full-scene switches");
        check(now.texture == with_assets_.texture && now.buffer == with_assets_.buffer,
            "churn must return RenderingServer memory to the uploaded assets");
        check(renderer_->resources().size() == 3 && references(red) == 2,
            "churn must not change the resource registry");
        const std::size_t poses_after = renderer_->lifecycle_counts().skin_poses;
        check(poses_after == 0, "retired churn entities must leave no stored pose");
        check(churn_posed_readback_ == churn_posed_, "every posed fresh entity must read back as posed");
        evidence_.push_back("\"churn\":{\"cycles\":" + std::to_string(churn_cycles) + ",\"switches\":"
            + std::to_string(churn_steps_) + ",\"frames\":" + std::to_string(churn_frames_)
            + ",\"full_scene_memory_drift\":" + std::to_string(churn_texture_drift_)
            + ",\"max_texture_memory\":" + std::to_string(churn_max_texture_)
            + ",\"posed_fresh_entities\":" + std::to_string(churn_posed_)
            + ",\"posed_readback\":" + std::to_string(churn_posed_readback_)
            + ",\"max_skin_poses\":" + std::to_string(churn_max_poses_)
            + ",\"skin_poses_after\":" + std::to_string(poses_after) + "}");
    }});
}

void EawrResourceChurnProbe::build_unavailable_steps(const ProbeAssets& probe_assets) {
    const assets::Texture& red_texture = probe_assets.red_texture;
    const presentation::MaterialDescription& green_material = probe_assets.green_material;
    // Unavailable asset: the stale instance goes at once; a steady wait is
    // reported once; the entity recovers when the asset arrives.
    const auto waiting = scene(1000, {{1, red, -240}, {2, late, 0}, {3, red, 240}, {4, unavailable, 120}});
    const auto recovered_scene = scene(1001, {{1, red, -240}, {2, late, 0}, {3, red, 240}});
    steps_.push_back({"unavailable-before", [this] {
        submit(scene(999, {{1, red, -240}, {2, red, 0}, {3, red, 240}}), 3);
    }, [this] { expect_drawn("unavailable-before"); }});
    // A sentinel diagnostic just before the wait: a steady wait may add its
    // two reports once, but must not rotate the sentinel out of the bounded
    // history or change its tail while the scene is unchanged.
    constexpr std::string_view sentinel = "renderer asset 2 is already uploaded with different";
    steps_.push_back({"unavailable-replacement", [=, this] {
        const auto conflicting = renderer_->upload(green, plate(60.0F), red_texture, green_material);
        check(!conflicting && conflicting.error().code == presentation::diagnostic_codes::duplicate_asset,
            "sentinel conflicting upload must be refused");
        submit(waiting, 2);
        check(renderer_->lifecycle_counts().missing_asset_waits == 2, "two entities must wait on unloaded assets");
    }, [=, this] {
        expect_drawn("unavailable-replacement");
        steady_tail_ = tail(3);
        check(steady_tail_.size() == 3 && steady_tail_[0].find(sentinel) != std::string::npos
                && steady_tail_[1].find("unloaded renderer asset 77") != std::string::npos
                && steady_tail_[2].find("unloaded renderer asset 404") != std::string::npos,
            "the wait must be reported once per entity right after the sentinel");
    }});
    for (int frame = 0; frame < steady_missing_frames; ++frame) {
        steps_.push_back({"unavailable-steady-" + std::to_string(frame), [=, this] { submit(waiting, 2); },
            [] {}, 1});
    }
    steps_.push_back({"unavailable-steady-summary", [=, this] { submit(waiting, 2); }, [=, this] {
        expect_drawn("unavailable-steady");
        const std::vector<std::string> now = tail(3);
        const bool unchanged = now == steady_tail_;
        check(unchanged, "a steady wait must not add diagnostics on every submit");
        check(has_message(sentinel), "the sentinel must survive the steady wait in the bounded history");
        evidence_.push_back("\"steady_missing\":{\"frames\":" + std::to_string(steady_missing_frames + 2)
            + ",\"history_tail_unchanged\":" + (unchanged ? "true" : "false")
            + ",\"sentinel_retained\":" + (has_message(sentinel) ? "true" : "false") + "}");
    }});
    steps_.push_back({"unavailable-recovery", [=, this] {
        upload(late, plate(60.0F, 2), solid(255, 255, 0), unshaded("1.0, 1.0, 0.0"));
        submit(recovered_scene, 3, 4);
        check(renderer_->lifecycle_counts().missing_asset_waits == 0, "recovered entities must stop waiting");
    }, [this] {
        expect_drawn("unavailable-recovery");
        const auto* item = evidence(2);
        check(item && item->asset_id == late && item->mesh_surfaces == 2,
            "the recovered entity must draw the arrived two-surface asset");
    }});
    // Explicit replacement: new content under the same ID needs release first.
    steps_.push_back({"replacement", [=, this] {
        const auto refused = renderer_->upload(late, plate(60.0F, 3), solid(255, 255, 0), unshaded("1.0, 1.0, 0.0"));
        check(!refused && refused.error().code == presentation::diagnostic_codes::duplicate_asset,
            "new content under a live ID must be refused");
        check(renderer_->release(late).has_value(), "release of the late asset");
        check(renderer_->instance_count() == 2, "releasing a live asset must remove its instance immediately");
        upload(late, plate(60.0F, 3), solid(255, 255, 0), unshaded("1.0, 1.0, 0.0"));
        submit(recovered_scene, 3, 5);
    }, [this] {
        expect_drawn("replacement");
        const auto* item = evidence(2);
        check(item && item->mesh_surfaces == 3, "the replaced asset's new three-surface mesh must be drawn");
        evidence_.push_back(std::string("\"replacement_reads_back_new_mesh\":")
            + (item && item->mesh_surfaces == 3 ? "true" : "false"));
    }});
    // Live release while referenced, then recovery by re-upload.
    steps_.push_back({"live-release", [=, this] {
        check(renderer_->release(late).has_value(), "live release");
        check(renderer_->instance_count() == 2, "live release must remove the instance before the next submit");
        submit(recovered_scene, 2);
    }, [this] { expect_drawn("live-release"); }});
    steps_.push_back({"live-release-recovery", [=, this] {
        upload(late, plate(60.0F), solid(255, 255, 0), unshaded("1.0, 1.0, 0.0"));
        submit(recovered_scene, 3);
    }, [this] { expect_drawn("live-release-recovery"); }});
}

void EawrResourceChurnProbe::build_skin_pose_steps() {
    // Skin poses end with their asset: a pose left pending on an entity must
    // not bind to a later re-upload of the same asset ID.
    steps_.push_back({"skin-pose-pending", [this] {
        presentation::animation::BonePose posed;
        posed.skin_asset = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 25, 0, 0, 1};
        const std::vector<presentation::animation::BonePose> palette{posed};
        check(renderer_->set_skin_pose(20, skinned, palette).has_value(), "pending pose for entity 20");
        check(renderer_->set_skin_pose(21, skinned, palette).has_value(), "pending pose for entity 21");
        submit(scene(1100, {{21, skinned, 0}}), 1);
    }, [this] {
        expect_drawn("skin-pose-control");
        const auto* item = evidence(21);
        // Positive control: the read-back sees a bound pose.
        check(item && item->skeleton_bones == 1 && item->skeleton_posed, "a bound pose must read back as posed");
    }});
    steps_.push_back({"skin-pose-absence", [this] {
        submit(scene(1101, {}), 0);
        submit(scene(1102, {{21, skinned, 0}}), 1);
    }, [this] {
        expect_drawn("skin-pose-absence");
        const auto* item = evidence(21);
        check(item && item->skeleton_posed, "a posed entity returning after an absence keeps its pose");
    }});
}

void EawrResourceChurnProbe::build_pose_retire_steps() {
    // Retiring posed entities: absence alone keeps every pose (the store
    // cannot tell a retired ID from a briefly absent one), so this is the
    // growth a live sim would see; clear_skin_pose ends it, and clearing a
    // live instance returns its skeleton to rest.
    constexpr std::size_t retiring = 40;
    constexpr sim::EntityId first_retiring = 3000;
    steps_.push_back({"skin-pose-retire-spawn", [=, this] {
        pose_base_ = renderer_->lifecycle_counts().skin_poses;
        std::vector<Member> members{{21, skinned, -480}, {22, skinned, 480}};
        const auto palette = moved_palette();
        check(renderer_->set_skin_pose(22, skinned, palette).has_value(), "pose for live entity 22");
        for (std::size_t index = 0; index < retiring; ++index) {
            const sim::EntityId entity = first_retiring + index;
            check(renderer_->set_skin_pose(entity, skinned, palette).has_value(), "pose for retiring entity");
            members.push_back({entity, skinned, -468 + static_cast<std::int64_t>(index) * 24});
        }
        submit(scene(1110, members), retiring + 2);
    }, [=, this] {
        expect_drawn("skin-pose-retire-spawn");
        std::size_t posed = 0;
        for (std::size_t index = 0; index < retiring; ++index) {
            const auto* item = evidence(first_retiring + index);
            if (item && item->skeleton_posed) ++posed;
        }
        check(posed == retiring, "every retiring entity must read back as posed");
        check(renderer_->lifecycle_counts().skin_poses == pose_base_ + retiring + 1, "spawned poses are stored");
    }});
    steps_.push_back({"skin-pose-retire-absent", [this] {
        submit(scene(1111, {{21, skinned, -200}, {22, skinned, 200}}), 2);
    }, [=, this] {
        expect_drawn("skin-pose-retire-absent");
        const std::size_t kept = renderer_->lifecycle_counts().skin_poses - pose_base_ - 1;
        check(kept == retiring, "absent entities keep their poses until cleared");
        evidence_.push_back("\"pose_retire\":{\"posed\":" + std::to_string(retiring)
            + ",\"kept_while_absent\":" + std::to_string(kept));
    }});
    steps_.push_back({"skin-pose-retire-clear", [=, this] {
        for (std::size_t index = 0; index < retiring; ++index) renderer_->clear_skin_pose(first_retiring + index);
        renderer_->clear_skin_pose(22);
        renderer_->clear_skin_pose(9999); // no pose: nothing to end
        submit(scene(1112, {{21, skinned, -200}, {22, skinned, 200}}), 2);
    }, [this] {
        expect_drawn("skin-pose-retire-clear");
        const std::size_t after = renderer_->lifecycle_counts().skin_poses;
        check(after == pose_base_, "clear_skin_pose must end every retired pose");
        const auto* live = evidence(22);
        const bool rest = live && live->skeleton_bones == 1 && !live->skeleton_posed;
        check(rest, "clearing a live entity's pose must return its skeleton to rest");
        const auto* kept = evidence(21);
        const bool untouched = kept && kept->skeleton_posed;
        check(untouched, "clearing other entities must not touch entity 21's pose");
        evidence_.back() += ",\"after_clear\":" + std::to_string(after - pose_base_)
            + ",\"cleared_live_reads_rest\":" + (rest ? "true" : "false")
            + ",\"other_pose_kept\":" + (untouched ? "true" : "false") + "}";
    }});
}

void EawrResourceChurnProbe::build_skin_pose_release_step(const ProbeAssets& probe_assets) {
    const assets::Texture& blue_texture = probe_assets.blue_texture;
    const presentation::MaterialDescription& blue_material = probe_assets.blue_material;
    steps_.push_back({"skin-pose-release", [=, this] {
        submit(scene(1103, {}), 0);
        const std::size_t poses = renderer_->lifecycle_counts().skin_poses;
        check(poses >= 2, "both poses must be stored before the release");
        check(renderer_->release(skinned).has_value(), "release of the skinned asset");
        check(renderer_->lifecycle_counts().skin_poses == poses - 2, "poses must end with their asset");
        upload(skinned, plate(60.0F, 1, true), blue_texture, blue_material);
        submit(scene(1104, {{20, skinned, -200}, {21, skinned, 200}}), 2);
    }, [this] {
        expect_drawn("skin-pose-release");
        const auto* first = evidence(20);
        const bool first_rest = first && first->skeleton_bones == 1 && !first->skeleton_posed;
        const auto* second = evidence(21);
        const bool second_rest = second && second->skeleton_bones == 1 && !second->skeleton_posed;
        check(first_rest && second_rest, "a re-uploaded asset must not inherit poses from its released predecessor");
        evidence_.push_back(std::string("\"stale_pose_after_reupload\":") + (first_rest && second_rest ? "false" : "true"));
    }});
}

void EawrResourceChurnProbe::build_shutdown_steps(const ProbeAssets& probe_assets) {
    const assets::Texture& red_texture = probe_assets.red_texture;
    const presentation::MaterialDescription& red_material = probe_assets.red_material;
    // Shutdown with live shared, skinned and recovered instances.
    steps_.push_back({"shutdown", [this] {
        submit(scene(1200, {{1, red, -360}, {2, red, -120}, {3, green, 120}, {4, skinned, 360}, {5, late, 0}}), 5);
        const auto counts = renderer_->lifecycle_counts();
        evidence_.push_back("\"shutdown_live\":{\"assets\":" + std::to_string(counts.assets) + ",\"instances\":"
            + std::to_string(counts.instances) + ",\"skeletons\":" + std::to_string(counts.skeletons)
            + ",\"skeleton_free\":" + std::to_string(counts.skeleton_free) + ",\"skin_poses\":" + std::to_string(counts.skin_poses) + ",\"red_references\":"
            + std::to_string(references(red)) + "}");
        renderer_.reset();
        expected_drawn_ = 0;
    }, [this] {
        after_shutdown_ = sample();
        record("after-shutdown", after_shutdown_);
        check(after_shutdown_.objects == 0, "no object may be drawn after the renderer is destroyed");
        check(after_shutdown_.texture == baseline_.texture && after_shutdown_.buffer == baseline_.buffer,
            "shutdown must return RenderingServer memory to the baseline");
    }});
    // A fresh renderer on the same host after shutdown draws and releases.
    steps_.push_back({"restart", [=, this] {
        renderer_ = std::make_unique<GodotRenderer>(*host_);
        upload(red, plate(60.0F), red_texture, red_material);
        submit(scene(1300, {{1, red, -200}, {2, red, 0}, {3, red, 200}}), 3);
    }, [this] { expect_drawn("restart"); }});
    steps_.push_back({"restart-release", [this] {
        check(renderer_->release(red).has_value(), "restart release");
        check(renderer_->resources().empty() && renderer_->instance_count() == 0,
            "the final release must empty the registry and instances");
        renderer_.reset();
        expected_drawn_ = 0;
    }, [this] {
        after_restart_ = sample();
        record("after-restart", after_restart_);
        check(after_restart_.objects == 0 && after_restart_.texture == baseline_.texture
                && after_restart_.buffer == baseline_.buffer,
            "the restarted renderer must also return RenderingServer to the baseline");
    }});
}
