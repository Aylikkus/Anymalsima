$input a_position, a_normal, a_tangent, a_texcoord0, a_texcoord1, a_color0
$output v_position, v_normal, v_layer, v_color0, v_cover, v_patch, v_surface_sun, v_canopy

#include <bgfx_shader.sh>
#include "../river_wave.sh"
#include "../sky_colors.sh"
#include "../sphere_sun.sh"
#include "../torus_sun.sh"

SAMPLER2D(u_canopy_map, 10);
// x = canopy fade start, y = canopy fade end (distance from the eye).
uniform vec4 u_canopy_range;
uniform vec4 u_detail_origin;
uniform vec4 u_world_eye; // XZ repeat phase, world eye height, fog distance
// xy = canonical patch origin, z = world width in tiles,
// w = 0 legacy global / 1 sphere / 2 torus.
uniform vec4 u_lod_sun_frame;

// Fade the distant canopy out over CanopyFadeTiles (origin.w) outside the
// detailed columns. The map stores a signed distance in tiles around 0.5,
// so the ramp starts at zero height on the hand-over boundary.
float canopyLift(vec2 samplePos)
{
    vec2 uv = (samplePos - u_detail_origin.xy) / u_detail_origin.z;
    if (any(lessThan(uv, vec2_splat(0.0))) || any(greaterThanEqual(uv, vec2_splat(1.0))))
        return 1.0;
    float encoded = texture2DLod(u_canopy_map, uv, 0.0).r;
    float fade = max(u_detail_origin.w, 0.001);
    float signedDistance = (encoded - 0.5) * 2.0 * fade;
    return smoothstep(0.0, fade, signedDistance);
}

void main()
{
    vec3 vertex = a_position;
    v_position = mul(u_model[0], vec4(a_position, 1.0)).xyz;
    v_patch = a_position.xz;
    v_canopy = vec3_splat(0.0);
    if (a_texcoord1 < -2.5 && a_texcoord1 > -3.5)
        vertex.y += riverOffset(v_position, v_position.xz + u_world_eye.xz, a_texcoord0);
    v_position.y += vertex.y - a_position.y;
    if (a_texcoord1 >= -1.0 && a_tangent.z > 0.0) {
        vec2 atlas = mod(u_lod_sun_frame.xy + a_position.xz, vec2_splat(128.0));
        float gust = sin(dot(atlas, vec2(4.0, 3.0)) * 0.049087385 + u_world_water.x * 1.7);
        float distanceFade = 1.0 - smoothstep(u_canopy_range.x, u_canopy_range.y, length(v_position));
        float canopy = canopyLift(v_position.xz);
        vertex.y += canopy * a_tangent.z * distanceFade * (1.0 + 0.045 * gust);
        // Far canopy shading amount: only dense grass has tangent.z > 0.
        float grassAmount = smoothstep(0.02, 0.45, a_tangent.z);
        v_canopy = vec3(canopy * distanceFade * grassAmount,
                        a_tangent.z, 0.0);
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
