$input v_uv, v_position

#include <bgfx_shader.sh>

SAMPLER2D(u_item_base, 0);
uniform vec4 u_item_color;
uniform vec4 u_item_material;
uniform vec4 u_shadow_caster;

void main()
{
    float alpha = texture2D(u_item_base, v_uv).a * u_item_color.a;
    if (u_item_material.x > 0.5 &&
        alpha < (u_item_material.x > 1.5 ? 0.5 : u_item_material.y)) discard;
    gl_FragColor = vec4(length(v_position) * u_shadow_caster.x, 0.0, 0.0, 1.0);
}
