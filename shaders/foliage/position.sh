vec3 yawRotate(vec3 v, float c, float s)
{
    return vec3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

vec3 foliagePosition(vec3 vertex, float height, vec4 base, vec4 scale,
                     float c, float s, bool falling)
{
    vec3 local = yawRotate(vertex * scale.xyz, c, s);
    // Wind: tips sway most; each plant has its own phase, and a slow gust
    // wave travels across the world.

    vec3 world = base.xyz + u_world_eye.xyz;
    // The gust lattice must not use the signed chart position: a seam rebase
    // reflects that position, so every crown would jump to another sway phase
    // at the same instant. Use the canonical atlas point on a sphere. The
    // lattice repeats every 128 tiles, so reduce to that period to keep the
    // phase precise at large world coordinates.
    vec2 windPosition = world.xz;
    if (u_sphere_sun.y > 0.5 && u_sphere_sun.y < 1.5)
        windPosition = sphereCanonicalAtlas(world.xz, u_sphere_sun.x).xy;
    windPosition = mod(windPosition, vec2_splat(128.0));
    const float cycle = 6.2831853 / 128.0;
    float seed = scale.w * 6.2831853;
    float phase = seed + cycle * dot(windPosition, vec2(4.0, 3.0));
    float sidePhase = 1.3 * seed + cycle * dot(windPosition, vec2(5.0, 4.0));
    float gust = 0.6 + 0.4 * sin(u_foliage.x * 0.35 +
                                cycle * (windPosition.x + windPosition.y));
    vec2 sway = vec2(sin(u_foliage.x * 1.7 + phase),
                     cos(u_foliage.x * 1.3 + sidePhase));
    float amplitude = u_foliage.z > 0.5
        ? 0.3 * height
        : height * height * (0.04 + 0.05 * max(vertex.y, 0.0));
    local.xz += sway * (u_foliage.y * gust * amplitude);
    vec3 rel = base.xyz + local;
    if (falling) rel = mul(u_model[0], vec4(vertex, 1.0)).xyz;
    return rel;
}
