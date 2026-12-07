vec3 starHash(vec2 cell)
{
    vec3 p = fract(vec3(cell.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

vec3 starField(vec2 uv, float columns, float angularPixel, vec2 seed,
               float density)
{
    vec2 grid = uv * vec2(columns, columns * 0.5);
    vec2 cell = floor(grid);
    cell.x = mod(cell.x, columns);
    vec3 star = starHash(cell + seed);
    if (star.z < 1.0 - density) return vec3_splat(0.0);

    float variation = (star.z - (1.0 - density)) / density;
    float radius = mix(0.035, 0.18, pow(variation, 5.0));
    float pixel = clamp(angularPixel * (columns / 6.2831853), 0.01, 0.13);
    vec2 offset = fract(grid) - mix(vec2_splat(0.32), vec2_splat(0.68),
                                    star.xy);
    float distance = length(offset);
    float core = 1.0 - smoothstep(max(radius - pixel, 0.0),
                                 radius + pixel, distance);
    float brightness = mix(0.16, 0.94, variation * variation);
    // Blue, lavender, rose and gold stars. A soft outer tint separates the
    // brightest cores from the surrounding star field.
    vec3 cool = mix(vec3(0.49, 0.73, 1.0), vec3(0.82, 0.65, 1.0),
                    smoothstep(0.0, 0.54, star.y));
    vec3 tint = mix(cool, vec3(1.0, 0.79, 0.52),
                    smoothstep(0.54, 1.0, star.y));
    float glow = smoothstep(0.84, 1.0, variation)
               * (1.0 - smoothstep(radius, 0.31, distance)) * 0.34;
    return mix(tint, vec3_splat(1.0), 0.5 * variation) * core * brightness
           + tint * glow;
}

vec3 skyStars(vec3 ray, float angularPixel, vec2 starSeed)
{
    const float pi = 3.14159265;
    // Put the panorama poles on the horizon where the stars fade out.
    vec2 uv = vec2(0.5 + atan2(ray.x, ray.y) / (2.0 * pi),
                   0.5 - asin(clamp(ray.z, -1.0, 1.0)) / pi);
    vec2 seed = starSeed * 317.0;
    return starField(uv, 384.0, angularPixel, seed, 0.14)
         + starField(uv, 768.0, angularPixel, seed.yx + 71.0, 0.22) * 0.55;
}

