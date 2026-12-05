$input a_position, a_normal, a_tangent, a_texcoord0, a_texcoord1, a_color0
$output v_position, v_normal, v_layer, v_color0, v_cover

#include <bgfx_shader.sh>
#include "../river_wave.sh"

// x/z: nearest-image offset, y: real patch depth in tiles. The patch world
// origin (including that offset) is u_lod_patch.xy.
uniform vec4 u_lod_shift;
uniform vec4 u_lod_patch;

void main()
{
    vec3 vertex = a_position;
    if (a_texcoord1 < -2.5 && a_texcoord1 > -3.5)
        vertex.y += riverRise(a_position.xz);
    gl_Position = mul(u_modelViewProj, vec4(vertex, 1.0));
    // Vertices are patch-local; rebuild world space for texturing and light.
    v_position = a_position + vec3(u_lod_patch.x, 0.0, u_lod_patch.y);
    v_normal = a_normal;
    v_layer = a_texcoord1;
    v_color0 = a_color0;
    // x: column top above a stepped wall (ground-cover fringe), else -1;
    // y: ordinary face (0), smooth skirt (1), stepped boundary wall (2).
    // Flowing water uses these two components for its horizontal direction.
    v_cover = a_texcoord0;
}
