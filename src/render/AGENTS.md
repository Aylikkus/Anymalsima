# Rendering Guidelines

See the [repository guidelines](../../AGENTS.md) for shared conventions.

## Responsibilities & Structure

`renderer.hpp/.cpp` implements `IRenderer`, submits bgfx drawing commands, manages clipping and deferred mesh deletion, and performs text layout. `render_cache.hpp` defines cache support. `resource_manager.hpp/.cpp` implements `IAssets`, loading textures, shaders, fonts, sound data, music paths, and material texture arrays. `Renderer` owns the resource manager and audio system.

Shared command and vertex definitions live in `../engine/render/`. Shader sources live in `../../shaders/`, compiled binaries in `../../assets/shaders/`, and resource mappings in `../../assets/definitions.json`. Item models are imported and cached as immutable CPU assets by `../engine/render/model_import.*` and `model_cache.*`; this module only turns those shared LODs into bgfx resources and must delete them through the normal deferred path. `item_icon_renderer.*` renders model-only item icons into a small offscreen target, reads them back through bimg and the engine cache, and owns the resulting runtime texture handles. Explicit PNG icons bypass it. Model and animation authoring conventions are documented in [items](../../docs/modding/items.md) and [animation](../../docs/modding/animation.md).

## Making Changes

Keep render-command producers and consumers consistent when changing command layouts. Match shader inputs, vertex layouts, uniforms, and material array indices. Preserve bgfx handle ownership and deferred deletion so pending frames do not reference freed meshes. Review cache invalidation for text, clipping, font, and scale changes. Audio buffers supplied by the resource manager must outlive playback.

The world view (view 0) places the eye at the origin. Chunk, structure,
LOD patch, and join meshes store local vertices. Select the nearest wrapped
image of each origin on the CPU, then subtract the double-precision eye
before converting to float. Cull in the same eye-relative space. Shadow
draws and their coverage lookups use light-relative coordinates. Keep world
positions in integer or double form for data queries and GPU resource keys.
Sky lighting binds the reference `u_sky_sun` and the camera's local
`u_sky_local_sun`; programs including `sky_colors.sh` prefer the local
direction and fall back to the global one when it is unbound. Position-
dependent world programs use `SurfaceSunUniforms` / `u_lod_sun_frame` /
`u_sphere_sun` for both spherical and torus time zones.

## Build & Validation

From the repository root, build `app`. For shader or asset mapping changes, run `python3 generate_assets.py` after verifying its `shaderc` path, then rebuild to copy resources. Inspect world geometry, material textures, clipped widgets, text wrapping, caret/selection placement, and Russian/Japanese fonts as relevant. Capture screenshots for visible changes.
