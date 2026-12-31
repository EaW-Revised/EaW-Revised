#include "eawr/presentation/particles/particles.hpp"
#include "eawr/presentation/particles/prewarmed_capacity.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <limits>
#include <new>
#include <stdexcept>

// CPU behavior is ported from the MIT-licensed alo-viewer revision
// 9bb0053919cc5df8377610d4f91b11d956d6c2f4. DirectX matrices and renderer
// ownership are intentionally replaced by portable presentation values.

namespace eawr::presentation::particles {
namespace {

constexpr float pi=3.14159265358979323846F;
constexpr std::uint8_t acceleration_modifier=1U, inward_modifier=2U, wind_modifier=4U;

class PhaseTimer final {
public:
    explicit PhaseTimer(double* destination) : destination_(destination) {
        if (destination_ != nullptr) start_ = std::chrono::steady_clock::now();
    }
    ~PhaseTimer() {
        if (destination_ != nullptr) *destination_ += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start_).count();
    }
private:
    double* destination_;
    std::chrono::steady_clock::time_point start_{};
};

Vec3 operator+(const Vec3 a,const Vec3 b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
Vec3 operator-(const Vec3 a,const Vec3 b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
Vec3 operator*(const Vec3 a,const float b){return {a.x*b,a.y*b,a.z*b};}
Vec3& operator+=(Vec3& a,const Vec3 b){a=a+b;return a;}
float length(const Vec3 value){return std::sqrt(value.x*value.x+value.y*value.y+value.z*value.z);}
Vec3 normalized(const Vec3 value){const auto magnitude=length(value);return magnitude>1.0e-12F?value*(1.0F/magnitude):Vec3{};}
Vec3 transformed(const Basis3& basis,const Vec3 value){return basis.x*value.x+basis.y*value.y+basis.z*value.z;}
float dot(const Vec3 a,const Vec3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
Vec3 cross(const Vec3 a,const Vec3 b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
bool same(const Vec3 a,const Vec3 b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
bool same(const Basis3& a,const Basis3& b){return same(a.x,b.x)&&same(a.y,b.y)&&same(a.z,b.z);}
Basis3 interpolate_basis(const Basis3& first,const Basis3& last,const float fraction){
    if(same(first,last)||fraction>=1)return last;
    if(fraction<=0)return first;
    // PS-10, PSE-WALK-FRAME: normalized quaternion interpolation of the rigid frame.
    const auto quaternion=[](const Basis3& b){
        Vec4 q;const float trace=b.x.x+b.y.y+b.z.z;
        if(trace>0){const float scale=2*std::sqrt(trace+1);q={
            (b.y.z-b.z.y)/scale,(b.z.x-b.x.z)/scale,(b.x.y-b.y.x)/scale,scale/4};}
        else if(b.x.x>b.y.y&&b.x.x>b.z.z){const float scale=2*std::sqrt(std::max(0.0F,1+b.x.x-b.y.y-b.z.z));
            if(scale==0)return Vec4{0,0,0,1};
            q={scale/4,(b.y.x+b.x.y)/scale,(b.z.x+b.x.z)/scale,(b.y.z-b.z.y)/scale};}
        else if(b.y.y>b.z.z){const float scale=2*std::sqrt(std::max(0.0F,1+b.y.y-b.x.x-b.z.z));
            if(scale==0)return Vec4{0,0,0,1};
            q={(b.y.x+b.x.y)/scale,scale/4,(b.z.y+b.y.z)/scale,(b.z.x-b.x.z)/scale};}
        else{const float scale=2*std::sqrt(std::max(0.0F,1+b.z.z-b.x.x-b.y.y));
            if(scale==0)return Vec4{0,0,0,1};
            q={(b.z.x+b.x.z)/scale,(b.z.y+b.y.z)/scale,scale/4,(b.x.y-b.y.x)/scale};}
        return q;
    };
    const Vec3 first_scale{length(first.x),length(first.y),length(first.z)};
    const Vec3 last_scale{length(last.x),length(last.y),length(last.z)};
    if(first_scale.x<=1e-12F||first_scale.y<=1e-12F||first_scale.z<=1e-12F||
       last_scale.x<=1e-12F||last_scale.y<=1e-12F||last_scale.z<=1e-12F)return last;
    const Basis3 first_rotation{first.x*(1/first_scale.x),first.y*(1/first_scale.y),first.z*(1/first_scale.z)};
    const Basis3 last_rotation{last.x*(1/last_scale.x),last.y*(1/last_scale.y),last.z*(1/last_scale.z)};
    const auto a=quaternion(first_rotation);auto b=quaternion(last_rotation);
    if(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w<0)b={-b.x,-b.y,-b.z,-b.w};
    Vec4 q{a.x+(b.x-a.x)*fraction,a.y+(b.y-a.y)*fraction,
        a.z+(b.z-a.z)*fraction,a.w+(b.w-a.w)*fraction};
    const float magnitude=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
    if(magnitude<=1e-12F)return last;
    q={q.x/magnitude,q.y/magnitude,q.z/magnitude,q.w/magnitude};
    Basis3 rotation{{1-2*(q.y*q.y+q.z*q.z),2*(q.x*q.y+q.z*q.w),2*(q.x*q.z-q.y*q.w)},
        {2*(q.x*q.y-q.z*q.w),1-2*(q.x*q.x+q.z*q.z),2*(q.y*q.z+q.x*q.w)},
        {2*(q.x*q.z+q.y*q.w),2*(q.y*q.z-q.x*q.w),1-2*(q.x*q.x+q.y*q.y)}};
    // PS-10/PS-15: rotating a host does not discard its authored spatial scale.
    const Vec3 scale=first_scale+(last_scale-first_scale)*fraction;
    rotation.x=rotation.x*scale.x;rotation.y=rotation.y*scale.y;rotation.z=rotation.z*scale.z;
    return rotation;
}
bool finite(const Vec3 value){return std::isfinite(value.x)&&std::isfinite(value.y)&&std::isfinite(value.z);}
bool finite(const Vec4 value){return finite(Vec3{value.x,value.y,value.z})&&std::isfinite(value.w);}
bool finite(const Basis3& basis){return finite(basis.x)&&finite(basis.y)&&finite(basis.z);}
bool finite(const MeshFrame& frame){return finite(frame.origin)&&finite(frame.basis);}
bool finite(const PropertyGroup& group){return finite(group.point)&&finite(group.direction)&&
    std::isfinite(group.magnitude_min)&&std::isfinite(group.magnitude_max)&&
    std::isfinite(group.radius_min)&&std::isfinite(group.radius_max)&&finite(group.range_min)&&
    finite(group.range_max)&&std::isfinite(group.angle_min)&&std::isfinite(group.angle_max)&&
    std::isfinite(group.spherical_radius_min)&&std::isfinite(group.spherical_radius_max)&&
    std::isfinite(group.cylinder_radius)&&std::isfinite(group.cylinder_height_min)&&
    std::isfinite(group.cylinder_height_max)&&std::isfinite(group.pinch_fraction)&&std::isfinite(group.torus_radius)&&std::isfinite(group.tube_radius);}
bool finite(const ScalarTrack& track){return std::all_of(track.keys.begin(),track.keys.end(),
    [](const ScalarKey& key){return std::isfinite(key.time)&&std::isfinite(key.value);});}
bool finite(const EmitterDefinition& emitter){return std::isfinite(emitter.particles_per_interval)&&
    std::isfinite(emitter.mesh_surface_offset)&&
    std::isfinite(emitter.spawn_interval)&&std::isfinite(emitter.start_delay)&&std::isfinite(emitter.stop_time)&&
    std::isfinite(emitter.skip_time)&&std::isfinite(emitter.freeze_time)&&
    std::isfinite(emitter.inherited_velocity_scale)&&std::isfinite(emitter.max_inherited_velocity)&&
    finite(emitter.position)&&finite(emitter.velocity)&&std::isfinite(emitter.lifetime)&&
    std::isfinite(emitter.lifetime_variation)&&(!emitter.lifetime_range||
        (std::isfinite(emitter.lifetime_range->minimum)&&std::isfinite(emitter.lifetime_range->maximum)))&&
    std::isfinite(emitter.inward_speed)&&finite(emitter.acceleration)&&std::isfinite(emitter.gravity)&&
    std::isfinite(emitter.inward_acceleration)&&std::isfinite(emitter.wind_response)&&
    std::isfinite(emitter.terrain_elasticity)&&finite(emitter.red)&&finite(emitter.green)&&finite(emitter.blue)&&
    finite(emitter.alpha)&&finite(emitter.size)&&std::isfinite(emitter.size_variation)&&finite(emitter.uv_index)&&
    finite(emitter.rotation_rate)&&std::isfinite(emitter.rotation_variation)&&std::isfinite(emitter.random_rotation_average)&&
    std::isfinite(emitter.random_rotation_variation)&&finite(emitter.color_variance);}
float saturated(const float value){return std::clamp(value,0.0F,1.0F);}
float mix(const float first,const float last,float amount,const Interpolation interpolation){
    amount=saturated(amount);if(interpolation==Interpolation::step)return first;
    if(interpolation==Interpolation::smooth)amount=amount*amount*(3.0F-2.0F*amount);
    return first+(last-first)*amount;
}
float sample_track(const ScalarTrack& track,const float time,const float fallback=0.0F){
    if (track.samples) {
        // PS-55: lookup spans 31 intervals although construction divides by 32.
        const auto& samples = *track.samples;
        const float position = saturated(time) * static_cast<float>(samples.size() - 1);
        const auto index = static_cast<std::size_t>(position);
        if (index == 0) return samples.front();
        if (index >= samples.size() - 1) return samples.back();
        const float weight = position - static_cast<float>(index);
        return samples[index] * (1.0F - weight) + samples[index + 1] * weight;
    }
    if(track.keys.empty()){return fallback;}
    if(track.keys.size()==1||time<=track.keys.front().time){return track.keys.front().value;}
    const auto next=std::find_if(track.keys.begin()+1,track.keys.end(),[&](const ScalarKey& key){return time<=key.time;});
    if(next==track.keys.end()){return track.keys.back().value;}
    const auto& previous=*(next-1);
    const auto width=next->time-previous.time;return width>0?mix(previous.value,next->value,(time-previous.time)/width,track.interpolation):next->value;
}
std::uint8_t color_byte(const float value){
    return static_cast<std::uint8_t>(saturated(value)*255.0F);
}
bool varying_track(const ScalarTrack& track){
    // PS-55: cached values and even their blend can vary despite equal keys.
    if(track.samples)return true;
    // Check interior keys too: a pulse often starts and ends at the same value.
    return track.keys.size()>1&&std::any_of(track.keys.begin()+1,track.keys.end(),
        [&](const ScalarKey& key){return key.value!=track.keys.front().value;});
}
float curve_age(const Particle& particle,const AloParticleVersion version,const float now,const float elapsed){
    if(version==AloParticleVersion::legacy_v1){
        if(particle.inverse_lifetime<=0)return 1.0F;
        return elapsed>0?saturated(elapsed*particle.inverse_lifetime):0.0F;
    }
    const float lifetime=particle.death_time-particle.spawn_time;
    return lifetime>0?saturated((now-particle.spawn_time)/lifetime):1.0F;
}
using ColorCache=std::array<std::array<std::uint8_t,4>,32>;
void legacy_color_cache(const ScalarTrack& track,ColorCache& cache,const std::size_t channel){
    // PS-53: authored byte interpolation is quantized at each i/32 sample.
    for(std::size_t i=0;i<cache.size();++i){
        auto& sample=cache[i][channel];
        const float age=static_cast<float>(i)/32.0F;
        if(track.keys.empty()){sample=255;continue;}
        const auto next=std::find_if(track.keys.begin()+1,track.keys.end(),
            [&](const ScalarKey& key){return age<=key.time;});
        if(age<=track.keys.front().time||track.keys.size()==1){
            sample=color_byte(track.keys.front().value);continue;
        }
        if(next==track.keys.end()){sample=color_byte(track.keys.back().value);continue;}
        const auto& previous=*(next-1);
        const float width=next->time-previous.time;
        float weight=width>0?saturated((age-previous.time)/width):0.0F;
        if(track.interpolation==Interpolation::step)weight=0.0F;
        else if(track.interpolation==Interpolation::smooth)weight=(1.0F-std::cos(pi*weight))*0.5F;
        const float first=static_cast<float>(color_byte(previous.value));
        const float last=static_cast<float>(color_byte(next->value));
        const float t=width>0?(age-previous.time)/width:1.0F;
        const float value=first+(last-first)*(track.interpolation==Interpolation::linear?t:weight);
        sample=static_cast<std::uint8_t>(std::clamp(value,0.0F,255.0F));
    }
}
Color cached_color(const ColorCache& cache,const float relative,const Color& offset){
    // PS-53: share the age lookup, but truncate each interpolated byte before its own offset.
    const float position=saturated(relative)*31.0F;
    const auto index=static_cast<std::size_t>(position);
    const auto channel=[](const float value,const float variation){
        return std::clamp(value+variation,0.0F,255.0F)/255;
    };
    if(index==0||index>=31){
        const auto& held=index==0?cache.front():cache.back();
        return {channel(held[0],offset.x),channel(held[1],offset.y),
                channel(held[2],offset.z),channel(held[3],offset.w)};
    }
    const auto& first=cache[index];
    const auto& last=cache[index+1];
    const float weight=position-static_cast<float>(index);
    const auto sample=[&](const std::size_t i){
        return std::trunc(static_cast<float>(first[i])*(1.0F-weight)+static_cast<float>(last[i])*weight);
    };
    return {channel(sample(0),offset.x),channel(sample(1),offset.y),
            channel(sample(2),offset.z),channel(sample(3),offset.w)};
}
bool has(const EmitterDefinition& emitter,const std::uint32_t id){return std::find(emitter.modifier_ids.begin(),emitter.modifier_ids.end(),id)!=emitter.modifier_ids.end();}
void saturating_add(std::size_t& target,const std::size_t value){
    target=value>std::numeric_limits<std::size_t>::max()-target?
        std::numeric_limits<std::size_t>::max():target+value;
}
// FoC takes the atlas cell as the integer part of the sampled UV track value
// (docs/rendering.md, "V1 particle size and bump lighting"), not the nearest cell.
int safe_truncated_index(const float value){
    if(!std::isfinite(value))return 0;
    if(value>=static_cast<float>(std::numeric_limits<int>::max()))return std::numeric_limits<int>::max();
    if(value<=static_cast<float>(std::numeric_limits<int>::min()))return std::numeric_limits<int>::min();
    return static_cast<int>(value);
}

} // namespace

core::Result<void> validate_mesh_binding(const MeshBinding& binding,const MeshSpawnMode required_mode){
    const auto fail=[](const std::string& message){return core::Result<void>::failure({
        std::string(diagnostic_codes::invalid_value),core::Severity::error,message,{},{},{},{}});};
    if(!finite(binding.frame))return fail("mesh frame contains a non-finite value");
    if(binding.geometry.submeshes.empty()||
       binding.geometry.submeshes.size()>std::numeric_limits<std::uint32_t>::max())
        return fail("mesh has no submeshes or too many submeshes");
    std::size_t total{};
    for(const auto& submesh:binding.geometry.submeshes){
        if(submesh.vertices.empty()||submesh.vertices.size()>std::numeric_limits<std::uint32_t>::max())
            return fail("mesh submesh has no vertices or too many vertices");
        if(submesh.vertices.size()>std::numeric_limits<std::size_t>::max()-total)
            return fail("mesh vertex count overflows");
        total+=submesh.vertices.size();
        if(total>std::numeric_limits<std::uint32_t>::max())
            return fail("mesh total vertex count exceeds the bounded source count");
        for(const auto& vertex:submesh.vertices)
            if(!finite(vertex.position)||!finite(vertex.normal))
                return fail("mesh vertex contains a non-finite value");
        if(submesh.triangle_indices.size()%3!=0)
            return fail("mesh submesh has an incomplete triangle");
        if(required_mode==MeshSpawnMode::random_surface&&submesh.triangle_indices.empty())
            return fail("surface emission requires triangles in every submesh");
        if(submesh.triangle_indices.size()/3>std::numeric_limits<std::uint32_t>::max())
            return fail("mesh has too many triangles");
        for(const auto index:submesh.triangle_indices)
            if(index>=submesh.vertices.size())return fail("mesh triangle index is out of range");
    }
    return core::Result<void>::success();
}

CpuSystem::CpuSystem(SystemDefinition definition,const std::uint32_t seed,const std::size_t max_particles,
                     std::optional<MeshBinding> mesh_binding,const ParticleStorage storage)
    :definition_(std::move(definition)),random_state_(seed?seed:1U),max_particles_(max_particles),
     mesh_binding_(std::move(mesh_binding)){
    // PL-01, PS-47: keep raw decode separate from the legacy post-load runtime.
    if(definition_.version==AloParticleVersion::legacy_v1){
        for(auto& emitter:definition_.emitters)
            if(finite(emitter))emitter.lifetime_range=postload_lifetime_range(emitter);
    }
    if(mesh_binding_){
        bool surface{};
        for(const auto& emitter:definition_.emitters)
            surface|=emitter.creator_id==35&&emitter.mesh_mode==MeshSpawnMode::random_surface;
        if(!validate_mesh_binding(*mesh_binding_,surface?MeshSpawnMode::random_surface:MeshSpawnMode::random_vertex))
            mesh_binding_.reset();
        else for(const auto& submesh:mesh_binding_->geometry.submeshes)
            mesh_vertex_count_+=submesh.vertices.size();
    }
    emitters_.reserve(definition_.emitters.size());
    for(const auto& emitter:definition_.emitters){
        const bool mesh=definition_.version==AloParticleVersion::legacy_v1&&
            emitter.creator_id==35&&mesh_binding_.has_value()&&
            (emitter.mesh_mode==MeshSpawnMode::random_vertex||
             emitter.mesh_mode==MeshSpawnMode::random_surface||
             emitter.mesh_mode==MeshSpawnMode::every_vertex);
        const long double mesh_base_count=emitter.bursting?
            std::trunc(static_cast<long double>(emitter.particles_per_interval)):1.0L;
        const long double size_limit=std::ldexp(1.0L,std::numeric_limits<std::size_t>::digits);
        const bool mesh_count_fits=!mesh||(std::isfinite(emitter.particles_per_interval)&&
            mesh_base_count>=0&&
            mesh_base_count<size_limit&&
            (emitter.mesh_mode!=MeshSpawnMode::every_vertex||
             (mesh_vertex_count_!=0&&mesh_base_count*mesh_vertex_count_<size_limit)));
        const bool valid=emitter.cpu_ready&&(emitter.creator_id==34||mesh||emitter.creator_id==39||emitter.creator_id==40)&&
            finite(emitter)&&emitter.particles_per_interval>0.0F&&emitter.spawn_interval>0.0F&&mesh_count_fits;
        emitters_.push_back({emitter.start_delay,valid&&(emitter.creator_id==34||mesh)&&
            (mesh||emitter.parent_emitter==EmitterDefinition::no_parent)});
        auto& state=emitters_.back();
        state.texture_grid=std::max(1,static_cast<int>(std::sqrt(static_cast<double>(emitter.texture_size))));
        state.motion_modifiers=static_cast<std::uint8_t>((has(emitter,10)?acceleration_modifier:0U)
            |(has(emitter,11)?inward_modifier:0U)|(has(emitter,54)?wind_modifier:0U));
        state.color_modifier=has(emitter,53);
        state.animated_size=varying_track(emitter.size);
        state.animated_uv=state.texture_grid>1&&varying_track(emitter.uv_index);
        if(valid&&definition_.version==AloParticleVersion::legacy_v1){
            legacy_color_cache(emitter.red,state.color_cache,0);
            legacy_color_cache(emitter.green,state.color_cache,1);
            legacy_color_cache(emitter.blue,state.color_cache,2);
            legacy_color_cache(emitter.alpha,state.color_cache,3);
        }
    }
    for(std::size_t index=0;index<definition_.emitters.size();++index){
        if(definition_.emitters[index].creator_id!=35)continue;
        std::size_t node=index;
        for(std::size_t hops=0;hops<=definition_.emitters.size();++hops){
            const auto parent=definition_.emitters[node].parent_emitter;
            if(parent==EmitterDefinition::no_parent)break;
            if(parent>=definition_.emitters.size()||hops==definition_.emitters.size()){
                emitters_[index].active=false;break;
            }
            node=parent;
        }
    }
    // Programmatic definitions receive the same cycle and parent validation as ALO files.
    for(std::size_t child=0;child<definition_.emitters.size();++child){
        const auto& emitter=definition_.emitters[child];
        if(emitter.creator_id!=39&&emitter.creator_id!=40)continue;
        bool valid=emitter.cpu_ready&&finite(emitter)&&emitter.particles_per_interval>0.0F&&
            emitter.spawn_interval>0.0F&&emitter.parent_emitter!=EmitterDefinition::no_parent;
        std::size_t node=child;
        for(std::size_t hops=0;valid&&hops<=definition_.emitters.size();++hops){
            const auto parent=definition_.emitters[node].parent_emitter;
            if(parent==EmitterDefinition::no_parent)break;
            if(parent>=definition_.emitters.size()||hops==definition_.emitters.size()){valid=false;break;}
            node=parent;
        }
        emitters_[child].active=valid;
    }
    children_.resize(definition_.emitters.size());
    for(std::size_t child=0;child<definition_.emitters.size();++child){
        const auto parent=definition_.emitters[child].parent_emitter;
        if(parent<children_.size()&&emitters_[child].active&&
            (definition_.emitters[child].creator_id==39||definition_.emitters[child].creator_id==40))
            children_[parent].push_back(child);
    }
    for (const auto& emitter : emitters_) initial_active_.push_back(static_cast<std::uint8_t>(emitter.active));
    links_particles_=std::any_of(definition_.emitters.begin(),definition_.emitters.end(),
        [](const auto& emitter){return emitter.translater_id==26;});
    capacities_=emitter_capacity_plan(definition_,mesh_vertex_count_,max_particles_);
    std::size_t reserved{},stored{};
    for(std::size_t index=0;index<capacities_.size();++index){
        auto& capacity=capacities_[index];
        if(!emitters_[index].active)capacity.reserved=0;
        capacity.stored=storage==ParticleStorage::full?capacity.reserved:std::min(capacity.stored,capacity.reserved);
        emitters_[index].free_slots.reserve(capacity.stored);
        reserved+=capacity.reserved;stored+=capacity.stored;
    }
    // PS-19: packed storage is shared, admission and reusable slots are not.
    particles_.reserve(stored);
    grows_=storage==ParticleStorage::needed;particle_limit_=reserved;
    std::size_t parent_slots{},links{},stored_links{};
    const auto link_budget=std::min<std::size_t>(reserved,65536U);
    for(std::size_t index=0;index<children_.size();++index){
        if(!children_[index].empty()){
            parent_slots+=capacities_[index].stored;event_limit_+=capacities_[index].reserved*2U;
        }
        for(const auto child:children_[index])if(definition_.emitters[child].creator_id==39){
            const auto extra=std::min(link_budget-links,capacities_[index].reserved);
            links+=extra;stored_links+=std::min(extra,capacities_[index].stored);
        }
    }
    events_.reserve(parent_slots*2U);
    max_child_instances_=links;
    child_instances_.reserve(stored_links);
    emitter_start_.assign(definition_.emitters.size(),0.0F);
    schedules_before_.resize(definition_.emitters.size());
    enabled_.assign(definition_.emitters.size(),1U);
    if(mesh_binding_&&std::any_of(definition_.emitters.begin(),definition_.emitters.end(),[](const auto& emitter){
        return emitter.creator_id==35&&emitter.mesh_mode==MeshSpawnMode::every_vertex;
    })){
        mesh_vertices_.reserve(mesh_vertex_count_);vertex_order_.resize(mesh_vertex_count_);
        for(std::size_t submesh=0;submesh<mesh_binding_->geometry.submeshes.size();++submesh)
            for(std::size_t vertex=0;vertex<mesh_binding_->geometry.submeshes[submesh].vertices.size();++vertex)
                mesh_vertices_.push_back({submesh,vertex});
    }
}

void CpuSystem::reset(const std::uint32_t seed) {
    particles_.clear(); events_.clear(); child_instances_.clear(); disturbances_.clear();
    next_particle_id_ = next_instance_id_ = 1;
    random_state_ = seed ? seed : 1U; total_dropped_ = 0; time_ = 0;
    detached_ = prerolled_ = origin_set_ = dynamic_settings_ = false;
    dynamic_size_ = dynamic_energy_ = 1.0F;
    origin_ = previous_origin_ = sampled_origin_ = update_origin_start_ = emitter_velocity_ = wind_ = {};
    basis_ = previous_basis_ = sampled_basis_ = update_basis_start_ = {};
    update_before_ = update_delta_ = 0;
    phase_ms_ = {}; detail_ = {};
    std::fill(enabled_.begin(), enabled_.end(), std::uint8_t{1});
    std::fill(emitter_start_.begin(), emitter_start_.end(), 0.0F);
    std::fill(schedules_before_.begin(), schedules_before_.end(), ScheduleState{});
    for (std::size_t index = 0; index < emitters_.size(); ++index) {
        auto& state = emitters_[index];
        state.next_spawn = definition_.emitters[index].start_delay;
        state.active = initial_active_[index] != 0;
        state.started = state.frozen = false;
        state.schedule_index = 0;
        state.submesh = state.vertex = state.next_slot = state.live = 0;
        state.elapsed = 0; state.dropped = 0; state.free_slots.clear();
    }
}

core::Result<void> CpuSystem::set_detail(ParticleDetail detail){
    if(!std::isfinite(detail.global)||!std::isfinite(detail.local))
        return core::Result<void>::failure({std::string(diagnostic_codes::invalid_value),
            core::Severity::error,"particle detail inputs must be finite",{},{},{},{}});
    detail.global=std::clamp(detail.global,0.0F,1.0F);
    detail.local=std::clamp(detail.local,0.0F,1.0F);
    if(detail==detail_)return core::Result<void>::success();
    const bool local_changed=detail.local!=detail_.local;
    detail_=detail;
    if(local_changed){
        // PS-36: band thresholds are inclusive; emitter count is independent of draw detail.
        const float band=detail.local<=0.5F?0.5F:detail.local<=0.7F?0.7F:1.0F;
        const auto count=static_cast<std::size_t>(std::ceil(static_cast<float>(emitters_.size())*band));
        for(std::size_t index=0;index<enabled_.size();++index){
            enabled_[index]=index<count?1U:0U;
            std::size_t node=index;
            for(std::size_t hops=0;enabled_[index]&&hops<=enabled_.size();++hops){
                const auto parent=definition_.emitters[node].parent_emitter;
                if(parent==EmitterDefinition::no_parent)break;
                if(parent>=count||parent>=enabled_.size()||hops==enabled_.size())enabled_[index]=0;
                else node=parent;
            }
        }
    }
    for(auto& particle:particles_)particle.draw_eligible=draw_eligible(particle);
    return core::Result<void>::success();
}

std::size_t CpuSystem::reserved_memory_bytes() const {
    std::size_t bytes=particles_.capacity()*sizeof(Particle)+events_.capacity()*sizeof(ParentEvent)
        +child_instances_.capacity()*sizeof(ChildInstance);
    for(const auto& emitter:emitters_)bytes+=emitter.free_slots.capacity()*sizeof(std::size_t);
    return bytes;
}

core::Result<std::size_t> CpuSystem::planned_memory_bytes(
    const SystemDefinition& definition, const std::span<const EmitterCapacity> capacities) {
    std::size_t bytes{}, reserved{}, parents{}, links{};
    const auto add = [&](const std::size_t count, const std::size_t width) {
        if (count > (std::numeric_limits<std::size_t>::max() - bytes) / width) return false;
        bytes += count * width; return true;
    };
    for (const auto& capacity : capacities) {
        if (capacity.reserved > std::numeric_limits<std::size_t>::max() - reserved) return
            core::Result<std::size_t>::failure({std::string(diagnostic_codes::limit), core::Severity::error,
                "effect payload arithmetic overflow", {}, {}, {}, {}});
        reserved += capacity.reserved;
    }
    for (std::size_t index = 0; index < capacities.size(); ++index) {
        bool has_children = false;
        for (const auto& emitter : definition.emitters) {
            if (emitter.parent_emitter != index || (emitter.creator_id != 39 && emitter.creator_id != 40)) continue;
            has_children = true;
            if (emitter.creator_id == 39) links += std::min(std::min<std::size_t>(reserved, 65536U) - links,
                capacities[index].reserved);
        }
        if (has_children) parents += capacities[index].reserved;
    }
    if (!add(reserved, sizeof(Particle)) || !add(reserved, sizeof(std::size_t))
        || !add(parents, 2U * sizeof(ParentEvent)) || !add(links, sizeof(ChildInstance)))
        return core::Result<std::size_t>::failure({std::string(diagnostic_codes::limit), core::Severity::error,
            "effect payload arithmetic overflow", {}, {}, {}, {}});
    return core::Result<std::size_t>::success(bytes);
}

bool CpuSystem::emitter_enabled(const std::size_t index) const noexcept{
    return index<enabled_.size()&&enabled_[index]!=0;
}

bool CpuSystem::draw_eligible(const Particle& particle) const noexcept{
    const auto& emitter=definition_.emitters[particle.emitter_index];
    // PS-35: nonweather every-vertex draws all slots, including at zero detail.
    if(emitter.mesh_mode==MeshSpawnMode::every_vertex&&!emitter.weather)return true;
    const auto capacity=capacities_[particle.emitter_index].reserved;
    if(capacity==0)return false;
    const float k=std::ceil(static_cast<float>(capacity)*detail_.local*detail_.global);
    if(k>=static_cast<float>(capacity))return true;
    if(k<=0)return false;
    // PS-35: masks use the independent emitter's admitted allocation denominator.
    const auto rank=(static_cast<std::uint64_t>(particle.draw_slot)*60659ULL+60913ULL)%capacity;
    return rank<static_cast<std::size_t>(k);
}

void CpuSystem::set_origin(const Vec3 origin){
    if(!finite(origin))return;
    if(!origin_set_){sampled_origin_=origin;origin_set_=true;}
    origin_=origin;
}
void CpuSystem::set_basis(const Basis3 basis){if(finite(basis)){basis_=basis;if(!prerolled_)sampled_basis_=basis;}}
void CpuSystem::set_wind(const Vec3 acceleration){if(finite(acceleration))wind_=acceleration;}
core::Result<void> CpuSystem::set_mesh_frame(const MeshFrame& frame){
    if(!mesh_binding_||!finite(frame))return core::Result<void>::failure({
        std::string(diagnostic_codes::invalid_value),core::Severity::error,
        "mesh binding is absent or frame is non-finite",{},{},{},{}});
    mesh_binding_->frame=frame;
    return core::Result<void>::success();
}

float CpuSystem::random(const float minimum,const float maximum){
    random_state_^=random_state_<<13U;random_state_^=random_state_>>17U;random_state_^=random_state_<<5U;
    const float unit=static_cast<float>(random_state_>>8U)*(1.0F/16777216.0F);
    return minimum+(maximum-minimum)*unit;
}

std::uint32_t CpuSystem::random_index(const std::uint32_t upper){
    // One xorshift32 draw, scaled by multiply-high to the half-open [0, upper).
    // All 32 random bits participate; no floating upper endpoint can be selected.
    random_state_^=random_state_<<13U;random_state_^=random_state_>>17U;random_state_^=random_state_<<5U;
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(random_state_)*upper)>>32U);
}

Vec3 CpuSystem::sample(const PropertyGroup& group,const bool hollow){
    switch(group.shape){
    case Shape::point:return group.point;
    case Shape::direction:{const float magnitude=hollow?(random(0,1)<0.5F?group.magnitude_min:group.magnitude_max):random(group.magnitude_min,group.magnitude_max);return normalized(group.direction)*magnitude;}
    case Shape::sphere:{const float radius=hollow?group.radius_max:random(group.radius_min,group.radius_max);
        const float azimuth=random(0,2*pi),polar_cosine=random(-1,1);
        const float planar=std::sqrt(std::max(0.0F,1-polar_cosine*polar_cosine));
        return {std::cos(azimuth)*planar*radius,std::sin(azimuth)*planar*radius,polar_cosine*radius};}
    case Shape::range:return {random(group.range_min.x,group.range_max.x),random(group.range_min.y,group.range_max.y),random(group.range_min.z,group.range_max.z)};
    case Shape::spherical_range:{const float angle=random(group.angle_min,group.angle_max),radius=random(group.spherical_radius_min,group.spherical_radius_max),azimuth=random(0,2*pi);return {std::cos(azimuth)*std::cos(angle)*radius,std::sin(azimuth)*std::cos(angle)*radius,std::sin(angle)*radius};}
    case Shape::cylinder:{const float radius=hollow?group.cylinder_radius:random(0,group.cylinder_radius),angle=random(0,2*pi);return {std::cos(angle)*radius,std::sin(angle)*radius,random(group.cylinder_height_min,group.cylinder_height_max)};}
    case Shape::torus:{const float radius=hollow?group.tube_radius:random(0,group.tube_radius),around=random(0,2*pi),tube=random(0,2*pi);const float ring=group.torus_radius+std::cos(tube)*radius;return {std::cos(around)*ring,std::sin(around)*ring,std::sin(tube)*radius};}
    case Shape::pinched_cylinder:{
        // PS-12: mirror a sampled half-height, then pinch the radius quadratically.
        const float azimuth=random(0,2*pi);
        float height=random(0,group.pinch_fraction*0.5F);
        if(random(0,1)<0.5F)height=1-height;
        float radius=group.cylinder_radius*(4*height*height-4*height+1);
        if(!hollow)radius*=random(0,1);
        return {-std::sin(azimuth)*radius,std::cos(azimuth)*radius,height*group.cylinder_height_max};
    }
    }
    return {};
}

void CpuSystem::initialize_particle(Particle& particle,const EmitterDefinition& emitter,
                                    const std::size_t emitter_index,const float spawn_time,const Particle* parent){
    particle={};particle.id=next_particle_id_++;particle.emitter_index=emitter_index;particle.spawn_time=spawn_time;
    Vec3 mesh_offset_normal{};
    if(emitter.creator_id==35){
        // EnhancedMesh overrides Shape position sampling and parent inheritance.
        particle.velocity=sample(emitter.velocity,emitter.hollow_velocity);
        if(emitter.local_velocity)particle.velocity=transformed(basis_,particle.velocity);
        const auto& geometry=mesh_binding_->geometry;
        auto& state=emitters_[emitter_index];
        std::size_t submesh_index{},vertex_index{};
        if(emitter.mesh_mode==MeshSpawnMode::every_vertex){
            const auto location=mesh_vertices_[vertex_order_[state.vertex]];
            submesh_index=location.submesh;vertex_index=location.vertex;
            state.vertex=(state.vertex+1)%mesh_vertex_count_;
        }else{
            submesh_index=random_index(static_cast<std::uint32_t>(geometry.submeshes.size()));
            if(emitter.mesh_mode==MeshSpawnMode::random_vertex)
                vertex_index=random_index(static_cast<std::uint32_t>(geometry.submeshes[submesh_index].vertices.size()));
        }
        const auto& submesh=geometry.submeshes[submesh_index];
        MeshVertex vertex;
        if(emitter.mesh_mode==MeshSpawnMode::random_surface){
            const std::size_t face=static_cast<std::size_t>(
                random_index(static_cast<std::uint32_t>(submesh.triangle_indices.size()/3)))*3U;
            const float w1=random(0,1),w2=random(0,1-w1),w3=1-w1-w2;
            const auto& a=submesh.vertices[submesh.triangle_indices[face]];
            const auto& b=submesh.vertices[submesh.triangle_indices[face+1]];
            const auto& c=submesh.vertices[submesh.triangle_indices[face+2]];
            vertex.position=a.position*w1+b.position*w2+c.position*w3;
            vertex.normal=a.normal*w1+b.normal*w2+c.normal*w3;
        }else vertex=submesh.vertices[vertex_index];
        const auto& mesh_frame=mesh_binding_->frame;
        const Vec3 normal=transformed(mesh_frame.basis,vertex.normal);
        particle.position=mesh_frame.origin+transformed(mesh_frame.basis,vertex.position);
        if(emitter.mesh_mode!=MeshSpawnMode::every_vertex)mesh_offset_normal=normalized(normal);
        const float tilt=std::atan2(normal.z,std::sqrt(normal.x*normal.x+normal.y*normal.y));
        const float azimuth=std::atan2(normal.y,normal.x);
        const float first=particle.velocity.x,second=particle.velocity.y;
        particle.velocity={-second,first,particle.velocity.z}; // source Z quarter-turn
        const float y_angle=pi/2-tilt,cy=std::cos(y_angle),sy=std::sin(y_angle);
        particle.velocity={particle.velocity.x*cy+particle.velocity.z*sy,
            particle.velocity.y,-particle.velocity.x*sy+particle.velocity.z*cy};
        const float cz=std::cos(azimuth),sz=std::sin(azimuth);
        particle.velocity={particle.velocity.x*cz-particle.velocity.y*sz,
            particle.velocity.x*sz+particle.velocity.y*cz,particle.velocity.z};
    }else{
        particle.position=transformed(basis_,sample(emitter.position,emitter.hollow_position))+(parent?parent->position:origin_);
        particle.velocity=sample(emitter.velocity,emitter.hollow_velocity);
        if(emitter.local_velocity)particle.velocity=transformed(basis_,particle.velocity);
    }
    if(dynamic_settings_&&!emitter.weather)particle.velocity=particle.velocity*dynamic_energy_;
    if(emitter.creator_id!=35&&parent&&emitter.inherit_parent_velocity){
        const float speed=length(parent->velocity);
        particle.velocity+=normalized(parent->velocity)*std::min(speed*emitter.inherited_velocity_scale,
            emitter.max_inherited_velocity);
    }
    particle.texcoords={0,0,1,1};particle.color={0.1F,1.0F,0.5F,1.0F};particle.size=1.0F;
    particle.death_time=spawn_time+emitter.lifetime;
    // PL-01: legacy births use the post-load sampler; constants keep their saved default.
    if(emitter.lifetime_range){
        const auto range=*emitter.lifetime_range;
        const float lifetime=range.minimum==range.maximum?range.minimum:random(range.minimum,range.maximum);
        particle.death_time=spawn_time+lifetime;
        // PS-55: adding the spawn timestamp can lose bits of the sampled lifetime.
        if(definition_.version==AloParticleVersion::legacy_v1)
            particle.inverse_lifetime=lifetime>0?1.0F/lifetime:0.0F;
    }else if(emitter.lifetime_variation>0)particle.death_time+=random(0,emitter.lifetime_variation)*emitter.lifetime;
    particle.size_scale=1.0F;
    if(emitter.size_variation>0)particle.size_scale+=random(-emitter.size_variation,emitter.size_variation);
    particle.rotation_direction=emitter.random_rotation_direction&&random(0,1)<0.5F?-1.0F:1.0F;
    if(emitter.random_rotation&&definition_.version!=AloParticleVersion::legacy_v1){particle.rotation=emitter.random_rotation_average;if(emitter.random_rotation_variation>0)particle.rotation+=random(-emitter.random_rotation_variation,emitter.random_rotation_variation)*particle.rotation;particle.rotation*=particle.rotation_direction;}
    if(emitters_[emitter_index].color_modifier){
        if(definition_.version==AloParticleVersion::legacy_v1){
            // PS-23: integer byte offsets; alpha has its own signed draw even with RGB locked.
            const auto limit=[](float variation){return static_cast<std::uint32_t>(
                std::min(127.0F,std::trunc(std::max(0.0F,variation)*100)));};
            particle.color_offset.x=static_cast<float>(random_index(limit(emitter.color_variance.x)+1));
            particle.color_offset.y=emitter.grayscale_variance?particle.color_offset.x:
                static_cast<float>(random_index(limit(emitter.color_variance.y)+1));
            particle.color_offset.z=emitter.grayscale_variance?particle.color_offset.x:
                static_cast<float>(random_index(limit(emitter.color_variance.z)+1));
            const auto alpha=limit(emitter.color_variance.w);
            particle.color_offset.w=static_cast<float>(static_cast<int>(random_index(alpha*2+1))-static_cast<int>(alpha));
        }else{
            particle.color_offset.x=random(0,emitter.color_variance.x);
            particle.color_offset.y=emitter.grayscale_variance?particle.color_offset.x:random(0,emitter.color_variance.y);
            particle.color_offset.z=emitter.grayscale_variance?particle.color_offset.x:random(0,emitter.color_variance.z);
            particle.color_offset.w=emitter.grayscale_variance?particle.color_offset.x:random(0,emitter.color_variance.w);
        }
    }
    if(emitter.creator_id==35&&emitter.mesh_mode!=MeshSpawnMode::every_vertex){
        // Mesh emission: the debug build offsets random samples by half the
        // sampled billboard half-extent, along the normalized world normal.
        const float relative=curve_age(particle,definition_.version,time_,time_-spawn_time);
        const float size=std::max(0.0F,particle.size_scale*sample_track(emitter.size,relative,1)*dynamic_size_);
        particle.position+=mesh_offset_normal*(emitter.mesh_surface_offset*size*0.5F);
    }
    if(emitter.inward_speed!=0.0F)particle.radial_velocity=normalized(particle.position-origin_)*emitter.inward_speed;
    particle.motion_velocity=particle.velocity+particle.radial_velocity;
    // PS-51: total birth motion is available to kites even at zero residual age.
    if(emitter.inherit_emitter_motion&&emitter.parent_emitter==EmitterDefinition::no_parent)
        particle.motion_velocity+=emitter_velocity_*emitter.inherited_velocity_scale;
    particle.previous_position=particle.position;
    const float saved_time=time_;time_=spawn_time;
    update_particle(particle,emitter,0.0F);
    time_=saved_time;
}

void CpuSystem::update_particle(Particle& particle,const EmitterDefinition& emitter,const float delta){
    if(definition_.version==AloParticleVersion::legacy_v1)particle.elapsed+=delta;
    const float relative=curve_age(particle,definition_.version,time_,particle.elapsed);
    const auto& state=emitters_[particle.emitter_index];
    if(definition_.version==AloParticleVersion::legacy_v1){
        particle.color=cached_color(state.color_cache,relative,particle.color_offset);
    }else{
        particle.color={sample_track(emitter.red,relative,1),sample_track(emitter.green,relative,1),sample_track(emitter.blue,relative,1),sample_track(emitter.alpha,relative,1)};
        if(state.color_modifier){particle.color.x=saturated(particle.color.x+particle.color_offset.x);particle.color.y=saturated(particle.color.y+particle.color_offset.y);particle.color.z=saturated(particle.color.z+particle.color_offset.z);particle.color.w=saturated(particle.color.w+particle.color_offset.w);}
    }
    // Birth samples every fixed size (including its random scale); set_dynamic refreshes
    // every live slot when the size multiplier changes. Residual birth steps can reuse it.
    if(delta==0||state.animated_size)
        particle.size=std::max(0.0F,particle.size_scale*sample_track(emitter.size,relative,1)*dynamic_size_);
    // PS-30: a single cell always wraps to the initial full-sprite UVs, even for
    // out-of-range keys (#9401). Larger grids keep a fixed cell until the slot dies.
    const int grid=state.texture_grid;
    if(state.animated_uv||(delta==0&&grid>1)){
        const int uv=safe_truncated_index(sample_track(emitter.uv_index,relative,0));
        particle.texcoords={static_cast<float>(uv%grid)/grid,static_cast<float>((uv/grid)%grid)/grid,1.0F/grid,1.0F/grid};
    }
    if(definition_.version==AloParticleVersion::legacy_v1){
        if((emitter.initial_rotation_only&&delta==0)||(!emitter.initial_rotation_only&&delta>0)){
            // PS-29: turns, fresh variation, accumulated angle and mirrored 256-bin orientation.
            const float variation=emitter.rotation_variation==0?0:random(-emitter.rotation_variation,emitter.rotation_variation);
            const float increment=sample_track(emitter.rotation_rate,relative,0)*(2*pi)*(delta==0?1:delta);
            particle.rotation_angle+=increment+increment*variation;
            if(particle.rotation_angle>=2*pi){
                // PS-29: subtract the truncated float turn count. A remainder
                // operation puts authored 3/6/9-turn boundaries in bin 255.
                const float turns=particle.rotation_angle/(2*pi);
                if(turns<static_cast<float>(std::numeric_limits<int>::max()))
                    particle.rotation_angle-=static_cast<float>(static_cast<int>(turns))*(2*pi);
                else particle.rotation_angle=std::fmod(particle.rotation_angle,2*pi);
            }
            int bin=safe_truncated_index((particle.rotation_angle/(2*pi))*256);
            if(particle.rotation_direction<0)bin=255-bin;
            particle.rotation=static_cast<float>(std::clamp(bin,0,255))*(2*pi/256);
        }
    }else if(!emitter.random_rotation)particle.rotation+=delta*particle.rotation_direction*sample_track(emitter.rotation_rate,relative,0);
}

std::optional<WindDisturbance> object_wind_disturbance(const Vec3 position,const Vec3 forward,const Vec3 previous,
                                                       const Vec3 before_previous,const WindDisturbanceSource& source){
    if(!finite(position)||!finite(forward)||!finite(previous)||!finite(before_previous)||!std::isfinite(source.strength)||
       !std::isfinite(source.radius)||source.radius<=0)return std::nullopt;
    const Vec3 moved=previous-before_previous;
    const float distance=std::sqrt(moved.x*moved.x+moved.y*moved.y+moved.z*moved.z);
    const float ground=std::sqrt(forward.x*forward.x+forward.y*forward.y);
    if(distance==0||!std::isfinite(distance)||ground==0||!std::isfinite(ground))return std::nullopt;
    // The sphere alpha is clamped to [-1, 1]; a value below -1 or not a number reads as -1.
    const float limit=source.sphere_alpha>=-1.0F?std::min(source.sphere_alpha,1.0F):-1.0F;
    return WindDisturbance{position,{forward.x/ground*distance,forward.y/ground*distance,0},source.radius,source.strength,limit};
}

core::Result<void> CpuSystem::set_wind_disturbances(const std::span<const WindDisturbance> disturbances){
    if(disturbances.size()>max_wind_disturbances||std::any_of(disturbances.begin(),disturbances.end(),[](const auto& item){
        return !finite(item.position)||!finite(item.velocity)||!std::isfinite(item.radius)||item.radius<=0||
            !std::isfinite(item.factor)||!std::isfinite(item.angular_limit);
    }))return core::Result<void>::failure({std::string(diagnostic_codes::invalid_value),core::Severity::error,
        "wind disturbances require finite values, positive radii and at most 64 samples",{},{},{},{}});
    if(!disturbances.empty()&&disturbances_.capacity()<max_wind_disturbances)disturbances_.reserve(max_wind_disturbances);
    disturbances_.assign(disturbances.begin(),disturbances.end());
    return core::Result<void>::success();
}

core::Result<void> CpuSystem::set_dynamic(const float size,const float energy){
    if(!std::isfinite(size)||!std::isfinite(energy)||size<0||energy<0)
        return core::Result<void>::failure({std::string(diagnostic_codes::invalid_value),core::Severity::error,
            "dynamic size and energy must be finite and nonnegative",{},{},{},{}});
    dynamic_energy_=energy;dynamic_settings_=true;
    if(dynamic_size_==size)return core::Result<void>::success();
    dynamic_size_=size;
    for(auto& particle:particles_){
        const auto& emitter=definition_.emitters[particle.emitter_index];
        const float age=curve_age(particle,definition_.version,time_,particle.elapsed);
        particle.size=std::max(0.0F,particle.size_scale*sample_track(emitter.size,age,1)*dynamic_size_);
    }
    return core::Result<void>::success();
}

core::Result<void> CpuSystem::set_pinched_cylinder(const float radius,const float height,const float fraction){
    if(!std::isfinite(radius)||!std::isfinite(height)||!std::isfinite(fraction)||radius<0||height<0||fraction<0)
        return core::Result<void>::failure({std::string(diagnostic_codes::invalid_value),core::Severity::error,
            "pinched cylinder requires finite nonnegative dimensions and fraction",{},{},{},{}});
    for(auto& emitter:definition_.emitters){
        emitter.position.shape=Shape::pinched_cylinder;
        emitter.position.cylinder_radius=radius;emitter.position.cylinder_height_max=height;
        emitter.position.pinch_fraction=fraction;
    }
    return core::Result<void>::success();
}

void CpuSystem::move_particle(Particle& particle,const EmitterDefinition& emitter,const float delta,const bool birth){
    particle.previous_position=particle.position;
    if(particle.stopped)return;
    // PS-48: the test looks 1.1 steps ahead along the velocity alone, before this step's acceleration.
    if(emitter.ground!=GroundMode::none&&ground_&&detail_.local>0.7F){
        if(const auto contact=ground_->contact(particle.position,particle.position+particle.velocity*(delta*1.1F))){
            if(emitter.ground==GroundMode::stop){
                particle.position.z=std::max(particle.position.z,contact->point.z+particle.size);
                particle.previous_position=particle.position;particle.stopped=true;
                return;
            }
            // A particle that already leaves the ground keeps its way.
            const float into=dot(contact->normal,particle.velocity);
            if(into<0)particle.velocity+=contact->normal*(-into*(1+emitter.terrain_elasticity));
        }
    }
    // PS-24/PS-25: the bulk path gates the complete acceleration block;
    // births and wind/collision updates use the ordinary per-particle path.
    const auto modifiers=emitters_[particle.emitter_index].motion_modifiers;
    const bool simple=!birth&&emitter.wind_response==0&&emitter.killer_id!=21&&emitter.ground==GroundMode::none;
    const bool accelerate=!simple||std::abs(emitter.gravity)>0.01F||dot(emitter.acceleration,emitter.acceleration)>0.01F;
    particle.acceleration={};
    if(accelerate){
        if((modifiers&acceleration_modifier)!=0)particle.acceleration=emitter.acceleration_local?transformed(basis_,emitter.acceleration):emitter.acceleration;
        particle.acceleration.z-=emitter.gravity;
        if((modifiers&inward_modifier)!=0&&(!simple||std::abs(emitter.inward_acceleration)>0.01F))
            particle.acceleration+=normalized(particle.position-origin_)*emitter.inward_acceleration;
    }
    if((modifiers&wind_modifier)!=0)particle.acceleration+=wind_*emitter.wind_response;
    particle.velocity+=particle.acceleration*delta;
    particle.motion_velocity=particle.velocity+particle.radial_velocity;
    if(emitter.inherit_emitter_motion&&emitter.parent_emitter==EmitterDefinition::no_parent)
        particle.motion_velocity+=emitter_velocity_*emitter.inherited_velocity_scale;
    // PS-26: disturbance motion does not accumulate into particle velocity.
    if(emitter.wind_response!=0&&emitter.wind_disturbances)for(const auto& item:disturbances_){
        const Vec3 offset=particle.position-item.position;
        const float fraction=length(offset)/item.radius;
        if(fraction>=1)continue;
        float angle=(dot(normalized(item.velocity),normalized(offset))+1)*0.5F;
        if(item.angular_limit<=0)angle=-angle;
        if(angle>item.angular_limit)continue;
        particle.motion_velocity+=item.velocity*(item.factor*(1-2*std::abs(fraction-0.5F)));
    }
    particle.position+=particle.motion_velocity*delta;
}

std::size_t CpuSystem::live_child_instances() const{
    return static_cast<std::size_t>(std::count_if(child_instances_.begin(),child_instances_.end(),
        [](const ChildInstance& instance){return instance.active;}));
}

namespace {
template<class T> void grow(std::vector<T>& values,const std::size_t wanted,const std::size_t limit){
    if(wanted>values.capacity())values.reserve(std::max(wanted,std::min(values.capacity()+values.capacity()/2,limit)));
}
}

bool CpuSystem::make_room(const std::size_t index,const std::size_t count,std::vector<ParentEvent>& events) noexcept{
    if(!grows_)return true;
    auto& state=emitters_[index];
    try{
        grow(particles_,particles_.size()+count,particle_limit_);
        // Every slot ever handed out fits, so a death never allocates.
        grow(state.free_slots,state.next_slot+count-std::min(count,state.free_slots.size()),capacities_[index].reserved);
        if(!children_[index].empty()){
            std::size_t parents=count;
            for(std::size_t emitter=0;emitter<emitters_.size();++emitter)
                if(!children_[emitter].empty())parents+=emitters_[emitter].live;
            // This birth's own events, and the deaths of all parents in a later update.
            grow(events,std::max(events.size()+count,parents),event_limit_);
        }
    }catch(const std::bad_alloc&){return false;}
    catch(const std::length_error&){return false;}
    return true;
}

void CpuSystem::spawn_batch(const std::size_t index,const float spawn_time,const Particle* parent,
                            AdvanceStats& stats,std::vector<ParentEvent>& events,const MeshFrame* current_frame){
    const auto& emitter=definition_.emitters[index];
    // PS-36/PS-37: reject births only; already live particles still update and retire.
    if(!emitter_enabled(index))return;
    if(emitter.creator_id==39&&(detail_.local<=0.7F||
        (!emitter.bursting&&parent&&!draw_eligible(*parent))))return;
    const float requested=emitter.bursting?emitter.particles_per_interval:1.0F;
    const std::size_t base_count=requested>=static_cast<float>(std::numeric_limits<std::size_t>::max())?
        std::numeric_limits<std::size_t>::max():static_cast<std::size_t>(requested);
    std::size_t count=emitter.creator_id==35&&emitter.mesh_mode==MeshSpawnMode::every_vertex?
        base_count*mesh_vertex_count_:base_count;
    const bool every_vertex=emitter.creator_id==35&&emitter.mesh_mode==MeshSpawnMode::every_vertex;
    if(dynamic_settings_&&every_vertex&&!emitter.weather){
        const long double scaled=static_cast<long double>(count)*dynamic_energy_;
        count=scaled>=static_cast<long double>(std::numeric_limits<std::size_t>::max())?
            std::numeric_limits<std::size_t>::max():static_cast<std::size_t>(scaled);
    }
    auto& state=emitters_[index];
    const std::size_t available=capacities_[index].reserved-state.live;
    std::size_t spawn_count=std::min(count,available);
    if(spawn_count!=0&&!make_room(index,spawn_count,events))spawn_count=0;
    saturating_add(stats.requested,count);
    if(spawn_count>0&&emitter.creator_id==35&&emitter.mesh_mode==MeshSpawnMode::every_vertex){
        // PS-14: shuffle the complete bound vertex set, then admit/cycle its prefix.
        // Scratch is shared across sequential batches and allocated only at construction.
        for(std::size_t vertex=0;vertex<vertex_order_.size();++vertex)vertex_order_[vertex]=static_cast<std::uint32_t>(vertex);
        for(std::size_t remaining=vertex_order_.size();remaining>1;--remaining)
            std::swap(vertex_order_[remaining-1],vertex_order_[random_index(static_cast<std::uint32_t>(remaining))]);
        state.vertex=0;
    }
    std::optional<EmitterMotion> birth_motion;
    if(current_frame&&emitter.translater_id==26&&
        (!same(origin_,current_frame->origin)||!same(basis_,current_frame->basis)))
        birth_motion=emitter_motion({origin_,basis_},*current_frame);
    const auto carry_birth=[&](const Vec3 position){
        return birth_motion->rotation?current_frame->origin+transformed(*birth_motion->rotation,position-origin_):
            position+birth_motion->translation;
    };
    for(std::size_t particle_index=0;particle_index<spawn_count;++particle_index){
        if(dynamic_settings_&&!every_vertex&&!emitter.weather&&random(0,1)>=dynamic_energy_)continue;
        Particle particle;initialize_particle(particle,emitter,index,spawn_time,parent);
        const float residual=std::max(0.0F,time_-spawn_time);
        if(residual>0){move_particle(particle,emitter,residual,true);update_particle(particle,emitter,residual);}
        if(birth_motion){
            // BP-40/PS-15: linked residuals live in the sampled birth frame,
            // then render through the current host. Intrinsic velocity stays
            // world-oriented; parent events also need the carried endpoints.
            particle.position=carry_birth(particle.position);
            particle.previous_position=carry_birth(particle.previous_position);
        }
        if(state.free_slots.empty())particle.draw_slot=state.next_slot++;
        else{particle.draw_slot=state.free_slots.back();state.free_slots.pop_back();}
        particle.draw_eligible=draw_eligible(particle);
        particles_.push_back(particle);
        if(!children_[index].empty())events.push_back({particle,false});
        ++stats.spawned;++state.live;
    }
    const std::size_t dropped=count-spawn_count;
    saturating_add(stats.dropped_at_capacity,dropped);saturating_add(total_dropped_,dropped);
    saturating_add(state.dropped, dropped);
}

void CpuSystem::process_events(std::vector<ParentEvent>& events,AdvanceStats& stats){
    std::size_t cursor{};
    std::size_t active_instances=live_child_instances();
    while(cursor<events.size()){
        const ParentEvent event=events[cursor++];
        for(const std::size_t index:children_[event.parent.emitter_index]){
            if(frozen(index))continue;
            const auto& emitter=definition_.emitters[index];
            if(event.death){
                // PS-22/PS-36: draw masks do not stand in for death-spawn permission.
                if(emitter.creator_id!=40||detail_.local<=0.5F||!emitter_enabled(index))continue;
                ++stats.death_bursts;
                spawn_batch(index,time_,&event.parent,stats,events);
            }else{
                if(emitter.creator_id!=39)continue;
                if(active_instances>=max_child_instances_){
                    ++stats.instances_dropped_at_capacity;continue;
                }
                try{grow(child_instances_,child_instances_.size()+1,max_child_instances_);}
                catch(const std::bad_alloc&){++stats.instances_dropped_at_capacity;continue;}
                // Retain the per-parent link while its birth gate is closed: a later
                // detail increase can resume trails without recreating the parent.
                ChildInstance instance;
                instance.id=next_instance_id_++;
                instance.emitter_index=index;
                instance.parent_id=event.parent.id;
                instance.parent_snapshot=event.parent;
                instance.segment_scheduled=true;
                child_instances_.push_back(instance);++stats.child_instances_started;++active_instances;
                if(emitter.bursting){
                    if(detail_.local>0.7F)spawn_batch(index,time_,&event.parent,stats,events);
                    child_instances_.back().active=false;
                }else if(detail_.local>0.7F&&draw_eligible(event.parent)){
                    auto& state=emitters_[index];
                    state.next_spawn=schedules_before_[index].next_spawn;state.started=schedules_before_[index].started;
                    state.schedule_index=schedules_before_[index].schedule_index;
                    schedule_emitter(index,&event.parent,update_delta_,update_before_,stats,events);
                }
                if(!child_instances_.back().active){--active_instances;child_instances_.pop_back();}
            }
        }
    }
    events.clear();
}

bool CpuSystem::frozen(const std::size_t emitter_index) const{
    return emitters_[emitter_index].frozen;
}

void CpuSystem::preroll(AdvanceStats& stats){
    std::vector<float> durations(definition_.emitters.size());
    std::vector<std::uint32_t> counts(definition_.emitters.size());
    std::uint32_t steps{};
    for(std::size_t index=0;index<definition_.emitters.size();++index){
        const float target=definition_.emitters[index].skip_time;
        if(frozen(index)||!std::isfinite(target)||target<=0.0F)continue;
        const float bounded=std::min(target,max_skip_seconds);
        std::uint32_t count{};
        // PS-07: inclusive comparison against accumulated single-precision time.
        while(durations[index]<=bounded){durations[index]+=preroll_step;++count;}
        counts[index]=count;
        steps=std::max(steps,count);
    }
    if(steps==0)return;
    std::vector<float> times(static_cast<std::size_t>(steps)+1U);
    for(std::uint32_t index=0;index<steps;++index)times[index+1U]=times[index]+preroll_step;
    // Align by complete step count on the same float clock sequence, avoiding
    // cancellation that could drop a short emitter's first prewarm step.
    // Zero-target emitters begin only on the ordinary caller update.
    for(std::size_t index=0;index<definition_.emitters.size();++index){
        const float start=times[steps-counts[index]];
        emitter_start_[index]=start;
        emitters_[index].next_spawn+=start;
    }
    for(std::uint32_t index=0;index<steps;++index)
        step_segment(preroll_step,stats,true);
    for(std::size_t index=0;index<emitters_.size();++index)
        emitters_[index].elapsed=durations[index];
    // Rebase: presentation time restarts at zero with the pre-rolled state.
    const float shift=time_;
    time_=0.0F;
    for(auto& particle:particles_){particle.spawn_time-=shift;particle.death_time-=shift;}
    for(auto& state:emitters_)state.next_spawn-=shift;
    for(auto& start:emitter_start_)start-=shift;
    for(auto& instance:child_instances_){
        instance.parent_snapshot.spawn_time-=shift;instance.parent_snapshot.death_time-=shift;
    }
}

AdvanceStats CpuSystem::advance(const float delta_seconds){
    AdvanceStats stats;if(!std::isfinite(delta_seconds)||delta_seconds<=0||
        delta_seconds>std::numeric_limits<float>::max()-time_)return stats;
    if(!prerolled_){
        prerolled_=true;
        // PS-08: the first outer update admits freeze before prewarming.
        freeze_crossing(delta_seconds);
        preroll(stats);
        step_segment(delta_seconds,stats);
    }else step(delta_seconds,stats);
    return stats;
}

void CpuSystem::step(const float delta_seconds,AdvanceStats& stats){
    freeze_crossing(delta_seconds);
    step_segment(delta_seconds,stats);
}

void CpuSystem::freeze_crossing(const float delta_seconds){
    // PS-08: equality advances; strict crossing freezes permanently and skips
    // the complete update rather than splitting it at the boundary.
    for(std::size_t index=0;index<definition_.emitters.size();++index){
        const float freeze=definition_.emitters[index].freeze_time;
        if(!std::isfinite(freeze)||freeze<=0.0F)continue;
        if(emitters_[index].elapsed+delta_seconds>freeze)emitters_[index].frozen=true;
    }
}

CpuSystem::EmitterMotion CpuSystem::emitter_motion() const{
    return emitter_motion({previous_origin_,previous_basis_},{origin_,basis_});
}

CpuSystem::EmitterMotion CpuSystem::emitter_motion(const MeshFrame& from,const MeshFrame& to) const{
    EmitterMotion motion{to.origin-from.origin,std::nullopt};
    if(same(to.basis,from.basis))return motion;
    // The rotation that carries the previous emitter frame onto the current one: basis_ times
    // the inverse of previous_basis_ (its columns are the images of the unit axes).
    const Basis3& b=from.basis;
    const float determinant=dot(b.x,cross(b.y,b.z));
    if(!std::isfinite(determinant)||std::abs(determinant)<1.0e-20F)return motion;
    const float inverse=1.0F/determinant;
    // Rows of inverse(previous_basis_).
    const Vec3 row_x=cross(b.y,b.z)*inverse,row_y=cross(b.z,b.x)*inverse,row_z=cross(b.x,b.y)*inverse;
    const Basis3 rotation{transformed(to.basis,{row_x.x,row_y.x,row_z.x}),
                          transformed(to.basis,{row_x.y,row_y.y,row_z.y}),
                          transformed(to.basis,{row_x.z,row_y.z,row_z.z})};
    if(finite(rotation))motion.rotation=rotation;
    return motion;
}

// BP-40: only the position of a linked (Emitter translater) particle
// is kept in the emitter's frame. Its velocity stays a world vector (set at birth by the emitter's
// transform, then accelerated in world space) and is rotated into the emitter's frame only to move
// the position, so the emitter's turn carries the position alone.
void CpuSystem::follow(Particle& particle,const EmitterMotion& motion) const{
    if(!motion.rotation){particle.position+=motion.translation;return;}
    particle.position=origin_+transformed(*motion.rotation,particle.position-previous_origin_);
}

std::size_t CpuSystem::follow_emitter(){
    PhaseTimer timer(measure_phases_ ? &phase_ms_[1] : nullptr);
    std::size_t moved{};
    const EmitterMotion motion=links_particles_&&!particles_.empty()?emitter_motion():EmitterMotion{};
    if(links_particles_)for(Particle& particle:particles_){
        if(definition_.emitters[particle.emitter_index].translater_id!=26||frozen(particle.emitter_index))continue;
        follow(particle,motion);
        ++moved;
    }
    previous_origin_=origin_;
    previous_basis_=basis_;
    return moved;
}

bool CpuSystem::grow_for_follow(Vec3& minimum,Vec3& maximum) const noexcept{
    if(!links_particles_||particles_.empty())return true;
    const EmitterMotion motion=emitter_motion();
    const Vec3 center=(minimum+maximum)*0.5F,half=(maximum-minimum)*0.5F;
    Vec3 moved_center=center+motion.translation,moved_half=half;
    if(motion.rotation){
        const Basis3& turn=*motion.rotation;
        moved_center=origin_+transformed(turn,center-previous_origin_);
        // follow() turns positions about the emitter, never the radius around them. The box half reaches
        // |turn|*half; where a row's weights sum to less than one (a shrinking basis) that no longer
        // covers the radius, which is at most the smallest half.
        const float radius=std::min({half.x,half.y,half.z});
        const auto reach=[&half,radius](const float x,const float y,const float z){
            const float weight=std::abs(x)+std::abs(y)+std::abs(z);
            return std::abs(x)*half.x+std::abs(y)*half.y+std::abs(z)*half.z+std::max(0.0F,1.0F-weight)*radius;
        };
        moved_half={reach(turn.x.x,turn.y.x,turn.z.x),reach(turn.x.y,turn.y.y,turn.z.y),reach(turn.x.z,turn.y.z,turn.z.z)};
    }
    // Every value either path rounds is below this sum, a few operations deep; 32 epsilons of it cover both.
    const auto size=[](const Vec3 value){return std::abs(value.x)+std::abs(value.y)+std::abs(value.z);};
    float weight=1.0F;
    if(motion.rotation)weight+=size(motion.rotation->x)+size(motion.rotation->y)+size(motion.rotation->z);
    const float slack=32.0F*std::numeric_limits<float>::epsilon()*weight
        *(size(center)+size(half)+size(moved_center)+size(moved_half)+size(origin_)+size(previous_origin_));
    // Far below the float range, so no particle inside the box can overflow where the box did not.
    if(!(slack<1.0e24F))return false;
    // Particles outside the emitter's frame stay where they were: the box holds both places.
    const Vec3 low=moved_center-moved_half,high=moved_center+moved_half;
    minimum={std::min(minimum.x,low.x)-slack,std::min(minimum.y,low.y)-slack,std::min(minimum.z,low.z)-slack};
    maximum={std::max(maximum.x,high.x)+slack,std::max(maximum.y,high.y)+slack,std::max(maximum.z,high.z)+slack};
    return finite(minimum)&&finite(maximum);
}

bool CpuSystem::emitter_followed() const noexcept{
    return same(origin_,previous_origin_)&&same(basis_,previous_basis_);
}

void CpuSystem::step_segment(const float delta_seconds,AdvanceStats& stats,const bool prewarming){
    const float before=time_;
    update_before_=before;update_delta_=delta_seconds;
    update_origin_start_=sampled_origin_;update_basis_start_=sampled_basis_;
    // PS-16: dependent start phase captures one clock for every parent segment.
    for(std::size_t index=0;index<emitters_.size();++index)
        schedules_before_[index]={emitters_[index].next_spawn,emitters_[index].started,emitters_[index].schedule_index};
    for(auto& instance:child_instances_)instance.segment_scheduled=false;
    time_+=delta_seconds;const EmitterMotion motion=emitter_motion();
    // MD-07: sample the attached frame independently of render-only following.
    if(delta_seconds>0.0F){
        emitter_velocity_=(origin_-sampled_origin_)*(1.0F/delta_seconds);
        if(!finite(emitter_velocity_))emitter_velocity_={};
        sampled_origin_=origin_;
    }
    auto& events=events_;
    events.clear();
    std::size_t write{};
    {
    PhaseTimer timer(measure_phases_ ? &phase_ms_[1] : nullptr);
    for(std::size_t read=0;read<particles_.size();++read){auto& particle=particles_[read];const auto& emitter=definition_.emitters[particle.emitter_index];
        if(frozen(particle.emitter_index)){if(write!=read)particles_[write]=particle;++write;continue;}
        if(time_>=particle.death_time||(detail_.local>0.7F&&emitter.killer_id==21&&particle.position.z<0)){
            emitters_[particle.emitter_index].free_slots.push_back(particle.draw_slot);
            --emitters_[particle.emitter_index].live;
            if(!children_[particle.emitter_index].empty())events.push_back({particle,true});
            ++stats.killed;continue;
        }
        // A linked particle first moves with its emitter to the current frame; the world velocity,
        // with an object-space acceleration rotated once by the current basis, moves it from there.
        update_particle(particle,emitter,delta_seconds);if(emitter.translater_id==26)follow(particle,motion);
        move_particle(particle,emitter,delta_seconds);
        if(write!=read)particles_[write]=particle;
        ++write;
    }
    particles_.resize(write);
    }
    PhaseTimer emission_timer(measure_phases_ ? &phase_ms_[0] : nullptr);
    // Stable IDs remain ascending through compaction and append. Binary lookup
    // avoids rebuilding allocating hash nodes for every particle each update.
    const auto find_parent=[&](const std::uint64_t id){
        return std::lower_bound(particles_.begin(),particles_.end(),id,
            [](const Particle& particle,const std::uint64_t wanted){return particle.id<wanted;});
    };
    for(auto& instance:child_instances_)if(instance.active){
        const auto parent=find_parent(instance.parent_id);
        if(parent==particles_.end()||parent->id!=instance.parent_id){
            instance.active=false;++stats.child_instances_detached;
        }
    }
    child_instances_.erase(std::remove_if(child_instances_.begin(),child_instances_.end(),
        [](const ChildInstance& instance){return !instance.active;}),child_instances_.end());
    process_events(events,stats);
    for(auto& instance:child_instances_){
        const auto parent=find_parent(instance.parent_id);
        if(parent==particles_.end()||parent->id!=instance.parent_id){
            instance.active=false;++stats.child_instances_detached;continue;
        }
        instance.parent_snapshot=*parent;
        const auto& emitter=definition_.emitters[instance.emitter_index];
        if(instance.segment_scheduled||frozen(instance.emitter_index)||emitter.bursting||detail_.local<=0.7F||!draw_eligible(*parent))continue;
        auto& state=emitters_[instance.emitter_index];
        state.next_spawn=schedules_before_[instance.emitter_index].next_spawn;
        state.started=schedules_before_[instance.emitter_index].started;
        state.schedule_index=schedules_before_[instance.emitter_index].schedule_index;
        schedule_emitter(instance.emitter_index,&instance.parent_snapshot,delta_seconds,before,stats,events);
        if(!state.active)instance.active=false;
    }
    child_instances_.erase(std::remove_if(child_instances_.begin(),child_instances_.end(),
        [](const ChildInstance& instance){return !instance.active;}),child_instances_.end());
    process_events(events,stats);
    // A detached system schedules no further root emission; the emitter state
    // is kept as it was so no random draw or ID is consumed on its behalf.
    for(std::size_t index=0;!detached_&&index<emitters_.size();++index){const auto& emitter=definition_.emitters[index];
        if(emitter.creator_id!=34&&emitter.creator_id!=35)continue;
        if(frozen(index)||(prewarming&&before<emitter_start_[index]))continue;
        schedule_emitter(index,nullptr,delta_seconds,before,stats,events);
    }
    process_events(events,stats);
    if(!prewarming)for(auto& state:emitters_)if(!state.frozen)state.elapsed+=delta_seconds;
    previous_origin_=origin_;
    previous_basis_=basis_;
    sampled_basis_=basis_;
}

bool CpuSystem::exhausted() const noexcept {
    if (!particles_.empty() || !child_instances_.empty()) return false;
    if (detached_) return true;
    for (std::size_t index = 0; index < emitters_.size(); ++index) {
        const auto creator = definition_.emitters[index].creator_id;
        if ((creator == 34 || creator == 35) && emitters_[index].active && !emitters_[index].frozen)
            return false;
    }
    return true;
}

void CpuSystem::schedule_emitter(const std::size_t index,const Particle* parent,const float segment_delta,
                                 const float before,AdvanceStats& stats,std::vector<ParentEvent>& events){
    auto& state=emitters_[index];const auto& emitter=definition_.emitters[index];
    if(!state.active||frozen(index)||!emitter_enabled(index))return;
    const float interval=emitter.bursting?emitter.spawn_interval:emitter.spawn_interval/emitter.particles_per_interval;
    if(!(interval>0)||!std::isfinite(interval)){state.active=false;return;}
    const auto emit=[&](const float event_time,const bool first){
        const Vec3 saved_origin=origin_;const Basis3 saved_basis=basis_;
        const MeshFrame current_frame{saved_origin,saved_basis};
        const float fraction=first?1:saturated((event_time-before)/std::max(segment_delta,std::numeric_limits<float>::min()));
        Particle sample_parent;
        if(parent){sample_parent=*parent;sample_parent.position=parent->previous_position+
            (parent->position-parent->previous_position)*fraction;}
        else{
            origin_=update_origin_start_+(saved_origin-update_origin_start_)*fraction;
            basis_=interpolate_basis(update_basis_start_,saved_basis,fraction);
        }
        std::optional<MeshFrame> saved_mesh;
        if(emitter.creator_id==35&&mesh_binding_){
            saved_mesh=mesh_binding_->frame;
            // PS-10/PS-15: the bound bone is supplied in the current host frame.
            // Re-express it at birth before linked positions are carried forward.
            const auto motion=emitter_motion(current_frame,{origin_,basis_});
            auto& mesh=mesh_binding_->frame;
            if(motion.rotation){
                mesh.origin=origin_+transformed(*motion.rotation,mesh.origin-saved_origin);
                mesh.basis={transformed(*motion.rotation,mesh.basis.x),
                    transformed(*motion.rotation,mesh.basis.y),transformed(*motion.rotation,mesh.basis.z)};
            }else mesh.origin+=motion.translation;
        }
        spawn_batch(index,event_time,parent?&sample_parent:nullptr,stats,events,&current_frame);
        if(saved_mesh)mesh_binding_->frame=*saved_mesh;
        origin_=saved_origin;basis_=saved_basis;
    };
    // PS-10: the first admitted update visits only the delay event; later
    // updates enter strictly beyond an interval and visit inclusive event times.
    if(!state.started){
        if(time_<state.next_spawn)return;
        emit(state.next_spawn,true);state.started=true;state.next_spawn+=interval;++state.schedule_index;
        if(!std::isfinite(state.next_spawn))state.active=false;
        return;
    }
    if(time_<=state.next_spawn)return;
    constexpr std::size_t max_events=100000U;std::size_t count{};
    if(time_-state.next_spawn>=emitter.lifetime){
        const double skipped=std::floor((static_cast<double>(time_)-emitter.lifetime-state.next_spawn)/interval)+1;
        state.next_spawn=static_cast<float>(state.next_spawn+skipped*interval);
        state.schedule_index+=static_cast<long>(skipped);
    }
    // PS-09: a burst count maps to stop_time = count * interval. The event at index
    // == count is the (count+1)th burst and must not fire, so the stop is tested
    // before the event, not after it. The index is carried in state.schedule_index and
    // raised by one per event (and by the number skipped above), never recomputed from
    // the accumulated float next_spawn, which drifts: at intervals such as 0.0333 a
    // recomputed index can round the wrong way and leak or lose a burst at a given step
    // size. start_delay only shifts next_spawn, so a delayed emitter keeps its full
    // count. stop_time == 0 means no limit.
    const long allowed_bursts=emitter.stop_time>0?std::lround(emitter.stop_time/interval):0;
    while(state.active&&state.next_spawn<=time_&&count++<max_events){
        if(emitter.stop_time>0&&state.schedule_index>=allowed_bursts){state.active=false;break;}
        const float event_time=state.next_spawn;
        emit(event_time,false);
        state.next_spawn+=interval;++state.schedule_index;
        if(!(state.next_spawn>event_time)||!std::isfinite(state.next_spawn)){state.active=false;break;}
    }
    if(count>=max_events)state.active=false;
}

} // namespace eawr::presentation::particles
