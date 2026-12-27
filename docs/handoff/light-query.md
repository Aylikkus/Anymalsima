# Handoff: gameplay light queries (`LightQuery`)

Status: **planned, not started.** Use
`skyAtTime(WorldClock::days(), seed, world.shape)` and the shared
`daylightFactor` at the query direction to scale the sky part of a sample. On a
sphere that direction gives the local time zone and polar day/night directly.

## Why

Gameplay needs to ask "how much light, and of what colour, reaches this
position?" for any place on the map, loaded or not. Examples:

- An NPC can see under a high elder branch in daylight even where a crop
  receives zero direct sky exposure. The same position darkens at night.
- An NPC hates red light: if their room is lit red, they get angry, and they
  can name the lamp responsible.
- A strong light placed in our settlement irritates a nearby settlement
  (light pollution), so its people ask us to remove it. This must work while
  that settlement is unloaded and only simulated in the background.

## What exists today (and why tiles are not enough)

- `Tile::lightLevel.sun_exposure` and `artificial_light` (0–15) plus the
  per-chunk chroma side buffer (`BlockLightPropagator::chroma`) hold only the
  **voxel near field**: sky light, and artificial light within
  `LightEmission::NearRange` (15) blocks of each emitter. For far lights
  (radius > 15) this near field even fades out over 11–15 blocks, because the
  rest is handed to the GPU.
- The **far term** (radius up to 8192) exists only per pixel on the GPU
  (`shaders/world_surface.sh`, `surfaceFarLight`), occluded by cube shadow
  maps (`LightShadows`). Reading shadow maps back to the CPU is slow and
  frame-delayed: gameplay must not depend on them.
- Only loaded chunks publish voxel light. For unloaded positions the
  [sky heightmap](sky-light.md) can supply overhead exposure and estimate
  local spread. The [diffuse skylight](diffuse-skylight.md) coarse
  `SkyDiffuseMap` already supplies ground/upper diffuse exposure for distant
  terrain and foliage. For a camera-independent point sample, call
  `SkyHeightMap::requestExposure`, run the normal updates and poll
  `exposureAt`. A pending result is unknown. The returned direct level
  (0–15) and diffuse fraction (0–1) are time independent. Apply local
  daylight when computing perception.
- `LightSourceRegistry` (`src/game/world/lighting/light_sources.hpp`) indexes **every**
  emissive tile, small and far, in 128-tile buckets: position, block id,
  `LightEmission` (radius, falloff, intensity, color, cone), direction and
  `openFaces` (`sealed()`). It is persisted in `light_sources.dat` and
  reconciled when chunks load, so it is valid for unloaded areas. Entity
  lights (carried torches) are reserved in the same registry.

So a query cannot just read tiles; it evaluates lights from the registry on
the CPU, with the same formula the shaders use.

## Proposed API

A main-thread service, e.g. `src/game/world/light_query.{hpp,cpp}`, built on
the registry, sky heightmap, CPU diffuse field, loaded voxels
(`ChunkManager`) and the
distant-terrain data (`TerrainEdits`, surface heights):

```cpp
enum class Occlusion {
    None,     // every light in range counts (area questions, cheapest)
    Voxels,   // straight-line check through loaded chunks (rooms)
    Terrain,  // terrain height + recorded edits (unloaded areas)
};
struct LightContribution {
    LightSourceRegistry::Id id;
    std::array<float, 3> rgb;
};
struct LightSample {
    float directSkyExposure;   // directSky / 15, independent of time
    float diffuseSkyExposure;  // effective indirect exposure, 0 to 1
    std::array<float, 3> directSunlight;
    std::array<float, 3> diffuseSkylight;
    std::array<float, 3> artificial;  // sum of contributions
    std::array<float, 3> total;       // perceived illumination at the point
    std::vector<LightContribution> sources;  // strongest first
};
LightSample sample(std::array<double, 3> position, Occlusion mode) const;
// Mean over an area (settlement light pollution), sources merged.
LightSample sampleArea(std::array<double, 3> centre, double radius,
                       Occlusion mode) const;
```

Notes for the implementation:

- **Per-light term** must match `surfaceFarLight`: `intensity *
  (1 - d/radius)^falloff * color`, the cone factor
  (`LightEmission::coneFactor` with `LightSource::direction`), skip
  `sealed()` lights. Do **not** apply the near-field fade: the CPU sample has
  no voxel near field to hand over to. Use `LightEmission::attenuation` so
  CPU and data stay one definition.
- **Candidates**: `registry.forEachNear(x, z, maxRadius, periodX, ...)`.
  Far lights can have huge radii; far lights are rare, so either scan them
  separately (as `visibleFarLights` does) or bucket by radius class.
- **X wrapping**: use `WorldWrap::deltaf` for the light's copy nearest the
  query position, like `visibleFarLights` and `LodLightMap`.
- **Voxel occlusion**: reuse the Amanatides–Woo traversal in
  `block_light_propagator.cpp` (`lineOfSight`): opaque tiles block,
  translucent tiles add `opacity - 1` to the effective distance, edge
  crossings block only if every grazed cell blocks. Read tiles through
  `ChunkManager::withChunkLocked` / `tileAt` on the main thread. Skip the
  emitter's own tile. Fall back to `Terrain` occlusion where the ray leaves
  loaded chunks.
- **Terrain occlusion**: march the segment in 2D against ground heights
  (generated surface via `ChunkManager::generatedSurfaceY` /
  `SurfaceSampler`, overridden by `TerrainEdits` ground and structure
  voxels). Coarse is fine: it answers "is there a mountain in between?".
- **Direct exposure** comes from `SkyHeightMap::directSky`. Plant and
  farming rules keep reading its original 0–15 value directly. Neither
  `sun_exposure` nor `skyAt` is a direct measurement, as both include spread.
- **Diffuse exposure** uses the shared CPU estimate from
  [diffuse skylight](diffuse-skylight.md). Match how rendering combines
  sky visibility with any local spread it uses. Do not add
  the entire `skyAt` value again. Use local geometry where available and
  the coarse estimate elsewhere, independent of the camera.
- **Unloaded samples** request missing columns through `requestUnloaded`
  and retry while pending. The 14-tile neighbourhood applies only to
  `skyAt` estimates. Wider diffuse sampling depends on the chosen visibility
  range. A column top alone cannot resolve space beneath a branch.
  Unloaded queries only need to support the current save format.
- **Perception** scales both sky contributions with local daylight and
  combines them with artificial illumination for `total`. Use this for
  NPC vision and stealth. Face orientation, directional bands and contact
  shadows belong to rendering. Keep `sources` for artificial emitters.
- **Colour**: return linear RGB; gameplay helpers such as "is it mostly
  red?" (hue/saturation of `artificial`) belong to the NPC side.
- **Caching**: results depend on the registry (`version()`), edited chunks,
  sky and diffuse revisions, and local time. Cache time-independent
  exposures separately from the scaled result. Run NPC checks on events
  such as entering a room or placing a nearby lamp, or every few seconds.
  Run settlement checks on the background simulation tick.

## Cost

Budget diffuse cache misses separately from routine sky lookups. Evaluate
the lights whose radius reaches the position (usually a handful). In
`Voxels` mode, allow one short ray per light (at most `radius` cells).
Bucket lookups keep thousands of torches cheap. `sampleArea` should sample
a small fixed pattern (e.g. 5–9 points) rather than every tile.

## Tests to add (headless, `tests/`)

- A white lamp at known distance: `artificial` equals `attenuation(d)`; a
  red lamp gives a red-dominant sample; contributions sorted, ids correct.
- A wall between lamp and position: `Voxels` returns zero, `None` does not.
- A spotlight: inside vs outside the cone.
- Sealed light contributes nothing.
- Unloaded position: `Terrain` mode blocks a light behind a generated ridge.
- X-wrap: a light across the seam reaches a position near x = 0.
- Day/night changes both sky RGB terms while raw exposures stay fixed.
- Under an open overhang beyond local spread, direct exposure is zero
  and daytime diffuse illumination is positive. A sealed room receives
  neither. A lamp there changes only the artificial contribution and total.
- Compare loaded and unloaded estimates after data arrives. Moving the
  camera must not change a query with the same world data and local time.

## Related documentation

- Lighting overview: `src/game/AGENTS.md` (Lighting, Persistence).
- Lore for great lights and limits on them: `IDEA.md` ("Light, night, and
  great beacons", Open Decisions).
