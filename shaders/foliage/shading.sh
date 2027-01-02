
#include <bgfx_shader.sh>
// Foliage cards (FoliageMaterial albedo/normal, layer = material id - 1).
SAMPLER2DARRAY(u_texture_array, 0);
SAMPLER2DARRAY(u_normal_array, 1);
// LightShadows atlas and LodLightMap (LightRenderer, block stages).
SAMPLER2D(u_shadow_atlas, 3);
SAMPLER2D(u_lod_light_map, 4);
// Sky occlusion under structures and coarse diffuse (unused: foliage sky
// light comes from the CPU, foliage_light).
SAMPLER2D(u_sky_occlusion, 6);
SAMPLER2D(u_diffuse_map, 7);
#include "../world_surface.sh"
uniform vec4 u_foliage;  // x = time, y = wind, z = 1: tree crowns

// Rotates a colour's hue around the grey axis.
vec3 hueShift(vec3 color, float angle)
{
    const vec3 k = vec3(0.57735, 0.57735, 0.57735);
    float c = cos(angle);
    return color * c + cross(k, color) * sin(angle)
         + k * dot(k, color) * (1.0 - c);
}

#ifndef DENSE_GRASS
// Periodic across the UV seam, continuous along the limb in metres.
float barkNoise(vec2 uv, float cells, float rate)
{
    vec2 p = uv * vec2(cells, rate);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    vec2 x = mod(floor(p.x) + vec2(0.0, 1.0), cells);
    float y = floor(p.y);
    float a = surfaceCoverHash(vec3(x.x, y, cells));
    float b = surfaceCoverHash(vec3(x.y, y, cells));
    float c = surfaceCoverHash(vec3(x.x, y + 1.0, cells));
    float d = surfaceCoverHash(vec3(x.y, y + 1.0, cells));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// Match TreeRenderer::NearDistance. Fade before switching to strips.
const float barkRange = 40.0;
// Palm frond scars wrap around the stem. Space them along its length
// in metres so the bands stay short even on very slender trunks.
float palmGrain(vec2 uv)
{
    float mottling = barkNoise(uv, 9.0, 11.0);
    float fiber = barkNoise(uv, 52.0, 39.0) - 0.5;
    float fleck = barkNoise(uv, 125.0, 104.0) - 0.5;
    float phase = uv.y * 6.5 + 0.48 * barkNoise(uv, 3.0, 3.0)
                + 0.12 * mottling + 0.055 * fiber;
    float width = fwidth(phase);
    float band = fract(phase) - 0.5;
    float scar = 1.0 - smoothstep(0.025, 0.095 + width, abs(band));
    float lip = 1.0 - smoothstep(0.0, 0.085 + width, abs(band - 0.10));
    float rings = 0.24 * lip - (0.28 + 0.21 * mottling) * scar + 0.025;
    float footprint = fwidth(uv.x);
    return rings * (1.0 - smoothstep(0.08, 0.35, width))
         + (mottling - 0.5) * 0.33
         + fiber * 0.36 * (1.0 - smoothstep(0.008, 0.025, footprint))
         + fleck * 0.32 * (1.0 - smoothstep(0.003, 0.01, footprint));
}

float barkGrain(vec2 uv)
{
    float bend = barkNoise(uv, 8.0, 2.5);
    uv.x += 0.035 * bend;
    float plate = barkNoise(uv, 22.0, 3.0);
    uv.x += 0.008 * plate;
    float ridge = barkNoise(uv, 56.0, 6.0);

    // Broken fissures with a lighter lip. Filter fine lines on thin
    // limbs and grazing silhouettes before they become subpixel.
    float footprint = fwidth(uv.x);
    float grain = mix(0.5, barkNoise(uv, 156.0, 18.0),
                      1.0 - smoothstep(0.003, 0.009, footprint));
    float fibers = mix(0.5, barkNoise(uv, 384.0, 62.0),
                       1.0 - smoothstep(0.001, 0.004, footprint));
    float groove = ridge + 0.28 * (grain - 0.5) + 0.12 * (fibers - 0.5);
    float edge = clamp(fwidth(groove), 0.012, 0.16);
    float crack = 1.0 - smoothstep(0.32 - edge, 0.32 + edge, groove);
    float lip = 1.0 - smoothstep(0.0, 0.065 + edge, abs(groove - 0.37));
    float broad = (plate - 0.5) * 0.44 * (1.0 - smoothstep(0.02, 0.06, footprint))
                + (bend - 0.5) * 0.2;
    float fine = (fibers - 0.5) * 0.32
               + (smoothstep(0.41, 0.59, grain) - 0.5) * 0.22
               + 0.23 * lip - 0.42 * crack + 0.06;
    return broad + fine * (1.0 - smoothstep(0.006, 0.02, footprint));
}
#endif

void main()
{
    // Distance fade: dithered, so plants thin out instead of popping.
    float distanceToEye = length(v_position);
    float fadeEnd = v_ground.w;
    float fade = 1.0 - smoothstep(fadeEnd * 0.8, fadeEnd, distanceToEye);
    float dither = surfaceCoverHash(vec3(floor(gl_FragCoord.xy), 7.0));
    if (dither > fade) discard;
    // Fade-in (billboards): the complement of a mesh fading out over the
    // same distances, so the two cross-fade without gaps or overlap.
    float fadeIn = v_fade.x;
    if (fadeIn > 0.0 &&
        dither <= 1.0 - smoothstep(fadeIn * 0.8, fadeIn, distanceToEye))
        discard;

    float layer = v_uv.z;
    vec4 texel = vec4(0.85, 0.85, 0.85, 1.0);
    if (layer > -0.5)
        texel = texture2DArray(u_texture_array, vec3(v_uv.xy, floor(layer + 0.5)));
    if (texel.a < 0.5) discard;

    float height = v_uv.w;
    float seed = v_light.w;
    vec3 ground = v_ground.rgb;
    // Palette colour (gradient baked per vertex) times the card's detail.
    vec3 color = v_color0.rgb * texel.rgb * 1.1;
    vec3 dry = v_color1.rgb * texel.rgb * 1.1;
    // Per-plant variation from the seed.
    color = hueShift(color, (seed * 2.0 - 1.0) * v_params.y * 6.2831853);
    color *= 1.0 + (fract(seed * 7.13) * 2.0 - 1.0) * v_params.z;
    color = mix(color, dry, v_light.z);
#ifdef DENSE_GRASS
    // Keep the light/dark pattern of individual blades and a little tip
    // pigment, but take the field colour from the local cover gradient.
    ground = surfaceCoverTint(v_position.xz + u_world_eye.xz, ground);
    float value = dot(color, vec3(0.3, 0.59, 0.11));
    vec3 blade = mix(ground * (value * 1.87), color, 0.22 * height);
    // As the ribbons thin out, approach the painted overlay's average
    // reflectance and upward lighting before the last silhouettes fade.
    // Use projected size so the transition also looks gradual at eye level.
    float canopy = 1.0 - smoothstep(0.02, 0.16, 1.0 / max(distanceToEye, 1.0));
    color = mix(blade, ground * 0.76, canopy * 0.94);
    vec3 normal = normalize(mix(v_normal, vec3(0.0, 1.0, 0.0), canopy));
#else
    if (layer < -1.5 && distanceToEye < barkRange) {
        vec2 uv = v_uv.xy + vec2(seed, seed * 13.0);
        float detail = layer < -2.5 ? palmGrain(uv) : barkGrain(uv);
        color *= 1.0 + detail * (1.0 - smoothstep(0.7 * barkRange, barkRange, distanceToEye));
    }
    // Lean toward the ground's hue (plants and grass share a hue family),
    // and darken toward the ground colour at the root.
    float luma = dot(color, vec3(0.3, 0.59, 0.11));
    vec3 groundHue = ground / max(dot(ground, vec3(0.3, 0.59, 0.11)), 0.05)
                   * luma;
    color = mix(color, groundHue, 0.12);
    // (Plants only: in tree crowns height is the wind weight.)
    if (u_foliage.z < 0.5)
        color = mix(ground * 0.7, color, smoothstep(0.0, 0.3, height));

    vec3 normal = normalize(v_normal);
#endif
    vec3 toEye = normalize(-v_position);
    // Cards light from the side facing the viewer.
    if (v_params.w < 0.5 && dot(normal, toEye) < 0.0) normal = -normal;
    vec2 light = v_light.xy;
    if (u_foliage.z > 0.5) {
        // Tree crowns: block light near the ground (y) and in the crown
        // (v_tint.z), blended up the tree, so a lamp at its foot lights the
        // trunk and lower branches, not the whole tree alike.
        light.y = mix(light.y, v_tint.z,
                      smoothstep(1.5, 6.0, v_position.y - v_fade.y));
    }
    // Near-field block light takes the voxel field's colour, like blocks.
    vec3 tint = surfaceLightTint(v_tint.xy);
    vec3 far = surfaceFarLight(v_position, normal, normal, 1.0);
    // Per-instance local sun (foliage.vert packs it into two unused slots).
    vec3 sun = normalize(vec3(v_fade.z, v_tint.w, v_fade.w));
    vec3 lit = surfaceLight(v_position, normal, normal, color, light, tint, normal, 0.0,
                            far, 0.0, sun, v_sky_exposure);
    // Translucency: sunlight through leaves seen against the sun.
    float back = max(dot(-toEye, sun), 0.0);
#ifdef DENSE_GRASS
    back *= 1.0 - canopy;
#endif
    lit += color * v_params.x * light.x * surfaceDaylight(sun)
         * surfaceDirectSun(sun) * (0.15 + 0.85 * back * back) * 0.3;
#ifndef DENSE_GRASS
    // Keep pigment detail and brighten the growing tips before fog.
    lit += v_emission * texel.rgb * (0.22 + 0.78 * smoothstep(0.1, 0.9, height));
#endif
    lit = surfaceRain(lit, v_position, normal, normal, v_sky_exposure.x,
                      sun, false);
    gl_FragColor = vec4(surfaceFog(v_position, lit, sun), 1.0);
}
