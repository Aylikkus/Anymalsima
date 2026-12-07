# Liquid revision performance baseline

The December 1 marsh trace is available as historical evidence. The three
current routes below still need a gameplay capture on the reference machine.
An SDL window could not be created in the test sandbox, and it exposed no
hardware Vulkan device. The terrain checks used the generator-55 map for the
seed below.

## Capture setup

Use seed `5879475522308527843`, 384 × 192 regions, temperature range −40 to
50 °C, and the default start date of day 0 at 08:00. Generate fresh worlds
for each build. Save format 4 requires a new world for older slots. Keep
profiles and edits from the two builds in separate world directories.

Build with `RelWithDebInfo`, `DEV_BUILD=ON` and `TRACY_PROFILING=ON`.
Keep terrain detail, window size, VSync, frame cap and worker count fixed.
Use Low detail, a 960 × 540 window, VSync off, an uncapped frame rate, and the
same Vulkan device for each pass. Record the commit, CPU, GPU, driver and
actual worker count with each capture. Set the clock to Normal (1×) in
the F3 panel's **Time & environment** tab. Leave the panel closed during
timed movement. Use the free camera at normal movement speed (20 m/s,
with no Shift).

The waypoints below are camera pivot positions in world tiles. To start
at an exact point, exit to the menu, set `camera.position`, `camera.yaw`,
`camera.pitch` and `camera.distance` in the fresh slot's `world.json`, and
reload it. Use pitch −0.45 and distance 10 throughout. Yaw 0 looks toward
positive Z, π toward negative Z, and −π/2 toward negative X. Keep Y fixed
along each leg. The F3 panel shows the camera coordinates.

Warm up at the start for 20 seconds. Travel straight between waypoints,
then hold at the end for 20 seconds. Record the gameplay interval from
the first movement frame. For each excavation scene, capture that route
before touching terrain. In a separate fresh slot, use the F3 Build tools
to remove the stated blocks and replace the final opening with a full
slate cube. Time the work in separate windows for opening, delivery and
closure. Start the route again with the same pose and visit the same
waypoints. Record the water and mesh queues when the plug goes in and
the time until they return to the pre-cut range.

## Routes and edits

| Route | Camera waypoints (X, Y, Z) | Edit and observation |
| --- | --- | --- |
| Marsh breach | (9652.5, 414, 159.5) → (9588.5, 414, 159.5), yaw −π/2 | Standing water occupies (9620, 402, 159). Remove (9619, 402, 159). The receiving ground at (9618, 159) is at Y 401. The sampled dry hollow has 43 connected columns below the cut. Observe both sides for 20 seconds, then plug the cut. |
| Large depression | (9438.5, 435, 62.5) → (9438.5, 435, 126.5), yaw 0 | Standing water occupies (9438, 423, 94). Remove (9438, 423, 95). The receiving ground at (9438, 96) is at Y 422, with at least 1,024 face-connected dry columns below Y 423 in the terrain sample. Observe the receiving front for 20 seconds, then plug the cut. |
| Ice Grave crossing | (6080.5, 558, 176.5) → (6080.5, 558, 24544.5), yaw π, across Z=0 | The land-to-frozen approach crosses the regional boundary at Z=128. At Z=64, the sampled bed is at Y 534 and the generated water surface at Y 538. Capture the untouched crossing in both directions. On a fresh copy, break the surface at X 6080, Z 64 and record whether the excavated cell has a mobile water connection. |
| Dry control | (28480.5, 395, 10584.5) → Z=10648.5 for the excavations, or Z=10792.5 for the Ice Grave, yaw 0 | All 209 sampled columns along the longer route are dry. Use the same camera speed, warm-up and hold times as on the paired wet or frozen route. |

Confirm the candidate terrain and the selected voxel in the tile inspector
on a fresh world before recording. Both excavation sites use the current
plain-tile wetland water. They exercise the existing local-water path.

## Reporting

Export the capture with the repository's [Tracy capture workflow](../../.agents/skills/tracy-game-profiling/references/analyzing-captures.md).
Use consecutive `Frame/Game update` start times, excluding any frame that
crosses a window boundary. Record frame count, nearest-rank p50, p95, p99 and
maximum in milliseconds for each route and edit window. For main-thread
costs, report total and peak wall time for calls that start within the
window. Groups include nested zones, so use the parent for the overall total.

| Work | Tracy zones and counters |
| --- | --- |
| Topology and input | `Chunks/Water topology`, `Chunks/Water shore intake scan`, `Chunks/Water channel survey`, `Water/Pending shore checks`, `Water/Tracked edits` |
| Flow and reconciliation | `Gameplay/Water flow`, `Chunks/Water budget`, `Chunks/Water local flow`, `Chunks/Water reconcile`, `Chunks/Water chunk reconciliation`, `Water/Active cells`, `Water/Flow cell visits`, `Water/Clock backlog (s)` |
| Ice and snow | `Gameplay/Ice update`, `Gameplay/Ice projection`, `Ice/Publish cover`, `Ice/Pending projection columns`, `Ice/Phase visits`, `Gameplay/Snow advance and projection` |
| Mesh and light | `Water/Remesh requests per publication`, `Water/Light updates per publication`, `Chunks/Mesh queue`, `Chunks/Ready meshes`, `Gameplay/Lighting update`, `Sunlight/Pending columns`, `Sunlight/Pending chunks`, `Block light/Pending chunks` |
| Workers and uploads | `Worker/Chunk mesh`, `Worker/Chunk generation`, `Worker/Terrain LOD patch`, `Worker/Sunlight column sweep`, `Worker/Sunlight spread`, `Worker/Block light flood`, `Gameplay/Uploads`, `LOD/Upload patches` |

Sum publication samples inside each frame for per-frame remesh requests and
light updates. A remesh request counts a candidate, including neighbors,
and can coalesce with other requests in the mesh queue. Report queue maxima
and outstanding jobs alongside publication counts. Worker wall times sum
across concurrent jobs. Upload timings measure CPU submission.

Step 2 moved shore discovery out of streaming. A slab becoming ready no
longer scans its shoreline, so later captures have no
`Chunks/Water shore intake scan` or `Water/Pending shore checks`; recorded
player edits re-arm a cut when their surface loads. Treat the rows above as
historical for marsh captures from before that change.

For step 5, sum `Ice/Phase visits` and `Water/Flow cell visits` over
each crossing direction, including the untouched core and the dry cut.
Keep snow, chunk mesh and lighting timings separate. The headless seam
regression observes zero phase visits, local flow visits and pending
surveys on its frozen route before excavation, after excavation and
after slab reload.

## Historical marsh measurements

`01122026-v2.tracy`, gameplay at 20–44 seconds from capture start. The
64 complete frames have p50 **262.47 ms**, p95 **931.41 ms**, p99
**1194.28 ms** and a worst frame of **1194.28 ms**. With 64 frames the
nearest-rank p99 is the maximum.

| Zone | Total wall time (ms) | Peak call (ms) |
| --- | ---: | ---: |
| Water flow | 16097.05 | 922.948 |
| Water topology | 0.04 | 0.004 |
| Water channel survey | 372.80 | 81.834 |
| Water budget | 465.51 | 38.718 |
| Water local flow | 7421.35 | 281.819 |
| Water reconcile | 0.04 | 0.003 |
| Ice update | 4.46 | 0.146 |
| Ice projection | 1.78 | 0.850 |
| Lighting update | 66.98 | 3.628 |
| Worker chunk mesh | 9105.29 | 166.204 |
| Worker chunk generation | 3372.66 | 236.100 |
| Worker sunlight column sweep | 24.46 | 3.517 |
| Uploads | 27.76 | 1.711 |

The mesh queue reached 204, ready meshes 40, the generation queue 4,899,
and pending sunlight columns 54. The trace predates direct intake scan
and liquid publication counters. The [water handoff](water.md) records
the investigation that traced the historical marsh slowdown to repeated
intake discovery. This marsh trace has no Ice Grave crossing. The cause
of the current Ice Grave slowdown still needs a capture.
