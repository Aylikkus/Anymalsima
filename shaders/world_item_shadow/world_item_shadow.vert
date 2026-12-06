$input a_position, a_texcoord0
$output v_uv, v_position

#include <bgfx_shader.sh>

void main()
{
    vec4 local = vec4(a_position, 1.0);
    gl_Position = mul(u_modelViewProj, local);
    v_position = mul(u_model[0], local).xyz;
    v_uv = a_texcoord0;
}
