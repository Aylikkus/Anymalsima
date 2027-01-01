$input v_uv, v_data

#include <bgfx_shader.sh>

uniform vec4 u_sky_sun;      // w: local daylight, 0 at night, 1 in full day
uniform vec4 u_sky_weather;  // x: cloud cover

void main()
{
    float kind = v_data.y;
    float day = clamp(u_sky_sun.w, 0.0, 1.0);
    float cloud = clamp(u_sky_weather.x, 0.0, 1.0);
    vec3 colour;
    float alpha;

    if (kind > 0.5) {
        // A soft round flake, cool at night and warm-white in daylight.
        float flake = 1.0 - smoothstep(0.42, 1.0, length(v_uv));
        alpha = v_data.x * flake;
        colour = mix(vec3(0.58, 0.70, 0.92), vec3(1.0, 0.98, 0.93), day);
        colour *= mix(1.0, 0.84, cloud * 0.6);
    } else {
        // A bright bead leads a tapering trail. The darker outer edge
        // keeps the drop distinct against pale clouds as well as foliage.
        float along = 0.5 - 0.5 * v_uv.y;
        float bead = 1.0 - smoothstep(0.0, 0.14, abs(along - 0.88));
        float x = abs(v_uv.x) / (0.45 + 0.34 * along + 0.21 * bead);
        float tip = 1.0 - smoothstep(0.90, 1.0, along);
        float narrow = smoothstep(0.22, 0.80, fwidth(v_uv.x));
        float core = mix(1.0 - smoothstep(0.08, 0.62, x), 0.84, narrow);
        alpha = v_data.x * (1.0 - smoothstep(0.56, 1.0, x))
                * smoothstep(0.0, 0.36, along) * tip * (0.68 + 0.32 * bead);
        vec3 light = mix(vec3(0.34, 0.46, 0.67), vec3(0.80, 0.90, 1.0), day);
        colour = mix(vec3(0.08, 0.13, 0.21), light, mix(core, 1.0, bead));
    }

    if (alpha <= 0.002) discard;
    gl_FragColor = vec4(colour, min(alpha, 0.9));
}
