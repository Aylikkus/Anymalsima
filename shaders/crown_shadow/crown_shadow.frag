$input v_uv

#include <bgfx_shader.sh>
SAMPLER2DARRAY(u_texture_array, 0);

void main()
{
    if (v_uv.z > -0.5 &&
        texture2DArray(u_texture_array, vec3(v_uv.xy, floor(v_uv.z + 0.5))).a < 0.5)
        discard;
    gl_FragColor = vec4_splat(1.0);
}
