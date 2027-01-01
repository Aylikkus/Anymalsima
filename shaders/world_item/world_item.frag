$input v_uv, v_position, v_normal, v_tangent, v_probe, v_item_info, v_surface_sun

#include <bgfx_shader.sh>

SAMPLER2D(u_item_base, 0);
SAMPLER2D(u_item_normal, 1);
SAMPLER2D(u_item_emissive, 2);
SAMPLER2D(u_shadow_atlas, 3);
SAMPLER2D(u_lod_light_map, 4);
SAMPLER2D(u_sky_occlusion, 6);
SAMPLER2D(u_diffuse_map, 7);
#define SURFACE_NO_MATERIAL_ARRAYS
#include "../world_surface.sh"

uniform vec4 u_item_color;
uniform vec4 u_item_material;
uniform vec4 u_item_glow;

void main()
{
    vec4 base = texture2D(u_item_base, v_uv) * u_item_color;
    if (u_item_material.x > 0.5 && u_item_material.x < 1.5 &&
        base.a < u_item_material.y) discard;
    float ghost = v_item_info.x;
    if (abs(ghost) > 0.01) {
        vec3 tint = ghost > 0.0 ? vec3(0.16, 0.92, 0.49)
                                : vec3(1.0, 0.20, 0.15);
        if (ghost > 1.5) tint = vec3(0.17, 0.67, 1.0);
        gl_FragColor = vec4(mix(tint, base.rgb, 0.20), 0.47);
        return;
    }

    vec3 geometric = normalize(v_normal);
    if (dot(geometric, -v_position) < 0.0) geometric = -geometric;
    vec3 normal = geometric;
    if (u_item_material.z > 0.5) {
        vec3 t = normalize(v_tangent - geometric * dot(v_tangent, geometric));
        vec3 n = decodeTangentNormal(texture2D(u_item_normal, v_uv));
        normal = normalize(t * n.x + cross(geometric, t) * n.y +
                           geometric * n.z);
    }
    float resident = clamp(v_item_info.y, 0.0, 1.0);
    float sky = v_probe.x;
    if (resident < 0.999) {
        float coarse = surfaceStructureSky(v_position, vec3_splat(0.0));
        sky = mix(min(sky, coarse), sky, resident);
    }
    vec3 far = surfaceFarLight(v_position, normal, geometric, resident) +
               surfaceLodLight(v_position) * (1.0 - resident);
    vec3 sun = normalize(v_surface_sun);
    vec3 lit = surfaceLight(v_position, geometric, normal, base.rgb, vec2(sky, v_probe.y),
                            surfaceLightTint(v_probe.zw), normal, 0.0, far, 0.0,
                            sun, vec2(sky, v_item_info.z));
    lit = surfaceRain(lit, v_position, geometric, normal, sky, sun, false);
    lit += texture2D(u_item_emissive, v_uv).rgb * u_item_glow.rgb;
    gl_FragColor = vec4(surfaceFog(v_position, lit, sun),
                        u_item_material.x > 1.5 ? base.a : 1.0);
}
