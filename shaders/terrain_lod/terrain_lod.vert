$input a_position, a_normal, a_tangent, a_texcoord0, a_texcoord1, a_color0
$output v_position, v_normal, v_layer, v_color0, v_cover, v_patch, v_surface_sun

#include <bgfx_shader.sh>
#include "../river_wave.sh"
#include "../sky_colors.sh"
#include "../sphere_sun.sh"

uniform vec4 u_world_eye; // XZ repeat phase, world eye height, fog distance
// xy = canonical patch origin, z = atlas tiles per side, w = spherical world.
uniform vec4 u_lod_sun_frame;

void main()
{
    vec3 vertex = a_position;
    v_position = mul(u_model[0], vec4(a_position, 1.0)).xyz;
    v_patch = a_position.xz;
    if (a_texcoord1 < -2.5 && a_texcoord1 > -3.5)
        vertex.y += min(1.0, length(a_texcoord0)) * riverRise(v_position.xz + u_world_eye.xz);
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
    // Spherical daylight is local to the atlas point: a root LOD patch spans
    // up to 2048 tiles, so one direction sampled at its centre would split
    // neighbours into day and night along a seam. Evaluate it per vertex.
    v_surface_sun = u_lod_sun_frame.w > 0.5
        ? sphereSunInAtlasFrame(skyGlobalSunDirection(),
                                u_lod_sun_frame.xy + a_position.xz,
                                u_lod_sun_frame.z)
        : skyGlobalSunDirection();
}
