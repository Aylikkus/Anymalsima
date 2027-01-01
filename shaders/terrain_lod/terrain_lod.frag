$input v_position, v_normal, v_layer, v_color0, v_cover, v_patch, v_surface_sun, v_canopy

#include <bgfx_shader.sh>
SAMPLER2DARRAY(u_texture_array, 0);
SAMPLER2D(u_surface_map, 1);
SAMPLER2D(u_detail_map, 2);
SAMPLER2DARRAY(u_normal_array, 3);
// LightShadows atlas and LodLightMap (LightRenderer).
SAMPLER2D(u_shadow_atlas, 4);
SAMPLER2D(u_lod_light_map, 5);
// Ground cover per texel (TerrainLod::Mesh::covers): r = overlay layer + 1
// (0 = none), g = density, ba = tint RGB565 little endian. Point sampled.
SAMPLER2D(u_cover_map, 6);
// Sky light under structures (SkyOcclusionMap, LightRenderer).
SAMPLER2D(u_sky_occlusion, 7);
SAMPLER2D(u_patch_water, 8);
// Coarse diffuse sky visibility (SkyDiffuseMap, LightRenderer).
SAMPLER2D(u_diffuse_map, 9);
#define SURFACE_DIFFUSE_MAP 1
uniform vec4 u_lod_patch; // xy: width and depth, w: vertex spacing
// x = snow albedo layer (-1 disables), y = side-face sky softening.
uniform vec4 u_material_soft;
uniform vec4 u_lod_cover;  // x = cover texels per side
// Signed, eye-relative minimum corner of the detail coverage window. The
// texture is filled per drawn signed image (TerrainLodManager::uploadCoverage),
// so sample it with v_position, never with the 128-tile-wrapped material
// point: u_world_eye only carries the eye phase, which would shift this
// window by up to 128 tiles (eight chunks) as the camera moves.
uniform vec4 u_detail_origin;
// Far grass canopy palette (w = 1 when dense grass is configured).
uniform vec4 u_grass_canopy;
uniform vec4 u_grass_tip;
#include "../world_surface.sh"

struct CoverSample {
    float layer;
    float density;
    vec3 tint;
};

CoverSample decodeCover(vec4 t)
{
    vec4 b = floor(t * 255.0 + 0.5);
    float rgb = b.b + b.a * 256.0;
    CoverSample s;
    s.layer = b.r - 1.0;
    s.density = t.g;
    s.tint = vec3(floor(rgb / 2048.0) / 31.0,
                  mod(floor(rgb / 32.0), 64.0) / 63.0,
                  mod(rgb, 32.0) / 31.0);
    return s;
}

CoverSample coverTexel(vec2 texel, float size)
{
    vec4 t = texture2D(u_cover_map,
                       (clamp(texel, vec2_splat(0.0), vec2_splat(size - 1.0))
                        + 0.5) / size);
    return decodeCover(t);
}

// The cover at owner: layer from the nearest texel; density and tint
// filtered bilinearly over neighbouring texels of the same cover, like the
// voxel density volume.
CoverSample sampleCover(vec2 owner)
{
    float size = u_lod_cover.x;
    vec2 patchSize = u_lod_patch.xy;
    vec2 at = owner / patchSize * size;
    CoverSample nearest = coverTexel(floor(at), size);
    if (nearest.layer < 0.0) return nearest;
    vec2 base = floor(at - 0.5);
    vec2 f = at - 0.5 - base;
    float density = 0.0;
    vec3 tint = vec3_splat(0.0);
    float weights = 0.0;
    for (int i = 0; i < 4; ++i) {
        vec2 o = vec2(float(i - (i / 2) * 2), float(i / 2));
        CoverSample s = coverTexel(base + o, size);
        float w = (o.x > 0.5 ? f.x : 1.0 - f.x) * (o.y > 0.5 ? f.y : 1.0 - f.y);
        if (abs(s.layer - nearest.layer) > 0.5) continue;
        density += w * s.density;
        tint += w * s.tint;
        weights += w;
    }
    nearest.density = density;
    nearest.tint = weights > 0.0001 ? tint / weights : nearest.tint;
    return nearest;
}

void main()
{
    // Interpolated per-vertex spherical sun (terrain_lod.vert): a root LOD
    // patch spans too much of the atlas for one direction sampled at its
    // centre to keep adjacent patches in the same day/night band.
    vec3 sun = surfaceTurnNormal(normalize(v_surface_sun));
    vec2 inset = abs(v_normal.y) < 0.01 ? -v_normal.xz * 0.01 : vec2_splat(0.0);
    vec2 owner = v_patch + inset;
    // Coverage is indexed by the signed drawn position for both the torus and
    // every sphere image: uploadCoverage writes each required signed image at
    // image.unwrapped - detailX. Comparing it against a canonicalized point
    // mixes frames and leaves the whole distant mesh over detailed chunks.
    vec2 drawnInset = u_image_frame.w > 0.5 ? -inset : inset;
    vec2 detailUv = (v_position.xz + drawnInset - u_detail_origin.xy)
                  / u_detail_origin.z;
    if (all(greaterThanEqual(detailUv, vec2(0.0)))
        && all(lessThan(detailUv, vec2(1.0)))) {
        vec4 coverage = texture2D(u_detail_map, detailUv);
        // BA store the first and one-past-last detailed slab for a tall
        // column. Bias horizontal faces into the solid owning the face.
        float y = v_position.y + u_world_eye.y - v_normal.y * 0.01;
        vec2 band = floor(coverage.ba * 255.0 + 0.5) * 16.0;
        bool ground = coverage.r > 0.5 && (band.y == 0.0 ||
                      (y >= band.x && y < band.y));
        if (v_layer < -1.5 ? coverage.g > 0.5 : ground) discard;
    }
    vec3 phase = v_position + u_world_eye.xyz;
    vec3 material = surfaceMaterialPosition(phase);
    bool patchEdge = v_layer >= -1.5 && v_cover.y > 0.5;
    // Opposite patch edges overlap to bridge LODs. Only the wall facing the
    // camera can contribute depth and material along the shared plane. The
    // vertex normal is canonical, so rotate it back into the drawn frame
    // first: a Rotate180 image would otherwise cull the wrong side and leave
    // a dotted crack through the seam.
    if (patchEdge && dot(surfaceTurnNormal(v_normal), -v_position) < 0.0)
        discard;
    if (patchEdge && u_world_water.z > 0.5) {
        gl_FragColor = v_cover.y < 1.5 ? vec4(1.0, 0.0, 1.0, 1.0)
                                       : vec4(0.0, 1.0, 1.0, 1.0);
        return;
    }
    // Skirts are vertical only to close a gap. Sample the owning patch's
    // top material and light it like the ground, not an exposed rock face.
    bool skirt = patchEdge && v_cover.y < 1.5;
    vec3 materialNormal = skirt ? vec3(0.0, 1.0, 0.0) : normalize(v_normal);
    vec3 normal = surfaceTurnNormal(materialNormal);
    vec3 color;
    vec3 surface = normal;
    float layer = floor(v_layer + 0.5);
    // The mesh stores canonical flow and normals. Image translations are
    // whole 128-tile periods, so omit K to preserve sub-tile precision.
    float opacity = 1.0;
    vec3 liquid = surfaceTurnNormal(phase);
    if (v_layer < -4.5) {
        color = surfaceLavaColor(liquid, materialNormal, v_cover, v_layer < -5.5);
    } else if (v_layer < -1.5) {
        color = surfaceWaterColor(liquid, v_position, materialNormal, v_cover,
                                  v_layer < -2.5, v_color0, sun, opacity);
    } else {
        if (v_layer < -0.5) {
            vec2 patchSize = u_lod_patch.xy;
            vec2 uv = (skirt ? owner : v_patch) / patchSize;
            vec4 encoded = floor(texture2D(u_surface_map, uv) * 255.0 + 0.5);
            layer = normal.y > 0.65 ? encoded.r + encoded.g * 256.0
                                    : encoded.b + encoded.a * 256.0;
        }
        color = surfaceTexture(material, materialNormal, layer).rgb;
        surface = surfaceTurnNormal(
            surfaceNormal(material, materialNormal, layer));
        // Ground cover on tops, and the fringe on stepped walls (v_cover.x:
        // the column top). Distant walls use one full-height fringe length.
        bool top = normal.y > 0.65;
        bool wall = abs(normal.y) < 0.01 && v_cover.x > -0.5;
        if (top || wall) {
            CoverSample cover;
            if (v_cover.y < -0.5)
                cover = decodeCover(v_color0);
            else
                cover = sampleCover(owner);
            if (cover.layer >= 0.0) {
                vec4 overlay = surfaceTexture(
                    material, top ? vec3(0.0, 1.0, 0.0) : materialNormal,
                    cover.layer);
                float coverage = top
                    ? surfaceCoverTop(cover.density, overlay.a)
                    : surfaceCoverSide(
                          coverTexel(floor(owner / u_lod_patch.xy *
                                           u_lod_cover.x),
                                     u_lod_cover.x).density,
                          overlay.a, 0.9, v_cover.x - phase.y);
                vec3 materialSurface = materialNormal;
                surfaceApplyCover(material, materialNormal, cover.layer,
                                  overlay, coverage, cover.tint, color,
                                  materialSurface);
                surface = surfaceTurnNormal(materialSurface);
            }
        }
        // Continuous LOD grass canopy: a standing grass layer is represented
        // by the raised terrain surface plus this low-detail grass mottling,
        // so it follows hills and never leaves floating cards. Keep the
        // painted ground hue and brightness (the detailed far grass converges
        // to the cover tint) and only pull it toward the grass palette with
        // broad light/dark tufts.
        if (top && v_canopy.x > 0.002 && u_grass_canopy.w > 0.5) {
            const float cell = 14.0 / 128.0;
            vec2 gx = phase.xz;
            float broad = surfaceCoverNoise(gx * cell);
            float mid = surfaceCoverNoise(gx * (2.0 * cell));
            float fine = surfaceCoverNoise(gx * (8.0 * cell));
            float detail =
                1.0 - smoothstep(60.0, 360.0, length(v_position));
            float blades = mix(0.5, fine * 0.65 + mid * 0.35, detail);
            float luma = max(dot(color, vec3(0.3, 0.59, 0.11)), 0.02);
            float paletteLuma = max(
                dot(u_grass_canopy.rgb, vec3(0.3, 0.59, 0.11)), 0.05);
            vec3 tinted = u_grass_canopy.rgb * (luma / paletteLuma);
            vec3 grass = mix(color, tinted, 0.30);
            float tuft = 0.80 + 0.34 * broad + 0.18 * (blades - 0.5) +
                         0.10 * (mid - 0.5);
            grass *= clamp(tuft, 0.62, 1.22);
            float tips = smoothstep(0.58, 0.9, mid * 0.55 + fine * 0.45) *
                         detail;
            grass = mix(grass, grass * 1.18 + u_grass_tip.rgb * 0.035,
                        tips * 0.5);
            float amount = clamp(v_canopy.x * 0.82, 0.0, 1.0);
            color = mix(color, grass, amount);
        }
    }
    // Without a light volume, approximate the ocean's skylight attenuation.
    // Keep artificial lights independent of this estimate.
    vec2 waterUv = owner / u_lod_patch.xy;
    vec2 encoded = floor(texture2D(u_patch_water, waterUv).rg * 255.0 + 0.5);
    float level = v_layer < -1.5 ? phase.y : encoded.x + 256.0 * encoded.y;
    float water = surfaceWaterSky(phase.y, level);
    float direct = water * surfaceStructureSky(v_position, normal);
    // DiffuseVolumes leaves submerged cells to voxel sunlight. A second
    // unoccluded sky fill here made deeper beds brighten at the handoff.
    float diffuse = water < 1.0 ? 0.0 : surfaceDiffuseSky(v_position, normal);
    vec3 far = surfaceFarLight(v_position, surface, normal, 0.0)
             + surfaceLodLight(v_position);
    float soft = v_layer < -1.5 ? 0.78 : 0.0;
    if (u_material_soft.x >= 0.0 && v_layer >= -1.5 &&
        abs(layer - u_material_soft.x) < 0.5)
        soft = u_material_soft.y;
    vec3 unlit = color;
    color = surfaceLight(v_position, normal, surface, color, vec2(direct, 0.0),
                         vec3_splat(1.0), normal, 0.0, far, soft, sun,
                         vec2(direct, diffuse));
    if (v_layer >= -1.5)
        color = surfaceRain(color, v_position, normal, surface,
                            direct, sun, true);
    if (v_layer < -4.5) color = moltenLight(unlit, color);
    gl_FragColor = vec4(surfaceFog(v_position, color, sun), opacity);
}
