# Shader Guidelines

See the [repository guidelines](../AGENTS.md) and [rendering guide](../src/render/AGENTS.md) for shared conventions and CPU-side integration.

## Structure & Naming

Each program has a directory containing matching stages and a local varying definition:

```text
shaders/my_effect/my_effect.vert
shaders/my_effect/my_effect.frag
shaders/my_effect/varying.def.sc
```

Use snake_case names and globally unique stage basenames: the compiler flattens output into `assets/shaders/`, so duplicate basenames overwrite each other. Start from `color/` for solid geometry, `sprite/` for textured UI, `block/` for material arrays, or the preview shaders for terrain data.

## Writing New Shaders

Use bgfx shader syntax: declare `$input` and vertex `$output` as needed, then include `<bgfx_shader.sh>`. Define attribute and varying types and semantics in `varying.def.sc`; match vertex outputs to fragment inputs. Follow existing four-space indentation and keep helper functions focused.

Match attributes to the vertex layout in `src/engine/render/vertex.hpp` and
document packed channels. World programs use a camera-relative view.
`mul(u_model[0], vec4(a_position, 1.0)).xyz` gives the eye-relative position
for fog, lights and window textures. Use the mesh-local vertex for voxel
light or patch maps. `u_world_eye` carries the X/Z phase within a 128-tile
region, the world eye height and fog distance. Add the X/Z phase only for
effects periodic on that lattice. Draws that must reconstruct the signed world
point instead bind the signed eye XZ (foliage crowns, plants and placed items
do this for `sphereSunForSignedPoint`); never substitute the repeat phase
there, or a sphere evaluates the sun at the atlas corner. Weather keeps
separate integer region
anchors and small offsets and wraps the noise lattice at both world
periods. Keep the eye and cached texture origins in the same wrapped image.

Use `u_` names for uniforms. Match names, types, sampler slots, and uploaded values with CPU bindings. Connect new programs through the existing renderer or mesh-command shader key; bind required uniforms before submission. Review blend, depth, culling, and clipping state in the draw path.

A time-zone world must not shade a draw with the camera-centred `u_sky_local_sun`: a sphere seam rebase turns and eases that presentation value, and a torus camera sees only one major-angle zone. Canonical-normal programs use `SurfaceSunUniforms` (`u_surface_sun` per chunk/draw) or `terrain_lod`'s per-vertex `u_lod_sun_frame`; instanced or model draws evaluate `sphereSunForSignedPoint` (sphere, `u_sphere_sun.y = 1`) or `torusSunLocal` (torus, `u_sphere_sun.y = 2`) at their signed chart position. `u_sphere_sun.x` is the world width/atlas side. `shaders/torus_sun.sh` keeps its tilt constants in sync with `world_solar::AxialTiltRadians`. `surfaceFog` takes the surface sun to detect cross-terminator lighting, but colours fog from the camera's `skySunDirection()` horizon so it matches the visible sky. When sunlit terrain is viewed against a dark camera sky, that cross-terminator haze is mostly suppressed so distant daylit land stays crisp instead of turning into a white ribbon.

Visual world-space lattices need the same treatment. `foliage.vert` reconstructs the signed world point from the signed eye, canonicalizes it through the joint seam rule and only then takes the gust phase (reduced modulo its 128-tile period), or every crown jumps sway phase at a rebase. `terrain_lod`'s detail coverage texture is indexed by the signed drawn position: `uploadCoverage` writes every required signed image at `image.unwrapped - detailX`, and both the main draw and the shadow caster subtract `u_detail_origin` from `v_position`. Do not sample it with `surfaceMaterialPosition`: that `u_world_eye` carries only the eye phase modulo 128 tiles, so the lookup would slide by up to 128 tiles (eight chunks) as the camera moves and leave the distant mesh over detailed ground.

## Compile & Register

Run from the repository root after dependencies are installed:

```bash
cmake --build build --target shaderc --parallel
python3 generate_assets.py
cmake --build build --target app --parallel
./build/src/app/app
```

Verify `SHADERC_PATH` in `generate_assets.py` matches the built executable. The script compiles both stages with the `spirv` profile and local varying definitions, producing `my_effect.vs.bin` and `my_effect.fs.bin`. Compute sources use the `.comp` extension (not `.cs`, which editors treat as C#); they compile with `--type c` to `.cs.bin`, need no varying definition, and are listed under `compute_shaders` instead of `shaders`. The loader creates them with `ResourceManager::loadComputeShader`. It also regenerates asset definitions; confirm the shaders entry is `"my_effect": "assets/shaders/my_effect"`. The loader appends both binary suffixes. CMake copies assets but does not compile shader sources automatically.

## Validation

The generation script does not check compiler return codes or print stderr. Confirm both binaries were freshly generated; rerun failed shaderc invocations directly to inspect diagnostics. Launch the affected scene and check geometry, textures, transparency, zoom, and boundaries as relevant. Include screenshots for visual changes and review generated asset-definition changes before committing.


## Cliff floor cover

For solid terrain LOD faces, negative `v_cover.y` marks a cliff floor.
`cliffHorizontal` packs its CoverTexel into normalized COLOR0 in the same
byte order as the patch texture. The texture at that X/Z belongs to the cap.

## Wood and terrain handoff

In the block program, solid generated wood quads use negative `v_cover.x`
and `v_cover.y`. COLOR0 carries four distances in cell units to contacting
edges, with 255 for an open edge. The vertex order accounts for reversed
winding. Preserve these fields when merging structure meshes.

`u_light_slot.w` holds a mask of sides facing a proxy. Bits 0 to 3 are
-X, +X, -Z, +Z. For structure slabs, bits 4 and 5 add -Y and +Y and
bit 6 restricts the blend to wood. In the terrain and shadow programs
the detail texture uses R for ground, G for water and BA for an optional
half-open slab range. A zero A covers the full height of detailed ground.

## Coarse diffuse sky map

`surfaceDiffuseSky` in `world_surface.sh` is available when a program defines
`SURFACE_DIFFUSE_MAP` before including it and declares `u_diffuse_map`
(`block.frag` stage 7, `terrain_lod.frag` stage 9). It shares
`u_sky_occlusion_origin` with `surfaceStructureSky`, manually bilinearly
samples the 8-tile `SkyDiffuseMap` texels and interpolates between its ground
and reference heights. Missing or out-of-window data returns zero fill.
`block.frag` passes the cavity flag so cells well below the local ground
height receive no diffuse sky from the coarse map while their detailed
diffuse volume is not ready; `terrain_lod.frag` keeps the two-argument form
because the coarse map only describes exterior terrain there.
`surfaceCaveFog` in `world_surface.sh` fades cave-proxy fragments toward a
darkened copy of their own shaded colour rather than the sky horizon.
`foliage.frag` and `world_item.frag` receive the CPU-sampled diffuse value
through their per-instance/per-probe data, so they only declare the bound
sampler for `LightRenderer::appendUniforms`.

## Snow side faces

`u_material_soft` (block and `terrain_lod` programs) carries the snow albedo
layer in x and a side strength in y. Its owner sets it once per frame; every
draw using `world_surface.sh` must receive the property. `surfaceLight` uses
it for near-vertical snow faces: it mixes the sky term toward the top-facing
sky using the air above the face's rim, scaled by local outdoor daylight so
night sides stay dark. `block.frag` also uses the same softened side path for
partial faces near their exposed rim (`v_owner.w` rim depth); multi-piece
compound cells without a legacy profile leave it deep. Foliage passes zero.

## Dense grass

The grass program shares foliage shading. Grass vertices carry a local
root, ribbon axis and length in POSITION and NORMAL. Four instance vec4s
supply the patch transform, growth, cover, tint, lighting and fade limits.
Solid terrain LOD vertices store canopy lift in tangent Z. Only the vertex
program raises them, so CPU terrain and water use the original heights.
`terrain_lod.vert` scales that lift by a linear-filtered signed-distance
map (`u_canopy_map`, stage 10; 0.5 is the detailed-column edge) over
`u_detail_origin.w` tiles, so the canopy starts at ground level on the
hand-over seam. The LOD cover uses the same world-space top projection and
painted-cover colour as `block.frag`; do not add a separate canopy tint or
the detail/LOD boundary returns as a colour ring.
