// Shared by voxel terrain and distant terrain. World-space texture mapping
// and the same light/fog response keep the two representations consistent.
//
// Including programs declare u_texture_array and u_normal_array (the normal
// array uses the same layer index as the albedo array), u_shadow_atlas
// (shadow_sampling.sh), u_lod_light_map and u_sky_occlusion.
uniform vec4 u_viewer_vision; // X = viewer night vision, 0..1
uniform vec4 u_world_eye; // XZ repeat phase, world eye height, fog distance
// x = flow time in seconds, y = near-plane waterline, z = debug LOD edges, w = sphere.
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

// Inverse of WaterSurface::depthTint (DepthEncodeScale = 8 metres). Covers
// the full 320-tile ocean instead of saturating at six tiles.
float waterDepthMetres(float encoded)
{
    return 8.0 * encoded / max(1.0 - encoded, 1.0 / 255.0);
}

vec3 surfaceWaterColor(vec3 position, vec3 relative, vec3 normal,
                       vec2 flow, bool flowing, vec4 sheet, vec3 sun,
                       out float opacity)
{
    float t = u_world_water.x;
    float impact = 1.0 - sheet.r;
    bool falling = abs(normal.y) < 0.01 && flowing;
    float drop = max(0.0, sheet.g);
    float cascade = falling ? smoothstep(0.0, 1.4, drop) : 0.0;
    float depth = waterDepthMetres(sheet.a);
    float shallow = clamp(depth / 6.0, 0.0, 1.0);
    vec3 color = mix(vec3(0.085, 0.40, 0.64), vec3(0.033, 0.185, 0.46),
                     mix(shallow, 0.78, cascade));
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
    // Two travelling wave trains modulate the reflected sky. Lakes
    // retain a small capillary texture. River highlights follow the
    // interpolated downstream field even through bends.
    float sea = !flowing && normal.y > 0.5 ? 1.0 - sheet.b : 0.0;
    // Fade the small ripples before they undersample. A separate
    // distance fade also handles shallow-angle views along the sea.
    float range = length(relative);
    float detail = (1.0 - smoothstep(0.11, 0.65, footprint))
                 * (1.0 - smoothstep(24.0, 98.0, range));
    float swellFade = (1.0 - smoothstep(0.38, 1.45, footprint))
                    * (1.0 - smoothstep(55.0, 175.0, range));
    vec2 bent = p + axis * (broad * 0.52);
    float wave = liquidNoise(bent, current, vec2_splat(0.5), t * 2.1);
    float fine = liquidNoise(bent + wave * 0.38, current, vec2_splat(2.0), t * 2.5);
    vec2 phase = position.xz * 0.39269908;
    vec2 swell = sin(vec2(2.0 * phase.x + 5.0 * phase.y - 1.8 * t,
                          6.0 * phase.x - 3.0 * phase.y + 2.3 * t) + broad * 3.0);
    vec2 slope = (swell * (0.011 + 0.052 * sea) * swellFade
                + (vec2(wave, fine) - 0.5) * (0.065 + 0.24 * speed + 0.115 * sea))
               * (0.48 * swellFade + 0.52 * detail);
    vec3 n = normalize(normal + vec3(slope.x, 0.0, slope.y));
    vec3 view = surfaceTurnNormal(normalize(-relative));
    float grazing = 1.0 - abs(dot(n, view));
    float fresnel = pow(max(grazing, 0.0), 4.0);
    vec3 reflected = reflect(-view, n);
    float sky = smoothstep(0.0, 0.85, reflected.y);
    vec3 reflection = mix(vec3(0.42, 0.63, 0.88), vec3(0.12, 0.34, 0.66), sky);
    float spec = max(0.0, dot(reflected, surfaceTurnNormal(sun)));
    float glint = (0.45 * pow(spec, 35.0) + 2.6 * pow(spec, 320.0))
                * smoothstep(-0.03, 0.15, sun.y);
    bool underside = normal.y > 0.5 && relative.y > 0.0;
    // Small vertical skirts close the gaps beside shaped banks. They
    // cannot reflect the sun or throw up a waterfall's landing foam.
    float exposed = normal.y > 0.5 ? 1.0 : cascade;
    glint *= underside ? 0.0 : exposed * (0.14 + 0.86 * swellFade);
    color = mix(color, reflection, (0.12 + 0.65 * fresnel) * exposed);
    color += vec3(1.0, 0.91, 0.75) * glint;
    float crest = surfaceBand(wave + fine * 0.26, 0.82) * detail;
    color += vec3(0.22, 0.31, 0.34) * crest * (speed + 0.24 * sea);
    opacity = mix(0.20, 0.54, shallow) + 0.40 * fresnel
            + 0.20 * glint + 0.10 * crest * speed;
    if (underside) {
        // The background already accounts for absorption along this ray.
        // Retain the same blue interface with a clear overhead window.
        float ripple = (wave - 0.5) * 0.42 + slope.x + slope.y;
        opacity = 0.20 + 0.51 * fresnel + ripple * detail * 0.16;
        color = mix(color, vec3(0.10, 0.38, 0.68), 0.36)
              + vec3(0.34, 0.68, 0.82) * ripple * detail;
    }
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
        impact *= smoothstep(0.95, 1.8, drop);
        opacity *= mix(0.10, 1.0, smoothstep(0.42, 1.4, drop));
    }
    float foam = smoothstep(0.0, 1.0, impact) * 0.60
               * (0.28 + 0.64 * surfaceBand(wave + impact * 0.15, 0.54));
    opacity = clamp(opacity + cascade * 0.32 + foam * detail, 0.02, 0.96);
    // Use the full encoded water depth so a deep ocean bed cannot show
    // through an open sea triangle at any viewing angle.
    if (sea > 0.5 && !underside) {
        float path = depth / max(0.001, abs(view.y));
        opacity = mix(opacity, 1.0, smoothstep(16.0, 48.0, path));
    }
    return mix(color, vec3(0.69, 0.88, 0.87), foam * detail);
}

// LiquidLayer: -2 still water, -3 river, -4 local flow, -5 molten,
// -6 moving molten. Both write depth. Only water blends with terrain.
vec3 surfaceLavaColor(vec3 position, vec3 normal, vec2 flow, bool moving)
{
    float t = u_world_water.x;
    bool side = abs(normal.y) < 0.01;
    float broad;
    float fine;
    float grain;
    if (moving) {
        // A single advected field on all faces of a spill. At a lip the
        // top and wall share coordinates, even when a transfer changes
        // direction. The vertical phase wraps by whole noise periods.
        float down = -position.y - mod(t * 1.35, 128.0);
        vec2 p = vec2(position.x + position.z, position.x - position.z);
        vec2 fall = vec2(p.x * 0.50, down * 0.375 + p.y * 0.25);
        float warp = waterNoise(fall + vec2(2.4, 5.7));
        broad = waterNoise(fall + warp * 0.52);
        fine = waterNoise(vec2(p.y * 1.25, down * 0.75 - p.x * 0.5)
                          + vec2(warp, broad) * 0.72);
        // Keep the fine texture on the same continuous clock as the
        // molten core. Transfer directions can reverse between ticks.
        grain = waterNoise(fall * 2.0 + vec2(broad, fine) * 0.85);
        // Carry molten bands along the tread like river currents. Blend
        // into the continuous falling field at the rim, where the direction
        // changes from horizontal to vertical.
        if (!side && dot(flow, flow) > 0.001) {
            vec2 edge = abs(fract(position.xz) - 0.5);
            float tread = 1.0 - smoothstep(0.24, 0.5, max(edge.x, edge.y));
            float drift = liquidNoise(position.xz, flow, vec2_splat(0.875), t * 0.82);
            float streaks = liquidNoise(position.xz, flow, vec2_splat(1.75), t * 0.82);
            broad = mix(broad, drift, tread * 0.72);
            fine = mix(fine, streaks, tread * 0.68);
        }
    } else {
        // Preserve slow convection and cooling at a stationary vent.
        vec2 p = position.xz;
        vec2 convection = sin(p.yx * 0.19634954) * vec2(1.0, -1.0);
        float travel = t * 0.19;
        vec2 crustUV = p;
        if (side) {
            crustUV = fallingPhase(position, normal, 0.0);
            broad = waterNoise(crustUV * vec2(0.5, 2.75));
            fine = waterNoise(crustUV * vec2(1.0, 5.5));
        } else {
            broad = liquidNoise(p, convection, vec2_splat(0.375), travel);
            fine = liquidNoise(p, convection, vec2_splat(0.875), travel * 1.18);
        }
        grain = waterNoise(crustUV * 3.0 + vec2(broad, fine) * 1.7);
    }
    // Dark cooling islands separated by thin moving yellow fissures.
    float heat = broad * 0.53 + fine * 0.32 + grain * 0.15;
    float seam = 1.0 - smoothstep(0.012, 0.09, abs(heat - 0.46));
    float pulse = 0.5 + 0.5 * sin(t * 1.7 + broad * 11.0 + fine * 5.0);
    float molten = smoothstep(0.21, 0.44, heat + 0.035 * pulse);
    vec3 color = mix(vec3(0.32, 0.028, 0.009), vec3(1.28, 0.39, 0.018), molten);
    float core = smoothstep(0.48, 0.79, heat + pulse * 0.07);
    return mix(color, vec3(1.5, 0.97, 0.38), max(core, seam * 0.84));
}

// Retain diffuse shading on the crust while the hot interior emits its own
// light. Apply this before fog, including when sky exposure is zero.
vec3 moltenLight(vec3 molten, vec3 lit)
{
    return mix(lit, molten, mix(0.68, 1.0, smoothstep(0.3, 1.0, molten.r)));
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

// The rain channel already excludes snow. Only overhead sky admits rain,
// even where lamps or sideways skylight make a sheltered face bright.
#define SURFACE_WEATHER_MAP
#include "weather_map.sh"

vec3 surfaceRain(vec3 color, vec3 position, vec3 geometric, vec3 normal,
                 float overhead, vec3 sun, bool ground)
{
    if (u_weather_limits.z <= 0.0 || overhead <= 0.93 ||
        geometric.y < -0.5 || position.y + u_weather_grid.w > WEATHER_CLOUD_BASE)
        return color;
    vec3 water = weatherAt(position.xz, true).rgb;
    float film = water.r;
    float rain = water.g;
    float depth = ground ? water.b : 0.0;
    if (max(film, depth) < 0.002) return color;

    float up = smoothstep(0.0, 0.95, geometric.y);
    vec3 view = normalize(-position);
    // A film fills the smallest grooves in rough materials.
    vec3 filmNormal = normalize(mix(geometric, normal, 0.55));
    float grazing = 1.0 - clamp(dot(filmNormal, view), 0.0, 1.0);
    float fresnel = grazing * grazing * grazing;
    float pool = 0.0;
    float ripple = 0.0;
    // Coherent patches across chunk and LOD boundaries. Fade the small
    // impact rings before they become narrower than a pixel.
    float distance = length(position);
    if (ground && up > 0.0 && distance < 90.0) {
        vec2 p = position.xz + u_weather_phase.xy;
        float detail = 1.0 - smoothstep(32.0, 90.0, distance);
        float patches = waterNoise(p * 0.5) + 0.32 * waterNoise(p * 2.0);
        // Recede toward the deepest spots as water evaporates. Pools
        // reflect independently after the surrounding film has dried.
        float edge = mix(1.06, 0.52, depth);
        pool = smoothstep(edge, edge + 0.21, patches) * up * detail
               * smoothstep(0.0, 0.28, depth);
        if (rain > 0.002 && distance < 14.0) {
            vec2 cell = p * 2.0;
            // Stagger impacts and vary their centres each cycle.
            vec2 tile = mod(floor(cell), 256.0);
            float clock = u_world_water.x * 0.82 + weatherHash(vec3(tile, 0.0));
            float age = min(1.0, fract(clock) * 2.8);
            float seed = weatherHash(vec3(tile, floor(clock) + 1.0));
            vec2 centre = 0.32 + 0.36 * vec2(seed, fract(seed * 17.0));
            float radius = length(fract(cell) - centre);
            ripple = (1.0 - smoothstep(0.012, 0.054, abs(radius - age * 0.32)))
                     * (1.0 - age) * (1.0 - smoothstep(5.0, 14.0, distance))
                     * up * (0.25 + pool) * sqrt(rain);
        }
    }
    // Reflect a broad overcast sky with a brighter area around the sun.
    vec3 reflected = reflect(-view, filmNormal);
    float glint = pow(max(dot(reflected, sun), 0.0), 18.0);
    float day = surfaceDaylight(sun);
    vec3 sky = vec3(0.71, 0.80, 0.92) * day;
    float shine = (0.028 + 0.28 * fresnel + 0.22 * glint)
                  * (0.30 + 0.38 * up + 0.82 * pool) + 0.46 * ripple;
    // A thin sky reflection remains visible even away from the sun.
    vec3 wet = color * (0.68 - 0.15 * pool) + sky * (shine + 0.15 * pool);
    float coverage = max(pool, film * (0.62 + 0.38 * up));
    return mix(color, wet, coverage * smoothstep(0.93, 0.995, overhead));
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

float surfaceDiffuseSky(vec3 position, vec3 normal, float cavities)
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
    // The coarse map knows the exterior height, not cave cavities. Below
    // the local ground it must not return the surface's active sky; the
    // detailed diffuse volume supplies any real light after streaming.
    if (cavities > 0.5 && height < t.b - 2.0) return 0.0;
    float span = max(t.a - t.b, 1.0);
    return mix(t.r, t.g, clamp((height - t.b) / span, 0.0, 1.0));
}
float surfaceDiffuseSky(vec3 position, vec3 normal)
{
    return surfaceDiffuseSky(position, normal, 0.0);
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
    // Preserve bright areas, normal relief and the silhouette of recesses.
    // Each surface pass still applies its normal air or water fog afterward.
    if (u_viewer_vision.x > 0.0) {
        vec3 view = -position / max(length(position), 0.001);
        float facing = max(dot(view, normal), 0.0);
        float depth = 1.0 / (1.0 + 0.007 * length(position));
        float lift = (0.34 + 0.24 * facing + 0.11 * geometric.y) * depth;
        lit = max(lit, vec3(0.87, 1.0, 0.96) * lift * u_viewer_vision.x);
    }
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
    // Like the vertical sweep, sample incoming light in the open
    // cell above the bed. The surface cell still receives full sky.
    return waterHeight <= 0.0 ? 1.0 :
        clamp(1.0 - (waterHeight - y - 1.0) / 15.0, 0.0, 1.0);
}

// `sun` is the local sun the surface was shaded with. Fog colour follows the
// camera sky instead: using the fragment's sun painted a bright daytime
// horizon over a dark night sky when distant terrain crossed the terminator.
// Suppress the remaining haze for lit terrain seen against a dark sky so the
// terminator reads as crisp daylight rather than a white ribbon.
vec3 surfaceFog(vec3 position, vec3 color, vec3 sun)
{
    float distanceToEye = length(position);
    float forward = mul(u_view, vec4(position, 0.0)).z;
    float wet = immersed(u_world_water.y, position.y / max(forward, 0.001));
    float fog = smoothstep(u_world_eye.w * 0.45, u_world_eye.w, distanceToEye);
    float cameraSun = skySunDirection().y;
    float surfaceDay = skyDayBlend(sun.y);
    float cameraDay = skyDayBlend(cameraSun);
    float nightToDay = surfaceDay * (1.0 - cameraDay);
    fog *= 1.0 - 0.8 * nightToDay;
    vec3 air = mix(color, skyHorizon(cameraSun), fog);
    if (wet <= 0.0) return air;
    vec3 ray = position / max(distanceToEye, 0.001);
    vec3 haze = waterHaze(ray.y, cameraDay);
    // Red is absorbed first. Let sunlit ripples play across the bed.
    // Vulkan perspective projection maps z=near to clip z=0.
    float nearDistance = -mul(u_proj, vec4(0.0, 0.0, 0.0, 1.0)).z
                         / mul(u_proj, vec4(0.0, 0.0, 1.0, 0.0)).z;
    float depth = (u_world_water.y - 2.0) * nearDistance;
    vec3 transmission = waterTransmission(depth, ray.y, distanceToEye);
    vec2 p = (position.xz + u_world_eye.xz) * 0.78539816;
    float t = u_world_water.x;
    p += vec2(0.37, -0.24) * (position.y + u_world_eye.y);
    float a = sin(3.0*p.x + 2.0*p.y + t) + sin(4.0*p.y - t*0.83);
    float b = sin(3.0*p.y - 2.0*p.x + t*0.64 + a);
    float caustic = 1.0 - smoothstep(0.02, 0.34, abs(a + b));
    color *= 1.0 + caustic * 0.22 * cameraDay * (1.0 - smoothstep(0.0, 0.4, ray.y))
                  * (1.0 - smoothstep(7.0, 24.0, distanceToEye));
    vec3 tint = mix(vec3(0.70, 0.93, 1.12), vec3_splat(1.0),
                    smoothstep(0.0, 0.6, ray.y));
    vec3 water = mix(haze, color * tint, transmission);
    return mix(air, water, wet);
}

// Underground cave faces have no view of the exterior sky horizon. Fade
// distant rock toward near-black instead of borrowing the surface fog and
// painting far cave walls sky grey.
vec3 surfaceCaveFog(vec3 position, vec3 color)
{
    float distanceToEye = length(position);
    float fog = smoothstep(u_world_eye.w * 0.45, u_world_eye.w, distanceToEye);
    return mix(color, color * 0.08, fog);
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
