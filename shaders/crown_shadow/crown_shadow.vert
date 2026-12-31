$input a_position, a_texcoord0, i_data0, i_data1
$output v_uv

#include <bgfx_shader.sh>
#include "../sphere_sun.sh"

uniform vec4 u_world_eye;
uniform vec4 u_foliage;
uniform vec4 u_sphere_sun;
#include "../foliage/position.sh"

void main()
{
    vec3 rel = foliagePosition(a_position, a_texcoord0.w, i_data0, i_data1,
                               cos(i_data0.w), sin(i_data0.w), i_data1.w < 0.0);
    gl_Position = mul(u_viewProj, vec4(rel, 1.0));
    v_uv = a_texcoord0;
}
