// Both meshes use the same wrapped world coordinates. Sharing the height
// field at corners keeps the surface closed where the current turns.
uniform vec4 u_world_water;

float riverRise(vec2 position)
{
    vec2 phase = mod(position, 16.0) * 0.3926990817;
    return 0.045 * sin(phase.x + 2.0 * phase.y - 2.1 * u_world_water.x)
         + 0.022 * sin(2.0 * phase.x - phase.y + 1.4 * u_world_water.x);
}

// Near clipping cuts the surface along the same plane used for the sky
// and terrain immersion mask. Keep the first ring of wave vertices on
// that plane, then blend back to independent waves beyond the near quad.
float riverOffset(vec3 relative, vec2 phase, vec2 current)
{
    float strength = min(1.0, length(current));
    float rise = strength * riverRise(phase);
    float nearZ = -mul(u_proj, vec4(0.0, 0.0, 0.0, 1.0)).z
                / mul(u_proj, vec4(0.0, 0.0, 1.0, 0.0)).z;
    float level = (u_world_water.y - 2.0) * nearZ;
    float radius = 1.42 + nearZ * length(vec2(1.0, 1.0 / u_proj[0][0]));
    float lockWeight = 1.0 - smoothstep(radius, radius + 2.0, length(relative.xz));
    lockWeight *= 1.0 - smoothstep(1.5, 2.0, abs(u_world_water.y - 2.0));
    // Leave unrelated terraces and the feet of waterfalls alone.
    lockWeight *= 1.0 - smoothstep(0.12, 0.35, abs(level - relative.y));
    return mix(rise, level - relative.y, lockWeight * step(0.001, strength));
}
