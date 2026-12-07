vec4 galaxyHash(float cell)
{
    vec4 p = fract((cell + vec4(0.0, 17.0, 59.0, 76.0)) * 0.1031);
    p *= p + 33.33;
    return fract(p * (p + p));
}

float galaxyNoise(vec3 position)
{
    vec3 f = fract(position);
    f = f * f * (3.0 - 2.0 * f);
    float cell = dot(floor(position), vec3(1.0, 17.0, 59.0));
    vec4 corners = mix(galaxyHash(cell), galaxyHash(cell + 1.0), f.x);
    vec2 alongY = mix(corners.xz, corners.yw, f.y);
    return mix(alongY.x, alongY.y, f.z);
}

void galaxyFrame(vec4 seed, out vec3 core, out vec3 alongBand,
                 out vec3 acrossBand)
{
    float azimuth = seed.x * 6.2831853;
    float altitude = mix(0.46, 0.92, seed.y);
    float tilt = mix(0.62, 1.23, seed.z);
    vec3 horizontal = vec3(cos(azimuth), 0.0, sin(azimuth));
    core = vec3(horizontal.x * cos(altitude), sin(altitude),
                     horizontal.z * cos(altitude));
    vec3 east = vec3(-horizontal.z, 0.0, horizontal.x);
    alongBand = east * cos(tilt) + cross(east, core) * sin(tilt);
    acrossBand = cross(core, alongBand);
}

vec3 galaxyLight(vec3 ray, vec4 seed)
{
    vec3 core, alongBand, acrossBand;
    galaxyFrame(seed, core, alongBand, acrossBand);
    vec3 direction = vec3(dot(ray, core), dot(ray, alongBand),
                          dot(ray, acrossBand));
    float bulge = pow(max(direction.x, 0.0), 5.0);
    float width = 0.065 + bulge * 0.094;
    if (abs(direction.z) > width * 4.0 + 0.07)
        return vec3_splat(0.0);

    vec3 p = direction * vec3(8.0, 8.0, 14.0)
           + seed.yzw * 29.0;
    float broad = galaxyNoise(p);
    float structure = galaxyNoise(p * 2.15 + vec3(5.5, 2.8, 7.3));
    float detail = galaxyNoise(p * 5.1 + vec3(2.6, 4.9, 8.1));
    float grain = galaxyNoise(p * 12.0 + vec3(0.8, 5.2, 3.8));
    float latitude = direction.z + (broad - 0.5) * 0.073;
    float band = exp(-abs(latitude) / width);
    float knots = smoothstep(0.27, 0.70,
        0.46 * broad + 0.33 * structure + 0.15 * detail + 0.06 * grain);
    // Dust cuts a broken lane through the illuminated galactic plane.
    float laneOffset = (structure - 0.5) * 0.078;
    float dust = exp(-abs(latitude - laneOffset) / (width * 0.31))
               * smoothstep(0.24, 0.69, detail * 0.75 + grain * 0.25);
    float light = band * (0.033 + knots * (0.22 + bulge * 0.74))
                * (1.0 - dust * 0.92);
    light *= 1.0 - smoothstep(width * 3.1 + 0.07, width * 4.0 + 0.07,
                              abs(direction.z));
    vec3 tint = mix(vec3(0.39, 0.60, 1.0), vec3(0.86, 0.55, 1.0),
                    smoothstep(0.27, 0.64, structure));
    tint = mix(tint, vec3(1.0, 0.81, 0.66), bulge * knots);
    return tint * light;
}

