// Shared by voxel terrain and distant terrain. World-space texture mapping
// and the same light/fog response keep the two representations consistent.
//
// Including programs declare u_texture_array and u_normal_array (the normal
// array uses the same layer index as the albedo array), u_shadow_atlas
// (shadow_sampling.sh), u_lod_light_map and u_sky_occlusion.
uniform vec4 u_world_eye; // XZ repeat phase, world eye height, fog distance
// x = flow time in seconds, y = eye submerged, z = debug LOD edges, w = sphere.
uniform vec4 u_world_water;
// Oriented sphere image frame (ImageFrameUniforms, step 6). For a Rotate180
// image the mesh is drawn mirrored in XZ, but material fields must stay in
// the canonical atlas and a normal-mapped result must return to the
// unwrapped shading frame. xy = K with canonical = K - unwrapped (XZ),
// w = 1 when the image is rotated.
uniform vec4 u_image_frame;

vec3 surfaceMaterialPosition(vec3 phase)
{
    // K is a whole number of 128-tile periods. Adding it back loses
    // sub-texel precision at large atlas coordinates.
    return u_image_frame.w > 0.5 ? vec3(-phase.x, phase.y, -phase.z) : phase;
}

// A 180-degree turn about Y is its own inverse, so this maps both ways.
vec3 surfaceTurnNormal(vec3 normal)
{
    return u_image_frame.w > 0.5 ? vec3(-normal.x, normal.y, -normal.z)
                                 : normal;
}

#include "shadow_sampling.sh"
#include "sun_shadow.sh"
#include "water_fog.sh"

// Periodic value noise keeps the same moving highlights across the X wrap.
float waterHash(vec2 cell)
{
    // Opposite lattice points are identified by a Sphere fold. Hash
    // the pair once so noise(p) == noise(-p) even at a moving crease.
    cell = mod(cell, 16.0);
    if (cell.x > 8.0 || ((cell.x == 0.0 || cell.x == 8.0) && cell.y > 8.0))
        cell = mod(-cell, 16.0);
    vec3 p = fract(vec3(cell.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

float waterNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(waterHash(i), waterHash(i + vec2(1.0, 0.0)), f.x),
               mix(waterHash(i + vec2(0.0, 1.0)), waterHash(i + 1.0), f.x), f.y);
}

// Keep transitions narrow on screen without turning a moving band edge into
// a staircase. The cap keeps distant triangles from losing their contrast.
float surfaceBand(float value, float edge)
{
    float width = clamp(fwidth(value), 0.015, 0.085);
    return smoothstep(edge - width, edge + width, value);
}

// Scroll two fixed world fields continuously. Interpolate their weights
// at bends, never their time offsets: even after hours of play the flow
// cannot stretch, reverse or reset at a tile boundary.
float liquidNoise(vec2 p, vec2 flow, vec2 scale, float travel)
{
    vec2 strength = abs(flow);
    float major = max(strength.x, strength.y);
    float minor = min(strength.x, strength.y);
    vec2 diagonal = sign(flow);
    vec2 axis = strength.x > strength.y ? vec2(diagonal.x, 0.0)
                                         : vec2(0.0, diagonal.y);
    vec2 offset = mod(vec2(travel, travel * 0.70710678), 128.0);
    float along = waterNoise((p - axis * offset.x) * scale);
    float across = waterNoise((p - diagonal * offset.y) * scale);
    float moving = mix(along, across, minor / max(0.0001, major));
    return mix(waterNoise(p * scale), moving, smoothstep(0.0, 0.65, major));
}

vec2 fallingPhase(vec3 position, vec3 normal, float speed)
{
    float across = abs(normal.x) > abs(normal.z)
        ? -sign(normal.x) * position.z : sign(normal.z) * position.x;
    float down = -position.y - speed * u_world_water.x;
    return vec2(across * 2.0 + 0.4 * waterNoise(vec2(across, down * 0.5)),
                down * 0.25);
}

vec3 surfaceWaterColor(vec3 position, vec3 relative, vec3 normal,
                       vec2 flow, bool flowing, vec4 sheet)
{
    float t = u_world_water.x;
    float impact = 1.0 - sheet.r;
    bool falling = abs(normal.y) < 0.01 && flowing;
    float drop = max(0.0, sheet.g);
    float cascade = falling ? smoothstep(0.0, 1.4, drop) : 0.0;
    vec3 color = mix(vec3(0.16, 0.47, 0.47), vec3(0.08, 0.30, 0.42),
                     mix(sheet.a, 0.78, cascade));
    if (falling) {
        // Unroll the surface over the lip so the same moving contour
        // continues down the face. Shorter detail breaks up long falls.
        position.xz += normal.xz * drop;
        impact = (1.0 - smoothstep(0.0, 0.95, sheet.b))
               * smoothstep(0.35, 1.2, drop);
    }

    // Drift and bend turn with the chart, just like the velocity.
    vec2 axis = sin(position.zx * 0.3926990817);
    vec2 p = position.xz + axis * (0.36 * sin(0.42 * t));
    vec2 current = flowing ? flow : vec2_splat(0.0);
    float speed = min(length(current), 1.0);
    float footprint = max(length(dFdx(p)), length(dFdy(p)));
    float broad = waterNoise(p * 0.125);
    float grazing = 1.0 - abs(normalize(-relative).y);
    color += vec3(0.05, 0.09, 0.12) * grazing * grazing;
    color += vec3(0.018, 0.034, 0.043) * surfaceBand(broad, 0.53)
           * (1.0 - smoothstep(1.0, 6.0, footprint));

    vec2 bent = p + axis * (broad * 0.52);
    float wave = liquidNoise(bent, current, vec2(0.5, 0.5), t * 2.1);
    float detail = 1.0 - smoothstep(0.25, 1.1, footprint);
    float ridge = 1.0 - abs(wave - 0.63) * 2.0;
    float crest = surfaceBand(ridge, 0.89) * mix(surfaceBand(broad, 0.48), 1.0, speed);
    color += vec3(0.11, 0.18, 0.18) * crest * detail
           * mix(0.4, 1.0, speed) * (1.0 - cascade);
    if (falling) {
        vec2 uv = fallingPhase(position, normal, 3.4);
        float wash = waterNoise(uv * vec2(0.625, 3.5));
        float spray = waterNoise(uv * vec2(1.375, 7.0));
        float bubbles = surfaceBand(wash * 0.65 + spray * 0.35, 0.72);
        color += cascade * vec3(0.045, 0.085, 0.095)
               * (0.30 + surfaceBand(wash, 0.51));
        color = mix(color, vec3(0.59, 0.83, 0.84),
                    bubbles * cascade * detail * 0.65);
        wave = wash;
    }
    float foam = smoothstep(0.0, 1.0, impact)
               * (0.28 + 0.64 * surfaceBand(wave + impact * 0.15, 0.54));
    return mix(color, vec3(0.69, 0.88, 0.87), foam * detail);
}

// LiquidLayer: -2 still water, -3 river, -4 local flow, -5 molten,
// -6 moving molten. The liquid pass writes opaque depth for both materials.
vec3 surfaceLavaColor(vec3 position, vec3 normal, vec2 flow, bool moving)
{
    float t = u_world_water.x;
    bool side = abs(normal.y) < 0.01;
    float broad;
    float fine;
    if (side) {
        vec2 fall = fallingPhase(position, normal, moving ? 1.35 : 0.0);
        broad = waterNoise(fall * vec2(0.5, 2.75));
        fine = waterNoise(fall * vec2(1.0, 5.5));
    } else {
        // Slow convection carries crust across a still vent. A fed pool
        // follows the transfer direction instead. Both fields turn at folds.
        vec2 p = position.xz;
        vec2 convection = sin(p.yx * 0.19634954) * vec2(1.0, -1.0);
        vec2 current = moving ? flow : convection;
        float travel = t * (moving ? 0.78 : 0.19);
        broad = liquidNoise(p, current, vec2_splat(0.375), travel);
        fine = liquidNoise(p, current, vec2_splat(0.875), travel * 1.18);
    }
    vec3 crust = vec3(0.29, 0.038, 0.012);
    vec3 hot = vec3(1.00, 0.36, 0.045);
    vec3 core = vec3(1.00, 0.86, 0.35);
    vec3 color = mix(crust, hot, smoothstep(0.25, 0.72, broad));
    color = mix(color, core, surfaceBand(fine, 0.78) * 0.76);
    return color * (side ? 1.05 : 1.23);
}

// Retain diffuse shading on the crust while the hot interior emits its own
// light. Apply this before fog, including when sky exposure is zero.
vec3 moltenLight(vec3 molten, vec3 lit)
{
    return mix(lit, molten, mix(0.56, 0.94, smoothstep(0.3, 1.0, molten.r)));
}

// Artificial light response: ambient + diffuse * N.L, both scaled by the
// light level.
#define SURFACE_AMBIENT 0.6
#define SURFACE_DIFFUSE 0.4
#define SURFACE_MIN_LIGHT 0.08
// Texture rows are uploaded top-down, so +t points down the image. Normal
// maps authored OpenGL-style (+green = up) need -1 here, DirectX-style +1.
#define NORMAL_GREEN_SIGN -1.0

#include "sky_colors.sh"

// Per-draw local sun (SurfaceSunUniforms): spherical tangent frame or torus
// major-angle shifted direction. xyz = direction, w = 1 when bound. Unbound
// sky programs fall back to the camera-centred local/global sun direction.
// Programs that evaluate the direction per vertex (terrain_lod) pass it to
// surfaceLight explicitly.
uniform vec4 u_surface_sun;
vec3 surfaceSunDirection()
{
    return u_surface_sun.w > 0.5 ? u_surface_sun.xyz : skySunDirection();
}
float surfaceDirectSun(vec3 sun)
{
    float disc = u_sun_info.w > 0.0 ? u_sun_info.w : 0.04;
    return smoothstep(-disc, disc, sun.y);
}

// Continuous local daylight for the surrounding sky term. A time-zone planet
// cannot use one global day scalar: the pole can be in polar day while the
// opposite pole is in polar night.
float surfaceDaylight(vec3 sun)
{
    // Keep the old night floor, but follow the local sun instead of one
    // global meridian.
    return mix(0.16, 1.0, smoothstep(-0.18, 0.22, sun.y));
}

vec3 triplanarWeights(vec3 normal)
{
    vec3 weights = pow(abs(normal), vec3(8.0, 8.0, 8.0));
    return weights / max(dot(weights, vec3(1.0, 1.0, 1.0)), 0.0001);
}

vec3 decodeTangentNormal(vec4 texel)
{
    vec3 n = texel.xyz * 2.0 - 1.0;
    n.y *= NORMAL_GREEN_SIGN;
    // Box-filtered mips shorten the vectors; renormalize.
    return n * inversesqrt(max(dot(n, n), 0.000001));
}

// Normal-mapped world normal for the triplanar projection in
// surfaceTexture(). Each projection plane's TBN comes from its texture axes:
//   X plane: uv = pos.zy  -> T = +Z, B = +Y
//   Y plane: uv = pos.xz  -> T = +X, B = +Z
//   Z plane: uv = pos.xy  -> T = +X, B = +Y
// N is the geometric normal, so mirrored (negative) faces stay correct and
// smooth LOD normals blend like a UDN triplanar.
#ifndef SURFACE_NO_MATERIAL_ARRAYS
vec3 surfaceNormal(vec3 position, vec3 normal, float layer)
{
    vec3 weights = triplanarWeights(normal);
    vec3 nx = decodeTangentNormal(
        texture2DArray(u_normal_array, vec3(position.zy, layer)));
    vec3 ny = decodeTangentNormal(
        texture2DArray(u_normal_array, vec3(position.xz, layer)));
    vec3 nz = decodeTangentNormal(
        texture2DArray(u_normal_array, vec3(position.xy, layer)));
    vec3 wx = vec3(0.0, nx.y, nx.x) + normal * nx.z;
    vec3 wy = vec3(ny.x, 0.0, ny.y) + normal * ny.z;
    vec3 wz = vec3(nz.x, nz.y, 0.0) + normal * nz.z;
    return normalize(wx * weights.x + wy * weights.y + wz * weights.z);
}

#endif

// Far lights (LightRenderer): lights reaching beyond the voxel near field,
// evaluated per pixel. Four vec4 per light:
//   [0] xyz = eye-relative position, w = radius
//   [1] rgb = color * intensity, w = falloff exponent
//   [2] xyz = world forward, w = cos(outer angle), or -2 without a cone
//   [3] x = cos(inner angle), y = 1 when the voxel near field covers the
//       first SURFACE_NEAR_RANGE blocks (the term fades in over that band),
//       z = ready shadow slot in the atlas, w = open faces of the emitter
#define SURFACE_MAX_FAR_LIGHTS 32
#define SURFACE_NEAR_RANGE 15.0
uniform vec4 u_lights[128];
// x = far light count.
uniform vec4 u_light_info;
// Distant glow of small lights (LodLightMap): xy = eye-relative XZ of the map's
// minimum corner, z = 1 / world extent, w = 1 when the map is valid.
uniform vec4 u_lod_light_origin;

// Small lights on distant terrain: rgb light from the coarse map, faded by
// the height difference to the strongest light there (alpha).
vec3 surfaceLodLight(vec3 position)
{
    if (u_lod_light_origin.w < 0.5) return vec3_splat(0.0);
    vec2 uv = (position.xz - u_lod_light_origin.xy) * u_lod_light_origin.z;
    if (any(lessThan(uv, vec2_splat(0.0))) || any(greaterThan(uv, vec2_splat(1.0))))
        return vec3_splat(0.0);
    vec4 texel = texture2DLod(u_lod_light_map, uv, 0.0);
    float vertical = clamp(1.0 - abs(position.y + u_world_eye.y - texel.a)
                                     / SURFACE_NEAR_RANGE, 0.0, 1.0);
    return texel.rgb * vertical;
}

// Sky light under structures (SkyOcclusionMap, docs/handoff/structures.md)
// for surfaces without a voxel light volume: xy = eye-relative XZ of the map's
// minimum corner, z = 1 / world extent, w = 1 when the map is valid. Texels
// (point sampled) hold, for k = 0..3, the lowest occluder top within k
// texels, or SURFACE_OPEN_SKY: a point at height y is k texels from open
// sky for the smallest k whose threshold is at most y, like the voxel
// sunlight (15 - distance to open sky, per tile).
uniform vec4 u_sky_occlusion_origin;
// SkyOcclusionMap::TilesPerTexel, Open; fade below a threshold:
// SkyOcclusionMap::Fade; sky per distance: skyAtDistance(1..4).
#define SURFACE_OCCLUSION_CELL 4.0
#define SURFACE_OPEN_SKY -30000.0
#define SURFACE_SKY_K1 0.833333
#define SURFACE_SKY_K2 0.566667
#define SURFACE_SKY_K3 0.3
#define SURFACE_SKY_K4 0.033333

float surfaceOcclusionTexel(vec2 texel, float y)
{
    vec2 uv = (texel + 0.5) * (SURFACE_OCCLUSION_CELL * u_sky_occlusion_origin.z);
    vec4 t = texture2DLod(u_sky_occlusion, uv, 0.0);
    if (t.x <= SURFACE_OPEN_SKY + 1.0) return 1.0;
    // How far the point is above each threshold (they only fall with k).
    vec4 above = smoothstep(t - 2.0 * SURFACE_OCCLUSION_CELL,
                            t - SURFACE_OCCLUSION_CELL, vec4_splat(y + u_world_eye.y));
    above.y = max(above.y, above.x);
    above.z = max(above.z, above.y);
    above.w = max(above.w, above.z);
    return above.x + (above.y - above.x) * SURFACE_SKY_K1
         + (above.z - above.y) * SURFACE_SKY_K2
         + (above.w - above.z) * SURFACE_SKY_K3
         + (1.0 - above.w) * SURFACE_SKY_K4;
}

// Sky fraction (0-1) at a surface point, sampled half a cell in front of
// the face (the air that lights it, as the voxel light volumes are) and
// blended between the four nearest texels.
float surfaceStructureSky(vec3 position, vec3 normal)
{
    if (u_sky_occlusion_origin.w < 0.5) return 1.0;
    vec3 p = position + normal * (0.5 * SURFACE_OCCLUSION_CELL);
    vec2 uv = (p.xz - u_sky_occlusion_origin.xy) * u_sky_occlusion_origin.z;
    if (any(lessThan(uv, vec2_splat(0.0))) || any(greaterThan(uv, vec2_splat(1.0))))
        return 1.0;
    vec2 at = (p.xz - u_sky_occlusion_origin.xy) / SURFACE_OCCLUSION_CELL - 0.5;
    vec2 base = floor(at);
    vec2 f = at - base;
    float a = surfaceOcclusionTexel(base, p.y);
    float b = surfaceOcclusionTexel(base + vec2(1.0, 0.0), p.y);
    float c = surfaceOcclusionTexel(base + vec2(0.0, 1.0), p.y);
    float d = surfaceOcclusionTexel(base + vec2(1.0, 1.0), p.y);
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

#ifdef SURFACE_DIFFUSE_MAP
// Coarse diffuse sky visibility (SkyDiffuseMap), sharing the occlusion
// window origin/scale. Each texel stores ground and upper diffuse exposure
// plus the two heights, 8 tiles per texel. Missing data returns no fill.
#define SURFACE_DIFFUSE_CELL 8.0
vec4 surfaceDiffuseTexel(vec2 texel)
{
    vec2 uv = (texel + 0.5) * (SURFACE_DIFFUSE_CELL * u_sky_occlusion_origin.z);
    return texture2DLod(u_diffuse_map, uv, 0.0);
}

float surfaceDiffuseSky(vec3 position, vec3 normal)
{
    if (u_sky_occlusion_origin.w < 0.5) return 0.0;
    vec3 p = position + normal;
    vec2 uv = (p.xz - u_sky_occlusion_origin.xy) * u_sky_occlusion_origin.z;
    if (any(lessThan(uv, vec2_splat(0.0))) ||
        any(greaterThan(uv, vec2_splat(1.0))))
        return 0.0;
    vec2 at = (p.xz - u_sky_occlusion_origin.xy) / SURFACE_DIFFUSE_CELL - 0.5;
    vec2 base = floor(at);
    vec2 f = at - base;
    vec4 a = surfaceDiffuseTexel(base);
    vec4 b = surfaceDiffuseTexel(base + vec2(1.0, 0.0));
    vec4 c = surfaceDiffuseTexel(base + vec2(0.0, 1.0));
    vec4 d = surfaceDiffuseTexel(base + vec2(1.0, 1.0));
    vec4 t = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
    float height = p.y + u_world_eye.y;
    float span = max(t.a - t.b, 1.0);
    return mix(t.r, t.g, clamp((height - t.b) / span, 0.0, 1.0));
}
#endif

// nearField: 1 where the voxel light volume covers the first
// SURFACE_NEAR_RANGE blocks (detailed chunks), so the far term fades in
// beyond it; 0 on surfaces without voxel light (distant terrain, joins,
// structures), which take the far term all the way to the light.
vec3 surfaceFarLight(vec3 position, vec3 normal, vec3 geometric, float nearField)
{
    vec3 sum = vec3_splat(0.0);
    int count = int(u_light_info.x + 0.5);
    for (int i = 0; i < SURFACE_MAX_FAR_LIGHTS; ++i) {
        if (i >= count) break;
        vec4 placement = u_lights[i * 4];
        vec4 color = u_lights[i * 4 + 1];
        vec4 cone = u_lights[i * 4 + 2];
        vec4 extra = u_lights[i * 4 + 3];
        vec3 toLight = placement.xyz - position;
        float d = length(toLight);
        if (d >= placement.w) continue;
        vec3 l = toLight / max(d, 0.0001);
        float strength = pow(max(1.0 - d / placement.w, 0.0), color.w);
        if (cone.w > -1.5)
            strength *= smoothstep(cone.w, extra.x, dot(-l, cone.xyz));
        if (extra.y > 0.5 && nearField > 0.0) {
            float fade = smoothstep(SURFACE_NEAR_RANGE - 4.0, SURFACE_NEAR_RANGE, d);
            strength *= mix(1.0, fade, clamp(nearField, 0.0, 1.0));
        }
        if (strength <= 0.0) continue;
        // A lamp at the center of its tile reaches the first face along the
        // original ray before any shadow-map bias. A solid tile across that
        // face blocks the ray even if its mesh is missing from the atlas.
        vec3 offset = abs(toLight);
        if (extra.w < 63.0 && max(offset.x, max(offset.y, offset.z)) > 0.5) {
            float face;
            vec2 ndc;
            shadowFace(-toLight, face, ndc);
            if ((int(extra.w) & (1 << int(face))) == 0) continue;
        }
        float visibility = shadowVisibility(extra.z, -toLight, geometric,
                                            placement.w);
        // Retain filtering across the silhouette while sharpening the edge.
        strength *= smoothstep(0.32, 0.68, visibility);
        float facing = SURFACE_AMBIENT
                     + SURFACE_DIFFUSE * max(dot(normal, l), 0.0);
        sum += color.rgb * (strength * facing);
    }
    return sum;
}

// Block light chroma (LightVolume BA channels, BlockLightPropagator::
// encodeChroma) to an RGB tint whose brightest channel is 1.
vec3 surfaceLightTint(vec2 chroma)
{
    float co = (chroma.x * 255.0 - 128.0) / 63.5;
    float cg = (chroma.y * 255.0 - 128.0) / 127.0;
    vec3 rgb = max(vec3(1.0 + co - cg, 1.0 + cg, 1.0 - co - cg),
                   vec3_splat(0.0));
    return rgb / max(max(rgb.r, rgb.g), max(rgb.b, 0.0001));
}

// Use the underlying shape so texture detail and its mipmaps do not break
// up the broad shadow bands. Sky exposure stays continuous in caves, under
// canopies and in water, with the warm bands strongest under open sky.
// sky.x is overhead exposure, sky.y is diffuse visibility including bounce.
// Only overhead light can select the directional bands. Local spread and
// diffuse visibility describe overlapping paths, so take the stronger fill.
vec3 surfaceSunLight(vec3 geometric, float exposure, vec2 sky, vec3 sun,
                     float visibility)
{
    float day = surfaceDaylight(sun);
    float outdoor = smoothstep(0.16, 1.0, day);
    float facing = dot(geometric, sun);
    float direct = surfaceDirectSun(sun) * smoothstep(0.55, 0.95, sky.x);
    // Soften the broad bands in outdoor daylight: sides stay a little below
    // exposed tops, and the transitions widen without removing the bands.
    float width = clamp(fwidth(facing), mix(0.06, 0.10, outdoor),
                        mix(0.12, 0.20, outdoor));
    float mid = smoothstep(0.14 - width, 0.14 + width, facing);
    float high = smoothstep(0.60 - width, 0.60 + width, facing);
    vec3 night = vec3(0.49, 0.53, 0.63);
    float up = smoothstep(-1.0, 0.2, geometric.y);
    vec3 shade = mix(night, vec3(0.71, 0.76, 0.84), outdoor * up);
    vec3 ramp = mix(shade, vec3(0.83, 0.84, 0.87), mid);
    // A vertical face catches less direct sun than an exposed top.
    vec3 warm = mix(vec3(0.90, 0.89, 0.86), vec3(1.0, 0.97, 0.91),
                    smoothstep(0.15, 0.85, geometric.y));
    ramp = mix(ramp, warm, high);
    // Overcast skies scatter more light into the shadows. Preserve both
    // diffuse skylight and the independent artificial light contribution.
    float clear = 1.0 - smoothstep(0.18, 0.96, u_sun_info.z);
    float beam = mix(0.08, 1.0, clear) * visibility;
    vec3 ambient = shade * (1.0 - direct * mix(0.02, 0.25, clear));
    // The low sun falls below the first facing band on level ground.
    // Give those exposed surfaces a warm rim of direct light while
    // retaining the cool diffuse sky in the shadow.
    float lowSun = 1.0 - smoothstep(0.04, 0.24, sun.y);
    float grazing = smoothstep(-0.08, 0.04, facing);
    vec3 sunlit = ramp * vec3(1.13, 1.09, 1.04);
    sunlit += vec3(0.43, 0.20, 0.02) * lowSun * grazing;
    vec3 voxel = mix(ambient, sunlit, direct * beam) * exposure;
    vec3 fill = shade * (sqrt(sky.y) * outdoor);
    return max(voxel, fill) * day;
}

// light.x = sky exposure, light.y = block (artificial) light, both 0..1.
// blockTint colors the block light.
// Block light comes from blockDir (toward brighter space); blockDirStrength
// fades that to non-directional where the light field is flat. far is
// surfaceFarLight() plus surfaceLodLight(). Block light saturates at 1 per
// channel, like the voxel field, so near and far light hand over smoothly.
vec3 surfaceLight(vec3 position, vec3 geometric, vec3 normal, vec3 albedo, vec2 light,
                  vec3 blockTint, vec3 blockDir, float blockDirStrength,
                  vec3 far, float softSides, vec3 sun, vec2 skyExposure,
                  vec2 topSkyExposure)
{
    float visibility = sunVisibility(position, geometric);
    vec3 sky = surfaceSunLight(geometric, light.x, skyExposure, sun, visibility);
    // Exposed edges soften only while there is outdoor daylight. Enclosed
    // corners and underground geometry stay distinct, and night keeps its
    // dark sides instead of becoming self-lit.
    float soften = softSides * smoothstep(0.16, 0.85, surfaceDaylight(sun));
    if (soften > 0.0 && abs(geometric.y) < 0.5) {
        // Wrapped sky for near-vertical faces. They take the brightness of
        // the air above their own rim, so thin steps read continuously by day
        // without borrowing light through a solid cap.
        vec3 top = surfaceSunLight(vec3(0.0, 1.0, 0.0), light.x,
                                   topSkyExposure, sun, visibility);
        sky = mix(sky, max(sky, top), soften);
    }
    float toward = mix(1.0, max(dot(normal, blockDir), 0.0), blockDirStrength);
    vec3 block = blockTint * (light.y
                              * (SURFACE_AMBIENT + SURFACE_DIFFUSE * toward))
               + far;
    vec3 lit = max(sky, min(block, vec3_splat(1.0)));
    return albedo * max(lit, vec3_splat(SURFACE_MIN_LIGHT));
}
vec3 surfaceLight(vec3 position, vec3 geometric, vec3 normal, vec3 albedo, vec2 light,
                  vec3 blockTint, vec3 blockDir, float blockDirStrength,
                  vec3 far, float softSides, vec3 sun, vec2 skyExposure)
{
    return surfaceLight(position, geometric, normal, albedo, light, blockTint, blockDir,
                        blockDirStrength, far, softSides, sun, skyExposure,
                        skyExposure);
}
// Non-volume draws have only their existing exposure estimate.
vec3 surfaceLight(vec3 position, vec3 geometric, vec3 normal, vec3 albedo, vec2 light,
                  vec3 blockTint, vec3 blockDir, float blockDirStrength,
                  vec3 far, float softSides, vec3 sun)
{
    return surfaceLight(position, geometric, normal, albedo, light, blockTint, blockDir,
                        blockDirStrength, far, softSides, sun,
                        vec2(light.x, 0.0), vec2(light.x, 0.0));
}

float surfaceWaterSky(float y, float waterHeight)
{
    // Water opacity is 8: full sky at the surface, about 7/15 one tile
    // down and zero by two. surfaceLight applies the usual minimum light.
    return waterHeight <= 0.0 ? 1.0 :
        clamp(1.0 - (waterHeight - y) * (8.0 / 15.0), 0.0, 1.0);
}

// `sun` is the local sun the surface was shaded with. Fog colour follows the
// camera sky instead: using the fragment's sun painted a bright daytime
// horizon over a dark night sky when distant terrain crossed the terminator.
// Suppress the remaining haze for lit terrain seen against a dark sky so the
// terminator reads as crisp daylight rather than a white ribbon.
vec3 surfaceFog(vec3 position, vec3 color, vec3 sun)
{
    float distanceToEye = length(position);
    if (u_world_water.y > 0.5) {
        float fog = smoothstep(2.0, 48.0, distanceToEye);
        return mix(color, WATER_FOG_COLOR, fog);
    }
    float fog = smoothstep(u_world_eye.w * 0.45, u_world_eye.w, distanceToEye);
    float cameraSun = skySunDirection().y;
    float surfaceDay = skyDayBlend(sun.y);
    float cameraDay = skyDayBlend(cameraSun);
    float nightToDay = surfaceDay * (1.0 - cameraDay);
    fog *= 1.0 - 0.8 * nightToDay;
    return mix(color, skyHorizon(cameraSun), fog);
}
#ifndef SURFACE_NO_MATERIAL_ARRAYS
vec4 surfaceTexture(vec3 position, vec3 normal, float layer)
{
    vec3 weights = triplanarWeights(normal);
    return texture2DArray(u_texture_array, vec3(position.zy, layer)) * weights.x
         + texture2DArray(u_texture_array, vec3(position.xz, layer)) * weights.y
         + texture2DArray(u_texture_array, vec3(position.xy, layer)) * weights.z;
}

#endif

// Ground cover (docs/handoff/flora.md), shared by voxel and distant terrain
// so grass looks the same on both sides of the hand-over. The overlay alpha
// orders texels: a texel shows once the density exceeds 1 - alpha, so edges
// are ragged, not tile squares.
float surfaceCoverHash(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.x + p.y) * p.z);
}

// The half-turn identifies opposite corners of the painted tint lattice.
// Pair the hashes before interpolation so the value and slope both join.
float surfaceCoverCorner(vec2 cell)
{
    cell = mod(cell, 14.0);
    if (u_world_water.w > 0.5 &&
        (cell.x > 7.0 || ((cell.x == 0.0 || cell.x == 7.0) && cell.y > 7.0)))
        cell = mod(-cell, 14.0);
    return surfaceCoverHash(vec3(cell, 0.0));
}

float surfaceCoverNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = surfaceCoverCorner(i);
    float b = surfaceCoverCorner(i + vec2(1.0, 0.0));
    float c = surfaceCoverCorner(i + vec2(0.0, 1.0));
    float d = surfaceCoverCorner(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// Shared by the soil overlay and blades growing out of it.
vec3 surfaceCoverTint(vec2 position, vec3 tint)
{
    return tint * (0.88 + 0.24 * surfaceCoverNoise(position * (14.0 / 128.0)));
}

// Coverage of a top face.
float surfaceCoverTop(float density, float alpha)
{
    return smoothstep(-0.05, 0.05, density - (1.0 - alpha));
}

// Coverage of a side face: a fringe hanging `depth` metres below the
// covered tile's top edge. fringe: this tile's length (up to the whole side);
// blade alpha makes the lower edge ragged.
float surfaceCoverSide(float density, float alpha, float fringe, float depth)
{
    float reach = fringe * (0.75 + 0.5 * alpha)
        * clamp(density * 2.0, 0.0, 1.0);
    return 1.0 - smoothstep(reach - 0.02, reach + 0.02, depth);
}

// Paints the overlay of `layer` over albedo and normal, with broad painted
// value variation across the tint (by XZ only, so smooth distant slopes
// show no contour lines).
#ifndef SURFACE_NO_MATERIAL_ARRAYS
void surfaceApplyCover(vec3 position, vec3 geometric, float layer,
                       vec4 overlay, float coverage, vec3 coverTint,
                       inout vec3 color, inout vec3 normal)
{
    vec3 tint = surfaceCoverTint(position.xz, coverTint);
    color = mix(color, overlay.rgb * tint, coverage);
    normal = normalize(mix(normal, surfaceNormal(position, geometric, layer),
                           coverage));
}

#endif
