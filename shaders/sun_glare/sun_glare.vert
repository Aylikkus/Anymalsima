$input a_position
$output v_lens, v_intensity

#include <bgfx_shader.sh>
#include "../sky_colors.sh"
#include "../sun_shadow.sh"

void main()
{
    vec3 direction = mul(u_view, vec4(skySunDirection(), 0.0)).xyz;
    vec2 source = direction.xy / max(direction.z, 0.01);
    vec2 plane = a_position.xy / vec2(u_proj[0][0], u_proj[1][1]);
    v_lens = vec4(plane, source);
    // Project the eye into the depth maps. A trunk or wall between the
    // camera and the sun extinguishes the reflections across the lens.
    float nearLight = shadow2D(u_sun_near, vec3(u_sun_rows[0].w,
        u_sun_rows[1].w, u_sun_rows[2].w));
    float farLight = shadow2D(u_sun_far, vec3(u_sun_rows[6].w,
        u_sun_rows[7].w, u_sun_rows[8].w));
    float edge = max(abs(source.x / plane.x), abs(source.y / plane.y));
    v_intensity = nearLight * farLight * smoothstep(0.02, 0.18, u_sun_info.y)
                * (1.0 - smoothstep(0.08, 0.85, u_sun_info.z))
                * (1.0 - smoothstep(0.68, 1.02, edge));
    gl_Position = vec4(a_position.xy, 0.0, 1.0);
}
