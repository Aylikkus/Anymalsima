# Occlusion culling for distant tree billboards

**Status: examined and rejected (negative result).** The prototype worked
correctly, but it did not improve frame time on the forest-heavy save or the
Vulkan smoke tracks, so the billboard-specific code was removed. The reusable
infrastructure is listed at the end.

## What was tried

The experiment followed the bgfx examples 26/37 approach:

- copy the opaque ground that the world already draws into a sampleable depth
  target (`OccluderDepth`), then reduce it into a maximum-depth Hi-Z pyramid
  with compute;
- test each distant billboard's projected envelope against the pyramid with
  `billboard_cull`, compact survivors with atomics and write one indexed
  indirect command per species;
- draw the survivors with the GPU-written instance buffer.

Occluders initially came from the detailed chunk ground, then also from
distant `terrain_lod` patches. The patch version reused the visible patch's
vertex stage and reproduced `terrain_lod.frag`'s detail-coverage and
patch-edge discards, so a LOD hand-over hole or cave mouth could not hide
trees. The whole path was opt-in and feature-detected, with the legacy
instanced path as fallback.

## Result

Smoke harness, AMD Radeon RX 6600 (RADV NAVI23), 1280x720, Vulkan, taiga
forest, matched camera and frozen animation:

| Track | Mode | Candidates | GPU p50/p95 |
| --- | --- | ---: | ---: |
| Open overlook | legacy | 3797 | 3.430 / 3.504 ms |
| Open overlook | cull + LOD occluders | 3799 | 3.552 / 3.673 ms |
| Behind a ridge | legacy | 3581 | 3.239 / 3.266 ms |
| Behind a ridge | cull + LOD occluders | 3581 | 3.340 / 3.403 ms |

The ridge track culled about 55% of candidates, and the open track about 0.7%.
Matched A/B images differed by only 5-11 pixels with a maximum channel
difference of 1, so the culling itself was correct: it removed billboards that
were already fully hidden. The extra depth pass, Hi-Z reduction, culling
dispatches and indirect submission still cost roughly 0.05-0.12 ms more than
the legacy path. Half-resolution occluders saved only about 0.03 ms because
the pass is dominated by geometry and draw submission rather than pixels.

Gameplay logs from the forest-heavy walk save showed the same thing at a
larger scale:

- candidates rose from about 2.2k to 6.3k as more regions loaded;
- the survivor readback typically reported 3.3k-4.8k, i.e. roughly 15-40%
  culled (some adjacent log lines show survivors above candidates because the
  asynchronous readback lags by a frame);
- FPS and frame time were mostly unchanged.

Representative gameplay lines (candidate count first, then a later readback):

```text
frame=120 candidates=3388 survivors=3388 (previous readback ready: 3352)
frame=240 candidates=4644 survivors=4644 (previous readback ready: 4101)
frame=2280 candidates=5729 survivors=5729 (previous readback ready: 3631)
frame=2880 candidates=6251 survivors=6251 (previous readback ready: 3420)
```

## Why it did not pay off

- Billboards are already cheap: one instanced draw per species and a few
  thousand ten-triangle cards. Culling removes instances, not CPU packing,
  upload or draw submission.
- The occluder pass re-renders the near chunk ground and every distant
  terrain patch within the billboard range. That is a lot of geometry for a
  small saved instance count.
- The frame was not GPU-bound on billboards in these scenes. Adding LOD
  occluders made the culling much more effective but did not change the frame
  time, which is the decisive measurement.
- `ANYM_OCCLUSION_SCALE` lowered the depth target and saved only a small
  amount, confirming the cost is not pixel coverage.

## What remains in the codebase

These pieces are generic and were kept:

- compute shader compilation/loading: `.comp` sources compile to `.cs.bin`,
  are listed under `compute_shaders`, and load through
  `ResourceManager::loadComputeShader`;
- indirect draw support: `RenderTarget::drawIndirect`, the extra
  `DrawVertexBufferCmd` fields, and `Renderer` binding a compute-written
  instance buffer and submitting an indirect draw;
- `IAssets::findProgram`, an optional non-throwing program lookup;
- smoke-harness CPU/GPU p50/p95 timing, billboard candidate/upload/packing
  counters, and `SMOKE_FREEZE_ANIM` for matched captures.

The billboard culling class, occluder/cull/finish shaders, occluder depth and
compute views, LOD occluder shader and per-frame occlusion targets were
removed.

## When to revisit

Revisit only with a scene where billboards are a measured GPU cost, for
example a much larger view distance, a much denser forest, or a low-end GPU.
The same Hi-Z/indirect machinery is more promising for chunk or terrain
geometry, where the saved work is much larger. A cheaper occluder source
(previous-frame world depth, a coarse terrain proxy, or a shadow-map depth)
would also change the cost balance; re-rendering the visible terrain just for
occlusion did not.

## References

- Vendored examples [26, occlusion queries](../../external/bgfx.cmake-1.143-9241-532/bgfx/examples/26-occlusion/occlusion.cpp) and [37, GPU-driven rendering](../../external/bgfx.cmake-1.143-9241-532/bgfx/examples/37-gpudrivenrendering/gpudrivenrendering.cpp).
- Kostas Anagnostou's [Hi-Z experiment](https://interplayoflight.wordpress.com/2017/11/15/experiments-in-gpu-based-occlusion-culling/), [multi-draw and LOD follow-up](https://interplayoflight.wordpress.com/2018/01/15/experiments-in-gpu-based-occlusion-culling-part-2-multidrawindirect-and-mesh-lodding/), and [bgfx port](https://interplayoflight.wordpress.com/2018/03/05/porting-gpu-driven-occlusion-culling-to-bgfx/).
