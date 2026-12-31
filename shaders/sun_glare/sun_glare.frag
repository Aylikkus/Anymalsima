$input v_lens, v_intensity

#include <bgfx_shader.sh>

void main()
{
    vec2 p = v_lens.xy;
    vec2 sun = v_lens.zw;
    vec2 d = p - sun;
    vec3 glow = vec3(0.17, 0.10, 0.045) * exp(-dot(d, d) * 11.0);
    float ring = length(p + sun * 0.84);
    glow += vec3(0.075, 0.034, 0.018)
          * (1.0 - smoothstep(0.0, 0.025, abs(ring - 0.115)));
    glow += vec3(0.023, 0.057, 0.082)
          * (1.0 - smoothstep(0.018, 0.048, length(p + sun * 0.36)));
    glow += vec3(0.085, 0.048, 0.026)
          * (1.0 - smoothstep(0.012, 0.032, length(p - sun * 0.53)));
    // The shared glare quad contains both windings, drawn additively.
    gl_FragColor = vec4(glow * (0.5 * v_intensity), 1.0);
}
