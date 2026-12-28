"""The full form of the lobe hull (CEM-32): every light lobe and the sheen, as the mod's effect works them out.

The game draws the form in src/presentation/godot/legacy/mesh_bump_lobes_colorize.hpp. This text is the reference it is compared
with in test_mesh_bump_lobes_shader.py, whose recorded pixels come from the mod's effect. It uses the helper functions of that
header (shader_shared).
"""

FULL_FORM = """
vec3 eawr_all_light(vec3 n) {
    vec4 h = vec4(n, 1.0);
    return vec3(dot(h, eawr_sph_r * h), dot(h, eawr_sph_g * h), dot(h, eawr_sph_b * h));
}

vec3 eawr_fill_light(vec3 n) {
    vec4 h = vec4(n, 1.0);
    return vec3(dot(h, eawr_sph_fill_r * h), dot(h, eawr_sph_fill_g * h), dot(h, eawr_sph_fill_b * h));
}

// One highlight on a rough surface, without its colour: x its size, y the part that gains from a grazing angle.
// The half vector is never built: for unit vectors its two cosines follow from the three plain ones.
vec2 eawr_highlight(vec3 toward, vec3 normal, vec3 to_eye, float facing, float spread, float hidden, float open_to_eye) {
    float along = dot(toward, to_eye);
    float slant = dot(normal, toward);
    float shorten = inversesqrt(max(2.0 + 2.0 * along, 0.00000001));
    float centred = clamp((facing + slant) * shorten, 0.0, 1.0);
    float lit = clamp(slant, 0.0, 1.0);
    float held = max(lit, 0.0001);
    float peak = centred * centred * (spread - 1.0) + 1.0;
    float open_to_light = held / (held * (1.0 - hidden) + hidden);
    float size = lit * spread / (3.14159265 * peak * peak) * open_to_eye * open_to_light
        / max(0.001, 2.0 * max(facing, 0.05) * held);
    return vec2(size, size * eawr_fifth(1.0 - clamp((1.0 + along) * shorten, 0.0, 1.0)));
}

// The sheen along one of the two texture directions, where that side is brighter than the surface itself.
vec3 eawr_sheen(vec3 toward, vec3 normal, vec3 to_eye, float facing, float spread, vec3 bare, vec3 own_light) {
    vec3 side_light = max(eawr_all_light(toward), vec3(0.0));
    float gain = max(eawr_brightness(side_light - own_light), 0.0);
    float along = dot(toward, to_eye);
    float slant = dot(normal, toward);
    float shorten = inversesqrt(max(2.0 + 2.0 * along, 0.00000001));
    float centred = clamp((facing + slant) * shorten, 0.0, 1.0);
    float peak = centred * centred * (spread - 1.0) + 1.0;
    vec3 mirror = mix(bare, vec3(1.0), eawr_fifth(1.0 - clamp((1.0 + along) * shorten, 0.0, 1.0)));
    return mirror * side_light * (clamp(slant, 0.0, 1.0) * spread / (3.14159265 * peak * peak) * gain
        * step(0.001, gain));
}

void fragment() {
    vec4 base = texture(BaseTexture, UV);
    vec4 map = texture(NormalTexture, UV);
    vec3 colorization = eawr_unit_colorization.a < 0.0 ? eawr_colorization : eawr_unit_colorization.rgb;
    vec3 scale = eawr_light_scale.rgb * eawr_unit_light_scale;
    vec3 paint = mix(base.rgb, colorization * base.rgb, base.a) * eawr_diffuse;

    // The surface: its normal, how metallic and how rough it is, and how strongly it bends at this pixel.
    vec3 face = eawr_unit(eawr_world_normal);
    vec3 tangent = eawr_unit(eawr_world_tangent);
    vec3 binormal = eawr_unit(eawr_world_binormal);
    vec2 slope = 2.0 * map.xy - vec2(1.0);
    float rise = sqrt(clamp(1.0 - dot(slope, slope), 0.0, 1.0));
    vec3 normal = eawr_unit(slope.x * tangent + slope.y * binormal + rise * face);
    float metal = clamp(1.0 - map.z, 0.0, 1.0);
    float matte = max(1.0 - map.w, 0.04);
    vec3 step_x = dFdx(normal);
    vec3 step_y = dFdy(normal);
    float bend_x = dot(step_x, step_x);
    float bend_y = dot(step_y, step_y);
    float bend = clamp(sqrt(bend_x) + sqrt(bend_y), 0.0, 1.0);
    // Bending widens the highlights, so a small far hull does not sparkle.
    float width = clamp(matte * matte + 0.18 * clamp(bend_x + bend_y, 0.0, 1.0), 0.0, 1.0);
    float rough = sqrt(width);
    float spread = width * width;
    float open_surface = 1.0 - 0.375 * bend;
    float upright = clamp(dot(face, normal), 0.0, 1.0);

    vec3 to_eye = eawr_unit(CAMERA_POSITION_WORLD - eawr_world_position);
    float facing = dot(normal, to_eye);
    float seen = max(facing, 0.0001);
    float graze = eawr_fifth(1.0 - seen);

    // Soft light: from the front, a little through the back, and once more between bright surfaces.
    float shade_floor = 0.8 * eawr_brightness(vec3(eawr_sph_fill_r[3][3], eawr_sph_fill_g[3][3], eawr_sph_fill_b[3][3]));
    vec3 front = max(eawr_fill_light(normal) - vec3(shade_floor), vec3(0.0));
    vec3 back = max(eawr_fill_light(-normal) - vec3(shade_floor), vec3(0.0));
    vec3 between = max(eawr_all_light(eawr_unit(normal + face)), vec3(0.0));
    float open_front = mix(clamp(open_surface * upright, 0.0, 1.0), 1.0, 0.5 * metal);
    vec3 body = (1.0 - metal) * paint;
    vec3 soft = body * scale * (2.0 * open_front * front + 0.08 * back)
        + (1.0 - metal) * between * (paint / max(vec3(1.0) - 0.28 * paint, vec3(0.001)) - paint);

    // The mirror colour: a thin coat on paint, the paint itself on metal.
    vec3 bare = mix(0.04 * eawr_specular, paint, metal);
    vec3 surround = vec3(eawr_sph_r[3][3], eawr_sph_g[3][3], eawr_sph_b[3][3]);
    vec3 surround_tint = surround / max(eawr_brightness(surround), 0.001);
    float edge = 0.5 * (1.0 - seen) * (1.0 - seen);
    vec3 mirror = bare * mix(vec3(1.0), surround_tint, edge);

    // What the surface mirrors of its surroundings: the light matrices, or the sky where a sky cube exists.
    vec3 mirror_normal = eawr_unit(mix(normal, face, 0.5 * (1.0 - upright)));
    vec3 mirrored = reflect(-to_eye, mirror_normal);
    vec3 mirrored_mean = eawr_unit(mix(mirrored, face, width));
    vec3 seen_all = max(eawr_all_light(mirrored_mean), vec3(0.0));
    vec3 seen_fill = max(eawr_fill_light(mirrored_mean), vec3(0.0));
    vec3 seen_around = mix(seen_all, seen_fill, width);
    vec3 sky_highlight = vec3(0.0);
    vec3 sky_behind = vec3(0.0);
    // Without a rendered cube the sampler holds one black texel per face, three wide.
    if (textureSize(eawr_sky_cube, 0).x > 3) {
        vec3 sky = textureLod(eawr_sky_cube, eawr_sky_cube_uv(mirrored), 0.0).rgb;
        float sky_brightness = eawr_brightness(sky);
        vec3 main_direction = eawr_lobe_direction[2].xyz;
        vec3 main_sky = textureLod(eawr_sky_cube, eawr_sky_cube_uv(main_direction), 0.0).rgb;
        if (sky_brightness > 0.001) {
            seen_around = mix(seen_around, sky, clamp(4.0 * sky_brightness, 0.0, 1.0));
            if (eawr_brightness(main_sky) > 0.001) {
                sky_highlight = main_sky
                    * (1.0 - smoothstep(0.7, 0.95, dot(main_direction, eawr_light_direction)));
            }
        }
        sky_behind = textureLod(eawr_sky_cube, eawr_sky_cube_uv(-to_eye), 0.0).rgb;
    }
    // The mirrored share of light from all round by roughness and angle, as a fit instead of a table.
    float falloff = 1.0 - rough;
    float bias = min(falloff * falloff, exp2(-9.28 * seen)) * falloff + 0.0425 - 0.0275 * rough;
    float share = clamp(-1.04 * bias + 1.04 - 0.572 * rough, 0.0, 1.0);
    float share_edge = clamp(1.04 * bias + 0.022 * rough - 0.04, 0.0, 1.0);
    vec3 mirror_share = bare * share + vec3(share_edge);
    float lost = clamp(1.0 - share - share_edge, 0.0, 1.0);
    vec3 bounce = mix(bare, vec3(1.0), 0.047619);
    vec3 gleam = mirror_share * (seen_around + seen_fill + max(seen_all - seen_fill, vec3(0.0)) * map.w)
        + metal * falloff * falloff * seen_around * lost * bounce
            / max(vec3(1.0) - bounce * (1.0 - lost), vec3(0.001));

    // The narrow highlights.
    float hidden = 0.125 * (rough + 1.0) * (rough + 1.0);
    float held_eye = max(facing, 0.05);
    float open_to_eye = held_eye / (held_eye * (1.0 - hidden) + hidden);
    float sides = rough * open_surface;
    vec3 lobes = vec3(0.0);
    vec3 lobe_edges = vec3(0.0);
    for (int i = 0; i < 16; i++) {
        vec4 lobe = eawr_lobe_direction[i];
        vec4 tint = eawr_lobe_color[i];
        vec2 size = eawr_highlight(lobe.xyz, normal, to_eye, facing, spread, hidden, open_to_eye);
        vec3 color = tint.rgb * (lobe.w + tint.w * sides);
        lobes += color * size.x;
        lobe_edges += color * size.y;
    }
    vec3 own_light = max(eawr_all_light(normal), vec3(0.0));
    vec2 opposite = eawr_highlight(-eawr_light_direction, normal, to_eye, facing, spread, hidden, open_to_eye);
    vec3 opposite_color = own_light * (0.5 * eawr_brightness(eawr_light_diffuse));
    vec2 toward_main = eawr_highlight(eawr_lobe_direction[2].xyz, normal, to_eye, facing, spread, hidden, open_to_eye);
    lobes += opposite_color * opposite.x + sky_highlight * toward_main.x;
    lobe_edges += opposite_color * opposite.y + sky_highlight * toward_main.y;
    gleam += mirror * lobes + (vec3(1.0) - bare) * lobe_edges;
    float sheen_width = max(0.5 * rough, 0.04);
    float sheen_spread = sheen_width * sheen_width * sheen_width * sheen_width;
    gleam += 0.4 * (eawr_sheen(tangent, normal, to_eye, facing, sheen_spread, bare, own_light)
        + eawr_sheen(binormal, normal, to_eye, facing, sheen_spread, bare, own_light));

    // The sun: a wrapped, roughness-aware body light and one highlight.
    vec2 sun_size = eawr_highlight(eawr_light_direction, normal, to_eye, facing, spread, hidden, open_to_eye);
    vec3 sun_highlight = eawr_light_specular * scale * (bare * (sun_size.x - sun_size.y) + vec3(sun_size.y));
    // The cosine between the sun and the half vector, squared.
    float halfway = 0.5 + 0.5 * dot(eawr_light_direction, to_eye);
    float sun_graze = eawr_fifth(1.0 - sqrt(clamp(halfway, 0.0, 1.0)));
    float wrapped = clamp((dot(normal, eawr_light_direction) + 0.15) * 0.869565, 0.0, 1.0);
    float return_light = 2.0 * halfway * rough - 0.5;
    vec3 sun_body = 2.0 * eawr_light_diffuse * scale * body * (vec3(1.0) - mix(bare, vec3(1.0), sun_graze))
        * (wrapped * (1.0 + return_light * graze) * (1.0 + return_light * eawr_fifth(1.0 - wrapped)));

    // Hollows mirror less.
    float open_mirror = clamp(pow(upright + seen, exp2(-16.0 * rough - 1.0)) + mix(upright, 1.0, 0.5 * metal) - 1.0,
        0.0, 1.0) * clamp(1.0 - 0.75 * bend, 0.0, 1.0);
    vec3 stored_rgb = soft + sun_body + (sun_highlight + gleam) * open_mirror + eawr_emissive;
    if (eawr_brightness(sky_behind) > 0.001) {
        stored_rgb = mix(sky_behind, stored_rgb,
            clamp(eawr_distance_fog_vals.x * length(eawr_projected_position) + eawr_distance_fog_vals.y, 0.0, 1.0));
    }
    // The original writes to an 8-bit target before anything darkens it.
    ALBEDO = eawr_stored_albedo(clamp(stored_rgb, 0.0, 1.0));
}
"""
