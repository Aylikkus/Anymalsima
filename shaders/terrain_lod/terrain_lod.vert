$input a_position, a_normal, a_tangent, a_texcoord0, a_texcoord1, a_color0
$output v_position, v_normal, v_layer, v_color0, v_cover, v_patch, v_surface_sun

#include <bgfx_shader.sh>
#include "../river_wave.sh"
#include "../sky_colors.sh"
#include "../sphere_sun.sh"
#include "../torus_sun.sh"

SAMPLER2D(u_detail_map, 2);
uniform vec4 u_detail_origin;
uniform vec4 u_world_eye; // XZ repeat phase, world eye height, fog distance
// xy = canonical patch origin, z = world width in tiles,
// w = 0 legacy global / 1 sphere / 2 torus.
uniform vec4 u_lod_sun_frame;

// Pin the canopy to the original terrain where it joins detailed
// chunks. Sample each side of an edge in the signed image being drawn.
float detailAt(vec2 samplePos, float y)
{
    vec2 uv = (samplePos - u_detail_origin.xy) / u_detail_origin.z;
    if (any(lessThan(uv, vec2_splat(0.0))) || any(greaterThanEqual(uv, vec2_splat(1.0))))
        return 0.0;
    vec4 mask = texture2DLod(u_detail_map, uv, 0.0);
    vec2 band = floor(mask.ba * 255.0 + 0.5) * 16.0;
    return band.y == 0.0 || (y >= band.x && y < band.y) ? mask.r : 0.0;
}

void main()
{
    vec3 vertex = a_position;
    v_position = mul(u_model[0], vec4(a_position, 1.0)).xyz;
    v_patch = a_position.xz;
    if (a_texcoord1 < -2.5 && a_texcoord1 > -3.5)
        vertex.y += min(1.0, length(a_texcoord0)) * riverRise(v_position.xz + u_world_eye.xz);
    if (a_texcoord1 >= -1.0 && a_tangent.z > 0.0) {
        vec2 atlas = mod(u_lod_sun_frame.xy + a_position.xz, vec2_splat(128.0));
        float gust = sin(dot(atlas, vec2(4.0, 3.0)) * 0.049087385 + u_world_water.x * 1.7);
        float fade = 1.0 - smoothstep(240.0, 640.0, length(v_position));
        vec2 at = v_position.xz;
        float y = v_position.y + u_world_eye.y - 0.01;
        vec2 offset = vec2(0.04, 0.04);
        float detail = max(detailAt(at - offset, y), detailAt(at + offset, y));
        offset.x = -offset.x;
        detail = max(detail, max(detailAt(at - offset, y), detailAt(at + offset, y)));
        vertex.y += (1.0 - detail) * a_tangent.z * fade * (1.0 + 0.045 * gust);
    }
    gl_Position = mul(u_modelViewProj, vec4(vertex, 1.0));
    v_normal = a_normal;
    // Shade a liquid top as one surface across triangulated ramps.
    if (a_texcoord1 < -1.5 && a_normal.y > 0.01)
        v_normal = vec3(0.0, 1.0, 0.0);
    v_layer = a_texcoord1;
    v_color0 = a_color0;
    // Vertical water reuses tangent XY for distances below the lip
    // and above the receiving pool, measured in tiles.
    if (a_texcoord1 < -1.5 && a_texcoord1 > -4.5 && abs(a_normal.y) < 0.01)
        v_color0.gb = a_tangent.xy;
    // x: column top above a stepped wall (ground-cover fringe), else -1;
    // y: ordinary face (0), smooth skirt (1), stepped boundary wall (2).
    // Flowing water uses these two components for its horizontal direction.
    v_cover = a_texcoord0;
    if (a_texcoord1 >= -1.0 && a_normal.y > 0.65 && a_texcoord0.y == 0.0)
        v_cover.x = -1.0 - (vertex.y - a_position.y);
    // Position-dependent daylight: a root LOD patch spans up to 2048 tiles,
    // so one direction sampled at its centre would split neighbours into day
    // and night. Evaluate it per vertex for both shapes.
    vec3 globalSun = skyGlobalSunDirection();
    if (u_lod_sun_frame.w > 1.5) {
        v_surface_sun = torusSunLocal(globalSun,
                                      u_lod_sun_frame.x + a_position.x,
                                      u_lod_sun_frame.z);
    } else if (u_lod_sun_frame.w > 0.5) {
        v_surface_sun = sphereSunInAtlasFrame(
            globalSun, u_lod_sun_frame.xy + a_position.xz,
            u_lod_sun_frame.z);
    } else {
        v_surface_sun = globalSun;
    }
}
