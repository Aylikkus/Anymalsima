$input v_normal, v_texcoord0

#include <bgfx_shader.sh>

uniform vec4 u_baseColor;
// x: has base-colour texture, y: alpha mode (0 opaque, 1 mask, 2 blend),
// z: mask cutoff.
uniform vec4 u_iconParams;
// xyz: direction from the surface towards the key light, w: ambient.
uniform vec4 u_iconLight;
// x: hemisphere fill strength.
uniform vec4 u_iconFill;
SAMPLER2D(u_texture, 0);

void main()
{
    vec4 color = u_baseColor;
    if (u_iconParams.x > 0.5)
    {
        color *= texture2D(u_texture, v_texcoord0);
    }

    if (u_iconParams.y > 1.5)
    {
        // Blend materials keep their alpha; the target starts transparent.
    }
    else
    {
        if (u_iconParams.y > 0.5 && color.a < u_iconParams.z)
        {
            discard;
        }
        color.a = 1.0;
    }

    vec3 normal = normalize(v_normal);
    float key = abs(dot(normal, normalize(u_iconLight.xyz)));
    float hemisphere = 0.5 + 0.5 * abs(normal.y);
    float lighting = u_iconLight.w + u_iconFill.x * hemisphere + 0.72 * key;
    gl_FragColor = vec4(color.rgb * lighting, color.a);
}
