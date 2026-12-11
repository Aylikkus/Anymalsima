$input v_ray

#include <bgfx_shader.sh>
#include "../sky_colors.sh"
#include "../sky_stars.sh"
#include "../sky_galaxy.sh"
#include "../water_fog.sh"
#include "../weather_map.sh"
#include "../sphere_sun.sh"

uniform vec4 u_sky_camera;
uniform vec4 u_sky_seed;
uniform vec4 u_sky_weather; // cloud cover, visual precipitation, snow, hours
uniform vec4 u_sky_cloud_offset; // mapped: drift-adjusted region XZ and local XZ
// Sphere cloud presentation: xy = eye signed chart XZ, z = atlas tiles,
// w = 1 on a sphere. See mappedCloudNoiseSphere.
uniform vec4 u_sky_cloud_sphere;
SAMPLER2D(u_sky_sun_map, 0);
SAMPLER2D(u_sky_moon_map, 1);

vec3 skySprite(vec3 sky, vec3 ray, vec3 direction, bool moon)
{
    const float halfExtent = 0.09;
    float facing = dot(ray, direction);
    if (facing < 0.99) return sky;

    vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), direction));
    vec3 up = cross(direction, right);
    vec2 plane = vec2(dot(ray, right), dot(ray, up)) / (facing * halfExtent);
    if (max(abs(plane.x), abs(plane.y)) > 1.0) return sky;
    vec2 uv = plane * vec2(0.5, -0.5) + 0.5;
    vec4 art;
    if (moon) art = texture2D(u_sky_moon_map, uv);
    else art = texture2D(u_sky_sun_map, uv);
    float aboveHorizon = smoothstep(-0.007, 0.012, ray.y);
    return mix(sky, art.rgb, art.a * aboveHorizon);
}

float cloudCorner(vec3 cell, vec2 period)
{
    vec2 wrapped = weatherCell(cell.xz, period);
    return weatherHash(vec3(wrapped.x, cell.y, wrapped.y));
}

float cloudNoise3(vec3 position, vec3 origin, vec2 period)
{
    vec3 f = fract(position);
    f = f * f * (3.0 - 2.0 * f);
    vec3 cell = floor(position) + origin;
    float c000 = cloudCorner(cell, period);
    float c100 = cloudCorner(cell + vec3(1.0, 0.0, 0.0), period);
    float c010 = cloudCorner(cell + vec3(0.0, 1.0, 0.0), period);
    float c110 = cloudCorner(cell + vec3(1.0, 1.0, 0.0), period);
    float c001 = cloudCorner(cell + vec3(0.0, 0.0, 1.0), period);
    float c101 = cloudCorner(cell + vec3(1.0, 0.0, 1.0), period);
    float c011 = cloudCorner(cell + vec3(0.0, 1.0, 1.0), period);
    float c111 = cloudCorner(cell + vec3(1.0, 1.0, 1.0), period);
    float bottom = mix(mix(c000, c100, f.x), mix(c010, c110, f.x), f.y);
    float top = mix(mix(c001, c101, f.x), mix(c011, c111, f.x), f.y);
    return mix(bottom, top, f.z);
}

float cloudFbm3(vec3 position)
{
    float value = 0.0;
    float amplitude = 0.55;
    for (int i = 0; i < 3; ++i) {
        value += cloudNoise3(position, vec3_splat(0.0), vec2_splat(0.0)) * amplitude;
        position = position * 2.03 + vec3(3.7, 1.9, 5.1);
        amplitude *= 0.5;
    }
    return value;
}

vec3 shadeCloud(vec3 sky, vec3 ray, float day,
                float humidity, float precip, float opacity, float shape)
{
    float cover = clamp(max(humidity, precip * 0.94), 0.0, 1.0);
    if (cover <= 0.02) return sky;
    // Near the horizon small underside details project into narrow rings.
    // Keep the broad outline and let atmospheric scattering soften detail.
    float detail = smoothstep(0.035, 0.32, abs(ray.y));
    shape = mix(0.47, shape, 0.30 + 0.70 * detail);
    float deck = smoothstep(0.18, 0.83, precip);
    float threshold = mix(0.72, 0.34, cover) - 0.10 * precip;
    float mask = smoothstep(threshold - 0.04, threshold + 0.11, shape);
    // Wet cores have a continuous underside, with noisy contours around
    // their dryer outskirts.
    mask = max(mask, deck * (0.56 + 0.42 * shape)) * opacity;
    mask *= smoothstep(0.13, 0.79, cover);
    if (mask <= 0.001) return sky;

    // Three flat tones: shaded body, lit body and a sun-facing crown/rim.
    float body = smoothstep(threshold + 0.03, threshold + 0.22, shape)
                 * (1.0 - 0.36 * deck);
    float crown = smoothstep(threshold + 0.15, threshold + 0.42, shape)
                  * (1.0 - 0.68 * deck);
    vec3 sunDir = skySunDirection();
    float facing = clamp(dot(ray, sunDir) * 0.5 + 0.5, 0.0, 1.0);

    float storm = clamp(precip * 1.6 + humidity * 0.24, 0.0, 1.0);
    vec3 shade = mix(vec3(0.055, 0.085, 0.20),
                     vec3(0.47, 0.59, 0.78), day);
    vec3 middle = mix(vec3(0.09, 0.14, 0.30),
                      vec3(0.80, 0.86, 0.95), day);
    vec3 lit = mix(vec3(0.17, 0.25, 0.45),
                   vec3(1.0, 0.97, 0.89), day);
    shade = mix(shade, mix(vec3(0.06, 0.08, 0.13),
                           vec3(0.32, 0.37, 0.45), day), storm * 0.85);
    middle = mix(middle, mix(vec3(0.09, 0.12, 0.19),
                             vec3(0.47, 0.52, 0.59), day), storm * 0.80);
    lit = mix(lit, mix(vec3(0.15, 0.19, 0.28),
                       vec3(0.68, 0.72, 0.77), day), storm * 0.70);

    vec3 colour = mix(shade, middle, body);
    colour = mix(colour, lit, crown * (0.50 + 0.50 * facing));
    colour *= 1.0 + 0.06 * max(dot(ray, sunDir), 0.0) * day;
    return mix(sky, colour, mask);
}

// Each octave has an integer number of cells per region. Split its
// lattice origin from the fractional coordinate to retain small motion.
float mappedCloudNoise(vec2 relative, float height, float cells, vec3 offset)
{
    if (u_sky_cloud_sphere.w > 0.5) {
        // A sphere atlas has no continuous two-dimensional lattice: the same
        // physical cloud column is reached through an Identity or Rotate180
        // image, and a rebase across a seam switches copies. Evaluate the
        // noise on the shared unit sphere direction so all images agree.
        // 128*sqrt(4*pi) keeps one lattice cell at the old 128-tile scale.
        float size = u_sky_cloud_sphere.z;
        vec2 absolute = u_sky_cloud_sphere.xy + relative;
        vec2 block = floor(absolute / size);
        vec2 local = absolute - block * size;
        vec2 canonical =
            mod(block.x + block.y, 2.0) < 0.5 ? local
                                             : vec2_splat(size) - local;
        vec3 direction = sphereDirectionFromAtlas(canonical, size);
        float scale = cells * size * (1.0 / 453.74812);
        vec3 position = direction * scale + vec3(0.0, height, 0.0) + offset;
        return cloudNoise3(position, vec3_splat(0.0), vec2_splat(0.0));
    }
    vec2 local = (u_sky_cloud_offset.zw + relative) * (cells / 128.0);
    vec2 anchor = u_sky_cloud_offset.xy * cells;
    return cloudNoise3(vec3(local.x, height, local.y) + offset,
                       vec3(anchor.x, 0.0, anchor.y),
                       u_weather_anchor.zw * cells);
}

vec3 skyClouds(vec3 sky, vec3 ray, float day)
{
    if (u_weather_grid.z <= 0.0) {
        if (ray.y <= 0.0) return sky;
        vec2 drift = u_sky_cloud_offset.xy;
        vec3 p = ray * 9.0 + vec3(drift.x, 0.0, drift.y);
        p += (u_sky_seed.xyz - vec3_splat(0.5)) * 13.0;
        float shape = cloudFbm3(p * 0.30) * 0.73
                    + cloudNoise3(p * 0.92 + vec3(7.3, 2.7, 4.6),
                                  vec3_splat(0.0), vec2_splat(0.0)) * 0.23;
        return shadeCloud(sky, ray, day, u_sky_weather.x, u_sky_weather.y,
                          smoothstep(0.0, 0.08, ray.y), shape);
    }

    if (abs(ray.y) < 0.001) return sky;
    float horizon = smoothstep(0.012, 0.12, abs(ray.y));
    // Sample the world cloud deck at a few elevations. A texel's cloud base
    // limits the layers it can fill, keeping the clouds over their rain.
    for (int layer = 0; layer < 6; ++layer) {
        float order = ray.y > 0.0 ? 5.0 - float(layer) : float(layer);
        float y = WEATHER_MIN_CLOUD_BASE + 33.0 + order * 102.0;
        float t = (y - u_weather_grid.w) / ray.y;
        if (t <= 0.0) continue;
        vec2 pXZ = ray.xz * t;
        vec4 weather = weatherAt(pXZ, false);
        float precipitation = clamp(weather.y + weather.z, 0.0, 1.0);
        if (weather.x + precipitation <= 0.04) continue;
        float base = weatherCloudBase(weather.a) + u_weather_grid.w;
        float vertical = 1.0 - smoothstep(28.0, 105.0, abs(y - base - 49.0));
        if (vertical <= 0.0) continue;

        vec3 seed = (u_sky_seed.xyz - vec3_splat(0.5)) * 13.0;
        float h = y * 0.016;
        float shape = 0.73 * (
            0.55 * mappedCloudNoise(pXZ, h * 0.30, 1.0, seed * 0.30)
          + 0.275 * mappedCloudNoise(pXZ, h * 0.61, 3.0, seed * 0.61 + vec3(3.7, 1.9, 5.1))
          + 0.1375 * mappedCloudNoise(pXZ, h * 1.24, 5.0, seed * 1.24 + vec3(11.2, 5.8, 15.5)))
          + 0.23 * mappedCloudNoise(pXZ, h * 0.92, 4.0, seed * 0.92 + vec3(7.3, 2.7, 4.6));
        sky = shadeCloud(sky, ray, day, weather.x, precipitation,
                         horizon * vertical * 0.88, shape);
    }
    return sky;
}

void main()
{
    if (u_sky_camera.w > 0.5) {
        gl_FragColor = vec4(WATER_FOG_COLOR, 1.0);
        return;
    }
    vec3 ray = normalize(v_ray);
    float angularPixel = max(length(dFdx(ray)), length(dFdy(ray)));
    vec3 sun = skySunDirection();
    float day = skyDayBlend(sun.y);
    vec3 zenith = mix(vec3(0.010, 0.018, 0.057),
                      vec3(0.19, 0.43, 0.77), day);
    vec3 sky = mix(skyHorizon(sun.y), zenith, smoothstep(0.0, 0.85, ray.y));
    float night = 1.0 - smoothstep(-0.30, -0.05, sun.y);
    if (night > 0.0 && ray.y > 0.0) {
        vec3 galaxy = galaxyLight(ray, u_sky_seed);
        vec3 stars = skyStars(ray, angularPixel, u_sky_seed.zw);
        sky += (galaxy + stars * (1.0 + galaxy.b * 0.5)) * night
             * smoothstep(0.0, 0.18, ray.y);
    }
    if (sun.y > -0.13) sky = skySprite(sky, ray, sun, false);
    if (sun.y < 0.13) sky = skySprite(sky, ray, -sun, true);
    sky = skyClouds(sky, ray, day);
    gl_FragColor = vec4(clamp(sky, 0.0, 1.0), 1.0);
}
