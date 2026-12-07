$input v_atlas_uv, v_atlas_direction, v_atlas_position

#include <bgfx_shader.sh>
#include "../sky_stars.sh"
#include "../sky_galaxy.sh"

SAMPLER2D(u_tex, 0);
SAMPLER2D(u_atlas_relief, 1);
uniform vec4 u_atlas_pass;
uniform vec4 u_atlas_sky_seed;
uniform vec4 u_atlas_eye;
uniform vec4 u_atlas_sun;
uniform vec4 u_atlas_moon;
uniform vec4 u_atlas_shape;

vec3 atlasSky(vec3 ray)
{
    // Keep the in-game galaxy's colour, structure and seed. Frame the band
    // just above the atlas at rest and let the background drift on its own.
    vec3 core, alongBand, acrossBand;
    galaxyFrame(u_atlas_sky_seed, core, alongBand, acrossBand);
    vec3 forward = normalize(core + acrossBand * 0.27);
    vec3 up = cross(forward, alongBand);
    float s = sin(u_atlas_eye.w);
    float c = cos(u_atlas_eye.w);
    vec3 drift = vec3(c * ray.x + s * ray.z, ray.y, -s * ray.x + c * ray.z);
    vec3 skyRay = drift.x * alongBand + drift.y * up - drift.z * forward;
    vec3 galaxy = galaxyLight(skyRay, u_atlas_sky_seed);
    vec3 stars = skyStars(skyRay, u_atlas_pass.y, u_atlas_sky_seed.zw);
    return vec3(0.010, 0.018, 0.057) + galaxy + stars * (1.0 + galaxy.b * 0.5);
}

float torusClearance(vec3 samplePosition)
{
    vec2 section = vec2(length(samplePosition.xz) - u_atlas_shape.x, samplePosition.y);
    return length(section / u_atlas_shape.yz);
}

float passageLight(vec3 position, vec3 sun)
{
    // The opposite side of the tube softens the light inside the passage.
    float closest = 2.0;
    for (int i = 1; i <= 8; ++i) {
        float t = 0.11 + float(i) * 0.095;
        closest = min(closest, torusClearance(mix(position, sun, t)));
    }
    return smoothstep(0.88, 1.04, closest);
}

// Keep the smaller screen-space texture footprint along a grazing rim.
// Spread the samples along the long axis instead of blurring both axes
// with the same mip level.
vec3 atlasAlbedo(vec2 uv, vec2 dx, vec2 dy)
{
    float x = length(dx * u_atlas_pass.zw);
    float y = length(dy * u_atlas_pass.zw);
    float ratio = max(x, y) / max(1.0, min(x, y));
    if (ratio < 1.4) return texture2DGrad(u_tex, uv, dx, dy).rgb;
    vec2 along = x > y ? dx : dy;
    float shrink = 1.0 / min(ratio, 3.0);
    if (x > y) dx *= shrink;
    else dy *= shrink;
    vec3 a = texture2DGrad(u_tex, uv - along * 0.32, dx, dy).rgb;
    vec3 b = texture2DGrad(u_tex, uv, dx, dy).rgb;
    vec3 c = texture2DGrad(u_tex, uv + along * 0.32, dx, dy).rgb;
    return (a + c) * 0.29 + b * 0.42;
}

vec3 atlasSurface(vec3 p, vec2 uv, vec3 geometric, vec3 view)
{
    vec2 dx = dFdx(uv);
    vec2 dy = dFdy(uv);
    vec3 normal = geometric;
    if (u_atlas_shape.w > 0.5) {
        vec3 tangent = normalize(vec3(p.z, 0.0, -p.x));
        vec3 bitangent = cross(tangent, geometric);
        vec4 relief = texture2D(u_atlas_relief, uv);
        vec2 eyeAlong = vec2(dot(view, tangent), dot(view, bitangent));
        vec2 offset = eyeAlong * relief.b * relief.a *
                      (0.0025 / max(0.48, dot(view, geometric)));
        vec4 bump = texture2D(u_atlas_relief, uv + offset);
        uv += offset * bump.a;
        vec2 xy = (bump.rg * 255.0 - 128.0) / 127.0 * bump.a;
        normal = normalize(geometric * sqrt(max(0.06, 1.0 - dot(xy, xy)))
                           + tangent * xy.x + bitangent * xy.y);
    }
    vec3 albedo = atlasAlbedo(uv, dx, dy);
    vec3 toSun = u_atlas_sun.xyz - p;
    vec3 lightDir = normalize(toSun);
    float lambert = max(0.0, dot(normal, lightDir));
    float horizon = smoothstep(-0.08, 0.12, dot(geometric, lightDir));
    float direct = lambert * horizon / (1.0 + 0.27 * dot(toSun, toSun));
    if (direct > 0.0) direct *= passageLight(p, u_atlas_sun.xyz);
    float moon = max(0.0, dot(normal, normalize(u_atlas_moon.xyz - p)));
    vec3 ambient = vec3(0.38, 0.42, 0.51) + moon * vec3(0.05, 0.07, 0.10);
    return albedo * (ambient + direct * vec3(0.96, 0.88, 0.73));
}

void main()
{
    vec3 direction = normalize(v_atlas_direction);
    float passIndex = u_atlas_pass.x;
    vec3 color;
    if (passIndex > 0.5 && passIndex < 1.5) {
        color = atlasSky(direction);
    } else {
        vec3 view = normalize(u_atlas_eye.xyz - v_atlas_position);
        if (passIndex < 0.5) {
            color = atlasSurface(v_atlas_position, v_atlas_uv, direction, view);
        } else if (passIndex < 2.5) {
            color = mix(vec3(1.0, 0.62, 0.13), vec3(1.0, 0.96, 0.66),
                        sqrt(max(0.0, dot(direction, view))));
        } else {
            float lit = max(0.0, dot(direction,
                            normalize(u_atlas_sun.xyz - v_atlas_position)));
            color = vec3(0.68, 0.75, 0.88) * (0.23 + 0.77 * lit);
        }
    }
    gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
