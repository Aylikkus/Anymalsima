$input v_position, v_normal, v_layer, v_light, v_color0, v_cover, v_owner, v_tex_position

#include <bgfx_shader.sh>
SAMPLER2DARRAY(u_texture_array, 0);
SAMPLER2DARRAY(u_normal_array, 1);
// Paged atlas of 18^3 chunk light volumes (LightVolumeManager):
// r = sky light, g = block light, ba = block light chroma. Each slot has a one-cell border copied
// from neighboring chunks, so faces on chunk borders filter seamlessly.
SAMPLER3D(u_light_volume, 2);
// w = 0: no volume, use full sky light; 1: swept voxel light; 2: estimated
// sky light (SunLightPropagator::isEstimated), shaded by u_sky_occlusion.
uniform vec4 u_light_chunk;
// x = snow albedo layer (-1 disables), y = side-face sky softening.
uniform vec4 u_material_soft;
uniform vec4 u_light_slot;   // xyz = slot base texel, w = LOD edges
// LightShadows atlas and LodLightMap (LightRenderer).
SAMPLER2D(u_shadow_atlas, 3);
SAMPLER2D(u_lod_light_map, 4);
// Same slots. R cover, G diffuse sky, B overhead sky, A ready.
SAMPLER3D(u_cover_volume, 5);
// Sky light under structures (SkyOcclusionMap, LightRenderer), for draws
// without a light volume.
SAMPLER2D(u_sky_occlusion, 6);
// Coarse diffuse sky visibility (SkyDiffuseMap, LightRenderer).
SAMPLER2D(u_diffuse_map, 7);
#define SURFACE_DIFFUSE_MAP 1
#include "../world_surface.sh"

// 1 / (144, 144, 72): LightVolumeManager::PageX/PageY/PageZ.
#define LIGHT_PAGE_INV vec3(1.0 / 144.0, 1.0 / 144.0, 1.0 / 72.0)
// Texel centres that stay inside the slot, border included.
#define LIGHT_MIN 0.5
#define LIGHT_MAX 17.5

vec4 sampleLightVolume(vec3 local)
{
    vec3 texel = clamp(local, vec3_splat(LIGHT_MIN), vec3_splat(LIGHT_MAX));
    return texture3D(u_light_volume, (texel + u_light_slot.xyz)
                                         * LIGHT_PAGE_INV);
}
vec2 sampleLight(vec3 local)
{
    return sampleLightVolume(local).rg;
}

// Paints the ground-cover overlay (docs/handoff/flora.md, world_surface.sh)
// over a face's soil albedo and normal; side faces get a fringe.
void applyCover(vec3 position, vec3 lightCell, vec4 owner, vec2 cover,
                vec3 coverTint, vec3 geometric, inout vec3 color,
                inout vec3 normal)
{
    // Density lives in the covered tile's cell: step back from the lit air
    // cell, and use the cell centre vertically (bilinear across tiles only
    // along the face). The small offset keeps the quads' seam overlap at a
    // side face's top edge in the tile below it.
    bool explicitOwner = owner.w >= 0.0;
    vec3 cell = explicitOwner ? owner.xyz : lightCell - geometric;
    if (!explicitOwner)
        cell.y = floor(cell.y - 0.003) + 0.5;
    float density = u_light_chunk.w > 0.5
        ? texture3D(u_cover_volume, (clamp(cell, vec3_splat(LIGHT_MIN),
                                           vec3_splat(LIGHT_MAX))
                                     + u_light_slot.xyz) * LIGHT_PAGE_INV).r
        : 0.0;
    float layer = floor(cover.x + 0.5);
    // Project the top coat from above so its pattern joins across a
    // junction crease. The geometric normal still drives its shading.
    bool top = geometric.y > 0.0;
    vec4 overlay = surfaceTexture(
        position, top ? vec3(0.0, 1.0, 0.0) : geometric, layer);
    float coverage;
    if (top) {
        coverage = surfaceCoverTop(density, overlay.a);
    } else {
        float maxFringe = floor(cover.y / 1000.0);
        float minFringe = (cover.y - maxFringe * 1000.0) / 100.0;
        maxFringe /= 100.0;
        float tileY = floor(position.y - 0.5 * geometric.y - 0.003);
        vec3 tile = vec3(floor(position.x - 0.5 * geometric.x), tileY,
                         floor(position.z - 0.5 * geometric.z));
        if (explicitOwner)
            tile = owner.xyz - 1.5 + vec3(u_light_chunk.x,
                                          u_light_chunk.y + 1.0,
                                          u_light_chunk.z);
        tile.xz = mod(tile.xz, 128.0);
        float fringe = mix(minFringe, maxFringe, surfaceCoverHash(tile));
        float depth = explicitOwner ? owner.w : tileY + 1.0 - position.y;
        coverage = surfaceCoverSide(density, overlay.a, fringe,
                                    depth);
    }
    surfaceApplyCover(position, geometric, layer, overlay, coverage,
                      coverTint, color, normal);
}

void main()
{
    if (v_layer >= -1.5 && u_world_water.z > 0.5 && u_light_chunk.w < 0.5 &&
        v_cover.x < -0.5 && v_cover.y > 2.5) {
        gl_FragColor = vec4(1.0, 0.5, 0.0, 1.0);
        return;
    }
    // Mesh normals and the light atlas are canonical. World-space
    // lighting and occlusion use the signed draw frame.
    vec3 materialNormal = normalize(v_normal);
    vec3 geometric = surfaceTurnNormal(materialNormal);
    // Generated wood uses negative V and packs distances to contacting
    // edges into RGBA. Other blocks keep the normal cover/tint layout.
    // Cave proxies use negative U with V=2. Their interpolated RGBA
    // carries sky, block light and two chroma channels, like the atlas.
    bool cave = u_light_chunk.w < 0.5 && v_layer >= -0.5 &&
                v_cover.x < -0.5 && v_cover.y > 1.5;
    bool bark = v_layer >= -0.5 && v_cover.x < -0.5 && v_cover.y < -0.5;
    float edge = 255.0 * min(min(v_color0.r, v_color0.g),
                             min(v_color0.b, v_color0.a));
    float contact = mix(0.64, 1.0, smoothstep(0.0, 0.5, edge));
    vec3 phase = v_position + u_world_eye.xyz;
    // Material sampling stays canonical across a Rotate180 image (step 6).
    // Identity draws keep their unwrapped/loose source, so Torus output and
    // loose falling-tree meshes are byte-for-byte unchanged.
    const vec3 phaseMaterial = surfaceMaterialPosition(phase);
    vec3 color;
    vec3 normal = geometric;
    // The mesh stores canonical flow and normals. Image translations are
    // whole 128-tile periods, so omit K to preserve sub-tile precision.
    vec3 sun = surfaceTurnNormal(surfaceSunDirection());
    float opacity = 1.0;
    vec3 liquid = surfaceTurnNormal(phase);
    if (v_layer < -4.5) {
        color = surfaceLavaColor(liquid, materialNormal, v_cover, v_layer < -5.5);
    } else if (v_layer < -1.5) {
        // The underside closing a gap over a ramp is visible only
        // from the air pocket below, never through the water above.
        if (materialNormal.y < -0.5 && v_position.y < 0.0) discard;
        color = surfaceWaterColor(liquid, v_position, materialNormal, v_cover,
                                  v_layer < -2.5, v_color0, sun, opacity);
    } else {
        const vec3 material = surfaceMaterialPosition(
            u_image_frame.w > 0.5 ? phase : v_tex_position);
        float layer = floor(v_layer + 0.5);
        color = surfaceTexture(material, materialNormal, layer).rgb;
        normal = surfaceTurnNormal(
            surfaceNormal(material, materialNormal, layer));
        // Without cover the vertex colour is a plain multiplier; with
        // cover it is the cover tint.
        if (v_cover.x > -0.5) {
            vec3 materialColor = color;
            vec3 materialNormalOut = materialNormal;
            applyCover(phaseMaterial, v_light, v_owner, v_cover, v_color0.rgb,
                       materialNormal, materialColor, materialNormalOut);
            color = materialColor;
            normal = surfaceTurnNormal(materialNormalOut);
        } else if (!bark && !cave) {
            color *= v_color0.rgb;
        }
    }
    vec2 light = vec2(1.0, 0.0);
    vec3 tint = vec3_splat(1.0);
    vec3 blockDir = geometric;
    float blockDirStrength = 0.0;
    float waterSky = 1.0;
    if (u_light_chunk.w > 0.5) {
        vec4 cell = sampleLightVolume(v_light);
        light = cell.rg;
        // Sky slabs above are still generating: the estimate ignores the
        // structures above, which the occlusion map knows.
        if (u_light_chunk.w > 1.5)
            light.x *= surfaceStructureSky(v_position, geometric);
        tint = surfaceLightTint(cell.ba);
        // The block-light gradient points toward brighter space, which
        // gives artificial light a direction for the normal maps.
        const float h = 0.5;
        vec3 grad = vec3(
            sampleLight(v_light + vec3(h, 0.0, 0.0)).g
                - sampleLight(v_light - vec3(h, 0.0, 0.0)).g,
            sampleLight(v_light + vec3(0.0, h, 0.0)).g
                - sampleLight(v_light - vec3(0.0, h, 0.0)).g,
            sampleLight(v_light + vec3(0.0, 0.0, h)).g
                - sampleLight(v_light - vec3(0.0, 0.0, h)).g);
        float slope = length(grad);
        // One light level per block (1/15) counts as fully directional.
        blockDirStrength = clamp(slope * 15.0, 0.0, 1.0);
        blockDir = slope > 0.0001 ? surfaceTurnNormal(grad) / slope : geometric;
    } else {
        // Distant joins and structure slabs: the ocean's attenuation and
        // the shade of structures above.
        waterSky = surfaceWaterSky(
            phase.y, v_layer < -1.5 ? phase.y : -2.0 - v_cover.x);
        light.x = waterSky * surfaceStructureSky(v_position, geometric);
        if (cave) {
            light = v_color0.rg;
            tint = surfaceLightTint(v_color0.ba);
        }
    }
    // A slope can cover the light probe beside a shallow sheet. Borrow
    // exposure immediately above it, preserving darkness in enclosed caves.
    if (v_layer < -1.5 && u_light_chunk.w > 0.5) {
        float above = sampleLight(v_light + vec3(0.0, 1.0, 0.0)).x;
        if (u_light_chunk.w > 1.5)
            above *= surfaceStructureSky(v_position, geometric);
        light.x = max(light.x, above * 0.88);
    }
    vec3 far = surfaceFarLight(v_position, normal, geometric, cave ? 1.0 : u_light_chunk.w);
    // Without a volume (distant joins and structures) small lights come
    // from the coarse distant glow map.
    if (!cave && u_light_chunk.w < 0.5) far += surfaceLodLight(v_position);
    float soft = v_layer < -1.5 ? 0.78 : 0.0;
    if (u_material_soft.x >= 0.0 && v_layer >= -0.5 &&
        abs(floor(v_layer + 0.5) - u_material_soft.x) < 0.5)
        soft = u_material_soft.y;
    // Partial side faces soften toward their exposed top rim. Deep sides and
    // multi-piece cells without a profile keep their form (v_owner.w = 10).
    if (v_layer >= -1.5 && abs(geometric.y) < 0.5 &&
        v_owner.w >= 0.0 && v_owner.w < 9.5) {
        float rim = 1.0 - smoothstep(0.03, 0.55, v_owner.w);
        soft = max(soft, rim * 0.55);
    }
    // Side faces borrow the air above their own rim, not the ground cell
    // behind them. An opaque cap has zero volume values, so it cannot feed
    // light through a solid top.
    vec3 topLight = v_light + vec3(0.0, 1.0, 0.0);
    if (v_owner.w >= 0.0 && v_owner.w < 9.5)
        topLight = v_owner.xyz + vec3(0.0, 1.0, 0.0);
    vec4 topCell = vec4_splat(0.0);
    if (soft > 0.0 && u_light_chunk.w > 0.5 && abs(geometric.y) < 0.5) {
        topCell = sampleLightVolume(topLight);
        light.x = max(light.x, topCell.r);
    }
    vec2 skyExposure = vec2(light.x, 0.0);
    // Water receives the same sky as the air above it on both sides of
    // the LOD boundary. The refined field is zero inside solid caps.
    if (v_layer >= -4.5) {
        // Do not borrow the surface's diffuse sky for an underground cave
        // cell while its detailed diffuse volume is still uploading.
        float coarse = waterSky < 1.0 ? 0.0 : surfaceDiffuseSky(v_position, geometric, 1.0);
        // The coarse ground sample can be inside the trunk. Estimate the
        // outward half of the sky at three points beyond the bark, within
        // the 48-tile reach of the detailed rays. Only diffuse fill can
        // come from a side opening.
        bool woodEdge = bark && u_light_slot.w >= 64.0;
        if (bark && (u_light_chunk.w < 0.5 || woodEdge)) {
            if (abs(geometric.y) < 0.5 && u_sky_occlusion_origin.w > 0.5) {
                vec3 outside = v_position + geometric * 24.0;
                vec3 tangent = vec3(geometric.z, 0.0, -geometric.x) * 24.0;
                float side = surfaceStructureSky(outside, geometric)
                           + surfaceStructureSky(outside + tangent, geometric)
                           + surfaceStructureSky(outside - tangent, geometric);
                coarse = max(coarse, waterSky * side * 0.13);
            } else if (geometric.y > 0.5 && u_sky_occlusion_origin.w > 0.5) {
                // A horizontal bark step can face an overhanging limb.
                vec3 dx = vec3(24.0, 0.0, 0.0);
                vec3 dz = vec3(0.0, 0.0, 24.0);
                float side = surfaceStructureSky(v_position + dx, geometric)
                           + surfaceStructureSky(v_position - dx, geometric)
                           + surfaceStructureSky(v_position + dz, geometric)
                           + surfaceStructureSky(v_position - dz, geometric);
                coarse = max(coarse, waterSky * side * 0.15);
            }
            coarse *= contact;
            if (u_light_chunk.w < 0.5) {
                light.x *= contact;
                skyExposure.x = light.x;
            }
        }
        if (u_light_chunk.w > 0.5) {
            vec3 texel = clamp(v_light, vec3_splat(LIGHT_MIN), vec3_splat(LIGHT_MAX));
            vec4 skyCell = texture3D(u_cover_volume,
                                     (texel + u_light_slot.xyz) * LIGHT_PAGE_INV);
            // Trilinear filtering already weights G and B by readiness.
            // Only the missing fraction needs a fallback.
            skyExposure.x = min(light.x, skyCell.b + light.x * (1.0 - skyCell.a));
            skyExposure.y = skyCell.g + coarse * (1.0 - skyCell.a);
            // Meet the proxy over the last eight tiles. Only exposed wood
            // also transitions its overhead estimate. Keep sealed interiors
            // dark and leave artificial light independent.
            if (u_light_slot.w > 0.5 && u_sky_occlusion_origin.w > 0.5 &&
                (u_light_slot.w < 64.0 || woodEdge) &&
                (skyCell.g > 0.0 || (woodEdge && light.x > 0.0))) {
                vec4 edges = mod(floor(vec4_splat(u_light_slot.w) /
                                       vec4(1.0, 2.0, 4.0, 8.0)), 2.0);
                vec2 p = v_light.xz - 1.0;
                vec4 d = vec4(p.x, 16.0 - p.x, p.y, 16.0 - p.y);
                d += (vec4_splat(1.0) - edges) * 16.0;
                float rim = min(min(d.x, d.y), min(d.z, d.w));
                if (woodEdge) {
                    if (mod(floor(u_light_slot.w / 16.0), 2.0) > 0.5)
                        rim = min(rim, v_light.y - 1.0);
                    if (mod(floor(u_light_slot.w / 32.0), 2.0) > 0.5)
                        rim = min(rim, 17.0 - v_light.y);
                }
                float blend = (1.0 - smoothstep(0.0, 8.0, rim))
                            * smoothstep(0.0, 0.08, woodEdge
                                         ? max(light.x, skyCell.g) : skyCell.g);
                skyExposure.y = mix(skyExposure.y, coarse, blend);
                if (woodEdge) {
                    float proxy = surfaceStructureSky(v_position, geometric) * contact;
                    light.x = mix(light.x, proxy, blend);
                    skyExposure.x = mix(skyExposure.x, proxy, blend);
                }
            }
        } else {
            skyExposure.y = cave ? 0.0 : coarse;
        }
    }
    vec2 topSkyExposure = skyExposure;
    if (soft > 0.0 && u_light_chunk.w > 0.5 && u_light_chunk.w < 1.5 &&
        v_layer >= -1.5 && abs(geometric.y) < 0.5) {
        vec3 topTexel =
            clamp(topLight, vec3_splat(LIGHT_MIN), vec3_splat(LIGHT_MAX));
        vec4 topSkyCell = texture3D(
            u_cover_volume, (topTexel + u_light_slot.xyz) * LIGHT_PAGE_INV);
        topSkyExposure.x =
            min(topCell.r, topSkyCell.b + topCell.r * (1.0 - topSkyCell.a));
        topSkyExposure.y = topSkyCell.g;
    }
    vec3 unlit = color;
    color = surfaceLight(v_position, geometric, normal, color, light, tint, blockDir,
                         blockDirStrength, far, soft, sun, skyExposure,
                         topSkyExposure);
    if (v_layer >= -1.5)
        color = surfaceRain(color, v_position, geometric, normal,
                            skyExposure.x, sun, true);
    if (v_layer < -4.5) color = moltenLight(unlit, color);
    vec3 fogged = cave ? surfaceCaveFog(v_position, color)
                       : surfaceFog(v_position, color, sun);
    gl_FragColor = vec4(fogged, opacity);
}
