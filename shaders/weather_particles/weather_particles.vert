$input a_position, i_data0, i_data1
$output v_uv, v_data

#include <bgfx_shader.sh>

// World-space near precipitation. One instanced quad per drop or flake.
//   i_data0: xyz = centre relative to the eye, w = 0 rain / 1 snow
//   i_data1: xy = half width and half height, z = alpha, w = inverse fall speed
uniform vec4 u_weather_right; // camera right in world space
uniform vec4 u_weather_up;    // camera up in world space

void main()
{
    float kind = i_data0.w;
    vec3 side = normalize(u_weather_right.xyz);
    // The two camera uniforms carry the opposite horizontal drift in w.
    vec3 vertical = kind > 0.5 ? normalize(u_weather_up.xyz)
                               : vec3(u_weather_right.w * i_data1.w, 1.0,
                                      u_weather_up.w * i_data1.w);
    // Avoid subpixel flicker at the handoff and huge quads near the eye.
    float distance = length(i_data0.xyz);
    float width = i_data1.x;
    float alpha = i_data1.z;
    if (kind < 0.5) {
        width = max(width, distance * 1.1 * u_viewTexel.y);
        alpha *= smoothstep(0.6, 2.5, distance);
    }
    vec3 position = i_data0.xyz
                  + side * (a_position.x * width)
                  + vertical * (a_position.y * i_data1.y);
    gl_Position = mul(u_viewProj, vec4(position, 1.0));
    v_uv = a_position.xy;
    v_data = vec2(alpha, kind);
}
