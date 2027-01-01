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
uniform vec4 u_sky_weather; // fallback cover/density, date fraction, -near or cloud pass
uniform vec4 u_cloud_grid; // eye UV and inverse world extents
uniform vec4 u_sky_cloud_offset; // mapped: drift-adjusted region XZ and local XZ
// Sphere cloud presentation: xy = eye signed chart XZ, z = atlas tiles,
// w = 1 on a sphere. See cloudPoint.
uniform vec4 u_sky_cloud_sphere;
SAMPLER2D(u_sky_sun_map, 0);
SAMPLER2D(u_sky_moon_map, 1);
SAMPLER3D(u_cloud_noise, 3);

vec3 skySprite(vec3 sky, vec3 ray, vec3 direction, bool moon)
{
    const float halfExtent = 0.09;
    float facing = dot(ray, direction);
    if (facing < 0.99) return sky;

    vec3 axis = abs(direction.y) > 0.9999 ? vec3(0.0, 0.0, 1.0)
                                           : vec3(0.0, 1.0, 0.0);
    vec3 right = normalize(cross(axis, direction));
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

// Fit whole repeats to each wrapped axis. Reduce the region anchor before
// adding sub-region motion so the small lobes still drift in large worlds.
vec2 cloudScale()
{
    vec2 regions = u_weather_anchor.zw;
    return max(vec2_splat(1.0), floor(regions / 64.0 + 0.5))
         / mix(vec2_splat(64.0), regions, step(vec2_splat(1.0), regions));
}

vec3 cloudPoint(vec3 p, vec2 scale)
{
    if (u_sky_cloud_sphere.w > 0.5) {
        float size = u_sky_cloud_sphere.z;
        vec2 atlas = sphereCanonicalAtlas(u_sky_cloud_sphere.xy + p.xz, size).xy;
        vec3 direction = sphereDirectionFromAtlas(atlas, size);
        return direction * ((size * 0.282095 + p.y) / 8192.0);
    }
    vec2 xz = fract(u_sky_cloud_offset.xy * scale)
            + (u_sky_cloud_offset.zw + p.xz) * (scale / 128.0);
    return vec3(xz.x, p.y / 8192.0, xz.y);
}

// p.y is relative to the cloud centre. A tighter lower falloff gives
// relatively level bases and leaves room for tall, broken crowns.
float cloudField(vec3 p, vec2 scale, vec2 weather, float detail)
{
    vec3 q = cloudPoint(p, scale) + u_sky_seed.xyz;
    // Filter out lobes narrower than the march spacing at grazing angles.
    float lobes = 0.54 * texture3D(u_cloud_noise, q).r
                + 0.26 * texture3D(u_cloud_noise, q.zxy * 3.0 + 0.37).r
                + 0.20 * mix(0.55,
                    0.7 * texture3D(u_cloud_noise, q.yzx * 7.0 + 0.12).r
                  + 0.3 * texture3D(u_cloud_noise, q * 15.0 + 0.71).r, detail);
    float h = (p.y + 32.0) / (p.y < -32.0 ? 156.0 : 300.0);
    float body = lobes - (0.94 - 0.46 * weather.x);
    // Keep a connected storm base over precipitation.
    body = mix(body, 0.08 + 0.78 * lobes, smoothstep(0.05, 0.75, weather.y));
    return body - 0.64 * h * h;
}

vec2 cloudWeather(vec2 p)
{
    if (u_sky_weather.z >= 0.0) {
        vec4 dates = texture2D(u_weather_map, u_cloud_grid.xy + p * u_cloud_grid.zw);
        return mix(dates.rg, dates.ba, u_sky_weather.z);
    }
    if (u_weather_grid.z <= 0.0) return u_sky_weather.xy;
    vec4 local = weatherAt(p, false);
    return vec2(local.x, local.y + local.z);
}

vec3 cloudLight(vec3 p, vec3 ray, vec2 scale, vec2 weather, float day,
                float detail, float here, float density, float distance)
{
    float wet = smoothstep(0.0, 0.72, weather.y);
    vec3 sun = skySunDirection();
    float twilight = smoothstep(-0.23, -0.04, sun.y)
                   * (1.0 - smoothstep(0.04, 0.42, sun.y));
    float sunlight = smoothstep(-0.24, -0.08, sun.y);
    vec3 light = sun * (2.0 * sunlight - 1.0);
    float facing = max(0.0, dot(ray, light));

    // Directional density differences pick out individual rounded lobes.
    // A longer probe darkens recesses behind other lobes.
    float nearLight = cloudField(p + light * 30.0, scale, weather, detail);
    float farLight = cloudField(p + light * 120.0, scale, weather, detail);
    float level = 0.40 + (here - nearLight) * 2.3
                - 0.26 * smoothstep(0.0, 0.28, farLight)
                + 0.0018 * p.y + 0.11 * facing
                + wet * (0.46 + 0.6 * here);
    // Preserve banding on sunlit tops instead of clipping them to white.
    float top = smoothstep(0.0, 170.0, p.y);
    level = mix(level, 0.30 + (here - nearLight) * 1.45
                + 0.0006 * p.y - 0.20 * smoothstep(0.0, 0.25, farLight), top);
    float rim = smoothstep(0.76, 0.98, level) + (1.0 - density) * facing;
    vec3 shade = mix(vec3(0.045, 0.063, 0.14), vec3(0.31, 0.46, 0.64), day);
    vec3 mid = mix(vec3(0.12, 0.17, 0.31), vec3(0.74, 0.83, 0.87), day);
    vec3 bright = mix(vec3(0.43, 0.54, 0.76), vec3(1.0, 0.98, 0.86), day);
    shade = mix(shade, vec3(0.32, 0.29, 0.47), twilight);
    mid = mix(mid, vec3(0.78, 0.53, 0.62), twilight);
    bright = mix(bright, vec3(1.0, 0.78, 0.52), twilight);
    vec3 colour = mix(shade, mid, 0.42 * smoothstep(0.08, 0.15, level)
                                + 0.58 * smoothstep(0.29, 0.36, level));
    colour = mix(colour, bright, smoothstep(0.49, 0.58, level));
    colour += bright * (0.18 * rim + 0.15 * pow(facing, 12.0));
    colour = mix(colour, colour * vec3(0.41, 0.46, 0.54), wet);
    colour += bright * (0.09 * clamp(level, -0.6, 1.0));
    float inside = 1.0 - smoothstep(0.0, 100.0, distance);
    vec3 mist = mix(shade, mid, 0.65 + 0.2 * ray.y) * (1.0 - 0.5 * wet);
    return mix(colour, mist, inside);
}

vec4 skyClouds(vec3 ray, float day, out float distance)
{
    float eye = u_weather_grid.w - WEATHER_CLOUD_CENTRE;
    float dy = ray.y < 0.0 ? min(ray.y, -0.0001) : max(ray.y, 0.0001);
    vec2 ends = (vec2(-216.0, 320.0) - eye) / dy;
    float start = max(0.0, min(ends.x, ends.y));
    float stop = min(9400.0, max(ends.x, ends.y));
    if (stop <= start) discard;

    vec2 scale = cloudScale();
    // Near the bank use distance from the eye, independent of where the
    // ray exits. Otherwise slight changes in pitch shift every sample and
    // produce horizontal stripes through the middle of a cloud.
    float span = stop - start;
    float groundStep = span / mix(16.0, 32.0, smoothstep(700.0, 2400.0, span));
    float flight = smoothstep(-600.0, -216.0, eye);
    float cursor = start * (1.0 - flight);
    vec3 colour = vec3_splat(0.0);
    float opacity = 0.0;
    float alpha = 0.0;
    distance = 0.0;
    // Shade each contributing puff at its own position. Lighting a single
    // averaged point between banks produces false contours in the empty gap.
    for (int i = 0; i < 72; ++i) {
        float stride = mix(groundStep, 10.0 + 0.06 * cursor, flight);
        float t = cursor + 0.5 * stride;
        cursor += stride;
        float fine = 1.0 - smoothstep(44.0, 132.0, stride);
        if (t >= stop) break;
        if (t < start) continue;
        vec3 p = ray * t + vec3(0.0, eye, 0.0);
        vec2 weather = cloudWeather(p.xz);
        if (weather.x < 0.10) continue;
        float field = cloudField(p, scale, weather, fine);
        float density = smoothstep(-0.012, 0.08 - 0.035 * fine, field);
        float weight = (1.0 - opacity) * density;
        if (weight < 0.0001) continue;
        float visible = weight * (1.0 - smoothstep(1200.0, 9400.0, t));
        colour += visible * cloudLight(p, ray, scale, weather, day,
                                      fine, field, density, t);
        distance += t * visible;
        alpha += visible;
        opacity += weight;
        if (opacity > 0.995) break;
    }
    if (alpha < 0.001) discard;
    distance /= alpha;
    return vec4(colour / alpha, alpha);
}

void main()
{
    gl_FragDepth = 1.0;
    float wet = immersed(u_sky_camera.w, v_ray.y);
    vec3 ray = normalize(v_ray);
    float angularPixel = max(length(dFdx(ray)), length(dFdy(ray)));
    vec3 sun = skySunDirection();
    float day = skyDayBlend(sun.y);
    if (u_sky_weather.w > 0.5 && wet >= 1.0) discard;
    float depthInWater = (u_sky_camera.w - 2.0) * -u_sky_weather.w;
    vec3 transmit = waterTransmission(depthInWater, ray.y, 48.0);
    if (wet >= 1.0 && transmit.b <= 0.0) {
        gl_FragColor = vec4(waterHaze(ray.y, day), 1.0);
        return;
    }
    if (u_sky_weather.w > 0.5) {
        float distance;
        gl_FragColor = skyClouds(ray, day, distance);
        // v_ray has unit forward component before normalization. Project the
        // visible surface in the same perspective and depth range as the world.
        float depth = distance / length(v_ray);
        vec4 clip = mul(u_proj, vec4(0.0, 0.0, depth, 1.0));
        gl_FragDepth = clamp(clip.z / max(clip.w, 0.0001), 0.0, 1.0);
        return;
    }
    vec3 zenith = mix(vec3(0.010, 0.018, 0.057),
                      vec3(0.19, 0.43, 0.77), day);
    vec3 sky = mix(skyHorizon(sun.y), zenith, smoothstep(0.0, 0.85, ray.y));
    float sunset = smoothstep(-0.22, -0.02, sun.y)
                 * (1.0 - smoothstep(0.02, 0.36, sun.y));
    sky += vec3(0.59, 0.30, 0.16) * sunset
         * pow(max(0.0, dot(ray, sun)), 4.0);
    float night = 1.0 - smoothstep(-0.30, -0.05, sun.y);
    if (night > 0.0 && ray.y > 0.0) {
        vec3 galaxy = galaxyLight(ray, u_sky_seed);
        vec3 stars = skyStars(ray, angularPixel, u_sky_seed.zw);
        sky += (galaxy + stars * (1.0 + galaxy.b * 0.5)) * night
             * smoothstep(0.0, 0.18, ray.y);
    }
    if (sun.y > -0.13) sky = skySprite(sky, ray, sun, false);
    // Smooth corona behind world depth and the volumetric cloud pass.
    float radius = length(ray - sun);
    if (radius < 0.65 && sun.y > -0.08) {
        float yaw = u_sky_camera.x;
        float pitch = u_sky_camera.y;
        vec3 forward = vec3(cos(pitch)*sin(yaw), sin(pitch), cos(pitch)*cos(yaw));
        float focus = smoothstep(0.76, 1.0, dot(forward, sun));
        float glow = 0.56 * exp(-radius * radius * 150.0)
                   + 0.23 * exp(-radius * 5.5);
        float clear = 1.0 - 0.68 * smoothstep(0.25, 1.0, u_sky_weather.x);
        sky += mix(vec3(1.0, 0.52, 0.23), vec3(1.0, 0.78, 0.50),
                   smoothstep(0.0, 0.45, sun.y)) * glow * clear
             * smoothstep(-0.08, 0.04, sun.y) * (0.64 + 0.55 * focus)
             * (1.0 - smoothstep(0.42, 0.65, radius));
        sky = mix(sky, vec3_splat(1.0), (1.0 - smoothstep(0.02, 0.048, radius))
                  * smoothstep(-0.007, 0.012, ray.y));
    }
    if (sun.y < 0.13) sky = skySprite(sky, ray, -sun, true);
    // Haze below a local shower also filters the sky beyond the rain bank.
    float shower = smoothstep(0.0, 0.75, u_sky_weather.y)
                   * (1.0 - smoothstep(WEATHER_CLOUD_BASE - 80.0,
                                        WEATHER_CLOUD_BASE, u_weather_grid.w));
    vec3 overcast = mix(vec3(0.035, 0.05, 0.085), vec3(0.55, 0.61, 0.69), day);
    sky = mix(sky, overcast * (1.0 - 0.36 * max(ray.y, 0.0)), 0.84 * shower);
    sky = clamp(sky, 0.0, 1.0);
    vec3 through = mix(waterHaze(ray.y, day), sky, transmit);
    gl_FragColor = vec4(mix(sky, through, wet), 1.0);
}
